// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "ConfigurationPanel.h"
#include "ExternalRimeTools.h"
#include "SkinPanel.h"
#include "SwitcherSettings.h"

#include <HareUserDirectory.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace hare {

constexpr size_t kSchemasCatalogPageSize = 8u;
constexpr size_t kExternalToolsPageSize = 8u;

// Strict allowlist validation for page->host Phase 9.2 bridge verbs:
// schemas.*, deploy.workspace, maintenance.*, tools.*.
bool ValidateSchemasVerbFields(const std::wstring& verb,
                               const SkinFields& fields,
                               std::string* out_error = nullptr);

struct SchemasPanelHostCallbacks {
  std::function<UserDirectoryResolution()> resolve_target_dir;
  std::function<UserDirectoryResolution()> resolve_live_target_dir;
  std::filesystem::path shared_dir;

  std::function<void(const std::wstring&)> post_message;

  // Worker job submission:
  // `kind`: 0 = kRimeRead (non-exclusive), 1 = kSettingsIo (non-exclusive),
  //         2 = kSettingsDeploy (exclusive).
  std::function<SkinWorkerSubmitStatus(int job_mode,
                                       std::function<void()> work,
                                       std::function<void(bool)> on_done)>
      submit_worker_job;
  std::function<bool()> is_host_busy;
  std::function<void(bool busy, const wchar_t* operation)> set_host_busy;

  // Worker-side operations.
  std::function<SwitcherSnapshot()> read_switcher;
  std::function<SwitcherApplyResult(const SwitcherApplyRequest& req)>
      apply_switcher;
  std::function<WorkspaceRedeployResult()> redeploy_workspace;
  std::function<ExternalToolCatalog(const UserDirectoryResolution& hare_dir)>
      discover_tools;
  std::function<ExternalToolLaunchResult(const ExternalToolCatalog& catalog,
                                         const std::string& token,
                                         bool confirmed)>
      launch_tool;

  // UI-thread callbacks.
  std::function<void()> on_switcher_committed;
  std::function<void()> on_workspace_redeployed;
  std::function<bool()> request_dict_handoff;
  std::function<bool(const std::string& dir_key, std::string* out_diag)>
      open_directory;

  bool synchronous_workers_for_test = false;
  bool fail_rng_for_test = false;
};

// Native UI-thread controller for Phase 9.2 Schemas, Deployment & Maintenance.
class SchemasPanelController {
 public:
  SchemasPanelController(SchemasPanelHostCallbacks callbacks,
                         ConfigurationCoordinator* coordinator = nullptr);
  ~SchemasPanelController();

  SchemasPanelController(const SchemasPanelController&) = delete;
  SchemasPanelController& operator=(const SchemasPanelController&) = delete;

  // Returns true if the message belongs to Phase 9.2 verbs and was handled.
  bool HandleMessage(const std::wstring& raw_message);

  // Handles `config.discard` if `draft_token` is owned by this controller.
  bool TryDiscardDraft(uint64_t request_id, const std::string& draft_token);

  void Shutdown();
  void InvalidateCache(bool preserve_dirty_drafts = false);

  bool HasDirtyDraft() const;
  std::string LatestRevision() const { return last_revision_; }
  std::string ActiveDraftToken() const { return active_draft_token_; }

 private:
  struct DraftState {
    std::string draft_token;
    std::string revision_token;
    std::vector<std::string> enabled_schema_ids;
    std::vector<std::string> hotkeys;
    std::vector<std::string> sync_page_size_schemas;
    std::map<std::string, SchemaCustomFileBaseline> schema_custom_baselines;
    int page_size = 5;
    bool schemas_modified = false;
    bool hotkeys_modified = false;
    bool page_size_modified = false;
  };

  void HandleSchemasList(uint64_t request_id, const SkinFields& fields);
  void HandleSchemasDetail(uint64_t request_id, const SkinFields& fields);
  void HandleSchemasBegin(uint64_t request_id, const SkinFields& fields);
  void HandleSchemasToggle(uint64_t request_id, const SkinFields& fields);
  void HandleSchemasMove(uint64_t request_id, const SkinFields& fields);
  void HandleSchemasOptions(uint64_t request_id, const SkinFields& fields);
  void HandleSchemasApply(uint64_t request_id, const SkinFields& fields);
  void HandleSchemasDeploy(uint64_t request_id, const SkinFields& fields);
  void HandleMaintenanceTools(uint64_t request_id, const SkinFields& fields);
  void HandleMaintenanceLaunch(uint64_t request_id, const SkinFields& fields);
  void HandleMaintenanceDict(uint64_t request_id, const SkinFields& fields);
  void HandleMaintenanceOpenDir(uint64_t request_id, const SkinFields& fields);

  void PostSchemasListPage(uint64_t request_id,
                           uint64_t page,
                           const std::wstring& query_lower);
  void PostSchemasState(uint64_t request_id);
  void PostConfigResult(uint64_t request_id,
                        const wchar_t* operation,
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

  SkinWorkerSubmitStatus SubmitJob(int job_mode,
                                   std::function<void()> work,
                                   std::function<void(bool)> on_done);

  SchemasPanelHostCallbacks callbacks_;
  std::unique_ptr<ConfigurationCoordinator> owned_coordinator_;
  ConfigurationCoordinator* coordinator_ = nullptr;
  std::shared_ptr<std::atomic<bool>> alive_;

  bool snapshot_loaded_ = false;
  SwitcherSnapshot snapshot_;
  std::string last_revision_;

  std::string active_draft_token_;
  DraftState active_draft_;

  ExternalToolCatalog tool_catalog_;
};

}  // namespace hare
