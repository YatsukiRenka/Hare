// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "SetupFileOps.h"

#include <bcrypt.h>
#include <tlhelp32.h>

#include <algorithm>
#include <climits>

namespace hare::setup {
namespace {

constexpr DWORD kHashChunkBytes = 64 * 1024;
constexpr int kSequentialRetireLimit = 1000;
constexpr int kFallbackRetireAttempts = 64;

class ScopedHandle {
 public:
  explicit ScopedHandle(HANDLE handle = nullptr) : handle_(handle) {}
  ~ScopedHandle() { reset(); }

  ScopedHandle(const ScopedHandle&) = delete;
  ScopedHandle& operator=(const ScopedHandle&) = delete;

  HANDLE get() const { return handle_; }
  bool valid() const {
    return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE;
  }

  void reset(HANDLE next = nullptr) {
    if (valid()) {
      ::CloseHandle(handle_);
    }
    handle_ = next;
  }

 private:
  HANDLE handle_;
};

class ScopedFindHandle {
 public:
  explicit ScopedFindHandle(HANDLE handle = INVALID_HANDLE_VALUE)
      : handle_(handle) {}
  ~ScopedFindHandle() {
    if (valid()) {
      ::FindClose(handle_);
    }
  }

  ScopedFindHandle(const ScopedFindHandle&) = delete;
  ScopedFindHandle& operator=(const ScopedFindHandle&) = delete;

  HANDLE get() const { return handle_; }
  bool valid() const {
    return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE;
  }

 private:
  HANDLE handle_;
};

class ScopedAlgHandle {
 public:
  explicit ScopedAlgHandle(BCRYPT_ALG_HANDLE handle = nullptr)
      : handle_(handle) {}
  ~ScopedAlgHandle() {
    if (handle_ != nullptr) {
      ::BCryptCloseAlgorithmProvider(handle_, 0);
    }
  }

  ScopedAlgHandle(const ScopedAlgHandle&) = delete;
  ScopedAlgHandle& operator=(const ScopedAlgHandle&) = delete;

  BCRYPT_ALG_HANDLE get() const { return handle_; }
  BCRYPT_ALG_HANDLE* addr() { return &handle_; }

 private:
  BCRYPT_ALG_HANDLE handle_;
};

class ScopedHashHandle {
 public:
  explicit ScopedHashHandle(BCRYPT_HASH_HANDLE handle = nullptr)
      : handle_(handle) {}
  ~ScopedHashHandle() {
    if (handle_ != nullptr) {
      ::BCryptDestroyHash(handle_);
    }
  }

  ScopedHashHandle(const ScopedHashHandle&) = delete;
  ScopedHashHandle& operator=(const ScopedHashHandle&) = delete;

  BCRYPT_HASH_HANDLE get() const { return handle_; }
  BCRYPT_HASH_HANDLE* addr() { return &handle_; }

 private:
  BCRYPT_HASH_HANDLE handle_;
};

ScopedHandle OpenFileForRead(const std::wstring& path) {
  return ScopedHandle(::CreateFileW(
      path.c_str(), GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
      nullptr));
}

bool ComputeHandleSha256(HANDLE file, std::array<uint8_t, 32>* out_digest) {
  if (out_digest == nullptr) {
    return false;
  }

  ScopedAlgHandle alg;
  if (!BCRYPT_SUCCESS(::BCryptOpenAlgorithmProvider(
          alg.addr(), BCRYPT_SHA256_ALGORITHM, nullptr, 0))) {
    return false;
  }

  DWORD obj_len = 0;
  DWORD cb_data = 0;
  if (!BCRYPT_SUCCESS(::BCryptGetProperty(
          alg.get(), BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_len),
          sizeof(obj_len), &cb_data, 0)) ||
      obj_len == 0) {
    return false;
  }

  DWORD hash_len = 0;
  if (!BCRYPT_SUCCESS(::BCryptGetProperty(
          alg.get(), BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hash_len),
          sizeof(hash_len), &cb_data, 0)) ||
      hash_len != out_digest->size()) {
    return false;
  }

  std::vector<BYTE> hash_obj(obj_len);
  ScopedHashHandle hash;
  if (!BCRYPT_SUCCESS(::BCryptCreateHash(alg.get(), hash.addr(),
                                         hash_obj.data(), obj_len, nullptr, 0,
                                         0))) {
    return false;
  }

