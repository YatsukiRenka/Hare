// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "AppearanceSettings.h"

#include <HareSkinPreview.h>
#include <HareSkinStyle.h>
#include <WeaselIPCData.h>
#include <rime_api.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace hare {

enum class AppearancePreviewTheme {
  kLight = 0,
  kDark,
};

enum class AppearancePreviewMode {
  kPlain = 0,
  kActiveSkin,
};

enum class AppearancePreviewScope {
  kBase = 0,
  kEffectiveSchema,
};

struct AppearancePreviewRequest {
  uint64_t request_id = 0;
  std::string draft_token;
  uint64_t sequence = 0;
  AppearancePreviewTheme theme = AppearancePreviewTheme::kLight;
  AppearancePreviewMode mode = AppearancePreviewMode::kPlain;
  AppearancePreviewScope scope = AppearancePreviewScope::kBase;
  std::string schema_id;
  AppearanceOverrideMap overrides;
  AppearanceStyleValues base_values;
};

struct StylePreviewSnapshot {
  bool ok = false;
  std::string diagnostic;
  uint64_t request_id = 0;
  std::string draft_token;
  uint64_t sequence = 0;
  AppearancePreviewTheme theme = AppearancePreviewTheme::kLight;
  AppearancePreviewMode mode = AppearancePreviewMode::kPlain;
  AppearancePreviewScope scope = AppearancePreviewScope::kBase;

  std::string resolved_scheme_id;
  bool dark_fallback_to_light = false;
  bool active_skin_requested = false;
  bool active_skin_resolved = false;
  std::string active_skin_id;
  std::string skin_warning;
  bool schema_override_applied = false;
  std::string schema_id;
  std::filesystem::path user_dir;
  std::filesystem::path shared_dir;

  weasel::UIStyle style;
  weasel::SkinStylePtr skin;
};

// Worker-safe detached style resolver: opens read-only deployed `weasel`
// configuration, applies unsaved draft overrides through detached lookup
// without mutating any RimeConfig handle, resolves light/dark scheme (with
// dark->light fallback), resolves optional active skin (or clears skin for
// pure-color comparison), and optionally overlays schema-level style overrides.
StylePreviewSnapshot ResolveAppearancePreviewStyle(
    RimeApi* rime,
    const std::filesystem::path& user_dir,
    const std::filesystem::path& shared_dir,
    const AppearancePreviewRequest& request);

// UI-thread Direct2D renderer wrapping Stage 6's weasel::PreviewRenderer.
// Always sets include_png = true (pure-color preview always renders a real
// offscreen Direct2D PNG) and explicitly clears request.skin and
// request.style.skin in kPlain mode.
weasel::PreviewResult RenderAppearancePreview(
    weasel::PreviewRenderer& renderer,
    const StylePreviewSnapshot& snapshot,
    UINT dpi = 96,
    RECT work_area = {0, 0, 1920, 1080},
    bool include_pixels = false,
    weasel::ISkinAssetProvider* asset_provider = nullptr,
    bool include_png = true);

// Builds `appearance.frame` and chunked `appearance.frame_part` Base64URL
// messages using the same 256 KiB inline / 192 KiB chunk / 8 MiB encoded cap
// as Stage 6 skin frames.
bool BuildAppearancePreviewFrameMessages(
    const StylePreviewSnapshot& snapshot,
    uint64_t frame_id,
    const weasel::PreviewResult& result,
    std::vector<std::wstring>* out_messages);

}  // namespace hare
