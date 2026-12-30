// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <windows.h>
#include <shlobj.h>

#include <cctype>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

// Header-only Windows user-directory resolver for Hare.
//
// Usable from Setup, TSF (hare.dll / harex64.dll), WeaselUI, Server, Deployer
// and tests without pulling in librime or third-party dependencies.
//
// Resolution contract:
// - Default location when Hare RimeUserDir is absent or empty: %APPDATA%\Hare.
// - Explicit REG_SZ: returned verbatim without normalization or rewriting.
// - Explicit REG_EXPAND_SZ: expanded for runtime use while preserving the raw
//   registry value and type.
// - Access denied, malformed registry type/data, or failed expansion: reported
//   as an explicit error with an empty path (never silently falls back to CWD
//   or another directory).

namespace hare {

constexpr const wchar_t* kHareRegistrySubkey = L"Software\\Rime\\Hare";
constexpr const wchar_t* kWeaselRegistrySubkey = L"Software\\Rime\\Weasel";
constexpr const wchar_t* kUserDirValueName = L"RimeUserDir";
constexpr const wchar_t* kHareDefaultFolderName = L"Hare";
constexpr const wchar_t* kWeaselDefaultFolderName = L"Rime";

enum class UserDirectoryOrigin {
  kDefault = 0,
  kExplicit = 1,
};

enum class UserDirectoryError {
  kNone = 0,
  kAccessDenied,
  kMalformedValue,
  kExpandFailed,
  kKnownFolderFailed,
  kInvalidPath,
  kCreateFailed,
};

struct UserDirectoryResolution {
  std::filesystem::path path;
  std::wstring raw_registry_value;
  DWORD raw_registry_type = REG_NONE;
  bool has_registry_value = false;
  UserDirectoryOrigin origin = UserDirectoryOrigin::kDefault;
  UserDirectoryError error = UserDirectoryError::kNone;

  bool ok() const {
    return error == UserDirectoryError::kNone && !path.empty();
  }
};

struct DirectoryStatus {
  bool ok = false;
  UserDirectoryError error = UserDirectoryError::kNone;
  DWORD win32_error = 0;
};

struct RawRegistryDirectoryValue {
  bool found = false;
  LSTATUS status = ERROR_SUCCESS;
  DWORD type = REG_NONE;
  std::wstring value;
  bool malformed = false;
};

using RegistryDirectoryReader = std::function<RawRegistryDirectoryValue()>;
using RoamingAppDataReader = std::function<bool(std::wstring* out_path)>;
using EnvStringExpander =
    std::function<bool(const std::wstring& input, std::wstring* out_expanded)>;

inline bool DefaultReadRoamingAppData(std::wstring* out_path) {
  if (!out_path)
    return false;
  out_path->clear();
  PWSTR raw = nullptr;
  const HRESULT hr =
      ::SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &raw);
  if (FAILED(hr) || !raw || raw[0] == L'\0') {
    if (raw)
      ::CoTaskMemFree(raw);
    return false;
  }
  *out_path = raw;
  ::CoTaskMemFree(raw);
  return !out_path->empty();
}

inline bool DefaultExpandEnvironmentString(const std::wstring& input,
                                           std::wstring* out_expanded) {
  if (!out_expanded)
    return false;
  out_expanded->clear();
  if (input.empty())
    return false;
  const DWORD needed = ::ExpandEnvironmentStringsW(input.c_str(), nullptr, 0);
  if (needed == 0 || needed > 32768u)
    return false;
  std::wstring buf(needed, L'\0');
  const DWORD written =
      ::ExpandEnvironmentStringsW(input.c_str(), &buf[0], needed);
  if (written == 0 || written > needed)
    return false;
  // written includes the terminating NUL when it succeeds.
  while (!buf.empty() && buf.back() == L'\0')
    buf.pop_back();
  if (buf.empty())
    return false;
  *out_expanded = std::move(buf);
  return true;
}

