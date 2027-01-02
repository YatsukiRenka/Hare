// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "ShortcutsSettingsController.h"

#include <algorithm>
#include <cctype>
#include <utility>

namespace hare {

namespace {

constexpr const char* kShortcutsOwner = "shortcuts";

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    out.push_back(static_cast<char>(std::tolower(c)));
  }
  return out;
}

bool ContainsInsensitive(std::string_view hay, std::string_view needle_lower) {
  if (needle_lower.empty())
    return true;
  return ToLowerAscii(hay).find(needle_lower) != std::string::npos;
}

std::string ExtractBaseKeysym(std::string_view text) {
  const size_t plus = text.rfind('+');
  if (plus != std::string_view::npos && plus + 1u < text.size()) {
    return std::string(text.substr(plus + 1u));
  }
  return std::string(text);
}

ConfigTarget TargetForMutation(const ShortcutMutation& m,
                               ShortcutScope scope,
                               const std::string& selected_schema_id) {
  if (m.op == ShortcutMutationOp::kSetSwitcherHotkeys ||
      m.op == ShortcutMutationOp::kRestoreSwitcherHotkeys) {
    return ConfigTarget{ConfigTargetKind::kDefault, ""};
  }
  if (m.op == ShortcutMutationOp::kSetPagingOnScroll ||
      m.op == ShortcutMutationOp::kRestorePagingOnScroll) {
    return ConfigTarget{ConfigTargetKind::kWeasel, ""};
  }
  if (m.op == ShortcutMutationOp::kSetSymbolExpandKey) {
    const std::string sid =
        m.schema_id.empty() ? selected_schema_id : m.schema_id;
    return ConfigTarget{ConfigTargetKind::kSchema, sid};
  }
  if (m.op == ShortcutMutationOp::kSetProcessorBinding &&
      (m.field_key == "editor" || m.field_key == "chord_composer")) {
    const std::string sid =
        m.schema_id.empty() ? selected_schema_id : m.schema_id;
    return ConfigTarget{ConfigTargetKind::kSchema, sid};
  }
  if (m.op == ShortcutMutationOp::kRemoveProcessorBinding &&
      (m.field_key == "editor" || m.field_key == "chord_composer")) {
    const std::string sid =
        m.schema_id.empty() ? selected_schema_id : m.schema_id;
    return ConfigTarget{ConfigTargetKind::kSchema, sid};
  }
  if (IsAllowedConfigTarget(m.target) &&
      (m.target.kind == ConfigTargetKind::kWeasel ||
       m.target.kind == ConfigTargetKind::kSchema ||
       m.target.kind == ConfigTargetKind::kDefault)) {
    // Respect explicit mutation target when scope matches or explicitly set.
    if (m.target.kind == ConfigTargetKind::kSchema &&
        !m.target.schema_id.empty()) {
      return CanonicalizeConfigTarget(m.target);
    }
    if (m.target.kind == ConfigTargetKind::kDefault &&
        (scope == ShortcutScope::kGlobal ||
         m.scope == ShortcutScope::kGlobal)) {
      return ConfigTarget{ConfigTargetKind::kDefault, ""};
    }
  }
  if (scope == ShortcutScope::kGlobal) {
    return ConfigTarget{ConfigTargetKind::kDefault, ""};
  }
  return ConfigTarget{ConfigTargetKind::kSchema, selected_schema_id};
}

}  // namespace

ShortcutsSettingsController::ShortcutsSettingsController(
    ShortcutsControllerCallbacks callbacks)
    : callbacks_(std::move(callbacks)),
      external_dirty_targets_(std::make_shared<std::set<ConfigTarget>>()),
      alive_(std::make_shared<bool>(true)) {
  if (callbacks_.coordinator) {
    std::weak_ptr<bool> weak_alive = alive_;
    auto ext_dirty = external_dirty_targets_;
    callbacks_.coordinator->RegisterExternalDirtyChecker(
        kShortcutsOwner, [weak_alive, ext_dirty](const ConfigTarget& target) {
          return !weak_alive.expired() &&
                 ext_dirty->count(CanonicalizeConfigTarget(target)) > 0;
        });
  }
}

bool ShortcutsSettingsController::IsAnyBusy() const {
  return state_.busy || state_.loading ||
         (callbacks_.is_external_busy && callbacks_.is_external_busy()) ||
         (callbacks_.worker && callbacks_.worker->IsBusy());
}

bool ShortcutsSettingsController::HasDirtyTarget(
    const ConfigTarget& target) const {
  const auto it = drafts_.find(CanonicalizeConfigTarget(target));
  return it != drafts_.end() && it->second.dirty && !it->second.mutations.empty();
}

bool ShortcutsSettingsController::CheckUserDirDrift() {
  if (!callbacks_.resolve_live_user_dir || !callbacks_.bound_user_dir.ok())
    return false;
  const UserDirectoryResolution live = callbacks_.resolve_live_user_dir();
  if (!live.ok() ||
      !PathsEqualOrdinal(live.path, callbacks_.bound_user_dir.path)) {
    state_.user_dir_drifted = true;
    SetStatus("error", "user_dir_changed");
    RebuildProjectedState();
    EmitState();
    return true;
  }
  return false;
}

bool ShortcutsSettingsController::EnsureLoaded() {
  if (state_.loaded || state_.loading)
    return false;
  return Refresh(/*reconcile_recovery=*/false, std::nullopt);
}