  std::vector<BYTE> buffer(kHashChunkBytes);
  while (true) {
    DWORD bytes_read = 0;
    if (!::ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()),
                    &bytes_read, nullptr)) {
      return false;
    }
    if (bytes_read == 0) {
      break;
    }
    if (!BCRYPT_SUCCESS(
            ::BCryptHashData(hash.get(), buffer.data(), bytes_read, 0))) {
      return false;
    }
  }

  return BCRYPT_SUCCESS(::BCryptFinishHash(hash.get(), out_digest->data(),
                                           hash_len, 0)) != FALSE;
}

bool RetireLockedFile(const std::wstring& target, bool schedule_reboot_delete) {
  auto try_move = [schedule_reboot_delete, &target](
                      const std::wstring& candidate, bool* abort_early) {
    if (::MoveFileExW(target.c_str(), candidate.c_str(),
                      MOVEFILE_REPLACE_EXISTING)) {
      if (schedule_reboot_delete) {
        ::MoveFileExW(candidate.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
      }
      return true;
    }
    const DWORD err = ::GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
      *abort_early = true;
    }
    return false;
  };

  bool abort_early = false;
  for (int i = 0; i < kSequentialRetireLimit; ++i) {
    const std::wstring candidate = target + L".old." + std::to_wstring(i);
    if (try_move(candidate, &abort_early)) {
      return true;
    }
    if (abort_early) {
      return false;
    }
  }

  const ULONGLONG tick = ::GetTickCount64();
  const DWORD pid = ::GetCurrentProcessId();
  const std::wstring stem =
      target + L".old." + std::to_wstring(tick) + std::to_wstring(pid);
  for (int attempt = 0; attempt < kFallbackRetireAttempts; ++attempt) {
    const std::wstring candidate = stem + std::to_wstring(attempt);
    if (try_move(candidate, &abort_early)) {
      return true;
    }
    if (abort_early) {
      return false;
    }
  }
  return false;
}

bool FindMatchingProcessIds(const std::vector<std::wstring>& target_names,
                            std::vector<DWORD>* out_pids) {
  out_pids->clear();
  ScopedHandle snapshot(::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
  if (!snapshot.valid()) {
    return false;
  }

  const DWORD current_pid = ::GetCurrentProcessId();
  PROCESSENTRY32W entry = {};
  entry.dwSize = sizeof(entry);
  if (!::Process32FirstW(snapshot.get(), &entry)) {
    return ::GetLastError() == ERROR_NO_MORE_FILES;
  }

  do {
    if (entry.th32ProcessID == 0 || entry.th32ProcessID == current_pid) {
      continue;
    }
    if (MatchesTargetImageName(entry.szExeFile, target_names)) {
      out_pids->push_back(entry.th32ProcessID);
    }
  } while (::Process32NextW(snapshot.get(), &entry));

  return true;
}

struct CloseWindowContext {
  const std::vector<DWORD>* pids;
};

BOOL CALLBACK PostCloseToMatchingWindows(HWND hwnd, LPARAM lparam) {
  const auto* ctx = reinterpret_cast<const CloseWindowContext*>(lparam);
  DWORD wnd_pid = 0;
  ::GetWindowThreadProcessId(hwnd, &wnd_pid);
  if (std::find(ctx->pids->begin(), ctx->pids->end(), wnd_pid) !=
      ctx->pids->end()) {
    ::PostMessageW(hwnd, WM_CLOSE, 0, 0);
  }
  return TRUE;
}

}  // namespace

bool IsNumericOldSuffix(const std::wstring& filename,
                        const std::wstring& target_filename) {
  if (target_filename.empty()) {
    return false;
  }

  const std::wstring prefix = target_filename + L".old.";
  if (filename.size() <= prefix.size() ||
      prefix.size() > static_cast<size_t>(INT_MAX)) {
    return false;
  }

  const int prefix_len = static_cast<int>(prefix.size());
  if (::CompareStringOrdinal(filename.c_str(), prefix_len, prefix.c_str(),
                             prefix_len, TRUE) != CSTR_EQUAL) {
    return false;
  }

  for (size_t i = prefix.size(); i < filename.size(); ++i) {
    const wchar_t ch = filename[i];
    if (ch < L'0' || ch > L'9') {
      return false;
    }
  }
  return true;
}

