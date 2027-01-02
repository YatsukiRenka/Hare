// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "ImportDeployment.h"
#include "SkinStore.h"

#include <rime_api.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace hare {

// Built-in Stage 9-compatible feature descriptor for Hare Symbol Candidates.
struct SymbolFeatureDescriptor {
  const char* id = "hare.symbols";
  const char* processor_prescription = "lua_processor@*hare.symbols*P";
  const char* filter_prescription = "lua_filter@*hare.symbols*F";
  const char* switch_name = "hare_symbols";
  const char* expand_key_path = "hare_symbols/expand_key";
  const char* managed_version_path = "hare_symbols/managed_version";
  int managed_version = 1;
  const char* default_expand_key = "F8";
  std::array<const char*, 4> allowed_expand_keys = {"F6", "F7", "F8", "F9"};
  const wchar_t* label_title = L"\u7B26\u53F7\u5019\u9009";
  const wchar_t* label_expand_key =
      L"\u5C55\u5F00\u7B26\u53F7\u5FEB\u6377\u952E";
};

const SymbolFeatureDescriptor& GetSymbolFeatureDescriptor();

// Returns true iff `schema_id` is a safe ASCII schema filename stem (no path
// separators, traversal, ADS colons, or Windows reserved device names).
bool IsValidSchemaId(const std::string& schema_id);

// Returns true iff `key` is one of the canonical allowed keys (F6/F7/F8/F9).
bool IsAllowedSymbolExpandKey(const std::string& key);

enum class SymbolFilterInsertMode {
  kUnsupported = 0,
  kBeforeLastUniquifier,
  kAppendFilter,
};

enum class SymbolOwnershipStatus {
  kAbsent = 0,          // Clean: not installed in custom.yaml or deployed schema
  kManaged,             // Managed block present and intact in custom.yaml
  kConflict,            // Manual Hare declaration or edited managed block
  kInherited,           // Inherited from parent schema without local custom block
  kUnsupportedPipeline, // Pipeline cannot safely integrate (e.g. non-terminal uniquifier)
  kUnsupportedYaml,     // Custom YAML contains unsupported constructs
};

struct SymbolKeyOption {
  std::string key;
  bool available = true;
  std::string conflict_reason;
};

struct SymbolSchemaListItem {
  std::string schema_id;
  std::string name;
};

struct SymbolSchemaListResult {
  bool ok = false;
  std::string error_code;
  std::vector<SymbolSchemaListItem> schemas;
  std::string default_selected_schema_id;
};

struct SymbolSettingsLocation {
  std::filesystem::path user_dir;
  std::filesystem::path shared_dir;
  std::string schema_id;
};

struct SymbolSettingsSnapshot {
  bool ok = false;
  std::string code;  // Stable result/status code if !ok or informational
  std::string schema_id;
  std::string schema_name;
  bool enabled = false;
  std::string expand_key = "F8";
  std::vector<SymbolKeyOption> available_keys;
  SymbolOwnershipStatus ownership = SymbolOwnershipStatus::kAbsent;
  SymbolFilterInsertMode insert_mode = SymbolFilterInsertMode::kUnsupported;
  bool modules_present = false;
  weasel::FileHashSnapshot source_snapshot;
  uint64_t pipeline_fingerprint = 0;
  std::vector<std::string> base_processors;
  std::vector<std::string> base_filters;
  std::string diagnostic;
};

struct SymbolPatchRequest {
  bool enable = false;
  std::string expand_key = "F8";
  SymbolFilterInsertMode insert_mode =
      SymbolFilterInsertMode::kBeforeLastUniquifier;
};

enum class SymbolPatchStatus {
  kOk = 0,
  kUnchanged,
  kInvalidKey,
  kConflict,
  kUnsupportedPipeline,
  kUnsupportedYaml,
};

struct SymbolPatchResult {
  SymbolPatchStatus status = SymbolPatchStatus::kUnsupportedYaml;
  bool changed = false;
  std::string patched_yaml;
  std::string diagnostic;
};

enum class SymbolDeployStatus {
  kOk = 0,
  kUnchanged,
  kSavedPendingReload,
  kReloadFailed,
  kBusy,
  kConflict,
  kInvalidKey,
  kKeyConflict,
  kMissingModule,
  kUnsupportedPipeline,
  kUnsupportedYaml,
  kBackupFailed,
  kMaintenanceFailed,
  kDeployFailedRolledBack,
  kRecoveryRequired,
};

struct SymbolApplyRequest {
  std::filesystem::path user_dir;
  std::filesystem::path shared_dir;
  std::string schema_id;
  bool enable = false;
  std::string expand_key = "F8";
  weasel::FileHashSnapshot expected_source_snapshot;
  uint64_t expected_pipeline_fingerprint = 0;
  bool skip_unresolved_batch_check = false;
};

