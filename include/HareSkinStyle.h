// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>

namespace weasel {

constexpr uint32_t kSkinFormatVersion = 1;

constexpr size_t kSkinIdMaxLength = 64;
constexpr size_t kSkinMetadataMaxChars = 128;
constexpr size_t kSkinAssetFilenameMaxUnits = 128;

constexpr size_t kSkinManifestMaxBytes = 64 * 1024;
constexpr int kSkinYamlMaxDepth = 8;
constexpr int kSkinYamlMaxScalars = 256;

constexpr int kSkinPaddingMin = 0;
constexpr int kSkinPaddingMax = 256;
constexpr int kSkinOffsetMin = -4096;
constexpr int kSkinOffsetMax = 4096;
constexpr int kSkinScaleThousandthsMin = 50;
constexpr int kSkinScaleThousandthsMax = 4000;
constexpr int kSkinScaleThousandthsDefault = 1000;
constexpr double kSkinScaleMin = 0.05;
constexpr double kSkinScaleMax = 4.0;

constexpr uint32_t kSkinImageMaxDimension = 4096;
constexpr uint64_t kSkinImageMaxPixels = 8388608ULL;
constexpr uint64_t kSkinCombinedMaxPixels = 12582912ULL;
constexpr uint64_t kSkinImageMaxFileBytes = 16ULL * 1024 * 1024;
constexpr uint32_t kSkinSurfaceMaxDimension = 8192;
constexpr uint64_t kSkinSurfaceMaxPixels = 16777216ULL;

constexpr size_t kSkinColorCount = 22;
constexpr uint32_t kSkinColorAllMask = (1u << kSkinColorCount) - 1u;

constexpr size_t kSkinWireMaxLength = 4096;

enum class SkinRootKind : uint8_t {
  User = 0,
  Shared = 1,
};

enum class SkinBgMode : uint8_t {
  Stretch = 0,
  NineSlice = 1,
};

enum class SkinAnchor : uint8_t {
  TopLeft = 0,
  Top = 1,
  TopRight = 2,
  Left = 3,
  Center = 4,
  Right = 5,
  BottomLeft = 6,
  Bottom = 7,
  BottomRight = 8,
};

enum class SkinSpriteZOrder : uint8_t {
  BehindText = 0,
  Foreground = 1,
};

enum class SkinThemePreference : uint8_t {
  Auto = 0,
  Light = 1,
  Dark = 2,
};

enum class SkinVariant : uint8_t {
  Light = 0,
  Dark = 1,
};

struct SkinInsets {
  int left = 0;
  int top = 0;
  int right = 0;
  int bottom = 0;

  bool operator==(const SkinInsets& rhs) const {
    return left == rhs.left && top == rhs.top && right == rhs.right &&
           bottom == rhs.bottom;
  }
  bool operator!=(const SkinInsets& rhs) const { return !(*this == rhs); }
};

struct SkinAssetRef {
  SkinRootKind root = SkinRootKind::User;
  std::string skin_id;
  std::wstring filename;
  uint32_t width = 0;
  uint32_t height = 0;
  uint64_t file_size = 0;
  uint64_t revision = 0;

  bool empty() const { return filename.empty(); }

  bool operator==(const SkinAssetRef& rhs) const {
    return root == rhs.root && skin_id == rhs.skin_id &&
           filename == rhs.filename && width == rhs.width &&
           height == rhs.height && file_size == rhs.file_size &&
           revision == rhs.revision;
  }
  bool operator!=(const SkinAssetRef& rhs) const { return !(*this == rhs); }
};

struct SkinBackground {
  SkinAssetRef asset;
  SkinBgMode mode = SkinBgMode::Stretch;
  SkinInsets slice;
  SkinInsets padding;

  bool has_image() const { return !asset.empty(); }

  bool operator==(const SkinBackground& rhs) const {
    return asset == rhs.asset && mode == rhs.mode && slice == rhs.slice &&
           padding == rhs.padding;
  }
  bool operator!=(const SkinBackground& rhs) const { return !(*this == rhs); }
};

struct SkinSprite {
  SkinAssetRef asset;
  SkinAnchor anchor = SkinAnchor::TopRight;
  SkinAnchor pivot = SkinAnchor::BottomLeft;
  int offset_x = 0;
  int offset_y = 0;
  int scale_thousandths = kSkinScaleThousandthsDefault;
  SkinSpriteZOrder z_order = SkinSpriteZOrder::BehindText;

  bool has_image() const { return !asset.empty(); }
  double scale() const {
    return static_cast<double>(scale_thousandths) / 1000.0;
  }

