// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SkinCatalog.h"
#include "../WeaselUI/SkinPng.h"

#include <windows.h>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace weasel {
namespace {

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

constexpr uint64_t kFnvBasis = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime = 1099511628211ULL;

void FnvMix(uint64_t* h, const void* data, size_t len) {
  const auto* p = static_cast<const uint8_t*>(data);
  uint64_t v = *h;
  for (size_t i = 0; i < len; ++i) {
    v ^= p[i];
    v *= kFnvPrime;
  }
  *h = v;
}

template <typename T>
void FnvMixPod(uint64_t* h, const T& val) {
  FnvMix(h, &val, sizeof(T));
}

std::wstring AsciiToWide(const std::string& s) {
  std::wstring out;
  out.reserve(s.size());
  for (char c : s)
    out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
  return out;
}

bool WideToAscii(const std::wstring& w, std::string* out) {
  if (!out)
    return false;
  out->clear();
  out->reserve(w.size());
  for (wchar_t c : w) {
    if (c > 0x7F)
      return false;
    out->push_back(static_cast<char>(c));
  }
  return true;
}

bool StartsWithPrefix(const std::wstring& s, const wchar_t* prefix) {
  const size_t len = wcslen(prefix);
  return s.size() >= len && s.compare(0, len, prefix) == 0;
}

std::string FormatGuidHexLower(const GUID& g) {
  char buf[33] = {};
  std::snprintf(
      buf, sizeof(buf),
      "%08lx%04x%04x%02x%02x%02x%02x%02x%02x%02x%02x",
      static_cast<unsigned long>(g.Data1), static_cast<unsigned int>(g.Data2),
      static_cast<unsigned int>(g.Data3), static_cast<unsigned int>(g.Data4[0]),
      static_cast<unsigned int>(g.Data4[1]),
      static_cast<unsigned int>(g.Data4[2]),
      static_cast<unsigned int>(g.Data4[3]),
      static_cast<unsigned int>(g.Data4[4]),
      static_cast<unsigned int>(g.Data4[5]),
      static_cast<unsigned int>(g.Data4[6]),
      static_cast<unsigned int>(g.Data4[7]));
  return std::string(buf);
}

bool IsSupportedWicContainer(const GUID& container) {
  return IsEqualGUID(container, GUID_ContainerFormatPng) ||
         IsEqualGUID(container, GUID_ContainerFormatJpeg) ||
         IsEqualGUID(container, GUID_ContainerFormatBmp);
}

bool ValidateStaticImageBytesWic(const std::string& raw,
                                 uint32_t* out_w,
                                 uint32_t* out_h,
                                 std::string* out_code,
                                 std::string* out_err) {
  if (out_w)
    *out_w = 0;
  if (out_h)
    *out_h = 0;
  if (out_code)
    out_code->clear();
  if (out_err)
    out_err->clear();

  if (raw.empty() || raw.size() > kSkinImageMaxFileBytes) {
    if (out_code)
      *out_code = raw.empty() ? "missing_image" : "limit_exceeded";
    if (out_err)
      *out_err = "Image byte size out of allowed range";
    return false;
  }

  ComPtr<IWICImagingFactory> wic;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                              CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(wic.ReleaseAndGetAddressOf()))) ||
      !wic) {
    if (out_code)
      *out_code = "missing_image";
    if (out_err)
      *out_err = "WIC imaging factory unavailable";
    return false;
  }

  // Recognize PNG/APNG before static WIC frame_count != 1 checks.
  const auto* raw_ptr = reinterpret_cast<const uint8_t*>(raw.data());
  if (HasPngSignature(raw_ptr, raw.size())) {
    SkinPngLimits limits;
    SkinAnimation anim;
    std::string png_err;
    if (!DecodeSkinPng(raw_ptr, raw.size(), limits, wic.Get(), 0, nullptr,
                       &anim, &png_err)) {
      if (out_code) {
        *out_code =
            (png_err.find("limit") != std::string::npos ||
             png_err.find("budget") != std::string::npos ||
             png_err.find("exceed") != std::string::npos ||
             png_err.find("bounds") != std::string::npos)
                ? "limit_exceeded"
                : "missing_image";
      }
      if (out_err)
        *out_err = png_err;
      return false;
    }
    if (out_w)
      *out_w = anim.width;
    if (out_h)
      *out_h = anim.height;
    return true;
  }

  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapDecoder> decoder;
  if (FAILED(wic->CreateStream(stream.ReleaseAndGetAddressOf())) ||
      FAILED(stream->InitializeFromMemory(
          const_cast<BYTE*>(reinterpret_cast<const BYTE*>(raw.data())),
          static_cast<DWORD>(raw.size()))) ||
      FAILED(wic->CreateDecoderFromStream(
          stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
          decoder.ReleaseAndGetAddressOf())) ||
      !decoder) {
    if (out_code)
      *out_code = "missing_image";
    if (out_err)
      *out_err = "Image stream is corrupt or undecodable";
    return false;
  }

  GUID container = GUID_NULL;
  UINT frame_count = 0;
  if (FAILED(decoder->GetContainerFormat(&container)) ||
      !IsSupportedWicContainer(container)) {
    if (out_code)
      *out_code = "missing_image";
    if (out_err)
      *out_err = "Unsupported image container format";
    return false;
  }
  if (FAILED(decoder->GetFrameCount(&frame_count)) || frame_count != 1) {
    if (out_code)
      *out_code = "missing_image";
    if (out_err)
      *out_err = "Animated or multi-frame images are not supported";
    return false;
  }

  ComPtr<IWICBitmapFrameDecode> frame;
  UINT w = 0, h = 0;
  if (FAILED(decoder->GetFrame(0, frame.ReleaseAndGetAddressOf())) || !frame ||
      FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0) {
    if (out_code)
      *out_code = "missing_image";
    if (out_err)
      *out_err = "Failed to read image frame dimensions";
    return false;
  }
  if (w > kSkinImageMaxDimension || h > kSkinImageMaxDimension ||
      static_cast<uint64_t>(w) * static_cast<uint64_t>(h) >
          kSkinImageMaxPixels) {
    if (out_code)
      *out_code = "limit_exceeded";
    if (out_err)
      *out_err = "Image dimensions or pixel count exceed allowed limits";
    return false;
  }

  // Perform a real WIC format conversion and full pixel decode to catch
  // corrupt compressed payloads (e.g. truncated PNG IDAT) early.
  ComPtr<IWICFormatConverter> converter;
  if (FAILED(wic->CreateFormatConverter(converter.ReleaseAndGetAddressOf())) ||
      FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeMedianCut))) {
    if (out_code)
      *out_code = "missing_image";
    if (out_err)
      *out_err = "Failed to initialize WIC pixel format converter";
    return false;
  }
  const uint64_t stride = static_cast<uint64_t>(w) * 4ULL;
  const uint64_t total_bytes = stride * static_cast<uint64_t>(h);
  std::vector<uint8_t> probe(static_cast<size_t>(total_bytes));
  if (FAILED(converter->CopyPixels(nullptr, static_cast<UINT>(stride),
                                   static_cast<UINT>(probe.size()),
                                   probe.data()))) {
    if (out_code)
      *out_code = "missing_image";
    if (out_err)
      *out_err = "Image pixel data is corrupt or truncated";
    return false;
  }

  if (out_w)
    *out_w = w;
  if (out_h)
    *out_h = h;
  return true;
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

