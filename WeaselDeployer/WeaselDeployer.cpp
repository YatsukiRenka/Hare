// WeaselDeployer.cpp : Defines the entry point for the application.
//
#include "stdafx.h"
#include <HareUserDirectory.h>
#include <WeaselUtility.h>
#include <fstream>
#include <vector>
#include "WeaselDeployer.h"
#include "Configurator.h"
#include "CloudSync.h"
#include "SettingsHandoff.h"
#include "SettingsPanel.h"
#include <ShellScalingApi.h>

CAppModule _Module;

static int Run(int argc,
               wchar_t* argv[],
               hare::SettingsExitAction* out_exit_action);

static bool IsOption(const std::wstring& value, const wchar_t* option) {
  return _wcsicmp(value.c_str(), option) == 0;
}

static int ShowHelp() {
  WCHAR msg[2048] = {0};
  if (LoadString(GetModuleHandle(NULL), IDS_STR_HELP, msg,
                 sizeof(msg) / sizeof(TCHAR))) {
    std::wstring help(msg);
    help.append(
        L"\n\n/dict list - List user dictionaries\n"
        L"/dict backup <dict> - Backup a user dictionary\n"
        L"/dict restore <file> - Restore a user dictionary snapshot\n"
        L"/dict export <dict> <file> - Export a user dictionary\n"
        L"/dict import <dict> <file> - Import a user dictionary");
    MessageBox(NULL, help.c_str(), L"Hare Deployer",
               MB_ICONINFORMATION | MB_OK);
  } else {
    MessageBox(NULL,
               L"Usage: HareDeployer.exe [options]\n"
               L"/? or /help\t\t- Show this help message\n"
               L"/deploy\t\t- Update Workspace\n"
               L"/dict\t\t- Manage dictionary\n"
               L"/dict list\t\t- List user dictionaries\n"
               L"/dict backup <dict>\t- Backup a user dictionary\n"
               L"/dict restore <file>\t- Restore a user dictionary snapshot\n"
               L"/dict export <dict> <file>\t- Export a user dictionary\n"
               L"/dict import <dict> <file>\t- Import a user dictionary\n"
               L"/sync\t\t- Sync user data\n"
               L"/settings\t\t- Hare settings\n"
               L"/install\t\t- Install Hare (Initial deployment)",
               L"Hare Deployer", MB_ICONINFORMATION | MB_OK);
  }
  return 0;
}

static bool IsDictionaryCli(int argc, wchar_t* argv[]) {
  return argc > 2 && IsOption(argv[1], L"/dict");
}

static void DetachGuiConsole() {
  HWND console = GetConsoleWindow();
  if (console) {
    DWORD processes[64] = {0};
    const DWORD count = GetConsoleProcessList(processes, _countof(processes));
    if (count == 1 && processes[0] == GetCurrentProcessId()) {
      ShowWindow(console, SW_HIDE);
    }
  }
  FreeConsole();
}

