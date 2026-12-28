// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SkinConfig.h"
#include "SkinYaml.h"

#include <windows.h>

#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace weasel {
namespace {

namespace fs = std::filesystem;

constexpr uint64_t kFnvOffsetBasis = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime = 1099511628211ULL;

void FnvUpdate(uint64_t* h, const void* data, size_t len) {
  const auto* p = static_cast<const uint8_t*>(data);
  uint64_t v = *h;
  for (size_t i = 0; i < len; ++i) {
    v ^= p[i];
    v *= kFnvPrime;
  }
  *h = v;
}

template <typename T>
void FnvUpdatePod(uint64_t* h, const T& val) {
  FnvUpdate(h, &val, sizeof(T));
}

void FnvUpdateString(uint64_t* h, const std::string& s) {
  const uint64_t len = static_cast<uint64_t>(s.size());
  FnvUpdatePod(h, len);
  if (!s.empty())
    FnvUpdate(h, s.data(), s.size());
}

void FnvUpdateWString(uint64_t* h, const std::wstring& s) {
  const uint64_t len = static_cast<uint64_t>(s.size());
  FnvUpdatePod(h, len);
  if (!s.empty())
    FnvUpdate(h, s.data(), s.size() * sizeof(wchar_t));
}

bool Utf8ToWideStrictLocal(const std::string& utf8, std::wstring* out) {
  if (!out)
    return false;
  out->clear();
  if (utf8.empty())
    return true;
  if (utf8.size() > static_cast<size_t>((std::numeric_limits<int>::max)()))
    return false;
  const int needed = MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
      static_cast<int>(utf8.size()), nullptr, 0);
  if (needed <= 0)
    return false;
  std::wstring wide(static_cast<size_t>(needed), L'\0');
  const int written = MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
      static_cast<int>(utf8.size()), &wide[0], needed);
  if (written != needed)
    return false;
  *out = std::move(wide);
  return true;
}

size_t CountUtf8CodePoints(const std::string& utf8) {
  size_t count = 0;
  for (unsigned char c : utf8) {
    if ((c & 0xC0) != 0x80)
      ++count;
  }
  return count;
}

bool HasControlChars(const std::wstring& s) {
  for (wchar_t c : s) {
    if (c < 0x20 || c == 0x7F)
      return true;
  }
  return false;
}

bool ParseStrictInt(const SkinYamlNode& node, int* out) {
  if (!out || node.kind != SkinYamlNode::Kind::kScalar || node.is_quoted)
    return false;
  const std::string& s = node.scalar;
  if (s.empty())
    return false;
  size_t pos = 0;
  bool neg = false;
  if (s[0] == '-') {
    neg = true;
    pos = 1;
  } else if (s[0] == '+') {
    pos = 1;
  }
  if (pos >= s.size() || s.size() - pos > 11)
    return false;
  uint64_t mag = 0;
  for (size_t i = pos; i < s.size(); ++i) {
    if (s[i] < '0' || s[i] > '9')
      return false;
    const uint64_t d = static_cast<uint64_t>(s[i] - '0');
    if (mag > ((std::numeric_limits<uint64_t>::max)() - d) / 10)
      return false;
    mag = mag * 10 + d;
  }
  if (neg) {
    const uint64_t min_mag =
        static_cast<uint64_t>((std::numeric_limits<int>::max)()) + 1ULL;
    if (mag > min_mag)
      return false;
    *out = (mag == min_mag) ? (std::numeric_limits<int>::min)()
                            : -static_cast<int>(mag);
  } else {
    if (mag > static_cast<uint64_t>((std::numeric_limits<int>::max)()))
      return false;
    *out = static_cast<int>(mag);
  }
  return true;
}

bool ParseStrictDouble(const SkinYamlNode& node, double* out) {
  if (!out || node.kind != SkinYamlNode::Kind::kScalar || node.is_quoted)
    return false;
  const std::string& s = node.scalar;
  if (s.empty() || s.size() > 64)
    return false;
  // Reject non-numeric prefixes/whitespace and YAML special floats (.inf/.nan).
  for (char c : s) {
    const bool ok = (c >= '0' && c <= '9') || c == '.' || c == '-' ||
                    c == '+' || c == 'e' || c == 'E';
    if (!ok)
      return false;
  }
  char* end = nullptr;
  errno = 0;
  const double v = std::strtod(s.c_str(), &end);
  if (errno != 0 || !end || end != s.c_str() + s.size() || !std::isfinite(v))
    return false;
  *out = v;
  return true;
}

bool ParseColorFormatName(const std::string& name, ColorFormat* out) {
  if (!out)
    return false;
  if (name == "abgr") {
    *out = COLOR_ABGR;
    return true;
  }
  if (name == "argb") {
    *out = COLOR_ARGB;
    return true;
  }
  if (name == "rgba") {
    *out = COLOR_RGBA;
    return true;
  }
  return false;
}

