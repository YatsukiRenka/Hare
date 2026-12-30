// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <HareUserDirectory.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace hare {

enum class ExternalToolDirectoryEvidence {
  kVerified = 0,
  kDocumentedDefault,
  kUnknown,
};

enum class ExternalToolDirectoryRelation {
  kSameAsHare = 0,
  kDifferentFromHare,
  kUnknown,
};

const char* ExternalToolEvidenceString(ExternalToolDirectoryEvidence ev);
const char* ExternalToolRelationString(ExternalToolDirectoryRelation rel);

struct ExternalToolExecutableIdentity {
  DWORD volume_serial = 0;
  DWORD file_index_high = 0;
  DWORD file_index_low = 0;
  uint64_t file_size = 0;
  std::string sha256;
};

struct ExternalToolInfo {
  std::string tool_id;
  std::string display_name;
  std::string launch_token;
  std::string expected_basename;
  std::filesystem::path executable_path;
  std::filesystem::path target_directory;
  ExternalToolDirectoryEvidence evidence =
      ExternalToolDirectoryEvidence::kUnknown;
  ExternalToolDirectoryRelation relation =
      ExternalToolDirectoryRelation::kUnknown;
  bool requires_confirmation = true;
  ExternalToolExecutableIdentity identity;
};

struct ExternalToolCatalog {
  std::filesystem::path hare_user_dir;
  std::vector<ExternalToolInfo> tools;
};

// Injectable provider for deterministic bounded discovery without touching the
// live host registry or drive roots during tests.
struct ExternalToolDiscoveryProvider {
  // Resolves official Weasel user dir (HKCU\Software\Rime\Weasel\RimeUserDir or
  // %APPDATA%\Rime).
  std::function<UserDirectoryResolution()> resolve_weasel_user_dir;
  // Returns Roaming AppData path (for documented defaults).
  std::function<bool(std::wstring* out)> read_roaming_appdata;
  // Returns candidate executable paths for a given tool_id ("official_weasel",
  // "weasel_tune", "weasel_vision"). Bounded allowlist only.
  std::function<std::vector<std::filesystem::path>(const std::string& tool_id)>
      find_candidate_executables;
  // Optional verified target directory override for a tool (e.g. from a
  // verified tool config). Empty path means fall back to tool's default rule.
  std::function<std::filesystem::path(const std::string& tool_id)>
      read_verified_tool_target_dir;
  bool fail_rng_for_test = false;
};

struct ExternalToolLaunchHooks {
  // Optional test override for CreateProcessW execution.
  std::function<bool(const std::filesystem::path& exe_path,
                     const std::wstring& fixed_args,
                     DWORD* out_win32_error)>
      launch_process;
};

struct ExternalToolLaunchResult {
  bool ok = false;
  std::string code;  // "ok", "tool_launch_failed", "conflict", "validation_failed"
  std::string diagnostic;
  DWORD win32_error = 0;
};

// Bounded allowlisted discovery for official WeaselDeployer.exe,
// WeaselTune.exe, and weasel-gpui.exe (SPEC-STAGE9 §8.6).
ExternalToolCatalog DiscoverExternalTools(
    const UserDirectoryResolution& hare_user_dir,
    const ExternalToolDiscoveryProvider& provider = {});

// Revalidates session launch token, executable allowlisted basename, regular
// non-reparse file status, BY_HANDLE_FILE_INFORMATION identity, and SHA-256
// immediately before launching with a fixed argument vector.
ExternalToolLaunchResult LaunchExternalTool(
    const ExternalToolCatalog& catalog,
    const std::string& launch_token,
    bool user_acknowledged_warning,
    const ExternalToolLaunchHooks& hooks = {});

}  // namespace hare
