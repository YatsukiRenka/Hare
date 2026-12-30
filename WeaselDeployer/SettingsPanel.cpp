// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "stdafx.h"
#include "SettingsPanel.h"

#include <HareCloudSync.h>
#include <HareUserDirectory.h>
#include <WeaselUtility.h>

#include <shlobj.h>
#include <shobjidl.h>
#include <wrl.h>

#include <WebView2.h>
#pragma warning(disable : 4005)
#include <rime_api.h>
#include <rime_levers_api.h>
#pragma warning(default : 4005)

#include <atomic>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "AdvancedSettings.h"
#include "AppearancePanel.h"
#include "AppearancePreview.h"
#include "AppearanceSettings.h"
#include "CloudCrypto.h"
#include "CloudHttp.h"
#include "CloudSync.h"
#include "ConfigurationPanel.h"
#include "Configurator.h"
#include "ExternalRimeTools.h"
#include "FontCatalog.h"
#include "GeneralPanel.h"
#include "ImportPanel.h"
#include "PluginPanel.h"
#include "PluginSettings.h"
#include "SchemasPanel.h"
#include "SettingsAppearance.h"
#include "SettingsDescriptors.h"
#include "SettingsHandoff.h"
#include "SettingsResources.h"
#include "SettingsRime.h"
#include "SettingsWorker.h"
#include "SkinPanel.h"
#include "SwitcherSettings.h"
#include "SymbolPanel.h"
#include "SymbolSettings.h"
#include "UIStyleSettings.h"
#include "WeaselDeployer.h"

#pragma comment(lib, "WebView2LoaderStatic.lib")

#ifndef IDS_STR_SETTINGS_PANEL_FAILED
#define IDS_STR_SETTINGS_PANEL_FAILED 160
#endif

namespace hare {

namespace {

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

// Host and page exchange unit-separated key=value pairs, values percent-encoded
// the way encodeURIComponent produces them.
constexpr wchar_t kSeparator = L'\x1f';

// Wake-up posted by SettingsWorker when a completion is queued or the worker
// finishes exiting. Carries no owning raw pointer in lParam.
constexpr UINT kWorkerWakeUp = WM_APP + 1;
// Posted by SkinPanelController incremental render ticks to run a closure on
// the UI thread. lParam owns a std::function<void()>.
constexpr UINT kSkinUiTask = WM_APP + 2;

struct TaskResult {
  const wchar_t* code = L"";
  bool ok = false;
  bool refresh = false;
  bool clear_password = false;
};

using Fields = std::map<std::wstring, std::wstring>;

std::wstring Field(const Fields& fields, const wchar_t* name) {
  const auto it = fields.find(name);
  return it == fields.end() ? std::wstring() : it->second;
}

std::string NarrowAscii(const std::wstring& text) {
  std::string out;
  out.reserve(text.size());
  for (wchar_t c : text)
    out.push_back(c > 0 && c < 128 ? static_cast<char>(c) : '?');
  return out;
}

std::string PercentDecode(const std::string& value) {
  std::string out;
  out.reserve(value.size());
  for (size_t i = 0; i < value.size(); ++i) {
    if (value[i] != '%' || i + 2 >= value.size()) {
      out.push_back(value[i]);
      continue;
    }
    const auto digit = [](char c) -> int {
      if (c >= '0' && c <= '9')
        return c - '0';
      if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
      if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
      return -1;
    };
    const int high = digit(value[i + 1]);
    const int low = digit(value[i + 2]);
    if (high < 0 || low < 0) {
      out.push_back(value[i]);
      continue;
    }
    out.push_back(static_cast<char>((high << 4) | low));
    i += 2;
  }
  return out;
}

std::wstring Encode(const std::wstring& verb, const Fields& fields) {
  std::wstring message = verb;
  for (const auto& [key, value] : fields) {
    const std::string encoded = UriEncode(wtou8(value), true);
    message += kSeparator;
    message += key;
    message += L'=';
    message += std::wstring(encoded.begin(), encoded.end());
  }
  return message;
}

std::wstring Decode(const std::wstring& message, Fields* fields) {
  size_t begin = message.find(kSeparator);
  const std::wstring verb = message.substr(0, begin);
  while (begin != std::wstring::npos) {
    const size_t end = message.find(kSeparator, begin + 1);
    const std::wstring pair =
        message.substr(begin + 1, end == std::wstring::npos ? std::wstring::npos
                                                            : end - begin - 1);
    const size_t split = pair.find(L'=');
    if (split != std::wstring::npos && split > 0) {
      (*fields)[pair.substr(0, split)] =
          u8tow(PercentDecode(NarrowAscii(pair.substr(split + 1))));
    }
    begin = end;
  }
  return verb;
}

SyncConfig ConfigFromFields(const Fields& fields) {
  SyncConfig config;
  const std::wstring backend = Field(fields, L"backend");
  if (backend == L"localdir")
    config.backend = SyncConfig::Backend::kLocalDir;
  else if (backend == L"s3")
    config.backend = SyncConfig::Backend::kS3;
  else if (backend == L"webdav")
    config.backend = SyncConfig::Backend::kWebDav;
  else if (backend == L"worker")
    config.backend = SyncConfig::Backend::kWorker;

  config.local_dir = Field(fields, L"localDir");

  config.endpoint = wtou8(Field(fields, L"endpoint"));
  config.bucket = wtou8(Field(fields, L"bucket"));
  config.prefix = wtou8(Field(fields, L"prefix"));
  if (config.prefix.empty())
    config.prefix = "hare/";
  config.access_key = wtou8(Field(fields, L"accessKey"));
  config.secret_key = wtou8(Field(fields, L"secretKey"));

  config.dav_url = wtou8(Field(fields, L"davUrl"));
  config.dav_username = wtou8(Field(fields, L"davUsername"));
  config.dav_password = wtou8(Field(fields, L"davPassword"));

  config.worker_url = wtou8(Field(fields, L"workerUrl"));
  config.worker_token = wtou8(Field(fields, L"workerToken"));
  return config;
}

void MergeStoredSecrets(SyncConfig* config) {
  const SyncConfig stored = SyncConfig::LoadForEditing();
  if (config->access_key.empty())
    config->access_key = stored.access_key;
  if (config->secret_key.empty())
    config->secret_key = stored.secret_key;
  if (config->dav_password.empty())
    config->dav_password = stored.dav_password;
  if (config->worker_token.empty())
    config->worker_token = stored.worker_token;
}

unsigned IntervalFromFields(const Fields& fields) {
  const std::wstring value = Field(fields, L"intervalMinutes");
  if (value.empty())
    return 0;
  try {
    const long minutes = std::stol(value);
    return minutes < 0 ? 0 : static_cast<unsigned>(minutes);
  } catch (const std::exception&) {
    return 0;
  }
}

const wchar_t* BackendName(SyncConfig::Backend backend) {
  switch (backend) {
    case SyncConfig::Backend::kLocalDir:
      return L"localdir";
    case SyncConfig::Backend::kS3:
      return L"s3";
    case SyncConfig::Backend::kWebDav:
      return L"webdav";
    case SyncConfig::Backend::kWorker:
      return L"worker";
    case SyncConfig::Backend::kNone:
    default:
      return L"none";
  }
}

const wchar_t* KeySetupCode(KeySetupResult result) {
  switch (result) {
    case KeySetupResult::kOk:
      return L"key_ok";
    case KeySetupResult::kPasswordTooShort:
      return L"key_short";
    case KeySetupResult::kNoBackend:
      return L"key_no_backend";
    case KeySetupResult::kWrongPassword:
      return L"key_wrong_password";
    case KeySetupResult::kKeyGenerationFailed:
      return L"key_generate_failed";
    case KeySetupResult::kPublishFailed:
      return L"key_publish_failed";
    case KeySetupResult::kCacheFailed:
      return L"key_cache_failed";
    case KeySetupResult::kStorageUnreachable:
    default:
      return L"key_unreachable";
  }
}

std::wstring WebViewProfilePath() {
  PWSTR local = nullptr;
  if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)))
    return {};
  std::wstring path(local);
  CoTaskMemFree(local);
  path += L"\\Hare\\WebView2";
  return path;
}

std::wstring LoadPage() {
  const SettingsPageResult result = LoadProductionSettingsDocument();
  return result.ok ? result.utf16 : std::wstring();
}

bool IsTrustedEmbeddedDocumentUri(LPCWSTR uri) {
  if (!uri)
    return false;
  if (_wcsicmp(uri, L"about:blank") == 0)
    return true;
  return _wcsnicmp(uri, L"data:text/html", 14) == 0;
}

const wchar_t* LocalizedInitialWindowTitle() {
  const LANGID lang = get_language_id();
  if (lang == MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_SIMPLIFIED))
    return L"\u7D2B\u6BEB\u8BBE\u7F6E";
  if (lang == MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_TRADITIONAL))
    return L"\u7D2B\u6BEB\u8A2D\u5B9A";
  return L"Hare Settings";
}

const wchar_t* LocalizedLoadingText() {
  const LANGID lang = get_language_id();
  if (lang == MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_SIMPLIFIED))
    return L"\u6B63\u5728\u52A0\u8F7D\u8BBE\u7F6E\u2026";
  if (lang == MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_TRADITIONAL))
    return L"\u6B63\u5728\u8F09\u5165\u8A2D\u5B9A\u2026";
  return L"Loading settings...";
}

void ExtractTrustedDroppedFiles(
    ICoreWebView2WebMessageReceivedEventArgs* args,
    std::vector<std::filesystem::path>* out_paths,
    bool* out_supported) {
  if (out_paths)
    out_paths->clear();
  if (out_supported)
    *out_supported = false;
  if (!args || !out_paths)
    return;

  ComPtr<ICoreWebView2WebMessageReceivedEventArgs2> args2;
  if (FAILED(args->QueryInterface(IID_PPV_ARGS(args2.ReleaseAndGetAddressOf()))) ||
      !args2) {
    return;
  }
  if (out_supported)
    *out_supported = true;

  ComPtr<ICoreWebView2ObjectCollectionView> objects;
  if (FAILED(args2->get_AdditionalObjects(objects.ReleaseAndGetAddressOf())) ||
      !objects) {
    return;
  }

  UINT count = 0;
  if (FAILED(objects->get_Count(&count)) || count == 0) {
    return;
  }
  if (count > 1) {
    return;
  }

  ComPtr<IUnknown> item;
  if (FAILED(objects->GetValueAtIndex(0, item.ReleaseAndGetAddressOf())) ||
      !item) {
    return;
  }
  ComPtr<ICoreWebView2File> file;
  if (FAILED(item.As(&file)) || !file) {
    return;
  }
  LPWSTR raw_path = nullptr;
  if (SUCCEEDED(file->get_Path(&raw_path)) && raw_path) {
    if (*raw_path != L'\0') {
      out_paths->emplace_back(raw_path);
    }
    CoTaskMemFree(raw_path);
  }
}

bool PickSkinImportFile(HWND owner,
                        bool allow_ssf,
                        std::filesystem::path* out_path) {
  if (!out_path)
    return false;
  out_path->clear();

  ComPtr<IFileOpenDialog> dialog;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr,
                              CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(dialog.ReleaseAndGetAddressOf()))) ||
      !dialog) {
    return false;
  }

  DWORD options = 0;
  if (SUCCEEDED(dialog->GetOptions(&options))) {
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST |
                       FOS_PATHMUSTEXIST | FOS_NODEREFERENCELINKS);
  }

  static const COMDLG_FILTERSPEC kAllSkinSpecs[] = {
      {L"\u76AE\u80A4\u5305\u4E0E\u56FE\u7247 (*.ssf;*.png;*.apng;*.jpg;*.jpeg;*.bmp)",
       L"*.ssf;*.png;*.apng;*.jpg;*.jpeg;*.bmp"},
      {L"\u641C\u72D7\u76AE\u80A4\u5305 (*.ssf)", L"*.ssf"},
      {L"\u56FE\u7247\u6587\u4EF6 (*.png;*.apng;*.jpg;*.jpeg;*.bmp)",
       L"*.png;*.apng;*.jpg;*.jpeg;*.bmp"},
  };
  static const COMDLG_FILTERSPEC kImageOnlySpecs[] = {
      {L"\u56FE\u7247\u6587\u4EF6 (*.png;*.apng;*.jpg;*.jpeg;*.bmp)",
       L"*.png;*.apng;*.jpg;*.jpeg;*.bmp"},
  };
  if (allow_ssf) {
    dialog->SetFileTypes(_countof(kAllSkinSpecs), kAllSkinSpecs);
  } else {
    dialog->SetFileTypes(_countof(kImageOnlySpecs), kImageOnlySpecs);
  }
  dialog->SetFileTypeIndex(1);

  if (FAILED(dialog->Show(owner)))
    return false;

  ComPtr<IShellItem> item;
  if (FAILED(dialog->GetResult(item.ReleaseAndGetAddressOf())) || !item)
    return false;

  PWSTR file_path = nullptr;
  if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &file_path)) || !file_path)
    return false;
  *out_path = std::filesystem::path(file_path);
  CoTaskMemFree(file_path);
  return !out_path->empty();
}

