// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <HareSkinStyle.h>
#include <WeaselStyleColor.h>
#include <rime_api.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace weasel {

struct SkinYamlNode;

struct SkinColorOverrides {
  uint32_t mask = 0;
  std::array<uint32_t, kSkinColorCount> colors{};

  bool operator==(const SkinColorOverrides& rhs) const {
    if (mask != rhs.mask)
      return false;
    for (size_t i = 0; i < kSkinColorCount; ++i) {
      if ((mask & (1u << i)) && colors[i] != rhs.colors[i])
        return false;
    }
    return true;
  }
  bool operator!=(const SkinColorOverrides& rhs) const {
    return !(*this == rhs);
  }
};

struct SkinBackgroundSpec {
  std::wstring image;
  SkinBgMode mode = SkinBgMode::Stretch;
  SkinBgRepeat repeat_x = SkinBgRepeat::Stretch;
  SkinBgRepeat repeat_y = SkinBgRepeat::Stretch;
  SkinInsets slice;
  SkinInsets padding;

  bool has_image() const { return !image.empty(); }

  bool operator==(const SkinBackgroundSpec& rhs) const {
    return image == rhs.image && mode == rhs.mode && repeat_x == rhs.repeat_x &&
           repeat_y == rhs.repeat_y && slice == rhs.slice &&
           padding == rhs.padding;
  }
  bool operator!=(const SkinBackgroundSpec& rhs) const {
    return !(*this == rhs);
  }
};

struct SkinSpriteSpec {
  std::wstring image;
  SkinAnchor anchor = SkinAnchor::TopRight;
  SkinAnchor pivot = SkinAnchor::BottomLeft;
  int offset_x = 0;
  int offset_y = 0;
  int scale_thousandths = kSkinScaleThousandthsDefault;
  SkinSpriteZOrder z_order = SkinSpriteZOrder::BehindText;

  bool has_image() const { return !image.empty(); }

  bool operator==(const SkinSpriteSpec& rhs) const {
    return image == rhs.image && anchor == rhs.anchor && pivot == rhs.pivot &&
           offset_x == rhs.offset_x && offset_y == rhs.offset_y &&
           scale_thousandths == rhs.scale_thousandths && z_order == rhs.z_order;
  }
  bool operator!=(const SkinSpriteSpec& rhs) const { return !(*this == rhs); }
};

struct SkinVariantSpec {
  std::wstring background_image;
  SkinBgMode background_mode = SkinBgMode::Stretch;
  SkinBgRepeat background_repeat_x = SkinBgRepeat::Stretch;
  SkinBgRepeat background_repeat_y = SkinBgRepeat::Stretch;
  SkinInsets background_slice;
  SkinInsets background_padding;

  SkinBackgroundSpec preedit_background;
  std::vector<SkinSpriteSpec> sprites;

  ColorFormat color_format = COLOR_ABGR;
  SkinColorOverrides colors;
  SkinLayoutOverrides layout;

  bool has_background() const { return !background_image.empty(); }
  bool has_preedit_background() const { return preedit_background.has_image(); }
  bool has_sprites() const { return !sprites.empty(); }
  bool has_any_image() const {
    if (has_background() || has_preedit_background())
      return true;
    for (const auto& sp : sprites) {
      if (sp.has_image())
        return true;
    }
    return false;
  }

  bool operator==(const SkinVariantSpec& rhs) const {
    return background_image == rhs.background_image &&
           background_mode == rhs.background_mode &&
           background_repeat_x == rhs.background_repeat_x &&
           background_repeat_y == rhs.background_repeat_y &&
           background_slice == rhs.background_slice &&
           background_padding == rhs.background_padding &&
           preedit_background == rhs.preedit_background &&
           sprites == rhs.sprites && colors == rhs.colors &&
           layout == rhs.layout;
  }
  bool operator!=(const SkinVariantSpec& rhs) const { return !(*this == rhs); }
};

struct SkinManifest {
  uint32_t version = 0;
  std::wstring name;
  std::wstring author;
  SkinVariantSpec light;
  SkinVariantSpec dark;
};

struct SafeFileMetadata {
  uint64_t file_size = 0;
  uint64_t revision_token = 0;
};

enum class SkinResolveStatus {
  kDisabled = 0,
  kOk,
  kInvalidId,
  kNotFound,
  kAccessDenied,
  kUnsafePath,
  kInvalidManifest,
  kMissingAsset,
};

struct SkinResolveResult {
  SkinResolveStatus status = SkinResolveStatus::kDisabled;
  SkinStylePtr skin;
  std::string error_detail;
};

SkinThemePreference ParseSkinThemePreference(const std::string& text);
SkinVariant ResolveSkinVariant(SkinThemePreference preference,
                               bool system_dark_mode);

// Parses a skin.yaml version 1 document into light and dark (inherited)
// variant specifications. Rejects invalid versions, syntax/limit violations,
// out-of-range values, and manifests without any image.
bool ParseSkinManifestYaml(const std::string& yaml_utf8,
                           const std::string& skin_id,
                           SkinManifest* out,
                           std::string* error_detail = nullptr);

// Validates that <root_dir>/skins/<skin_id>/<filename> is a regular file
// contained directly under <root_dir>/skins/<skin_id> without traversing any
// reparse points. Captures file size and a metadata-derived revision token.
// When out_bytes is non-null, reads up to max_read_bytes (failing if larger).
bool ReadSafeSkinFile(const std::filesystem::path& root_dir,
                      const std::string& skin_id,
                      const std::wstring& filename,
                      uint64_t max_file_bytes,
                      SafeFileMetadata* out_meta,
                      std::string* out_bytes = nullptr,
                      std::string* error_detail = nullptr);

// Resolves a skin from user/shared root directories following Section 3.1-3.3:
// user directory shadows shared directory completely; invalid user skins do
// NOT fall back to shared.
SkinResolveResult ResolveSkinFromDirectories(
    const std::filesystem::path& user_dir,
    const std::filesystem::path& shared_dir,
    const std::string& skin_id,
    SkinThemePreference theme_pref,
    bool system_dark_mode,
    const SkinColorOverrides& light_overrides = {},
    const SkinColorOverrides& dark_overrides = {});

// Reads style/skin, style/skin_theme, style/skin_colors/*, and
// style/skin_colors_dark/* from a deployed RimeConfig and resolves SkinStylePtr.
// Returns nullptr when skins are disabled or the configured skin is invalid.
SkinStylePtr ResolveSkinFromRimeConfig(
    RimeApi* api,
    RimeConfig* config,
    bool system_dark_mode,
    const std::filesystem::path& user_dir,
    const std::filesystem::path& shared_dir);

// Schema-level override helper: returns true if the schema config explicitly
// specifies style/skin (in which case *out_skin is updated, possibly to nullptr
// if empty or invalid); returns false if style/skin is absent so the base skin
// is preserved.
bool TryResolveSchemaSkinOverride(RimeApi* api,
                                  RimeConfig* schema_config,
                                  bool system_dark_mode,
                                  const std::filesystem::path& user_dir,
                                  const std::filesystem::path& shared_dir,
                                  SkinStylePtr* out_skin);

}  // namespace weasel
