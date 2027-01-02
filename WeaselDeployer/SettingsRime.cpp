// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SettingsRime.h"

#include <algorithm>
#include <utility>

namespace hare {

class SettingsRime::CallScope {
 public:
  explicit CallScope(SettingsRime* owner) : owner_(owner) {
    owner_->RecordCallEnter();
  }
  ~CallScope() { owner_->RecordCallLeave(); }

  CallScope(const CallScope&) = delete;
  CallScope& operator=(const CallScope&) = delete;

 private:
  SettingsRime* owner_;
};

SettingsRime::SettingsRime(SettingsRimeOps ops) : ops_(std::move(ops)) {}

void SettingsRime::RecordCallEnter() {
  const std::thread::id tid = std::this_thread::get_id();
  std::lock_guard<std::mutex> lock(diag_mu_);
  ++rime_call_count_;
  ++active_calls_;
  if (active_calls_ > max_concurrent_calls_)
    max_concurrent_calls_ = active_calls_;
  if (std::find(observed_threads_.begin(), observed_threads_.end(), tid) ==
      observed_threads_.end()) {
    observed_threads_.push_back(tid);
    if (observed_threads_.size() > 1)
      cross_thread_violation_ = true;
  }
}

void SettingsRime::RecordCallLeave() {
  std::lock_guard<std::mutex> lock(diag_mu_);
  if (active_calls_ > 0)
    --active_calls_;
}

RimeInitResult SettingsRime::EnsureInitialized() {
  {
    std::lock_guard<std::mutex> lock(state_mu_);
    if (state_ == SettingsRimeState::kReady) {
      return RimeInitResult{true, SettingsRimeState::kReady, ""};
    }
    if (state_ == SettingsRimeState::kFailed) {
      return RimeInitResult{false, SettingsRimeState::kFailed, last_error_};
    }
    if (state_ == SettingsRimeState::kStopped) {
      return RimeInitResult{false, SettingsRimeState::kStopped, "stopped"};
    }
    state_ = SettingsRimeState::kInitializing;
  }

  CallScope scope(this);
  {
    std::lock_guard<std::mutex> lock(diag_mu_);
    ++init_attempts_;
  }

  std::string err;
  if (!ops_.ensure_user_dir || !ops_.ensure_user_dir(&err)) {
    std::lock_guard<std::mutex> lock(state_mu_);
    state_ = SettingsRimeState::kFailed;
    last_error_ = err.empty() ? "user_dir_failed" : err;
    return RimeInitResult{false, state_, last_error_};
  }

  err.clear();
  if (!ops_.initialize_rime || !ops_.initialize_rime(&err)) {
    std::lock_guard<std::mutex> lock(state_mu_);
    state_ = SettingsRimeState::kFailed;
    last_error_ = err.empty() ? "rime_init_failed" : err;
    return RimeInitResult{false, state_, last_error_};
  }

  std::lock_guard<std::mutex> lock(state_mu_);
  if (state_ == SettingsRimeState::kStopped) {
    return RimeInitResult{false, SettingsRimeState::kStopped, "stopped"};
  }
  state_ = SettingsRimeState::kReady;
  last_error_.clear();
  return RimeInitResult{true, SettingsRimeState::kReady, ""};
}

AppearanceSnapshot SettingsRime::ReadAppearance() {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok)
    return AppearanceSnapshot{};

  CallScope scope(this);
  if (!ops_.read_appearance)
    return AppearanceSnapshot{};
  return ops_.read_appearance();
}

SettingsSyncResult SettingsRime::Sync() {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    SettingsSyncResult res;
    res.configurator_outcome = 1;
    res.cloud_error = CloudSyncError::kNone;
    res.init_failed = true;
    return res;
  }

  CallScope scope(this);
  if (!ops_.sync) {
    SettingsSyncResult res;
    res.configurator_outcome = 1;
    return res;
  }
  return ops_.sync();
}

weasel::SkinDeployResult SettingsRime::DeploySkin(
    const std::string& target_skin_id,
    const weasel::FileHashSnapshot& expected_custom_yaml) {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    weasel::SkinDeployResult res;
    res.status = weasel::SkinDeployStatus::kDeployFailedRolledBack;
    res.diagnostic = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.deploy_skin) {
    weasel::SkinDeployResult res;
    res.status = weasel::SkinDeployStatus::kDeployFailedRolledBack;
    res.diagnostic = "deploy_unavailable";
    return res;
  }
  return ops_.deploy_skin(target_skin_id, expected_custom_yaml);
}

