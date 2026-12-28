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

namespace weasel {

struct SkinYamlNode;

struct SkinColorOverrides {
  uint32_t mask = 0;
  std::array<uint32_t, kSkinColorCount> colors{};
};

struct SkinVariantSpec {
  std::wstring background_image;
  SkinBgMode background_mode = SkinBgMode::Stretch;
  SkinInsets background_slice;
  SkinInsets background_padding;

  std::wstring sprite_image;
  SkinAnchor sprite_anchor = SkinAnchor::TopRight;
  SkinAnchor sprite_pivot = SkinAnchor::BottomLeft;
  int sprite_offset_x = 0;
  int sprite_offset_y = 0;
  int sprite_scale_thousandths = kSkinScaleThousandthsDefault;
  SkinSpriteZOrder sprite_z_order = SkinSpriteZOrder::BehindText;

  ColorFormat color_format = COLOR_ABGR;
  SkinColorOverrides colors;

  bool has_background() const { return !background_image.empty(); }
  bool has_sprite() const { return !sprite_image.empty(); }
  bool has_any_image() const { return has_background() || has_sprite(); }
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
