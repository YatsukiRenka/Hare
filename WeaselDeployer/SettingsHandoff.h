// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <windows.h>

#include <filesystem>
#include <functional>
#include <string>

namespace hare {

enum class SettingsExitAction {
  kNone = 0,
  kOpenDictionaryManager,
};

struct SettingsHandoffHooks {
  // Optional override for current executable path in tests.
  std::filesystem::path exe_path_override;
  // Optional callback to verify mutex was released BEFORE launch (tests).
  std::function<bool()> verify_mutex_released;
  // Optional launcher override in tests; defaults to CreateProcessW.
  std::function<bool(const std::filesystem::path& exe_path,
                     const std::wstring& fixed_arg,
                     DWORD* out_win32_error)>
      launch_process;
};

struct SettingsHandoffResult {
  bool ok = false;
  DWORD win32_error = 0;
  std::filesystem::path exe_path;
  std::string diagnostic;
};

// Executes post-shutdown handoff after HareDeployerExclusiveMutex has been
// released. For kOpenDictionaryManager, launches the verified current
// executable with the fixed `/dict` argument.
SettingsHandoffResult ExecuteSettingsExitHandoff(
    SettingsExitAction action,
    const SettingsHandoffHooks& hooks = {});

}  // namespace hare
