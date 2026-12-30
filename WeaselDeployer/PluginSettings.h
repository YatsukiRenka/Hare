// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "CustomYamlPatch.h"
#include "SettingsConfiguration.h"
#include "SettingsDeployment.h"
#include "SymbolSettings.h"

#include <rime_api.h>

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace hare {

constexpr size_t kMaxPipelineComponents = 512u;
constexpr size_t kMaxSchemaSwitches = 512u;
constexpr size_t kMaxSwitchOptionsOrStates = 64u;
constexpr int kStage9ManagedMetadataVersion = 1;

enum class LuaPipelineKind {
  kProcessor = 0,
  kFilter,
  kTranslator,
};

const char* LuaPipelineKindName(LuaPipelineKind kind);
const char* LuaPipelineConfigPath(LuaPipelineKind kind);
const char* LuaPipelinePrefix(LuaPipelineKind kind);

enum class PluginItemOwnership {
  kActive = 0,
  kDisabledManaged,
  kSpecializedStage8,
  kReadOnlyConditional,
  kReadOnlyStaleOwnership,
  kReadOnlyUnsupportedYaml,
};

struct LuaComponentInfo {
  // Opaque deterministic occurrence ID within this snapshot (e.g. "lua:f:2").
  std::string item_id;
  LuaPipelineKind pipeline = LuaPipelineKind::kFilter;
  // Verified index in the unmanaged pre-Stage-8 base pipeline.
  size_t base_index = 0;
  // Effective index in the currently deployed pipeline (-1 when disabled).
  int effective_index = -1;
  // Exact original prescription (never reconstructed from display label).
  std::string prescription;
  // Parsed display helpers.
  std::string module_name;
  std::string subcomponent;
  std::string namespace_name;
  bool is_starred_module = false;
  bool is_conditional = false;
  std::string condition_when;
  bool enabled = true;
  bool writable = true;
  std::string readonly_reason;
  PluginItemOwnership ownership = PluginItemOwnership::kActive;
  // Non-empty when recognized as a specialized built-in (e.g. "hare.symbols").
  std::string recognized_descriptor_id;
  // Paired processor/filter occurrence IDs sharing the same module_name.
  bool has_paired_component = false;
  std::vector<std::string> paired_item_ids;
};

enum class SwitchKind {
  kBinary = 0,
  kRadioOptions,
  kUnsupported,
};

struct SchemaSwitchInfo {
  std::string item_id;  // e.g. "sw:0"
  size_t index = 0;
  uint64_t identity_fingerprint = 0;
  SwitchKind kind = SwitchKind::kUnsupported;
  std::string name;
  std::vector<std::string> options;
  std::vector<std::string> states;
  std::vector<std::string> abbrev;
  bool has_reset = false;
  int reset = 0;
  // True if custom.yaml currently holds an explicit switches/@N/reset override.
  bool has_custom_reset_override = false;
  // True if switcher/save_options includes this switch's name/options.
  bool runtime_persisted = false;
  bool writable = true;
  std::string readonly_reason;
  // Non-empty when recognized as Stage 8's hare_symbols switch.
  std::string recognized_descriptor_id;
};

struct DisabledLuaMetadataEntry {
  int version = kStage9ManagedMetadataVersion;
  LuaPipelineKind pipeline = LuaPipelineKind::kFilter;
  size_t base_index = 0;
  std::string prescription;
  std::string source_fingerprint;
  std::string pipeline_fingerprint;
  std::string patch_fingerprint;
};

struct PluginSnapshot {
  bool ok = false;
  std::string code;
  std::string diagnostic;
  std::string schema_id;
  std::string schema_name;
  std::string target_filename;
  weasel::FileHashSnapshot source_snapshot;
  std::string source_sha256;
  // SHA-256 of verified source <schema_id>.schema.yaml.
  std::string schema_source_fingerprint;
  // Pipeline fingerprints for unmanaged pre-Stage-8 base lists.
  std::string processors_fingerprint;
  std::string filters_fingerprint;
  std::string translators_fingerprint;
  uint64_t switches_fingerprint = 0;
  uint64_t combined_dependency_fingerprint = 0;

  // Base unmanaged component lists (excluding Stage 8, including disabled
  // managed items at their original indices).
  std::vector<std::string> base_processors;
  std::vector<std::string> base_filters;
  std::vector<std::string> base_translators;
  // Preserved raw flags for Stage 8 presence in deployed schema.
  bool has_stage8_processor = false;
  bool has_stage8_filter = false;
  bool has_stage8_switch = false;

  bool stale_managed_ownership = false;
  bool unsupported_yaml = false;
  std::string ownership_diagnostic;

  // Generic Lua components (Stage 8 hare.symbols entries are EXCLUDED from
  // this list so they are never duplicated in generic toggles).
  std::vector<LuaComponentInfo> lua_components;
  // Generic schema switches (Stage 8 hare_symbols switch is EXCLUDED from
  // this list so it is never duplicated).
  std::vector<SchemaSwitchInfo> switches;
  // Disabled managed entries reconstructed from validated `hare_stage9`.
  std::vector<DisabledLuaMetadataEntry> disabled_entries;
  // Integrated Stage 8 symbol snapshot for the same schema.
  SymbolSettingsSnapshot symbol_snapshot;
};

struct PluginLuaChange {
  std::string item_id;
  bool enabled = true;
};

struct PluginSwitchChange {
  std::string item_id;
  // std::nullopt means restore inherited behavior (remove switches/@N/reset).
  std::optional<int> reset_value;
};

struct PluginDraftChanges {
  std::vector<PluginLuaChange> lua_changes;
  std::vector<PluginSwitchChange> switch_changes;
};

struct PluginPatchPlan {
  bool ok = false;
  ConfigTransactionCode error_code = ConfigTransactionCode::kOk;
  std::string diagnostic;
  bool changed = false;
  std::string proposed_yaml;
  // Expected post-deployment sequences (excluding Stage 8 entries) and switch
  // resets for readback verification.
  std::vector<std::string> expected_base_processors;
  std::vector<std::string> expected_base_filters;
  std::vector<std::string> expected_base_translators;
  std::map<size_t, std::optional<int>> expected_switch_resets;
};

struct PluginApplyRequest {
  std::filesystem::path user_dir;
  std::filesystem::path shared_dir;
  std::string schema_id;
  weasel::FileHashSnapshot expected_source_snapshot;
  std::string expected_source_sha256;
  uint64_t expected_dependency_fingerprint = 0;
  PluginDraftChanges changes;
};

struct PluginApplyResult {
  ConfigTransactionCode code = ConfigTransactionCode::kDeployFailedRolledBack;
  std::string phase;
  std::string diagnostic;
  std::filesystem::path backup_dir;
  std::filesystem::path backup_file;
  bool final_snapshot_matches_published = true;
  bool rolled_back = false;
  bool recovery_required = false;
  bool reload_pending = false;
  bool reload_failed = false;
  PluginSnapshot refreshed_snapshot;

  bool Succeeded() const {
    return code == ConfigTransactionCode::kOk ||
           code == ConfigTransactionCode::kUnchanged ||
           code == ConfigTransactionCode::kSavedPendingReload ||
           code == ConfigTransactionCode::kReloadFailed;
  }
};

// Parses a Lua component prescription into module/subcomponent/namespace
// display fields without altering or reconstructing the original prescription.
void ParseLuaPrescriptionDisplay(const std::string& prescription,
                                 LuaPipelineKind kind,
                                 std::string* out_module_name,
                                 std::string* out_subcomponent,
                                 std::string* out_namespace,
                                 bool* out_starred);

// Discovers all effective Lua components (processors, filters, translators),
// schema switches, disabled managed entries, and Stage 8 symbol state for
// `schema_id` without executing any Lua scripts.
PluginSnapshot ReadPluginSettings(RimeApi* rime,
                                  const std::filesystem::path& user_dir,
                                  const std::filesystem::path& shared_dir,
                                  const std::string& schema_id);

// Plans source-preserving custom.yaml edits for Lua enable/disable and switch
// reset updates, validating stale ownership, final-translator guard, and
// Stage 8 coexistence.
PluginPatchPlan PlanPluginChanges(const PluginSnapshot& snapshot,
                                  const std::string& original_custom_yaml,
                                  const PluginDraftChanges& changes,
                                  RimeApi* rime = nullptr);

// Executes a full checked PluginSettings transaction via SettingsDeployment.
PluginApplyResult ExecutePluginApplyTransaction(
    const PluginApplyRequest& request,
    RimeApi* rime,
    const SettingsDeploymentHooks& hooks = {});

}  // namespace hare
