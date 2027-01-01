// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "ConfigurationPanel.h"
#include "SettingsRime.h"
#include "SettingsWorker.h"
#include "SkinCatalog.h"
#include "SkinImporter.h"
#include "SkinStore.h"

#include <HareSkinPreview.h>
#include <HareSkinStyle.h>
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

// Pure C++17 deterministic APNG playback clock controller.
// Uses monotonic millisecond timestamps, clamps per-frame delays to
// [kSkinApngMinDelayMs, kSkinApngMaxDelayMs], skips elapsed frames without
// timer debt, and auto-pauses on manual seek or step.
class ApngPlaybackController {
 public:
  void Configure(const std::vector<uint32_t>& frame_delays_ms);
  void Reset();

  void Play(uint64_t now_ms);
  void Pause();
  void SeekFrame(uint32_t index);
  void StepFrame(int delta);

  // Advances playback using monotonic `now_ms`. Returns true iff the current
  // frame index changed. Writes the delay until the next frame transition to
  // `out_next_delay_ms` when playing and animated.
  bool Advance(uint64_t now_ms, uint32_t* out_next_delay_ms = nullptr);

  bool IsAnimated() const { return frame_delays_ms_.size() > 1u; }
  bool IsPlaying() const { return playing_ && IsAnimated(); }
  uint32_t FrameCount() const {
    return frame_delays_ms_.empty() ? 1u
                                    : static_cast<uint32_t>(frame_delays_ms_.size());
  }
  uint32_t CurrentFrameIndex() const { return current_index_; }
  uint32_t CurrentFrameDelayMs() const;
  uint64_t CurrentAnimationTimeMs() const;
  const std::vector<uint32_t>& FrameDelaysMs() const { return frame_delays_ms_; }

 private:
  std::vector<uint32_t> frame_delays_ms_;
  std::vector<uint64_t> cumulative_starts_ms_;
  uint64_t total_duration_ms_ = 0;
  uint32_t current_index_ = 0;
  bool playing_ = false;
  uint64_t anchor_now_ms_ = 0;
  uint64_t anchor_anim_ms_ = 0;
};

// Tracks which dark-variant groups are explicitly overridden vs inherited from
// the light variant (extracted from SkinPanel.h).
struct DarkOverrideMask {
  bool bg_asset = false;
  bool bg_mode = false;
  bool bg_repeat = false;
  bool bg_slice = false;
  bool bg_pad = false;
  bool preedit_bg = false;
  bool sp_asset = false;
  bool sp_anchor = false;
  bool sp_pivot = false;
  bool sp_offset = false;
  bool sp_scale = false;
  bool sp_z = false;
  bool sprites = false;
  bool layout = false;
  bool rows = false;
  bool colors = false;

  bool Any() const;
};

DarkOverrideMask RecomputeDarkOverrideMask(const weasel::SkinDraft& draft);
void SyncInheritedDarkFields(weasel::SkinDraft* draft,
                             const DarkOverrideMask& mask);

struct RecycleSkinDirDiagnostics {
  bool seen_post_delete = false;
  bool recycle_item_created = false;
  HRESULT delete_hr = S_OK;
  DWORD sink_flags = 0;
  bool aborted = false;
  bool refused_permanent_delete = false;
};

// Validates `<user_dir>/skins/<skin_id>` strictly (valid skin_id, non-reparse
// directory, canonical parent equals `<user_dir>/skins`) and moves it into the
// Windows Recycle Bin via COM IFileOperation (FOFX_RECYCLEONDELETE + progress
// sink asserting psiNewlyCreated != nullptr). Never permanently deletes files.
bool MoveUserSkinDirToRecycleBinEx(
    const std::filesystem::path& user_dir,
    const std::string& skin_id,
    std::string* out_error = nullptr,
    RecycleSkinDirDiagnostics* out_diag = nullptr);

bool MoveUserSkinDirToRecycleBin(const std::filesystem::path& user_dir,
                                 const std::string& skin_id,
                                 std::string* out_error = nullptr);

