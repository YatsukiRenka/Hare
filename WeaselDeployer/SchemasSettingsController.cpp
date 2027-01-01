// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SchemasSettingsController.h"

#include <algorithm>
#include <set>
#include <utility>

namespace hare {

namespace {

ConfigTarget DefaultConfigTarget() {
  return ConfigTarget{ConfigTargetKind::kDefault, ""};
}

std::vector<std::string> FallbackDefaultHotkeys() {
  return {"Control+grave", "Control+Shift+grave", "F4"};
}

bool IsAllowlistedDirKey(const std::string& key) {
  return key == "user" || key == "program" || key == "log";
}

}  // namespace

SchemasSettingsController::SchemasSettingsController(
    SchemasControllerCallbacks callbacks)
    : callbacks_(std::move(callbacks)),
      alive_(std::make_shared<bool>(true)),
      locked_sync_schemas_(std::make_shared<std::set<std::string>>()) {
  state_.user_dir = callbacks_.bound_user_dir.path;
  state_.default_hotkeys = FallbackDefaultHotkeys();
  if (callbacks_.coordinator) {
    std::weak_ptr<bool> weak_alive = alive_;
    auto locked = locked_sync_schemas_;
    callbacks_.coordinator->RegisterExternalDirtyChecker(
        "schemas", [weak_alive, locked](const ConfigTarget& target) {
          return !weak_alive.expired() &&
                 target.kind == ConfigTargetKind::kSchema &&
                 locked->count(target.schema_id) > 0;
        });
  }
}

bool SchemasSettingsController::EnsureLoaded() {
  if (state_.loaded || state_.loading)
    return false;
  return Refresh(/*reconcile_recovery=*/false);
}

bool SchemasSettingsController::Refresh(bool reconcile_recovery) {
  if (state_.busy || state_.loading ||
      (callbacks_.is_external_busy && callbacks_.is_external_busy()) ||
      (callbacks_.worker && callbacks_.worker->IsBusy())) {
    SetStatus("error", "busy_conflict");
    EmitState();
    return false;
  }
  if (!callbacks_.worker || !callbacks_.rime) {
    SetStatus("error", "switcher_unavailable");
    EmitState();
    return false;
  }

  state_.loading = true;
  state_.busy = true;
  state_.redeploy_guard_open = false;
  SetStatus("busy", "busy_load");
  if (callbacks_.on_busy_changed)
    callbacks_.on_busy_changed(true, "schemas");
  EmitState();

  struct LoadPayload {
    SwitcherSnapshot switcher;
    ExternalToolCatalog tools;
  };
  auto payload = std::make_shared<LoadPayload>();
  std::weak_ptr<bool> weak_alive = alive_;
  SettingsRime* rime = callbacks_.rime;
  auto discover_fn = callbacks_.discover_tools;
  const UserDirectoryResolution bound_dir = callbacks_.bound_user_dir;
  const bool preserve_draft = state_.dirty && !reconcile_recovery;

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kRimeRead,
      [rime, discover_fn, bound_dir, payload]() {
        payload->switcher = rime->ReadSwitcher();
        if (discover_fn) {
          payload->tools = discover_fn(bound_dir);
        } else {
          payload->tools = DiscoverExternalTools(bound_dir);
        }
      },
      [this, weak_alive, payload, preserve_draft,
       reconcile_recovery](bool work_ok) {
        if (weak_alive.expired())
          return;
        state_.loading = false;
        state_.busy = false;
        if (callbacks_.on_busy_changed)
          callbacks_.on_busy_changed(false, "");

        state_.tool_catalog = payload->tools;
        if (!work_ok || !payload->switcher.ok) {
          SetStatus("error",
                    payload->switcher.code.empty() ? "switcher_load_failed"
                                                   : payload->switcher.code,
                    payload->switcher.diagnostic);
          SyncLockFlags();
          EmitState();
          return;
        }

        if (reconcile_recovery && callbacks_.coordinator) {
          callbacks_.coordinator->ClearRecoveryRequired(DefaultConfigTarget());
        }

        const bool had_dirty = preserve_draft && state_.dirty;
        state_.stage8_expand_keys = payload->switcher.stage8_expand_keys;

        if (!had_dirty) {
          state_.post_publish_conflict = false;
          state_.conflict_reload_required = false;
          snapshot_ = payload->switcher;
          state_.loaded = true;
          state_.user_dir = snapshot_.user_dir.empty()
                                ? callbacks_.bound_user_dir.path
                                : snapshot_.user_dir;
          state_.fix_schema_list_order = snapshot_.fix_schema_list_order;
          state_.unsupported_yaml = snapshot_.unsupported_yaml;
          state_.default_hotkeys = snapshot_.default_hotkeys.empty()
                                       ? FallbackDefaultHotkeys()
                                       : snapshot_.default_hotkeys;

          if (callbacks_.coordinator) {
            DocumentRevision rev;
            if (callbacks_.coordinator->IssueRevision(
                    DefaultConfigTarget(), snapshot_.default_custom_snapshot,
                    snapshot_.default_custom_sha256,
                    snapshot_.dependency_fingerprint, &rev)) {
              last_revision_ = rev.token;
            } else {
              last_revision_.clear();
            }
          }

          ReleaseCoordinatorDraft();
          RestoreDraftFromSnapshot();
          SyncDirtyFlag();
          SetStatus("", "");
        } else {
          RevalidateHotkeysForEnabledDraft();
          RebuildDerivedViews();
          SetStatus("warn", "refresh_kept_draft");
        }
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
                                                     : "switcher_load_failed");
  EmitState();
  return false;
}

bool SchemasSettingsController::RefreshTools() {
  if (state_.busy || state_.tools_loading ||
      (callbacks_.is_external_busy && callbacks_.is_external_busy()) ||
      (callbacks_.worker && callbacks_.worker->IsBusy())) {
    SetStatus("error", "busy_conflict");
    EmitState();
    return false;
  }
  if (!callbacks_.worker) {
    SetStatus("error", "tools_unavailable");
    EmitState();
    return false;
  }

  state_.tools_loading = true;
  EmitState();

  auto catalog = std::make_shared<ExternalToolCatalog>();
  std::weak_ptr<bool> weak_alive = alive_;
  auto discover_fn = callbacks_.discover_tools;
  const UserDirectoryResolution bound_dir = callbacks_.bound_user_dir;

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSettingsIo,
      [discover_fn, bound_dir, catalog]() {
        *catalog = discover_fn ? discover_fn(bound_dir)
                               : DiscoverExternalTools(bound_dir);
      },
      [this, weak_alive, catalog](bool work_ok) {
        if (weak_alive.expired())
          return;
        state_.tools_loading = false;
        if (work_ok) {
          state_.tool_catalog = *catalog;
          state_.pending_tool_launch.reset();
        } else {
          SetStatus("error", "tools_refresh_failed");
        }
        EmitState();
      },
      /*exclusive=*/false);

