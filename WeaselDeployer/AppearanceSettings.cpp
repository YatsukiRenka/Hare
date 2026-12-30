// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "AppearanceSettings.h"

#include "FontCatalog.h"
#include "SettingsConfiguration.h"
#include "../RimeWithWeasel/SkinConfig.h"
#include "../RimeWithWeasel/SkinYaml.h"

#include <WeaselStyleColor.h>
#include <WeaselStyleKeys.h>
#include <WeaselUtility.h>

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <regex>
#include <utility>

namespace hare {

namespace {

constexpr const char* kDetachedNullSentinel = "__null__";

struct ScopedRimeConfig {
  RimeApi* rime = nullptr;
  RimeConfig cfg = {nullptr};
  bool open = false;
  ~ScopedRimeConfig() {
    if (open && rime && RIME_PROVIDED(rime, config_close)) {
      rime->config_close(&cfg);
    }
  }
};

struct ScopedRimeIter {
  RimeApi* rime = nullptr;
  RimeConfigIterator iter = {nullptr};
  bool active = false;
  ~ScopedRimeIter() {
    if (active && rime && RIME_PROVIDED(rime, config_end)) {
      rime->config_end(&iter);
    }
  }
};

std::string AbgrToHexRgb(uint32_t abgr) {
  const unsigned r = abgr & 0xFFu;
  const unsigned g = (abgr >> 8) & 0xFFu;
  const unsigned b = (abgr >> 16) & 0xFFu;
  char buf[16] = {};
  std::snprintf(buf, sizeof(buf), "#%02x%02x%02x", r, g, b);
  return std::string(buf);
}

COLORREF BlendColorsExact(COLORREF fcolor, COLORREF bcolor) {
  const BYTE fA = (fcolor >> 24) & 0xFF;
  const BYTE fB = (fcolor >> 16) & 0xFF;
  const BYTE fG = (fcolor >> 8) & 0xFF;
  const BYTE fR = fcolor & 0xFF;
  const BYTE bA = (bcolor >> 24) & 0xFF;
  const BYTE bB = (bcolor >> 16) & 0xFF;
  const BYTE bG = (bcolor >> 8) & 0xFF;
  const BYTE bR = bcolor & 0xFF;
  const float fAlpha = fA / 255.0f;
  const float bAlpha = bA / 255.0f;
  const float retAlpha = fAlpha + (1.0f - fAlpha) * bAlpha;
  if (retAlpha <= 1e-6f) {
    return bcolor;
  }
  auto mix = [&](float fc, float bc) -> BYTE {
    return static_cast<BYTE>((fc * fAlpha + bc * bAlpha * (1.0f - fAlpha)) /
                             retAlpha);
  };
  const BYTE retR = mix(static_cast<float>(fR), static_cast<float>(bR));
  const BYTE retG = mix(static_cast<float>(fG), static_cast<float>(bG));
  const BYTE retB = mix(static_cast<float>(fB), static_cast<float>(bB));
  const BYTE outA = static_cast<BYTE>(retAlpha * 255.0f);
  return (static_cast<COLORREF>(outA) << 24) | (static_cast<COLORREF>(retB) << 16) |
         (static_cast<COLORREF>(retG) << 8) | static_cast<COLORREF>(retR);
}

bool ParseStrictInt(std::string_view text, int* out) {
  if (!out || text.empty() || text.size() > 11u)
    return false;
  size_t i = 0;
  bool neg = false;
  if (text[0] == '-') {
    neg = true;
    i = 1;
    if (i == text.size())
      return false;
  } else if (text[0] == '+') {
    i = 1;
    if (i == text.size())
      return false;
  }
  int64_t val = 0;
  for (; i < text.size(); ++i) {
    const char c = text[i];
    if (c < '0' || c > '9')
      return false;
    val = val * 10 + (c - '0');
    if (val > 1000000000LL)
      return false;
  }
  if (neg)
    val = -val;
  *out = static_cast<int>(val);
  return true;
}

bool GetStringWithOverride(
    RimeApi* rime,
    RimeConfig* config,
    const char* key,
    const std::map<std::string, std::string>* overrides,
    std::string* out) {
  if (!key || !out)
    return false;
  if (overrides) {
    const auto it = overrides->find(key);
    if (it != overrides->end()) {
      if (it->second == kDetachedNullSentinel)
        return false;
      *out = it->second;
      return true;
    }
  }
  if (!rime || !config || !RIME_PROVIDED(rime, config_get_string))
    return false;
  char buf[2048] = {};
  if (!rime->config_get_string(config, key, buf, sizeof(buf) - 1))
    return false;
  *out = buf;
  return true;
}

bool GetIntWithOverride(RimeApi* rime,
                        RimeConfig* config,
                        const char* key,
                        const std::map<std::string, std::string>* overrides,
                        int* out) {
  if (!key || !out)
    return false;
  if (overrides) {
    const auto it = overrides->find(key);
    if (it != overrides->end()) {
      if (it->second == kDetachedNullSentinel)
        return false;
      return ParseStrictInt(it->second, out);
    }
  }
  if (!rime || !config || !RIME_PROVIDED(rime, config_get_int))
    return false;
  int v = 0;
  if (!rime->config_get_int(config, key, &v))
    return false;
  *out = v;
  return true;
}

bool GetBoolWithOverride(RimeApi* rime,
                         RimeConfig* config,
                         const char* key,
                         const std::map<std::string, std::string>* overrides,
                         bool* out) {
  if (!key || !out)
    return false;
  if (overrides) {
    const auto it = overrides->find(key);
    if (it != overrides->end()) {
      if (it->second == kDetachedNullSentinel)
        return false;
      if (it->second == "true" || it->second == "1") {
        *out = true;
        return true;
      }
      if (it->second == "false" || it->second == "0") {
        *out = false;
        return true;
      }
      return false;
    }
  }
  if (!rime || !config || !RIME_PROVIDED(rime, config_get_bool))
    return false;
  Bool b = False;
  if (!rime->config_get_bool(config, key, &b))
    return false;
  *out = (b != False);
  return true;
}

std::wstring NormalizeFontFaceSpace(const std::wstring& input) {
  return std::regex_replace(input, std::wregex(L"\\s*(,|:|^|$)\\s*"), L"$1");
}

std::string LayoutTypeToString(weasel::UIStyle::LayoutType t) {
  switch (t) {
    case weasel::UIStyle::LAYOUT_HORIZONTAL:
      return "horizontal";
    case weasel::UIStyle::LAYOUT_VERTICAL_TEXT:
      return "vertical_text";
    case weasel::UIStyle::LAYOUT_VERTICAL_FULLSCREEN:
      return "vertical+fullscreen";
    case weasel::UIStyle::LAYOUT_HORIZONTAL_FULLSCREEN:
      return "horizontal+fullscreen";
    case weasel::UIStyle::LAYOUT_VERTICAL_TEXT_FULLSCREEN:
      return "vertical_text+fullscreen";
    case weasel::UIStyle::LAYOUT_VERTICAL:
    default:
      return "vertical";
  }
}

std::string AlignTypeToString(weasel::UIStyle::LayoutAlignType t) {
  switch (t) {
    case weasel::UIStyle::ALIGN_TOP:
      return "top";
    case weasel::UIStyle::ALIGN_CENTER:
      return "center";
    case weasel::UIStyle::ALIGN_BOTTOM:
    default:
      return "bottom";
  }
}

std::string PreeditTypeToString(weasel::UIStyle::PreeditType t) {
  switch (t) {
    case weasel::UIStyle::PREVIEW:
      return "preview";
    case weasel::UIStyle::PREVIEW_ALL:
      return "preview_all";
    case weasel::UIStyle::COMPOSITION:
    default:
      return "composition";
  }
}

bool IsValidLayoutType(std::string_view v) {
  return v == "vertical" || v == "horizontal" || v == "vertical_text" ||
         v == "vertical+fullscreen" || v == "horizontal+fullscreen" ||
         v == "vertical_text+fullscreen";
}

bool IsValidAlignType(std::string_view v) {
  return v == "top" || v == "center" || v == "bottom";
}

bool IsValidPreeditType(std::string_view v) {
  return v == "composition" || v == "preview" || v == "preview_all";
}

bool IsValidSchemeIdChars(std::string_view id) {
  if (id.empty() || id.size() > 128u)
    return false;
  for (unsigned char c : id) {
    if (c < 0x20u || c == 0x7Fu || c == '/' || c == '\\')
      return false;
  }
  return true;
}

bool IsValidBoundedText(std::string_view text, size_t max_codepoints) {
  if (text.size() > max_codepoints * 4u)
    return false;
  for (unsigned char c : text) {
    if (c < 0x20u || c == 0x7Fu)
      return false;
  }
  if (text.empty())
    return true;
  const int wlen = ::MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
      static_cast<int>(text.size()), nullptr, 0);
  if (wlen <= 0)
    return false;
  return static_cast<size_t>(wlen) <= max_codepoints;
}

void EnumerateColorSchemes(RimeApi* rime,
                           RimeConfig* config,
                           std::vector<ColorSchemeSummary>* out) {
  if (!out)
    return;
  out->clear();
  if (!rime || !config || !RIME_PROVIDED(rime, config_begin_map) ||
      !RIME_PROVIDED(rime, config_next) || !RIME_PROVIDED(rime, config_end)) {
    return;
  }
  ScopedRimeIter it;
  it.rime = rime;
  it.active =
      rime->config_begin_map(&it.iter, config, "preset_color_schemes") != False;
  if (!it.active)
    return;

  while (rime->config_next(&it.iter)) {
    if (!it.iter.key || !it.iter.path)
      continue;
    const std::string id(it.iter.key);
    const std::string base(it.iter.path);

    char name_buf[256] = {};
    if (!rime->config_get_string(config, (base + "/name").c_str(), name_buf,
                                 sizeof(name_buf) - 1)) {
      continue;
    }
    ColorSchemeSummary sum;
    sum.id = id;
    sum.name = name_buf;
    char author_buf[256] = {};
    if (rime->config_get_string(config, (base + "/author").c_str(), author_buf,
                                sizeof(author_buf) - 1)) {
      sum.author = author_buf;
    }

    // Resolve key swatch colors for optional UI display.
    weasel::UIStyle swatch;
    if (LoadWeaselUIStyleColorWithApi(rime, config, swatch, id, nullptr)) {
      sum.back_color_hex = AbgrToHexRgb(static_cast<uint32_t>(swatch.back_color));
      sum.text_color_hex = AbgrToHexRgb(static_cast<uint32_t>(swatch.text_color));
      sum.hilited_back_hex =
          AbgrToHexRgb(static_cast<uint32_t>(swatch.hilited_candidate_back_color));
      sum.hilited_text_hex =
          AbgrToHexRgb(static_cast<uint32_t>(swatch.hilited_candidate_text_color));
    }
    out->push_back(std::move(sum));
  }
}

void InspectExplicitCustomStyleKeys(std::string_view custom_yaml_utf8,
                                    std::set<std::string>* out_keys,
                                    bool* out_unsupported) {
  if (out_keys)
    out_keys->clear();
  if (out_unsupported)
    *out_unsupported = false;
  if (custom_yaml_utf8.empty())
    return;

  const auto val =
      ValidateCustomYaml(custom_yaml_utf8, ConfigTargetKind::kWeasel, nullptr);
  if (!val.ok) {
    if (out_unsupported)
      *out_unsupported = true;
    return;
  }

  weasel::SkinYamlLimits limits;
  limits.max_bytes = kCustomYamlMaxBytes;
  limits.max_depth = kCustomYamlMaxDepth;
  limits.max_scalars = kCustomYamlMaxScalars;
  weasel::SkinYamlNode root;
  weasel::SkinYamlError yaml_err = weasel::SkinYamlError::kOk;
  std::string err;
  if (!weasel::ParseSkinYamlDocument(std::string(custom_yaml_utf8), limits,
                                     &root, &yaml_err, &err)) {
    if (out_unsupported)
      *out_unsupported = true;
    return;
  }
  if (root.kind != weasel::SkinYamlNode::Kind::kMapping)
    return;

  const weasel::SkinYamlNode* patch = root.Find("patch");
  if (!patch || patch->kind != weasel::SkinYamlNode::Kind::kMapping)
    return;

  for (const auto& entry : patch->map) {
    if (entry.first.compare(0, 6, "style/") == 0) {
      if (out_keys)
        out_keys->insert(entry.first);
    } else if (entry.first == "style" &&
               entry.second.kind == weasel::SkinYamlNode::Kind::kMapping) {
      for (const auto& sub : entry.second.map) {
        if (sub.first == "layout" &&
            sub.second.kind == weasel::SkinYamlNode::Kind::kMapping) {
          for (const auto& lsub : sub.second.map) {
            if (out_keys)
              out_keys->insert("style/layout/" + lsub.first);
          }
        } else {
          if (out_keys)
            out_keys->insert("style/" + sub.first);
        }
      }
    }
  }
}

void InspectSchemaStyleOverrides(RimeApi* rime,
                                 const std::filesystem::path& user_dir,
                                 const std::filesystem::path& shared_dir,
                                 const std::string& schema_id_override,
                                 SchemaStyleOverrideInfo* out) {
  if (!out || !rime)
    return;
  *out = SchemaStyleOverrideInfo{};

  std::string schema_id = schema_id_override;
  std::string schema_name;
  const SchemaCatalogResult cat = ReadSchemaCatalog(rime, user_dir, shared_dir);
  if (cat.ok) {
    if (schema_id.empty()) {
      schema_id = cat.selected_schema_id;
    }
    for (const auto& s : cat.schemas) {
      if (s.schema_id == schema_id) {
        schema_name = s.display_name;
        break;
      }
    }
  }
  if (schema_id.empty())
    return;

  out->schema_id = schema_id;
  out->schema_name = schema_name.empty() ? schema_id : schema_name;

  if (!RIME_PROVIDED(rime, schema_open) || !RIME_PROVIDED(rime, config_begin_map))
    return;
  ScopedRimeConfig scfg;
  scfg.rime = rime;
  scfg.open = rime->schema_open(schema_id.c_str(), &scfg.cfg) != False;
  if (!scfg.open)
    return;

  ScopedRimeIter it;
  it.rime = rime;
  it.active = rime->config_begin_map(&it.iter, &scfg.cfg, "style") != False;
  if (!it.active)
    return;

  while (rime->config_next(&it.iter)) {
    if (!it.iter.key)
      continue;
    const std::string k(it.iter.key);
    out->has_override = true;
    if (k == "skin" || k == "skin_theme" || k == "skin_colors" ||
        k == "skin_colors_dark") {
      out->has_skin_override = true;
    }
    if (out->override_keys.size() < 24u) {
      out->override_keys.push_back("style/" + k);
    }
  }
}

uint64_t ComputeFnv1a64(std::string_view data) {
  uint64_t h = 14695981039346656037ULL;
  for (unsigned char c : data) {
    h ^= static_cast<uint64_t>(c);
    h *= 1099511628211ULL;
  }
  return h;
}

}  // namespace

