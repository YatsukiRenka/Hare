// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SettingsHandoff.h"

#include <vector>

namespace fs = std::filesystem;

namespace hare {

namespace {

bool IsSafeRegularExecutable(const fs::path& exe_path) {
  if (exe_path.empty() || !exe_path.is_absolute())
    return false;
  const DWORD attrs = ::GetFileAttributesW(exe_path.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES)
    return false;
  return (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 &&
         (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

bool LaunchSelfWithFixedArg(const fs::path& exe_path,
                            const std::wstring& fixed_arg,
                            DWORD* out_err) {
  if (out_err)
    *out_err = ERROR_SUCCESS;
  std::wstring cmdline = L"\"" + exe_path.wstring() + L"\" " + fixed_arg;
  std::vector<wchar_t> buf(cmdline.begin(), cmdline.end());
  buf.push_back(L'\0');

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  const BOOL ok = ::CreateProcessW(exe_path.c_str(), buf.data(), nullptr,
                                   nullptr, FALSE, 0, nullptr,
                                   exe_path.parent_path().c_str(), &si, &pi);
  if (!ok) {
    if (out_err)
      *out_err = ::GetLastError();
    return false;
  }
  ::CloseHandle(pi.hThread);
  ::CloseHandle(pi.hProcess);
  return true;
}

}  // namespace

SettingsHandoffResult ExecuteSettingsExitHandoff(
    SettingsExitAction action,
    const SettingsHandoffHooks& hooks) {
  SettingsHandoffResult res;
  if (action == SettingsExitAction::kNone) {
    res.ok = true;
    return res;
  }

  if (hooks.verify_mutex_released && !hooks.verify_mutex_released()) {
    res.diagnostic =
        "HareDeployerExclusiveMutex must be released before /dict handoff";
    return res;
  }

  fs::path exe = hooks.exe_path_override;
  if (exe.empty()) {
    wchar_t buf[MAX_PATH] = {};
    const DWORD len = ::GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
      res.win32_error = ::GetLastError();
      res.diagnostic = "GetModuleFileNameW failed";
      return res;
    }
    exe = fs::path(std::wstring(buf, len));
  }
  res.exe_path = exe;

  if (!IsSafeRegularExecutable(exe)) {
    res.diagnostic = "Current executable path is missing or unsafe";
    return res;
  }

  const std::wstring fixed_arg = L"/dict";
  DWORD win_err = ERROR_SUCCESS;
  const bool launched =
      hooks.launch_process
          ? hooks.launch_process(exe, fixed_arg, &win_err)
          : LaunchSelfWithFixedArg(exe, fixed_arg, &win_err);
  if (!launched) {
    res.win32_error = win_err;
    res.diagnostic = "CreateProcessW failed for /dict handoff";
    return res;
  }

  res.ok = true;
  return res;
}

}  // namespace hare
