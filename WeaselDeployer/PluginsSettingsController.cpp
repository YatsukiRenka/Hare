// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "PluginsSettingsController.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <utility>

namespace hare {

namespace {

std::string ToLowerAscii(std::string s) {
  for (char& ch : s) {
    if (ch >= 'A' && ch <= 'Z')
      ch = static_cast<char>(ch - 'A' + 'a');
  }
  return s;
}

bool ContainsCaseInsensitive(const std::string& haystack,
                             const std::string& needle_lower) {
  if (needle_lower.empty())
    return true;
  return ToLowerAscii(haystack).find(needle_lower) != std::string::npos;
}

bool IsSymbolStatusSuccess(SymbolDeployStatus st) {
  return st == SymbolDeployStatus::kOk ||
         st == SymbolDeployStatus::kUnchanged ||
         st == SymbolDeployStatus::kSavedPendingReload ||
         st == SymbolDeployStatus::kReloadFailed;
}

std::string FindConflictReasonForKey(const SymbolSettingsSnapshot& snap,
                                     const std::string& key) {
  for (const auto& opt : snap.available_keys) {
    if (opt.key == key && !opt.available)
      return opt.conflict_reason;
  }
  return {};
}

bool IsSymbolSnapshotEditable(const SymbolSettingsSnapshot& snap) {
  return snap.ok && snap.modules_present &&
         (snap.ownership == SymbolOwnershipStatus::kAbsent ||
          snap.ownership == SymbolOwnershipStatus::kManaged);
}

}  // namespace

PluginsSettingsController::PluginsSettingsController(
    PluginsControllerCallbacks callbacks)
    : callbacks_(std::move(callbacks)), alive_(std::make_shared<bool>(true)) {}

ConfigTarget PluginsSettingsController::ActiveTarget() const {
  return ConfigTarget{ConfigTargetKind::kSchema, state_.selected_schema_id};
}

bool PluginsSettingsController::EnsureLoaded() {
  if (state_.loaded || state_.loading)
    return false;
  return Refresh(/*reconcile_recovery=*/false);
}

bool PluginsSettingsController::Refresh(bool reconcile_recovery) {
  std::optional<ConfigTarget> rec_target;
  if (reconcile_recovery && !state_.selected_schema_id.empty()) {
    rec_target = ActiveTarget();
  }
  return LoadSchemaBundle(state_.selected_schema_id, /*reload_catalog=*/true,
                          std::move(rec_target));
}

bool PluginsSettingsController::LoadSchemaBundle(
    const std::string& requested_schema_id,
    bool reload_catalog,
    std::optional<ConfigTarget> reconcile_recovery_target) {
  if (state_.busy || state_.loading ||
      (callbacks_.is_external_busy && callbacks_.is_external_busy()) ||
      (callbacks_.worker && callbacks_.worker->IsBusy())) {
    SetStatus("error", "busy_conflict");
    EmitState();
    return false;
  }
  if (!callbacks_.worker || !callbacks_.rime) {
    SetStatus("error", "plugins_unavailable");
    EmitState();
    return false;
  }

  state_.loading = true;
  state_.busy = true;
  state_.pending_schema_switch.clear();
  SetStatus("busy", "busy_load");
  if (callbacks_.on_busy_changed)
    callbacks_.on_busy_changed(true, "plugins");
  EmitState();

  struct BundleResult {
    SchemaCatalogResult catalog;
    std::string chosen_schema_id;
    PluginSnapshot plugin_snap;
    SymbolSettingsSnapshot symbol_snap;
  };
  auto res = std::make_shared<BundleResult>();
  std::weak_ptr<bool> weak_alive = alive_;
  SettingsRime* rime = callbacks_.rime;
  const std::string coord_selected =
      callbacks_.coordinator ? callbacks_.coordinator->SelectedSchemaId()
                             : std::string();
  const auto existing_schemas = state_.schemas;

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kRimeRead,
      [rime, reload_catalog, requested_schema_id, coord_selected,
       existing_schemas, res]() {
        std::vector<SchemaTarget> schemas = existing_schemas;
        if (reload_catalog || schemas.empty()) {
          res->catalog = rime->ReadSchemaCatalog();
          if (!res->catalog.ok)
            return;
          schemas = res->catalog.schemas;
        } else {
          res->catalog.ok = true;
          res->catalog.schemas = schemas;
        }

        auto is_known = [&](const std::string& id) {
          if (id.empty())
            return false;
          for (const auto& s : schemas) {
            if (s.schema_id == id)
              return true;
          }
          return false;
        };

        if (is_known(requested_schema_id)) {
          res->chosen_schema_id = requested_schema_id;
        } else if (is_known(coord_selected)) {
          res->chosen_schema_id = coord_selected;
        } else if (is_known(res->catalog.selected_schema_id)) {
          res->chosen_schema_id = res->catalog.selected_schema_id;
        } else if (!schemas.empty()) {
          res->chosen_schema_id = schemas.front().schema_id;
        }
        if (res->chosen_schema_id.empty())
          return;

        res->plugin_snap = rime->ReadPlugins(res->chosen_schema_id);
        if (res->plugin_snap.symbol_snapshot.ok) {
          res->symbol_snap = res->plugin_snap.symbol_snapshot;
        } else {
          SymbolReadRequest sreq;
          sreq.schema_id = res->chosen_schema_id;
          res->symbol_snap = rime->ReadSymbols(sreq);
        }
      },
      [this, weak_alive, res, reload_catalog,
       reconcile_recovery_target](bool work_ok) {
        if (weak_alive.expired())
          return;
        state_.loading = false;
        state_.busy = false;
        if (callbacks_.on_busy_changed)
          callbacks_.on_busy_changed(false, "");

        if (!work_ok || !res->catalog.ok) {
          SetStatus("error",
                    res->catalog.error_code.empty() ? "plugins_load_failed"
                                                    : res->catalog.error_code);
          SyncLockFlags();
          EmitState();
          return;
        }

        const bool rec_matches_chosen =
            reconcile_recovery_target.has_value() &&
            !res->chosen_schema_id.empty() &&
            res->chosen_schema_id == reconcile_recovery_target->schema_id;
        if (rec_matches_chosen && !res->plugin_snap.ok) {
          SetStatus("error", res->plugin_snap.code.empty()
                                 ? "plugins_load_failed"
                                 : res->plugin_snap.code,
                    res->plugin_snap.diagnostic);
          SyncLockFlags();
          EmitState();
          return;
        }
        if (rec_matches_chosen && res->plugin_snap.ok &&
            callbacks_.coordinator) {
          callbacks_.coordinator->ClearRecoveryRequired(
              *reconcile_recovery_target);
        }

        if (reload_catalog || state_.schemas.empty()) {
          state_.schemas = res->catalog.schemas;
        }
        state_.selected_schema_id = res->chosen_schema_id;
        state_.selected_schema_name = res->chosen_schema_id;
        for (const auto& s : state_.schemas) {
          if (s.schema_id == res->chosen_schema_id) {
            state_.selected_schema_name = s.display_name;
            break;
          }
        }
        if (callbacks_.coordinator && !state_.selected_schema_id.empty()) {
          callbacks_.coordinator->SetSelectedSchemaId(
              state_.selected_schema_id);
        }

        if (state_.selected_schema_id.empty()) {
          state_.loaded = true;
          ReleaseAllDrafts();
          SyncDirtyFlag();
          SetStatus("warn", "no_schemas");
          EmitState();
          return;
        }

        plugin_snap_ = res->plugin_snap;
        symbol_snap_ = res->symbol_snap;
        state_.loaded = true;
        state_.target_filename = plugin_snap_.target_filename.empty()
                                     ? (state_.selected_schema_id +
                                        ".custom.yaml")
                                     : plugin_snap_.target_filename;

        if (callbacks_.coordinator && plugin_snap_.ok) {
          DocumentRevision rev;
          if (callbacks_.coordinator->IssueRevision(
                  ActiveTarget(), plugin_snap_.source_snapshot,
                  plugin_snap_.source_sha256,
                  plugin_snap_.combined_dependency_fingerprint, &rev)) {
            last_revision_ = rev.token;
            state_.post_publish_conflict = false;
            state_.conflict_reload_required = false;
          } else {
            last_revision_.clear();
          }
        } else {
          last_revision_.clear();
        }

        ReleaseAllDrafts();
        RestoreFromSnapshots();
        SyncDirtyFlag();
        SyncLockFlags();
        if (!plugin_snap_.ok && !symbol_snap_.ok) {
          SetStatus("error", plugin_snap_.code.empty() ? "plugins_load_failed"
                                                       : plugin_snap_.code,
                    plugin_snap_.diagnostic);
        } else {
          SetStatus("", "");
        }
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
                                                     : "plugins_load_failed");
  EmitState();
  return false;
}

bool PluginsSettingsController::RequestSelectSchema(
    const std::string& schema_id) {
  if (schema_id.empty() || schema_id == state_.selected_schema_id)
    return true;
  if (state_.dirty) {
    state_.pending_schema_switch = schema_id;
    EmitState();
    return true;
  }
  return LoadSchemaBundle(schema_id, /*reload_catalog=*/false);
}

bool PluginsSettingsController::ConfirmSchemaSwitchDiscard() {
  if (state_.pending_schema_switch.empty())
    return false;
  const std::string next = state_.pending_schema_switch;
  state_.pending_schema_switch.clear();
  ++state_.draft_revision;
  ReleaseAllDrafts();
  RestoreFromSnapshots();
  SyncDirtyFlag();
  return LoadSchemaBundle(next, /*reload_catalog=*/false);
}

void PluginsSettingsController::CancelSchemaSwitch() {
  if (state_.pending_schema_switch.empty())
    return;
  state_.pending_schema_switch.clear();
  EmitState();
}

bool PluginsSettingsController::EnsureSymbolsDraft() {
  if (!symbols_draft_token_.empty())
    return true;
  if (!callbacks_.coordinator)
    return true;
  if (last_revision_.empty()) {
    SetStatus("warn", "conflict");
    EmitState();
    return false;
  }
  std::string token;
  std::string owner;
  if (!callbacks_.coordinator->BeginDraft("symbols", ActiveTarget(),
                                          last_revision_, &token, &owner)) {
    SyncLockFlags();
    SetStatus("warn", "draft_conflict", owner);
    EmitState();
    return false;
  }
  symbols_draft_token_ = std::move(token);
  return true;
}

bool PluginsSettingsController::EnsurePluginsDraft() {
  if (!plugins_draft_token_.empty())
    return true;
  if (!callbacks_.coordinator)
    return true;
  if (last_revision_.empty()) {
    SetStatus("warn", "conflict");
    EmitState();
    return false;
  }
  std::string token;
  std::string owner;
  if (!callbacks_.coordinator->BeginDraft("plugins", ActiveTarget(),
                                          last_revision_, &token, &owner)) {
    SyncLockFlags();
    SetStatus("warn", "draft_conflict", owner);
    EmitState();
    return false;
  }
  plugins_draft_token_ = std::move(token);
  return true;
}

void PluginsSettingsController::ReleaseSymbolsDraft() {
  if (!symbols_draft_token_.empty() && callbacks_.coordinator) {
    callbacks_.coordinator->DiscardDraft(symbols_draft_token_);
  }
  symbols_draft_token_.clear();
  symbols_draft_enabled_ = symbol_snap_.enabled;
  symbols_draft_key_ =
      symbol_snap_.expand_key.empty() ? "F8" : symbol_snap_.expand_key;
}

void PluginsSettingsController::ReleasePluginsDraft() {
  if (!plugins_draft_token_.empty() && callbacks_.coordinator) {
    callbacks_.coordinator->DiscardDraft(plugins_draft_token_);
  }
  plugins_draft_token_.clear();
  lua_edits_.clear();
  switch_edits_.clear();
  state_.paired_warning = false;
}

void PluginsSettingsController::ReleaseAllDrafts() {
  ReleaseSymbolsDraft();
  ReleasePluginsDraft();
}

void PluginsSettingsController::RestoreFromSnapshots() {
  symbols_draft_enabled_ = symbol_snap_.enabled;
  symbols_draft_key_ =
      symbol_snap_.expand_key.empty() ? "F8" : symbol_snap_.expand_key;
  lua_edits_.clear();
  switch_edits_.clear();
  state_.paired_warning = false;
  state_.reload_pending = false;
  state_.reload_failed = false;
  state_.symbol_snapshot = symbol_snap_;
  state_.plugin_snapshot = plugin_snap_;
  RebuildDerivedViews();
}

void PluginsSettingsController::SyncLockFlags() {
  state_.recovery_locked = false;
  state_.recovery_backup_path.clear();
  state_.symbols_readonly_by_conflict = false;
  state_.symbols_conflict_owner.clear();
  state_.plugins_readonly_by_conflict = false;
  state_.plugins_conflict_owner.clear();

  if (callbacks_.coordinator && !state_.selected_schema_id.empty()) {
    const ConfigTarget target = ActiveTarget();
    std::wstring bak;
    if (callbacks_.coordinator->IsRecoveryRequired(target, &bak)) {
      state_.recovery_locked = true;
      state_.recovery_backup_path = bak;
    }
    std::string sym_owner;
    if (callbacks_.coordinator->IsTargetLockedByOtherWorkspace(
            target, "symbols", &sym_owner)) {
      state_.symbols_readonly_by_conflict = true;
      state_.symbols_conflict_owner = sym_owner;
    }
    std::string plug_owner;
    if (callbacks_.coordinator->IsTargetLockedByOtherWorkspace(
            target, "plugins", &plug_owner)) {
      state_.plugins_readonly_by_conflict = true;
      state_.plugins_conflict_owner = plug_owner;
    }
  }

  state_.symbols_editable = !state_.busy && state_.loaded &&
                            !state_.recovery_locked &&
                            !state_.conflict_reload_required &&
                            !state_.symbols_readonly_by_conflict &&
                            IsSymbolSnapshotEditable(symbol_snap_);
  state_.plugins_editable = !state_.busy && state_.loaded &&
                            !state_.recovery_locked &&
                            !state_.conflict_reload_required &&
                            !state_.plugins_readonly_by_conflict &&
                            plugin_snap_.ok && !plugin_snap_.unsupported_yaml;
}

void PluginsSettingsController::SyncDirtyFlag(bool emit_callback) {
  const std::string saved_key =
      symbol_snap_.expand_key.empty() ? "F8" : symbol_snap_.expand_key;
  const bool sym_dirty = (symbols_draft_enabled_ != symbol_snap_.enabled) ||
                         (symbols_draft_key_ != saved_key);
  const bool plug_dirty = (!lua_edits_.empty() || !switch_edits_.empty());

  state_.symbols_dirty = sym_dirty;
  state_.plugins_dirty = plug_dirty;
  state_.dirty = sym_dirty || plug_dirty;

  if (sym_dirty) {
    if (callbacks_.coordinator && !symbols_draft_token_.empty()) {
      if (!callbacks_.coordinator->MarkDraftDirty(symbols_draft_token_, true)) {
        symbols_draft_token_.clear();
        state_.conflict_reload_required = true;
      }
    }
  } else {
    ReleaseSymbolsDraft();
  }

  if (plug_dirty) {
    if (callbacks_.coordinator && !plugins_draft_token_.empty()) {
      if (!callbacks_.coordinator->MarkDraftDirty(plugins_draft_token_, true)) {
        plugins_draft_token_.clear();
        state_.conflict_reload_required = true;
      }
    }
  } else {
    ReleasePluginsDraft();
  }

  SyncLockFlags();
  if (emit_callback && state_.dirty != last_emitted_dirty_) {
    last_emitted_dirty_ = state_.dirty;
    if (callbacks_.on_dirty_changed) {
      callbacks_.on_dirty_changed(state_.dirty);
    }
  }
}

void PluginsSettingsController::RebuildDerivedViews() {
  state_.symbols_enabled = symbols_draft_enabled_;
  state_.symbols_expand_key = symbols_draft_key_;
  state_.symbols_key_conflict_reason =
      FindConflictReasonForKey(symbol_snap_, symbols_draft_key_);

  // Recommend first available initial expansion key in F8 -> F6 -> F7 -> F9
  // preference order (SPEC-shortcuts.md §3.6).
  static const char* const kPrefOrder[] = {"F8", "F6", "F7", "F9"};
  state_.symbols_recommended_initial_key.clear();
  for (const char* k : kPrefOrder) {
    if (FindConflictReasonForKey(symbol_snap_, k).empty()) {
      state_.symbols_recommended_initial_key = k;
      break;
    }
  }
  state_.symbols_needs_initial_key_confirm =
      !symbol_snap_.enabled &&
      !FindConflictReasonForKey(symbol_snap_, "F8").empty();

  state_.effective_switches = plugin_snap_.switches;
  for (auto& sw : state_.effective_switches) {
    auto it = switch_edits_.find(sw.item_id);
    if (it != switch_edits_.end()) {
      if (it->second.has_value()) {
        sw.has_reset = true;
        sw.reset = *it->second;
        sw.has_custom_reset_override = true;
      } else {
        sw.has_reset = false;
        sw.has_custom_reset_override = false;
      }
    }
  }

  state_.effective_lua_components = plugin_snap_.lua_components;
  for (auto& lc : state_.effective_lua_components) {
    auto it = lua_edits_.find(lc.item_id);
    if (it != lua_edits_.end()) {
      lc.enabled = it->second;
    }
  }

  // Recompute counts over all items (independent of active filter/search).
  state_.count_switch = static_cast<int>(state_.effective_switches.size());
  state_.count_processor = 0;
  state_.count_filter = 0;
  state_.count_translator = 0;
  for (const auto& lc : state_.effective_lua_components) {
    if (lc.pipeline == LuaPipelineKind::kProcessor)
      ++state_.count_processor;
    else if (lc.pipeline == LuaPipelineKind::kFilter)
      ++state_.count_filter;
    else
      ++state_.count_translator;
  }
  state_.count_all = state_.count_switch + state_.count_processor +
                     state_.count_filter + state_.count_translator;

  const std::string q_lower = ToLowerAscii(state_.search_query);
  state_.filtered_switches.clear();
  if (state_.filter_kind == PluginFilterKind::kAll ||
      state_.filter_kind == PluginFilterKind::kSwitch) {
    for (const auto& sw : state_.effective_switches) {
      std::string hay = sw.name;
      for (const auto& st : sw.states)
        hay += " " + st;
      for (const auto& op : sw.options)
        hay += " " + op;
      if (ContainsCaseInsensitive(hay, q_lower)) {
        state_.filtered_switches.push_back(sw);
      }
    }
  }

  state_.filtered_lua_components.clear();
  for (const auto& lc : state_.effective_lua_components) {
    const bool kind_match =
        (state_.filter_kind == PluginFilterKind::kAll) ||
        (state_.filter_kind == PluginFilterKind::kProcessor &&
         lc.pipeline == LuaPipelineKind::kProcessor) ||
        (state_.filter_kind == PluginFilterKind::kFilter &&
         lc.pipeline == LuaPipelineKind::kFilter) ||
        (state_.filter_kind == PluginFilterKind::kTranslator &&
         lc.pipeline == LuaPipelineKind::kTranslator);
    if (!kind_match)
      continue;
    const std::string hay =
        lc.module_name + " " + lc.subcomponent + " " + lc.prescription;
    if (ContainsCaseInsensitive(hay, q_lower)) {
      state_.filtered_lua_components.push_back(lc);
    }
  }
}

bool PluginsSettingsController::SetSymbolsEnabled(bool enabled) {
  SyncLockFlags();
  if (!state_.symbols_editable) {
    if (state_.recovery_locked)
      SetStatus("recovery", "recovery_required");
    else if (state_.symbols_readonly_by_conflict)
      SetStatus("warn", "draft_conflict", state_.symbols_conflict_owner);
    EmitState();
    return false;
  }
  if (!EnsureSymbolsDraft())
    return false;
  symbols_draft_enabled_ = enabled;
  ++state_.draft_revision;
  RebuildDerivedViews();
  SyncDirtyFlag();
  SetStatus("", "");
  EmitState();
  return true;
}

bool PluginsSettingsController::EnableSymbolsWithInitialKey(
    const std::string& expand_key) {
  SyncLockFlags();
  if (!state_.symbols_editable) {
    if (state_.recovery_locked)
      SetStatus("recovery", "recovery_required");
    else if (state_.symbols_readonly_by_conflict)
      SetStatus("warn", "draft_conflict", state_.symbols_conflict_owner);
    EmitState();
    return false;
  }
  // Key changes on an already-enabled feature belong exclusively to Shortcuts.
  if (symbol_snap_.enabled) {
    SetStatus("warn", "shortcuts_owns_symbol_key");
    EmitState();
    return false;
  }
  if (!IsAllowedSymbolExpandKey(expand_key)) {
    SetStatus("error", "invalid_key", expand_key);
    EmitState();
    return false;
  }
  const std::string conflict = FindConflictReasonForKey(symbol_snap_, expand_key);
  if (!conflict.empty()) {
    SetStatus("error", "key_conflict", conflict);
    EmitState();
    return false;
  }
  if (!EnsureSymbolsDraft())
    return false;
  symbols_draft_enabled_ = true;
  symbols_draft_key_ = expand_key;
  ++state_.draft_revision;
  RebuildDerivedViews();
  SyncDirtyFlag();
  SetStatus("", "");
  EmitState();
  return true;
}

bool PluginsSettingsController::SetLuaEnabled(const std::string& item_id,
                                              bool enabled) {
  SyncLockFlags();
  if (!state_.plugins_editable) {
    if (state_.recovery_locked)
      SetStatus("recovery", "recovery_required");
    else if (state_.plugins_readonly_by_conflict)
      SetStatus("warn", "draft_conflict", state_.plugins_conflict_owner);
    EmitState();
    return false;
  }

  const LuaComponentInfo* found = nullptr;
  for (const auto& lc : plugin_snap_.lua_components) {
    if (lc.item_id == item_id) {
      found = &lc;
      break;
    }
  }
  if (!found || !found->writable) {
    SetStatus("error", "readonly_item");
    EmitState();
    return false;
  }

  // Final translator guard matching PluginPanel.cpp.
  if (found->pipeline == LuaPipelineKind::kTranslator && !enabled) {
    std::set<size_t> disabled_t;
    for (const auto& de : plugin_snap_.disabled_entries) {
      if (de.pipeline == LuaPipelineKind::kTranslator)
        disabled_t.insert(de.base_index);
    }
    for (const auto& lc : plugin_snap_.lua_components) {
      if (lc.pipeline != LuaPipelineKind::kTranslator)
        continue;
      auto eit = lua_edits_.find(lc.item_id);
      if (eit != lua_edits_.end()) {
        if (!eit->second)
          disabled_t.insert(lc.base_index);
        else
          disabled_t.erase(lc.base_index);
      }
    }
    disabled_t.insert(found->base_index);
    if (!plugin_snap_.base_translators.empty() &&
        disabled_t.size() >= plugin_snap_.base_translators.size()) {
      SetStatus("error", "final_translator_required");
      EmitState();
      return false;
    }
  }

  if (!EnsurePluginsDraft())
    return false;

  if (enabled == found->enabled) {
    lua_edits_.erase(item_id);
  } else {
    lua_edits_[item_id] = enabled;
  }

  bool paired_warn = false;
  if (found->has_paired_component) {
    for (const auto& pid : found->paired_item_ids) {
      for (const auto& other : plugin_snap_.lua_components) {
        if (other.item_id == pid) {
          bool other_en = other.enabled;
          auto oit = lua_edits_.find(pid);
          if (oit != lua_edits_.end())
            other_en = oit->second;
          if (other_en != enabled)
            paired_warn = true;
        }
      }
    }
  }
  state_.paired_warning = paired_warn;
  ++state_.draft_revision;
  RebuildDerivedViews();
  SyncDirtyFlag();
  SetStatus(paired_warn ? "warn" : "", paired_warn ? "paired_mismatch" : "");
  EmitState();
  return true;
}

bool PluginsSettingsController::SetSwitchReset(
    const std::string& item_id,
    std::optional<int> reset_value) {
  SyncLockFlags();
  if (!state_.plugins_editable) {
    if (state_.recovery_locked)
      SetStatus("recovery", "recovery_required");
    else if (state_.plugins_readonly_by_conflict)
      SetStatus("warn", "draft_conflict", state_.plugins_conflict_owner);
    EmitState();
    return false;
  }

  const SchemaSwitchInfo* found = nullptr;
  for (const auto& sw : plugin_snap_.switches) {
    if (sw.item_id == item_id) {
      found = &sw;
      break;
    }
  }
  if (!found || !found->writable) {
    SetStatus("error", "readonly_item");
    EmitState();
    return false;
  }
  if (reset_value.has_value()) {
    const int val = *reset_value;
    if (found->kind == SwitchKind::kBinary && (val != 0 && val != 1)) {
      SetStatus("error", "validation_failed");
      EmitState();
      return false;
    }
    if (found->kind == SwitchKind::kRadioOptions &&
        (val < 0 || static_cast<size_t>(val) >= found->options.size())) {
      SetStatus("error", "validation_failed");
      EmitState();
      return false;
    }
  }

  if (!EnsurePluginsDraft())
    return false;

  const bool matches_saved =
      (!reset_value.has_value() && !found->has_custom_reset_override) ||
      (reset_value.has_value() && found->has_reset &&
       found->reset == *reset_value && found->has_custom_reset_override);
  if (matches_saved) {
    switch_edits_.erase(item_id);
  } else {
    switch_edits_[item_id] = reset_value;
  }

  ++state_.draft_revision;
  RebuildDerivedViews();
  SyncDirtyFlag();
  SetStatus("", "");
  EmitState();
  return true;
}

void PluginsSettingsController::DiscardOtherDraftAndEditSymbols() {
  if (state_.plugins_dirty) {
    ++state_.draft_revision;
    ReleasePluginsDraft();
    RebuildDerivedViews();
    SyncDirtyFlag();
    SetStatus("", "");
    EmitState();
  }
}

void PluginsSettingsController::DiscardOtherDraftAndEditPlugins() {
  if (state_.symbols_dirty) {
    ++state_.draft_revision;
    ReleaseSymbolsDraft();
    RebuildDerivedViews();
    SyncDirtyFlag();
    SetStatus("", "");
    EmitState();
  }
}

bool PluginsSettingsController::SaveOtherDraft() {
  return Apply();
}

void PluginsSettingsController::SetSearchQuery(const std::string& query) {
  state_.search_query = query;
  RebuildDerivedViews();
  EmitState();
}

void PluginsSettingsController::SetFilterKind(PluginFilterKind kind) {
  state_.filter_kind = kind;
  RebuildDerivedViews();
  EmitState();
}

void PluginsSettingsController::ToggleLuaExpanded(const std::string& item_id) {
  if (!state_.expanded_lua_ids.insert(item_id).second) {
    state_.expanded_lua_ids.erase(item_id);
  }
  EmitState();
}

bool PluginsSettingsController::RevealItemForFocus(
    const std::string& item_id,
    bool* out_filters_cleared) {
  if (out_filters_cleared)
    *out_filters_cleared = false;

  bool is_switch = false;
  bool is_lua = false;
  PluginFilterKind matching_lua_kind = PluginFilterKind::kAll;
  for (const auto& sw : state_.effective_switches) {
    if (sw.item_id == item_id) {
      is_switch = true;
      break;
    }
  }
  if (!is_switch) {
    for (const auto& lc : state_.effective_lua_components) {
      if (lc.item_id == item_id) {
        is_lua = true;
        if (lc.pipeline == LuaPipelineKind::kProcessor)
          matching_lua_kind = PluginFilterKind::kProcessor;
        else if (lc.pipeline == LuaPipelineKind::kFilter)
          matching_lua_kind = PluginFilterKind::kFilter;
        else
          matching_lua_kind = PluginFilterKind::kTranslator;
        break;
      }
    }
  }
  if (!is_switch && !is_lua)
    return false;

  auto is_currently_visible = [&]() {
    if (is_switch) {
      for (const auto& sw : state_.filtered_switches) {
        if (sw.item_id == item_id)
          return true;
      }
      return false;
    }
    for (const auto& lc : state_.filtered_lua_components) {
      if (lc.item_id == item_id)
        return true;
    }
    return false;
  };

  bool filters_cleared = false;
  bool expanded_changed = false;
  if (!is_currently_visible()) {
    const bool filter_excludes =
        is_switch ? (state_.filter_kind != PluginFilterKind::kAll &&
                     state_.filter_kind != PluginFilterKind::kSwitch)
                  : (state_.filter_kind != PluginFilterKind::kAll &&
                     state_.filter_kind != matching_lua_kind);
    if (filter_excludes) {
      state_.filter_kind = PluginFilterKind::kAll;
      RebuildDerivedViews();
      filters_cleared = true;
    }
    if (!is_currently_visible()) {
      state_.search_query.clear();
      RebuildDerivedViews();
      filters_cleared = true;
    }
  }

  if (is_lua && state_.expanded_lua_ids.insert(item_id).second) {
    expanded_changed = true;
  }

  if (out_filters_cleared)
    *out_filters_cleared = filters_cleared;

  if (filters_cleared || expanded_changed) {
    EmitState();
  }
  return is_currently_visible();
}

void PluginsSettingsController::DiscardDraft() {
  ++state_.draft_revision;
  state_.pending_schema_switch.clear();
  ReleaseAllDrafts();
  RestoreFromSnapshots();
  if (!last_revision_.empty()) {
    state_.conflict_reload_required = false;
    state_.post_publish_conflict = false;
  }
  SyncDirtyFlag();
  SetStatus("", "");
  EmitState();
}

bool PluginsSettingsController::CheckUserDirDrift() {
  if (!callbacks_.resolve_live_user_dir || !callbacks_.bound_user_dir.ok())
    return false;
  const UserDirectoryResolution live = callbacks_.resolve_live_user_dir();
  if (!live.ok() ||
      !PathsEqualOrdinal(live.path, callbacks_.bound_user_dir.path)) {
    state_.user_dir_drifted = true;
    SetStatus("error", "user_dir_changed");
    EmitState();
    return true;
  }
  return false;
}

bool PluginsSettingsController::Apply() {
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
    SetStatus("error", "plugins_unavailable");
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
  if (CheckUserDirDrift())
    return false;
  if (state_.symbols_dirty)
    return ApplySymbolsJob();
  if (state_.plugins_dirty)
    return ApplyPluginsJob();
  return false;
}

bool PluginsSettingsController::ApplySymbolsJob() {
  if (!IsAllowedSymbolExpandKey(symbols_draft_key_)) {
    SetStatus("error", "invalid_key", symbols_draft_key_);
    EmitState();
    return false;
  }

  SymbolApplyRequest req;
  req.user_dir = callbacks_.bound_user_dir.path;
  req.shared_dir = callbacks_.shared_dir;
  req.schema_id = state_.selected_schema_id;
  req.enable = symbols_draft_enabled_;
  req.expand_key = symbols_draft_key_;
  req.expected_source_snapshot = symbol_snap_.source_snapshot;
  req.expected_pipeline_fingerprint = symbol_snap_.pipeline_fingerprint;

  const uint64_t submitted_revision = state_.draft_revision;
  const std::string schema_id = state_.selected_schema_id;

  state_.busy = true;
  SetStatus("busy", "busy_apply");
  if (callbacks_.on_busy_changed)
    callbacks_.on_busy_changed(true, "symbols");
  EmitState();

  struct SymJobOut {
    SymbolDeployResult deploy;
    PluginSnapshot refreshed_plugins;
  };
  auto out = std::make_shared<SymJobOut>();
  std::weak_ptr<bool> weak_alive = alive_;
  SettingsRime* rime = callbacks_.rime;

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSymbolDeploy,
      [rime, req = std::move(req), out]() {
        out->deploy = rime->ApplySymbols(req);
        if (IsSymbolStatusSuccess(out->deploy.status)) {
          out->refreshed_plugins = rime->ReadPlugins(req.schema_id);
        }
      },
      [this, weak_alive, submitted_revision, schema_id, out](bool work_ok) {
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
        const SymbolDeployResult& res = out->deploy;
        const bool ok = IsSymbolStatusSuccess(res.status);
        const bool matches_rev = (submitted_revision == state_.draft_revision);
        state_.reload_pending = res.reload_pending;
        state_.reload_failed = (res.status == SymbolDeployStatus::kReloadFailed);

        if (res.status == SymbolDeployStatus::kRecoveryRequired) {
          ReleaseAllDrafts();
          last_revision_.clear();
          if (callbacks_.coordinator) {
            callbacks_.coordinator->MarkRecoveryRequired(
                ConfigTarget{ConfigTargetKind::kSchema, schema_id},
                res.backup_path.wstring());
          }
          state_.recovery_locked = true;
          state_.recovery_backup_path = res.backup_path.wstring();
          SetStatus("recovery", "recovery_required", res.diagnostic);
          EmitState();
          return;
        }

        if (ok) {
          if (res.status != SymbolDeployStatus::kUnchanged &&
              callbacks_.coordinator) {
            callbacks_.coordinator->InvalidateTarget(
                ConfigTarget{ConfigTargetKind::kSchema, schema_id});
          }
          if (res.refreshed_snapshot.ok) {
            symbol_snap_ = res.refreshed_snapshot;
            state_.symbol_snapshot = symbol_snap_;
          }
          if (out->refreshed_plugins.ok) {
            plugin_snap_ = out->refreshed_plugins;
            state_.plugin_snapshot = plugin_snap_;
            if (callbacks_.coordinator) {
              DocumentRevision rev;
              if (callbacks_.coordinator->IssueRevision(
                      ConfigTarget{ConfigTargetKind::kSchema, schema_id},
                      plugin_snap_.source_snapshot, plugin_snap_.source_sha256,
                      plugin_snap_.combined_dependency_fingerprint, &rev)) {
                last_revision_ = rev.token;
              }
            }
          }
          if (matches_rev) {
            ReleaseSymbolsDraft();
            RebuildDerivedViews();
            SyncDirtyFlag();
          }
          SetStatus(state_.reload_failed || state_.reload_pending ? "warn"
                                                                  : "ok",
                    SymbolDeployStatusCode(res.status), res.diagnostic);
          if (res.status != SymbolDeployStatus::kUnchanged &&
              callbacks_.on_symbols_committed) {
            callbacks_.on_symbols_committed(schema_id);
          }
        } else {
          if (res.status == SymbolDeployStatus::kConflict) {
            if (callbacks_.coordinator) {
              callbacks_.coordinator->InvalidateTarget(
                  ConfigTarget{ConfigTargetKind::kSchema, schema_id});
            }
            last_revision_.clear();
            symbols_draft_token_.clear();
            plugins_draft_token_.clear();
            state_.conflict_reload_required = true;
          }
          SetStatus("error", SymbolDeployStatusCode(res.status),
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

bool PluginsSettingsController::ApplyPluginsJob() {
  PluginApplyRequest req;
  req.user_dir = callbacks_.bound_user_dir.path;
  req.shared_dir = callbacks_.shared_dir;
  req.schema_id = state_.selected_schema_id;
  req.expected_source_snapshot = plugin_snap_.source_snapshot;
  req.expected_source_sha256 = plugin_snap_.source_sha256;
  req.expected_dependency_fingerprint =
      plugin_snap_.combined_dependency_fingerprint;
  for (const auto& [id, en] : lua_edits_) {
    req.changes.lua_changes.push_back(PluginLuaChange{id, en});
  }
  for (const auto& [id, val] : switch_edits_) {
    req.changes.switch_changes.push_back(PluginSwitchChange{id, val});
  }

  const uint64_t submitted_revision = state_.draft_revision;
  const std::string schema_id = state_.selected_schema_id;

  state_.busy = true;
  SetStatus("busy", "busy_apply");
  if (callbacks_.on_busy_changed)
    callbacks_.on_busy_changed(true, "plugins");
  EmitState();

  auto res = std::make_shared<PluginApplyResult>();
  std::weak_ptr<bool> weak_alive = alive_;
  SettingsRime* rime = callbacks_.rime;

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSettingsDeploy,
      [rime, req = std::move(req), res]() {
        const SchemaCatalogResult cat = rime->ReadSchemaCatalog();
        bool member = false;
        if (cat.ok) {
          for (const auto& s : cat.schemas) {
            if (s.schema_id == req.schema_id) {
              member = true;
              break;
            }
          }
        }
        if (!cat.ok || !member) {
          res->code = ConfigTransactionCode::kValidationFailed;
          res->phase = "validate";
          res->diagnostic =
              cat.ok ? "schema_not_enabled" : "catalog_read_failed";
          return;
        }
        *res = rime->ApplyPlugins(req);
      },
      [this, weak_alive, submitted_revision, schema_id, res](bool work_ok) {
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

        const bool ok = res->Succeeded();
        const bool matches_rev = (submitted_revision == state_.draft_revision);
        state_.reload_pending = res->reload_pending;
        state_.reload_failed =
            res->reload_failed ||
            (res->code == ConfigTransactionCode::kReloadFailed);

        const std::wstring bak = !res->backup_file.empty()
                                     ? res->backup_file.wstring()
                                     : res->backup_dir.wstring();
        const ConfigTarget target{ConfigTargetKind::kSchema, schema_id};

        if (res->recovery_required) {
          ReleaseAllDrafts();
          last_revision_.clear();
          if (callbacks_.coordinator) {
            callbacks_.coordinator->MarkRecoveryRequired(target, bak);
          }
          state_.recovery_locked = true;
          state_.recovery_backup_path = bak;
          SetStatus("recovery", "recovery_required", res->diagnostic);
          EmitState();
          return;
        }

        if (ok) {
          if (res->code != ConfigTransactionCode::kUnchanged &&
              callbacks_.coordinator) {
            callbacks_.coordinator->InvalidateTarget(target);
          }
          if (!res->final_snapshot_matches_published) {
            state_.post_publish_conflict = true;
            state_.conflict_reload_required = true;
            last_revision_.clear();
            plugins_draft_token_.clear();
            symbols_draft_token_.clear();
            SetStatus("warn", "conflict", res->diagnostic);
          } else {
            if (res->refreshed_snapshot.ok) {
              plugin_snap_ = res->refreshed_snapshot;
              state_.plugin_snapshot = plugin_snap_;
              if (plugin_snap_.symbol_snapshot.ok) {
                symbol_snap_ = plugin_snap_.symbol_snapshot;
                state_.symbol_snapshot = symbol_snap_;
              }
              if (callbacks_.coordinator &&
                  res->code != ConfigTransactionCode::kUnchanged) {
                DocumentRevision rev;
                if (callbacks_.coordinator->IssueRevision(
                        target, plugin_snap_.source_snapshot,
                        plugin_snap_.source_sha256,
                        plugin_snap_.combined_dependency_fingerprint, &rev)) {
                  last_revision_ = rev.token;
                } else {
                  last_revision_.clear();
                }
              }
            }
            if (matches_rev) {
              ReleasePluginsDraft();
              if (!state_.symbols_dirty) {
                symbols_draft_enabled_ = symbol_snap_.enabled;
                symbols_draft_key_ = symbol_snap_.expand_key.empty()
                                         ? "F8"
                                         : symbol_snap_.expand_key;
              }
              RebuildDerivedViews();
              SyncDirtyFlag();
            }
            SetStatus(state_.reload_failed || state_.reload_pending ? "warn"
                                                                    : "ok",
                      ConfigTransactionCodeString(res->code), res->diagnostic);
          }
          if (res->code != ConfigTransactionCode::kUnchanged &&
              callbacks_.on_plugins_committed) {
            callbacks_.on_plugins_committed(schema_id);
          }
        } else {
          if (res->code == ConfigTransactionCode::kConflict) {
            if (callbacks_.coordinator) {
              callbacks_.coordinator->InvalidateTarget(target);
            }
            last_revision_.clear();
            plugins_draft_token_.clear();
            symbols_draft_token_.clear();
            state_.conflict_reload_required = true;
          }
          SetStatus("error", ConfigTransactionCodeString(res->code),
                    res->diagnostic);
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

void PluginsSettingsController::OnWorkspaceTargetsChanged(
    const std::vector<ConfigTarget>& targets,
    bool preserve_dirty_drafts) {
  bool affects_current = targets.empty();
  for (const auto& t : targets) {
    if (t.kind == ConfigTargetKind::kSchema &&
        t.schema_id == state_.selected_schema_id) {
      affects_current = true;
    }
  }
  if (!preserve_dirty_drafts && affects_current) {
    ReleaseAllDrafts();
    last_revision_.clear();
    state_.loaded = false;
  } else if (preserve_dirty_drafts && !state_.dirty) {
    state_.loaded = false;
  }
  SyncLockFlags();
  EmitState();
}

void PluginsSettingsController::RefreshLockFlags() {
  if (!state_.loaded)
    return;
  SyncLockFlags();
  EmitState();
}

void PluginsSettingsController::SetStatus(const std::string& level,
                                          const std::string& code,
                                          const std::string& diagnostic) {
  state_.status_level = level;
  state_.status_code = code;
  state_.diagnostic = diagnostic;
}

void PluginsSettingsController::EmitState() {
  if (callbacks_.on_state_changed) {
    callbacks_.on_state_changed(state_);
  }
}

void PluginsSettingsController::Shutdown() {
  alive_.reset();
  ReleaseAllDrafts();
}

}  // namespace hare
