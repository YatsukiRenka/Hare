// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SettingsAppearance.h"

#include <dwmapi.h>
#include <wrl/client.h>

#include <chrono>
#include <iomanip>
#include <string>
#include <vector>

#include <WeaselUtility.h>

#pragma comment(lib, "dwmapi.lib")

namespace hare {

namespace {

using Microsoft::WRL::ComPtr;

// Authoritative colors from WeaselDeployer/settings.html:20-49.
constexpr COLORREF kLightBackground = RGB(255, 255, 255);  // #ffffff
constexpr COLORREF kLightForeground = RGB(28, 27, 31);     // #1c1b1f
constexpr COLORREF kDarkBackground = RGB(27, 26, 31);      // #1b1a1f
constexpr COLORREF kDarkForeground = RGB(232, 228, 238);   // #e8e4ee

// Documented DWMWA_USE_IMMERSIVE_DARK_MODE (Win11 22000+) and pre-20H1 Win10
// compatibility fallback.
constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
constexpr DWORD kDwmwaUseImmersiveDarkModeBefore20H1 = 19;

COREWEBVIEW2_COLOR ToOpaqueWebViewColor(COLORREF color) {
  return COREWEBVIEW2_COLOR{255, GetRValue(color), GetGValue(color),
                            GetBValue(color)};
}

}  // namespace

SettingsAppearance MakeSettingsAppearance(bool dark,
                                          bool high_contrast,
                                          COLORREF high_contrast_background,
                                          COLORREF high_contrast_foreground) {
  SettingsAppearance appearance;
  appearance.dark = dark;
  appearance.high_contrast = high_contrast;
  if (high_contrast) {
    appearance.background = high_contrast_background;
    appearance.foreground = high_contrast_foreground;
  } else if (dark) {
    appearance.background = kDarkBackground;
    appearance.foreground = kDarkForeground;
  } else {
    appearance.background = kLightBackground;
    appearance.foreground = kLightForeground;
  }
  appearance.webview_background = ToOpaqueWebViewColor(appearance.background);
  return appearance;
}

SettingsAppearance ReadSettingsAppearance() {
  const bool dark = IsUserDarkMode() != FALSE;
  HIGHCONTRASTW hc = {};
  hc.cbSize = sizeof(hc);
  const bool high_contrast =
      ::SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) !=
          FALSE &&
      ((hc.dwFlags & HCF_HIGHCONTRASTON) != 0);
  if (high_contrast) {
    return MakeSettingsAppearance(dark, true, ::GetSysColor(COLOR_WINDOW),
                                  ::GetSysColor(COLOR_WINDOWTEXT));
  }
  return MakeSettingsAppearance(dark, false);
}

void ApplySettingsWindowTheme(HWND hwnd, const SettingsAppearance& appearance) {
  if (!hwnd || !::IsWindow(hwnd))
    return;
  if (appearance.high_contrast)
    return;

  const BOOL use_dark = appearance.dark ? TRUE : FALSE;
  const HRESULT hr = ::DwmSetWindowAttribute(
      hwnd, kDwmwaUseImmersiveDarkMode, &use_dark, sizeof(use_dark));
  if (FAILED(hr)) {
    ::DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkModeBefore20H1,
                            &use_dark, sizeof(use_dark));
  }
}

HRESULT ApplyWebViewBackground(ICoreWebView2Controller* controller,
                               const SettingsAppearance& appearance) {
  if (!controller)
    return E_INVALIDARG;
  ComPtr<ICoreWebView2Controller2> controller2;
  const HRESULT qi_hr =
      controller->QueryInterface(IID_PPV_ARGS(controller2.ReleaseAndGetAddressOf()));
  if (FAILED(qi_hr) || !controller2)
    return FAILED(qi_hr) ? qi_hr : E_NOINTERFACE;
  return controller2->put_DefaultBackgroundColor(appearance.webview_background);
}

