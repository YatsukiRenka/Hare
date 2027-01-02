// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "CustomYamlPatch.h"
#include "ImportDeployment.h"
#include "SkinStore.h"

#include <rime_api.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hare {

enum class ConfigTransactionCode {
  kOk = 0,
  kUnchanged,
  kSavedPendingReload,
  kBusy,
  kConflict,
  kBaseFileConflict,
  kUnsupportedYaml,
  kValidationFailed,
  kBackupFailed,
  kMaintenanceFailed,
  kDeployFailedRolledBack,
  kDeployFailed,
  kReloadFailed,
  kRecoveryRequired,
};

const char* ConfigTransactionCodeString(ConfigTransactionCode code);

// Computes lowercase 64-char SHA-256 hex digest using Windows CNG (BCrypt).
bool ComputeSha256HexString(std::string_view data, std::string* out_hex);

// Streams a disk file handle through Windows CNG SHA-256 in fixed 64 KiB
// chunks without buffering the whole file in RAM (H9).
bool ComputeHandleSha256Streaming(void* file_handle,
                                  uint64_t max_bytes,
                                  std::string* out_hex,
                                  uint64_t* out_content_hash64 = nullptr,
                                  std::string* out_bytes = nullptr,
                                  std::string* out_error = nullptr);

// Reads a target custom.yaml safely (rejecting directories, reparse points,
// hardlinks with nNumberOfLinks > 1, and files > max_bytes) into a 3-state
// FileHashSnapshot + optional exact bytes + optional SHA-256.
weasel::FileHashSnapshot ReadTargetFileSnapshot(
    const std::filesystem::path& path,
    std::string* out_bytes = nullptr,
    std::string* out_sha256 = nullptr,
    uint64_t max_bytes = kCustomYamlMaxBytes);

bool FileHashSnapshotsEqual(const weasel::FileHashSnapshot& a,
                            const weasel::FileHashSnapshot& b);

// Verifies `dir` exists as a regular non-reparse directory.
bool IsSafeDirectoryNoReparse(const std::filesystem::path& dir);

// Verifies `schema_id` is an allowlisted schema target AND an exact member of
// the host-enumerated enabled schema list from `rime`.
// Resolves `schema_id` case-insensitively against librime's enumerated enabled
// schemas, returning the exact original spelling (e.g. "MySchema") in
// *out_exact_id when found.
bool ResolveEnumeratedEnabledSchemaId(RimeApi* rime,
                                      std::string_view schema_id,
                                      std::string* out_exact_id);

bool IsEnumeratedEnabledSchema(RimeApi* rime, const std::string& schema_id);

// Locates the verified source `<schema_id>.schema.yaml` in user_dir or
// shared_dir (rejecting reparse points / directories).
bool LocateVerifiedSourceSchemaFile(const std::filesystem::path& user_dir,
                                    const std::filesystem::path& shared_dir,
                                    const std::string& schema_id,
                                    std::filesystem::path* out_path);

struct DependentSchemaGraph {
  bool complete = true;
  std::vector<std::pair<std::string, std::filesystem::path>> dependents;
};

// Cycle-safe BFS computing the transitive closure of enabled schemas that
// depend on `root_schema_id`.
DependentSchemaGraph FindTransitiveDependentEnabledSchemas(
    RimeApi* rime,
    const std::filesystem::path& user_dir,
    const std::filesystem::path& shared_dir,
    const std::string& root_schema_id);

// Detects whether a user copy of a protected shared base file (e.g.
// default.yaml or weasel.yaml) collides with shared_dir and differs so
// librime's ConfigFileUpdate could relocate it.
bool HasProtectedBaseFileCollision(const std::filesystem::path& user_dir,
                                   const std::filesystem::path& shared_dir,
                                   ConfigTargetKind target_kind,
                                   bool workspace_update,
                                   std::string* out_detail = nullptr);

struct SettingsDeploymentFaults {
  bool fail_staging_write = false;
  bool fail_backup_create = false;
  bool fail_publish = false;
  bool fail_deploy = false;
  bool fail_rollback = false;
  bool fail_rollback_redeploy = false;
  bool fail_guid_rng = false;