bool ShortcutsSettingsController::Refresh(bool reconcile_recovery,
                                          std::optional<ConfigTarget> target) {
  if (IsAnyBusy()) {
    deferred_refresh_ = true;
    state_.deferred_refresh = true;
    SetStatus("warn", "busy_deferred");
    EmitState();
    return false;
  }
  if (!callbacks_.worker || !callbacks_.rime) {
    SetStatus("error", "shortcuts_unavailable");
    EmitState();
    return false;
  }

  // Prevent unilateral clearing of a target belonging to an unresolved batch
  // recovery group (SPEC-shortcuts.md §6.6).
  if (reconcile_recovery && target.has_value() && callbacks_.coordinator) {
    std::string group_id;
    if (callbacks_.coordinator->IsTargetInRecoveryGroup(*target, &group_id)) {
      SetStatus("recovery", "batch_reconcile_required", group_id);
      EmitState();
      return false;
    }
  }

  deferred_refresh_ = false;
  state_.deferred_refresh = false;
  ClearPendingProjectionState();
  state_.loading = true;
  state_.busy = true;
  SetStatus("busy", "busy_load");
  if (callbacks_.on_busy_changed)
    callbacks_.on_busy_changed(true, kShortcutsOwner);
  EmitState();

  ShortcutReadRequest req;
  req.user_dir = callbacks_.bound_user_dir.path;
  req.shared_dir = callbacks_.shared_dir;
  if (!state_.selected_schema_id.empty()) {
    req.preferred_schema_id = state_.selected_schema_id;
  } else if (callbacks_.coordinator) {
    req.preferred_schema_id = callbacks_.coordinator->SelectedSchemaId();
  }

  auto result = std::make_shared<ShortcutSnapshot>();
  std::weak_ptr<bool> weak_alive = alive_;
  SettingsRime* rime = callbacks_.rime;

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kRimeRead,
      [rime, req = std::move(req), result]() {
        *result = rime->ReadShortcuts(req);
      },
      [this, weak_alive, result, reconcile_recovery, target](bool work_ok) {
        if (weak_alive.expired())
          return;
        state_.loading = false;
        state_.busy = false;
        if (callbacks_.on_busy_changed)
          callbacks_.on_busy_changed(false, "");

        if (!work_ok || !result->ok) {
          SetStatus("error",
                    result->code.empty() ? "shortcuts_load_failed"
                                         : result->code,
                    result->diagnostic);
          SyncLockFlags();
          EmitState();
          return;
        }

        if (reconcile_recovery && target.has_value() &&
            callbacks_.coordinator) {
          callbacks_.coordinator->ClearRecoveryRequired(*target);
        }

        snapshot_ = std::move(*result);
        state_.loaded = true;
        state_.schemas = snapshot_.catalog.schemas;
        if (state_.selected_schema_id.empty() ||
            snapshot_.schemas.find(state_.selected_schema_id) ==
                snapshot_.schemas.end()) {
          state_.selected_schema_id = snapshot_.selected_schema_id;
        }
        if (callbacks_.coordinator && !state_.selected_schema_id.empty()) {
          callbacks_.coordinator->SetSelectedSchemaId(state_.selected_schema_id);
        }

        RegisterUnresolvedBatches(snapshot_);
        IssueRevisionsForSnapshot(snapshot_);

        // Preserve any dirty drafts across reload, marking stale if baseline changed.
        for (auto& [t, d] : drafts_) {
          const auto dit = snapshot_.documents.find(t);
          if (dit == snapshot_.documents.end() ||
              dit->second.doc.sha256 != d.baseline_sha256) {
            d.stale = true;
          } else {
            d.stale = false;
            if (auto rev_it = target_revisions_.find(t);
                rev_it != target_revisions_.end()) {
              d.revision_token = rev_it->second;
            }
          }
        }
        if (!state_.dirty) {
          state_.post_publish_conflict = false;
          invalidated_dirty_targets_.clear();
          external_dirty_targets_->clear();
        }
        ++state_.sync_generation;
        SetStatus("", "");
        RebuildProjectedState();
        SyncLockFlags();
        EmitState();
      },
      /*exclusive=*/true);

  if (submitted == SettingsSubmitResult::kAccepted)
    return true;
  state_.loading = false;
  state_.busy = false;
  if (callbacks_.on_busy_changed)
    callbacks_.on_busy_changed(false, "");
  SetStatus("error",
            submitted == SettingsSubmitResult::kBusy ? "busy_conflict"
                                                     : "shortcuts_load_failed");
  EmitState();
  return false;
}

bool ShortcutsSettingsController::ReconcileRecoveryGroup(
    const std::string& group_id) {
  return ReconcileRecoveryGroups({group_id});
}

bool ShortcutsSettingsController::ReconcileRecoveryGroups(
    const std::vector<std::string>& group_ids) {
  if (!callbacks_.coordinator || group_ids.empty())
    return false;
  if (IsAnyBusy()) {
    SetStatus("warn", "busy_conflict");
    EmitState();
    return false;
  }
  if (!callbacks_.worker || !callbacks_.rime) {
    SetStatus("error", "shortcuts_unavailable");
    EmitState();
    return false;
  }

  // P1-11: Copy pending recovery groups by value up front so coordinator
  // mutations never invalidate caller/internal iterators.
  std::vector<RecoveryGroup> groups_copy;
  std::set<std::string> seen;
  for (const auto& gid : group_ids) {
    if (gid.empty() || !seen.insert(gid).second)
      continue;
    const auto grp = callbacks_.coordinator->FindRecoveryGroup(gid);
    if (grp.has_value() && !grp->resolved) {
      groups_copy.push_back(*grp);
    }
  }
  if (groups_copy.empty())
    return false;

  state_.busy = true;
  SetStatus("busy", "busy_load");
  if (callbacks_.on_busy_changed)
    callbacks_.on_busy_changed(true, kShortcutsOwner);
  EmitState();

  ShortcutReadRequest req;
  req.user_dir = callbacks_.bound_user_dir.path;
  req.shared_dir = callbacks_.shared_dir;
  req.preferred_schema_id = state_.selected_schema_id;

  struct ReconcileOutcome {
    ShortcutSnapshot snap;
    std::vector<std::string> reconciled_ids;
    std::string error_diag;
  };
  auto outcome = std::make_shared<ReconcileOutcome>();
  std::weak_ptr<bool> weak_alive = alive_;
  SettingsRime* rime = callbacks_.rime;

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kRimeRead,
      [rime, req = std::move(req), groups_copy, outcome]() {
        // Step 1: Trusted disk readback BEFORE touching any manifest or lock.
        outcome->snap = rime->ReadShortcuts(req);
        if (!outcome->snap.ok) {
          outcome->error_diag = outcome->snap.diagnostic.empty()
                                    ? "shortcuts_load_failed"
                                    : outcome->snap.diagnostic;
          return;
        }
        // Step 2: Verify every target in each group is readable and clean,
        // then persist outcome=reconciled on the manifest ONLY on full verify.
        // R2-P1-08: Reject corrupt, empty, or truncated manifests outright!
        for (const auto& grp : groups_copy) {
          if (grp.corrupt || grp.group_id.empty() || grp.targets.empty() ||
              grp.expected_target_count == 0 ||
              grp.targets.size() != grp.expected_target_count) {
            if (!outcome->error_diag.empty())
              outcome->error_diag += "; ";
            outcome->error_diag +=
                grp.diagnostic.empty()
                    ? ("Corrupt or incomplete recovery manifest: " +
                       grp.group_id)
                    : grp.diagnostic;
            continue;
          }
          bool group_ok = true;
          std::string fail_reason;
          for (const auto& t : grp.targets) {
            const ConfigTarget canon = CanonicalizeConfigTarget(t);
            const auto dit = outcome->snap.documents.find(canon);
            if (dit == outcome->snap.documents.end() || !dit->second.doc.ok ||
                dit->second.doc.file_snapshot.state ==
                    weasel::FileHashState::kReadError) {
              group_ok = false;
              fail_reason =
                  "Target unreadable during recovery reconciliation: " +
                  ConfigTargetFilename(canon);
              break;
            }
          }
          if (!group_ok) {
            if (!outcome->error_diag.empty())
              outcome->error_diag += "; ";
            outcome->error_diag += fail_reason;
            continue;
          }
          if (!grp.manifest_path.empty()) {
            std::string merr;
            if (!rime->ReconcileBatchManifest(
                    std::filesystem::path(grp.manifest_path), &merr,
                    grp.group_id, grp.expected_target_count, grp.targets,
                    grp.manifest_sha256)) {
              if (!outcome->error_diag.empty())
                outcome->error_diag += "; ";
              outcome->error_diag +=
                  merr.empty() ? "reconcile_failed" : merr;
              continue;
            }
          }
          outcome->reconciled_ids.push_back(grp.group_id);
        }
      },
      [this, weak_alive, groups_copy, outcome](bool work_ok) {
        if (weak_alive.expired())
          return;
        state_.busy = false;
        if (callbacks_.on_busy_changed)
          callbacks_.on_busy_changed(false, "");

        if (!work_ok || !outcome->snap.ok) {
          // Preserve all manifests and recovery locks unchanged on failure.
          SetStatus("recovery", "reconcile_failed", outcome->error_diag);
          SyncLockFlags();
          EmitState();
          return;
        }

        // Release coordinator locks ONLY for verified+persisted groups.
        if (callbacks_.coordinator) {
          for (const auto& gid : outcome->reconciled_ids) {
            const auto grp_opt =
                callbacks_.coordinator->FindRecoveryGroup(gid);
            std::vector<ConfigTarget> targets;
            if (grp_opt.has_value())
              targets = grp_opt->targets;
            callbacks_.coordinator->ClearRecoveryGroup(gid);
            for (const auto& t : targets) {
              callbacks_.coordinator->ClearRecoveryRequired(t);
            }
          }
        }

        snapshot_ = std::move(outcome->snap);
        state_.loaded = true;
        state_.schemas = snapshot_.catalog.schemas;
        if (state_.selected_schema_id.empty() ||
            snapshot_.schemas.find(state_.selected_schema_id) ==
                snapshot_.schemas.end()) {
          state_.selected_schema_id = snapshot_.selected_schema_id;
        }
        IssueRevisionsForSnapshot(snapshot_);
        ++state_.sync_generation;
        if (outcome->reconciled_ids.size() == groups_copy.size()) {
          SetStatus("", "");
        } else {
          SetStatus("recovery", "reconcile_failed", outcome->error_diag);
        }
        RebuildProjectedState();
        SyncLockFlags();
        EmitState();
      },
      /*exclusive=*/true);

  if (submitted == SettingsSubmitResult::kAccepted)
    return true;
  state_.busy = false;
  if (callbacks_.on_busy_changed)
    callbacks_.on_busy_changed(false, "");
  SetStatus("recovery",
            submitted == SettingsSubmitResult::kBusy ? "busy_conflict"
                                                     : "reconcile_failed");
  EmitState();
  return false;
}