bool PickImportSourceFolder(HWND owner, std::filesystem::path* out_folder) {
  if (!out_folder)
    return false;
  out_folder->clear();

  ComPtr<IFileOpenDialog> dialog;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr,
                              CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(dialog.ReleaseAndGetAddressOf()))) ||
      !dialog) {
    return false;
  }

  DWORD options = 0;
  if (SUCCEEDED(dialog->GetOptions(&options))) {
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM |
                       FOS_PATHMUSTEXIST | FOS_NODEREFERENCELINKS);
  }

  if (FAILED(dialog->Show(owner)))
    return false;

  ComPtr<IShellItem> item;
  if (FAILED(dialog->GetResult(item.ReleaseAndGetAddressOf())) || !item)
    return false;

  PWSTR folder_path = nullptr;
  if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &folder_path)) ||
      !folder_path) {
    return false;
  }
  *out_folder = std::filesystem::path(folder_path);
  CoTaskMemFree(folder_path);
  return !out_folder->empty();
}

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

// Production SettingsRime backend; every callback runs strictly on the
// SettingsWorker thread and binds to one session UserDirectoryResolution (H6).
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

RECT WindowWorkArea(HWND window) {
  HMONITOR mon = window ? MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST)
                        : nullptr;
  if (mon) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(mon, &info) && !IsRectEmpty(&info.rcWork)) {
      return info.rcWork;
    }
  }
  RECT work{};
  if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0) &&
      !IsRectEmpty(&work)) {
    return work;
  }
  return RECT{0, 0, 1920, 1080};
}

UINT WindowDpi(HWND window) {
  using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
  const auto get_dpi = reinterpret_cast<GetDpiForWindowFn>(
      GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
  if (get_dpi) {
    const UINT dpi = get_dpi(window);
    if (dpi != 0)
      return dpi;
  }
  HDC screen = GetDC(nullptr);
  if (!screen)
    return 96;
  const int dpi = GetDeviceCaps(screen, LOGPIXELSX);
  ReleaseDC(nullptr, screen);
  return dpi > 0 ? static_cast<UINT>(dpi) : 96;
}

class SettingsPanel : public CWindowImpl<SettingsPanel> {
 public:
  // Passing -1 sets WNDCLASSEX.hbrBackground to NULL (no default white brush).
  DECLARE_WND_CLASS_EX(L"HareCloudSyncSettings", CS_HREDRAW | CS_VREDRAW, -1)

  SettingsPanel() : session_alive_(std::make_shared<std::atomic<bool>>(true)) {}

  BEGIN_MSG_MAP(SettingsPanel)
  MESSAGE_HANDLER(WM_ERASEBKGND, OnEraseBkgnd)
  MESSAGE_HANDLER(WM_PAINT, OnPaint)
  MESSAGE_HANDLER(WM_SIZE, OnSize)
  MESSAGE_HANDLER(WM_SETTINGCHANGE, OnThemeChanged)
  MESSAGE_HANDLER(WM_THEMECHANGED, OnThemeChanged)
  MESSAGE_HANDLER(WM_FONTCHANGE, OnFontChange)
  MESSAGE_HANDLER(WM_CLOSE, OnClose)
  MESSAGE_HANDLER(WM_DESTROY, OnDestroy)
  MESSAGE_HANDLER(WM_TIMER, OnTimer)
  MESSAGE_HANDLER(kWorkerWakeUp, OnWorkerWakeUp)
  MESSAGE_HANDLER(kSkinUiTask, OnSkinUiTask)
  END_MSG_MAP()

  bool Open();
  bool InitializationFailed() const { return initialization_failed_; }
  SettingsExitAction ExitAction() const { return exit_action_; }

 private:
  static constexpr UINT_PTR kStartupTimerId = 0x53455431u;
  static constexpr UINT_PTR kWorkerDrainTimerId = 0x57524B31u;
  static constexpr UINT_PTR kSkinFallbackTimerId = 0x534B4E31u;

  struct DeferredSkinMessage {
    std::wstring message;
    std::vector<std::filesystem::path> dropped_files;
    bool drop_supported = false;
  };

  LRESULT OnEraseBkgnd(UINT, WPARAM, LPARAM, BOOL&);
  LRESULT OnPaint(UINT, WPARAM, LPARAM, BOOL&);
  LRESULT OnSize(UINT, WPARAM, LPARAM, BOOL&);
  LRESULT OnThemeChanged(UINT, WPARAM, LPARAM, BOOL&);
  LRESULT OnFontChange(UINT, WPARAM, LPARAM, BOOL&);
  LRESULT OnClose(UINT, WPARAM, LPARAM, BOOL&);
  LRESULT OnDestroy(UINT, WPARAM, LPARAM, BOOL&);
  LRESULT OnTimer(UINT, WPARAM, LPARAM, BOOL&);
  LRESULT OnWorkerWakeUp(UINT, WPARAM, LPARAM, BOOL&);
  LRESULT OnSkinUiTask(UINT, WPARAM, LPARAM, BOOL&);

  void CreateWebView();
  void AttachWebView(ICoreWebView2Controller* controller);
  void InitSkinController();
  void InitImportController();
  void InitSymbolController();
  void InitPluginController();
  void InitSchemasController();
  void InitAppearanceController();
  void InitGeneralController();
  bool HasUnsavedSkinDraft() const;
  std::wstring CollectDirtyWorkspaces() const;
  void BroadcastConfigInvalidated(const std::string& target_filename);
  void FailInitialization();
  void FitWebView();
  void ApplyStartupAction(const StartupAction& action);
  void RevealOnce();
  void StopStartupTimer();
  void EnsureWorkerDrainTimer();
  void MaybeStopWorkerDrainTimer();
  void ConsumePendingAppearanceSnapshot();
  void BroadcastPanelBusy(bool busy, const wchar_t* operation);
  void SendSettingsMeta();
  void DispatchSkinMessage(const std::wstring& message,
                           const std::vector<std::filesystem::path>& dropped,
                           bool drop_supported);
  void RequestInitialAppearanceSnapshot();
  void RefreshAppearanceAfterMigration();
  void RefreshAfterWorkspaceRedeploy();

  void OnPageMessage(const std::wstring& message);
  void SendSettings();
  void SendStatus(const wchar_t* level,
                  const wchar_t* code,
                  bool clear_password,
                  bool keep_busy = false);
  void RunCloudAsync(SettingsJobKind kind,
                     const wchar_t* busy_code,
                     TaskResult failure,
                     std::function<TaskResult()> work);

  std::shared_ptr<std::atomic<bool>> session_alive_;
  UserDirectoryResolution bound_user_dir_;
  SettingsAppearance appearance_;
  SettingsStartupStateMachine startup_state_;
  bool revealed_once_ = false;
  bool webview_visible_ = false;
  bool show_loading_indicator_ = false;

  ComPtr<ICoreWebView2Controller> controller_;
  ComPtr<ICoreWebView2> webview_;
  EventRegistrationToken nav_starting_token_ = {};
  bool has_nav_starting_token_ = false;
  EventRegistrationToken nav_completed_token_ = {};
  bool has_nav_completed_token_ = false;
  EventRegistrationToken new_window_token_ = {};
  bool has_new_window_token_ = false;
  EventRegistrationToken web_message_token_ = {};
  bool has_web_message_token_ = false;
  EventRegistrationToken doc_title_token_ = {};
  bool has_doc_title_token_ = false;

  std::unique_ptr<SettingsRime> settings_rime_;
  SettingsWorker worker_;
  std::unique_ptr<SkinPanelController> skin_panel_;
  std::unique_ptr<ImportPanelController> import_panel_;
  std::unique_ptr<SymbolPanelController> symbol_panel_;
  std::unique_ptr<ConfigurationCoordinator> config_coordinator_;
  std::unique_ptr<PluginPanelController> plugin_panel_;
  std::unique_ptr<SchemasPanelController> schemas_panel_;
  std::unique_ptr<AppearancePanelController> appearance_panel_;
  std::unique_ptr<GeneralPanelController> general_panel_;
  std::set<std::wstring> page_dirty_workspaces_;
  SettingsExitAction exit_action_ = SettingsExitAction::kNone;
  bool close_confirmed_ = false;

  // Copied appearance snapshot consumed on the UI thread by SkinPanel.
  AppearanceSnapshot appearance_snapshot_;
  bool appearance_loaded_ = false;
  bool appearance_loading_ = false;
  std::mutex pending_appearance_mu_;
  std::optional<AppearanceSnapshot> pending_appearance_snapshot_;
  std::vector<DeferredSkinMessage> deferred_skin_messages_;

  std::atomic<bool> busy_{false};
  std::atomic<bool> close_pending_{false};
  bool initialization_failed_ = false;
  bool allow_initial_navigation_ = false;
};

bool SettingsPanel::Open() {
  constexpr int kWidthDip = 920;
  constexpr int kHeightDip = 760;

  appearance_ = ReadSettingsAppearance();

  RECT initial = {0, 0, kWidthDip, kHeightDip};
  if (!Create(nullptr, initial, LocalizedInitialWindowTitle(),
              WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN)) {
    return false;
  }

  const UINT dpi = WindowDpi(m_hWnd);
  RECT work = {0};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);

  const int width = min(MulDiv(kWidthDip, dpi, 96), work.right - work.left);
  const int height = min(MulDiv(kHeightDip, dpi, 96), work.bottom - work.top);
  const int left = work.left + ((work.right - work.left) - width) / 2;
  const int top = work.top + ((work.bottom - work.top) - height) / 2;
  MoveWindow(left, top, width, height, FALSE);

  HICON icon = LoadIconW(GetModuleHandleW(nullptr),
                         MAKEINTRESOURCEW(IDI_WEASELDEPLOYER));
  if (icon) {
    SetIcon(icon, TRUE);
    SetIcon(icon, FALSE);
  }

  // Apply caption theme before first reveal while the window is still hidden.
  ApplySettingsWindowTheme(m_hWnd, appearance_);

  // H6: Bind one verified Hare user directory for the entire Settings session
  // so SettingsRime, SkinPanel, and ImportPanel never operate on mismatched
  // directories if registry configuration changes mid-session.
  bound_user_dir_ = ResolveHareUserDirectory();
  settings_rime_ = std::make_unique<SettingsRime>(
      MakeProductionSettingsRimeOps(bound_user_dir_));

  const HWND hwnd = m_hWnd;
  auto alive = session_alive_;
  const bool worker_started = worker_.Start(
      [hwnd, alive]() -> bool {
        if (!alive->load() || !hwnd || !::IsWindow(hwnd))
          return false;
        return ::PostMessageW(hwnd, kWorkerWakeUp, 0, 0) != FALSE;
      },
      [this]() {
        if (settings_rime_) {
          settings_rime_->ShutdownOnWorker();
        }
      });
  if (!worker_started) {
    FailInitialization();
    return true;
  }

  startup_state_.Reset(::GetTickCount64());
  if (::SetTimer(m_hWnd, kStartupTimerId, 100, nullptr) == 0) {
    // Watchdog creation failed: fail visibly rather than remaining hidden
    // indefinitely.
    FailInitialization();
    return true;
  }

  CreateWebView();
  return true;
}