bool LoadWeaselUIStyleColorWithApi(
    RimeApi* rime,
    RimeConfig* config,
    weasel::UIStyle& style,
    const std::string& color_scheme,
    const std::map<std::string, std::string>* rime_path_overrides) {
  if (!rime || !config)
    return false;

  std::string chosen = color_scheme;
  if (chosen.empty()) {
    if (!GetStringWithOverride(rime, config, "style/color_scheme",
                               rime_path_overrides, &chosen) ||
        chosen.empty()) {
      return false;
    }
  }

  const std::string prefix = "preset_color_schemes/" + chosen;
  weasel::ColorFormat fmt = weasel::COLOR_ABGR;
  std::string fmt_str;
  if (GetStringWithOverride(rime, config, (prefix + "/color_format").c_str(),
                            rime_path_overrides, &fmt_str)) {
    if (fmt_str == "argb")
      fmt = weasel::COLOR_ARGB;
    else if (fmt_str == "rgba")
      fmt = weasel::COLOR_RGBA;
    else
      fmt = weasel::COLOR_ABGR;
  }

  auto get_color = [&](const char* key, int& target, uint32_t fallback) {
    std::string raw;
    if (!GetStringWithOverride(rime, config, (prefix + "/" + key).c_str(),
                               rime_path_overrides, &raw)) {
      target = static_cast<int>(fallback);
      return;
    }
    unsigned int parsed = 0;
    if (!weasel::ParseColorValue(raw, fmt, &parsed)) {
      target = static_cast<int>(fallback);
      return;
    }
    target = static_cast<int>(parsed);
  };

  get_color("back_color", style.back_color, 0xffffffffu);
  get_color("shadow_color", style.shadow_color, 0u);
  get_color("prevpage_color", style.prevpage_color, 0u);
  get_color("nextpage_color", style.nextpage_color, 0u);
  get_color("text_color", style.text_color, 0xff000000u);
  get_color("candidate_text_color", style.candidate_text_color,
            static_cast<uint32_t>(style.text_color));
  get_color("candidate_back_color", style.candidate_back_color, 0u);
  get_color("border_color", style.border_color,
            static_cast<uint32_t>(style.text_color));
  get_color("hilited_text_color", style.hilited_text_color,
            static_cast<uint32_t>(style.text_color));
  get_color("hilited_back_color", style.hilited_back_color,
            static_cast<uint32_t>(style.back_color));
  get_color("hilited_candidate_text_color", style.hilited_candidate_text_color,
            static_cast<uint32_t>(style.hilited_text_color));
  get_color("hilited_candidate_back_color", style.hilited_candidate_back_color,
            static_cast<uint32_t>(style.hilited_back_color));
  get_color("hilited_candidate_shadow_color",
            style.hilited_candidate_shadow_color, 0u);
  get_color("hilited_shadow_color", style.hilited_shadow_color, 0u);
  get_color("candidate_shadow_color", style.candidate_shadow_color, 0u);
  get_color("candidate_border_color", style.candidate_border_color, 0u);
  get_color("hilited_candidate_border_color",
            style.hilited_candidate_border_color, 0u);
  get_color("label_color", style.label_text_color,
            static_cast<uint32_t>(BlendColorsExact(
                static_cast<COLORREF>(style.candidate_text_color),
                static_cast<COLORREF>(style.candidate_back_color))));
  get_color("hilited_label_color", style.hilited_label_text_color,
            static_cast<uint32_t>(BlendColorsExact(
                static_cast<COLORREF>(style.hilited_candidate_text_color),
                static_cast<COLORREF>(style.hilited_candidate_back_color))));
  get_color("comment_text_color", style.comment_text_color,
            static_cast<uint32_t>(style.label_text_color));
  get_color("hilited_comment_text_color", style.hilited_comment_text_color,
            static_cast<uint32_t>(style.hilited_label_text_color));
  get_color("hilited_mark_color", style.hilited_mark_color, 0u);
  return true;
}

