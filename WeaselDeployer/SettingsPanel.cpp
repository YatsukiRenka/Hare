// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "stdafx.h"
#include "SettingsPanel.h"

#include <HareCloudSync.h>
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
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "CloudCrypto.h"
#include "CloudHttp.h"
#include "CloudSync.h"
#include "Configurator.h"
#include "SkinPanel.h"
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
// the way encodeURIComponent produces them. The payload is a flat record of
// short strings, so a JSON parser would earn nothing here beyond another
// dependency to carry through every upstream merge.
constexpr wchar_t kSeparator = L'\x1f';

// Posted by a worker thread once its operation has finished. wParam is unused,
// lParam owns a TaskResult.
constexpr UINT kTaskDone = WM_APP + 1;
// Posted by SkinPanelController workers or incremental render ticks to run a
// closure on the UI thread. lParam owns a std::function<void()>.
constexpr UINT kSkinUiTask = WM_APP + 2;

// User-facing wording lives in the page, so the host reports outcomes as codes.
// This also keeps every non-ASCII string out of the C++ sources, where the
// compiler's source encoding would otherwise have to be pinned down.
struct TaskResult {
  const wchar_t* code = L"";
  bool ok = false;
  // The configuration changed, so the page needs the stored state again: which
  // credentials now exist, whether a data key is cached.
  bool refresh = false;
  bool clear_password = false;
};

using Fields = std::map<std::wstring, std::wstring>;

std::wstring Field(const Fields& fields, const wchar_t* name) {
  const auto it = fields.find(name);
  return it == fields.end() ? std::wstring() : it->second;
}

// Percent-encoded payloads are ASCII by construction, so anything outside it
// arrived malformed and is replaced rather than silently truncated to a byte.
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

// A blank credential field means "leave the stored one alone", which the save
// path honours. Testing a connection has to honour it too, or every test of an
// already-configured backend would fail for want of a credential that is in
// fact present.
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

// WebView2 keeps a profile on disk. Left to itself it would put it next to the
// executable, which is the installation directory and not writable for a
// standard user.
std::wstring WebViewProfilePath() {
  PWSTR local = nullptr;
  if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)))
    return {};
  std::wstring path(local);
  CoTaskMemFree(local);
  path += L"\\Hare\\WebView2";
  return path;
}

bool LoadRcDataUtf8(UINT resource_id, std::string* out) {
  if (!out)
    return false;
  out->clear();
  HMODULE module = GetModuleHandleW(nullptr);
  HRSRC resource =
      FindResourceW(module, MAKEINTRESOURCEW(resource_id), RT_RCDATA);
  if (!resource)
    return false;
  const DWORD size = SizeofResource(module, resource);
  HGLOBAL loaded = LoadResource(module, resource);
  const char* bytes = static_cast<const char*>(LockResource(loaded));
  if (!bytes || size == 0)
    return false;
  out->assign(bytes, size);
  return true;
}

std::wstring LoadPage() {
  std::string shell_html;
  std::string skin_css;
  std::string skin_html;
  std::string skin_js;
  if (!LoadRcDataUtf8(IDR_SETTINGS_PAGE, &shell_html) ||
      !LoadRcDataUtf8(IDR_SKIN_PANEL_CSS, &skin_css) ||
      !LoadRcDataUtf8(IDR_SKIN_PANEL_HTML, &skin_html) ||
      !LoadRcDataUtf8(IDR_SKIN_PANEL_JS, &skin_js)) {
    return {};
  }
  std::string assembled;
  if (!AssembleSettingsPageHtml(shell_html, skin_css, skin_html, skin_js,
                                &assembled)) {
    return {};
  }
  return u8tow(assembled);
}

