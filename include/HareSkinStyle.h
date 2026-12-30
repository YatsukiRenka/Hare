// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace weasel {

constexpr uint32_t kSkinFormatVersion = 1;

constexpr size_t kSkinIdMaxLength = 64;
constexpr size_t kSkinMetadataMaxChars = 128;
constexpr size_t kSkinAssetFilenameMaxUnits = 128;

constexpr size_t kSkinManifestMaxBytes = 64 * 1024;
constexpr int kSkinYamlMaxDepth = 8;
constexpr int kSkinYamlMaxScalars = 256;
constexpr int kSkinManifestMaxScalars = 512;

constexpr int kSkinPaddingMin = 0;
constexpr int kSkinPaddingMax = 512;
constexpr int kSkinOffsetMin = -4096;
constexpr int kSkinOffsetMax = 4096;
constexpr int kSkinScaleThousandthsMin = 50;
constexpr int kSkinScaleThousandthsMax = 4000;
constexpr int kSkinScaleThousandthsDefault = 1000;
constexpr double kSkinScaleMin = 0.05;
constexpr double kSkinScaleMax = 4.0;

constexpr size_t kSkinMaxSprites = 4;

constexpr uint32_t kSkinApngMaxFrames = 64;
constexpr uint32_t kSkinApngMaxChunks = 16384;
constexpr uint64_t kSkinApngMaxMemoryBytes = 32ULL * 1024 * 1024;
constexpr uint32_t kSkinApngMinDelayMs = 20;
constexpr uint32_t kSkinApngMaxDelayMs = 60000;

constexpr int kSkinLayoutSpacingMin = 0;
constexpr int kSkinLayoutSpacingMax = 512;
constexpr int kSkinLayoutMarginMin = 0;
constexpr int kSkinLayoutMarginMax = 512;
constexpr int kSkinLayoutMinSizeMin = 0;
constexpr int kSkinLayoutMinSizeMax = 4096;
constexpr int kSkinLayoutChromeMin = 0;
constexpr int kSkinLayoutChromeMax = 256;
constexpr size_t kSkinLayoutFontFaceMaxUnits = 128;
constexpr int kSkinLayoutFontPointMin = 1;
constexpr int kSkinLayoutFontPointMax = 96;
constexpr size_t kSkinLayoutLabelFormatMaxUnits = 32;
constexpr int kSkinLayoutSeparatorInsetMin = 0;
constexpr int kSkinLayoutSeparatorInsetMax = 512;
constexpr int kSkinLayoutRowMarginMin = 0;
constexpr int kSkinLayoutRowMarginMax = 512;
constexpr int kSkinLayoutRowFontSizeMin = 1;
constexpr int kSkinLayoutRowFontSizeMax = 128;

constexpr uint32_t kSkinImageMaxDimension = 4096;
constexpr uint64_t kSkinImageMaxPixels = 8388608ULL;
constexpr uint64_t kSkinCombinedMaxPixels = 12582912ULL;
constexpr uint64_t kSkinImageMaxFileBytes = 16ULL * 1024 * 1024;
constexpr uint32_t kSkinSurfaceMaxDimension = 8192;
constexpr uint64_t kSkinSurfaceMaxPixels = 16777216ULL;

constexpr size_t kSkinColorCount = 22;
constexpr uint32_t kSkinColorAllMask = (1u << kSkinColorCount) - 1u;

constexpr size_t kSkinWireMaxLength = 4096;
constexpr size_t kSkinWireV2MaxDecodedBytes = 3070;

enum class SkinRootKind : uint8_t {
  User = 0,
  Shared = 1,
};

enum class SkinBgMode : uint8_t {
  Stretch = 0,
  NineSlice = 1,
};

enum class SkinBgRepeat : uint8_t {
  Stretch = 0,
  Tile = 1,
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
  SkinBgRepeat repeat_x = SkinBgRepeat::Stretch;
  SkinBgRepeat repeat_y = SkinBgRepeat::Stretch;
  SkinInsets slice;
  SkinInsets padding;

  bool has_image() const { return !asset.empty(); }