  bool operator==(const SkinSprite& rhs) const {
    return asset == rhs.asset && anchor == rhs.anchor && pivot == rhs.pivot &&
           offset_x == rhs.offset_x && offset_y == rhs.offset_y &&
           scale_thousandths == rhs.scale_thousandths &&
           z_order == rhs.z_order;
  }
  bool operator!=(const SkinSprite& rhs) const { return !(*this == rhs); }
};

struct SkinStyle {
  uint32_t version = kSkinFormatVersion;
  SkinRootKind root = SkinRootKind::User;
  std::string skin_id;
  SkinVariant variant = SkinVariant::Light;
  uint64_t revision = 0;
  bool has_background = false;
  SkinBackground background;
  bool has_sprite = false;
  SkinSprite sprite;
  uint32_t color_mask = 0;
  std::array<uint32_t, kSkinColorCount> colors{};

  bool has_any_image() const {
    return (has_background && background.has_image()) ||
           (has_sprite && sprite.has_image());
  }

  bool operator==(const SkinStyle& rhs) const {
    return version == rhs.version && root == rhs.root &&
           skin_id == rhs.skin_id && variant == rhs.variant &&
           revision == rhs.revision && has_background == rhs.has_background &&
           (!has_background || background == rhs.background) &&
           has_sprite == rhs.has_sprite &&
           (!has_sprite || sprite == rhs.sprite) &&
           color_mask == rhs.color_mask && colors == rhs.colors;
  }
  bool operator!=(const SkinStyle& rhs) const { return !(*this == rhs); }
};

using SkinStylePtr = std::shared_ptr<const SkinStyle>;

inline bool SkinStyleEqual(const SkinStylePtr& a, const SkinStylePtr& b) {
  if (a == b)
    return true;
  if (!a || !b)
    return false;
  return *a == *b;
}

inline bool IsReservedWindowsDeviceName(const std::wstring& name) {
  size_t stem_end = name.find(L'.');
  if (stem_end == std::wstring::npos)
    stem_end = name.size();
  while (stem_end > 0 && name[stem_end - 1] == L' ')
    --stem_end;
  if (stem_end != 3 && stem_end != 4)
    return false;

  char upper[4] = {};
  for (size_t i = 0; i < stem_end; ++i) {
    wchar_t c = name[i];
    if (c > 0x7F)
      return false;
    if (c >= L'a' && c <= L'z')
      c = static_cast<wchar_t>(c - L'a' + L'A');
    upper[i] = static_cast<char>(c);
  }

  if (stem_end == 3) {
    return (upper[0] == 'C' && upper[1] == 'O' && upper[2] == 'N') ||
           (upper[0] == 'P' && upper[1] == 'R' && upper[2] == 'N') ||
           (upper[0] == 'A' && upper[1] == 'U' && upper[2] == 'X') ||
           (upper[0] == 'N' && upper[1] == 'U' && upper[2] == 'L');
  }
  if (upper[3] >= '1' && upper[3] <= '9') {
    return (upper[0] == 'C' && upper[1] == 'O' && upper[2] == 'M') ||
           (upper[0] == 'L' && upper[1] == 'P' && upper[2] == 'T');
  }
  return false;
}

inline bool IsValidSkinId(const std::string& id) {
  if (id.empty() || id.size() > kSkinIdMaxLength)
    return false;
  const unsigned char first = static_cast<unsigned char>(id[0]);
  if (!((first >= 'a' && first <= 'z') || (first >= '0' && first <= '9')))
    return false;
  std::wstring wide;
  wide.reserve(id.size());
  for (char ch : id) {
    const unsigned char c = static_cast<unsigned char>(ch);
    const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                    c == '_' || c == '-';
    if (!ok)
      return false;
    wide.push_back(static_cast<wchar_t>(c));
  }
  return !IsReservedWindowsDeviceName(wide);
}

inline bool IsValidSkinAssetFilename(const std::wstring& filename) {
  if (filename.empty() || filename.size() > kSkinAssetFilenameMaxUnits)
    return false;
  if (filename == L"." || filename == L"..")
    return false;
  if (filename.back() == L' ' || filename.back() == L'.')
    return false;

  for (size_t i = 0; i < filename.size(); ++i) {
    const wchar_t c = filename[i];
    if (c < 0x20 || c == 0x7F)
      return false;
    switch (c) {
      case L'/':
      case L'\\':
      case L':':
      case L'*':
      case L'?':
      case L'"':
      case L'<':
      case L'>':
      case L'|':
        return false;
      default:
        break;
    }
    if (c >= 0xD800 && c <= 0xDBFF) {
      if (i + 1 >= filename.size())
        return false;
      const wchar_t low = filename[i + 1];
      if (low < 0xDC00 || low > 0xDFFF)
        return false;
      ++i;
    } else if (c >= 0xDC00 && c <= 0xDFFF) {
      return false;
    }
  }

  return !IsReservedWindowsDeviceName(filename);
}

inline bool IsValidSkinInsets(const SkinInsets& insets,
                              int min_val,
                              int max_val) {
  return insets.left >= min_val && insets.left <= max_val &&
         insets.top >= min_val && insets.top <= max_val &&
         insets.right >= min_val && insets.right <= max_val &&
         insets.bottom >= min_val && insets.bottom <= max_val;
}

inline bool IsValidSkinAssetRef(const SkinAssetRef& asset) {
  if (asset.root != SkinRootKind::User && asset.root != SkinRootKind::Shared)
    return false;
  if (!IsValidSkinId(asset.skin_id))
    return false;
  if (!IsValidSkinAssetFilename(asset.filename))
    return false;
  if (asset.width > kSkinImageMaxDimension ||
      asset.height > kSkinImageMaxDimension)
    return false;
  if ((asset.width == 0) != (asset.height == 0))
    return false;
  if (static_cast<uint64_t>(asset.width) * asset.height > kSkinImageMaxPixels)
    return false;
  if (asset.file_size > kSkinImageMaxFileBytes)
    return false;
  return true;
}

inline bool IsValidSkinBackground(const SkinBackground& bg) {
  if (bg.mode != SkinBgMode::Stretch && bg.mode != SkinBgMode::NineSlice)
    return false;
  if (!IsValidSkinInsets(bg.slice, 0,
                         static_cast<int>(kSkinImageMaxDimension)))
    return false;
  if (!IsValidSkinInsets(bg.padding, kSkinPaddingMin, kSkinPaddingMax))
    return false;
  if (bg.has_image()) {
    if (!IsValidSkinAssetRef(bg.asset))
      return false;
    if (bg.mode == SkinBgMode::NineSlice && bg.asset.width > 0 &&
        bg.asset.height > 0) {
      if (static_cast<int64_t>(bg.slice.left) + bg.slice.right >=
          static_cast<int64_t>(bg.asset.width))
        return false;
      if (static_cast<int64_t>(bg.slice.top) + bg.slice.bottom >=
          static_cast<int64_t>(bg.asset.height))
        return false;
    }
  }
  return true;
}

inline bool IsValidSkinSprite(const SkinSprite& sp) {
  if (static_cast<uint8_t>(sp.anchor) >
          static_cast<uint8_t>(SkinAnchor::BottomRight) ||
      static_cast<uint8_t>(sp.pivot) >
          static_cast<uint8_t>(SkinAnchor::BottomRight))
    return false;
  if (sp.z_order != SkinSpriteZOrder::BehindText &&
      sp.z_order != SkinSpriteZOrder::Foreground)
    return false;
  if (sp.offset_x < kSkinOffsetMin || sp.offset_x > kSkinOffsetMax ||
      sp.offset_y < kSkinOffsetMin || sp.offset_y > kSkinOffsetMax)
    return false;
  if (sp.scale_thousandths < kSkinScaleThousandthsMin ||
      sp.scale_thousandths > kSkinScaleThousandthsMax)
    return false;
  if (sp.has_image() && !IsValidSkinAssetRef(sp.asset))
    return false;
  return true;
}

inline bool IsValidSkinStyle(const SkinStyle& style) {
  if (style.version != kSkinFormatVersion)
    return false;
  if (style.root != SkinRootKind::User && style.root != SkinRootKind::Shared)
    return false;
  if (style.variant != SkinVariant::Light && style.variant != SkinVariant::Dark)
    return false;
  if (!IsValidSkinId(style.skin_id))
    return false;
  if (!style.has_any_image())
    return false;
  if ((style.color_mask & ~kSkinColorAllMask) != 0)
    return false;
  for (size_t i = 0; i < kSkinColorCount; ++i) {
    if (((style.color_mask & (1u << i)) == 0) && style.colors[i] != 0)
      return false;
  }

  uint64_t total_pixels = 0;
  if (style.has_background) {
    if (!style.background.has_image())
      return false;
    if (style.background.asset.root != style.root ||
        style.background.asset.skin_id != style.skin_id)
      return false;
    if (!IsValidSkinBackground(style.background))
      return false;
    total_pixels += static_cast<uint64_t>(style.background.asset.width) *
                    style.background.asset.height;
  }
  if (style.has_sprite) {
    if (!style.sprite.has_image())
      return false;
    if (style.sprite.asset.root != style.root ||
        style.sprite.asset.skin_id != style.skin_id)
      return false;
    if (!IsValidSkinSprite(style.sprite))
      return false;
    total_pixels += static_cast<uint64_t>(style.sprite.asset.width) *
                    style.sprite.asset.height;
  }
  if (total_pixels > kSkinCombinedMaxPixels)
    return false;
  return true;
}

}  // namespace weasel