void ShortcutsSettingsController::IssueRevisionsForSnapshot(
    const ShortcutSnapshot& snap) {
  if (!callbacks_.coordinator)
    return;
  for (const auto& [target, sdoc] : snap.documents) {
    if (!sdoc.doc.ok)
      continue;
    DocumentRevision rev;
    if (callbacks_.coordinator->IssueRevision(
            target, sdoc.doc.file_snapshot, sdoc.doc.sha256,
            snap.combined_dependency_fingerprint, &rev)) {
      target_revisions_[CanonicalizeConfigTarget(target)] = rev.token;
    } else {
      target_revisions_.erase(CanonicalizeConfigTarget(target));
    }
  }
}

void ShortcutsSettingsController::RegisterUnresolvedBatches(
    const ShortcutSnapshot& snap) {
  if (!callbacks_.coordinator)
    return;
  for (const auto& ub : snap.unresolved_batches) {
    RecoveryGroup grp;
    grp.group_id = ub.batch_id;
    grp.manifest_path = ub.manifest_path.wstring();
    grp.backup_dir = ub.transaction_dir.wstring();
    grp.targets = ub.targets;
    grp.corrupt = ub.corrupt;
    grp.expected_target_count = ub.expected_target_count;
    grp.manifest_sha256 = ub.manifest_sha256;
    grp.diagnostic = ub.diagnostic;
    grp.resolved = false;
    callbacks_.coordinator->MarkRecoveryGroup(grp);
  }
}

bool ShortcutsSettingsController::SelectSchema(const std::string& schema_id) {
  std::string matched;
  for (const auto& s : state_.schemas) {
    if (CanonicalizeConfigTargetSchemaId(s.schema_id) ==
        CanonicalizeConfigTargetSchemaId(schema_id)) {
      matched = s.schema_id;
      break;
    }
  }
  if (matched.empty())
    return false;
  CancelPendingKeyValidation();
  ClearPendingProjectionState();
  state_.selected_schema_id = matched;
  if (callbacks_.coordinator) {
    callbacks_.coordinator->SetSelectedSchemaId(matched);
  }
  ++state_.sync_generation;
  RebuildProjectedState();
  SyncLockFlags();
  EmitState();
  return true;
}

bool ShortcutsSettingsController::SetScope(ShortcutScope scope) {
  if (state_.scope == scope)
    return true;
  CancelPendingKeyValidation();
  ClearPendingProjectionState();
  state_.scope = scope;
  ++state_.sync_generation;
  RebuildProjectedState();
  EmitState();
  return true;
}

void ShortcutsSettingsController::SetCategory(ShortcutCategory category) {
  CancelPendingKeyValidation();
  state_.active_category = category;
  EmitState();
}

void ShortcutsSettingsController::SetSearchQuery(const std::string& query) {
  state_.search_query = query;
  FilterRules();
  EmitState();
}

void ShortcutsSettingsController::SetRuleFilter(ShortcutRuleFilter filter) {
  state_.rule_filter = filter;
  FilterRules();
  EmitState();
}

bool ShortcutsSettingsController::AcquireTargetsForMutation(
    const std::vector<ConfigTarget>& targets,
    std::map<ConfigTarget, std::string>* out_tokens) {
  if (out_tokens)
    out_tokens->clear();
  if (!callbacks_.coordinator)
    return true;
  std::vector<ConfigurationCoordinator::DraftAcquireItem> items;
  for (const auto& t : targets) {
    const ConfigTarget canon = CanonicalizeConfigTarget(t);
    auto rit = target_revisions_.find(canon);
    if (rit == target_revisions_.end() || rit->second.empty()) {
      SetStatus("warn", "conflict", ConfigTargetFilename(canon));
      EmitState();
      return false;
    }
    items.push_back({canon, rit->second});
  }
  ConfigTarget failed;
  std::string conflict_owner;
  if (!callbacks_.coordinator->BeginDraftSet(
          kShortcutsOwner, items, out_tokens, &failed, &conflict_owner)) {
    SyncLockFlags();
    if (!conflict_owner.empty()) {
      SetStatus("warn", "draft_conflict", conflict_owner);
    } else if (state_.recovery_locked) {
      SetStatus("recovery", "recovery_required");
    } else {
      SetStatus("warn", "conflict", ConfigTargetFilename(failed));
    }
    EmitState();
    return false;
  }
  return true;
}

void ShortcutsSettingsController::ClearPendingProjectionState() {
  pending_projection_mutations_.clear();
  state_.pending_projection_confirm_open = false;
  state_.pending_projection_confirm_action.clear();
  state_.pending_projection_confirm_detail.clear();
}

ShortcutKeyResolver ShortcutsSettingsController::BuildDraftKeyResolver() const {
  ShortcutKeyResolver r;
  r.get_keycode_by_name = [this](const char* name) -> int {
    if (!name)
      return 0;
    const auto it = validated_keysym_to_code_.find(std::string(name));
    if (it == validated_keysym_to_code_.end() || it->second == 0) {
      return 0;
    }
    return it->second;
  };
  r.get_key_name = [this](int kc) -> const char* {
    if (kc == 0)
      return nullptr;
    const auto it = validated_code_to_keysym_.find(kc);
    if (it == validated_code_to_keysym_.end() || it->second.empty()) {
      return nullptr;
    }
    return it->second.c_str();
  };
  return r;
}

bool ShortcutsSettingsController::ApplyMutation(
    const ShortcutMutation& raw_mutation) {
  return ApplyMutationsAtomic({raw_mutation});
}