int FindColorKeyIndex(const std::string& key) {
  const auto& keys = GetColorKeys();
  for (size_t i = 0; i < keys.size(); ++i) {
    if (key == keys[i])
      return static_cast<int>(i);
  }
  return -1;
}

bool ParseBgMode(const std::string& s, SkinBgMode* out) {
  if (!out)
    return false;
  if (s == "stretch") {
    *out = SkinBgMode::Stretch;
    return true;
  }
  if (s == "nine_slice") {
    *out = SkinBgMode::NineSlice;
    return true;
  }
  return false;
}

bool ParseAnchor(const std::string& s, SkinAnchor* out) {
  if (!out)
    return false;
  if (s == "top_left") {
    *out = SkinAnchor::TopLeft;
    return true;
  }
  if (s == "top") {
    *out = SkinAnchor::Top;
    return true;
  }
  if (s == "top_right") {
    *out = SkinAnchor::TopRight;
    return true;
  }
  if (s == "left") {
    *out = SkinAnchor::Left;
    return true;
  }
  if (s == "center") {
    *out = SkinAnchor::Center;
    return true;
  }
  if (s == "right") {
    *out = SkinAnchor::Right;
    return true;
  }
  if (s == "bottom_left") {
    *out = SkinAnchor::BottomLeft;
    return true;
  }
  if (s == "bottom") {
    *out = SkinAnchor::Bottom;
    return true;
  }
  if (s == "bottom_right") {
    *out = SkinAnchor::BottomRight;
    return true;
  }
  return false;
}

bool ParseZOrder(const std::string& s, SkinSpriteZOrder* out) {
  if (!out)
    return false;
  if (s == "behind_text") {
    *out = SkinSpriteZOrder::BehindText;
    return true;
  }
  if (s == "foreground") {
    *out = SkinSpriteZOrder::Foreground;
    return true;
  }
  return false;
}

bool ParseInsetsNode(const SkinYamlNode& node,
                     int min_val,
                     int max_val,
                     SkinInsets* out,
                     std::string* err) {
  if (node.kind != SkinYamlNode::Kind::kSequence || node.seq.size() != 4) {
    if (err)
      *err = "Insets must be a sequence of 4 integers";
    return false;
  }
  int vals[4] = {};
  for (size_t i = 0; i < 4; ++i) {
    if (!ParseStrictInt(node.seq[i], &vals[i]) || vals[i] < min_val ||
        vals[i] > max_val) {
      if (err)
        *err = "Inset value is invalid or out of bounds";
      return false;
    }
  }
  out->left = vals[0];
  out->top = vals[1];
  out->right = vals[2];
  out->bottom = vals[3];
  return true;
}

bool ApplyBackgroundSection(const SkinYamlNode& bg_node,
                            SkinVariantSpec* target,
                            std::string* err) {
  if (bg_node.kind == SkinYamlNode::Kind::kNull)
    return true;
  if (bg_node.kind != SkinYamlNode::Kind::kMapping) {
    if (err)
      *err = "background section must be a mapping";
    return false;
  }
  if (const auto* img = bg_node.Find("image")) {
    if (img->kind == SkinYamlNode::Kind::kNull ||
        (img->kind == SkinYamlNode::Kind::kScalar && img->scalar.empty())) {
      target->background_image.clear();
    } else if (img->kind == SkinYamlNode::Kind::kScalar) {
      std::wstring wide;
      if (!Utf8ToWideStrictLocal(img->scalar, &wide) ||
          !IsValidSkinAssetFilename(wide)) {
        if (err)
          *err = "Invalid background.image filename";
        return false;
      }
      target->background_image = std::move(wide);
    } else {
      if (err)
        *err = "background.image must be a string";
      return false;
    }
  }
  if (const auto* mode = bg_node.Find("mode")) {
    if (mode->kind != SkinYamlNode::Kind::kScalar ||
        !ParseBgMode(mode->scalar, &target->background_mode)) {
      if (err)
        *err = "Invalid background.mode";
      return false;
    }
  }
  if (const auto* slice = bg_node.Find("slice")) {
    if (!ParseInsetsNode(*slice, 0, static_cast<int>(kSkinImageMaxDimension),
                         &target->background_slice, err)) {
      return false;
    }
  }
  if (const auto* padding = bg_node.Find("padding")) {
    if (!ParseInsetsNode(*padding, kSkinPaddingMin, kSkinPaddingMax,
                         &target->background_padding, err)) {
      return false;
    }
  }
  return true;
}