bool InspectSkinDirectory(const fs::path& root_dir,
                          SkinRootKind root_kind,
                          const std::string& skin_id,
                          const std::string& active_skin_id,
                          SkinCatalogEntry* out_entry,
                          SkinManifest* out_manifest = nullptr,
                          std::string* out_raw_yaml = nullptr) {
  SkinCatalogEntry entry;
  entry.skin_id = skin_id;
  entry.display_name = AsciiToWide(skin_id);
  entry.root = root_kind;
  entry.active = (!active_skin_id.empty() && active_skin_id == skin_id);
  entry.shared = (root_kind == SkinRootKind::Shared);
  entry.editable = (root_kind == SkinRootKind::User);
  entry.valid = false;

  SafeFileMetadata yaml_meta;
  std::string yaml_bytes;
  std::string err;
  if (!ReadSafeSkinFile(root_dir, skin_id, L"skin.yaml", kSkinManifestMaxBytes,
                        &yaml_meta, &yaml_bytes, &err)) {
    entry.diagnostic_code = "invalid_manifest";
    entry.diagnostic_detail = err;
    if (out_entry)
      *out_entry = std::move(entry);
    return false;
  }

  SkinManifest manifest;
  if (!ParseSkinManifestYaml(yaml_bytes, skin_id, &manifest, &err)) {
    entry.diagnostic_code = "invalid_manifest";
    entry.diagnostic_detail = err;
    if (out_entry)
      *out_entry = std::move(entry);
    return false;
  }

  entry.display_name = manifest.name;
  entry.author = manifest.author;

  // Verify every referenced asset exists safely and compute deterministic
  // saved_revision over manifest bytes + referenced asset metadata.
  uint64_t rev = kFnvBasis;
  FnvMix(&rev, yaml_bytes.data(), yaml_bytes.size());

  std::set<std::wstring> referenced_files;
  auto collect_variant_files = [&](const SkinVariantSpec& s) {
    if (s.has_background())
      referenced_files.insert(s.background_image);
    if (s.has_preedit_background())
      referenced_files.insert(s.preedit_background.image);
    for (const auto& sp : s.sprites) {
      if (sp.has_image())
        referenced_files.insert(sp.image);
    }
  };
  collect_variant_files(manifest.light);
  collect_variant_files(manifest.dark);

  std::map<std::wstring, std::pair<uint32_t, uint32_t>> asset_dims;
  for (const auto& fname : referenced_files) {
    SafeFileMetadata ameta;
    std::string raw_bytes;
    if (!ReadSafeSkinFile(root_dir, skin_id, fname, kSkinImageMaxFileBytes,
                          &ameta, &raw_bytes, &err) ||
        ameta.file_size == 0) {
      entry.diagnostic_code = "missing_image";
      entry.diagnostic_detail = err.empty() ? "Referenced asset is empty" : err;
      if (out_entry)
        *out_entry = std::move(entry);
      return false;
    }
    uint32_t w = 0;
    uint32_t h = 0;
    std::string img_code;
    std::string img_err;
    if (!ValidateStaticImageBytesWic(raw_bytes, &w, &h, &img_code, &img_err)) {
      entry.diagnostic_code = img_code.empty() ? "missing_image" : img_code;
      entry.diagnostic_detail = img_err;
      if (out_entry)
        *out_entry = std::move(entry);
      return false;
    }
    asset_dims[fname] = {w, h};
    FnvMix(&rev, fname.data(), fname.size() * sizeof(wchar_t));
    FnvMixPod(&rev, ameta.file_size);
    FnvMixPod(&rev, ameta.revision_token);
  }

  auto validate_variant_runtime = [&](const SkinVariantSpec& spec) -> bool {
    uint64_t combined_pixels = 0;
    auto check_bg = [&](const std::wstring& image, SkinBgMode mode,
                        const SkinInsets& slice, const char* label) -> bool {
      if (image.empty())
        return true;
      const auto it = asset_dims.find(image);
      if (it == asset_dims.end()) {
        entry.diagnostic_code = "missing_image";
        entry.diagnostic_detail = std::string(label) + " asset missing";
        return false;
      }
      const uint32_t bw = it->second.first;
      const uint32_t bh = it->second.second;
      if (mode == SkinBgMode::NineSlice) {
        if (static_cast<int64_t>(slice.left) + slice.right >=
                static_cast<int64_t>(bw) ||
            static_cast<int64_t>(slice.top) + slice.bottom >=
                static_cast<int64_t>(bh)) {
          entry.diagnostic_code = "invalid_manifest";
          entry.diagnostic_detail =
              "Nine-slice insets leave non-positive center";
          return false;
        }
      }
      combined_pixels += static_cast<uint64_t>(bw) * static_cast<uint64_t>(bh);
      return true;
    };
    if (!check_bg(spec.background_image, spec.background_mode,
                  spec.background_slice, "Background")) {
      return false;
    }
    if (!check_bg(spec.preedit_background.image, spec.preedit_background.mode,
                  spec.preedit_background.slice, "Preedit background")) {
      return false;
    }
    for (const auto& sp : spec.sprites) {
      if (!sp.has_image())
        continue;
      const auto it = asset_dims.find(sp.image);
      if (it == asset_dims.end()) {
        entry.diagnostic_code = "missing_image";
        entry.diagnostic_detail = "Sprite asset missing";
        return false;
      }
      combined_pixels += static_cast<uint64_t>(it->second.first) *
                         static_cast<uint64_t>(it->second.second);
    }
    if (combined_pixels > kSkinCombinedMaxPixels) {
      entry.diagnostic_code = "limit_exceeded";
      entry.diagnostic_detail = "Combined decoded skin pixels exceed limit";
      return false;
    }
    return true;
  };

  if (!validate_variant_runtime(manifest.light) ||
      !validate_variant_runtime(manifest.dark)) {
    if (out_entry)
      *out_entry = std::move(entry);
    return false;
  }

  if (rev == 0)
    rev = 1;

  entry.valid = true;
  entry.saved_revision = rev;
  if (out_entry)
    *out_entry = std::move(entry);
  if (out_manifest)
    *out_manifest = std::move(manifest);
  if (out_raw_yaml)
    *out_raw_yaml = std::move(yaml_bytes);
  return true;
}

