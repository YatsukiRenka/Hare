#include "stdafx.h"
#include "WeaselTrayIcon.h"
#include <atlstr.h>

// nasty
#include <resource.h>

static UINT mode_icon[] = {IDI_ZH, IDI_ZH, IDI_EN, IDI_RELOAD};

WeaselTrayIcon::WeaselTrayIcon(weasel::UI& ui)
    : m_style(ui.style()),
      m_status(ui.status()),
      m_mode(INITIAL),
      m_schema_zhung_icon(),
      m_schema_ascii_icon(),
      m_disabled(false) {}

void WeaselTrayIcon::CustomizeMenu(HMENU hMenu) {}

BOOL WeaselTrayIcon::Create(HWND hTargetWnd) {
  HMODULE hModule = GetModuleHandle(NULL);
  CIcon icon;
  icon.LoadIconW(IDI_ZH);
  BOOL bRet =
      CSystemTray::Create(hModule, NULL, WM_WEASEL_TRAY_NOTIFY,
                          get_weasel_ime_name().c_str(), icon, IDR_MENU_POPUP);
  if (hTargetWnd) {
    SetTargetWnd(hTargetWnd);
  }
  if (!m_style.display_tray_icon) {
    RemoveIcon();
  } else {
    AddIcon();
  }
  return bRet;
}

void WeaselTrayIcon::PostServiceNotifyLocked() {
  if (m_service_notify_posted) {
    return;
  }
  HWND hTarget = GetTargetWnd();
  if (!hTarget) {
    return;
  }
  m_service_notify_posted = true;
  if (!::PostMessage(hTarget, WM_WEASEL_SERVICE_NOTIFY, 0, 0)) {
    m_service_notify_posted = false;
  }
}

void WeaselTrayIcon::RequestRefresh() {
  std::lock_guard<std::mutex> lock(m_state_mutex);
  if (!m_refresh_enabled) {
    return;
  }
  m_pending_state = WeaselTrayIconState::From(m_style, m_status);
  m_refresh_pending = true;
  PostServiceNotifyLocked();
}

void WeaselTrayIcon::RequestDeployBalloon(const std::string& value,
                                          const std::wstring& title,
                                          const std::wstring& body,
                                          bool is_error) {
  std::lock_guard<std::mutex> lock(m_state_mutex);
  if (!m_refresh_enabled) {
    return;
  }
  if (m_manual_deploy_active) {
    if (value == "start") {
      if (m_deploy_notify_pending && m_pending_deploy.is_error) {
        return;
      }
    } else if (is_error || value == "failure") {
      m_manual_deploy_rime_failed = true;
      m_manual_deploy_rime_fail_title = title;
      m_manual_deploy_rime_fail_body = body;
      return;
    } else {
      return;
    }
  } else if (!is_error && value == "success") {
    const bool recent_manual =
        (m_last_manual_deploy_end_tick != 0 &&
         (::GetTickCount64() - m_last_manual_deploy_end_tick) < 3000ULL);
    if (recent_manual) {
      return;
    }
  }
  if (!is_error && m_deploy_notify_pending && m_pending_deploy.is_error) {
    return;
  }
  m_pending_deploy.value = value;
  m_pending_deploy.title = title;
  m_pending_deploy.body = body;
  m_pending_deploy.is_error = is_error;
  m_deploy_notify_pending = true;
  PostServiceNotifyLocked();
}

bool WeaselTrayIcon::TryBeginManualDeploy(uint64_t* out_seq) {
  std::lock_guard<std::mutex> lock(m_state_mutex);
  if (m_manual_deploy_active) {
    return false;
  }
  ++m_manual_deploy_seq;
  m_manual_deploy_active = true;
  m_manual_deploy_rime_failed = false;
  m_manual_deploy_rime_fail_title.clear();
  m_manual_deploy_rime_fail_body.clear();
  if (out_seq) {
    *out_seq = m_manual_deploy_seq;
  }
  return true;
}

