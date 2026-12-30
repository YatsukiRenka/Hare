// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "SsfArchive.h"
#include "../RimeWithWeasel/SkinConfig.h"

#include <HareSkinStyle.h>

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace weasel {

struct SsfIniLimits {
  size_t max_bytes = 256u * 1024u;
  size_t max_lines = 4096;
  size_t max_line_units = 4096;
  size_t max_sections = 128;
  size_t max_assignments = 2048;
};

enum class SsfIniEncoding : uint8_t {
  kUnknown = 0,
  kUtf16LeBom,
  kUtf8Bom,
  kUtf16LeNoBom,
  kUtf8,
  kCp936,
};

struct SsfIniDiagnostic {
  std::string error_code;
  std::string message;
  std::string section;
  std::string key;
  uint32_t line = 0;

  std::string Format() const;
};

struct SsfLayoutTuple {
  bool present = false;
  int mode = 0;      // 0 = stretch, 1 = tile
  int leading = 0;   // left (horizontal) or top (vertical)
  int trailing = 0;  // right (horizontal) or bottom (vertical)
  uint32_t line = 0;
};

struct SsfMarginTuple {
  bool present = false;
  int top = 0;
  int bottom = 0;
  int left = 0;
  int right = 0;
  uint32_t line = 0;
};

struct SsfSeparatorSpec {
  bool present = false;
  uint32_t abgr = 0;
  int left = 0;
  int right = 0;
  uint32_t line = 0;
};

struct SsfCustomSpriteRaw {
  int index = 0;
  bool is_preedit_panel = false;
  std::wstring image_ref;
  uint32_t image_line = 0;
  bool has_display = false;
  bool display = true;
  bool has_align = false;
  std::array<int, 10> align{};
  uint32_t align_line = 0;
};

struct SsfSchemeSection {
  bool present = false;
  // H1 / V1 single-panel background
  std::wstring pic;
  uint32_t pic_line = 0;
  SsfLayoutTuple layout_horizontal;
  SsfLayoutTuple layout_vertical;
  // H2 split-panel backgrounds
  std::wstring pinyin_pic;
  uint32_t pinyin_pic_line = 0;
  std::wstring zhongwen_pic;
  uint32_t zhongwen_pic_line = 0;
  SsfLayoutTuple pinyin_layout_horizontal;
  SsfLayoutTuple pinyin_layout_vertical;
  SsfLayoutTuple zhongwen_layout_horizontal;
  SsfLayoutTuple zhongwen_layout_vertical;
  // Common margins, separator, transparency, custom illustrations
  SsfMarginTuple pinyin_marge;
  SsfMarginTuple zhongwen_marge;
  SsfSeparatorSpec separator;
  bool has_transparent_color_enable = false;
  bool transparent_color_enable = false;
  bool has_transparent_color = false;
  uint32_t transparent_color_bgr = 0;
  bool has_custom_cnt = false;
  int custom_cnt = 0;
  bool has_comp_custom_cnt = false;
  int comp_custom_cnt = 0;
  bool has_cand_custom_cnt = false;
  int cand_custom_cnt = 0;
  std::vector<SsfCustomSpriteRaw> customs;
};

struct SsfSkinDocument {
  SsfIniEncoding encoding = SsfIniEncoding::kUnknown;

  // [General]
  std::wstring skin_name;
  std::wstring skin_author;
  std::wstring preview_comp;
  std::wstring preview_square;

  // [Display]
  bool has_font_size = false;
  int font_size = 0;
  std::wstring font_ch;
  std::wstring font_en;
  bool has_pinyin_color = false;
  uint32_t pinyin_color_abgr = 0;
  bool has_zhongwen_first_color = false;
  uint32_t zhongwen_first_color_abgr = 0;
  bool has_zhongwen_color = false;
  uint32_t zhongwen_color_abgr = 0;
  bool has_comphint_color = false;
  uint32_t comphint_color_abgr = 0;
  bool has_transparent_color = false;
  uint32_t transparent_color_bgr = 0;

  // Candidate schemes
  SsfSchemeSection scheme_h1;
  SsfSchemeSection scheme_v1;
  SsfSchemeSection scheme_h2;

  // Non-candidate reference classifications
  std::vector<std::wstring> statusbar_refs;
};

enum class SsfSchemeKind : uint8_t {
  kLegacyFallback = 0,
  kSchemeH1,
  kSchemeV1,
  kSchemeH2,
};

struct SsfResolvedSpriteBinding {
  uint32_t archive_entry_index = 0;
  bool is_preedit_panel = false;
  SkinAnchor anchor = SkinAnchor::TopRight;
  SkinAnchor pivot = SkinAnchor::TopRight;
  int offset_x = 0;
  int offset_y = 0;
  int scale_thousandths = kSkinScaleThousandthsDefault;
  SkinSpriteZOrder z_order = SkinSpriteZOrder::Foreground;
  bool center_overlap_warning = false;
  std::wstring source_ref;
};

struct SsfSelectedScheme {
  SsfSchemeKind kind = SsfSchemeKind::kLegacyFallback;

  bool has_background = false;
  uint32_t background_entry_index = 0;
  SsfLayoutTuple bg_lh;
  SsfLayoutTuple bg_lv;

  bool has_preedit_background = false;
  uint32_t preedit_background_entry_index = 0;
  SsfLayoutTuple preedit_lh;
  SsfLayoutTuple preedit_lv;

  SsfMarginTuple pinyin_marge;
  SsfMarginTuple zhongwen_marge;
  SsfSeparatorSpec separator;

  bool has_bmp_color_key = false;
  uint32_t bmp_color_key_bgr = 0;

  std::vector<SsfResolvedSpriteBinding> sprites;
  std::vector<uint32_t> gallery_only_sprite_entries;
};

struct SsfPlanSpriteBinding {
  int asset_index = -1;
  SkinAnchor anchor = SkinAnchor::TopRight;
  SkinAnchor pivot = SkinAnchor::TopRight;
  int offset_x = 0;
  int offset_y = 0;
  int scale_thousandths = kSkinScaleThousandthsDefault;
  SkinSpriteZOrder z_order = SkinSpriteZOrder::Foreground;
};

struct SsfImportPlan {
  SsfSchemeKind scheme_kind = SsfSchemeKind::kLegacyFallback;
  std::wstring name;
  std::wstring author;

  int background_asset_index = -1;
  SkinBgMode background_mode = SkinBgMode::NineSlice;
  SkinBgRepeat background_repeat_x = SkinBgRepeat::Stretch;
  SkinBgRepeat background_repeat_y = SkinBgRepeat::Stretch;
  SkinInsets background_slice;
  SkinInsets background_padding;

  int preedit_background_asset_index = -1;
  SkinBgMode preedit_background_mode = SkinBgMode::NineSlice;
  SkinBgRepeat preedit_background_repeat_x = SkinBgRepeat::Stretch;
  SkinBgRepeat preedit_background_repeat_y = SkinBgRepeat::Stretch;
  SkinInsets preedit_background_slice;
  SkinInsets preedit_background_padding;

  std::vector<SsfPlanSpriteBinding> sprites;
  SkinColorOverrides colors;
  SkinLayoutOverrides layout;
};

struct SsfAssetDimensions {
  uint32_t width = 0;
  uint32_t height = 0;
};

// Builds a validated Hare font_face expression from Sogou font_en / font_ch
// family names, rejecting control characters and injected expression delimiters.
bool BuildSogouFontExpression(const std::wstring& font_en,
                              const std::wstring& font_ch,
                              std::wstring* out_expr,
                              std::string* err_msg = nullptr);

// Strictly detects skin.ini encoding (UTF-16LE BOM -> UTF-8 BOM -> BOM-less
// UTF-16LE -> strict UTF-8 -> strict CP936) and parses bounded INI data.
bool ParseSsfIni(const uint8_t* data,
                 size_t size,
                 const SsfIniLimits& limits,
                 SsfSkinDocument* out_doc,
                 SsfIniDiagnostic* out_diag = nullptr);

// Selects the first complete valid candidate scheme in H1 -> V1 -> H2 order
// and resolves all asset references strictly against the validated archive.
bool SelectSsfScheme(const SsfSkinDocument& doc,
                     const SsfArchive& archive,
                     SsfSelectedScheme* out_scheme,
                     std::vector<std::string>* out_warnings,
                     std::string* err_code = nullptr,
                     std::string* err_msg = nullptr);

// Normalizes the selected scheme and decoded asset dimensions into an editable
// Hare SsfImportPlan referencing imported asset indices.
bool BuildSsfImportPlan(const SsfSkinDocument& doc,
                        const SsfSelectedScheme& scheme,
                        const std::map<uint32_t, int>& archive_to_asset_index,
                        const std::vector<SsfAssetDimensions>& asset_dims,
                        SsfImportPlan* out_plan,
                        std::vector<std::string>* out_warnings,
                        std::string* err_code = nullptr,
                        std::string* err_msg = nullptr);

}  // namespace weasel