  if (submitted == SettingsSubmitResult::kAccepted)
    return true;
  state_.tools_loading = false;
  EmitState();
  return false;
}

bool SchemasSettingsController::CanEditTarget(bool need_draft) {
  SyncLockFlags();
  if (state_.busy || !state_.loaded)
    return false;
  if (state_.recovery_locked) {
    SetStatus("recovery", "recovery_required");
    EmitState();
    return false;
  }
  if (state_.unsupported_yaml) {
    SetStatus("error", "unsupported_yaml");
    EmitState();
    return false;
  }
  if (state_.conflict_reload_required) {
    SetStatus("warn", "conflict");
    EmitState();
    return false;
  }
  if (state_.conflict_locked) {
    SetStatus("warn", "draft_conflict", state_.conflict_owner);
    EmitState();
    return false;
  }
  if (need_draft && !EnsureCoordinatorDraft())
    return false;
  return true;
}

bool SchemasSettingsController::EnsureCoordinatorDraft() {
  if (!active_draft_token_.empty())
    return true;
  if (!callbacks_.coordinator)
    return true;
  if (last_revision_.empty()) {
    SetStatus("warn", "conflict");
    EmitState();
    return false;
  }
  std::string token;
  std::string conflict_owner;
  if (!callbacks_.coordinator->BeginDraft("schemas", DefaultConfigTarget(),
                                          last_revision_, &token,
                                          &conflict_owner)) {
    SyncLockFlags();
    if (!conflict_owner.empty()) {
      state_.conflict_locked = true;
      state_.conflict_owner = conflict_owner;
      SetStatus("warn", "draft_conflict", conflict_owner);
    } else if (state_.recovery_locked) {
      SetStatus("recovery", "recovery_required");
    } else {
      SetStatus("warn", "conflict");
    }
    EmitState();
    return false;
  }
  active_draft_token_ = std::move(token);
  return true;
}

void SchemasSettingsController::ReleaseCoordinatorDraft() {
  locked_sync_schemas_->clear();
  if (!active_draft_token_.empty() && callbacks_.coordinator) {
    callbacks_.coordinator->DiscardDraft(active_draft_token_);
  }
  active_draft_token_.clear();
}

void SchemasSettingsController::RefreshLockFlags() {
  if (!state_.loaded)
    return;
  SyncLockFlags();
  EmitState();
}

void SchemasSettingsController::SyncLockFlags() {
  state_.recovery_locked = false;
  state_.recovery_backup_path.clear();
  state_.conflict_locked = false;
  state_.conflict_owner.clear();
  if (!callbacks_.coordinator)
    return;
  std::wstring bak;
  if (callbacks_.coordinator->IsRecoveryRequired(DefaultConfigTarget(), &bak)) {
    state_.recovery_locked = true;
    state_.recovery_backup_path = bak;
  }
  std::string owner;
  if (callbacks_.coordinator->IsTargetLockedByOtherWorkspace(
          DefaultConfigTarget(), "schemas", &owner)) {
    state_.conflict_locked = true;
    state_.conflict_owner = owner;
  }
}

