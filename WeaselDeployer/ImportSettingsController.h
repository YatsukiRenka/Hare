// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "ImportDeployment.h"
#include "SettingsRime.h"
#include "SettingsRoute.h"
#include "SettingsWorker.h"
#include "UserDataImport.h"

#include <HareUserDirectory.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace hare {

enum class ImportStage {
  kIdle = 0,
  kEmptyOrLevelDbOnly = 1,
  kPlanReview = 2,
  kProgress = 3,
  kResult = 4,
};

enum class ImportSourceSelection {
  kOfficialWeasel = 0,
  kCustomFolder = 1,
};

struct ImportCategoryStat {
  ImportCategory category = ImportCategory::kConfig;
  bool selected = true;
  size_t file_count = 0;
  uint64_t total_bytes = 0;
  size_t conflict_count = 0;
};

struct ImportDetailRow {
  std::string category;
  std::wstring relative_path;
  uint64_t size_bytes = 0;
  std::string action;  // add, replace, merge, keep_skip, identical_skip, missing_dep, invalid, excluded
  std::string reason;
};

struct ImportViewState {
  bool loaded = false;
  bool loading = false;
  bool busy = false;
  ImportStage stage = ImportStage::kIdle;

  // Directory overview
  std::filesystem::path target_dir;
  bool target_exists = false;
  bool target_explicit = false;
  std::filesystem::path weasel_source_dir;
  bool weasel_source_available = false;
  ImportSourceSelection source_kind = ImportSourceSelection::kOfficialWeasel;
  std::filesystem::path custom_source_dir;

  // Blockers
  bool drift_locked = false;
  bool shared_dir_blocked = false;
  bool unresolved_journal_blocked = false;
  std::filesystem::path unresolved_journal_dir;
  std::string blocker_code;

  // Scan options
  ImportOptions options;
  bool trust_lua_confirmed = false;
  bool details_expanded = false;

  // Active plan summary
  bool has_plan = false;
  std::filesystem::path plan_source_root;
  std::filesystem::path plan_target_root;
  std::filesystem::path plan_backup_preview;
  size_t total_selected_files = 0;
  size_t total_selected_snapshots = 0;
  uint64_t total_selected_bytes = 0;
  size_t conflict_count = 0;
  size_t replacement_count = 0;
  size_t excluded_count = 0;
  size_t invalid_count = 0;
  size_t missing_dep_count = 0;
  uint64_t required_bytes = 0;
  uint64_t available_bytes = 0;
  bool space_sufficient = true;
  bool requires_lua_trust = false;
  bool leveldb_only = false;
  bool can_commit = false;
  std::vector<ImportCategoryStat> category_stats;
  std::vector<ImportDetailRow> detail_rows;

  // Cross-tab dirty draft conflict check
  std::string dirty_draft_workspaces;
  int dirty_draft_jump_section = -1;
  int dirty_draft_jump_subview = 0;

  // Progress state
  std::string progress_phase;
  int progress_stage_index = 1;  // 1..7
  size_t progress_completed = 0;
  size_t progress_total = 0;
  bool progress_cancellable = true;
  bool cancel_requested = false;

  // Result state
  ImportResultStatus result_status = ImportResultStatus::kOk;
  std::string result_code;
  std::string failure_phase;
  bool result_ok = false;
  size_t files_published = 0;
  size_t files_skipped = 0;
  size_t files_backed_up = 0;
  size_t dicts_restored = 0;
  size_t dicts_failed = 0;
  size_t dicts_unattempted = 0;
  std::filesystem::path backup_dir;
  std::filesystem::path journal_path;
  bool recovery_required = false;
  bool reload_pending = false;
  bool cleanup_pending = false;
  std::vector<std::filesystem::path> affected_paths;

  std::string status_level;  // "", "busy", "ok", "warn", "error", "recovery"
  std::string status_code;
};

struct ImportCommittedSummary {
  bool touched_config_or_lua = false;
  bool touched_dicts_or_snapshots = false;
  bool touched_skins = false;
};

