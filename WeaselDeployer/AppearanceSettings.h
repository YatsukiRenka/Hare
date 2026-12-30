// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "CustomYamlPatch.h"
#include "SettingsDeployment.h"

#include <WeaselIPCData.h>
#include <rime_api.h>

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace hare {

// Special draft sentinel indicating an inheritable field should revert to
// inherited behavior (removing an owned override or setting null/empty).
constexpr const char* kAppearanceInheritSentinel = "__inherit__";

struct ColorSchemeSummary {
  std::string id;
  std::string name;
  std::string author;
  std::string back_color_hex;
  std::string text_color_hex;
  std::string hilited_back_hex;
  std::string hilited_text_hex;
};

struct AppearanceStyleValues {
  std::string color_scheme = "aqua";
  std::string color_scheme_dark;  // empty = follow light scheme

  std::string font_face = "Microsoft YaHei";
  int font_point = 14;
  std::string label_font_face;  // empty = inherit font_face
  std::optional<int> label_font_point;  // nullopt = inherit font_point; 0 = hide
  std::string comment_font_face;  // empty = inherit font_face
  std::optional<int> comment_font_point;  // nullopt = inherit font_point; 0 = hide

  std::string layout_type = "vertical";
  std::string align_type = "center";
  int margin_x = 12;
  int margin_y = 12;
  int spacing = 10;
  int candidate_spacing = 5;
  int hilite_spacing = 4;
  int hilite_padding_x = 2;
  int hilite_padding_y = 2;
  int border = 3;
  int corner_radius = 4;
  int hilited_corner_radius = 4;
  int shadow_radius = 0;
  int shadow_offset_x = 4;
  int shadow_offset_y = 4;
  int min_width = 160;
  int min_height = 0;
  int max_width = 0;
  int max_height = 0;
  bool inline_preedit = false;
  bool vertical_auto_reverse = false;
  std::string preedit_type = "composition";
  std::string label_format = "%s.";
  std::string mark_text;
};

struct ResolvedLayoutMetrics {
  int spacing = 0;
  int candidate_spacing = 0;
  int hilite_spacing = 0;
  int margin_x = 0;
  int margin_y = 0;
  int max_width = 0;
  int max_height = 0;
  bool inline_preedit = false;
  bool spacing_adjusted = false;
};

struct SchemaStyleOverrideInfo {
  std::string schema_id;
  std::string schema_name;
  bool has_override = false;
  bool has_skin_override = false;
  std::vector<std::string> override_keys;
};

struct StyleSettingsSnapshot {
  bool ok = false;
  std::string code;
  std::string diagnostic;
  std::filesystem::path user_dir;
  weasel::FileHashSnapshot weasel_custom_snapshot;
  std::string weasel_custom_sha256;
  uint64_t dependency_fingerprint = 0;
  bool unsupported_yaml = false;

  AppearanceStyleValues values;
  ResolvedLayoutMetrics resolved;
  std::vector<ColorSchemeSummary> schemes;
  bool light_scheme_missing = false;
  bool dark_scheme_missing = false;

  std::set<std::string> explicit_custom_keys;
  bool has_legacy_layout_keys = false;

  std::string active_skin_id;
  std::string skin_theme_pref;
  bool has_active_skin = false;

  SchemaStyleOverrideInfo schema_override;
};

// Map from appearance item ID (e.g. "color_scheme", "font_face", "layout_type")
// to validated canonical draft string (or kAppearanceInheritSentinel).
using AppearanceOverrideMap = std::map<std::string, std::string>;

struct AppearanceValidationResult {
  bool ok = false;
  std::string code;
  std::string item;
  std::string normalized_value;
  std::string diagnostic;
};

struct AppearanceApplyRequest {
  std::filesystem::path user_dir;
  std::filesystem::path shared_dir;
  weasel::FileHashSnapshot expected_custom_snapshot;
  std::string expected_custom_sha256;
  AppearanceOverrideMap overrides;
};

struct AppearanceApplyResult {
  ConfigTransactionCode code = ConfigTransactionCode::kDeployFailedRolledBack;
  std::string phase;
  std::string diagnostic;
  std::filesystem::path backup_dir;
  std::filesystem::path backup_file;
  weasel::FileHashSnapshot final_snapshot;
  std::string final_sha256;
  bool final_snapshot_matches_published = true;
  bool rolled_back = false;
  bool recovery_required = false;
  bool reload_pending = false;
  bool reload_failed = false;

  bool Succeeded() const {
    return code == ConfigTransactionCode::kOk ||
           code == ConfigTransactionCode::kUnchanged ||
           code == ConfigTransactionCode::kSavedPendingReload ||
           code == ConfigTransactionCode::kReloadFailed;
  }
};

// Exact RimeApi*-parameterized equivalent of RimeWithWeasel's
// LoadWeaselUIStyle + _UpdateUIStyleColor, with optional detached Rime-path
// overrides (mapping e.g. "style/font_point" -> "18", or "__null__" to
// simulate a deleted key). Used by both AppearanceSettings readback and
// AppearancePreview detached draft resolution to guarantee exact parity.
bool LoadWeaselUIStyleWithApi(
    RimeApi* rime,
    RimeConfig* config,
    weasel::UIStyle& style,
    bool initialize = true,
    const std::string& color_scheme = std::string(),
    const std::map<std::string, std::string>* rime_path_overrides = nullptr);

// Loads only the color scheme palette from `config` into `style`.
bool LoadWeaselUIStyleColorWithApi(
    RimeApi* rime,
    RimeConfig* config,
    weasel::UIStyle& style,
    const std::string& color_scheme = std::string(),
    const std::map<std::string, std::string>* rime_path_overrides = nullptr);

// Converts an appearance item ID (e.g. "layout_type", "border") to its
// canonical Rime configuration path under `style/`. Returns empty if unknown.
std::string AppearanceItemToRimePath(std::string_view item_id);

// Validates a single appearance item edit and returns its normalized value.
AppearanceValidationResult ValidateAppearanceItemEdit(
    std::string_view item_id,
    std::string_view raw_value,
    const AppearanceStyleValues& current_values,
    const std::vector<ColorSchemeSummary>* known_schemes = nullptr);

// Validates cross-field invariants (e.g. min_width <= max_width when max > 0).
AppearanceValidationResult ValidateAppearanceDraft(
    const AppearanceStyleValues& base_values,
    const AppearanceOverrideMap& overrides,
    const std::vector<ColorSchemeSummary>* known_schemes = nullptr);

// Computes effective AppearanceStyleValues by applying overrides onto base.
AppearanceStyleValues ApplyAppearanceOverridesToValues(
    const AppearanceStyleValues& base_values,
    const AppearanceOverrideMap& overrides);

// Builds detached Rime-path overrides matching the exact patches that
// PlanAppearancePatches will persist (including layout compatibility overrides).
std::map<std::string, std::string> BuildDetachedRimeStyleOverrides(
    const AppearanceOverrideMap& item_overrides,
    const AppearanceStyleValues& base_values);

// Worker-owned read of current effective appearance settings from deployed
// `weasel` config and `weasel.custom.yaml`, plus schema-level style override
// detection for the currently selected schema.
StyleSettingsSnapshot ReadAppearanceSettings(
    RimeApi* rime,
    const std::filesystem::path& user_dir,
    const std::filesystem::path& shared_dir,
    const std::string& schema_id_override = {});

// Plans source-preserving PatchOps for `weasel.custom.yaml` from validated
// appearance draft overrides.
bool PlanAppearancePatches(const StyleSettingsSnapshot& snapshot,
                           const AppearanceOverrideMap& overrides,
                           PatchPlan* out_plan,
                           std::string* out_error_code = nullptr,
                           std::string* out_diagnostic = nullptr);

// Executes checked source-preserving `weasel.custom.yaml` patch + deployment +
// deployed-style readback verification + rollback/recovery.
AppearanceApplyResult ExecuteAppearanceApplyTransaction(
    const AppearanceApplyRequest& request,
    RimeApi* rime,
    const SettingsDeploymentHooks& hooks = {});

}  // namespace hare
