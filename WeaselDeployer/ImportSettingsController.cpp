// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "ImportSettingsController.h"

#include <windows.h>

#include <algorithm>
#include <utility>

namespace hare {

namespace {

constexpr ImportCategory kOrderedCategories[] = {
    ImportCategory::kConfig,    ImportCategory::kDicts,
    ImportCategory::kOpenCC,    ImportCategory::kSkins,
    ImportCategory::kSnapshots, ImportCategory::kLua,
    ImportCategory::kGram,
};

void ResolveDirtyJumpTarget(const std::string& workspaces,
                            int* out_section,
                            int* out_subview) {
  if (!out_section || !out_subview)
    return;
  *out_section = -1;
  *out_subview = 0;
  if (workspaces.empty())
    return;
  if (workspaces.find("cloud") != std::string::npos) {
    *out_section = static_cast<int>(SettingsSection::kCloudSync);
    *out_subview = static_cast<int>(SettingsSubview::kNone);
    return;
  }
  if (workspaces.find("skins") != std::string::npos) {
    *out_section = static_cast<int>(SettingsSection::kAppearance);
    *out_subview = static_cast<int>(SettingsSubview::kAppearanceSkinsCatalog);
    return;
  }
  if (workspaces.find("appearance") != std::string::npos) {
    *out_section = static_cast<int>(SettingsSection::kAppearance);
    *out_subview = static_cast<int>(SettingsSubview::kNone);
    return;
  }
  if (workspaces.find("schemas") != std::string::npos) {
    *out_section = static_cast<int>(SettingsSection::kSchemas);
    *out_subview = static_cast<int>(SettingsSubview::kNone);
    return;
  }
  if (workspaces.find("plugins") != std::string::npos ||
      workspaces.find("symbols") != std::string::npos) {
    *out_section = static_cast<int>(SettingsSection::kPlugins);
    *out_subview = static_cast<int>(SettingsSubview::kNone);
    return;
  }
  if (workspaces.find("shortcuts") != std::string::npos) {
    *out_section = static_cast<int>(SettingsSection::kShortcuts);
    *out_subview = static_cast<int>(SettingsSubview::kNone);
    return;
  }
  if (workspaces.find("advanced") != std::string::npos) {
    *out_section = static_cast<int>(SettingsSection::kGeneral);
    *out_subview = static_cast<int>(SettingsSubview::kGeneralAdvanced);
    return;
  }
  if (workspaces.find("general") != std::string::npos) {
    *out_section = static_cast<int>(SettingsSection::kGeneral);
    *out_subview = static_cast<int>(SettingsSubview::kNone);
    return;
  }
  *out_section = static_cast<int>(SettingsSection::kAppearance);
  *out_subview = static_cast<int>(SettingsSubview::kNone);
}

}  // namespace

ImportSettingsController::ImportSettingsController(
    ImportControllerCallbacks callbacks)
    : callbacks_(std::move(callbacks)), alive_(std::make_shared<bool>(true)) {
  if (callbacks_.bound_user_dir.ok()) {
    state_.target_dir = callbacks_.bound_user_dir.path;
    state_.target_explicit =
        (callbacks_.bound_user_dir.origin == UserDirectoryOrigin::kExplicit);
  }
  PopulateCategoryStats(nullptr);
}

bool ImportSettingsController::IsDirectoryAccessibleNoReparse(
    const std::filesystem::path& dir) {
  if (dir.empty())
    return false;
  const DWORD attrs = ::GetFileAttributesW(dir.c_str());
  return attrs != INVALID_FILE_ATTRIBUTES &&
         (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
         (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

std::string ImportSettingsController::CategoryKey(ImportCategory cat) {
  switch (cat) {
    case ImportCategory::kConfig:
      return "config";
    case ImportCategory::kDicts:
      return "dicts";
    case ImportCategory::kOpenCC:
      return "opencc";
    case ImportCategory::kSkins:
      return "skins";
    case ImportCategory::kSnapshots:
      return "snapshots";
    case ImportCategory::kLua:
      return "lua";
    case ImportCategory::kGram:
      return "gram";
  }
  return "config";
}

int ImportSettingsController::PhaseToStageIndex(const std::string& phase) {
  if (phase == "scanning")
    return 1;
  if (phase == "staging")
    return 2;
  if (phase == "backup")
    return 3;
  if (phase == "publishing")
    return 4;
  if (phase == "deployment" || phase == "deploying")
    return 5;
  if (phase == "dictionaries" || phase == "restoring_dicts")
    return 6;
  if (phase == "reloading")
    return 7;
  return 2;
}

std::string ImportSettingsController::MapScanErrorCode(ImportScanStatus st) {
  switch (st) {
    case ImportScanStatus::kOk:
      return "";
    case ImportScanStatus::kSourceUnavailable:
      return "import_source_unavailable";
    case ImportScanStatus::kSourceUnsafe:
      return "import_source_unsafe";
    case ImportScanStatus::kTargetUnavailable:
    case ImportScanStatus::kTargetUnsafe:
      return "import_target_error";
    case ImportScanStatus::kTargetSharesWeaselDir:
      return "import_shared_dir";
    case ImportScanStatus::kRootsOverlap:
      return "import_source_overlap";
    case ImportScanStatus::kUnsupportedVolume:
      return "import_volume_unsupported";
    case ImportScanStatus::kCancelled:
      return "import_cancelled";
    case ImportScanStatus::kLimitExceeded:
      return "import_source_limit_exceeded";
    case ImportScanStatus::kEnumerationError:
    default:
      return "import_source_unavailable";
  }
}

std::string ImportSettingsController::MapResultCode(const ImportResult& res,
                                                    size_t skipped_files) {
  switch (res.status) {
    case ImportResultStatus::kOk:
      if (res.reload_pending)
        return "import_ok_reload_pending";
      if (skipped_files > 0)
        return "import_ok_with_skipped";
      return "import_ok";
    case ImportResultStatus::kCancelled:
      return "import_cancelled";
    case ImportResultStatus::kBusy:
      return "import_busy";
    case ImportResultStatus::kServerUnreachable:
      return "import_server_unreachable";
    case ImportResultStatus::kUnresolvedJournal:
      return "import_unresolved_journal";
    case ImportResultStatus::kSyncDirConflict:
      return "import_target_error";
    case ImportResultStatus::kInsufficientSpace:
      return "import_space_insufficient";
    case ImportResultStatus::kPreconditionFailed:
      if (res.failure_phase == "installation_identity")
        return "import_invalid_installation";
      if (res.error_detail == "user_dir_changed")
        return "import_target_changed";
      if (res.error_detail == "source_root_changed" ||
          res.error_detail == "target_root_changed" ||
          res.error_detail == "source_file_hash_changed" ||
          res.error_detail == "source_file_identity_changed" ||
          res.error_detail == "target_modified_before_backup") {
        return "import_plan_expired";
      }
      return "import_rolled_back";
    case ImportResultStatus::kRolledBack:
      if (res.failure_phase == "deployment" ||
          res.failure_phase == "installation_update") {
        return "import_deploy_failed";
      }
      return "import_rolled_back";
    case ImportResultStatus::kPartialDictionaryImport:
      return "partial_dictionary_import";
    case ImportResultStatus::kRecoveryRequired:
    default:
      return "recovery_required";
  }
}

std::string ImportSettingsController::MapReasonKey(const std::string& reason) {
  if (reason == "excluded_raw_userdb_dir" ||
      reason == "excluded_raw_database_file") {
    return "raw_userdb";
  }
  if (reason == "excluded_machine_or_distribution_file")
    return "machine_state";
  if (reason == "excluded_backup_or_temp")
    return "temp_or_backup";
  if (reason == "reparse_point" || reason == "multi_link")
    return "reparse_point";
  if (reason == "empty_placeholder")
    return "empty_placeholder";
  if (reason == "invalid_yaml")
    return "invalid_yaml";
  if (reason == "invalid_snapshot")
    return "invalid_snapshot";
  if (reason == "invalid_skin")
    return "invalid_skin";
  if (reason == "replacer_snapshot")
    return "replacer_excluded";
  if (reason == "hard_excluded")
    return "compiled_build";
  if (reason == "unrecognized_type" || reason == "unrecognized_dir" ||
      reason == "unreferenced_yaml") {
    return "unsupported_type";
  }
  return reason;
}

bool ImportSettingsController::IsAnyBusy() const {
  return state_.busy || state_.loading || operation_active_ ||
         (callbacks_.is_external_busy && callbacks_.is_external_busy()) ||
         (callbacks_.worker && callbacks_.worker->IsBusy());
}

bool ImportSettingsController::CheckLiveUserDirDrift() {
  if (!callbacks_.resolve_live_user_dir)
    return false;
  const UserDirectoryResolution live = callbacks_.resolve_live_user_dir();
  const bool drifted =
      !callbacks_.bound_user_dir.ok() || !live.ok() ||
      !PathsEqualOrdinal(live.path, callbacks_.bound_user_dir.path);
  if (drifted) {
    InvalidateActivePlan();
    state_.drift_locked = true;
    state_.status_level = "error";
    state_.status_code = "import_target_changed";
    EmitState();
  }
  return drifted;
}

void ImportSettingsController::PopulateCategoryStats(const ImportPlan* plan) {
  state_.category_stats.clear();
  for (ImportCategory cat : kOrderedCategories) {
    ImportCategoryStat st;
    st.category = cat;
    switch (cat) {
      case ImportCategory::kConfig:
        st.selected = state_.options.include_config;
        break;
      case ImportCategory::kDicts:
        st.selected = state_.options.include_dicts;
        break;
      case ImportCategory::kOpenCC:
        st.selected = state_.options.include_opencc;
        break;
      case ImportCategory::kSkins:
        st.selected = state_.options.include_skins;
        break;
      case ImportCategory::kSnapshots:
        st.selected = state_.options.include_snapshots;
        break;
      case ImportCategory::kLua:
        st.selected = state_.options.include_lua;
        break;
      case ImportCategory::kGram:
        st.selected = state_.options.include_gram;
        break;
    }
    if (plan) {
      const auto it = plan->category_summary.find(cat);
      if (it != plan->category_summary.end()) {
        st.file_count = it->second.file_count;
        st.total_bytes = it->second.total_bytes;
        st.conflict_count = it->second.conflict_count;
      }
    }
    state_.category_stats.push_back(st);
  }
}

void ImportSettingsController::RebuildDetailRows(const ImportPlan& plan) {
  state_.detail_rows.clear();
  for (const auto& f : plan.files) {
    ImportDetailRow row;
    row.category = CategoryKey(f.category);
    row.relative_path = f.relative_path;
    row.size_bytes = f.size_bytes;
    if (f.will_skip) {
      if (f.target_state == DestinationFileState::kPresentIdentical) {
        row.action = "identical_skip";
      } else if (f.is_empty_placeholder) {
        row.action = "keep_skip";
        row.reason = "empty_placeholder";
      } else {
        row.action = "keep_skip";
      }
    } else if (f.will_replace) {
      row.action = "replace";
    } else {
      row.action = "add";
    }
    state_.detail_rows.push_back(std::move(row));
  }
  for (const auto& s : plan.snapshots) {
    ImportDetailRow row;
    row.category = "snapshots";
    row.relative_path = s.relative_path;
    row.size_bytes = s.size_bytes;
    row.action = "merge";
    state_.detail_rows.push_back(std::move(row));
  }
  for (const auto& dep : plan.missing_dependencies) {
    ImportDetailRow row;
    row.category = "config";
    row.relative_path = dep;
    row.size_bytes = 0;
    row.action = "missing_dep";
    state_.detail_rows.push_back(std::move(row));
  }
  for (const auto& inv : plan.invalid_items) {
    ImportDetailRow row;
    row.category = "invalid";
    row.relative_path = inv.relative_path;
    row.size_bytes = 0;
    row.action = "invalid";
    row.reason = MapReasonKey(inv.reason);
    state_.detail_rows.push_back(std::move(row));
  }
  for (const auto& ex : plan.excluded) {
    if (ex.reason == "identical" || ex.reason == "conflict_keep" ||
        ex.reason == "empty_placeholder") {
      continue;
    }
    ImportDetailRow row;
    row.category = "excluded";
    row.relative_path = ex.relative_path;
    row.size_bytes = 0;
    row.action = "excluded";
    row.reason = MapReasonKey(ex.reason);
    state_.detail_rows.push_back(std::move(row));
  }
}

void ImportSettingsController::InvalidateActivePlan() {
  active_plan_.reset();
  state_.has_plan = false;
  state_.plan_source_root.clear();
  state_.plan_target_root.clear();
  state_.plan_backup_preview.clear();
  state_.total_selected_files = 0;
  state_.total_selected_snapshots = 0;
  state_.total_selected_bytes = 0;
  state_.conflict_count = 0;
  state_.replacement_count = 0;
  state_.excluded_count = 0;
  state_.invalid_count = 0;
  state_.missing_dep_count = 0;
  state_.required_bytes = 0;
  state_.available_bytes = 0;
  state_.space_sufficient = true;
  state_.requires_lua_trust = false;
  state_.leveldb_only = false;
  state_.can_commit = false;
  state_.trust_lua_confirmed = false;
  state_.details_expanded = false;
  state_.detail_rows.clear();
  state_.dirty_draft_workspaces.clear();
  state_.dirty_draft_jump_section = -1;
  state_.dirty_draft_jump_subview = 0;
  PopulateCategoryStats(nullptr);
}

void ImportSettingsController::UpdateDirtyConflictState() {
  state_.dirty_draft_workspaces.clear();
  state_.dirty_draft_jump_section = -1;
  state_.dirty_draft_jump_subview = 0;
  // R-P1-4: Check ALL 7 workspaces unconditionally across Scan, Confirm, and Execute.
  if (callbacks_.check_dirty_workspaces) {
    state_.dirty_draft_workspaces = callbacks_.check_dirty_workspaces();
  }
  ResolveDirtyJumpTarget(state_.dirty_draft_workspaces,
                         &state_.dirty_draft_jump_section,
                         &state_.dirty_draft_jump_subview);
}

bool ImportSettingsController::CanStartCommit() const {
  if (!active_plan_.has_value() || state_.stage != ImportStage::kPlanReview)
    return false;
  if (state_.busy || state_.loading || operation_active_)
    return false;
  if (state_.drift_locked || state_.shared_dir_blocked ||
      state_.unresolved_journal_blocked) {
    return false;
  }
  if (!active_plan_->can_commit || active_plan_->has_insufficient_space)
    return false;
  if ((active_plan_->lua_trust_required || active_plan_->options.include_lua) &&
      !state_.trust_lua_confirmed) {
    return false;
  }
  if (!state_.dirty_draft_workspaces.empty())
    return false;
  return true;
}

void ImportSettingsController::EmitState() {
  if (callbacks_.on_state_changed) {
    callbacks_.on_state_changed(state_);
  }
}

bool ImportSettingsController::EnsureLoaded() {
  if (state_.loaded || state_.loading)
    return true;
  return RefreshInfo();
}

void ImportSettingsController::SetNotifyUi(std::function<bool()> notify_ui) {
  callbacks_.notify_ui = std::move(notify_ui);
}

bool ImportSettingsController::RefreshInfo() {
  if (IsAnyBusy() || !callbacks_.worker) {
    if (!state_.loaded) {
      state_.status_level = "error";
      state_.status_code = "import_busy";
      EmitState();
    }
    return false;
  }

  state_.loading = true;
  EmitState();

  struct InfoResult {
    UserDirectoryResolution target;
    UserDirectoryResolution live_target;
    UserDirectoryResolution weasel;
    bool target_exists = false;
    bool weasel_available = false;
    bool shared = false;
    bool unresolved = false;
    std::filesystem::path unresolved_dir;
    bool drifted = false;
  };
  auto info = std::make_shared<InfoResult>();
  const UserDirectoryResolution bound = callbacks_.bound_user_dir;
  auto resolve_live = callbacks_.resolve_live_user_dir;
  auto resolve_weasel = callbacks_.resolve_weasel_source_dir;
  std::weak_ptr<bool> weak_alive = alive_;

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSettingsIo,
      [bound, resolve_live, resolve_weasel, info]() {
        info->target = bound;
        info->live_target = resolve_live ? resolve_live() : bound;
        info->weasel = resolve_weasel ? resolve_weasel()
                                      : ResolveWeaselImportSource();
        info->drifted = !bound.ok() || !info->live_target.ok() ||
                        !PathsEqualOrdinal(info->live_target.path, bound.path);
        if (bound.ok()) {
          info->target_exists = IsDirectoryAccessibleNoReparse(bound.path);
          if (info->weasel.ok() &&
              PathsOverlapOrdinal(bound.path, info->weasel.path)) {
            info->shared = true;
          }
          if (info->target_exists) {
            const UnresolvedJournalScanResult jscan =
                InspectUnresolvedImportJournals(bound.path);
            if (jscan.BlocksCommit()) {
              info->unresolved = true;
              info->unresolved_dir = !jscan.journals.empty()
                                         ? jscan.journals.front().parent_path()
                                         : (bound.path / L".hare-import");
            }
          }
        }
        info->weasel_available =
            info->weasel.ok() &&
            IsDirectoryAccessibleNoReparse(info->weasel.path);
      },
      [this, weak_alive, info](bool work_ok) {
        if (weak_alive.expired())
          return;
        state_.loading = false;
        state_.loaded = true;
        if (!work_ok) {
          state_.status_level = "error";
          state_.status_code = "import_target_error";
          EmitState();
          return;
        }
        if (info->target.ok()) {
          state_.target_dir = info->target.path;
          state_.target_explicit =
              (info->target.origin == UserDirectoryOrigin::kExplicit);
        }
        state_.target_exists = info->target_exists;
        state_.weasel_source_dir =
            info->weasel.ok() ? info->weasel.path : std::filesystem::path();
        state_.weasel_source_available = info->weasel_available;
        state_.drift_locked = info->drifted;
        state_.shared_dir_blocked = info->shared;
        state_.unresolved_journal_blocked = info->unresolved;
        state_.unresolved_journal_dir = info->unresolved_dir;

        if (info->drifted) {
          state_.blocker_code = "import_target_changed";
          InvalidateActivePlan();
        } else if (info->shared) {
          state_.blocker_code = "import_shared_dir";
        } else if (info->unresolved) {
          state_.blocker_code = "import_unresolved_journal";
        } else {
          state_.blocker_code.clear();
        }
        UpdateDirtyConflictState();
        EmitState();
      },
      /*exclusive=*/false);

  if (submitted != SettingsSubmitResult::kAccepted) {
    state_.loading = false;
    EmitState();
    return false;
  }
  return true;
}

void ImportSettingsController::SelectSourceKind(ImportSourceSelection kind) {
  if (IsAnyBusy())
    return;
  if (state_.source_kind == kind)
    return;
  state_.source_kind = kind;
  InvalidateActivePlan();
  state_.stage = ImportStage::kIdle;
  state_.status_level.clear();
  state_.status_code.clear();
  EmitState();
}

void ImportSettingsController::SetCustomFolder(
    const std::filesystem::path& folder) {
  if (IsAnyBusy() || folder.empty())
    return;
  state_.source_kind = ImportSourceSelection::kCustomFolder;
  state_.custom_source_dir = folder;
  InvalidateActivePlan();
  state_.stage = ImportStage::kIdle;
  state_.status_level.clear();
  state_.status_code.clear();
  EmitState();
}

void ImportSettingsController::ToggleCategory(ImportCategory category,
                                              bool enabled) {
  if (IsAnyBusy())
    return;
  switch (category) {
    case ImportCategory::kConfig:
      state_.options.include_config = enabled;
      break;
    case ImportCategory::kDicts:
      state_.options.include_dicts = enabled;
      break;
    case ImportCategory::kOpenCC:
      state_.options.include_opencc = enabled;
      break;
    case ImportCategory::kSkins:
      state_.options.include_skins = enabled;
      break;
    case ImportCategory::kSnapshots:
      state_.options.include_snapshots = enabled;
      break;
    case ImportCategory::kLua:
      state_.options.include_lua = enabled;
      break;
    case ImportCategory::kGram:
      state_.options.include_gram = enabled;
      break;
  }
  const bool was_review = (state_.stage == ImportStage::kPlanReview ||
                           state_.stage == ImportStage::kEmptyOrLevelDbOnly);
  InvalidateActivePlan();
  if (was_review) {
    Scan();
    return;
  }
  EmitState();
}

void ImportSettingsController::SetConflictPolicy(ConflictPolicy policy) {
  if (IsAnyBusy() || state_.options.conflict_policy == policy)
    return;
  state_.options.conflict_policy = policy;
  const bool was_review = (state_.stage == ImportStage::kPlanReview ||
                           state_.stage == ImportStage::kEmptyOrLevelDbOnly);
  InvalidateActivePlan();
  if (was_review) {
    Scan();
    return;
  }
  EmitState();
}

void ImportSettingsController::SetTrustLuaConfirmed(bool confirmed) {
  if (state_.trust_lua_confirmed == confirmed)
    return;
  state_.trust_lua_confirmed = confirmed;
  EmitState();
}

void ImportSettingsController::ToggleDetailsExpanded() {
  state_.details_expanded = !state_.details_expanded;
  EmitState();
}

void ImportSettingsController::RefreshDirtyConflictBanner() {
  const std::string prev = state_.dirty_draft_workspaces;
  UpdateDirtyConflictState();
  if (prev != state_.dirty_draft_workspaces) {
    EmitState();
  }
}

bool ImportSettingsController::Scan() {
  if (IsAnyBusy() || !callbacks_.worker) {
    state_.status_level = "error";
    state_.status_code = "import_busy";
    EmitState();
    return false;
  }
  if (CheckLiveUserDirDrift())
    return false;
  UpdateDirtyConflictState();
  if (!state_.dirty_draft_workspaces.empty()) {
    state_.status_level = "warn";
    state_.status_code = "import_config_draft_dirty";
    EmitState();
    return false;
  }
  if (!callbacks_.bound_user_dir.ok()) {
    state_.status_level = "error";
    state_.status_code = "import_target_error";
    EmitState();
    return false;
  }

  ImportSource src;
  src.target_dir = callbacks_.bound_user_dir.path;
  src.shared_dir = callbacks_.shared_dir;
  src.available_bytes_override = callbacks_.available_bytes_override_for_test;
  const UserDirectoryResolution weasel =
      callbacks_.resolve_weasel_source_dir
          ? callbacks_.resolve_weasel_source_dir()
          : ResolveWeaselImportSource();
  if (weasel.ok()) {
    src.official_weasel_dir_override = weasel.path;
    state_.weasel_source_dir = weasel.path;
    state_.weasel_source_available =
        IsDirectoryAccessibleNoReparse(weasel.path);
  } else {
    src.official_weasel_dir_override = std::filesystem::path();
  }

  if (state_.source_kind == ImportSourceSelection::kOfficialWeasel) {
    src.kind = ImportSourceKind::kOfficialWeasel;
    if (!weasel.ok()) {
      state_.status_level = "error";
      state_.status_code = "import_source_unavailable";
      EmitState();
      return false;
    }
    src.source_dir = weasel.path;
  } else {
    src.kind = ImportSourceKind::kFolder;
    if (state_.custom_source_dir.empty()) {
      state_.status_level = "error";
      state_.status_code = "import_source_unavailable";
      EmitState();
      return false;
    }
    src.source_dir = state_.custom_source_dir;
  }

  InvalidateActivePlan();
  const ImportOptions opts = state_.options;
  const std::string op_id = "scan_" + GenerateImportTokenHex(8);
  auto cancel = std::make_shared<std::atomic<bool>>(false);
  auto scan_res = std::make_shared<ImportScanResult>();
  auto alive = alive_;

  operation_active_ = true;
  active_cancel_ = cancel;
  active_op_id_ = op_id;
  progress_op_id_ = op_id;
  state_.busy = true;
  state_.stage = ImportStage::kProgress;
  state_.progress_phase = "scanning";
  state_.progress_stage_index = 1;
  state_.progress_completed = 0;
  state_.progress_total = 0;
  state_.progress_cancellable = true;
  state_.cancel_requested = false;
  state_.status_level = "busy";
  state_.status_code = "scanning";
  if (callbacks_.on_busy_changed)
    callbacks_.on_busy_changed(true, "import");
  EmitState();

  std::weak_ptr<bool> weak_alive = alive;
  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSettingsIo,
      [src, opts, cancel, scan_res]() {
        *scan_res = ScanImport(src, opts, cancel.get());
      },
      [this, weak_alive, op_id, scan_res](bool work_ok) {
        if (weak_alive.expired())
          return;
        operation_active_ = false;
        active_cancel_.reset();
        active_op_id_.clear();
        state_.busy = false;
        if (callbacks_.on_busy_changed)
          callbacks_.on_busy_changed(false, "");

        if (!work_ok || scan_res->status != ImportScanStatus::kOk) {
          state_.stage = ImportStage::kIdle;
          if (scan_res->status == ImportScanStatus::kTargetSharesWeaselDir) {
            state_.shared_dir_blocked = true;
            state_.blocker_code = "import_shared_dir";
          }
          state_.status_level =
              (scan_res->status == ImportScanStatus::kCancelled) ? "warn"
                                                                 : "error";
          state_.status_code =
              work_ok ? MapScanErrorCode(scan_res->status)
                      : "import_source_unavailable";
          EmitState();
          return;
        }

        const ImportPlan& plan = scan_res->plan;
        active_plan_ = plan;
        state_.has_plan = true;
        state_.plan_source_root = plan.source_root;
        state_.plan_target_root = plan.target_root;
        state_.plan_backup_preview =
            plan.target_root / L".hare-import" / L"<timestamp>";
        state_.total_selected_files = plan.total_selected_files;
        state_.total_selected_snapshots = plan.total_selected_snapshots;
        state_.total_selected_bytes = plan.total_selected_bytes;
        state_.conflict_count = plan.conflict_count;
        state_.replacement_count = plan.replacement_count;
        state_.excluded_count = plan.excluded.size();
        state_.invalid_count = plan.invalid_items.size();
        state_.missing_dep_count = plan.missing_dependencies.size();
        state_.required_bytes = plan.required_bytes;
        state_.available_bytes = plan.available_bytes;
        state_.space_sufficient = !plan.has_insufficient_space;
        state_.requires_lua_trust =
            plan.lua_trust_required || plan.options.include_lua;
        state_.can_commit = plan.can_commit;

        const size_t total_count =
            plan.total_selected_files + plan.total_selected_snapshots;
        state_.leveldb_only =
            (total_count == 0 && plan.saw_raw_userdb && plan.snapshots.empty());

        PopulateCategoryStats(&plan);
        RebuildDetailRows(plan);
        UpdateDirtyConflictState();

        state_.stage = (total_count == 0) ? ImportStage::kEmptyOrLevelDbOnly
                                          : ImportStage::kPlanReview;
        state_.status_level.clear();
        state_.status_code.clear();
        EmitState();
      },
      /*exclusive=*/true);

  if (submitted != SettingsSubmitResult::kAccepted) {
    operation_active_ = false;
    active_cancel_.reset();
    active_op_id_.clear();
    state_.busy = false;
    state_.stage = ImportStage::kIdle;
    if (callbacks_.on_busy_changed)
      callbacks_.on_busy_changed(false, "");
    state_.status_level = "error";
    state_.status_code = "import_busy";
    EmitState();
    return false;
  }
  return true;
}

bool ImportSettingsController::Commit() {
  if (IsAnyBusy() || !callbacks_.worker || !callbacks_.rime) {
    state_.status_level = "error";
    state_.status_code = "import_busy";
    EmitState();
    return false;
  }
  if (!active_plan_.has_value()) {
    state_.status_level = "error";
    state_.status_code = "import_plan_expired";
    EmitState();
    return false;
  }
  if (CheckLiveUserDirDrift())
    return false;
  if (state_.unresolved_journal_blocked) {
    state_.status_level = "recovery";
    state_.status_code = "import_unresolved_journal";
    EmitState();
    return false;
  }
  if (!active_plan_->can_commit) {
    state_.status_level = "error";
    state_.status_code = active_plan_->has_insufficient_space
                             ? "import_space_insufficient"
                             : "import_plan_expired";
    EmitState();
    return false;
  }
  if ((active_plan_->lua_trust_required || active_plan_->options.include_lua) &&
      !state_.trust_lua_confirmed) {
    state_.status_level = "warn";
    state_.status_code = "import_lua_trust_required";
    EmitState();
    return false;
  }
  UpdateDirtyConflictState();
  if (!state_.dirty_draft_workspaces.empty()) {
    state_.status_level = "warn";
    state_.status_code = "import_config_draft_dirty";
    EmitState();
    return false;
  }

  if (callbacks_.before_import_commit) {
    callbacks_.before_import_commit();
  }

  // Strict single-use plan: consume immediately before entering worker.
  const ImportPlan plan_copy = *active_plan_;
  ImportCommittedSummary committed_summary;
  committed_summary.touched_config_or_lua =
      plan_copy.category_summary.count(ImportCategory::kConfig) > 0 ||
      plan_copy.category_summary.count(ImportCategory::kLua) > 0 ||
      plan_copy.category_summary.count(ImportCategory::kOpenCC) > 0 ||
      plan_copy.category_summary.count(ImportCategory::kGram) > 0;
  committed_summary.touched_dicts_or_snapshots =
      plan_copy.category_summary.count(ImportCategory::kDicts) > 0 ||
      plan_copy.category_summary.count(ImportCategory::kSnapshots) > 0;
  committed_summary.touched_skins =
      plan_copy.category_summary.count(ImportCategory::kSkins) > 0;
  size_t skipped_count = 0;
  for (const auto& f : plan_copy.files) {
    if (f.will_skip)
      ++skipped_count;
  }
  InvalidateActivePlan();

  const std::string op_id = "commit_" + GenerateImportTokenHex(8);
  auto cancel = std::make_shared<std::atomic<bool>>(false);
  auto res_box = std::make_shared<ImportResult>();
  SettingsRime* rime = callbacks_.rime;
  auto notify_ui = callbacks_.notify_ui;
  std::weak_ptr<bool> weak_alive = alive_;

  operation_active_ = true;
  active_cancel_ = cancel;
  active_op_id_ = op_id;
  progress_op_id_ = op_id;
  state_.busy = true;
  state_.stage = ImportStage::kProgress;
  state_.progress_phase = "staging";
  state_.progress_stage_index = 2;
  state_.progress_completed = 0;
  state_.progress_total = 0;
  state_.progress_cancellable = true;
  state_.cancel_requested = false;
  state_.status_level = "busy";
  state_.status_code = "importing";
  if (callbacks_.on_busy_changed)
    callbacks_.on_busy_changed(true, "import");
  EmitState();

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSettingsDeploy,
      [this, weak_alive, op_id, notify_ui, rime, plan_copy, cancel,
       res_box]() {
        *res_box = rime->Import(
            plan_copy, cancel.get(),
            [this, weak_alive, op_id,
             notify_ui](const TransactionProgress& prog) {
              if (weak_alive.expired())
                return;
              bool should_notify = false;
              {
                std::lock_guard<std::mutex> lock(progress_mu_);
                has_pending_progress_ = true;
                pending_progress_op_id_ = op_id;
                pending_progress_ = prog;
                // R-P2-6: Coalesce wakeups until UI consumes pending snapshot.
                if (!progress_wakeup_pending_) {
                  progress_wakeup_pending_ = true;
                  should_notify = true;
                }
              }
              if (should_notify && notify_ui)
                notify_ui();
            });
      },
      [this, weak_alive, op_id, skipped_count, committed_summary,
       res_box](bool work_ok) {
        if (weak_alive.expired())
          return;
        {
          std::lock_guard<std::mutex> lock(progress_mu_);
          has_pending_progress_ = false;
          progress_wakeup_pending_ = false;
          pending_progress_op_id_.clear();
        }
        operation_active_ = false;
        active_cancel_.reset();
        active_op_id_.clear();
        state_.busy = false;
        if (callbacks_.on_busy_changed)
          callbacks_.on_busy_changed(false, "");

        state_.stage = ImportStage::kResult;
        if (!work_ok) {
          state_.result_status = ImportResultStatus::kRecoveryRequired;
          state_.result_ok = false;
          state_.result_code = "recovery_required";
          state_.recovery_required = true;
          state_.status_level = "recovery";
          state_.status_code = "recovery_required";
          EmitState();
          return;
        }

        const ImportResult& res = *res_box;
        state_.result_status = res.status;
        state_.result_ok = (res.status == ImportResultStatus::kOk);
        state_.result_code = MapResultCode(res, skipped_count);
        state_.failure_phase = res.failure_phase;
        state_.files_published = res.files_published;
        state_.files_skipped = skipped_count;
        state_.files_backed_up = res.files_backed_up;
        state_.dicts_restored = res.dictionaries_restored;
        state_.dicts_failed = res.dictionaries_failed;
        state_.dicts_unattempted = res.dictionaries_unattempted;
        state_.backup_dir = res.backup_dir;
        state_.journal_path = res.journal_path;
        state_.recovery_required = res.recovery_required;
        state_.reload_pending = res.reload_pending;
        state_.cleanup_pending = res.cleanup_pending;
        state_.affected_paths = res.affected_paths;

        if (res.recovery_required ||
            res.status == ImportResultStatus::kUnresolvedJournal) {
          state_.unresolved_journal_blocked = true;
          state_.unresolved_journal_dir = !res.journal_path.empty()
                                              ? res.journal_path.parent_path()
                                              : res.backup_dir;
          state_.blocker_code = "import_unresolved_journal";
        }

        if (res.status == ImportResultStatus::kOk) {
          state_.status_level = res.reload_pending ? "warn" : "ok";
        } else if (res.status == ImportResultStatus::kCancelled ||
                   res.status == ImportResultStatus::kPartialDictionaryImport) {
          state_.status_level = "warn";
        } else if (res.recovery_required ||
                   res.status == ImportResultStatus::kUnresolvedJournal) {
          state_.status_level = "recovery";
        } else {
          state_.status_level = "error";
        }
        state_.status_code = state_.result_code;

        if (res.status == ImportResultStatus::kOk ||
            res.status == ImportResultStatus::kPartialDictionaryImport) {
          // Defer cross-controller invalidation & metadata refresh until AFTER
          // SettingsWorker::ExclusiveGuard releases!
          pending_committed_summary_ = committed_summary;
          if (res.dictionaries_restored > 0 || res.dictionaries_failed > 0) {
            pending_committed_summary_.touched_dicts_or_snapshots = true;
          }
          deferred_post_commit_ = true;
        }
        EmitState();
      },
      /*exclusive=*/true);

  if (submitted != SettingsSubmitResult::kAccepted) {
    operation_active_ = false;
    active_cancel_.reset();
    active_op_id_.clear();
    state_.busy = false;
    state_.stage = ImportStage::kIdle;
    if (callbacks_.on_busy_changed)
      callbacks_.on_busy_changed(false, "");
    state_.status_level = "error";
    state_.status_code = "import_busy";
    EmitState();
    return false;
  }
  return true;
}

void ImportSettingsController::CancelActiveOperation() {
  if (!operation_active_ || !state_.progress_cancellable || !active_cancel_)
    return;
  state_.cancel_requested = true;
  active_cancel_->store(true, std::memory_order_release);
  EmitState();
}

void ImportSettingsController::CancelActiveForShutdown() {
  if (active_cancel_) {
    active_cancel_->store(true, std::memory_order_release);
  }
}

void ImportSettingsController::ReturnToOverview() {
  if (IsAnyBusy())
    return;
  InvalidateActivePlan();
  state_.stage = ImportStage::kIdle;
  state_.status_level.clear();
  state_.status_code.clear();
  EmitState();
}

bool ImportSettingsController::RequiresPostCompletionAttention() const {
  return state_.stage == ImportStage::kResult &&
         (state_.result_status == ImportResultStatus::kRecoveryRequired ||
          state_.result_status ==
              ImportResultStatus::kPartialDictionaryImport ||
          state_.result_status == ImportResultStatus::kUnresolvedJournal ||
          state_.recovery_required || state_.unresolved_journal_blocked);
}

bool ImportSettingsController::HasPendingProgress() const {
  std::lock_guard<std::mutex> lock(progress_mu_);
  return has_pending_progress_;
}

void ImportSettingsController::FlushProgress() {
  TransactionProgress prog;
  std::string op_id;
  {
    std::lock_guard<std::mutex> lock(progress_mu_);
    if (!has_pending_progress_)
      return;
    has_pending_progress_ = false;
    progress_wakeup_pending_ = false;
    op_id = pending_progress_op_id_;
    prog = pending_progress_;
  }
  if (!operation_active_ || op_id != progress_op_id_)
    return;
  state_.progress_phase = prog.phase;
  state_.progress_stage_index = PhaseToStageIndex(prog.phase);
  state_.progress_completed = prog.completed;
  state_.progress_total = prog.total;
  state_.progress_cancellable = prog.cancellable;
  EmitState();
}

void ImportSettingsController::FlushDeferredWork() {
  if (!deferred_post_commit_ || IsAnyBusy())
    return;
  deferred_post_commit_ = false;
  const ImportCommittedSummary summary = pending_committed_summary_;
  pending_committed_summary_ = {};
  if (callbacks_.on_import_committed) {
    callbacks_.on_import_committed(summary);
  }
}

void ImportSettingsController::Shutdown() {
  alive_.reset();
  CancelActiveForShutdown();
  InvalidateActivePlan();
  operation_active_ = false;
  active_cancel_.reset();
  active_op_id_.clear();
  deferred_post_commit_ = false;
  pending_committed_summary_ = {};
  std::lock_guard<std::mutex> lock(progress_mu_);
  has_pending_progress_ = false;
  progress_wakeup_pending_ = false;
  pending_progress_op_id_.clear();
}

}  // namespace hare