void SettingsPanel::CreateWebView() {
  const std::wstring profile = WebViewProfilePath();
  auto alive = session_alive_;
  const HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
      nullptr, profile.empty() ? nullptr : profile.c_str(), nullptr,
      Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
          [this, alive](HRESULT result,
                        ICoreWebView2Environment* environment) -> HRESULT {
            if (!alive->load() || !m_hWnd || !::IsWindow(m_hWnd) ||
                startup_state_.IsClosing()) {
              return S_OK;
            }
            if (FAILED(result) || !environment) {
              ApplyStartupAction(startup_state_.OnFatalError());
              return result;
            }

            appearance_ = ReadSettingsAppearance();

            auto controller_handler = Callback<
                ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                [this, alive](HRESULT ctrl_result,
                              ICoreWebView2Controller* controller) -> HRESULT {
                  if (!alive->load() || !m_hWnd || !::IsWindow(m_hWnd) ||
                      startup_state_.IsClosing()) {
                    if (controller)
                      controller->Close();
                    return S_OK;
                  }
                  if (FAILED(ctrl_result) || !controller) {
                    ApplyStartupAction(startup_state_.OnFatalError());
                    return ctrl_result;
                  }
                  AttachWebView(controller);
                  return S_OK;
                });

            ComPtr<ICoreWebView2Environment10> env10;
            ComPtr<ICoreWebView2ControllerOptions> options;
            HRESULT create_hr = E_FAIL;
            if (SUCCEEDED(environment->QueryInterface(
                    IID_PPV_ARGS(env10.ReleaseAndGetAddressOf()))) &&
                env10 &&
                SUCCEEDED(env10->CreateCoreWebView2ControllerOptions(
                    options.ReleaseAndGetAddressOf())) &&
                options) {
              ApplyWebViewControllerOptionsBackground(options.Get(),
                                                      appearance_);
              create_hr = env10->CreateCoreWebView2ControllerWithOptions(
                  m_hWnd, options.Get(), controller_handler.Get());
            } else {
              create_hr = environment->CreateCoreWebView2Controller(
                  m_hWnd, controller_handler.Get());
            }
            if (FAILED(create_hr)) {
              ApplyStartupAction(startup_state_.OnFatalError());
            }
            return create_hr;
          })
          .Get());
  if (FAILED(hr))
    ApplyStartupAction(startup_state_.OnFatalError());
}

void SettingsPanel::AttachWebView(ICoreWebView2Controller* controller) {
  controller_ = controller;
  controller_->get_CoreWebView2(&webview_);
  if (!webview_) {
    ApplyStartupAction(startup_state_.OnFatalError());
    return;
  }

  appearance_ = ReadSettingsAppearance();
  ApplyWebViewBackground(controller_.Get(), appearance_);
  controller_->put_IsVisible(FALSE);

  ComPtr<ICoreWebView2Settings> settings;
  if (SUCCEEDED(webview_->get_Settings(&settings)) && settings) {
    settings->put_AreDevToolsEnabled(FALSE);
    settings->put_AreDefaultContextMenusEnabled(FALSE);
    settings->put_IsStatusBarEnabled(FALSE);
    settings->put_IsZoomControlEnabled(FALSE);
  }

  auto alive = session_alive_;

  HRESULT hr = webview_->add_NavigationStarting(
      Callback<ICoreWebView2NavigationStartingEventHandler>(
          [this, alive](ICoreWebView2*,
                        ICoreWebView2NavigationStartingEventArgs* args)
              -> HRESULT {
            if (!alive->load())
              return S_OK;
            LPWSTR uri = nullptr;
            bool allow = false;
            if (allow_initial_navigation_ && SUCCEEDED(args->get_Uri(&uri)) &&
                uri) {
              allow = IsTrustedEmbeddedDocumentUri(uri);
              CoTaskMemFree(uri);
            } else if (uri) {
              CoTaskMemFree(uri);
            }
            if (allow) {
              allow_initial_navigation_ = false;
            } else {
              args->put_Cancel(TRUE);
            }
            return S_OK;
          })
          .Get(),
      &nav_starting_token_);
  if (FAILED(hr)) {
    ApplyStartupAction(startup_state_.OnFatalError());
    return;
  }
  has_nav_starting_token_ = true;

  hr = webview_->add_NavigationCompleted(
      Callback<ICoreWebView2NavigationCompletedEventHandler>(
          [this, alive](ICoreWebView2*,
                        ICoreWebView2NavigationCompletedEventArgs* args)
              -> HRESULT {
            if (!alive->load() || startup_state_.IsClosing())
              return S_OK;
            BOOL is_success = FALSE;
            if (args)
              args->get_IsSuccess(&is_success);
            ApplyStartupAction(
                startup_state_.OnNavigationCompleted(is_success != FALSE));
            return S_OK;
          })
          .Get(),
      &nav_completed_token_);
  if (FAILED(hr)) {
    ApplyStartupAction(startup_state_.OnFatalError());
    return;
  }
  has_nav_completed_token_ = true;

  hr = webview_->add_NewWindowRequested(
      Callback<ICoreWebView2NewWindowRequestedEventHandler>(
          [](ICoreWebView2*,
             ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
            args->put_Handled(TRUE);
            return S_OK;
          })
          .Get(),
      &new_window_token_);
  if (FAILED(hr)) {
    ApplyStartupAction(startup_state_.OnFatalError());
    return;
  }
  has_new_window_token_ = true;

  InitSkinController();
  InitImportController();
  InitSymbolController();
  InitPluginController();
  InitSchemasController();
  InitAppearanceController();
  InitGeneralController();

  hr = webview_->add_WebMessageReceived(
      Callback<ICoreWebView2WebMessageReceivedEventHandler>(
          [this, alive](ICoreWebView2*,
                        ICoreWebView2WebMessageReceivedEventArgs* args)
              -> HRESULT {
            if (!alive->load() || startup_state_.IsClosing())
              return S_OK;
            LPWSTR source = nullptr;
            bool trusted_source = false;
            if (SUCCEEDED(args->get_Source(&source)) && source) {
              trusted_source = IsTrustedEmbeddedDocumentUri(source);
              CoTaskMemFree(source);
            }
            if (!trusted_source) {
              return S_OK;
            }

            LPWSTR raw = nullptr;
            if (SUCCEEDED(args->TryGetWebMessageAsString(&raw)) && raw) {
              const std::wstring message(raw);
              CoTaskMemFree(raw);
              if (message == L"panel.ready") {
                ApplyStartupAction(startup_state_.OnPageReady());
                return S_OK;
              }
              if (message.size() >= 19u &&
                  message.compare(0, 19, L"panel.close_confirm") == 0) {
                close_confirmed_ = true;
                if (m_hWnd && ::IsWindow(m_hWnd)) {
                  ::PostMessageW(m_hWnd, WM_CLOSE, 0, 0);
                }
                return S_OK;
              }
              if (message.size() >= 11u &&
                  message.compare(0, 11, L"panel.dirty") == 0 &&
                  (message.size() == 11u || message[11] == kSeparator)) {
                std::wstring pv;
                SkinFields pf;
                if (ParseSkinMessageStrict(message, &pv, &pf)) {
                  const auto tit = pf.find(L"tab");
                  const auto dit = pf.find(L"dirty");
                  if (tit != pf.end() && dit != pf.end() &&
                      !tit->second.empty() && tit->second.size() <= 32u) {
                    if (dit->second == L"1") {
                      page_dirty_workspaces_.insert(tit->second);
                    } else if (dit->second == L"0") {
                      page_dirty_workspaces_.erase(tit->second);
                    }
                  }
                }
                return S_OK;
              }
              if (message.size() >= 7u &&
                  message.compare(0, 7, L"import.") == 0) {
                if (import_panel_)
                  import_panel_->HandleMessage(message);
                return S_OK;
              }
              if (message.size() >= 8u &&
                  message.compare(0, 8, L"symbols.") == 0) {
                if (symbol_panel_)
                  symbol_panel_->HandleMessage(message);
                return S_OK;
              }
              if ((message.size() >= 8u &&
                   message.compare(0, 8, L"schemas.") == 0) ||
                  (message.size() >= 7u &&
                   message.compare(0, 7, L"deploy.") == 0) ||
                  (message.size() >= 12u &&
                   message.compare(0, 12, L"maintenance.") == 0) ||
                  (message.size() >= 6u &&
                   message.compare(0, 6, L"tools.") == 0)) {
                if (schemas_panel_)
                  schemas_panel_->HandleMessage(message);
                return S_OK;
              }
              if (message.size() >= 11u &&
                  message.compare(0, 11, L"appearance.") == 0) {
                if (appearance_panel_)
                  appearance_panel_->HandleMessage(message);
                return S_OK;
              }
              if ((message.size() >= 8u &&
                   message.compare(0, 8, L"general.") == 0) ||
                  (message.size() >= 5u &&
                   message.compare(0, 5, L"text.") == 0)) {
                if (general_panel_)
                  general_panel_->HandleMessage(message);
                return S_OK;
              }
              if (message.size() >= 14u &&
                  message.compare(0, 14, L"config.discard") == 0 &&
                  (message.size() == 14u || message[14] == kSeparator)) {
                std::wstring parsed_verb;
                SkinFields parsed_fields;
                if (ParseSkinMessageStrict(message, &parsed_verb,
                                           &parsed_fields)) {
                  uint64_t req_id = 0;
                  std::string draft_tok;
                  const auto req_it = parsed_fields.find(L"request");
                  const auto draft_it = parsed_fields.find(L"draft");
                  if (req_it != parsed_fields.end() &&
                      draft_it != parsed_fields.end() &&
                      ConfigurationCoordinator::ParsePositiveUint64(
                          req_it->second, &req_id) &&
                      ConfigurationCoordinator::WideToAsciiStrict(
                          draft_it->second, &draft_tok)) {
                    if (appearance_panel_ &&
                        appearance_panel_->TryDiscardDraft(req_id, draft_tok)) {
                      return S_OK;
                    }
                    if (schemas_panel_ &&
                        schemas_panel_->TryDiscardDraft(req_id, draft_tok)) {
                      return S_OK;
                    }
                    if (general_panel_ &&
                        general_panel_->TryDiscardDraft(req_id, draft_tok)) {
                      return S_OK;
                    }
                  }
                }
                if (plugin_panel_)
                  plugin_panel_->HandleMessage(message);
                return S_OK;
              }
              if ((message.size() >= 8u &&
                   message.compare(0, 8, L"plugins.") == 0) ||
                  (message.size() >= 7u &&
                   message.compare(0, 7, L"config.") == 0)) {
                if (plugin_panel_)
                  plugin_panel_->HandleMessage(message);
                return S_OK;
              }
              std::vector<std::filesystem::path> dropped_files;
              bool drop_supported = false;
              ExtractTrustedDroppedFiles(args, &dropped_files, &drop_supported);
              if (message.size() >= 5u && message.compare(0, 5, L"skin.") == 0) {
                DispatchSkinMessage(message, dropped_files, drop_supported);
                return S_OK;
              }
              OnPageMessage(message);
            }
            return S_OK;
          })
          .Get(),
      &web_message_token_);
  if (FAILED(hr)) {
    ApplyStartupAction(startup_state_.OnFatalError());
    return;
  }
  has_web_message_token_ = true;

  hr = webview_->add_DocumentTitleChanged(
      Callback<ICoreWebView2DocumentTitleChangedEventHandler>(
          [this, alive](ICoreWebView2* sender, IUnknown*) -> HRESULT {
            if (!alive->load() || !m_hWnd || !::IsWindow(m_hWnd))
              return S_OK;
            LPWSTR title = nullptr;
            if (SUCCEEDED(sender->get_DocumentTitle(&title)) && title) {
              ::SetWindowTextW(m_hWnd, title);
              CoTaskMemFree(title);
            }
            return S_OK;
          })
          .Get(),
      &doc_title_token_);
  if (FAILED(hr)) {
    ApplyStartupAction(startup_state_.OnFatalError());
    return;
  }
  has_doc_title_token_ = true;

  FitWebView();

  const std::wstring page = LoadPage();
  if (page.empty()) {
    ApplyStartupAction(startup_state_.OnFatalError());
    return;
  }

  allow_initial_navigation_ = true;
  ApplyStartupAction(startup_state_.OnNavigationStarted());
  hr = webview_->NavigateToString(page.c_str());
  if (FAILED(hr)) {
    ApplyStartupAction(startup_state_.OnFatalError());
  }
}

