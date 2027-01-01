// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SkinStore.h"

#include "../RimeWithWeasel/SkinConfig.h"
#include "../RimeWithWeasel/SkinYaml.h"

#include <WeaselStyleColor.h>
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace weasel {
namespace {

namespace fs = std::filesystem;

constexpr uint64_t kFnvBasis = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime = 1099511628211ULL;

struct HandleGuard {
  HANDLE h = INVALID_HANDLE_VALUE;
  ~HandleGuard() {
    if (h != INVALID_HANDLE_VALUE && h != nullptr)
      CloseHandle(h);
  }
};

std::wstring AsciiToWide(const std::string& s) {
  std::wstring out;
  out.reserve(s.size());
  for (char c : s)
    out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
  return out;
}

bool WideToUtf8Strict(const std::wstring& w, std::string* out) {
  if (!out)
    return false;
  out->clear();
  if (w.empty())
    return true;
  if (w.size() > static_cast<size_t>((std::numeric_limits<int>::max)()))
    return false;
  const int needed = WideCharToMultiByte(
      CP_UTF8, WC_ERR_INVALID_CHARS, w.data(), static_cast<int>(w.size()),
      nullptr, 0, nullptr, nullptr);
  if (needed <= 0)
    return false;
  std::string buf(static_cast<size_t>(needed), '\0');
  const int written = WideCharToMultiByte(
      CP_UTF8, WC_ERR_INVALID_CHARS, w.data(), static_cast<int>(w.size()),
      &buf[0], needed, nullptr, nullptr);
  if (written != needed)
    return false;
  *out = std::move(buf);
  return true;
}

size_t CountCodePointsUtf8(const std::string& s) {
  size_t n = 0;
  for (unsigned char c : s) {
    if ((c & 0xC0) != 0x80)
      ++n;
  }
  return n;
}

std::string QuoteYamlDouble(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 2);
  out.push_back('"');
  for (unsigned char c : s) {
    switch (c) {
      case '\\':
        out.append("\\\\");
        break;
      case '"':
        out.append("\\\"");
        break;
      case '\n':
        out.append("\\n");
        break;
      case '\r':
        out.append("\\r");
        break;
      case '\t':
        out.append("\\t");
        break;
      default:
        out.push_back(static_cast<char>(c));
        break;
    }
  }
  out.push_back('"');
  return out;
}

const char* BgModeName(SkinBgMode m) {
  return m == SkinBgMode::NineSlice ? "nine_slice" : "stretch";
}

const char* BgRepeatName(SkinBgRepeat r) {
  return r == SkinBgRepeat::Tile ? "tile" : "stretch";
}

const char* AnchorName(SkinAnchor a) {
  switch (a) {
    case SkinAnchor::TopLeft:
      return "top_left";
    case SkinAnchor::Top:
      return "top";
    case SkinAnchor::TopRight:
      return "top_right";
    case SkinAnchor::Left:
      return "left";
    case SkinAnchor::Center:
      return "center";
    case SkinAnchor::Right:
      return "right";
    case SkinAnchor::BottomLeft:
      return "bottom_left";
    case SkinAnchor::Bottom:
      return "bottom";
    case SkinAnchor::BottomRight:
      return "bottom_right";
  }
  return "top_right";
}

const char* ZOrderName(SkinSpriteZOrder z) {
  return z == SkinSpriteZOrder::Foreground ? "foreground" : "behind_text";
}

std::string FormatScaleThousandths(int t) {
  char buf[32] = {};
  const int whole = t / 1000;
  const int frac = t % 1000;
  std::snprintf(buf, sizeof(buf), "%d.%03d", whole, frac);
  std::string s(buf);
  while (s.size() > 3 && s.back() == '0' && s[s.size() - 2] != '.') {
    s.pop_back();
  }
  return s;
}

std::string FormatHexColor8(uint32_t abgr) {
  char buf[16] = {};
  std::snprintf(buf, sizeof(buf), "0x%08X", static_cast<unsigned int>(abgr));
  return std::string(buf);
}

bool WriteAndFlushFile(const fs::path& path,
                       const void* data,
                       size_t size,
                       std::string* err) {
  HandleGuard fh;
  fh.h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                     FILE_ATTRIBUTE_NORMAL, nullptr);
  if (fh.h == INVALID_HANDLE_VALUE) {
    if (err)
      *err = "Failed to create file for writing";
    return false;
  }
  const auto* ptr = static_cast<const uint8_t*>(data);
  size_t remaining = size;
  while (remaining > 0) {
    const DWORD chunk = static_cast<DWORD>(
        (std::min<size_t>)(remaining, 1024u * 1024u));
    DWORD written = 0;
    if (!WriteFile(fh.h, ptr, chunk, &written, nullptr) || written != chunk) {
      if (err)
        *err = "WriteFile failed";
      return false;
    }
    ptr += written;
    remaining -= written;
  }
  if (!FlushFileBuffers(fh.h)) {
    if (err)
      *err = "FlushFileBuffers failed";
    return false;
  }
  return true;
}

bool GetFileWriteTimeSeconds(const fs::path& path, uint64_t* out_sec) {
  if (out_sec)
    *out_sec = 0;
  WIN32_FILE_ATTRIBUTE_DATA data{};
  if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data))
    return false;
  ULARGE_INTEGER uli{};
  uli.LowPart = data.ftLastWriteTime.dwLowDateTime;
  uli.HighPart = data.ftLastWriteTime.dwHighDateTime;
  if (out_sec)
    *out_sec = uli.QuadPart / 10000000ULL;
  return true;
}

void EnsureNewerIntegerSecondThanBuild(const fs::path& staged_file,
                                       const fs::path& build_weasel_path) {
  uint64_t build_sec = 0;
  if (!GetFileWriteTimeSeconds(build_weasel_path, &build_sec) || build_sec == 0)
    return;
  uint64_t src_sec = 0;
  if (!GetFileWriteTimeSeconds(staged_file, &src_sec) || src_sec > build_sec)
    return;

  auto touch = [&](const FILETIME& ft) {
    HandleGuard fh;
    fh.h = CreateFileW(staged_file.c_str(), FILE_WRITE_ATTRIBUTES,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       nullptr, OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                       nullptr);
    if (fh.h != INVALID_HANDLE_VALUE) {
      SetFileTime(fh.h, nullptr, nullptr, &ft);
    }
  };

  const ULONGLONG deadline = GetTickCount64() + 1250u;
  while (GetTickCount64() < deadline) {
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER uli{};
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    if ((uli.QuadPart / 10000000ULL) > build_sec) {
      touch(ft);
      return;
    }
    Sleep(50);
  }

  ULARGE_INTEGER target{};
  target.QuadPart = (build_sec + 1ULL) * 10000000ULL;
  FILETIME ft{};
  ft.dwLowDateTime = target.LowPart;
  ft.dwHighDateTime = target.HighPart;
  touch(ft);
}

void RecycleTempFileBestEffort(const fs::path& path) {
  if (path.empty())
    return;
  std::wstring from = path.wstring();
  from.push_back(L'\0');
  from.push_back(L'\0');
  SHFILEOPSTRUCTW op{};
  op.wFunc = FO_DELETE;
  op.pFrom = from.c_str();
  op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
  SHFileOperationW(&op);
}