void ScanSkinsRoot(const fs::path& root_dir,
                   SkinRootKind root_kind,
                   const std::string& active_skin_id,
                   const fs::path& user_dir_for_shadow,
                   std::set<std::string>* user_dir_ids,
                   std::map<std::string, SkinCatalogEntry>* by_id) {
  if (root_dir.empty() || !by_id)
    return;
  const fs::path skins_dir = root_dir / L"skins";
  const DWORD dir_attrs = GetFileAttributesW(skins_dir.c_str());
  if (dir_attrs == INVALID_FILE_ATTRIBUTES ||
      !(dir_attrs & FILE_ATTRIBUTE_DIRECTORY) ||
      (dir_attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    return;
  }

  WIN32_FIND_DATAW fd{};
  const fs::path pattern = skins_dir / L"*";
  HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
  if (hFind == INVALID_HANDLE_VALUE)
    return;

  do {
    const std::wstring name(fd.cFileName);
    if (name == L"." || name == L"..")
      continue;
    if (StartsWithPrefix(name, kSkinStagingDirPrefix) ||
        StartsWithPrefix(name, L".hare.") || (!name.empty() && name[0] == L'.')) {
      continue;
    }
    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
      continue;

    std::string skin_id;
    if (!WideToAscii(name, &skin_id) || !IsValidSkinId(skin_id))
      continue;

    if (root_kind == SkinRootKind::User && user_dir_ids) {
      user_dir_ids->insert(skin_id);
    }

    // User directory completely shadows shared directory with the same ID,
    // even when the user directory lacks skin.yaml!
    if (root_kind == SkinRootKind::Shared) {
      if (by_id->find(skin_id) != by_id->end()) {
        continue;
      }
      if (user_dir_ids && user_dir_ids->count(skin_id) != 0) {
        SkinCatalogEntry shadowed_user;
        InspectSkinDirectory(user_dir_for_shadow, SkinRootKind::User, skin_id,
                             active_skin_id, &shadowed_user);
        (*by_id)[skin_id] = std::move(shadowed_user);
        continue;
      }
    }

    const fs::path manifest_path = skins_dir / name / L"skin.yaml";
    const DWORD manifest_attrs = GetFileAttributesW(manifest_path.c_str());
    if (manifest_attrs == INVALID_FILE_ATTRIBUTES) {
      if (root_kind == SkinRootKind::User && !active_skin_id.empty() &&
          skin_id == active_skin_id) {
        SkinCatalogEntry invalid_active;
        InspectSkinDirectory(root_dir, root_kind, skin_id, active_skin_id,
                             &invalid_active);
        (*by_id)[skin_id] = std::move(invalid_active);
      }
      continue;
    }

    SkinCatalogEntry entry;
    InspectSkinDirectory(root_dir, root_kind, skin_id, active_skin_id, &entry);
    (*by_id)[skin_id] = std::move(entry);
  } while (FindNextFileW(hFind, &fd));

  FindClose(hFind);
}

}  // namespace