  std::function<void()> during_publish_mtime_wait;
  std::function<void()> before_publish_lock;
  std::function<void()> after_publish_rename_out;
  std::function<void()> during_rollback_mtime_wait;
  std::function<void()> before_rollback_lock;
  std::function<void()> after_rollback_rename_out;
  std::function<void()> after_maintenance_release;
};

struct SettingsDeploymentHooks {
  MaintenanceIpcHooks maintenance;
  SettingsDeploymentFaults faults;
  // Optional callback checking whether session-bound Hare user dir drifted.
  std::function<bool()> check_user_dir_unchanged;
  // Optional effective Rime sync_dir; backup root `.hare-settings` must be
  // physically separated from this directory (H10).
  std::filesystem::path configured_sync_dir;
};

struct SettingsTransactionRequest {
  std::filesystem::path user_dir;
  std::filesystem::path shared_dir;
  ConfigTarget target;
  weasel::FileHashSnapshot expected_snapshot;
  std::string expected_sha256;
  std::string proposed_bytes;
  // Optional pre-publish verifier executed INSIDE the maintenance lock right
  // before mutating disk (H9: directory identity, schema membership, and
  // source/dependency fingerprints). Return true iff verified; on false set
  // *out_error and abort with kConflict.
  std::function<bool(std::string* out_error)> pre_publish_verify;
  // Called after checked deployment to verify effective Rime configuration.
  // Return true iff verified; on false set *out_error.
  std::function<bool(RimeApi* rime, std::string* out_error)> verify_deployed;
  // Optional verification callback run after rollback redeployment.
  std::function<bool(RimeApi* rime, std::string* out_error)> verify_rollback;
  // When true, skips the incomplete-batch recovery manifest gate (used only
  // for controlled rollback compensation / dedicated tests).
  bool skip_unresolved_batch_check = false;
};

struct SettingsTransactionResult {
  ConfigTransactionCode code = ConfigTransactionCode::kDeployFailedRolledBack;
  std::string phase;
  std::string diagnostic;
  std::filesystem::path backup_dir;
  std::filesystem::path backup_file;
  std::vector<std::filesystem::path> changed_targets;
  weasel::FileHashSnapshot final_snapshot;
  std::string final_sha256;
  weasel::FileHashSnapshot published_snapshot;
  std::string published_sha256;
  // True iff the post-release on-disk target still matches what Hare just
  // published (H2: prevents binding caller text / writable revision to an
  // external post-publish modification).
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

// Recoverably relocates a previously-absent file that Hare just published into
// `relocate_path`, verifying that the live file still matches the exact
// published snapshot and SHA-256 while holding a FILE_SHARE_READ-only lock.
bool RelocatePublishedAbsentFileChecked(
    const std::filesystem::path& target_path,
    const std::filesystem::path& relocate_path,
    const weasel::FileHashSnapshot& expected_published_snapshot,
    const std::string& expected_published_sha256,
    bool* out_conflict = nullptr,
    std::string* out_err = nullptr);

// Executes one complete checked custom-YAML publication, Rime deployment,
// readback verification, conditional rollback, and recovery recording
// transaction. Strictly zero cloud sync calls.
SettingsTransactionResult ExecuteSettingsTransaction(
    const SettingsTransactionRequest& request,
    RimeApi* rime,
    const SettingsDeploymentHooks& hooks = {});

// --- Multi-target checked batch transaction (SPEC-shortcuts.md §6.5–§6.6) ---

struct SettingsBatchDocument {
  ConfigTarget target;
  weasel::FileHashSnapshot expected_snapshot;
  std::string expected_sha256;
  std::string proposed_bytes;
};

struct SettingsBatchTargetResult {
  ConfigTarget target;
  weasel::FileHashSnapshot original_snapshot;
  std::string original_sha256;
  bool existed_before = false;
  weasel::FileHashSnapshot published_snapshot;
  std::string published_sha256;
  weasel::FileHashSnapshot final_snapshot;
  std::string final_sha256;
  bool final_snapshot_matches_published = true;
  bool final_snapshot_matches_original = false;
  std::filesystem::path backup_file;
  bool published = false;
  bool rolled_back = false;
  bool recovery_required = false;
  std::string diagnostic;
};

struct SettingsBatchRecoveryRecord {
  ConfigTarget target;
  std::filesystem::path backup_path;
  std::string reason;
};

struct SettingsBatchFaults {
  int fail_stage_at_index = -1;
  bool fail_backup_create = false;
  int fail_publish_at_index = -1;
  int fail_after_rename_out_at_index = -1;
  bool fail_deploy = false;
  int fail_rollback_at_index = -1;
  bool fail_rollback_redeploy = false;
  bool fail_guid_rng = false;
  bool fail_end_maintenance = false;

