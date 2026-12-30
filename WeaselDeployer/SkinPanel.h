// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "SkinCatalog.h"
#include "SkinImporter.h"
#include "SkinStore.h"

#include <HareSkinPreview.h>
#include <HareSkinStyle.h>
#include <WeaselIPCData.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace hare {

constexpr wchar_t kSkinWireSeparator = L'\x1f';
constexpr size_t kSkinCatalogMaxPageSize = 24u;
constexpr size_t kSkinFrameInlineMaxBytes = 256u * 1024u;
constexpr size_t kSkinFrameChunkRawBytes = 192u * 1024u;
constexpr size_t kSkinFrameMaxEncodedBytes = 8u * 1024u * 1024u;
constexpr size_t kSkinWireMaxMessageChars = 64u * 1024u;
constexpr size_t kSkinWireMaxFields = 64u;
constexpr size_t kSkinWireMaxFieldChars = 4096u;
constexpr uint32_t kSkinThumbnailMaxWidth = 320u;
constexpr uint32_t kSkinThumbnailMaxHeight = 200u;

using SkinFields = std::map<std::wstring, std::wstring>;

// Strict parser for unit-separated (U+001F) key=value skin bridge messages.
// Enforces ASCII wire characters, valid percent-encoding, valid UTF-8,
// non-empty keys, duplicate-key rejection, and bounded field counts/sizes.
bool ParseSkinMessageStrict(const std::wstring& message,
                            std::wstring* out_verb,
                            SkinFields* out_fields,
                            std::string* out_error = nullptr,
                            size_t max_message_chars = kSkinWireMaxMessageChars,
                            size_t max_field_chars = kSkinWireMaxFieldChars);

// Validates that `verb` is a known page->host skin verb and every key in
// `fields` is on that verb's strict allowlist (rejecting arbitrary filesystem
// path keys and unknown fields).
bool ValidateSkinVerbFields(const std::wstring& verb,
                            const SkinFields& fields,
                            std::string* out_error = nullptr);

// Encodes a host->page message as verb + U+001F + key=percent_encoded_utf8.
std::wstring EncodeSkinMessage(const std::wstring& verb,
                               const SkinFields& fields);

// Unpadded Base64URL (RFC 4648 Section 5) encoding and decoding for preview
// frames and thumbnails.
std::string EncodeBase64Url(const uint8_t* data, size_t size);
bool DecodeBase64Url(const std::string& encoded, std::vector<uint8_t>* out);

// Assembles the embedded settings document by replacing the three fixed
// resource placeholders (/* __SKIN_PANEL_CSS__ */, <!-- __SKIN_PANEL_HTML__ -->,
// /* __SKIN_PANEL_JS__ */). Returns false if any placeholder is missing.
bool AssembleSettingsPageHtml(const std::string& shell_html,
                              const std::string& skin_css,
                              const std::string& skin_html,
                              const std::string& skin_js,
                              std::string* out_html);

// Builds skin.frame (and numbered skin.frame_part records when raw PNG exceeds
// 256 KiB). Enforces the 8 MiB encoded PNG cap.
bool BuildPreviewFrameMessages(uint64_t request_id,
                               const std::string& draft_id,
                               uint64_t revision,
                               uint64_t frame_id,
                               const weasel::PreviewResult& result,
                               bool has_image,
                               std::vector<std::wstring>* out_messages,
                               uint64_t animation_time_ms = 0);

// Maps SkinImporter / SkinDeployer error details to stable UI-SPEC status codes.
const wchar_t* MapSkinImportErrorCode(const std::string& importer_error_code);
const wchar_t* MapSkinDeployStatusCode(weasel::SkinDeployStatus status,
                                       bool is_clear,
                                       const wchar_t** out_level);

// Canonical preview sample context & status shared with the skin editor.
weasel::Context MakeCanonicalSkinPreviewContext();
weasel::Status MakeCanonicalSkinPreviewStatus();

// Downsamples PNG bytes via WIC to fit inside max_w x max_h preserving aspect
// ratio. Returns original bytes unchanged if already within bounds.
bool DownsamplePngToThumbnail(const std::vector<uint8_t>& src_png,
                              uint32_t max_w,
                              uint32_t max_h,
                              std::vector<uint8_t>* out_png);

