// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <windows.h>

namespace hare {

// Stable Win32 window property markers used by single-instance activation and
// automated smoke checks (independent of winit class name or localized title).
inline constexpr wchar_t kNativeSettingsWindowProp[] =
    L"Hare.Settings.Slint.Window.v1";
inline constexpr wchar_t kNativeSettingsReadyProp[] =
    L"Hare.Settings.Slint.Ready.v1";
inline constexpr wchar_t kNativeSettingsDropTargetProp[] =
    L"Hare.Settings.Slint.DropTarget.v1";

// Runs the native Slint settings shell until closed.
// Preflights loading slint_cpp.dll from the executable directory before
// touching any Slint symbol; returns 1 cleanly on failure, 0 on normal close.
int ShowNativeSettingsPanel();

// Attempts to locate and reactivate an existing native Settings window owned
// by the same executable path (with bounded retry for concurrent startup).
// Returns true if an existing Settings window was found and activated.
bool TryActivateExistingNativeSettingsWindow();

}  // namespace hare