ImportResult SettingsRime::Import(
    const ImportPlan& plan,
    const std::atomic<bool>* cancel,
    const TransactionProgressCallback& progress) {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    ImportResult res;
    res.status = ImportResultStatus::kPreconditionFailed;
    res.failure_phase = "rime_init";
    res.error_detail = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.run_import) {
    ImportResult res;
    res.status = ImportResultStatus::kPreconditionFailed;
    res.failure_phase = "rime_import";
    res.error_detail = "import_unavailable";
    return res;
  }
  return ops_.run_import(plan, cancel, progress);
}

SymbolSchemaListResult SettingsRime::ListSymbolSchemas() {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    SymbolSchemaListResult res;
    res.ok = false;
    res.error_code = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.list_symbol_schemas) {
    SymbolSchemaListResult res;
    res.ok = false;
    res.error_code = "symbols_unavailable";
    return res;
  }
  return ops_.list_symbol_schemas();
}

SymbolSettingsSnapshot SettingsRime::ReadSymbols(
    const SymbolReadRequest& request) {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    SymbolSettingsSnapshot res;
    res.ok = false;
    res.schema_id = request.schema_id;
    res.code = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.read_symbols) {
    SymbolSettingsSnapshot res;
    res.ok = false;
    res.schema_id = request.schema_id;
    res.code = "symbols_unavailable";
    return res;
  }
  return ops_.read_symbols(request);
}

SymbolDeployResult SettingsRime::ApplySymbols(
    const SymbolApplyRequest& request) {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    SymbolDeployResult res;
    res.status = SymbolDeployStatus::kDeployFailedRolledBack;
    res.diagnostic = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.apply_symbols) {
    SymbolDeployResult res;
    res.status = SymbolDeployStatus::kDeployFailedRolledBack;
    res.diagnostic = "symbols_unavailable";
    return res;
  }
  return ops_.apply_symbols(request);
}

SchemaCatalogResult SettingsRime::ReadSchemaCatalog() {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    SchemaCatalogResult res;
    res.ok = false;
    res.error_code = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.read_schema_catalog) {
    SchemaCatalogResult res;
    res.ok = false;
    res.error_code = "config_unavailable";
    return res;
  }
  return ops_.read_schema_catalog();
}

PluginSnapshot SettingsRime::ReadPlugins(const std::string& schema_id) {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    PluginSnapshot res;
    res.ok = false;
    res.schema_id = schema_id;
    res.code = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.read_plugins) {
    PluginSnapshot res;
    res.ok = false;
    res.schema_id = schema_id;
    res.code = "plugins_unavailable";
    return res;
  }
  return ops_.read_plugins(schema_id);
}

PluginApplyResult SettingsRime::ApplyPlugins(
    const PluginApplyRequest& request) {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    PluginApplyResult res;
    res.code = ConfigTransactionCode::kDeployFailedRolledBack;
    res.phase = "rime_init";
    res.diagnostic = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.apply_plugins) {
    PluginApplyResult res;
    res.code = ConfigTransactionCode::kDeployFailedRolledBack;
    res.phase = "plugins_apply";
    res.diagnostic = "plugins_unavailable";
    return res;
  }
  return ops_.apply_plugins(request);
}

SwitcherSnapshot SettingsRime::ReadSwitcher() {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    SwitcherSnapshot res;
    res.ok = false;
    res.code = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.read_switcher) {
    SwitcherSnapshot res;
    res.ok = false;
    res.code = "switcher_unavailable";
    return res;
  }
  return ops_.read_switcher();
}

SwitcherApplyResult SettingsRime::ApplySwitcher(
    const SwitcherApplyRequest& request) {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    SwitcherApplyResult res;
    res.code = ConfigTransactionCode::kDeployFailedRolledBack;
    res.phase = "rime_init";
    res.diagnostic = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.apply_switcher) {
    SwitcherApplyResult res;
    res.code = ConfigTransactionCode::kDeployFailedRolledBack;
    res.phase = "switcher_apply";
    res.diagnostic = "switcher_unavailable";
    return res;
  }
  return ops_.apply_switcher(request);
}

WorkspaceRedeployResult SettingsRime::RedeployWorkspace() {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    WorkspaceRedeployResult res;
    res.code = ConfigTransactionCode::kDeployFailed;
    res.phase = "rime_init";
    res.diagnostic = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.redeploy_workspace) {
    WorkspaceRedeployResult res;
    res.code = ConfigTransactionCode::kDeployFailed;
    res.phase = "deploy";
    res.diagnostic = "redeploy_unavailable";
    return res;
  }
  return ops_.redeploy_workspace();
}