enum class SkinPendingDraftActionKind {
  kNone = 0,
  kBackToCatalog,
  kCreateNew,
  kOpenSkin,
  kImportFile,
  kDeleteSkin,
};

struct SkinPendingDraftAction {
  SkinPendingDraftActionKind kind = SkinPendingDraftActionKind::kNone;
  std::string skin_id;
  std::filesystem::path file_path;
};

struct SkinCatalogItemView {
  weasel::SkinCatalogEntry entry;
  bool has_apng = false;
  bool has_thumb = false;
  weasel::PreviewResult thumb_result;
};

struct SkinsViewState {
  bool loaded = false;
  bool loading = false;
  bool busy = false;
  bool dirty = false;
  bool in_editor = false;
  bool shared_readonly = false;
  bool editing_dark = false;
  bool draft_from_ssf = false;

  bool recovery_locked = false;
  std::wstring recovery_backup_path;
  bool drift_locked = false;
  bool conflict_locked = false;
  std::string conflict_owner;
  bool conflict_reload_required = false;
  bool reload_pending = false;
  bool reload_failed = false;

  bool last_ok = true;
  std::string status_level;  // "", "busy", "ok", "warn", "error", "recovery"
  std::string status_code;
  std::string diagnostic;

  // Catalog state
  std::string active_skin_id;
  uint64_t applied_skin_revision = 0;
  std::vector<SkinCatalogItemView> catalog;
  uint64_t catalog_generation = 0;
  bool clear_confirm_open = false;
  std::string pending_delete_skin_id;
  std::wstring pending_delete_skin_name;
  bool pending_delete_is_active = false;

  // Dropzone visual state (updated by Win32 OLE IDropTarget)
  bool drop_active = false;
  std::wstring drop_preview_filename;

  // Editor draft state
  std::optional<weasel::SkinDraft> draft;
  SkinPendingDraftAction pending_draft_action;
  DarkOverrideMask dark_overrides;
  int selected_sprite_index = 0;
  bool slice_invalid = false;
  std::string slice_error_code;
  std::string editor_error_code;
  std::string editor_error_detail;
  std::vector<std::string> import_warnings;
  bool needs_apply = false;

  // Editor preview & APNG state
  bool preview_dark = false;
  int preview_zoom_mode = 0;  // 0=Fit, 1=100%, 2=150%, 3=200%
  bool show_guides = true;
  UINT preview_dpi = 96;
  bool preview_has_image = false;
  uint64_t preview_generation = 0;
  std::string preview_diagnostic;
  weasel::PreviewResult latest_preview_result;

  bool apng_animated = false;
  bool apng_playing = false;
  uint32_t apng_frame_index = 0;
  uint32_t apng_frame_count = 1;
  uint32_t apng_frame_delay_ms = 0;
  uint32_t apng_next_delay_ms = 0;
  uint64_t apng_animation_time_ms = 0;
};

struct SkinsControllerCallbacks {
  SettingsWorker* worker = nullptr;
  SettingsRime* rime = nullptr;
  ConfigurationCoordinator* coordinator = nullptr;
  UserDirectoryResolution bound_user_dir;
  std::function<UserDirectoryResolution()> resolve_live_user_dir;
  std::filesystem::path shared_dir;

  std::function<void(const SkinsViewState&)> on_state_changed;
  std::function<void(const SkinsViewState&)> on_preview_frame_updated;
  std::function<void(int subview)> on_request_subview;
  std::function<void(bool busy, const char* operation)> on_busy_changed;
  std::function<void(bool dirty)> on_dirty_changed;
  std::function<bool()> is_external_busy;
  std::function<UINT()> get_window_dpi;
  std::function<RECT()> get_work_area;
  std::function<void()> on_skin_deploy_committed;

  // Injectable Recycle Bin deletion hook (defaults to
  // MoveUserSkinDirToRecycleBin).
  std::function<bool(const std::filesystem::path& user_dir,
                     const std::string& skin_id,
                     std::string* out_error)>
      recycle_skin_dir;
  bool disable_preview_renderer_for_test = false;
};

