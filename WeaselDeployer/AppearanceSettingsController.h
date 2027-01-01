// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "AppearancePreview.h"
#include "AppearanceSettings.h"
#include "ConfigurationPanel.h"
#include "FontCatalog.h"
#include "SettingsRime.h"
#include "SettingsWorker.h"

#include <HareSkinPreview.h>
#include <HareUserDirectory.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace hare {

enum class AppearanceFontPickerTarget {
  kNone = 0,
  kPrimary,
  kLabel,
  kComment,
};

struct AppearanceViewState {
  bool loaded = false;
  bool loading = false;
  bool busy = false;
  bool dirty = false;
  uint64_t draft_revision = 1;

  bool recovery_locked = false;
  std::wstring recovery_backup_path;
  bool drift_locked = false;
  bool conflict_locked = false;
  std::string conflict_owner;
  bool conflict_reload_required = false;
  bool post_publish_conflict = false;
  bool reload_pending = false;
  bool reload_failed = false;
  bool unsupported_yaml = false;

  bool last_ok = true;
  std::string status_level;  // "", "busy", "ok", "warn", "error", "recovery"
  std::string status_code;
  std::string diagnostic;

  StyleSettingsSnapshot snapshot;
  AppearanceStyleValues effective_values;
  std::map<std::string, std::string> field_errors;

  std::string scheme_filter;
  std::vector<ColorSchemeSummary> filtered_schemes;
  bool light_scheme_missing = false;
  bool dark_scheme_missing = false;

  // DirectWrite font picker state
  AppearanceFontPickerTarget font_picker_target =
      AppearanceFontPickerTarget::kNone;
  std::wstring font_query;
  bool font_loading = false;
  size_t font_page = 1;
  size_t font_total_pages = 1;
  size_t font_total_items = 0;
  std::vector<FontFamilyEntry> fonts;
  std::string font_error;

  // Live Direct2D preview metadata & pixels (owned by controller on UI thread)
  AppearancePreviewTheme preview_theme = AppearancePreviewTheme::kLight;
  AppearancePreviewMode preview_mode = AppearancePreviewMode::kActiveSkin;
  AppearancePreviewScope preview_scope = AppearancePreviewScope::kBase;
  UINT preview_dpi = 96;
  bool preview_loading = false;
  bool preview_has_image = false;
  uint64_t preview_generation = 0;
  std::string resolved_scheme_id;
  bool dark_fallback_to_light = false;
  bool has_active_skin = false;
  std::string active_skin_id;
  bool skin_fallback_warning = false;
  bool schema_override_applied = false;
  std::string schema_override_schema_name;
  std::string preview_diagnostic;
  weasel::PreviewResult latest_preview_result;
};

struct AppearanceControllerCallbacks {
  SettingsWorker* worker = nullptr;
  SettingsRime* rime = nullptr;
  ConfigurationCoordinator* coordinator = nullptr;
  UserDirectoryResolution bound_user_dir;
  std::function<UserDirectoryResolution()> resolve_live_user_dir;
  std::filesystem::path shared_dir;

  std::function<void(const AppearanceViewState&)> on_state_changed;
  std::function<void(bool busy, const char* operation)> on_busy_changed;
  std::function<void(bool dirty)> on_dirty_changed;
  std::function<bool()> is_external_busy;
  std::function<UINT()> get_window_dpi;
  std::function<RECT()> get_work_area;
  std::function<void()> on_appearance_committed;

  weasel::ISkinAssetProvider* preview_asset_provider_for_test = nullptr;
  bool disable_preview_renderer_for_test = false;
};

// Pure C++17 UI-thread controller for Appearance (Style & Fonts).
// Owns its UI-STA PreviewRenderer (destroyed on Shutdown() before
// ResetPreviewGraphicsResources()) and coordinates `weasel.custom.yaml` drafts
// through ConfigurationCoordinator alongside Image Skins.
class AppearanceSettingsController {
 public:
  explicit AppearanceSettingsController(AppearanceControllerCallbacks callbacks);
  ~AppearanceSettingsController();

  AppearanceSettingsController(const AppearanceSettingsController&) = delete;
  AppearanceSettingsController& operator=(const AppearanceSettingsController&) =
      delete;

  const AppearanceViewState& State() const { return state_; }
  bool HasDirtyDraft() const { return state_.dirty; }

  bool EnsureLoaded();
  bool Refresh(bool reconcile_recovery = false);
  void RefreshLockFlags();
  void OnWeaselTargetInvalidated(bool preserve_dirty_drafts = true);

  // Scheme filtering & DirectWrite font catalog
  void SetSchemeFilter(const std::string& filter);
  void OpenFontPicker(AppearanceFontPickerTarget target);
  void CloseFontPicker();
  bool QueryFonts(const std::wstring& query,
                  uint64_t page = 1,
                  bool force_reload = false);
  bool PickFontFamily(AppearanceFontPickerTarget target,
                      const std::string& family_name);
  void InvalidateFontCatalog();

  // Draft editing & validation
  bool SetField(const std::string& item_id, const std::string& raw_value);
  bool ClearFieldError(const std::string& item_id);

  // Live Direct2D preview controls
  void SetPreviewTheme(AppearancePreviewTheme theme);
  void SetPreviewMode(AppearancePreviewMode mode);
  void SetPreviewScope(AppearancePreviewScope scope);
  void SetDpi(UINT dpi);
  void RequestPreviewRefresh();

  void DiscardDraft();
  bool Apply();
  void Shutdown();

  uint64_t RenderedFrameCountForTest() const { return rendered_frame_count_; }
  uint64_t LatestPreviewSequenceForTest() const {
    return latest_preview_sequence_;
  }
  bool FontForceReloadPendingForTest() const {
    return fonts_force_reload_next_;
  }

 private:
  bool CanEditTarget();
  bool EnsureCoordinatorDraft();
  void ReleaseCoordinatorDraft();
  void SyncLockFlags();
  void RebuildFilteredSchemes();
  void RecomputeEffectiveValues();
  void SyncDirtyFlag(bool emit_callback = true);
  bool CheckUserDirDrift();
  void SchedulePreviewDispatch();
  void DispatchPreviewRequest(AppearancePreviewRequest req);
  void CancelQueuedPreviews();
  void SetStatus(const std::string& level,
                 const std::string& code,
                 const std::string& diagnostic = {},
                 bool ok = true);
  void EmitState();
  void EmitBusy(bool busy, const char* op);
  bool EnsurePreviewRenderer();

  AppearanceControllerCallbacks callbacks_;
  std::shared_ptr<std::atomic<bool>> alive_;
  std::unique_ptr<weasel::PreviewRenderer> preview_renderer_;

  AppearanceViewState state_;
  std::string last_revision_;
  std::string active_draft_token_;
  AppearanceOverrideMap overrides_;
  uint64_t draft_revision_ = 1;

  bool fonts_force_reload_next_ = false;
  uint64_t font_query_seq_ = 0;

  uint64_t latest_preview_sequence_ = 0;
  uint64_t rendered_frame_count_ = 0;
  bool preview_worker_in_flight_ = false;
  std::optional<AppearancePreviewRequest> pending_preview_req_;
};

}  // namespace hare