bool ShortcutsSettingsController::ApplyMutationsAtomic(
    const std::vector<ShortcutMutation>& raw_mutations,
    const std::string& pending_action_kind,
    const std::string& pending_detail) {
  if (state_.busy || !state_.loaded || raw_mutations.empty())
    return false;
  if (CheckUserDirDrift())
    return false;

  const ShortcutKeyResolver draft_resolver = BuildDraftKeyResolver();
  std::vector<ShortcutMutation> prepared;
  prepared.reserve(raw_mutations.size());
  std::vector<ConfigTarget> unique_targets;
  std::set<ConfigTarget> seen_targets;
  ShortcutDraftSet trial_drafts = drafts_;

  // R2-P1-05: Validate the ENTIRE batch causally before mutating drafts or
  // acquiring any lock so multi-step operations never partially apply.
  for (const auto& raw_m : raw_mutations) {
    ShortcutMutation m = raw_m;
    m.target = TargetForMutation(m, state_.scope, state_.selected_schema_id);
    if (m.schema_id.empty() && m.target.kind == ConfigTargetKind::kSchema) {
      m.schema_id = m.target.schema_id;
    }
    const ConfigTarget canon = CanonicalizeConfigTarget(m.target);
    std::wstring rec_bak;
    if (callbacks_.coordinator &&
        callbacks_.coordinator->IsRecoveryRequired(canon, &rec_bak)) {
      state_.recovery_locked = true;
      state_.recovery_backup_path = rec_bak;
      SetStatus("recovery", "recovery_required", ConfigTargetFilename(canon));
      EmitState();
      return false;
    }
    if (invalidated_dirty_targets_.count(canon) > 0) {
      SetStatus("warn", "conflict", ConfigTargetFilename(canon));
      EmitState();
      return false;
    }
    const auto vr =
        ValidateShortcutMutation(snapshot_, trial_drafts, m, &draft_resolver);
    if (!vr.ok) {
      if (vr.code == "projection_confirmation_required") {
        pending_projection_mutations_ = raw_mutations;
        state_.pending_projection_confirm_open = true;
        state_.pending_projection_confirm_action =
            pending_action_kind.empty() ? "projection" : pending_action_kind;
        state_.pending_projection_confirm_detail =
            pending_detail.empty() ? vr.diagnostic : pending_detail;
        SetStatus("warn", vr.code, vr.diagnostic);
      } else {
        SetStatus("error", vr.code, vr.diagnostic);
      }
      EmitState();
      return false;
    }
    if (seen_targets.insert(canon).second) {
      unique_targets.push_back(canon);
    }
    trial_drafts[canon].target = canon;
    trial_drafts[canon].mutations.push_back(m);
    trial_drafts[canon].dirty = true;
    prepared.push_back(std::move(m));
  }

  std::map<ConfigTarget, std::string> tokens;
  if (!AcquireTargetsForMutation(unique_targets, &tokens)) {
    return false;
  }

  ClearPendingProjectionState();
  for (const auto& m : prepared) {
    const ConfigTarget canon = CanonicalizeConfigTarget(m.target);
    auto& draft = drafts_[canon];
    draft.target = canon;
    if (auto tok_it = tokens.find(canon); tok_it != tokens.end()) {
      draft.draft_token = tok_it->second;
    }
    if (auto rev_it = target_revisions_.find(canon);
        rev_it != target_revisions_.end()) {
      draft.revision_token = rev_it->second;
    }
    if (draft.baseline_sha256.empty()) {
      if (auto dit = snapshot_.documents.find(canon);
          dit != snapshot_.documents.end()) {
        draft.baseline_sha256 = dit->second.doc.sha256;
      }
    }
    draft.mutations.push_back(m);
    draft.dirty = true;
    ++draft.sequence;
    if (!m.field_key.empty()) {
      draft.changed_fields.insert(m.field_key);
    }
    if (callbacks_.coordinator && !draft.draft_token.empty()) {
      callbacks_.coordinator->MarkDraftDirty(draft.draft_token, true);
    }
  }

  // P1-04: Automatically release each target's draft lock when coalesced edits
  // revert cleanly back to the baseline document (no net byte change).
  for (const auto& canon : unique_targets) {
    auto it = drafts_.find(canon);
    if (it == drafts_.end())
      continue;
    ShortcutDraftSet check_set;
    check_set[canon] = it->second;
    const ShortcutPlan net_plan =
        PlanShortcutChanges(snapshot_, check_set, nullptr, &draft_resolver);
    if (net_plan.ok && !net_plan.changed) {
      ReleaseDraftToken(canon);
      drafts_.erase(it);
    }
  }

  ++state_.draft_sequence;
  ++state_.sync_generation;
  SetStatus("", "");
  RebuildProjectedState();
  SyncDirtyState();
  SyncLockFlags();
  EmitState();
  return true;
}

bool ShortcutsSettingsController::ConfirmPendingProjection() {
  if (!state_.pending_projection_confirm_open ||
      pending_projection_mutations_.empty()) {
    return false;
  }
  std::vector<ShortcutMutation> batch = std::move(pending_projection_mutations_);
  ClearPendingProjectionState();
  for (auto& m : batch) {
    m.confirm_projection = true;
  }
  return ApplyMutationsAtomic(batch);
}

void ShortcutsSettingsController::CancelPendingProjection() {
  if (!state_.pending_projection_confirm_open &&
      pending_projection_mutations_.empty()) {
    return;
  }
  ClearPendingProjectionState();
  SetStatus("", "");
  EmitState();
}

bool ShortcutsSettingsController::ApplyPreset(ShortcutPresetId preset_id,
                                              bool enabled,
                                              bool confirm_projection) {
  ShortcutMutation m;
  m.op = ShortcutMutationOp::kSetPreset;
  m.scope = state_.scope;
  m.schema_id = state_.selected_schema_id;
  m.target = (state_.scope == ShortcutScope::kGlobal)
                 ? ConfigTarget{ConfigTargetKind::kDefault, ""}
                 : ConfigTarget{ConfigTargetKind::kSchema,
                                state_.selected_schema_id};
  m.preset_id = preset_id;
  m.bool_value = enabled;
  m.confirm_projection = confirm_projection;
  return ApplyMutationsAtomic({m}, "preset",
                              ConfigTargetFilename(m.target));
}