int wmain(int argc, wchar_t* argv[]) {
  if (!IsDictionaryCli(argc, argv)) {
    // The GUI entry points are launched from the tray or Explorer. Detach
    // from the inherited or newly created console so those paths stay silent.
    DetachGuiConsole();
  }

  HINSTANCE hInstance = GetModuleHandle(NULL);
  LoadWeaselLogLevelFromRegistry();
  SetProcessDpiAwareness(PROCESS_PER_MONITOR_DPI_AWARE);
  LANGID langId = get_language_id();
  SetThreadUILanguage(langId);
  SetThreadLocale(langId);

  HRESULT hRes = ::CoInitialize(NULL);
  // If you are running on NT 4.0 or higher you can use the following call
  // instead to make the EXE free threaded. This means that calls come in on a
  // random RPC thread.
  // HRESULT hRes = ::CoInitializeEx(NULL, COINIT_MULTITHREADED);
  ATLASSERT(SUCCEEDED(hRes));

  // this resolves ATL window thunking problem when Microsoft Layer for Unicode
  // (MSLU) is used
  ::DefWindowProc(NULL, 0, 0, 0L);

  AtlInitCommonControls(
      ICC_BAR_CLASSES);  // add flags to support other controls

  hRes = _Module.Init(NULL, hInstance);
  ATLASSERT(SUCCEEDED(hRes));

  int ret = 0;
  hare::SettingsExitAction exit_action = hare::SettingsExitAction::kNone;
  bool owns_mutex = false;
  HANDLE hMutex = CreateMutex(NULL, TRUE, L"HareDeployerExclusiveMutex");
  if (!hMutex) {
    ret = 1;
  } else if (GetLastError() == ERROR_ALREADY_EXISTS) {
    ret = 1;
    if (argc == 2 && IsOption(argv[1], L"/settings")) {
      HWND existing = ::FindWindowW(L"HareCloudSyncSettings", nullptr);
      if (existing && ::IsWindow(existing)) {
        if (::IsIconic(existing)) {
          ::ShowWindow(existing, SW_RESTORE);
        }
        ::SetForegroundWindow(existing);
        ret = 0;
      }
    }
  } else {
    owns_mutex = true;
    ret = Run(argc, argv, &exit_action);
  }

  if (hMutex) {
    if (owns_mutex) {
      ReleaseMutex(hMutex);
    }
    CloseHandle(hMutex);
    hMutex = nullptr;
  }

  // Post-shutdown handoff executes strictly after releasing
  // HareDeployerExclusiveMutex so the child `/dict` instance can acquire it.
  if (ret == 0 &&
      exit_action == hare::SettingsExitAction::kOpenDictionaryManager) {
    const hare::SettingsHandoffResult handoff =
        hare::ExecuteSettingsExitHandoff(exit_action);
    if (!handoff.ok) {
      const LANGID ui_lang = get_language_id();
      const wchar_t* msg =
          (ui_lang == MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_SIMPLIFIED))
              ? L"\u65E0\u6CD5\u542F\u52A8\u7528\u6237\u8BCD\u5178\u7BA1\u7406\uFF08HareDeployer.exe /dict\uFF09\u3002"
          : (ui_lang == MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_TRADITIONAL))
              ? L"\u7121\u6CD5\u555F\u52D5\u7528\u6236\u8A5E\u5178\u7BA1\u7406\uFF08HareDeployer.exe /dict\uFF09\u3002"
              : L"Failed to launch User Dictionary Manager (HareDeployer.exe /dict).";
      MessageBoxW(NULL, msg, L"Hare Deployer", MB_ICONERROR | MB_OK);
      ret = 1;
    }
  }

  _Module.Term();
  ::CoUninitialize();

  return ret;
}

static int Run(int argc,
               wchar_t* argv[],
               hare::SettingsExitAction* out_exit_action) {
  if (out_exit_action)
    *out_exit_action = hare::SettingsExitAction::kNone;
  std::vector<std::wstring> args;
  for (int i = 1; i < argc; ++i) {
    args.emplace_back(argv[i]);
  }

  if (args.size() == 1 &&
      (IsOption(args.front(), L"/?") || IsOption(args.front(), L"/help"))) {
    return ShowHelp();
  }

  // Cloud sync is configured here, master password included. Taking the
  // password through a window rather than a command line argument is the point:
  // a command line is readable by every other process on the machine.
  // Dispatch before creating the user directory or initializing librime so the
  // default Cloud Sync view starts immediately and Rime stays owned by the
  // settings worker.
  if (args.size() == 1 && IsOption(args.front(), L"/settings")) {
    return hare::ShowSettingsPanel(out_exit_action);
  }

  const hare::UserDirectoryResolution user_dir =
      hare::ResolveHareUserDirectory();
  if (!hare::EnsureHareUserDirectory(user_dir).ok) {
    LOG(ERROR) << "Failed to prepare Hare user directory.";
    return 1;
  }

  Configurator configurator;
  configurator.Initialize();

  if (args.empty()) {
    return configurator.Run(false);
  }

  if (IsOption(args.front(), L"/deploy") && args.size() == 1) {
    return configurator.UpdateWorkspace();
  }

  if (IsOption(args.front(), L"/dict")) {
    return configurator.DictManagement(
        std::vector<std::wstring>(args.begin() + 1, args.end()));
  }

  if (IsOption(args.front(), L"/sync") && args.size() == 1) {
    return configurator.SyncUserData();
  }

  bool installing = IsOption(args.front(), L"/install") && args.size() == 1;
  return configurator.Run(installing);
}