bool ReadFileExact(const fs::path& path,
                   bool* out_existed,
                   std::string* out_bytes,
                   std::string* err,
                   uint64_t max_bytes = 1024ULL * 1024) {
  if (out_existed)
    *out_existed = false;
  if (out_bytes)
    out_bytes->clear();

  HandleGuard fh;
  fh.h = CreateFileW(path.c_str(), GENERIC_READ,
                     FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                     OPEN_EXISTING,
                     FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                     nullptr);
  if (fh.h == INVALID_HANDLE_VALUE) {
    const DWORD gle = GetLastError();
    if (gle == ERROR_FILE_NOT_FOUND || gle == ERROR_PATH_NOT_FOUND) {
      return true;
    }
    if (err)
      *err = "Failed to open file for reading";
    return false;
  }

  BY_HANDLE_FILE_INFORMATION info{};
  if (!GetFileInformationByHandle(fh.h, &info) ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
    if (err)
      *err = "Target file is a directory or reparse point";
    return false;
  }
  const uint64_t size =
      (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
  if (size > max_bytes) {
    if (err)
      *err = "File exceeds safety size limit";
    return false;
  }
  if (out_existed)
    *out_existed = true;

  std::string content;
  content.reserve(static_cast<size_t>(size));
  char chunk[16384];
  for (;;) {
    DWORD got = 0;
    if (!ReadFile(fh.h, chunk, sizeof(chunk), &got, nullptr)) {
      if (err)
        *err = "ReadFile failed";
      return false;
    }
    if (got == 0)
      break;
    content.append(chunk, got);
    if (content.size() > max_bytes) {
      if (err)
        *err = "File grew beyond safety size limit";
      return false;
    }
  }
  if (out_bytes)
    *out_bytes = std::move(content);
  return true;
}

std::wstring MakeTimestampSuffix() {
  SYSTEMTIME st{};
  GetLocalTime(&st);
  wchar_t buf[64] = {};
  swprintf_s(buf, L"%04u%02u%02u-%02u%02u%02u-%03u", st.wYear, st.wMonth,
             st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
  return std::wstring(buf);
}

const SkinDraftAsset* FindAssetByFilename(const SkinDraft& draft,
                                          const std::wstring& fname) {
  for (const auto& a : draft.assets) {
    if (a.filename == fname)
      return &a;
  }
  return nullptr;
}

bool ValidateVariantDraft(const SkinDraft& draft,
                          const SkinVariantSpec& spec,
                          std::string* err) {
  if (!spec.has_any_image()) {
    if (err)
      *err = "Variant must specify at least one image";
    return false;
  }
  if (spec.sprites.size() > kSkinMaxSprites) {
    if (err)
      *err = "Sprite count exceeds maximum of 4";
    return false;
  }
  if (!IsValidSkinLayoutOverrides(spec.layout)) {
    if (err)
      *err = "Layout overrides failed validation";
    return false;
  }

  uint64_t total_pixels = 0;
  auto validate_bg = [&](const std::wstring& image, SkinBgMode mode,
                         SkinBgRepeat rx, SkinBgRepeat ry,
                         const SkinInsets& slice, const SkinInsets& padding,
                         const char* label) -> bool {
    if (image.empty())
      return true;
    if (!IsValidSkinAssetFilename(image)) {
      if (err)
        *err = std::string("Invalid ") + label + " filename";
      return false;
    }
    if ((mode != SkinBgMode::Stretch && mode != SkinBgMode::NineSlice) ||
        (rx != SkinBgRepeat::Stretch && rx != SkinBgRepeat::Tile) ||
        (ry != SkinBgRepeat::Stretch && ry != SkinBgRepeat::Tile)) {
      if (err)
        *err = std::string("Invalid ") + label + " mode or repeat";
      return false;
    }
    if (!IsValidSkinInsets(padding, kSkinPaddingMin, kSkinPaddingMax) ||
        !IsValidSkinInsets(slice, 0,
                           static_cast<int>(kSkinImageMaxDimension))) {
      if (err)
        *err = std::string(label) + " slice or padding out of bounds";
      return false;
    }
    const SkinDraftAsset* asset = FindAssetByFilename(draft, image);
    if (!asset || asset->width == 0 || asset->height == 0 ||
        asset->width > kSkinImageMaxDimension ||
        asset->height > kSkinImageMaxDimension ||
        static_cast<uint64_t>(asset->width) * asset->height >
            kSkinImageMaxPixels) {
      if (err)
        *err = std::string(label) +
               " asset missing or exceeds dimension limits";
      return false;
    }
    if (mode == SkinBgMode::NineSlice) {
      if (static_cast<int64_t>(slice.left) + slice.right >=
              static_cast<int64_t>(asset->width) ||
          static_cast<int64_t>(slice.top) + slice.bottom >=
              static_cast<int64_t>(asset->height)) {
        if (err)
          *err = "Nine-slice borders leave non-positive center";
        return false;
      }
    }
    total_pixels += static_cast<uint64_t>(asset->width) * asset->height;
    return true;
  };

  if (!validate_bg(spec.background_image, spec.background_mode,
                   spec.background_repeat_x, spec.background_repeat_y,
                   spec.background_slice, spec.background_padding,
                   "background")) {
    return false;
  }
  if (!validate_bg(spec.preedit_background.image, spec.preedit_background.mode,
                   spec.preedit_background.repeat_x,
                   spec.preedit_background.repeat_y,
                   spec.preedit_background.slice,
                   spec.preedit_background.padding, "preedit_background")) {
    return false;
  }

  for (const auto& sp : spec.sprites) {
    if (!sp.has_image() || !IsValidSkinAssetFilename(sp.image)) {
      if (err)
        *err = "Invalid sprite filename";
      return false;
    }
    if (sp.offset_x < kSkinOffsetMin || sp.offset_x > kSkinOffsetMax ||
        sp.offset_y < kSkinOffsetMin || sp.offset_y > kSkinOffsetMax ||
        sp.scale_thousandths < kSkinScaleThousandthsMin ||
        sp.scale_thousandths > kSkinScaleThousandthsMax) {
      if (err)
        *err = "Sprite offset or scale out of bounds";
      return false;
    }
    const SkinDraftAsset* asset = FindAssetByFilename(draft, sp.image);
    if (!asset || asset->width == 0 || asset->height == 0 ||
        asset->width > kSkinImageMaxDimension ||
        asset->height > kSkinImageMaxDimension ||
        static_cast<uint64_t>(asset->width) * asset->height >
            kSkinImageMaxPixels) {
      if (err)
        *err = "Sprite asset missing or exceeds dimension limits";
      return false;
    }
    total_pixels += static_cast<uint64_t>(asset->width) * asset->height;
  }

  if (total_pixels > kSkinCombinedMaxPixels) {
    if (err)
      *err = "Combined background and sprite pixels exceed limit";
    return false;
  }
  return true;
}

std::string DetectLineEnding(const std::string& text) {
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\n') {
      if (i > 0 && text[i - 1] == '\r')
        return "\r\n";
      return "\n";
    }
  }
  return "\r\n";
}

bool SkinColorsEqual(const SkinColorOverrides& a, const SkinColorOverrides& b) {
  if (a.mask != b.mask)
    return false;
  for (size_t i = 0; i < kSkinColorCount; ++i) {
    if ((a.mask & (1u << i)) && a.colors[i] != b.colors[i])
      return false;
  }
  return true;
}

// Finds the exact end byte of the last actual token strictly inside a block
// mapping (excluding the enclosing YAML_MAPPING_END_EVENT mark, which libyaml
// places at the start of the next sibling key).
size_t BlockMappingLastContentEndByte(const std::vector<SkinYamlEvent>& events,
                                      const SkinYamlNode& map_node) {
  for (size_t i = 0; i < events.size(); ++i) {
    if (events[i].kind != SkinYamlEventKind::kMappingStart ||
        events[i].span.start_byte != map_node.span.start_byte) {
      continue;
    }
    int depth = 1;
    size_t best_end = 0;
    size_t end_idx = i;
    for (size_t j = i + 1; j < events.size(); ++j) {
      const auto k = events[j].kind;
      if (k == SkinYamlEventKind::kMappingStart ||
          k == SkinYamlEventKind::kSequenceStart) {
        ++depth;
      } else if (k == SkinYamlEventKind::kMappingEnd ||
                 k == SkinYamlEventKind::kSequenceEnd) {
        --depth;
        if (depth == 0) {
          end_idx = j;
          break;
        }
      }
      if (events[j].span.end_byte > events[j].span.start_byte) {
        best_end = (std::max)(best_end, events[j].span.end_byte);
      }
    }
    if (end_idx > i &&
        events[end_idx].span.end_byte == map_node.span.end_byte &&
        best_end > 0) {
      return best_end;
    }
  }
  // Fallback: recurse over children only (never node.span.end_byte for block
  // mappings).
  size_t best = map_node.span.start_byte;
  for (const auto& kv : map_node.map) {
    if (kv.second.kind == SkinYamlNode::Kind::kMapping && !kv.second.is_flow) {
      best = (std::max)(best, BlockMappingLastContentEndByte(events, kv.second));
    } else if (kv.second.span.end_byte > kv.second.span.start_byte) {
      best = (std::max)(best, kv.second.span.end_byte);
    }
  }
  return best;
}

// For an implicit empty scalar value (start_byte == end_byte, e.g. "style:\n  other: 1"),
// libyaml places the null scalar mark at the next sibling ("other"). Locate
// the preceding key scalar event so insertion anchors right after "style:\n".
size_t NullValueAnchorEndByte(const std::vector<SkinYamlEvent>& events,
                              const SkinYamlNode& null_node,
                              const std::string& expected_key) {
  if (null_node.span.end_byte > null_node.span.start_byte) {
    return null_node.span.end_byte;
  }
  for (size_t i = 1; i < events.size(); ++i) {
    if (events[i].kind == SkinYamlEventKind::kScalar &&
        events[i].span.start_byte == null_node.span.start_byte &&
        events[i].span.end_byte == null_node.span.end_byte &&
        events[i - 1].kind == SkinYamlEventKind::kScalar &&
        events[i - 1].value == expected_key) {
      return events[i - 1].span.end_byte;
    }
  }
  return null_node.span.end_byte;
}

// Advances from a content end_byte to the end of its source line (past inline
// comments and trailing \r\n or \n). Sets *had_newline = true if line ended
// with a newline.
size_t AdvancePastLineEnd(const std::string& text,
                          size_t pos,
                          bool* had_newline) {
  if (had_newline)
    *had_newline = false;
  if (pos > text.size())
    pos = text.size();
  while (pos < text.size()) {
    if (text[pos] == '\n') {
      if (had_newline)
        *had_newline = true;
      return pos + 1;
    }
    ++pos;
  }
  return pos;
}

size_t FindMappingFirstKeyIndent(const std::string& text,
                                 const std::vector<SkinYamlEvent>& events,
                                 const SkinYamlNode& map_node,
                                 size_t fallback_indent) {
  // Locate the kMappingStart event matching map_node.span.start_byte and inspect
  // the immediately following kScalar key event's column.
  for (size_t i = 0; i + 1 < events.size(); ++i) {
    if (events[i].kind == SkinYamlEventKind::kMappingStart &&
        events[i].span.start_byte == map_node.span.start_byte) {
      if (events[i + 1].kind == SkinYamlEventKind::kScalar) {
        return events[i + 1].span.start_column;
      }
      break;
    }
  }
  (void)text;
  return fallback_indent;
}