enum class SkinWorkerSubmitStatus {
  kAccepted,
  kBusy,
  kUnavailable,
};

struct SkinPanelHostCallbacks {
  std::filesystem::path user_dir;
  std::filesystem::path shared_dir;
  std::function<void(const std::wstring&)> post_message;
  std::function<bool(std::function<void()>)> post_ui_task;
  // Optional production worker submission hook (backed by SettingsWorker).
  // Runs `work` on the serialized worker thread and `on_done(work_ok)` on the
  // UI thread. Replaces detached threads in production while preserving
  // synchronous_workers_for_test for unit tests.
  std::function<SkinWorkerSubmitStatus(std::function<void()> work,
                                       std::function<void(bool)> on_done)>
      submit_worker_job;
  std::function<bool()> is_host_busy;
  std::function<void(bool)> set_host_busy;
  std::function<bool(bool dark_theme, weasel::UIStyle* out_style)>
      load_base_style;
  std::function<std::string()> read_active_skin_id;
  std::function<weasel::SkinDeployResult(
      const std::string& target_skin_id,
      const weasel::FileHashSnapshot& expected_custom_yaml)>
      run_deploy_skin;
  // Opens a native IFileOpenDialog on the UI thread. Returns true if a file
  // was selected; false if the user cancelled.
  std::function<bool(bool allow_ssf, std::filesystem::path* out_path)>
      pick_import_file;
  std::function<UINT()> get_window_dpi;
  std::function<RECT()> get_work_area;
  // Optional callback fired when HasUnsavedDraft() transitions or is explicitly
  // cleared to false (e.g., on clean open, save, apply, or discard).
  std::function<void(bool dirty)> on_dirty_changed;
  // Optional test switch: runs worker lambdas inline instead of spawning a
  // detached thread.
  bool synchronous_workers_for_test = false;
};

// Native controller for the embedded WebView2 Skin Panel.
// Must be driven exclusively on the UI thread; heavy file/archive/deploy I/O
// runs on worker threads with their own COM apartments and posts results back
// via callbacks_.post_ui_task.
class SkinPanelController {
 public:
  explicit SkinPanelController(SkinPanelHostCallbacks callbacks);
  ~SkinPanelController();

  SkinPanelController(const SkinPanelController&) = delete;
  SkinPanelController& operator=(const SkinPanelController&) = delete;

  // Returns true if the message verb starts with "skin." and was handled.
  // `trusted_dropped_files` may ONLY be populated by native WebView2
  // ICoreWebView2File objects from postMessageWithAdditionalObjects.
  bool HandleMessage(
      const std::wstring& raw_message,
      const std::vector<std::filesystem::path>& trusted_dropped_files = {},
      bool drop_api_supported = true);

  // Cancels pending thumbnail/preview ticks and marks controller inactive so
  // late worker completions are safely dropped during teardown.
  void Shutdown();

  // Invalidates queued catalog thumbnail and preview render ticks so they do
  // not read files while a commit or deployment is in flight.
  void InvalidateQueuedRenderTicks();

  // Drains any fallback UI completions queued when post_ui_task returned false
  // from a worker thread, ensuring the page receives a failure skin.result and
  // unlocks its buttons cleanly.
  void DrainPendingUiCompletions();
  bool HasPendingUiCompletions() const;

  // Accessors for testing and diagnostics.
  bool HasActiveDraft() const { return active_draft_.has_value(); }
  bool IsActiveDraftSharedReadonly() const {
    return active_draft_shared_readonly_;
  }
  bool HasUnsavedDraft() const {
    return active_draft_.has_value() && !active_draft_shared_readonly_ &&
           active_draft_dirty_;
  }
  weasel::FileHashSnapshot LatestCustomYamlSnapshot() const {
    return latest_custom_yaml_snapshot_;
  }
  uint64_t LatestCustomYamlHash() const {
    return latest_custom_yaml_snapshot_.hash;
  }
  const std::string& ActiveSkinId() const { return active_skin_id_; }
  uint64_t AppliedSkinRevision() const { return applied_skin_revision_; }
  const weasel::SkinSourceCounters& PreviewSourceCounters() const {
    return preview_renderer_.SourceCounters();
  }
  void ResetPreviewCounters() { preview_renderer_.ResetCounters(); }

