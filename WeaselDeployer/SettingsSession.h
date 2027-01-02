// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <HareUserDirectory.h>

#include "AppearanceSettingsController.h"
#include "CloudSettingsController.h"
#include "ConfigurationPanel.h"
#include "DictionaryController.h"
#include "GeneralSettingsController.h"
#include "ImportSettingsController.h"
#include "PluginsSettingsController.h"
#include "SchemasSettingsController.h"
#include "SettingsRime.h"
#include "SettingsRoute.h"
#include "SettingsWorker.h"
#include "ShortcutsSettingsController.h"
#include "SkinsSettingsController.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace hare {

enum class CloseDecision {
  kAllowImmediate,
  kPromptDirtyConfirmation,
  kWaitForBusyOperation,
};

struct SessionOperationState {
  bool busy = false;
  std::string operation;
  bool close_pending = false;
  bool close_modal_open = false;
};

struct SettingsSessionCallbacks {
  std::function<void(const SettingsRoute&)> on_route_changed;
  std::function<void(const CloudSnapshot&)> on_cloud_changed;
  std::function<void(const DictionarySnapshot&)> on_dict_changed;
  std::function<void(const std::set<SettingsSection>&)> on_dirty_changed;
  std::function<void(const SessionOperationState&)> on_operation_changed;
  std::function<void()> on_ready_to_close;

  // Phase 2 controller state observers & optional platform adapters.
  std::function<void(const SchemasViewState&)> on_schemas_changed;
  std::function<void(const PluginsViewState&)> on_plugins_changed;
  // Phase 3 controller state observers & platform adapters.
  std::function<void(const AppearanceViewState&)> on_appearance_changed;
  std::function<void(const SkinsViewState&)> on_skins_changed;
  std::function<void(const SkinsViewState&)> on_skin_preview_frame_updated;
  // Phase 4 controller state observers & optional adapters.
  std::function<void(const GeneralViewState&)> on_general_changed;
  std::function<void(const ImportViewState&)> on_import_changed;
  // Shortcuts workspace observer.
  std::function<void(const ShortcutsViewState&)> on_shortcuts_changed;
  std::function<UserDirectoryResolution()> resolve_weasel_source_dir;
  std::optional<uint64_t> available_bytes_override_for_test;
  std::function<UINT()> get_window_dpi;
  std::function<RECT()> get_work_area;
  std::function<bool(const std::filesystem::path& user_dir,
                     const std::string& skin_id,
                     std::string* out_error)>
      recycle_skin_dir;
  bool disable_preview_renderers_for_test = false;
  std::function<UserDirectoryResolution()> resolve_live_user_dir;
  std::filesystem::path shared_dir;
  std::function<ExternalToolCatalog(const UserDirectoryResolution&)>
      discover_tools;
  std::function<ExternalToolLaunchResult(const ExternalToolCatalog&,
                                         const std::string&,
                                         bool)>
      launch_tool;
  std::function<bool(const std::string& dir_key, std::string* out_diag)>
      open_directory;
};

// Session owner coordinating worker thread, lazy librime handle, shared
// ConfigurationCoordinator, Cloud Sync, Schemas & Deployment, Plugins &
// Switches, User Dictionary Management, routing, multi-tab dirty tracking,
// and orderly close/shutdown.
class SettingsSession {
 public:
  SettingsSession(UserDirectoryResolution bound_user_dir,
                  SettingsRimeOps rime_ops,
                  std::function<CloudSettingsOps(SettingsRime*)> cloud_ops_factory,
                  SettingsSessionCallbacks callbacks = {});
  ~SettingsSession();

  SettingsSession(const SettingsSession&) = delete;
  SettingsSession& operator=(const SettingsSession&) = delete;

  // Starts the single joinable worker. When auto_load_cloud is true, queues
  // initial Cloud Sync metadata loading asynchronously on the worker WITHOUT
  // creating the user directory or initializing librime.
  bool Start(std::function<bool()> notify_ui, bool auto_load_cloud = true);
  bool BeginInitialCloudLoad();

  void Navigate(SettingsRoute route);
  SettingsRoute CurrentRoute() const { return route_; }

  void SetSectionDirty(SettingsSection section, bool dirty);
  bool IsSectionDirty(SettingsSection section) const;
  std::vector<SettingsSection> DirtySections() const;
  std::string DirtyWorkspacesCsv() const;
  bool HasAnyDirty() const;

  CloseDecision RequestClose();
  CloseDecision ConfirmCloseDiscardDrafts();
  void CancelCloseModal();

  size_t DrainCompletions();
  bool IsBusy() const;
  bool HasPendingWork() const;
  SessionOperationState OperationState() const { return op_state_; }

  void Shutdown();

  CloudSettingsController& Cloud() { return cloud_; }
  DictionaryController& Dictionary() { return dict_; }
  SchemasSettingsController& Schemas() { return schemas_; }
  PluginsSettingsController& Plugins() { return plugins_; }
  ShortcutsSettingsController& Shortcuts() { return shortcuts_; }
  AppearanceSettingsController& Appearance() { return appearance_; }
  SkinsSettingsController& Skins() { return skins_; }
  GeneralSettingsController& General() { return general_; }
  ImportSettingsController& Import() { return import_; }
  SettingsRime& Rime() { return rime_; }
  ConfigurationCoordinator& Coordinator() { return coordinator_; }
  const UserDirectoryResolution& BoundUserDir() const { return bound_user_dir_; }

 private:
  void OnChildBusyChanged(bool busy, const char* operation);
  void SyncAppearanceDirty();
  void SyncGeneralDirty();
  void InvalidateGeneralForTarget(std::optional<ConfigTarget> target,
                                  bool preserve_dirty_drafts);
  void InvalidateShortcutsForTarget(const std::vector<ConfigTarget>& targets,
                                    bool preserve_dirty_drafts);
  bool EnsureRecoveryScanAsync();
  void RegisterUnresolvedBatches(
      const std::vector<UnresolvedBatchInfo>& batches);
  void TriggerLazyLoadForRoute();
  void EnterClosingSequence();

  UserDirectoryResolution bound_user_dir_;
  SettingsRime rime_;
  SettingsWorker worker_;
  ConfigurationCoordinator coordinator_;
  SettingsSessionCallbacks callbacks_;
  CloudSettingsController cloud_;
  DictionaryController dict_;
  SchemasSettingsController schemas_;
  PluginsSettingsController plugins_;
  ShortcutsSettingsController shortcuts_;
  AppearanceSettingsController appearance_;
  SkinsSettingsController skins_;
  GeneralSettingsController general_;
  ImportSettingsController import_;

  SettingsRoute route_;
  std::set<SettingsSection> dirty_sections_;
  SessionOperationState op_state_;
  bool close_confirmed_ = false;
  bool close_waited_for_import_ = false;
  bool dict_auto_refreshed_ = false;
  bool schemas_auto_loaded_ = false;
  bool plugins_auto_loaded_ = false;
  bool shortcuts_auto_loaded_ = false;
  bool appearance_auto_loaded_ = false;
  bool skins_auto_loaded_ = false;
  bool general_auto_loaded_ = false;
  bool advanced_auto_loaded_ = false;
  std::string pending_adv_schema_target_;
  bool import_auto_loaded_ = false;
  bool recovery_scan_done_ = false;
  bool recovery_scan_in_flight_ = false;
  bool shutdown_done_ = false;
  std::shared_ptr<bool> alive_;
};

}  // namespace hare