void SettingsPanel::InitSkinController() {
  SkinPanelHostCallbacks cb;
  cb.user_dir =
      bound_user_dir_.ok() ? bound_user_dir_.path : WeaselUserDataPath();
  cb.shared_dir = WeaselSharedDataPath();
  cb.post_message = [this](const std::wstring& msg) {
    if (webview_) {
      webview_->PostWebMessageAsString(msg.c_str());
    }
  };
  cb.post_ui_task = [this](std::function<void()> task) -> bool {
    if (!m_hWnd || !session_alive_->load())
      return false;
    auto* heap_fn = new std::function<void()>(std::move(task));
    if (!::PostMessageW(m_hWnd, kSkinUiTask, 0,
                        reinterpret_cast<LPARAM>(heap_fn))) {
      delete heap_fn;
      return false;
    }
    return true;
  };
  cb.submit_worker_job = [this](std::function<void()> work,
                                std::function<void(bool)> on_done)
      -> SkinWorkerSubmitStatus {
    auto alive = session_alive_;
    const SettingsSubmitResult res = worker_.Submit(
        SettingsJobKind::kSkinIo, std::move(work),
        [this, alive, on_done = std::move(on_done)](bool work_ok) mutable {
          if (!alive->load())
            return;
          const bool had_refreshed = [this]() {
            std::lock_guard<std::mutex> lock(pending_appearance_mu_);
            return pending_appearance_snapshot_.has_value();
          }();
          ConsumePendingAppearanceSnapshot();
          if (had_refreshed) {
            const ConfigTarget weasel_target{ConfigTargetKind::kWeasel, ""};
            if (config_coordinator_) {
              config_coordinator_->InvalidateTarget(weasel_target);
            }
            if (appearance_panel_) {
              appearance_panel_->InvalidateCache(/*preserve_dirty_drafts=*/true);
            }
            if (general_panel_) {
              general_panel_->InvalidateCache(/*preserve_dirty_drafts=*/true,
                                              weasel_target);
            }
            BroadcastConfigInvalidated("weasel.custom.yaml");
          }
          if (on_done)
            on_done(work_ok);
        },
        /*exclusive=*/true);
    if (res == SettingsSubmitResult::kAccepted) {
      EnsureWorkerDrainTimer();
      return SkinWorkerSubmitStatus::kAccepted;
    }
    if (res == SettingsSubmitResult::kBusy)
      return SkinWorkerSubmitStatus::kBusy;
    return SkinWorkerSubmitStatus::kUnavailable;
  };
  cb.is_host_busy = [this]() { return busy_.load() || worker_.IsBusy(); };
  cb.set_host_busy = [this](bool on) {
    busy_.store(on);
    BroadcastPanelBusy(on, on ? L"skin" : L"");
    if (on && m_hWnd) {
      ::SetTimer(m_hWnd, kSkinFallbackTimerId, 250, nullptr);
    } else if (!on && m_hWnd) {
      if (close_pending_.load() && !worker_.IsRunningJob()) {
        ::PostMessageW(m_hWnd, WM_CLOSE, 0, 0);
      }
    }
  };
  // Snapshot readers on the UI thread: zero direct librime calls.
  cb.load_base_style = [this](bool dark_theme,
                              weasel::UIStyle* out_style) -> bool {
    if (!out_style || !appearance_snapshot_.valid)
      return false;
    if (dark_theme && appearance_snapshot_.dark_style) {
      *out_style = *appearance_snapshot_.dark_style;
      return true;
    }
    if (appearance_snapshot_.light_style) {
      *out_style = *appearance_snapshot_.light_style;
      return true;
    }
    return false;
  };
  cb.read_active_skin_id = [this]() -> std::string {
    return appearance_snapshot_.active_skin_id;
  };
  // Runs strictly on the SettingsWorker thread via submit_worker_job.
  cb.run_deploy_skin =
      [this](const std::string& target_skin_id,
             const weasel::FileHashSnapshot& expected_custom_yaml)
      -> weasel::SkinDeployResult {
    if (!settings_rime_) {
      weasel::SkinDeployResult res;
      res.status = weasel::SkinDeployStatus::kDeployFailedRolledBack;
      res.diagnostic = "rime_unavailable";
      return res;
    }
    const weasel::SkinDeployResult dep =
        settings_rime_->DeploySkin(target_skin_id, expected_custom_yaml);
    if (dep.status == weasel::SkinDeployStatus::kOk ||
        dep.status == weasel::SkinDeployStatus::kSavedPendingReload) {
      AppearanceSnapshot refreshed = settings_rime_->ReadAppearance();
      if (refreshed.valid) {
        std::lock_guard<std::mutex> lock(pending_appearance_mu_);
        pending_appearance_snapshot_ = std::move(refreshed);
      }
    }
    return dep;
  };
  cb.pick_import_file = [this](bool allow_ssf,
                               std::filesystem::path* out_path) {
    return PickSkinImportFile(m_hWnd, allow_ssf, out_path);
  };
  cb.get_window_dpi = [this]() { return WindowDpi(m_hWnd); };
  cb.get_work_area = [this]() { return WindowWorkArea(m_hWnd); };
  cb.on_dirty_changed = [this](bool dirty) {
    if (!dirty) {
      page_dirty_workspaces_.erase(L"skin");
    }
  };
  skin_panel_ = std::make_unique<SkinPanelController>(std::move(cb));
}

void SettingsPanel::InitImportController() {
  ImportPanelHostCallbacks cb;
  cb.resolve_target_dir = [this]() { return bound_user_dir_; };
  cb.resolve_live_target_dir = []() { return ResolveHareUserDirectory(); };
  cb.resolve_weasel_source_dir = []() { return ResolveWeaselImportSource(); };
  cb.shared_dir = WeaselSharedDataPath();
  cb.get_sync_dir = [this]() { return SyncDirectory(bound_user_dir_.path); };
  cb.post_message = [this](const std::wstring& msg) {
    if (webview_) {
      webview_->PostWebMessageAsString(msg.c_str());
    }
  };
  cb.post_ui_task = [this](std::function<void()> task) -> bool {
    if (!m_hWnd || !session_alive_->load())
      return false;
    auto* heap_fn = new std::function<void()>(std::move(task));
    if (!::PostMessageW(m_hWnd, kSkinUiTask, 0,
                        reinterpret_cast<LPARAM>(heap_fn))) {
      delete heap_fn;
      return false;
    }
    return true;
  };
  cb.submit_worker_job = [this](std::function<void()> work,
                                std::function<void(bool)> on_done)
      -> SkinWorkerSubmitStatus {
    auto alive = session_alive_;
    const SettingsSubmitResult res = worker_.Submit(
        SettingsJobKind::kCustom, std::move(work),
        [this, alive, on_done = std::move(on_done)](bool work_ok) mutable {
          if (!alive->load())
            return;
          ConsumePendingAppearanceSnapshot();
          if (on_done)
            on_done(work_ok);
        },
        /*exclusive=*/true);
    if (res == SettingsSubmitResult::kAccepted) {
      EnsureWorkerDrainTimer();
      return SkinWorkerSubmitStatus::kAccepted;
    }
    if (res == SettingsSubmitResult::kBusy)
      return SkinWorkerSubmitStatus::kBusy;
    return SkinWorkerSubmitStatus::kUnavailable;
  };
  cb.is_host_busy = [this]() { return busy_.load() || worker_.IsBusy(); };
  cb.set_host_busy = [this](bool on, const wchar_t* op) {
    busy_.store(on);
    BroadcastPanelBusy(on, on ? op : L"");
    if (!on && m_hWnd && close_pending_.load() && !worker_.IsRunningJob()) {
      ::PostMessageW(m_hWnd, WM_CLOSE, 0, 0);
    }
  };
  cb.execute_import = [this](const ImportPlan& plan,
                             const std::atomic<bool>* cancel,
                             const TransactionProgressCallback& progress)
      -> ImportResult {
    if (!settings_rime_) {
      ImportResult res;
      res.status = ImportResultStatus::kPreconditionFailed;
      res.failure_phase = "rime_init";
      res.error_detail = "rime_unavailable";
      return res;
    }
    const ImportResult res = settings_rime_->Import(plan, cancel, progress);
    if (res.status == ImportResultStatus::kOk ||
        res.status == ImportResultStatus::kPartialDictionaryImport) {
      AppearanceSnapshot refreshed = settings_rime_->ReadAppearance();
      if (refreshed.valid) {
        std::lock_guard<std::mutex> lock(pending_appearance_mu_);
        pending_appearance_snapshot_ = std::move(refreshed);
      }
    }
    return res;
  };
  cb.pick_import_folder = [this](std::filesystem::path* out_folder) {
    return PickImportSourceFolder(m_hWnd, out_folder);
  };
  cb.has_dirty_skin_draft = [this]() {
    return HasUnsavedSkinDraft();
  };
  cb.check_dirty_config_drafts = [this](const ImportPlan& plan) -> std::string {
    const bool touches_config_or_skin =
        plan.category_summary.count(ImportCategory::kConfig) > 0 ||
        plan.category_summary.count(ImportCategory::kSkins) > 0 ||
        plan.category_summary.count(ImportCategory::kLua) > 0;
    if (!touches_config_or_skin)
      return {};
    std::string out;
    auto add = [&out](const char* ws) {
      if (!out.empty())
        out += ",";
      out += ws;
    };
    if (appearance_panel_ && appearance_panel_->HasDirtyDraft())
      add("appearance");
    if (schemas_panel_ && schemas_panel_->HasDirtyDraft())
      add("schemas");
    if (plugin_panel_ && plugin_panel_->HasDirtyDraft())
      add("plugins");
    if (general_panel_ && general_panel_->HasDirtyDraft())
      add("general");
    if (config_coordinator_ && config_coordinator_->HasAnyDirtyDraft() &&
        out.empty()) {
      add("config");
    }
    for (const auto& ws : page_dirty_workspaces_) {
      if (ws == L"plugins" || ws == L"symbols" || ws == L"schemas" ||
          ws == L"appearance" || ws == L"general") {
        add(ConfigurationCoordinator::WideToUtf8(ws).c_str());
      }
    }
    return out;
  };
  cb.before_import_commit = [this]() {
    if (skin_panel_) {
      skin_panel_->InvalidateQueuedRenderTicks();
    }
  };
  cb.on_import_committed = [this]() {
    SendSettingsMeta();
    RefreshAppearanceAfterMigration();
  };
  import_panel_ = std::make_unique<ImportPanelController>(std::move(cb));
}

void SettingsPanel::InitSymbolController() {
  SymbolPanelHostCallbacks cb;
  cb.resolve_target_dir = [this]() { return bound_user_dir_; };
  cb.resolve_live_target_dir = []() { return ResolveHareUserDirectory(); };
  cb.shared_dir = WeaselSharedDataPath();
  cb.post_message = [this](const std::wstring& msg) {
    if (webview_) {
      webview_->PostWebMessageAsString(msg.c_str());
    }
  };
  cb.submit_worker_job = [this](bool is_deploy, std::function<void()> work,
                                std::function<void(bool)> on_done)
      -> SkinWorkerSubmitStatus {
    auto alive = session_alive_;
    const SettingsSubmitResult res = worker_.Submit(
        is_deploy ? SettingsJobKind::kSymbolDeploy : SettingsJobKind::kRimeRead,
        std::move(work),
        [alive, on_done = std::move(on_done)](bool work_ok) mutable {
          if (!alive->load())
            return;
          if (on_done)
            on_done(work_ok);
        },
        /*exclusive=*/is_deploy);
    if (res == SettingsSubmitResult::kAccepted) {
      EnsureWorkerDrainTimer();
      return SkinWorkerSubmitStatus::kAccepted;
    }
    if (res == SettingsSubmitResult::kBusy)
      return SkinWorkerSubmitStatus::kBusy;
    return SkinWorkerSubmitStatus::kUnavailable;
  };
  cb.is_host_busy = [this]() { return busy_.load() || worker_.IsBusy(); };
  cb.set_host_busy = [this](bool on, const wchar_t* op) {
    busy_.store(on);
    BroadcastPanelBusy(on, on ? op : L"");
    if (!on && m_hWnd && close_pending_.load() && !worker_.IsRunningJob()) {
      ::PostMessageW(m_hWnd, WM_CLOSE, 0, 0);
    }
  };
  cb.list_schemas = [this]() -> SymbolSchemaListResult {
    return settings_rime_ ? settings_rime_->ListSymbolSchemas()
                          : SymbolSchemaListResult{};
  };
  cb.read_symbols =
      [this](const std::string& schema_id) -> SymbolSettingsSnapshot {
    return settings_rime_ ? settings_rime_->ReadSymbols({schema_id})
                          : SymbolSettingsSnapshot{};
  };
  cb.apply_symbols =
      [this](const SymbolApplyRequest& req) -> SymbolDeployResult {
    return settings_rime_ ? settings_rime_->ApplySymbols(req)
                          : SymbolDeployResult{};
  };
  cb.on_symbols_committed = [this](const std::string& schema_id) {
    if (plugin_panel_) {
      plugin_panel_->InvalidateCache(/*preserve_dirty_drafts=*/true);
    }
    if (general_panel_) {
      general_panel_->InvalidateCache(
          /*preserve_dirty_drafts=*/true,
          ConfigTarget{ConfigTargetKind::kSchema, schema_id});
    }
    BroadcastConfigInvalidated(schema_id + ".custom.yaml");
  };
  symbol_panel_ = std::make_unique<SymbolPanelController>(std::move(cb));
}