bool LoadWeaselUIStyleWithApi(
    RimeApi* rime,
    RimeConfig* config,
    weasel::UIStyle& style,
    bool initialize,
    const std::string& color_scheme,
    const std::map<std::string, std::string>* rime_path_overrides) {
  if (!rime || !config)
    return false;

  auto get_wstr = [&](const char* key, std::wstring& target,
                      const std::wstring* fallback_val, bool norm_font) {
    std::string raw;
    if (GetStringWithOverride(rime, config, key, rime_path_overrides, &raw)) {
      target = u8tow(raw);
    } else if (fallback_val) {
      target = *fallback_val;
    }
    if (norm_font) {
      target = NormalizeFontFaceSpace(target);
    }
  };

  auto get_int = [&](const char* key, int& target, const char* fb_key,
                     bool take_abs) {
    int v = 0;
    if (GetIntWithOverride(rime, config, key, rime_path_overrides, &v) ||
        (fb_key &&
         GetIntWithOverride(rime, config, fb_key, rime_path_overrides, &v))) {
      target = v;
    }
    if (take_abs) {
      target = std::abs(target);
    }
  };

  auto get_bool = [&](const char* key, bool cond, bool& target,
                      bool true_val = true, bool false_val = false) {
    bool v = false;
    if (GetBoolWithOverride(rime, config, key, rime_path_overrides, &v) ||
        cond) {
      target = v ? true_val : false_val;
    }
  };

  // Font faces
  get_wstr("style/font_face", style.font_face, nullptr, true);
  const std::wstring* fb_face = initialize ? &style.font_face : nullptr;
  get_wstr("style/label_font_face", style.label_font_face, fb_face, true);
  get_wstr("style/comment_font_face", style.comment_font_face, fb_face, true);
  if (style.label_font_face.empty())
    style.label_font_face = style.font_face;
  if (style.comment_font_face.empty())
    style.comment_font_face = style.font_face;

  // Font points
  get_int("style/font_point", style.font_point, nullptr, false);
  if (style.font_point <= 0)
    style.font_point = 12;
  get_int("style/label_font_point", style.label_font_point, "style/font_point",
          true);
  get_int("style/comment_font_point", style.comment_font_point,
          "style/font_point", true);

  get_int("style/candidate_abbreviate_length",
          style.candidate_abbreviate_length, nullptr, true);
  get_bool("style/inline_preedit", initialize, style.inline_preedit);
  get_bool("style/vertical_auto_reverse", initialize,
           style.vertical_auto_reverse);

  {
    std::string raw;
    if (GetStringWithOverride(rime, config, "style/preedit_type",
                              rime_path_overrides, &raw)) {
      if (raw == "preview")
        style.preedit_type = weasel::UIStyle::PREVIEW;
      else if (raw == "preview_all")
        style.preedit_type = weasel::UIStyle::PREVIEW_ALL;
      else if (raw == "composition")
        style.preedit_type = weasel::UIStyle::COMPOSITION;
    }
  }
  {
    std::string raw;
    if (GetStringWithOverride(rime, config, "style/antialias_mode",
                              rime_path_overrides, &raw)) {
      if (raw == "force_dword")
        style.antialias_mode = weasel::UIStyle::FORCE_DWORD;
      else if (raw == "cleartype")
        style.antialias_mode = weasel::UIStyle::CLEARTYPE;
      else if (raw == "grayscale")
        style.antialias_mode = weasel::UIStyle::GRAYSCALE;
      else if (raw == "aliased")
        style.antialias_mode = weasel::UIStyle::ALIASED;
      else if (raw == "default")
        style.antialias_mode = weasel::UIStyle::DEFAULT;
    }
  }
  {
    std::string raw;
    if (GetStringWithOverride(rime, config, "style/hover_type",
                              rime_path_overrides, &raw)) {
      if (raw == "semi_hilite")
        style.hover_type = weasel::UIStyle::SEMI_HILITE;
      else if (raw == "hilite")
        style.hover_type = weasel::UIStyle::HILITE;
      else if (raw == "none")
        style.hover_type = weasel::UIStyle::NONE;
    }
  }
  {
    std::string raw;
    if (GetStringWithOverride(rime, config, "style/layout/align_type",
                              rime_path_overrides, &raw)) {
      if (raw == "top")
        style.align_type = weasel::UIStyle::ALIGN_TOP;
      else if (raw == "center")
        style.align_type = weasel::UIStyle::ALIGN_CENTER;
      else if (raw == "bottom")
        style.align_type = weasel::UIStyle::ALIGN_BOTTOM;
    }
  }

  get_bool("style/display_tray_icon", initialize, style.display_tray_icon);
  get_bool("style/ascii_tip_follow_cursor", initialize,
           style.ascii_tip_follow_cursor);
  {
    bool horiz = false;
    if (GetBoolWithOverride(rime, config, "style/horizontal",
                            rime_path_overrides, &horiz) ||
        initialize) {
      style.layout_type = horiz ? weasel::UIStyle::LAYOUT_HORIZONTAL
                                : weasel::UIStyle::LAYOUT_VERTICAL;
    }
  }
  get_bool("style/paging_on_scroll", initialize, style.paging_on_scroll);
  get_bool("style/click_to_capture", initialize, style.click_to_capture);

  bool fullscreen = false;
  get_bool("style/fullscreen", false, fullscreen);
  bool vertical_text = false;
  get_bool("style/vertical_text", false, vertical_text);
  if (vertical_text) {
    style.layout_type = fullscreen
                            ? weasel::UIStyle::LAYOUT_VERTICAL_TEXT_FULLSCREEN
                            : weasel::UIStyle::LAYOUT_VERTICAL_TEXT;
  } else if (fullscreen) {
    style.layout_type =
        (style.layout_type == weasel::UIStyle::LAYOUT_HORIZONTAL)
            ? weasel::UIStyle::LAYOUT_HORIZONTAL_FULLSCREEN
            : weasel::UIStyle::LAYOUT_VERTICAL_FULLSCREEN;
  }

  get_bool("style/vertical_text_left_to_right", false,
           style.vertical_text_left_to_right);
  get_bool("style/vertical_text_with_wrap", false,
           style.vertical_text_with_wrap);
  get_bool("style/vertical_right_to_left", initialize,
           style.vertical_right_to_left);

  bool text_orientation_vertical = false;
  {
    std::string raw;
    if (GetStringWithOverride(rime, config, "style/text_orientation",
                              rime_path_overrides, &raw)) {
      if (raw == "vertical")
        text_orientation_vertical = true;
      else if (raw == "horizontal")
        text_orientation_vertical = false;
    }
  }
  if (text_orientation_vertical) {
    style.layout_type = fullscreen
                            ? weasel::UIStyle::LAYOUT_VERTICAL_TEXT_FULLSCREEN
                            : weasel::UIStyle::LAYOUT_VERTICAL_TEXT;
  }

  get_wstr("style/label_format", style.label_text_format, nullptr, false);
  get_wstr("style/mark_text", style.mark_text, nullptr, false);
  get_int("style/layout/baseline", style.baseline, nullptr, true);
  get_int("style/layout/linespacing", style.linespacing, nullptr, true);
  get_int("style/layout/min_width", style.min_width, nullptr, true);
  get_int("style/layout/max_width", style.max_width, nullptr, true);
  get_int("style/layout/min_height", style.min_height, nullptr, true);
  get_int("style/layout/max_height", style.max_height, nullptr, true);

  {
    std::string raw;
    if (GetStringWithOverride(rime, config, "style/layout/type",
                              rime_path_overrides, &raw)) {
      if (raw == "vertical")
        style.layout_type = weasel::UIStyle::LAYOUT_VERTICAL;
      else if (raw == "horizontal")
        style.layout_type = weasel::UIStyle::LAYOUT_HORIZONTAL;
      else if (raw == "vertical_text")
        style.layout_type = weasel::UIStyle::LAYOUT_VERTICAL_TEXT;
      else if (raw == "vertical+fullscreen")
        style.layout_type = weasel::UIStyle::LAYOUT_VERTICAL_FULLSCREEN;
      else if (raw == "horizontal+fullscreen")
        style.layout_type = weasel::UIStyle::LAYOUT_HORIZONTAL_FULLSCREEN;
      else if (raw == "vertical_text+fullscreen")
        style.layout_type = weasel::UIStyle::LAYOUT_VERTICAL_TEXT_FULLSCREEN;
    }
  }

  if (fullscreen && (vertical_text || text_orientation_vertical)) {
    style.layout_type = weasel::UIStyle::LAYOUT_VERTICAL_TEXT_FULLSCREEN;
  }
  if (style.layout_type == weasel::UIStyle::LAYOUT_HORIZONTAL_FULLSCREEN ||
      style.layout_type == weasel::UIStyle::LAYOUT_VERTICAL_FULLSCREEN) {
    style.max_width = 0;
    style.inline_preedit = false;
  }

  get_int("style/layout/border", style.border, "style/layout/border_width",
          true);
  get_int("style/layout/margin_x", style.margin_x, nullptr, false);
  get_int("style/layout/margin_y", style.margin_y, nullptr, false);
  get_int("style/layout/spacing", style.spacing, nullptr, true);
  get_int("style/layout/candidate_spacing", style.candidate_spacing, nullptr,
          true);
  get_int("style/layout/hilite_spacing", style.hilite_spacing, nullptr, true);
  get_int("style/layout/hilite_padding_x", style.hilite_padding_x,
          "style/layout/hilite_padding", true);
  get_int("style/layout/hilite_padding_y", style.hilite_padding_y,
          "style/layout/hilite_padding", true);
  get_int("style/layout/shadow_radius", style.shadow_radius, nullptr, true);
  get_int("style/layout/shadow_offset_x", style.shadow_offset_x, nullptr,
          false);
  get_int("style/layout/shadow_offset_y", style.shadow_offset_y, nullptr,
          false);
  get_int("style/layout/hilited_corner_radius", style.round_corner,
          "style/layout/round_corner", true);
  get_int("style/layout/corner_radius", style.round_corner_ex,
          "style/layout/round_corner", true);

  // Exact spacing/padding/margin normalization matching RimeWithWeasel.cpp
  if (style.layout_type != weasel::UIStyle::LAYOUT_VERTICAL_TEXT) {
    style.spacing = (std::max)(style.spacing, style.hilite_padding_y * 2);
    if (style.layout_type == weasel::UIStyle::LAYOUT_VERTICAL_FULLSCREEN ||
        style.layout_type == weasel::UIStyle::LAYOUT_VERTICAL) {
      style.candidate_spacing =
          (std::max)(style.candidate_spacing, style.hilite_padding_y * 2);
    } else {
      style.candidate_spacing =
          (std::max)(style.candidate_spacing, style.hilite_padding_x * 2);
    }
    if (!style.inline_preedit) {
      style.hilite_spacing =
          (std::max)(style.hilite_spacing, style.hilite_padding_x);
    }
  } else {
    style.spacing = (std::max)(style.spacing, style.hilite_padding_x * 2);
    style.candidate_spacing =
        (std::max)(style.candidate_spacing, style.hilite_padding_x * 2);
    if (style.vertical_text_with_wrap) {
      style.candidate_spacing =
          (std::max)(style.candidate_spacing, style.hilite_padding_y * 2);
    }
    if (!style.inline_preedit) {
      style.hilite_spacing =
          (std::max)(style.hilite_spacing, style.hilite_padding_y);
    }
  }
  if (style.layout_type == weasel::UIStyle::LAYOUT_VERTICAL_TEXT_FULLSCREEN) {
    style.max_height = 0;
  }

  int scale = style.margin_x < 0 ? -1 : 1;
  style.margin_x =
      scale * (std::max)(style.hilite_padding_x, std::abs(style.margin_x));
  scale = style.margin_y < 0 ? -1 : 1;
  style.margin_y =
      scale * (std::max)(style.hilite_padding_y, std::abs(style.margin_y));

  get_bool("style/enhanced_position", initialize, style.enhanced_position);

  std::string active_scheme;
  if ((initialize &&
       GetStringWithOverride(rime, config, "style/color_scheme",
                             rime_path_overrides, &active_scheme)) ||
      !color_scheme.empty()) {
    LoadWeaselUIStyleColorWithApi(
        rime, config, style,
        color_scheme.empty() ? active_scheme : color_scheme,
        rime_path_overrides);
  }
  return true;
}