// Pure C++17 UI-thread controller for Image Skins (Catalog + Editor + Live
// Direct2D Preview + APNG Playback). Owns its UI-STA PreviewRenderer and
// PersistentDraftAssetProvider (destroyed cleanly on Shutdown()).
class SkinsSettingsController {
 public:
  explicit SkinsSettingsController(SkinsControllerCallbacks callbacks);
  ~SkinsSettingsController();

  SkinsSettingsController(const SkinsSettingsController&) = delete;
  SkinsSettingsController& operator=(const SkinsSettingsController&) = delete;

  const SkinsViewState& State() const { return state_; }
  bool HasDirtyDraft() const { return state_.dirty; }

  bool EnsureLoaded();
  bool Refresh(bool reconcile_recovery = false);
  bool HasDeferredWork() const { return pending_post_drain_refresh_; }
  void FlushDeferredWork();
  void RefreshLockFlags();
  void OnWeaselConfigChanged();
  void OnSkinsCatalogInvalidated(bool preserve_dirty_drafts,
                                 bool schedule_deferred_refresh = false);

  // Catalog actions
  bool CreateNewSkin();
  bool OpenSkinForEdit(const std::string& skin_id);
  bool OpenSkinWhenReady(const std::string& skin_id);
  bool CopySharedSkinToUser();
  bool ImportFromFile(const std::filesystem::path& file_path);
  bool ResumeActiveDraft();
  void CancelPendingDraftAction();
  bool ConfirmSaveAndBackToCatalog();
  bool ConfirmDiscardPendingDraftAction();
  void SetEditorRouteActive(bool active);

  bool RequestApplySkin(const std::string& skin_id);
  void RequestClearToPureColor();
  bool ConfirmClearToPureColor();
  void CancelClearToPureColor();

  bool RequestDeleteSkin(const std::string& skin_id);
  bool ConfirmDeleteSkin();
  void CancelDeleteSkin();

  void SetDropHoverState(bool active, const std::filesystem::path& path);

  // Editor actions
  bool SaveOnly();
  bool ApplyActiveDraft();
  bool SaveAndApply();
  bool DiscardDraft();
  bool BackToCatalog();

  void SetName(const std::wstring& name);
  void SetAuthor(const std::wstring& author);
  void SetEditingDark(bool dark);

  // Background mutations (targets active light/dark variant)
  void SetBackgroundAsset(const std::string& asset_id);
  void ClearBackground();
  void SetBackgroundMode(weasel::SkinBgMode mode);
  void SetBackgroundSlice(int left, int top, int right, int bottom);
  void SetBackgroundRepeat(weasel::SkinBgRepeat rx, weasel::SkinBgRepeat ry);
  void SetBackgroundPadding(int left, int top, int right, int bottom);

  // Sprite mutations (0..4 slots)
  void AddSpriteSlot();
  void SelectSpriteSlot(int index);
  void RemoveSpriteSlot(int index);
  void SetSpriteAsset(const std::string& asset_id);
  void ClearSpriteAsset();
  void SetSpriteAnchor(weasel::SkinAnchor anchor);
  void SetSpritePivot(weasel::SkinAnchor pivot);
  void SetSpriteOffset(int x, int y);
  void NudgeSpriteOffset(int dx, int dy);
  void ResetSpriteOffset();
  void SetSpriteScaleThousandths(int scale_thousandths);
  void SetSpriteZOrder(weasel::SkinSpriteZOrder z_order);

  // Skin-specific layout & font overrides (12 fields per UI-SPEC §3.2C)
  void SetLayoutBool(uint32_t bit, std::optional<bool> value);
  void SetLayoutInt(uint32_t bit, std::optional<int> value);
  void SetLayoutString(uint32_t bit, std::optional<std::wstring> value);
  void ResetLayoutOverrides();