void SettingsPanel::InitPluginController() {
  config_coordinator_ = std::make_unique<ConfigurationCoordinator>();

  PluginPanelHostCallbacks cb;
  cb.resolve_target_dir = [this]() { return bound_user_dir_; };
  cb.resolve_live_target_dir = []() { return ResolveHareUserDirectory(); };
  cb.shared_dir = WeaselSharedDataPath();
  cb.post_message = [this](const std::wstring& msg) {
    if (webview_) {
      webview_->PostWebMessageAsString(msg.c_str());
    }
  };
  cb.submit_worker_job = [this](bool is_deploy, std::function<void()> work,
                                std::function<void(bool)> on_done)
      -> SkinWorkerSubmitStatus {
    auto alive = session_alive_;
    const SettingsSubmitResult res = worker_.Submit(
        is_deploy ? SettingsJobKind::kSettingsDeploy
                  : SettingsJobKind::kRimeRead,
        std::move(work),
        [alive, on_done = std::move(on_done)](bool work_ok) mutable {
          if (!alive->load())
            return;
          if (on_done)
            on_done(work_ok);
        },
        /*exclusive=*/is_deploy);
    if (res == SettingsSubmitResult::kAccepted) {
      EnsureWorkerDrainTimer();
      return SkinWorkerSubmitStatus::kAccepted;
    }
    if (res == SettingsSubmitResult::kBusy)
      return SkinWorkerSubmitStatus::kBusy;
    return SkinWorkerSubmitStatus::kUnavailable;
  };
  cb.is_host_busy = [this]() { return busy_.load() || worker_.IsBusy(); };
  cb.set_host_busy = [this](bool on, const wchar_t* op) {
    busy_.store(on);
    BroadcastPanelBusy(on, on ? op : L"");
    if (!on && m_hWnd && close_pending_.load() && !worker_.IsRunningJob()) {
      ::PostMessageW(m_hWnd, WM_CLOSE, 0, 0);
    }
  };
  cb.read_schema_catalog = [this]() -> SchemaCatalogResult {
    return settings_rime_ ? settings_rime_->ReadSchemaCatalog()
                          : SchemaCatalogResult{};
  };
  cb.read_plugins = [this](const std::string& schema_id) -> PluginSnapshot {
    return settings_rime_ ? settings_rime_->ReadPlugins(schema_id)
                          : PluginSnapshot{};
  };
  cb.apply_plugins =
      [this](const PluginApplyRequest& req) -> PluginApplyResult {
    return settings_rime_ ? settings_rime_->ApplyPlugins(req)
                          : PluginApplyResult{};
  };
  cb.on_plugins_committed = [this](const std::string& schema_id) {
    const ConfigTarget target{ConfigTargetKind::kSchema, schema_id};
    if (symbol_panel_) {
      symbol_panel_->InvalidateCache(target);
    }
    if (general_panel_) {
      general_panel_->InvalidateCache(/*preserve_dirty_drafts=*/true, target);
    }
    if (webview_) {
      Fields f;
      f[L"target"] = u8tow(schema_id + ".custom.yaml");
      webview_->PostWebMessageAsString(
          Encode(L"symbols.invalidate", f).c_str());
    }
    BroadcastConfigInvalidated(schema_id + ".custom.yaml");
  };
  plugin_panel_ = std::make_unique<PluginPanelController>(
      std::move(cb), config_coordinator_.get());
}

void SettingsPanel::InitSchemasController() {
  if (!config_coordinator_) {
    config_coordinator_ = std::make_unique<ConfigurationCoordinator>();
  }

  SchemasPanelHostCallbacks cb;
  cb.resolve_target_dir = [this]() { return bound_user_dir_; };
  cb.resolve_live_target_dir = []() { return ResolveHareUserDirectory(); };
  cb.shared_dir = WeaselSharedDataPath();
  cb.post_message = [this](const std::wstring& msg) {
    if (webview_) {
      webview_->PostWebMessageAsString(msg.c_str());
    }
  };
  cb.submit_worker_job = [this](int job_mode, std::function<void()> work,
                                std::function<void(bool)> on_done)
      -> SkinWorkerSubmitStatus {
    auto alive = session_alive_;
    const SettingsJobKind kind =
        (job_mode == 2)
            ? SettingsJobKind::kSettingsDeploy
            : ((job_mode == 1) ? SettingsJobKind::kSettingsIo
                               : SettingsJobKind::kRimeRead);
    const bool exclusive = (job_mode == 2);
    const SettingsSubmitResult res = worker_.Submit(
        kind, std::move(work),
        [this, alive, on_done = std::move(on_done)](bool work_ok) mutable {
          if (!alive->load())
            return;
          ConsumePendingAppearanceSnapshot();
          if (on_done)
            on_done(work_ok);
        },
        exclusive);
    if (res == SettingsSubmitResult::kAccepted) {
      EnsureWorkerDrainTimer();
      return SkinWorkerSubmitStatus::kAccepted;
    }
    if (res == SettingsSubmitResult::kBusy)
      return SkinWorkerSubmitStatus::kBusy;
    return SkinWorkerSubmitStatus::kUnavailable;
  };
  cb.is_host_busy = [this]() { return busy_.load() || worker_.IsBusy(); };
  cb.set_host_busy = [this](bool on, const wchar_t* op) {
    busy_.store(on);
    BroadcastPanelBusy(on, on ? op : L"");
    if (!on && m_hWnd && close_pending_.load() && !worker_.IsRunningJob()) {
      ::PostMessageW(m_hWnd, WM_CLOSE, 0, 0);
    }
  };
  cb.read_switcher = [this]() -> SwitcherSnapshot {
    return settings_rime_ ? settings_rime_->ReadSwitcher() : SwitcherSnapshot{};
  };
  cb.apply_switcher =
      [this](const SwitcherApplyRequest& req) -> SwitcherApplyResult {
    return settings_rime_ ? settings_rime_->ApplySwitcher(req)
                          : SwitcherApplyResult{};
  };
  cb.redeploy_workspace = [this]() -> WorkspaceRedeployResult {
    if (!settings_rime_) {
      WorkspaceRedeployResult res;
      res.code = ConfigTransactionCode::kDeployFailed;
      res.phase = "rime_init";
      res.diagnostic = "rime_unavailable";
      return res;
    }
    const WorkspaceRedeployResult res = settings_rime_->RedeployWorkspace();
    if (res.Succeeded()) {
      AppearanceSnapshot refreshed = settings_rime_->ReadAppearance();
      if (refreshed.valid) {
        std::lock_guard<std::mutex> lock(pending_appearance_mu_);
        pending_appearance_snapshot_ = std::move(refreshed);
      }
    }
    return res;
  };
  cb.discover_tools = [](const UserDirectoryResolution& hare_dir) {
    return DiscoverExternalTools(hare_dir);
  };
  cb.launch_tool = [](const ExternalToolCatalog& catalog,
                      const std::string& token, bool confirmed) {
    return LaunchExternalTool(catalog, token, confirmed);
  };
  cb.on_switcher_committed = [this]() {
    const ConfigTarget def_target{ConfigTargetKind::kDefault, ""};
    if (symbol_panel_) {
      symbol_panel_->InvalidateCache(def_target);
    }
    if (plugin_panel_) {
      plugin_panel_->InvalidateCache(/*preserve_dirty_drafts=*/true);
    }
    if (general_panel_) {
      general_panel_->InvalidateCache(/*preserve_dirty_drafts=*/true,
                                      def_target);
    }
    if (webview_) {
      Fields f;
      f[L"target"] = L"default.custom.yaml";
      webview_->PostWebMessageAsString(
          Encode(L"symbols.invalidate", f).c_str());
    }
    BroadcastConfigInvalidated("default.custom.yaml");
  };
  cb.on_workspace_redeployed = [this]() {
    SendSettingsMeta();
    RefreshAfterWorkspaceRedeploy();
  };
  cb.request_dict_handoff = [this]() -> bool {
    if (!m_hWnd || !::IsWindow(m_hWnd))
      return false;
    exit_action_ = SettingsExitAction::kOpenDictionaryManager;
    ::PostMessageW(m_hWnd, WM_CLOSE, 0, 0);
    return true;
  };
  cb.open_directory = [this](const std::string& dir_key,
                             std::string* out_diag) -> bool {
    std::filesystem::path target_dir;
    if (dir_key == "user") {
      target_dir = bound_user_dir_.path;
    } else if (dir_key == "install") {
      target_dir = WeaselSharedDataPath().parent_path();
      if (target_dir.empty()) {
        WCHAR exe_path[MAX_PATH] = {0};
        const DWORD len =
            ::GetModuleFileNameW(nullptr, exe_path, _countof(exe_path));
        if (len > 0 && len < _countof(exe_path)) {
          target_dir = std::filesystem::path(exe_path).parent_path();
        }
      }
    } else if (dir_key == "log") {
      target_dir = WeaselLogPath();
    } else {
      if (out_diag)
        *out_diag = "unsupported_dir_key";
      return false;
    }
    std::error_code ec;
    if (target_dir.empty() || !std::filesystem::exists(target_dir, ec) || ec ||
        !std::filesystem::is_directory(target_dir, ec) || ec) {
      if (out_diag)
        *out_diag = "target_dir_not_found";
      return false;
    }
    const HINSTANCE rc = ::ShellExecuteW(
        m_hWnd, L"explore", target_dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(rc) <= 32) {
      if (out_diag)
        *out_diag = "shell_execute_failed";
      return false;
    }
    return true;
  };
  schemas_panel_ = std::make_unique<SchemasPanelController>(
      std::move(cb), config_coordinator_.get());
}

void SettingsPanel::InitAppearanceController() {
  if (!config_coordinator_) {
    config_coordinator_ = std::make_unique<ConfigurationCoordinator>();
  }

  // Register Stage 6 SkinPanel as an external dirty checker for
  // weasel.custom.yaml so `样式与字体` and nested `图片皮肤` never corrupt
  // each other's unsaved drafts.
  config_coordinator_->RegisterExternalDirtyChecker(
      "skin", [this](const ConfigTarget& target) -> bool {
        if (target.kind != ConfigTargetKind::kWeasel)
          return false;
        return HasUnsavedSkinDraft();
      });

  AppearancePanelHostCallbacks cb;
  cb.resolve_target_dir = [this]() { return bound_user_dir_; };
  cb.resolve_live_target_dir = []() { return ResolveHareUserDirectory(); };
  cb.shared_dir = WeaselSharedDataPath();
  cb.post_message = [this](const std::wstring& msg) {
    if (webview_) {
      webview_->PostWebMessageAsString(msg.c_str());
    }
  };
  cb.submit_worker_job = [this](int job_mode, std::function<void()> work,
                                std::function<void(bool)> on_done)
      -> SkinWorkerSubmitStatus {
    auto alive = session_alive_;
    const SettingsJobKind kind =
        (job_mode == 2)
            ? SettingsJobKind::kSettingsDeploy
            : ((job_mode == 1) ? SettingsJobKind::kSettingsIo
                               : SettingsJobKind::kRimeRead);
    const bool exclusive = (job_mode == 2);
    const SettingsSubmitResult res = worker_.Submit(
        kind, std::move(work),
        [this, alive, on_done = std::move(on_done)](bool work_ok) mutable {
          if (!alive->load())
            return;
          ConsumePendingAppearanceSnapshot();
          if (on_done)
            on_done(work_ok);
        },
        exclusive);
    if (res == SettingsSubmitResult::kAccepted) {
      EnsureWorkerDrainTimer();
      return SkinWorkerSubmitStatus::kAccepted;
    }
    if (res == SettingsSubmitResult::kBusy)
      return SkinWorkerSubmitStatus::kBusy;
    return SkinWorkerSubmitStatus::kUnavailable;
  };
  cb.is_host_busy = [this]() { return busy_.load() || worker_.IsBusy(); };
  cb.set_host_busy = [this](bool on, const wchar_t* op) {
    busy_.store(on);
    BroadcastPanelBusy(on, on ? op : L"");
    if (!on && m_hWnd && close_pending_.load() && !worker_.IsRunningJob()) {
      ::PostMessageW(m_hWnd, WM_CLOSE, 0, 0);
    }
  };
  cb.read_appearance_settings = [this]() -> StyleSettingsSnapshot {
    return settings_rime_ ? settings_rime_->ReadAppearanceSettings()
                          : StyleSettingsSnapshot{};
  };
  cb.query_fonts = [this](const std::wstring& query, uint64_t page,
                          bool force_reload) -> FontPageResult {
    return settings_rime_
               ? settings_rime_->QueryFonts(query, page, force_reload)
               : FontPageResult{};
  };
  cb.resolve_preview =
      [this](const AppearancePreviewRequest& req) -> StylePreviewSnapshot {
    return settings_rime_ ? settings_rime_->ResolveAppearancePreview(req)
                          : StylePreviewSnapshot{};
  };
  cb.apply_appearance =
      [this](const AppearanceApplyRequest& req) -> AppearanceApplyResult {
    if (!settings_rime_) {
      AppearanceApplyResult res;
      res.code = ConfigTransactionCode::kDeployFailedRolledBack;
      res.phase = "rime_init";
      res.diagnostic = "rime_unavailable";
      return res;
    }
    const AppearanceApplyResult res = settings_rime_->ApplyAppearance(req);
    if (res.Succeeded()) {
      AppearanceSnapshot refreshed = settings_rime_->ReadAppearance();
      if (refreshed.valid) {
        std::lock_guard<std::mutex> lock(pending_appearance_mu_);
        pending_appearance_snapshot_ = std::move(refreshed);
      }
    }
    return res;
  };
  cb.get_window_dpi = [this]() { return WindowDpi(m_hWnd); };
  cb.get_work_area = [this]() { return WindowWorkArea(m_hWnd); };
  cb.on_appearance_committed = [this]() {
    ConsumePendingAppearanceSnapshot();
    if (skin_panel_) {
      skin_panel_->InvalidateQueuedRenderTicks();
    }
    if (general_panel_) {
      general_panel_->InvalidateCache(
          /*preserve_dirty_drafts=*/true,
          ConfigTarget{ConfigTargetKind::kWeasel, ""});
    }
    if (webview_) {
      webview_->PostWebMessageAsString(Encode(L"skin.invalidate", {}).c_str());
    }
    BroadcastConfigInvalidated("weasel.custom.yaml");
  };
  appearance_panel_ = std::make_unique<AppearancePanelController>(
      std::move(cb), config_coordinator_.get());
}