std::string AppearanceItemToRimePath(std::string_view item_id) {
  if (item_id == "color_scheme")
    return "style/color_scheme";
  if (item_id == "color_scheme_dark")
    return "style/color_scheme_dark";
  if (item_id == "font_face")
    return "style/font_face";
  if (item_id == "font_point")
    return "style/font_point";
  if (item_id == "label_font_face")
    return "style/label_font_face";
  if (item_id == "label_font_point")
    return "style/label_font_point";
  if (item_id == "comment_font_face")
    return "style/comment_font_face";
  if (item_id == "comment_font_point")
    return "style/comment_font_point";
  if (item_id == "layout_type")
    return "style/layout/type";
  if (item_id == "align_type")
    return "style/layout/align_type";
  if (item_id == "margin_x")
    return "style/layout/margin_x";
  if (item_id == "margin_y")
    return "style/layout/margin_y";
  if (item_id == "spacing")
    return "style/layout/spacing";
  if (item_id == "candidate_spacing")
    return "style/layout/candidate_spacing";
  if (item_id == "hilite_spacing")
    return "style/layout/hilite_spacing";
  if (item_id == "hilite_padding_x")
    return "style/layout/hilite_padding_x";
  if (item_id == "hilite_padding_y")
    return "style/layout/hilite_padding_y";
  if (item_id == "border")
    return "style/layout/border";
  if (item_id == "corner_radius")
    return "style/layout/corner_radius";
  if (item_id == "hilited_corner_radius")
    return "style/layout/hilited_corner_radius";
  if (item_id == "shadow_radius")
    return "style/layout/shadow_radius";
  if (item_id == "shadow_offset_x")
    return "style/layout/shadow_offset_x";
  if (item_id == "shadow_offset_y")
    return "style/layout/shadow_offset_y";
  if (item_id == "min_width")
    return "style/layout/min_width";
  if (item_id == "min_height")
    return "style/layout/min_height";
  if (item_id == "max_width")
    return "style/layout/max_width";
  if (item_id == "max_height")
    return "style/layout/max_height";
  if (item_id == "inline_preedit")
    return "style/inline_preedit";
  if (item_id == "vertical_auto_reverse")
    return "style/vertical_auto_reverse";
  if (item_id == "preedit_type")
    return "style/preedit_type";
  if (item_id == "label_format")
    return "style/label_format";
  if (item_id == "mark_text")
    return "style/mark_text";
  return {};
}