bool ApplySpriteSection(const SkinYamlNode& sp_node,
                        SkinVariantSpec* target,
                        std::string* err) {
  if (sp_node.kind == SkinYamlNode::Kind::kNull)
    return true;
  if (sp_node.kind != SkinYamlNode::Kind::kMapping) {
    if (err)
      *err = "sprite section must be a mapping";
    return false;
  }
  if (const auto* img = sp_node.Find("image")) {
    if (img->kind == SkinYamlNode::Kind::kNull ||
        (img->kind == SkinYamlNode::Kind::kScalar && img->scalar.empty())) {
      target->sprite_image.clear();
    } else if (img->kind == SkinYamlNode::Kind::kScalar) {
      std::wstring wide;
      if (!Utf8ToWideStrictLocal(img->scalar, &wide) ||
          !IsValidSkinAssetFilename(wide)) {
        if (err)
          *err = "Invalid sprite.image filename";
        return false;
      }
      target->sprite_image = std::move(wide);
    } else {
      if (err)
        *err = "sprite.image must be a string";
      return false;
    }
  }
  if (const auto* anchor = sp_node.Find("anchor")) {
    if (anchor->kind != SkinYamlNode::Kind::kScalar ||
        !ParseAnchor(anchor->scalar, &target->sprite_anchor)) {
      if (err)
        *err = "Invalid sprite.anchor";
      return false;
    }
  }
  if (const auto* pivot = sp_node.Find("pivot")) {
    if (pivot->kind != SkinYamlNode::Kind::kScalar ||
        !ParseAnchor(pivot->scalar, &target->sprite_pivot)) {
      if (err)
        *err = "Invalid sprite.pivot";
      return false;
    }
  }
  if (const auto* offset = sp_node.Find("offset")) {
    if (offset->kind != SkinYamlNode::Kind::kSequence ||
        offset->seq.size() != 2) {
      if (err)
        *err = "sprite.offset must be a sequence of 2 integers";
      return false;
    }
    int ox = 0;
    int oy = 0;
    if (!ParseStrictInt(offset->seq[0], &ox) ||
        !ParseStrictInt(offset->seq[1], &oy) || ox < kSkinOffsetMin ||
        ox > kSkinOffsetMax || oy < kSkinOffsetMin || oy > kSkinOffsetMax) {
      if (err)
        *err = "sprite.offset value is invalid or out of bounds";
      return false;
    }
    target->sprite_offset_x = ox;
    target->sprite_offset_y = oy;
  }
  if (const auto* scale = sp_node.Find("scale")) {
    double s = 0.0;
    if (!ParseStrictDouble(*scale, &s) || s < kSkinScaleMin ||
        s > kSkinScaleMax) {
      if (err)
        *err = "sprite.scale must be a finite number in [0.05, 4.0]";
      return false;
    }
    const long long thousandths = std::llround(s * 1000.0);
    if (thousandths < kSkinScaleThousandthsMin ||
        thousandths > kSkinScaleThousandthsMax) {
      if (err)
        *err = "sprite.scale out of bounds";
      return false;
    }
    target->sprite_scale_thousandths = static_cast<int>(thousandths);
  }
  if (const auto* z_order = sp_node.Find("z_order")) {
    if (z_order->kind != SkinYamlNode::Kind::kScalar ||
        !ParseZOrder(z_order->scalar, &target->sprite_z_order)) {
      if (err)
        *err = "Invalid sprite.z_order";
      return false;
    }
  }
  return true;
}

bool ApplyColorsSection(const SkinYamlNode& colors_node,
                        SkinVariantSpec* target,
                        std::string* err) {
  if (colors_node.kind == SkinYamlNode::Kind::kNull)
    return true;
  if (colors_node.kind != SkinYamlNode::Kind::kMapping) {
    if (err)
      *err = "colors section must be a mapping";
    return false;
  }
  ColorFormat fmt = target->color_format;
  if (const auto* fmt_node = colors_node.Find("color_format")) {
    if (fmt_node->kind != SkinYamlNode::Kind::kScalar ||
        !ParseColorFormatName(fmt_node->scalar, &fmt)) {
      if (err)
        *err = "Invalid colors.color_format";
      return false;
    }
    target->color_format = fmt;
  }

  for (const auto& entry : colors_node.map) {
    if (entry.first == "color_format")
      continue;
    const int idx = FindColorKeyIndex(entry.first);
    if (idx < 0)
      continue;  // Unknown v1 fields do not influence rendering.
    if (entry.second.kind != SkinYamlNode::Kind::kScalar) {
      if (err)
        *err = "Color value must be a scalar for key: " + entry.first;
      return false;
    }
    unsigned int abgr = 0;
    if (!ParseColorValue(entry.second.scalar, fmt, &abgr)) {
      if (err)
        *err = "Invalid color value for key: " + entry.first;
      return false;
    }
    target->colors.mask |= (1u << idx);
    target->colors.colors[static_cast<size_t>(idx)] = abgr;
  }
  return true;
}

struct HandleGuard {
  HANDLE h = INVALID_HANDLE_VALUE;
  ~HandleGuard() {
    if (h != INVALID_HANDLE_VALUE && h != nullptr)
      CloseHandle(h);
  }
};

