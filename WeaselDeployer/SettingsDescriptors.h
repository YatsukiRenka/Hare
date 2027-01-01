// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "CustomYamlPatch.h"
#include "PluginSettings.h"
#include "SettingsConfiguration.h"
#include "SettingsDeployment.h"

#include <rime_api.h>

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace hare {

constexpr size_t kGeneralListPageSize = 6u;
constexpr size_t kSchemaDescriptorMaxBytes = 64u * 1024u;
constexpr int kSchemaDescriptorMaxDepth = 8;
constexpr int kSchemaDescriptorMaxScalars = 256;
constexpr size_t kSchemaDescriptorMaxItems = 32u;

enum class DescriptorSource {
  kBuiltin = 0,
  kSchema,
  kSwitch,
  kPlugin,
  kSpecialized,
};

enum class DescriptorValueType {
  kBool = 0,
  kInt,
  kEnum,
  kString,
  kSwitch,
  kPlugin,
  kAction,
};

enum class DescriptorOverrideState {
  kInherited = 0,
  kExplicit,
  kManaged,
  kUnsupported,
};

struct SettingDescriptor {
  std::string id;
  DescriptorSource source = DescriptorSource::kBuiltin;
  ConfigTarget target;
  std::string path;
  DescriptorValueType type = DescriptorValueType::kBool;

  int min_int = 0;
  int max_int = 0;
  size_t max_length = 0;
  std::vector<std::string> choices;
  std::vector<std::string> choice_labels;

  std::string label;
  std::string help;
  std::string group;
  std::vector<std::string> keywords;

  bool previewable = false;
  std::string owner = "general";  // general, appearance, schemas, plugins, cloud, import
  std::string focus_subtab;       // e.g. "style" or "skin"
  std::string focus_item;         // DOM element ID or item ID

  std::string value;
  DescriptorOverrideState override_state = DescriptorOverrideState::kInherited;
  bool writable = true;
  std::string readonly_reason;
};

struct ContributedDescriptorParseResult {
  bool found = false;
  bool ok = true;
  std::string code = "ok";  // "ok", "descriptor_invalid"
  std::filesystem::path source_path;
  std::string diagnostic;
  std::vector<SettingDescriptor> descriptors;
};

struct DescriptorCatalogSnapshot {
  bool ok = false;
  std::string code;
  std::string diagnostic;
  std::filesystem::path user_dir;
  std::string schema_id;
  std::string schema_name;

  weasel::FileHashSnapshot default_custom_snapshot;
  std::string default_custom_sha256;
  weasel::FileHashSnapshot weasel_custom_snapshot;
  std::string weasel_custom_sha256;
  weasel::FileHashSnapshot schema_custom_snapshot;
  std::string schema_custom_sha256;

  bool default_unsupported_yaml = false;
  bool weasel_unsupported_yaml = false;
  bool schema_unsupported_yaml = false;

  bool contributed_invalid = false;
  std::string contributed_diagnostic;
  std::filesystem::path contributed_source_path;

  std::vector<SettingDescriptor> descriptors;
};

struct DescriptorSearchHit {
  const SettingDescriptor* descriptor = nullptr;
  int score = 0;
};

struct GeneralValidationResult {
  bool ok = false;
  std::string code;
  std::string item_id;
  std::string normalized_value;
  std::string diagnostic;
};

using GeneralOverrideMap = std::map<std::string, std::string>;

struct GeneralApplyRequest {
  std::filesystem::path user_dir;
  std::filesystem::path shared_dir;
  ConfigTarget target;
  weasel::FileHashSnapshot expected_snapshot;
  std::string expected_sha256;
  GeneralOverrideMap overrides;  // descriptor ID -> normalized value
  std::set<std::string> removals;  // descriptor IDs to remove from patch:
};

struct GeneralApplyResult {
  ConfigTransactionCode code = ConfigTransactionCode::kDeployFailedRolledBack;
  std::string phase;
  std::string diagnostic;
  std::filesystem::path backup_dir;
  std::filesystem::path backup_file;
  weasel::FileHashSnapshot final_snapshot;
  std::string final_sha256;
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

const char* DescriptorSourceString(DescriptorSource s);
const char* DescriptorValueTypeString(DescriptorValueType t);
const char* DescriptorOverrideStateString(DescriptorOverrideState s);

// Validates a schema-contributed `hare-settings.yaml` v1 YAML document strictly
// against SPEC-STAGE9 §10.3 bounds and security rules (64 KiB, depth 8, 256
// scalars, single doc, no aliases/tags/merge keys/duplicate IDs/unsafe paths/
// protected native keys).
ContributedDescriptorParseResult ParseContributedSettingsYaml(
    std::string_view yaml_utf8,
    const std::string& expected_schema_id,
    RimeApi* rime = nullptr,
    RimeConfig* schema_config = nullptr);

// Discovers and parses `hare-settings.yaml` v1 following SPEC-STAGE9 §10.3
// exact root precedence:
// 1. <user_dir>\hare-settings\<schema_id>\hare-settings.yaml
// 2. <user_dir>\hare-settings.yaml
// 3. <shared_dir>\hare-settings\<schema_id>\hare-settings.yaml
// 4. <shared_dir>\hare-settings.yaml
ContributedDescriptorParseResult DiscoverContributedSettings(
    const std::filesystem::path& user_dir,
    const std::filesystem::path& shared_dir,
    const std::string& schema_id,
    RimeApi* rime = nullptr,
    RimeConfig* schema_config = nullptr);

// Builds the complete bounded descriptor & search catalog for the selected
// schema: built-in weasel/default descriptors, specialized navigation entries,
// current schema switches, current schema Lua occurrences, and valid
// `hare-settings.yaml` v1 contributions.
DescriptorCatalogSnapshot ReadDescriptorCatalog(
    RimeApi* rime,
    const std::filesystem::path& user_dir,
    const std::filesystem::path& shared_dir,
    const std::string& schema_id_override = {});

// Deterministic, regex-free case-insensitive search across the complete
// descriptor catalog. Ranks exact labels > label prefixes > label substrings >
// keywords/states > paths/modules > help text.
std::vector<DescriptorSearchHit> SearchSettingDescriptors(
    const std::vector<SettingDescriptor>& catalog,
    std::string_view query_utf8,
    std::string_view group_filter = {});

// Validates a typed value against a specific SettingDescriptor.
GeneralValidationResult ValidateDescriptorValue(
    const SettingDescriptor& descriptor,
    std::string_view raw_value);

// Applies descriptor changes targeting a single allowlisted ConfigTarget
// through source-preserving CustomYamlPatch + checked SettingsDeployment.
GeneralApplyResult ExecuteGeneralApplyTransaction(
    const GeneralApplyRequest& request,
    RimeApi* rime,
    const SettingsDeploymentHooks& hooks = {});

}  // namespace hare
