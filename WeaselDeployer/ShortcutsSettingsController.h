// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "ConfigurationPanel.h"
#include "SettingsRime.h"
#include "SettingsRoute.h"
#include "SettingsWorker.h"
#include "ShortcutSettings.h"

#include <HareUserDirectory.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace hare {

struct ShortcutTargetStatus {
  ConfigTarget target;
  std::string filename;
  bool dirty = false;
  size_t mutation_count = 0;
  bool recovery_locked = false;
  std::wstring recovery_backup_path;
  std::string recovery_group_id;
  bool conflict_locked = false;
  std::string conflict_owner;
  bool conflict_reload_required = false;
  bool post_publish_conflict = false;
  bool source_changed = false;
  bool ownership_conflict = false;
  bool unsupported_yaml = false;
  std::string diagnostic;
};

struct ShortcutsViewState {
  bool loaded = false;
  bool loading = false;
  bool busy = false;
  bool deferred_refresh = false;
  bool dirty = false;
  uint64_t draft_sequence = 1;
  uint64_t sync_generation = 1;

  std::vector<SchemaTarget> schemas;
  ShortcutScope scope = ShortcutScope::kSchema;
  std::string selected_schema_id;
  std::string selected_schema_name;
  ShortcutCategory active_category = ShortcutCategory::kModes;
  std::string search_query;
  ShortcutRuleFilter rule_filter = ShortcutRuleFilter::kAll;
  std::string active_focus_item;

  ShortcutGlobalSettings global;
  std::vector<SchemaSwitchInfo> switches;
  SymbolSettingsSnapshot symbol_snapshot;
  std::vector<ShortcutRule> effective_rules;
  std::vector<ShortcutRule> filtered_rules;
  std::vector<ShortcutProcessorBinding> selector_bindings;
  std::vector<ShortcutProcessorBinding> editor_bindings;
  std::vector<ShortcutProcessorBinding> navigator_bindings;
  std::vector<ShortcutProcessorBinding> chord_bindings;
  std::vector<ShortcutProcessorBinding> ascii_composer_bindings;
  std::map<std::string, std::string> ascii_switch_keys;
  bool ascii_good_old_caps_lock = true;
  bool ascii_inline_uppercase = false;
  bool ascii_inline_keypad = false;
  bool has_local_ascii_switch_map = false;
  int page_size = 5;
  std::string alternative_select_keys;
  std::vector<std::string> alternative_select_labels;
  std::vector<ShortcutPresetState> presets;
  std::vector<ShortcutSpecialTrigger> special_triggers;
  std::vector<ShortcutReadonlyExtension> readonly_extensions;
  std::vector<ShortcutGlobalImpactEntry> global_impacts;

  std::vector<ShortcutConflict> conflicts;
  int error_conflict_count = 0;
  int review_conflict_count = 0;
  std::vector<std::string> switcher_hotkeys;
  bool paging_on_scroll = false;

  std::vector<ShortcutTargetStatus> target_statuses;
  std::vector<ShortcutTargetStatus> dirty_targets;
  std::vector<RecoveryGroup> active_recovery_groups;
  bool recovery_locked = false;
  std::wstring recovery_backup_path;
  bool user_dir_drifted = false;
  bool post_publish_conflict = false;
  bool requires_projection_confirmation = false;
  bool pending_projection_confirm_open = false;
  std::string pending_projection_confirm_action;
  std::string pending_projection_confirm_detail;
  bool reload_pending = false;
  bool reload_failed = false;
  bool can_apply = false;

  std::string status_level;  // "", "busy", "ok", "warn", "error", "recovery"
  std::string status_code;
  std::string diagnostic;
  std::vector<std::string> backup_paths;
};

struct ShortcutsControllerCallbacks {
  SettingsWorker* worker = nullptr;
  SettingsRime* rime = nullptr;
  ConfigurationCoordinator* coordinator = nullptr;
  UserDirectoryResolution bound_user_dir;
  std::function<UserDirectoryResolution()> resolve_live_user_dir;
  std::filesystem::path shared_dir;

  std::function<void(const ShortcutsViewState&)> on_state_changed;
  std::function<void(bool busy, const char* operation)> on_busy_changed;
  std::function<void(bool dirty)> on_dirty_changed;
  std::function<bool()> is_external_busy;
  std::function<void(const std::vector<ConfigTarget>& committed_targets)>
      on_targets_committed;
};