inline RawRegistryDirectoryValue ReadRegistryDirectoryValue(
    HKEY root_key,
    const wchar_t* subkey,
    const wchar_t* value_name) {
  RawRegistryDirectoryValue result;
  HKEY hkey = nullptr;
  const LSTATUS open_st =
      ::RegOpenKeyExW(root_key, subkey, 0, KEY_QUERY_VALUE, &hkey);
  if (open_st == ERROR_FILE_NOT_FOUND || open_st == ERROR_PATH_NOT_FOUND) {
    result.found = false;
    result.status = ERROR_SUCCESS;
    return result;
  }
  if (open_st != ERROR_SUCCESS) {
    result.status = open_st;
    return result;
  }

  struct KeyCloser {
    HKEY key;
    ~KeyCloser() {
      if (key)
        ::RegCloseKey(key);
    }
  } closer{hkey};

  DWORD type = REG_NONE;
  DWORD byte_len = 0;
  LSTATUS query_st =
      ::RegQueryValueExW(hkey, value_name, nullptr, &type, nullptr, &byte_len);
  if (query_st == ERROR_FILE_NOT_FOUND) {
    result.found = false;
    result.status = ERROR_SUCCESS;
    return result;
  }
  if (query_st != ERROR_SUCCESS) {
    result.status = query_st;
    return result;
  }

  result.found = true;
  result.type = type;
  if (type != REG_SZ && type != REG_EXPAND_SZ) {
    result.malformed = true;
    return result;
  }
  if (byte_len == 0) {
    result.value.clear();
    return result;
  }
  if ((byte_len % sizeof(wchar_t)) != 0 || byte_len > 65536u) {
    result.malformed = true;
    return result;
  }

  // Re-query in a small loop in case the value grows concurrently.
  std::vector<wchar_t> buf;
  for (int attempt = 0; attempt < 4; ++attempt) {
    buf.assign(byte_len / sizeof(wchar_t) + 1u, L'\0');
    DWORD actual_bytes = static_cast<DWORD>((buf.size() - 1u) * sizeof(wchar_t));
    DWORD actual_type = REG_NONE;
    query_st = ::RegQueryValueExW(hkey, value_name, nullptr, &actual_type,
                                  reinterpret_cast<LPBYTE>(buf.data()),
                                  &actual_bytes);
    if (query_st == ERROR_MORE_DATA) {
      if ((actual_bytes % sizeof(wchar_t)) != 0 || actual_bytes > 65536u) {
        result.malformed = true;
        return result;
      }
      byte_len = actual_bytes;
      continue;
    }
    if (query_st != ERROR_SUCCESS) {
      result.status = query_st;
      return result;
    }
    if (actual_type != REG_SZ && actual_type != REG_EXPAND_SZ) {
      result.type = actual_type;
      result.malformed = true;
      return result;
    }
    if ((actual_bytes % sizeof(wchar_t)) != 0) {
      result.malformed = true;
      return result;
    }
    result.type = actual_type;
    size_t wchar_count = actual_bytes / sizeof(wchar_t);
    while (wchar_count > 0 && buf[wchar_count - 1u] == L'\0')
      --wchar_count;
    // Reject embedded NUL characters inside a REG_SZ / REG_EXPAND_SZ value.
    for (size_t i = 0; i < wchar_count; ++i) {
      if (buf[i] == L'\0') {
        result.malformed = true;
        return result;
      }
    }
    result.value.assign(buf.data(), wchar_count);
    return result;
  }

  result.status = ERROR_MORE_DATA;
  return result;
}

inline bool IsValidCustomUserDirectoryInput(const std::wstring& input) {
  if (input.empty())
    return false;
  bool any_non_space = false;
  for (wchar_t ch : input) {
    if (ch < 0x20u)
      return false;
    if (ch != L' ' && ch != L'\t')
      any_non_space = true;
  }
  if (!any_non_space)
    return false;
  // Require an absolute path (drive letter or UNC) so a malformed entry cannot
  // resolve relative to the process's current working directory.
  const std::filesystem::path p(input);
  return p.is_absolute();
}

