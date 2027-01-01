// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "SkinCatalog.h"

#include <rime_api.h>
#include <WeaselIPCData.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace weasel {

enum class SkinStoreStatus {
  kOk = 0,
  kInvalidDraft,
  kConflict,
  kUnsupportedYaml,
  kIoError,
  kValidationFailed,
  kRecoveryRequired,
};

enum class FileHashState {
  kPresent = 0,
  kAbsent,
  kReadError,
};

struct FileHashSnapshot {
  FileHashState state = FileHashState::kAbsent;
  uint64_t hash = 0;  // Valid non-zero hash iff state == FileHashState::kPresent.
  std::string error_detail;
};

struct SkinStoreFaultInjector {
  bool fail_staging_write = false;
  bool fail_manifest_replace = false;
  bool fail_backup_create = false;
  bool fail_custom_yaml_replace = false;
  bool fail_rollback = false;
  // Optional deterministic hook invoked right before final pre-replace
  // verification in CommitWeaselCustomYamlSkin to test concurrent edits.
  std::function<void()> before_custom_yaml_replace;
  // Optional deterministic hook invoked right before atomic publish in
  // CommitWeaselCustomYamlSkin (after pre-replace check) to test raced creation.
  std::function<void()> before_custom_yaml_move;
  // Optional deterministic hook invoked after flushing restore_tmp and right
  // before final pre-replace check in RollbackWeaselCustomYaml.
  std::function<void()> before_rollback_replace;
};

struct SkinPublishResult {
  SkinStoreStatus status = SkinStoreStatus::kIoError;
  std::string skin_id;
  uint64_t saved_revision = 0;
  std::string diagnostic;
};

struct YamlPatchResult {
  SkinStoreStatus status = SkinStoreStatus::kIoError;
  std::string patched_yaml;
  std::string diagnostic;
};

struct CustomYamlCommitResult {
  SkinStoreStatus status = SkinStoreStatus::kIoError;
  std::filesystem::path target_path;
  std::filesystem::path backup_path;
  bool target_existed_before = false;
  uint64_t new_file_hash = 0;
  std::string diagnostic;
};

// Computes a deterministic non-zero FNV-1a 64-bit hash for external-edit
// conflict detection on weasel.custom.yaml.
uint64_t ComputeContentHash64(const std::string& bytes);

// Reads <user_dir>/weasel.custom.yaml and returns an explicit 3-state
// snapshot distinguishing present, absent, and unreadable/error states.
FileHashSnapshot ReadWeaselCustomYamlSnapshot(
    const std::filesystem::path& user_dir);

// Serializes a validated SkinDraft into canonical skin.yaml version 1 UTF-8.
bool SerializeSkinDraftYaml(const SkinDraft& draft,
                            std::string* out_yaml,
                            std::string* error_detail = nullptr);

// Validates and atomically publishes a SkinDraft under <user_dir>/skins/<id>.
// Checks expected_saved_revision on updates to prevent overwriting external
// edits, flushes all written files, and keeps previous usable revisions intact
// on any failure.
SkinPublishResult PublishSkin(
    const std::filesystem::path& user_dir,
    const SkinDraft& draft,
    const SkinStoreFaultInjector* faults = nullptr);

// Source-preserving pure-text patcher for weasel.custom.yaml using libyaml
// exact UTF-8 byte spans. Preserves BOM, CRLF/LF, comments, quoting, and
// unrelated keys; updates nested style: mappings in place without creating
// conflicting slash-path keys; rejects malformed YAML, duplicate definitions,
// and aliases affecting the edited path.
YamlPatchResult PatchWeaselCustomYamlText(const std::string& original_utf8,
                                          const std::string& target_skin_id,
                                          RimeApi* rime_api = nullptr);

// Reads <user_dir>/weasel.custom.yaml, verifies expected_snapshot (rejecting
// kReadError and detecting absent/present/hash mismatches both before patching
// and immediately before atomic replace), creates a flushed timestamped backup,
// patches style/skin, and atomically replaces the file.
CustomYamlCommitResult CommitWeaselCustomYamlSkin(
    const std::filesystem::path& user_dir,
    const std::string& target_skin_id,
    const FileHashSnapshot& expected_snapshot,
    RimeApi* rime_api = nullptr,
    const SkinStoreFaultInjector* faults = nullptr);

// Restores <user_dir>/weasel.custom.yaml from a prior backup created by
// CommitWeaselCustomYamlSkin. Returns kRecoveryRequired if restoration fails
// so callers can surface the recoverable backup path to the user.
CustomYamlCommitResult RollbackWeaselCustomYaml(
    const CustomYamlCommitResult& commit,
    const SkinStoreFaultInjector* faults = nullptr);

enum class SkinDeployStatus {
  kOk = 0,
  kSavedPendingReload,
  kBusy,
  kConflict,
  kInvalidInput,
  kUnsupportedYaml,
  kDeployFailedRolledBack,
  kRecoveryRequired,
};

struct SkinDeployResult {
  SkinDeployStatus status = SkinDeployStatus::kDeployFailedRolledBack;
  std::filesystem::path backup_path;
  uint64_t new_file_hash = 0;
  std::string diagnostic;
};

struct SkinDeployHooks {
  // Returns true if maintenance mode was started on a running HareServer.
  std::function<bool()> start_maintenance;
  // Called on every exit path AFTER releasing the deployer mutex if
  // start_maintenance returned true.
  std::function<void()> end_maintenance;
  // Optional custom mutex name for isolated unit tests (defaults to
  // L"HareDeployerMutex").
  std::wstring mutex_name;
};

// Executes the checked in-process skin deployment transaction:
// 1. Acquires the deployer mutex (non-blocking; returns kBusy if held).
// 2. Starts maintenance mode if HareServer is reachable.
// 3. Commits validated weasel.custom.yaml with backup.
// 4. Calls rime_api->deploy_config_file("weasel.yaml", "config_version") and
//    checks its Bool return value.
// 5. Verifies deployed weasel.yaml resolves style/skin == target_skin_id.
// 6. On deploy/verification failure, restores backup and redeploys; returns
//    kRecoveryRequired with backup_path if rollback fails.
// 7. Releases the deployer mutex BEFORE calling end_maintenance on every exit
//    path.
// 8. Returns kSavedPendingReload when HareServer was unavailable.
SkinDeployResult ExecuteSkinDeployTransaction(
    const std::filesystem::path& user_dir,
    const std::string& target_skin_id,
    const FileHashSnapshot& expected_custom_yaml,
    RimeApi* rime_api,
    const SkinDeployHooks& hooks,
    const SkinStoreFaultInjector* faults = nullptr);

}  // namespace weasel

namespace hare {

// Maps SkinImporter / SkinDeployer error details to stable UI status codes.
const wchar_t* MapSkinImportErrorCode(const std::string& importer_error_code);
const wchar_t* MapSkinDeployStatusCode(weasel::SkinDeployStatus status,
                                       bool is_clear,
                                       const wchar_t** out_level);

// Canonical preview sample context & status shared with the skin editor.
weasel::Context MakeCanonicalSkinPreviewContext();
weasel::Status MakeCanonicalSkinPreviewStatus();

}  // namespace hare