void SettingsPanel::InitGeneralController() {
  if (!config_coordinator_) {
    config_coordinator_ = std::make_unique<ConfigurationCoordinator>();
  }

  GeneralPanelHostCallbacks cb;
  cb.resolve_target_dir = [this]() { return bound_user_dir_; };
  cb.resolve_live_target_dir = []() { return ResolveHareUserDirectory(); };
  cb.shared_dir = WeaselSharedDataPath();
  cb.post_message = [this](const std::wstring& msg) {
    if (webview_) {
      webview_->PostWebMessageAsString(msg.c_str());
    }
  };
  cb.submit_worker_job = [this](int job_mode, std::function<void()> work,
                                std::function<void(bool)> on_done)
      -> SkinWorkerSubmitStatus {
    auto alive = session_alive_;
    const SettingsJobKind kind =
        (job_mode == 2)
            ? SettingsJobKind::kSettingsDeploy
            : ((job_mode == 1) ? SettingsJobKind::kSettingsIo
                               : SettingsJobKind::kRimeRead);
    const bool exclusive = (job_mode == 2);
    const SettingsSubmitResult res = worker_.Submit(
        kind, std::move(work),
        [this, alive, on_done = std::move(on_done)](bool work_ok) mutable {
          if (!alive->load())
            return;
          ConsumePendingAppearanceSnapshot();
          if (on_done)
            on_done(work_ok);
        },
        exclusive);
    if (res == SettingsSubmitResult::kAccepted) {
      EnsureWorkerDrainTimer();
      return SkinWorkerSubmitStatus::kAccepted;
    }
    if (res == SettingsSubmitResult::kBusy)
      return SkinWorkerSubmitStatus::kBusy;
    return SkinWorkerSubmitStatus::kUnavailable;
  };
  cb.is_host_busy = [this]() { return busy_.load() || worker_.IsBusy(); };
  cb.set_host_busy = [this](bool on, const wchar_t* op) {
    busy_.store(on);
    BroadcastPanelBusy(on, on ? op : L"");
    if (!on && m_hWnd && close_pending_.load() && !worker_.IsRunningJob()) {
      ::PostMessageW(m_hWnd, WM_CLOSE, 0, 0);
    }
  };
  cb.read_descriptors =
      [this](const std::string& schema_id) -> DescriptorCatalogSnapshot {
    return settings_rime_ ? settings_rime_->ReadDescriptors(schema_id)
                          : DescriptorCatalogSnapshot{};
  };
  cb.apply_general =
      [this](const GeneralApplyRequest& req) -> GeneralApplyResult {
    if (!settings_rime_) {
      GeneralApplyResult res;
      res.code = ConfigTransactionCode::kDeployFailedRolledBack;
      res.phase = "rime_init";
      res.diagnostic = "rime_unavailable";
      return res;
    }
    const GeneralApplyResult res = settings_rime_->ApplyGeneral(req);
    if (res.Succeeded() && req.target.kind == ConfigTargetKind::kWeasel) {
      AppearanceSnapshot refreshed = settings_rime_->ReadAppearance();
      if (refreshed.valid) {
        std::lock_guard<std::mutex> lock(pending_appearance_mu_);
        pending_appearance_snapshot_ = std::move(refreshed);
      }
    }
    return res;
  };
  cb.open_text_document =
      [this](const ConfigTarget& target) -> AdvancedDocumentSnapshot {
    return settings_rime_ ? settings_rime_->OpenTextDocument(target)
                          : AdvancedDocumentSnapshot{};
  };
  cb.validate_text =
      [this](std::string_view proposed, std::string_view original,
             const ConfigTarget& target) -> AdvancedTextValidationResult {
    return settings_rime_
               ? settings_rime_->ValidateText(proposed, original, target)
               : AdvancedTextValidationResult{};
  };
  cb.apply_text =
      [this](const AdvancedTextApplyRequest& req) -> AdvancedTextApplyResult {
    if (!settings_rime_) {
      AdvancedTextApplyResult res;
      res.code = ConfigTransactionCode::kDeployFailedRolledBack;
      res.phase = "rime_init";
      res.diagnostic = "rime_unavailable";
      return res;
    }
    const AdvancedTextApplyResult res = settings_rime_->ApplyText(req);
    if (res.Succeeded() && req.target.kind == ConfigTargetKind::kWeasel) {
      AppearanceSnapshot refreshed = settings_rime_->ReadAppearance();
      if (refreshed.valid) {
        std::lock_guard<std::mutex> lock(pending_appearance_mu_);
        pending_appearance_snapshot_ = std::move(refreshed);
      }
    }
    return res;
  };
  cb.on_config_committed = [this](const ConfigTarget& target) {
    ConsumePendingAppearanceSnapshot();
    if (target.kind == ConfigTargetKind::kWeasel) {
      if (appearance_panel_) {
        appearance_panel_->InvalidateCache(/*preserve_dirty_drafts=*/true);
      }
      if (skin_panel_) {
        skin_panel_->InvalidateQueuedRenderTicks();
      }
      if (webview_) {
        webview_->PostWebMessageAsString(Encode(L"skin.invalidate", {}).c_str());
      }
    } else if (target.kind == ConfigTargetKind::kDefault) {
      if (schemas_panel_) {
        schemas_panel_->InvalidateCache(/*preserve_dirty_drafts=*/true);
      }
      if (plugin_panel_) {
        plugin_panel_->InvalidateCache(/*preserve_dirty_drafts=*/true);
      }
      if (symbol_panel_) {
        symbol_panel_->InvalidateCache(target);
      }
      if (webview_) {
        Fields f;
        f[L"target"] = L"default.custom.yaml";
        webview_->PostWebMessageAsString(
            Encode(L"symbols.invalidate", f).c_str());
      }
    } else if (target.kind == ConfigTargetKind::kSchema) {
      if (plugin_panel_) {
        plugin_panel_->InvalidateCache(/*preserve_dirty_drafts=*/true);
      }
      if (symbol_panel_) {
        symbol_panel_->InvalidateCache(target);
      }
      if (webview_) {
        Fields f;
        f[L"target"] = u8tow(ConfigTargetFilename(target));
        webview_->PostWebMessageAsString(
            Encode(L"symbols.invalidate", f).c_str());
      }
    }
    BroadcastConfigInvalidated(ConfigTargetFilename(target));
  };
  general_panel_ = std::make_unique<GeneralPanelController>(
      std::move(cb), config_coordinator_.get());
}

bool SettingsPanel::HasUnsavedSkinDraft() const {
  return (skin_panel_ && skin_panel_->HasUnsavedDraft()) ||
         page_dirty_workspaces_.count(L"skin") > 0;
}

std::wstring SettingsPanel::CollectDirtyWorkspaces() const {
  std::set<std::wstring> dirty_set;
  if (appearance_panel_ && appearance_panel_->HasDirtyDraft())
    dirty_set.insert(L"appearance");
  if (HasUnsavedSkinDraft()) {
    dirty_set.insert(L"skin");
  }
  if (schemas_panel_ && schemas_panel_->HasDirtyDraft())
    dirty_set.insert(L"schemas");
  if (plugin_panel_ && plugin_panel_->HasDirtyDraft())
    dirty_set.insert(L"plugins");
  if (general_panel_ && general_panel_->HasDirtyDraft())
    dirty_set.insert(L"general");
  for (const auto& ws : page_dirty_workspaces_) {
    dirty_set.insert(ws);
  }
  std::wstring out;
  for (const auto& ws : dirty_set) {
    if (!out.empty())
      out += L'|';
    out += ws;
  }
  return out;
}

void SettingsPanel::BroadcastConfigInvalidated(
    const std::string& target_filename) {
  if (!webview_)
    return;
  Fields fields;
  fields[L"targets"] = u8tow(target_filename);
  fields[L"generation"] = std::to_wstring(
      config_coordinator_ ? config_coordinator_->Generation() : 0u);
  webview_->PostWebMessageAsString(
      Encode(L"config.invalidated", fields).c_str());
}

void SettingsPanel::BroadcastPanelBusy(bool busy, const wchar_t* operation) {
  if (!webview_)
    return;
  Fields fields;
  fields[L"busy"] = busy ? L"1" : L"0";
  fields[L"operation"] = operation ? operation : L"";
  webview_->PostWebMessageAsString(Encode(L"panel.busy", fields).c_str());
}

void SettingsPanel::SendSettingsMeta() {
  if (!webview_)
    return;
  Fields fields;
  fields[L"installationId"] = InstallationId(bound_user_dir_.path);
  fields[L"syncDir"] = SyncDirectory(bound_user_dir_.path).wstring();
  webview_->PostWebMessageAsString(Encode(L"settings.meta", fields).c_str());
}

void SettingsPanel::RefreshAppearanceAfterMigration() {
  ConsumePendingAppearanceSnapshot();
  if (skin_panel_) {
    skin_panel_->InvalidateQueuedRenderTicks();
  }
  // M8: Invalidate the Skin tab's cached catalog so returning to Skins reloads
  // any newly imported or updated skins.
  if (webview_) {
    webview_->PostWebMessageAsString(Encode(L"skin.invalidate", {}).c_str());
    Fields f;
    f[L"target"] = L"*";
    webview_->PostWebMessageAsString(
        Encode(L"symbols.invalidate", f).c_str());
  }
  if (symbol_panel_) {
    symbol_panel_->InvalidateCache(std::nullopt,
                                   /*preserve_active_revisions=*/false);
  }
  if (plugin_panel_) {
    plugin_panel_->InvalidateCache(/*preserve_dirty_drafts=*/true);
  }
  if (schemas_panel_) {
    schemas_panel_->InvalidateCache(/*preserve_dirty_drafts=*/true);
  }
  if (appearance_panel_) {
    appearance_panel_->InvalidateCache(/*preserve_dirty_drafts=*/true);
  }
  if (general_panel_) {
    general_panel_->InvalidateCache(/*preserve_dirty_drafts=*/true);
  }
  BroadcastConfigInvalidated("*");
}

void SettingsPanel::RefreshAfterWorkspaceRedeploy() {
  // H6: One-click Workspace Redeploy writes ZERO source files; preserve ALL
  // active unsaved drafts across sibling controllers and only mark non-dirty
  // read caches stale!
  ConsumePendingAppearanceSnapshot();
  if (skin_panel_) {
    skin_panel_->InvalidateQueuedRenderTicks();
  }
  if (symbol_panel_) {
    symbol_panel_->InvalidateCache(std::nullopt,
                                   /*preserve_active_revisions=*/true);
  }
  if (plugin_panel_) {
    plugin_panel_->InvalidateCache(/*preserve_dirty_drafts=*/true);
  }
  if (schemas_panel_) {
    schemas_panel_->InvalidateCache(/*preserve_dirty_drafts=*/true);
  }
  if (appearance_panel_) {
    appearance_panel_->InvalidateCache(/*preserve_dirty_drafts=*/true);
  }
  if (general_panel_) {
    general_panel_->InvalidateCache(/*preserve_dirty_drafts=*/true);
  }
  BroadcastConfigInvalidated("*");
}

void SettingsPanel::ConsumePendingAppearanceSnapshot() {
  std::optional<AppearanceSnapshot> refreshed;
  {
    std::lock_guard<std::mutex> lock(pending_appearance_mu_);
    if (pending_appearance_snapshot_) {
      refreshed = std::move(pending_appearance_snapshot_);
      pending_appearance_snapshot_.reset();
    }
  }
  if (refreshed) {
    appearance_snapshot_ = std::move(*refreshed);
    appearance_loaded_ = true;
  }
}

