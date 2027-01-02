// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "AdvancedSettings.h"
#include "ConfigurationPanel.h"
#include "SettingsDescriptors.h"
#include "SettingsRime.h"
#include "SettingsRoute.h"
#include "SettingsWorker.h"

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

enum class PendingAdvancedGuardKind {
  kNone = 0,
  kSwitchTarget,
  kReload,
};

struct GeneralNavTarget {
  int section = static_cast<int>(SettingsSection::kGeneral);
  int subview = static_cast<int>(SettingsSubview::kNone);
  std::string target_schema_id;
  std::string focus_item;
};

enum class AdvancedApplyOutcome {
  kSubmitted = 0,
  kAwaitingConfirmation,
  kRejectedOrFailed,
};

// Maps a descriptor's owner/subtab/focus_item metadata to a native route.
GeneralNavTarget ResolveDescriptorNavigation(const SettingDescriptor& desc);

struct GeneralViewState {
  // --- Common & Search ---
  bool loaded = false;
  bool loading = false;
  bool busy = false;
  std::string schema_id;
  std::string schema_name;
  std::string search_query;
  std::string active_group = "all";  // all, status, behavior, render, schema, appearance, schemas_plugins

  bool contributed_invalid = false;
  std::string contributed_diagnostic;
  std::filesystem::path contributed_source_path;

  std::vector<SettingDescriptor> catalog;
  std::vector<size_t> filtered_indices;

  bool general_dirty = false;
  bool has_general_draft_target = false;
  ConfigTarget general_draft_target;
  GeneralOverrideMap general_overrides;
  std::set<std::string> general_removals;
  std::map<std::string, std::string> field_errors;

  std::map<ConfigTarget, std::wstring> target_recovery_backups;
  bool recovery_locked = false;
  std::optional<ConfigTarget> recovery_target;
  std::wstring recovery_backup_path;
  bool drift_locked = false;
  bool conflict_locked = false;
  std::string conflict_owner;
  std::string conflict_target_filename;
  bool conflict_reload_required = false;
  bool post_publish_conflict = false;
  bool reload_pending = false;
  bool reload_failed = false;

  std::string status_level;  // "", "busy", "ok", "warn", "error", "recovery"
  std::string status_code;
  std::string status_diagnostic;
  uint64_t sync_generation = 1;

  // --- Direct Bounded Advanced YAML Editor ---
  bool adv_loaded = false;
  bool adv_loading = false;
  ConfigTarget adv_target{ConfigTargetKind::kWeasel, ""};
  std::string adv_filename = "weasel.custom.yaml";
  std::string adv_original_text;
  std::string adv_text;
  uint64_t adv_text_sync_gen = 1;
  uint64_t adv_actual_file_size = 0;
  size_t adv_line_count = 1;
  bool adv_has_bom = false;
  std::string adv_eol = "\r\n";  // "\r\n", "\n", "mixed"
  bool adv_oversized_readonly = false;
  bool adv_has_managed_regions = false;
  bool adv_doc_editable = true;
  std::string adv_readonly_diagnostic;
  weasel::FileHashState adv_file_state = weasel::FileHashState::kAbsent;
  bool adv_editable = false;
  bool adv_dirty = false;

  bool adv_recovery_locked = false;
  std::wstring adv_recovery_backup_path;
  bool adv_conflict_locked = false;
  std::string adv_conflict_owner;
  bool adv_conflict_reload_required = false;
  bool adv_post_publish_conflict = false;
  bool adv_drift_locked = false;

  bool adv_validating = false;
  bool adv_has_validation = false;
  bool adv_validation_ok = false;
  size_t adv_error_line = 0;
  size_t adv_error_column = 0;
  std::string adv_error_diagnostic;

  bool adv_confirm_mixed_eol = false;
  bool adv_empty_confirm_open = false;
  PendingAdvancedGuardKind adv_pending_guard =
      PendingAdvancedGuardKind::kNone;
  ConfigTarget adv_pending_target{ConfigTargetKind::kWeasel, ""};
  bool adv_reload_pending = false;
  bool adv_reload_failed = false;

  std::string adv_status_level;  // "", "busy", "ok", "warn", "error", "recovery"
  std::string adv_status_code;
  std::string adv_status_diagnostic;
};

struct GeneralControllerCallbacks {
  SettingsWorker* worker = nullptr;
  SettingsRime* rime = nullptr;
  ConfigurationCoordinator* coordinator = nullptr;
  UserDirectoryResolution bound_user_dir;
  std::function<UserDirectoryResolution()> resolve_live_user_dir;
  std::filesystem::path shared_dir;

