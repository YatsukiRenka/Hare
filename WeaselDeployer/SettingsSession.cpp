// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SettingsSession.h"

#include <utility>

namespace hare {

SettingsSession::SettingsSession(
    UserDirectoryResolution bound_user_dir,
    SettingsRimeOps rime_ops,
    std::function<CloudSettingsOps(SettingsRime*)> cloud_ops_factory,
    SettingsSessionCallbacks callbacks)
    : bound_user_dir_(std::move(bound_user_dir)),
      rime_(std::move(rime_ops)),
      callbacks_(std::move(callbacks)),
      cloud_(CloudControllerCallbacks{
          &worker_,
          cloud_ops_factory ? cloud_ops_factory(&rime_) : CloudSettingsOps{},
          [this](const CloudSnapshot& snap) {
            if (snap.config_committed &&
                snap.committed_draft_revision ==
                    cloud_.CurrentDraftRevision()) {
              SetSectionDirty(SettingsSection::kCloudSync, false);
            }
            if (callbacks_.on_cloud_changed)
              callbacks_.on_cloud_changed(snap);
          },
          [this](bool busy, const char* op) { OnChildBusyChanged(busy, op); },
          [this]() { return op_state_.busy || worker_.IsBusy(); },
      }),
      dict_(DictionaryControllerCallbacks{
          &worker_,
          &rime_,
          [this](const DictionarySnapshot& snap) {
            if (callbacks_.on_dict_changed)
              callbacks_.on_dict_changed(snap);
          },
          [this](bool busy, const char* op) { OnChildBusyChanged(busy, op); },
          [this]() { return op_state_.busy || worker_.IsBusy(); },
      }),
      schemas_(SchemasControllerCallbacks{
          &worker_,
          &rime_,
          &coordinator_,
          bound_user_dir_,
          callbacks_.resolve_live_user_dir,
          callbacks_.shared_dir,
          callbacks_.discover_tools,
          callbacks_.launch_tool,
          callbacks_.open_directory,
          [this](const SchemasViewState& st) {
            if (callbacks_.on_schemas_changed)
              callbacks_.on_schemas_changed(st);
          },
          [this](bool busy, const char* op) { OnChildBusyChanged(busy, op); },
          [this](bool dirty) {
            SetSectionDirty(SettingsSection::kSchemas, dirty);
          },
          [this]() { return op_state_.busy || worker_.IsBusy(); },
          [this]() {
            if (!plugins_.HasDirtyDraft())
              plugins_auto_loaded_ = false;
            plugins_.OnWorkspaceTargetsChanged({},
                                               /*preserve_dirty_drafts=*/true);
            if (!appearance_.HasDirtyDraft())
              appearance_auto_loaded_ = false;
            appearance_.OnWeaselTargetInvalidated(/*preserve_dirty_drafts=*/true);
            skins_.OnWeaselConfigChanged();
            InvalidateGeneralForTarget(std::nullopt,
                                       /*preserve_dirty_drafts=*/true);
          },
          [this]() {
            if (!plugins_.HasDirtyDraft())
              plugins_auto_loaded_ = false;
            plugins_.OnWorkspaceTargetsChanged({},
                                               /*preserve_dirty_drafts=*/true);
            if (!appearance_.HasDirtyDraft())
              appearance_auto_loaded_ = false;
            appearance_.OnWeaselTargetInvalidated(/*preserve_dirty_drafts=*/true);
            skins_.OnWeaselConfigChanged();
            InvalidateGeneralForTarget(std::nullopt,
                                       /*preserve_dirty_drafts=*/true);
          },
      }),
      plugins_(PluginsControllerCallbacks{
          &worker_,
          &rime_,
          &coordinator_,
          bound_user_dir_,
          callbacks_.resolve_live_user_dir,
          callbacks_.shared_dir,
          [this](const PluginsViewState& st) {
            if (callbacks_.on_plugins_changed)
              callbacks_.on_plugins_changed(st);
          },
          [this](bool busy, const char* op) { OnChildBusyChanged(busy, op); },
          [this](bool dirty) {
            SetSectionDirty(SettingsSection::kPlugins, dirty);
          },
          [this]() { return op_state_.busy || worker_.IsBusy(); },
          [this](const std::string& schema_id) {
            if (!schemas_.HasDirtyDraft())
              schemas_auto_loaded_ = false;
            schemas_.OnTargetsInvalidated({}, /*preserve_dirty_drafts=*/true);
            if (!schema_id.empty()) {
              InvalidateGeneralForTarget(
                  ConfigTarget{ConfigTargetKind::kSchema, schema_id},
                  /*preserve_dirty_drafts=*/true);
            }
          },
          [this](const std::string& schema_id) {
            if (!schemas_.HasDirtyDraft())
              schemas_auto_loaded_ = false;
            schemas_.OnTargetsInvalidated({}, /*preserve_dirty_drafts=*/true);
            if (!schema_id.empty()) {
              InvalidateGeneralForTarget(
                  ConfigTarget{ConfigTargetKind::kSchema, schema_id},
                  /*preserve_dirty_drafts=*/true);
            }
          },
      }),
      appearance_(AppearanceControllerCallbacks{
          &worker_,
          &rime_,
          &coordinator_,
          bound_user_dir_,
          callbacks_.resolve_live_user_dir,
          callbacks_.shared_dir,
          [this](const AppearanceViewState& st) {
            if (callbacks_.on_appearance_changed)
              callbacks_.on_appearance_changed(st);
          },
          [this](bool busy, const char* op) { OnChildBusyChanged(busy, op); },
          [this](bool /*dirty*/) { SyncAppearanceDirty(); },
          [this]() { return op_state_.busy || worker_.IsBusy(); },
          callbacks_.get_window_dpi,
          callbacks_.get_work_area,
          [this]() {
            skins_.OnWeaselConfigChanged();
            InvalidateGeneralForTarget(
                ConfigTarget{ConfigTargetKind::kWeasel, ""},
                /*preserve_dirty_drafts=*/true);
          },
          nullptr,
          callbacks_.disable_preview_renderers_for_test,
      }),
      skins_(SkinsControllerCallbacks{
          &worker_,
          &rime_,
          &coordinator_,
          bound_user_dir_,
          callbacks_.resolve_live_user_dir,
          callbacks_.shared_dir,
          [this](const SkinsViewState& st) {
            if (callbacks_.on_skins_changed)
              callbacks_.on_skins_changed(st);
          },
          [this](const SkinsViewState& st) {
            if (callbacks_.on_skin_preview_frame_updated)
              callbacks_.on_skin_preview_frame_updated(st);
          },
          [this](int subview) {
            Navigate(SettingsRoute{SettingsSection::kAppearance,
                                   static_cast<SettingsSubview>(subview)});
          },
          [this](bool busy, const char* op) { OnChildBusyChanged(busy, op); },
          [this](bool /*dirty*/) { SyncAppearanceDirty(); },
          [this]() { return op_state_.busy || worker_.IsBusy(); },
          callbacks_.get_window_dpi,
          callbacks_.get_work_area,
          [this]() {
            if (!appearance_.HasDirtyDraft())
              appearance_auto_loaded_ = false;
            appearance_.OnWeaselTargetInvalidated(
                /*preserve_dirty_drafts=*/true);
            InvalidateGeneralForTarget(
                ConfigTarget{ConfigTargetKind::kWeasel, ""},
                /*preserve_dirty_drafts=*/true);
          },
          callbacks_.recycle_skin_dir,
          callbacks_.disable_preview_renderers_for_test,
      }),
      general_(GeneralControllerCallbacks{
          &worker_,
          &rime_,
          &coordinator_,
          bound_user_dir_,
          callbacks_.resolve_live_user_dir,
          callbacks_.shared_dir,
          [this](const GeneralViewState& st) {
            if (callbacks_.on_general_changed)
              callbacks_.on_general_changed(st);
          },
          [this](bool busy, const char* op) { OnChildBusyChanged(busy, op); },
          [this](bool /*dirty*/) { SyncGeneralDirty(); },
          [this]() { return op_state_.busy || worker_.IsBusy(); },
          [this](const ConfigTarget& target) {
            if (target.kind == ConfigTargetKind::kWeasel) {
              if (!appearance_.HasDirtyDraft())
                appearance_auto_loaded_ = false;
              appearance_.OnWeaselTargetInvalidated(
                  /*preserve_dirty_drafts=*/true);
              skins_.OnWeaselConfigChanged();
            } else {
              if (!schemas_.HasDirtyDraft())
                schemas_auto_loaded_ = false;
              schemas_.OnTargetsInvalidated({target},
                                            /*preserve_dirty_drafts=*/true);
              if (!plugins_.HasDirtyDraft())
                plugins_auto_loaded_ = false;
              plugins_.OnWorkspaceTargetsChanged(
                  {target}, /*preserve_dirty_drafts=*/true);
            }
          },
      }),
      import_(ImportControllerCallbacks{
          &worker_,
          &rime_,
          bound_user_dir_,
          callbacks_.resolve_live_user_dir,
          callbacks_.resolve_weasel_source_dir,
          callbacks_.shared_dir,
          {},
          [this]() -> std::string { return DirtyWorkspacesCsv(); },
          [this]() { skins_.PauseApng(); },
          [this](const ImportCommittedSummary& summary) {
            // Post-drain refresh: metadata-only Cloud refresh (NEVER triggers
            // cloud sync or overwrites unsaved Cloud drafts!).
            cloud_.RefreshMetadataAsync();
            if (summary.touched_dicts_or_snapshots) {
              dict_auto_refreshed_ = false;
              const bool on_dict =
                  (route_.section == SettingsSection::kSchemas &&
                   route_.subview == SettingsSubview::kSchemasDictManagement);
              dict_.InvalidateCatalog(/*schedule_deferred_refresh=*/on_dict);
            }
            if (summary.touched_skins) {
              if (!skins_.HasDirtyDraft())
                skins_auto_loaded_ = false;
              const bool on_skins_cat =
                  (route_.section == SettingsSection::kAppearance &&
                   route_.subview == SettingsSubview::kAppearanceSkinsCatalog &&
                   !skins_.HasDirtyDraft());
              skins_.OnSkinsCatalogInvalidated(
                  /*preserve_dirty_drafts=*/true,
                  /*schedule_deferred_refresh=*/on_skins_cat);
            } else {
              skins_.OnWeaselConfigChanged();
            }
            if (!schemas_.HasDirtyDraft())
              schemas_auto_loaded_ = false;
            schemas_.OnTargetsInvalidated({}, /*preserve_dirty_drafts=*/true);
            if (!plugins_.HasDirtyDraft())
              plugins_auto_loaded_ = false;
            plugins_.OnWorkspaceTargetsChanged({},
                                               /*preserve_dirty_drafts=*/true);
            if (!appearance_.HasDirtyDraft())
              appearance_auto_loaded_ = false;
            appearance_.OnWeaselTargetInvalidated(
                /*preserve_dirty_drafts=*/true);
            InvalidateGeneralForTarget(std::nullopt,
                                       /*preserve_dirty_drafts=*/true);
          },
          [this](const ImportViewState& st) {
            if (callbacks_.on_import_changed)
              callbacks_.on_import_changed(st);
          },
          [this](bool busy, const char* op) { OnChildBusyChanged(busy, op); },
          [this]() { return op_state_.busy || worker_.IsBusy(); },
          callbacks_.available_bytes_override_for_test,
      }) {}

SettingsSession::~SettingsSession() {
  Shutdown();
}

bool SettingsSession::Start(std::function<bool()> notify_ui,
                            bool auto_load_cloud) {
  import_.SetNotifyUi(notify_ui);
  const bool started = worker_.Start(
      std::move(notify_ui), [this]() { rime_.ShutdownOnWorker(); });
  if (!started)
    return false;
  if (auto_load_cloud) {
    // Opening Cloud Sync must not create the user directory or initialize Rime.
    cloud_.LoadAsync();
  }
  return true;
}

bool SettingsSession::BeginInitialCloudLoad() {
  return cloud_.LoadAsync();
}

void SettingsSession::SyncAppearanceDirty() {
  SetSectionDirty(SettingsSection::kAppearance,
                  appearance_.HasDirtyDraft() || skins_.HasDirtyDraft());
}

void SettingsSession::SyncGeneralDirty() {
  SetSectionDirty(SettingsSection::kGeneral, general_.HasDirtyDraft());
}

void SettingsSession::InvalidateGeneralForTarget(
    std::optional<ConfigTarget> target,
    bool preserve_dirty_drafts) {
  general_.OnTargetsInvalidated(std::move(target), preserve_dirty_drafts);
  if (!general_.State().loaded) {
    general_auto_loaded_ = false;
    if (route_.section == SettingsSection::kGeneral &&
        route_.subview == SettingsSubview::kNone &&
        !general_.State().conflict_reload_required) {
      general_.ScheduleDeferredGeneralRefresh();
    }
  }
  if (!general_.State().adv_loaded) {
    advanced_auto_loaded_ = false;
    if (route_.section == SettingsSection::kGeneral &&
        route_.subview == SettingsSubview::kGeneralAdvanced &&
        !general_.HasDirtyAdvancedDraft()) {
      general_.ScheduleDeferredAdvancedRefresh();
    }
  }
}

std::string SettingsSession::DirtyWorkspacesCsv() const {
  std::string out;
  auto add = [&out](const char* ws) {
    if (!out.empty())
      out += ",";
    out += ws;
  };
  if (IsSectionDirty(SettingsSection::kCloudSync))
    add("cloud");
  if (appearance_.HasDirtyDraft())
    add("appearance");
  if (skins_.HasDirtyDraft())
    add("skins");
  if (schemas_.HasDirtyDraft())
    add("schemas");
  if (plugins_.HasDirtyDraft())
    add("plugins");
  if (general_.HasDirtyGeneralDraft())
    add("general");
  if (general_.HasDirtyAdvancedDraft())
    add("advanced");
  if (coordinator_.HasAnyDirtyDraft() && out.empty())
    add("config");
  return out;
}

void SettingsSession::TriggerLazyLoadForRoute() {
  if (op_state_.close_pending || IsBusy())
    return;
  if (route_.section == SettingsSection::kAppearance &&
      route_.subview == SettingsSubview::kNone) {
    if (!appearance_auto_loaded_ && !appearance_.State().loaded &&
        !appearance_.State().loading) {
      appearance_auto_loaded_ = true;
      appearance_.EnsureLoaded();
    }
    return;
  }
  if (route_.section == SettingsSection::kAppearance &&
      route_.subview == SettingsSubview::kAppearanceSkinsCatalog) {
    if (!skins_auto_loaded_ && !skins_.State().loaded &&
        !skins_.State().loading) {
      skins_auto_loaded_ = true;
      skins_.EnsureLoaded();
    }
    return;
  }
  if (route_.section == SettingsSection::kSchemas &&
      route_.subview == SettingsSubview::kNone) {
    if (!schemas_auto_loaded_ && !schemas_.State().loaded &&
        !schemas_.State().loading) {
      schemas_auto_loaded_ = true;
      schemas_.EnsureLoaded();
    }
    return;
  }
  if (route_.section == SettingsSection::kSchemas &&
      route_.subview == SettingsSubview::kSchemasDictManagement) {
    if (!dict_auto_refreshed_ && !dict_.Snapshot().loaded) {
      dict_auto_refreshed_ = true;
      dict_.Refresh();
    }
    return;
  }
  if (route_.section == SettingsSection::kPlugins &&
      route_.subview == SettingsSubview::kNone) {
    if (!plugins_auto_loaded_ && !plugins_.State().loaded &&
        !plugins_.State().loading) {
      plugins_auto_loaded_ = true;
      plugins_.EnsureLoaded();
    }
    return;
  }
  if (route_.section == SettingsSection::kGeneral &&
      route_.subview == SettingsSubview::kNone) {
    if (!general_auto_loaded_ && !general_.State().loaded &&
        !general_.State().loading) {
      general_auto_loaded_ = true;
      general_.EnsureLoaded();
    }
    return;
  }
  if (route_.section == SettingsSection::kGeneral &&
      route_.subview == SettingsSubview::kGeneralAdvanced) {
    if (!pending_adv_schema_target_.empty()) {
      const std::string target_sid = std::move(pending_adv_schema_target_);
      pending_adv_schema_target_.clear();
      advanced_auto_loaded_ = true;
      general_.RequestSelectAdvancedTarget(
          ConfigTarget{ConfigTargetKind::kSchema, target_sid});
      return;
    }
    if (!advanced_auto_loaded_ && !general_.State().adv_loaded &&
        !general_.State().adv_loading) {
      advanced_auto_loaded_ = true;
      general_.EnsureAdvancedLoaded();
    }
    return;
  }
  if (route_.section == SettingsSection::kImport) {
    if (!import_auto_loaded_ && !import_.State().loaded &&
        !import_.State().loading) {
      import_auto_loaded_ = true;
      import_.EnsureLoaded();
    }
  }
}

void SettingsSession::Navigate(SettingsRoute route) {
  if (route.subview == SettingsSubview::kSchemasDictManagement &&
      route.section != SettingsSection::kSchemas) {
    route.section = SettingsSection::kSchemas;
  }
  if ((route.subview == SettingsSubview::kAppearanceSkinsCatalog ||
       route.subview == SettingsSubview::kAppearanceSkinEditor) &&
      route.section != SettingsSection::kAppearance) {
    route.section = SettingsSection::kAppearance;
  }
  if (route.subview == SettingsSubview::kGeneralAdvanced &&
      route.section != SettingsSection::kGeneral) {
    route.section = SettingsSection::kGeneral;
  }
  if (route_.section == SettingsSection::kAppearance &&
      route_.subview == SettingsSubview::kAppearanceSkinEditor &&
      !route.SameView(route_)) {
    skins_.PauseApng();
  }
  route_ = route;
  if (!route_.target_schema_id.empty()) {
    if (route_.section == SettingsSection::kPlugins) {
      if (plugins_.State().loaded) {
        plugins_.RequestSelectSchema(route_.target_schema_id);
      } else if (!plugins_.HasDirtyDraft()) {
        coordinator_.SetSelectedSchemaId(route_.target_schema_id);
      }
    } else if (route_.section == SettingsSection::kGeneral &&
               route_.subview == SettingsSubview::kGeneralAdvanced) {
      pending_adv_schema_target_ = route_.target_schema_id;
    }
  }
  skins_.SetEditorRouteActive(
      route_.section == SettingsSection::kAppearance &&
      route_.subview == SettingsSubview::kAppearanceSkinEditor);
  if (callbacks_.on_route_changed) {
    callbacks_.on_route_changed(route_);
  }
  if (route_.section == SettingsSection::kAppearance &&
      route_.subview == SettingsSubview::kNone) {
    appearance_.RefreshLockFlags();
  } else if (route_.section == SettingsSection::kAppearance &&
             (route_.subview == SettingsSubview::kAppearanceSkinsCatalog ||
              route_.subview == SettingsSubview::kAppearanceSkinEditor)) {
    skins_.RefreshLockFlags();
  } else if (route_.section == SettingsSection::kSchemas &&
             route_.subview == SettingsSubview::kNone) {
    schemas_.RefreshLockFlags();
  } else if (route_.section == SettingsSection::kPlugins &&
             route_.subview == SettingsSubview::kNone) {
    plugins_.RefreshLockFlags();
  } else if (route_.section == SettingsSection::kGeneral) {
    general_.RefreshLockFlags();
  } else if (route_.section == SettingsSection::kImport) {
    import_.RefreshDirtyConflictBanner();
  }
  TriggerLazyLoadForRoute();
}

void SettingsSession::SetSectionDirty(SettingsSection section, bool dirty) {
  bool changed = false;
  if (dirty) {
    changed = dirty_sections_.insert(section).second;
  } else {
    changed = dirty_sections_.erase(section) > 0;
  }
  if (changed && callbacks_.on_dirty_changed) {
    callbacks_.on_dirty_changed(dirty_sections_);
  }
}

bool SettingsSession::IsSectionDirty(SettingsSection section) const {
  return dirty_sections_.count(section) > 0;
}

std::vector<SettingsSection> SettingsSession::DirtySections() const {
  return std::vector<SettingsSection>(dirty_sections_.begin(),
                                      dirty_sections_.end());
}

bool SettingsSession::HasAnyDirty() const {
  return !dirty_sections_.empty() || coordinator_.HasAnyDirtyDraft();
}

CloseDecision SettingsSession::RequestClose() {
  if (!close_confirmed_ && !op_state_.close_pending && HasAnyDirty()) {
    op_state_.close_modal_open = true;
    if (callbacks_.on_operation_changed)
      callbacks_.on_operation_changed(op_state_);
    return CloseDecision::kPromptDirtyConfirmation;
  }
  if (import_.IsOperationActive()) {
    import_.CancelActiveForShutdown();
    close_waited_for_import_ = true;
    op_state_.close_pending = true;
    if (callbacks_.on_operation_changed)
      callbacks_.on_operation_changed(op_state_);
    return CloseDecision::kWaitForBusyOperation;
  }
  EnterClosingSequence();
  if (worker_.IsRunningJob() || op_state_.busy) {
    op_state_.close_pending = true;
    if (callbacks_.on_operation_changed)
      callbacks_.on_operation_changed(op_state_);
    return CloseDecision::kWaitForBusyOperation;
  }
  return CloseDecision::kAllowImmediate;
}

CloseDecision SettingsSession::ConfirmCloseDiscardDrafts() {
  close_confirmed_ = true;
  op_state_.close_modal_open = false;
  if (import_.IsOperationActive()) {
    import_.CancelActiveForShutdown();
    close_waited_for_import_ = true;
    op_state_.close_pending = true;
    if (callbacks_.on_operation_changed)
      callbacks_.on_operation_changed(op_state_);
    return CloseDecision::kWaitForBusyOperation;
  }
  EnterClosingSequence();
  if (worker_.IsRunningJob() || op_state_.busy) {
    op_state_.close_pending = true;
    if (callbacks_.on_operation_changed)
      callbacks_.on_operation_changed(op_state_);
    return CloseDecision::kWaitForBusyOperation;
  }
  if (callbacks_.on_operation_changed)
    callbacks_.on_operation_changed(op_state_);
  return CloseDecision::kAllowImmediate;
}

void SettingsSession::CancelCloseModal() {
  if (!op_state_.close_modal_open)
    return;
  op_state_.close_modal_open = false;
  if (callbacks_.on_operation_changed)
    callbacks_.on_operation_changed(op_state_);
}

void SettingsSession::EnterClosingSequence() {
  import_.CancelActiveForShutdown();
  worker_.RequestStop();
  worker_.DrainCompletions();
}

size_t SettingsSession::DrainCompletions() {
  import_.FlushProgress();
  const size_t drained = worker_.DrainCompletions();
  if (op_state_.close_pending && !worker_.IsRunningJob() && !op_state_.busy) {
    if (close_waited_for_import_ && import_.RequiresPostCompletionAttention()) {
      op_state_.close_pending = false;
      close_confirmed_ = false;
      close_waited_for_import_ = false;
      if (callbacks_.on_operation_changed)
        callbacks_.on_operation_changed(op_state_);
      import_.FlushDeferredWork();
      dict_.FlushDeferredWork();
      skins_.FlushDeferredWork();
      general_.FlushDeferredWork();
      if (route_.section != SettingsSection::kImport) {
        Navigate(SettingsRoute{SettingsSection::kImport,
                               SettingsSubview::kNone});
      }
      return drained;
    }
    worker_.RequestStop();
    op_state_.close_pending = false;
    close_waited_for_import_ = false;
    if (callbacks_.on_operation_changed)
      callbacks_.on_operation_changed(op_state_);
    if (callbacks_.on_ready_to_close)
      callbacks_.on_ready_to_close();
    return drained;
  }
  if (!op_state_.close_pending) {
    import_.FlushDeferredWork();
    dict_.FlushDeferredWork();
    skins_.FlushDeferredWork();
    general_.FlushDeferredWork();
  }
  TriggerLazyLoadForRoute();
  return drained;
}

bool SettingsSession::IsBusy() const {
  return op_state_.busy || op_state_.close_pending || worker_.IsBusy();
}

bool SettingsSession::HasPendingWork() const {
  return op_state_.busy || op_state_.close_pending ||
         worker_.IsRunningJob() || worker_.HasPendingCompletions() ||
         dict_.HasDeferredWork() || skins_.HasDeferredWork() ||
         general_.HasDeferredWork() || import_.HasDeferredWork() ||
         import_.HasPendingProgress();
}

void SettingsSession::OnChildBusyChanged(bool busy, const char* operation) {
  op_state_.busy = busy;
  op_state_.operation = (busy && operation) ? operation : "";
  if (callbacks_.on_operation_changed) {
    callbacks_.on_operation_changed(op_state_);
  }
}

void SettingsSession::Shutdown() {
  if (shutdown_done_)
    return;
  shutdown_done_ = true;
  cloud_.Shutdown();
  dict_.Shutdown();
  schemas_.Shutdown();
  plugins_.Shutdown();
  appearance_.Shutdown();
  skins_.Shutdown();
  general_.Shutdown();
  import_.Shutdown();
  worker_.RequestStop();
  worker_.Join();
  worker_.DiscardCompletions();
  op_state_.busy = false;
  op_state_.close_pending = false;
  op_state_.close_modal_open = false;
}

}  // namespace hare
