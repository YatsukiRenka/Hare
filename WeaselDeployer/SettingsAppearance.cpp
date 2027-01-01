// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SettingsAppearance.h"

#include <dwmapi.h>

#include <WeaselUtility.h>

#pragma comment(lib, "dwmapi.lib")

namespace hare {

namespace {

// Matches Tokens.slint background / foreground palette tokens.
constexpr COLORREF kLightBackground = RGB(255, 255, 255);  // #ffffff
constexpr COLORREF kLightForeground = RGB(28, 27, 31);     // #1c1b1f
constexpr COLORREF kDarkBackground = RGB(27, 26, 31);      // #1b1a1f
constexpr COLORREF kDarkForeground = RGB(232, 228, 238);   // #e8e4ee

// Documented DWMWA_USE_IMMERSIVE_DARK_MODE (Win11 22000+) and pre-20H1 Win10
// compatibility fallback.
constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
constexpr DWORD kDwmwaUseImmersiveDarkModeBefore20H1 = 19;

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

}  // namespace hare