void WeaselTrayIcon::CompleteManualDeploy(uint64_t seq,
                                          bool succeeded,
                                          bool allow_success_balloon,
                                          const std::wstring& title,
                                          const std::wstring& body) {
  std::lock_guard<std::mutex> lock(m_state_mutex);
  if (!m_manual_deploy_active || seq != m_manual_deploy_seq) {
    return;
  }
  m_manual_deploy_active = false;
  m_last_manual_deploy_end_tick = ::GetTickCount64();
  const bool rime_failed = m_manual_deploy_rime_failed;
  const std::wstring rime_fail_title =
      std::move(m_manual_deploy_rime_fail_title);
  const std::wstring rime_fail_body = std::move(m_manual_deploy_rime_fail_body);
  m_manual_deploy_rime_failed = false;
  m_manual_deploy_rime_fail_title.clear();
  m_manual_deploy_rime_fail_body.clear();
  if (!m_refresh_enabled) {
    return;
  }
  if (!succeeded || rime_failed) {
    const bool use_rime_detail =
        succeeded || (body.empty() && !rime_fail_body.empty());
    m_pending_deploy.value = "failure";
    m_pending_deploy.title = use_rime_detail ? rime_fail_title : title;
    m_pending_deploy.body = use_rime_detail ? rime_fail_body : body;
    m_pending_deploy.is_error = true;
    m_deploy_notify_pending = true;
    PostServiceNotifyLocked();
    return;
  }
  if (allow_success_balloon) {
    if (m_deploy_notify_pending && m_pending_deploy.is_error) {
      return;
    }
    m_pending_deploy.value = "success";
    m_pending_deploy.title = title;
    m_pending_deploy.body = body;
    m_pending_deploy.is_error = false;
    m_deploy_notify_pending = true;
    PostServiceNotifyLocked();
  }
}

void WeaselTrayIcon::ApplyRefresh() {
  for (;;) {
    bool do_refresh = false;
    bool do_deploy = false;
    WeaselTrayIconState state;
    PendingDeployNotification note;
    {
      std::lock_guard<std::mutex> lock(m_state_mutex);
      m_service_notify_posted = false;
      if (!m_refresh_enabled) {
        m_refresh_pending = false;
        m_deploy_notify_pending = false;
        return;
      }
      if (!m_refresh_pending && !m_deploy_notify_pending) {
        return;
      }
      if (m_refresh_pending) {
        state = m_pending_state;
        m_refresh_pending = false;
        do_refresh = true;
      }
      if (m_deploy_notify_pending) {
        note = std::move(m_pending_deploy);
        m_pending_deploy = PendingDeployNotification();
        m_deploy_notify_pending = false;
        do_deploy = true;
      }
      m_refresh_in_progress = true;
    }
    if (do_refresh) {
      Refresh(state);
    }
    if (do_deploy) {
      ApplyDeployBalloon(note);
    }
    {
      std::lock_guard<std::mutex> lock(m_state_mutex);
      m_refresh_in_progress = false;
    }
    m_state_cv.notify_all();
  }
}

void WeaselTrayIcon::DisableRefresh() {
  std::unique_lock<std::mutex> lock(m_state_mutex);
  m_refresh_enabled = false;
  m_refresh_pending = false;
  m_deploy_notify_pending = false;
  m_service_notify_posted = false;
  m_state_cv.wait(lock, [this] { return !m_refresh_in_progress; });
}

void WeaselTrayIcon::CancelTempBalloonTimer() {
  if (m_hWnd && ::IsWindow(m_hWnd)) {
    ::KillTimer(m_hWnd, kTempBalloonTimerId);
  }
}

void WeaselTrayIcon::FinishTempBalloon() {
  CancelTempBalloonTimer();
  if (!m_temp_balloon_active) {
    return;
  }
  m_temp_balloon_active = false;
  if (!m_last_display_tray_icon && !m_last_disabled) {
    RemoveIcon();
    m_mode = INITIAL;
  }
}