// Validates InstallOptionsDlg custom directory input while allowing an
// unmodified pre-existing REG_EXPAND_SZ value (e.g. %APPDATA%\MyRime) to pass
// through unchanged when its expanded form is a valid absolute path (M1).
inline bool AcceptCustomUserDirectoryInput(
    const std::wstring& input,
    const std::wstring& original_raw,
    DWORD original_type,
    const EnvStringExpander& expand_env = DefaultExpandEnvironmentString) {
  if (!original_raw.empty() && input == original_raw) {
    if (original_type == REG_EXPAND_SZ) {
      std::wstring expanded;
      if (!expand_env || !expand_env(original_raw, &expanded) ||
          expanded.empty()) {
        return false;
      }
      return IsValidCustomUserDirectoryInput(expanded);
    }
    if (original_type == REG_SZ) {
      return IsValidCustomUserDirectoryInput(original_raw);
    }
  }
  return IsValidCustomUserDirectoryInput(input);
}

inline UserDirectoryResolution ResolveUserDirectoryWithProvider(
    const RegistryDirectoryReader& read_registry,
    const RoamingAppDataReader& read_roaming_appdata,
    const wchar_t* default_folder_name,
    const EnvStringExpander& expand_env = DefaultExpandEnvironmentString) {
  UserDirectoryResolution out;

  const RawRegistryDirectoryValue reg =
      read_registry ? read_registry() : RawRegistryDirectoryValue{};
  if (reg.status == ERROR_ACCESS_DENIED) {
    out.error = UserDirectoryError::kAccessDenied;
    return out;
  }
  if (reg.status != ERROR_SUCCESS) {
    out.error = UserDirectoryError::kMalformedValue;
    return out;
  }
  if (reg.malformed) {
    out.has_registry_value = reg.found;
    out.raw_registry_type = reg.type;
    out.error = UserDirectoryError::kMalformedValue;
    return out;
  }

  if (reg.found) {
    out.has_registry_value = true;
    out.raw_registry_type = reg.type;
    out.raw_registry_value = reg.value;
    if (!reg.value.empty()) {
      out.origin = UserDirectoryOrigin::kExplicit;
      if (reg.type == REG_EXPAND_SZ) {
        std::wstring expanded;
        if (!expand_env || !expand_env(reg.value, &expanded) ||
            expanded.empty()) {
          out.error = UserDirectoryError::kExpandFailed;
          return out;
        }
        const std::filesystem::path expanded_path(expanded);
        if (!expanded_path.is_absolute()) {
          out.error = UserDirectoryError::kInvalidPath;
          return out;
        }
        out.path = expanded_path;
        return out;
      }
      const std::filesystem::path explicit_path(reg.value);
      if (!explicit_path.is_absolute()) {
        out.error = UserDirectoryError::kInvalidPath;
        return out;
      }
      out.path = explicit_path;
      return out;
    }
  }

  // Absent or empty string selects the default roaming AppData subdirectory.
  out.origin = UserDirectoryOrigin::kDefault;
  std::wstring roaming;
  if (!read_roaming_appdata || !read_roaming_appdata(&roaming) ||
      roaming.empty()) {
    out.error = UserDirectoryError::kKnownFolderFailed;
    return out;
  }
  out.path = std::filesystem::path(roaming) / default_folder_name;
  return out;
}

inline UserDirectoryResolution ResolveHareUserDirectory() {
  return ResolveUserDirectoryWithProvider(
      []() {
        return ReadRegistryDirectoryValue(
            HKEY_CURRENT_USER, kHareRegistrySubkey, kUserDirValueName);
      },
      DefaultReadRoamingAppData, kHareDefaultFolderName);
}