std::string GenerateNewSkinId() {
  GUID g{};
  if (FAILED(CoCreateGuid(&g))) {
    // Fallback using tick + address entropy if COM GUID unavailable.
    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    g.Data1 = static_cast<unsigned long>(qpc.LowPart ^ GetCurrentProcessId());
    g.Data2 = static_cast<unsigned short>(qpc.HighPart & 0xFFFF);
    g.Data3 = static_cast<unsigned short>((qpc.HighPart >> 16) & 0xFFFF);
  }
  return "skin-" + FormatGuidHexLower(g);
}

uint64_t ComputeAssetContentRevision(const std::vector<uint8_t>& bytes) {
  uint64_t h = kFnvBasis;
  if (!bytes.empty()) {
    FnvMix(&h, bytes.data(), bytes.size());
  }
  return h == 0 ? 1ULL : h;
}

std::wstring GenerateUniqueAssetFilename() {
  GUID g{};
  if (FAILED(CoCreateGuid(&g))) {
    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    g.Data1 = static_cast<unsigned long>(qpc.LowPart ^ GetCurrentProcessId());
    g.Data2 = static_cast<unsigned short>(qpc.HighPart & 0xFFFF);
    g.Data3 = static_cast<unsigned short>((qpc.HighPart >> 16) & 0xFFFF);
  }
  return L"asset-" + AsciiToWide(FormatGuidHexLower(g)) + L".png";
}