struct SymbolDeployFaults {
  bool fail_staging_write = false;
  bool fail_backup_create = false;
  bool fail_custom_yaml_replace = false;
  bool fail_deploy = false;
  bool fail_rollback = false;
  bool fail_rollback_redeploy = false;
  std::function<void()> before_custom_yaml_replace;
  std::function<void()> before_rollback_replace;
  // Invoked during the integer-second mtime adjustment window (before final
  // locked 3-state verification) to test concurrent external edits (H1).
  std::function<void()> during_publish_mtime_wait;
  std::function<void()> during_rollback_mtime_wait;
  // Invoked immediately after locked rename-out of the existing target and
  // before non-replacing publish of the staged/restore file (H1).
  std::function<void()> after_publish_rename_out;
  std::function<void()> after_rollback_rename_out;
};

struct SymbolDeployHooks {
  MaintenanceIpcHooks maintenance;
  SymbolDeployFaults faults;
};

struct SymbolDeployResult {
  SymbolDeployStatus status = SymbolDeployStatus::kDeployFailedRolledBack;
  bool reload_pending = false;
  std::filesystem::path backup_path;
  SymbolSettingsSnapshot refreshed_snapshot;
  std::string diagnostic;
};

// Returns stable protocol status code string for a SymbolDeployStatus.
const char* SymbolDeployStatusCode(SymbolDeployStatus status);
const char* SymbolOwnershipCode(SymbolOwnershipStatus ownership);

// Enumerates enabled schemas via RimeApi::get_schema_list and picks the
// initial selection from user.yaml var/previously_selected_schema or first
// enabled schema.
SymbolSchemaListResult ListSymbolSchemas(RimeApi* rime);

// Verifies whether symbols.lua and symbols_data.lua are available in either
// <user_dir>/lua/hare or <shared_dir>/lua/hare.
bool VerifyHareSymbolModulesPresent(const std::filesystem::path& user_dir,
                                    const std::filesystem::path& shared_dir);

// Reads deployed schema metadata, source custom.yaml ownership/hash, effective
// expansion key, keybinding conflicts, and pipeline fingerprint.
SymbolSettingsSnapshot ReadSymbolSettings(
    RimeApi* rime,
    const SymbolSettingsLocation& location);

// Pure source-preserving patcher for <schema_id>.custom.yaml using libyaml
// exact UTF-8 byte spans. Preserves BOM, CRLF/LF, indentation, comments,
// unrelated quoting, and existing Wanxiang list-index patches.
SymbolPatchResult PatchSymbolSettingsText(const std::string& original_utf8,
                                          const SymbolPatchRequest& request,
                                          RimeApi* rime = nullptr);

// Executes the checked symbol deployment transaction:
// 1. Validates schema ID, module presence, key allowlist & conflicts, source
//    hash, pipeline fingerprint, and ownership.
// 2. Prepares & validates patched YAML (returning kUnchanged on no-op).
// 3. Acquires ImportMaintenanceGuard (mutex + checked HareServer maintenance).
// 4. Rechecks 3-state source snapshot, creates flushed backup, atomically
//    publishes, handles integer-second mtime boundary, calls deploy_schema,
//    and verifies compiled pipeline & switches.
// 5. Rolls back and redeploys on failure (preserving recovery backup if
//    external edits intervened or restore failed).
// 6. Releases deployer mutex before EndMaintenance on every exit path.
SymbolDeployResult ExecuteSymbolDeployTransaction(
    const SymbolApplyRequest& request,
    RimeApi* rime,
    const SymbolDeployHooks& hooks = {});

// Collects all keybinding/trigger keys reserved by hare.symbols runtime checks
// (matching share/lua/hare/symbols.lua:492-524).
void CollectSymbolKeyConflictsFromConfig(
    RimeApi* rime,
    RimeConfig* cfg,
    std::map<std::string, std::string>* out_conflicts);

// Plans a key-only update on an already-enabled, intact Stage 8 managed block.
// Verifies ONLY the expand_key scalar and 16-hex header fingerprint changed.
SymbolPatchResult PlanSymbolExpandKeyOnlyUpdate(
    const std::string& original_utf8,
    const SymbolSettingsSnapshot& snapshot,
    const std::string& new_expand_key,
    RimeApi* rime = nullptr);

// Verifies deployed hare_symbols/expand_key, managed_version, hare_symbols
// switch, and unchanged processor/filter pipeline ordering.
bool VerifyDeployedSymbolState(RimeApi* rime,
                               const std::string& schema_id,
                               const std::string& expected_expand_key,
                               const std::vector<std::string>& expected_procs,
                               const std::vector<std::string>& expected_filters,
                               std::string* out_error = nullptr);

}  // namespace hare