bool ShortcutsSettingsController::ResolveConflict(
    const std::string& conflict_id,
    const ShortcutResolution& resolution) {
  // R3-P1-04: Validate conflict_id against active conflicts and apply strictly
  // to the conflict resolution's declared target (never ambient selection).
  if (conflict_id.empty()) {
    SetStatus("error", "conflict_not_found", conflict_id);
    EmitState();
    return false;
  }
  const ShortcutConflict* matched = nullptr;
  for (const auto& c : state_.conflicts) {
    if (c.id == conflict_id) {
      matched = &c;
      break;
    }
  }
  if (!matched) {
    SetStatus("error", "conflict_not_found", conflict_id);
    EmitState();
    return false;
  }
  const ShortcutResolution* decl_res = nullptr;
  for (const auto& dr : matched->resolutions) {
    if (dr.kind == resolution.kind) {
      decl_res = &dr;
      break;
    }
  }
  if (!decl_res) {
    SetStatus("error", "conflict_resolution_mismatch", conflict_id);
    EmitState();
    return false;
  }
  ConfigTarget res_target = decl_res->target;
  if (res_target.kind == ConfigTargetKind::kSchema &&
      res_target.schema_id.empty() && !matched->schema_id.empty()) {
    res_target = ConfigTarget{ConfigTargetKind::kSchema, matched->schema_id};
  }
  if (resolution.target.kind == ConfigTargetKind::kSchema &&
      !resolution.target.schema_id.empty()) {
    const ConfigTarget c_req = CanonicalizeConfigTarget(resolution.target);
    const ConfigTarget c_ref = CanonicalizeConfigTarget(res_target);
    if (c_req.kind != c_ref.kind || c_req.schema_id != c_ref.schema_id) {
      SetStatus("error", "conflict_target_mismatch", conflict_id);
      EmitState();
      return false;
    }
  }
  if (res_target.kind == ConfigTargetKind::kSchema) {
    std::string exact_sid;
    for (const auto& [sid, _] : snapshot_.schemas) {
      if (CanonicalizeConfigTargetSchemaId(sid) ==
          CanonicalizeConfigTargetSchemaId(res_target.schema_id)) {
        exact_sid = sid;
        break;
      }
    }
    if (exact_sid.empty()) {
      SetStatus("error", "conflict_target_mismatch", res_target.schema_id);
      EmitState();
      return false;
    }
    res_target.schema_id = exact_sid;
  }
  const ShortcutScope res_scope = (res_target.kind == ConfigTargetKind::kDefault)
                                      ? ShortcutScope::kGlobal
                                      : ShortcutScope::kSchema;
  const std::string res_schema_id = (res_target.kind == ConfigTargetKind::kSchema)
                                        ? res_target.schema_id
                                        : std::string();

  auto make_preset_mut = [&](ShortcutPresetId pid, bool enabled) {
    ShortcutMutation m;
    m.op = ShortcutMutationOp::kSetPreset;
    m.scope = res_scope;
    m.schema_id = res_schema_id;
    m.target = res_target;
    m.preset_id = pid;
    m.bool_value = enabled;
    m.confirm_projection = resolution.confirm_projection;
    return m;
  };
  switch (resolution.kind) {
    case ShortcutResolutionKind::kKeepTabWord:
      return ApplyMutationsAtomic(
          {make_preset_mut(ShortcutPresetId::kPagingTab, false),
           make_preset_mut(ShortcutPresetId::kRotateCandidateWithTab, false),
           make_preset_mut(ShortcutPresetId::kMoveByWordWithTab, true)},
          "tab_resolution", "keep_word");
    case ShortcutResolutionKind::kKeepTabPaging:
      return ApplyMutationsAtomic(
          {make_preset_mut(ShortcutPresetId::kMoveByWordWithTab, false),
           make_preset_mut(ShortcutPresetId::kRotateCandidateWithTab, false),
           make_preset_mut(ShortcutPresetId::kPagingTab, true)},
          "tab_resolution", "keep_paging");
    case ShortcutResolutionKind::kKeepTabRotate:
      return ApplyMutationsAtomic(
          {make_preset_mut(ShortcutPresetId::kMoveByWordWithTab, false),
           make_preset_mut(ShortcutPresetId::kPagingTab, false),
           make_preset_mut(ShortcutPresetId::kRotateCandidateWithTab, true)},
          "tab_resolution", "keep_rotate");
    case ShortcutResolutionKind::kRestoreInherited: {
      ShortcutMutation m;
      m.op = ShortcutMutationOp::kRestoreInheritance;
      m.scope = res_scope;
      m.schema_id = res_schema_id;
      m.target = res_target;
      return ApplyMutation(m);
    }
    case ShortcutResolutionKind::kDisableInherited: {
      ShortcutMutation m;
      m.op = ShortcutMutationOp::kDisableRule;
      m.scope = res_scope;
      m.schema_id = res_schema_id;
      m.target = res_target;
      m.rule_id = !resolution.target_rule_id.empty()
                      ? resolution.target_rule_id
                      : decl_res->target_rule_id;
      m.confirm_projection = resolution.confirm_projection;
      return ApplyMutation(m);
    }
    default:
      return false;
  }
}

bool ShortcutsSettingsController::RevealItemForFocus(
    const std::string& focus_item) {
  state_.active_focus_item = focus_item;
  if (focus_item == "hk-ascii-punct" || focus_item == "hk-schema-select" ||
      focus_item.rfind("hk-switch-", 0) == 0) {
    state_.active_category = ShortcutCategory::kModes;
  } else if (focus_item == "hk-paging" || focus_item == "hk-wheel" ||
             focus_item == "hk-rotate-tab" || focus_item == "hk-select-keys") {
    state_.active_category = ShortcutCategory::kCandidates;
  } else if (focus_item.rfind("hk-ascii-", 0) == 0) {
    state_.active_category = ShortcutCategory::kAscii;
  } else if (focus_item == "sc-hk-input" || focus_item == "hk-symbol-expand") {
    state_.active_category = ShortcutCategory::kFeatures;
  } else if (focus_item == "hk-emacs" || focus_item == "hk-word-tab") {
    state_.active_category = ShortcutCategory::kEditing;
  } else if (focus_item == "hk-rule-search") {
    state_.active_category = ShortcutCategory::kRules;
  } else {
    return false;
  }
  EmitState();
  return true;
}

void ShortcutsSettingsController::ReleaseDraftToken(
    const ConfigTarget& target) {
  const ConfigTarget canon = CanonicalizeConfigTarget(target);
  const auto it = drafts_.find(canon);
  if (it != drafts_.end() && !it->second.draft_token.empty() &&
      callbacks_.coordinator) {
    callbacks_.coordinator->DiscardDraft(it->second.draft_token);
  }
  invalidated_dirty_targets_.erase(canon);
  external_dirty_targets_->erase(canon);
}

void ShortcutsSettingsController::ReleaseAllDraftTokens() {
  for (const auto& [target, draft] : drafts_) {
    if (!draft.draft_token.empty() && callbacks_.coordinator) {
      callbacks_.coordinator->DiscardDraft(draft.draft_token);
    }
  }
  invalidated_dirty_targets_.clear();
  external_dirty_targets_->clear();
}

void ShortcutsSettingsController::DiscardTarget(const ConfigTarget& target) {
  const ConfigTarget canon = CanonicalizeConfigTarget(target);
  ReleaseDraftToken(canon);
  drafts_.erase(canon);
  ++state_.draft_sequence;
  ++state_.sync_generation;
  RebuildProjectedState();
  SyncDirtyState();
  SyncLockFlags();
  EmitState();
}

void ShortcutsSettingsController::DiscardDrafts() {
  CancelPendingKeyValidation();
  ClearPendingProjectionState();
  ReleaseAllDraftTokens();
  drafts_.clear();
  state_.post_publish_conflict = false;
  ++state_.draft_sequence;
  ++state_.sync_generation;
  SetStatus("", "");
  RebuildProjectedState();
  SyncDirtyState();
  SyncLockFlags();
  EmitState();
}