bool ValidatePatchedCustomYamlSemantics(const std::string& patched,
                                        const std::string& expected_skin_id,
                                        RimeApi* rime_api,
                                        std::string* err) {
  SkinYamlLimits limits;
  limits.max_bytes = 256 * 1024;
  limits.max_depth = 16;
  limits.max_scalars = 4096;
  limits.reject_duplicate_keys = true;
  limits.reject_aliases = true;
  limits.reject_tags = false;
  limits.reject_merge_keys = true;
  limits.require_single_document = true;

  SkinYamlNode root;
  SkinYamlError yerr = SkinYamlError::kOk;
  if (!ParseSkinYamlDocument(patched, limits, &root, &yerr, err)) {
    return false;
  }
  if (root.kind != SkinYamlNode::Kind::kMapping) {
    if (err)
      *err = "Patched YAML root is not a mapping";
    return false;
  }
  const SkinYamlNode* patch = root.Find("patch");
  if (!patch || patch->kind != SkinYamlNode::Kind::kMapping) {
    if (err)
      *err = "Patched YAML missing patch mapping";
    return false;
  }

  const SkinYamlNode* slash = patch->Find("style/skin");
  const SkinYamlNode* style_map = patch->Find("style");
  const SkinYamlNode* nested =
      (style_map && style_map->kind == SkinYamlNode::Kind::kMapping)
          ? style_map->Find("skin")
          : nullptr;

  if (slash && nested) {
    if (err)
      *err = "Patched YAML has conflicting slash and nested style/skin keys";
    return false;
  }
  const SkinYamlNode* eff = slash ? slash : nested;
  if (!eff) {
    if (err)
      *err = "Patched YAML missing effective style/skin entry";
    return false;
  }
  const std::string actual =
      (eff->kind == SkinYamlNode::Kind::kNull) ? "" : eff->scalar;
  if (actual != expected_skin_id) {
    if (err)
      *err = "Patched YAML effective style/skin value mismatch";
    return false;
  }

  // Optional semantic verification through librime when available.
  if (rime_api && rime_api->config_init && rime_api->config_load_string &&
      rime_api->config_close && rime_api->config_get_string) {
    RimeConfig cfg = {nullptr};
    if (rime_api->config_init(&cfg)) {
      const Bool loaded = rime_api->config_load_string(&cfg, patched.c_str());
      bool sem_ok = false;
      if (loaded) {
        char buf[256] = {};
        const char* probe_key = slash ? "patch/style/skin" : "patch/style/skin";
        // In RimeConfig, quoted key "style/skin" is stored literally under
        // patch, whereas nested style/skin is traversed via patch/style/skin.
        if (nested) {
          if (rime_api->config_get_string(&cfg, probe_key, buf,
                                          sizeof(buf) - 1)) {
            sem_ok = (std::string(buf) == expected_skin_id);
          } else {
            sem_ok = expected_skin_id.empty();
          }
        } else {
          // Verify config_load_string parsed cleanly; literal slash key in
          // patch is evaluated by Rime's deployer patch step.
          sem_ok = true;
        }
      }
      rime_api->config_close(&cfg);
      if (!sem_ok) {
        if (err)
          *err = "Rime config_load_string rejected patched YAML";
        return false;
      }
    }
  }

  return true;
}

}  // namespace

uint64_t ComputeContentHash64(const std::string& bytes) {
  uint64_t h = kFnvBasis;
  for (unsigned char c : bytes) {
    h ^= c;
    h *= kFnvPrime;
  }
  return h == 0 ? 1ULL : h;
}

FileHashSnapshot ReadWeaselCustomYamlSnapshot(const fs::path& user_dir) {
  FileHashSnapshot snap;
  if (user_dir.empty()) {
    snap.state = FileHashState::kReadError;
    snap.error_detail = "User data directory is empty";
    return snap;
  }
  const fs::path target = user_dir / L"weasel.custom.yaml";
  bool existed = false;
  std::string bytes;
  std::string err;
  if (!ReadFileExact(target, &existed, &bytes, &err)) {
    snap.state = FileHashState::kReadError;
    snap.error_detail =
        err.empty() ? "Failed to read weasel.custom.yaml" : err;
    return snap;
  }
  if (!existed) {
    snap.state = FileHashState::kAbsent;
    snap.hash = 0;
    return snap;
  }
  snap.state = FileHashState::kPresent;
  snap.hash = ComputeContentHash64(bytes);
  return snap;
}

