// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "ImportFileTransaction.h"
#include "UserDataImport.h"

#include <rime_api.h>
#include <rime_levers_api.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace hare {

enum class MaintenanceAcquireStatus {
  kRunningOk = 0,
  kServerAbsent,
  kBusy,
  kServerUnreachable,
};

struct MaintenanceIpcHooks {
  // Custom deployer mutex name for test isolation (defaults to
  // L"HareDeployerMutex").
  std::wstring mutex_name;
  // Optional named pipe path override for testing real overlapped Win32 pipe
  // IPC against a mock/unresponsive server.
  std::wstring pipe_name_override;
  // Total overlapped connect/write/read deadline in milliseconds for
  // StartMaintenance (Finalize() + LevelDB userdb flush).
  DWORD io_timeout_ms = 5000u;
  // Total overlapped connect/write/read deadline in milliseconds for
  // EndMaintenance (HareServer runs synchronous Initialize() +
  // join_maintenance_thread() before replying).
  DWORD end_maintenance_timeout_ms = 60000u;
  // Optional overrides for checked IPC start/end maintenance (used in unit
  // tests; when empty, performs real checked Win32 named-pipe IPC against
  // HareServer using weasel::GetPipeName()).
  std::function<MaintenanceAcquireStatus()> start_maintenance;
  std::function<bool()> end_maintenance;
  // Optional observer invoked in exact call order (e.g. to verify mutex
  // release happens before EndMaintenance).
  std::function<void(const char* event_name)> order_observer;
};

// Scoped maintenance transaction guard for local import.
//
// Acquires HareDeployerMutex once (non-blocking), performs a checked IPC
// maintenance exchange when HareServer is running, distinguishes an absent
// server (offline reload_pending) from an unreachable running server (error),
// and ALWAYS releases the deployer mutex BEFORE sending EndMaintenance().
class ImportMaintenanceGuard {
 public:
  explicit ImportMaintenanceGuard(MaintenanceIpcHooks hooks = {});
  ~ImportMaintenanceGuard();

  ImportMaintenanceGuard(const ImportMaintenanceGuard&) = delete;
  ImportMaintenanceGuard& operator=(const ImportMaintenanceGuard&) = delete;

  MaintenanceAcquireStatus Acquire();
  // Releases mutex first, then sends EndMaintenance() if maintenance started.
  bool Release();

  bool IsAcquired() const { return acquired_; }
  bool IsReloadPending() const { return reload_pending_; }
  bool MaintenanceStarted() const { return maintenance_started_; }

 private:
  MaintenanceIpcHooks hooks_;
  HANDLE mutex_ = nullptr;
  bool acquired_ = false;
  bool maintenance_started_ = false;
  bool reload_pending_ = false;
};

enum class ImportResultStatus {
  kOk = 0,
  kCancelled,
  kBusy,
  kServerUnreachable,
  kUnresolvedJournal,
  kSyncDirConflict,
  kInsufficientSpace,
  kPreconditionFailed,
  kRolledBack,
  kPartialDictionaryImport,
  kRecoveryRequired,
};

struct DictionaryRestoreEntry {
  std::string effective_db_name;
  std::wstring source_relative_path;
  bool restored = false;
  bool attempted = false;
  std::string error_detail;
};

struct DictionaryRestoreResult {
  bool all_ok = true;
  bool journal_failed = false;
  size_t restored_count = 0;
  size_t failed_count = 0;
  size_t unattempted_count = 0;
  std::vector<DictionaryRestoreEntry> entries;
};

struct ImportResult {
  ImportResultStatus status = ImportResultStatus::kOk;
  std::string failure_phase;
  std::string error_detail;
  std::string installation_id;
  size_t files_published = 0;
  size_t files_backed_up = 0;
  size_t dictionaries_restored = 0;
  size_t dictionaries_failed = 0;
  size_t dictionaries_unattempted = 0;
  std::filesystem::path backup_dir;
  std::filesystem::path journal_path;
  std::vector<std::filesystem::path> affected_paths;
  std::vector<DictionaryRestoreEntry> dictionary_entries;
  bool reload_pending = false;
  bool recovery_required = false;
  bool cleanup_pending = false;
};

struct ImportDeploymentFaults {
  ImportTransactionFaults tx_faults;
  bool fail_workspace_update = false;
  bool fail_weasel_deploy = false;
  bool fail_rollback_redeploy = false;
  // Inject failure on the Nth dictionary snapshot restore (0-based).
  std::optional<size_t> fail_restore_at_index;
  // Optional hook invoked right before pre-restore verification of the Nth
  // staged snapshot (allows testing staged snapshot tampering detection).
  std::function<void(size_t index, const std::filesystem::path& staged_path)>
      before_restore_hook;
};

struct ImportDeploymentHooks {
  MaintenanceIpcHooks maintenance;
  ImportDeploymentFaults faults;
  // Optional shared data dir to check for conflicting shared userdb paths.
  std::filesystem::path shared_dir;
};

// Restores validated staged *.userdb.txt snapshots through RimeLeversApi::
// restore_user_dict() and verifies each dictionary appears via the levers
// iterator. Stops at the first failure without claiming atomic rollback.
DictionaryRestoreResult RestoreSnapshots(
    const std::filesystem::path& target_root,
    const std::vector<StagedSnapshotArtifact>& staged_snapshots,
    RimeApi* rime,
    RimeLeversApi* levers,
    ImportFileTransaction* tx = nullptr,
    const TransactionProgressCallback& progress = {},
    const ImportDeploymentFaults& faults = {},
    const std::filesystem::path& shared_dir = {});

// Executes a scanned ImportPlan using an initialized RimeApi + RimeLeversApi
// exclusively on the calling (worker) thread. Strictly isolated from cloud
// sync (never touches SyncUserData, sync_user_data, PullBeforeSync,
// PushAfterSync, or cloud credentials).
ImportResult ExecuteImportWithRime(
    const ImportPlan& plan,
    RimeApi* rime,
    RimeLeversApi* levers,
    const std::filesystem::path& configured_sync_dir = {},
    const std::atomic<bool>* cancel = nullptr,
    const TransactionProgressCallback& progress = {},
    const ImportDeploymentHooks& hooks = {});

}  // namespace hare