bool GetFinalPath(HANDLE h, std::wstring* out) {
  if (!out || h == INVALID_HANDLE_VALUE)
    return false;
  DWORD len = GetFinalPathNameByHandleW(h, nullptr, 0, FILE_NAME_NORMALIZED);
  if (len == 0)
    return false;
  std::wstring buf(len, L'\0');
  DWORD written = GetFinalPathNameByHandleW(h, &buf[0], len,
                                            FILE_NAME_NORMALIZED);
  if (written == 0 || written >= len)
    return false;
  buf.resize(written);
  *out = std::move(buf);
  return true;
}

bool EqualsCaseInsensitiveAsciiOrWin(const std::wstring& a,
                                     const std::wstring& b) {
  if (a.size() != b.size())
    return false;
  return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(),
                              static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

bool HasReparsePoint(const fs::path& p, DWORD* out_attrs = nullptr) {
  const DWORD attrs = GetFileAttributesW(p.c_str());
  if (out_attrs)
    *out_attrs = attrs;
  if (attrs == INVALID_FILE_ATTRIBUTES)
    return false;
  return (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

bool VerifyDirectoryNoReparse(const fs::path& dir,
                              std::wstring* final_path,
                              std::string* err) {
  DWORD attrs = INVALID_FILE_ATTRIBUTES;
  if (HasReparsePoint(dir, &attrs)) {
    if (err)
      *err = "Reparse point directory is not allowed";
    return false;
  }
  if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
    if (err)
      *err = "Directory does not exist";
    return false;
  }
  HandleGuard h;
  h.h = CreateFileW(
      dir.c_str(), FILE_READ_ATTRIBUTES,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING,
      FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (h.h == INVALID_HANDLE_VALUE) {
    if (err)
      *err = "Failed to open directory";
    return false;
  }
  BY_HANDLE_FILE_INFORMATION info{};
  if (!GetFileInformationByHandle(h.h, &info) ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
    if (err)
      *err = "Directory failed reparse-point check";
    return false;
  }
  if (final_path && !GetFinalPath(h.h, final_path)) {
    if (err)
      *err = "Failed to resolve final directory path";
    return false;
  }
  return true;
}

void OverlayColorOverrides(uint32_t* dst_mask,
                           std::array<uint32_t, kSkinColorCount>* dst_colors,
                           const SkinColorOverrides& src) {
  for (size_t i = 0; i < kSkinColorCount; ++i) {
    if (src.mask & (1u << i)) {
      *dst_mask |= (1u << i);
      (*dst_colors)[i] = src.colors[i];
    }
  }
}

uint64_t ComputeSkinRevision(const std::string& manifest_bytes,
                             const SkinStyle& style) {
  uint64_t h = kFnvOffsetBasis;
  FnvUpdatePod(&h, style.version);
  FnvUpdatePod(&h, style.root);
  FnvUpdateString(&h, style.skin_id);
  FnvUpdatePod(&h, style.variant);
  FnvUpdateString(&h, manifest_bytes);

  FnvUpdatePod(&h, style.has_background);
  if (style.has_background) {
    FnvUpdateWString(&h, style.background.asset.filename);
    FnvUpdatePod(&h, style.background.asset.width);
    FnvUpdatePod(&h, style.background.asset.height);
    FnvUpdatePod(&h, style.background.asset.file_size);
    FnvUpdatePod(&h, style.background.asset.revision);
    FnvUpdatePod(&h, style.background.mode);
    FnvUpdatePod(&h, style.background.slice);
    FnvUpdatePod(&h, style.background.padding);
  }

  FnvUpdatePod(&h, style.has_sprite);
  if (style.has_sprite) {
    FnvUpdateWString(&h, style.sprite.asset.filename);
    FnvUpdatePod(&h, style.sprite.asset.width);
    FnvUpdatePod(&h, style.sprite.asset.height);
    FnvUpdatePod(&h, style.sprite.asset.file_size);
    FnvUpdatePod(&h, style.sprite.asset.revision);
    FnvUpdatePod(&h, style.sprite.anchor);
    FnvUpdatePod(&h, style.sprite.pivot);
    FnvUpdatePod(&h, style.sprite.offset_x);
    FnvUpdatePod(&h, style.sprite.offset_y);
    FnvUpdatePod(&h, style.sprite.scale_thousandths);
    FnvUpdatePod(&h, style.sprite.z_order);
  }

  FnvUpdatePod(&h, style.color_mask);
  FnvUpdate(&h, style.colors.data(),
            style.colors.size() * sizeof(style.colors[0]));
  return h == 0 ? 1ULL : h;
}

void ReadRimeColorOverrides(RimeApi* api,
                            RimeConfig* config,
                            const char* section_path,
                            ColorFormat default_fmt,
                            SkinColorOverrides* out,
                            ColorFormat* out_fmt) {
  if (!api || !config || !out)
    return;
  ColorFormat fmt = default_fmt;
  char buf[256] = {};
  const std::string fmt_key = std::string(section_path) + "/color_format";
  if (api->config_get_string(config, fmt_key.c_str(), buf, sizeof(buf) - 1)) {
    ParseColorFormatName(buf, &fmt);
  }
  if (out_fmt)
    *out_fmt = fmt;

  const auto& keys = GetColorKeys();
  for (size_t i = 0; i < keys.size(); ++i) {
    const std::string key_path = std::string(section_path) + "/" + keys[i];
    buf[0] = '\0';
    if (api->config_get_string(config, key_path.c_str(), buf,
                               sizeof(buf) - 1)) {
      unsigned int abgr = 0;
      if (ParseColorValue(buf, fmt, &abgr)) {
        out->mask |= (1u << i);
        out->colors[i] = abgr;
      }
    }
  }
}

}  // namespace

SkinThemePreference ParseSkinThemePreference(const std::string& text) {
  if (text == "light")
    return SkinThemePreference::Light;
  if (text == "dark")
    return SkinThemePreference::Dark;
  return SkinThemePreference::Auto;
}

SkinVariant ResolveSkinVariant(SkinThemePreference preference,
                               bool system_dark_mode) {
  switch (preference) {
    case SkinThemePreference::Light:
      return SkinVariant::Light;
    case SkinThemePreference::Dark:
      return SkinVariant::Dark;
    case SkinThemePreference::Auto:
    default:
      return system_dark_mode ? SkinVariant::Dark : SkinVariant::Light;
  }
}

bool ParseSkinManifestYaml(const std::string& yaml_utf8,
                           const std::string& skin_id,
                           SkinManifest* out,
                           std::string* error_detail) {
  if (!out)
    return false;
  *out = SkinManifest{};
  if (error_detail)
    error_detail->clear();

  if (!IsValidSkinId(skin_id)) {
    if (error_detail)
      *error_detail = "Invalid skin ID";
    return false;
  }

  SkinYamlNode root;
  SkinYamlError yaml_err = SkinYamlError::kOk;
  if (!ParseSkinYamlDocument(yaml_utf8, SkinYamlLimits{}, &root, &yaml_err,
                             error_detail)) {
    return false;
  }
  if (root.kind != SkinYamlNode::Kind::kMapping) {
    if (error_detail)
      *error_detail = "skin.yaml root must be a mapping";
    return false;
  }

  // version: required integer 1
  const SkinYamlNode* ver_node = root.Find("version");
  int version = 0;
  if (!ver_node || !ParseStrictInt(*ver_node, &version) ||
      version != static_cast<int>(kSkinFormatVersion)) {
    if (error_detail)
      *error_detail = "skin.yaml version must be integer 1";
    return false;
  }
  out->version = static_cast<uint32_t>(version);

  // name (optional, defaults to skin_id)
  if (const SkinYamlNode* name_node = root.Find("name")) {
    if (name_node->kind != SkinYamlNode::Kind::kNull) {
      if (name_node->kind != SkinYamlNode::Kind::kScalar ||
          CountUtf8CodePoints(name_node->scalar) > kSkinMetadataMaxChars) {
        if (error_detail)
          *error_detail = "skin.yaml name is invalid or too long";
        return false;
      }
      std::wstring wide;
      if (!Utf8ToWideStrictLocal(name_node->scalar, &wide) ||
          HasControlChars(wide)) {
        if (error_detail)
          *error_detail = "skin.yaml name contains invalid characters";
        return false;
      }
      out->name = std::move(wide);
    }
  }
  if (out->name.empty()) {
    Utf8ToWideStrictLocal(skin_id, &out->name);
  }

  // author (optional)
  if (const SkinYamlNode* author_node = root.Find("author")) {
    if (author_node->kind != SkinYamlNode::Kind::kNull) {
      if (author_node->kind != SkinYamlNode::Kind::kScalar ||
          CountUtf8CodePoints(author_node->scalar) > kSkinMetadataMaxChars) {
        if (error_detail)
          *error_detail = "skin.yaml author is invalid or too long";
        return false;
      }
      std::wstring wide;
      if (!Utf8ToWideStrictLocal(author_node->scalar, &wide) ||
          HasControlChars(wide)) {
        if (error_detail)
          *error_detail = "skin.yaml author contains invalid characters";
        return false;
      }
      out->author = std::move(wide);
    }
  }

  // Light sections
  if (const auto* bg = root.Find("background")) {
    if (!ApplyBackgroundSection(*bg, &out->light, error_detail))
      return false;
  }
  if (const auto* sp = root.Find("sprite")) {
    if (!ApplySpriteSection(*sp, &out->light, error_detail))
      return false;
  }
  if (const auto* colors = root.Find("colors")) {
    if (!ApplyColorsSection(*colors, &out->light, error_detail))
      return false;
  }

  if (!out->light.has_any_image()) {
    if (error_detail)
      *error_detail = "skin.yaml must specify at least one image";
    return false;
  }

  // Dark variant inherits light field-by-field, then applies dark overrides.
  out->dark = out->light;
  if (const auto* dark = root.Find("dark")) {
    if (dark->kind != SkinYamlNode::Kind::kNull) {
      if (dark->kind != SkinYamlNode::Kind::kMapping) {
        if (error_detail)
          *error_detail = "dark section must be a mapping";
        return false;
      }
      if (const auto* bg = dark->Find("background")) {
        if (!ApplyBackgroundSection(*bg, &out->dark, error_detail))
          return false;
      }
      if (const auto* sp = dark->Find("sprite")) {
        if (!ApplySpriteSection(*sp, &out->dark, error_detail))
          return false;
      }
      if (const auto* colors = dark->Find("colors")) {
        if (!ApplyColorsSection(*colors, &out->dark, error_detail))
          return false;
      }
    }
  }

  if (!out->dark.has_any_image()) {
    if (error_detail)
      *error_detail = "dark variant must specify at least one image";
    return false;
  }

  return true;
}

bool ReadSafeSkinFile(const fs::path& root_dir,
                      const std::string& skin_id,
                      const std::wstring& filename,
                      uint64_t max_file_bytes,
                      SafeFileMetadata* out_meta,
                      std::string* out_bytes,
                      std::string* error_detail) {
  if (out_meta)
    *out_meta = SafeFileMetadata{};
  if (out_bytes)
    out_bytes->clear();
  if (error_detail)
    error_detail->clear();

  if (root_dir.empty() || !IsValidSkinId(skin_id) ||
      !IsValidSkinAssetFilename(filename)) {
    if (error_detail)
      *error_detail = "Unsafe skin path component";
    return false;
  }

  std::wstring wide_id;
  if (!Utf8ToWideStrictLocal(skin_id, &wide_id)) {
    if (error_detail)
      *error_detail = "Invalid skin ID encoding";
    return false;
  }

  const fs::path skins_dir = root_dir / L"skins";
  const fs::path skin_dir = skins_dir / wide_id;
  const fs::path file_path = skin_dir / filename;

  std::wstring final_skins_dir;
  std::wstring final_skin_dir;
  if (!VerifyDirectoryNoReparse(skins_dir, &final_skins_dir, error_detail))
    return false;
  if (!VerifyDirectoryNoReparse(skin_dir, &final_skin_dir, error_detail))
    return false;

  // Verify skin_dir is a direct child of skins_dir.
  std::wstring expected_skin_dir = final_skins_dir;
  if (!expected_skin_dir.empty() && expected_skin_dir.back() != L'\\')
    expected_skin_dir.push_back(L'\\');
  expected_skin_dir.append(wide_id);
  if (!EqualsCaseInsensitiveAsciiOrWin(final_skin_dir, expected_skin_dir)) {
    if (error_detail)
      *error_detail = "Skin directory escapes expected root";
    return false;
  }

  HandleGuard fh;
  fh.h = CreateFileW(file_path.c_str(), GENERIC_READ,
                     FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                     OPEN_EXISTING,
                     FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                     nullptr);
  if (fh.h == INVALID_HANDLE_VALUE) {
    if (error_detail)
      *error_detail = "Failed to open skin file";
    return false;
  }

  if (GetFileType(fh.h) != FILE_TYPE_DISK) {
    if (error_detail)
      *error_detail = "Skin file is not a regular disk file";
    return false;
  }

  BY_HANDLE_FILE_INFORMATION info{};
  if (!GetFileInformationByHandle(fh.h, &info)) {
    if (error_detail)
      *error_detail = "Failed to query skin file metadata";
    return false;
  }
  if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
    if (error_detail)
      *error_detail = "Reparse points and directories are not valid skin files";
    return false;
  }

  std::wstring final_file_path;
  if (!GetFinalPath(fh.h, &final_file_path)) {
    if (error_detail)
      *error_detail = "Failed to resolve final skin file path";
    return false;
  }

  std::wstring expected_file_path = final_skin_dir;
  if (!expected_file_path.empty() && expected_file_path.back() != L'\\')
    expected_file_path.push_back(L'\\');
  expected_file_path.append(filename);
  if (!EqualsCaseInsensitiveAsciiOrWin(final_file_path, expected_file_path)) {
    if (error_detail)
      *error_detail = "Skin file escapes skin directory";
    return false;
  }

  const uint64_t file_size =
      (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
  if (file_size > max_file_bytes) {
    if (error_detail)
      *error_detail = "Skin file exceeds maximum allowed size";
    return false;
  }

  uint64_t rev = kFnvOffsetBasis;
  FnvUpdatePod(&rev, file_size);
  FnvUpdatePod(&rev, info.ftLastWriteTime.dwLowDateTime);
  FnvUpdatePod(&rev, info.ftLastWriteTime.dwHighDateTime);
  FnvUpdatePod(&rev, info.dwVolumeSerialNumber);
  FnvUpdatePod(&rev, info.nFileIndexLow);
  FnvUpdatePod(&rev, info.nFileIndexHigh);
  if (rev == 0)
    rev = 1;

  if (out_meta) {
    out_meta->file_size = file_size;
    out_meta->revision_token = rev;
  }

  if (out_bytes) {
    std::string content;
    content.reserve(static_cast<size_t>(file_size));
    char chunk[8192];
    uint64_t total_read = 0;
    for (;;) {
      DWORD bytes_read = 0;
      if (!ReadFile(fh.h, chunk, sizeof(chunk), &bytes_read, nullptr)) {
        if (error_detail)
          *error_detail = "Failed reading skin file";
        return false;
      }
      if (bytes_read == 0)
        break;
      total_read += bytes_read;
      if (total_read > max_file_bytes) {
        if (error_detail)
          *error_detail = "Skin file grew beyond maximum allowed size";
        return false;
      }
      content.append(chunk, bytes_read);
    }
    *out_bytes = std::move(content);
  }

  return true;
}

SkinResolveResult ResolveSkinFromDirectories(
    const fs::path& user_dir,
    const fs::path& shared_dir,
    const std::string& skin_id,
    SkinThemePreference theme_pref,
    bool system_dark_mode,
    const SkinColorOverrides& light_overrides,
    const SkinColorOverrides& dark_overrides) {
  SkinResolveResult res;
  if (skin_id.empty()) {
    res.status = SkinResolveStatus::kDisabled;
    return res;
  }
  if (!IsValidSkinId(skin_id)) {
    res.status = SkinResolveStatus::kInvalidId;
    res.error_detail = "Invalid skin ID";
    return res;
  }

  std::wstring wide_id;
  if (!Utf8ToWideStrictLocal(skin_id, &wide_id)) {
    res.status = SkinResolveStatus::kInvalidId;
    res.error_detail = "Invalid skin ID encoding";
    return res;
  }

  // Discovery order: user shadows shared completely.
  // If <user_dir>/skins/<id> exists (even if invalid, broken, or a reparse
  // point), commit to user root and do NOT fall back to shared.
  SkinRootKind chosen_root = SkinRootKind::User;
  fs::path chosen_dir;
  bool found_candidate = false;

  if (!user_dir.empty()) {
    const fs::path user_skins = user_dir / L"skins";
    const DWORD skins_attrs = GetFileAttributesW(user_skins.c_str());
    if (skins_attrs != INVALID_FILE_ATTRIBUTES) {
      if ((skins_attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        res.status = SkinResolveStatus::kUnsafePath;
        res.error_detail = "User skins directory is a reparse point";
        return res;
      }
      const fs::path user_entry = user_skins / wide_id;
      const DWORD entry_attrs = GetFileAttributesW(user_entry.c_str());
      if (entry_attrs != INVALID_FILE_ATTRIBUTES) {
        chosen_root = SkinRootKind::User;
        chosen_dir = user_dir;
        found_candidate = true;
      } else {
        const DWORD gle = GetLastError();
        if (gle != ERROR_FILE_NOT_FOUND && gle != ERROR_PATH_NOT_FOUND) {
          res.status = SkinResolveStatus::kAccessDenied;
          res.error_detail = "Cannot inspect user skin directory";
          return res;
        }
      }
    } else {
      const DWORD gle = GetLastError();
      if (gle != ERROR_FILE_NOT_FOUND && gle != ERROR_PATH_NOT_FOUND) {
        res.status = SkinResolveStatus::kAccessDenied;
        res.error_detail = "Cannot inspect user skins directory";
        return res;
      }
    }
  }

  if (!found_candidate && !shared_dir.empty()) {
    const fs::path shared_entry = shared_dir / L"skins" / wide_id;
    const DWORD entry_attrs = GetFileAttributesW(shared_entry.c_str());
    if (entry_attrs != INVALID_FILE_ATTRIBUTES) {
      chosen_root = SkinRootKind::Shared;
      chosen_dir = shared_dir;
      found_candidate = true;
    }
  }

  if (!found_candidate) {
    res.status = SkinResolveStatus::kNotFound;
    res.error_detail = "Skin directory not found";
    return res;
  }

  SafeFileMetadata manifest_meta;
  std::string manifest_bytes;
  if (!ReadSafeSkinFile(chosen_dir, skin_id, L"skin.yaml",
                        kSkinManifestMaxBytes, &manifest_meta, &manifest_bytes,
                        &res.error_detail)) {
    res.status = SkinResolveStatus::kInvalidManifest;
    return res;
  }

  SkinManifest manifest;
  if (!ParseSkinManifestYaml(manifest_bytes, skin_id, &manifest,
                             &res.error_detail)) {
    res.status = SkinResolveStatus::kInvalidManifest;
    return res;
  }

  const SkinVariant variant = ResolveSkinVariant(theme_pref, system_dark_mode);
  const SkinVariantSpec& spec =
      (variant == SkinVariant::Dark) ? manifest.dark : manifest.light;

  SkinStyle style;
  style.version = kSkinFormatVersion;
  style.root = chosen_root;
  style.skin_id = skin_id;
  style.variant = variant;

  if (spec.has_background()) {
    SafeFileMetadata bg_meta;
    if (!ReadSafeSkinFile(chosen_dir, skin_id, spec.background_image,
                          kSkinImageMaxFileBytes, &bg_meta, nullptr,
                          &res.error_detail) ||
        bg_meta.file_size == 0) {
      res.status = SkinResolveStatus::kMissingAsset;
      if (res.error_detail.empty())
        res.error_detail = "Background image file is empty";
      return res;
    }
    style.has_background = true;
    style.background.asset.root = chosen_root;
    style.background.asset.skin_id = skin_id;
    style.background.asset.filename = spec.background_image;
    style.background.asset.file_size = bg_meta.file_size;
    style.background.asset.revision = bg_meta.revision_token;
    style.background.mode = spec.background_mode;
    style.background.slice = spec.background_slice;
    style.background.padding = spec.background_padding;
  }

  if (spec.has_sprite()) {
    SafeFileMetadata sp_meta;
    if (!ReadSafeSkinFile(chosen_dir, skin_id, spec.sprite_image,
                          kSkinImageMaxFileBytes, &sp_meta, nullptr,
                          &res.error_detail) ||
        sp_meta.file_size == 0) {
      res.status = SkinResolveStatus::kMissingAsset;
      if (res.error_detail.empty())
        res.error_detail = "Sprite image file is empty";
      return res;
    }
    style.has_sprite = true;
    style.sprite.asset.root = chosen_root;
    style.sprite.asset.skin_id = skin_id;
    style.sprite.asset.filename = spec.sprite_image;
    style.sprite.asset.file_size = sp_meta.file_size;
    style.sprite.asset.revision = sp_meta.revision_token;
    style.sprite.anchor = spec.sprite_anchor;
    style.sprite.pivot = spec.sprite_pivot;
    style.sprite.offset_x = spec.sprite_offset_x;
    style.sprite.offset_y = spec.sprite_offset_y;
    style.sprite.scale_thousandths = spec.sprite_scale_thousandths;
    style.sprite.z_order = spec.sprite_z_order;
  }

  // Color precedence: skin variant colors -> style/skin_colors ->
  // (when dark variant active) style/skin_colors_dark.
  style.color_mask = spec.colors.mask;
  style.colors = spec.colors.colors;
  OverlayColorOverrides(&style.color_mask, &style.colors, light_overrides);
  if (variant == SkinVariant::Dark) {
    OverlayColorOverrides(&style.color_mask, &style.colors, dark_overrides);
  }

  style.revision = ComputeSkinRevision(manifest_bytes, style);
  if (!IsValidSkinStyle(style)) {
    res.status = SkinResolveStatus::kInvalidManifest;
    res.error_detail = "Resolved skin failed validation";
    return res;
  }

  res.status = SkinResolveStatus::kOk;
  res.skin = std::make_shared<const SkinStyle>(std::move(style));
  return res;
}

SkinStylePtr ResolveSkinFromRimeConfig(RimeApi* api,
                                       RimeConfig* config,
                                       bool system_dark_mode,
                                       const fs::path& user_dir,
                                       const fs::path& shared_dir) {
  if (!api || !config)
    return nullptr;

  char skin_buf[256] = {};
  if (!api->config_get_string(config, "style/skin", skin_buf,
                              sizeof(skin_buf) - 1) ||
      skin_buf[0] == '\0') {
    return nullptr;
  }

  char theme_buf[64] = {};
  SkinThemePreference theme_pref = SkinThemePreference::Auto;
  if (api->config_get_string(config, "style/skin_theme", theme_buf,
                             sizeof(theme_buf) - 1)) {
    theme_pref = ParseSkinThemePreference(theme_buf);
  }

  SkinColorOverrides light_overrides;
  SkinColorOverrides dark_overrides;
  ColorFormat light_fmt = COLOR_ABGR;
  ReadRimeColorOverrides(api, config, "style/skin_colors", COLOR_ABGR,
                         &light_overrides, &light_fmt);
  ReadRimeColorOverrides(api, config, "style/skin_colors_dark", light_fmt,
                         &dark_overrides, nullptr);

  SkinResolveResult resolved = ResolveSkinFromDirectories(
      user_dir, shared_dir, std::string(skin_buf), theme_pref, system_dark_mode,
      light_overrides, dark_overrides);
  return resolved.status == SkinResolveStatus::kOk ? resolved.skin : nullptr;
}

bool TryResolveSchemaSkinOverride(RimeApi* api,
                                  RimeConfig* schema_config,
                                  bool system_dark_mode,
                                  const fs::path& user_dir,
                                  const fs::path& shared_dir,
                                  SkinStylePtr* out_skin) {
  if (!api || !schema_config || !out_skin)
    return false;
  char skin_buf[256] = {};
  if (!api->config_get_string(schema_config, "style/skin", skin_buf,
                              sizeof(skin_buf) - 1)) {
    return false;
  }
  *out_skin = ResolveSkinFromRimeConfig(api, schema_config, system_dark_mode,
                                        user_dir, shared_dir);
  return true;
}

}  // namespace weasel