bool SerializeSkinDraftYaml(const SkinDraft& draft,
                            std::string* out_yaml,
                            std::string* error_detail) {
  if (!out_yaml)
    return false;
  out_yaml->clear();
  if (!IsValidSkinId(draft.skin_id)) {
    if (error_detail)
      *error_detail = "Invalid skin ID";
    return false;
  }

  std::string name_utf8;
  std::string author_utf8;
  if (!WideToUtf8Strict(draft.name, &name_utf8) ||
      !WideToUtf8Strict(draft.author, &author_utf8) ||
      CountCodePointsUtf8(name_utf8) > kSkinMetadataMaxChars ||
      CountCodePointsUtf8(author_utf8) > kSkinMetadataMaxChars) {
    if (error_detail)
      *error_detail = "Invalid or oversized skin metadata";
    return false;
  }

  if (!ValidateVariantDraft(draft, draft.light, error_detail))
    return false;
  const SkinVariantSpec& eff_dark =
      draft.has_dark_override ? draft.dark : draft.light;
  if (!ValidateVariantDraft(draft, eff_dark, error_detail))
    return false;

  std::ostringstream oss;
  oss << "version: 1\n";
  if (!name_utf8.empty())
    oss << "name: " << QuoteYamlDouble(name_utf8) << "\n";
  if (!author_utf8.empty())
    oss << "author: " << QuoteYamlDouble(author_utf8) << "\n";

  auto write_bg_fields = [&](const char* key, const std::wstring& image,
                             SkinBgMode mode, SkinBgRepeat rx, SkinBgRepeat ry,
                             const SkinInsets& slice, const SkinInsets& padding,
                             const char* indent) -> bool {
    if (image.empty())
      return true;
    std::string img_u8;
    if (!WideToUtf8Strict(image, &img_u8))
      return false;
    oss << indent << key << ":\n";
    oss << indent << "  image: " << QuoteYamlDouble(img_u8) << "\n";
    oss << indent << "  mode: " << BgModeName(mode) << "\n";
    if (rx != SkinBgRepeat::Stretch)
      oss << indent << "  repeat_x: " << BgRepeatName(rx) << "\n";
    if (ry != SkinBgRepeat::Stretch)
      oss << indent << "  repeat_y: " << BgRepeatName(ry) << "\n";
    oss << indent << "  slice: [" << slice.left << ", " << slice.top << ", "
        << slice.right << ", " << slice.bottom << "]\n";
    oss << indent << "  padding: [" << padding.left << ", " << padding.top
        << ", " << padding.right << ", " << padding.bottom << "]\n";
    return true;
  };

  auto write_bg = [&](const SkinVariantSpec& s, const char* indent) -> bool {
    return write_bg_fields("background", s.background_image, s.background_mode,
                           s.background_repeat_x, s.background_repeat_y,
                           s.background_slice, s.background_padding, indent);
  };

  auto write_preedit_bg = [&](const SkinVariantSpec& s,
                              const char* indent) -> bool {
    return write_bg_fields("preedit_background", s.preedit_background.image,
                           s.preedit_background.mode,
                           s.preedit_background.repeat_x,
                           s.preedit_background.repeat_y,
                           s.preedit_background.slice,
                           s.preedit_background.padding, indent);
  };

  auto write_sprites = [&](const SkinVariantSpec& s,
                           const char* indent) -> bool {
    if (s.sprites.empty())
      return true;
    if (s.sprites.size() == 1) {
      const auto& sp = s.sprites[0];
      std::string img_u8;
      if (!WideToUtf8Strict(sp.image, &img_u8))
        return false;
      oss << indent << "sprite:\n";
      oss << indent << "  image: " << QuoteYamlDouble(img_u8) << "\n";
      oss << indent << "  anchor: " << AnchorName(sp.anchor) << "\n";
      oss << indent << "  pivot: " << AnchorName(sp.pivot) << "\n";
      oss << indent << "  offset: [" << sp.offset_x << ", " << sp.offset_y
          << "]\n";
      oss << indent
          << "  scale: " << FormatScaleThousandths(sp.scale_thousandths)
          << "\n";
      oss << indent << "  z_order: " << ZOrderName(sp.z_order) << "\n";
      return true;
    }
    oss << indent << "sprites:\n";
    for (const auto& sp : s.sprites) {
      std::string img_u8;
      if (!WideToUtf8Strict(sp.image, &img_u8))
        return false;
      oss << indent << "  - image: " << QuoteYamlDouble(img_u8) << "\n";
      oss << indent << "    anchor: " << AnchorName(sp.anchor) << "\n";
      oss << indent << "    pivot: " << AnchorName(sp.pivot) << "\n";
      oss << indent << "    offset: [" << sp.offset_x << ", " << sp.offset_y
          << "]\n";
      oss << indent
          << "    scale: " << FormatScaleThousandths(sp.scale_thousandths)
          << "\n";
      oss << indent << "    z_order: " << ZOrderName(sp.z_order) << "\n";
    }
    return true;
  };

  auto write_layout = [&](const SkinVariantSpec& s,
                          const char* indent) -> bool {
    const auto& l = s.layout;
    if (!l.has_any())
      return true;
    oss << indent << "layout:\n";
    if (l.has(kSkinLayoutInlinePreedit))
      oss << indent << "  inline_preedit: "
          << (l.inline_preedit ? "true" : "false") << "\n";
    if (l.has(kSkinLayoutHorizontal))
      oss << indent << "  horizontal: " << (l.horizontal ? "true" : "false")
          << "\n";
    if (l.has(kSkinLayoutSpacing))
      oss << indent << "  spacing: " << l.spacing << "\n";
    if (l.has(kSkinLayoutCandidateSpacing))
      oss << indent << "  candidate_spacing: " << l.candidate_spacing << "\n";
    if (l.has(kSkinLayoutHiliteSpacing))
      oss << indent << "  hilite_spacing: " << l.hilite_spacing << "\n";
    if (l.has(kSkinLayoutMarginX))
      oss << indent << "  margin_x: " << l.margin_x << "\n";
    if (l.has(kSkinLayoutMarginY))
      oss << indent << "  margin_y: " << l.margin_y << "\n";
    if (l.has(kSkinLayoutHilitePaddingX))
      oss << indent << "  hilite_padding_x: " << l.hilite_padding_x << "\n";
    if (l.has(kSkinLayoutHilitePaddingY))
      oss << indent << "  hilite_padding_y: " << l.hilite_padding_y << "\n";
    if (l.has(kSkinLayoutMinWidth))
      oss << indent << "  min_width: " << l.min_width << "\n";
    if (l.has(kSkinLayoutMinHeight))
      oss << indent << "  min_height: " << l.min_height << "\n";
    if (l.has(kSkinLayoutBorder))
      oss << indent << "  border: " << l.border << "\n";
    if (l.has(kSkinLayoutRoundCorner))
      oss << indent << "  round_corner: " << l.round_corner << "\n";
    if (l.has(kSkinLayoutRoundCornerEx))
      oss << indent << "  round_corner_ex: " << l.round_corner_ex << "\n";
    if (l.has(kSkinLayoutShadowRadius))
      oss << indent << "  shadow_radius: " << l.shadow_radius << "\n";
    if (l.has(kSkinLayoutFontFace)) {
      std::string u8;
      if (!WideToUtf8Strict(l.font_face, &u8))
        return false;
      oss << indent << "  font_face: " << QuoteYamlDouble(u8) << "\n";
    }
    if (l.has(kSkinLayoutFontPoint))
      oss << indent << "  font_point: " << l.font_point << "\n";
    if (l.has(kSkinLayoutLabelFormat)) {
      std::string u8;
      if (!WideToUtf8Strict(l.label_format, &u8))
        return false;
      oss << indent << "  label_format: " << QuoteYamlDouble(u8) << "\n";
    }
    if (l.has(kSkinLayoutSeparatorColor))
      oss << indent << "  separator_color: "
          << QuoteYamlDouble(FormatHexColor8(l.separator_color)) << "\n";
    if (l.has(kSkinLayoutSeparatorLeft))
      oss << indent << "  separator_left: " << l.separator_left << "\n";
    if (l.has(kSkinLayoutSeparatorRight))
      oss << indent << "  separator_right: " << l.separator_right << "\n";
    if (l.rows.present) {
      const auto& pm = l.rows.preedit_margins;
      const auto& cm = l.rows.candidate_margins;
      oss << indent << "  rows:\n";
      oss << indent << "    preedit_margins: [" << pm.top << ", " << pm.bottom
          << ", " << pm.left << ", " << pm.right << "]\n";
      oss << indent << "    candidate_margins: [" << cm.top << ", " << cm.bottom
          << ", " << cm.left << ", " << cm.right << "]\n";
      oss << indent << "    font_size_px: " << l.rows.font_size_px << "\n";
    }
    return true;
  };

  auto write_colors = [&](const SkinVariantSpec& s, const char* indent) {
    if (s.colors.mask == 0)
      return;
    oss << indent << "colors:\n";
    oss << indent << "  color_format: abgr\n";
    const auto& keys = GetColorKeys();
    for (size_t i = 0; i < keys.size() && i < kSkinColorCount; ++i) {
      if (s.colors.mask & (1u << i)) {
        oss << indent << "  " << keys[i] << ": "
            << QuoteYamlDouble(FormatHexColor8(s.colors.colors[i])) << "\n";
      }
    }
  };

  if (!write_bg(draft.light, "") || !write_preedit_bg(draft.light, "") ||
      !write_sprites(draft.light, "")) {
    if (error_detail)
      *error_detail = "Failed to encode light variant filenames";
    return false;
  }
  write_colors(draft.light, "");
  if (!write_layout(draft.light, "")) {
    if (error_detail)
      *error_detail = "Failed to encode light variant layout";
    return false;
  }

  const bool emit_dark =
      draft.has_dark_override || (draft.dark != draft.light);
  if (emit_dark) {
    oss << "dark:\n";
    if (eff_dark.has_background()) {
      if (!write_bg(eff_dark, "  "))
        return false;
    } else if (draft.light.has_background()) {
      oss << "  background:\n    image: \"\"\n";
    }
    if (eff_dark.has_preedit_background()) {
      if (!write_preedit_bg(eff_dark, "  "))
        return false;
    } else if (draft.light.has_preedit_background()) {
      oss << "  preedit_background:\n    image: \"\"\n";
    }
    if (eff_dark.has_sprites()) {
      if (!write_sprites(eff_dark, "  "))
        return false;
    } else if (draft.light.has_sprites()) {
      oss << "  sprites: []\n";
    }
    write_colors(eff_dark, "  ");
    if (eff_dark.layout.has_any()) {
      if (!write_layout(eff_dark, "  "))
        return false;
    } else if (draft.light.layout.has_any()) {
      oss << "  layout: null\n";
    }
  }

  const std::string yaml = oss.str();
  SkinManifest verify;
  if (!ParseSkinManifestYaml(yaml, draft.skin_id, &verify, error_detail)) {
    return false;
  }
  *out_yaml = yaml;
  return true;
}

