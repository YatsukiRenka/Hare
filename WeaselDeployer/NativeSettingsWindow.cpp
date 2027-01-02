// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "NativeSettingsWindow.h"

#include <windows.h>
#include <commctrl.h>
#include <delayimp.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <HareSkinPreview.h>
#include <HareUserDirectory.h>
#include <WeaselUtility.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include "Resource.h"
#include "SettingsAppearance.h"
#include "SettingsBindings.h"
#include "SettingsDropTarget.h"
#include "SettingsProduction.h"
#include "SettingsSession.h"

#pragma comment(lib, "comctl32.lib")

namespace hare {

namespace {

using Microsoft::WRL::ComPtr;

constexpr UINT_PTR kSettingsSubclassId = 0x48534C31u;  // 'HSL1'
constexpr int kInitialWidthDip = 920;
constexpr int kInitialHeightDip = 760;

bool IsInteractiveSession() {
  wchar_t env[16] = {};
  const DWORD n =
      ::GetEnvironmentVariableW(L"HARE_SETTINGS_NO_ERROR_DIALOG", env, 16);
  if (n > 0 && std::wstring(env, n) == L"1") {
    return false;
  }
  HWINSTA winsta = ::GetProcessWindowStation();
  if (!winsta)
    return true;
  USEROBJECTFLAGS flags = {};
  DWORD needed = 0;
  if (::GetUserObjectInformationW(winsta, UOI_FLAGS, &flags, sizeof(flags),
                                  &needed)) {
    return (flags.dwFlags & WSF_VISIBLE) != 0;
  }
  return true;
}

void ShowRuntimeLoadError(DWORD last_error) {
  if (!IsInteractiveSession())
    return;
  const LANGID lang = get_language_id();
  std::wstring message;
  const wchar_t* title = L"Hare Settings";
  if (lang == MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_SIMPLIFIED)) {
    title = L"\u7D2B\u6BEB\u8BBE\u7F6E";
    message =
        L"\u65E0\u6CD5\u52A0\u8F7D\u8BBE\u7F6E\u754C\u9762\u8FD0\u884C\u65F6\uFF08slint_cpp.dll\uFF09\u3002"
        L"\u8BF7\u786E\u8BA4 slint_cpp.dll \u4E0E\u8FD0\u884C\u5E93\u7248\u672C\u5339\u914D\u4E14\u4F4D\u4E8E\u7A0B\u5E8F\u76EE\u5F55\u4E2D\u3002";
  } else if (lang == MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_TRADITIONAL)) {
    title = L"\u7D2B\u6BEB\u8A2D\u5B9A";
    message =
        L"\u7121\u6CD5\u8F09\u5165\u8A2D\u5B9A\u4ECB\u9762\u57F7\u884C\u6642\uFF08slint_cpp.dll\uFF09\u3002"
        L"\u8ACB\u78BA\u8A8D slint_cpp.dll \u8207\u57F7\u884C\u5EAB\u7248\u672C\u76F8\u7B26\u4E14\u4F4D\u65BC\u7A0B\u5F0F\u76EE\u9304\u4E2D\u3002";
  } else {
    message =
        L"Failed to load the Settings UI runtime (slint_cpp.dll). "
        L"Ensure a compatible slint_cpp.dll and its VC++ runtime DLLs are beside HareDeployer.exe.";
  }
  message += L"\n\nWin32 Error: " + std::to_wstring(last_error);
  ::MessageBoxW(nullptr, message.c_str(), title, MB_ICONERROR | MB_OK);
}

// Pure SEH helper with no C++ objects needing unwinding. Forces resolution of
// every delay-imported symbol from slint_cpp.dll before touching Slint APIs.
bool LoadAllSlintDelayImportsSeh(HRESULT* out_hr, DWORD* out_seh_code) {
  *out_hr = S_OK;
  *out_seh_code = 0;
  __try {
    *out_hr = ::__HrLoadAllImportsForDll("slint_cpp.dll");
    return SUCCEEDED(*out_hr);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    *out_seh_code = GetExceptionCode();
    return false;
  }
}

// Preflight-load slint_cpp.dll from the executable directory AND resolve all
// delay-imported exports BEFORE touching any Slint symbol so missing or
// incompatible DLLs exit 1 cleanly with a localized error message.
bool PreflightLoadSlintRuntime() {
  wchar_t exe_path[MAX_PATH] = {};
  const DWORD len = ::GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
  if (len == 0 || len >= MAX_PATH) {
    ShowRuntimeLoadError(::GetLastError());
    return false;
  }
  const std::filesystem::path dll_path =
      std::filesystem::path(exe_path).parent_path() / L"slint_cpp.dll";
  HMODULE mod = ::LoadLibraryExW(
      dll_path.c_str(), nullptr,
      LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!mod) {
    ShowRuntimeLoadError(::GetLastError());
    return false;
  }
  HRESULT hr = S_OK;
  DWORD seh_code = 0;
  if (!LoadAllSlintDelayImportsSeh(&hr, &seh_code)) {
    const DWORD err_code =
        seh_code != 0 ? seh_code : static_cast<DWORD>(hr);
    ShowRuntimeLoadError(err_code);
    return false;
  }
  return true;
}

class ScopedOleInit {
 public:
  ScopedOleInit() : hr_(::OleInitialize(nullptr)) {}
  ~ScopedOleInit() {
    if (SUCCEEDED(hr_)) {
      ::OleUninitialize();
    }
  }
  bool Succeeded() const { return SUCCEEDED(hr_); }

 private:
  HRESULT hr_ = E_FAIL;
};

std::filesystem::path CurrentExecutablePath() {
  wchar_t buf[MAX_PATH] = {};
  const DWORD len = ::GetModuleFileNameW(nullptr, buf, MAX_PATH);
  if (len == 0 || len >= MAX_PATH)
    return {};
  return std::filesystem::path(buf);
}