void SettingsPanel::DispatchSkinMessage(
    const std::wstring& message,
    const std::vector<std::filesystem::path>& dropped,
    bool drop_supported) {
  if (!skin_panel_)
    return;
  if (!appearance_loaded_) {
    DeferredSkinMessage deferred;
    deferred.message = message;
    deferred.dropped_files = dropped;
    deferred.drop_supported = drop_supported;
    deferred_skin_messages_.push_back(std::move(deferred));
    RequestInitialAppearanceSnapshot();
    return;
  }
  if (((appearance_panel_ && appearance_panel_->HasDirtyDraft()) ||
       (config_coordinator_ &&
        config_coordinator_->IsTargetLockedByOtherWorkspace(
            ConfigTarget{ConfigTargetKind::kWeasel, ""}, "skin"))) &&
      ((message.size() >= 10u && message.compare(0, 10, L"skin.apply") == 0) ||
       (message.size() >= 10u && message.compare(0, 10, L"skin.clear") == 0))) {
    std::wstring verb;
    SkinFields fields;
    if (ParseSkinMessageStrict(message, &verb, &fields) && webview_) {
      SkinFields out;
      const auto req_it = fields.find(L"request");
      out[L"request"] = (req_it != fields.end()) ? req_it->second : L"0";
      out[L"op"] = (verb == L"skin.clear") ? L"clear" : L"apply";
      out[L"ok"] = L"0";
      out[L"level"] = L"error";
      out[L"code"] = L"skin_conflict";
      webview_->PostWebMessageAsString(
          EncodeSkinMessage(L"skin.result", out).c_str());
      return;
    }
  }
  skin_panel_->HandleMessage(message, dropped, drop_supported);
}

void SettingsPanel::RequestInitialAppearanceSnapshot() {
  if (appearance_loaded_ || appearance_loading_)
    return;
  appearance_loading_ = true;

  auto snapshot = std::make_shared<AppearanceSnapshot>();
  auto alive = session_alive_;
  const SettingsSubmitResult submitted = worker_.Submit(
      SettingsJobKind::kRimeRead,
      [this, snapshot]() {
        if (settings_rime_) {
          *snapshot = settings_rime_->ReadAppearance();
        }
      },
      [this, alive, snapshot](bool work_ok) {
        if (!alive->load())
          return;
        appearance_loading_ = false;
        appearance_loaded_ = true;
        if (work_ok && snapshot && snapshot->valid) {
          appearance_snapshot_ = *snapshot;
        }
        std::vector<DeferredSkinMessage> pending;
        pending.swap(deferred_skin_messages_);
        for (const auto& item : pending) {
          if (!alive->load() || !skin_panel_)
            break;
          skin_panel_->HandleMessage(item.message, item.dropped_files,
                                     item.drop_supported);
        }
      },
      /*exclusive=*/false);

  if (submitted == SettingsSubmitResult::kAccepted) {
    EnsureWorkerDrainTimer();
    return;
  }

  // Worker unavailable or stopping: deliver deferred messages with fallback
  // preview style rather than stalling Skins indefinitely.
  appearance_loading_ = false;
  appearance_loaded_ = true;
  std::vector<DeferredSkinMessage> pending;
  pending.swap(deferred_skin_messages_);
  for (const auto& item : pending) {
    if (!session_alive_->load() || !skin_panel_)
      break;
    skin_panel_->HandleMessage(item.message, item.dropped_files,
                               item.drop_supported);
  }
}

void SettingsPanel::ApplyStartupAction(const StartupAction& action) {
  if (action.stop_timers) {
    StopStartupTimer();
  }
  if (action.fail) {
    FailInitialization();
    return;
  }
  if (action.show_loading) {
    show_loading_indicator_ = true;
  }
  if (action.show_webview) {
    show_loading_indicator_ = false;
    webview_visible_ = true;
  }
  if (action.reveal) {
    RevealOnce();
  } else if (action.show_webview && revealed_once_ && controller_) {
    ApplyWebViewBackground(controller_.Get(), appearance_);
    FitWebView();
    controller_->put_IsVisible(TRUE);
    controller_->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
  }
  if (action.show_loading && m_hWnd && ::IsWindow(m_hWnd)) {
    ::InvalidateRect(m_hWnd, nullptr, TRUE);
  }
}

