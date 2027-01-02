// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "AdvancedSettings.h"
#include "AppearancePreview.h"
#include "AppearanceSettings.h"
#include "CloudSync.h"
#include "FontCatalog.h"
#include "ImportDeployment.h"
#include "PluginSettings.h"
#include "SettingsConfiguration.h"
#include "SettingsDescriptors.h"
#include "ShortcutSettings.h"
#include "SkinStore.h"
#include "SwitcherSettings.h"
#include "SymbolSettings.h"

#include "UserDataImport.h"
#include "UserDictionaryService.h"

#include <WeaselIPCData.h>

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace hare {

enum class SettingsRimeState {
  kUninitialized,
  kInitializing,
  kReady,
  kFailed,
  kStopped,
};

struct RimeInitResult {
  bool ok = false;
  SettingsRimeState state = SettingsRimeState::kUninitialized;
  std::string error_code;
};

struct AppearanceSnapshot {
  bool valid = false;
  std::string active_skin_id;
  std::optional<weasel::UIStyle> light_style;
  std::optional<weasel::UIStyle> dark_style;
};

struct SettingsSyncResult {
  int configurator_outcome = 1;
  CloudSyncError cloud_error = CloudSyncError::kNone;
  bool init_failed = false;
  bool dir_changed = false;
};

struct SymbolReadRequest {
  std::string schema_id;
};

enum class DictionaryOperationKind {
  kRefresh,
  kBackup,
  kRestore,
  kExport,
  kImport,
};

struct DictionaryRequest {
  DictionaryOperationKind operation = DictionaryOperationKind::kRefresh;
  std::string dict_name;
  std::filesystem::path file_path;
};

struct DictionaryResult {
  bool ok = false;
  DictionaryOperationKind operation = DictionaryOperationKind::kRefresh;
  std::string status_code;
  std::vector<std::string> dictionaries;
  bool has_dictionaries = false;
  std::optional<int> record_count;
  std::filesystem::path snapshot_path;
  std::filesystem::path sync_dir;
  std::string diagnostic;
  bool reload_pending = false;
  bool reload_failed = false;
  bool list_refresh_failed = false;
};

struct SettingsRimeOps {
  std::function<bool(std::string* out_error)> ensure_user_dir;
  std::function<bool(std::string* out_error)> initialize_rime;
  std::function<AppearanceSnapshot()> read_appearance;
  std::function<SettingsSyncResult()> sync;
  std::function<weasel::SkinDeployResult(
      const std::string& target_skin_id,
      const weasel::FileHashSnapshot& expected_custom_yaml)>
      deploy_skin;
  std::function<ImportResult(const ImportPlan& plan,
                             const std::atomic<bool>* cancel,
                             const TransactionProgressCallback& progress)>
      run_import;
  std::function<SymbolSchemaListResult()> list_symbol_schemas;
  std::function<SymbolSettingsSnapshot(const SymbolReadRequest&)> read_symbols;
  std::function<SymbolDeployResult(const SymbolApplyRequest&)> apply_symbols;
  std::function<SchemaCatalogResult()> read_schema_catalog;
  std::function<PluginSnapshot(const std::string& schema_id)> read_plugins;
  std::function<PluginApplyResult(const PluginApplyRequest&)> apply_plugins;
  std::function<SwitcherSnapshot()> read_switcher;
  std::function<SwitcherApplyResult(const SwitcherApplyRequest&)>
      apply_switcher;
  std::function<WorkspaceRedeployResult()> redeploy_workspace;
  std::function<StyleSettingsSnapshot()> read_appearance_settings;
  std::function<FontPageResult(const std::wstring& query,
                               uint64_t page,
                               bool force_reload)>
      query_fonts;
  std::function<StylePreviewSnapshot(const AppearancePreviewRequest& req)>
      resolve_appearance_preview;
  std::function<AppearanceApplyResult(const AppearanceApplyRequest& req)>
      apply_appearance;
  std::function<DescriptorCatalogSnapshot(const std::string& schema_id)>
      read_descriptors;
  std::function<GeneralApplyResult(const GeneralApplyRequest& req)>
      apply_general;
  std::function<AdvancedDocumentSnapshot(const ConfigTarget& target)>
      open_text_document;
  std::function<AdvancedTextValidationResult(std::string_view proposed,
                                             std::string_view original,
                                             const ConfigTarget& target)>
      validate_text;
  std::function<AdvancedTextApplyResult(const AdvancedTextApplyRequest& req)>
      apply_text;
  std::function<DictionaryResult(const DictionaryRequest& req)>
      run_dictionary_operation;
  std::function<ShortcutSnapshot(const ShortcutReadRequest& req)>
      read_shortcuts;
  std::function<ShortcutApplyResult(const ShortcutApplyRequest& req)>
      apply_shortcuts;
  std::function<ShortcutKeyParseResult(const std::string& key_text,
                                       ShortcutKeyPurpose purpose)>
      validate_shortcut_key;
  std::function<std::vector<UnresolvedBatchInfo>(
      const std::filesystem::path& user_dir)>
      scan_unresolved_batches;
  std::function<bool(const std::filesystem::path& manifest_path,
                     std::string* out_err,
                     std::string_view expected_batch_id,
                     size_t expected_target_count,
                     const std::vector<ConfigTarget>& expected_targets,
                     std::string_view expected_manifest_sha256)>
      reconcile_batch_manifest;
  std::function<void()> finalize_rime;
};

struct SettingsRimeDiagnostics {
  size_t init_attempts = 0;
  size_t rime_call_count = 0;
  int max_concurrent_calls = 0;
  size_t distinct_thread_count = 0;
  bool cross_thread_violation = false;
};

// Worker-owned lazy librime session manager for SettingsSession.
//
// All operational methods (EnsureInitialized, ReadAppearance, Sync,
// DeploySkin, ShutdownOnWorker) must run exclusively on the SettingsWorker
// thread. Initialization happens lazily on the first Rime-dependent operation
// and initialization failure is sticky for the session.
class SettingsRime {
 public:
  explicit SettingsRime(SettingsRimeOps ops);
  ~SettingsRime() = default;

  SettingsRime(const SettingsRime&) = delete;
  SettingsRime& operator=(const SettingsRime&) = delete;

  // Worker-only operations.
  RimeInitResult EnsureInitialized();
  AppearanceSnapshot ReadAppearance();
  SettingsSyncResult Sync();
  weasel::SkinDeployResult DeploySkin(
      const std::string& target_skin_id,
      const weasel::FileHashSnapshot& expected_custom_yaml);
  ImportResult Import(const ImportPlan& plan,
                      const std::atomic<bool>* cancel = nullptr,
                      const TransactionProgressCallback& progress = {});
  SymbolSchemaListResult ListSymbolSchemas();
  SymbolSettingsSnapshot ReadSymbols(const SymbolReadRequest& request);
  SymbolDeployResult ApplySymbols(const SymbolApplyRequest& request);
  SchemaCatalogResult ReadSchemaCatalog();
  PluginSnapshot ReadPlugins(const std::string& schema_id);
  PluginApplyResult ApplyPlugins(const PluginApplyRequest& request);
  SwitcherSnapshot ReadSwitcher();
  SwitcherApplyResult ApplySwitcher(const SwitcherApplyRequest& request);
  WorkspaceRedeployResult RedeployWorkspace();
  StyleSettingsSnapshot ReadAppearanceSettings();
  FontPageResult QueryFonts(const std::wstring& query,
                            uint64_t page,
                            bool force_reload);
  StylePreviewSnapshot ResolveAppearancePreview(
      const AppearancePreviewRequest& request);
  AppearanceApplyResult ApplyAppearance(const AppearanceApplyRequest& request);
  DescriptorCatalogSnapshot ReadDescriptors(const std::string& schema_id);
  GeneralApplyResult ApplyGeneral(const GeneralApplyRequest& request);
  AdvancedDocumentSnapshot OpenTextDocument(const ConfigTarget& target);
  AdvancedTextValidationResult ValidateText(std::string_view proposed,
                                            std::string_view original,
                                            const ConfigTarget& target);
  AdvancedTextApplyResult ApplyText(const AdvancedTextApplyRequest& request);
  DictionaryResult RunDictionaryOperation(const DictionaryRequest& request);
  ShortcutSnapshot ReadShortcuts(const ShortcutReadRequest& request);
  ShortcutApplyResult ApplyShortcuts(const ShortcutApplyRequest& request);
  ShortcutKeyParseResult ValidateShortcutKey(const std::string& key_text,
                                             ShortcutKeyPurpose purpose);
  // Scans incomplete batch recovery manifests without initializing librime or
  // creating user_dir.
  std::vector<UnresolvedBatchInfo> ScanUnresolvedBatches(
      const std::filesystem::path& user_dir);
  bool ReconcileBatchManifest(
      const std::filesystem::path& manifest_path,
      std::string* out_err,
      std::string_view expected_batch_id = {},
      size_t expected_target_count = 0,
      const std::vector<ConfigTarget>& expected_targets = {},
      std::string_view expected_manifest_sha256 = {});
  void ShutdownOnWorker();

  // Thread-safe state and diagnostics inspection.
  SettingsRimeState State() const;
  std::string LastError() const;
  SettingsRimeDiagnostics Diagnostics() const;

 private:
  class CallScope;

  void RecordCallEnter();
  void RecordCallLeave();

  SettingsRimeOps ops_;
  mutable std::mutex state_mu_;
  SettingsRimeState state_ = SettingsRimeState::kUninitialized;
  std::string last_error_;

  // Instrumentation for single-thread and concurrency=1 verification.
  mutable std::mutex diag_mu_;
  size_t init_attempts_ = 0;
  size_t rime_call_count_ = 0;
  int active_calls_ = 0;
  int max_concurrent_calls_ = 0;
  std::vector<std::thread::id> observed_threads_;
  bool cross_thread_violation_ = false;
};

}  // namespace hare
