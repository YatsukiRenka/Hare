// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SymbolSettings.h"

#include "SettingsDeployment.h"

#include "../RimeWithWeasel/SkinYaml.h"

#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <queue>
#include <set>
#include <string_view>
#include <utility>

#pragma comment(lib, "bcrypt.lib")

namespace fs = std::filesystem;

namespace hare {

namespace {

constexpr size_t kMaxCustomYamlBytes = 256u * 1024u;
constexpr int kMaxCustomYamlDepth = 16;
constexpr int kMaxCustomYamlScalars = 4096;

constexpr const char* kBeginMarkerPrefix = "# hare:managed:hare.symbols:v1:";
constexpr size_t kManagedFingerprintHexLen = 16u;
constexpr const char* kEndMarker = "# hare:symbols:end";

constexpr const char* kProcKey = "engine/processors/@before 0";
constexpr const char* kFilterBeforeLastKey = "engine/filters/@before last";
constexpr const char* kFilterAppendKey = "engine/filters/@next";
constexpr const char* kSwitchNextKey = "switches/@next";
constexpr const char* kExpandKeyPath = "hare_symbols/expand_key";
constexpr const char* kManagedVersionPath = "hare_symbols/managed_version";

struct HandleGuard {
  HANDLE h = INVALID_HANDLE_VALUE;
  ~HandleGuard() {
    if (h != INVALID_HANDLE_VALUE && h != nullptr) {
      ::CloseHandle(h);
    }
  }
};

struct RimeConfigGuard {
  RimeApi* rime = nullptr;
  RimeConfig cfg = {nullptr};
  bool open = false;
  ~RimeConfigGuard() {
    if (open && rime && rime->config_close) {
      rime->config_close(&cfg);
    }
  }
};

std::string WideToUtf8(const std::wstring& w) {
  if (w.empty())
    return {};
  const int needed = ::WideCharToMultiByte(
      CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr,
      nullptr);
  if (needed <= 0)
    return {};
  std::string out(static_cast<size_t>(needed), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        &out[0], needed, nullptr, nullptr);
  return out;
}

std::wstring AsciiToWide(const std::string& s) {
  std::wstring out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    out.push_back(c < 128u ? static_cast<wchar_t>(c) : L'?');
  }
  return out;
}

std::string DetectLineEnding(const std::string& text) {
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\n') {
      if (i > 0 && text[i - 1] == '\r')
        return "\r\n";
      return "\n";
    }
  }
  return "\r\n";
}

std::string QuoteYamlDouble(const std::string& s) {
  std::string out = "\"";
  for (unsigned char c : s) {
    if (c == '\\')
      out += "\\\\";
    else if (c == '"')
      out += "\\\"";
    else
      out.push_back(static_cast<char>(c));
  }
  out.push_back('"');
  return out;
}

uint64_t Fnv1a64Update(uint64_t hash, std::string_view data) {
  for (unsigned char c : data) {
    hash ^= static_cast<uint64_t>(c);
    hash *= 1099511628211ULL;
  }
  return hash;
}