bool ValidateSkinInCatalog(const fs::path& user_dir,
                           const fs::path& shared_dir,
                           const std::string& skin_id,
                           SkinCatalogEntry* out_entry) {
  if (!IsValidSkinId(skin_id)) {
    if (out_entry) {
      *out_entry = SkinCatalogEntry{};
      out_entry->skin_id = skin_id;
      out_entry->diagnostic_code = "invalid_manifest";
      out_entry->diagnostic_detail = "Invalid skin ID";
    }
    return false;
  }

  const std::wstring wide_id = AsciiToWide(skin_id);
  fs::path src_root;
  SkinRootKind src_kind = SkinRootKind::User;
  if (!user_dir.empty()) {
    const fs::path user_entry = user_dir / L"skins" / wide_id;
    const DWORD attrs = GetFileAttributesW(user_entry.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES) {
      src_root = user_dir;
      src_kind = SkinRootKind::User;
    }
  }
  if (src_root.empty() && !shared_dir.empty()) {
    const fs::path shared_entry = shared_dir / L"skins" / wide_id;
    const DWORD attrs = GetFileAttributesW(shared_entry.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES) {
      src_root = shared_dir;
      src_kind = SkinRootKind::Shared;
    }
  }
  if (src_root.empty()) {
    if (out_entry) {
      *out_entry = SkinCatalogEntry{};
      out_entry->skin_id = skin_id;
      out_entry->diagnostic_code = "not_found";
      out_entry->diagnostic_detail = "Skin directory not found";
    }
    return false;
  }
  return InspectSkinDirectory(src_root, src_kind, skin_id, "", out_entry);
}

uint64_t ComputeSavedSkinRevision(const fs::path& root_dir,
                                  const std::string& skin_id,
                                  std::string* error_detail) {
  SkinCatalogEntry entry;
  if (!InspectSkinDirectory(root_dir, SkinRootKind::User, skin_id, "",
                            &entry)) {
    if (error_detail)
      *error_detail = entry.diagnostic_detail;
    return 0;
  }
  return entry.saved_revision;
}

std::vector<SkinCatalogEntry> EnumerateSkinCatalog(
    const fs::path& user_dir,
    const fs::path& shared_dir,
    const std::string& active_skin_id) {
  std::set<std::string> user_dir_ids;
  std::map<std::string, SkinCatalogEntry> by_id;
  ScanSkinsRoot(user_dir, SkinRootKind::User, active_skin_id, user_dir,
                &user_dir_ids, &by_id);
  ScanSkinsRoot(shared_dir, SkinRootKind::Shared, active_skin_id, user_dir,
                &user_dir_ids, &by_id);

  std::vector<SkinCatalogEntry> out;
  out.reserve(by_id.size());
  for (auto& kv : by_id) {
    out.push_back(std::move(kv.second));
  }

  std::sort(out.begin(), out.end(),
            [](const SkinCatalogEntry& a, const SkinCatalogEntry& b) {
              const int cmp_ci = CompareStringOrdinal(
                  a.display_name.c_str(), static_cast<int>(a.display_name.size()),
                  b.display_name.c_str(), static_cast<int>(b.display_name.size()),
                  TRUE);
              if (cmp_ci != CSTR_EQUAL)
                return cmp_ci == CSTR_LESS_THAN;
              if (a.display_name != b.display_name)
                return a.display_name < b.display_name;
              return a.skin_id < b.skin_id;
            });
  return out;
}