  std::function<void(const GeneralViewState&)> on_state_changed;
  std::function<void(bool busy, const char* operation)> on_busy_changed;
  std::function<void(bool dirty)> on_dirty_changed;
  std::function<bool()> is_external_busy;
  std::function<void(const ConfigTarget& target)> on_config_committed;
};

// Pure C++17 UI-thread controller unifying General Settings (Common & Search)
// and Direct Bounded Advanced YAML Editor (no Base64URL chunks).
class GeneralSettingsController {
 public:
  explicit GeneralSettingsController(GeneralControllerCallbacks callbacks);
  ~GeneralSettingsController() = default;

  GeneralSettingsController(const GeneralSettingsController&) = delete;
  GeneralSettingsController& operator=(const GeneralSettingsController&) =
      delete;

  const GeneralViewState& State() const { return state_; }
  bool HasDirtyGeneralDraft() const { return state_.general_dirty; }
  bool HasDirtyAdvancedDraft() const { return state_.adv_dirty; }
  bool HasDirtyDraft() const {
    return state_.general_dirty || state_.adv_dirty;
  }

  // --- Common & Search ---
  bool EnsureLoaded();
  bool Refresh(bool reconcile_recovery = false,
               std::optional<ConfigTarget> reconcile_target = std::nullopt);
  void SetSearchQuery(const std::string& query_utf8);
  void SetGroupFilter(const std::string& group_key);
  bool SetDescriptorValue(const std::string& item_id,
                          const std::string& raw_value);
  bool ResetDescriptorToInherited(const std::string& item_id);
  void DiscardGeneralDraft();
  bool ApplyGeneral();

  // --- Direct Bounded Advanced YAML Editor ---
  bool EnsureAdvancedLoaded();
  bool RequestSelectAdvancedTarget(const ConfigTarget& target);
  bool RequestReloadAdvanced(bool reconcile_recovery = false);
  bool ConfirmAdvancedGuardSaveAndContinue();
  bool ConfirmAdvancedGuardDiscardAndContinue();
  void CancelAdvancedGuard();
  bool SetAdvancedText(const std::string& utf8_text);
  void SetAdvancedConfirmMixedEol(bool confirmed);
  void CancelAdvancedEmptyConfirm();
  bool ValidateAdvanced();
  AdvancedApplyOutcome ApplyAdvancedWithOutcome(bool confirm_empty = false);
  bool ApplyAdvanced(bool confirm_empty = false);

  // --- Session Lifecycle ---
  void RefreshLockFlags();
  void OnTargetsInvalidated(std::optional<ConfigTarget> mutated_target,
                            bool preserve_dirty_drafts);
  void ScheduleDeferredGeneralRefresh();
  void ScheduleDeferredAdvancedRefresh();
  bool HasDeferredWork() const;
  void FlushDeferredWork();
  void Shutdown();

 private:
  bool IsAnyBusy() const;
  bool CheckLiveUserDirDrift(bool for_advanced);
  void NotifyDirtyChanged();
  void EmitState();
  void RebuildFilteredIndices();
  const SettingDescriptor* FindDescriptor(const std::string& item_id) const;
  bool EnsureGeneralDraftLock(const ConfigTarget& target);
  void ReleaseGeneralDraftLock();
  bool EnsureAdvancedDraftLock();
  void ReleaseAdvancedDraftLock();
  bool OpenAdvancedTargetInternal(const ConfigTarget& target,
                                  bool reconcile_recovery);
  void UpdateAdvancedLockFlags();
  void UpdateGeneralLockFlags();
  static size_t CountLines(std::string_view text);
  static bool IsWhitespaceOnly(std::string_view text);
  static std::string GroupKeyToChineseLabel(const std::string& key);

  GeneralControllerCallbacks callbacks_;
  GeneralViewState state_;
  std::shared_ptr<bool> alive_;

  std::map<ConfigTarget, std::string> target_revisions_;
  std::string general_draft_token_;
  std::string general_draft_revision_;
  uint64_t general_draft_rev_num_ = 1;

  std::string adv_doc_revision_;
  std::string adv_draft_token_;
  std::string adv_original_eol_ = "\r\n";
  uint64_t adv_edit_generation_ = 1;
  uint64_t adv_draft_rev_num_ = 1;
  uint64_t adv_load_generation_ = 0;
  std::optional<ConfigTarget> adv_loading_target_;

  PendingAdvancedGuardKind pending_post_save_guard_ =
      PendingAdvancedGuardKind::kNone;
  ConfigTarget pending_post_save_target_{ConfigTargetKind::kWeasel, ""};
  bool deferred_post_save_guard_ = false;
  bool deferred_refresh_general_ = false;
  bool deferred_refresh_advanced_ = false;
};

}  // namespace hare