AppearanceValidationResult ValidateAppearanceItemEdit(
    std::string_view item_id,
    std::string_view raw_value,
    const AppearanceStyleValues& current_values,
    const std::vector<ColorSchemeSummary>* known_schemes) {
  AppearanceValidationResult res;
  res.item = std::string(item_id);

  auto ok_val = [&](std::string norm) {
    res.ok = true;
    res.code = "ok";
    res.normalized_value = std::move(norm);
    return res;
  };
  auto fail = [&](std::string diag) {
    res.ok = false;
    res.code = "validation_failed";
    res.diagnostic = std::move(diag);
    return res;
  };

  if (item_id == "color_scheme") {
    if (!IsValidSchemeIdChars(raw_value))
      return fail("Invalid color_scheme ID");
    if (known_schemes && !known_schemes->empty()) {
      const bool found = std::any_of(
          known_schemes->begin(), known_schemes->end(),
          [&](const ColorSchemeSummary& s) { return s.id == raw_value; });
      if (!found && raw_value != current_values.color_scheme) {
        return fail("Unknown preset color scheme");
      }
    }
    return ok_val(std::string(raw_value));
  }

  if (item_id == "color_scheme_dark") {
    if (raw_value.empty() || raw_value == kAppearanceInheritSentinel)
      return ok_val(kAppearanceInheritSentinel);
    if (!IsValidSchemeIdChars(raw_value))
      return fail("Invalid color_scheme_dark ID");
    if (known_schemes && !known_schemes->empty()) {
      const bool found = std::any_of(
          known_schemes->begin(), known_schemes->end(),
          [&](const ColorSchemeSummary& s) { return s.id == raw_value; });
      if (!found && raw_value != current_values.color_scheme_dark) {
        return fail("Unknown dark preset color scheme");
      }
    }
    return ok_val(std::string(raw_value));
  }

  if (item_id == "font_face") {
    if (raw_value.empty() || !IsValidFontExpression(raw_value))
      return fail("Invalid primary font expression");
    return ok_val(std::string(raw_value));
  }
  if (item_id == "label_font_face" || item_id == "comment_font_face") {
    if (raw_value.empty() || raw_value == kAppearanceInheritSentinel)
      return ok_val(kAppearanceInheritSentinel);
    if (!IsValidFontExpression(raw_value))
      return fail("Invalid font expression");
    return ok_val(std::string(raw_value));
  }

  if (item_id == "font_point") {
    int v = 0;
    if (!ParseStrictInt(raw_value, &v) || v < 1 || v > 99)
      return fail("font_point must be 1..99");
    return ok_val(std::to_string(v));
  }
  if (item_id == "label_font_point" || item_id == "comment_font_point") {
    if (raw_value.empty() || raw_value == kAppearanceInheritSentinel)
      return ok_val(kAppearanceInheritSentinel);
    int v = 0;
    if (!ParseStrictInt(raw_value, &v) || v < 0 || v > 99)
      return fail("label/comment font_point must be 0..99 or inherit");
    return ok_val(std::to_string(v));
  }

  if (item_id == "layout_type") {
    if (!IsValidLayoutType(raw_value))
      return fail("Invalid layout_type");
    return ok_val(std::string(raw_value));
  }
  if (item_id == "align_type") {
    if (!IsValidAlignType(raw_value))
      return fail("Invalid align_type");
    return ok_val(std::string(raw_value));
  }
  if (item_id == "preedit_type") {
    if (!IsValidPreeditType(raw_value))
      return fail("Invalid preedit_type");
    return ok_val(std::string(raw_value));
  }

  if (item_id == "inline_preedit" || item_id == "vertical_auto_reverse") {
    if (raw_value == "1" || raw_value == "true")
      return ok_val("true");
    if (raw_value == "0" || raw_value == "false")
      return ok_val("false");
    return fail("Expected boolean 0/1 or false/true");
  }

  if (item_id == "label_format" || item_id == "mark_text") {
    if (!IsValidBoundedText(raw_value, 32u))
      return fail("Text exceeds 32 characters or contains invalid characters");
    return ok_val(std::string(raw_value));
  }

  auto check_int_range = [&](int lo, int hi) -> AppearanceValidationResult {
    int v = 0;
    if (!ParseStrictInt(raw_value, &v) || v < lo || v > hi) {
      return fail("Integer out of allowed range [" + std::to_string(lo) + ".." +
                  std::to_string(hi) + "]");
    }
    return ok_val(std::to_string(v));
  };

  if (item_id == "margin_x" || item_id == "margin_y")
    return check_int_range(-64, 128);
  if (item_id == "spacing" || item_id == "candidate_spacing" ||
      item_id == "hilite_spacing")
    return check_int_range(0, 128);
  if (item_id == "hilite_padding_x" || item_id == "hilite_padding_y")
    return check_int_range(0, 64);
  if (item_id == "border")
    return check_int_range(0, 32);
  if (item_id == "corner_radius" || item_id == "hilited_corner_radius")
    return check_int_range(0, 128);
  if (item_id == "shadow_radius")
    return check_int_range(0, 64);
  if (item_id == "shadow_offset_x" || item_id == "shadow_offset_y")
    return check_int_range(-128, 128);
  if (item_id == "min_width" || item_id == "min_height")
    return check_int_range(0, 2048);
  if (item_id == "max_width" || item_id == "max_height")
    return check_int_range(0, 4096);

  return fail("Unknown appearance item ID");
}

AppearanceStyleValues ApplyAppearanceOverridesToValues(
    const AppearanceStyleValues& base_values,
    const AppearanceOverrideMap& overrides) {
  AppearanceStyleValues v = base_values;
  for (const auto& [k, raw] : overrides) {
    int iv = 0;
    if (k == "color_scheme") {
      v.color_scheme = raw;
    } else if (k == "color_scheme_dark") {
      v.color_scheme_dark = (raw == kAppearanceInheritSentinel) ? "" : raw;
    } else if (k == "font_face") {
      v.font_face = raw;
    } else if (k == "font_point" && ParseStrictInt(raw, &iv)) {
      v.font_point = iv;
    } else if (k == "label_font_face") {
      v.label_font_face = (raw == kAppearanceInheritSentinel) ? "" : raw;
    } else if (k == "label_font_point") {
      if (raw == kAppearanceInheritSentinel)
        v.label_font_point.reset();
      else if (ParseStrictInt(raw, &iv))
        v.label_font_point = iv;
    } else if (k == "comment_font_face") {
      v.comment_font_face = (raw == kAppearanceInheritSentinel) ? "" : raw;
    } else if (k == "comment_font_point") {
      if (raw == kAppearanceInheritSentinel)
        v.comment_font_point.reset();
      else if (ParseStrictInt(raw, &iv))
        v.comment_font_point = iv;
    } else if (k == "layout_type") {
      v.layout_type = raw;
    } else if (k == "align_type") {
      v.align_type = raw;
    } else if (k == "margin_x" && ParseStrictInt(raw, &iv)) {
      v.margin_x = iv;
    } else if (k == "margin_y" && ParseStrictInt(raw, &iv)) {
      v.margin_y = iv;
    } else if (k == "spacing" && ParseStrictInt(raw, &iv)) {
      v.spacing = iv;
    } else if (k == "candidate_spacing" && ParseStrictInt(raw, &iv)) {
      v.candidate_spacing = iv;
    } else if (k == "hilite_spacing" && ParseStrictInt(raw, &iv)) {
      v.hilite_spacing = iv;
    } else if (k == "hilite_padding_x" && ParseStrictInt(raw, &iv)) {
      v.hilite_padding_x = iv;
    } else if (k == "hilite_padding_y" && ParseStrictInt(raw, &iv)) {
      v.hilite_padding_y = iv;
    } else if (k == "border" && ParseStrictInt(raw, &iv)) {
      v.border = iv;
    } else if (k == "corner_radius" && ParseStrictInt(raw, &iv)) {
      v.corner_radius = iv;
    } else if (k == "hilited_corner_radius" && ParseStrictInt(raw, &iv)) {
      v.hilited_corner_radius = iv;
    } else if (k == "shadow_radius" && ParseStrictInt(raw, &iv)) {
      v.shadow_radius = iv;
    } else if (k == "shadow_offset_x" && ParseStrictInt(raw, &iv)) {
      v.shadow_offset_x = iv;
    } else if (k == "shadow_offset_y" && ParseStrictInt(raw, &iv)) {
      v.shadow_offset_y = iv;
    } else if (k == "min_width" && ParseStrictInt(raw, &iv)) {
      v.min_width = iv;
    } else if (k == "min_height" && ParseStrictInt(raw, &iv)) {
      v.min_height = iv;
    } else if (k == "max_width" && ParseStrictInt(raw, &iv)) {
      v.max_width = iv;
    } else if (k == "max_height" && ParseStrictInt(raw, &iv)) {
      v.max_height = iv;
    } else if (k == "inline_preedit") {
      v.inline_preedit = (raw == "true" || raw == "1");
    } else if (k == "vertical_auto_reverse") {
      v.vertical_auto_reverse = (raw == "true" || raw == "1");
    } else if (k == "preedit_type") {
      v.preedit_type = raw;
    } else if (k == "label_format") {
      v.label_format = raw;
    } else if (k == "mark_text") {
      v.mark_text = raw;
    }
  }
  return v;
}

AppearanceValidationResult ValidateAppearanceDraft(
    const AppearanceStyleValues& base_values,
    const AppearanceOverrideMap& overrides,
    const std::vector<ColorSchemeSummary>* known_schemes) {
  AppearanceValidationResult ok_res;
  ok_res.ok = true;
  ok_res.code = "ok";

  AppearanceOverrideMap normalized;
  for (const auto& [k, val] : overrides) {
    const auto item_res =
        ValidateAppearanceItemEdit(k, val, base_values, known_schemes);
    if (!item_res.ok)
      return item_res;
    normalized[k] = item_res.normalized_value;
  }

  const AppearanceStyleValues eff =
      ApplyAppearanceOverridesToValues(base_values, normalized);
  const bool touched_width =
      normalized.count("min_width") || normalized.count("max_width");
  if (touched_width && eff.max_width > 0 && eff.min_width > eff.max_width) {
    AppearanceValidationResult err;
    err.ok = false;
    err.code = "validation_failed";
    err.item = "max_width";
    err.diagnostic = "max_width must be 0 (unrestricted) or >= min_width";
    return err;
  }

  const bool touched_height =
      normalized.count("min_height") || normalized.count("max_height");
  if (touched_height && eff.max_height > 0 && eff.min_height > eff.max_height) {
    AppearanceValidationResult err;
    err.ok = false;
    err.code = "validation_failed";
    err.item = "max_height";
    err.diagnostic = "max_height must be 0 (unrestricted) or >= min_height";
    return err;
  }
  return ok_res;
}