bool ComputeFileSha256(const std::wstring& path,
                       std::array<uint8_t, 32>* out_digest) {
  if (path.empty() || out_digest == nullptr) {
    return false;
  }
  ScopedHandle file = OpenFileForRead(path);
  if (!file.valid()) {
    return false;
  }
  return ComputeHandleSha256(file.get(), out_digest);
}

bool AreFilesIdentical(const std::wstring& path_a, const std::wstring& path_b) {
  if (path_a.empty() || path_b.empty()) {
    return false;
  }

  ScopedHandle file_a = OpenFileForRead(path_a);
  if (!file_a.valid()) {
    return false;
  }
  ScopedHandle file_b = OpenFileForRead(path_b);
  if (!file_b.valid()) {
    return false;
  }

  LARGE_INTEGER size_a = {};
  LARGE_INTEGER size_b = {};
  if (!::GetFileSizeEx(file_a.get(), &size_a) ||
      !::GetFileSizeEx(file_b.get(), &size_b)) {
    return false;
  }
  if (size_a.QuadPart != size_b.QuadPart) {
    return false;
  }

  std::array<uint8_t, 32> digest_a = {};
  std::array<uint8_t, 32> digest_b = {};
  if (!ComputeHandleSha256(file_a.get(), &digest_a) ||
      !ComputeHandleSha256(file_b.get(), &digest_b)) {
    return false;
  }
  return digest_a == digest_b;
}

bool CleanupOldFiles(const std::wstring& target_path) {
  if (target_path.empty()) {
    return false;
  }

  const size_t sep = target_path.find_last_of(L"\\/");
  const std::wstring dir =
      (sep == std::wstring::npos) ? std::wstring() : target_path.substr(0, sep + 1);
  const std::wstring target_filename =
      (sep == std::wstring::npos) ? target_path : target_path.substr(sep + 1);
  if (target_filename.empty()) {
    return false;
  }

  const std::wstring pattern = target_path + L".old.*";
  WIN32_FIND_DATAW ffd = {};
  ScopedFindHandle find(::FindFirstFileW(pattern.c_str(), &ffd));
  if (!find.valid()) {
    return false;
  }

  bool locked_remaining = false;
  do {
    if ((ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
      continue;
    }
    if (!IsNumericOldSuffix(ffd.cFileName, target_filename)) {
      continue;
    }
    const std::wstring candidate = dir + ffd.cFileName;
    if (!::DeleteFileW(candidate.c_str())) {
      const DWORD err = ::GetLastError();
      if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
        locked_remaining = true;
      }
    }
  } while (::FindNextFileW(find.get(), &ffd));

  return locked_remaining;
}

bool CopyFileWithRetire(const std::wstring& src,
                        const std::wstring& dest,
                        bool* reboot_required,
                        bool schedule_reboot_delete) {
  if (src.empty() || dest.empty()) {
    return false;
  }

  // Never retire an existing destination when source is missing or a directory.
  const DWORD src_attr = ::GetFileAttributesW(src.c_str());
  if (src_attr == INVALID_FILE_ATTRIBUTES ||
      (src_attr & FILE_ATTRIBUTE_DIRECTORY) != 0) {
    return false;
  }

  const DWORD dest_attr = ::GetFileAttributesW(dest.c_str());
  if (dest_attr != INVALID_FILE_ATTRIBUTES &&
      (dest_attr & FILE_ATTRIBUTE_DIRECTORY) == 0 &&
      AreFilesIdentical(src, dest)) {
    if (CleanupOldFiles(dest) && reboot_required != nullptr) {
      *reboot_required = true;
    }
    return true;
  }

  if (::CopyFileW(src.c_str(), dest.c_str(), FALSE)) {
    if (CleanupOldFiles(dest) && reboot_required != nullptr) {
      *reboot_required = true;
    }
    return true;
  }

  if (::GetFileAttributesW(dest.c_str()) == INVALID_FILE_ATTRIBUTES) {
    return false;
  }

  // Clean unlocked backups before retiring so NTFS delete-sharing doesn't
  // unlink the newly retired target during the same call.
  CleanupOldFiles(dest);
  if (!RetireLockedFile(dest, schedule_reboot_delete)) {
    return false;
  }
  if (reboot_required != nullptr) {
    *reboot_required = true;
  }
  return ::CopyFileW(src.c_str(), dest.c_str(), FALSE) != FALSE;
}