bool OpenSkinDraft(const fs::path& user_dir,
                   const fs::path& shared_dir,
                   const std::string& skin_id,
                   bool copy_shared_to_user,
                   SkinDraft* out_draft,
                   std::string* error_detail) {
  if (!out_draft || !IsValidSkinId(skin_id)) {
    if (error_detail)
      *error_detail = "Invalid skin ID";
    return false;
  }
  *out_draft = SkinDraft{};

  // Determine source root (user shadows shared completely).
  fs::path src_root;
  SkinRootKind src_kind = SkinRootKind::User;
  const fs::path user_entry = user_dir / L"skins" / AsciiToWide(skin_id);
  if (!user_dir.empty() &&
      GetFileAttributesW(user_entry.c_str()) != INVALID_FILE_ATTRIBUTES) {
    src_root = user_dir;
    src_kind = SkinRootKind::User;
  } else if (!shared_dir.empty()) {
    const fs::path shared_entry = shared_dir / L"skins" / AsciiToWide(skin_id);
    if (GetFileAttributesW(shared_entry.c_str()) != INVALID_FILE_ATTRIBUTES) {
      src_root = shared_dir;
      src_kind = SkinRootKind::Shared;
    }
  }
  if (src_root.empty()) {
    if (error_detail)
      *error_detail = "Skin not found";
    return false;
  }
  if (src_kind == SkinRootKind::Shared && !copy_shared_to_user) {
    if (error_detail)
      *error_detail = "Shared skins are read-only unless copied to user dir";
    return false;
  }

  SkinCatalogEntry entry;
  SkinManifest manifest;
  std::string raw_yaml;
  if (!InspectSkinDirectory(src_root, src_kind, skin_id, "", &entry, &manifest,
                            &raw_yaml)) {
    if (error_detail)
      *error_detail = entry.diagnostic_detail;
    return false;
  }

  SkinDraft draft;
  draft.draft_id = GenerateNewSkinId();
  if (src_kind == SkinRootKind::Shared) {
    draft.skin_id = GenerateNewSkinId();
    draft.is_new_skin = true;
    draft.copied_from_shared = true;
    draft.expected_saved_revision = 0;
  } else {
    draft.skin_id = skin_id;
    draft.is_new_skin = false;
    draft.copied_from_shared = false;
    draft.expected_saved_revision = entry.saved_revision;
  }
  draft.draft_revision = 1;
  draft.name = manifest.name;
  draft.author = manifest.author;
  draft.light = manifest.light;
  draft.dark = manifest.dark;
  draft.has_dark_override = (manifest.dark != manifest.light);
  draft.raw_source_yaml = std::move(raw_yaml);

  std::set<std::wstring> filenames;
  auto collect_open_files = [&](const SkinVariantSpec& s) {
    if (s.has_background())
      filenames.insert(s.background_image);
    if (s.has_preedit_background())
      filenames.insert(s.preedit_background.image);
    for (const auto& sp : s.sprites) {
      if (sp.has_image())
        filenames.insert(sp.image);
    }
  };
  collect_open_files(manifest.light);
  collect_open_files(manifest.dark);

  size_t idx = 0;
  for (const auto& fname : filenames) {
    SafeFileMetadata ameta;
    std::string raw_bytes;
    std::string err;
    if (!ReadSafeSkinFile(src_root, skin_id, fname, kSkinImageMaxFileBytes,
                          &ameta, &raw_bytes, &err)) {
      if (error_detail)
        *error_detail = err;
      return false;
    }
    SkinDraftAsset asset;
    asset.asset_id = "asset-" + std::to_string(++idx);
    asset.filename = fname;
    asset.source_label = fname;
    std::string img_code;
    if (!ValidateStaticImageBytesWic(raw_bytes, &asset.width, &asset.height,
                                     &img_code, error_detail)) {
      return false;
    }
    asset.is_new = (src_kind == SkinRootKind::Shared);
    asset.png_bytes.assign(raw_bytes.begin(), raw_bytes.end());
    if (HasPngSignature(asset.png_bytes)) {
      SkinPngLimits png_limits;
      SkinPngInfo png_info;
      if (InspectSkinPng(asset.png_bytes, png_limits, &png_info)) {
        asset.is_animated = png_info.is_animated;
        asset.frame_count = png_info.num_frames;
        asset.first_delay_ms =
            png_info.frame_delays_ms.empty() ? 0u : png_info.frame_delays_ms[0];
        asset.frame_delays_ms = png_info.frame_delays_ms;
      }
    }
    asset.content_revision = ComputeAssetContentRevision(asset.png_bytes);
    draft.assets.push_back(std::move(asset));
  }

  *out_draft = std::move(draft);
  return true;
}

