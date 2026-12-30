// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "UserDataImport.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace hare {

enum class TransactionStatus {
  kOk = 0,
  kCancelled,
  kUnresolvedJournal,
  kSyncDirConflict,
  kRootChanged,
  kSourceChanged,
  kTargetChanged,
  kInsufficientSpace,
  kStageFailed,
  kBackupFailed,
  kRolledBack,
  kRecoveryRequired,
};

struct ImportTransactionFaults {
  // Inject a failure while staging the Nth regular file (0-based).
  std::optional<size_t> fail_stage_at_index;
  // Inject a failure while backing up the Nth replaced file (0-based).
  std::optional<size_t> fail_backup_at_index;
  // Inject a failure while publishing the Nth regular file (0-based).
  std::optional<size_t> fail_publish_at_index;
  // Inject a failure during rollback of the Nth reversed file (0-based).
  std::optional<size_t> fail_rollback_at_index;
  // Optional callback invoked right before publishing the Nth file (allows
  // tests to simulate concurrent external destination modifications).
  std::function<void(size_t index, const std::filesystem::path& dst)>
      before_publish_hook;
  // Optional callback invoked right AFTER the verified target handle is
  // renamed out and BEFORE the non-replacing move into target_path during
  // publish (tests external writer racing into the vacated target slot, H1).
  std::function<void(size_t index, const std::filesystem::path& dst)>
      before_rename_into_target_hook;
  // Optional callback invoked right before rolling back the Nth reversed file
  // (allows tests to simulate concurrent modification after publication).
  std::function<void(size_t reverse_index, const std::filesystem::path& dst)>
      before_rollback_hook;
  // Optional callback invoked right AFTER the verified published target handle
  // is renamed out and BEFORE the non-replacing restore move into target_path
  // during rollback (tests external writer racing during rollback, H1).
  std::function<void(size_t reverse_index, const std::filesystem::path& dst)>
      before_rollback_rename_into_target_hook;
  // Inject failure on the Nth RecordDictionaryProgress() journal write (H7).
  std::optional<size_t> fail_dict_journal_at_call;
  // Inject failure when Finalize() attempts to write this specific final_state
  // (e.g. "RECOVERY_REQUIRED" or "ROLLED_BACK") (H7).
  std::optional<std::string> fail_finalize_state;
  // Optional disk-space override for staging space check.
  std::optional<uint64_t> available_bytes_override;
  // Skip recycling stage directory (useful in headless automated tests).
  bool skip_recycle_stage_for_test = false;
};

struct StagedSnapshotArtifact {
  std::wstring original_relative_path;
  std::filesystem::path staged_path;
  FileIdentity staged_identity;
  std::array<uint8_t, 32> staged_sha256 = {};
  uint64_t staged_size_bytes = 0;
  std::string db_name;
  std::string effective_db_name;
  size_t entry_count = 0;
};

struct TransactionProgress {
  std::string phase;
  size_t completed = 0;
  size_t total = 0;
  bool cancellable = false;
};

using TransactionProgressCallback =
    std::function<void(const TransactionProgress&)>;

struct TransactionOutcome {
  TransactionStatus status = TransactionStatus::kOk;
  std::string error_detail;
  std::filesystem::path transaction_dir;
  std::filesystem::path backup_dir;
  std::filesystem::path journal_path;
  std::vector<std::filesystem::path> affected_paths;
  size_t files_published = 0;
  size_t files_backed_up = 0;
  bool cleanup_pending = false;
};

enum class UnresolvedJournalScanStatus {
  kNone = 0,
  kFound,
  kInspectionError,
};

struct UnresolvedJournalScanResult {
  UnresolvedJournalScanStatus status = UnresolvedJournalScanStatus::kNone;
  std::vector<std::filesystem::path> journals;
  std::string error_detail;

  bool BlocksCommit() const {
    return status != UnresolvedJournalScanStatus::kNone;
  }
};