void WeaselTrayIcon::ApplyDeployBalloon(
    const PendingDeployNotification& note) {
  if (note.value == "start") {
    CancelTempBalloonTimer();
    m_temp_balloon_active = false;
    return;
  }
  if (note.body.empty()) {
    return;
  }
  CancelTempBalloonTimer();
  ShowIcon();
  if (m_mode == INITIAL) {
    if (!m_schema_zhung_icon.empty()) {
      SetIcon(m_schema_zhung_icon.c_str());
    } else {
      SetIcon(mode_icon[ZHUNG]);
    }
  }
  const DWORD dwIcon =
      note.is_error ? NIIF_ERROR : (NIIF_INFO | NIIF_NOSOUND);
  ShowBalloon(note.body.c_str(), note.title.c_str(), dwIcon, 10);
  if (!m_last_display_tray_icon && !m_last_disabled) {
    m_temp_balloon_active = true;
    if (m_hWnd && ::IsWindow(m_hWnd)) {
      ::SetTimer(m_hWnd, kTempBalloonTimerId, kTempBalloonTimeoutMs, nullptr);
    }
  } else {
    m_temp_balloon_active = false;
  }
}

LRESULT WeaselTrayIcon::OnTrayNotification(WPARAM uID, LPARAM lEvent) {
  if (uID == m_tnd.uID && (LOWORD(lEvent) == NIN_BALLOONTIMEOUT ||
                           LOWORD(lEvent) == NIN_BALLOONUSERCLICK)) {
    FinishTempBalloon();
    return 1L;
  }
  return CSystemTray::OnTrayNotification(uID, lEvent);
}

LRESULT WeaselTrayIcon::OnTimer(UINT_PTR nIDEvent) {
  if (nIDEvent == kTempBalloonTimerId) {
    FinishTempBalloon();
    return 0L;
  }
  return CSystemTray::OnTimer(nIDEvent);
}

void WeaselTrayIcon::Refresh(const WeaselTrayIconState& state) {
  m_last_display_tray_icon = state.display_tray_icon;
  m_last_disabled = state.disabled;
  if (state.display_tray_icon || state.disabled) {
    CancelTempBalloonTimer();
    m_temp_balloon_active = false;
  }
  if (!state.display_tray_icon &&
      !state.disabled)  // display notification when deploying
  {
    if (m_temp_balloon_active) {
      return;
    }
    if (m_mode != INITIAL) {
      RemoveIcon();
      m_mode = INITIAL;
    }
    m_disabled = false;
    return;
  }
  WeaselTrayMode mode = state.disabled     ? DISABLED
                        : state.ascii_mode ? ASCII
                                           : ZHUNG;
  /* change icon, when
          1,mode changed
          2,icon changed
          3,both m_schema_zhung_icon and state.current_zhung_icon empty(for
     initialize) 4,both m_schema_ascii_icon and state.current_ascii_icon
     empty(for initialize)
  */
  if (mode != m_mode || m_schema_zhung_icon != state.current_zhung_icon ||
      (m_schema_zhung_icon.empty() && state.current_zhung_icon.empty()) ||
      m_schema_ascii_icon != state.current_ascii_icon ||
      (m_schema_ascii_icon.empty() && state.current_ascii_icon.empty())) {
    ShowIcon();
    m_mode = mode;
    m_schema_zhung_icon = state.current_zhung_icon;
    m_schema_ascii_icon = state.current_ascii_icon;
    if (mode == ASCII) {
      if (m_schema_ascii_icon.empty())
        SetIcon(mode_icon[mode]);
      else
        SetIcon(m_schema_ascii_icon.c_str());
    } else if (mode == ZHUNG) {
      if (m_schema_zhung_icon.empty())
        SetIcon(mode_icon[mode]);
      else
        SetIcon(m_schema_zhung_icon.c_str());
    } else
      SetIcon(mode_icon[mode]);

    m_disabled = (m_mode == DISABLED);
  } else if (!Visible()) {
    ShowIcon();
  }
}
