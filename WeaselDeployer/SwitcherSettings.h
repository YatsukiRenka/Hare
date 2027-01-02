// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "CustomYamlPatch.h"
#include "SettingsDeployment.h"

#include <rime_api.h>
#include <rime_levers_api.h>

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace hare {

constexpr size_t kMaxSwitcherHotkeys = 8u;
constexpr size_t kMaxHotkeyAsciiLen = 64u;
constexpr int kMinPageSize = 1;
constexpr int kMaxPageSize = 10;

struct SwitcherSchemaItem {
  std::string schema_id;
  std::string name;
  std::string version;
  std::string author;
  std::string description;
  bool source_available = true;
  bool selected = false;
  // Zero-based configured order when selected, -1 when disabled.
  int configured_order = -1;
  // Populated when this schema explicitly overrides menu/page_size.
  std::optional<int> effective_page_size;
};

struct SchemaCustomFileBaseline {
  weasel::FileHashSnapshot snapshot;
  std::string sha256;
};

struct SchemaPageSizeOverride {
  std::string schema_id;
  std::string schema_name;
  int effective_page_size = 0;
  bool direct_custom_patch = false;
  bool source_defined = false;
  weasel::FileHashSnapshot custom_file_snapshot;
  std::string custom_file_sha256;
};

struct RecoveryTargetRecord {
  ConfigTarget target;
  std::wstring backup_path;
};

struct SwitcherSnapshot {
  bool ok = false;
  std::string code;
  std::string diagnostic;
  std::filesystem::path user_dir;
  std::string target_filename = "default.custom.yaml";
  weasel::FileHashSnapshot default_custom_snapshot;
  std::string default_custom_sha256;
  bool unsupported_yaml = false;

  // Deterministic list: enabled schemas in configured order first, followed by
  // remaining available schemas.
  std::vector<SwitcherSchemaItem> schemas;
  std::vector<std::string> enabled_schema_ids;
  std::vector<SchemaPageSizeOverride> page_size_overrides;
  std::map<std::string, SchemaCustomFileBaseline> schema_custom_baselines;
  std::vector<std::string> hotkeys;
  std::vector<std::string> default_hotkeys;
  int global_page_size = 5;
  bool fix_schema_list_order = false;
  // Alternative selection keys & effective page sizes for cross-validation.
  std::string global_alternative_select_keys;
  std::map<std::string, std::string> schema_alternative_select_keys;
  std::map<std::string, int> schema_effective_page_size;
  // Active Stage 8 hare_symbols/expand_key -> enabled schema IDs using it.
  std::map<std::string, std::vector<std::string>> stage8_expand_keys;
  uint64_t dependency_fingerprint = 0;
};

struct SwitcherDraftChanges {
  bool update_schema_list = false;
  std::vector<std::string> enabled_schema_ids;

  bool update_hotkeys = false;
  std::vector<std::string> hotkeys;

  bool update_page_size = false;
  int page_size = 5;

  // Explicitly opted-in enabled schema IDs whose menu/page_size override
  // should be removed (or synced when hardcoded in <schema>.schema.yaml).
  std::vector<std::string> sync_page_size_schemas;
};

struct SwitcherPatchPlan {
  bool ok = false;
  ConfigTransactionCode error_code = ConfigTransactionCode::kOk;
  std::string diagnostic;
  bool changed = false;
  std::string proposed_yaml;
  std::vector<std::string> expected_schema_ids;
  std::vector<std::string> expected_hotkeys;
  std::optional<int> expected_page_size;
};

struct SwitcherApplyRequest {
  std::filesystem::path user_dir;
  std::filesystem::path shared_dir;
  weasel::FileHashSnapshot expected_default_snapshot;
  std::string expected_default_sha256;
  uint64_t expected_dependency_fingerprint = 0;
  std::map<std::string, SchemaCustomFileBaseline>
      expected_schema_custom_baselines;
  SwitcherDraftChanges changes;
};

struct SwitcherApplyResult {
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
  std::vector<std::string> synced_page_size_schemas;
  std::vector<RecoveryTargetRecord> recovery_targets;
  SwitcherSnapshot refreshed_snapshot;

  bool Succeeded() const {
    return code == ConfigTransactionCode::kOk ||
           code == ConfigTransactionCode::kUnchanged ||
           code == ConfigTransactionCode::kSavedPendingReload ||
           code == ConfigTransactionCode::kReloadFailed;
  }
};

struct WorkspaceRedeployResult {
  ConfigTransactionCode code = ConfigTransactionCode::kDeployFailed;
  std::string phase;
  std::string diagnostic;
  bool reload_pending = false;
  bool reload_failed = false;
  size_t enabled_schema_count = 0;

  bool Succeeded() const {
    return code == ConfigTransactionCode::kOk ||
           code == ConfigTransactionCode::kSavedPendingReload ||
           code == ConfigTransactionCode::kReloadFailed;
  }
};

// Validates one canonical Rime hotkey string per SPEC-STAGE9 §8.3:
// optional unique Control/Alt/Shift modifiers + one supported named/function/
// alphanumeric key, <= 64 ASCII chars.
bool ValidateRimeHotkey(const std::string& hotkey,
                        std::string* out_error = nullptr);

// Validates a hotkey list (1..8 unique valid entries) and checks collisions
// against active Stage 8 expansion keys across enabled schemas.
bool ValidateSwitcherHotkeyList(
    const std::vector<std::string>& hotkeys,
    const std::map<std::string, std::vector<std::string>>& stage8_expand_keys,
    std::string* out_error_code = nullptr,
    std::string* out_diagnostic = nullptr);

// Enumerates available and selected schemas via RimeLeversApi, safely copies
// metadata (handling null pointers and missing default.custom.yaml), and reads
// effective hotkeys, global/schema page sizes, and Stage 8 key bindings.
SwitcherSnapshot ReadSwitcherSettings(RimeApi* rime,
                                      RimeLeversApi* levers,
                                      const std::filesystem::path& user_dir,
                                      const std::filesystem::path& shared_dir);

// Validates ordered selection (using levers select_schemas on a transient
// instance without save_settings), hotkeys, and page size, then builds a
// source-preserving patch for default.custom.yaml.
SwitcherPatchPlan PlanSwitcherChanges(
    const SwitcherSnapshot& snapshot,
    const std::string& original_default_custom_yaml,
    const SwitcherDraftChanges& changes,
    RimeApi* rime = nullptr,
    RimeLeversApi* levers = nullptr);

// Executes a checked default.custom.yaml publication + workspace_update +
// readback verification transaction via SettingsDeployment.
SwitcherApplyResult ExecuteSwitcherApplyTransaction(
    const SwitcherApplyRequest& request,
    RimeApi* rime,
    RimeLeversApi* levers,
    const SettingsDeploymentHooks& hooks = {});

// Executes an explicit checked workspace redeployment WITHOUT creating or
// modifying any Stage 9 customization files.
WorkspaceRedeployResult ExecuteWorkspaceRedeploy(
    const std::filesystem::path& user_dir,
    const std::filesystem::path& shared_dir,
    RimeApi* rime,
    const SettingsDeploymentHooks& hooks = {});

}  // namespace hare