std::map<std::string, std::string> BuildDetachedRimeStyleOverrides(
    const AppearanceOverrideMap& item_overrides,
    const AppearanceStyleValues&) {
  std::map<std::string, std::string> out;
  for (const auto& [k, val] : item_overrides) {
    const std::string path = AppearanceItemToRimePath(k);
    if (path.empty())
      continue;
    if (val == kAppearanceInheritSentinel) {
      if (k == "color_scheme_dark" || k == "label_font_face" ||
          k == "comment_font_face") {
        out[path] = "";
      } else {
        out[path] = kDetachedNullSentinel;
      }
    } else {
      out[path] = val;
    }
    if (k == "layout_type") {
      // Mirror the exact compatibility overrides emitted on deploy so preview
      // and post-deploy readback always resolve the identical layout_type.
      out["style/fullscreen"] = "false";
      out["style/vertical_text"] = "false";
      out["style/text_orientation"] = "";
    }
  }
  return out;
}

StyleSettingsSnapshot ReadAppearanceSettings(
    RimeApi* rime,
    const std::filesystem::path& user_dir,
    const std::filesystem::path& shared_dir,
    const std::string& schema_id_override) {
  StyleSettingsSnapshot snap;
  snap.user_dir = user_dir;
  if (!rime || !RIME_PROVIDED(rime, config_open) ||
      !RIME_PROVIDED(rime, config_close)) {
    snap.code = "rime_api_unavailable";
    snap.diagnostic = "RimeApi config_open/config_close unavailable";
    return snap;
  }

  const ConfigTarget target{ConfigTargetKind::kWeasel, ""};
  const std::filesystem::path custom_path =
      ResolveConfigTargetPath(user_dir, target);
  std::string custom_bytes;
  snap.weasel_custom_snapshot =
      ReadTargetFileSnapshot(custom_path, &custom_bytes, &snap.weasel_custom_sha256);
  if (snap.weasel_custom_snapshot.state == weasel::FileHashState::kReadError) {
    snap.code = "read_failed";
    snap.diagnostic = "Failed to read weasel.custom.yaml";
    return snap;
  }

  InspectExplicitCustomStyleKeys(custom_bytes, &snap.explicit_custom_keys,
                                 &snap.unsupported_yaml);

  ScopedRimeConfig cfg;
  cfg.rime = rime;
  cfg.open = rime->config_open("weasel", &cfg.cfg) != False;
  if (!cfg.open) {
    snap.code = "config_open_failed";
    snap.diagnostic = "Failed to open deployed weasel config";
    return snap;
  }

  EnumerateColorSchemes(rime, &cfg.cfg, &snap.schemes);

  weasel::UIStyle resolved_style;
  LoadWeaselUIStyleWithApi(rime, &cfg.cfg, resolved_style, /*initialize=*/true);

  std::string tmp;
  if (GetStringWithOverride(rime, &cfg.cfg, "style/color_scheme", nullptr,
                            &tmp)) {
    snap.values.color_scheme = tmp;
  }
  if (GetStringWithOverride(rime, &cfg.cfg, "style/color_scheme_dark", nullptr,
                            &tmp)) {
    snap.values.color_scheme_dark = tmp;
  }

  auto scheme_exists = [&](const std::string& id) {
    return std::any_of(snap.schemes.begin(), snap.schemes.end(),
                       [&](const ColorSchemeSummary& s) { return s.id == id; });
  };
  snap.light_scheme_missing = !snap.values.color_scheme.empty() &&
                              !scheme_exists(snap.values.color_scheme);
  snap.dark_scheme_missing = !snap.values.color_scheme_dark.empty() &&
                             !scheme_exists(snap.values.color_scheme_dark);

  // Read raw font faces so compound expressions keep original spacing before
  // rmspace normalization.
  if (GetStringWithOverride(rime, &cfg.cfg, "style/font_face", nullptr, &tmp) &&
      !tmp.empty()) {
    snap.values.font_face = tmp;
  } else if (!resolved_style.font_face.empty()) {
    snap.values.font_face = wtou8(resolved_style.font_face);
  }
  snap.values.font_point = resolved_style.font_point;

  if (GetStringWithOverride(rime, &cfg.cfg, "style/label_font_face", nullptr,
                            &tmp)) {
    snap.values.label_font_face = tmp;
  }
  int raw_int = 0;
  if (GetIntWithOverride(rime, &cfg.cfg, "style/label_font_point", nullptr,
                         &raw_int)) {
    snap.values.label_font_point = std::abs(raw_int);
  } else {
    snap.values.label_font_point.reset();
  }

  if (GetStringWithOverride(rime, &cfg.cfg, "style/comment_font_face", nullptr,
                            &tmp)) {
    snap.values.comment_font_face = tmp;
  }
  if (GetIntWithOverride(rime, &cfg.cfg, "style/comment_font_point", nullptr,
                         &raw_int)) {
    snap.values.comment_font_point = std::abs(raw_int);
  } else {
    snap.values.comment_font_point.reset();
  }

  snap.values.layout_type = LayoutTypeToString(resolved_style.layout_type);
  snap.values.align_type = AlignTypeToString(resolved_style.align_type);
  snap.values.preedit_type = PreeditTypeToString(resolved_style.preedit_type);
  snap.values.inline_preedit = resolved_style.inline_preedit;
  snap.values.vertical_auto_reverse = resolved_style.vertical_auto_reverse;
  snap.values.label_format = wtou8(resolved_style.label_text_format);
  snap.values.mark_text = wtou8(resolved_style.mark_text);

  // Read raw pre-normalization layout integers so we can report both configured
  // and natively normalized metrics accurately.
  snap.values.border = resolved_style.border;
  snap.values.corner_radius = resolved_style.round_corner_ex;
  snap.values.hilited_corner_radius = resolved_style.round_corner;
  snap.values.hilite_padding_x = resolved_style.hilite_padding_x;
  snap.values.hilite_padding_y = resolved_style.hilite_padding_y;
  snap.values.shadow_radius = resolved_style.shadow_radius;
  snap.values.shadow_offset_x = resolved_style.shadow_offset_x;
  snap.values.shadow_offset_y = resolved_style.shadow_offset_y;
  snap.values.min_width = resolved_style.min_width;
  snap.values.min_height = resolved_style.min_height;
  snap.values.max_width = resolved_style.max_width;
  snap.values.max_height = resolved_style.max_height;

  snap.values.margin_x = resolved_style.margin_x;
  if (GetIntWithOverride(rime, &cfg.cfg, "style/layout/margin_x", nullptr,
                         &raw_int)) {
    snap.values.margin_x = raw_int;
  }
  snap.values.margin_y = resolved_style.margin_y;
  if (GetIntWithOverride(rime, &cfg.cfg, "style/layout/margin_y", nullptr,
                         &raw_int)) {
    snap.values.margin_y = raw_int;
  }
  snap.values.spacing = resolved_style.spacing;
  if (GetIntWithOverride(rime, &cfg.cfg, "style/layout/spacing", nullptr,
                         &raw_int)) {
    snap.values.spacing = std::abs(raw_int);
  }
  snap.values.candidate_spacing = resolved_style.candidate_spacing;
  if (GetIntWithOverride(rime, &cfg.cfg, "style/layout/candidate_spacing",
                         nullptr, &raw_int)) {
    snap.values.candidate_spacing = std::abs(raw_int);
  }
  snap.values.hilite_spacing = resolved_style.hilite_spacing;
  if (GetIntWithOverride(rime, &cfg.cfg, "style/layout/hilite_spacing", nullptr,
                         &raw_int)) {
    snap.values.hilite_spacing = std::abs(raw_int);
  }

  snap.resolved.spacing = resolved_style.spacing;
  snap.resolved.candidate_spacing = resolved_style.candidate_spacing;
  snap.resolved.hilite_spacing = resolved_style.hilite_spacing;
  snap.resolved.margin_x = resolved_style.margin_x;
  snap.resolved.margin_y = resolved_style.margin_y;
  snap.resolved.max_width = resolved_style.max_width;
  snap.resolved.max_height = resolved_style.max_height;
  snap.resolved.inline_preedit = resolved_style.inline_preedit;
  snap.resolved.spacing_adjusted =
      (snap.resolved.spacing != snap.values.spacing) ||
      (snap.resolved.candidate_spacing != snap.values.candidate_spacing) ||
      (snap.resolved.hilite_spacing != snap.values.hilite_spacing) ||
      (snap.resolved.margin_x != snap.values.margin_x) ||
      (snap.resolved.margin_y != snap.values.margin_y);

  // Detect legacy layout keys
  bool btmp = false;
  std::string stmp;
  snap.has_legacy_layout_keys =
      (GetBoolWithOverride(rime, &cfg.cfg, "style/fullscreen", nullptr, &btmp) &&
       btmp) ||
      (GetBoolWithOverride(rime, &cfg.cfg, "style/vertical_text", nullptr,
                           &btmp) &&
       btmp) ||
      (GetStringWithOverride(rime, &cfg.cfg, "style/text_orientation", nullptr,
                             &stmp) &&
       !stmp.empty());

  // Active skin awareness
  if (GetStringWithOverride(rime, &cfg.cfg, "style/skin", nullptr, &tmp) &&
      !tmp.empty()) {
    snap.active_skin_id = tmp;
    snap.has_active_skin = true;
  }
  if (GetStringWithOverride(rime, &cfg.cfg, "style/skin_theme", nullptr, &tmp)) {
    snap.skin_theme_pref = tmp;
  }

  InspectSchemaStyleOverrides(rime, user_dir, shared_dir, schema_id_override,
                              &snap.schema_override);

  // Build dependency fingerprint from active weasel.yaml + custom sha + skin
  std::string fp_seed = snap.weasel_custom_sha256 + "|" + snap.active_skin_id +
                        "|" + snap.values.color_scheme + "|" +
                        snap.values.color_scheme_dark + "|" +
                        snap.values.layout_type;
  snap.dependency_fingerprint = ComputeFnv1a64(fp_seed);

  snap.ok = true;
  snap.code = "ok";
  return snap;
}