HRESULT ApplyWebViewControllerOptionsBackground(
    ICoreWebView2ControllerOptions* options,
    const SettingsAppearance& appearance) {
  if (!options)
    return E_INVALIDARG;
  ComPtr<ICoreWebView2ControllerOptions3> options3;
  const HRESULT qi_hr =
      options->QueryInterface(IID_PPV_ARGS(options3.ReleaseAndGetAddressOf()));
  if (FAILED(qi_hr) || !options3)
    return FAILED(qi_hr) ? qi_hr : E_NOINTERFACE;
  return options3->put_DefaultBackgroundColor(appearance.webview_background);
}

SettingsStartupStateMachine::SettingsStartupStateMachine(
    uint64_t start_ms,
    uint64_t reveal_deadline_ms,
    uint64_t failure_deadline_ms)
    : start_ms_(start_ms),
      reveal_deadline_ms_(reveal_deadline_ms),
      failure_deadline_ms_(failure_deadline_ms) {}

void SettingsStartupStateMachine::Reset(uint64_t start_ms) {
  start_ms_ = start_ms;
  state_ = StartupState::kCreating;
  navigation_started_ = false;
  navigation_succeeded_ = false;
  page_ready_ = false;
  revealed_ = false;
}

StartupAction SettingsStartupStateMachine::OnNavigationStarted() {
  StartupAction action;
  if (state_ == StartupState::kClosing || state_ == StartupState::kFailed)
    return action;
  navigation_started_ = true;
  if (state_ == StartupState::kCreating) {
    state_ = StartupState::kNavigating;
  }
  return action;
}

StartupAction SettingsStartupStateMachine::OnNavigationCompleted(bool success) {
  StartupAction action;
  if (state_ == StartupState::kClosing || state_ == StartupState::kFailed)
    return action;
  if (!navigation_started_)
    return action;

  if (!success) {
    if (page_ready_)
      return action;
    state_ = StartupState::kFailed;
    action.fail = true;
    action.stop_timers = true;
    return action;
  }

  navigation_succeeded_ = true;
  if (revealed_ && !page_ready_) {
    // Window was already revealed at the 4-second deadline with loading text;
    // once navigation succeeds, keep waiting briefly for panel.ready, or if
    // panel.ready never arrives the controller can become visible when ready.
    // Nothing to fail anymore, so stop timers only once page_ready_ arrives or
    // reveal shows the page.
    action.show_webview = true;
    action.stop_timers = true;
  }
  return action;
}

StartupAction SettingsStartupStateMachine::OnPageReady() {
  StartupAction action;
  if (state_ == StartupState::kClosing || state_ == StartupState::kFailed)
    return action;
  if (!navigation_started_ || page_ready_)
    return action;

  page_ready_ = true;
  navigation_succeeded_ = true;
  const bool first_reveal = !revealed_;
  revealed_ = true;
  state_ = StartupState::kVisible;
  action.reveal = first_reveal;
  action.show_webview = true;
  action.stop_timers = true;
  return action;
}

StartupAction SettingsStartupStateMachine::OnTick(uint64_t now_ms) {
  StartupAction action;
  if (state_ == StartupState::kClosing || state_ == StartupState::kFailed)
    return action;
  if (now_ms < start_ms_)
    return action;

  const uint64_t elapsed = now_ms - start_ms_;
  if (!navigation_succeeded_ && elapsed >= failure_deadline_ms_) {
    state_ = StartupState::kFailed;
    action.fail = true;
    action.stop_timers = true;
    return action;
  }

  if (!revealed_ && elapsed >= reveal_deadline_ms_) {
    revealed_ = true;
    state_ = StartupState::kVisible;
    action.reveal = true;
    if (navigation_succeeded_) {
      action.show_webview = true;
      action.stop_timers = true;
    } else {
      action.show_loading = true;
      action.stop_timers = false;
    }
    return action;
  }

  return action;
}

StartupAction SettingsStartupStateMachine::OnFatalError() {
  StartupAction action;
  if (state_ == StartupState::kClosing || state_ == StartupState::kFailed)
    return action;
  state_ = StartupState::kFailed;
  action.fail = true;
  action.stop_timers = true;
  return action;
}

StartupAction SettingsStartupStateMachine::OnClosing() {
  StartupAction action;
  state_ = StartupState::kClosing;
  action.stop_timers = true;
  return action;
}

}  // namespace hare