bool ComputeSha256Hex(std::string_view data, std::string* out_hex) {
  if (!out_hex)
    return false;
  out_hex->clear();

  BCRYPT_ALG_HANDLE alg = nullptr;
  if (!BCRYPT_SUCCESS(::BCryptOpenAlgorithmProvider(
          &alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) {
    return false;
  }
  struct AlgGuard {
    BCRYPT_ALG_HANDLE h;
    ~AlgGuard() {
      if (h)
        ::BCryptCloseAlgorithmProvider(h, 0);
    }
  } alg_guard{alg};

  DWORD obj_len = 0;
  DWORD cb = 0;
  if (!BCRYPT_SUCCESS(::BCryptGetProperty(
          alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_len),
          sizeof(obj_len), &cb, 0))) {
    return false;
  }
  std::vector<uint8_t> hash_obj(obj_len);
  BCRYPT_HASH_HANDLE hash = nullptr;
  if (!BCRYPT_SUCCESS(::BCryptCreateHash(
          alg, &hash, hash_obj.data(), static_cast<ULONG>(hash_obj.size()),
          nullptr, 0, 0))) {
    return false;
  }
  struct HashGuard {
    BCRYPT_HASH_HANDLE h;
    ~HashGuard() {
      if (h)
        ::BCryptDestroyHash(h);
    }
  } hash_guard{hash};

  const auto* ptr = reinterpret_cast<const uint8_t*>(data.data());
  size_t remaining = data.size();
  while (remaining > 0) {
    const ULONG chunk =
        static_cast<ULONG>((std::min<size_t>)(remaining, 1024u * 1024u));
    if (!BCRYPT_SUCCESS(::BCryptHashData(
            hash, const_cast<PUCHAR>(ptr), chunk, 0))) {
      return false;
    }
    ptr += chunk;
    remaining -= chunk;
  }

  std::array<uint8_t, 32> digest = {};
  if (!BCRYPT_SUCCESS(::BCryptFinishHash(
          hash, digest.data(), static_cast<ULONG>(digest.size()), 0))) {
    return false;
  }

  static constexpr char kHex[] = "0123456789abcdef";
  out_hex->reserve(64u);
  for (uint8_t b : digest) {
    out_hex->push_back(kHex[(b >> 4) & 0x0Fu]);
    out_hex->push_back(kHex[b & 0x0Fu]);
  }
  return true;
}

std::wstring MakeTimestampSuffix() {
  SYSTEMTIME st{};
  ::GetLocalTime(&st);
  wchar_t buf[64] = {};
  swprintf_s(buf, L"%04u%02u%02u-%02u%02u%02u-%03u", st.wYear, st.wMonth,
             st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
  return std::wstring(buf);
}

void RecycleTempFileBestEffort(const fs::path& path) {
  if (path.empty())
    return;
  std::wstring from = path.wstring();
  from.push_back(L'\0');
  from.push_back(L'\0');
  SHFILEOPSTRUCTW op{};
  op.wFunc = FO_DELETE;
  op.pFrom = from.c_str();
  op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
  ::SHFileOperationW(&op);
}

bool WriteAndFlushFile(const fs::path& path,
                       const void* data,
                       size_t size,
                       std::string* err) {
  HandleGuard fh;
  fh.h = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, nullptr);
  if (fh.h == INVALID_HANDLE_VALUE) {
    if (err)
      *err = "Failed to create file for writing";
    return false;
  }
  const auto* ptr = static_cast<const uint8_t*>(data);
  size_t remaining = size;
  while (remaining > 0) {
    const DWORD chunk =
        static_cast<DWORD>((std::min<size_t>)(remaining, 1024u * 1024u));
    DWORD written = 0;
    if (!::WriteFile(fh.h, ptr, chunk, &written, nullptr) || written != chunk) {
      if (err)
        *err = "WriteFile failed";
      return false;
    }
    ptr += written;
    remaining -= written;
  }
  if (!::FlushFileBuffers(fh.h)) {
    if (err)
      *err = "FlushFileBuffers failed";
    return false;
  }
  return true;
}

bool ReadFileExact(const fs::path& path,
                   bool* out_existed,
                   std::string* out_bytes,
                   std::string* err,
                   uint64_t max_bytes = kMaxCustomYamlBytes) {
  if (out_existed)
    *out_existed = false;
  if (out_bytes)
    out_bytes->clear();

  HandleGuard fh;
  fh.h = ::CreateFileW(path.c_str(), GENERIC_READ,
                       FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                       OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                       nullptr);
  if (fh.h == INVALID_HANDLE_VALUE) {
    const DWORD gle = ::GetLastError();
    if (gle == ERROR_FILE_NOT_FOUND || gle == ERROR_PATH_NOT_FOUND) {
      return true;
    }
    if (err)
      *err = "Failed to open file for reading";
    return false;
  }

  BY_HANDLE_FILE_INFORMATION info{};
  if (!::GetFileInformationByHandle(fh.h, &info) ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
    if (err)
      *err = "Target file is a directory or reparse point";
    return false;
  }
  const uint64_t size =
      (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
  if (size > max_bytes) {
    if (err)
      *err = "File exceeds safety size limit";
    return false;
  }
  if (out_existed)
    *out_existed = true;

  std::string content;
  content.reserve(static_cast<size_t>(size));
  char chunk[16384];
  for (;;) {
    DWORD got = 0;
    if (!::ReadFile(fh.h, chunk, sizeof(chunk), &got, nullptr)) {
      if (err)
        *err = "ReadFile failed";
      return false;
    }
    if (got == 0)
      break;
    content.append(chunk, got);
    if (content.size() > max_bytes) {
      if (err)
        *err = "File grew beyond safety size limit";
      return false;
    }
  }
  if (out_bytes)
    *out_bytes = std::move(content);
  return true;
}

weasel::FileHashSnapshot ReadCustomYamlSnapshot(const fs::path& path,
                                                std::string* out_bytes = nullptr) {
  weasel::FileHashSnapshot snap;
  bool existed = false;
  std::string bytes;
  std::string err;
  if (!ReadFileExact(path, &existed, &bytes, &err, kMaxCustomYamlBytes)) {
    snap.state = weasel::FileHashState::kReadError;
    snap.error_detail = err;
    return snap;
  }
  if (!existed) {
    snap.state = weasel::FileHashState::kAbsent;
    snap.hash = 0;
    return snap;
  }
  snap.state = weasel::FileHashState::kPresent;
  snap.hash = weasel::ComputeContentHash64(bytes);
  if (out_bytes)
    *out_bytes = std::move(bytes);
  return snap;
}

bool SnapshotsEqual(const weasel::FileHashSnapshot& a,
                    const weasel::FileHashSnapshot& b) {
  if (a.state != b.state)
    return false;
  if (a.state == weasel::FileHashState::kPresent)
    return a.hash == b.hash;
  return a.state == weasel::FileHashState::kAbsent;
}

bool RegularFileExistsNoReparse(const fs::path& path) {
  const DWORD attrs = ::GetFileAttributesW(path.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES)
    return false;
  return (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 &&
         (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

bool HasSafeDirectoryNoReparse(const fs::path& dir) {
  const DWORD attrs = ::GetFileAttributesW(dir.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES)
    return false;
  return (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
         (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

bool GetFileWriteTimeSeconds(const fs::path& path, uint64_t* out_sec) {
  if (!out_sec)
    return false;
  *out_sec = 0;
  WIN32_FILE_ATTRIBUTE_DATA data{};
  if (!::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data))
    return false;
  ULARGE_INTEGER uli{};
  uli.LowPart = data.ftLastWriteTime.dwLowDateTime;
  uli.HighPart = data.ftLastWriteTime.dwHighDateTime;
  *out_sec = uli.QuadPart / 10000000ULL;
  return true;
}

bool TouchFileWriteTimeNow(const fs::path& path) {
  HandleGuard fh;
  fh.h = ::CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       nullptr, OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                       nullptr);
  if (fh.h == INVALID_HANDLE_VALUE)
    return false;
  FILETIME ft{};
  ::GetSystemTimeAsFileTime(&ft);
  return ::SetFileTime(fh.h, nullptr, nullptr, &ft) != FALSE;
}

bool AtomicRenameByHandle(HANDLE src_handle,
                          const fs::path& dst_path,
                          bool replace_existing,
                          DWORD* out_error = nullptr) {
  if (out_error)
    *out_error = ERROR_SUCCESS;
  const std::wstring dst_w = dst_path.wstring();
  if (dst_w.empty()) {
    if (out_error)
      *out_error = ERROR_INVALID_PARAMETER;
    return false;
  }
  const size_t name_bytes = dst_w.size() * sizeof(wchar_t);
  const size_t struct_bytes =
      offsetof(FILE_RENAME_INFO, FileName) + name_bytes + sizeof(wchar_t);
  std::vector<uint8_t> buf(struct_bytes, 0);
  auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buf.data());
  info->RootDirectory = nullptr;
  info->FileNameLength = static_cast<DWORD>(name_bytes);
  std::memcpy(info->FileName, dst_w.data(), name_bytes);
  info->Flags = replace_existing
                    ? (FILE_RENAME_FLAG_REPLACE_IF_EXISTS |
                       FILE_RENAME_FLAG_POSIX_SEMANTICS)
                    : 0u;
  if (::SetFileInformationByHandle(src_handle, FileRenameInfoEx, info,
                                   static_cast<DWORD>(buf.size()))) {
    return true;
  }
  const DWORD err = ::GetLastError();
  if (err != ERROR_INVALID_PARAMETER && err != ERROR_NOT_SUPPORTED &&
      err != ERROR_INVALID_FUNCTION) {
    if (out_error)
      *out_error = err;
    return false;
  }
  info->Flags = 0;
  info->ReplaceIfExists = replace_existing ? TRUE : FALSE;
  if (::SetFileInformationByHandle(src_handle, FileRenameInfo, info,
                                   static_cast<DWORD>(buf.size()))) {
    return true;
  }
  if (out_error)
    *out_error = ::GetLastError();
  return false;
}

bool ReadBytesFromLockedHandle(HANDLE h,
                               std::string* out_bytes,
                               std::string* err) {
  if (out_bytes)
    out_bytes->clear();
  if (::GetFileType(h) != FILE_TYPE_DISK) {
    if (err)
      *err = "Target handle is not a regular disk file";
    return false;
  }
  BY_HANDLE_FILE_INFORMATION info{};
  if (!::GetFileInformationByHandle(h, &info) ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
      info.nNumberOfLinks > 1u) {
    if (err)
      *err = "Target file is a directory, reparse point, or hardlink";
    return false;
  }
  const uint64_t size =
      (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
  if (size > kMaxCustomYamlBytes) {
    if (err)
      *err = "File exceeds safety size limit";
    return false;
  }
  LARGE_INTEGER zero{};
  if (!::SetFilePointerEx(h, zero, nullptr, FILE_BEGIN)) {
    if (err)
      *err = "SetFilePointerEx failed";
    return false;
  }
  std::string content;
  content.reserve(static_cast<size_t>(size));
  char chunk[16384];
  for (;;) {
    DWORD got = 0;
    if (!::ReadFile(h, chunk, sizeof(chunk), &got, nullptr)) {
      if (err)
        *err = "ReadFile failed";
      return false;
    }
    if (got == 0)
      break;
    content.append(chunk, got);
    if (content.size() > kMaxCustomYamlBytes) {
      if (err)
        *err = "File grew beyond safety size limit";
      return false;
    }
  }
  if (out_bytes)
    *out_bytes = std::move(content);
  return true;
}

enum class PublishResult {
  kOk = 0,
  kConflict,
  kRecoveryRequired,
  kError,
};

// H1: Publishes `stage_tmp` to `target_path` without TOCTOU or clobber:
// - If expected_target is kAbsent, uses non-replacing FileRenameInfoEx so a
//   concurrently created target file is NEVER overwritten.
// - If expected_target is kPresent, locks the target handle with
//   GENERIC_READ | DELETE | SYNCHRONIZE and FILE_SHARE_READ ONLY (denying both
//   FILE_SHARE_WRITE and FILE_SHARE_DELETE), verifies identity + SHA-256 on
//   that locked handle, renames THAT open handle out to `swap_path`
//   (non-replace), closes it, and moves `stage_tmp` into `target_path` with
//   replace_existing = false. If a concurrent writer races in after rename-out
//   (ERROR_ALREADY_EXISTS), BOTH versions remain preserved and
//   kRecoveryRequired is returned.
PublishResult PublishStagedFileChecked(
    const fs::path& stage_tmp,
    const fs::path& target_path,
    const weasel::FileHashSnapshot& expected_target,
    const std::string& expected_target_sha256,
    const fs::path& swap_path,
    const std::function<void()>& after_rename_out,
    std::string* out_err) {
  if (out_err)
    out_err->clear();

  HandleGuard stage_h;
  stage_h.h = ::CreateFileW(stage_tmp.c_str(), DELETE | SYNCHRONIZE, 0, nullptr,
                            OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT,
                            nullptr);
  if (stage_h.h == INVALID_HANDLE_VALUE) {
    if (out_err)
      *out_err = "Failed to open staged file for atomic publish";
    return PublishResult::kError;
  }

  if (expected_target.state == weasel::FileHashState::kAbsent) {
    DWORD rename_err = ERROR_SUCCESS;
    if (AtomicRenameByHandle(stage_h.h, target_path,
                             /*replace_existing=*/false, &rename_err)) {
      return PublishResult::kOk;
    }
    if (rename_err == ERROR_ALREADY_EXISTS ||
        rename_err == ERROR_FILE_EXISTS) {
      if (out_err)
        *out_err = "Target file was created concurrently before publish";
      return PublishResult::kConflict;
    }
    if (out_err)
      *out_err = "Non-replacing atomic publish failed";
    return PublishResult::kError;
  }

  // Expected kPresent: lock target denying BOTH FILE_SHARE_WRITE and
  // FILE_SHARE_DELETE, verify BY_HANDLE_FILE_INFORMATION + SHA-256 through the
  // locked handle, then rename that exact open handle out to `swap_path`.
  {
    HandleGuard target_h;
    target_h.h = ::CreateFileW(
        target_path.c_str(), GENERIC_READ | DELETE | SYNCHRONIZE,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (target_h.h == INVALID_HANDLE_VALUE) {
      const DWORD gle = ::GetLastError();
      if (gle == ERROR_FILE_NOT_FOUND || gle == ERROR_PATH_NOT_FOUND) {
        if (out_err)
          *out_err = "Target file disappeared before publish";
        return PublishResult::kConflict;
      }
      if (out_err)
        *out_err = "Failed to lock target file for publish";
      return PublishResult::kError;
    }

    std::string current_bytes;
    if (!ReadBytesFromLockedHandle(target_h.h, &current_bytes, out_err)) {
      return PublishResult::kError;
    }
    std::string current_sha256;
    if (!ComputeSha256Hex(current_bytes, &current_sha256)) {
      if (out_err)
        *out_err = "SHA-256 verification failed on locked target handle";
      return PublishResult::kError;
    }
    if (weasel::ComputeContentHash64(current_bytes) != expected_target.hash ||
        (!expected_target_sha256.empty() &&
         current_sha256 != expected_target_sha256)) {
      if (out_err)
        *out_err = "Target file changed externally immediately before publish";
      return PublishResult::kConflict;
    }

    DWORD swap_err = ERROR_SUCCESS;
    if (!AtomicRenameByHandle(target_h.h, swap_path,
                              /*replace_existing=*/false, &swap_err)) {
      if (out_err)
        *out_err = "Failed to rename locked target file out to swap slot";
      return PublishResult::kError;
    }
  }

  if (after_rename_out) {
    after_rename_out();
  }

  // Non-replacing publish into target_path so a concurrent creator after
  // rename-out is NEVER overwritten.
  DWORD rename_err = ERROR_SUCCESS;
  if (AtomicRenameByHandle(stage_h.h, target_path,
                           /*replace_existing=*/false, &rename_err)) {
    stage_h.h = (::CloseHandle(stage_h.h), INVALID_HANDLE_VALUE);
    RecycleTempFileBestEffort(swap_path);
    return PublishResult::kOk;
  }

  if (rename_err == ERROR_ALREADY_EXISTS || rename_err == ERROR_FILE_EXISTS) {
    if (out_err) {
      *out_err =
          "Concurrent writer raced in after rename-out; both target and swap "
          "backup preserved (" +
          WideToUtf8(swap_path.wstring()) + ")";
    }
    return PublishResult::kRecoveryRequired;
  }

  // Unexpected publish failure after rename-out: attempt non-replacing restore
  // of swap_path back into target_path.
  HandleGuard swap_h;
  swap_h.h = ::CreateFileW(swap_path.c_str(), DELETE | SYNCHRONIZE, 0, nullptr,
                           OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT,
                           nullptr);
  if (swap_h.h != INVALID_HANDLE_VALUE &&
      AtomicRenameByHandle(swap_h.h, target_path,
                           /*replace_existing=*/false, nullptr)) {
    if (out_err)
      *out_err = "Non-replacing publish failed; original file restored";
    return PublishResult::kError;
  }
  if (out_err) {
    *out_err =
        "Non-replacing publish failed and swap could not be restored cleanly (" +
        WideToUtf8(swap_path.wstring()) + ")";
  }
  return PublishResult::kRecoveryRequired;
}

// H1 + M1: Atomically removes a newly-created file during rollback iff it still
// matches `expected_published_hash` and `expected_published_sha256` while
// holding a handle denying both FILE_SHARE_WRITE and FILE_SHARE_DELETE, then
// sends the moved-aside temp file to the Windows Recycle Bin.
bool RollbackRemoveNewlyCreatedChecked(
    const fs::path& target_path,
    const fs::path& trash_path,
    uint64_t expected_published_hash,
    const std::string& expected_published_sha256,
    bool* out_conflict,
    std::string* out_err) {
  if (out_conflict)
    *out_conflict = false;
  if (out_err)
    out_err->clear();

  {
    HandleGuard target_h;
    target_h.h = ::CreateFileW(
        target_path.c_str(), GENERIC_READ | DELETE | SYNCHRONIZE,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (target_h.h == INVALID_HANDLE_VALUE) {
      const DWORD gle = ::GetLastError();
      if (gle == ERROR_FILE_NOT_FOUND || gle == ERROR_PATH_NOT_FOUND) {
        return true;
      }
      if (out_err)
        *out_err = "Failed to lock newly created custom.yaml for rollback";
      return false;
    }

    std::string current_bytes;
    if (!ReadBytesFromLockedHandle(target_h.h, &current_bytes, out_err)) {
      return false;
    }
    std::string current_sha256;
    if (!ComputeSha256Hex(current_bytes, &current_sha256)) {
      if (out_err)
        *out_err = "SHA-256 verification failed during absent rollback";
      return false;
    }
    if (weasel::ComputeContentHash64(current_bytes) !=
            expected_published_hash ||
        (!expected_published_sha256.empty() &&
         current_sha256 != expected_published_sha256)) {
      if (out_conflict)
        *out_conflict = true;
      if (out_err)
        *out_err = "External edit detected on newly created custom.yaml";
      return false;
    }

    DWORD rename_err = ERROR_SUCCESS;
    if (!AtomicRenameByHandle(target_h.h, trash_path,
                              /*replace_existing=*/false, &rename_err)) {
      if (out_err)
        *out_err = "Failed to move aside newly created custom.yaml for recycle";
      return false;
    }
  }

  RecycleTempFileBestEffort(trash_path);
  return true;
}

void EnsureNewerIntegerSecondThan(const fs::path& source_path,
                                  const std::vector<fs::path>& build_paths,
                                  const std::function<void()>& wait_hook = {}) {
  uint64_t max_build_sec = 0;
  for (const auto& bp : build_paths) {
    uint64_t sec = 0;
    if (GetFileWriteTimeSeconds(bp, &sec) && sec > max_build_sec) {
      max_build_sec = sec;
    }
  }
  if (wait_hook) {
    wait_hook();
  }
  if (max_build_sec == 0)
    return;
  uint64_t src_sec = 0;
  if (!GetFileWriteTimeSeconds(source_path, &src_sec))
    return;
  if (src_sec > max_build_sec)
    return;

  // Wait up to 1.2s for the system wall clock to cross the next integer-second
  // boundary so librime's integer-second mtime comparison sees a fresh revision
  // without setting future timestamps.
  const ULONGLONG deadline = ::GetTickCount64() + 1250u;
  while (::GetTickCount64() < deadline) {
    FILETIME ft{};
    ::GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER uli{};
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    const uint64_t now_sec = uli.QuadPart / 10000000ULL;
    if (now_sec > max_build_sec) {
      TouchFileWriteTimeNow(source_path);
      return;
    }
    ::Sleep(50);
  }
  // Fallback if build_sec was already at/ahead of wall clock (e.g. clock skew):
  // bump by +1 second beyond max_build_sec.
  ULARGE_INTEGER target{};
  target.QuadPart = (max_build_sec + 1ULL) * 10000000ULL;
  FILETIME ft{};
  ft.dwLowDateTime = target.LowPart;
  ft.dwHighDateTime = target.HighPart;
  HandleGuard fh;
  fh.h = ::CreateFileW(source_path.c_str(), FILE_WRITE_ATTRIBUTES,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       nullptr, OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                       nullptr);
  if (fh.h != INVALID_HANDLE_VALUE) {
    ::SetFileTime(fh.h, nullptr, nullptr, &ft);
  }
}

std::string ExtractFilterBaseName(const std::string& spec) {
  const size_t at = spec.find('@');
  return (at == std::string::npos) ? spec : spec.substr(0, at);
}

std::vector<std::string> ReadConfigStringList(
    RimeApi* rime,
    RimeConfig* cfg,
    const char* key,
    bool* out_has_invalid_item = nullptr) {
  if (out_has_invalid_item)
    *out_has_invalid_item = false;
  std::vector<std::string> result;
  if (!rime || !cfg || !RIME_PROVIDED(rime, config_begin_list) ||
      !RIME_PROVIDED(rime, config_next) || !RIME_PROVIDED(rime, config_end) ||
      !RIME_PROVIDED(rime, config_get_string)) {
    return result;
  }
  RimeConfigIterator it = {};
  if (!rime->config_begin_list(&it, cfg, key))
    return result;
  char buf[512] = {};
  while (rime->config_next(&it)) {
    buf[0] = '\0';
    if (rime->config_get_string(cfg, it.path, buf, sizeof(buf)) &&
        buf[0] != '\0') {
      result.emplace_back(buf);
    } else if (out_has_invalid_item) {
      *out_has_invalid_item = true;
    }
  }
  rime->config_end(&it);
  return result;
}

struct SwitchInfo {
  std::string name;
  bool has_reset = false;
  int reset = 0;
};

std::vector<SwitchInfo> ReadConfigSwitches(RimeApi* rime, RimeConfig* cfg) {
  std::vector<SwitchInfo> result;
  if (!rime || !cfg || !RIME_PROVIDED(rime, config_begin_list) ||
      !RIME_PROVIDED(rime, config_next) || !RIME_PROVIDED(rime, config_end)) {
    return result;
  }
  RimeConfigIterator it = {};
  if (!rime->config_begin_list(&it, cfg, "switches"))
    return result;
  char buf[256] = {};
  while (rime->config_next(&it)) {
    SwitchInfo info;
    const std::string name_path = std::string(it.path) + "/name";
    buf[0] = '\0';
    if (rime->config_get_string(cfg, name_path.c_str(), buf, sizeof(buf))) {
      info.name = buf;
    }
    const std::string reset_path = std::string(it.path) + "/reset";
    int reset_val = 0;
    if (RIME_PROVIDED(rime, config_get_int) &&
        rime->config_get_int(cfg, reset_path.c_str(), &reset_val)) {
      info.has_reset = true;
      info.reset = reset_val;
    }
    result.push_back(std::move(info));
  }
  rime->config_end(&it);
  return result;
}

void CollectKeyConflictsFromConfig(RimeApi* rime,
                                   RimeConfig* cfg,
                                   std::map<std::string, std::string>* conflicts) {
  if (!rime || !cfg || !conflicts)
    return;
  auto add_conflict = [&](const std::string& key, const char* reason) {
    if (IsAllowedSymbolExpandKey(key) && conflicts->find(key) == conflicts->end()) {
      (*conflicts)[key] = reason;
    }
  };

  for (const auto& hk : ReadConfigStringList(rime, cfg, "switcher/hotkeys")) {
    add_conflict(hk, "switcher/hotkeys");
  }

  if (RIME_PROVIDED(rime, config_begin_list) &&
      RIME_PROVIDED(rime, config_next) && RIME_PROVIDED(rime, config_end) &&
      RIME_PROVIDED(rime, config_get_string)) {
    RimeConfigIterator it = {};
    if (rime->config_begin_list(&it, cfg, "key_binder/bindings")) {
      char buf[256] = {};
      while (rime->config_next(&it)) {
        const std::string acc_path = std::string(it.path) + "/accept";
        buf[0] = '\0';
        if (rime->config_get_string(cfg, acc_path.c_str(), buf, sizeof(buf))) {
          add_conflict(buf, "key_binder/bindings");
        }
      }
      rime->config_end(&it);
    }
  }

  static const std::pair<const char*, const char*> kMapBindingPaths[] = {
      {"editor/bindings", "editor/bindings"},
      {"navigator/bindings", "navigator/bindings"},
      {"selector/bindings", "selector/bindings"},
  };
  if (RIME_PROVIDED(rime, config_begin_map) &&
      RIME_PROVIDED(rime, config_next) && RIME_PROVIDED(rime, config_end)) {
    for (const auto& [path, reason] : kMapBindingPaths) {
      RimeConfigIterator it = {};
      if (rime->config_begin_map(&it, cfg, path)) {
        while (rime->config_next(&it)) {
          if (it.key) {
            add_conflict(it.key, reason);
          }
        }
        rime->config_end(&it);
      }
    }
  }

  static const char* const kTriggerPaths[] = {
      "key_binder/tips_key",
      "super_tips/tips_key",
      "tips/key",
      "key_binder/search",
  };
  if (RIME_PROVIDED(rime, config_get_string)) {
    char buf[256] = {};
    for (const char* path : kTriggerPaths) {
      buf[0] = '\0';
      if (rime->config_get_string(cfg, path, buf, sizeof(buf))) {
        add_conflict(buf, path);
      }
    }
  }
}

SymbolFilterInsertMode AnalyzeFilterPipeline(
    const std::vector<std::string>& filters,
    const std::vector<std::string>& processors,
    bool has_invalid_pipeline_item = false) {
  if (processors.empty() || has_invalid_pipeline_item)
    return SymbolFilterInsertMode::kUnsupported;

  // Strip Hare's own filter when evaluating the underlying schema pipeline.
  const auto& desc = GetSymbolFeatureDescriptor();
  std::vector<std::string> base_filters;
  base_filters.reserve(filters.size());
  for (const auto& f : filters) {
    if (f != desc.filter_prescription) {
      base_filters.push_back(f);
    }
  }

  size_t uniq_count = 0;
  size_t uniq_index = 0;
  for (size_t i = 0; i < base_filters.size(); ++i) {
    if (ExtractFilterBaseName(base_filters[i]) == "uniquifier") {
      ++uniq_count;
      uniq_index = i;
    }
  }
  if (uniq_count == 0)
    return SymbolFilterInsertMode::kAppendFilter;
  if (uniq_count == 1 && uniq_index + 1 == base_filters.size())
    return SymbolFilterInsertMode::kBeforeLastUniquifier;
  return SymbolFilterInsertMode::kUnsupported;
}

uint64_t ComputePipelineFingerprint(
    const std::vector<std::string>& processors,
    const std::vector<std::string>& filters,
    const std::vector<SwitchInfo>& switches,
    const std::map<std::string, std::string>& key_conflicts) {
  uint64_t h = 14695981039346656037ULL;
  h = Fnv1a64Update(h, "P:");
  for (const auto& p : processors) {
    h = Fnv1a64Update(h, p);
    h = Fnv1a64Update(h, "\x1f");
  }
  h = Fnv1a64Update(h, "F:");
  for (const auto& f : filters) {
    h = Fnv1a64Update(h, f);
    h = Fnv1a64Update(h, "\x1f");
  }
  h = Fnv1a64Update(h, "S:");
  for (const auto& s : switches) {
    h = Fnv1a64Update(h, s.name);
    h = Fnv1a64Update(h, s.has_reset ? std::to_string(s.reset) : "?");
    h = Fnv1a64Update(h, "\x1f");
  }
  h = Fnv1a64Update(h, "K:");
  for (const auto& [k, reason] : key_conflicts) {
    h = Fnv1a64Update(h, k);
    h = Fnv1a64Update(h, "=");
    h = Fnv1a64Update(h, reason);
    h = Fnv1a64Update(h, "\x1f");
  }
  return h == 0 ? 1ULL : h;
}

// ============================================================================
// Source-preserving YAML inspection & managed-block analysis
// ============================================================================

struct ManagedMarkerSpan {
  bool found = false;
  bool malformed = false;
  size_t begin_line_start = 0;
  size_t end_line_end = 0;  // Includes trailing EOL if present
  size_t fp_start = 0;      // Exact byte offset of 16-hex fingerprint
  size_t fp_end = 0;
  std::string header_fingerprint;
  std::string indent;
};

bool IsLowerHexString(std::string_view s, size_t expected_len) {
  if (s.size() != expected_len)
    return false;
  for (unsigned char c : s) {
    const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    if (!ok)
      return false;
  }
  return true;
}

// Finds lines whose trimmed content matches `# hare:managed:hare.symbols:v1:<fp>`
// and `# hare:symbols:end`. Any legacy or malformed Hare marker triggers
// `malformed = true` -> `kConflict`.
ManagedMarkerSpan FindManagedMarkers(const std::string& text) {
  ManagedMarkerSpan span;
  struct BeginMatch {
    size_t line_start = 0;
    size_t fp_start = 0;
    size_t fp_end = 0;
    std::string fp;
    std::string indent;
  };
  std::vector<BeginMatch> begins;
  std::vector<size_t> ends;
  const size_t prefix_len = std::strlen(kBeginMarkerPrefix);

  size_t pos = 0;
  // Skip UTF-8 BOM if present at byte 0.
  if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
      static_cast<unsigned char>(text[1]) == 0xBB &&
      static_cast<unsigned char>(text[2]) == 0xBF) {
    pos = 3;
  }

  while (pos < text.size()) {
    const size_t line_start = pos;
    size_t nl = text.find('\n', pos);
    const size_t line_end_with_eol =
        (nl == std::string::npos) ? text.size() : nl + 1;
    size_t content_end = (nl == std::string::npos) ? text.size() : nl;
    if (content_end > line_start && text[content_end - 1] == '\r') {
      --content_end;
    }

    size_t first_non_ws = line_start;
    while (first_non_ws < content_end &&
           (text[first_non_ws] == ' ' || text[first_non_ws] == '\t')) {
      ++first_non_ws;
    }
    size_t last_non_ws = content_end;
    while (last_non_ws > first_non_ws &&
           (text[last_non_ws - 1] == ' ' || text[last_non_ws - 1] == '\t')) {
      --last_non_ws;
    }
    const std::string_view trimmed(text.data() + first_non_ws,
                                   last_non_ws - first_non_ws);
    if (trimmed.rfind(kBeginMarkerPrefix, 0) == 0) {
      const std::string_view fp = trimmed.substr(prefix_len);
      if (!IsLowerHexString(fp, kManagedFingerprintHexLen)) {
        span.malformed = true;
        return span;
      }
      BeginMatch bm;
      bm.line_start = line_start;
      bm.fp_start = first_non_ws + prefix_len;
      bm.fp_end = last_non_ws;
      bm.fp = std::string(fp);
      bm.indent = text.substr(line_start, first_non_ws - line_start);
      begins.push_back(std::move(bm));
    } else if (trimmed == kEndMarker) {
      ends.push_back(line_end_with_eol);
    } else if (trimmed.rfind("# hare:symbols:", 0) == 0 ||
               trimmed.rfind("# hare:managed:hare.symbols", 0) == 0) {
      span.malformed = true;
      return span;
    }

    pos = line_end_with_eol;
  }

  if (begins.empty() && ends.empty()) {
    return span;
  }
  if (begins.size() != 1 || ends.size() != 1 ||
      begins[0].line_start >= ends[0]) {
    span.malformed = true;
    return span;
  }
  span.found = true;
  span.begin_line_start = begins[0].line_start;
  span.end_line_end = ends[0];
  span.fp_start = begins[0].fp_start;
  span.fp_end = begins[0].fp_end;
  span.header_fingerprint = std::move(begins[0].fp);
  span.indent = std::move(begins[0].indent);
  return span;
}

bool NodeMentionsHareSymbols(const weasel::SkinYamlNode& node) {
  if (node.kind == weasel::SkinYamlNode::Kind::kScalar) {
    return node.scalar.find("hare.symbols") != std::string::npos ||
           node.scalar == "hare_symbols";
  }
  if (node.kind == weasel::SkinYamlNode::Kind::kSequence) {
    for (const auto& item : node.seq) {
      if (NodeMentionsHareSymbols(item))
        return true;
    }
    return false;
  }
  if (node.kind == weasel::SkinYamlNode::Kind::kMapping) {
    for (const auto& [k, v] : node.map) {
      if (k.find("hare_symbols") != std::string::npos ||
          k.find("hare.symbols") != std::string::npos ||
          NodeMentionsHareSymbols(v)) {
        return true;
      }
    }
  }
  return false;
}

bool IsOverlappingPipelineKey(const std::string& key) {
  return key == kProcKey || key == kFilterBeforeLastKey ||
         key == kFilterAppendKey || key == kSwitchNextKey ||
         key == "engine/processors" || key == "engine/filters" ||
         key == "switches";
}

bool NodeHasNestedPipelineReplacement(const std::string& key,
                                      const weasel::SkinYamlNode& val) {
  if (key == "engine" && val.kind == weasel::SkinYamlNode::Kind::kMapping) {
    if (val.Find("processors") || val.Find("filters"))
      return true;
  }
  return false;
}

constexpr const char* kSwitchStateOff = "\xE7\xAC\xA6\xE5\x8F\xB7\xE5\x85\xB3";
constexpr const char* kSwitchStateOn = "\xE7\xAC\xA6\xE5\x8F\xB7\xE5\xBC\x80";

bool ValidateManagedSwitchNode(const weasel::SkinYamlNode& val) {
  if (val.kind != weasel::SkinYamlNode::Kind::kMapping)
    return false;
  const auto* name = val.Find("name");
  const auto* reset = val.Find("reset");
  const auto* states = val.Find("states");
  if (!name || name->kind != weasel::SkinYamlNode::Kind::kScalar ||
      name->scalar != "hare_symbols") {
    return false;
  }
  if (!reset || reset->kind != weasel::SkinYamlNode::Kind::kScalar ||
      reset->scalar != "1") {
    return false;
  }
  if (!states || states->kind != weasel::SkinYamlNode::Kind::kSequence ||
      states->seq.size() != 2) {
    return false;
  }
  if (states->seq[0].kind != weasel::SkinYamlNode::Kind::kScalar ||
      states->seq[0].scalar != kSwitchStateOff ||
      states->seq[1].kind != weasel::SkinYamlNode::Kind::kScalar ||
      states->seq[1].scalar != kSwitchStateOn) {
    return false;
  }
  return val.map.size() == 3;
}

std::string BuildManagedBody(const std::string& indent,
                             const std::string& eol,
                             bool is_flow,
                             SymbolFilterInsertMode mode,
                             const std::string& expand_key);
std::string ComputeManagedBlockFingerprint(bool is_flow,
                                           SymbolFilterInsertMode mode,
                                           const std::string& expand_key);
std::string BuildBlockManagedSnippet(const std::string& indent,
                                     const std::string& eol,
                                     SymbolFilterInsertMode mode,
                                     const std::string& expand_key);
std::string BuildFlowManagedSnippet(const std::string& indent,
                                    const std::string& eol,
                                    SymbolFilterInsertMode mode,
                                    const std::string& expand_key);

// H4: Verifies both the canonical SHA-256 header fingerprint AND the exact
// canonical managed lines (ignoring shared line indentation and CRLF/LF
// differences) so ANY manual edit inside the managed block — including editing
// valid enum values like "F8" -> "F9", changing switch labels, or adding
// comments — is reported as `conflict` instead of being silently overwritten
// or deleted on disable.
bool MatchesCanonicalManagedBlockText(const std::string& utf8,
                                      const ManagedMarkerSpan& markers,
                                      bool is_flow,
                                      SymbolFilterInsertMode mode,
                                      const std::string& expand_key) {
  const std::string expected_fp =
      ComputeManagedBlockFingerprint(is_flow, mode, expand_key);
  if (expected_fp.empty() || markers.header_fingerprint != expected_fp) {
    return false;
  }

  auto split_trimmed_lines = [](std::string_view block) {
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos < block.size()) {
      size_t nl = block.find('\n', pos);
      size_t end = (nl == std::string_view::npos) ? block.size() : nl;
      if (end > pos && block[end - 1] == '\r')
        --end;
      size_t s = pos;
      while (s < end && (block[s] == ' ' || block[s] == '\t'))
        ++s;
      size_t e = end;
      while (e > s && (block[e - 1] == ' ' || block[e - 1] == '\t'))
        --e;
      lines.emplace_back(block.substr(s, e - s));
      if (nl == std::string_view::npos)
        break;
      pos = nl + 1;
    }
    return lines;
  };

  if (markers.end_line_end > utf8.size() ||
      markers.begin_line_start >= markers.end_line_end) {
    return false;
  }
  const std::string_view actual_slice(
      utf8.data() + markers.begin_line_start,
      markers.end_line_end - markers.begin_line_start);
  const std::string expected =
      is_flow ? BuildFlowManagedSnippet("", "\n", mode, expand_key)
              : BuildBlockManagedSnippet("", "\n", mode, expand_key);
  if (expected.empty())
    return false;
  return split_trimmed_lines(actual_slice) == split_trimmed_lines(expected);
}

struct CustomYamlInspection {
  bool valid_yaml = false;
  bool empty_or_null = false;
  bool has_patch = false;
  bool patch_is_null = false;
  bool patch_is_flow = false;
  bool root_is_flow = false;
  SymbolOwnershipStatus ownership = SymbolOwnershipStatus::kAbsent;
  bool managed_present = false;
  SymbolFilterInsertMode managed_filter_mode =
      SymbolFilterInsertMode::kUnsupported;
  std::string managed_expand_key;
  weasel::SkinYamlSpan managed_expand_key_span;
  bool has_other_patch_entries = false;
  ManagedMarkerSpan markers;
  weasel::SkinYamlNode root;
  std::vector<weasel::SkinYamlEvent> events;
  std::string diagnostic;
};

// Finds the byte span of a mapping key-value entry in `patch` (key start to
// value end). Used to determine whether an entry lies inside the managed block.
bool FindPatchKeyStartBytes(const std::vector<weasel::SkinYamlEvent>& events,
                            const weasel::SkinYamlNode& patch_node,
                            std::vector<size_t>* out_key_starts) {
  out_key_starts->clear();
  for (size_t i = 0; i < events.size(); ++i) {
    if (events[i].kind != weasel::SkinYamlEventKind::kMappingStart ||
        events[i].span.start_byte != patch_node.span.start_byte) {
      continue;
    }
    int depth = 0;
    bool expect_key = true;
    for (size_t j = i + 1; j < events.size(); ++j) {
      const auto k = events[j].kind;
      if (depth == 0 && k == weasel::SkinYamlEventKind::kMappingEnd) {
        return out_key_starts->size() == patch_node.map.size();
      }
      if (depth == 0) {
        if (expect_key) {
          out_key_starts->push_back(events[j].span.start_byte);
          expect_key = false;
        } else {
          if (k == weasel::SkinYamlEventKind::kMappingStart ||
              k == weasel::SkinYamlEventKind::kSequenceStart) {
            ++depth;
          } else {
            expect_key = true;
          }
        }
      } else {
        if (k == weasel::SkinYamlEventKind::kMappingStart ||
            k == weasel::SkinYamlEventKind::kSequenceStart) {
          ++depth;
        } else if (k == weasel::SkinYamlEventKind::kMappingEnd ||
                   k == weasel::SkinYamlEventKind::kSequenceEnd) {
          --depth;
          if (depth == 0) {
            expect_key = true;
          }
        }
      }
    }
  }
  return false;
}

CustomYamlInspection InspectCustomYaml(const std::string& utf8) {
  CustomYamlInspection info;
  info.markers = FindManagedMarkers(utf8);
  if (info.markers.malformed) {
    info.ownership = SymbolOwnershipStatus::kConflict;
    info.diagnostic = "Malformed Hare managed markers in custom.yaml";
    return info;
  }

  weasel::SkinYamlLimits limits;
  limits.max_bytes = kMaxCustomYamlBytes;
  limits.max_depth = kMaxCustomYamlDepth;
  limits.max_scalars = kMaxCustomYamlScalars;
  limits.reject_duplicate_keys = true;
  limits.reject_aliases = true;
  limits.reject_tags = false;
  limits.reject_merge_keys = true;
  limits.require_single_document = true;

  weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
  std::string ydetail;
  if (!weasel::InspectYamlEvents(utf8, limits, &info.events, &yerr, &ydetail)) {
    info.ownership = SymbolOwnershipStatus::kUnsupportedYaml;
    info.diagnostic = ydetail;
    return info;
  }

  const bool parsed = weasel::ParseSkinYamlDocument(utf8, limits, &info.root,
                                                    &yerr, &ydetail);
  if (!parsed && yerr == weasel::SkinYamlError::kEmptyDocument) {
    if (info.markers.found) {
      info.ownership = SymbolOwnershipStatus::kConflict;
      info.diagnostic = "Managed markers present in empty YAML document";
      return info;
    }
    info.valid_yaml = true;
    info.empty_or_null = true;
    info.ownership = SymbolOwnershipStatus::kAbsent;
    return info;
  }
  if (!parsed) {
    info.ownership = SymbolOwnershipStatus::kUnsupportedYaml;
    info.diagnostic = ydetail;
    return info;
  }
  if (info.root.kind == weasel::SkinYamlNode::Kind::kNull) {
    if (info.markers.found) {
      info.ownership = SymbolOwnershipStatus::kConflict;
      info.diagnostic = "Managed markers present in null YAML document";
      return info;
    }
    info.valid_yaml = true;
    info.empty_or_null = true;
    info.ownership = SymbolOwnershipStatus::kAbsent;
    return info;
  }
  if (info.root.kind != weasel::SkinYamlNode::Kind::kMapping) {
    info.ownership = SymbolOwnershipStatus::kUnsupportedYaml;
    info.diagnostic = "custom.yaml root must be a YAML mapping";
    return info;
  }

  info.valid_yaml = true;
  info.root_is_flow = info.root.is_flow;
  const weasel::SkinYamlNode* patch = info.root.Find("patch");
  if (!patch) {
    if (info.markers.found || NodeMentionsHareSymbols(info.root)) {
      info.ownership = SymbolOwnershipStatus::kConflict;
      info.diagnostic =
          "Unexpected Hare symbol declaration outside patch mapping";
      return info;
    }
    info.ownership = SymbolOwnershipStatus::kAbsent;
    return info;
  }

  info.has_patch = true;
  if (patch->kind == weasel::SkinYamlNode::Kind::kNull) {
    if (info.markers.found) {
      info.ownership = SymbolOwnershipStatus::kConflict;
      info.diagnostic = "Managed markers present without managed patch entries";
      return info;
    }
    info.patch_is_null = true;
    info.ownership = SymbolOwnershipStatus::kAbsent;
    return info;
  }
  if (patch->kind != weasel::SkinYamlNode::Kind::kMapping) {
    info.ownership = SymbolOwnershipStatus::kUnsupportedYaml;
    info.diagnostic = "patch must be a YAML mapping";
    return info;
  }

  info.patch_is_flow = patch->is_flow;
  std::vector<size_t> key_starts;
  if (!FindPatchKeyStartBytes(info.events, *patch, &key_starts)) {
    info.ownership = SymbolOwnershipStatus::kUnsupportedYaml;
    info.diagnostic = "Failed to align patch mapping key offsets";
    return info;
  }

  const auto& desc = GetSymbolFeatureDescriptor();
  bool saw_proc = false;
  bool saw_filter = false;
  bool saw_switch = false;
  bool saw_expand_key = false;
  bool saw_managed_version = false;

  for (size_t i = 0; i < patch->map.size(); ++i) {
    const std::string& k = patch->map[i].first;
    const weasel::SkinYamlNode& v = patch->map[i].second;
    const size_t ks = key_starts[i];
    const bool in_managed = info.markers.found &&
                            ks >= info.markers.begin_line_start &&
                            v.span.end_byte <= info.markers.end_line_end;
    const bool crosses_managed =
        info.markers.found && !in_managed &&
        ((ks >= info.markers.begin_line_start &&
          ks < info.markers.end_line_end) ||
         (v.span.end_byte > info.markers.begin_line_start &&
          v.span.end_byte <= info.markers.end_line_end));
    if (crosses_managed) {
      info.ownership = SymbolOwnershipStatus::kConflict;
      info.diagnostic = "Managed block boundary intersects an existing entry";
      return info;
    }

    if (in_managed) {
      if (k == kProcKey) {
        if (v.kind != weasel::SkinYamlNode::Kind::kScalar ||
            v.scalar != desc.processor_prescription) {
          info.ownership = SymbolOwnershipStatus::kConflict;
          info.diagnostic = "Managed processor entry was externally modified";
          return info;
        }
        saw_proc = true;
      } else if (k == kFilterBeforeLastKey) {
        if (saw_filter || v.kind != weasel::SkinYamlNode::Kind::kScalar ||
            v.scalar != desc.filter_prescription) {
          info.ownership = SymbolOwnershipStatus::kConflict;
          info.diagnostic = "Managed filter entry was externally modified";
          return info;
        }
        saw_filter = true;
        info.managed_filter_mode =
            SymbolFilterInsertMode::kBeforeLastUniquifier;
      } else if (k == kFilterAppendKey) {
        if (saw_filter || v.kind != weasel::SkinYamlNode::Kind::kScalar ||
            v.scalar != desc.filter_prescription) {
          info.ownership = SymbolOwnershipStatus::kConflict;
          info.diagnostic = "Managed filter entry was externally modified";
          return info;
        }
        saw_filter = true;
        info.managed_filter_mode = SymbolFilterInsertMode::kAppendFilter;
      } else if (k == kSwitchNextKey) {
        if (!ValidateManagedSwitchNode(v)) {
          info.ownership = SymbolOwnershipStatus::kConflict;
          info.diagnostic = "Managed switch entry was externally modified";
          return info;
        }
        saw_switch = true;
      } else if (k == kExpandKeyPath) {
        if (v.kind != weasel::SkinYamlNode::Kind::kScalar ||
            !IsAllowedSymbolExpandKey(v.scalar)) {
          info.ownership = SymbolOwnershipStatus::kConflict;
          info.diagnostic = "Managed expand_key was externally modified";
          return info;
        }
        saw_expand_key = true;
        info.managed_expand_key = v.scalar;
        info.managed_expand_key_span = v.span;
      } else if (k == kManagedVersionPath) {
        if (v.kind != weasel::SkinYamlNode::Kind::kScalar ||
            v.scalar != "1") {
          info.ownership = SymbolOwnershipStatus::kConflict;
          info.diagnostic = "Managed version was externally modified";
          return info;
        }
        saw_managed_version = true;
      } else {
        info.ownership = SymbolOwnershipStatus::kConflict;
        info.diagnostic =
            "Unexpected key inside Hare managed block: " + k;
        return info;
      }
    } else {
      info.has_other_patch_entries = true;
      if (k.find("hare_symbols") != std::string::npos ||
          k.find("hare.symbols") != std::string::npos ||
          NodeMentionsHareSymbols(v)) {
        info.ownership = SymbolOwnershipStatus::kConflict;
        info.diagnostic =
            "Manual Hare symbol declaration exists outside managed block";
        return info;
      }
      if (IsOverlappingPipelineKey(k) ||
          NodeHasNestedPipelineReplacement(k, v)) {
        info.ownership = SymbolOwnershipStatus::kUnsupportedYaml;
        info.diagnostic =
            "Existing custom.yaml contains overlapping pipeline edit: " + k;
        return info;
      }
    }
  }

  if (info.markers.found) {
    if (!(saw_proc && saw_filter && saw_switch && saw_expand_key &&
          saw_managed_version)) {
      info.ownership = SymbolOwnershipStatus::kConflict;
      info.diagnostic =
          "Managed block is incomplete or externally altered";
      return info;
    }
    if (!MatchesCanonicalManagedBlockText(utf8, info.markers,
                                          info.patch_is_flow,
                                          info.managed_filter_mode,
                                          info.managed_expand_key)) {
      info.ownership = SymbolOwnershipStatus::kConflict;
      info.diagnostic =
          "Managed block contains manual edits or comments";
      return info;
    }
    info.managed_present = true;
    info.ownership = SymbolOwnershipStatus::kManaged;
  } else {
    info.ownership = SymbolOwnershipStatus::kAbsent;
  }

  return info;
}

size_t BlockMappingLastContentEndByte(
    const std::vector<weasel::SkinYamlEvent>& events,
    const weasel::SkinYamlNode& map_node) {
  for (size_t i = 0; i < events.size(); ++i) {
    if (events[i].kind != weasel::SkinYamlEventKind::kMappingStart ||
        events[i].span.start_byte != map_node.span.start_byte) {
      continue;
    }
    int depth = 1;
    size_t best_end = 0;
    size_t end_idx = i;
    for (size_t j = i + 1; j < events.size(); ++j) {
      const auto k = events[j].kind;
      if (k == weasel::SkinYamlEventKind::kMappingStart ||
          k == weasel::SkinYamlEventKind::kSequenceStart) {
        ++depth;
      } else if (k == weasel::SkinYamlEventKind::kMappingEnd ||
                 k == weasel::SkinYamlEventKind::kSequenceEnd) {
        --depth;
        if (depth == 0) {
          end_idx = j;
          break;
        }
      }
      if (events[j].span.end_byte > events[j].span.start_byte) {
        best_end = (std::max)(best_end, events[j].span.end_byte);
      }
    }
    if (end_idx > i &&
        events[end_idx].span.end_byte == map_node.span.end_byte &&
        best_end > 0) {
      return best_end;
    }
  }
  size_t best = map_node.span.start_byte;
  for (const auto& kv : map_node.map) {
    if (kv.second.kind == weasel::SkinYamlNode::Kind::kMapping &&
        !kv.second.is_flow) {
      best = (std::max)(best, BlockMappingLastContentEndByte(events, kv.second));
    } else if (kv.second.span.end_byte > kv.second.span.start_byte) {
      best = (std::max)(best, kv.second.span.end_byte);
    }
  }
  return best;
}

size_t NullValueAnchorEndByte(const std::vector<weasel::SkinYamlEvent>& events,
                              const weasel::SkinYamlNode& null_node,
                              const std::string& key_name) {
  size_t best = null_node.span.start_byte;
  for (size_t i = 0; i + 1 < events.size(); ++i) {
    if (events[i].kind == weasel::SkinYamlEventKind::kScalar &&
        events[i].value == key_name &&
        events[i + 1].kind == weasel::SkinYamlEventKind::kScalar &&
        events[i + 1].span.start_byte == null_node.span.start_byte &&
        events[i + 1].span.end_byte == null_node.span.end_byte) {
      best = events[i].span.end_byte;
      break;
    }
  }
  return best;
}

size_t AdvancePastLineEnd(const std::string& text,
                          size_t byte_pos,
                          bool* out_had_newline) {
  if (out_had_newline)
    *out_had_newline = false;
  size_t pos = byte_pos;
  while (pos < text.size()) {
    if (text[pos] == '\n') {
      if (out_had_newline)
        *out_had_newline = true;
      return pos + 1;
    }
    ++pos;
  }
  return pos;
}

std::string DetectChildIndent(const std::string& text,
                              const weasel::SkinYamlNode& patch_node) {
  if (patch_node.map.empty())
    return "  ";
  // Inspect indentation on the line of the first entry in patch.
  const size_t start = patch_node.span.start_byte;
  size_t line_start = start;
  while (line_start > 0 && text[line_start - 1] != '\n') {
    --line_start;
  }
  std::string indent;
  for (size_t i = line_start; i < start; ++i) {
    if (text[i] == ' ' || text[i] == '\t') {
      indent.push_back(text[i]);
    } else {
      break;
    }
  }
  return indent.empty() ? std::string("  ") : indent;
}

std::string BuildManagedBody(const std::string& indent,
                             const std::string& eol,
                             bool is_flow,
                             SymbolFilterInsertMode mode,
                             const std::string& expand_key) {
  const auto& desc = GetSymbolFeatureDescriptor();
  const char* filter_key = (mode == SymbolFilterInsertMode::kBeforeLastUniquifier)
                               ? kFilterBeforeLastKey
                               : kFilterAppendKey;
  std::string s;
  if (!is_flow) {
    s += indent + "\"" + kProcKey + "\": " +
         QuoteYamlDouble(desc.processor_prescription) + eol;
    s += indent + "\"" + filter_key + "\": " +
         QuoteYamlDouble(desc.filter_prescription) + eol;
    s += indent + "\"" + kSwitchNextKey + "\":" + eol;
    s += indent + "  name: hare_symbols" + eol;
    s += indent + "  reset: 1" + eol;
    s += indent +
         "  states: [\"\xE7\xAC\xA6\xE5\x8F\xB7\xE5\x85\xB3\", "
         "\"\xE7\xAC\xA6\xE5\x8F\xB7\xE5\xBC\x80\"]" +
         eol;
    s += indent + "\"" + kExpandKeyPath + "\": " + QuoteYamlDouble(expand_key) +
         eol;
    s += indent + "\"" + kManagedVersionPath + "\": 1" + eol;
  } else {
    s += indent + "\"" + kProcKey + "\": " +
         QuoteYamlDouble(desc.processor_prescription) + "," + eol;
    s += indent + "\"" + filter_key + "\": " +
         QuoteYamlDouble(desc.filter_prescription) + "," + eol;
    s += indent + "\"" + kSwitchNextKey +
         "\": {name: hare_symbols, reset: 1, states: "
         "[\"\xE7\xAC\xA6\xE5\x8F\xB7\xE5\x85\xB3\", "
         "\"\xE7\xAC\xA6\xE5\x8F\xB7\xE5\xBC\x80\"]}," +
         eol;
    s += indent + "\"" + kExpandKeyPath + "\": " + QuoteYamlDouble(expand_key) +
         "," + eol;
    s += indent + "\"" + kManagedVersionPath + "\": 1" + eol;
  }
  return s;
}

std::string ComputeManagedBlockFingerprint(bool is_flow,
                                           SymbolFilterInsertMode mode,
                                           const std::string& expand_key) {
  const std::string canonical_body =
      BuildManagedBody("", "\n", is_flow, mode, expand_key);
  std::string full_hex;
  if (!ComputeSha256Hex(canonical_body, &full_hex) ||
      full_hex.size() < kManagedFingerprintHexLen) {
    return {};
  }
  return full_hex.substr(0, kManagedFingerprintHexLen);
}

std::string BuildBlockManagedSnippet(const std::string& indent,
                                     const std::string& eol,
                                     SymbolFilterInsertMode mode,
                                     const std::string& expand_key) {
  const std::string fp =
      ComputeManagedBlockFingerprint(/*is_flow=*/false, mode, expand_key);
  if (fp.empty())
    return {};
  std::string s;
  s += indent + kBeginMarkerPrefix + fp + eol;
  s += BuildManagedBody(indent, eol, /*is_flow=*/false, mode, expand_key);
  s += indent + kEndMarker + eol;
  return s;
}

std::string BuildFlowManagedSnippet(const std::string& indent,
                                    const std::string& eol,
                                    SymbolFilterInsertMode mode,
                                    const std::string& expand_key) {
  const std::string fp =
      ComputeManagedBlockFingerprint(/*is_flow=*/true, mode, expand_key);
  if (fp.empty())
    return {};
  std::string s;
  s += indent + kBeginMarkerPrefix + fp + eol;
  s += BuildManagedBody(indent, eol, /*is_flow=*/true, mode, expand_key);
  s += indent + kEndMarker + eol;
  return s;
}

bool ValidateProposedYaml(const std::string& yaml,
                          RimeApi* rime,
                          std::string* out_err) {
  weasel::SkinYamlLimits limits;
  limits.max_bytes = kMaxCustomYamlBytes;
  limits.max_depth = kMaxCustomYamlDepth;
  limits.max_scalars = kMaxCustomYamlScalars;
  limits.reject_duplicate_keys = true;
  limits.reject_aliases = true;
  limits.reject_tags = false;
  limits.reject_merge_keys = true;
  limits.require_single_document = true;

  weasel::SkinYamlNode root;
  weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
  std::string ydetail;
  const bool parsed =
      weasel::ParseSkinYamlDocument(yaml, limits, &root, &yerr, &ydetail);
  if (!parsed && yerr != weasel::SkinYamlError::kEmptyDocument) {
    if (out_err)
      *out_err = "Post-patch YAML validation failed: " + ydetail;
    return false;
  }

  if (rime && RIME_PROVIDED(rime, config_init) &&
      RIME_PROVIDED(rime, config_load_string) &&
      RIME_PROVIDED(rime, config_close)) {
    RimeConfig cfg = {nullptr};
    if (!rime->config_init(&cfg)) {
      if (out_err)
        *out_err = "rime->config_init failed";
      return false;
    }
    const Bool ok = rime->config_load_string(&cfg, yaml.c_str());
    rime->config_close(&cfg);
    if (!ok) {
      if (out_err)
        *out_err = "rime->config_load_string rejected proposed YAML";
      return false;
    }
  }
  return true;
}

bool LocateSourceSchemaFile(const fs::path& user_dir,
                            const fs::path& shared_dir,
                            const std::string& schema_id,
                            fs::path* out_path) {
  if (!out_path)
    return false;
  out_path->clear();
  const std::wstring filename = AsciiToWide(schema_id) + L".schema.yaml";
  const fs::path user_schema = user_dir / filename;
  if (RegularFileExistsNoReparse(user_schema)) {
    *out_path = user_schema;
    return true;
  }
  const fs::path shared_schema = shared_dir / filename;
  if (RegularFileExistsNoReparse(shared_schema)) {
    *out_path = shared_schema;
    return true;
  }
  return false;
}

bool VerifyCompiledSchemaState(
    RimeApi* rime,
    const std::string& schema_id,
    bool expect_enabled,
    const std::string& expect_expand_key,
    SymbolFilterInsertMode expect_insert_mode,
    const std::vector<std::string>& expected_base_processors,
    const std::vector<std::string>& expected_base_filters,
    std::string* out_err) {
  if (!rime || !RIME_PROVIDED(rime, schema_open) ||
      !RIME_PROVIDED(rime, config_close)) {
    if (out_err)
      *out_err = "Rime schema_open API unavailable";
    return false;
  }
  RimeConfigGuard guard{rime};
  if (!rime->schema_open(schema_id.c_str(), &guard.cfg)) {
    if (out_err)
      *out_err = "Failed to open compiled schema after deploy";
    return false;
  }
  guard.open = true;

  const auto& desc = GetSymbolFeatureDescriptor();
  const auto procs = ReadConfigStringList(rime, &guard.cfg, "engine/processors");
  const auto filters = ReadConfigStringList(rime, &guard.cfg, "engine/filters");
  const auto switches = ReadConfigSwitches(rime, &guard.cfg);

  char key_buf[128] = {};
  std::string actual_key;
  if (RIME_PROVIDED(rime, config_get_string) &&
      rime->config_get_string(&guard.cfg, desc.expand_key_path, key_buf,
                              sizeof(key_buf))) {
    actual_key = key_buf;
  }
  int managed_ver = 0;
  const bool has_ver =
      RIME_PROVIDED(rime, config_get_int) &&
      rime->config_get_int(&guard.cfg, desc.managed_version_path, &managed_ver);

  bool has_switch = false;
  bool switch_reset_one = false;
  for (const auto& sw : switches) {
    if (sw.name == desc.switch_name) {
      has_switch = true;
      switch_reset_one = sw.has_reset && sw.reset == 1;
    }
  }

  std::vector<std::string> actual_base_procs;
  for (const auto& p : procs) {
    if (p != desc.processor_prescription)
      actual_base_procs.push_back(p);
  }
  std::vector<std::string> actual_base_filters;
  for (const auto& f : filters) {
    if (f != desc.filter_prescription)
      actual_base_filters.push_back(f);
  }

  if (actual_base_procs != expected_base_processors) {
    if (out_err)
      *out_err = "Unrelated processor order changed after deployment";
    return false;
  }
  if (actual_base_filters != expected_base_filters) {
    if (out_err)
      *out_err = "Unrelated filter order changed after deployment";
    return false;
  }

  if (expect_enabled) {
    if (procs.empty() || procs.front() != desc.processor_prescription) {
      if (out_err)
        *out_err = "Hare processor not placed at index 0";
      return false;
    }
    const size_t proc_count = static_cast<size_t>(
        std::count(procs.begin(), procs.end(), desc.processor_prescription));
    if (proc_count != 1) {
      if (out_err)
        *out_err = "Duplicate Hare processor detected";
      return false;
    }
    const size_t filter_count = static_cast<size_t>(
        std::count(filters.begin(), filters.end(), desc.filter_prescription));
    if (filter_count != 1) {
      if (out_err)
        *out_err = "Hare filter missing or duplicated";
      return false;
    }
    if (expect_insert_mode == SymbolFilterInsertMode::kBeforeLastUniquifier) {
      if (filters.size() < 2 ||
          ExtractFilterBaseName(filters[filters.size() - 1]) != "uniquifier" ||
          filters[filters.size() - 2] != desc.filter_prescription) {
        if (out_err)
          *out_err = "Hare filter not placed immediately before terminal uniquifier";
        return false;
      }
    } else {
      if (filters.empty() || filters.back() != desc.filter_prescription) {
        if (out_err)
          *out_err = "Hare filter not appended as final filter";
        return false;
      }
    }
    if (!has_switch || !switch_reset_one) {
      if (out_err)
        *out_err = "hare_symbols switch missing or reset != 1";
      return false;
    }
    if (actual_key != expect_expand_key) {
      if (out_err)
        *out_err = "hare_symbols/expand_key mismatch after deploy";
      return false;
    }
    if (!has_ver || managed_ver != desc.managed_version) {
      if (out_err)
        *out_err = "hare_symbols/managed_version mismatch after deploy";
      return false;
    }
  } else {
    if (std::find(procs.begin(), procs.end(), desc.processor_prescription) !=
        procs.end()) {
      if (out_err)
        *out_err = "Hare processor still present after disable";
      return false;
    }
    if (std::find(filters.begin(), filters.end(), desc.filter_prescription) !=
        filters.end()) {
      if (out_err)
        *out_err = "Hare filter still present after disable";
      return false;
    }
    if (has_switch) {
      if (out_err)
        *out_err = "hare_symbols switch still present after disable";
      return false;
    }
    if (!actual_key.empty() || has_ver) {
      if (out_err)
        *out_err = "hare_symbols settings still present after disable";
      return false;
    }
  }
  return true;
}

struct DependentSchemaGraphResult {
  bool complete = true;
  std::vector<std::pair<std::string, fs::path>> dependents;
};

void CollectReferencedSchemaIdsFromText(
    const std::string& text,
    const std::set<std::string>& enabled_ids,
    std::set<std::string>* out_refs) {
  if (!out_refs || text.empty())
    return;

  // Scan `<schema_id>.schema:` references (e.g. `__include: base.schema:/engine`).
  static constexpr std::string_view kSchemaSuffix = ".schema:";
  size_t pos = 0;
  while ((pos = text.find(kSchemaSuffix, pos)) != std::string::npos) {
    size_t start = pos;
    while (start > 0) {
      const unsigned char c = static_cast<unsigned char>(text[start - 1]);
      const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '_' || c == '-' ||
                      c == '.';
      if (!ok)
        break;
      --start;
    }
    if (start < pos) {
      const std::string cand = text.substr(start, pos - start);
      if (IsValidSchemaId(cand)) {
        out_refs->insert(cand);
      }
    }
    pos += kSchemaSuffix.size();
  }

  // Also check `<enabled_schema_id>:/` shorthand references.
  for (const auto& id : enabled_ids) {
    if (text.find(id + ":/") != std::string::npos) {
      out_refs->insert(id);
    }
  }
}

// M6: Computes the full cycle-safe transitive closure of enabled schemas that
// include or depend on `parent_schema_id` (e.g. A -> B -> C or cyclic graphs).
// If any enabled schema source cannot be located or read reliably, marks
// `complete = false` so the caller falls back cleanly to checked
// `workspace_update`.
DependentSchemaGraphResult FindDependentEnabledSchemas(
    RimeApi* rime,
    const fs::path& user_dir,
    const fs::path& shared_dir,
    const std::string& parent_schema_id) {
  DependentSchemaGraphResult result;
  const SymbolSchemaListResult list = ListSymbolSchemas(rime);
  if (!list.ok) {
    result.complete = false;
    return result;
  }

  std::set<std::string> enabled_ids;
  std::map<std::string, fs::path> enabled_sources;
  for (const auto& item : list.schemas) {
    enabled_ids.insert(item.schema_id);
  }

  std::map<std::string, std::vector<std::string>> reverse_deps;
  std::set<std::string> inspected_nodes;
  std::queue<std::string> inspect_queue;
  for (const auto& item : list.schemas) {
    if (inspected_nodes.insert(item.schema_id).second) {
      inspect_queue.push(item.schema_id);
    }
  }

  while (!inspect_queue.empty()) {
    const std::string schema_id = inspect_queue.front();
    inspect_queue.pop();
    const bool is_enabled = (enabled_ids.count(schema_id) > 0);

    fs::path src_path;
    if (!LocateSourceSchemaFile(user_dir, shared_dir, schema_id, &src_path)) {
      if (is_enabled)
        result.complete = false;
      continue;
    }
    if (is_enabled) {
      enabled_sources[schema_id] = src_path;
    }

    bool src_existed = false;
    std::string src_text;
    if (!ReadFileExact(src_path, &src_existed, &src_text, nullptr,
                       kMaxCustomYamlBytes) ||
        !src_existed) {
      result.complete = false;
      continue;
    }

    std::set<std::string> direct_parents;
    CollectReferencedSchemaIdsFromText(src_text, enabled_ids, &direct_parents);

    const fs::path custom_path =
        user_dir / (AsciiToWide(schema_id) + L".custom.yaml");
    bool custom_existed = false;
    std::string custom_text;
    if (!ReadFileExact(custom_path, &custom_existed, &custom_text, nullptr,
                       kMaxCustomYamlBytes)) {
      result.complete = false;
    } else if (custom_existed) {
      CollectReferencedSchemaIdsFromText(custom_text, enabled_ids,
                                         &direct_parents);
    }

    if (is_enabled) {
      RimeConfigGuard dcfg{rime};
      if (rime && RIME_PROVIDED(rime, schema_open) &&
          rime->schema_open(schema_id.c_str(), &dcfg.cfg)) {
        dcfg.open = true;
        bool invalid_dep = false;
        for (const auto& dep_id : ReadConfigStringList(
                 rime, &dcfg.cfg, "schema/dependencies", &invalid_dep)) {
          if (IsValidSchemaId(dep_id)) {
            direct_parents.insert(dep_id);
          }
        }
        if (invalid_dep)
          result.complete = false;
      } else {
        result.complete = false;
      }
    }

    direct_parents.erase(schema_id);
    for (const auto& p : direct_parents) {
      reverse_deps[p].push_back(schema_id);
      if (inspected_nodes.insert(p).second) {
        inspect_queue.push(p);
      }
    }
  }

  // BFS from `parent_schema_id` with cycle-safe `visited` set.
  std::set<std::string> visited{parent_schema_id};
  std::queue<std::string> bfs;
  bfs.push(parent_schema_id);
  while (!bfs.empty()) {
    const std::string cur = bfs.front();
    bfs.pop();
    const auto it = reverse_deps.find(cur);
    if (it == reverse_deps.end())
      continue;
    for (const auto& child : it->second) {
      if (!visited.insert(child).second)
        continue;
      bfs.push(child);
      const auto src_it = enabled_sources.find(child);
      if (src_it != enabled_sources.end()) {
        result.dependents.emplace_back(child, src_it->second);
      }
    }
  }

  return result;
}

}  // namespace

const SymbolFeatureDescriptor& GetSymbolFeatureDescriptor() {
  static constexpr SymbolFeatureDescriptor kDescriptor{};
  return kDescriptor;
}

bool IsValidSchemaId(const std::string& schema_id) {
  if (schema_id.empty() || schema_id.size() > 128u)
    return false;
  if (schema_id.front() == '.' || schema_id.back() == '.')
    return false;
  if (schema_id.find("..") != std::string::npos)
    return false;
  for (unsigned char c : schema_id) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
    if (!ok)
      return false;
  }

  // Reject Windows reserved device names (including stem before first dot).
  std::string stem = schema_id;
  const size_t dot = stem.find('.');
  if (dot != std::string::npos)
    stem.resize(dot);
  for (char& ch : stem)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL")
    return false;
  if (stem.size() == 4 &&
      (stem.rfind("COM", 0) == 0 || stem.rfind("LPT", 0) == 0) &&
      stem[3] >= '1' && stem[3] <= '9') {
    return false;
  }
  return true;
}

bool IsAllowedSymbolExpandKey(const std::string& key) {
  return key == "F6" || key == "F7" || key == "F8" || key == "F9";
}

const char* SymbolDeployStatusCode(SymbolDeployStatus status) {
  switch (status) {
    case SymbolDeployStatus::kOk:
      return "ok";
    case SymbolDeployStatus::kUnchanged:
      return "unchanged";
    case SymbolDeployStatus::kSavedPendingReload:
      return "saved_pending_reload";
    case SymbolDeployStatus::kReloadFailed:
      return "reload_failed";
    case SymbolDeployStatus::kBusy:
      return "busy";
    case SymbolDeployStatus::kConflict:
      return "conflict";
    case SymbolDeployStatus::kInvalidKey:
      return "invalid_key";
    case SymbolDeployStatus::kKeyConflict:
      return "key_conflict";
    case SymbolDeployStatus::kMissingModule:
      return "missing_module";
    case SymbolDeployStatus::kUnsupportedPipeline:
      return "unsupported_pipeline";
    case SymbolDeployStatus::kUnsupportedYaml:
      return "unsupported_yaml";
    case SymbolDeployStatus::kBackupFailed:
      return "backup_failed";
    case SymbolDeployStatus::kMaintenanceFailed:
      return "maintenance_failed";
    case SymbolDeployStatus::kDeployFailedRolledBack:
      return "deploy_failed_rolled_back";
    case SymbolDeployStatus::kRecoveryRequired:
      return "recovery_required";
  }
  return "deploy_failed_rolled_back";
}

const char* SymbolOwnershipCode(SymbolOwnershipStatus ownership) {
  switch (ownership) {
    case SymbolOwnershipStatus::kAbsent:
      return "absent";
    case SymbolOwnershipStatus::kManaged:
      return "managed";
    case SymbolOwnershipStatus::kConflict:
      return "conflict";
    case SymbolOwnershipStatus::kInherited:
      return "inherited";
    case SymbolOwnershipStatus::kUnsupportedPipeline:
      return "unsupported_pipeline";
    case SymbolOwnershipStatus::kUnsupportedYaml:
      return "unsupported_yaml";
  }
  return "conflict";
}

bool VerifyHareSymbolModulesPresent(const fs::path& user_dir,
                                    const fs::path& shared_dir) {
  auto has_file = [&](const wchar_t* name) -> bool {
    if (!user_dir.empty() &&
        RegularFileExistsNoReparse(user_dir / L"lua" / L"hare" / name)) {
      return true;
    }
    if (!shared_dir.empty() &&
        RegularFileExistsNoReparse(shared_dir / L"lua" / L"hare" / name)) {
      return true;
    }
    return false;
  };
  return has_file(L"symbols.lua") && has_file(L"symbols_data.lua");
}

SymbolSchemaListResult ListSymbolSchemas(RimeApi* rime) {
  SymbolSchemaListResult result;
  if (!rime || !RIME_PROVIDED(rime, get_schema_list) ||
      !RIME_PROVIDED(rime, free_schema_list)) {
    result.error_code = "rime_api_unavailable";
    return result;
  }

  RimeSchemaList list = {};
  if (!rime->get_schema_list(&list)) {
    result.error_code = "schema_list_failed";
    return result;
  }

  struct ListGuard {
    RimeApi* api;
    RimeSchemaList* l;
    ~ListGuard() { api->free_schema_list(l); }
  } guard{rime, &list};

  std::set<std::string> seen;
  for (size_t i = 0; i < list.size; ++i) {
    const auto& item = list.list[i];
    if (!item.schema_id)
      continue;
    std::string id(item.schema_id);
    if (!IsValidSchemaId(id) || !seen.insert(id).second)
      continue;
    SymbolSchemaListItem entry;
    entry.schema_id = std::move(id);
    entry.name = item.name && item.name[0] ? std::string(item.name)
                                           : entry.schema_id;
    result.schemas.push_back(std::move(entry));
  }

  // Match Switcher::CreateSchema preselection: var/previously_selected_schema
  // from user.yaml if still enabled, otherwise first enabled schema.
  std::string preferred;
  if (RIME_PROVIDED(rime, user_config_open) &&
      RIME_PROVIDED(rime, config_get_string) &&
      RIME_PROVIDED(rime, config_close)) {
    RimeConfigGuard ucfg{rime};
    if (rime->user_config_open("user", &ucfg.cfg)) {
      ucfg.open = true;
      char buf[256] = {};
      if (rime->config_get_string(&ucfg.cfg, "var/previously_selected_schema",
                                  buf, sizeof(buf))) {
        preferred = buf;
      }
    }
  }
  if (!preferred.empty() && seen.count(preferred) > 0) {
    result.default_selected_schema_id = preferred;
  } else if (!result.schemas.empty()) {
    result.default_selected_schema_id = result.schemas.front().schema_id;
  }

  result.ok = true;
  return result;
}

SymbolSettingsSnapshot ReadSymbolSettings(
    RimeApi* rime,
    const SymbolSettingsLocation& location) {
  SymbolSettingsSnapshot snap;
  snap.schema_id = location.schema_id;

  if (!IsValidSchemaId(location.schema_id)) {
    snap.code = "invalid_schema";
    snap.diagnostic = "Invalid schema ID";
    return snap;
  }
  if (!rime || !RIME_PROVIDED(rime, schema_open) ||
      !RIME_PROVIDED(rime, config_open) || !RIME_PROVIDED(rime, config_close)) {
    snap.code = "rime_api_unavailable";
    snap.diagnostic = "Rime config API unavailable";
    return snap;
  }

  snap.modules_present =
      VerifyHareSymbolModulesPresent(location.user_dir, location.shared_dir);

  // Verify schema is enabled via host-enumerated schema list.
  const SymbolSchemaListResult list = ListSymbolSchemas(rime);
  if (!list.ok) {
    snap.code = list.error_code;
    snap.diagnostic = "Failed to enumerate enabled schemas";
    return snap;
  }
  bool found_schema = false;
  std::string exact_schema_id = location.schema_id;
  for (const auto& item : list.schemas) {
    if (item.schema_id == location.schema_id) {
      found_schema = true;
      exact_schema_id = item.schema_id;
      snap.schema_id = item.schema_id;
      snap.schema_name = item.name;
      break;
    }
  }
  if (!found_schema) {
    snap.code = "schema_not_enabled";
    snap.diagnostic = "Schema is not in the enabled schema list";
    return snap;
  }

  RimeConfigGuard scfg{rime};
  if (!rime->schema_open(exact_schema_id.c_str(), &scfg.cfg)) {
    snap.code = "schema_open_failed";
    snap.diagnostic = "Failed to open deployed schema configuration";
    return snap;
  }
  scfg.open = true;

  const auto& desc = GetSymbolFeatureDescriptor();
  bool procs_invalid = false;
  bool filters_invalid = false;
  const auto procs =
      ReadConfigStringList(rime, &scfg.cfg, "engine/processors", &procs_invalid);
  const auto filters =
      ReadConfigStringList(rime, &scfg.cfg, "engine/filters", &filters_invalid);
  const auto switches = ReadConfigSwitches(rime, &scfg.cfg);

  for (const auto& p : procs) {
    if (p != desc.processor_prescription)
      snap.base_processors.push_back(p);
  }
  for (const auto& f : filters) {
    if (f != desc.filter_prescription)
      snap.base_filters.push_back(f);
  }

  snap.insert_mode =
      AnalyzeFilterPipeline(filters, procs, procs_invalid || filters_invalid);

  // Collect keybinding conflicts from both default.yaml and schema config.
  std::map<std::string, std::string> conflicts;
  {
    RimeConfigGuard dcfg{rime};
    if (rime->config_open("default", &dcfg.cfg)) {
      dcfg.open = true;
      CollectKeyConflictsFromConfig(rime, &dcfg.cfg, &conflicts);
    }
  }
  CollectKeyConflictsFromConfig(rime, &scfg.cfg, &conflicts);

  snap.available_keys.clear();
  for (const char* k : desc.allowed_expand_keys) {
    SymbolKeyOption opt;
    opt.key = k;
    const auto it = conflicts.find(opt.key);
    if (it != conflicts.end()) {
      opt.available = false;
      opt.conflict_reason = it->second;
    } else {
      opt.available = true;
    }
    snap.available_keys.push_back(std::move(opt));
  }

  snap.pipeline_fingerprint =
      ComputePipelineFingerprint(procs, filters, switches, conflicts);

  // Inspect deployed Hare component presence.
  const bool deployed_has_proc =
      std::find(procs.begin(), procs.end(), desc.processor_prescription) !=
      procs.end();
  const bool deployed_has_filter =
      std::find(filters.begin(), filters.end(), desc.filter_prescription) !=
      filters.end();
  bool deployed_has_switch = false;
  for (const auto& sw : switches) {
    if (sw.name == desc.switch_name)
      deployed_has_switch = true;
  }
  const bool deployed_has_any =
      deployed_has_proc || deployed_has_filter || deployed_has_switch;

  char key_buf[128] = {};
  std::string deployed_key;
  if (RIME_PROVIDED(rime, config_get_string) &&
      rime->config_get_string(&scfg.cfg, desc.expand_key_path, key_buf,
                              sizeof(key_buf))) {
    deployed_key = key_buf;
  }

  // Inspect <user_dir>/<schema_id>.custom.yaml.
  const fs::path custom_path =
      location.user_dir / (AsciiToWide(location.schema_id) + L".custom.yaml");
  std::string custom_bytes;
  snap.source_snapshot = ReadCustomYamlSnapshot(custom_path, &custom_bytes);
  if (snap.source_snapshot.state == weasel::FileHashState::kReadError) {
    snap.ownership = SymbolOwnershipStatus::kUnsupportedYaml;
    snap.code = "unsupported_yaml";
    snap.diagnostic = snap.source_snapshot.error_detail;
    snap.ok = true;
    return snap;
  }

  const CustomYamlInspection yaml_info =
      (snap.source_snapshot.state == weasel::FileHashState::kPresent)
          ? InspectCustomYaml(custom_bytes)
          : CustomYamlInspection{/*valid_yaml=*/true, /*empty_or_null=*/true};

  if (yaml_info.ownership == SymbolOwnershipStatus::kUnsupportedYaml) {
    snap.ownership = SymbolOwnershipStatus::kUnsupportedYaml;
    snap.code = "unsupported_yaml";
    snap.diagnostic = yaml_info.diagnostic;
  } else if (yaml_info.ownership == SymbolOwnershipStatus::kConflict) {
    snap.ownership = SymbolOwnershipStatus::kConflict;
    snap.code = "conflict";
    snap.diagnostic = yaml_info.diagnostic;
  } else if (snap.insert_mode == SymbolFilterInsertMode::kUnsupported) {
    snap.ownership = SymbolOwnershipStatus::kUnsupportedPipeline;
    snap.code = "unsupported_pipeline";
    snap.diagnostic =
        "Schema filter pipeline has multiple or non-terminal uniquifiers";
  } else if (yaml_info.managed_present) {
    // H4: Also verify deployed hare_symbols/expand_key consistency against the
    // managed block so out-of-band divergence is surfaced as conflict.
    if (!deployed_key.empty() && deployed_key != yaml_info.managed_expand_key) {
      snap.ownership = SymbolOwnershipStatus::kConflict;
      snap.code = "conflict";
      snap.enabled = deployed_has_proc && deployed_has_filter;
      snap.expand_key = yaml_info.managed_expand_key;
      snap.diagnostic =
          "Deployed hare_symbols/expand_key diverges from managed block";
    } else {
      snap.ownership = SymbolOwnershipStatus::kManaged;
      snap.enabled = true;
      snap.expand_key = yaml_info.managed_expand_key;
    }
  } else if (deployed_has_any) {
    // Deployed schema has Hare declarations without a managed block in this
    // schema's own custom.yaml (e.g. inherited via __include or baked into
    // schema source). Do not duplicate or alter parent schemas.
    snap.ownership = SymbolOwnershipStatus::kInherited;
    snap.enabled = deployed_has_proc && deployed_has_filter;
    snap.code = "conflict";
    snap.diagnostic =
        "Hare symbol components are inherited or declared in parent schema";
  } else {
    snap.ownership = SymbolOwnershipStatus::kAbsent;
    snap.enabled = false;
  }

  if (snap.expand_key.empty() || !IsAllowedSymbolExpandKey(snap.expand_key)) {
    snap.expand_key = IsAllowedSymbolExpandKey(deployed_key)
                          ? deployed_key
                          : std::string(desc.default_expand_key);
  } else if (!yaml_info.managed_present &&
             IsAllowedSymbolExpandKey(deployed_key)) {
    snap.expand_key = deployed_key;
  }

  if (snap.code.empty() && !snap.modules_present) {
    snap.code = "missing_module";
    snap.diagnostic = "Hare symbol Lua modules are missing";
  }

  snap.ok = true;
  return snap;
}

SymbolPatchResult PatchSymbolSettingsText(const std::string& original_utf8,
                                          const SymbolPatchRequest& request,
                                          RimeApi* rime) {
  SymbolPatchResult res;
  if (request.enable && !IsAllowedSymbolExpandKey(request.expand_key)) {
    res.status = SymbolPatchStatus::kInvalidKey;
    res.diagnostic = "Unsupported expand_key";
    return res;
  }
  if (request.enable &&
      request.insert_mode == SymbolFilterInsertMode::kUnsupported) {
    res.status = SymbolPatchStatus::kUnsupportedPipeline;
    res.diagnostic = "Unsupported filter pipeline";
    return res;
  }

  const CustomYamlInspection info = InspectCustomYaml(original_utf8);
  if (info.ownership == SymbolOwnershipStatus::kUnsupportedYaml) {
    res.status = SymbolPatchStatus::kUnsupportedYaml;
    res.diagnostic = info.diagnostic;
    return res;
  }
  if (info.ownership == SymbolOwnershipStatus::kConflict) {
    res.status = SymbolPatchStatus::kConflict;
    res.diagnostic = info.diagnostic;
    return res;
  }

  const std::string eol = DetectLineEnding(original_utf8);
  std::string out = original_utf8;

  if (!request.enable) {
    if (!info.managed_present) {
      res.status = SymbolPatchStatus::kUnchanged;
      res.changed = false;
      res.patched_yaml = original_utf8;
      return res;
    }

    // Remove the exact managed block [begin_line_start, end_line_end).
    if (info.patch_is_flow) {
      size_t erase_start = info.markers.begin_line_start;
      size_t erase_end = info.markers.end_line_end;
      // If there are other entries before our block inside the flow mapping,
      // remove the trailing comma that preceded our managed block.
      if (info.has_other_patch_entries) {
        size_t back = erase_start;
        while (back > 0 && (out[back - 1] == ' ' || out[back - 1] == '\t' ||
                            out[back - 1] == '\r' || out[back - 1] == '\n')) {
          --back;
        }
        if (back > 0 && out[back - 1] == ',') {
          out.erase(back - 1, 1);
          --erase_start;
          --erase_end;
        }
      }
      out.erase(erase_start, erase_end - erase_start);
    } else {
      out.erase(info.markers.begin_line_start,
                info.markers.end_line_end - info.markers.begin_line_start);
      // If patch had no other entries, ensure patch remains a valid empty
      // mapping (`patch: {}`) rather than an empty/dangling header.
      if (!info.has_other_patch_entries) {
        const weasel::SkinYamlNode* patch = info.root.Find("patch");
        if (patch) {
          // Locate the exact `patch` key scalar event preceding `patch` value.
          size_t patch_key_end = std::string::npos;
          for (size_t i = 0; i + 1 < info.events.size(); ++i) {
            if (info.events[i].kind == weasel::SkinYamlEventKind::kScalar &&
                info.events[i].value == "patch" &&
                info.events[i + 1].kind ==
                    weasel::SkinYamlEventKind::kMappingStart &&
                info.events[i + 1].span.start_byte == patch->span.start_byte) {
              patch_key_end = info.events[i].span.end_byte;
              break;
            }
          }
          if (patch_key_end != std::string::npos &&
              patch_key_end <= info.markers.begin_line_start) {
            size_t colon = patch_key_end;
            while (colon < out.size() && out[colon] != ':' &&
                   out[colon] != '\r' && out[colon] != '\n') {
              ++colon;
            }
            if (colon < out.size() && out[colon] == ':') {
              out.insert(colon + 1, " {}");
            }
          }
        }
      }
    }

    if (!ValidateProposedYaml(out, rime, &res.diagnostic)) {
      res.status = SymbolPatchStatus::kUnsupportedYaml;
      return res;
    }
    res.status = SymbolPatchStatus::kOk;
    res.changed = true;
    res.patched_yaml = std::move(out);
    return res;
  }

  // Enable / update path.
  if (info.managed_present) {
    if (info.managed_expand_key == request.expand_key &&
        info.managed_filter_mode == request.insert_mode) {
      res.status = SymbolPatchStatus::kUnchanged;
      res.changed = false;
      res.patched_yaml = original_utf8;
      return res;
    }

    if (info.managed_filter_mode == request.insert_mode) {
      // Key-only update: replace ONLY the managed expand_key value span and
      // the canonical 16-hex header fingerprint span (in reverse byte order so
      // offsets remain exact).
      const std::string new_fp = ComputeManagedBlockFingerprint(
          info.patch_is_flow, request.insert_mode, request.expand_key);
      const size_t s = info.managed_expand_key_span.start_byte;
      const size_t e = info.managed_expand_key_span.end_byte;
      const size_t fp_s = info.markers.fp_start;
      const size_t fp_e = info.markers.fp_end;
      if (new_fp.size() != kManagedFingerprintHexLen || s >= e ||
          e > out.size() || fp_s >= fp_e || fp_e >= s) {
        res.status = SymbolPatchStatus::kUnsupportedYaml;
        res.diagnostic = "Invalid managed header or expand_key scalar span";
        return res;
      }
      out.replace(s, e - s, QuoteYamlDouble(request.expand_key));
      out.replace(fp_s, fp_e - fp_s, new_fp);
    } else {
      // Filter insertion strategy changed (e.g. schema gained/lost uniquifier):
      // replace the exact managed block preserving surrounding content.
      const std::string replacement =
          info.patch_is_flow
              ? BuildFlowManagedSnippet(info.markers.indent, eol,
                                        request.insert_mode, request.expand_key)
              : BuildBlockManagedSnippet(info.markers.indent, eol,
                                         request.insert_mode,
                                         request.expand_key);
      if (replacement.empty()) {
        res.status = SymbolPatchStatus::kUnsupportedYaml;
        res.diagnostic = "Failed to compute managed block fingerprint";
        return res;
      }
      out.replace(info.markers.begin_line_start,
                  info.markers.end_line_end - info.markers.begin_line_start,
                  replacement);
    }

    if (!ValidateProposedYaml(out, rime, &res.diagnostic)) {
      res.status = SymbolPatchStatus::kUnsupportedYaml;
      return res;
    }
    res.status = SymbolPatchStatus::kOk;
    res.changed = true;
    res.patched_yaml = std::move(out);
    return res;
  }

  // Fresh enable: insert managed block under `patch`.
  const bool target_is_flow =
      info.patch_is_flow ||
      ((!info.has_patch || info.patch_is_null) && info.root_is_flow);
  if (ComputeManagedBlockFingerprint(target_is_flow, request.insert_mode,
                                     request.expand_key)
          .empty()) {
    res.status = SymbolPatchStatus::kUnsupportedYaml;
    res.diagnostic = "Failed to compute managed block fingerprint";
    return res;
  }
  if (info.empty_or_null) {
    // Preserve BOM and comments; append patch block cleanly.
    const size_t bom =
        (out.size() >= 3 && static_cast<unsigned char>(out[0]) == 0xEF &&
         static_cast<unsigned char>(out[1]) == 0xBB &&
         static_cast<unsigned char>(out[2]) == 0xBF)
            ? 3u
            : 0u;
    if (out.size() > bom && out.back() != '\n') {
      out.append(eol);
    }
    out.append("patch:");
    out.append(eol);
    out.append(
        BuildBlockManagedSnippet("  ", eol, request.insert_mode, request.expand_key));
  } else if (!info.has_patch) {
    if (info.root_is_flow) {
      if (info.root.span.end_byte == 0 ||
          out[info.root.span.end_byte - 1] != '}') {
        res.status = SymbolPatchStatus::kUnsupportedYaml;
        res.diagnostic = "Malformed flow mapping root";
        return res;
      }
      std::string insertion;
      if (!info.root.map.empty())
        insertion += ",";
      insertion += eol + "  patch: {" + eol;
      insertion += BuildFlowManagedSnippet("    ", eol, request.insert_mode,
                                           request.expand_key);
      insertion += "  }" + eol;
      out.insert(info.root.span.end_byte - 1, insertion);
    } else {
      bool had_nl = false;
      const size_t ins = AdvancePastLineEnd(
          out, BlockMappingLastContentEndByte(info.events, info.root), &had_nl);
      std::string block;
      if (!had_nl && ins > 0)
        block.append(eol);
      block.append("patch:");
      block.append(eol);
      block.append(BuildBlockManagedSnippet("  ", eol, request.insert_mode,
                                            request.expand_key));
      out.insert(ins, block);
    }
  } else if (info.patch_is_null) {
    const weasel::SkinYamlNode* patch = info.root.Find("patch");
    if (info.root_is_flow) {
      std::string rep = "{" + eol +
                        BuildFlowManagedSnippet("    ", eol, request.insert_mode,
                                                request.expand_key) +
                        "  }";
      if (patch->span.start_byte == patch->span.end_byte &&
          patch->span.start_byte > 0 &&
          out[patch->span.start_byte - 1] == ':') {
        out.insert(patch->span.start_byte, " " + rep);
      } else {
        out.replace(patch->span.start_byte,
                    patch->span.end_byte - patch->span.start_byte, rep);
      }
    } else {
      size_t anchor_end = NullValueAnchorEndByte(info.events, *patch, "patch");
      if (patch->span.end_byte > patch->span.start_byte) {
        out.erase(patch->span.start_byte,
                  patch->span.end_byte - patch->span.start_byte);
        anchor_end = patch->span.start_byte;
      }
      bool had_nl = false;
      const size_t ins = AdvancePastLineEnd(out, anchor_end, &had_nl);
      std::string block;
      if (!had_nl)
        block.append(eol);
      block.append(BuildBlockManagedSnippet("  ", eol, request.insert_mode,
                                            request.expand_key));
      out.insert(ins, block);
    }
  } else {
    const weasel::SkinYamlNode* patch = info.root.Find("patch");
    if (info.patch_is_flow) {
      if (patch->span.end_byte == 0 || out[patch->span.end_byte - 1] != '}') {
        res.status = SymbolPatchStatus::kUnsupportedYaml;
        res.diagnostic = "Malformed flow patch mapping";
        return res;
      }
      const size_t close_pos = patch->span.end_byte - 1;
      std::string insertion;
      if (!patch->map.empty()) {
        // Check if there is already a trailing comma before '}'.
        size_t back = close_pos;
        while (back > patch->span.start_byte &&
               (out[back - 1] == ' ' || out[back - 1] == '\t' ||
                out[back - 1] == '\r' || out[back - 1] == '\n')) {
          --back;
        }
        if (back > patch->span.start_byte && out[back - 1] != ',') {
          insertion += ",";
        }
      }
      insertion += eol;
      insertion += BuildFlowManagedSnippet("  ", eol, request.insert_mode,
                                           request.expand_key);
      out.insert(close_pos, insertion);
    } else {
      const std::string indent = DetectChildIndent(out, *patch);
      bool had_nl = false;
      const size_t ins = AdvancePastLineEnd(
          out, BlockMappingLastContentEndByte(info.events, *patch), &had_nl);
      std::string block;
      if (!had_nl && ins > 0)
        block.append(eol);
      block.append(BuildBlockManagedSnippet(indent, eol, request.insert_mode,
                                            request.expand_key));
      out.insert(ins, block);
    }
  }

  if (!ValidateProposedYaml(out, rime, &res.diagnostic)) {
    res.status = SymbolPatchStatus::kUnsupportedYaml;
    return res;
  }
  res.status = SymbolPatchStatus::kOk;
  res.changed = true;
  res.patched_yaml = std::move(out);
  return res;
}

SymbolDeployResult ExecuteSymbolDeployTransaction(
    const SymbolApplyRequest& request,
    RimeApi* rime,
    const SymbolDeployHooks& hooks) {
  SymbolDeployResult result;

  if (!IsValidSchemaId(request.schema_id)) {
    result.status = SymbolDeployStatus::kUnsupportedYaml;
    result.diagnostic = "Invalid schema ID";
    return result;
  }
  if (request.enable && !IsAllowedSymbolExpandKey(request.expand_key)) {
    result.status = SymbolDeployStatus::kInvalidKey;
    result.diagnostic = "Unsupported expand_key";
    return result;
  }
  if (!rime || !RIME_PROVIDED(rime, deploy_schema)) {
    result.status = SymbolDeployStatus::kDeployFailedRolledBack;
    result.diagnostic = "Rime deploy_schema API unavailable";
    return result;
  }
  if (request.user_dir.empty() || !HasSafeDirectoryNoReparse(request.user_dir)) {
    result.status = SymbolDeployStatus::kDeployFailedRolledBack;
    result.diagnostic = "User directory is missing or unsafe";
    return result;
  }
  if (request.enable &&
      !VerifyHareSymbolModulesPresent(request.user_dir, request.shared_dir)) {
    result.status = SymbolDeployStatus::kMissingModule;
    result.diagnostic = "Hare symbol Lua modules are missing";
    return result;
  }

  // P1-10: Refuse single-target writes while an unresolved/corrupt batch
  // recovery manifest exists for this user directory.
  if (!request.skip_unresolved_batch_check) {
    const auto unresolved =
        DiscoverUnresolvedBatchTransactions(request.user_dir);
    if (!unresolved.empty()) {
      result.status = SymbolDeployStatus::kRecoveryRequired;
      result.diagnostic =
          "Unresolved batch transaction exists; reconcile before writing";
      return result;
    }
  }

  // Step 1-3: Re-read current snapshot and validate preconditions.
  const SymbolSettingsLocation loc{request.user_dir, request.shared_dir,
                                   request.schema_id};
  const SymbolSettingsSnapshot current = ReadSymbolSettings(rime, loc);
  if (!current.ok) {
    result.status = SymbolDeployStatus::kDeployFailedRolledBack;
    result.diagnostic = current.diagnostic;
    return result;
  }
  if (current.ownership == SymbolOwnershipStatus::kUnsupportedPipeline) {
    result.status = SymbolDeployStatus::kUnsupportedPipeline;
    result.diagnostic = current.diagnostic;
    return result;
  }
  if (current.ownership == SymbolOwnershipStatus::kUnsupportedYaml) {
    result.status = SymbolDeployStatus::kUnsupportedYaml;
    result.diagnostic = current.diagnostic;
    return result;
  }
  if (current.ownership == SymbolOwnershipStatus::kConflict ||
      current.ownership == SymbolOwnershipStatus::kInherited) {
    result.status = SymbolDeployStatus::kConflict;
    result.diagnostic = current.diagnostic;
    return result;
  }

  // Verify caller-supplied revision/source hash/pipeline fingerprint when set.
  if (request.expected_source_snapshot.state ==
      weasel::FileHashState::kReadError) {
    result.status = SymbolDeployStatus::kConflict;
    result.diagnostic = "Caller supplied unreadable source snapshot";
    return result;
  }
  if (request.expected_pipeline_fingerprint != 0 &&
      request.expected_pipeline_fingerprint != current.pipeline_fingerprint) {
    result.status = SymbolDeployStatus::kConflict;
    result.diagnostic = "Schema pipeline changed since snapshot was read";
    return result;
  }
  if (!SnapshotsEqual(request.expected_source_snapshot,
                      current.source_snapshot)) {
    result.status = SymbolDeployStatus::kConflict;
    result.diagnostic = "Schema custom.yaml changed externally since read";
    return result;
  }

  if (request.enable) {
    for (const auto& opt : current.available_keys) {
      if (opt.key == request.expand_key && !opt.available) {
        result.status = SymbolDeployStatus::kKeyConflict;
        result.diagnostic =
            "Expand key conflicts with " + opt.conflict_reason;
        return result;
      }
    }
  }

  const fs::path custom_path =
      request.user_dir / (AsciiToWide(request.schema_id) + L".custom.yaml");
  std::string orig_bytes;
  const weasel::FileHashSnapshot pre_patch_snap =
      ReadCustomYamlSnapshot(custom_path, &orig_bytes);
  if (!SnapshotsEqual(pre_patch_snap, current.source_snapshot)) {
    result.status = SymbolDeployStatus::kConflict;
    result.diagnostic = "Schema custom.yaml changed before patching";
    return result;
  }

  // Step 4: Prepare & validate proposed YAML.
  SymbolPatchRequest patch_req;
  patch_req.enable = request.enable;
  patch_req.expand_key = request.expand_key;
  patch_req.insert_mode = current.insert_mode;
  const SymbolPatchResult patch_res =
      PatchSymbolSettingsText(orig_bytes, patch_req, rime);
  if (patch_res.status == SymbolPatchStatus::kUnchanged) {
    result.status = SymbolDeployStatus::kUnchanged;
    result.refreshed_snapshot = current;
    return result;
  }
  if (patch_res.status != SymbolPatchStatus::kOk) {
    switch (patch_res.status) {
      case SymbolPatchStatus::kInvalidKey:
        result.status = SymbolDeployStatus::kInvalidKey;
        break;
      case SymbolPatchStatus::kConflict:
        result.status = SymbolDeployStatus::kConflict;
        break;
      case SymbolPatchStatus::kUnsupportedPipeline:
        result.status = SymbolDeployStatus::kUnsupportedPipeline;
        break;
      default:
        result.status = SymbolDeployStatus::kUnsupportedYaml;
        break;
    }
    result.diagnostic = patch_res.diagnostic;
    return result;
  }

  fs::path source_schema_path;
  if (!LocateSourceSchemaFile(request.user_dir, request.shared_dir,
                              request.schema_id, &source_schema_path)) {
    result.status = SymbolDeployStatus::kDeployFailedRolledBack;
    result.diagnostic = "Verified source schema file could not be located";
    return result;
  }

  // M6: Compute cycle-safe transitive closure of dependent enabled schemas
  // (e.g. A -> B -> C) before mutating so mtime adjustments and deployment
  // cover every descendant. If the dependency graph is incomplete (unreadable
  // schema source), fall back cleanly to checked `workspace_update`.
  const DependentSchemaGraphResult dep_graph = FindDependentEnabledSchemas(
      rime, request.user_dir, request.shared_dir, request.schema_id);
  const bool need_workspace_update = !dep_graph.complete;
  const fs::path build_schema_path =
      request.user_dir / L"build" /
      (AsciiToWide(request.schema_id) + L".schema.yaml");
  std::vector<fs::path> all_build_paths = {build_schema_path};
  if (need_workspace_update) {
    const SymbolSchemaListResult all_enabled = ListSymbolSchemas(rime);
    if (all_enabled.ok) {
      for (const auto& item : all_enabled.schemas) {
        if (item.schema_id != request.schema_id) {
          all_build_paths.push_back(request.user_dir / L"build" /
                                    (AsciiToWide(item.schema_id) +
                                     L".schema.yaml"));
        }
      }
    }
  } else {
    for (const auto& [dep_id, dep_src] : dep_graph.dependents) {
      all_build_paths.push_back(request.user_dir / L"build" /
                                (AsciiToWide(dep_id) + L".schema.yaml"));
    }
  }

  // Step 5: Acquire HareDeployerMutex once & enter checked HareServer
  // maintenance mode. Mutex is guaranteed to release BEFORE EndMaintenance.
  ImportMaintenanceGuard maint(hooks.maintenance);
  const MaintenanceAcquireStatus maint_status = maint.Acquire();
  if (maint_status == MaintenanceAcquireStatus::kBusy) {
    result.status = SymbolDeployStatus::kBusy;
    result.diagnostic = "Another deployment is currently in progress";
    return result;
  }
  if (maint_status == MaintenanceAcquireStatus::kServerUnreachable) {
    result.status = SymbolDeployStatus::kMaintenanceFailed;
    result.diagnostic = "HareServer is running but unreachable for maintenance";
    return result;
  }

  // Step 6: Recheck target's 3-state snapshot immediately before publication.
  std::string recheck_bytes;
  const weasel::FileHashSnapshot recheck_snap =
      ReadCustomYamlSnapshot(custom_path, &recheck_bytes);
  if (!SnapshotsEqual(recheck_snap, current.source_snapshot)) {
    result.status = SymbolDeployStatus::kConflict;
    result.diagnostic =
        "Schema custom.yaml changed externally immediately before publication";
    return result;
  }

  // Step 7: Create flushed timestamped backup and atomically publish new bytes.
  const std::wstring stamp = MakeTimestampSuffix();
  const fs::path backup_dir =
      request.user_dir / L".hare-settings" / L"backups" /
      (L"symbols-" + AsciiToWide(request.schema_id) + L"-" + stamp);
  const bool existed_before =
      (recheck_snap.state == weasel::FileHashState::kPresent);
  fs::path backup_file;
  if (existed_before) {
    if (hooks.faults.fail_backup_create) {
      result.status = SymbolDeployStatus::kBackupFailed;
      result.diagnostic = "Injected backup creation failure";
      return result;
    }
    std::error_code ec;
    fs::create_directories(backup_dir, ec);
    if (ec) {
      result.status = SymbolDeployStatus::kBackupFailed;
      result.diagnostic = "Failed to create symbol backup directory";
      return result;
    }
    backup_file =
        backup_dir / (AsciiToWide(request.schema_id) + L".custom.yaml.bak");
    std::string bak_err;
    if (!WriteAndFlushFile(backup_file, recheck_bytes.data(),
                           recheck_bytes.size(), &bak_err)) {
      result.status = SymbolDeployStatus::kBackupFailed;
      result.diagnostic = "Failed to write backup file: " + bak_err;
      return result;
    }
    result.backup_path = backup_file;
  }

  std::string recheck_sha256;
  if (existed_before && !ComputeSha256Hex(recheck_bytes, &recheck_sha256)) {
    result.status = SymbolDeployStatus::kDeployFailedRolledBack;
    result.diagnostic = "Failed to compute SHA-256 of existing custom.yaml";
    return result;
  }
  std::string published_sha256;
  if (!ComputeSha256Hex(patch_res.patched_yaml, &published_sha256)) {
    result.status = SymbolDeployStatus::kDeployFailedRolledBack;
    result.diagnostic = "Failed to compute SHA-256 of patched custom.yaml";
    return result;
  }

  const fs::path stage_tmp =
      request.user_dir /
      (L".hare." + AsciiToWide(request.schema_id) + L".custom.yaml.tmp." + stamp);
  const fs::path publish_swap =
      request.user_dir /
      (L".hare." + AsciiToWide(request.schema_id) + L".custom.yaml.swap." +
       stamp);
  if (hooks.faults.fail_staging_write) {
    result.status = SymbolDeployStatus::kDeployFailedRolledBack;
    result.diagnostic = "Injected staging write failure";
    return result;
  }
  std::string stage_err;
  if (!WriteAndFlushFile(stage_tmp, patch_res.patched_yaml.data(),
                         patch_res.patched_yaml.size(), &stage_err)) {
    RecycleTempFileBestEffort(stage_tmp);
    result.status = SymbolDeployStatus::kDeployFailedRolledBack;
    result.diagnostic = "Failed to stage patched custom.yaml: " + stage_err;
    return result;
  }

  // H1: Adjust staged file's integer-second mtime BEFORE the final locked
  // 3-state verification and rename-out + non-replacing publish so external
  // edits arriving during the wait window or after rename-out are NEVER
  // overwritten.
  EnsureNewerIntegerSecondThan(stage_tmp, all_build_paths,
                               hooks.faults.during_publish_mtime_wait);

  if (hooks.faults.before_custom_yaml_replace) {
    hooks.faults.before_custom_yaml_replace();
  }

  if (hooks.faults.fail_custom_yaml_replace) {
    RecycleTempFileBestEffort(stage_tmp);
    result.status = SymbolDeployStatus::kDeployFailedRolledBack;
    result.diagnostic = "Injected custom.yaml replace failure";
    return result;
  }

  std::string publish_err;
  const PublishResult publish_res = PublishStagedFileChecked(
      stage_tmp, custom_path, current.source_snapshot, recheck_sha256,
      publish_swap, hooks.faults.after_publish_rename_out, &publish_err);
  if (publish_res != PublishResult::kOk) {
    RecycleTempFileBestEffort(stage_tmp);
    if (publish_res == PublishResult::kConflict) {
      result.status = SymbolDeployStatus::kConflict;
    } else if (publish_res == PublishResult::kRecoveryRequired) {
      result.status = SymbolDeployStatus::kRecoveryRequired;
      if (result.backup_path.empty())
        result.backup_path = publish_swap;
    } else {
      result.status = SymbolDeployStatus::kDeployFailedRolledBack;
    }
    result.diagnostic = publish_err;
    return result;
  }

  weasel::FileHashSnapshot published_snapshot;
  published_snapshot.state = weasel::FileHashState::kPresent;
  published_snapshot.hash = weasel::ComputeContentHash64(patch_res.patched_yaml);

  // Step 8-9: Checked schema deployment + transitive dependent schema
  // deployment (or checked workspace_update fallback) + verification (with 1
  // bounded retry across the integer-second mtime boundary if stale build is
  // detected).
  const std::string source_schema_utf8 = WideToUtf8(source_schema_path.wstring());
  std::string deploy_err;
  bool deploy_ok = false;

  for (int attempt = 0; attempt < 2; ++attempt) {
    if (attempt > 0) {
      EnsureNewerIntegerSecondThan(custom_path, all_build_paths);
    }
    deploy_err.clear();
    if (hooks.faults.fail_deploy) {
      deploy_err = "Injected schema deployment failure";
      deploy_ok = false;
      break;
    }
    if (!rime->deploy_schema(source_schema_utf8.c_str())) {
      deploy_err = "rime->deploy_schema returned False";
      deploy_ok = false;
      break;
    }
    if (!VerifyCompiledSchemaState(rime, request.schema_id, request.enable,
                                   request.expand_key, current.insert_mode,
                                   current.base_processors,
                                   current.base_filters, &deploy_err)) {
      deploy_ok = false;
      continue;
    }
    // M6: Redeploy affected transitive dependent enabled schemas (or run
    // checked workspace_update when the dependency graph was incomplete).
    bool deps_ok = true;
    if (need_workspace_update) {
      if (!RIME_PROVIDED(rime, run_task) ||
          !rime->run_task("workspace_update")) {
        deploy_err =
            "workspace_update failed for incomplete dependent schema graph";
        deps_ok = false;
      } else if (!VerifyCompiledSchemaState(
                     rime, request.schema_id, request.enable,
                     request.expand_key, current.insert_mode,
                     current.base_processors, current.base_filters,
                     &deploy_err)) {
        deps_ok = false;
      }
    } else {
      for (const auto& [dep_id, dep_src] : dep_graph.dependents) {
        const std::string dep_utf8 = WideToUtf8(dep_src.wstring());
        if (!rime->deploy_schema(dep_utf8.c_str())) {
          deploy_err = "Failed to redeploy dependent schema: " + dep_id;
          deps_ok = false;
          break;
        }
      }
    }
    if (deps_ok) {
      deploy_ok = true;
      break;
    }
    deploy_ok = false;
  }

  // Step 10: Rollback & verify restoration on failure.
  if (!deploy_ok) {
    if (hooks.faults.fail_rollback) {
      result.status = SymbolDeployStatus::kRecoveryRequired;
      result.diagnostic = deploy_err + "; injected rollback failure";
      return result;
    }

    if (!existed_before) {
      // M1 + H1: Target was kAbsent before publish. Do NOT leave an empty YAML
      // file behind: verify published hash & SHA-256 under write/delete-
      // excluding lock, move aside atomically, recycle recoverably, and verify
      // kAbsent.
      if (hooks.faults.during_rollback_mtime_wait) {
        hooks.faults.during_rollback_mtime_wait();
      }
      if (hooks.faults.before_rollback_replace) {
        hooks.faults.before_rollback_replace();
      }
      const fs::path trash_tmp =
          request.user_dir / (L".hare." + AsciiToWide(request.schema_id) +
                              L".custom.yaml.rollback-trash." + stamp);
      bool rb_conflict = false;
      std::string rb_err;
      if (!RollbackRemoveNewlyCreatedChecked(custom_path, trash_tmp,
                                             published_snapshot.hash,
                                             published_sha256, &rb_conflict,
                                             &rb_err)) {
        result.status = SymbolDeployStatus::kRecoveryRequired;
        result.diagnostic = deploy_err + "; " + rb_err;
        return result;
      }
      if (ReadCustomYamlSnapshot(custom_path).state !=
          weasel::FileHashState::kAbsent) {
        result.status = SymbolDeployStatus::kRecoveryRequired;
        result.diagnostic =
            deploy_err + "; custom.yaml still present after absent rollback";
        return result;
      }
    } else {
      const fs::path restore_tmp =
          request.user_dir / (L".hare." + AsciiToWide(request.schema_id) +
                              L".custom.yaml.restore." + stamp);
      const fs::path rollback_swap =
          request.user_dir / (L".hare." + AsciiToWide(request.schema_id) +
                              L".custom.yaml.rollback-swap." + stamp);
      std::string rest_err;
      if (!WriteAndFlushFile(restore_tmp, recheck_bytes.data(),
                             recheck_bytes.size(), &rest_err)) {
        RecycleTempFileBestEffort(restore_tmp);
        result.status = SymbolDeployStatus::kRecoveryRequired;
        result.diagnostic =
            deploy_err + "; failed to stage rollback file: " + rest_err;
        return result;
      }

      // H1: Adjust restore_tmp mtime BEFORE final locked hash check +
      // rename-out + non-replacing publish.
      EnsureNewerIntegerSecondThan(restore_tmp, all_build_paths,
                                   hooks.faults.during_rollback_mtime_wait);

      if (hooks.faults.before_rollback_replace) {
        hooks.faults.before_rollback_replace();
      }

      std::string rb_err;
      const PublishResult rb_res = PublishStagedFileChecked(
          restore_tmp, custom_path, published_snapshot, published_sha256,
          rollback_swap, hooks.faults.after_rollback_rename_out, &rb_err);
      if (rb_res != PublishResult::kOk) {
        RecycleTempFileBestEffort(restore_tmp);
        result.status = SymbolDeployStatus::kRecoveryRequired;
        result.diagnostic = deploy_err + "; " + rb_err;
        return result;
      }
    }

    bool rollback_deploy_ok = false;
    std::string rollback_verify_err;
    if (!hooks.faults.fail_rollback_redeploy) {
      for (int attempt = 0; attempt < 2; ++attempt) {
        if (attempt > 0 && existed_before) {
          EnsureNewerIntegerSecondThan(custom_path, all_build_paths);
        }
        if (rime->deploy_schema(source_schema_utf8.c_str()) &&
            VerifyCompiledSchemaState(
                rime, request.schema_id, current.enabled, current.expand_key,
                current.insert_mode, current.base_processors,
                current.base_filters, &rollback_verify_err)) {
          bool deps_ok = true;
          if (need_workspace_update) {
            if (!RIME_PROVIDED(rime, run_task) ||
                !rime->run_task("workspace_update")) {
              rollback_verify_err =
                  "workspace_update failed on rollback for incomplete "
                  "dependent schema graph";
              deps_ok = false;
            } else if (!VerifyCompiledSchemaState(
                           rime, request.schema_id, current.enabled,
                           current.expand_key, current.insert_mode,
                           current.base_processors, current.base_filters,
                           &rollback_verify_err)) {
              deps_ok = false;
            }
          } else {
            for (const auto& [dep_id, dep_src] : dep_graph.dependents) {
              const std::string dep_utf8 = WideToUtf8(dep_src.wstring());
              if (!rime->deploy_schema(dep_utf8.c_str())) {
                rollback_verify_err =
                    "Failed to redeploy dependent schema on rollback: " +
                    dep_id;
                deps_ok = false;
                break;
              }
            }
          }
          if (deps_ok) {
            rollback_deploy_ok = true;
            break;
          }
        }
      }
    }

    if (!rollback_deploy_ok) {
      result.status = SymbolDeployStatus::kRecoveryRequired;
      result.diagnostic =
          deploy_err + "; rollback redeploy failed: " + rollback_verify_err;
      return result;
    }

    result.status = SymbolDeployStatus::kDeployFailedRolledBack;
    result.diagnostic = deploy_err + "; rolled back to previous config";
    result.refreshed_snapshot = ReadSymbolSettings(rime, loc);
    return result;
  }

  // Step 11-12: Release mutex before EndMaintenance and inspect the release
  // outcome (H3) before refreshing snapshot.
  result.reload_pending = maint.IsReloadPending();
  const bool release_ok = maint.Release();
  result.refreshed_snapshot = ReadSymbolSettings(rime, loc);
  if (!release_ok) {
    result.status = SymbolDeployStatus::kReloadFailed;
    result.diagnostic =
        "Configuration deployed and verified, but notifying HareServer to end "
        "maintenance failed";
  } else {
    result.status = result.reload_pending
                        ? SymbolDeployStatus::kSavedPendingReload
                        : SymbolDeployStatus::kOk;
  }
  return result;
}

void CollectSymbolKeyConflictsFromConfig(
    RimeApi* rime,
    RimeConfig* cfg,
    std::map<std::string, std::string>* out_conflicts) {
  CollectKeyConflictsFromConfig(rime, cfg, out_conflicts);
}

SymbolPatchResult PlanSymbolExpandKeyOnlyUpdate(
    const std::string& original_utf8,
    const SymbolSettingsSnapshot& snapshot,
    const std::string& new_expand_key,
    RimeApi* rime) {
  SymbolPatchResult err;
  if (!IsAllowedSymbolExpandKey(new_expand_key)) {
    err.status = SymbolPatchStatus::kInvalidKey;
    err.diagnostic = "expand_key must be one of F6, F7, F8, F9";
    return err;
  }
  if (!snapshot.enabled ||
      snapshot.ownership != SymbolOwnershipStatus::kManaged ||
      !snapshot.modules_present ||
      snapshot.insert_mode == SymbolFilterInsertMode::kUnsupported) {
    err.status = SymbolPatchStatus::kConflict;
    err.diagnostic =
        "Symbol expansion key can only be changed on an enabled intact managed "
        "block";
    return err;
  }
  const CustomYamlInspection info = InspectCustomYaml(original_utf8);
  if (!info.managed_present ||
      info.ownership != SymbolOwnershipStatus::kManaged ||
      info.managed_filter_mode != snapshot.insert_mode) {
    err.status = SymbolPatchStatus::kConflict;
    err.diagnostic =
        "Managed symbol block is missing, modified, or uses a different filter "
        "mode";
    return err;
  }

  SymbolPatchRequest req;
  req.enable = true;
  req.expand_key = new_expand_key;
  req.insert_mode = snapshot.insert_mode;
  const SymbolPatchResult res =
      PatchSymbolSettingsText(original_utf8, req, rime);
  if (res.status != SymbolPatchStatus::kOk || !res.changed) {
    return res;
  }

  // Strictly prove ONLY the expand_key scalar and 16-hex header fingerprint
  // changed by comparing bytes with those two exact spans masked out.
  const size_t s = info.managed_expand_key_span.start_byte;
  const size_t e = info.managed_expand_key_span.end_byte;
  const size_t fp_s = info.markers.fp_start;
  const size_t fp_e = info.markers.fp_end;
  const std::string quoted_new = QuoteYamlDouble(new_expand_key);
  if (fp_s >= fp_e || fp_e >= s || s >= e || e > original_utf8.size() ||
      res.patched_yaml.size() !=
          original_utf8.size() - (e - s) + quoted_new.size()) {
    err.status = SymbolPatchStatus::kUnsupportedYaml;
    err.diagnostic = "Key-only update unexpectedly changed extra YAML spans";
    return err;
  }
  const bool prefix_ok =
      original_utf8.compare(0, fp_s, res.patched_yaml, 0, fp_s) == 0;
  const bool mid_ok =
      original_utf8.compare(fp_e, s - fp_e, res.patched_yaml, fp_e, s - fp_e) ==
      0;
  const size_t new_tail_start = s + quoted_new.size();
  const bool tail_ok =
      original_utf8.compare(e, original_utf8.size() - e, res.patched_yaml,
                            new_tail_start,
                            res.patched_yaml.size() - new_tail_start) == 0;
  if (!prefix_ok || !mid_ok || !tail_ok) {
    err.status = SymbolPatchStatus::kUnsupportedYaml;
    err.diagnostic =
        "Key-only update modified bytes outside expand_key and header "
        "fingerprint";
    return err;
  }
  return res;
}

bool VerifyDeployedSymbolState(RimeApi* rime,
                               const std::string& schema_id,
                               const std::string& expected_expand_key,
                               const std::vector<std::string>& expected_procs,
                               const std::vector<std::string>& expected_filters,
                               std::string* out_error) {
  if (!rime || !RIME_PROVIDED(rime, schema_open) ||
      !RIME_PROVIDED(rime, config_close)) {
    if (out_error)
      *out_error = "Rime schema_open unavailable";
    return false;
  }
  RimeConfig cfg = {nullptr};
  if (!rime->schema_open(schema_id.c_str(), &cfg)) {
    if (out_error)
      *out_error = "Failed to open deployed schema for symbol verify";
    return false;
  }
  struct CfgGuard {
    RimeApi* r;
    RimeConfig* c;
    ~CfgGuard() { r->config_close(c); }
  } guard{rime, &cfg};

  const auto& desc = GetSymbolFeatureDescriptor();
  char buf[256] = {};
  if (!RIME_PROVIDED(rime, config_get_string) ||
      !rime->config_get_string(&cfg, desc.expand_key_path, buf, sizeof(buf)) ||
      std::string(buf) != expected_expand_key) {
    if (out_error) {
      *out_error = "Deployed hare_symbols/expand_key mismatch (expected " +
                   expected_expand_key + ", got '" + std::string(buf) + "')";
    }
    return false;
  }
  int ver = 0;
  if (!RIME_PROVIDED(rime, config_get_int) ||
      !rime->config_get_int(&cfg, desc.managed_version_path, &ver) ||
      ver != desc.managed_version) {
    if (out_error)
      *out_error = "Deployed hare_symbols/managed_version mismatch";
    return false;
  }
  const auto switches = ReadConfigSwitches(rime, &cfg);
  bool has_switch = false;
  for (const auto& sw : switches) {
    if (sw.name == desc.switch_name) {
      has_switch = true;
      break;
    }
  }
  if (!has_switch) {
    if (out_error)
      *out_error = "Deployed hare_symbols switch missing";
    return false;
  }
  const auto procs = ReadConfigStringList(rime, &cfg, "engine/processors");
  const auto filters = ReadConfigStringList(rime, &cfg, "engine/filters");
  if (!expected_procs.empty() && procs != expected_procs) {
    if (out_error)
      *out_error = "Deployed engine/processors order changed unexpectedly";
    return false;
  }
  if (!expected_filters.empty() && filters != expected_filters) {
    if (out_error)
      *out_error = "Deployed engine/filters order changed unexpectedly";
    return false;
  }
  return true;
}

}  // namespace hare
