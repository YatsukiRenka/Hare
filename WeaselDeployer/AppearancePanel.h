// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "AppearancePreview.h"
#include "AppearanceSettings.h"
#include "ConfigurationPanel.h"
#include "FontCatalog.h"
#include "SkinPanel.h"

#include <HareSkinPreview.h>
#include <HareUserDirectory.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace hare {

constexpr size_t kAppearanceSchemesPageSize = 12u;

// Strict allowlist validation for page->host Phase 9.3 bridge verbs:
// appearance.read, appearance.schemes, appearance.fonts, appearance.begin,
// appearance.set, appearance.preview, appearance.apply, appearance.discard.
bool ValidateAppearanceVerbFields(const std::wstring& verb,
                                  const SkinFields& fields,
                                  std::string* out_error = nullptr);

struct AppearancePanelHostCallbacks {
  std::function<UserDirectoryResolution()> resolve_target_dir;
  std::function<UserDirectoryResolution()> resolve_live_target_dir;
  std::filesystem::path shared_dir;

  std::function<void(const std::wstring&)> post_message;

  // Worker job submission:
  // `job_mode`: 0 = kRimeRead (non-exclusive), 1 = kSettingsIo (non-exclusive),
  //             2 = kSettingsDeploy (exclusive).
  std::function<SkinWorkerSubmitStatus(int job_mode,
                                       std::function<void()> work,
                                       std::function<void(bool)> on_done)>
      submit_worker_job;
  std::function<bool()> is_host_busy;
  std::function<void(bool busy, const wchar_t* operation)> set_host_busy;

  // Worker-side operations (run exclusively on SettingsWorker).
  std::function<StyleSettingsSnapshot()> read_appearance_settings;
  std::function<FontPageResult(const std::wstring& query,
                               uint64_t page,
                               bool force_reload)>
      query_fonts;
  std::function<StylePreviewSnapshot(const AppearancePreviewRequest& req)>
      resolve_preview;
  std::function<AppearanceApplyResult(const AppearanceApplyRequest& req)>
      apply_appearance;

  // UI-thread window metrics & notifications.
  std::function<UINT()> get_window_dpi;
  std::function<RECT()> get_work_area;
  std::function<void()> on_appearance_committed;

  // Optional test hooks.
  bool synchronous_workers_for_test = false;
  bool fail_rng_for_test = false;
  weasel::ISkinAssetProvider* preview_asset_provider_for_test = nullptr;
};

// Native UI-thread controller for Phase 9.3 Unified Appearance (`样式与字体`).
// Owns a UI-STA PreviewRenderer instance (destroyed on Shutdown() before
// ResetPreviewGraphicsResources()) and coordinates `weasel.custom.yaml` drafts
// through ConfigurationCoordinator alongside nested Stage 6 `图片皮肤`.
class AppearancePanelController {
 public:
  AppearancePanelController(AppearancePanelHostCallbacks callbacks,
                            ConfigurationCoordinator* coordinator = nullptr);
  ~AppearancePanelController();

  AppearancePanelController(const AppearancePanelController&) = delete;
  AppearancePanelController& operator=(const AppearancePanelController&) =
      delete;

  // Returns true if the message belongs to `appearance.*` verbs and was
  // handled.
  bool HandleMessage(const std::wstring& raw_message);

  // Handles `config.discard` if `draft_token` is owned by this controller.
  bool TryDiscardDraft(uint64_t request_id, const std::string& draft_token);

  // Destroys the UI-STA PreviewRenderer and cancels queued preview work.
  void Shutdown();

  // Invalidates cached snapshot (e.g. after Skin apply/clear or import).
  // When `preserve_dirty_drafts` is true (e.g. workspace redeploy), active
  // unsaved drafts and their revisions are preserved (H6).
  void InvalidateCache(bool preserve_dirty_drafts = false);

  // Cancels any queued preview work (e.g. when a commit starts).
  void InvalidateQueuedPreviews();

  // Marks DirectWrite font catalog dirty (e.g. on WM_FONTCHANGE).
  void InvalidateFontCatalog();

  bool HasDirtyDraft() const;
  std::string LatestRevision() const { return last_revision_; }
  std::string ActiveDraftToken() const { return active_draft_token_; }
  uint64_t RenderedFrameCountForTest() const { return rendered_frame_count_; }

 private:
  struct DraftState {
    std::string draft_token;
    std::string revision_token;
    AppearanceOverrideMap overrides;
  };

  void HandleRead(uint64_t request_id, const SkinFields& fields);
  void HandleSchemes(uint64_t request_id, const SkinFields& fields);
  void HandleFonts(uint64_t request_id, const SkinFields& fields);
  void HandleBegin(uint64_t request_id, const SkinFields& fields);
  void HandleSet(uint64_t request_id, const SkinFields& fields);
  void HandlePreview(uint64_t request_id, const SkinFields& fields);
  void HandleApply(uint64_t request_id, const SkinFields& fields);
  void HandleDiscard(uint64_t request_id, const SkinFields& fields);

  void DispatchPreviewRequest(AppearancePreviewRequest req);
  void PostAppearanceState(uint64_t request_id);
  void PostSchemesPage(uint64_t request_id,
                       uint64_t page,
                       const std::wstring& query_lower);
  void PostConfigResult(uint64_t request_id,
                        const wchar_t* operation,
                        bool ok,
                        const wchar_t* code,
                        const std::string& phase = {},
                        const std::string& revision = {},
                        const std::wstring& backup_display = {},
                        bool rolled_back = false,
                        bool recovery_required = false,
                        bool reload_pending = false,
                        bool reload_failed = false,
                        const std::string& diagnostic = {},
                        bool post_publish_conflict = false);
  void PostProtocolError(uint64_t request_id, const std::wstring& verb);
  void ClearLocalDraft();

  SkinWorkerSubmitStatus SubmitJob(int job_mode,
                                   std::function<void()> work,
                                   std::function<void(bool)> on_done);

  AppearancePanelHostCallbacks callbacks_;
  std::unique_ptr<ConfigurationCoordinator> owned_coordinator_;
  ConfigurationCoordinator* coordinator_ = nullptr;
  std::shared_ptr<std::atomic<bool>> alive_;
  std::unique_ptr<weasel::PreviewRenderer> preview_renderer_;

  bool snapshot_loaded_ = false;
  StyleSettingsSnapshot snapshot_;
  std::string last_revision_;

  std::string active_draft_token_;
  DraftState active_draft_;

  bool fonts_force_reload_next_ = false;

  // Revision coalescing state for live Direct2D previews.
  uint64_t latest_preview_sequence_ = 0;
  uint64_t next_frame_id_ = 1;
  uint64_t rendered_frame_count_ = 0;
  bool preview_worker_in_flight_ = false;
  std::optional<AppearancePreviewRequest> pending_preview_req_;
};

}  // namespace hare