  std::function<void(size_t index)> during_publish_mtime_wait;
  std::function<void(size_t index)> before_publish_lock;
  std::function<void(size_t index)> after_publish_rename_out;
  std::function<void(size_t index)> during_rollback_mtime_wait;
  std::function<void(size_t index)> before_rollback_lock;
  std::function<void()> after_deploy_before_verify;
  std::function<void()> after_rollback_deploy_before_verify;
  std::function<void()> after_maintenance_release;
  std::function<void()> after_rollback_release;
};

struct SettingsBatchRequest {
  std::filesystem::path user_dir;
  std::filesystem::path shared_dir;
  std::vector<SettingsBatchDocument> documents;
  uint64_t expected_dependency_fingerprint = 0;
  std::function<bool(const std::vector<ConfigTarget>& already_published,
                     std::string* out_error)>
      pre_publish_verify;
  std::function<bool(RimeApi* rime, std::string* out_error)> verify_deployed;
  std::function<bool(RimeApi* rime, std::string* out_error)> verify_rollback;
  bool skip_unresolved_batch_check = false;
  SettingsBatchFaults faults;
};

struct SettingsBatchResult {
  ConfigTransactionCode code = ConfigTransactionCode::kDeployFailedRolledBack;
  std::string phase;
  std::string diagnostic;
  std::string batch_id;
  std::filesystem::path transaction_dir;
  std::filesystem::path manifest_path;
  std::string manifest_sha256;
  std::vector<SettingsBatchTargetResult> target_results;
  std::vector<SettingsBatchRecoveryRecord> recovery_records;
  bool all_final_snapshots_match_published = true;
  bool all_final_snapshots_match_original = false;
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

struct UnresolvedBatchInfo {
  std::string batch_id;
  std::filesystem::path transaction_dir;
  std::filesystem::path manifest_path;
  std::string phase;
  std::string outcome;
  bool corrupt = false;
  size_t expected_target_count = 0;
  std::string manifest_sha256;
  std::vector<ConfigTarget> targets;
  std::string diagnostic;
};

// Executes one checked multi-target batch transaction under one maintenance
// guard with verified backups, durable batch manifest, combined deployment,
// readback verification, reverse rollback, and per-target post-release checks.
SettingsBatchResult ExecuteSettingsBatchTransaction(
    const SettingsBatchRequest& request,
    RimeApi* rime,
    const SettingsDeploymentHooks& hooks = {});

// Scans `.hare-settings/*/batch-manifest.txt` for incomplete or corrupt batch
// manifests without modifying or restoring any files automatically.
std::vector<UnresolvedBatchInfo> DiscoverUnresolvedBatchTransactions(
    const std::filesystem::path& user_dir);

// Marks a previously unresolved batch manifest as explicitly reconciled.
bool MarkBatchTransactionReconciled(
    const std::filesystem::path& manifest_path,
    std::string* out_err = nullptr,
    std::string_view expected_batch_id = {},
    size_t expected_target_count = 0,
    const std::vector<ConfigTarget>& expected_targets = {},
    std::string_view expected_manifest_sha256 = {});

}  // namespace hare