 private:
  struct PendingPreviewRequest {
    uint64_t request_id = 0;
    std::string draft_id;
    uint64_t revision = 0;
    bool dark_preview = false;
    UINT dpi = 96;
    uint64_t animation_time_ms = 0;
    std::optional<uint32_t> animation_frame_index;
    bool has_explicit_anim_ms = false;
  };

  void HandleList(uint64_t request_id, const SkinFields& fields);
  void HandleOpen(uint64_t request_id, const SkinFields& fields);
  void HandleImport(
      uint64_t request_id,
      const SkinFields& fields,
      const std::vector<std::filesystem::path>& trusted_dropped_files,
      bool drop_api_supported);
  void HandlePreview(uint64_t request_id, const SkinFields& fields);
  void HandleSave(uint64_t request_id, const SkinFields& fields);
  void HandleApply(uint64_t request_id, const SkinFields& fields);
  void HandleClear(uint64_t request_id, const SkinFields& fields);
  void HandleDiscard(uint64_t request_id, const SkinFields& fields);

  // Applies validated wire draft fields into *draft. Returns nullptr on
  // success, or a stable UI-SPEC error code string on validation failure.
  const wchar_t* ApplyWireFieldsToDraft(const SkinFields& fields,
                                        weasel::SkinDraft* draft,
                                        bool require_any_image,
                                        std::wstring* out_error_field = nullptr);

  void RefreshCustomYamlSnapshot();
  void SetActiveDraftDirty(bool dirty);
  void SendResult(uint64_t request_id,
                  const wchar_t* op,
                  bool ok,
                  const wchar_t* code,
                  const wchar_t* level_override = nullptr,
                  const SkinFields& extra = {});
  void SendDraft(uint64_t request_id, const SkinFields& extra = {});
  void SendDraftAssetThumbnails(const weasel::SkinDraft& draft);
  void SchedulePreviewTick();
  void RunPendingPreview();
  void QueueCatalogThumbnails(const std::vector<weasel::SkinCatalogEntry>& page,
                              uint64_t generation);
  void RenderNextCatalogThumbnail(uint64_t generation);

  void RunWorker(const wchar_t* busy_code,
                 uint64_t request_id,
                 const wchar_t* op_name,
                 const wchar_t* fallback_error_code,
                 std::function<std::function<void()>()> worker_fn);

  weasel::SkinStylePtr BuildDraftSkinStyle(const weasel::SkinDraft& draft,
                                           bool dark_variant,
                                           bool* out_has_image) const;

  class PersistentDraftAssetProvider;

  SkinPanelHostCallbacks callbacks_;
  std::shared_ptr<std::atomic<bool>> alive_;
  mutable std::mutex pending_ui_fallbacks_mu_;
  std::vector<std::function<void()>> pending_ui_fallbacks_;
  weasel::PreviewRenderer preview_renderer_;
  std::unique_ptr<PersistentDraftAssetProvider> draft_asset_provider_;

  std::string active_skin_id_;
  uint64_t applied_skin_revision_ = 0;
  weasel::FileHashSnapshot latest_custom_yaml_snapshot_;
  bool has_custom_yaml_snapshot_ = false;

  std::optional<weasel::SkinDraft> active_draft_;
  bool active_draft_shared_readonly_ = false;
  bool active_draft_dirty_ = false;
  uint64_t active_draft_clean_revision_ = 0;
  bool active_draft_from_ssf_ = false;
  std::string active_draft_ssf_scheme_;
  std::string active_draft_source_skin_id_;
  // Tracks which dark fields are explicitly overridden vs inherited from light.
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
  };
  DarkOverrideMask dark_overrides_;

  uint64_t last_preview_request_id_ = 0;
  uint64_t last_preview_revision_ = 0;
  uint64_t next_frame_id_ = 1;
  bool preview_tick_scheduled_ = false;
  std::optional<PendingPreviewRequest> pending_preview_;

  uint64_t catalog_generation_ = 0;
  std::vector<weasel::SkinCatalogEntry> pending_thumb_entries_;
  size_t pending_thumb_index_ = 0;
};

}  // namespace hare