SkinPublishResult PublishSkin(const fs::path& user_dir,
                              const SkinDraft& draft,
                              const SkinStoreFaultInjector* faults) {
  SkinPublishResult res;
  res.skin_id = draft.skin_id;

  if (user_dir.empty() || !IsValidSkinId(draft.skin_id)) {
    res.status = SkinStoreStatus::kInvalidDraft;
    res.diagnostic = "Invalid user directory or skin ID";
    return res;
  }

  std::string yaml_text;
  if (!SerializeSkinDraftYaml(draft, &yaml_text, &res.diagnostic)) {
    res.status = SkinStoreStatus::kInvalidDraft;
    return res;
  }

  // Collect all referenced asset filenames.
  std::set<std::wstring> needed_assets;
  auto add_variant_assets = [&](const SkinVariantSpec& s) {
    if (s.has_background())
      needed_assets.insert(s.background_image);
    if (s.has_preedit_background())
      needed_assets.insert(s.preedit_background.image);
    for (const auto& sp : s.sprites) {
      if (sp.has_image())
        needed_assets.insert(sp.image);
    }
  };
  add_variant_assets(draft.light);
  if (draft.has_dark_override)
    add_variant_assets(draft.dark);

  const fs::path skins_dir = user_dir / L"skins";
  std::error_code ec;
  fs::create_directories(skins_dir, ec);
  if (ec) {
    res.status = SkinStoreStatus::kIoError;
    res.diagnostic = "Failed to create skins directory";
    return res;
  }
  const DWORD skins_attrs = GetFileAttributesW(skins_dir.c_str());
  if (skins_attrs == INVALID_FILE_ATTRIBUTES ||
      (skins_attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    res.status = SkinStoreStatus::kIoError;
    res.diagnostic = "Skins root directory is unsafe or inaccessible";
    return res;
  }

  const fs::path target_dir = skins_dir / AsciiToWide(draft.skin_id);
  const DWORD target_attrs = GetFileAttributesW(target_dir.c_str());

  if (draft.is_new_skin) {
    if (target_attrs != INVALID_FILE_ATTRIBUTES) {
      res.status = SkinStoreStatus::kConflict;
      res.diagnostic = "Target skin directory already exists";
      return res;
    }

    const fs::path staging_dir =
        skins_dir / (std::wstring(kSkinStagingDirPrefix) +
                     AsciiToWide(GenerateNewSkinId()));
    fs::create_directories(staging_dir, ec);
    if (ec) {
      res.status = SkinStoreStatus::kIoError;
      res.diagnostic = "Failed to create staging directory";
      return res;
    }

    if (faults && faults->fail_staging_write) {
      res.status = SkinStoreStatus::kIoError;
      res.diagnostic = "Injected staging write failure";
      return res;
    }

    for (const auto& fname : needed_assets) {
      const SkinDraftAsset* asset = FindAssetByFilename(draft, fname);
      if (!asset || asset->png_bytes.empty()) {
        res.status = SkinStoreStatus::kInvalidDraft;
        res.diagnostic = "Missing PNG bytes for new skin asset";
        return res;
      }
      if (!WriteAndFlushFile(staging_dir / fname, asset->png_bytes.data(),
                             asset->png_bytes.size(), &res.diagnostic)) {
        res.status = SkinStoreStatus::kIoError;
        return res;
      }
    }

    if (!WriteAndFlushFile(staging_dir / L"skin.yaml", yaml_text.data(),
                           yaml_text.size(), &res.diagnostic)) {
      res.status = SkinStoreStatus::kIoError;
      return res;
    }

    if (faults && faults->fail_manifest_replace) {
      res.status = SkinStoreStatus::kIoError;
      res.diagnostic = "Injected staging rename failure";
      return res;
    }

    // Bounded retry for transient AV/indexer directory locks after creating
    // files inside staging_dir (observed on TestSkinCore and TestStage9Core).
    bool moved = false;
    DWORD last_err = 0;
    for (int attempt = 0; attempt < 6; ++attempt) {
      if (MoveFileExW(staging_dir.c_str(), target_dir.c_str(), 0)) {
        moved = true;
        break;
      }
      last_err = GetLastError();
      if (last_err != ERROR_ACCESS_DENIED &&
          last_err != ERROR_SHARING_VIOLATION) {
        break;
      }
      if (attempt < 5) {
        Sleep(25);
      }
    }
    if (!moved) {
      res.status = SkinStoreStatus::kIoError;
      res.diagnostic =
          "Failed to atomically publish new skin directory (err=" +
          std::to_string(last_err) + ")";
      return res;
    }
  } else {
    if (target_attrs == INVALID_FILE_ATTRIBUTES ||
        (target_attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (target_attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
      res.status = SkinStoreStatus::kConflict;
      res.diagnostic = "Target user skin directory is missing or unsafe";
      return res;
    }

    // Verify expected_saved_revision matches current on-disk revision!
    const uint64_t current_rev =
        ComputeSavedSkinRevision(user_dir, draft.skin_id);
    if (current_rev == 0 || current_rev != draft.expected_saved_revision) {
      res.status = SkinStoreStatus::kConflict;
      res.diagnostic =
          "Skin was modified externally since draft was opened";
      return res;
    }

    // Write any new assets as immutable files before updating skin.yaml.
    // Never blindly skip writing just because a filename exists on disk:
    // verify exact byte equality before skipping, and fail loudly on collision.
    for (const auto& fname : needed_assets) {
      const SkinDraftAsset* asset = FindAssetByFilename(draft, fname);
      if (!asset || asset->png_bytes.empty()) {
        res.status = SkinStoreStatus::kInvalidDraft;
        res.diagnostic = "Missing PNG bytes for referenced asset";
        return res;
      }
      const fs::path dst_asset = target_dir / fname;
      if (GetFileAttributesW(dst_asset.c_str()) != INVALID_FILE_ATTRIBUTES) {
        bool existing_ok = false;
        std::string existing_bytes;
        std::string read_err;
        if (!ReadFileExact(dst_asset, &existing_ok, &existing_bytes, &read_err,
                           kSkinImageMaxFileBytes) ||
            !existing_ok) {
          res.status = SkinStoreStatus::kIoError;
          res.diagnostic =
              read_err.empty() ? "Existing asset file is unreadable" : read_err;
          return res;
        }
        const bool identical =
            existing_bytes.size() == asset->png_bytes.size() &&
            std::memcmp(existing_bytes.data(), asset->png_bytes.data(),
                        existing_bytes.size()) == 0;
        if (identical) {
          continue;
        }
        res.status = SkinStoreStatus::kConflict;
        res.diagnostic =
            "Asset filename collision with differing on-disk content";
        return res;
      }
      if (faults && faults->fail_staging_write) {
        res.status = SkinStoreStatus::kIoError;
        res.diagnostic = "Injected asset write failure";
        return res;
      }
      const fs::path tmp_asset =
          target_dir /
          (L".hare.asset.tmp." + AsciiToWide(GenerateNewSkinId()));
      if (!WriteAndFlushFile(tmp_asset, asset->png_bytes.data(),
                             asset->png_bytes.size(), &res.diagnostic)) {
        res.status = SkinStoreStatus::kIoError;
        return res;
      }
      if (!MoveFileExW(tmp_asset.c_str(), dst_asset.c_str(),
                       MOVEFILE_WRITE_THROUGH)) {
        res.status = SkinStoreStatus::kIoError;
        res.diagnostic = "Failed to publish new asset file";
        return res;
      }
    }

    // Write pending manifest, flush, re-validate from disk, and atomically
    // replace skin.yaml with recoverable backup.
    const fs::path pending_manifest =
        target_dir /
        (L".hare.skin.yaml.tmp." + AsciiToWide(GenerateNewSkinId()));
    if (!WriteAndFlushFile(pending_manifest, yaml_text.data(), yaml_text.size(),
                           &res.diagnostic)) {
      res.status = SkinStoreStatus::kIoError;
      return res;
    }

    // Re-read pending manifest to verify integrity before swapping.
    bool pending_existed = false;
    std::string pending_verify;
    SkinManifest check_m;
    if (!ReadFileExact(pending_manifest, &pending_existed, &pending_verify,
                       &res.diagnostic) ||
        !pending_existed ||
        !ParseSkinManifestYaml(pending_verify, draft.skin_id, &check_m,
                               &res.diagnostic)) {
      res.status = SkinStoreStatus::kValidationFailed;
      return res;
    }

    if (faults && faults->fail_manifest_replace) {
      res.status = SkinStoreStatus::kIoError;
      res.diagnostic = "Injected manifest replacement failure";
      return res;
    }

    const fs::path target_manifest = target_dir / L"skin.yaml";
    const fs::path backup_manifest =
        target_dir / (L".hare.skin.yaml.bak." + MakeTimestampSuffix());
    if (!ReplaceFileW(target_manifest.c_str(), pending_manifest.c_str(),
                      backup_manifest.c_str(), REPLACEFILE_WRITE_THROUGH,
                      nullptr, nullptr)) {
      res.status = SkinStoreStatus::kIoError;
      res.diagnostic = "ReplaceFileW failed when replacing skin.yaml";
      return res;
    }
  }

  res.saved_revision =
      ComputeSavedSkinRevision(user_dir, draft.skin_id, &res.diagnostic);
  if (res.saved_revision == 0) {
    res.status = SkinStoreStatus::kValidationFailed;
    return res;
  }
  res.status = SkinStoreStatus::kOk;
  return res;
}

YamlPatchResult PatchWeaselCustomYamlText(const std::string& original_utf8,
                                          const std::string& target_skin_id,
                                          RimeApi* rime_api) {
  YamlPatchResult res;
  if (!target_skin_id.empty() && !IsValidSkinId(target_skin_id)) {
    res.status = SkinStoreStatus::kInvalidDraft;
    res.diagnostic = "Target skin ID is invalid";
    return res;
  }

  const std::string eol = DetectLineEnding(original_utf8);
  const std::string quoted_val = QuoteYamlDouble(target_skin_id);

  // Validate UTF-8 and inspect events with exact byte offsets.
  SkinYamlLimits limits;
  limits.max_bytes = 256 * 1024;
  limits.max_depth = 16;
  limits.max_scalars = 4096;
  limits.reject_duplicate_keys = true;
  limits.reject_aliases = true;
  limits.reject_tags = false;
  limits.reject_merge_keys = true;
  limits.require_single_document = true;

  std::vector<SkinYamlEvent> events;
  SkinYamlError yerr = SkinYamlError::kOk;
  std::string ydetail;
  if (!InspectYamlEvents(original_utf8, limits, &events, &yerr, &ydetail)) {
    res.status = SkinStoreStatus::kUnsupportedYaml;
    res.diagnostic = ydetail;
    return res;
  }

  SkinYamlNode root;
  const bool parsed_doc =
      ParseSkinYamlDocument(original_utf8, limits, &root, &yerr, &ydetail);

  std::string out = original_utf8;

  if (!parsed_doc && yerr == SkinYamlError::kEmptyDocument) {
    // Absent file, empty file, or comments-only file: preserve BOM & comments
    // and append a clean patch block.
    if (!out.empty() && out.back() != '\n') {
      out.append(eol);
    }
    out.append("patch:");
    out.append(eol);
    out.append("  \"style/skin\": ");
    out.append(quoted_val);
    out.append(eol);
  } else if (!parsed_doc) {
    res.status = SkinStoreStatus::kUnsupportedYaml;
    res.diagnostic = ydetail;
    return res;
  } else if (root.kind == SkinYamlNode::Kind::kNull) {
    if (!out.empty() && out.back() != '\n') {
      out.append(eol);
    }
    out.append("patch:");
    out.append(eol);
    out.append("  \"style/skin\": ");
    out.append(quoted_val);
    out.append(eol);
  } else if (root.kind != SkinYamlNode::Kind::kMapping) {
    res.status = SkinStoreStatus::kUnsupportedYaml;
    res.diagnostic = "weasel.custom.yaml root must be a YAML mapping";
    return res;
  } else {
    const SkinYamlNode* patch = root.Find("patch");
    if (!patch) {
      // Root mapping exists without a "patch" key.
      if (root.is_flow) {
        if (root.span.end_byte == 0 || out[root.span.end_byte - 1] != '}') {
          res.status = SkinStoreStatus::kUnsupportedYaml;
          res.diagnostic = "Malformed flow mapping root";
          return res;
        }
        const std::string insertion =
            (root.map.empty() ? "" : ", ") +
            std::string("patch: {\"style/skin\": ") + quoted_val + "}";
        out.insert(root.span.end_byte - 1, insertion);
      } else {
        bool had_nl = false;
        const size_t ins = AdvancePastLineEnd(
            out, BlockMappingLastContentEndByte(events, root), &had_nl);
        std::string block;
        if (!had_nl && ins > 0)
          block.append(eol);
        block.append("patch:");
        block.append(eol);
        block.append("  \"style/skin\": ");
        block.append(quoted_val);
        block.append(eol);
        out.insert(ins, block);
      }
    } else if (patch->kind == SkinYamlNode::Kind::kNull) {
      // Empty "patch:" entry.
      if (root.is_flow) {
        const std::string rep = "{\"style/skin\": " + quoted_val + "}";
        if (patch->span.start_byte == patch->span.end_byte &&
            patch->span.start_byte > 0 &&
            out[patch->span.start_byte - 1] == ':') {
          out.insert(patch->span.start_byte, " " + rep);
        } else {
          out.replace(patch->span.start_byte,
                      patch->span.end_byte - patch->span.start_byte, rep);
        }
      } else {
        size_t anchor_end = NullValueAnchorEndByte(events, *patch, "patch");
        if (patch->span.end_byte > patch->span.start_byte) {
          out.erase(patch->span.start_byte,
                    patch->span.end_byte - patch->span.start_byte);
          anchor_end = patch->span.start_byte;
        }
        bool had_nl = false;
        const size_t ins = AdvancePastLineEnd(out, anchor_end, &had_nl);
        std::string block;
        if (!had_nl)
          block.append(eol);
        block.append("  \"style/skin\": ");
        block.append(quoted_val);
        block.append(eol);
        out.insert(ins, block);
      }
    } else if (patch->kind != SkinYamlNode::Kind::kMapping) {
      res.status = SkinStoreStatus::kUnsupportedYaml;
      res.diagnostic = "patch must be a YAML mapping";
      return res;
    } else {
      const SkinYamlNode* slash = patch->Find("style/skin");
      const SkinYamlNode* style_node = patch->Find("style");
      const SkinYamlNode* nested_skin = nullptr;

      if (style_node) {
        if (style_node->kind == SkinYamlNode::Kind::kMapping) {
          nested_skin = style_node->Find("skin");
        } else if (style_node->kind != SkinYamlNode::Kind::kNull) {
          res.status = SkinStoreStatus::kUnsupportedYaml;
          res.diagnostic = "patch/style is not a mapping";
          return res;
        }
      }

      if (slash && nested_skin) {
        res.status = SkinStoreStatus::kUnsupportedYaml;
        res.diagnostic =
            "Conflicting slash-path and nested style/skin definitions";
        return res;
      }

      auto replace_scalar_node = [&](const SkinYamlNode& target) -> bool {
        if (target.kind != SkinYamlNode::Kind::kScalar &&
            target.kind != SkinYamlNode::Kind::kNull) {
          res.status = SkinStoreStatus::kUnsupportedYaml;
          res.diagnostic = "Existing style/skin value is not a scalar";
          return false;
        }
        const size_t s = target.span.start_byte;
        const size_t e = target.span.end_byte;
        if (s > e || e > out.size()) {
          res.status = SkinStoreStatus::kUnsupportedYaml;
          res.diagnostic = "Invalid YAML scalar span";
          return false;
        }
        if (s == e && s > 0 && out[s - 1] == ':') {
          out.insert(s, " " + quoted_val);
        } else {
          out.replace(s, e - s, quoted_val);
        }
        return true;
      };

      if (slash) {
        if (!replace_scalar_node(*slash))
          return res;
      } else if (nested_skin) {
        if (!replace_scalar_node(*nested_skin))
          return res;
      } else if (style_node &&
                 style_node->kind == SkinYamlNode::Kind::kMapping) {
        // Existing nested style: mapping without skin -> insert inside style:
        // so we never create conflicting nested and slash-path entries.
        if (style_node->is_flow) {
          if (style_node->span.end_byte == 0 ||
              out[style_node->span.end_byte - 1] != '}') {
            res.status = SkinStoreStatus::kUnsupportedYaml;
            res.diagnostic = "Malformed flow style mapping";
            return res;
          }
          const std::string ins_txt =
              (style_node->map.empty() ? "" : ", ") +
              std::string("skin: ") + quoted_val;
          out.insert(style_node->span.end_byte - 1, ins_txt);
        } else {
          const size_t indent =
              FindMappingFirstKeyIndent(out, events, *style_node, 4);
          bool had_nl = false;
          const size_t ins = AdvancePastLineEnd(
              out, BlockMappingLastContentEndByte(events, *style_node),
              &had_nl);
          std::string line;
          if (!had_nl && ins > 0)
            line.append(eol);
          line.append(indent, ' ');
          line.append("skin: ");
          line.append(quoted_val);
          line.append(eol);
          out.insert(ins, line);
        }
      } else if (style_node && style_node->kind == SkinYamlNode::Kind::kNull) {
        // Empty nested style: entry -> populate nested skin under it.
        if (patch->is_flow) {
          const std::string rep = "{skin: " + quoted_val + "}";
          if (style_node->span.start_byte == style_node->span.end_byte &&
              style_node->span.start_byte > 0 &&
              out[style_node->span.start_byte - 1] == ':') {
            out.insert(style_node->span.start_byte, " " + rep);
          } else {
            out.replace(style_node->span.start_byte,
                        style_node->span.end_byte - style_node->span.start_byte,
                        rep);
          }
        } else {
          const size_t patch_indent =
              FindMappingFirstKeyIndent(out, events, *patch, 2);
          size_t anchor_end =
              NullValueAnchorEndByte(events, *style_node, "style");
          if (style_node->span.end_byte > style_node->span.start_byte) {
            out.erase(style_node->span.start_byte,
                      style_node->span.end_byte - style_node->span.start_byte);
            anchor_end = style_node->span.start_byte;
          }
          bool had_nl = false;
          const size_t ins = AdvancePastLineEnd(out, anchor_end, &had_nl);
          std::string line;
          if (!had_nl)
            line.append(eol);
          line.append(patch_indent + 2, ' ');
          line.append("skin: ");
          line.append(quoted_val);
          line.append(eol);
          out.insert(ins, line);
        }
      } else {
        // Insert "style/skin" directly into patch mapping.
        if (patch->is_flow) {
          if (patch->span.end_byte == 0 ||
              out[patch->span.end_byte - 1] != '}') {
            res.status = SkinStoreStatus::kUnsupportedYaml;
            res.diagnostic = "Malformed flow patch mapping";
            return res;
          }
          const std::string ins_txt =
              (patch->map.empty() ? "" : ", ") +
              std::string("\"style/skin\": ") + quoted_val;
          out.insert(patch->span.end_byte - 1, ins_txt);
        } else {
          const size_t indent =
              FindMappingFirstKeyIndent(out, events, *patch, 2);
          bool had_nl = false;
          const size_t ins = AdvancePastLineEnd(
              out, BlockMappingLastContentEndByte(events, *patch), &had_nl);
          std::string line;
          if (!had_nl && ins > 0)
            line.append(eol);
          line.append(indent, ' ');
          line.append("\"style/skin\": ");
          line.append(quoted_val);
          line.append(eol);
          out.insert(ins, line);
        }
      }
    }
  }

  std::string verify_err;
  if (!ValidatePatchedCustomYamlSemantics(out, target_skin_id, rime_api,
                                          &verify_err)) {
    res.status = SkinStoreStatus::kValidationFailed;
    res.diagnostic = verify_err;
    return res;
  }

  res.status = SkinStoreStatus::kOk;
  res.patched_yaml = std::move(out);
  return res;
}

CustomYamlCommitResult CommitWeaselCustomYamlSkin(
    const fs::path& user_dir,
    const std::string& target_skin_id,
    const FileHashSnapshot& expected_snapshot,
    RimeApi* rime_api,
    const SkinStoreFaultInjector* faults) {
  CustomYamlCommitResult res;
  if (user_dir.empty()) {
    res.status = SkinStoreStatus::kIoError;
    res.diagnostic = "User data directory is empty";
    return res;
  }

  if (expected_snapshot.state == FileHashState::kReadError) {
    res.status = SkinStoreStatus::kIoError;
    res.diagnostic =
        expected_snapshot.error_detail.empty()
            ? "Refusing commit: prior weasel.custom.yaml snapshot had read error"
            : expected_snapshot.error_detail;
    return res;
  }
  if (expected_snapshot.state == FileHashState::kPresent &&
      expected_snapshot.hash == 0) {
    res.status = SkinStoreStatus::kInvalidDraft;
    res.diagnostic = "Invalid present snapshot with zero hash";
    return res;
  }

  std::error_code ec;
  fs::create_directories(user_dir, ec);
  if (ec) {
    res.status = SkinStoreStatus::kIoError;
    res.diagnostic = "Failed to ensure user data directory exists";
    return res;
  }

  res.target_path = user_dir / L"weasel.custom.yaml";
  std::string original;
  if (!ReadFileExact(res.target_path, &res.target_existed_before, &original,
                     &res.diagnostic)) {
    res.status = SkinStoreStatus::kIoError;
    return res;
  }

  auto matches_expected = [&](bool existed, uint64_t hash) -> bool {
    if (expected_snapshot.state == FileHashState::kAbsent) {
      return !existed;
    }
    return existed && hash == expected_snapshot.hash;
  };

  if (!matches_expected(res.target_existed_before,
                        res.target_existed_before
                            ? ComputeContentHash64(original)
                            : 0ULL)) {
    res.status = SkinStoreStatus::kConflict;
    res.diagnostic =
        "weasel.custom.yaml was modified or created externally before commit";
    return res;
  }

  const YamlPatchResult patched =
      PatchWeaselCustomYamlText(original, target_skin_id, rime_api);
  if (patched.status != SkinStoreStatus::kOk) {
    res.status = patched.status;
    res.diagnostic = patched.diagnostic;
    return res;
  }

  // Create timestamped recoverable backup before modifying target.
  if (res.target_existed_before) {
    if (faults && faults->fail_backup_create) {
      res.status = SkinStoreStatus::kIoError;
      res.diagnostic = "Injected backup creation failure";
      return res;
    }
    res.backup_path =
        user_dir / (L"weasel.custom.yaml.hare.bak." + MakeTimestampSuffix());
    if (!WriteAndFlushFile(res.backup_path, original.data(), original.size(),
                           &res.diagnostic)) {
      res.backup_path.clear();
      res.status = SkinStoreStatus::kIoError;
      return res;
    }
  }

  const fs::path pending =
      user_dir /
      (L".hare.weasel.custom.yaml.tmp." + AsciiToWide(GenerateNewSkinId()));
  if (!WriteAndFlushFile(pending, patched.patched_yaml.data(),
                         patched.patched_yaml.size(), &res.diagnostic)) {
    res.status = SkinStoreStatus::kIoError;
    return res;
  }
  EnsureNewerIntegerSecondThanBuild(pending,
                                    user_dir / L"build" / L"weasel.yaml");

  if (faults && faults->before_custom_yaml_replace) {
    faults->before_custom_yaml_replace();
  }

  // Re-read and re-verify target state/hash immediately before atomic replace
  // so concurrent external edits (or unexpected file creation) are never
  // clobbered.
  const FileHashSnapshot pre_replace = ReadWeaselCustomYamlSnapshot(user_dir);
  if (pre_replace.state == FileHashState::kReadError) {
    res.status = SkinStoreStatus::kIoError;
    res.diagnostic = pre_replace.error_detail.empty()
                         ? "weasel.custom.yaml became unreadable before replace"
                         : pre_replace.error_detail;
    return res;
  }
  if (!matches_expected(pre_replace.state == FileHashState::kPresent,
                        pre_replace.hash)) {
    res.status = SkinStoreStatus::kConflict;
    res.diagnostic =
        "weasel.custom.yaml changed concurrently before atomic replace";
    return res;
  }

  if (faults && faults->fail_custom_yaml_replace) {
    res.status = SkinStoreStatus::kIoError;
    res.diagnostic = "Injected atomic replace failure";
    return res;
  }

  if (faults && faults->before_custom_yaml_move) {
    faults->before_custom_yaml_move();
  }

  // When expected_snapshot is kAbsent, omit MOVEFILE_REPLACE_EXISTING so a
  // concurrent file creation fails atomically at the OS level instead of
  // overwriting the newly created file.
  const DWORD move_flags =
      (expected_snapshot.state == FileHashState::kAbsent)
          ? MOVEFILE_WRITE_THROUGH
          : (MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
  if (!MoveFileExW(pending.c_str(), res.target_path.c_str(), move_flags)) {
    const DWORD gle = GetLastError();
    if (expected_snapshot.state == FileHashState::kAbsent &&
        (gle == ERROR_ALREADY_EXISTS || gle == ERROR_FILE_EXISTS)) {
      RecycleTempFileBestEffort(pending);
      res.status = SkinStoreStatus::kConflict;
      res.diagnostic =
          "weasel.custom.yaml was created concurrently before atomic publish";
      return res;
    }
    res.status = SkinStoreStatus::kIoError;
    res.diagnostic = "Failed to atomically replace weasel.custom.yaml";
    return res;
  }

  res.new_file_hash = ComputeContentHash64(patched.patched_yaml);
  res.status = SkinStoreStatus::kOk;
  return res;
}

CustomYamlCommitResult RollbackWeaselCustomYaml(
    const CustomYamlCommitResult& commit,
    const SkinStoreFaultInjector* faults) {
  CustomYamlCommitResult res = commit;
  if (faults && faults->fail_rollback) {
    res.status = SkinStoreStatus::kRecoveryRequired;
    res.diagnostic =
        "Rollback failed; manual recovery required from backup file";
    return res;
  }

  // Verify the target file still matches the commit we wrote before
  // overwriting it with backup; never clobber concurrent user edits!
  if (commit.new_file_hash == 0) {
    res.status = SkinStoreStatus::kRecoveryRequired;
    res.diagnostic =
        "Missing commit hash; refusing to overwrite target during rollback";
    return res;
  }
  auto verify_target_unchanged = [&]() -> bool {
    const FileHashSnapshot current =
        ReadWeaselCustomYamlSnapshot(commit.target_path.parent_path());
    return current.state == FileHashState::kPresent &&
           current.hash == commit.new_file_hash;
  };
  if (!verify_target_unchanged()) {
    res.status = SkinStoreStatus::kRecoveryRequired;
    res.diagnostic =
        "weasel.custom.yaml was modified externally after commit; "
        "backup preserved and rollback aborted";
    return res;
  }

  if (commit.target_existed_before) {
    if (commit.backup_path.empty()) {
      res.status = SkinStoreStatus::kRecoveryRequired;
      res.diagnostic = "Backup path missing for rollback";
      return res;
    }
    bool bak_exists = false;
    std::string bak_bytes;
    if (!ReadFileExact(commit.backup_path, &bak_exists, &bak_bytes,
                       &res.diagnostic) ||
        !bak_exists) {
      res.status = SkinStoreStatus::kRecoveryRequired;
      res.diagnostic = "Backup file unreadable during rollback";
      return res;
    }
    const fs::path restore_tmp =
        commit.target_path.parent_path() /
        (L".hare.weasel.custom.yaml.restore." +
         AsciiToWide(GenerateNewSkinId()));
    if (!WriteAndFlushFile(restore_tmp, bak_bytes.data(), bak_bytes.size(),
                           &res.diagnostic)) {
      res.status = SkinStoreStatus::kRecoveryRequired;
      res.diagnostic =
          "Failed to stage rollback file from backup; backup preserved";
      return res;
    }
    EnsureNewerIntegerSecondThanBuild(
        restore_tmp,
        commit.target_path.parent_path() / L"build" / L"weasel.yaml");
    if (faults && faults->before_rollback_replace) {
      faults->before_rollback_replace();
    }
    // Re-verify target hash immediately before replacing target so concurrent
    // user edits arriving while staging restore_tmp are never clobbered.
    if (!verify_target_unchanged()) {
      RecycleTempFileBestEffort(restore_tmp);
      res.status = SkinStoreStatus::kRecoveryRequired;
      res.diagnostic =
          "weasel.custom.yaml changed externally immediately before rollback "
          "replace; backup preserved";
      return res;
    }
    if (!MoveFileExW(restore_tmp.c_str(), commit.target_path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
      RecycleTempFileBestEffort(restore_tmp);
      res.status = SkinStoreStatus::kRecoveryRequired;
      res.diagnostic =
          "Failed to restore weasel.custom.yaml from backup; backup preserved";
      return res;
    }
    res.new_file_hash = ComputeContentHash64(bak_bytes);
    res.status = SkinStoreStatus::kOk;
    return res;
  }

  // If the file did not exist before commit, write empty valid YAML back rather
  // than deleting, or clear the active skin cleanly.
  const std::string empty;
  const fs::path restore_tmp =
      commit.target_path.parent_path() /
      (L".hare.weasel.custom.yaml.restore." + AsciiToWide(GenerateNewSkinId()));
  if (!WriteAndFlushFile(restore_tmp, empty.data(), 0, &res.diagnostic)) {
    res.status = SkinStoreStatus::kRecoveryRequired;
    res.diagnostic = "Failed to stage empty revert file";
    return res;
  }
  EnsureNewerIntegerSecondThanBuild(
      restore_tmp,
      commit.target_path.parent_path() / L"build" / L"weasel.yaml");
  if (faults && faults->before_rollback_replace) {
    faults->before_rollback_replace();
  }
  if (!verify_target_unchanged()) {
    RecycleTempFileBestEffort(restore_tmp);
    res.status = SkinStoreStatus::kRecoveryRequired;
    res.diagnostic =
        "weasel.custom.yaml changed externally immediately before rollback "
        "replace; revert aborted";
    return res;
  }
  if (!MoveFileExW(restore_tmp.c_str(), commit.target_path.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    RecycleTempFileBestEffort(restore_tmp);
    res.status = SkinStoreStatus::kRecoveryRequired;
    res.diagnostic = "Failed to revert newly created weasel.custom.yaml";
    return res;
  }
  res.new_file_hash = ComputeContentHash64(empty);
  res.status = SkinStoreStatus::kOk;
  return res;
}

namespace {

bool VerifyDeployedWeaselSkin(RimeApi* rime_api,
                              const std::string& expected_skin_id,
                              std::string* error_detail) {
  if (!rime_api || !rime_api->config_open || !rime_api->config_close ||
      !rime_api->config_get_string) {
    if (error_detail)
      *error_detail = "Rime config verification API unavailable";
    return false;
  }

  RimeConfig cfg = {nullptr};
  if (!rime_api->config_open("weasel", &cfg)) {
    if (error_detail)
      *error_detail = "Failed to open deployed weasel.yaml for verification";
    return false;
  }

  char value_buf[256] = {};
  std::string actual;
  if (rime_api->config_get_string(&cfg, "style/skin", value_buf,
                                  sizeof(value_buf))) {
    actual = value_buf;
  }
  rime_api->config_close(&cfg);

  if (actual != expected_skin_id) {
    if (error_detail) {
      *error_detail = "Deployed weasel.yaml style/skin mismatch (expected '" +
                      expected_skin_id + "', got '" + actual + "')";
    }
    return false;
  }
  return true;
}

SkinDeployStatus MapStoreFailure(SkinStoreStatus st) {
  switch (st) {
    case SkinStoreStatus::kConflict:
      return SkinDeployStatus::kConflict;
    case SkinStoreStatus::kUnsupportedYaml:
      return SkinDeployStatus::kUnsupportedYaml;
    case SkinStoreStatus::kInvalidDraft:
      return SkinDeployStatus::kInvalidInput;
    case SkinStoreStatus::kRecoveryRequired:
      return SkinDeployStatus::kRecoveryRequired;
    default:
      return SkinDeployStatus::kDeployFailedRolledBack;
  }
}

}  // namespace

SkinDeployResult ExecuteSkinDeployTransaction(
    const std::filesystem::path& user_dir,
    const std::string& target_skin_id,
    const FileHashSnapshot& expected_custom_yaml,
    RimeApi* rime_api,
    const SkinDeployHooks& hooks,
    const SkinStoreFaultInjector* faults) {
  SkinDeployResult result;

  if (!target_skin_id.empty() && !IsValidSkinId(target_skin_id)) {
    result.status = SkinDeployStatus::kInvalidInput;
    result.diagnostic = "Invalid target skin ID";
    return result;
  }

  if (!rime_api || !rime_api->deploy_config_file) {
    result.status = SkinDeployStatus::kDeployFailedRolledBack;
    result.diagnostic = "Rime deployer API unavailable";
    return result;
  }

  const std::wstring mutex_name =
      hooks.mutex_name.empty() ? L"HareDeployerMutex" : hooks.mutex_name;
  HANDLE hMutex = CreateMutexW(nullptr, TRUE, mutex_name.c_str());
  if (!hMutex) {
    result.status = SkinDeployStatus::kBusy;
    result.diagnostic = "Failed to create deployer mutex";
    return result;
  }
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    CloseHandle(hMutex);
    result.status = SkinDeployStatus::kBusy;
    result.diagnostic = "Another deployment is currently in progress";
    return result;
  }

  bool maintenance_started = false;
  struct TransactionGuard {
    HANDLE& mutex_handle;
    bool& maint_started;
    const std::function<void()>& end_maint;
    ~TransactionGuard() {
      // Mutex MUST be released before ending maintenance mode so HareServer
      // can resume cleanly without colliding with a held deployer lock.
      if (mutex_handle) {
        CloseHandle(mutex_handle);
        mutex_handle = nullptr;
      }
      if (maint_started && end_maint) {
        end_maint();
      }
    }
  } guard{hMutex, maintenance_started, hooks.end_maintenance};

  if (hooks.start_maintenance) {
    maintenance_started = hooks.start_maintenance();
  }

  const CustomYamlCommitResult commit = CommitWeaselCustomYamlSkin(
      user_dir, target_skin_id, expected_custom_yaml, rime_api, faults);
  result.backup_path = commit.backup_path;
  if (commit.status != SkinStoreStatus::kOk) {
    result.status = MapStoreFailure(commit.status);
    result.diagnostic = commit.diagnostic;
    return result;
  }

  std::string deploy_err;
  bool deploy_ok =
      rime_api->deploy_config_file("weasel.yaml", "config_version") != 0;
  if (!deploy_ok) {
    deploy_err = "rime_api->deploy_config_file(\"weasel.yaml\") returned False";
  } else if (!VerifyDeployedWeaselSkin(rime_api, target_skin_id, &deploy_err)) {
    deploy_ok = false;
  }

  if (!deploy_ok) {
    const CustomYamlCommitResult rollback =
        RollbackWeaselCustomYaml(commit, faults);
    bool redeploy_ok = false;
    if (rollback.status == SkinStoreStatus::kOk) {
      redeploy_ok =
          rime_api->deploy_config_file("weasel.yaml", "config_version") != 0;
    }

    if (rollback.status != SkinStoreStatus::kOk || !redeploy_ok) {
      result.status = SkinDeployStatus::kRecoveryRequired;
      result.diagnostic =
          deploy_err + "; rollback failed (" +
          (rollback.status != SkinStoreStatus::kOk
               ? rollback.diagnostic
               : "redeploy after restore returned False") +
          ")";
    } else {
      result.status = SkinDeployStatus::kDeployFailedRolledBack;
      result.new_file_hash = rollback.new_file_hash;
      result.diagnostic = deploy_err + "; rolled back to previous config";
    }
    return result;
  }

  result.new_file_hash = commit.new_file_hash;
  result.status = maintenance_started ? SkinDeployStatus::kOk
                                      : SkinDeployStatus::kSavedPendingReload;
  return result;
}

}  // namespace weasel

namespace hare {

const wchar_t* MapSkinImportErrorCode(const std::string& ec) {
  if (ec == "invalid_archive" || ec == "corrupt_central_directory" ||
      ec == "missing_skin_ini" || ec == "invalid_skin_ini_encoding" ||
      ec == "extract_failed" || ec == "size_mismatch" ||
      ec == "encrypted_entry" || ec == "inconsistent_enclosing_dir") {
    return L"skin_import_invalid_archive";
  }
  if (ec == "unsafe_entry_path" || ec == "path_collision" ||
      ec == "symlink_entry" || ec == "embedded_nul" || ec == "unsafe_file" ||
      ec == "not_regular_file" || ec == "invalid_filename_encoding") {
    return L"skin_import_unsafe_path";
  }
  if (ec == "archive_size_invalid" || ec == "entry_count_invalid" ||
      ec == "entry_name_too_long" || ec == "entry_name_truncated" ||
      ec == "entry_too_large" || ec == "archive_expansion_too_large" ||
      ec == "aggregate_expansion_exceeded" || ec == "skin_ini_too_large" ||
      ec == "too_many_images" || ec == "image_dimensions_exceeded" ||
      ec == "size_out_of_range") {
    return L"skin_import_limit_exceeded";
  }
  if (ec == "no_images") {
    return L"skin_import_no_images";
  }
  if (ec == "unsupported_compression" || ec == "unsupported_image_format" ||
      ec == "animated_image_not_supported" || ec == "invalid_image" ||
      ec == "invalid_image_input") {
    return L"skin_import_unsupported_format";
  }
  return L"skin_import_invalid_archive";
}

const wchar_t* MapSkinDeployStatusCode(weasel::SkinDeployStatus status,
                                       bool is_clear,
                                       const wchar_t** out_level) {
  auto set_level = [&](const wchar_t* lvl) {
    if (out_level)
      *out_level = lvl;
  };
  switch (status) {
    case weasel::SkinDeployStatus::kOk:
      set_level(L"ok");
      return is_clear ? L"skin_cleared" : L"skin_applied";
    case weasel::SkinDeployStatus::kSavedPendingReload:
      set_level(L"warn");
      return L"skin_saved_pending_reload";
    case weasel::SkinDeployStatus::kBusy:
      set_level(L"error");
      return L"skin_busy";
    case weasel::SkinDeployStatus::kConflict:
      set_level(L"error");
      return L"skin_conflict";
    case weasel::SkinDeployStatus::kInvalidInput:
      set_level(L"error");
      return L"skin_invalid_draft";
    case weasel::SkinDeployStatus::kUnsupportedYaml:
      set_level(L"error");
      return L"skin_yaml_unsupported";
    case weasel::SkinDeployStatus::kRecoveryRequired:
      set_level(L"error");
      return L"skin_rollback_required";
    case weasel::SkinDeployStatus::kDeployFailedRolledBack:
    default:
      set_level(L"error");
      return L"skin_deploy_failed";
  }
}

weasel::Context MakeCanonicalSkinPreviewContext() {
  weasel::Context ctx;
  ctx.preedit = weasel::Text(L"\u7D2B\u6BEBpi fu\u2038");  // 紫毫pi fu‸
  weasel::TextAttribute attr(2, 7, weasel::HIGHLIGHTED);
  attr.range.cursor = 7;
  ctx.preedit.attributes.push_back(attr);
  ctx.cinfo.currentPage = 0;
  ctx.cinfo.totalPages = 2;
  ctx.cinfo.is_last_page = false;
  ctx.cinfo.highlighted = 0;
  ctx.cinfo.labels = {weasel::Text(L"1"), weasel::Text(L"2"),
                      weasel::Text(L"3"), weasel::Text(L"4"),
                      weasel::Text(L"5")};
  ctx.cinfo.candies = {
      weasel::Text(L"\u7D2B\u6BEB"),  // 紫毫
      weasel::Text(L"\u8BCD\u5E93"),  // 词库
      weasel::Text(L"\u76AE\u80A4"),  // 皮肤
      weasel::Text(L"\u6708\u5154"),  // 月兔
      weasel::Text(L"\u6E05\u98CE"),  // 清风
  };
  ctx.cinfo.comments = {weasel::Text(L"zi hao"), weasel::Text(L"ci ku"),
                        weasel::Text(L"pi fu"), weasel::Text(L"yue tu"),
                        weasel::Text(L"qing feng")};
  return ctx;
}

weasel::Status MakeCanonicalSkinPreviewStatus() {
  weasel::Status st;
  st.composing = true;
  st.ascii_mode = false;
  st.schema_name = L"\u6719\u6708\u62FC\u97F3";  // 朙月拼音
  st.schema_id = L"luna_pinyin";
  return st;
}

}  // namespace hare
