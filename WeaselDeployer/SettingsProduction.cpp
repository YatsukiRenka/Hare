// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "stdafx.h"
#include "SettingsProduction.h"

#include <HareCloudSync.h>
#include <WeaselUtility.h>

#pragma warning(disable : 4005)
#include <rime_api.h>
#include <rime_levers_api.h>
#pragma warning(default : 4005)

#include <atomic>
#include <memory>
#include <string>

#include "AdvancedSettings.h"
#include "AppearancePreview.h"
#include "AppearanceSettings.h"
#include "CloudCrypto.h"
#include "CloudSync.h"
#include "Configurator.h"
#include "DictionaryController.h"
#include "FontCatalog.h"
#include "ImportDeployment.h"
#include "PluginSettings.h"
#include "SettingsDeployment.h"
#include "SettingsDescriptors.h"
#include "ShortcutSettings.h"
#include "SwitcherSettings.h"
#include "SymbolSettings.h"
#include "UIStyleSettings.h"

// Exported C++ helpers in librime 1.19.0 rime.dll / rime.lib (absent from the
// RimeApi function table). Isolated in the production adapter so Core tests
// never link rime.lib directly (SPEC-shortcuts.md §4.2).
__declspec(dllimport) int RimeGetKeycodeByName(const char* name);
__declspec(dllimport) int RimeGetModifierByName(const char* name);
__declspec(dllimport) const char* RimeGetKeyName(int keycode);
__declspec(dllimport) const char* RimeGetModifierName(int modifier);

