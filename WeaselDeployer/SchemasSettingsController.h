// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "ConfigurationPanel.h"
#include "ExternalRimeTools.h"
#include "SettingsRime.h"
#include "SettingsWorker.h"
#include "SwitcherSettings.h"
#include "SymbolSettings.h"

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

struct SchemasViewState {
  bool loaded = false;
  bool loading = false;
  bool busy = false;
  bool tools_loading = false;
  bool dirty = false;
  uint64_t draft_revision = 1;

  std::filesystem::path user_dir;
  bool fix_schema_list_order = false;
  bool unsupported_yaml = false;

  bool recovery_locked = false;
  std::wstring recovery_backup_path;
  bool conflict_locked = false;
  std::string conflict_owner;
  bool conflict_reload_required = false;
  bool user_dir_drifted = false;
  bool post_publish_conflict = false;

  bool reload_pending = false;
  bool reload_failed = false;
  bool redeploy_guard_open = false;

  std::vector<SwitcherSchemaItem> all_schemas;
  std::vector<std::string> enabled_schema_ids;
  std::vector<std::string> hotkeys;
  std::vector<std::string> default_hotkeys;
  int page_size = 5;
  std::vector<SchemaPageSizeOverride> page_size_overrides;
  std::set<std::string> sync_page_size_schemas;
  std::map<std::string, std::vector<std::string>> stage8_expand_keys;

  std::string hotkey_error_code;
  std::string hotkey_error_detail;
  std::string schema_search_query;
  std::string detail_schema_id;

  ExternalToolCatalog tool_catalog;
  std::optional<ExternalToolInfo> pending_tool_launch;

  std::string status_level;  // "", "busy", "ok", "warn", "error", "recovery"
  std::string status_code;
  std::string diagnostic;
};

struct SchemasControllerCallbacks {
  SettingsWorker* worker = nullptr;
  SettingsRime* rime = nullptr;
  ConfigurationCoordinator* coordinator = nullptr;
  UserDirectoryResolution bound_user_dir;
  std::function<UserDirectoryResolution()> resolve_live_user_dir;
  std::filesystem::path shared_dir;

  std::function<ExternalToolCatalog(const UserDirectoryResolution& hare_dir)>
      discover_tools;
  std::function<ExternalToolLaunchResult(const ExternalToolCatalog& catalog,
                                         const std::string& token,
                                         bool confirmed)>
      launch_tool;
  std::function<bool(const std::string& dir_key, std::string* out_diag)>
      open_directory;

  std::function<void(const SchemasViewState&)> on_state_changed;
  std::function<void(bool busy, const char* operation)> on_busy_changed;
  std::function<void(bool dirty)> on_dirty_changed;
  std::function<bool()> is_external_busy;
  std::function<void()> on_switcher_committed;
  std::function<void()> on_workspace_redeployed;
};

// Pure C++17 UI-thread controller for native Schemas & Deployment.
// Reuses SwitcherSettings, ExternalRimeTools, and ConfigurationCoordinator
// with no UI toolkit dependencies.
class SchemasSettingsController {
 public:
  explicit SchemasSettingsController(SchemasControllerCallbacks callbacks);
  ~SchemasSettingsController() = default;

  SchemasSettingsController(const SchemasSettingsController&) = delete;
  SchemasSettingsController& operator=(const SchemasSettingsController&) =
      delete;

  const SchemasViewState& State() const { return state_; }
  bool HasDirtyDraft() const { return state_.dirty; }

  bool EnsureLoaded();
  bool Refresh(bool reconcile_recovery = false);
  bool RefreshTools();

  void ToggleSchema(const std::string& schema_id, bool enabled);
  void MoveEnabledSchema(const std::string& schema_id, int delta);
  bool SetHotkeys(const std::vector<std::string>& hotkeys);
  bool AddHotkey(const std::string& hotkey);
  void RemoveHotkey(size_t index);
  void ResetDefaultHotkeys();
  void SetPageSize(int page_size);
  bool ToggleSyncPageSizeSchema(const std::string& schema_id, bool sync);
  void SetSchemaSearchQuery(const std::string& query);
  void SetDetailSchema(const std::string& schema_id);
  void RefreshLockFlags();

  void DiscardDraft();
  bool Apply();

  bool RequestRedeployOnly();
  bool ConfirmRedeploySavedOnly();
  void CancelRedeployGuard();

  bool RequestLaunchTool(const std::string& launch_token);
  bool ConfirmLaunchTool();
  void CancelLaunchTool();

  bool OpenDirectory(const std::string& dir_key);

  void OnTargetsInvalidated(const std::vector<ConfigTarget>& targets,
                            bool preserve_dirty_drafts);
  void Shutdown();

 private:
  bool CanEditTarget(bool need_draft);
  bool EnsureCoordinatorDraft();
  void ReleaseCoordinatorDraft();
  void SyncLockFlags();
  void RebuildDerivedViews();
  void RevalidateHotkeysForEnabledDraft();
  void SyncDirtyFlag(bool emit_callback = true);
  void RestoreDraftFromSnapshot();
  bool CheckUserDirDrift();
  bool ExecuteRedeployJob();
  bool LaunchToolOnWorker(const std::string& token, bool confirmed);
  void SetStatus(const std::string& level,
                 const std::string& code,
                 const std::string& diagnostic = {});
  void EmitState();

  SchemasControllerCallbacks callbacks_;
  SwitcherSnapshot snapshot_;
  std::string last_revision_;
  std::string active_draft_token_;
  bool schemas_modified_ = false;
  bool hotkeys_modified_ = false;
  bool page_size_modified_ = false;
  bool last_emitted_dirty_ = false;
  SchemasViewState state_;
  std::shared_ptr<bool> alive_;
  std::shared_ptr<std::set<std::string>> locked_sync_schemas_;
};

}  // namespace hare