void SchemasSettingsController::RestoreDraftFromSnapshot() {
  state_.enabled_schema_ids = snapshot_.enabled_schema_ids;
  state_.hotkeys = snapshot_.hotkeys;
  state_.page_size = snapshot_.global_page_size;
  state_.sync_page_size_schemas.clear();
  state_.hotkey_error_code.clear();
  state_.hotkey_error_detail.clear();
  state_.redeploy_guard_open = false;
  state_.reload_pending = false;
  state_.reload_failed = false;
  schemas_modified_ = false;
  hotkeys_modified_ = false;
  page_size_modified_ = false;
  RebuildDerivedViews();
}

void SchemasSettingsController::RebuildDerivedViews() {
  std::map<std::string, SwitcherSchemaItem> by_id;
  for (const auto& s : snapshot_.schemas) {
    by_id[s.schema_id] = s;
  }
  std::vector<SwitcherSchemaItem> ordered;
  std::set<std::string> enabled_set;
  int order = 0;
  for (const auto& sid : state_.enabled_schema_ids) {
    auto it = by_id.find(sid);
    if (it == by_id.end())
      continue;
    SwitcherSchemaItem item = it->second;
    item.selected = true;
    item.configured_order = order++;
    ordered.push_back(std::move(item));
    enabled_set.insert(sid);
  }
  for (const auto& s : snapshot_.schemas) {
    if (enabled_set.count(s.schema_id) > 0)
      continue;
    SwitcherSchemaItem item = s;
    item.selected = false;
    item.configured_order = -1;
    ordered.push_back(std::move(item));
  }
  state_.all_schemas = std::move(ordered);

  state_.page_size_overrides.clear();
  for (const auto& ov : snapshot_.page_size_overrides) {
    if (enabled_set.count(ov.schema_id) > 0) {
      state_.page_size_overrides.push_back(ov);
    }
  }
}

void SchemasSettingsController::RevalidateHotkeysForEnabledDraft() {
  std::set<std::string> active_set(state_.enabled_schema_ids.begin(),
                                   state_.enabled_schema_ids.end());
  std::map<std::string, std::vector<std::string>> rel_s8;
  for (const auto& [k, sids] : state_.stage8_expand_keys) {
    for (const auto& sid : sids) {
      if (active_set.count(sid) > 0)
        rel_s8[k].push_back(sid);
    }
  }
  std::string err_code;
  std::string diag;
  if (!ValidateSwitcherHotkeyList(state_.hotkeys, rel_s8, &err_code, &diag)) {
    state_.hotkey_error_code = err_code;
    state_.hotkey_error_detail = diag;
  } else {
    state_.hotkey_error_code.clear();
    state_.hotkey_error_detail.clear();
  }
}

void SchemasSettingsController::SyncDirtyFlag(bool emit_callback) {
  const bool next_dirty = schemas_modified_ || hotkeys_modified_ ||
                          page_size_modified_ ||
                          !state_.sync_page_size_schemas.empty();
  state_.dirty = next_dirty;
  if (next_dirty) {
    if (callbacks_.coordinator && !active_draft_token_.empty()) {
      if (!callbacks_.coordinator->MarkDraftDirty(active_draft_token_, true)) {
        active_draft_token_.clear();
        locked_sync_schemas_->clear();
        state_.conflict_reload_required = true;
      } else {
        *locked_sync_schemas_ = state_.sync_page_size_schemas;
      }
    } else {
      locked_sync_schemas_->clear();
    }
  } else {
    state_.redeploy_guard_open = false;
    locked_sync_schemas_->clear();
    ReleaseCoordinatorDraft();
  }
  if (emit_callback && next_dirty != last_emitted_dirty_) {
    last_emitted_dirty_ = next_dirty;
    if (callbacks_.on_dirty_changed) {
      callbacks_.on_dirty_changed(next_dirty);
    }
  }
}

void SchemasSettingsController::ToggleSchema(const std::string& schema_id,
                                             bool enabled) {
  if (!CanEditTarget(/*need_draft=*/true))
    return;
  bool known = false;
  for (const auto& s : snapshot_.schemas) {
    if (s.schema_id == schema_id) {
      known = true;
      break;
    }
  }
  if (!known)
    return;

  auto& list = state_.enabled_schema_ids;
  auto it = std::find(list.begin(), list.end(), schema_id);
  if (enabled) {
    if (it == list.end())
      list.push_back(schema_id);
  } else {
    if (it != list.end())
      list.erase(it);
    state_.sync_page_size_schemas.erase(schema_id);
  }

  ++state_.draft_revision;
  schemas_modified_ = (list != snapshot_.enabled_schema_ids);
  RebuildDerivedViews();
  RevalidateHotkeysForEnabledDraft();
  if (list.empty()) {
    SetStatus("error", "schema_list_empty");
  } else if (state_.status_code == "schema_list_empty") {
    SetStatus("", "");
  }
  SyncDirtyFlag();
  EmitState();
}