namespace hare {

namespace {

ShortcutKeyResolver MakeProductionShortcutKeyResolver() {
  ShortcutKeyResolver r;
  r.get_keycode_by_name = [](const char* name) {
    return name ? RimeGetKeycodeByName(name) : 0;
  };
  r.get_modifier_by_name = [](const char* name) {
    return name ? RimeGetModifierByName(name) : 0;
  };
  r.get_key_name = [](int code) { return RimeGetKeyName(code); };
  return r;
}

}  // namespace

bool HasRequiredRimeApis(RimeApi* rime) {
  return rime && RIME_PROVIDED(rime, setup) &&
         RIME_PROVIDED(rime, deployer_initialize) &&
         RIME_PROVIDED(rime, finalize) &&
         RIME_PROVIDED(rime, join_maintenance_thread) &&
         RIME_PROVIDED(rime, find_module) &&
         RIME_PROVIDED(rime, config_open) &&
         RIME_PROVIDED(rime, config_close) &&
         RIME_PROVIDED(rime, config_get_string) &&
         RIME_PROVIDED(rime, sync_user_data) &&
         RIME_PROVIDED(rime, deploy_config_file);
}

RimeLeversApi* CheckedLeversApi(RimeApi* rime) {
  if (!rime || !RIME_PROVIDED(rime, find_module))
    return nullptr;
  RimeModule* levers = rime->find_module("levers");
  if (!levers || !levers->get_api)
    return nullptr;
  auto* api = reinterpret_cast<RimeLeversApi*>(levers->get_api());
  if (!api || !RIME_PROVIDED(api, custom_settings_init) ||
      !RIME_PROVIDED(api, custom_settings_destroy) ||
      !RIME_PROVIDED(api, load_settings) ||
      !RIME_PROVIDED(api, settings_get_config)) {
    return nullptr;
  }
  return api;
}

bool HasSessionUserDirDrifted(const UserDirectoryResolution& bound_user_dir) {
  const UserDirectoryResolution live = ResolveHareUserDirectory();
  return !bound_user_dir.ok() || !live.ok() ||
         !PathsEqualOrdinal(live.path, bound_user_dir.path);
}

SettingsRimeOps MakeProductionSettingsRimeOps(
    const UserDirectoryResolution& bound_user_dir) {
  struct ProdState {
    std::unique_ptr<Configurator> configurator;
    FontCatalog font_catalog;
    bool rime_initialized = false;
  };
  auto state = std::make_shared<ProdState>();

  SettingsRimeOps ops;
  ops.ensure_user_dir = [bound_user_dir](std::string* out_error) -> bool {
    const DirectoryStatus status = EnsureHareUserDirectory(bound_user_dir);
    if (!status.ok) {
      if (out_error)
        *out_error = "ensure_user_dir_failed";
      return false;
    }
    return true;
  };

  ops.initialize_rime = [state, bound_user_dir](std::string* out_error) -> bool {
    RimeApi* rime = rime_get_api();
    if (!HasRequiredRimeApis(rime)) {
      if (out_error)
        *out_error = "rime_api_unavailable";
      return false;
    }

    state->configurator =
        std::make_unique<Configurator>(/*create_placeholders=*/false);
    state->configurator->Initialize(bound_user_dir.path);
    state->rime_initialized = true;

    if (!CheckedLeversApi(rime)) {
      if (out_error)
        *out_error = "levers_api_unavailable";
      if (RIME_PROVIDED(rime, join_maintenance_thread))
        rime->join_maintenance_thread();
      state->configurator.reset();
      if (RIME_PROVIDED(rime, finalize))
        rime->finalize();
      state->rime_initialized = false;
      return false;
    }
    return true;
  };

  ops.read_appearance = []() -> AppearanceSnapshot {
    AppearanceSnapshot snapshot;
    RimeApi* rime = rime_get_api();
    if (!HasRequiredRimeApis(rime))
      return snapshot;

    {
      RimeConfig cfg = {nullptr};
      if (rime->config_open("weasel", &cfg)) {
        char buf[256] = {};
        if (rime->config_get_string(&cfg, "style/skin", buf, sizeof(buf))) {
          snapshot.active_skin_id = buf;
        }
        rime->config_close(&cfg);
      }
    }

    RimeLeversApi* levers_api = CheckedLeversApi(rime);
    if (levers_api) {
      UIStyleSettings style_settings;
      if (levers_api->load_settings(style_settings.settings())) {
        const std::string light_scheme = style_settings.GetActiveColorScheme();
        const std::string dark_scheme = style_settings.GetDarkColorScheme();

        if (!light_scheme.empty())
          style_settings.SelectColorScheme(light_scheme);
        weasel::UIStyle light_style;
        if (style_settings.LoadPreviewStyle(&light_style)) {
          snapshot.light_style = std::move(light_style);
        }

        if (!dark_scheme.empty()) {
          style_settings.SelectColorScheme(dark_scheme);
        } else if (!light_scheme.empty()) {
          style_settings.SelectColorScheme(light_scheme);
        }
        weasel::UIStyle dark_style;
        if (style_settings.LoadPreviewStyle(&dark_style)) {
          snapshot.dark_style = std::move(dark_style);
        }
      }
    }

    snapshot.valid = true;
    return snapshot;
  };

  ops.sync = [state, bound_user_dir]() -> SettingsSyncResult {
    SettingsSyncResult result;
    if (HasSessionUserDirDrifted(bound_user_dir)) {
      result.configurator_outcome = 1;
      result.dir_changed = true;
      return result;
    }
    if (!state->configurator)
      return result;
    result.configurator_outcome =
        state->configurator->SyncUserData(/*show_dialogs=*/false);
    // Capture thread-local cloud error on the exact worker thread that called
    // SyncUserData().
    result.cloud_error = LastCloudSyncError();
    return result;
  };

  ops.deploy_skin =
      [state, bound_user_dir](
          const std::string& target_skin_id,
          const weasel::FileHashSnapshot& expected_custom_yaml)
      -> weasel::SkinDeployResult {
    if (HasSessionUserDirDrifted(bound_user_dir)) {
      weasel::SkinDeployResult res;
      res.status = weasel::SkinDeployStatus::kDeployFailedRolledBack;
      res.diagnostic = "user_dir_changed";
      return res;
    }
    if (!state->configurator) {
      weasel::SkinDeployResult res;
      res.status = weasel::SkinDeployStatus::kDeployFailedRolledBack;
      res.diagnostic = "configurator_unavailable";
      return res;
    }
    return state->configurator->DeploySkinConfiguration(target_skin_id,
                                                        expected_custom_yaml);
  };

  ops.run_import = [bound_user_dir](
                       const ImportPlan& plan,
                       const std::atomic<bool>* cancel,
                       const TransactionProgressCallback& progress)
      -> ImportResult {
    if (HasSessionUserDirDrifted(bound_user_dir)) {
      ImportResult res;
      res.status = ImportResultStatus::kPreconditionFailed;
      res.failure_phase = "user_directory";
      res.error_detail = "user_dir_changed";
      return res;
    }
    RimeApi* rime = rime_get_api();
    RimeLeversApi* levers = CheckedLeversApi(rime);
    ImportDeploymentHooks hooks;
    hooks.shared_dir = WeaselSharedDataPath();
    return ExecuteImportWithRime(plan, rime, levers,
                                 SyncDirectory(bound_user_dir.path), cancel,
                                 progress, hooks);
  };

  ops.list_symbol_schemas = []() -> SymbolSchemaListResult {
    return ListSymbolSchemas(rime_get_api());
  };

  ops.read_symbols =
      [bound_user_dir](const SymbolReadRequest& req) -> SymbolSettingsSnapshot {
    SymbolSettingsLocation loc;
    loc.user_dir = bound_user_dir.path;
    loc.shared_dir = WeaselSharedDataPath();
    loc.schema_id = req.schema_id;
    return ReadSymbolSettings(rime_get_api(), loc);
  };

  ops.apply_symbols =
      [bound_user_dir](const SymbolApplyRequest& req) -> SymbolDeployResult {
    if (HasSessionUserDirDrifted(bound_user_dir)) {
      SymbolDeployResult res;
      res.status = SymbolDeployStatus::kConflict;
      res.diagnostic = "user_dir_changed";
      return res;
    }
    return ExecuteSymbolDeployTransaction(req, rime_get_api());
  };

  ops.read_schema_catalog = [bound_user_dir]() -> SchemaCatalogResult {
    return ReadSchemaCatalog(rime_get_api(), bound_user_dir.path,
                             WeaselSharedDataPath());
  };

  ops.read_plugins =
      [bound_user_dir](const std::string& schema_id) -> PluginSnapshot {
    return ReadPluginSettings(rime_get_api(), bound_user_dir.path,
                              WeaselSharedDataPath(), schema_id);
  };

  ops.apply_plugins =
      [bound_user_dir](const PluginApplyRequest& req) -> PluginApplyResult {
    if (HasSessionUserDirDrifted(bound_user_dir)) {
      PluginApplyResult res;
      res.code = ConfigTransactionCode::kConflict;
      res.phase = "validate";
      res.diagnostic = "user_dir_changed";
      return res;
    }
    SettingsDeploymentHooks hooks;
    hooks.check_user_dir_unchanged = [bound_user_dir]() {
      return !HasSessionUserDirDrifted(bound_user_dir);
    };
    hooks.configured_sync_dir = SyncDirectory(bound_user_dir.path);
    return ExecutePluginApplyTransaction(req, rime_get_api(), hooks);
  };

  ops.read_switcher = [bound_user_dir]() -> SwitcherSnapshot {
    RimeApi* rime = rime_get_api();
    return ReadSwitcherSettings(rime, CheckedLeversApi(rime),
                                bound_user_dir.path, WeaselSharedDataPath());
  };

  ops.apply_switcher =
      [bound_user_dir](const SwitcherApplyRequest& req) -> SwitcherApplyResult {
    if (HasSessionUserDirDrifted(bound_user_dir)) {
      SwitcherApplyResult res;
      res.code = ConfigTransactionCode::kConflict;
      res.phase = "validate";
      res.diagnostic = "user_dir_changed";
      return res;
    }
    RimeApi* rime = rime_get_api();
    SettingsDeploymentHooks hooks;
    hooks.check_user_dir_unchanged = [bound_user_dir]() {
      return !HasSessionUserDirDrifted(bound_user_dir);
    };
    hooks.configured_sync_dir = SyncDirectory(bound_user_dir.path);
    return ExecuteSwitcherApplyTransaction(req, rime, CheckedLeversApi(rime),
                                           hooks);
  };

  ops.redeploy_workspace = [bound_user_dir]() -> WorkspaceRedeployResult {
    if (HasSessionUserDirDrifted(bound_user_dir)) {
      WorkspaceRedeployResult res;
      res.code = ConfigTransactionCode::kConflict;
      res.phase = "validate";
      res.diagnostic = "user_dir_changed";
      return res;
    }
    SettingsDeploymentHooks hooks;
    hooks.check_user_dir_unchanged = [bound_user_dir]() {
      return !HasSessionUserDirDrifted(bound_user_dir);
    };
    hooks.configured_sync_dir = SyncDirectory(bound_user_dir.path);
    return ExecuteWorkspaceRedeploy(bound_user_dir.path, WeaselSharedDataPath(),
                                    rime_get_api(), hooks);
  };

  ops.read_appearance_settings = [bound_user_dir]() -> StyleSettingsSnapshot {
    return ReadAppearanceSettings(rime_get_api(), bound_user_dir.path,
                                  WeaselSharedDataPath());
  };

  ops.query_fonts = [state](const std::wstring& query, uint64_t page,
                            bool force_reload) -> FontPageResult {
    std::string err;
    if (!state->font_catalog.EnsureLoaded(force_reload, &err)) {
      FontPageResult res;
      res.ok = false;
      res.diagnostic = err;
      return res;
    }
    return state->font_catalog.QueryPage(query, page);
  };

  ops.resolve_appearance_preview =
      [bound_user_dir](const AppearancePreviewRequest& req)
      -> StylePreviewSnapshot {
    return ResolveAppearancePreviewStyle(rime_get_api(), bound_user_dir.path,
                                         WeaselSharedDataPath(), req);
  };

  ops.apply_appearance =
      [bound_user_dir](const AppearanceApplyRequest& req)
      -> AppearanceApplyResult {
    if (HasSessionUserDirDrifted(bound_user_dir)) {
      AppearanceApplyResult res;
      res.code = ConfigTransactionCode::kConflict;
      res.phase = "validate";
      res.diagnostic = "user_dir_changed";
      return res;
    }
    SettingsDeploymentHooks hooks;
    hooks.check_user_dir_unchanged = [bound_user_dir]() {
      return !HasSessionUserDirDrifted(bound_user_dir);
    };
    hooks.configured_sync_dir = SyncDirectory(bound_user_dir.path);
    return ExecuteAppearanceApplyTransaction(req, rime_get_api(), hooks);
  };

  ops.read_descriptors =
      [bound_user_dir](const std::string& schema_id)
      -> DescriptorCatalogSnapshot {
    return ReadDescriptorCatalog(rime_get_api(), bound_user_dir.path,
                                 WeaselSharedDataPath(), schema_id);
  };

  ops.apply_general =
      [bound_user_dir](const GeneralApplyRequest& req) -> GeneralApplyResult {
    if (HasSessionUserDirDrifted(bound_user_dir)) {
      GeneralApplyResult res;
      res.code = ConfigTransactionCode::kConflict;
      res.phase = "validate";
      res.diagnostic = "user_dir_changed";
      return res;
    }
    SettingsDeploymentHooks hooks;
    hooks.check_user_dir_unchanged = [bound_user_dir]() {
      return !HasSessionUserDirDrifted(bound_user_dir);
    };
    hooks.configured_sync_dir = SyncDirectory(bound_user_dir.path);
    return ExecuteGeneralApplyTransaction(req, rime_get_api(), hooks);
  };

  ops.open_text_document =
      [bound_user_dir](const ConfigTarget& target) -> AdvancedDocumentSnapshot {
    return OpenAdvancedDocument(bound_user_dir.path, target, rime_get_api());
  };

  ops.validate_text =
      [](std::string_view proposed, std::string_view original,
         const ConfigTarget& target) -> AdvancedTextValidationResult {
    return ValidateAdvancedTextDraft(proposed, original, target,
                                     rime_get_api());
  };

  ops.apply_text =
      [bound_user_dir](const AdvancedTextApplyRequest& req)
      -> AdvancedTextApplyResult {
    if (HasSessionUserDirDrifted(bound_user_dir)) {
      AdvancedTextApplyResult res;
      res.code = ConfigTransactionCode::kConflict;
      res.phase = "validate";
      res.diagnostic = "user_dir_changed";
      return res;
    }
    SettingsDeploymentHooks hooks;
    hooks.check_user_dir_unchanged = [bound_user_dir]() {
      return !HasSessionUserDirDrifted(bound_user_dir);
    };
    hooks.configured_sync_dir = SyncDirectory(bound_user_dir.path);
    return ExecuteAdvancedTextApplyTransaction(req, rime_get_api(), hooks);
  };

  ops.run_dictionary_operation =
      [bound_user_dir](const DictionaryRequest& req) -> DictionaryResult {
    RimeApi* rime = rime_get_api();
    DictionaryExecutionHooks hooks;
    hooks.check_user_dir_unchanged = [bound_user_dir]() {
      return !HasSessionUserDirDrifted(bound_user_dir);
    };
    return ExecuteDictionaryOperationWithRime(
        req, rime, CheckedLeversApi(rime), bound_user_dir.path, hooks);
  };

  ops.read_shortcuts =
      [bound_user_dir](const ShortcutReadRequest& req) -> ShortcutSnapshot {
    RimeApi* rime = rime_get_api();
    ShortcutReadRequest copy = req;
    if (copy.user_dir.empty())
      copy.user_dir = bound_user_dir.path;
    if (copy.shared_dir.empty())
      copy.shared_dir = WeaselSharedDataPath();
    if (!copy.resolver.get_keycode_by_name)
      copy.resolver = MakeProductionShortcutKeyResolver();
    return ReadShortcutSettings(rime, CheckedLeversApi(rime), copy);
  };

  ops.apply_shortcuts =
      [bound_user_dir](const ShortcutApplyRequest& req) -> ShortcutApplyResult {
    if (HasSessionUserDirDrifted(bound_user_dir)) {
      ShortcutApplyResult res;
      res.code = ConfigTransactionCode::kConflict;
      res.phase = "validate";
      res.diagnostic = "user_dir_changed";
      return res;
    }
    RimeApi* rime = rime_get_api();
    ShortcutApplyRequest copy = req;
    if (copy.user_dir.empty())
      copy.user_dir = bound_user_dir.path;
    if (copy.shared_dir.empty())
      copy.shared_dir = WeaselSharedDataPath();
    if (!copy.resolver.get_keycode_by_name)
      copy.resolver = MakeProductionShortcutKeyResolver();
    SettingsDeploymentHooks hooks;
    hooks.check_user_dir_unchanged = [bound_user_dir]() {
      return !HasSessionUserDirDrifted(bound_user_dir);
    };
    hooks.configured_sync_dir = SyncDirectory(bound_user_dir.path);
    return ExecuteShortcutApplyTransaction(copy, rime, CheckedLeversApi(rime),
                                           hooks);
  };

  ops.validate_shortcut_key = [](const std::string& key_text,
                                 ShortcutKeyPurpose purpose)
      -> ShortcutKeyParseResult {
    const ShortcutKeyResolver resolver = MakeProductionShortcutKeyResolver();
    return ParseShortcutKey(key_text, purpose, &resolver);
  };

  ops.scan_unresolved_batches =
      [](const std::filesystem::path& user_dir) {
        return DiscoverUnresolvedBatchTransactions(user_dir);
      };

  ops.reconcile_batch_manifest =
      [](const std::filesystem::path& manifest_path, std::string* out_err,
         std::string_view expected_batch_id, size_t expected_target_count,
         const std::vector<ConfigTarget>& expected_targets,
         std::string_view expected_manifest_sha256) {
        return MarkBatchTransactionReconciled(
            manifest_path, out_err, expected_batch_id, expected_target_count,
            expected_targets, expected_manifest_sha256);
      };

  ops.finalize_rime = [state]() {
    RimeApi* rime = rime_get_api();
    if (state->rime_initialized && rime &&
        RIME_PROVIDED(rime, join_maintenance_thread)) {
      rime->join_maintenance_thread();
    }
    state->configurator.reset();
    if (state->rime_initialized && rime && RIME_PROVIDED(rime, finalize)) {
      rime->finalize();
    }
    state->rime_initialized = false;
  };

  return ops;
}

CloudSettingsOps MakeProductionCloudSettingsOps(
    const UserDirectoryResolution& bound_user_dir,
    SettingsRime* settings_rime) {
  CloudSettingsOps ops;
  ops.load_for_editing = []() { return SyncConfig::LoadForEditing(); };
  ops.has_cached_data_key = []() { return LoadCachedDataKey().has_value(); };
  ops.read_interval_minutes = []() { return SyncIntervalMinutes(); };
  ops.read_sync_on_startup = []() { return SyncOnStartup(); };
  ops.read_installation_id = [bound_user_dir]() {
    return InstallationId(bound_user_dir.path);
  };
  ops.read_sync_dir = [bound_user_dir]() {
    return SyncDirectory(bound_user_dir.path);
  };
  ops.save_config_and_schedule = [](const SyncConfig& config,
                                    unsigned interval_minutes,
                                    bool on_startup) {
    return config.Save() && SaveSyncSchedule(interval_minutes, on_startup);
  };
  ops.test_backend = [](const SyncConfig& config) {
    return TestBackend(config);
  };
  ops.setup_data_key = [](const std::string& password) {
    return SetUpDataKey(password);
  };
  ops.run_sync = [settings_rime]() {
    return settings_rime ? settings_rime->Sync() : SettingsSyncResult{};
  };
  return ops;
}

}  // namespace hare