StyleSettingsSnapshot SettingsRime::ReadAppearanceSettings() {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    StyleSettingsSnapshot res;
    res.ok = false;
    res.code = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.read_appearance_settings) {
    StyleSettingsSnapshot res;
    res.ok = false;
    res.code = "appearance_unavailable";
    return res;
  }
  return ops_.read_appearance_settings();
}

FontPageResult SettingsRime::QueryFonts(const std::wstring& query,
                                        uint64_t page,
                                        bool force_reload) {
  // Font enumeration uses DirectWrite on the worker thread and does NOT require
  // librime initialization!
  if (!ops_.query_fonts) {
    FontPageResult res;
    res.ok = false;
    res.diagnostic = "fonts_unavailable";
    return res;
  }
  return ops_.query_fonts(query, page, force_reload);
}

StylePreviewSnapshot SettingsRime::ResolveAppearancePreview(
    const AppearancePreviewRequest& request) {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    StylePreviewSnapshot res;
    res.ok = false;
    res.request_id = request.request_id;
    res.sequence = request.sequence;
    res.diagnostic = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.resolve_appearance_preview) {
    StylePreviewSnapshot res;
    res.ok = false;
    res.request_id = request.request_id;
    res.sequence = request.sequence;
    res.diagnostic = "preview_unavailable";
    return res;
  }
  return ops_.resolve_appearance_preview(request);
}

AppearanceApplyResult SettingsRime::ApplyAppearance(
    const AppearanceApplyRequest& request) {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    AppearanceApplyResult res;
    res.code = ConfigTransactionCode::kDeployFailedRolledBack;
    res.phase = "rime_init";
    res.diagnostic = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.apply_appearance) {
    AppearanceApplyResult res;
    res.code = ConfigTransactionCode::kDeployFailedRolledBack;
    res.phase = "appearance_apply";
    res.diagnostic = "appearance_unavailable";
    return res;
  }
  return ops_.apply_appearance(request);
}

DescriptorCatalogSnapshot SettingsRime::ReadDescriptors(
    const std::string& schema_id) {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    DescriptorCatalogSnapshot res;
    res.ok = false;
    res.code = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.read_descriptors) {
    DescriptorCatalogSnapshot res;
    res.ok = false;
    res.code = "descriptors_unavailable";
    return res;
  }
  return ops_.read_descriptors(schema_id);
}

GeneralApplyResult SettingsRime::ApplyGeneral(
    const GeneralApplyRequest& request) {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    GeneralApplyResult res;
    res.code = ConfigTransactionCode::kDeployFailedRolledBack;
    res.phase = "rime_init";
    res.diagnostic = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.apply_general) {
    GeneralApplyResult res;
    res.code = ConfigTransactionCode::kDeployFailedRolledBack;
    res.phase = "general_apply";
    res.diagnostic = "general_unavailable";
    return res;
  }
  return ops_.apply_general(request);
}

AdvancedDocumentSnapshot SettingsRime::OpenTextDocument(
    const ConfigTarget& target) {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    AdvancedDocumentSnapshot res;
    res.ok = false;
    res.target = target;
    res.code = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.open_text_document) {
    AdvancedDocumentSnapshot res;
    res.ok = false;
    res.target = target;
    res.code = "text_unavailable";
    return res;
  }
  return ops_.open_text_document(target);
}

AdvancedTextValidationResult SettingsRime::ValidateText(
    std::string_view proposed,
    std::string_view original,
    const ConfigTarget& target) {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    AdvancedTextValidationResult res;
    res.ok = false;
    res.code = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.validate_text) {
    AdvancedTextValidationResult res;
    res.ok = false;
    res.code = "text_unavailable";
    return res;
  }
  return ops_.validate_text(proposed, original, target);
}

AdvancedTextApplyResult SettingsRime::ApplyText(
    const AdvancedTextApplyRequest& request) {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    AdvancedTextApplyResult res;
    res.code = ConfigTransactionCode::kDeployFailedRolledBack;
    res.phase = "rime_init";
    res.diagnostic = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.apply_text) {
    AdvancedTextApplyResult res;
    res.code = ConfigTransactionCode::kDeployFailedRolledBack;
    res.phase = "text_apply";
    res.diagnostic = "text_unavailable";
    return res;
  }
  return ops_.apply_text(request);
}