  // Dark override group reset
  void ResetDarkGroup(const std::string& group_name);

  // Preview & APNG controls
  void SetPreviewTheme(bool dark);
  void SetPreviewZoom(int mode);
  void SetShowGuides(bool show);
  void SetDpi(UINT dpi);
  void RenderEditorPreviewNow();

  bool ToggleApngPlay(uint64_t now_ms);
  void PauseApng();
  void StepApngFrame(int delta);
  void SeekApngFrame(uint32_t index);
  bool AdvanceApng(uint64_t now_ms, uint32_t* out_next_delay_ms = nullptr);

  // Catalog thumbnail pumping (called incrementally from UI thread/timer).
  bool RenderNextCatalogThumbnail();

  void Shutdown();

  const weasel::SkinSourceCounters& PreviewSourceCountersForTest() const;
  uint64_t PreviewBitmapUploadsForTest() const;
  uint64_t PreviewBitmapCacheHitsForTest() const;
  bool IsApngPlayingForTest() const { return apng_.IsPlaying(); }
  uint32_t ApngFrameIndexForTest() const { return apng_.CurrentFrameIndex(); }

 private:
  class PersistentDraftAssetProvider;

  bool CanMutateEditor();
  bool CanTouchWeaselTarget();
  bool IsBusyNow() const;
  void ClearPendingDelete();
  bool CreateNewSkinImpl();
  bool OpenSkinForEditImpl(const std::string& skin_id);
  bool ImportFromFileImpl(const std::filesystem::path& file_path,
                          bool allow_into_editor);
  void CloseEditorToCatalog();
  bool EnsureCoordinatorDraft();
  void ReleaseCoordinatorDraft();
  void SyncLockFlags();
  void SyncDirtyFlag(bool emit_callback = true);
  void UpdateNeedsApplyFlag();
  void ValidateDraftSlice();
  bool ValidateDraftForSave(std::string* out_code,
                            std::string* out_detail) const;
  weasel::SkinVariantSpec& ActiveVariant();
  const weasel::SkinVariantSpec& ActiveVariant() const;
  void MarkDraftMutated(bool bump_asset_epoch = false);
  void ConfigureApngFromDraft();
  void SyncApngStateFields();
  weasel::SkinStylePtr BuildDraftSkinStyle(const weasel::SkinDraft& draft,
                                           bool dark_variant,
                                           bool* out_has_image) const;
  weasel::UIStyle MakePreviewBaseStyle(bool dark_theme) const;
  bool CheckUserDirDrift();
  bool ExecuteSkinSaveAndMaybeDeploy(bool save_first,
                                     const std::string& explicit_target_id);
  void SetStatus(const std::string& level,
                 const std::string& code,
                 const std::string& diagnostic = {},
                 bool ok = true);
  void EmitState();
  void EmitBusy(bool busy, const char* op);
  bool EnsurePreviewRenderer();

  SkinsControllerCallbacks callbacks_;
  std::shared_ptr<std::atomic<bool>> alive_;
  std::unique_ptr<weasel::PreviewRenderer> preview_renderer_;
  std::unique_ptr<PersistentDraftAssetProvider> draft_asset_provider_;
  ApngPlaybackController apng_;

  SkinsViewState state_;
  weasel::FileHashSnapshot custom_yaml_snapshot_;
  std::string custom_yaml_sha256_;
  bool has_custom_yaml_snapshot_ = false;
  std::string last_weasel_revision_;
  std::string active_draft_token_;
  uint64_t clean_draft_revision_ = 0;
  std::string pending_open_skin_id_;
  bool close_after_save_ = false;
  bool pending_post_drain_refresh_ = false;
  bool preserve_status_on_next_refresh_ = false;

  std::optional<weasel::UIStyle> cached_light_base_style_;
  std::optional<weasel::UIStyle> cached_dark_base_style_;

  size_t next_thumb_index_ = 0;
  std::vector<weasel::SkinCatalogEntry> raw_catalog_entries_;
};

}  // namespace hare
