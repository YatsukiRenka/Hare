// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "CustomYamlPatch.h"
#include "PluginSettings.h"
#include "SettingsConfiguration.h"
#include "SettingsDeployment.h"
#include "ShortcutKeys.h"
#include "ShortcutYaml.h"
#include "SymbolSettings.h"

#include <rime_api.h>
#include <rime_levers_api.h>

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace hare {

constexpr size_t kShortcutMaxRulesPerSchema = 4096u;
constexpr size_t kShortcutMaxSourceBytes = 1024u * 1024u;
constexpr int kShortcutMaxDependencyDepth = 32;
constexpr int kShortcutMinAltSelectKeys = 1;
constexpr int kShortcutMaxAltSelectKeys = 10;

enum class ShortcutScope {
  kGlobal = 0,
  kSchema = 1,
};

enum class ShortcutCategory {
  kModes = 0,
  kCandidates = 1,
  kAscii = 2,
  kFeatures = 3,
  kEditing = 4,
  kRules = 5,
};

enum class ShortcutRuleFilter {
  kAll = 0,
  kConflicts,
  kHareManaged,
  kUserCustom,
  kInherited,
  kShadowed,
  kUnsupported,
};

enum class ShortcutCondition {
  kPredicting = 1,
  kPaging = 2,
  kHasMenu = 3,
  kComposing = 4,
  kAlways = 5,
  kUnsupported = 0,
};

const char* ShortcutConditionString(ShortcutCondition c);
ShortcutCondition ParseShortcutCondition(std::string_view s);
int ShortcutConditionPriority(ShortcutCondition c);

enum class ShortcutActionKind {
  kSend = 0,
  kSendSequence,
  kToggle,
  kSelect,
  kSetOption,
  kUnsetOption,
  kUnsupported,
};

const char* ShortcutActionKindString(ShortcutActionKind k);
ShortcutActionKind ParseShortcutActionKind(std::string_view s);

struct ShortcutAction {
  ShortcutActionKind kind = ShortcutActionKind::kUnsupported;
  std::string payload;
  std::string original_payload;
};

enum class ShortcutOrigin {
  kDefault = 0,
  kSchema,
  kHareManaged,
  kUserCustom,
  kUnresolved,
};

const char* ShortcutOriginString(ShortcutOrigin o);

enum class ShortcutPresetId {
  kPagingMinusEqual = 0,
  kPagingBrackets,
  kPagingCommaPeriod,
  kPagingTab,
  kEmacsEditing,
  kMoveByWordWithTab,
  kRotateCandidateWithTab,
};

enum class ShortcutPresetStatus {
  kOff = 0,
  kOn,
  kPartial,
  kOverridden,
};

const char* ShortcutPresetStatusString(ShortcutPresetStatus s);

enum class ShortcutGlobalImpactKind {
  kEffective = 0,
  kPartiallyEffective,
  kOverriddenLocally,
  kNotInherited,
  kProcessorUnavailable,
  kUnableToDetermine,
};

const char* ShortcutGlobalImpactKindString(ShortcutGlobalImpactKind k);

struct ShortcutRule {
  std::string id;
  ShortcutKey event;
  ShortcutCondition condition = ShortcutCondition::kUnsupported;
  ShortcutAction action;
  ShortcutOrigin origin = ShortcutOrigin::kUnresolved;
  ConfigTarget original_target{ConfigTargetKind::kDefault, ""};
  std::string source_path;
  std::string preset_origin;
  size_t source_ordinal = 0;
  size_t deployed_ordinal = 0;
  std::string semantic_fingerprint;
  size_t occurrence = 0;
  std::string pair_id;
  std::string raw_yaml;

  bool shadowed = false;
  std::string winner_rule_id;
  bool disabled_managed = false;
  bool unsupported = false;
  bool writable = true;
  bool is_opaque = false;
  std::string opaque_canonical;
  std::string readonly_reason;
  bool in_custom_append = false;
  size_t custom_item_index = 0;
};

struct ShortcutProcessorBinding {
  std::string id;
  std::string processor;  // "selector", "editor", "navigator", "chord_composer", "ascii_composer"
  std::string layout;     // "", "linear", "vertical", "vertical/linear"
  std::string config_path;
  ShortcutKey key;
  std::string action;
  ShortcutOrigin origin = ShortcutOrigin::kUnresolved;
  int processor_order = -1;
  bool overridden = false;
  bool writable = true;
  std::string readonly_reason;
};

template <typename T>
struct ShortcutSettingValue {
  std::optional<T> source_value;
  std::optional<T> deployed_value;
  std::optional<T> proposed_value;
  bool overridden = false;
  bool hare_managed = false;
  ConfigTarget target{ConfigTargetKind::kDefault, ""};
  bool writable = true;
  std::string readonly_reason;
};

struct ShortcutSpecialTrigger {
  std::string path;
  std::string key_text;
  ShortcutKey parsed_key;
  bool is_char_set = false;
  bool read_only = true;
};

struct ShortcutReadonlyExtension {
  std::string config_path;
  std::string summary;
  std::vector<std::pair<std::string, std::string>> entries;
};

enum class ShortcutSwitchRole {
  kStandard = 0,
  kConversion,
  kExtendedCharset,
  kOther,
};

ShortcutSwitchRole ClassifySchemaSwitch(const SchemaSwitchInfo& sw);

struct ShortcutMissingPresetItem {
  std::string when;
  std::string accept;
  std::string action;
  std::string payload;
};

struct ShortcutPresetState {
  ShortcutPresetId id = ShortcutPresetId::kPagingMinusEqual;
  ShortcutPresetStatus status = ShortcutPresetStatus::kOff;
  std::vector<std::string> active_rule_ids;
  std::vector<ShortcutMissingPresetItem> missing_items;
  std::vector<std::string> missing_descriptions;
  std::vector<std::string> layout_diffs;
};

struct ShortcutDocument {
  CustomDocumentSnapshot doc;
  DocumentRevision revision;
  ShortcutBindingFamilyInspection binding_family;
  ShortcutManagedMetadata metadata;
  bool source_changed = false;
  bool ownership_conflict = false;
  bool unsupported_yaml = false;
  std::string diagnostic;
};

struct ShortcutSchemaSnapshot {
  SchemaTarget target;
  bool source_verified = false;
  std::vector<std::string> import_chain;
  std::string import_preset;  // "default", named preset, or ""
  bool import_preset_suppressed = false;
  std::string source_import_preset;
  bool source_import_preset_suppressed = false;
  std::vector<ShortcutBindingItem> preset_source_bindings;
  bool has_explicit_root_patch = false;
  bool includes_custom_patch = true;
  std::string source_fingerprint;
  std::string base_bindings_fingerprint;
  bool attribution_exact = true;
  std::string attribution_diagnostic;

  std::vector<std::string> processor_order;
  bool has_key_binder = false;
  bool has_ascii_composer = false;
  bool has_selector = false;
  bool has_editor = false;
  bool has_navigator = false;
  bool has_chord_composer = false;

  std::vector<SchemaSwitchInfo> switches;
  std::vector<ShortcutRule> effective_rules;
  std::vector<ShortcutRule> local_attributed_rules;
  std::vector<ShortcutBindingItem> default_source_bindings;
  std::vector<ShortcutBindingItem> schema_local_source_bindings;
  std::map<std::string, std::string> preserved_kb_raw_fields;
  std::vector<std::string> deployed_filters;
  bool bindings_truncated = false;
  bool can_safely_materialize_local = true;
  bool can_safely_materialize_detached = true;
  std::string materialize_block_reason;

  std::vector<ShortcutProcessorBinding> selector_bindings;
  std::vector<ShortcutProcessorBinding> editor_bindings;
  std::vector<ShortcutProcessorBinding> navigator_bindings;
  std::vector<ShortcutProcessorBinding> chord_bindings;
  std::vector<ShortcutProcessorBinding> ascii_composer_bindings;

  std::map<std::string, std::string> ascii_switch_keys;
  bool has_deployed_ascii_switch_keys = false;
  std::map<std::string, std::string> deployed_ascii_switch_keys;
  std::map<std::string, std::string> source_ascii_switch_keys;
  bool has_local_ascii_switch_map = false;
  bool has_local_ascii_bindings_map = false;
  bool ascii_good_old_caps_lock = true;
  bool ascii_inline_uppercase = false;
  bool ascii_inline_keypad = false;
  std::map<std::string, std::optional<bool>> deployed_ascii_flags;
  std::map<std::string, std::optional<bool>> source_ascii_flags;
  std::map<std::string, std::map<std::string, std::string>>
      source_processor_maps;

  int page_size = 5;
  std::string source_alt_select_keys;
  ShortcutSettingValue<std::string> alternative_select_keys;
  std::vector<std::string> alternative_select_labels;

  std::vector<ShortcutSpecialTrigger> special_triggers;
  std::vector<ShortcutReadonlyExtension> readonly_extensions;
  std::vector<ShortcutPresetState> presets;
  SymbolSettingsSnapshot symbol_snapshot;
  uint64_t dependency_fingerprint = 0;
  std::string diagnostic;
};

struct ShortcutGlobalSettings {
  std::vector<std::string> switcher_hotkeys;
  std::vector<std::string> default_switcher_hotkeys;
  bool switcher_overridden = false;
  bool paging_on_scroll = false;
  bool paging_on_scroll_present = false;
  std::optional<bool> default_source_paging_on_scroll;
  bool paging_on_scroll_overridden = false;

  std::vector<ShortcutBindingItem> default_source_bindings;
  std::vector<ShortcutRule> default_effective_rules;
  std::string default_source_fingerprint;

  std::map<std::string, std::string> ascii_switch_keys;
  std::map<std::string, std::string> default_source_ascii_switch_keys;
  std::vector<ShortcutProcessorBinding> ascii_composer_bindings;
  std::map<std::string, std::map<std::string, std::string>>
      default_source_processor_maps;
  bool ascii_good_old_caps_lock = true;
  bool ascii_inline_uppercase = false;
  bool ascii_inline_keypad = false;
  std::map<std::string, std::optional<bool>> deployed_ascii_flags;
  std::map<std::string, std::optional<bool>> default_source_ascii_flags;

  std::vector<ShortcutProcessorBinding> selector_bindings;
  std::vector<ShortcutProcessorBinding> navigator_bindings;
  int page_size = 5;
  std::string alternative_select_keys;
  std::string default_source_alt_select_keys;
};

struct ShortcutSnapshot {
  bool ok = false;
  std::string code;
  std::string diagnostic;
  std::filesystem::path user_dir;
  std::filesystem::path shared_dir;

  SchemaCatalogResult catalog;
  std::string selected_schema_id;
  ShortcutGlobalSettings global;
  std::map<std::string, ShortcutSchemaSnapshot> schemas;
  std::map<ConfigTarget, ShortcutDocument> documents;
  std::vector<UnresolvedBatchInfo> unresolved_batches;
  std::vector<std::string> unresolved_batch_dirs;
  std::map<std::filesystem::path, std::string> dependency_file_sha256s;
  std::map<std::string, std::filesystem::path> resolved_source_files;
  bool default_source_verified = false;
  bool default_attribution_exact = true;
  bool default_bindings_truncated = false;
  uint64_t dependency_generation = 1;
  uint64_t combined_dependency_fingerprint = 0;
  std::vector<std::string> diagnostics;
};

enum class ShortcutMutationOp {
  kAddRule = 0,
  kOverrideRule,
  kEditRule,
  kDisableRule,
  kDeleteRule,
  kRestoreRule,
  kRestoreInheritance,
  kRebaseProjection,
  kSetPreset,
  kSetSwitcherHotkeys,
  kRestoreSwitcherHotkeys,
  kSetSymbolExpandKey,
  kSetPagingOnScroll,
  kRestorePagingOnScroll,
  kSetAlternativeSelectKeys,
  kRestoreAlternativeSelectKeys,
  kSetAsciiSwitchKey,
  kRestoreAsciiSwitchMap,
  kSetAsciiFlag,
  kRestoreAsciiFlag,
  kSetAsciiBinding,
  kRemoveAsciiBinding,
  kSetProcessorBinding,
  kRemoveProcessorBinding,
  kRestoreProcessorMap,
};

struct ShortcutMutation {
  ShortcutMutationOp op = ShortcutMutationOp::kAddRule;
  ConfigTarget target{ConfigTargetKind::kDefault, ""};
  ShortcutScope scope = ShortcutScope::kSchema;
  std::string schema_id;
  std::string rule_id;
  std::string field_key;  // switch_key name, flag name, processor path, etc.
  std::string key_text;
  std::string condition_text;
  ShortcutActionKind action_kind = ShortcutActionKind::kUnsupported;
  std::string payload;
  bool bool_value = false;
  bool include_compat_pair = false;
  bool confirm_projection = false;
  bool confirm_custom_delete = false;
  bool preserve_composer_map = true;
  bool disable_all_duplicates = false;
  std::vector<std::string> hotkeys;
  ShortcutPresetId preset_id = ShortcutPresetId::kPagingMinusEqual;
  std::string layout;  // selector/navigator layout path segment
  std::string expected_semantic_id;
  size_t expected_occurrence = 0;
  bool explicit_override_intent = false;
};

struct ShortcutDraft {
  ConfigTarget target{ConfigTargetKind::kDefault, ""};
  std::string revision_token;
  std::string draft_token;
  std::string baseline_sha256;
  std::vector<ShortcutMutation> mutations;
  std::set<std::string> changed_fields;
  uint64_t sequence = 0;
  bool dirty = false;
  bool stale = false;
};

using ShortcutDraftSet = std::map<ConfigTarget, ShortcutDraft>;

enum class ShortcutConflictSeverity {
  kInfo = 0,
  kReview,
  kError,
};

const char* ShortcutConflictSeverityString(ShortcutConflictSeverity s);

enum class ShortcutResolutionKind {
  kChangeKey = 0,
  kOverrideHere,
  kDisableInherited,
  kRestoreInherited,
  kOpenSourceSetting,
  kKeepTabWord,
  kKeepTabPaging,
  kKeepTabRotate,
  kCancel,
};

struct ShortcutResolution {
  ShortcutResolutionKind kind = ShortcutResolutionKind::kCancel;
  std::string label_key;
  std::string target_rule_id;
  std::string target_focus_id;
  ConfigTarget target{ConfigTargetKind::kDefault, ""};
  bool confirm_projection = false;
};

struct ShortcutConflict {
  std::string id;
  ShortcutConflictSeverity severity = ShortcutConflictSeverity::kInfo;
  std::string code;
  std::string schema_id;
  std::string normalized_event;
  std::string condition_text;
  std::vector<std::string> rule_ids;
  std::vector<std::string> explanation_args;
  std::string winner_code;
  std::string winner_description;
  std::string comparison_signature;
  bool is_new_or_worsened = false;
  bool is_compat_pair = false;
  std::vector<ShortcutResolution> resolutions;
};

struct ShortcutGlobalImpactEntry {
  std::string schema_id;
  std::string schema_name;
  ShortcutGlobalImpactKind kind = ShortcutGlobalImpactKind::kEffective;
  std::string detail;
};

struct ShortcutProjectionSchema {
  std::string schema_id;
  std::vector<ShortcutRule> effective_rules;
  std::vector<ShortcutProcessorBinding> selector_bindings;
  std::vector<ShortcutProcessorBinding> editor_bindings;
  std::vector<ShortcutProcessorBinding> navigator_bindings;
  std::vector<ShortcutProcessorBinding> chord_bindings;
  std::vector<ShortcutProcessorBinding> ascii_composer_bindings;
  std::map<std::string, std::string> ascii_switch_keys;
  bool ascii_good_old_caps_lock = true;
  bool ascii_inline_uppercase = false;
  bool ascii_inline_keypad = false;
  std::string alternative_select_keys;
  std::string symbol_expand_key;
  bool symbol_enabled = false;
  std::vector<ShortcutPresetState> presets;
  bool uses_projection = false;
  ShortcutManagedMode projection_mode = ShortcutManagedMode::kNone;
  bool has_local_ascii_switch_map = false;
};

struct ShortcutProjection {
  ShortcutGlobalSettings global;
  std::vector<std::string> switcher_hotkeys;
  bool paging_on_scroll = false;
  std::map<std::string, ShortcutProjectionSchema> schemas;
  std::vector<ShortcutGlobalImpactEntry> global_impacts;
  std::vector<ShortcutConflict> baseline_conflicts;
  std::vector<ShortcutConflict> conflicts;
  std::vector<ShortcutValidationResult> validations;
  bool has_error_conflict = false;
  bool has_new_error_conflict = false;
};

struct ShortcutPlanDocument {
  ConfigTarget target;
  weasel::FileHashSnapshot expected_snapshot;
  std::string expected_sha256;
  std::string original_bytes;
  std::string proposed_bytes;
  bool changed = false;
  bool requires_projection_confirm = false;
  std::string projection_summary;
  std::vector<std::string> expected_switcher_hotkeys;
  bool verify_switcher_hotkeys = false;
  bool verify_paging_on_scroll = false;
  std::optional<bool> expected_paging_on_scroll;
  std::optional<std::string> expected_symbol_expand_key;
  SymbolFilterInsertMode symbol_insert_mode =
      SymbolFilterInsertMode::kUnsupported;
  bool verify_alt_select_keys = false;
  std::optional<std::string> expected_alt_select_keys;
  std::map<std::string, std::string> expected_ascii_switch_keys;
  std::map<std::string, bool> expected_ascii_flags;
  std::map<std::string, std::optional<bool>> expected_ascii_flags_opt;
  bool verify_ascii_switch_exact = false;
  std::map<std::string, std::map<std::string, std::string>>
      expected_processor_maps;
  std::set<std::string> verify_processor_map_paths;
  std::vector<std::string> expected_symbol_filters;
  std::vector<ShortcutBindingItem> expected_bindings;
  bool verify_bindings_exact = false;
};

struct ShortcutPlan {
  bool ok = false;
  ConfigTransactionCode error_code = ConfigTransactionCode::kOk;
  std::string diagnostic;
  bool changed = false;
  bool requires_projection_confirmation = false;
  std::vector<ShortcutPlanDocument> documents;
  ShortcutProjection projection;
  std::vector<ShortcutConflict> conflicts;
};

struct ShortcutReadRequest {
  std::filesystem::path user_dir;
  std::filesystem::path shared_dir;
  std::string preferred_schema_id;
  ShortcutKeyResolver resolver;
};

struct ShortcutApplyRequest {
  std::filesystem::path user_dir;
  std::filesystem::path shared_dir;
  std::string preferred_schema_id;
  uint64_t expected_dependency_fingerprint = 0;
  std::map<ConfigTarget, weasel::FileHashSnapshot> expected_snapshots;
  std::map<ConfigTarget, std::string> expected_sha256s;
  ShortcutDraftSet drafts;
  ShortcutKeyResolver resolver;
  bool skip_unresolved_batch_check_for_test = false;
  SettingsBatchFaults batch_faults;
};

struct ShortcutApplyResult {
  ConfigTransactionCode code = ConfigTransactionCode::kDeployFailedRolledBack;
  std::string phase;
  std::string diagnostic;
  std::filesystem::path backup_dir;
  std::string batch_id;
  std::string manifest_sha256;
  std::vector<SettingsBatchTargetResult> target_results;
  std::vector<SettingsBatchRecoveryRecord> recovery_records;
  bool all_final_snapshots_match_published = true;
  bool all_final_snapshots_match_original = false;
  bool rolled_back = false;
  bool recovery_required = false;
  bool reload_pending = false;
  bool reload_failed = false;
  bool has_trusted_refresh = false;
  ShortcutSnapshot refreshed_snapshot;

  bool Succeeded() const {
    return code == ConfigTransactionCode::kOk ||
           code == ConfigTransactionCode::kUnchanged ||
           code == ConfigTransactionCode::kSavedPendingReload ||
           code == ConfigTransactionCode::kReloadFailed;
  }
};

// Reads deployed Rime configurations, source YAML attribution, switches,
// symbol state, managed metadata, and unresolved batch status without writing.
ShortcutSnapshot ReadShortcutSettings(RimeApi* rime,
                                      RimeLeversApi* levers,
                                      const ShortcutReadRequest& request);

// Validates a single proposed mutation against the snapshot and draft set.
ShortcutValidationResult ValidateShortcutMutation(
    const ShortcutSnapshot& snapshot,
    const ShortcutDraftSet& drafts,
    const ShortcutMutation& mutation,
    const ShortcutKeyResolver* resolver = nullptr);

// Validates menu/alternative_select_keys against effective page_size bounds.
ShortcutValidationResult ValidateAlternativeSelectKeys(
    std::string_view value,
    int required_page_size);

// Evaluates effective projected state for all enabled schemas and analyzes
// cross-layer conflicts relative to baseline.
ShortcutProjection ProjectShortcutDrafts(
    const ShortcutSnapshot& snapshot,
    const ShortcutDraftSet& drafts,
    const ShortcutKeyResolver* resolver = nullptr);

// Runs the unified processor-order-aware cross-layer conflict engine.
std::vector<ShortcutConflict> AnalyzeShortcutConflicts(
    const ShortcutProjection& projection,
    const ShortcutSnapshot* snapshot = nullptr);

// Builds a deterministic, lossless multi-target YAML patch plan for `drafts`.
ShortcutPlan PlanShortcutChanges(
    const ShortcutSnapshot& snapshot,
    const ShortcutDraftSet& drafts,
    RimeApi* rime = nullptr,
    const ShortcutKeyResolver* resolver = nullptr);

// Executes a checked multi-target batch transaction with combined deployment,
// readback verification, reverse rollback, and durable recovery manifest.
ShortcutApplyResult ExecuteShortcutApplyTransaction(
    const ShortcutApplyRequest& request,
    RimeApi* rime,
    RimeLeversApi* levers,
    const SettingsDeploymentHooks& hooks = {});

// Builds the canonical binding items for a built-in preset.
std::vector<ShortcutBindingItem> GetShortcutPresetBindingItems(
    ShortcutPresetId preset_id);

// Builds the canonical selector map entries for Rotate Candidate with Tab.
std::vector<std::pair<std::string, std::string>> GetRotateTabSelectorEntries();

// Returns true iff a Caps_Lock switch_key value is coerced to `clear` by librime.
bool IsCapsLockCoercedValue(std::string_view val);

// Returns true iff `val` is a valid ascii_composer/switch_key value.
bool IsValidAsciiSwitchKeyValue(std::string_view val, bool for_caps_lock);

// Returns true iff `val` is a valid action for the named processor binding map.
bool IsValidProcessorAction(std::string_view processor, std::string_view action);

}  // namespace hare