bool PlanAppearancePatches(const StyleSettingsSnapshot& snapshot,
                           const AppearanceOverrideMap& overrides,
                           PatchPlan* out_plan,
                           std::string* out_error_code,
                           std::string* out_diagnostic) {
  if (!out_plan)
    return false;
  *out_plan = PatchPlan{};
  out_plan->target_kind = ConfigTargetKind::kWeasel;

  if (snapshot.unsupported_yaml) {
    if (out_error_code)
      *out_error_code = "unsupported_yaml";
    if (out_diagnostic)
      *out_diagnostic = "weasel.custom.yaml contains unsupported YAML syntax";
    return false;
  }

  const auto val =
      ValidateAppearanceDraft(snapshot.values, overrides, &snapshot.schemes);
  if (!val.ok) {
    if (out_error_code)
      *out_error_code = val.code;
    if (out_diagnostic)
      *out_diagnostic = val.diagnostic;
    return false;
  }

  for (const auto& [k, raw] : overrides) {
    const auto item_res =
        ValidateAppearanceItemEdit(k, raw, snapshot.values, &snapshot.schemes);
    if (!item_res.ok) {
      if (out_error_code)
        *out_error_code = item_res.code;
      if (out_diagnostic)
        *out_diagnostic = item_res.diagnostic;
      return false;
    }
    const std::string& norm = item_res.normalized_value;
    const std::string path = AppearanceItemToRimePath(k);
    if (path.empty())
      continue;

    if (k == "color_scheme_dark" || k == "label_font_face" ||
        k == "comment_font_face") {
      if (norm == kAppearanceInheritSentinel) {
        out_plan->ops.push_back(PatchOp::SetPatchString(path, ""));
      } else {
        out_plan->ops.push_back(PatchOp::SetPatchString(path, norm));
      }
    } else if (k == "label_font_point" || k == "comment_font_point") {
      if (norm == kAppearanceInheritSentinel) {
        out_plan->ops.push_back(PatchOp::SetPatchNull(path));
      } else {
        int iv = 0;
        ParseStrictInt(norm, &iv);
        out_plan->ops.push_back(PatchOp::SetPatchInt(path, iv));
      }
    } else if (k == "color_scheme" || k == "font_face" || k == "layout_type" ||
               k == "align_type" || k == "preedit_type" ||
               k == "label_format" || k == "mark_text") {
      out_plan->ops.push_back(PatchOp::SetPatchString(path, norm));
      if (k == "layout_type") {
        // Ensure legacy keys cannot override style/layout/type (see
        // RimeWithWeasel.cpp:1289-1291 and UIStyleSettings.cpp:684-688).
        if (snapshot.has_legacy_layout_keys ||
            snapshot.explicit_custom_keys.count("style/fullscreen") ||
            snapshot.explicit_custom_keys.count("style/vertical_text") ||
            snapshot.explicit_custom_keys.count("style/text_orientation")) {
          out_plan->ops.push_back(
              PatchOp::SetPatchBool("style/fullscreen", false));
          out_plan->ops.push_back(
              PatchOp::SetPatchBool("style/vertical_text", false));
          out_plan->ops.push_back(
              PatchOp::SetPatchString("style/text_orientation", ""));
        }
      }
    } else if (k == "inline_preedit" || k == "vertical_auto_reverse") {
      out_plan->ops.push_back(
          PatchOp::SetPatchBool(path, norm == "true" || norm == "1"));
    } else {
      int iv = 0;
      if (!ParseStrictInt(norm, &iv)) {
        if (out_error_code)
          *out_error_code = "validation_failed";
        return false;
      }
      out_plan->ops.push_back(PatchOp::SetPatchInt(path, iv));
    }
  }
  return true;
}

