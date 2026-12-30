// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "ExternalRimeTools.h"

#include "SettingsConfiguration.h"
#include "SettingsDeployment.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cwctype>
#include <set>
#include <utility>

namespace fs = std::filesystem;

namespace hare {

namespace {

constexpr uint64_t kMaxVerifiedToolExeBytes = 128ULL * 1024ULL * 1024ULL;

struct ToolAllowlistSpec {
  const char* tool_id;
  const char* display_name;
  const wchar_t* exe_basename;
  const wchar_t* fixed_args;
};

static const ToolAllowlistSpec kToolSpecs[] = {
    {"official_weasel", "\xE5\xAE\x98\xE6\x96\xB9\xE5\xB0\x8F\xE7\x8B\xBC\xE6\xAF\xAB\xE8\xAE\xBE\xE5\xAE\x9A",
     L"WeaselDeployer.exe", L""},
    {"weasel_tune", "WeaselTune", L"WeaselTune.exe", L""},
    {"weasel_vision", "WeaselVision", L"weasel-gpui.exe", L""},
};

const ToolAllowlistSpec* FindSpecById(const std::string& id) {
  for (const auto& s : kToolSpecs) {
    if (id == s.tool_id)
      return &s;
  }
  return nullptr;
}

std::wstring LowerWide(std::wstring s) {
  for (wchar_t& ch : s) {
    ch = static_cast<wchar_t>(std::towlower(ch));
  }
  return s;
}

std::string WideToAscii(const std::wstring& w) {
  std::string out;
  out.reserve(w.size());
  for (wchar_t c : w) {
    out.push_back(c > 0 && c < 128 ? static_cast<char>(c) : '?');
  }
  return out;
}

bool ReadRegStringValue(HKEY root,
                        const wchar_t* subkey,
                        const wchar_t* value_name,
                        std::wstring* out) {
  if (!out)
    return false;
  out->clear();
  const RawRegistryDirectoryValue raw =
      ReadRegistryDirectoryValue(root, subkey, value_name);
  if (!raw.found || raw.status != ERROR_SUCCESS || raw.malformed ||
      raw.value.empty()) {
    return false;
  }
  if (raw.type == REG_EXPAND_SZ) {
    return DefaultExpandEnvironmentString(raw.value, out);
  }
  *out = raw.value;
  return true;
}

bool ReadKnownFolderPath(REFKNOWNFOLDERID id, std::wstring* out) {
  if (!out)
    return false;
  out->clear();
  PWSTR raw = nullptr;
  const HRESULT hr = ::SHGetKnownFolderPath(id, 0, nullptr, &raw);
  if (FAILED(hr) || !raw || raw[0] == L'\0') {
    if (raw)
      ::CoTaskMemFree(raw);
    return false;
  }
  *out = raw;
  ::CoTaskMemFree(raw);
  return true;
}

std::vector<fs::path> DefaultFindCandidates(const std::string& tool_id) {
  std::vector<fs::path> out;
  const ToolAllowlistSpec* spec = FindSpecById(tool_id);
  if (!spec)
    return out;

  auto add_if_nonempty = [&](const fs::path& p) {
    if (!p.empty() && p.is_absolute()) {
      out.push_back(p);
    }
  };

  // 1. Official Weasel registry WeaselRoot.
  if (tool_id == "official_weasel") {
    std::wstring root;
    if (ReadRegStringValue(HKEY_LOCAL_MACHINE, L"Software\\Rime\\Weasel",
                           L"WeaselRoot", &root)) {
      add_if_nonempty(fs::path(root) / spec->exe_basename);
    }
  }

  // 2. Windows App Paths registrations (HKCU & HKLM).
  const std::wstring app_path_key =
      std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\") +
      spec->exe_basename;
  for (HKEY hive : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
    std::wstring val;
    if (ReadRegStringValue(hive, app_path_key.c_str(), nullptr, &val)) {
      add_if_nonempty(fs::path(val));
    }
  }

  // 3. Conventional installation directories (bounded, no recursive scan, no CWD).
  std::wstring pf64, pf32, local_app;
  ReadKnownFolderPath(FOLDERID_ProgramFiles, &pf64);
  ReadKnownFolderPath(FOLDERID_ProgramFilesX86, &pf32);
  ReadKnownFolderPath(FOLDERID_LocalAppData, &local_app);

  if (tool_id == "official_weasel") {
    if (!pf32.empty())
      add_if_nonempty(fs::path(pf32) / L"Rime" / L"weasel" / spec->exe_basename);
    if (!pf64.empty())
      add_if_nonempty(fs::path(pf64) / L"Rime" / L"weasel" / spec->exe_basename);
  } else if (tool_id == "weasel_tune") {
    if (!local_app.empty()) {
      add_if_nonempty(fs::path(local_app) / L"Programs" / L"WeaselTune" /
                      spec->exe_basename);
      add_if_nonempty(fs::path(local_app) / L"WeaselTune" / spec->exe_basename);
    }
    if (!pf64.empty()) {
      add_if_nonempty(fs::path(pf64) / L"WeaselTune" / spec->exe_basename);
    }
  } else if (tool_id == "weasel_vision") {
    if (!local_app.empty()) {
      add_if_nonempty(fs::path(local_app) / L"Programs" / L"WeaselVision" /
                      spec->exe_basename);
      add_if_nonempty(fs::path(local_app) / L"WeaselVision" / spec->exe_basename);
    }
    if (!pf64.empty()) {
      add_if_nonempty(fs::path(pf64) / L"WeaselVision" / spec->exe_basename);
    }
  }

  return out;
}

bool InspectExecutableIdentity(const fs::path& exe_path,
                               const std::wstring& expected_basename,
                               ExternalToolExecutableIdentity* out_id) {
  if (!out_id || exe_path.empty() || !exe_path.is_absolute())
    return false;
  *out_id = ExternalToolExecutableIdentity{};

  const std::wstring actual_base = exe_path.filename().wstring();
  if (LowerWide(actual_base) != LowerWide(expected_basename))
    return false;

  HANDLE h = ::CreateFileW(
      exe_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
      nullptr, OPEN_EXISTING,
      FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (h == INVALID_HANDLE_VALUE)
    return false;
  struct Guard {
    HANDLE handle;
    ~Guard() {
      if (handle != INVALID_HANDLE_VALUE)
        ::CloseHandle(handle);
    }
  } guard{h};

  if (::GetFileType(h) != FILE_TYPE_DISK)
    return false;
  BY_HANDLE_FILE_INFORMATION info{};
  if (!::GetFileInformationByHandle(h, &info) ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    return false;
  }
  const uint64_t size =
      (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
  if (size == 0 || size > kMaxVerifiedToolExeBytes)
    return false;

  // Read full file (bounded) to compute SHA-256 identity so any substitution
  // between discovery and launch is caught reliably.
  std::string bytes;
  bytes.reserve(static_cast<size_t>((std::min<uint64_t>)(size, 4u * 1024u * 1024u)));
  char chunk[65536];
  for (;;) {
    DWORD got = 0;
    if (!::ReadFile(h, chunk, sizeof(chunk), &got, nullptr))
      return false;
    if (got == 0)
      break;
    bytes.append(chunk, got);
    if (bytes.size() > kMaxVerifiedToolExeBytes)
      return false;
  }
  if (bytes.size() != size)
    return false;

  std::string sha;
  if (!ComputeSha256HexString(bytes, &sha))
    return false;

  out_id->volume_serial = info.dwVolumeSerialNumber;
  out_id->file_index_high = info.nFileIndexHigh;
  out_id->file_index_low = info.nFileIndexLow;
  out_id->file_size = size;
  out_id->sha256 = std::move(sha);
  return true;
}

bool LaunchProcessDefault(const fs::path& exe_path,
                          const std::wstring& fixed_args,
                          DWORD* out_err) {
  if (out_err)
    *out_err = ERROR_SUCCESS;
  std::wstring cmdline = L"\"" + exe_path.wstring() + L"\"";
  if (!fixed_args.empty()) {
    cmdline += L" ";
    cmdline += fixed_args;
  }
  std::vector<wchar_t> cmd_buf(cmdline.begin(), cmdline.end());
  cmd_buf.push_back(L'\0');

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  const BOOL ok = ::CreateProcessW(exe_path.c_str(), cmd_buf.data(), nullptr,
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

const char* ExternalToolEvidenceString(ExternalToolDirectoryEvidence ev) {
  switch (ev) {
    case ExternalToolDirectoryEvidence::kVerified:
      return "verified";
    case ExternalToolDirectoryEvidence::kDocumentedDefault:
      return "documented_default";
    case ExternalToolDirectoryEvidence::kUnknown:
      return "unknown";
  }
  return "unknown";
}

const char* ExternalToolRelationString(ExternalToolDirectoryRelation rel) {
  switch (rel) {
    case ExternalToolDirectoryRelation::kSameAsHare:
      return "same";
    case ExternalToolDirectoryRelation::kDifferentFromHare:
      return "different";
    case ExternalToolDirectoryRelation::kUnknown:
      return "unknown";
  }
  return "unknown";
}

ExternalToolCatalog DiscoverExternalTools(
    const UserDirectoryResolution& hare_user_dir,
    const ExternalToolDiscoveryProvider& provider) {
  ExternalToolCatalog catalog;
  catalog.hare_user_dir = hare_user_dir.ok() ? hare_user_dir.path : fs::path();

  const UserDirectoryResolution weasel_dir =
      provider.resolve_weasel_user_dir ? provider.resolve_weasel_user_dir()
                                       : ResolveWeaselImportSource();

  std::wstring roaming_appdata;
  const bool have_roaming =
      provider.read_roaming_appdata
          ? provider.read_roaming_appdata(&roaming_appdata)
          : DefaultReadRoamingAppData(&roaming_appdata);
  const fs::path documented_rime_default =
      have_roaming && !roaming_appdata.empty()
          ? (fs::path(roaming_appdata) / L"Rime")
          : fs::path();

  for (const auto& spec : kToolSpecs) {
    const std::string tool_id(spec.tool_id);
    const std::vector<fs::path> candidates =
        provider.find_candidate_executables
            ? provider.find_candidate_executables(tool_id)
            : DefaultFindCandidates(tool_id);

    fs::path chosen_exe;
    ExternalToolExecutableIdentity identity;
    std::set<std::wstring> seen_paths;
    for (const auto& cand : candidates) {
      const std::wstring norm = LowerWide(cand.lexically_normal().wstring());
      if (!seen_paths.insert(norm).second)
        continue;
      if (InspectExecutableIdentity(cand, spec.exe_basename, &identity)) {
        chosen_exe = cand;
        break;
      }
    }
    if (chosen_exe.empty())
      continue;

    std::string token;
    if (!GenerateCsprngSessionToken("tool_", provider.fail_rng_for_test, &token))
      continue;

    ExternalToolInfo info;
    info.tool_id = tool_id;
    info.display_name = spec.display_name;
    info.launch_token = std::move(token);
    info.expected_basename = WideToAscii(spec.exe_basename);
    info.executable_path = chosen_exe;
    info.identity = std::move(identity);

    // Determine transparent target directory evidence per SPEC-STAGE9 §8.6.
    const fs::path verified_override =
        provider.read_verified_tool_target_dir
            ? provider.read_verified_tool_target_dir(tool_id)
            : fs::path();

    if (!verified_override.empty() && verified_override.is_absolute()) {
      info.target_directory = verified_override;
      info.evidence = ExternalToolDirectoryEvidence::kVerified;
    } else if (tool_id == "official_weasel") {
      if (weasel_dir.ok()) {
        info.target_directory = weasel_dir.path;
        info.evidence = (weasel_dir.origin == UserDirectoryOrigin::kExplicit)
                            ? ExternalToolDirectoryEvidence::kVerified
                            : ExternalToolDirectoryEvidence::kDocumentedDefault;
      } else {
        info.evidence = ExternalToolDirectoryEvidence::kUnknown;
      }
    } else if (tool_id == "weasel_tune") {
      if (!documented_rime_default.empty()) {
        info.target_directory = documented_rime_default;
        info.evidence = ExternalToolDirectoryEvidence::kDocumentedDefault;
      } else {
        info.evidence = ExternalToolDirectoryEvidence::kUnknown;
      }
    } else {
      // WeaselVision without verified config -> explicitly unknown!
      info.evidence = ExternalToolDirectoryEvidence::kUnknown;
    }

    if (info.target_directory.empty() || catalog.hare_user_dir.empty()) {
      info.relation = ExternalToolDirectoryRelation::kUnknown;
    } else if (PathsEqualOrdinal(info.target_directory, catalog.hare_user_dir)) {
      info.relation = ExternalToolDirectoryRelation::kSameAsHare;
    } else {
      info.relation = ExternalToolDirectoryRelation::kDifferentFromHare;
    }

    info.requires_confirmation =
        (info.relation != ExternalToolDirectoryRelation::kSameAsHare) ||
        (info.evidence != ExternalToolDirectoryEvidence::kVerified);

    catalog.tools.push_back(std::move(info));
  }

  return catalog;
}

ExternalToolLaunchResult LaunchExternalTool(
    const ExternalToolCatalog& catalog,
    const std::string& launch_token,
    bool user_acknowledged_warning,
    const ExternalToolLaunchHooks& hooks) {
  ExternalToolLaunchResult res;
  if (!IsValidOpaqueSessionToken(launch_token)) {
    res.code = "validation_failed";
    res.diagnostic = "Invalid external tool launch token";
    return res;
  }

  const ExternalToolInfo* matched = nullptr;
  for (const auto& t : catalog.tools) {
    if (t.launch_token == launch_token) {
      matched = &t;
      break;
    }
  }
  if (!matched) {
    res.code = "conflict";
    res.diagnostic = "Stale or unknown external tool launch token";
    return res;
  }

  const ToolAllowlistSpec* spec = FindSpecById(matched->tool_id);
  if (!spec) {
    res.code = "validation_failed";
    res.diagnostic = "Tool ID is not in static allowlist";
    return res;
  }

  if (matched->requires_confirmation && !user_acknowledged_warning) {
    res.code = "validation_failed";
    res.diagnostic =
        "Explicit acknowledgement is required for different or unconfirmed "
        "target directory";
    return res;
  }

  // Revalidate executable identity & allowlisted basename immediately before
  // launch so substituted or tampered executables are strictly rejected.
  ExternalToolExecutableIdentity current_id;
  if (!InspectExecutableIdentity(matched->executable_path, spec->exe_basename,
                                 &current_id)) {
    res.code = "conflict";
    res.diagnostic = "External tool executable is missing, unsafe, or renamed";
    return res;
  }
  if (current_id.volume_serial != matched->identity.volume_serial ||
      current_id.file_index_high != matched->identity.file_index_high ||
      current_id.file_index_low != matched->identity.file_index_low ||
      current_id.file_size != matched->identity.file_size ||
      current_id.sha256 != matched->identity.sha256) {
    res.code = "conflict";
    res.diagnostic =
        "External tool executable changed on disk since discovery";
    return res;
  }

  DWORD win_err = ERROR_SUCCESS;
  const std::wstring fixed_args(spec->fixed_args);
  const bool launched =
      hooks.launch_process
          ? hooks.launch_process(matched->executable_path, fixed_args, &win_err)
          : LaunchProcessDefault(matched->executable_path, fixed_args, &win_err);
  if (!launched) {
    res.code = "tool_launch_failed";
    res.win32_error = win_err;
    res.diagnostic = "Failed to launch external tool process";
    return res;
  }

  res.ok = true;
  res.code = "ok";
  return res;
}

}  // namespace hare
