// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <windows.h>

namespace hare {

struct SettingsAppearance {
  bool dark = false;
  bool high_contrast = false;
  COLORREF background = RGB(255, 255, 255);
  COLORREF foreground = RGB(28, 27, 31);

  bool operator==(const SettingsAppearance& other) const {
    return dark == other.dark && high_contrast == other.high_contrast &&
           background == other.background && foreground == other.foreground;
  }

  bool operator!=(const SettingsAppearance& other) const {
    return !(*this == other);
  }
};

// Pure theme-to-color mapping aligned with WeaselDeployer/slint/Tokens.slint
// and Windows high-contrast system colors.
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

}  // namespace hare