void ShortcutsSettingsController::SyncDirtyState(bool emit_callback) {
  bool any = false;
  for (const auto& [t, d] : drafts_) {
    if (d.dirty && !d.mutations.empty()) {
      any = true;
      break;
    }
  }
  state_.dirty = any;
  if (emit_callback && any != last_emitted_dirty_) {
    last_emitted_dirty_ = any;
    if (callbacks_.on_dirty_changed) {
      callbacks_.on_dirty_changed(any);
    }
  }
}

void ShortcutsSettingsController::SyncLockFlags() {
  state_.target_statuses.clear();
  state_.dirty_targets.clear();
  state_.recovery_locked = false;
  state_.recovery_backup_path.clear();
  if (callbacks_.coordinator) {
    state_.active_recovery_groups =
        callbacks_.coordinator->ActiveRecoveryGroups();
    // R2-P1-08: Any corrupt, empty, or truncated recovery group locks saving
    // even when its target list is empty.
    for (const auto& grp : state_.active_recovery_groups) {
      if (grp.corrupt || grp.targets.empty() ||
          grp.expected_target_count == 0 ||
          grp.targets.size() != grp.expected_target_count) {
        state_.recovery_locked = true;
        if (state_.recovery_backup_path.empty())
          state_.recovery_backup_path = grp.backup_dir;
      }
    }
  } else {
    state_.active_recovery_groups.clear();
  }

  std::set<ConfigTarget> all_targets;
  for (const auto& [t, _] : snapshot_.documents)
    all_targets.insert(t);
  for (const auto& [t, _] : drafts_)
    all_targets.insert(t);

  for (const auto& t : all_targets) {
    ShortcutTargetStatus st;
    st.target = t;
    st.filename = ConfigTargetFilename(t);
    if (auto dit = drafts_.find(t); dit != drafts_.end()) {
      st.dirty = dit->second.dirty && !dit->second.mutations.empty();
      st.mutation_count = dit->second.mutations.size();
      st.conflict_reload_required =
          dit->second.stale || invalidated_dirty_targets_.count(t) > 0;
    }
    if (auto sit = snapshot_.documents.find(t);
        sit != snapshot_.documents.end()) {
      st.source_changed = sit->second.source_changed;
      st.ownership_conflict = sit->second.ownership_conflict;
      st.unsupported_yaml = sit->second.unsupported_yaml;
      st.diagnostic = sit->second.diagnostic;
    }
    if (callbacks_.coordinator) {
      if (callbacks_.coordinator->IsRecoveryRequired(t,
                                                     &st.recovery_backup_path)) {
        st.recovery_locked = true;
        state_.recovery_locked = true;
        if (state_.recovery_backup_path.empty())
          state_.recovery_backup_path = st.recovery_backup_path;
        callbacks_.coordinator->IsTargetInRecoveryGroup(t,
                                                        &st.recovery_group_id);
      }
      if (callbacks_.coordinator->IsTargetLockedByOtherWorkspace(
              t, kShortcutsOwner, &st.conflict_owner)) {
        st.conflict_locked = true;
      }
    }
    if (st.dirty) {
      state_.dirty_targets.push_back(st);
    }
    state_.target_statuses.push_back(std::move(st));
  }

  bool blocked = false;
  for (const auto& dt : state_.dirty_targets) {
    if (dt.recovery_locked || dt.conflict_locked ||
        dt.conflict_reload_required || dt.unsupported_yaml ||
        dt.ownership_conflict) {
      blocked = true;
      break;
    }
  }
  state_.can_apply = state_.dirty && !state_.busy && !state_.user_dir_drifted &&
                     !state_.post_publish_conflict && !blocked &&
                     !state_.error_conflict_count;
}

void ShortcutsSettingsController::RebuildProjectedState() {
  const ShortcutKeyResolver draft_resolver = BuildDraftKeyResolver();
  const ShortcutProjection proj =
      ProjectShortcutDrafts(snapshot_, drafts_, &draft_resolver);
  // P1-06: Global quick-edit surfaces read live projected global state.
  state_.global = proj.global;
  state_.switcher_hotkeys = proj.switcher_hotkeys;
  state_.paging_on_scroll = proj.paging_on_scroll;
  state_.global_impacts = proj.global_impacts;
  state_.conflicts = proj.conflicts;
  state_.error_conflict_count = 0;
  state_.review_conflict_count = 0;
  for (const auto& c : proj.conflicts) {
    if (c.severity == ShortcutConflictSeverity::kError &&
        (c.is_new_or_worsened || drafts_.empty())) {
      ++state_.error_conflict_count;
    } else if (c.severity == ShortcutConflictSeverity::kReview) {
      ++state_.review_conflict_count;
    }
  }

  const auto ps_it = proj.schemas.find(state_.selected_schema_id);
  const auto ss_it = snapshot_.schemas.find(state_.selected_schema_id);
  if (ss_it != snapshot_.schemas.end()) {
    state_.selected_schema_name = ss_it->second.target.display_name;
    state_.switches = ss_it->second.switches;
    state_.symbol_snapshot = ss_it->second.symbol_snapshot;
    state_.page_size = ss_it->second.page_size;
    state_.alternative_select_labels = ss_it->second.alternative_select_labels;
    state_.special_triggers = ss_it->second.special_triggers;
    state_.readonly_extensions = ss_it->second.readonly_extensions;
  }
  if (ps_it != proj.schemas.end()) {
    state_.effective_rules = ps_it->second.effective_rules;
    state_.selector_bindings = ps_it->second.selector_bindings;
    state_.editor_bindings = ps_it->second.editor_bindings;
    state_.navigator_bindings = ps_it->second.navigator_bindings;
    state_.chord_bindings = ps_it->second.chord_bindings;
    state_.ascii_composer_bindings = ps_it->second.ascii_composer_bindings;
    state_.ascii_switch_keys = ps_it->second.ascii_switch_keys;
    state_.ascii_good_old_caps_lock = ps_it->second.ascii_good_old_caps_lock;
    state_.ascii_inline_uppercase = ps_it->second.ascii_inline_uppercase;
    state_.ascii_inline_keypad = ps_it->second.ascii_inline_keypad;
    state_.has_local_ascii_switch_map =
        ps_it->second.has_local_ascii_switch_map;
    state_.alternative_select_keys = ps_it->second.alternative_select_keys;
    state_.symbol_snapshot.expand_key = ps_it->second.symbol_expand_key;
    state_.presets = ps_it->second.presets;
    state_.requires_projection_confirmation = ps_it->second.uses_projection;
  }
  FilterRules();
}

void ShortcutsSettingsController::FilterRules() {
  state_.filtered_rules.clear();
  const std::string q_low = ToLowerAscii(state_.search_query);
  std::set<std::string> conflict_rule_ids;
  for (const auto& c : state_.conflicts) {
    for (const auto& rid : c.rule_ids)
      conflict_rule_ids.insert(rid);
  }

  const auto& active_rules = (state_.scope == ShortcutScope::kGlobal)
                                 ? state_.global.default_effective_rules
                                 : state_.effective_rules;
  for (const auto& r : active_rules) {
    bool pass = true;
    switch (state_.rule_filter) {
      case ShortcutRuleFilter::kAll:
        break;
      case ShortcutRuleFilter::kConflicts:
        pass = (conflict_rule_ids.count(r.id) > 0);
        break;
      case ShortcutRuleFilter::kHareManaged:
        pass = (r.origin == ShortcutOrigin::kHareManaged);
        break;
      case ShortcutRuleFilter::kUserCustom:
        pass = (r.origin == ShortcutOrigin::kUserCustom);
        break;
      case ShortcutRuleFilter::kInherited:
        pass = (r.origin == ShortcutOrigin::kDefault ||
                r.origin == ShortcutOrigin::kSchema);
        break;
      case ShortcutRuleFilter::kShadowed:
        pass = r.shadowed;
        break;
      case ShortcutRuleFilter::kUnsupported:
        pass = r.unsupported || r.origin == ShortcutOrigin::kUnresolved;
        break;
    }
    if (!pass)
      continue;
    if (!q_low.empty()) {
      const std::string hay =
          r.event.canonical + " " + r.event.original + " " +
          ShortcutActionKindString(r.action.kind) + " " + r.action.payload +
          " " + r.source_path + " " + r.preset_origin;
      if (!ContainsInsensitive(hay, q_low))
        continue;
    }
    state_.filtered_rules.push_back(r);
  }
}