AppearanceApplyResult ExecuteAppearanceApplyTransaction(
    const AppearanceApplyRequest& request,
    RimeApi* rime,
    const SettingsDeploymentHooks& hooks) {
  AppearanceApplyResult res;

  if (!rime || !RIME_PROVIDED(rime, config_open) ||
      !RIME_PROVIDED(rime, deploy_config_file)) {
    res.code = ConfigTransactionCode::kDeployFailed;
    res.phase = "validate";
    res.diagnostic = "RimeApi unavailable";
    return res;
  }

  if (hooks.check_user_dir_unchanged && !hooks.check_user_dir_unchanged()) {
    res.code = ConfigTransactionCode::kConflict;
    res.phase = "validate";
    res.diagnostic = "user_dir_changed";
    return res;
  }

  const StyleSettingsSnapshot current =
      ReadAppearanceSettings(rime, request.user_dir, request.shared_dir);
  if (!current.ok) {
    res.code = ConfigTransactionCode::kDeployFailed;
    res.phase = "read";
    res.diagnostic = current.diagnostic;
    return res;
  }

  if (!FileHashSnapshotsEqual(current.weasel_custom_snapshot,
                              request.expected_custom_snapshot) ||
      (!request.expected_custom_sha256.empty() &&
       current.weasel_custom_sha256 != request.expected_custom_sha256)) {
    res.code = ConfigTransactionCode::kConflict;
    res.phase = "validate";
    res.diagnostic = "weasel.custom.yaml changed externally";
    res.final_snapshot = current.weasel_custom_snapshot;
    res.final_sha256 = current.weasel_custom_sha256;
    return res;
  }

  if (request.overrides.empty()) {
    res.code = ConfigTransactionCode::kUnchanged;
    res.phase = "validate";
    res.final_snapshot = current.weasel_custom_snapshot;
    res.final_sha256 = current.weasel_custom_sha256;
    return res;
  }

  PatchPlan plan;
  std::string err_code;
  std::string err_diag;
  if (!PlanAppearancePatches(current, request.overrides, &plan, &err_code,
                             &err_diag)) {
    res.code = (err_code == "unsupported_yaml")
                   ? ConfigTransactionCode::kUnsupportedYaml
                   : ConfigTransactionCode::kValidationFailed;
    res.phase = "validate";
    res.diagnostic = err_diag;
    return res;
  }

  const ConfigTarget target{ConfigTargetKind::kWeasel, ""};
  const std::filesystem::path custom_path =
      ResolveConfigTargetPath(request.user_dir, target);
  std::string original_bytes;
  std::string original_sha;
  const weasel::FileHashSnapshot live_snap =
      ReadTargetFileSnapshot(custom_path, &original_bytes, &original_sha);
  if (live_snap.state == weasel::FileHashState::kReadError) {
    res.code = ConfigTransactionCode::kConflict;
    res.phase = "read";
    res.diagnostic = "Failed to read weasel.custom.yaml";
    return res;
  }
  if (!FileHashSnapshotsEqual(live_snap, request.expected_custom_snapshot)) {
    res.code = ConfigTransactionCode::kConflict;
    res.phase = "validate";
    res.diagnostic = "weasel.custom.yaml changed concurrently";
    return res;
  }

  const PatchResult patched = PatchCustomYaml(original_bytes, plan, rime);
  if (patched.status == PatchStatus::kUnchanged) {
    res.code = ConfigTransactionCode::kUnchanged;
    res.phase = "patch";
    res.final_snapshot = live_snap;
    res.final_sha256 = original_sha;
    return res;
  }
  if (patched.status != PatchStatus::kOk) {
    res.code = (patched.status == PatchStatus::kUnsupportedYaml)
                   ? ConfigTransactionCode::kUnsupportedYaml
                   : ConfigTransactionCode::kValidationFailed;
    res.phase = "patch";
    res.diagnostic = patched.diagnostic;
    return res;
  }

  // Expected style after deployment for strict semantic readback verification.
  const AppearanceStyleValues expected_values =
      ApplyAppearanceOverridesToValues(current.values, request.overrides);
  const auto overrides_copy = request.overrides;
  const std::string expected_active_skin = current.active_skin_id;

  // H9: Capture base weasel.yaml dependency snapshots before acquiring lock so
  // in-lock pre_publish_verify catches scheme/skin/base-file drift!
  const std::filesystem::path user_weasel_path =
      request.user_dir / L"weasel.yaml";
  std::string expected_user_weasel_sha;
  const weasel::FileHashSnapshot expected_user_weasel_snap =
      ReadTargetFileSnapshot(user_weasel_path, nullptr,
                             &expected_user_weasel_sha, 1024u * 1024u);
  const std::filesystem::path shared_weasel_path =
      request.shared_dir.empty() ? std::filesystem::path()
                                 : (request.shared_dir / L"weasel.yaml");
  std::string expected_shared_weasel_sha;
  const weasel::FileHashSnapshot expected_shared_weasel_snap =
      shared_weasel_path.empty()
          ? weasel::FileHashSnapshot{}
          : ReadTargetFileSnapshot(shared_weasel_path, nullptr,
                                   &expected_shared_weasel_sha, 1024u * 1024u);

  SettingsTransactionRequest tx;
  tx.user_dir = request.user_dir;
  tx.shared_dir = request.shared_dir;
  tx.target = target;
  tx.expected_snapshot = request.expected_custom_snapshot;
  tx.expected_sha256 = request.expected_custom_sha256;
  tx.proposed_bytes = patched.patched_yaml;
  tx.pre_publish_verify = [&request, &current, rime, overrides_copy,
                           user_weasel_path, expected_user_weasel_snap,
                           expected_user_weasel_sha, shared_weasel_path,
                           expected_shared_weasel_snap,
                           expected_shared_weasel_sha](
                              std::string* out_err) -> bool {
    if (!IsSafeDirectoryNoReparse(request.user_dir)) {
      if (out_err)
        *out_err = "User directory failed no-reparse check inside lock";
      return false;
    }
    std::string cur_uw_sha;
    const auto cur_uw_snap = ReadTargetFileSnapshot(
        user_weasel_path, nullptr, &cur_uw_sha, 1024u * 1024u);
    if (!FileHashSnapshotsEqual(cur_uw_snap, expected_user_weasel_snap) ||
        cur_uw_sha != expected_user_weasel_sha) {
      if (out_err)
        *out_err = "User weasel.yaml dependency drifted inside lock";
      return false;
    }
    if (!shared_weasel_path.empty()) {
      std::string cur_sw_sha;
      const auto cur_sw_snap = ReadTargetFileSnapshot(
          shared_weasel_path, nullptr, &cur_sw_sha, 1024u * 1024u);
      if (!FileHashSnapshotsEqual(cur_sw_snap, expected_shared_weasel_snap) ||
          cur_sw_sha != expected_shared_weasel_sha) {
        if (out_err)
          *out_err = "Shared weasel.yaml dependency drifted inside lock";
        return false;
      }
    }
    const StyleSettingsSnapshot locked =
        ReadAppearanceSettings(rime, request.user_dir, request.shared_dir);
    if (!locked.ok ||
        !FileHashSnapshotsEqual(locked.weasel_custom_snapshot,
                                current.weasel_custom_snapshot) ||
        locked.weasel_custom_sha256 != current.weasel_custom_sha256 ||
        locked.dependency_fingerprint != current.dependency_fingerprint ||
        locked.active_skin_id != current.active_skin_id) {
      if (out_err)
        *out_err = "Appearance state or active skin drifted inside lock";
      return false;
    }
    auto scheme_present = [&](const std::string& id) {
      return std::any_of(
          locked.schemes.begin(), locked.schemes.end(),
          [&](const ColorSchemeSummary& s) { return s.id == id; });
    };
    for (const auto& [k, val] : overrides_copy) {
      if ((k == "color_scheme" || k == "color_scheme_dark") && !val.empty() &&
          val != kAppearanceInheritSentinel && !scheme_present(val)) {
        if (out_err)
          *out_err = "Referenced color scheme disappeared inside lock: " + val;
        return false;
      }
    }
    return true;
  };
  tx.verify_deployed = [overrides_copy, expected_values, expected_active_skin](
                           RimeApi* api, std::string* out_err) -> bool {
    ScopedRimeConfig cfg;
    cfg.rime = api;
    cfg.open = api->config_open("weasel", &cfg.cfg) != False;
    if (!cfg.open) {
      if (out_err)
        *out_err = "Failed to reopen deployed weasel config";
      return false;
    }

    weasel::UIStyle loaded;
    LoadWeaselUIStyleWithApi(api, &cfg.cfg, loaded, /*initialize=*/true);

    // Verify active skin was NOT disturbed by appearance edits!
    std::string live_skin;
    GetStringWithOverride(api, &cfg.cfg, "style/skin", nullptr, &live_skin);
    if (live_skin != expected_active_skin) {
      if (out_err)
        *out_err = "Unexpected style/skin change during appearance deploy";
      return false;
    }

    for (const auto& [k, raw] : overrides_copy) {
      if (k == "color_scheme") {
        std::string got;
        if (!GetStringWithOverride(api, &cfg.cfg, "style/color_scheme", nullptr,
                                   &got) ||
            got != expected_values.color_scheme) {
          if (out_err)
            *out_err = "Deployed color_scheme mismatch";
          return false;
        }
      } else if (k == "color_scheme_dark") {
        std::string got;
        GetStringWithOverride(api, &cfg.cfg, "style/color_scheme_dark", nullptr,
                              &got);
        if (got != expected_values.color_scheme_dark) {
          if (out_err)
            *out_err = "Deployed color_scheme_dark mismatch";
          return false;
        }
      } else if (k == "font_face") {
        if (loaded.font_face !=
            NormalizeFontFaceSpace(u8tow(expected_values.font_face))) {
          if (out_err)
            *out_err = "Deployed font_face mismatch";
          return false;
        }
      } else if (k == "font_point") {
        if (loaded.font_point != expected_values.font_point) {
          if (out_err)
            *out_err = "Deployed font_point mismatch";
          return false;
        }
      } else if (k == "label_font_point") {
        const int want = expected_values.label_font_point.has_value()
                             ? *expected_values.label_font_point
                             : expected_values.font_point;
        if (loaded.label_font_point != want) {
          if (out_err)
            *out_err = "Deployed label_font_point mismatch";
          return false;
        }
      } else if (k == "comment_font_point") {
        const int want = expected_values.comment_font_point.has_value()
                             ? *expected_values.comment_font_point
                             : expected_values.font_point;
        if (loaded.comment_font_point != want) {
          if (out_err)
            *out_err = "Deployed comment_font_point mismatch";
          return false;
        }
      } else if (k == "layout_type") {
        if (LayoutTypeToString(loaded.layout_type) !=
            expected_values.layout_type) {
          if (out_err)
            *out_err = "Deployed layout_type mismatch";
          return false;
        }
      } else if (k == "align_type") {
        if (AlignTypeToString(loaded.align_type) !=
            expected_values.align_type) {
          if (out_err)
            *out_err = "Deployed align_type mismatch";
          return false;
        }
      } else if (k == "border") {
        if (loaded.border != expected_values.border) {
          if (out_err)
            *out_err = "Deployed border mismatch";
          return false;
        }
      } else if (k == "corner_radius") {
        if (loaded.round_corner_ex != expected_values.corner_radius) {
          if (out_err)
            *out_err = "Deployed corner_radius mismatch";
          return false;
        }
      } else if (k == "hilited_corner_radius") {
        if (loaded.round_corner != expected_values.hilited_corner_radius) {
          if (out_err)
            *out_err = "Deployed hilited_corner_radius mismatch";
          return false;
        }
      } else if (k == "hilite_padding_x") {
        if (loaded.hilite_padding_x != expected_values.hilite_padding_x) {
          if (out_err)
            *out_err = "Deployed hilite_padding_x mismatch";
          return false;
        }
      } else if (k == "hilite_padding_y") {
        if (loaded.hilite_padding_y != expected_values.hilite_padding_y) {
          if (out_err)
            *out_err = "Deployed hilite_padding_y mismatch";
          return false;
        }
      } else if (k == "shadow_radius") {
        if (loaded.shadow_radius != expected_values.shadow_radius) {
          if (out_err)
            *out_err = "Deployed shadow_radius mismatch";
          return false;
        }
      } else if (k == "preedit_type") {
        if (PreeditTypeToString(loaded.preedit_type) !=
            expected_values.preedit_type) {
          if (out_err)
            *out_err = "Deployed preedit_type mismatch";
          return false;
        }
      } else if (k == "label_format") {
        if (wtou8(loaded.label_text_format) != expected_values.label_format) {
          if (out_err)
            *out_err = "Deployed label_format mismatch";
          return false;
        }
      } else if (k == "mark_text") {
        if (wtou8(loaded.mark_text) != expected_values.mark_text) {
          if (out_err)
            *out_err = "Deployed mark_text mismatch";
          return false;
        }
      }
    }
    return true;
  };

  const SettingsTransactionResult tx_res =
      ExecuteSettingsTransaction(tx, rime, hooks);
  res.code = tx_res.code;
  res.phase = tx_res.phase;
  res.diagnostic = tx_res.diagnostic;
  res.backup_dir = tx_res.backup_dir;
  res.backup_file = tx_res.backup_file;
  res.final_snapshot = tx_res.final_snapshot;
  res.final_sha256 = tx_res.final_sha256;
  res.final_snapshot_matches_published = tx_res.final_snapshot_matches_published;
  res.rolled_back = tx_res.rolled_back;
  res.recovery_required = tx_res.recovery_required;
  res.reload_pending = tx_res.reload_pending;
  res.reload_failed = tx_res.reload_failed;
  return res;
}

}  // namespace hare