void SettingsPanel::RevealOnce() {
  if (!m_hWnd || !::IsWindow(m_hWnd) || startup_state_.IsClosing())
    return;
  if (!revealed_once_) {
    revealed_once_ = true;
    appearance_ = ReadSettingsAppearance();
    ApplySettingsWindowTheme(m_hWnd, appearance_);
    ::ShowWindow(m_hWnd, SW_SHOWNORMAL);
    // Win32 consumes STARTUPINFO.wShowWindow only on the first ShowWindow call.
    // Repeat SW_SHOWNORMAL if an external caller launched us with SW_HIDE.
    if (!::IsWindowVisible(m_hWnd)) {
      ::ShowWindow(m_hWnd, SW_SHOWNORMAL);
    }
    ::SetWindowPos(m_hWnd, HWND_TOP, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    ::BringWindowToTop(m_hWnd);
    ::SetForegroundWindow(m_hWnd);
    if (::GetForegroundWindow() != m_hWnd) {
      FLASHWINFO fwi = {sizeof(fwi)};
      fwi.hwnd = m_hWnd;
      fwi.dwFlags = FLASHW_TRAY | FLASHW_TIMERNOFG;
      fwi.uCount = 3;
      fwi.dwTimeout = 0;
      ::FlashWindowEx(&fwi);
    }
    ::UpdateWindow(m_hWnd);
  }
  if (controller_ && webview_visible_) {
    ApplyWebViewBackground(controller_.Get(), appearance_);
    FitWebView();
    controller_->put_IsVisible(TRUE);
    controller_->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
  }
}

void SettingsPanel::StopStartupTimer() {
  if (m_hWnd && ::IsWindow(m_hWnd)) {
    ::KillTimer(m_hWnd, kStartupTimerId);
  }
}

void SettingsPanel::EnsureWorkerDrainTimer() {
  if (m_hWnd && ::IsWindow(m_hWnd)) {
    ::SetTimer(m_hWnd, kWorkerDrainTimerId, 100, nullptr);
  }
}

void SettingsPanel::MaybeStopWorkerDrainTimer() {
  if (!m_hWnd || !::IsWindow(m_hWnd))
    return;
  if (!worker_.IsRunningJob() && !worker_.HasPendingCompletions() &&
      !busy_.load() && !close_pending_.load()) {
    ::KillTimer(m_hWnd, kWorkerDrainTimerId);
  }
}

void SettingsPanel::FailInitialization() {
  initialization_failed_ = true;
  StopStartupTimer();
  startup_state_.OnClosing();
  if (m_hWnd && ::IsWindow(m_hWnd)) {
    ::PostMessageW(m_hWnd, WM_CLOSE, 0, 0);
  }
}

void SettingsPanel::FitWebView() {
  if (!controller_)
    return;
  RECT bounds = {0};
  GetClientRect(&bounds);
  controller_->put_Bounds(bounds);
}

LRESULT SettingsPanel::OnEraseBkgnd(UINT, WPARAM wParam, LPARAM, BOOL&) {
  HDC hdc = reinterpret_cast<HDC>(wParam);
  if (!hdc || !m_hWnd)
    return 0;
  RECT rc = {};
  GetClientRect(&rc);
  HBRUSH brush = ::CreateSolidBrush(appearance_.background);
  if (brush) {
    ::FillRect(hdc, &rc, brush);
    ::DeleteObject(brush);
  }
  return 1;
}

LRESULT SettingsPanel::OnPaint(UINT, WPARAM, LPARAM, BOOL&) {
  PAINTSTRUCT ps = {};
  HDC hdc = BeginPaint(&ps);
  if (hdc) {
    HBRUSH brush = ::CreateSolidBrush(appearance_.background);
    if (brush) {
      ::FillRect(hdc, &ps.rcPaint, brush);
      ::DeleteObject(brush);
    }
    if (show_loading_indicator_) {
      RECT client = {};
      GetClientRect(&client);
      const UINT dpi = WindowDpi(m_hWnd);
      const int font_height = -MulDiv(11, static_cast<int>(dpi), 72);
      HFONT font = ::CreateFontW(
          font_height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
          OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
          DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
      HGDIOBJ old_font = font ? ::SelectObject(hdc, font) : nullptr;
      ::SetBkMode(hdc, TRANSPARENT);
      ::SetTextColor(hdc, appearance_.foreground);
      const wchar_t* loading_text = LocalizedLoadingText();
      ::DrawTextW(hdc, loading_text, -1, &client,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      if (old_font)
        ::SelectObject(hdc, old_font);
      if (font)
        ::DeleteObject(font);
    }
    EndPaint(&ps);
  }
  return 0;
}

LRESULT SettingsPanel::OnSize(UINT, WPARAM, LPARAM, BOOL&) {
  FitWebView();
  if (show_loading_indicator_ && m_hWnd) {
    ::InvalidateRect(m_hWnd, nullptr, TRUE);
  }
  return 0;
}

LRESULT SettingsPanel::OnThemeChanged(UINT, WPARAM, LPARAM, BOOL&) {
  const SettingsAppearance updated = ReadSettingsAppearance();
  appearance_ = updated;
  if (m_hWnd && ::IsWindow(m_hWnd)) {
    ApplySettingsWindowTheme(m_hWnd, appearance_);
    if (controller_) {
      ApplyWebViewBackground(controller_.Get(), appearance_);
    }
    ::SetWindowPos(m_hWnd, nullptr, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
                       SWP_FRAMECHANGED);
    ::RedrawWindow(m_hWnd, nullptr, nullptr,
                   RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
  }
  return 0;
}

LRESULT SettingsPanel::OnFontChange(UINT, WPARAM, LPARAM, BOOL&) {
  if (appearance_panel_) {
    appearance_panel_->InvalidateFontCatalog();
  }
  return 0;
}

LRESULT SettingsPanel::OnClose(UINT, WPARAM, LPARAM, BOOL&) {
  // H1: Confirm before entering M1's irreversible closing state if ANY
  // workspace holds unsaved edits (SPEC-STAGE9 §3.3). Do NOT skip dirty
  // confirmation merely because a read/preview worker job is in flight!
  // Already-started mutations still finish safely via `close_pending_` once
  // the user confirms discard.
  if (!close_confirmed_ && !close_pending_.load() && !initialization_failed_ &&
      !startup_state_.IsClosing() && webview_ && webview_visible_ &&
      exit_action_ == SettingsExitAction::kNone) {
    const std::wstring dirty = CollectDirtyWorkspaces();
    if (!dirty.empty()) {
      Fields fields;
      fields[L"dirty"] = dirty;
      webview_->PostWebMessageAsString(
          Encode(L"panel.close_request", fields).c_str());
      return 0;
    }
  }

  ApplyStartupAction(startup_state_.OnClosing());
  // H4: Signal cooperative cancellation immediately on WM_CLOSE so any
  // in-flight cancellable scan/stage stops without waiting for OnDestroy().
  if (import_panel_) {
    import_panel_->CancelActiveForShutdown();
  }
  worker_.RequestStop();
  worker_.DrainCompletions();

  if (worker_.IsRunningJob() || busy_.load()) {
    close_pending_.store(true);
    EnableWindow(FALSE);
    EnsureWorkerDrainTimer();
    return 0;
  }
  if (close_pending_.exchange(false)) {
    EnableWindow(TRUE);
  }
  DestroyWindow();
  return 0;
}

LRESULT SettingsPanel::OnDestroy(UINT, WPARAM, LPARAM, BOOL&) {
  session_alive_->store(false);
  startup_state_.OnClosing();

  if (m_hWnd) {
    ::KillTimer(m_hWnd, kStartupTimerId);
    ::KillTimer(m_hWnd, kWorkerDrainTimerId);
    ::KillTimer(m_hWnd, kSkinFallbackTimerId);
  }

  // Stop and join the worker BEFORE destroying controllers, preview objects,
  // or SettingsRime.
  if (import_panel_) {
    import_panel_->Shutdown();
  }
  if (symbol_panel_) {
    symbol_panel_->Shutdown();
  }
  if (plugin_panel_) {
    plugin_panel_->Shutdown();
  }
  if (schemas_panel_) {
    schemas_panel_->Shutdown();
  }
  if (appearance_panel_) {
    appearance_panel_->Shutdown();
  }
  if (general_panel_) {
    general_panel_->Shutdown();
  }
  worker_.RequestStop();
  worker_.Join();
  worker_.DiscardCompletions();
  deferred_skin_messages_.clear();

  import_panel_.reset();
  symbol_panel_.reset();
  plugin_panel_.reset();
  schemas_panel_.reset();
  appearance_panel_.reset();
  general_panel_.reset();
  config_coordinator_.reset();
  if (skin_panel_) {
    skin_panel_->Shutdown();
    skin_panel_.reset();
  }

  if (webview_) {
    if (has_nav_starting_token_) {
      webview_->remove_NavigationStarting(nav_starting_token_);
      has_nav_starting_token_ = false;
    }
    if (has_nav_completed_token_) {
      webview_->remove_NavigationCompleted(nav_completed_token_);
      has_nav_completed_token_ = false;
    }
    if (has_new_window_token_) {
      webview_->remove_NewWindowRequested(new_window_token_);
      has_new_window_token_ = false;
    }
    if (has_web_message_token_) {
      webview_->remove_WebMessageReceived(web_message_token_);
      has_web_message_token_ = false;
    }
    if (has_doc_title_token_) {
      webview_->remove_DocumentTitleChanged(doc_title_token_);
      has_doc_title_token_ = false;
    }
  }

  if (controller_)
    controller_->Close();
  webview_.Reset();
  controller_.Reset();
  settings_rime_.reset();

  PostQuitMessage(0);
  return 0;
}

LRESULT SettingsPanel::OnTimer(UINT, WPARAM wParam, LPARAM, BOOL& bHandled) {
  if (wParam == kStartupTimerId) {
    ApplyStartupAction(startup_state_.OnTick(::GetTickCount64()));
    return 0;
  }
  if (wParam == kWorkerDrainTimerId) {
    worker_.DrainCompletions();
    if (close_pending_.load() && !worker_.IsRunningJob() && !busy_.load() &&
        m_hWnd) {
      ::PostMessageW(m_hWnd, WM_CLOSE, 0, 0);
    }
    MaybeStopWorkerDrainTimer();
    return 0;
  }
  if (wParam == kSkinFallbackTimerId) {
    if (skin_panel_) {
      skin_panel_->DrainPendingUiCompletions();
    }
    if (!busy_.load() &&
        (!skin_panel_ || !skin_panel_->HasPendingUiCompletions()) && m_hWnd) {
      ::KillTimer(m_hWnd, kSkinFallbackTimerId);
    }
    return 0;
  }
  bHandled = FALSE;
  return 0;
}

LRESULT SettingsPanel::OnWorkerWakeUp(UINT, WPARAM, LPARAM, BOOL&) {
  worker_.DrainCompletions();
  if (close_pending_.load() && !worker_.IsRunningJob() && !busy_.load() &&
      m_hWnd) {
    ::PostMessageW(m_hWnd, WM_CLOSE, 0, 0);
  }
  MaybeStopWorkerDrainTimer();
  return 0;
}

LRESULT SettingsPanel::OnSkinUiTask(UINT, WPARAM, LPARAM lParam, BOOL&) {
  std::unique_ptr<std::function<void()>> fn(
      reinterpret_cast<std::function<void()>*>(lParam));
  if (session_alive_->load() && fn && *fn) {
    (*fn)();
  }
  if (skin_panel_) {
    skin_panel_->DrainPendingUiCompletions();
  }
  if (!busy_.load() &&
      (!skin_panel_ || !skin_panel_->HasPendingUiCompletions()) && m_hWnd) {
    ::KillTimer(m_hWnd, kSkinFallbackTimerId);
  }
  return 0;
}

void SettingsPanel::RunCloudAsync(SettingsJobKind kind,
                                  const wchar_t* busy_code,
                                  TaskResult failure,
                                  std::function<TaskResult()> work) {
  if (busy_.load() || worker_.IsBusy()) {
    SendStatus(L"error", L"busy_conflict", false, /*keep_busy=*/true);
    return;
  }

  auto result = std::make_shared<TaskResult>(failure);
  auto alive = session_alive_;
  const SettingsSubmitResult submitted = worker_.Submit(
      kind,
      [result, work = std::move(work)]() mutable {
        *result = work();
      },
      [this, alive, result](bool work_ok) {
        if (!alive->load())
          return;
        busy_.store(false);
        BroadcastPanelBusy(false, L"");
        const TaskResult& final_result = *result;
        if (final_result.refresh)
          SendSettings();
        SendStatus((work_ok && final_result.ok) ? L"ok" : L"error",
                   final_result.code, final_result.clear_password);
        if (close_pending_.load() && !worker_.IsRunningJob() && m_hWnd) {
          ::PostMessageW(m_hWnd, WM_CLOSE, 0, 0);
        }
      },
      /*exclusive=*/true);

  if (submitted == SettingsSubmitResult::kAccepted) {
    busy_.store(true);
    BroadcastPanelBusy(true, L"cloud");
    EnsureWorkerDrainTimer();
    SendStatus(L"busy", busy_code, false);
    return;
  }

  if (submitted == SettingsSubmitResult::kBusy) {
    SendStatus(L"error", L"busy_conflict", false, /*keep_busy=*/true);
    return;
  }

  if (failure.refresh)
    SendSettings();
  SendStatus(L"error", failure.code, failure.clear_password);
}

void SettingsPanel::SendSettings() {
  if (!webview_)
    return;

  const SyncConfig config = SyncConfig::LoadForEditing();
  Fields fields;
  fields[L"backend"] = BackendName(config.backend);
  fields[L"localDir"] = config.local_dir;
  fields[L"endpoint"] = u8tow(config.endpoint);
  fields[L"bucket"] = u8tow(config.bucket);
  fields[L"prefix"] = u8tow(config.prefix);
  fields[L"davUrl"] = u8tow(config.dav_url);
  fields[L"davUsername"] = u8tow(config.dav_username);
  fields[L"workerUrl"] = u8tow(config.worker_url);

  fields[L"has_accessKey"] = config.access_key.empty() ? L"0" : L"1";
  fields[L"has_secretKey"] = config.secret_key.empty() ? L"0" : L"1";
  fields[L"has_davPassword"] = config.dav_password.empty() ? L"0" : L"1";
  fields[L"has_workerToken"] = config.worker_token.empty() ? L"0" : L"1";
  fields[L"hasDataKey"] = LoadCachedDataKey() ? L"1" : L"0";

  fields[L"intervalMinutes"] = std::to_wstring(SyncIntervalMinutes());
  fields[L"syncOnStartup"] = SyncOnStartup() ? L"1" : L"0";
  fields[L"installationId"] = InstallationId(bound_user_dir_.path);
  fields[L"syncDir"] = SyncDirectory(bound_user_dir_.path).wstring();

  webview_->PostWebMessageAsString(Encode(L"settings", fields).c_str());
}

void SettingsPanel::SendStatus(const wchar_t* level,
                               const wchar_t* code,
                               bool clear_password,
                               bool keep_busy) {
  if (!webview_)
    return;
  Fields fields;
  fields[L"level"] = level;
  fields[L"code"] = code;
  if (clear_password)
    fields[L"clear"] = L"1";
  if (keep_busy)
    fields[L"keepBusy"] = L"1";
  webview_->PostWebMessageAsString(Encode(L"status", fields).c_str());
}

void SettingsPanel::OnPageMessage(const std::wstring& message) {
  Fields fields;
  const std::wstring verb = Decode(message, &fields);

  if (verb == L"load") {
    SendSettings();
    return;
  }

  if (verb == L"save") {
    const SyncConfig config = ConfigFromFields(fields);
    const unsigned interval = IntervalFromFields(fields);
    const bool on_startup = Field(fields, L"syncOnStartup") == L"1";
    TaskResult failure;
    failure.code = L"save_failed";
    failure.refresh = true;
    RunCloudAsync(SettingsJobKind::kCloudMutation, L"busy_save", failure,
                  [config, interval, on_startup]() {
                    TaskResult result;
                    result.refresh = true;
                    const bool saved =
                        config.Save() && SaveSyncSchedule(interval, on_startup);
                    result.ok = saved;
                    result.code = saved ? L"saved" : L"save_failed";
                    return result;
                  });
    return;
  }

  if (verb == L"test") {
    SyncConfig config = ConfigFromFields(fields);
    TaskResult failure;
    failure.code = L"test_unreachable";
    RunCloudAsync(SettingsJobKind::kCloudMutation, L"busy_test", failure,
                  [config]() mutable {
                    MergeStoredSecrets(&config);
                    TaskResult result;
                    switch (TestBackend(config)) {
                      case BackendTestResult::kOk:
                        result.ok = true;
                        result.code = L"test_ok";
                        break;
                      case BackendTestResult::kNotConfigured:
                        result.code = L"test_incomplete";
                        break;
                      case BackendTestResult::kUnreachable:
                      default:
                        result.code = L"test_unreachable";
                        break;
                    }
                    return result;
                  });
    return;
  }

  if (verb == L"setkey") {
    const SyncConfig config = ConfigFromFields(fields);
    const unsigned interval = IntervalFromFields(fields);
    const bool on_startup = Field(fields, L"syncOnStartup") == L"1";
    std::string password = wtou8(Field(fields, L"password"));
    if (auto entry = fields.find(L"password"); entry != fields.end()) {
      SecureZeroMemory(entry->second.data(),
                       entry->second.size() * sizeof(wchar_t));
    }

    TaskResult failure;
    failure.code = L"key_unreachable";
    failure.refresh = true;
    failure.clear_password = true;
    RunCloudAsync(
        SettingsJobKind::kCloudMutation, L"busy_key", failure,
        [config, interval, on_startup,
         password = std::move(password)]() mutable {
          struct PasswordWiper {
            std::string* value;
            ~PasswordWiper() {
              SecureZeroMemory(value->data(), value->size());
            }
          } wipe{&password};
          TaskResult result;
          result.refresh = true;
          result.clear_password = true;
          if (!config.Save() || !SaveSyncSchedule(interval, on_startup)) {
            result.code = L"save_failed";
          } else {
            const KeySetupResult setup = SetUpDataKey(password);
            result.ok = setup == KeySetupResult::kOk;
            result.code = KeySetupCode(setup);
          }
          return result;
        });
    return;
  }

  if (verb == L"sync") {
    TaskResult failure;
    failure.code = L"sync_failed";
    failure.refresh = true;
    RunCloudAsync(
        SettingsJobKind::kCloudSync, L"busy_sync", failure, [this]() {
          TaskResult result;
          result.refresh = true;
          const SettingsSyncResult sync_res =
              settings_rime_ ? settings_rime_->Sync() : SettingsSyncResult{};
          result.ok = (sync_res.configurator_outcome == 0);
          if (sync_res.dir_changed) {
            result.code = L"sync_user_dir_changed";
          } else if (sync_res.configurator_outcome == 0) {
            result.code = L"sync_ok";
          } else if (sync_res.configurator_outcome == kCloudSyncFailed) {
            switch (sync_res.cloud_error) {
              case CloudSyncError::kUnsupportedSnapshotFormat:
                result.code = L"sync_unsupported_snapshot_format";
                break;
              case CloudSyncError::kLocalRecoveryRequired:
                result.code = L"sync_local_recovery_required";
                break;
              default:
                result.code = L"sync_cloud_failed";
                break;
            }
          } else {
            result.code = L"sync_failed";
          }
          return result;
        });
    return;
  }
}

}  // namespace

int ShowSettingsPanel(SettingsExitAction* out_exit_action) {
  if (out_exit_action)
    *out_exit_action = SettingsExitAction::kNone;

  LPWSTR version = nullptr;
  if (FAILED(GetAvailableCoreWebView2BrowserVersionString(nullptr, &version)) ||
      !version) {
    MSG_BY_IDS(IDS_STR_NO_WEBVIEW2, IDS_STR_WEASEL, MB_OK | MB_ICONERROR);
    return 1;
  }
  CoTaskMemFree(version);

  bool init_failed = false;
  SettingsExitAction requested_exit_action = SettingsExitAction::kNone;
  {
    SettingsPanel panel;
    if (!panel.Open()) {
      weasel::ResetPreviewGraphicsResources();
      return 1;
    }

    MSG message = {0};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    init_failed = panel.InitializationFailed();
    requested_exit_action = panel.ExitAction();
  }
  // All preview objects (SkinPanelController::preview_renderer_) are destroyed
  // when `panel` goes out of scope above, before resetting shared D2D/D3D
  // device resources and before CoUninitialize() in wmain().
  weasel::ResetPreviewGraphicsResources();

  if (init_failed) {
    MSG_BY_IDS(IDS_STR_SETTINGS_PANEL_FAILED, IDS_STR_WEASEL,
               MB_OK | MB_ICONERROR);
    return 1;
  }
  if (out_exit_action)
    *out_exit_action = requested_exit_action;
  return 0;
}

}  // namespace hare