bool IsTrustedEmbeddedDocumentUri(LPCWSTR uri) {
  if (!uri)
    return false;
  if (_wcsicmp(uri, L"about:blank") == 0)
    return true;
  // WebView2 NavigateToString fires NavigationStarting with either
  // "about:blank" or a "data:text/html" URI depending on runtime version.
  return _wcsnicmp(uri, L"data:text/html", 14) == 0;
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
    // Only single-file trusted drops are permitted in V1.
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
      {L"\u76AE\u80A4\u5305\u4E0E\u9759\u6001\u56FE\u7247 (*.ssf;*.png;*.jpg;*.jpeg;*.bmp)",
       L"*.ssf;*.png;*.jpg;*.jpeg;*.bmp"},
      {L"\u641C\u72D7\u76AE\u80A4\u5305 (*.ssf)", L"*.ssf"},
      {L"\u9759\u6001\u56FE\u7247 (*.png;*.jpg;*.jpeg;*.bmp)",
       L"*.png;*.jpg;*.jpeg;*.bmp"},
  };
  static const COMDLG_FILTERSPEC kImageOnlySpecs[] = {
      {L"\u9759\u6001\u56FE\u7247 (*.png;*.jpg;*.jpeg;*.bmp)",
       L"*.png;*.jpg;*.jpeg;*.bmp"},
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

std::string ReadDeployedActiveSkinId() {
  RimeApi* rime = rime_get_api();
  if (!rime || !rime->config_open || !rime->config_close ||
      !rime->config_get_string) {
    return {};
  }
  RimeConfig cfg = {nullptr};
  if (!rime->config_open("weasel", &cfg))
    return {};
  char buf[256] = {};
  std::string active;
  if (rime->config_get_string(&cfg, "style/skin", buf, sizeof(buf))) {
    active = buf;
  }
  rime->config_close(&cfg);
  return active;
}

bool LoadBasePreviewStyleFromRime(bool dark_theme, weasel::UIStyle* out_style) {
  if (!out_style)
    return false;
  RimeApi* rime = rime_get_api();
  if (!rime || !rime->find_module)
    return false;
  RimeModule* levers = rime->find_module("levers");
  if (!levers)
    return false;
  auto* levers_api = reinterpret_cast<RimeLeversApi*>(levers->get_api());
  if (!levers_api || !levers_api->load_settings)
    return false;

  UIStyleSettings style_settings;
  if (!levers_api->load_settings(style_settings.settings()))
    return false;
  const std::string dark_scheme = style_settings.GetDarkColorScheme();
  const std::string light_scheme = style_settings.GetActiveColorScheme();
  if (dark_theme && !dark_scheme.empty()) {
    style_settings.SelectColorScheme(dark_scheme);
  } else if (!light_scheme.empty()) {
    style_settings.SelectColorScheme(light_scheme);
  }
  return style_settings.LoadPreviewStyle(out_style);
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

class SettingsPanel : public CWindowImpl<SettingsPanel> {
 public:
  DECLARE_WND_CLASS_EX(L"HareCloudSyncSettings",
                       CS_HREDRAW | CS_VREDRAW,
                       COLOR_WINDOW)

  SettingsPanel(const std::function<int()>& run_sync,
                const DeploySkinCallback& run_deploy_skin)
      : run_sync_(run_sync), run_deploy_skin_(run_deploy_skin) {}

  BEGIN_MSG_MAP(SettingsPanel)
  MESSAGE_HANDLER(WM_SIZE, OnSize)
  MESSAGE_HANDLER(WM_CLOSE, OnClose)
  MESSAGE_HANDLER(WM_DESTROY, OnDestroy)
  MESSAGE_HANDLER(WM_TIMER, OnTimer)
  MESSAGE_HANDLER(kTaskDone, OnTaskDone)
  MESSAGE_HANDLER(kSkinUiTask, OnSkinUiTask)
  END_MSG_MAP()

  bool Open();
  bool InitializationFailed() const { return initialization_failed_; }

 private:
  static constexpr UINT_PTR kSkinFallbackTimerId = 0x534B4E31u;

  LRESULT OnSize(UINT, WPARAM, LPARAM, BOOL&);
  LRESULT OnClose(UINT, WPARAM, LPARAM, BOOL&);
  LRESULT OnDestroy(UINT, WPARAM, LPARAM, BOOL&);
  LRESULT OnTimer(UINT, WPARAM, LPARAM, BOOL&);
  LRESULT OnTaskDone(UINT, WPARAM, LPARAM, BOOL&);
  LRESULT OnSkinUiTask(UINT, WPARAM, LPARAM, BOOL&);

  void CreateWebView();
  void AttachWebView(ICoreWebView2Controller* controller);
  void InitSkinController();
  void FailInitialization();
  void FitWebView();

  void OnPageMessage(const std::wstring& message);
  void SendSettings();
  void SendStatus(const wchar_t* level,
                  const wchar_t* code,
                  bool clear_password);
  void RunAsync(const wchar_t* busy_code,
                TaskResult failure,
                std::function<TaskResult()> work);

  ComPtr<ICoreWebView2Controller> controller_;
  ComPtr<ICoreWebView2> webview_;
  std::function<int()> run_sync_;
  DeploySkinCallback run_deploy_skin_;
  std::unique_ptr<SkinPanelController> skin_panel_;
  std::atomic<bool> busy_{false};
  std::atomic<bool> close_pending_{false};
  bool initialization_failed_ = false;
  bool allow_initial_navigation_ = false;
};

// The page lays itself out in CSS pixels and WebView2 scales those by the
// monitor's factor, so a window sized in raw device pixels would leave the page
// a viewport a third too narrow on a 150% display and the form would spill out
// of it. GetDpiForWindow is resolved at run time because the project targets a
// Windows version older than the one that introduced it.
UINT WindowDpi(HWND window) {
  using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
  static const auto get_dpi = reinterpret_cast<GetDpiForWindowFn>(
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

bool SettingsPanel::Open() {
  constexpr int kWidthDip = 920;
  constexpr int kHeightDip = 760;

  RECT initial = {0, 0, kWidthDip, kHeightDip};
  if (!Create(nullptr, initial, nullptr, WS_OVERLAPPEDWINDOW))
    return false;

  // Sizing needs the window's own DPI, which is only knowable once it exists.
  const UINT dpi = WindowDpi(m_hWnd);

  RECT work = {0};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);

  // On a small screen at a high scaling factor the scaled window would not fit;
  // the page scrolls, so shrinking it is better than hanging off the edge.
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
  ShowWindow(SW_SHOW);
  UpdateWindow();
  CreateWebView();
  return true;
}

void SettingsPanel::CreateWebView() {
  const std::wstring profile = WebViewProfilePath();
  const HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
      nullptr, profile.empty() ? nullptr : profile.c_str(), nullptr,
      Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
          [this](HRESULT result,
                 ICoreWebView2Environment* environment) -> HRESULT {
            if (FAILED(result) || !environment) {
              FailInitialization();
              return result;
            }
            return environment->CreateCoreWebView2Controller(
                m_hWnd,
                Callback<
                    ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                    [this](HRESULT result,
                           ICoreWebView2Controller* controller) -> HRESULT {
                      if (FAILED(result) || !controller) {
                        FailInitialization();
                        return result;
                      }
                      AttachWebView(controller);
                      return S_OK;
                    })
                    .Get());
          })
          .Get());
  if (FAILED(hr))
    FailInitialization();
}