bool ShortcutsSettingsController::Apply() {
  SyncLockFlags();
  if (IsAnyBusy()) {
    SetStatus("error", "busy_conflict");
    EmitState();
    return false;
  }
  if (!state_.dirty || drafts_.empty())
    return false;
  if (!callbacks_.worker || !callbacks_.rime) {
    SetStatus("error", "shortcuts_unavailable");
    EmitState();
    return false;
  }
  if (CheckUserDirDrift())
    return false;
  if (state_.recovery_locked) {
    SetStatus("recovery", "recovery_required");
    EmitState();
    return false;
  }
  if (state_.post_publish_conflict) {
    SetStatus("warn", "conflict");
    EmitState();
    return false;
  }

  // Revalidate every draft revision & token before submission.
  if (callbacks_.coordinator) {
    for (const auto& [target, draft] : drafts_) {
      if (!draft.dirty)
        continue;
      if (invalidated_dirty_targets_.count(target) > 0 || draft.stale ||
          !callbacks_.coordinator->ValidateRevision(target,
                                                    draft.revision_token)) {
        SetStatus("warn", "conflict", ConfigTargetFilename(target));
        EmitState();
        return false;
      }
      std::string other;
      if (callbacks_.coordinator->IsTargetLockedByOtherWorkspace(
              target, kShortcutsOwner, &other)) {
        SetStatus("warn", "draft_conflict", other);
        EmitState();
        return false;
      }
    }
  }

  ShortcutApplyRequest req;
  req.user_dir = callbacks_.bound_user_dir.path;
  req.shared_dir = callbacks_.shared_dir;
  req.preferred_schema_id = state_.selected_schema_id;
  req.expected_dependency_fingerprint =
      snapshot_.combined_dependency_fingerprint;
  req.drafts = drafts_;
  for (const auto& [target, draft] : drafts_) {
    if (auto dit = snapshot_.documents.find(target);
        dit != snapshot_.documents.end()) {
      req.expected_snapshots[target] = dit->second.doc.file_snapshot;
      req.expected_sha256s[target] = dit->second.doc.sha256;
    }
  }

  const uint64_t submitted_seq = state_.draft_sequence;
  state_.busy = true;
  SetStatus("busy", "busy_apply");
  if (callbacks_.on_busy_changed)
    callbacks_.on_busy_changed(true, kShortcutsOwner);
  EmitState();

  auto res = std::make_shared<ShortcutApplyResult>();
  std::weak_ptr<bool> weak_alive = alive_;
  SettingsRime* rime = callbacks_.rime;

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSettingsDeploy,
      [rime, req = std::move(req), res]() {
        *res = rime->ApplyShortcuts(req);
      },
      [this, weak_alive, submitted_seq, res](bool work_ok) {
        if (weak_alive.expired())
          return;
        state_.busy = false;
        if (callbacks_.on_busy_changed)
          callbacks_.on_busy_changed(false, "");

        if (!work_ok) {
          SetStatus("error", "deploy_failed_rolled_back");
          SyncLockFlags();
          EmitState();
          return;
        }

        state_.reload_pending = res->reload_pending;
        state_.reload_failed = res->reload_failed;
        state_.backup_paths.clear();
        if (!res->backup_dir.empty()) {
          state_.backup_paths.push_back(
              ConfigurationCoordinator::WideToUtf8(res->backup_dir.wstring()));
        }

        if (res->recovery_required) {
          // R4-P1-03: Build RecoveryGroup manifest identity from ALL
          // target_results (matching the persisted manifest 1:1) rather than
          // only the failed recovery_records subset.
          std::vector<ConfigTarget> manifest_targets;
          std::set<ConfigTarget> seen_targets;
          auto push_unique_target = [&](const ConfigTarget& t) {
            const ConfigTarget canon = CanonicalizeConfigTarget(t);
            if (seen_targets.insert(canon).second) {
              manifest_targets.push_back(t);
            }
          };
          for (const auto& tr : res->target_results) {
            push_unique_target(tr.target);
          }
          if (manifest_targets.empty()) {
            for (const auto& rr : res->recovery_records) {
              push_unique_target(rr.target);
            }
          }
          if (callbacks_.coordinator && !manifest_targets.empty()) {
            RecoveryGroup grp;
            grp.group_id = res->batch_id.empty() ? "batch" : res->batch_id;
            grp.backup_dir = res->backup_dir.wstring();
            grp.manifest_path = (res->backup_dir / L"batch-manifest.txt").wstring();
            grp.targets = manifest_targets;
            grp.expected_target_count = manifest_targets.size();
            grp.manifest_sha256 = res->manifest_sha256;
            callbacks_.coordinator->MarkRecoveryGroup(grp);
          }
          for (const auto& t : manifest_targets) {
            if (HasDirtyTarget(t)) {
              invalidated_dirty_targets_.insert(t);
              external_dirty_targets_->insert(t);
            }
          }
          for (const auto& rr : res->recovery_records) {
            if (HasDirtyTarget(rr.target)) {
              invalidated_dirty_targets_.insert(rr.target);
              external_dirty_targets_->insert(rr.target);
            }
          }
          SetStatus("recovery", "recovery_required", res->diagnostic);
          SyncLockFlags();
          EmitState();
          return;
        }

        if (res->Succeeded()) {
          std::vector<ConfigTarget> committed;
          for (const auto& tr : res->target_results) {
            if (tr.published) {
              committed.push_back(tr.target);
              if (callbacks_.coordinator) {
                callbacks_.coordinator->InvalidateTarget(tr.target);
              }
            }
          }

          if (!res->all_final_snapshots_match_published) {
            // Preserve submitted draft & prohibit automatic retry on external
            // post-publication modification (SPEC-shortcuts.md §6.5).
            state_.post_publish_conflict = true;
            for (const auto& t : committed) {
              if (HasDirtyTarget(t)) {
                invalidated_dirty_targets_.insert(t);
                external_dirty_targets_->insert(t);
              }
            }
            SetStatus("warn", "conflict", res->diagnostic);
          } else {
            if (res->has_trusted_refresh && res->refreshed_snapshot.ok) {
              snapshot_ = res->refreshed_snapshot;
              IssueRevisionsForSnapshot(snapshot_);
            }
            if (submitted_seq == state_.draft_sequence) {
              ReleaseAllDraftTokens();
              drafts_.clear();
              state_.post_publish_conflict = false;
            }
            SetStatus(res->reload_pending || res->reload_failed ? "warn" : "ok",
                      ConfigTransactionCodeString(res->code), res->diagnostic);
          }

          ++state_.sync_generation;
          RebuildProjectedState();
          SyncDirtyState();
          SyncLockFlags();
          if (!committed.empty() && callbacks_.on_targets_committed) {
            callbacks_.on_targets_committed(committed);
          }
          EmitState();
          return;
        }

        if (res->rolled_back) {
          if (res->all_final_snapshots_match_original &&
              res->has_trusted_refresh && res->refreshed_snapshot.ok) {
            // Preserve drafts and refresh verified original baseline for retry.
            snapshot_ = res->refreshed_snapshot;
            IssueRevisionsForSnapshot(snapshot_);
            state_.post_publish_conflict = false;
            for (auto& [t, d] : drafts_) {
              d.stale = false;
              if (auto rit = target_revisions_.find(t);
                  rit != target_revisions_.end()) {
                d.revision_token = rit->second;
              }
            }
          } else {
            // P1-12: External modification intervened after rollback release;
            // keep draft locked/preserved and prohibit silent retry!
            state_.post_publish_conflict = true;
            for (auto& [t, d] : drafts_) {
              d.stale = true;
              invalidated_dirty_targets_.insert(t);
              external_dirty_targets_->insert(t);
            }
            SetStatus("warn", "conflict", res->diagnostic);
            SyncLockFlags();
            EmitState();
            return;
          }
        }
        SetStatus("error", ConfigTransactionCodeString(res->code),
                  res->diagnostic);
        SyncLockFlags();
        EmitState();
      },
      /*exclusive=*/true);

  if (submitted == SettingsSubmitResult::kAccepted)
    return true;
  state_.busy = false;
  if (callbacks_.on_busy_changed)
    callbacks_.on_busy_changed(false, "");
  SetStatus("error",
            submitted == SettingsSubmitResult::kBusy ? "busy_conflict"
                                                     : "deploy_failed_rolled_back");
  EmitState();
  return false;
}

