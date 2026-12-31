// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <windows.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace hare::setup {

bool IsNumericOldSuffix(const std::wstring& filename,
                        const std::wstring& target_filename);

bool ComputeFileSha256(const std::wstring& path,
                       std::array<uint8_t, 32>* out_digest);

bool AreFilesIdentical(const std::wstring& path_a, const std::wstring& path_b);

// Deletes unlocked <target>.old.<digits> files. Returns true iff at least one
// matching numeric backup remains locked on disk.
bool CleanupOldFiles(const std::wstring& target_path);

// Copies src to dest, skipping replacement when bytes match via size + SHA-256,
// and retiring locked destinations to numeric <dest>.old.<digits> backups.
// *reboot_required is a monotonic latch (only set to true, never cleared).
bool CopyFileWithRetire(const std::wstring& src,
                        const std::wstring& dest,
                        bool* reboot_required = nullptr,
                        bool schedule_reboot_delete = true);

// Deletes file, retiring locked files to numeric <file>.old.<digits> backups.
// *reboot_required is a monotonic latch (only set to true, never cleared).
bool DeleteFileWithRetire(const std::wstring& file,
                          bool* reboot_required = nullptr,
                          bool schedule_reboot_delete = true);

bool MatchesTargetImageName(const std::wstring& exe_name,
                            const std::vector<std::wstring>& target_names);

// Gracefully closes matching processes (excluding the current PID), waits up
// to graceful_timeout_ms, terminates survivors within terminate_timeout_ms, and
// confirms zero matching processes remain.
bool StopProcessesByImageNames(const std::vector<std::wstring>& target_names,
                               DWORD graceful_timeout_ms = 5000,
                               DWORD terminate_timeout_ms = 3000);

bool StopHareRuntimeProcesses(DWORD graceful_timeout_ms = 5000,
                              DWORD terminate_timeout_ms = 3000);

}  // namespace hare::setup