void SchemasSettingsController::MoveEnabledSchema(const std::string& schema_id,
                                                  int delta) {
  if (delta == 0 || !CanEditTarget(/*need_draft=*/true))
    return;
  auto& list = state_.enabled_schema_ids;
  auto it = std::find(list.begin(), list.end(), schema_id);
  if (it == list.end())
    return;
  const int cur = static_cast<int>(std::distance(list.begin(), it));
  const int next = cur + (delta < 0 ? -1 : 1);
  if (next < 0 || next >= static_cast<int>(list.size()))
    return;
  std::swap(list[static_cast<size_t>(cur)], list[static_cast<size_t>(next)]);

  ++state_.draft_revision;
  schemas_modified_ = (list != snapshot_.enabled_schema_ids);
  RebuildDerivedViews();
  SyncDirtyFlag();
  EmitState();
}

bool SchemasSettingsController::SetHotkeys(
    const std::vector<std::string>& hotkeys) {
  if (!CanEditTarget(/*need_draft=*/true))
    return false;
  std::set<std::string> active_set(state_.enabled_schema_ids.begin(),
                                   state_.enabled_schema_ids.end());
  std::map<std::string, std::vector<std::string>> rel_s8;
  for (const auto& [k, sids] : state_.stage8_expand_keys) {
    for (const auto& sid : sids) {
      if (active_set.count(sid) > 0)
        rel_s8[k].push_back(sid);
    }
  }
  std::string err_code;
  std::string diag;
  if (!ValidateSwitcherHotkeyList(hotkeys, rel_s8, &err_code, &diag)) {
    state_.hotkey_error_code = err_code;
    state_.hotkey_error_detail = diag;
    SetStatus("error", err_code == "key_conflict" ? "key_conflict"
                                                  : "invalid_key",
              diag);
    EmitState();
    return false;
  }

  state_.hotkeys = hotkeys;
  state_.hotkey_error_code.clear();
  state_.hotkey_error_detail.clear();
  ++state_.draft_revision;
  hotkeys_modified_ = (state_.hotkeys != snapshot_.hotkeys);
  if (state_.status_code == "invalid_key" ||
      state_.status_code == "key_conflict") {
    SetStatus("", "");
  }
  SyncDirtyFlag();
  EmitState();
  return true;
}

bool SchemasSettingsController::AddHotkey(const std::string& hotkey) {
  if (!CanEditTarget(/*need_draft=*/true))
    return false;
  std::string err;
  if (!ValidateRimeHotkey(hotkey, &err)) {
    state_.hotkey_error_code = "invalid_key";
    state_.hotkey_error_detail = err;
    SetStatus("error", "invalid_key", err);
    EmitState();
    return false;
  }
  auto next = state_.hotkeys;
  if (std::find(next.begin(), next.end(), hotkey) != next.end()) {
    state_.hotkey_error_code = "duplicate_key";
    state_.hotkey_error_detail = hotkey;
    SetStatus("error", "invalid_key", "duplicate_key");
    EmitState();
    return false;
  }
  next.push_back(hotkey);
  return SetHotkeys(next);
}

void SchemasSettingsController::RemoveHotkey(size_t index) {
  if (!CanEditTarget(/*need_draft=*/true))
    return;
  if (index >= state_.hotkeys.size())
    return;
  state_.hotkeys.erase(state_.hotkeys.begin() + static_cast<ptrdiff_t>(index));
  ++state_.draft_revision;
  hotkeys_modified_ = (state_.hotkeys != snapshot_.hotkeys);
  RevalidateHotkeysForEnabledDraft();
  SyncDirtyFlag();
  EmitState();
}

void SchemasSettingsController::ResetDefaultHotkeys() {
  const auto defaults = snapshot_.default_hotkeys.empty()
                            ? FallbackDefaultHotkeys()
                            : snapshot_.default_hotkeys;
  SetHotkeys(defaults);
}

void SchemasSettingsController::SetPageSize(int page_size) {
  if (!CanEditTarget(/*need_draft=*/true))
    return;
  const int clamped = std::clamp(page_size, kMinPageSize, kMaxPageSize);
  state_.page_size = clamped;
  ++state_.draft_revision;
  page_size_modified_ = (state_.page_size != snapshot_.global_page_size);
  SyncDirtyFlag();
  EmitState();
}

bool SchemasSettingsController::ToggleSyncPageSizeSchema(
    const std::string& schema_id,
    bool sync) {
  if (!CanEditTarget(/*need_draft=*/true))
    return false;
  if (std::find(state_.enabled_schema_ids.begin(),
                state_.enabled_schema_ids.end(),
                schema_id) == state_.enabled_schema_ids.end()) {
    if (!state_.dirty)
      ReleaseCoordinatorDraft();
    return false;
  }
  if (sync) {
    if (callbacks_.coordinator) {
      const ConfigTarget sc_target{ConfigTargetKind::kSchema, schema_id};
      std::wstring sc_bak;
      if (callbacks_.coordinator->IsRecoveryRequired(sc_target, &sc_bak)) {
        if (!state_.dirty)
          ReleaseCoordinatorDraft();
        state_.recovery_locked = true;
        state_.recovery_backup_path = sc_bak;
        SetStatus("recovery", "recovery_required", schema_id);
        EmitState();
        return false;
      }
      std::string owner;
      if (callbacks_.coordinator->IsTargetLockedByOtherWorkspace(
              sc_target, "schemas", &owner)) {
        if (!state_.dirty)
          ReleaseCoordinatorDraft();
        SetStatus("warn", "draft_conflict", owner);
        EmitState();
        return false;
      }
    }
    state_.sync_page_size_schemas.insert(schema_id);
  } else {
    state_.sync_page_size_schemas.erase(schema_id);
  }
  ++state_.draft_revision;
  SyncDirtyFlag();
  EmitState();
  return true;
}