void ShortcutsSettingsController::RefreshLockFlags() {
  if (!state_.loaded)
    return;
  SyncLockFlags();
  EmitState();
}

void ShortcutsSettingsController::OnTargetsInvalidated(
    const std::vector<ConfigTarget>& targets,
    bool preserve_dirty_drafts) {
  if (!state_.loaded && !state_.dirty) {
    if (targets.empty()) {
      target_revisions_.clear();
    } else {
      for (const auto& raw_t : targets) {
        target_revisions_.erase(CanonicalizeConfigTarget(raw_t));
      }
    }
    return;
  }

  bool affects_any_clean = false;
  if (targets.empty()) {
    for (const auto& [t, d] : drafts_) {
      if (preserve_dirty_drafts && d.dirty) {
        invalidated_dirty_targets_.insert(t);
        external_dirty_targets_->insert(t);
        drafts_[t].stale = true;
      }
    }
    if (!state_.dirty) {
      target_revisions_.clear();
      state_.loaded = false;
      affects_any_clean = true;
    }
  } else {
    for (const auto& raw_t : targets) {
      const ConfigTarget t = CanonicalizeConfigTarget(raw_t);
      auto dit = drafts_.find(t);
      if (dit != drafts_.end() && dit->second.dirty && preserve_dirty_drafts) {
        invalidated_dirty_targets_.insert(t);
        external_dirty_targets_->insert(t);
        dit->second.stale = true;
      } else {
        target_revisions_.erase(t);
        affects_any_clean = true;
      }
    }
    if (affects_any_clean && !state_.dirty) {
      state_.loaded = false;
    }
  }

  SyncLockFlags();
  EmitState();
}

void ShortcutsSettingsController::ScheduleDeferredRefresh() {
  deferred_refresh_ = true;
  state_.deferred_refresh = true;
}

void ShortcutsSettingsController::FlushDeferredWork() {
  if (!deferred_refresh_ || IsAnyBusy())
    return;
  deferred_refresh_ = false;
  state_.deferred_refresh = false;
  Refresh(/*reconcile_recovery=*/false, std::nullopt);
}

void ShortcutsSettingsController::SetStatus(const std::string& level,
                                            const std::string& code,
                                            const std::string& diagnostic) {
  state_.status_level = level;
  state_.status_code = code;
  state_.diagnostic = diagnostic;
}

void ShortcutsSettingsController::EmitState() {
  if (callbacks_.on_state_changed) {
    callbacks_.on_state_changed(state_);
  }
}

uint64_t ShortcutsSettingsController::ValidateKeyAsync(
    const std::string& key_text,
    ShortcutKeyPurpose purpose,
    const std::string& target_tag,
    std::function<void(const ShortcutKeyParseResult&)> on_complete) {
  if (!callbacks_.worker || !callbacks_.rime)
    return 0;
  const uint64_t seq = ++validation_seq_;
  active_validation_tags_[target_tag] = seq;
  const std::string start_schema = state_.selected_schema_id;
  const ShortcutScope start_scope = state_.scope;
  auto res = std::make_shared<ShortcutKeyParseResult>();
  std::weak_ptr<bool> weak_alive = alive_;
  SettingsRime* rime = callbacks_.rime;

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kRimeRead,
      [rime, key_text, purpose, res]() {
        *res = rime->ValidateShortcutKey(key_text, purpose);
      },
      [this, weak_alive, seq, target_tag, key_text, start_schema, start_scope,
       res, cb = std::move(on_complete)](bool work_ok) {
        if (weak_alive.expired())
          return;
        const auto it = active_validation_tags_.find(target_tag);
        if (it == active_validation_tags_.end() || it->second != seq)
          return;
        if (state_.selected_schema_id != start_schema ||
            state_.scope != start_scope) {
          active_validation_tags_.erase(it);
          return;
        }
        active_validation_tags_.erase(it);
        if (work_ok && res->ok && res->key.keycode != 0) {
          const int kc = static_cast<int>(res->key.keycode);
          const std::string canon_base = ExtractBaseKeysym(res->key.canonical);
          const std::string raw_base = ExtractBaseKeysym(key_text);
          if (!canon_base.empty()) {
            validated_keysym_to_code_[canon_base] = kc;
            validated_code_to_keysym_[kc] = canon_base;
          }
          if (!raw_base.empty()) {
            validated_keysym_to_code_[raw_base] = kc;
          }
        }
        if (cb) {
          ShortcutKeyParseResult out = *res;
          if (!work_ok && out.ok) {
            out.ok = false;
            out.code = "validation_worker_failed";
          }
          cb(out);
        }
      },
      /*exclusive=*/false);
  if (submitted != SettingsSubmitResult::kAccepted) {
    active_validation_tags_.erase(target_tag);
    return 0;
  }
  return seq;
}

void ShortcutsSettingsController::CancelPendingKeyValidation(
    const std::string& target_tag) {
  if (target_tag.empty()) {
    active_validation_tags_.clear();
  } else {
    active_validation_tags_.erase(target_tag);
  }
}

void ShortcutsSettingsController::Shutdown() {
  CancelPendingKeyValidation();
  ClearPendingProjectionState();
  validated_keysym_to_code_.clear();
  validated_code_to_keysym_.clear();
  alive_.reset();
  ReleaseAllDraftTokens();
}

}  // namespace hare