struct ImportControllerCallbacks {
  SettingsWorker* worker = nullptr;
  SettingsRime* rime = nullptr;
  UserDirectoryResolution bound_user_dir;
  std::function<UserDirectoryResolution()> resolve_live_user_dir;
  std::function<UserDirectoryResolution()> resolve_weasel_source_dir;
  std::filesystem::path shared_dir;
  std::function<bool()> notify_ui;

  // Unified deduplicated dirty check across ALL 7 workspaces.
  std::function<std::string()> check_dirty_workspaces;
  std::function<void()> before_import_commit;
  std::function<void(const ImportCommittedSummary&)> on_import_committed;

  std::function<void(const ImportViewState&)> on_state_changed;
  std::function<void(bool busy, const char* operation)> on_busy_changed;
  std::function<bool()> is_external_busy;
  std::optional<uint64_t> available_bytes_override_for_test;
};

// Pure C++17 UI-thread controller implementing the 5-stage Local Data Import
// workflow directly over ScanImport and SettingsRime::Import (zero cloud sync).
class ImportSettingsController {
 public:
  explicit ImportSettingsController(ImportControllerCallbacks callbacks);
  ~ImportSettingsController() = default;

  ImportSettingsController(const ImportSettingsController&) = delete;
  ImportSettingsController& operator=(const ImportSettingsController&) =
      delete;

  const ImportViewState& State() const { return state_; }
  bool HasActivePlan() const { return active_plan_.has_value(); }
  bool IsOperationActive() const { return operation_active_; }
  bool RequiresPostCompletionAttention() const;
  bool CanStartCommit() const;

  bool EnsureLoaded();
  bool RefreshInfo();
  void SetNotifyUi(std::function<bool()> notify_ui);
  void SelectSourceKind(ImportSourceSelection kind);
  void SetCustomFolder(const std::filesystem::path& folder);
  void ToggleCategory(ImportCategory category, bool enabled);
  void SetConflictPolicy(ConflictPolicy policy);
  void SetTrustLuaConfirmed(bool confirmed);
  void ToggleDetailsExpanded();
  void RefreshDirtyConflictBanner();

  bool Scan();
  bool Commit();
  void CancelActiveOperation();
  void CancelActiveForShutdown();
  void ReturnToOverview();

  bool HasPendingProgress() const;
  void FlushProgress();
  bool HasDeferredWork() const { return deferred_post_commit_; }
  void FlushDeferredWork();
  void Shutdown();

 private:
  bool IsAnyBusy() const;
  bool CheckLiveUserDirDrift();
  void InvalidateActivePlan();
  void PopulateCategoryStats(const ImportPlan* plan);
  void RebuildDetailRows(const ImportPlan& plan);
  void UpdateDirtyConflictState();
  void EmitState();
  static int PhaseToStageIndex(const std::string& phase);
  static std::string CategoryKey(ImportCategory cat);
  static std::string MapScanErrorCode(ImportScanStatus st);
  static std::string MapResultCode(const ImportResult& res,
                                   size_t skipped_files);
  static std::string MapReasonKey(const std::string& reason);
  static bool IsDirectoryAccessibleNoReparse(const std::filesystem::path& dir);

  ImportControllerCallbacks callbacks_;
  ImportViewState state_;
  std::shared_ptr<bool> alive_;
  std::optional<ImportPlan> active_plan_;

  std::shared_ptr<std::atomic<bool>> active_cancel_;
  bool operation_active_ = false;
  std::string active_op_id_;
  std::string progress_op_id_;

  mutable std::mutex progress_mu_;
  bool has_pending_progress_ = false;
  bool progress_wakeup_pending_ = false;
  std::string pending_progress_op_id_;
  TransactionProgress pending_progress_;

  bool deferred_post_commit_ = false;
  ImportCommittedSummary pending_committed_summary_;
};

}  // namespace hare