std::filesystem::path QueryProcessImagePath(DWORD pid) {
  HANDLE proc = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!proc)
    return {};
  wchar_t buf[MAX_PATH] = {};
  DWORD size = MAX_PATH;
  const BOOL ok = ::QueryFullProcessImageNameW(proc, 0, buf, &size);
  ::CloseHandle(proc);
  if (!ok || size == 0)
    return {};
  return std::filesystem::path(buf, buf + size);
}

HWND FindExistingNativeSettingsWindow(const std::filesystem::path& self_exe) {
  struct SearchCtx {
    const std::filesystem::path* self_exe = nullptr;
    DWORD self_pid = 0;
    HWND found = nullptr;
  } ctx{&self_exe, ::GetCurrentProcessId(), nullptr};

  ::EnumWindows(
      [](HWND hwnd, LPARAM lparam) -> BOOL {
        auto* ctx = reinterpret_cast<SearchCtx*>(lparam);
        if (!::GetPropW(hwnd, kNativeSettingsWindowProp))
          return TRUE;
        DWORD wnd_pid = 0;
        ::GetWindowThreadProcessId(hwnd, &wnd_pid);
        if (wnd_pid == 0 || wnd_pid == ctx->self_pid)
          return TRUE;
        const std::filesystem::path other_exe = QueryProcessImagePath(wnd_pid);
        if (!other_exe.empty() &&
            _wcsicmp(other_exe.c_str(), ctx->self_exe->c_str()) == 0) {
          ctx->found = hwnd;
          return FALSE;
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&ctx));
  return ctx.found;
}

UINT QueryWindowDpi(HWND hwnd) {
  using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
  static const auto get_dpi = reinterpret_cast<GetDpiForWindowFn>(
      ::GetProcAddress(::GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
  if (get_dpi && hwnd && ::IsWindow(hwnd)) {
    const UINT dpi = get_dpi(hwnd);
    if (dpi != 0)
      return dpi;
  }
  HDC screen = ::GetDC(nullptr);
  if (!screen)
    return 96;
  const int dpi = ::GetDeviceCaps(screen, LOGPIXELSX);
  ::ReleaseDC(nullptr, screen);
  return dpi > 0 ? static_cast<UINT>(dpi) : 96;
}

std::wstring Utf8ToWide(const std::string& text) {
  if (text.empty())
    return {};
  const int n = ::MultiByteToWideChar(
      CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  if (n <= 0)
    return {};
  std::wstring out(static_cast<size_t>(n), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        out.data(), n);
  return out;
}

const wchar_t* LocW(SettingsLocale loc,
                    const wchar_t* zh_cn,
                    const wchar_t* zh_tw,
                    const wchar_t* en_us) {
  switch (loc) {
    case SettingsLocale::kZhCn:
      return zh_cn;
    case SettingsLocale::kZhTw:
      return zh_tw;
    case SettingsLocale::kEnUs:
    default:
      return en_us;
  }
}

bool PickFolderDialog(HWND owner,
                      const wchar_t* title,
                      std::filesystem::path* out_path) {
  if (!out_path)
    return false;
  out_path->clear();
  ComPtr<IFileOpenDialog> dlg;
  if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(dlg.ReleaseAndGetAddressOf())))) {
    return false;
  }
  dlg->SetTitle(title ? title : L"Select Folder");
  DWORD opts = 0;
  if (SUCCEEDED(dlg->GetOptions(&opts))) {
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM |
                    FOS_PATHMUSTEXIST | FOS_NODEREFERENCELINKS);
  }
  if (FAILED(dlg->Show(owner)))
    return false;
  ComPtr<IShellItem> item;
  if (FAILED(dlg->GetResult(item.ReleaseAndGetAddressOf())) || !item)
    return false;
  PWSTR path = nullptr;
  if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || !path)
    return false;
  *out_path = std::filesystem::path(path);
  ::CoTaskMemFree(path);
  return !out_path->empty();
}

bool PickOpenFileDialog(HWND owner,
                        const wchar_t* title,
                        const COMDLG_FILTERSPEC* specs,
                        UINT spec_count,
                        const wchar_t* default_ext,
                        std::filesystem::path* out_path) {
  if (!out_path)
    return false;
  out_path->clear();
  ComPtr<IFileOpenDialog> dlg;
  if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(dlg.ReleaseAndGetAddressOf())))) {
    return false;
  }
  if (title && *title != L'\0') {
    dlg->SetTitle(title);
  }
  DWORD opts = 0;
  if (SUCCEEDED(dlg->GetOptions(&opts))) {
    dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST |
                    FOS_PATHMUSTEXIST | FOS_NODEREFERENCELINKS);
  }
  if (specs && spec_count > 0) {
    dlg->SetFileTypes(spec_count, specs);
    dlg->SetFileTypeIndex(1);
  }
  if (default_ext && *default_ext != L'\0') {
    dlg->SetDefaultExtension(default_ext);
  }
  if (FAILED(dlg->Show(owner)))
    return false;
  ComPtr<IShellItem> item;
  if (FAILED(dlg->GetResult(item.ReleaseAndGetAddressOf())) || !item)
    return false;
  PWSTR path = nullptr;
  if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || !path)
    return false;
  *out_path = std::filesystem::path(path);
  ::CoTaskMemFree(path);
  return !out_path->empty();
}

