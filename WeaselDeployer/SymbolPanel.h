// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "CustomYamlPatch.h"
#include "ImportPanel.h"
#include "SkinPanel.h"
#include "SymbolSettings.h"

#include <HareUserDirectory.h>

#include <atomic>
#include <cstddef>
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

constexpr size_t kSymbolSchemasPageSize = 50u;

// Extends AssembleFullSettingsPageHtml with exactly-once marker validation for
// plugins-panel.{css,html,js} while enforcing the 1.5 MiB safety ceiling.
bool AssembleFullSettingsPageHtml(
    const std::string& shell_html,
    const std::string& skin_css,
    const std::string& skin_html,
    const std::string& skin_js,
    const std::string& import_css,
    const std::string& import_html,
    const std::string& import_js,
    const std::string& plugins_css,
    const std::string& plugins_html,
    const std::string& plugins_js,
    std::string* out_html,
    size_t max_bytes = kMaxAssembledSettingsPageBytes);

// Strict allowlist validation for page->host `symbols.*` messages.
bool ValidateSymbolVerbFields(const std::wstring& verb,
                              const SkinFields& fields,
                              std::string* out_error = nullptr);

struct SymbolPanelHostCallbacks {
  // Returns the session-bound target user directory (H6).
  std::function<UserDirectoryResolution()> resolve_target_dir;
  // Optional live registry resolver checked before mutations to detect external
  // mid-session changes to HKCU\Software\Rime\Hare\RimeUserDir.
  std::function<UserDirectoryResolution()> resolve_live_target_dir;
  std::filesystem::path shared_dir;

  std::function<void(const std::wstring&)> post_message;

  // Serialized worker submission backed by SettingsWorker.
  // `is_deploy` is true for exclusive kSymbolDeploy mutations, false for
  // kRimeRead queries.
  std::function<SkinWorkerSubmitStatus(bool is_deploy,
                                       std::function<void()> work,
                                       std::function<void(bool)> on_done)>
      submit_worker_job;
  std::function<bool()> is_host_busy;
  std::function<void(bool busy, const wchar_t* operation)> set_host_busy;

  // Worker-side Rime operations (invoked inside submit_worker_job).
  std::function<SymbolSchemaListResult()> list_schemas;
  std::function<SymbolSettingsSnapshot(const std::string& schema_id)>
      read_symbols;
  std::function<SymbolDeployResult(const SymbolApplyRequest& req)>
      apply_symbols;

  // Optional callback invoked on UI thread after a successful non-noop symbol
  // apply so Stage 9 panels sharing the same schema custom.yaml invalidate.
  std::function<void(const std::string& schema_id)> on_symbols_committed;

  // Optional test switch: executes worker lambdas synchronously inline.
  bool synchronous_workers_for_test = false;
  // Optional test switch: simulates BCryptGenRandom failure (M8).
  bool fail_rng_for_test = false;
};

// Native UI-thread controller for the Stage 8 Plugins & Switches (Symbols) view.
// Owns session-bound opaque revisions, host-enumerated schema membership,
// strict message validation, and worker marshalling.
class SymbolPanelController {
 public:
  explicit SymbolPanelController(SymbolPanelHostCallbacks callbacks);
  ~SymbolPanelController();

  SymbolPanelController(const SymbolPanelController&) = delete;
  SymbolPanelController& operator=(const SymbolPanelController&) = delete;

  // Returns true if the message verb starts with "symbols." and was handled.
  bool HandleMessage(const std::wstring& raw_message);

  // Marks the controller inactive so late worker completions are dropped.
  void Shutdown();

  // Invalidates cached schema list and revisions.
  // When `mutated_target` is provided (H6), invalidation is target-scoped:
  // - kWeasel / kDefault: preserves cached schema revisions so unrelated
  //   mutations never wipe unsaved symbol edits.
  // - kSchema: invalidates ONLY that schema's revision, preserving all other
  //   schemas' cached revisions and catalog state.
  // When `mutated_target` is nullopt (global event): wipes all state unless
  // `preserve_active_revisions` is true (e.g. non-mutating workspace redeploy).
  void InvalidateCache(
      std::optional<ConfigTarget> mutated_target = std::nullopt,
      bool preserve_active_revisions = false);

  // Diagnostics / test helpers.
  std::string LatestRevisionForSchema(const std::string& schema_id) const;

 private:
  struct IssuedRevision {
    std::string revision;
    std::string schema_id;
    weasel::FileHashSnapshot source_snapshot;
    uint64_t pipeline_fingerprint = 0;
  };

  void HandleList(uint64_t request_id, const SkinFields& fields);
  void HandleRead(uint64_t request_id, const SkinFields& fields);
  void HandleApply(uint64_t request_id, const SkinFields& fields);

  bool IssueRevision(const SymbolSettingsSnapshot& snap,
                     std::string* out_revision);
  void PostStateMessage(uint64_t request_id,
                        const SymbolSettingsSnapshot& snap,
                        const std::string& revision);
  void PostApplyError(uint64_t request_id,
                      const std::string& schema_id,
                      const wchar_t* code,
                      const std::string& revision = {},
                      const std::wstring& backup_display = {});
  void PostProtocolError(uint64_t request_id, const std::wstring& verb);
  SkinWorkerSubmitStatus SubmitJob(bool is_deploy,
                                   std::function<void()> work,
                                   std::function<void(bool)> on_done);

  SymbolPanelHostCallbacks callbacks_;
  std::shared_ptr<std::atomic<bool>> alive_;

  // Host-enumerated enabled schemas from the latest symbols.list call.
  std::vector<SymbolSchemaListItem> known_schemas_;
  std::set<std::string> known_schema_ids_;
  std::string default_selected_schema_id_;
  bool schemas_loaded_ = false;

  // Latest valid opaque revision issued per schema_id.
  std::map<std::string, IssuedRevision> active_revisions_;
};

}  // namespace hare
