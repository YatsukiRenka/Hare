// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "ImportDeployment.h"
#include "SettingsRime.h"
#include "SettingsWorker.h"

#include <rime_api.h>
#include <rime_levers_api.h>

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace hare {

struct DictionaryExecutionHooks {
  MaintenanceIpcHooks maintenance;
  std::function<bool()> check_user_dir_unchanged;
  std::function<std::filesystem::path(RimeApi* rime)> resolve_sync_dir;
};

// Worker-only execution entry point for native in-window User Dictionary
// Management. Validates preconditions before acquiring ImportMaintenanceGuard,
// runs UserDictionaryService serially, refreshes catalog on restore/import,
// and always surfaces guard release failures via reload_failed.
DictionaryResult ExecuteDictionaryOperationWithRime(
    const DictionaryRequest& request,
    RimeApi* rime,
    RimeLeversApi* levers,
    const std::filesystem::path& bound_user_dir,
    const DictionaryExecutionHooks& hooks = {});

struct DictionaryPendingConfirmation {
  DictionaryOperationKind operation = DictionaryOperationKind::kRestore;
  std::string dict_name;
  std::filesystem::path file_path;
};

struct DictionarySnapshot {
  std::vector<std::string> dictionaries;
  std::string selected_dict;
  std::filesystem::path sync_dir;
  bool loaded = false;
  bool loading = false;
  bool busy = false;
  bool has_result = false;
  bool last_ok = false;
  DictionaryOperationKind last_operation = DictionaryOperationKind::kRefresh;
  std::string last_status_code;
  std::optional<int> last_record_count;
  std::filesystem::path last_snapshot_path;
  std::string last_diagnostic;
  bool reload_pending = false;
  bool reload_failed = false;
  bool list_refresh_failed = false;
  std::optional<DictionaryPendingConfirmation> pending_confirm;
};

struct DictionaryControllerCallbacks {
  SettingsWorker* worker = nullptr;
  SettingsRime* rime = nullptr;
  std::function<void(const DictionarySnapshot&)> on_state_changed;
  std::function<void(bool busy, const char* operation)> on_busy_changed;
  std::function<bool()> is_external_busy;
};

// Typed UI-thread controller for native User Dictionary Management.
// Never spawns `/dict`, never invokes Cloud Sync, and preserves all unsaved
// configuration drafts across views.
class DictionaryController {
 public:
  explicit DictionaryController(DictionaryControllerCallbacks callbacks);
  ~DictionaryController() = default;

  DictionaryController(const DictionaryController&) = delete;
  DictionaryController& operator=(const DictionaryController&) = delete;

  const DictionarySnapshot& Snapshot() const { return snapshot_; }

  void SelectDictionary(const std::string& dict_name);
  bool Refresh();
  bool BackupSelected();
  bool ExportSelected(const std::filesystem::path& dest_path);

  // Stages an inline confirmation card. Restore stays enabled even when the
  // dictionary catalog is empty so users can merge an existing snapshot.
  bool StageRestoreConfirmation(const std::filesystem::path& snapshot_path);
  bool StageImportConfirmation(const std::filesystem::path& src_path);
  void CancelPendingConfirmation();
  bool ConfirmPendingOperation();

  // Direct handler exposed for unit testing state transitions.
  void HandleOperationResult(const DictionaryResult& result);

  void InvalidateCatalog(bool schedule_deferred_refresh = false);
  bool HasDeferredWork() const { return deferred_refresh_; }
  void FlushDeferredWork();

  void Shutdown();

 private:
  bool IsDictInCatalog(const std::string& dict_name) const;
  bool SubmitOperation(DictionaryRequest request);
  void ReportLocalError(DictionaryOperationKind op,
                        const std::string& status_code,
                        const std::string& diagnostic = {});
  void EmitState();

  DictionaryControllerCallbacks callbacks_;
  DictionarySnapshot snapshot_;
  bool deferred_refresh_ = false;
  std::shared_ptr<bool> alive_;
};

}  // namespace hare