// Pure C++17 UI-thread controller for Shortcuts & Hotkeys.
// Manages per-target drafts, atomic multi-target coordinator locking,
// recovery-group reconciliation, deferred post-drain refresh, and zero cloud
// sync calls.
class ShortcutsSettingsController {
 public:
  explicit ShortcutsSettingsController(ShortcutsControllerCallbacks callbacks);
  ~ShortcutsSettingsController() = default;

  ShortcutsSettingsController(const ShortcutsSettingsController&) = delete;
  ShortcutsSettingsController& operator=(const ShortcutsSettingsController&) =
      delete;

  const ShortcutsViewState& State() const { return state_; }
  bool HasDirtyDraft() const { return state_.dirty; }
  bool HasDirtyTarget(const ConfigTarget& target) const;

  bool EnsureLoaded();
  bool Refresh(bool reconcile_recovery = false,
               std::optional<ConfigTarget> target = std::nullopt);
  bool ReconcileRecoveryGroup(const std::string& group_id);
  bool ReconcileRecoveryGroups(const std::vector<std::string>& group_ids);

  bool SelectSchema(const std::string& schema_id);
  bool SetScope(ShortcutScope scope);
  void SetCategory(ShortcutCategory category);
  void SetSearchQuery(const std::string& query);
  void SetRuleFilter(ShortcutRuleFilter filter);

  bool ApplyMutation(const ShortcutMutation& mutation);
  bool ApplyMutationsAtomic(const std::vector<ShortcutMutation>& mutations,
                            const std::string& pending_action_kind = {},
                            const std::string& pending_detail = {});
  bool ConfirmPendingProjection();
  void CancelPendingProjection();
  bool ApplyPreset(ShortcutPresetId preset_id,
                   bool enabled,
                   bool confirm_projection = false);
  bool ResolveConflict(const std::string& conflict_id,
                       const ShortcutResolution& resolution);
  bool RevealItemForFocus(const std::string& focus_item);

  // Asynchronous worker-backed extended Rime key validation (P2-03 core).
  // Stale completions (superseded by a newer sequence, target change, scope/
  // schema switch, cancel, or shutdown) are discarded cleanly.
  uint64_t ValidateKeyAsync(
      const std::string& key_text,
      ShortcutKeyPurpose purpose,
      const std::string& target_tag,
      std::function<void(const ShortcutKeyParseResult&)> on_complete);
  void CancelPendingKeyValidation(const std::string& target_tag = {});

  void DiscardTarget(const ConfigTarget& target);
  void DiscardDrafts();
  bool Apply();

  void RefreshLockFlags();
  void OnTargetsInvalidated(const std::vector<ConfigTarget>& targets,
                            bool preserve_dirty_drafts);
  void ScheduleDeferredRefresh();
  void FlushDeferredWork();
  bool HasDeferredWork() const { return deferred_refresh_; }
  void Shutdown();

 private:
  bool IsAnyBusy() const;
  bool CheckUserDirDrift();
  void SyncLockFlags();
  void SyncDirtyState(bool emit_callback = true);
  void RebuildProjectedState();
  void FilterRules();
  void IssueRevisionsForSnapshot(const ShortcutSnapshot& snap);
  void RegisterUnresolvedBatches(const ShortcutSnapshot& snap);
  bool AcquireTargetsForMutation(const std::vector<ConfigTarget>& targets,
                                 std::map<ConfigTarget, std::string>* out_tokens);
  void ReleaseDraftToken(const ConfigTarget& target);
  void ClearPendingProjectionState();
  ShortcutKeyResolver BuildDraftKeyResolver() const;
  void ReleaseAllDraftTokens();
  void SetStatus(const std::string& level,
                 const std::string& code,
                 const std::string& diagnostic = {});
  void EmitState();

  ShortcutsControllerCallbacks callbacks_;
  ShortcutSnapshot snapshot_;
  ShortcutDraftSet drafts_;
  std::map<ConfigTarget, std::string> target_revisions_;
  std::set<ConfigTarget> invalidated_dirty_targets_;
  std::shared_ptr<std::set<ConfigTarget>> external_dirty_targets_;

  bool deferred_refresh_ = false;
  bool last_emitted_dirty_ = false;
  uint64_t validation_seq_ = 0;
  std::map<std::string, uint64_t> active_validation_tags_;
  std::map<std::string, int> validated_keysym_to_code_;
  std::map<int, std::string> validated_code_to_keysym_;
  std::vector<ShortcutMutation> pending_projection_mutations_;
  ShortcutsViewState state_;
  std::shared_ptr<bool> alive_;
};

}  // namespace hare
