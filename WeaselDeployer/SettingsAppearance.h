// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <windows.h>
#include <WebView2.h>

#include <cstdint>

namespace hare {

struct SettingsAppearance {
  bool dark = false;
  bool high_contrast = false;
  COLORREF background = RGB(255, 255, 255);
  COLORREF foreground = RGB(28, 27, 31);
  COREWEBVIEW2_COLOR webview_background = {255, 255, 255, 255};

  bool operator==(const SettingsAppearance& other) const {
    return dark == other.dark && high_contrast == other.high_contrast &&
           background == other.background && foreground == other.foreground &&
           webview_background.A == other.webview_background.A &&
           webview_background.R == other.webview_background.R &&
           webview_background.G == other.webview_background.G &&
           webview_background.B == other.webview_background.B;
  }

  bool operator!=(const SettingsAppearance& other) const {
    return !(*this == other);
  }
};

// Pure theme-to-color mapping matching settings.html (--bg / --fg) and Windows
// high-contrast system colors.
SettingsAppearance MakeSettingsAppearance(
    bool dark,
    bool high_contrast = false,
    COLORREF high_contrast_background = RGB(255, 255, 255),
    COLORREF high_contrast_foreground = RGB(0, 0, 0));

// Reads current user dark mode (via IsUserDarkMode()) and Windows high-contrast
// state.
SettingsAppearance ReadSettingsAppearance();

// Applies DWM immersive dark mode caption attribute (attribute 20 with Win10
// attribute 19 fallback), skipping forced dark caption in high-contrast mode.
void ApplySettingsWindowTheme(HWND hwnd, const SettingsAppearance& appearance);

// Sets WebView2 controller default background color via
// ICoreWebView2Controller2::put_DefaultBackgroundColor.
HRESULT ApplyWebViewBackground(ICoreWebView2Controller* controller,
                               const SettingsAppearance& appearance);

// Sets early WebView2 controller options default background color via
// ICoreWebView2ControllerOptions3::put_DefaultBackgroundColor when supported.
HRESULT ApplyWebViewControllerOptionsBackground(
    ICoreWebView2ControllerOptions* options,
    const SettingsAppearance& appearance);

// Startup readiness and bounded reveal state machine for SettingsPanel.
enum class StartupState {
  kCreating,
  kNavigating,
  kVisible,
  kFailed,
  kClosing,
};

struct StartupAction {
  bool reveal = false;
  bool show_loading = false;
  bool show_webview = false;
  bool fail = false;
  bool stop_timers = false;
};

class SettingsStartupStateMachine {
 public:
  static constexpr uint64_t kRevealDeadlineMs = 4000;
  static constexpr uint64_t kNavigationFailureDeadlineMs = 15000;

  explicit SettingsStartupStateMachine(
      uint64_t start_ms = 0,
      uint64_t reveal_deadline_ms = kRevealDeadlineMs,
      uint64_t failure_deadline_ms = kNavigationFailureDeadlineMs);

  void Reset(uint64_t start_ms);

  StartupAction OnNavigationStarted();
  StartupAction OnNavigationCompleted(bool success);
  StartupAction OnPageReady();
  StartupAction OnTick(uint64_t now_ms);
  StartupAction OnFatalError();
  StartupAction OnClosing();

  StartupState State() const { return state_; }
  bool IsRevealed() const { return revealed_; }
  bool IsPageReady() const { return page_ready_; }
  bool IsNavigationStarted() const { return navigation_started_; }
  bool IsNavigationSucceeded() const { return navigation_succeeded_; }
  bool IsClosing() const { return state_ == StartupState::kClosing; }
  bool IsFailed() const { return state_ == StartupState::kFailed; }

 private:
  uint64_t start_ms_ = 0;
  uint64_t reveal_deadline_ms_ = kRevealDeadlineMs;
  uint64_t failure_deadline_ms_ = kNavigationFailureDeadlineMs;
  StartupState state_ = StartupState::kCreating;
  bool navigation_started_ = false;
  bool navigation_succeeded_ = false;
  bool page_ready_ = false;
  bool revealed_ = false;
};

}  // namespace hare
