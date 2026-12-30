#include "stdafx.h"
#include "WeaselServerApp.h"
#include "SyncScheduler.h"
#include <filesystem>
#include <thread>

WeaselServerApp::WeaselServerApp()
    : m_handler(std::make_unique<RimeWithWeaselHandler>(&m_ui)),
      tray_icon(m_ui),
      m_alive(std::make_shared<AliveState>()) {
  // m_handler.reset(new RimeWithWeaselHandler(&m_ui));
  LOG(INFO) << "WeaselServerApp constructed";
  m_server.SetRequestHandler(m_handler.get());
  SetupMenuHandlers();
}

WeaselServerApp::~WeaselServerApp() {
  if (m_alive) {
    std::lock_guard<std::mutex> lock(m_alive->mu);
    m_alive->alive = false;
  }
}

int WeaselServerApp::Run() {
  LOG(INFO) << "starting IPC server window";
  if (!m_server.Start()) {
    LOG(ERROR) << "failed to start IPC server window";
    return -1;
  }
  LOG(INFO) << "IPC server window started";

  // Set explicitly rather than letting WinSparkle read the APPCAST resources,
  // which upstream populated with the official Weasel feeds.
  win_sparkle_set_appcast_url(kReleaseFeedUrl);
  win_sparkle_set_registry_path("Software\\Rime\\Hare\\Updates");
  if (GetThreadUILanguage() ==
      MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_TRADITIONAL))
    win_sparkle_set_lang("zh-TW");
  else if (GetThreadUILanguage() ==
           MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_SIMPLIFIED))
    win_sparkle_set_lang("zh-CN");
  else
    win_sparkle_set_lang("en");
  win_sparkle_init();
  LOG(INFO) << "creating candidate UI";
  if (!m_ui.Create(m_server.GetHWnd())) {
    LOG(ERROR) << "failed to create candidate UI";
    return -1;
  }
  LOG(INFO) << "candidate UI created";

  LOG(INFO) << "creating tray icon";
  if (!tray_icon.Create(m_server.GetHWnd()))
    LOG(ERROR) << "failed to create tray icon";
  else
    LOG(INFO) << "tray icon created";
  m_server.SetTrayRefreshCallback([this]() { tray_icon.ApplyRefresh(); });
  m_handler->OnUpdateUI([this]() { tray_icon.RequestRefresh(); });
  m_handler->OnDeployNotify(
      [this](const std::string& value, const std::wstring& title,
             const std::wstring& body, bool is_error) {
        tray_icon.RequestDeployBalloon(value, title, body, is_error);
      });

  LOG(INFO) << "initializing Rime handler";
  m_handler->Initialize();
  LOG(INFO) << "Rime handler initialized";
  tray_icon.RequestRefresh();

  // Scheduled cloud sync. It stops when this scope ends, which is the only way
  // it can be stopped reliably: at logoff the process is killed outright.
  hare::SyncScheduler sync_scheduler;
  sync_scheduler.Start(install_dir() / L"HareDeployer.exe");

  LOG(INFO) << "entering IPC message loop";
  int ret = m_server.Run();
  LOG(INFO) << "IPC message loop returned: " << ret;

  {
    std::lock_guard<std::mutex> lock(m_alive->mu);
    m_alive->alive = false;
  }
  tray_icon.DisableRefresh();
  m_handler->Finalize();
  m_ui.Destroy();
  tray_icon.RemoveIcon();
  win_sparkle_cleanup();

  return ret;
}

