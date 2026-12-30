// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "ConfigurationPanel.h"
#include "PluginSettings.h"
#include "SkinPanel.h"

#include <HareUserDirectory.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace hare {

constexpr size_t kConfigSchemasPageSize = 8u;
constexpr size_t kPluginsListPageSize = 6u;
constexpr size_t kMaxSearchQueryChars = 128u;

// Strict allowlist validation for page->host `plugins.*` and Phase 9.1
// `config.*` bridge verbs (SPEC-STAGE9 §12.1-12.2).
bool ValidatePluginVerbFields(const std::wstring& verb,
                              const SkinFields& fields,
                              std::string* out_error = nullptr);

struct PluginPanelHostCallbacks {
  // Returns session-bound Hare user directory.
  std::function<UserDirectoryResolution()> resolve_target_dir;
  // Optional live registry check to detect mid-session user dir drift.
  std::function<UserDirectoryResolution()> resolve_live_target_dir;
  std::filesystem::path shared_dir;

  std::function<void(const std::wstring&)> post_message;

  // Serialized worker submission backed by SettingsWorker.
  // `is_deploy` == true submits an exclusive kSettingsDeploy job; false
  // submits kRimeRead.
  std::function<SkinWorkerSubmitStatus(bool is_deploy,
                                       std::function<void()> work,
                                       std::function<void(bool)> on_done)>
      submit_worker_job;
  std::function<bool()> is_host_busy;
  std::function<void(bool busy, const wchar_t* operation)> set_host_busy;

  // Worker-side Rime operations (invoked inside submit_worker_job).
  std::function<SchemaCatalogResult()> read_schema_catalog;
  std::function<PluginSnapshot(const std::string& schema_id)> read_plugins;
  std::function<PluginApplyResult(const PluginApplyRequest& request)>
      apply_plugins;

  // Invoked on UI thread after a successful non-noop plugins.apply so sibling
  // workspaces (e.g. Stage 8 symbols) invalidate cached snapshots/revisions.
  std::function<void(const std::string& schema_id)> on_plugins_committed;

  // Optional test switches.
  bool synchronous_workers_for_test = false;
  bool fail_rng_for_test = false;
};

// Native UI-thread controller for Phase 9.1 Plugins & Switches expansion and
// shared `config.schemas` / `config.select` / `config.discard` verbs.
class PluginPanelController {
 public:
  PluginPanelController(PluginPanelHostCallbacks callbacks,
                        ConfigurationCoordinator* coordinator = nullptr);
  ~PluginPanelController();

  PluginPanelController(const PluginPanelController&) = delete;
  PluginPanelController& operator=(const PluginPanelController&) = delete;

  // Returns true if the message belongs to `plugins.*` or handled `config.*`
  // verbs and was processed.
  bool HandleMessage(const std::wstring& raw_message);

  // Marks the controller inactive so late worker completions are dropped.
  void Shutdown();

  // Invalidates cached catalogs, snapshots, revisions, and local drafts.
  // When `preserve_dirty_drafts` is true (e.g. workspace redeploy), active
  // unsaved drafts and their revisions are preserved (H6).
  void InvalidateCache(bool preserve_dirty_drafts = false);

  bool HasDirtyDraft() const;
  bool HasDirtyDraftForTarget(const ConfigTarget& target) const;

  // Test/diagnostics accessors.
  std::string LatestRevisionForSchema(const std::string& schema_id) const;
  std::string ActiveDraftToken() const { return active_draft_token_; }

 private:
  struct DraftBuffer {
    std::string draft_token;
    std::string schema_id;
    std::string revision_token;
    // Keyed by item_id -> desired enabled state (Lua).
    std::map<std::string, bool> lua_edits;
    // Keyed by item_id -> desired reset (nullopt = inherit) (switches).
    std::map<std::string, std::optional<int>> switch_edits;
  };

  void HandleConfigSchemas(uint64_t request_id, const SkinFields& fields);
  void HandleConfigSelect(uint64_t request_id, const SkinFields& fields);
  void HandleConfigDiscard(uint64_t request_id, const SkinFields& fields);
  void HandlePluginsRead(uint64_t request_id, const SkinFields& fields);
  void HandlePluginsList(uint64_t request_id, const SkinFields& fields);
  void HandlePluginsDetail(uint64_t request_id, const SkinFields& fields);
  void HandlePluginsBegin(uint64_t request_id, const SkinFields& fields);
  void HandlePluginsSet(uint64_t request_id, const SkinFields& fields);
  void HandlePluginsApply(uint64_t request_id, const SkinFields& fields);

  void PostConfigResult(uint64_t request_id,
                        const wchar_t* operation,
                        const std::string& schema_id,
                        bool ok,
                        const wchar_t* code,
                        const std::string& phase = {},
                        const std::string& revision = {},
                        const std::wstring& backup_display = {},
                        bool rolled_back = false,
                        bool recovery_required = false,
                        bool reload_pending = false,
                        bool reload_failed = false,
                        const std::string& diagnostic = {},
                        bool post_publish_conflict = false);
  void PostProtocolError(uint64_t request_id, const std::wstring& verb);
  void ClearLocalDraft();

  SkinWorkerSubmitStatus SubmitJob(bool is_deploy,
                                   std::function<void()> work,
                                   std::function<void(bool)> on_done);

  PluginPanelHostCallbacks callbacks_;
  std::unique_ptr<ConfigurationCoordinator> owned_coordinator_;
  ConfigurationCoordinator* coordinator_ = nullptr;
  std::shared_ptr<std::atomic<bool>> alive_;

  bool catalog_loaded_ = false;
  uint64_t catalog_generation_ = 0;
  std::vector<SchemaTarget> known_schemas_;
  std::set<std::string> known_schema_ids_;
  std::string selected_schema_id_;

  std::map<std::string, PluginSnapshot> snapshots_;
  std::map<std::string, std::string> last_revisions_;
  std::string active_draft_token_;
  DraftBuffer active_draft_;
};

}  // namespace hare