void SettingsPanel::AttachWebView(ICoreWebView2Controller* controller) {
  controller_ = controller;
  controller_->get_CoreWebView2(&webview_);
  if (!webview_) {
    FailInitialization();
    return;
  }

  ComPtr<ICoreWebView2Settings> settings;
  if (SUCCEEDED(webview_->get_Settings(&settings)) && settings) {
    // The page is a settings form, not a browser: none of these belong in it,
    // and every one of them is a way to leave the page unexpectedly.
    settings->put_AreDevToolsEnabled(FALSE);
    settings->put_AreDefaultContextMenusEnabled(FALSE);
    settings->put_IsStatusBarEnabled(FALSE);
    settings->put_IsZoomControlEnabled(FALSE);
  }

  EventRegistrationToken token = {};

  // Prevent navigation away from the embedded document (for example via
  // accidental file drops or injected links). Allow only the single initial
  // NavigateToString load triggered by the host.
  webview_->add_NavigationStarting(
      Callback<ICoreWebView2NavigationStartingEventHandler>(
          [this](ICoreWebView2*,
                 ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
            LPWSTR uri = nullptr;
            bool allow = false;
            if (allow_initial_navigation_ &&
                SUCCEEDED(args->get_Uri(&uri)) && uri) {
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
      &token);

  // Block popup / new-window requests unconditionally.
  webview_->add_NewWindowRequested(
      Callback<ICoreWebView2NewWindowRequestedEventHandler>(
          [](ICoreWebView2*,
             ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
            args->put_Handled(TRUE);
            return S_OK;
          })
          .Get(),
      &token);

  InitSkinController();

  webview_->add_WebMessageReceived(
      Callback<ICoreWebView2WebMessageReceivedEventHandler>(
          [this](ICoreWebView2*,
                 ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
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
              std::vector<std::filesystem::path> dropped_files;
              bool drop_supported = false;
              ExtractTrustedDroppedFiles(args, &dropped_files, &drop_supported);
              if (skin_panel_ &&
                  skin_panel_->HandleMessage(message, dropped_files,
                                             drop_supported)) {
                return S_OK;
              }
              OnPageMessage(message);
            }
            return S_OK;
          })
          .Get(),
      &token);

  // The page owns its own title, which is where the caption comes from; that
  // keeps the user-facing wording in one file.
  webview_->add_DocumentTitleChanged(
      Callback<ICoreWebView2DocumentTitleChangedEventHandler>(
          [this](ICoreWebView2* sender, IUnknown*) -> HRESULT {
            LPWSTR title = nullptr;
            if (SUCCEEDED(sender->get_DocumentTitle(&title)) && title) {
              ::SetWindowTextW(m_hWnd, title);
              CoTaskMemFree(title);
            }
            return S_OK;
          })
          .Get(),
      &token);

  FitWebView();

  const std::wstring page = LoadPage();
  if (page.empty()) {
    FailInitialization();
    return;
  }
  allow_initial_navigation_ = true;
  webview_->NavigateToString(page.c_str());
}

void SettingsPanel::InitSkinController() {
  SkinPanelHostCallbacks cb;
  cb.user_dir = WeaselUserDataPath();
  cb.shared_dir = WeaselSharedDataPath();
  cb.post_message = [this](const std::wstring& msg) {
    if (webview_) {
      webview_->PostWebMessageAsString(msg.c_str());
    }
  };
  cb.post_ui_task = [this](std::function<void()> task) -> bool {
    if (!m_hWnd)
      return false;
    auto* heap_fn = new std::function<void()>(std::move(task));
    if (!::PostMessageW(m_hWnd, kSkinUiTask, 0,
                        reinterpret_cast<LPARAM>(heap_fn))) {
      delete heap_fn;
      return false;
    }
    return true;
  };
  cb.is_host_busy = [this]() { return busy_.load(); };
  cb.set_host_busy = [this](bool on) {
    busy_.store(on);
    if (on && m_hWnd) {
      ::SetTimer(m_hWnd, kSkinFallbackTimerId, 250, nullptr);
    } else if (!on && m_hWnd) {
      if (close_pending_.load()) {
        ::PostMessageW(m_hWnd, WM_CLOSE, 0, 0);
      }
    }
  };
  cb.load_base_style = [](bool dark_theme, weasel::UIStyle* out_style) {
    return LoadBasePreviewStyleFromRime(dark_theme, out_style);
  };
  cb.read_active_skin_id = []() { return ReadDeployedActiveSkinId(); };
  cb.run_deploy_skin = run_deploy_skin_;
  cb.pick_import_file = [this](bool allow_ssf,
                               std::filesystem::path* out_path) {
    return PickSkinImportFile(m_hWnd, allow_ssf, out_path);
  };
  cb.get_window_dpi = [this]() { return WindowDpi(m_hWnd); };
  cb.get_work_area = [this]() { return WindowWorkArea(m_hWnd); };
  skin_panel_ = std::make_unique<SkinPanelController>(std::move(cb));
}

void SettingsPanel::FailInitialization() {
  initialization_failed_ = true;
  PostMessageW(WM_CLOSE);
}

void SettingsPanel::FitWebView() {
  if (!controller_)
    return;
  RECT bounds = {0};
  GetClientRect(&bounds);
  controller_->put_Bounds(bounds);
}

LRESULT SettingsPanel::OnSize(UINT, WPARAM, LPARAM, BOOL&) {
  FitWebView();
  return 0;
}

LRESULT SettingsPanel::OnClose(UINT, WPARAM, LPARAM, BOOL&) {
  // Closing while a key is being derived or a sync is running would leave the
  // worker posting to a window that no longer exists, and would hide whether
  // the operation succeeded. The window goes away as soon as it reports back.
  if (busy_.load()) {
    close_pending_.store(true);
    EnableWindow(FALSE);
    return 0;
  }
  if (close_pending_.exchange(false)) {
    EnableWindow(TRUE);
  }
  DestroyWindow();
  return 0;
}

LRESULT SettingsPanel::OnDestroy(UINT, WPARAM, LPARAM, BOOL&) {
  if (m_hWnd) {
    ::KillTimer(m_hWnd, kSkinFallbackTimerId);
  }
  if (skin_panel_) {
    skin_panel_->Shutdown();
    skin_panel_.reset();
  }
  if (controller_)
    controller_->Close();
  webview_.Reset();
  controller_.Reset();
  PostQuitMessage(0);
  return 0;
}

LRESULT SettingsPanel::OnTimer(UINT, WPARAM wParam, LPARAM, BOOL& bHandled) {
  if (wParam != kSkinFallbackTimerId) {
    bHandled = FALSE;
    return 0;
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

LRESULT SettingsPanel::OnSkinUiTask(UINT, WPARAM, LPARAM lParam, BOOL&) {
  std::unique_ptr<std::function<void()>> fn(
      reinterpret_cast<std::function<void()>*>(lParam));
  if (fn && *fn) {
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

LRESULT SettingsPanel::OnTaskDone(UINT, WPARAM, LPARAM lParam, BOOL&) {
  std::unique_ptr<TaskResult> result(reinterpret_cast<TaskResult*>(lParam));
  busy_.store(false);
  if (result->refresh)
    SendSettings();
  SendStatus(result->ok ? L"ok" : L"error", result->code,
             result->clear_password);
  if (close_pending_.load() && m_hWnd) {
    ::PostMessageW(m_hWnd, WM_CLOSE, 0, 0);
  }
  return 0;
}

void SettingsPanel::RunAsync(const wchar_t* busy_code,
                             TaskResult failure,
                             std::function<TaskResult()> work) {
  if (busy_.load())
    return;
  busy_.store(true);
  SendStatus(L"busy", busy_code, false);

  const HWND window = m_hWnd;
  try {
    auto result = std::make_unique<TaskResult>(failure);
    std::thread([this, window, result = std::move(result),
                 work = std::move(work)]() mutable noexcept {
      try {
        *result = work();
      } catch (...) {
        // `result` already holds this operation's existing failure outcome.
      }
      TaskResult* posted = result.release();
      if (!::PostMessageW(window, kTaskDone, 0,
                          reinterpret_cast<LPARAM>(posted))) {
        delete posted;
        busy_.store(false);
        if (close_pending_.load() && window) {
          ::PostMessageW(window, WM_CLOSE, 0, 0);
        }
      }
    }).detach();
  } catch (...) {
    // Construction failed on the UI thread; report the same prepared outcome
    // directly because no worker exists to post kTaskDone.
    busy_.store(false);
    if (failure.refresh)
      SendSettings();
    SendStatus(L"error", failure.code, failure.clear_password);
    if (close_pending_.load() && m_hWnd) {
      ::PostMessageW(m_hWnd, WM_CLOSE, 0, 0);
    }
  }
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

  // Stored credentials stay in this process. The page is told only that one
  // exists, which is enough to explain why its field is empty.
  fields[L"has_accessKey"] = config.access_key.empty() ? L"0" : L"1";
  fields[L"has_secretKey"] = config.secret_key.empty() ? L"0" : L"1";
  fields[L"has_davPassword"] = config.dav_password.empty() ? L"0" : L"1";
  fields[L"has_workerToken"] = config.worker_token.empty() ? L"0" : L"1";
  fields[L"hasDataKey"] = LoadCachedDataKey() ? L"1" : L"0";

  fields[L"intervalMinutes"] = std::to_wstring(SyncIntervalMinutes());
  fields[L"syncOnStartup"] = SyncOnStartup() ? L"1" : L"0";
  fields[L"installationId"] = InstallationId();
  fields[L"syncDir"] = SyncDirectory().wstring();

  webview_->PostWebMessageAsString(Encode(L"settings", fields).c_str());
}

void SettingsPanel::SendStatus(const wchar_t* level,
                               const wchar_t* code,
                               bool clear_password) {
  if (!webview_)
    return;
  Fields fields;
  fields[L"level"] = level;
  fields[L"code"] = code;
  if (clear_password)
    fields[L"clear"] = L"1";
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
    const bool saved =
        config.Save() &&
        SaveSyncSchedule(IntervalFromFields(fields),
                         Field(fields, L"syncOnStartup") == L"1");
    SendSettings();
    SendStatus(saved ? L"ok" : L"error", saved ? L"saved" : L"save_failed",
               false);
    return;
  }

  if (verb == L"test") {
    SyncConfig config = ConfigFromFields(fields);
    MergeStoredSecrets(&config);
    TaskResult failure;
    failure.code = L"test_unreachable";
    RunAsync(L"busy_test", failure, [config]() {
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
    // The decoded message holds the password too; it is wiped here so only the
    // copy handed to the worker survives, and that one is wiped when it is
    // done.
    if (auto entry = fields.find(L"password"); entry != fields.end()) {
      SecureZeroMemory(entry->second.data(),
                       entry->second.size() * sizeof(wchar_t));
    }

    // Saving first is not a convenience: the data key belongs to whichever
    // storage is configured, so deriving one against settings that have not
    // been written would attach it to the previous backend.
    TaskResult failure;
    failure.code = L"key_unreachable";
    failure.refresh = true;
    failure.clear_password = true;
    RunAsync(L"busy_key", failure,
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
    RunAsync(L"busy_sync", failure, [this]() {
      TaskResult result;
      result.refresh = true;
      const int outcome = run_sync_ ? run_sync_() : 1;
      result.ok = outcome == 0;
      // A cloud round that failed while the local merge succeeded is worth
      // saying out loud: the dictionaries are fine, the other machines are not
      // going to see this round.
      if (outcome == 0) {
        result.code = L"sync_ok";
      } else if (outcome == kCloudSyncFailed) {
        switch (LastCloudSyncError()) {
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

int ShowSettingsPanel(const std::function<int()>& run_sync,
                      const DeploySkinCallback& run_deploy_skin) {
  LPWSTR version = nullptr;
  if (FAILED(GetAvailableCoreWebView2BrowserVersionString(nullptr, &version)) ||
      !version) {
    MSG_BY_IDS(IDS_STR_NO_WEBVIEW2, IDS_STR_WEASEL, MB_OK | MB_ICONERROR);
    return 1;
  }
  CoTaskMemFree(version);

  bool init_failed = false;
  {
    SettingsPanel panel(run_sync, run_deploy_skin);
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
  }
  weasel::ResetPreviewGraphicsResources();

  if (init_failed) {
    MSG_BY_IDS(IDS_STR_SETTINGS_PANEL_FAILED, IDS_STR_WEASEL,
               MB_OK | MB_ICONERROR);
    return 1;
  }
  return 0;
}

}  // namespace hare