bool WeaselServerApp::LaunchManualDeploy(const fs::path& deployer_path) {
  uint64_t seq = 0;
  if (!tray_icon.TryBeginManualDeploy(&seq)) {
    return true;
  }
  std::wstring cmdline = L"\"" + deployer_path.wstring() + L"\" /deploy";
  std::wstring workdir = deployer_path.parent_path().wstring();
  STARTUPINFOW si = {sizeof(si)};
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  PROCESS_INFORMATION pi = {};
  if (!::CreateProcessW(deployer_path.c_str(), cmdline.data(), nullptr, nullptr,
                        FALSE, CREATE_NO_WINDOW, nullptr,
                        workdir.empty() ? nullptr : workdir.c_str(), &si,
                        &pi)) {
    std::wstring title;
    std::wstring body;
    bool is_error = true;
    RimeWithWeaselHandler::FormatDeployNotification("failure", title, body,
                                                    is_error);
    tray_icon.CompleteManualDeploy(seq, false, false, title, body);
    return false;
  }
  ::CloseHandle(pi.hThread);
  HANDLE hProcess = pi.hProcess;
  std::thread([this, alive = m_alive, hProcess, seq]() {
    const DWORD wait_res = ::WaitForSingleObject(hProcess, INFINITE);
    DWORD exit_code = 1;
    const bool got_code = ::GetExitCodeProcess(hProcess, &exit_code) != FALSE;
    ::CloseHandle(hProcess);

    const bool succeeded =
        (wait_res == WAIT_OBJECT_0 && got_code && exit_code == 0);
    std::wstring title;
    std::wstring body;
    bool is_error = false;
    RimeWithWeaselHandler::FormatDeployNotification(
        succeeded ? "success" : "failure", title, body, is_error);

    std::lock_guard<std::mutex> lock(alive->mu);
    if (!alive->alive) {
      return;
    }
    const bool allow_success =
        m_handler && m_handler->IsDeployNotificationEnabled();
    tray_icon.CompleteManualDeploy(seq, succeeded, allow_success, title, body);
  }).detach();
  return true;
}

void WeaselServerApp::SetupMenuHandlers() {
  std::filesystem::path dir = install_dir();
  m_server.AddMenuHandler(ID_WEASELTRAY_QUIT,
                          [this] { return m_server.Stop() == 0; });
  m_server.AddMenuHandler(ID_WEASELTRAY_RERUN_SERVICE, [dir]() {
    const std::wstring script = (dir / L"start_service.bat").wstring();
    const std::wstring workdir = dir.wstring();
    std::thread([script, workdir]() {
      ShellExecuteW(NULL, L"open", script.c_str(), NULL, workdir.c_str(),
                    SW_HIDE);
    }).detach();
    return true;
  });
  m_server.AddMenuHandler(
      ID_WEASELTRAY_DEPLOY,
      [this, dir] { return LaunchManualDeploy(dir / L"HareDeployer.exe"); });
  m_server.AddMenuHandler(
      ID_WEASELTRAY_SETTINGS,
      std::bind(execute, dir / L"HareDeployer.exe", std::wstring(L"/settings")));
  m_server.AddMenuHandler(
      ID_WEASELTRAY_DICT_MANAGEMENT,
      std::bind(execute, dir / L"HareDeployer.exe", std::wstring(L"/dict")));
  m_server.AddMenuHandler(
      ID_WEASELTRAY_SYNC,
      std::bind(execute, dir / L"HareDeployer.exe", std::wstring(L"/sync")));
  m_server.AddMenuHandler(ID_WEASELTRAY_CLOUD_SETTINGS,
                          std::bind(execute, dir / L"HareDeployer.exe",
                                    std::wstring(L"/settings")));
  m_server.AddMenuHandler(ID_WEASELTRAY_WIKI,
                          std::bind(open, L"https://rime.im/docs/"));
  m_server.AddMenuHandler(ID_WEASELTRAY_HOMEPAGE,
                          std::bind(open, L"https://rime.im/"));
  m_server.AddMenuHandler(ID_WEASELTRAY_FORUM,
                          std::bind(open, L"https://rime.im/discuss/"));
  m_server.AddMenuHandler(ID_WEASELTRAY_CHECKUPDATE, check_update);
  m_server.AddMenuHandler(ID_WEASELTRAY_INSTALLDIR, std::bind(explore, dir));
  m_server.AddMenuHandler(ID_WEASELTRAY_USERCONFIG,
                          std::bind(explore, WeaselUserDataPath()));
  m_server.AddMenuHandler(ID_WEASELTRAY_LOGDIR,
                          std::bind(explore, WeaselLogPath()));
}