bool PickSaveTextFileDialog(HWND owner,
                            SettingsLocale loc,
                            const std::wstring& default_name,
                            std::filesystem::path* out_path) {
  if (!out_path)
    return false;
  out_path->clear();
  ComPtr<IFileSaveDialog> dlg;
  if (FAILED(::CoCreateInstance(CLSID_FileSaveDialog, nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(dlg.ReleaseAndGetAddressOf())))) {
    return false;
  }
  dlg->SetTitle(LocW(loc, L"\u5BFC\u51FA\u7528\u6237\u8BCD\u5178\u6587\u672C",
                     L"\u532F\u51FA\u4F7F\u7528\u8005\u8A5E\u5178\u6587\u5B57",
                     L"Export User Dictionary Text"));
  DWORD opts = 0;
  if (SUCCEEDED(dlg->GetOptions(&opts))) {
    dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_OVERWRITEPROMPT |
                    FOS_PATHMUSTEXIST | FOS_NODEREFERENCELINKS);
  }
  const COMDLG_FILTERSPEC kSpecs[] = {
      {LocW(loc, L"\u6587\u672C\u6587\u4EF6 (*.txt)",
            L"\u6587\u5B57\u6A94\u6848 (*.txt)", L"Text Documents (*.txt)"),
       L"*.txt"},
      {LocW(loc, L"\u6240\u6709\u6587\u4EF6 (*.*)",
            L"\u6240\u6709\u6A94\u6848 (*.*)", L"All Files (*.*)"),
       L"*.*"},
  };
  dlg->SetFileTypes(_countof(kSpecs), kSpecs);
  dlg->SetFileTypeIndex(1);
  dlg->SetDefaultExtension(L"txt");
  if (!default_name.empty()) {
    dlg->SetFileName(default_name.c_str());
  }
  if (FAILED(dlg->Show(owner)))
    return false;
  ComPtr<IShellItem> item;
  if (FAILED(dlg->GetResult(item.ReleaseAndGetAddressOf())) || !item)
    return false;
  PWSTR path = nullptr;
  if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || !path)
    return false;
  *out_path = std::filesystem::path(path);
  ::CoTaskMemFree(path);
  return !out_path->empty();
}

void RevealPathInExplorer(const std::filesystem::path& path) {
  if (path.empty())
    return;
  PIDLIST_ABSOLUTE pidl = ::ILCreateFromPathW(path.c_str());
  if (pidl) {
    ::SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
    ::ILFree(pidl);
    return;
  }
  const std::wstring arg = L"/select,\"" + path.wstring() + L"\"";
  ::ShellExecuteW(nullptr, L"open", L"explorer.exe", arg.c_str(), nullptr,
                  SW_SHOWNORMAL);
}

void CopyTextToClipboard(HWND owner, const std::string& utf8_text) {
  const std::wstring wide = Utf8ToWide(utf8_text);
  if (wide.empty())
    return;
  if (!::OpenClipboard(owner))
    return;
  ::EmptyClipboard();
  const size_t bytes = (wide.size() + 1u) * sizeof(wchar_t);
  HGLOBAL mem = ::GlobalAlloc(GMEM_MOVEABLE, bytes);
  if (mem) {
    void* ptr = ::GlobalLock(mem);
    if (ptr) {
      std::memcpy(ptr, wide.c_str(), bytes);
      ::GlobalUnlock(mem);
      ::SetClipboardData(CF_UNICODETEXT, mem);
    } else {
      ::GlobalFree(mem);
    }
  }
  ::CloseClipboard();
}