DictionaryResult SettingsRime::RunDictionaryOperation(
    const DictionaryRequest& request) {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    DictionaryResult res;
    res.ok = false;
    res.operation = request.operation;
    res.status_code =
        init.error_code.empty() ? "dict_rime_init_failed" : init.error_code;
    res.diagnostic = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.run_dictionary_operation) {
    DictionaryResult res;
    res.ok = false;
    res.operation = request.operation;
    res.status_code = "dict_unavailable";
    res.diagnostic = "dictionary_operation_unavailable";
    return res;
  }
  return ops_.run_dictionary_operation(request);
}

ShortcutSnapshot SettingsRime::ReadShortcuts(
    const ShortcutReadRequest& request) {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    ShortcutSnapshot res;
    res.ok = false;
    res.code = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.read_shortcuts) {
    ShortcutSnapshot res;
    res.ok = false;
    res.code = "shortcuts_unavailable";
    return res;
  }
  return ops_.read_shortcuts(request);
}

ShortcutApplyResult SettingsRime::ApplyShortcuts(
    const ShortcutApplyRequest& request) {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    ShortcutApplyResult res;
    res.code = ConfigTransactionCode::kDeployFailedRolledBack;
    res.phase = "rime_init";
    res.diagnostic = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.apply_shortcuts) {
    ShortcutApplyResult res;
    res.code = ConfigTransactionCode::kDeployFailedRolledBack;
    res.phase = "shortcuts_apply";
    res.diagnostic = "shortcuts_unavailable";
    return res;
  }
  return ops_.apply_shortcuts(request);
}

ShortcutKeyParseResult SettingsRime::ValidateShortcutKey(
    const std::string& key_text,
    ShortcutKeyPurpose purpose) {
  const RimeInitResult init = EnsureInitialized();
  if (!init.ok) {
    ShortcutKeyParseResult res;
    res.ok = false;
    res.code = init.error_code;
    return res;
  }

  CallScope scope(this);
  if (!ops_.validate_shortcut_key) {
    return ParseShortcutKey(key_text, purpose, nullptr);
  }
  return ops_.validate_shortcut_key(key_text, purpose);
}

std::vector<UnresolvedBatchInfo> SettingsRime::ScanUnresolvedBatches(
    const std::filesystem::path& user_dir) {
  if (ops_.scan_unresolved_batches) {
    return ops_.scan_unresolved_batches(user_dir);
  }
  return DiscoverUnresolvedBatchTransactions(user_dir);
}

bool SettingsRime::ReconcileBatchManifest(
    const std::filesystem::path& manifest_path,
    std::string* out_err,
    std::string_view expected_batch_id,
    size_t expected_target_count,
    const std::vector<ConfigTarget>& expected_targets,
    std::string_view expected_manifest_sha256) {
  if (ops_.reconcile_batch_manifest) {
    return ops_.reconcile_batch_manifest(manifest_path, out_err,
                                         expected_batch_id,
                                         expected_target_count,
                                         expected_targets,
                                         expected_manifest_sha256);
  }
  return MarkBatchTransactionReconciled(
      manifest_path, out_err, expected_batch_id, expected_target_count,
      expected_targets, expected_manifest_sha256);
}

void SettingsRime::ShutdownOnWorker() {
  bool should_finalize = false;
  {
    std::lock_guard<std::mutex> lock(state_mu_);
    if (state_ == SettingsRimeState::kStopped)
      return;
    should_finalize = (state_ == SettingsRimeState::kReady ||
                       state_ == SettingsRimeState::kInitializing);
    state_ = SettingsRimeState::kStopped;
  }

  if (should_finalize) {
    CallScope scope(this);
    if (ops_.finalize_rime) {
      ops_.finalize_rime();
    }
  }
}

SettingsRimeState SettingsRime::State() const {
  std::lock_guard<std::mutex> lock(state_mu_);
  return state_;
}

std::string SettingsRime::LastError() const {
  std::lock_guard<std::mutex> lock(state_mu_);
  return last_error_;
}

SettingsRimeDiagnostics SettingsRime::Diagnostics() const {
  std::lock_guard<std::mutex> lock(diag_mu_);
  SettingsRimeDiagnostics diag;
  diag.init_attempts = init_attempts_;
  diag.rime_call_count = rime_call_count_;
  diag.max_concurrent_calls = max_concurrent_calls_;
  diag.distinct_thread_count = observed_threads_.size();
  diag.cross_thread_violation = cross_thread_violation_;
  return diag;
}

}  // namespace hare