void SchemasSettingsController::SetSchemaSearchQuery(
    const std::string& query) {
  state_.schema_search_query = query;
  EmitState();
}

void SchemasSettingsController::SetDetailSchema(const std::string& schema_id) {
  state_.detail_schema_id = schema_id;
  EmitState();
}

void SchemasSettingsController::DiscardDraft() {
  ++state_.draft_revision;
  ReleaseCoordinatorDraft();
  RestoreDraftFromSnapshot();
  if (!last_revision_.empty()) {
    state_.conflict_reload_required = false;
    state_.post_publish_conflict = false;
  }
  SyncDirtyFlag();
  SyncLockFlags();
  SetStatus("", "");
  EmitState();
}

bool SchemasSettingsController::CheckUserDirDrift() {
  if (!callbacks_.resolve_live_user_dir || !callbacks_.bound_user_dir.ok())
    return false;
  const UserDirectoryResolution live = callbacks_.resolve_live_user_dir();
  if (!live.ok() || !PathsEqualOrdinal(live.path, callbacks_.bound_user_dir.path)) {
    state_.user_dir_drifted = true;
    SetStatus("error", "user_dir_changed");
    EmitState();
    return true;
  }
  return false;
}

bool SchemasSettingsController::Apply() {
  SyncLockFlags();
  if (state_.busy || !state_.dirty ||
      (callbacks_.is_external_busy && callbacks_.is_external_busy()) ||
      (callbacks_.worker && callbacks_.worker->IsBusy())) {
    if (state_.busy || (callbacks_.worker && callbacks_.worker->IsBusy())) {
      SetStatus("error", "busy_conflict");
      EmitState();
    }
    return false;
  }
  if (!callbacks_.worker || !callbacks_.rime) {
    SetStatus("error", "switcher_unavailable");
    EmitState();
    return false;
  }
  if (state_.recovery_locked) {
    SetStatus("recovery", "recovery_required");
    EmitState();
    return false;
  }
  if (state_.conflict_reload_required ||
      (callbacks_.coordinator && last_revision_.empty())) {
    SetStatus("warn", "conflict");
    EmitState();
    return false;
  }
  if (state_.conflict_locked) {
    SetStatus("warn", "draft_conflict", state_.conflict_owner);
    EmitState();
    return false;
  }
  if (CheckUserDirDrift())
    return false;
  if (state_.enabled_schema_ids.empty()) {
    SetStatus("error", "schema_list_empty");
    EmitState();
    return false;
  }
  RevalidateHotkeysForEnabledDraft();
  if (!state_.hotkey_error_code.empty()) {
    SetStatus("error",
              state_.hotkey_error_code == "key_conflict" ? "key_conflict"
                                                         : "invalid_key",
              state_.hotkey_error_detail);
    EmitState();
    return false;
  }
  if (state_.page_size < kMinPageSize || state_.page_size > kMaxPageSize) {
    SetStatus("error", "page_size_invalid");
    EmitState();
    return false;
  }

  if (callbacks_.coordinator) {
    for (const auto& sid : state_.sync_page_size_schemas) {
      const ConfigTarget sc_target{ConfigTargetKind::kSchema, sid};
      std::wstring sc_bak;
      if (callbacks_.coordinator->IsRecoveryRequired(sc_target, &sc_bak)) {
        state_.recovery_locked = true;
        state_.recovery_backup_path = sc_bak;
        SetStatus("recovery", "recovery_required", sid);
        EmitState();
        return false;
      }
      std::string owner;
      if (callbacks_.coordinator->IsTargetLockedByOtherWorkspace(
              sc_target, "schemas", &owner)) {
        SetStatus("warn", "draft_conflict", owner);
        EmitState();
        return false;
      }
    }
  }

  if (!EnsureCoordinatorDraft())
    return false;

  SwitcherApplyRequest req;
  req.user_dir = callbacks_.bound_user_dir.path;
  req.shared_dir = callbacks_.shared_dir;
  req.expected_default_snapshot = snapshot_.default_custom_snapshot;
  req.expected_default_sha256 = snapshot_.default_custom_sha256;
  req.expected_dependency_fingerprint = snapshot_.dependency_fingerprint;
  req.expected_schema_custom_baselines = snapshot_.schema_custom_baselines;
  req.changes.update_schema_list = schemas_modified_;
  req.changes.enabled_schema_ids = state_.enabled_schema_ids;
  req.changes.update_hotkeys = hotkeys_modified_;
  req.changes.hotkeys = state_.hotkeys;
  req.changes.update_page_size = page_size_modified_;
  req.changes.page_size = state_.page_size;
  req.changes.sync_page_size_schemas.assign(
      state_.sync_page_size_schemas.begin(),
      state_.sync_page_size_schemas.end());

  const uint64_t submitted_revision = state_.draft_revision;
  state_.redeploy_guard_open = false;
  state_.busy = true;
  SetStatus("busy", "busy_apply");
  if (callbacks_.on_busy_changed)
    callbacks_.on_busy_changed(true, "schemas");
  EmitState();

  auto apply_res = std::make_shared<SwitcherApplyResult>();
  std::weak_ptr<bool> weak_alive = alive_;
  SettingsRime* rime = callbacks_.rime;

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSettingsDeploy,
      [rime, req = std::move(req), apply_res]() {
        *apply_res = rime->ApplySwitcher(req);
      },
      [this, weak_alive, submitted_revision, apply_res](bool work_ok) {
        if (weak_alive.expired())
          return;
        state_.busy = false;
        if (callbacks_.on_busy_changed)
          callbacks_.on_busy_changed(false, "");

        if (!work_ok) {
          SetStatus("error", "deploy_failed_rolled_back");
          EmitState();
          return;
        }

        const SwitcherApplyResult& res = *apply_res;
        const bool ok = res.Succeeded();
        const bool matches_rev = (submitted_revision == state_.draft_revision);
        state_.reload_pending = res.reload_pending;
        state_.reload_failed =
            res.reload_failed ||
            (res.code == ConfigTransactionCode::kReloadFailed);

        const std::wstring bak = !res.backup_file.empty()
                                     ? res.backup_file.wstring()
                                     : res.backup_dir.wstring();

        if (res.recovery_required) {
          ReleaseCoordinatorDraft();
          last_revision_.clear();
          std::wstring combined_bak = bak;
          if (callbacks_.coordinator) {
            callbacks_.coordinator->InvalidateTarget(DefaultConfigTarget());
            for (const auto& sid : res.synced_page_size_schemas) {
              callbacks_.coordinator->InvalidateTarget(
                  {ConfigTargetKind::kSchema, sid});
            }
            if (!res.recovery_targets.empty()) {
              combined_bak.clear();
              for (const auto& rec : res.recovery_targets) {
                const std::wstring rec_bak =
                    !rec.backup_path.empty() ? rec.backup_path : bak;
                callbacks_.coordinator->MarkRecoveryRequired(rec.target,
                                                             rec_bak);
                callbacks_.coordinator->InvalidateTarget(rec.target);
                if (!rec_bak.empty()) {
                  if (!combined_bak.empty())
                    combined_bak += L"; ";
                  combined_bak += rec_bak;
                }
              }
            } else {
              callbacks_.coordinator->MarkRecoveryRequired(
                  DefaultConfigTarget(), bak);
            }
          }
          state_.recovery_locked = true;
          state_.recovery_backup_path = combined_bak;
          SetStatus("recovery", "recovery_required", res.diagnostic);
          EmitState();
          return;
        }

        if (ok) {
          if (res.code != ConfigTransactionCode::kUnchanged &&
              callbacks_.coordinator) {
            callbacks_.coordinator->InvalidateTarget(DefaultConfigTarget());
            for (const auto& sid : res.synced_page_size_schemas) {
              callbacks_.coordinator->InvalidateTarget(
                  {ConfigTargetKind::kSchema, sid});
            }
          }
          if (!res.final_snapshot_matches_published) {
            state_.post_publish_conflict = true;
            state_.conflict_reload_required = true;
            active_draft_token_.clear();
            locked_sync_schemas_->clear();
            last_revision_.clear();
            SetStatus("warn", "conflict", res.diagnostic);
          } else {
            if (res.refreshed_snapshot.ok) {
              snapshot_ = res.refreshed_snapshot;
              state_.fix_schema_list_order = snapshot_.fix_schema_list_order;
              state_.unsupported_yaml = snapshot_.unsupported_yaml;
              state_.stage8_expand_keys = snapshot_.stage8_expand_keys;
              if (callbacks_.coordinator &&
                  res.code != ConfigTransactionCode::kUnchanged) {
                DocumentRevision dr;
                if (callbacks_.coordinator->IssueRevision(
                        DefaultConfigTarget(),
                        snapshot_.default_custom_snapshot,
                        snapshot_.default_custom_sha256,
                        snapshot_.dependency_fingerprint, &dr)) {
                  last_revision_ = dr.token;
                } else {
                  last_revision_.clear();
                }
              }
            }
            if (matches_rev) {
              ReleaseCoordinatorDraft();
              state_.enabled_schema_ids = snapshot_.enabled_schema_ids;
              state_.hotkeys = snapshot_.hotkeys;
              state_.page_size = snapshot_.global_page_size;
              state_.sync_page_size_schemas.clear();
              schemas_modified_ = false;
              hotkeys_modified_ = false;
              page_size_modified_ = false;
              RebuildDerivedViews();
              RevalidateHotkeysForEnabledDraft();
              SyncDirtyFlag();
            }
            SetStatus(state_.reload_failed || state_.reload_pending ? "warn"
                                                                    : "ok",
                      ConfigTransactionCodeString(res.code), res.diagnostic);
          }
          if (res.code != ConfigTransactionCode::kUnchanged &&
              callbacks_.on_switcher_committed) {
            callbacks_.on_switcher_committed();
          }
        } else {
          if (res.code == ConfigTransactionCode::kConflict) {
            if (callbacks_.coordinator) {
              callbacks_.coordinator->InvalidateTarget(DefaultConfigTarget());
            }
            last_revision_.clear();
            active_draft_token_.clear();
            locked_sync_schemas_->clear();
            state_.conflict_reload_required = true;
          }
          SetStatus("error", ConfigTransactionCodeString(res.code),
                    res.diagnostic);
        }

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

bool SchemasSettingsController::RequestRedeployOnly() {
  if (state_.busy) {
    SetStatus("error", "busy_conflict");
    EmitState();
    return false;
  }
  if (state_.dirty) {
    state_.redeploy_guard_open = true;
    EmitState();
    return true;
  }
  return ExecuteRedeployJob();
}

bool SchemasSettingsController::ConfirmRedeploySavedOnly() {
  state_.redeploy_guard_open = false;
  return ExecuteRedeployJob();
}

void SchemasSettingsController::CancelRedeployGuard() {
  if (!state_.redeploy_guard_open)
    return;
  state_.redeploy_guard_open = false;
  EmitState();
}

bool SchemasSettingsController::ExecuteRedeployJob() {
  if (state_.busy ||
      (callbacks_.is_external_busy && callbacks_.is_external_busy()) ||
      (callbacks_.worker && callbacks_.worker->IsBusy())) {
    SetStatus("error", "busy_conflict");
    EmitState();
    return false;
  }
  if (!callbacks_.worker || !callbacks_.rime) {
    SetStatus("error", "deploy_failed");
    EmitState();
    return false;
  }
  if (CheckUserDirDrift())
    return false;

  state_.busy = true;
  SetStatus("busy", "busy_redeploy");
  if (callbacks_.on_busy_changed)
    callbacks_.on_busy_changed(true, "deploy");
  EmitState();

  struct RedeployPayload {
    WorkspaceRedeployResult redeploy;
    bool has_switcher = false;
    SwitcherSnapshot switcher;
    bool has_tools = false;
    ExternalToolCatalog tools;
  };
  auto payload = std::make_shared<RedeployPayload>();
  std::weak_ptr<bool> weak_alive = alive_;
  SettingsRime* rime = callbacks_.rime;
  auto discover_fn = callbacks_.discover_tools;
  const UserDirectoryResolution bound_dir = callbacks_.bound_user_dir;

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSettingsDeploy,
      [rime, discover_fn, bound_dir, payload]() {
        payload->redeploy = rime->RedeployWorkspace();
        if (payload->redeploy.Succeeded()) {
          payload->switcher = rime->ReadSwitcher();
          payload->has_switcher = true;
          payload->tools = discover_fn ? discover_fn(bound_dir)
                                       : DiscoverExternalTools(bound_dir);
          payload->has_tools = true;
        }
      },
      [this, weak_alive, payload](bool work_ok) {
        if (weak_alive.expired())
          return;
        state_.busy = false;
        if (callbacks_.on_busy_changed)
          callbacks_.on_busy_changed(false, "");

        if (!work_ok) {
          SetStatus("error", "deploy_failed");
          EmitState();
          return;
        }
        const WorkspaceRedeployResult& res = payload->redeploy;
        const bool next_reload_pending = res.reload_pending;
        const bool next_reload_failed =
            res.reload_failed ||
            (res.code == ConfigTransactionCode::kReloadFailed);
        if (res.Succeeded()) {
          if (payload->has_tools) {
            state_.tool_catalog = payload->tools;
          }
          if (payload->has_switcher && payload->switcher.ok) {
            state_.stage8_expand_keys = payload->switcher.stage8_expand_keys;
            if (!state_.dirty) {
              state_.post_publish_conflict = false;
              state_.conflict_reload_required = false;
              snapshot_ = payload->switcher;
              state_.loaded = true;
              state_.user_dir = snapshot_.user_dir.empty()
                                    ? callbacks_.bound_user_dir.path
                                    : snapshot_.user_dir;
              state_.fix_schema_list_order = snapshot_.fix_schema_list_order;
              state_.unsupported_yaml = snapshot_.unsupported_yaml;
              state_.default_hotkeys = snapshot_.default_hotkeys.empty()
                                           ? FallbackDefaultHotkeys()
                                           : snapshot_.default_hotkeys;
              if (callbacks_.coordinator) {
                DocumentRevision rev;
                if (callbacks_.coordinator->IssueRevision(
                        DefaultConfigTarget(),
                        snapshot_.default_custom_snapshot,
                        snapshot_.default_custom_sha256,
                        snapshot_.dependency_fingerprint, &rev)) {
                  last_revision_ = rev.token;
                } else {
                  last_revision_.clear();
                }
              }
              ReleaseCoordinatorDraft();
              RestoreDraftFromSnapshot();
              SyncDirtyFlag();
            } else {
              RevalidateHotkeysForEnabledDraft();
              RebuildDerivedViews();
            }
          } else if (payload->has_switcher && !payload->switcher.ok &&
                     !state_.dirty) {
            state_.loaded = false;
            last_revision_.clear();
          }
          state_.reload_pending = next_reload_pending;
          state_.reload_failed = next_reload_failed;
          SetStatus(state_.reload_failed || state_.reload_pending ? "warn"
                                                                  : "ok",
                    "redeploy_ok", res.diagnostic);
          SyncLockFlags();
          if (callbacks_.on_workspace_redeployed) {
            callbacks_.on_workspace_redeployed();
          }
        } else {
          state_.reload_pending = next_reload_pending;
          state_.reload_failed = next_reload_failed;
          SetStatus("error", ConfigTransactionCodeString(res.code),
                    res.diagnostic);
        }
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
                                                     : "deploy_failed");
  EmitState();
  return false;
}

bool SchemasSettingsController::RequestLaunchTool(
    const std::string& launch_token) {
  for (const auto& tool : state_.tool_catalog.tools) {
    if (tool.launch_token == launch_token) {
      if (tool.requires_confirmation) {
        state_.pending_tool_launch = tool;
        EmitState();
        return true;
      }
      return LaunchToolOnWorker(launch_token, /*confirmed=*/false);
    }
  }
  SetStatus("error", "tool_not_found");
  EmitState();
  return false;
}

bool SchemasSettingsController::ConfirmLaunchTool() {
  if (!state_.pending_tool_launch.has_value())
    return false;
  const std::string token = state_.pending_tool_launch->launch_token;
  state_.pending_tool_launch.reset();
  return LaunchToolOnWorker(token, /*confirmed=*/true);
}

void SchemasSettingsController::CancelLaunchTool() {
  if (!state_.pending_tool_launch.has_value())
    return;
  state_.pending_tool_launch.reset();
  EmitState();
}

bool SchemasSettingsController::LaunchToolOnWorker(const std::string& token,
                                                   bool confirmed) {
  if (!callbacks_.worker) {
    SetStatus("error", "tool_launch_failed");
    EmitState();
    return false;
  }
  const ExternalToolCatalog catalog = state_.tool_catalog;
  auto launch_fn = callbacks_.launch_tool;
  auto res = std::make_shared<ExternalToolLaunchResult>();
  std::weak_ptr<bool> weak_alive = alive_;

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSettingsIo,
      [catalog, token, confirmed, launch_fn, res]() {
        *res = launch_fn ? launch_fn(catalog, token, confirmed)
                         : LaunchExternalTool(catalog, token, confirmed);
      },
      [this, weak_alive, res](bool work_ok) {
        if (weak_alive.expired())
          return;
        if (!work_ok || !res->ok) {
          SetStatus("error",
                    res->code.empty() ? "tool_launch_failed" : res->code,
                    res->diagnostic);
        } else {
          SetStatus("ok", "tool_launched");
        }
        EmitState();
      },
      /*exclusive=*/false);

  if (submitted == SettingsSubmitResult::kAccepted)
    return true;
  SetStatus("error", "tool_launch_failed");
  EmitState();
  return false;
}

bool SchemasSettingsController::OpenDirectory(const std::string& dir_key) {
  if (!IsAllowlistedDirKey(dir_key)) {
    SetStatus("error", "open_dir_invalid", dir_key);
    EmitState();
    return false;
  }
  std::string diag;
  const bool ok =
      callbacks_.open_directory && callbacks_.open_directory(dir_key, &diag);
  if (!ok) {
    SetStatus("error", "open_dir_failed",
              diag.empty() ? "open_dir_unavailable" : diag);
  } else {
    SetStatus("ok", "open_dir_ok", dir_key);
  }
  EmitState();
  return ok;
}

void SchemasSettingsController::OnTargetsInvalidated(
    const std::vector<ConfigTarget>& targets,
    bool preserve_dirty_drafts) {
  bool affects_default = targets.empty();
  for (const auto& t : targets) {
    if (t.kind == ConfigTargetKind::kDefault)
      affects_default = true;
  }
  if (!preserve_dirty_drafts && affects_default) {
    ReleaseCoordinatorDraft();
    last_revision_.clear();
    state_.loaded = false;
  } else if (preserve_dirty_drafts && !state_.dirty) {
    state_.loaded = false;
  }
  SyncLockFlags();
  EmitState();
}

void SchemasSettingsController::SetStatus(const std::string& level,
                                          const std::string& code,
                                          const std::string& diagnostic) {
  state_.status_level = level;
  state_.status_code = code;
  state_.diagnostic = diagnostic;
}

void SchemasSettingsController::EmitState() {
  if (callbacks_.on_state_changed) {
    callbacks_.on_state_changed(state_);
  }
}

void SchemasSettingsController::Shutdown() {
  alive_.reset();
  ReleaseCoordinatorDraft();
}

}  // namespace hare