inline UserDirectoryResolution ResolveWeaselImportSource() {
  return ResolveUserDirectoryWithProvider(
      []() {
        return ReadRegistryDirectoryValue(
            HKEY_CURRENT_USER, kWeaselRegistrySubkey, kUserDirValueName);
      },
      DefaultReadRoamingAppData, kWeaselDefaultFolderName);
}

inline DirectoryStatus EnsureHareUserDirectory(
    const UserDirectoryResolution& resolution) {
  DirectoryStatus status;
  if (!resolution.ok()) {
    status.ok = false;
    status.error = resolution.error == UserDirectoryError::kNone
                       ? UserDirectoryError::kInvalidPath
                       : resolution.error;
    return status;
  }
  if (!resolution.path.is_absolute()) {
    status.ok = false;
    status.error = UserDirectoryError::kInvalidPath;
    return status;
  }

  std::error_code ec;
  std::filesystem::create_directories(resolution.path, ec);
  if (ec) {
    status.ok = false;
    status.error = UserDirectoryError::kCreateFailed;
    status.win32_error = static_cast<DWORD>(ec.value());
    return status;
  }

  const DWORD attrs = ::GetFileAttributesW(resolution.path.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES ||
      (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
    status.ok = false;
    status.error = UserDirectoryError::kCreateFailed;
    status.win32_error = ::GetLastError();
    return status;
  }
  status.ok = true;
  status.error = UserDirectoryError::kNone;
  return status;
}

// Splits a normalized path into whole components (root + segments) for Windows
// ordinal case-insensitive comparison. Strips leading \\?\ prefix when present
// so handle-derived final paths compare cleanly against lexical paths.
inline std::vector<std::wstring> SplitNormalizedPathComponents(
    const std::filesystem::path& path) {
  std::wstring raw = path.lexically_normal().wstring();
  if (raw.rfind(L"\\\\?\\UNC\\", 0) == 0) {
    raw = L"\\\\" + raw.substr(8);
  } else if (raw.rfind(L"\\\\?\\", 0) == 0) {
    raw = raw.substr(4);
  }
  const std::filesystem::path clean(raw);
  std::vector<std::wstring> parts;
  for (const auto& part : clean) {
    const std::wstring s = part.wstring();
    if (s.empty() || s == L"\\" || s == L"/" || s == L".")
      continue;
    parts.push_back(s);
  }
  return parts;
}

inline bool EqualPathComponentOrdinal(const std::wstring& a,
                                      const std::wstring& b) {
  if (a.size() != b.size())
    return false;
  return ::CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()),
                                b.c_str(), static_cast<int>(b.size()),
                                TRUE) == CSTR_EQUAL;
}

// Returns true if `a` and `b` are identical or one is an ancestor of the other
// using whole-component Windows ordinal case-insensitive comparison.
// Sibling prefixes such as "...\Hare" and "...\HareBackup" return false.
inline bool PathsOverlapOrdinal(const std::filesystem::path& a,
                                const std::filesystem::path& b) {
  const auto pa = SplitNormalizedPathComponents(a);
  const auto pb = SplitNormalizedPathComponents(b);
  if (pa.empty() || pb.empty())
    return false;
  const size_t min_len = pa.size() < pb.size() ? pa.size() : pb.size();
  for (size_t i = 0; i < min_len; ++i) {
    if (!EqualPathComponentOrdinal(pa[i], pb[i]))
      return false;
  }
  return true;
}

inline bool PathsEqualOrdinal(const std::filesystem::path& a,
                              const std::filesystem::path& b) {
  const auto pa = SplitNormalizedPathComponents(a);
  const auto pb = SplitNormalizedPathComponents(b);
  if (pa.empty() || pa.size() != pb.size())
    return false;
  for (size_t i = 0; i < pa.size(); ++i) {
    if (!EqualPathComponentOrdinal(pa[i], pb[i]))
      return false;
  }
  return true;
}

}  // namespace hare