// Inspects <target_root>\.hare-import\*\journal.txt with strict tri-state
// reporting so both unresolved journals and inspection errors block commits.
UnresolvedJournalScanResult InspectUnresolvedImportJournals(
    const std::filesystem::path& target_root);

// Convenience wrapper returning found unresolved journal paths (empty only
// when status == kNone). Callers enforcing commit safety should use
// InspectUnresolvedImportJournals().
std::vector<std::filesystem::path> FindUnresolvedImportJournals(
    const std::filesystem::path& target_root);

// Manages one private staging, backup, publication, journaling, and rollback
// transaction under <HareUserDir>\.hare-import\<UTC-timestamp>-<GUID>\.
class ImportFileTransaction {
 public:
  ImportFileTransaction() = default;
  ~ImportFileTransaction() = default;

  ImportFileTransaction(const ImportFileTransaction&) = delete;
  ImportFileTransaction& operator=(const ImportFileTransaction&) = delete;

  // Stages selected files & snapshots, creates and verifies backups for
  // replaced destinations, and verifies root/target invariants and disk space.
  TransactionOutcome StageAndBackup(
      const ImportPlan& plan,
      const std::filesystem::path& configured_sync_dir = {},
      const std::atomic<bool>* cancel = nullptr,
      const TransactionProgressCallback& progress = {},
      const ImportTransactionFaults& faults = {});

  // Publishes staged regular files into target_root with pre-publish
  // revalidation and durable journaling. Automatically rolls back on mid-batch
  // failure. Must run under ImportMaintenanceGuard.
  TransactionOutcome Publish(
      const TransactionProgressCallback& progress = {},
      const ImportTransactionFaults& faults = {});

  // Reverses all published file actions in reverse order, refusing to overwrite
  // files modified externally after publication.
  TransactionOutcome Rollback(const ImportTransactionFaults& faults = {});

  // Durably appends a dictionary restore progress entry to the journal.
  bool RecordDictionaryProgress(const std::string& effective_db_name,
                                const std::string& state_tag);

  // Marks the transaction durably finalized (COMMITTED, PARTIAL_DICT, or
  // RECOVERY_REQUIRED) and recycles discarded staging artifacts on clean
  // commit. Retained backups are never automatically purged.
  TransactionOutcome Finalize(const std::string& final_state,
                              bool recycle_stage,
                              const ImportTransactionFaults& faults = {});

  const std::vector<StagedSnapshotArtifact>& StagedSnapshots() const {
    return staged_snapshots_;
  }
  const std::filesystem::path& TransactionDir() const { return tx_dir_; }
  const std::filesystem::path& BackupDir() const { return backup_dir_; }
  const std::filesystem::path& JournalPath() const { return journal_path_; }
  size_t PublishedFileCount() const { return committed_entries_.size(); }
  size_t BackedUpFileCount() const { return files_backed_up_; }

 private:
  struct StagedRegularFile {
    ImportFileRecord record;
    std::filesystem::path staged_path;
    FileIdentity staged_identity;
    std::filesystem::path backup_path;
    std::filesystem::path target_path;
    FileIdentity target_identity;
    FileIdentity published_identity;
    bool has_backup = false;
  };

  struct CommittedEntry {
    size_t staged_index = 0;
    bool replaced = false;
  };

  bool AppendJournalLine(const std::string& line);
  TransactionOutcome MakeOutcome(TransactionStatus status,
                                 const std::string& detail = {}) const;

  std::filesystem::path target_root_;
  std::filesystem::path tx_dir_;
  std::filesystem::path stage_dir_;
  std::filesystem::path backup_dir_;
  std::filesystem::path journal_path_;
  std::vector<StagedRegularFile> staged_files_;
  std::vector<StagedSnapshotArtifact> staged_snapshots_;
  std::vector<CommittedEntry> committed_entries_;
  std::vector<std::filesystem::path> affected_paths_;
  size_t files_backed_up_ = 0;
  size_t dict_journal_writes_ = 0;
  std::optional<size_t> fail_dict_journal_at_call_;
  bool stage_ready_ = false;
};

}  // namespace hare
