// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "ImportDeployment.h"
#include "SkinPanel.h"
#include "UserDataImport.h"

#include <HareUserDirectory.h>

#include <atomic>
#include <cstddef>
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

// 1.5 MiB internal safety guard (strictly below WebView2 NavigateToString's
// 2 MiB limit).
constexpr size_t kMaxAssembledSettingsPageBytes = 1536u * 1024u;
constexpr size_t kImportDetailsPageSize = 10u;

// Extends AssembleSettingsPageHtml with exactly-once marker validation for
// import-panel.{css,html,js} and enforces the assembled page byte limit.
bool AssembleFullSettingsPageHtml(
    const std::string& shell_html,
    const std::string& skin_css,
    const std::string& skin_html,
    const std::string& skin_js,
    const std::string& import_css,
    const std::string& import_html,
    const std::string& import_js,
    std::string* out_html,
    size_t max_bytes = kMaxAssembledSettingsPageBytes);

// Strict allowlist validation for page->host `import.*` messages.
bool ValidateImportVerbFields(const std::wstring& verb,
                              const SkinFields& fields,
                              std::string* out_error = nullptr);

struct ImportPanelHostCallbacks {
  // Returns the session-bound target user directory (H6).
  std::function<UserDirectoryResolution()> resolve_target_dir;
  // Optional live registry resolver checked before scan/commit to detect
  // external mid-session changes to HKCU\Software\Rime\Hare\RimeUserDir (H6).
  std::function<UserDirectoryResolution()> resolve_live_target_dir;
  std::function<UserDirectoryResolution()> resolve_weasel_source_dir;
  std::filesystem::path shared_dir;
  std::function<std::filesystem::path()> get_sync_dir;

  std::function<void(const std::wstring&)> post_message;
  std::function<bool(std::function<void()>)> post_ui_task;

  // Serialized worker submission backed by SettingsWorker.
  std::function<SkinWorkerSubmitStatus(std::function<void()> work,
                                       std::function<void(bool)> on_done)>
      submit_worker_job;
  std::function<bool()> is_host_busy;
  std::function<void(bool busy, const wchar_t* operation)> set_host_busy;

  // Executes an ImportPlan on the initialized SettingsRime worker.
  std::function<ImportResult(const ImportPlan& plan,
                             const std::atomic<bool>* cancel,
                             const TransactionProgressCallback& progress)>
      execute_import;

  // Native folder picker run on UI thread (posted via post_ui_task after
  // WebView2 WebMessageReceived returns).
  std::function<bool(std::filesystem::path* out_folder)> pick_import_folder;

  // Checks whether the Skin tab has an active unsaved draft that would be
  // invalidated by importing skins or config.
  std::function<bool()> has_dirty_skin_draft;

  // Checks whether any Stage 8/9 configuration workspace (Symbols, Plugins,
  // Schemas, Appearance, General, Advanced) holds an unsaved draft targeting
  // files touched by `plan` (H6). Returns non-empty workspace list if blocked.
  std::function<std::string(const ImportPlan& plan)>
      check_dirty_config_drafts;

  // Invoked on UI thread immediately before an import commit begins mutating
  // files (e.g. to invalidate queued Skin thumbnail/preview ticks, M8).
  std::function<void()> before_import_commit;

  // Invoked on UI thread after a commit finishes (ok or partial dict) to
  // refresh affected metadata without touching unsaved Cloud Sync fields.
  std::function<void()> on_import_committed;

  // Optional test override for available disk bytes during scan.
  std::optional<uint64_t> available_bytes_override_for_test;
  // Optional test switch: executes worker lambdas synchronously inline.
  bool synchronous_workers_for_test = false;
};

// Native UI-thread controller for the Stage 7 Data Import tab.
// Owns all native paths, unpredictable session-bound source/plan tokens,
// paginated detail views, cooperative cancellation, and worker marshalling.
class ImportPanelController {
 public:
  explicit ImportPanelController(ImportPanelHostCallbacks callbacks);
  ~ImportPanelController();

  ImportPanelController(const ImportPanelController&) = delete;
  ImportPanelController& operator=(const ImportPanelController&) = delete;

  // Returns true if the message verb starts with "import." and was handled.
  bool HandleMessage(const std::wstring& raw_message);

  // Signals cooperative cancellation to any active cancellable operation
  // immediately upon WM_CLOSE without tearing down controller state yet (H4).
  void CancelActiveForShutdown();

  // Invalidates active plans, signals cooperative cancellation, and marks the
  // controller closed so late worker completions are safely dropped.
  void Shutdown();

  // Accessors for testing and diagnostics.
  bool HasActivePlan() const { return active_plan_.has_value(); }
  std::string ActivePlanId() const {
    return active_plan_ ? active_plan_->plan_id : std::string();
  }
  bool IsOperationActive() const { return !active_operation_id_.empty(); }

 private:
  struct DetailRow {
    std::wstring category;
    std::wstring relative_path;
    uint64_t size_bytes = 0;
    std::wstring action;
    std::wstring reason;
  };

  void HandleInfo(uint64_t request_id);
  void HandlePick(uint64_t request_id);
  void HandleScan(uint64_t request_id, const SkinFields& fields);
  void HandleDetails(uint64_t request_id, const SkinFields& fields);
  void HandleCommit(uint64_t request_id, const SkinFields& fields);
  void HandleCancel(uint64_t request_id, const SkinFields& fields);

  void InvalidateActivePlan();
  void RebuildDetailRows(const ImportPlan& plan);
  void SendProtocolError(uint64_t request_id);
  void SendImportErrorResult(uint64_t request_id,
                             const std::string& operation_id,
                             const wchar_t* code);
  void PostProgressToUi(const std::string& operation_id,
                        const TransactionProgress& progress);

  SkinWorkerSubmitStatus SubmitJob(std::function<void()> work,
                                   std::function<void(bool)> on_done);

  ImportPanelHostCallbacks callbacks_;
  std::shared_ptr<std::atomic<bool>> alive_;

  // Opaque session-bound tokens -> verified host folder paths.
  std::map<std::string, std::filesystem::path> picked_sources_;
  std::optional<ImportPlan> active_plan_;
  std::string active_plan_source_token_;
  std::wstring active_plan_categories_csv_;
  std::vector<DetailRow> active_detail_rows_;

  std::string active_operation_id_;
  std::shared_ptr<std::atomic<bool>> active_cancel_;
  bool active_cancellable_ = false;
};

}  // namespace hare