void CenterAndSizeWindow(HWND hwnd, UINT dpi) {
  HMONITOR mon = ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi = {sizeof(mi)};
  RECT work = {0, 0, 1280, 720};
  if (::GetMonitorInfoW(mon, &mi)) {
    work = mi.rcWork;
  } else {
    ::SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
  }
  const int target_w =
      (std::min)(::MulDiv(kInitialWidthDip, static_cast<int>(dpi), 96),
                 static_cast<int>(work.right - work.left));
  const int target_h =
      (std::min)(::MulDiv(kInitialHeightDip, static_cast<int>(dpi), 96),
                 static_cast<int>(work.bottom - work.top));
  const int left = work.left + ((work.right - work.left) - target_w) / 2;
  const int top = work.top + ((work.bottom - work.top) - target_h) / 2;
  ::SetWindowPos(hwnd, nullptr, left, top, target_w, target_h,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

void RevealWindowWithHiddenRecovery(HWND hwnd) {
  ::ShowWindow(hwnd, SW_SHOWNORMAL);
  if (!::IsWindowVisible(hwnd)) {
    ::ShowWindow(hwnd, SW_SHOWNORMAL);
  }
  ::SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
  ::BringWindowToTop(hwnd);
  ::SetForegroundWindow(hwnd);
  if (::GetForegroundWindow() != hwnd) {
    FLASHWINFO fwi = {sizeof(fwi)};
    fwi.hwnd = hwnd;
    fwi.dwFlags = FLASHW_TRAY | FLASHW_TIMERNOFG;
    fwi.uCount = 3;
    fwi.dwTimeout = 0;
    ::FlashWindowEx(&fwi);
  }
  ::UpdateWindow(hwnd);
}

struct NativeShellState {
  std::atomic<bool> alive{true};
  std::optional<slint::ComponentHandle<SettingsApp>> ui;
  std::unique_ptr<SettingsSession> session;
  std::unique_ptr<SettingsBindings> bindings;
  SettingsAppearance appearance;
  SettingsLocale locale = SettingsLocale::kZhCn;
  HWND hwnd = nullptr;
  UINT dpi = 96;
  bool ole_succeeded = false;
  bool drop_registered = false;
  bool subclass_installed = false;
  bool torn_down = false;
  bool reveal_started = false;
  bool ready_published = false;
  bool initial_cloud_load_dispatched = false;
  bool drag_active = false;
  std::filesystem::path drag_preview_path;
  std::filesystem::path last_dropped_path;
  int hwnd_wait_attempts = 0;
  int visibility_recovery_attempts = 0;
  slint::Timer hwnd_wait_timer;
  slint::Timer visibility_recovery_timer;
  ComPtr<SettingsDropTarget> drop_target;

  void ApplyThemeToWindowAndUi() {
    if (ui.has_value()) {
      (*ui)->invoke_sync_color_scheme(appearance.dark);
      auto& theme = (*ui)->global<Theme>();
      theme.set_high_contrast(appearance.high_contrast);
      if (appearance.high_contrast) {
        auto to_color = [](COLORREF c) {
          return slint::Color::from_rgb_uint8(GetRValue(c), GetGValue(c),
                                              GetBValue(c));
        };
        theme.set_hc_window(to_color(::GetSysColor(COLOR_WINDOW)));
        theme.set_hc_window_text(to_color(::GetSysColor(COLOR_WINDOWTEXT)));
        theme.set_hc_highlight(to_color(::GetSysColor(COLOR_HIGHLIGHT)));
        theme.set_hc_highlight_text(
            to_color(::GetSysColor(COLOR_HIGHLIGHTTEXT)));
        theme.set_hc_gray_text(to_color(::GetSysColor(COLOR_GRAYTEXT)));
      }
    }
    if (hwnd && ::IsWindow(hwnd)) {
      ApplySettingsWindowTheme(hwnd, appearance);
      ::InvalidateRect(hwnd, nullptr, TRUE);
    }
    if (bindings) {
      bindings->RefreshCheckerboardTheme();
    }
  }

  void DispatchInitialCloudLoad() {
    if (torn_down || initial_cloud_load_dispatched)
      return;
    initial_cloud_load_dispatched = true;
    if (bindings) {
      bindings->StartInitialCloudLoad();
    }
  }

  void OnWindowPainted(HWND painted_hwnd,
                       const std::weak_ptr<NativeShellState>& weak_self) {
    if (torn_down || ready_published || !reveal_started)
      return;
    if (!painted_hwnd || painted_hwnd != hwnd || !::IsWindow(painted_hwnd))
      return;
    if (!::IsWindowVisible(painted_hwnd) || ::IsIconic(painted_hwnd))
      return;
    RECT rc = {};
    if (!::GetClientRect(painted_hwnd, &rc) || rc.right <= rc.left ||
        rc.bottom <= rc.top) {
      return;
    }
    if (::SetPropW(painted_hwnd, kNativeSettingsReadyProp,
                   reinterpret_cast<HANDLE>(static_cast<uintptr_t>(1))) ==
        FALSE) {
      return;
    }
    ready_published = true;
    visibility_recovery_timer.stop();
    slint::invoke_from_event_loop([weak_self]() {
      if (auto self = weak_self.lock()) {
        self->DispatchInitialCloudLoad();
      }
    });
  }

  void ScheduleVisibilityRecovery(
      const std::weak_ptr<NativeShellState>& weak_self) {
    if (torn_down || ready_published || visibility_recovery_attempts >= 20)
      return;
    visibility_recovery_timer.start(
        slint::TimerMode::SingleShot, std::chrono::milliseconds(50),
        [weak_self]() {
          auto self = weak_self.lock();
          if (!self || self->torn_down || self->ready_published)
            return;
          ++self->visibility_recovery_attempts;
          if (self->hwnd && ::IsWindow(self->hwnd)) {
            if (!::IsWindowVisible(self->hwnd)) {
              RevealWindowWithHiddenRecovery(self->hwnd);
            }
            if (self->ui.has_value()) {
              (*self->ui)->window().request_redraw();
            }
            ::InvalidateRect(self->hwnd, nullptr, FALSE);
            ::UpdateWindow(self->hwnd);
          }
          self->ScheduleVisibilityRecovery(weak_self);
        });
  }

  void AttachAndReveal(const std::weak_ptr<NativeShellState>& weak_self) {
    if (torn_down || !ui.has_value())
      return;
    HWND candidate = (*ui)->window().win32_hwnd();
    if (!candidate || !::IsWindow(candidate)) {
      if (++hwnd_wait_attempts < 50) {
        hwnd_wait_timer.start(
            slint::TimerMode::SingleShot, std::chrono::milliseconds(10),
            [weak_self]() {
              if (auto self = weak_self.lock()) {
                self->AttachAndReveal(weak_self);
              }
            });
      } else {
        FinishAndQuit();
      }
      return;
    }

    hwnd = candidate;
    dpi = QueryWindowDpi(hwnd);

    HICON icon_big = static_cast<HICON>(::LoadImageW(
        ::GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_WEASELDEPLOYER),
        IMAGE_ICON, ::GetSystemMetrics(SM_CXICON),
        ::GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
    HICON icon_small = static_cast<HICON>(::LoadImageW(
        ::GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_WEASELDEPLOYER),
        IMAGE_ICON, ::GetSystemMetrics(SM_CXSMICON),
        ::GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
    if (icon_big) {
      ::SendMessageW(hwnd, WM_SETICON, ICON_BIG,
                     reinterpret_cast<LPARAM>(icon_big));
    }
    if (icon_small) {
      ::SendMessageW(hwnd, WM_SETICON, ICON_SMALL,
                     reinterpret_cast<LPARAM>(icon_small));
    }

    CenterAndSizeWindow(hwnd, dpi);
    subclass_installed =
        ::SetWindowSubclass(hwnd, SubclassProc, kSettingsSubclassId,
                            reinterpret_cast<DWORD_PTR>(this)) != FALSE;
    ApplyThemeToWindowAndUi();
    ::SetPropW(hwnd, kNativeSettingsWindowProp,
               reinterpret_cast<HANDLE>(static_cast<uintptr_t>(1)));

    if (ole_succeeded) {
      ::RevokeDragDrop(hwnd);
      SettingsDropCallbacks drop_cbs;
      drop_cbs.is_drop_eligible = [weak_self]() -> bool {
        auto self = weak_self.lock();
        if (!self || self->torn_down || !self->session || !self->bindings)
          return false;
        const SettingsRoute route = self->session->CurrentRoute();
        const bool in_catalog =
            route.section == SettingsSection::kAppearance &&
            route.subview == SettingsSubview::kAppearanceSkinsCatalog;
        const bool in_editable_editor =
            route.section == SettingsSection::kAppearance &&
            route.subview == SettingsSubview::kAppearanceSkinEditor &&
            !self->session->Skins().State().shared_readonly;
        return (in_catalog || in_editable_editor) &&
               !self->session->IsBusy() &&
               !self->session->OperationState().close_modal_open;
      };
      drop_cbs.on_drag_state_changed =
          [weak_self](bool active, const std::filesystem::path& path) {
            if (auto self = weak_self.lock()) {
              self->drag_active = active;
              self->drag_preview_path = path;
              if (self->bindings) {
                self->bindings->HandleDropHoverChanged(active, path);
              }
            }
          };
      drop_cbs.on_file_dropped =
          [weak_self](const std::filesystem::path& path) {
            if (auto self = weak_self.lock()) {
              self->last_dropped_path = path;
              if (self->bindings) {
                self->bindings->HandleExternalFileDropped(path);
              }
            }
          };
      drop_target.Attach(new SettingsDropTarget(std::move(drop_cbs)));
      const HRESULT drop_hr = ::RegisterDragDrop(hwnd, drop_target.Get());
      drop_registered = SUCCEEDED(drop_hr);
      if (drop_registered) {
        ::SetPropW(hwnd, kNativeSettingsDropTargetProp,
                   reinterpret_cast<HANDLE>(static_cast<uintptr_t>(1)));
      }
    }

    reveal_started = true;
    (*ui)->show();
    RevealWindowWithHiddenRecovery(hwnd);
    (*ui)->window().request_redraw();
    ::InvalidateRect(hwnd, nullptr, FALSE);
    ::UpdateWindow(hwnd);
    if (!ready_published) {
      ScheduleVisibilityRecovery(weak_self);
    }
  }

  void TeardownWin32() {
    if (torn_down)
      return;
    torn_down = true;
    alive.store(false);
    hwnd_wait_timer.stop();
    visibility_recovery_timer.stop();
    if (bindings) {
      bindings->WipeAllUiSecrets();
    }
    if (hwnd && ::IsWindow(hwnd)) {
      if (drop_registered) {
        ::RevokeDragDrop(hwnd);
        drop_registered = false;
      }
      ::RemovePropW(hwnd, kNativeSettingsDropTargetProp);
      ::RemovePropW(hwnd, kNativeSettingsReadyProp);
      ::RemovePropW(hwnd, kNativeSettingsWindowProp);
      if (subclass_installed) {
        ::RemoveWindowSubclass(hwnd, SubclassProc, kSettingsSubclassId);
        subclass_installed = false;
      }
    }
    drop_target.Reset();
    hwnd = nullptr;
  }

  void FinishAndQuit() {
    if (bindings) {
      bindings->CancelActiveShortcutCapture();
    }
    TeardownWin32();
    if (session) {
      session->Shutdown();
    }
    slint::quit_event_loop();
  }

  // Raw pointer owned strictly for the lifetime of the window subclass, which
  // is removed in TeardownWin32() and WM_NCDESTROY before RunNativeSettingsSession
  // releases its shared_ptr<NativeShellState>.
  std::weak_ptr<NativeShellState> weak_self;

  static LRESULT CALLBACK SubclassProc(HWND hwnd,
                                       UINT msg,
                                       WPARAM wparam,
                                       LPARAM lparam,
                                       UINT_PTR /*id*/,
                                       DWORD_PTR ref_data) {
    auto* state = reinterpret_cast<NativeShellState*>(ref_data);
    if (!state) {
      return ::DefSubclassProc(hwnd, msg, wparam, lparam);
    }
    switch (msg) {
      case WM_ERASEBKGND: {
        RECT rc = {};
        if (::GetClientRect(hwnd, &rc)) {
          HBRUSH brush = ::CreateSolidBrush(state->appearance.background);
          if (brush) {
            ::FillRect(reinterpret_cast<HDC>(wparam), &rc, brush);
            ::DeleteObject(brush);
            return 1;
          }
        }
        break;
      }
      case WM_PAINT: {
        const LRESULT res = ::DefSubclassProc(hwnd, msg, wparam, lparam);
        state->OnWindowPainted(hwnd, state->weak_self);
        return res;
      }
      case WM_SETTINGCHANGE: {
        state->appearance = ReadSettingsAppearance();
        state->ApplyThemeToWindowAndUi();
        break;
      }
      case WM_DPICHANGED: {
        const UINT new_dpi = HIWORD(wparam);
        if (new_dpi >= 48 && new_dpi <= 960) {
          state->dpi = new_dpi;
          slint::invoke_from_event_loop([ws = state->weak_self, new_dpi]() {
            if (auto self = ws.lock(); self && !self->torn_down && self->bindings) {
              self->bindings->HandleDpiChanged(new_dpi);
            }
          });
        }
        break;
      }
      case WM_FONTCHANGE: {
        slint::invoke_from_event_loop([ws = state->weak_self]() {
          if (auto self = ws.lock(); self && !self->torn_down && self->session) {
            self->session->Appearance().InvalidateFontCatalog();
          }
        });
        break;
      }
      case WM_SIZE: {
        const bool minimized = (wparam == SIZE_MINIMIZED);
        if (minimized) {
          slint::invoke_from_event_loop([ws = state->weak_self]() {
            if (auto self = ws.lock(); self && !self->torn_down && self->bindings) {
              self->bindings->HandleWindowVisibilityChanged(false);
            }
          });
        } else if (wparam == SIZE_RESTORED || wparam == SIZE_MAXIMIZED) {
          slint::invoke_from_event_loop([ws = state->weak_self]() {
            if (auto self = ws.lock(); self && !self->torn_down && self->bindings) {
              self->bindings->HandleWindowVisibilityChanged(true);
            }
          });
        }
        break;
      }
      case WM_ACTIVATE: {
        if (LOWORD(wparam) == WA_INACTIVE) {
          slint::invoke_from_event_loop([ws = state->weak_self]() {
            if (auto self = ws.lock(); self && !self->torn_down && self->bindings) {
              self->bindings->CancelActiveShortcutCapture();
            }
          });
        }
        break;
      }
      case WM_KILLFOCUS: {
        const HWND next_focus = reinterpret_cast<HWND>(wparam);
        if (!next_focus || !::IsChild(hwnd, next_focus)) {
          slint::invoke_from_event_loop([ws = state->weak_self]() {
            if (auto self = ws.lock(); self && !self->torn_down && self->bindings) {
              self->bindings->CancelActiveShortcutCapture();
            }
          });
        }
        break;
      }
      case WM_SHOWWINDOW: {
        const bool visible = (wparam != FALSE);
        slint::invoke_from_event_loop([ws = state->weak_self, visible]() {
          if (auto self = ws.lock(); self && !self->torn_down && self->bindings) {
            self->bindings->HandleWindowVisibilityChanged(visible);
          }
        });
        break;
      }
      case WM_NCDESTROY: {
        state->subclass_installed = false;
        ::RemoveWindowSubclass(hwnd, SubclassProc, kSettingsSubclassId);
        break;
      }
      default:
        break;
    }
    return ::DefSubclassProc(hwnd, msg, wparam, lparam);
  }
};

int RunNativeSettingsSession() {
  ScopedOleInit ole;

  auto state = std::make_shared<NativeShellState>();
  std::weak_ptr<NativeShellState> weak_state = state;
  state->weak_self = weak_state;
  state->ole_succeeded = ole.Succeeded();
  state->locale = DetectSettingsLocale();
  state->appearance = ReadSettingsAppearance();
  state->ui.emplace(SettingsApp::create());
  state->ApplyThemeToWindowAndUi();

  const UserDirectoryResolution bound_user_dir = ResolveHareUserDirectory();
  SettingsSessionCallbacks session_cbs;
  session_cbs.on_route_changed = [weak_state](const SettingsRoute& route) {
    if (auto self = weak_state.lock(); self && self->bindings)
      self->bindings->HandleRouteChanged(route);
  };
  session_cbs.on_cloud_changed = [weak_state](const CloudSnapshot& snap) {
    if (auto self = weak_state.lock(); self && self->bindings)
      self->bindings->HandleCloudChanged(snap);
  };
  session_cbs.on_dict_changed = [weak_state](const DictionarySnapshot& snap) {
    if (auto self = weak_state.lock(); self && self->bindings)
      self->bindings->HandleDictionaryChanged(snap);
  };
  session_cbs.on_schemas_changed = [weak_state](const SchemasViewState& st) {
    if (auto self = weak_state.lock(); self && self->bindings)
      self->bindings->HandleSchemasChanged(st);
  };
  session_cbs.on_plugins_changed = [weak_state](const PluginsViewState& st) {
    if (auto self = weak_state.lock(); self && self->bindings)
      self->bindings->HandlePluginsChanged(st);
  };
  session_cbs.on_shortcuts_changed =
      [weak_state](const ShortcutsViewState& st) {
        if (auto self = weak_state.lock(); self && self->bindings)
          self->bindings->HandleShortcutsChanged(st);
      };
  session_cbs.on_appearance_changed =
      [weak_state](const AppearanceViewState& st) {
        if (auto self = weak_state.lock(); self && self->bindings)
          self->bindings->HandleAppearanceChanged(st);
      };
  session_cbs.on_skins_changed = [weak_state](const SkinsViewState& st) {
    if (auto self = weak_state.lock(); self && self->bindings)
      self->bindings->HandleSkinsChanged(st);
  };
  session_cbs.on_skin_preview_frame_updated =
      [weak_state](const SkinsViewState& st) {
        if (auto self = weak_state.lock(); self && self->bindings)
          self->bindings->HandleSkinPreviewFrameUpdated(st);
      };
  session_cbs.on_general_changed = [weak_state](const GeneralViewState& st) {
    if (auto self = weak_state.lock(); self && self->bindings)
      self->bindings->HandleGeneralChanged(st);
  };
  session_cbs.on_import_changed = [weak_state](const ImportViewState& st) {
    if (auto self = weak_state.lock(); self && self->bindings)
      self->bindings->HandleImportChanged(st);
  };
  session_cbs.resolve_weasel_source_dir = []() {
    return ResolveWeaselImportSource();
  };
  session_cbs.get_window_dpi = [weak_state]() -> UINT {
    if (auto self = weak_state.lock())
      return self->dpi;
    return 96;
  };
  session_cbs.get_work_area = [weak_state]() -> RECT {
    RECT work = {0, 0, 1920, 1080};
    if (auto self = weak_state.lock(); self && self->hwnd && ::IsWindow(self->hwnd)) {
      HMONITOR mon = ::MonitorFromWindow(self->hwnd, MONITOR_DEFAULTTONEAREST);
      MONITORINFO mi = {sizeof(mi)};
      if (::GetMonitorInfoW(mon, &mi))
        return mi.rcWork;
    }
    ::SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    return work;
  };
  session_cbs.resolve_live_user_dir = []() {
    return ResolveHareUserDirectory();
  };
  session_cbs.shared_dir = WeaselSharedDataPath();
  session_cbs.open_directory = [weak_state, bound_user_dir](
                                   const std::string& dir_key,
                                   std::string* out_diag) -> bool {
    std::filesystem::path target_dir;
    if (dir_key == "user") {
      target_dir = bound_user_dir.path;
    } else if (dir_key == "program") {
      target_dir = WeaselSharedDataPath().parent_path();
      if (target_dir.empty()) {
        const std::filesystem::path exe = CurrentExecutablePath();
        if (!exe.empty()) {
          target_dir = exe.parent_path();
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
    HWND owner = nullptr;
    if (auto self = weak_state.lock()) {
      owner = self->hwnd;
    }
    const HINSTANCE rc = ::ShellExecuteW(owner, L"explore", target_dir.c_str(),
                                         nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(rc) <= 32) {
      if (out_diag)
        *out_diag = "shell_execute_failed";
      return false;
    }
    return true;
  };
  session_cbs.on_dirty_changed =
      [weak_state](const std::set<SettingsSection>& dirty) {
        if (auto self = weak_state.lock(); self && self->bindings)
          self->bindings->HandleDirtyChanged(dirty);
      };
  session_cbs.on_operation_changed =
      [weak_state](const SessionOperationState& op) {
        if (auto self = weak_state.lock(); self && self->bindings)
          self->bindings->HandleOperationChanged(op);
      };
  session_cbs.on_ready_to_close = [weak_state]() {
    if (auto self = weak_state.lock())
      self->FinishAndQuit();
  };

  state->session = std::make_unique<SettingsSession>(
      bound_user_dir,
      MakeProductionSettingsRimeOps(bound_user_dir),
      [bound_user_dir](SettingsRime* rime) {
        return MakeProductionCloudSettingsOps(bound_user_dir, rime);
      },
      std::move(session_cbs));

  SettingsPlatformCallbacks platform_cbs;
  platform_cbs.pick_local_sync_folder =
      [weak_state](std::filesystem::path* out_path) {
        auto self = weak_state.lock();
        if (!self)
          return false;
        const wchar_t* title =
            LocW(self->locale, L"\u9009\u62E9\u672C\u5730\u540C\u6B65\u76EE\u5F55",
                 L"\u9078\u64C7\u672C\u6A5F\u540C\u6B65\u76EE\u9304",
                 L"Select Local Sync Folder");
        return PickFolderDialog(self->hwnd, title, out_path);
      };
  platform_cbs.pick_import_folder =
      [weak_state](std::filesystem::path* out_path) {
        auto self = weak_state.lock();
        if (!self)
          return false;
        const wchar_t* title =
            LocW(self->locale,
                 L"\u9009\u62E9\u8981\u5BFC\u5165\u7684 Rime \u76EE\u5F55",
                 L"\u9078\u64C7\u8981\u532F\u5165\u7684 Rime \u76EE\u9304",
                 L"Select Rime Folder to Import");
        return PickFolderDialog(self->hwnd, title, out_path);
      };
  platform_cbs.pick_restore_snapshot =
      [weak_state](std::filesystem::path* out_path) {
        auto self = weak_state.lock();
        if (!self)
          return false;
        const SettingsLocale loc = self->locale;
        const COMDLG_FILTERSPEC kSpecs[] = {
            {LocW(loc,
                  L"\u7528\u6237\u8BCD\u5178\u5FEB\u7167 (*.userdb.txt)",
                  L"\u4F7F\u7528\u8005\u8A5E\u5178\u5FEB\u7167 (*.userdb.txt)",
                  L"User Dictionary Snapshot (*.userdb.txt)"),
             L"*.userdb.txt"},
            {LocW(loc,
                  L"\u65E7\u7248\u5FEB\u7167 (*.userdb.kct.snapshot)",
                  L"\u820A\u7248\u5FEB\u7167 (*.userdb.kct.snapshot)",
                  L"Legacy Snapshot (*.userdb.kct.snapshot)"),
             L"*.userdb.kct.snapshot"},
            {LocW(loc, L"\u6240\u6709\u6587\u4EF6 (*.*)",
                  L"\u6240\u6709\u6A94\u6848 (*.*)", L"All Files (*.*)"),
             L"*.*"},
        };
        const wchar_t* title =
            LocW(loc,
                 L"\u9009\u62E9\u8981\u6062\u590D\u7684\u7528\u6237\u8BCD\u5178\u5FEB\u7167",
                 L"\u9078\u64C7\u8981\u9084\u539F\u7684\u4F7F\u7528\u8005\u8A5E\u5178\u5FEB\u7167",
                 L"Select User Dictionary Snapshot");
        return PickOpenFileDialog(self->hwnd, title, kSpecs, _countof(kSpecs),
                                  L"snapshot", out_path);
      };
  platform_cbs.pick_export_text = [weak_state](const std::string& dict_name,
                                               std::filesystem::path* out_path) {
    auto self = weak_state.lock();
    if (!self)
      return false;
    std::wstring default_name = Utf8ToWide(dict_name);
    if (!default_name.empty())
      default_name += L"_export.txt";
    return PickSaveTextFileDialog(self->hwnd, self->locale, default_name,
                                  out_path);
  };
  platform_cbs.pick_import_text =
      [weak_state](std::filesystem::path* out_path) {
        auto self = weak_state.lock();
        if (!self)
          return false;
        const SettingsLocale loc = self->locale;
        const COMDLG_FILTERSPEC kSpecs[] = {
            {LocW(loc, L"\u6587\u672C\u6587\u4EF6 (*.txt)",
                  L"\u6587\u5B57\u6A94\u6848 (*.txt)",
                  L"Text Documents (*.txt)"),
             L"*.txt"},
            {LocW(loc, L"\u6240\u6709\u6587\u4EF6 (*.*)",
                  L"\u6240\u6709\u6A94\u6848 (*.*)", L"All Files (*.*)"),
             L"*.*"},
        };
        const wchar_t* title =
            LocW(loc,
                 L"\u9009\u62E9\u8981\u5BFC\u5165\u7684\u8BCD\u6761\u6587\u672C\u6587\u4EF6",
                 L"\u9078\u64C7\u8981\u532F\u5165\u7684\u8A5E\u689D\u6587\u5B57\u6A94\u6848",
                 L"Select Text File to Import");
        return PickOpenFileDialog(self->hwnd, title, kSpecs, _countof(kSpecs),
                                  L"txt", out_path);
      };
  platform_cbs.pick_skin_import_file =
      [weak_state](bool allow_ssf, std::filesystem::path* out_path) {
        auto self = weak_state.lock();
        if (!self)
          return false;
        const SettingsLocale loc = self->locale;
        if (allow_ssf) {
          const COMDLG_FILTERSPEC kSpecs[] = {
              {LocW(loc,
                    L"\u76AE\u80A4\u4E0E\u56FE\u7247 (*.ssf;*.png;*.apng;*.jpg;*.jpeg;*.bmp)",
                    L"\u76AE\u819A\u8207\u5716\u7247 (*.ssf;*.png;*.apng;*.jpg;*.jpeg;*.bmp)",
                    L"Skin & Images (*.ssf;*.png;*.apng;*.jpg;*.jpeg;*.bmp)"),
               L"*.ssf;*.png;*.apng;*.jpg;*.jpeg;*.bmp"},
              {LocW(loc,
                    L"\u641C\u72D7\u76AE\u80A4\u5305 (*.ssf)",
                    L"\u641C\u72D7\u76AE\u819A\u5305 (*.ssf)",
                    L"Sogou Skin Archive (*.ssf)"),
               L"*.ssf"},
              {LocW(loc,
                    L"\u56FE\u7247\u6587\u4EF6 (*.png;*.apng;*.jpg;*.jpeg;*.bmp)",
                    L"\u5716\u7247\u6A94\u6848 (*.png;*.apng;*.jpg;*.jpeg;*.bmp)",
                    L"Images (*.png;*.apng;*.jpg;*.jpeg;*.bmp)"),
               L"*.png;*.apng;*.jpg;*.jpeg;*.bmp"},
              {LocW(loc, L"\u6240\u6709\u6587\u4EF6 (*.*)",
                    L"\u6240\u6709\u6A94\u6848 (*.*)", L"All Files (*.*)"),
               L"*.*"},
          };
          const wchar_t* title =
              LocW(loc, L"\u5BFC\u5165\u76AE\u80A4\u6216\u56FE\u7247",
                   L"\u532F\u5165\u76AE\u819A\u6216\u5716\u7247",
                   L"Import Skin or Image");
          return PickOpenFileDialog(self->hwnd, title, kSpecs, _countof(kSpecs),
                                    L"ssf", out_path);
        }
        const COMDLG_FILTERSPEC kImgSpecs[] = {
            {LocW(loc,
                  L"\u56FE\u7247\u6587\u4EF6 (*.png;*.apng;*.jpg;*.jpeg;*.bmp)",
                  L"\u5716\u7247\u6A94\u6848 (*.png;*.apng;*.jpg;*.jpeg;*.bmp)",
                  L"Images (*.png;*.apng;*.jpg;*.jpeg;*.bmp)"),
             L"*.png;*.apng;*.jpg;*.jpeg;*.bmp"},
            {LocW(loc, L"\u6240\u6709\u6587\u4EF6 (*.*)",
                  L"\u6240\u6709\u6A94\u6848 (*.*)", L"All Files (*.*)"),
             L"*.*"},
        };
        const wchar_t* title =
            LocW(loc, L"\u5BFC\u5165\u76AE\u80A4\u56FE\u7247\u7D20\u6750",
                 L"\u532F\u5165\u76AE\u819A\u5716\u7247\u7D20\u6750",
                 L"Import Skin Image Asset");
        return PickOpenFileDialog(self->hwnd, title, kImgSpecs,
                                  _countof(kImgSpecs), L"png", out_path);
      };
  platform_cbs.reveal_in_explorer = [](const std::filesystem::path& path) {
    RevealPathInExplorer(path);
  };
  platform_cbs.copy_to_clipboard = [weak_state](const std::string& text) {
    if (auto self = weak_state.lock()) {
      CopyTextToClipboard(self->hwnd, text);
    }
  };
  platform_cbs.final_close_ready = [weak_state]() {
    if (auto self = weak_state.lock())
      self->FinishAndQuit();
  };

  state->bindings = std::make_unique<SettingsBindings>(
      *state->ui, state->session.get(), state->locale, std::move(platform_cbs));
  state->bindings->Attach();

  // Start worker without synchronous Cloud Sync disk/DPAPI I/O; initial load
  // dispatches asynchronously on the worker right after verified first paint.
  if (!state->session->Start(
          [weak_state]() -> bool {
            auto self = weak_state.lock();
            if (!self || !self->alive.load())
              return false;
            slint::invoke_from_event_loop([weak_state]() {
              if (auto inner = weak_state.lock();
                  inner && inner->alive.load() && inner->bindings) {
                inner->bindings->DrainAndSyncTimer();
              }
            });
            return true;
          },
          /*auto_load_cloud=*/false)) {
    state->bindings.reset();
    state->session.reset();
    state->ui.reset();
    return 1;
  }

  (*state->ui)->window().on_close_requested([weak_state]() {
    auto self = weak_state.lock();
    if (!self || !self->session) {
      if (self)
        self->FinishAndQuit();
      return slint::CloseRequestResponse::HideWindow;
    }
    const CloseDecision decision = self->session->RequestClose();
    if (decision == CloseDecision::kAllowImmediate) {
      self->FinishAndQuit();
      return slint::CloseRequestResponse::HideWindow;
    }
    return slint::CloseRequestResponse::KeepWindowShown;
  });

  slint::invoke_from_event_loop([weak_state]() {
    if (auto self = weak_state.lock()) {
      self->AttachAndReveal(weak_state);
    }
  });

  slint::run_event_loop(slint::EventLoopMode::RunUntilQuit);

  const bool failed_hwnd =
      (!state->ready_published && state->hwnd == nullptr);
  state->TeardownWin32();
  state->bindings.reset();
  state->session.reset();
  weasel::ResetPreviewGraphicsResources();
  state->ui.reset();
  return failed_hwnd ? 1 : 0;
}

}  // namespace

int ShowNativeSettingsPanel() {
  if (!PreflightLoadSlintRuntime()) {
    return 1;
  }
  return RunNativeSettingsSession();
}

bool TryActivateExistingNativeSettingsWindow() {
  const std::filesystem::path self_exe = CurrentExecutablePath();
  if (self_exe.empty())
    return false;
  for (int attempt = 0; attempt < 30; ++attempt) {
    HWND existing = FindExistingNativeSettingsWindow(self_exe);
    if (existing && ::IsWindow(existing)) {
      if (::IsIconic(existing)) {
        ::ShowWindow(existing, SW_RESTORE);
      }
      ::SetForegroundWindow(existing);
      return true;
    }
    ::Sleep(100);
  }
  return false;
}

}  // namespace hare
