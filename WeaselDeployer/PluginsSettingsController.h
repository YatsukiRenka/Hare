// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "ConfigurationPanel.h"
#include "PluginSettings.h"
#include "SettingsRime.h"
#include "SettingsWorker.h"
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

enum class PluginFilterKind {
  kAll = 0,
  kSwitch = 1,
  kProcessor = 2,
  kFilter = 3,
  kTranslator = 4,
};

struct PluginsViewState {
  bool loaded = false;
  bool loading = false;
  bool busy = false;
  bool dirty = false;
  bool symbols_dirty = false;
  bool plugins_dirty = false;
  uint64_t draft_revision = 1;

  std::vector<SchemaTarget> schemas;
  std::string selected_schema_id;
  std::string selected_schema_name;
  std::string target_filename;
  std::string pending_schema_switch;

  bool recovery_locked = false;
  std::wstring recovery_backup_path;
  bool conflict_reload_required = false;
  bool user_dir_drifted = false;
  bool post_publish_conflict = false;
  bool reload_pending = false;
  bool reload_failed = false;

  // Stage 8 Symbol Candidates (hare.symbols) state
  SymbolSettingsSnapshot symbol_snapshot;
  bool symbols_enabled = false;
  std::string symbols_expand_key = "F8";
  bool symbols_readonly_by_conflict = false;
  std::string symbols_conflict_owner;
  bool symbols_editable = false;
  std::string symbols_key_conflict_reason;
  std::string symbols_recommended_initial_key;
  bool symbols_needs_initial_key_confirm = false;

  // Switches & Lua Components state
  PluginSnapshot plugin_snapshot;
  bool plugins_readonly_by_conflict = false;
  std::string plugins_conflict_owner;
  bool plugins_editable = false;
  bool paired_warning = false;

  // Effective (draft-merged) items & filtered projections
  std::vector<SchemaSwitchInfo> effective_switches;
  std::vector<LuaComponentInfo> effective_lua_components;
  std::vector<SchemaSwitchInfo> filtered_switches;
  std::vector<LuaComponentInfo> filtered_lua_components;
  std::set<std::string> expanded_lua_ids;
  std::string search_query;
  PluginFilterKind filter_kind = PluginFilterKind::kAll;

  int count_all = 0;
  int count_switch = 0;
  int count_processor = 0;
  int count_filter = 0;
  int count_translator = 0;

  std::string status_level;  // "", "busy", "ok", "warn", "error", "recovery"
  std::string status_code;
  std::string diagnostic;
};

struct PluginsControllerCallbacks {
  SettingsWorker* worker = nullptr;
  SettingsRime* rime = nullptr;
  ConfigurationCoordinator* coordinator = nullptr;
  UserDirectoryResolution bound_user_dir;
  std::function<UserDirectoryResolution()> resolve_live_user_dir;
  std::filesystem::path shared_dir;

  std::function<void(const PluginsViewState&)> on_state_changed;
  std::function<void(bool busy, const char* operation)> on_busy_changed;
  std::function<void(bool dirty)> on_dirty_changed;
  std::function<bool()> is_external_busy;
  std::function<void(const std::string& schema_id)> on_symbols_committed;
  std::function<void(const std::string& schema_id)> on_plugins_committed;
};

// Pure C++17 UI-thread controller unifying PluginSettings (switches & Lua) and
// SymbolSettings (hare.symbols) over one shared schema target and coordinator.
class PluginsSettingsController {
 public:
  explicit PluginsSettingsController(PluginsControllerCallbacks callbacks);
  ~PluginsSettingsController() = default;

  PluginsSettingsController(const PluginsSettingsController&) = delete;
  PluginsSettingsController& operator=(const PluginsSettingsController&) =
      delete;

  const PluginsViewState& State() const { return state_; }
  bool HasDirtyDraft() const { return state_.dirty; }

  bool EnsureLoaded();
  bool Refresh(bool reconcile_recovery = false);

  bool RequestSelectSchema(const std::string& schema_id);
  bool ConfirmSchemaSwitchDiscard();
  void CancelSchemaSwitch();

  // Stage 8 Symbol Candidates enablement (key editing belongs to Shortcuts;
  // initial key selection is permitted only when enabling from disabled state).
  bool SetSymbolsEnabled(bool enabled);
  bool EnableSymbolsWithInitialKey(const std::string& expand_key);

  // Switches & Lua edits
  bool SetLuaEnabled(const std::string& item_id, bool enabled);
  bool SetSwitchReset(const std::string& item_id,
                      std::optional<int> reset_value);

  // Cross-draft conflict resolution
  void DiscardOtherDraftAndEditSymbols();
  void DiscardOtherDraftAndEditPlugins();
  bool SaveOtherDraft();

  // Non-dirty filter / UI expansion
  void SetSearchQuery(const std::string& query);
  void SetFilterKind(PluginFilterKind kind);
  void ToggleLuaExpanded(const std::string& item_id);
  bool RevealItemForFocus(const std::string& item_id,
                          bool* out_filters_cleared = nullptr);

  void DiscardDraft();
  bool Apply();

  void OnWorkspaceTargetsChanged(const std::vector<ConfigTarget>& targets,
                                 bool preserve_dirty_drafts);
  void RefreshLockFlags();
  void Shutdown();

 private:
  ConfigTarget ActiveTarget() const;
  bool LoadSchemaBundle(
      const std::string& requested_schema_id,
      bool reload_catalog,
      std::optional<ConfigTarget> reconcile_recovery_target = std::nullopt);
  bool EnsureSymbolsDraft();
  bool EnsurePluginsDraft();
  void ReleaseSymbolsDraft();
  void ReleasePluginsDraft();
  void ReleaseAllDrafts();
  void RestoreFromSnapshots();
  void RebuildDerivedViews();
  void SyncLockFlags();
  void SyncDirtyFlag(bool emit_callback = true);
  bool CheckUserDirDrift();
  bool ApplySymbolsJob();
  bool ApplyPluginsJob();
  void SetStatus(const std::string& level,
                 const std::string& code,
                 const std::string& diagnostic = {});
  void EmitState();

  PluginsControllerCallbacks callbacks_;
  PluginSnapshot plugin_snap_;
  SymbolSettingsSnapshot symbol_snap_;
  std::string last_revision_;

  std::string symbols_draft_token_;
  bool symbols_draft_enabled_ = false;
  std::string symbols_draft_key_ = "F8";

  std::string plugins_draft_token_;
  std::map<std::string, bool> lua_edits_;
  std::map<std::string, std::optional<int>> switch_edits_;

  bool last_emitted_dirty_ = false;
  PluginsViewState state_;
  std::shared_ptr<bool> alive_;
};

}  // namespace hare