  bool operator==(const SkinBackground& rhs) const {
    return asset == rhs.asset && mode == rhs.mode && repeat_x == rhs.repeat_x &&
           repeat_y == rhs.repeat_y && slice == rhs.slice &&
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

struct SkinRowLayout {
  bool present = false;
  // Stored in SkinInsets (left, top, right, bottom); YAML/wire order is
  // Sogou [top, bottom, left, right].
  SkinInsets preedit_margins;
  SkinInsets candidate_margins;
  int font_size_px = 0;

  bool operator==(const SkinRowLayout& rhs) const {
    if (present != rhs.present)
      return false;
    if (!present)
      return true;
    return preedit_margins == rhs.preedit_margins &&
           candidate_margins == rhs.candidate_margins &&
           font_size_px == rhs.font_size_px;
  }
  bool operator!=(const SkinRowLayout& rhs) const { return !(*this == rhs); }
};

constexpr uint32_t kSkinLayoutInlinePreedit = 1u << 0;
constexpr uint32_t kSkinLayoutHorizontal = 1u << 1;
constexpr uint32_t kSkinLayoutSpacing = 1u << 2;
constexpr uint32_t kSkinLayoutCandidateSpacing = 1u << 3;
constexpr uint32_t kSkinLayoutHiliteSpacing = 1u << 4;
constexpr uint32_t kSkinLayoutMarginX = 1u << 5;
constexpr uint32_t kSkinLayoutMarginY = 1u << 6;
constexpr uint32_t kSkinLayoutHilitePaddingX = 1u << 7;
constexpr uint32_t kSkinLayoutHilitePaddingY = 1u << 8;
constexpr uint32_t kSkinLayoutMinWidth = 1u << 9;
constexpr uint32_t kSkinLayoutMinHeight = 1u << 10;
constexpr uint32_t kSkinLayoutBorder = 1u << 11;
constexpr uint32_t kSkinLayoutRoundCorner = 1u << 12;
constexpr uint32_t kSkinLayoutRoundCornerEx = 1u << 13;
constexpr uint32_t kSkinLayoutShadowRadius = 1u << 14;
constexpr uint32_t kSkinLayoutFontFace = 1u << 15;
constexpr uint32_t kSkinLayoutFontPoint = 1u << 16;
constexpr uint32_t kSkinLayoutLabelFormat = 1u << 17;
constexpr uint32_t kSkinLayoutSeparatorColor = 1u << 18;
constexpr uint32_t kSkinLayoutSeparatorLeft = 1u << 19;
constexpr uint32_t kSkinLayoutSeparatorRight = 1u << 20;
constexpr uint32_t kSkinLayoutAllMask = (1u << 21) - 1u;

struct SkinLayoutOverrides {
  uint32_t mask = 0;
  bool inline_preedit = false;
  bool horizontal = false;
  int spacing = 0;
  int candidate_spacing = 0;
  int hilite_spacing = 0;
  int margin_x = 0;
  int margin_y = 0;
  int hilite_padding_x = 0;
  int hilite_padding_y = 0;
  int min_width = 0;
  int min_height = 0;
  int border = 0;
  int round_corner = 0;
  int round_corner_ex = 0;
  int shadow_radius = 0;
  std::wstring font_face;
  int font_point = 0;
  std::wstring label_format;
  uint32_t separator_color = 0;
  int separator_left = 0;
  int separator_right = 0;
  SkinRowLayout rows;

  bool has(uint32_t bit) const { return (mask & bit) != 0; }
  bool has_any() const { return mask != 0 || rows.present; }

  bool operator==(const SkinLayoutOverrides& rhs) const {
    if (mask != rhs.mask || rows != rhs.rows)
      return false;
    if (has(kSkinLayoutInlinePreedit) && inline_preedit != rhs.inline_preedit)
      return false;
    if (has(kSkinLayoutHorizontal) && horizontal != rhs.horizontal)
      return false;
    if (has(kSkinLayoutSpacing) && spacing != rhs.spacing)
      return false;
    if (has(kSkinLayoutCandidateSpacing) &&
        candidate_spacing != rhs.candidate_spacing)
      return false;
    if (has(kSkinLayoutHiliteSpacing) && hilite_spacing != rhs.hilite_spacing)
      return false;
    if (has(kSkinLayoutMarginX) && margin_x != rhs.margin_x)
      return false;
    if (has(kSkinLayoutMarginY) && margin_y != rhs.margin_y)
      return false;
    if (has(kSkinLayoutHilitePaddingX) &&
        hilite_padding_x != rhs.hilite_padding_x)
      return false;
    if (has(kSkinLayoutHilitePaddingY) &&
        hilite_padding_y != rhs.hilite_padding_y)
      return false;
    if (has(kSkinLayoutMinWidth) && min_width != rhs.min_width)
      return false;
    if (has(kSkinLayoutMinHeight) && min_height != rhs.min_height)
      return false;
    if (has(kSkinLayoutBorder) && border != rhs.border)
      return false;
    if (has(kSkinLayoutRoundCorner) && round_corner != rhs.round_corner)
      return false;
    if (has(kSkinLayoutRoundCornerEx) &&
        round_corner_ex != rhs.round_corner_ex)
      return false;
    if (has(kSkinLayoutShadowRadius) && shadow_radius != rhs.shadow_radius)
      return false;
    if (has(kSkinLayoutFontFace) && font_face != rhs.font_face)
      return false;
    if (has(kSkinLayoutFontPoint) && font_point != rhs.font_point)
      return false;
    if (has(kSkinLayoutLabelFormat) && label_format != rhs.label_format)
      return false;
    if (has(kSkinLayoutSeparatorColor) &&
        separator_color != rhs.separator_color)
      return false;
    if (has(kSkinLayoutSeparatorLeft) && separator_left != rhs.separator_left)
      return false;
    if (has(kSkinLayoutSeparatorRight) &&
        separator_right != rhs.separator_right)
      return false;
    return true;
  }
  bool operator!=(const SkinLayoutOverrides& rhs) const {
    return !(*this == rhs);
  }
};

struct SkinStyle {
  uint32_t version = kSkinFormatVersion;
  SkinRootKind root = SkinRootKind::User;
  std::string skin_id;
  SkinVariant variant = SkinVariant::Light;
  uint64_t revision = 0;
  bool has_background = false;
  SkinBackground background;
  bool has_preedit_background = false;
  SkinBackground preedit_background;
  std::vector<SkinSprite> sprites;
  uint32_t color_mask = 0;
  std::array<uint32_t, kSkinColorCount> colors{};
  SkinLayoutOverrides layout;

  bool has_sprites() const { return !sprites.empty(); }

  bool has_any_image() const {
    if (has_background && background.has_image())
      return true;
    if (has_preedit_background && preedit_background.has_image())
      return true;
    for (const auto& sp : sprites) {
      if (sp.has_image())
        return true;
    }
    return false;
  }

  bool has_extended_fields() const {
    if (has_preedit_background)
      return true;
    if (sprites.size() > 1)
      return true;
    if (has_background && (background.repeat_x != SkinBgRepeat::Stretch ||
                           background.repeat_y != SkinBgRepeat::Stretch)) {
      return true;
    }
    if (layout.has_any())
      return true;
    return false;
  }

  bool operator==(const SkinStyle& rhs) const {
    return version == rhs.version && root == rhs.root &&
           skin_id == rhs.skin_id && variant == rhs.variant &&
           revision == rhs.revision && has_background == rhs.has_background &&
           (!has_background || background == rhs.background) &&
           has_preedit_background == rhs.has_preedit_background &&
           (!has_preedit_background ||
            preedit_background == rhs.preedit_background) &&
           sprites == rhs.sprites && color_mask == rhs.color_mask &&
           colors == rhs.colors && layout == rhs.layout;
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

inline bool IsValidSkinUtf16Text(const std::wstring& text) {
  for (size_t i = 0; i < text.size(); ++i) {
    const wchar_t c = text[i];
    if (c < 0x20 || c == 0x7F)
      return false;
    if (c >= 0xD800 && c <= 0xDBFF) {
      if (i + 1 >= text.size())
        return false;
      const wchar_t low = text[i + 1];
      if (low < 0xDC00 || low > 0xDFFF)
        return false;
      ++i;
    } else if (c >= 0xDC00 && c <= 0xDFFF) {
      return false;
    }
  }
  return true;
}

inline bool IsValidSkinFontFace(const std::wstring& face) {
  if (face.empty() || face.size() > kSkinLayoutFontFaceMaxUnits)
    return false;
  if (!IsValidSkinUtf16Text(face))
    return false;
  size_t pos = 0;
  size_t entries = 0;
  while (pos <= face.size()) {
    size_t comma = face.find(L',', pos);
    const size_t end = (comma == std::wstring::npos) ? face.size() : comma;
    size_t colon = face.find(L':', pos);
    const size_t fam_end =
        (colon == std::wstring::npos || colon > end) ? end : colon;
    size_t a = pos;
    size_t b = fam_end;
    while (a < b && face[a] == L' ')
      ++a;
    while (b > a && face[b - 1] == L' ')
      --b;
    if (a == b)
      return false;
    ++entries;
    if (comma == std::wstring::npos)
      break;
    pos = comma + 1;
  }
  return entries > 0;
}

inline bool IsValidSkinLabelFormat(const std::wstring& fmt) {
  if (fmt.empty() || fmt.size() > kSkinLayoutLabelFormatMaxUnits)
    return false;
  if (!IsValidSkinUtf16Text(fmt))
    return false;
  int s_count = 0;
  for (size_t i = 0; i < fmt.size(); ++i) {
    if (fmt[i] == L'%') {
      if (i + 1 >= fmt.size())
        return false;
      const wchar_t next = fmt[i + 1];
      if (next == L'%') {
        ++i;
      } else if (next == L's') {
        ++s_count;
        ++i;
      } else {
        return false;
      }
    }
  }
  return s_count == 1;
}

inline bool IsValidSkinRowLayout(const SkinRowLayout& rows) {
  if (!rows.present)
    return true;
  if (!IsValidSkinInsets(rows.preedit_margins, kSkinLayoutRowMarginMin,
                         kSkinLayoutRowMarginMax))
    return false;
  if (!IsValidSkinInsets(rows.candidate_margins, kSkinLayoutRowMarginMin,
                         kSkinLayoutRowMarginMax))
    return false;
  if (rows.font_size_px < kSkinLayoutRowFontSizeMin ||
      rows.font_size_px > kSkinLayoutRowFontSizeMax)
    return false;
  return true;
}

inline bool IsValidSkinLayoutOverrides(const SkinLayoutOverrides& layout) {
  if ((layout.mask & ~kSkinLayoutAllMask) != 0)
    return false;
  auto in_range = [](int v, int lo, int hi) { return v >= lo && v <= hi; };
  if (layout.has(kSkinLayoutSpacing) &&
      !in_range(layout.spacing, kSkinLayoutSpacingMin, kSkinLayoutSpacingMax))
    return false;
  if (layout.has(kSkinLayoutCandidateSpacing) &&
      !in_range(layout.candidate_spacing, kSkinLayoutSpacingMin,
                kSkinLayoutSpacingMax))
    return false;
  if (layout.has(kSkinLayoutHiliteSpacing) &&
      !in_range(layout.hilite_spacing, kSkinLayoutSpacingMin,
                kSkinLayoutSpacingMax))
    return false;
  if (layout.has(kSkinLayoutMarginX) &&
      !in_range(layout.margin_x, kSkinLayoutMarginMin, kSkinLayoutMarginMax))
    return false;
  if (layout.has(kSkinLayoutMarginY) &&
      !in_range(layout.margin_y, kSkinLayoutMarginMin, kSkinLayoutMarginMax))
    return false;
  if (layout.has(kSkinLayoutHilitePaddingX) &&
      !in_range(layout.hilite_padding_x, kSkinLayoutMarginMin,
                kSkinLayoutMarginMax))
    return false;
  if (layout.has(kSkinLayoutHilitePaddingY) &&
      !in_range(layout.hilite_padding_y, kSkinLayoutMarginMin,
                kSkinLayoutMarginMax))
    return false;
  if (layout.has(kSkinLayoutMinWidth) &&
      !in_range(layout.min_width, kSkinLayoutMinSizeMin, kSkinLayoutMinSizeMax))
    return false;
  if (layout.has(kSkinLayoutMinHeight) &&
      !in_range(layout.min_height, kSkinLayoutMinSizeMin,
                kSkinLayoutMinSizeMax))
    return false;
  if (layout.has(kSkinLayoutBorder) &&
      !in_range(layout.border, kSkinLayoutChromeMin, kSkinLayoutChromeMax))
    return false;
  if (layout.has(kSkinLayoutRoundCorner) &&
      !in_range(layout.round_corner, kSkinLayoutChromeMin,
                kSkinLayoutChromeMax))
    return false;
  if (layout.has(kSkinLayoutRoundCornerEx) &&
      !in_range(layout.round_corner_ex, kSkinLayoutChromeMin,
                kSkinLayoutChromeMax))
    return false;
  if (layout.has(kSkinLayoutShadowRadius) &&
      !in_range(layout.shadow_radius, kSkinLayoutChromeMin,
                kSkinLayoutChromeMax))
    return false;
  if (layout.has(kSkinLayoutFontFace) &&
      !IsValidSkinFontFace(layout.font_face))
    return false;
  if (layout.has(kSkinLayoutFontPoint) &&
      !in_range(layout.font_point, kSkinLayoutFontPointMin,
                kSkinLayoutFontPointMax))
    return false;
  if (layout.has(kSkinLayoutLabelFormat) &&
      !IsValidSkinLabelFormat(layout.label_format))
    return false;
  if (layout.has(kSkinLayoutSeparatorLeft) &&
      !in_range(layout.separator_left, kSkinLayoutSeparatorInsetMin,
                kSkinLayoutSeparatorInsetMax))
    return false;
  if (layout.has(kSkinLayoutSeparatorRight) &&
      !in_range(layout.separator_right, kSkinLayoutSeparatorInsetMin,
                kSkinLayoutSeparatorInsetMax))
    return false;
  if (!IsValidSkinRowLayout(layout.rows))
    return false;
  return true;
}

inline bool IsValidSkinBackground(const SkinBackground& bg) {
  if (bg.mode != SkinBgMode::Stretch && bg.mode != SkinBgMode::NineSlice)
    return false;
  if (bg.repeat_x != SkinBgRepeat::Stretch && bg.repeat_x != SkinBgRepeat::Tile)
    return false;
  if (bg.repeat_y != SkinBgRepeat::Stretch && bg.repeat_y != SkinBgRepeat::Tile)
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
  if (style.sprites.size() > kSkinMaxSprites)
    return false;
  if ((style.color_mask & ~kSkinColorAllMask) != 0)
    return false;
  for (size_t i = 0; i < kSkinColorCount; ++i) {
    if (((style.color_mask & (1u << i)) == 0) && style.colors[i] != 0)
      return false;
  }
  if (!IsValidSkinLayoutOverrides(style.layout))
    return false;

  uint64_t total_pixels = 0;
  auto check_bg = [&](const SkinBackground& bg) -> bool {
    if (!bg.has_image())
      return false;
    if (bg.asset.root != style.root || bg.asset.skin_id != style.skin_id)
      return false;
    if (!IsValidSkinBackground(bg))
      return false;
    total_pixels +=
        static_cast<uint64_t>(bg.asset.width) * bg.asset.height;
    return true;
  };
  if (style.has_background && !check_bg(style.background))
    return false;
  if (style.has_preedit_background && !check_bg(style.preedit_background))
    return false;

  for (const auto& sp : style.sprites) {
    if (!sp.has_image())
      return false;
    if (sp.asset.root != style.root || sp.asset.skin_id != style.skin_id)
      return false;
    if (!IsValidSkinSprite(sp))
      return false;
    total_pixels +=
        static_cast<uint64_t>(sp.asset.width) * sp.asset.height;
  }
  if (total_pixels > kSkinCombinedMaxPixels)
    return false;
  return true;
}

}  // namespace weasel