SkinDraft CreateDraftFromImport(const SkinImportResult& imported,
                                const std::wstring& display_name) {
  SkinDraft draft;
  draft.draft_id = GenerateNewSkinId();
  draft.skin_id = GenerateNewSkinId();
  draft.is_new_skin = true;
  draft.copied_from_shared = false;
  draft.draft_revision = 1;
  draft.expected_saved_revision = 0;
  draft.import_warnings = imported.warnings;

  for (size_t i = 0; i < imported.assets.size(); ++i) {
    SkinDraftAsset a;
    a.asset_id = "asset-" + std::to_string(i + 1);
    a.filename = GenerateUniqueAssetFilename();
    a.source_label = imported.assets[i].source_label;
    a.width = imported.assets[i].width;
    a.height = imported.assets[i].height;
    a.is_new = true;
    a.is_gallery_only = imported.assets[i].is_gallery_only;
    a.is_animated = imported.assets[i].is_animated;
    a.frame_count = imported.assets[i].frame_count;
    a.first_delay_ms = imported.assets[i].first_delay_ms;
    a.frame_delays_ms = imported.assets[i].frame_delays_ms;
    a.png_bytes = imported.assets[i].png_bytes;
    a.content_revision = ComputeAssetContentRevision(a.png_bytes);
    draft.assets.push_back(std::move(a));
  }

  if (imported.ssf_plan.has_value()) {
    const SsfImportPlan& plan = *imported.ssf_plan;
    if (!plan.name.empty()) {
      draft.name = plan.name;
    } else if (!display_name.empty()) {
      draft.name = display_name;
    } else {
      draft.name = AsciiToWide(draft.skin_id);
    }
    draft.author = plan.author;

    auto filename_for_index = [&](int idx) -> std::wstring {
      if (idx < 0 || static_cast<size_t>(idx) >= draft.assets.size())
        return std::wstring();
      return draft.assets[static_cast<size_t>(idx)].filename;
    };

    const std::wstring bg_file = filename_for_index(plan.background_asset_index);
    if (!bg_file.empty()) {
      draft.light.background_image = bg_file;
      draft.light.background_mode = plan.background_mode;
      draft.light.background_repeat_x = plan.background_repeat_x;
      draft.light.background_repeat_y = plan.background_repeat_y;
      draft.light.background_slice = plan.background_slice;
      draft.light.background_padding = plan.background_padding;
    }

    const std::wstring preedit_bg_file =
        filename_for_index(plan.preedit_background_asset_index);
    if (!preedit_bg_file.empty()) {
      draft.light.preedit_background.image = preedit_bg_file;
      draft.light.preedit_background.mode = plan.preedit_background_mode;
      draft.light.preedit_background.repeat_x = plan.preedit_background_repeat_x;
      draft.light.preedit_background.repeat_y = plan.preedit_background_repeat_y;
      draft.light.preedit_background.slice = plan.preedit_background_slice;
      draft.light.preedit_background.padding = plan.preedit_background_padding;
    }

    draft.light.sprites.clear();
    for (const auto& sp : plan.sprites) {
      const std::wstring sp_file = filename_for_index(sp.asset_index);
      if (sp_file.empty())
        continue;
      SkinSpriteSpec spec;
      spec.image = sp_file;
      spec.anchor = sp.anchor;
      spec.pivot = sp.pivot;
      spec.offset_x = sp.offset_x;
      spec.offset_y = sp.offset_y;
      spec.scale_thousandths = sp.scale_thousandths;
      spec.z_order = sp.z_order;
      draft.light.sprites.push_back(std::move(spec));
      if (draft.light.sprites.size() >= kSkinMaxSprites)
        break;
    }

    draft.light.color_format = COLOR_ABGR;
    draft.light.colors = plan.colors;
    draft.light.layout = plan.layout;
    draft.dark = draft.light;
    draft.has_dark_override = false;
    return draft;
  }

  draft.name = display_name.empty() ? AsciiToWide(draft.skin_id) : display_name;
  if (imported.suggested_background_index >= 0 &&
      static_cast<size_t>(imported.suggested_background_index) <
          draft.assets.size()) {
    draft.light.background_image =
        draft.assets[static_cast<size_t>(imported.suggested_background_index)]
            .filename;
    draft.light.background_mode = SkinBgMode::Stretch;
  }
  draft.dark = draft.light;
  return draft;
}

}  // namespace weasel