bool DeleteFileWithRetire(const std::wstring& file,
                          bool* reboot_required,
                          bool schedule_reboot_delete) {
  if (file.empty()) {
    return false;
  }

  if (!::DeleteFileW(file.c_str())) {
    const DWORD err = ::GetLastError();
    if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
      // Clean older unlocked backups before retiring the currently locked file.
      CleanupOldFiles(file);
      if (!RetireLockedFile(file, schedule_reboot_delete)) {
        return false;
      }
      if (reboot_required != nullptr) {
        *reboot_required = true;
      }
      return true;
    }
  }

  if (CleanupOldFiles(file) && reboot_required != nullptr) {
    *reboot_required = true;
  }
  return true;
}

bool MatchesTargetImageName(const std::wstring& exe_name,
                            const std::vector<std::wstring>& target_names) {
  if (exe_name.empty() || exe_name.size() > static_cast<size_t>(INT_MAX)) {
    return false;
  }

  const int exe_len = static_cast<int>(exe_name.size());
  for (const auto& target : target_names) {
    if (target.empty() || target.size() > static_cast<size_t>(INT_MAX)) {
      continue;
    }
    if (::CompareStringOrdinal(exe_name.c_str(), exe_len, target.c_str(),
                               static_cast<int>(target.size()),
                               TRUE) == CSTR_EQUAL) {
      return true;
    }
  }
  return false;
}

bool StopProcessesByImageNames(const std::vector<std::wstring>& target_names,
                               DWORD graceful_timeout_ms,
                               DWORD terminate_timeout_ms) {
  if (target_names.empty()) {
    return true;
  }

  std::vector<DWORD> pids;
  if (!FindMatchingProcessIds(target_names, &pids)) {
    return false;
  }
  if (pids.empty()) {
    return true;
  }

  CloseWindowContext ctx{&pids};
  ::EnumWindows(PostCloseToMatchingWindows, reinterpret_cast<LPARAM>(&ctx));

  const ULONGLONG graceful_deadline = ::GetTickCount64() + graceful_timeout_ms;
  while (true) {
    const ULONGLONG now = ::GetTickCount64();
    if (now >= graceful_deadline) {
      break;
    }
    const DWORD sleep_ms =
        static_cast<DWORD>(std::min<ULONGLONG>(100, graceful_deadline - now));
    ::Sleep(sleep_ms);
    if (!FindMatchingProcessIds(target_names, &pids)) {
      return false;
    }
    if (pids.empty()) {
      return true;
    }
  }

  const ULONGLONG term_deadline = ::GetTickCount64() + terminate_timeout_ms;
  for (DWORD pid : pids) {
    ScopedHandle proc(
        ::OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid));
    if (!proc.valid()) {
      continue;
    }
    if (::WaitForSingleObject(proc.get(), 0) == WAIT_TIMEOUT) {
      ::TerminateProcess(proc.get(), 0);
      const ULONGLONG now = ::GetTickCount64();
      const DWORD wait_ms =
          (now < term_deadline) ? static_cast<DWORD>(term_deadline - now) : 0;
      ::WaitForSingleObject(proc.get(), wait_ms);
    }
  }

  while (true) {
    if (!FindMatchingProcessIds(target_names, &pids)) {
      return false;
    }
    if (pids.empty()) {
      return true;
    }
    const ULONGLONG now = ::GetTickCount64();
    if (now >= term_deadline) {
      return false;
    }
    const DWORD sleep_ms =
        static_cast<DWORD>(std::min<ULONGLONG>(50, term_deadline - now));
    ::Sleep(sleep_ms);
  }
}

bool StopHareRuntimeProcesses(DWORD graceful_timeout_ms,
                              DWORD terminate_timeout_ms) {
  return StopProcessesByImageNames({L"HareServer.exe", L"HareDeployer.exe"},
                                   graceful_timeout_ms, terminate_timeout_ms);
}

}  // namespace hare::setup
