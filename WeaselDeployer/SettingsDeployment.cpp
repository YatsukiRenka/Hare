// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SettingsDeployment.h"

#include "SymbolSettings.h"
#include "../RimeWithWeasel/SkinYaml.h"

#ifndef YAML_DECLARE_STATIC
#define YAML_DECLARE_STATIC
#endif
#include "../third_party/libyaml/include/yaml.h"

#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <map>
#include <queue>
#include <set>
#include <utility>

#pragma comment(lib, "bcrypt.lib")

namespace fs = std::filesystem;

namespace hare {

namespace {

struct HandleGuard {
  HANDLE h = INVALID_HANDLE_VALUE;
  ~HandleGuard() {
    if (h != INVALID_HANDLE_VALUE && h != nullptr) {
      ::CloseHandle(h);
    }
  }
  void Close() {
    if (h != INVALID_HANDLE_VALUE && h != nullptr) {
      ::CloseHandle(h);
      h = INVALID_HANDLE_VALUE;
    }
  }
};

std::string WideToUtf8(const std::wstring& w) {
  if (w.empty())
    return {};
  const int n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(),
                                      static_cast<int>(w.size()), nullptr, 0,
                                      nullptr, nullptr);
  if (n <= 0)
    return {};
  std::string out(static_cast<size_t>(n), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        &out[0], n, nullptr, nullptr);
  return out;
}

std::wstring AsciiToWide(std::string_view s) {
  std::wstring out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    out.push_back(c < 128u ? static_cast<wchar_t>(c) : L'?');
  }
  return out;
}

bool GenerateUtcGuidStamp(bool fail_rng, std::wstring* out_stamp) {
  if (!out_stamp)
    return false;
  out_stamp->clear();
  if (fail_rng)
    return false;

  uint8_t rnd[16] = {};
  if (::BCryptGenRandom(nullptr, rnd, sizeof(rnd),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
    return false;
  }
  // Set RFC 4122 v4 bits.
  rnd[6] = static_cast<uint8_t>((rnd[6] & 0x0Fu) | 0x40u);
  rnd[8] = static_cast<uint8_t>((rnd[8] & 0x3Fu) | 0x80u);

  SYSTEMTIME st{};
  ::GetSystemTime(&st);
  wchar_t buf[96] = {};
  swprintf_s(
      buf,
      L"%04u%02u%02uT%02u%02u%02uZ-"
      L"%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
      st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, rnd[0],
      rnd[1], rnd[2], rnd[3], rnd[4], rnd[5], rnd[6], rnd[7], rnd[8], rnd[9],
      rnd[10], rnd[11], rnd[12], rnd[13], rnd[14], rnd[15]);
  *out_stamp = buf;
  return true;
}

void RecycleBestEffort(const fs::path& path) {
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

struct DirFileIdentity {
  DWORD volume_serial = 0;
  DWORD index_high = 0;
  DWORD index_low = 0;
  bool valid = false;
  bool operator==(const DirFileIdentity& o) const {
    return valid && o.valid && volume_serial == o.volume_serial &&
           index_high == o.index_high && index_low == o.index_low;
  }
};

std::wstring NormalizeOrdinalPathKey(const fs::path& p) {
  std::wstring s = p.lexically_normal().wstring();
  for (wchar_t& ch : s) {
    if (ch == L'/')
      ch = L'\\';
    else if (ch >= L'A' && ch <= L'Z')
      ch = static_cast<wchar_t>(ch - L'A' + L'a');
  }
  while (s.size() > 3u && s.back() == L'\\') {
    s.pop_back();
  }
  return s;
}

bool PathsOverlapOrdinalLocal(const fs::path& a, const fs::path& b) {
  const std::wstring na = NormalizeOrdinalPathKey(a);
  const std::wstring nb = NormalizeOrdinalPathKey(b);
  if (na.empty() || nb.empty())
    return false;
  if (na == nb)
    return true;
  if (na.size() < nb.size() && nb.compare(0, na.size(), na) == 0 &&
      (na.back() == L'\\' || nb[na.size()] == L'\\')) {
    return true;
  }
  if (nb.size() < na.size() && na.compare(0, nb.size(), nb) == 0 &&
      (nb.back() == L'\\' || na[nb.size()] == L'\\')) {
    return true;
  }
  return false;
}

bool QueryDirFinalPathAndIdNoReparse(const fs::path& dir,
                                     std::wstring* out_final,
                                     DirFileIdentity* out_id) {
  if (out_final)
    out_final->clear();
  if (out_id)
    *out_id = {};
  HandleGuard h;
  h.h = ::CreateFileW(
      dir.c_str(), FILE_READ_ATTRIBUTES,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
      nullptr);
  if (h.h == INVALID_HANDLE_VALUE)
    return false;
  BY_HANDLE_FILE_INFORMATION info{};
  if (!::GetFileInformationByHandle(h.h, &info))
    return false;
  if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    return false;
  }
  if (out_id) {
    out_id->volume_serial = info.dwVolumeSerialNumber;
    out_id->index_high = info.nFileIndexHigh;
    out_id->index_low = info.nFileIndexLow;
    out_id->valid = true;
  }
  if (out_final) {
    const DWORD needed = ::GetFinalPathNameByHandleW(
        h.h, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (needed == 0 || needed > 32768u)
      return false;
    std::wstring buf(needed, L'\0');
    const DWORD got = ::GetFinalPathNameByHandleW(
        h.h, &buf[0], needed, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (got == 0 || got >= needed)
      return false;
    buf.resize(got);
    if (buf.rfind(L"\\\\?\\", 0) == 0)
      buf.erase(0, 4);
    *out_final = std::move(buf);
  }
  return true;
}

bool ResolveDirOrVerifiedAncestorLocal(const fs::path& input_path,
                                       fs::path* out_canonical_path,
                                       DirFileIdentity* out_existing_id,
                                       bool* out_exists) {
  if (out_canonical_path)
    out_canonical_path->clear();
  if (out_existing_id)
    *out_existing_id = {};
  if (out_exists)
    *out_exists = false;
  if (input_path.empty())
    return false;

  fs::path probe = input_path.lexically_normal();
  std::vector<std::wstring> tail;
  for (;;) {
    const DWORD attrs = ::GetFileAttributesW(probe.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES) {
      std::wstring final_p;
      DirFileIdentity id;
      if (!QueryDirFinalPathAndIdNoReparse(probe, &final_p, &id) || !id.valid)
        return false;
      fs::path rebuilt(final_p);
      for (auto it = tail.rbegin(); it != tail.rend(); ++it)
        rebuilt /= *it;
      if (out_canonical_path)
        *out_canonical_path = rebuilt;
      if (tail.empty()) {
        if (out_existing_id)
          *out_existing_id = id;
        if (out_exists)
          *out_exists = true;
      }
      return true;
    }
    const DWORD err = ::GetLastError();
    if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND)
      return false;
    const fs::path parent = probe.parent_path();
    if (parent.empty() || parent == probe)
      return false;
    const std::wstring leaf = probe.filename().wstring();
    if (!leaf.empty() && leaf != L".")
      tail.push_back(leaf);
    probe = parent;
  }
}

bool VerifyBackupSeparatedFromSyncDir(const fs::path& backup_base,
                                      const fs::path& configured_sync_dir) {
  if (configured_sync_dir.empty())
    return true;
  if (PathsOverlapOrdinalLocal(backup_base, configured_sync_dir))
    return false;

  fs::path canon_bak;
  DirFileIdentity bak_id;
  bool bak_exists = false;
  if (!ResolveDirOrVerifiedAncestorLocal(backup_base, &canon_bak, &bak_id,
                                         &bak_exists)) {
    return false;
  }
  fs::path canon_sync;
  DirFileIdentity sync_id;
  bool sync_exists = false;
  if (!ResolveDirOrVerifiedAncestorLocal(configured_sync_dir, &canon_sync,
                                         &sync_id, &sync_exists)) {
    return false;
  }
  if (PathsOverlapOrdinalLocal(canon_bak, canon_sync))
    return false;
  if (bak_exists && sync_exists && bak_id == sync_id)
    return false;
  return true;
}

// Validates `user_dir` and creates/verifies `.hare-settings` and
// `.hare-settings\<tx_stamp>` component-by-component with handle-based
// no-reparse checks AND sync_dir separation (H10).
bool EnsureSafeBackupDirs(const fs::path& user_dir,
                          const std::wstring& tx_stamp,
                          const fs::path& configured_sync_dir,
                          fs::path* out_tx_dir,
                          std::string* out_err) {
  if (out_tx_dir)
    out_tx_dir->clear();
  if (!QueryDirFinalPathAndIdNoReparse(user_dir, nullptr, nullptr)) {
    if (out_err)
      *out_err = "User directory failed no-reparse verification";
    return false;
  }

  const fs::path settings_root = user_dir / L".hare-settings";
  if (!VerifyBackupSeparatedFromSyncDir(settings_root, configured_sync_dir)) {
    if (out_err)
      *out_err = "Backup directory overlaps configured sync_dir";
    return false;
  }

  auto create_and_verify = [&](const fs::path& dir, const char* label) -> bool {
    const DWORD attrs = ::GetFileAttributesW(dir.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
      const DWORD gle = ::GetLastError();
      if (gle != ERROR_FILE_NOT_FOUND && gle != ERROR_PATH_NOT_FOUND) {
        if (out_err)
          *out_err = std::string("Failed to inspect ") + label;
        return false;
      }
      if (!::CreateDirectoryW(dir.c_str(), nullptr)) {
        const DWORD cgle = ::GetLastError();
        if (cgle != ERROR_ALREADY_EXISTS) {
          if (out_err)
            *out_err = std::string("Failed to create ") + label;
          return false;
        }
      }
    }
    if (!QueryDirFinalPathAndIdNoReparse(dir, nullptr, nullptr)) {
      if (out_err)
        *out_err = std::string(label) + " is a reparse point or non-directory";
      return false;
    }
    return true;
  };

  if (!create_and_verify(settings_root, ".hare-settings"))
    return false;
  if (!VerifyBackupSeparatedFromSyncDir(settings_root, configured_sync_dir)) {
    if (out_err)
      *out_err = "Backup directory overlaps configured sync_dir";
    return false;
  }

  const fs::path tx_dir = settings_root / tx_stamp;
  if (!create_and_verify(tx_dir, "transaction backup directory"))
    return false;

  if (out_tx_dir)
    *out_tx_dir = tx_dir;
  return true;
}

bool WriteAndFlushFile(const fs::path& path,
                       const void* data,
                       size_t size,
                       std::string* err) {
  HandleGuard fh;
  fh.h = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                       nullptr);
  if (fh.h == INVALID_HANDLE_VALUE) {
    if (err)
      *err = "CreateFileW failed for write";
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

bool RegularFileExistsNoReparse(const fs::path& path) {
  const DWORD attrs = ::GetFileAttributesW(path.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES)
    return false;
  return (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 &&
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

bool StreamHashLockedHandleImpl(HANDLE h,
                                uint64_t max_bytes,
                                std::string* out_hex,
                                uint64_t* out_content_hash64,
                                std::string* out_bytes,
                                std::string* out_error) {
  if (out_hex)
    out_hex->clear();
  if (out_content_hash64)
    *out_content_hash64 = 0;
  if (out_bytes)
    out_bytes->clear();

  if (h == nullptr || h == INVALID_HANDLE_VALUE ||
      ::GetFileType(h) != FILE_TYPE_DISK) {
    if (out_error)
      *out_error = "Target handle is not a regular disk file";
    return false;
  }
  BY_HANDLE_FILE_INFORMATION info{};
  if (!::GetFileInformationByHandle(h, &info) ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
      info.nNumberOfLinks > 1u) {
    if (out_error)
      *out_error = "Target file is a directory, reparse point, or hardlink";
    return false;
  }
  const uint64_t size =
      (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
  if (size > max_bytes) {
    if (out_error)
      *out_error = "File exceeds safety size limit";
    return false;
  }
  LARGE_INTEGER zero{};
  if (!::SetFilePointerEx(h, zero, nullptr, FILE_BEGIN)) {
    if (out_error)
      *out_error = "SetFilePointerEx failed";
    return false;
  }

  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_HASH_HANDLE hash = nullptr;
  std::vector<uint8_t> hash_obj;
  struct CngGuard {
    BCRYPT_ALG_HANDLE* alg = nullptr;
    BCRYPT_HASH_HANDLE* hash = nullptr;
    ~CngGuard() {
      if (hash && *hash)
        ::BCryptDestroyHash(*hash);
      if (alg && *alg)
        ::BCryptCloseAlgorithmProvider(*alg, 0);
    }
  } cng_guard{&alg, &hash};

  if (out_hex) {
    if (!BCRYPT_SUCCESS(::BCryptOpenAlgorithmProvider(
            &alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) {
      if (out_error)
        *out_error = "BCryptOpenAlgorithmProvider failed";
      return false;
    }
    DWORD obj_len = 0;
    DWORD cb = 0;
    if (!BCRYPT_SUCCESS(::BCryptGetProperty(
            alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_len),
            sizeof(obj_len), &cb, 0))) {
      if (out_error)
        *out_error = "BCryptGetProperty failed";
      return false;
    }
    hash_obj.resize(obj_len);
    if (!BCRYPT_SUCCESS(::BCryptCreateHash(
            alg, &hash, hash_obj.data(), static_cast<ULONG>(hash_obj.size()),
            nullptr, 0, 0))) {
      if (out_error)
        *out_error = "BCryptCreateHash failed";
      return false;
    }
  }

  std::string content;
  if (out_bytes) {
    content.reserve(static_cast<size_t>(size));
  }

  constexpr uint64_t kFnvBasis = 14695981039346656037ULL;
  constexpr uint64_t kFnvPrime = 1099511628211ULL;
  uint64_t fnv = kFnvBasis;
  uint64_t total_read = 0;

  // Fixed 64 KiB streaming chunk buffer (never accumulates full file in RAM
  // when out_bytes == nullptr).
  std::vector<uint8_t> chunk(64u * 1024u);
  for (;;) {
    DWORD got = 0;
    if (!::ReadFile(h, chunk.data(), static_cast<DWORD>(chunk.size()), &got,
                    nullptr)) {
      if (out_error)
        *out_error = "ReadFile failed";
      return false;
    }
    if (got == 0)
      break;
    total_read += got;
    if (total_read > max_bytes) {
      if (out_error)
        *out_error = "File grew beyond safety size limit";
      return false;
    }
    if (hash) {
      if (!BCRYPT_SUCCESS(::BCryptHashData(hash, chunk.data(), got, 0))) {
        if (out_error)
          *out_error = "BCryptHashData failed";
        return false;
      }
    }
    if (out_content_hash64) {
      for (DWORD i = 0; i < got; ++i) {
        fnv ^= chunk[i];
        fnv *= kFnvPrime;
      }
    }
    if (out_bytes) {
      content.append(reinterpret_cast<const char*>(chunk.data()), got);
    }
  }

  if (out_hex) {
    std::array<uint8_t, 32> digest = {};
    if (!BCRYPT_SUCCESS(::BCryptFinishHash(
            hash, digest.data(), static_cast<ULONG>(digest.size()), 0))) {
      if (out_error)
        *out_error = "BCryptFinishHash failed";
      return false;
    }
    static constexpr char kHex[] = "0123456789abcdef";
    out_hex->reserve(64u);
    for (uint8_t b : digest) {
      out_hex->push_back(kHex[(b >> 4) & 0x0Fu]);
      out_hex->push_back(kHex[b & 0x0Fu]);
    }
  }
  if (out_content_hash64) {
    *out_content_hash64 = (fnv == 0 ? 1ULL : fnv);
  }
  if (out_bytes) {
    *out_bytes = std::move(content);
  }
  return true;
}

enum class LockedPublishStatus {
  kOk = 0,
  kConflict,
  kRecoveryRequired,
  kError,
};

// Stage 7/8/9 proven NTFS race-safe locked rename-out + non-replace publication:
// - Opens staged file with GENERIC_READ | DELETE | SYNCHRONIZE and
//   FILE_SHARE_READ ONLY, verifying FILE_TYPE_DISK, non-reparse,
//   nNumberOfLinks <= 1, and full streaming SHA-256 == expected_stage_sha256
//   on that held handle before mutating target (H9).
// - Opens existing target with GENERIC_READ | DELETE | SYNCHRONIZE and
//   FILE_SHARE_READ ONLY (no FILE_SHARE_WRITE, no FILE_SHARE_DELETE).
// - Verifies BY_HANDLE_FILE_INFORMATION (regular file, no reparse/hardlink) +
//   64-bit hash + SHA-256 on that locked handle.
// - Renames that open handle out to `swap_path` with Flags=0 (non-replace).
// - Moves `stage_tmp` into `target_path` with replace_existing=false.
// - On race (ERROR_ALREADY_EXISTS after rename-out), preserves BOTH versions
//   and escalates to kRecoveryRequired.
LockedPublishStatus PublishStagedFileChecked(
    const fs::path& stage_tmp,
    const std::string& expected_stage_sha256,
    const fs::path& target_path,
    const weasel::FileHashSnapshot& expected_target,
    const std::string& expected_target_sha256,
    const fs::path& swap_path,
    const std::function<void()>& after_rename_out,
    std::string* out_err) {
  if (out_err)
    out_err->clear();

  HandleGuard stage_h;
  stage_h.h = ::CreateFileW(
      stage_tmp.c_str(), GENERIC_READ | DELETE | SYNCHRONIZE, FILE_SHARE_READ,
      nullptr, OPEN_EXISTING,
      FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (stage_h.h == INVALID_HANDLE_VALUE) {
    if (out_err)
      *out_err = "Failed to open staged file for verified atomic publish";
    return LockedPublishStatus::kError;
  }

  // H9: Verify staged file type, non-reparse, single hardlink, and exact
  // streaming CNG SHA-256 on this final held handle BEFORE touching target_path!
  {
    std::string staged_sha;
    if (!StreamHashLockedHandleImpl(stage_h.h, kCustomYamlMaxBytes, &staged_sha,
                                    nullptr, nullptr, out_err)) {
      return LockedPublishStatus::kError;
    }
    if (!expected_stage_sha256.empty() &&
        staged_sha != expected_stage_sha256) {
      if (out_err)
        *out_err = "Staged file integrity verification failed before publish";
      return LockedPublishStatus::kError;
    }
  }

  if (expected_target.state == weasel::FileHashState::kAbsent) {
    DWORD rename_err = ERROR_SUCCESS;
    if (AtomicRenameByHandle(stage_h.h, target_path,
                             /*replace_existing=*/false, &rename_err)) {
      return LockedPublishStatus::kOk;
    }
    if (rename_err == ERROR_ALREADY_EXISTS ||
        rename_err == ERROR_FILE_EXISTS) {
      if (out_err)
        *out_err = "Target file was created concurrently before publish";
      return LockedPublishStatus::kConflict;
    }
    if (out_err)
      *out_err = "Non-replacing publish failed";
    return LockedPublishStatus::kError;
  }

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
        return LockedPublishStatus::kConflict;
      }
      if (out_err)
        *out_err = "Failed to lock target file for publish";
      return LockedPublishStatus::kError;
    }

    std::string current_sha256;
    uint64_t current_hash64 = 0;
    if (!StreamHashLockedHandleImpl(target_h.h, kCustomYamlMaxBytes,
                                    &current_sha256, &current_hash64, nullptr,
                                    out_err)) {
      return LockedPublishStatus::kError;
    }
    if (current_hash64 != expected_target.hash ||
        (!expected_target_sha256.empty() &&
         current_sha256 != expected_target_sha256)) {
      if (out_err)
        *out_err = "Target file changed externally immediately before publish";
      return LockedPublishStatus::kConflict;
    }

    DWORD swap_err = ERROR_SUCCESS;
    if (!AtomicRenameByHandle(target_h.h, swap_path,
                              /*replace_existing=*/false, &swap_err)) {
      if (out_err)
        *out_err = "Failed to rename locked target file out to swap slot";
      return LockedPublishStatus::kError;
    }
  }

  if (after_rename_out) {
    after_rename_out();
  }

  DWORD rename_err = ERROR_SUCCESS;
  if (AtomicRenameByHandle(stage_h.h, target_path,
                           /*replace_existing=*/false, &rename_err)) {
    stage_h.Close();
    RecycleBestEffort(swap_path);
    return LockedPublishStatus::kOk;
  }

  if (rename_err == ERROR_ALREADY_EXISTS || rename_err == ERROR_FILE_EXISTS) {
    if (out_err) {
      *out_err =
          "Concurrent writer raced into vacated target slot; both target and "
          "swap preserved (" +
          WideToUtf8(swap_path.wstring()) + ")";
    }
    return LockedPublishStatus::kRecoveryRequired;
  }

  // Attempt non-replacing restore of swap_path on unexpected failure.
  HandleGuard swap_h;
  swap_h.h = ::CreateFileW(swap_path.c_str(), DELETE | SYNCHRONIZE, 0, nullptr,
                           OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT,
                           nullptr);
  if (swap_h.h != INVALID_HANDLE_VALUE &&
      AtomicRenameByHandle(swap_h.h, target_path,
                           /*replace_existing=*/false, nullptr)) {
    if (out_err)
      *out_err = "Publish failed; original target restored cleanly";
    return LockedPublishStatus::kError;
  }
  if (out_err) {
    *out_err =
        "Publish failed and swap could not be restored cleanly (" +
        WideToUtf8(swap_path.wstring()) + ")";
  }
  return LockedPublishStatus::kRecoveryRequired;
}

// Recoverably relocates a newly created file into `relocate_path` inside the
// transaction directory, verifying hash + SHA-256 while holding a
// FILE_SHARE_READ-only lock.
bool RollbackAbsentRelocateChecked(const fs::path& target_path,
                                   const fs::path& relocate_path,
                                   uint64_t expected_hash,
                                   const std::string& expected_sha256,
                                   bool* out_conflict,
                                   std::string* out_err) {
  if (out_conflict)
    *out_conflict = false;
  if (out_err)
    out_err->clear();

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
      *out_err = "Failed to lock newly created target file for rollback";
    return false;
  }

  std::string current_sha256;
  uint64_t current_hash64 = 0;
  if (!StreamHashLockedHandleImpl(target_h.h, kCustomYamlMaxBytes,
                                  &current_sha256, &current_hash64, nullptr,
                                  out_err)) {
    return false;
  }
  if (current_hash64 != expected_hash ||
      (!expected_sha256.empty() && current_sha256 != expected_sha256)) {
    if (out_conflict)
      *out_conflict = true;
    if (out_err)
      *out_err = "External edit detected on newly created file during rollback";
    return false;
  }

  DWORD rename_err = ERROR_SUCCESS;
  if (!AtomicRenameByHandle(target_h.h, relocate_path,
                            /*replace_existing=*/false, &rename_err)) {
    if (out_err)
      *out_err = "Failed to relocate newly created file into transaction dir";
    return false;
  }
  return true;
}

void WriteTransactionRecordBestEffort(
    const fs::path& tx_dir,
    const ConfigTarget& target,
    bool existed_before,
    const std::string& original_sha256,
    const std::string& proposed_sha256,
    const std::string& phase,
    ConfigTransactionCode code,
    const std::string& diagnostic) {
  if (tx_dir.empty())
    return;
  std::error_code ec;
  fs::create_directories(tx_dir, ec);
  if (ec)
    return;
  std::string body;
  body += "target=" + ConfigTargetFilename(target) + "\r\n";
  body += std::string("original_state=") +
          (existed_before ? "PRESENT" : "ABSENT") + "\r\n";
  body += "original_sha256=" + original_sha256 + "\r\n";
  body += "proposed_sha256=" + proposed_sha256 + "\r\n";
  body += "phase=" + phase + "\r\n";
  body += std::string("outcome=") + ConfigTransactionCodeString(code) + "\r\n";
  if (!diagnostic.empty()) {
    body += "diagnostic=" + diagnostic + "\r\n";
  }
  WriteAndFlushFile(tx_dir / L"transaction.txt", body.data(), body.size(),
                    nullptr);
}

bool ExtractSchemaDependenciesFromSource(const fs::path& schema_source,
                                         std::vector<std::string>* out_deps) {
  if (!out_deps)
    return false;
  out_deps->clear();
  std::string bytes;
  const weasel::FileHashSnapshot snap =
      ReadTargetFileSnapshot(schema_source, &bytes, nullptr, 1024u * 1024u);
  if (snap.state != weasel::FileHashState::kPresent)
    return false;

  weasel::SkinYamlLimits limits;
  limits.max_bytes = 1024u * 1024u;
  limits.max_depth = 32;
  limits.max_scalars = 16384;
  limits.reject_duplicate_keys = false;
  limits.reject_aliases = false;
  limits.reject_tags = false;
  limits.reject_merge_keys = false;
  limits.require_single_document = false;

  weasel::SkinYamlNode root;
  weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
  if (!weasel::ParseSkinYamlDocument(bytes, limits, &root, &yerr, nullptr)) {
    return false;
  }
  if (root.kind != weasel::SkinYamlNode::Kind::kMapping)
    return true;
  // Include parent-schema `__include: <parent>.schema:/` inheritance edges as
  // well as `schema/dependencies` (SPEC-shortcuts.md §6.5).
  std::set<std::string> seen;
  auto add_dep = [&](const std::string& id) {
    if (IsValidSchemaId(id) && seen.insert(id).second)
      out_deps->push_back(id);
  };
  if (const weasel::SkinYamlNode* inc = root.Find("__include")) {
    auto inspect_inc = [&](const weasel::SkinYamlNode& n) {
      if (n.kind != weasel::SkinYamlNode::Kind::kScalar)
        return;
      const size_t pos = n.scalar.find(".schema:");
      if (pos != std::string::npos && pos > 0) {
        add_dep(n.scalar.substr(0, pos));
      }
    };
    if (inc->kind == weasel::SkinYamlNode::Kind::kScalar) {
      inspect_inc(*inc);
    } else if (inc->kind == weasel::SkinYamlNode::Kind::kSequence) {
      for (const auto& it : inc->seq)
        inspect_inc(it);
    }
  }
  const weasel::SkinYamlNode* schema = root.Find("schema");
  if (!schema || schema->kind != weasel::SkinYamlNode::Kind::kMapping)
    return true;
  const weasel::SkinYamlNode* deps = schema->Find("dependencies");
  if (!deps || deps->kind != weasel::SkinYamlNode::Kind::kSequence)
    return true;
  for (const auto& item : deps->seq) {
    if (item.kind == weasel::SkinYamlNode::Kind::kScalar) {
      add_dep(item.scalar);
    }
  }
  return true;
}

}  // namespace

const char* ConfigTransactionCodeString(ConfigTransactionCode code) {
  switch (code) {
    case ConfigTransactionCode::kOk:
      return "ok";
    case ConfigTransactionCode::kUnchanged:
      return "unchanged";
    case ConfigTransactionCode::kSavedPendingReload:
      return "saved_pending_reload";
    case ConfigTransactionCode::kBusy:
      return "busy";
    case ConfigTransactionCode::kConflict:
      return "conflict";
    case ConfigTransactionCode::kBaseFileConflict:
      return "base_file_conflict";
    case ConfigTransactionCode::kUnsupportedYaml:
      return "unsupported_yaml";
    case ConfigTransactionCode::kValidationFailed:
      return "validation_failed";
    case ConfigTransactionCode::kBackupFailed:
      return "backup_failed";
    case ConfigTransactionCode::kMaintenanceFailed:
      return "maintenance_failed";
    case ConfigTransactionCode::kDeployFailedRolledBack:
      return "deploy_failed_rolled_back";
    case ConfigTransactionCode::kDeployFailed:
      return "deploy_failed";
    case ConfigTransactionCode::kReloadFailed:
      return "reload_failed";
    case ConfigTransactionCode::kRecoveryRequired:
      return "recovery_required";
  }
  return "recovery_required";
}

bool ComputeHandleSha256Streaming(void* file_handle,
                                  uint64_t max_bytes,
                                  std::string* out_hex,
                                  uint64_t* out_content_hash64,
                                  std::string* out_bytes,
                                  std::string* out_error) {
  return StreamHashLockedHandleImpl(static_cast<HANDLE>(file_handle), max_bytes,
                                    out_hex, out_content_hash64, out_bytes,
                                    out_error);
}

bool ComputeSha256HexString(std::string_view data, std::string* out_hex) {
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
    if (!BCRYPT_SUCCESS(
            ::BCryptHashData(hash, const_cast<PUCHAR>(ptr), chunk, 0))) {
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

bool IsSafeDirectoryNoReparse(const fs::path& dir) {
  if (dir.empty())
    return false;
  const DWORD attrs = ::GetFileAttributesW(dir.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES)
    return false;
  return (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
         (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

weasel::FileHashSnapshot ReadTargetFileSnapshot(const fs::path& path,
                                                std::string* out_bytes,
                                                std::string* out_sha256,
                                                uint64_t max_bytes) {
  weasel::FileHashSnapshot snap;
  if (out_bytes)
    out_bytes->clear();
  if (out_sha256)
    out_sha256->clear();

  HandleGuard fh;
  fh.h = ::CreateFileW(path.c_str(), GENERIC_READ,
                       FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                       OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                       nullptr);
  if (fh.h == INVALID_HANDLE_VALUE) {
    const DWORD gle = ::GetLastError();
    if (gle == ERROR_FILE_NOT_FOUND || gle == ERROR_PATH_NOT_FOUND) {
      snap.state = weasel::FileHashState::kAbsent;
      snap.hash = 0;
      return snap;
    }
    snap.state = weasel::FileHashState::kReadError;
    snap.error_detail = "Failed to open target file";
    return snap;
  }

  std::string sha;
  uint64_t hash64 = 0;
  std::string err;
  if (!ComputeHandleSha256Streaming(fh.h, max_bytes,
                                    out_sha256 ? &sha : nullptr, &hash64,
                                    out_bytes, &err)) {
    snap.state = weasel::FileHashState::kReadError;
    snap.error_detail = err;
    return snap;
  }

  snap.state = weasel::FileHashState::kPresent;
  snap.hash = hash64;
  if (out_sha256)
    *out_sha256 = std::move(sha);
  return snap;
}

bool FileHashSnapshotsEqual(const weasel::FileHashSnapshot& a,
                            const weasel::FileHashSnapshot& b) {
  if (a.state != b.state)
    return false;
  if (a.state == weasel::FileHashState::kPresent)
    return a.hash == b.hash;
  return a.state == weasel::FileHashState::kAbsent;
}

bool ResolveEnumeratedEnabledSchemaId(RimeApi* rime,
                                      std::string_view schema_id,
                                      std::string* out_exact_id) {
  if (out_exact_id)
    out_exact_id->clear();
  if (!rime ||
      !IsAllowedConfigTarget({ConfigTargetKind::kSchema, std::string(schema_id)})) {
    return false;
  }
  const SymbolSchemaListResult list = ListSymbolSchemas(rime);
  if (!list.ok)
    return false;
  const std::string want = CanonicalizeConfigTargetSchemaId(schema_id);
  for (const auto& item : list.schemas) {
    if (CanonicalizeConfigTargetSchemaId(item.schema_id) == want) {
      if (out_exact_id)
        *out_exact_id = item.schema_id;
      return true;
    }
  }
  return false;
}

bool IsEnumeratedEnabledSchema(RimeApi* rime, const std::string& schema_id) {
  if (!rime || !IsAllowedConfigTarget({ConfigTargetKind::kSchema, schema_id}))
    return false;
  const SymbolSchemaListResult list = ListSymbolSchemas(rime);
  if (!list.ok)
    return false;
  for (const auto& item : list.schemas) {
    if (item.schema_id == schema_id)
      return true;
  }
  return false;
}

bool LocateVerifiedSourceSchemaFile(const fs::path& user_dir,
                                    const fs::path& shared_dir,
                                    const std::string& schema_id,
                                    fs::path* out_path) {
  if (!out_path ||
      !IsAllowedConfigTarget({ConfigTargetKind::kSchema, schema_id})) {
    return false;
  }
  out_path->clear();
  const std::wstring fname = AsciiToWide(schema_id) + L".schema.yaml";
  const fs::path user_candidate = user_dir / fname;
  if (!user_dir.empty() && RegularFileExistsNoReparse(user_candidate)) {
    *out_path = user_candidate;
    return true;
  }
  const fs::path shared_candidate = shared_dir / fname;
  if (!shared_dir.empty() && RegularFileExistsNoReparse(shared_candidate)) {
    *out_path = shared_candidate;
    return true;
  }
  return false;
}

DependentSchemaGraph FindTransitiveDependentEnabledSchemas(
    RimeApi* rime,
    const fs::path& user_dir,
    const fs::path& shared_dir,
    const std::string& root_schema_id) {
  DependentSchemaGraph out;
  const SymbolSchemaListResult list = ListSymbolSchemas(rime);
  if (!list.ok) {
    out.complete = false;
    return out;
  }

  std::map<std::string, fs::path> source_paths;
  std::map<std::string, std::vector<std::string>> reverse_adj;

  for (const auto& item : list.schemas) {
    fs::path src;
    if (!LocateVerifiedSourceSchemaFile(user_dir, shared_dir, item.schema_id,
                                        &src)) {
      out.complete = false;
      continue;
    }
    source_paths[item.schema_id] = src;
    std::vector<std::string> deps;
    if (!ExtractSchemaDependenciesFromSource(src, &deps)) {
      out.complete = false;
      continue;
    }
    for (const auto& dep : deps) {
      reverse_adj[dep].push_back(item.schema_id);
    }
  }

  std::set<std::string> visited;
  visited.insert(root_schema_id);
  std::queue<std::string> q;
  q.push(root_schema_id);

  while (!q.empty()) {
    const std::string cur = std::move(q.front());
    q.pop();
    const auto it = reverse_adj.find(cur);
    if (it == reverse_adj.end())
      continue;
    for (const auto& child : it->second) {
      if (visited.insert(child).second) {
        const auto pit = source_paths.find(child);
        if (pit != source_paths.end()) {
          out.dependents.emplace_back(child, pit->second);
        }
        q.push(child);
      }
    }
  }
  return out;
}

constexpr uint64_t kProtectedBaseFileMaxBytes = 2u * 1024u * 1024u;

bool IsYamlPlainNull(std::string_view val) {
  return val.empty() || val == "~" || val == "null" || val == "Null" ||
         val == "NULL";
}

// Streaming O(1)-memory parser that validates the full YAML stream and
// extracts the top-level scalar "config_version" from document 1, without
// imposing SkinYaml's scalar limit or rejecting YAML anchors/aliases/merges.
bool ExtractTopLevelConfigVersion(std::string_view yaml_bytes,
                                  bool* out_has_version,
                                  std::string* out_version) {
  if (!out_has_version || !out_version)
    return false;
  *out_has_version = false;
  out_version->clear();

  if (yaml_bytes.size() > kProtectedBaseFileMaxBytes)
    return false;
  if (yaml_bytes.find('\0') != std::string_view::npos)
    return false;

  if (yaml_bytes.size() >= 3u &&
      static_cast<unsigned char>(yaml_bytes[0]) == 0xEFu &&
      static_cast<unsigned char>(yaml_bytes[1]) == 0xBBu &&
      static_cast<unsigned char>(yaml_bytes[2]) == 0xBFu) {
    yaml_bytes.remove_prefix(3u);
  }

  yaml_parser_t parser;
  if (!yaml_parser_initialize(&parser))
    return false;
  struct ParserGuard {
    yaml_parser_t* p;
    ~ParserGuard() { yaml_parser_delete(p); }
  } guard{&parser};

  yaml_parser_set_encoding(&parser, YAML_UTF8_ENCODING);
  yaml_parser_set_input_string(
      &parser, reinterpret_cast<const unsigned char*>(yaml_bytes.data()),
      yaml_bytes.size());

  int doc_index = 0;
  bool root_is_mapping = false;
  size_t depth = 0;
  bool expect_top_key = true;
  bool capture_next_value = false;

  for (;;) {
    yaml_event_t ev;
    if (!yaml_parser_parse(&parser, &ev))
      return false;
    const yaml_event_type_t type = ev.type;

    if (type == YAML_DOCUMENT_START_EVENT) {
      ++doc_index;
      root_is_mapping = false;
      depth = 0;
      expect_top_key = true;
      capture_next_value = false;
    } else if (type == YAML_DOCUMENT_END_EVENT) {
      capture_next_value = false;
    } else if (type == YAML_MAPPING_START_EVENT) {
      if (doc_index == 1 && depth == 0) {
        root_is_mapping = true;
        expect_top_key = true;
      } else if (doc_index == 1 && root_is_mapping && depth == 1) {
        if (!expect_top_key && capture_next_value) {
          *out_has_version = false;
          out_version->clear();
          capture_next_value = false;
        }
      }
      ++depth;
    } else if (type == YAML_SEQUENCE_START_EVENT) {
      if (doc_index == 1 && root_is_mapping && depth == 1) {
        if (!expect_top_key && capture_next_value) {
          *out_has_version = false;
          out_version->clear();
          capture_next_value = false;
        }
      }
      ++depth;
    } else if (type == YAML_MAPPING_END_EVENT ||
               type == YAML_SEQUENCE_END_EVENT) {
      if (depth == 0) {
        yaml_event_delete(&ev);
        return false;
      }
      --depth;
      if (doc_index == 1 && root_is_mapping && depth == 1) {
        expect_top_key = !expect_top_key;
      }
    } else if (type == YAML_SCALAR_EVENT) {
      if (doc_index == 1 && root_is_mapping && depth == 1) {
        const std::string_view val(
            reinterpret_cast<const char*>(ev.data.scalar.value),
            ev.data.scalar.length);
        if (expect_top_key) {
          capture_next_value = (val == "config_version");
          expect_top_key = false;
        } else {
          if (capture_next_value) {
            if (ev.data.scalar.style == YAML_PLAIN_SCALAR_STYLE &&
                IsYamlPlainNull(val)) {
              *out_has_version = false;
              out_version->clear();
            } else {
              *out_has_version = true;
              out_version->assign(val.data(), val.size());
            }
            capture_next_value = false;
          }
          expect_top_key = true;
        }
      }
    } else if (type == YAML_ALIAS_EVENT) {
      if (doc_index == 1 && root_is_mapping && depth == 1) {
        if (expect_top_key) {
          capture_next_value = false;
          expect_top_key = false;
        } else {
          if (capture_next_value) {
            *out_has_version = false;
            out_version->clear();
            capture_next_value = false;
          }
          expect_top_key = true;
        }
      }
    }

    yaml_event_delete(&ev);
    if (type == YAML_STREAM_END_EVENT)
      return true;
  }
}

bool RemoveVersionSuffix(std::string* version, std::string_view suffix) {
  if (!version || suffix.empty())
    return false;
  const size_t pos = version->find(suffix);
  if (pos == std::string::npos)
    return false;
  version->resize(pos);
  return true;
}

int ParseRimeVersionSegment(std::string_view seg) {
  uint32_t v = 0;
  for (char ch : seg) {
    const uint32_t d = static_cast<uint32_t>(
        static_cast<int>(static_cast<signed char>(ch)) -
        static_cast<int>('0'));
    v = v * 10u + d;
  }
  return static_cast<int>(v);
}

// Matches librime 1.19.0 CompareVersionString (src/rime/algo/utilities.cc).
int CompareRimeVersionString(std::string_view x, std::string_view y) {
  if (x.empty() && y.empty())
    return 0;
  if (x.empty())
    return -1;
  if (y.empty())
    return 1;

  auto split_dots = [](std::string_view s) {
    std::vector<std::string_view> parts;
    size_t start = 0;
    for (;;) {
      const size_t dot = s.find('.', start);
      if (dot == std::string_view::npos) {
        parts.push_back(s.substr(start));
        break;
      }
      parts.push_back(s.substr(start, dot - start));
      start = dot + 1u;
    }
    return parts;
  };

  const auto xx = split_dots(x);
  const auto yy = split_dots(y);
  const size_t n = (std::min)(xx.size(), yy.size());
  for (size_t i = 0; i < n; ++i) {
    const int dx = ParseRimeVersionSegment(xx[i]);
    const int dy = ParseRimeVersionSegment(yy[i]);
    if (dx != dy)
      return dx < dy ? -1 : 1;
  }
  if (xx.size() != yy.size())
    return xx.size() < yy.size() ? -1 : 1;
  return 0;
}

bool HasProtectedBaseFileCollision(const fs::path& user_dir,
                                   const fs::path& shared_dir,
                                   ConfigTargetKind target_kind,
                                   bool workspace_update,
                                   std::string* out_detail) {
  if (user_dir.empty() || shared_dir.empty())
    return false;
  std::vector<const wchar_t*> check_files;
  if (target_kind == ConfigTargetKind::kDefault || workspace_update) {
    check_files.push_back(L"default.yaml");
  }
  if (target_kind == ConfigTargetKind::kWeasel || workspace_update) {
    check_files.push_back(L"weasel.yaml");
  }
  for (const wchar_t* name : check_files) {
    const fs::path user_file = user_dir / name;
    const fs::path shared_file = shared_dir / name;
    if (!RegularFileExistsNoReparse(user_file) ||
        !RegularFileExistsNoReparse(shared_file)) {
      continue;
    }
    std::error_code eq_ec;
    if (fs::equivalent(user_file, shared_file, eq_ec) && !eq_ec) {
      continue;
    }

    const std::string name_utf8 = WideToUtf8(std::wstring(name));
    std::string user_bytes;
    std::string shared_bytes;
    const auto us = ReadTargetFileSnapshot(user_file, &user_bytes, nullptr,
                                           kProtectedBaseFileMaxBytes);
    const auto ss = ReadTargetFileSnapshot(shared_file, &shared_bytes, nullptr,
                                           kProtectedBaseFileMaxBytes);
    if (us.state != weasel::FileHashState::kPresent) {
      if (out_detail) {
        *out_detail =
            "Protected user/shared base file collision on " + name_utf8 +
            " (failed to read user copy)";
      }
      return true;
    }
    bool user_has_ver = false;
    std::string user_ver;
    if (!ExtractTopLevelConfigVersion(user_bytes, &user_has_ver, &user_ver)) {
      if (out_detail) {
        *out_detail =
            "Protected user/shared base file collision on " + name_utf8 +
            " (failed to parse user copy YAML)";
      }
      return true;
    }
    if (ss.state != weasel::FileHashState::kPresent) {
      if (out_detail) {
        *out_detail =
            "Protected user/shared base file collision on " + name_utf8 +
            " (failed to read shared copy)";
      }
      return true;
    }
    bool shared_has_ver = false;
    std::string shared_ver;
    if (!ExtractTopLevelConfigVersion(shared_bytes, &shared_has_ver,
                                      &shared_ver)) {
      if (out_detail) {
        *out_detail =
            "Protected user/shared base file collision on " + name_utf8 +
            " (failed to parse shared copy YAML)";
      }
      return true;
    }

    const std::string raw_user_ver = user_ver;
    const std::string raw_shared_ver = shared_ver;
    RemoveVersionSuffix(&shared_ver, ".minimal");
    const bool is_customized_user_copy =
        user_has_ver && RemoveVersionSuffix(&user_ver, ".custom.");
    const int cmp = CompareRimeVersionString(shared_ver, user_ver);
    if (cmp > 0 || (cmp == 0 && is_customized_user_copy)) {
      if (out_detail) {
        *out_detail =
            "Protected user/shared base file collision on " + name_utf8 +
            " (user config_version='" + raw_user_ver +
            "', shared config_version='" + raw_shared_ver + "')";
      }
      return true;
    }
  }
  return false;
}

bool RelocatePublishedAbsentFileChecked(
    const std::filesystem::path& target_path,
    const std::filesystem::path& relocate_path,
    const weasel::FileHashSnapshot& expected_published_snapshot,
    const std::string& expected_published_sha256,
    bool* out_conflict,
    std::string* out_err) {
  if (expected_published_snapshot.state != weasel::FileHashState::kPresent ||
      expected_published_sha256.empty()) {
    if (out_conflict)
      *out_conflict = true;
    if (out_err)
      *out_err = "Missing published snapshot/SHA-256 for absent rollback";
    return false;
  }
  return RollbackAbsentRelocateChecked(
      target_path, relocate_path, expected_published_snapshot.hash,
      expected_published_sha256, out_conflict, out_err);
}

SettingsTransactionResult ExecuteSettingsTransaction(
    const SettingsTransactionRequest& request,
    RimeApi* rime,
    const SettingsDeploymentHooks& hooks) {
  SettingsTransactionResult result;
  result.phase = "validate";

  if (!IsAllowedConfigTarget(request.target)) {
    result.code = ConfigTransactionCode::kValidationFailed;
    result.diagnostic = "Target file is outside the Stage 9 allowlist";
    return result;
  }
  DirFileIdentity initial_user_dir_id;
  if (!IsSafeDirectoryNoReparse(request.user_dir) ||
      !QueryDirFinalPathAndIdNoReparse(request.user_dir, nullptr,
                                       &initial_user_dir_id) ||
      !initial_user_dir_id.valid) {
    result.code = ConfigTransactionCode::kValidationFailed;
    result.diagnostic = "Target user directory is missing or unsafe";
    return result;
  }
  if (hooks.check_user_dir_unchanged && !hooks.check_user_dir_unchanged()) {
    result.code = ConfigTransactionCode::kConflict;
    result.diagnostic = "Bound Hare user directory drifted externally";
    return result;
  }
  if (request.expected_snapshot.state == weasel::FileHashState::kReadError) {
    result.code = ConfigTransactionCode::kConflict;
    result.diagnostic = "Read error snapshot cannot authorize mutation";
    return result;
  }
  if (!rime) {
    result.code = ConfigTransactionCode::kDeployFailed;
    result.diagnostic = "RimeApi unavailable";
    return result;
  }

  // P1-10: Block single-target writes while an unresolved/corrupt batch
  // recovery manifest exists for this user directory.
  if (!request.skip_unresolved_batch_check) {
    const auto unresolved =
        DiscoverUnresolvedBatchTransactions(request.user_dir);
    if (!unresolved.empty()) {
      result.code = ConfigTransactionCode::kRecoveryRequired;
      result.recovery_required = true;
      result.diagnostic =
          "Unresolved batch transaction exists; reconcile before writing";
      return result;
    }
  }

  // P2-01: Preserve caller's exact schema_id spelling (e.g. MySchema) for
  // filesystem/librime while strictly rejecting case-alias mismatches.
  ConfigTarget effective_target = request.target;
  if (effective_target.kind != ConfigTargetKind::kSchema) {
    effective_target.schema_id.clear();
  }

  const fs::path target_path =
      ResolveConfigTargetPath(request.user_dir, effective_target);
  if (target_path.empty()) {
    result.code = ConfigTransactionCode::kValidationFailed;
    result.diagnostic = "Failed to resolve allowlisted target path";
    return result;
  }
  const std::string target_filename = ConfigTargetFilename(effective_target);
  const std::wstring target_wname = AsciiToWide(target_filename);

  // Step 1: Pre-check target 3-state snapshot.
  std::string current_bytes;
  std::string current_sha;
  const weasel::FileHashSnapshot current_snap =
      ReadTargetFileSnapshot(target_path, &current_bytes, &current_sha);
  if (current_snap.state == weasel::FileHashState::kReadError) {
    result.code = ConfigTransactionCode::kConflict;
    result.diagnostic =
        "Target file unreadable or unsafe: " + current_snap.error_detail;
    return result;
  }
  if (!FileHashSnapshotsEqual(request.expected_snapshot, current_snap) ||
      (!request.expected_sha256.empty() && current_sha != request.expected_sha256)) {
    result.code = ConfigTransactionCode::kConflict;
    result.diagnostic = "Target custom YAML changed externally since read";
    return result;
  }

  // No-op check before validation/backup/maintenance.
  if (current_snap.state == weasel::FileHashState::kPresent &&
      current_bytes == request.proposed_bytes) {
    result.code = ConfigTransactionCode::kUnchanged;
    result.final_snapshot = current_snap;
    result.final_sha256 = current_sha;
    return result;
  }

  // Step 2: Validate proposed YAML with libyaml + librime.
  const CustomYamlValidationResult val =
      ValidateCustomYaml(request.proposed_bytes, request.target.kind, rime);
  if (!val.ok) {
    result.code = (val.code == "unsupported_yaml")
                      ? ConfigTransactionCode::kUnsupportedYaml
                      : ConfigTransactionCode::kValidationFailed;
    result.diagnostic = val.diagnostic;
    return result;
  }

  // Step 3: Locate source schema & dependent closure when targeting a schema.
  fs::path source_schema_path;
  DependentSchemaGraph dep_graph;
  bool need_workspace_update = false;
  std::vector<fs::path> all_build_paths;

  if (request.target.kind == ConfigTargetKind::kSchema) {
    if (!RIME_PROVIDED(rime, deploy_schema)) {
      result.code = ConfigTransactionCode::kDeployFailed;
      result.diagnostic = "rime->deploy_schema API unavailable";
      return result;
    }
    if (!IsEnumeratedEnabledSchema(rime, effective_target.schema_id)) {
      result.code = ConfigTransactionCode::kValidationFailed;
      result.diagnostic = "Schema is not an enumerated enabled schema member";
      return result;
    }
    if (!LocateVerifiedSourceSchemaFile(request.user_dir, request.shared_dir,
                                        effective_target.schema_id,
                                        &source_schema_path)) {
      result.code = ConfigTransactionCode::kDeployFailed;
      result.diagnostic = "Verified source schema file could not be located";
      return result;
    }
    dep_graph = FindTransitiveDependentEnabledSchemas(
        rime, request.user_dir, request.shared_dir, effective_target.schema_id);
    need_workspace_update = !dep_graph.complete;
    all_build_paths.push_back(request.user_dir / L"build" /
                              (AsciiToWide(effective_target.schema_id) +
                               L".schema.yaml"));
    if (need_workspace_update) {
      const SymbolSchemaListResult all_enabled = ListSymbolSchemas(rime);
      if (all_enabled.ok) {
        for (const auto& item : all_enabled.schemas) {
          if (CanonicalizeConfigTargetSchemaId(item.schema_id) !=
              CanonicalizeConfigTargetSchemaId(effective_target.schema_id)) {
            all_build_paths.push_back(
                request.user_dir / L"build" /
                (AsciiToWide(item.schema_id) + L".schema.yaml"));
          }
        }
      }
    } else {
      for (const auto& [dep_id, dep_src] : dep_graph.dependents) {
        all_build_paths.push_back(request.user_dir / L"build" /
                                  (AsciiToWide(dep_id) + L".schema.yaml"));
      }
    }
  } else if (request.target.kind == ConfigTargetKind::kDefault) {
    need_workspace_update = true;
    all_build_paths.push_back(request.user_dir / L"build" / L"default.yaml");
  } else if (request.target.kind == ConfigTargetKind::kWeasel) {
    all_build_paths.push_back(request.user_dir / L"build" / L"weasel.yaml");
  }

  // Preflight base-file protection BEFORE acquiring maintenance or mutating.
  std::string base_collision_detail;
  if (HasProtectedBaseFileCollision(request.user_dir, request.shared_dir,
                                    request.target.kind, need_workspace_update,
                                    &base_collision_detail)) {
    result.code = ConfigTransactionCode::kBaseFileConflict;
    result.diagnostic = base_collision_detail;
    return result;
  }

  std::string proposed_sha;
  if (!ComputeSha256HexString(request.proposed_bytes, &proposed_sha)) {
    result.code = ConfigTransactionCode::kValidationFailed;
    result.diagnostic = "Failed to compute SHA-256 of proposed bytes";
    return result;
  }

  std::wstring tx_stamp;
  if (!GenerateUtcGuidStamp(hooks.faults.fail_guid_rng, &tx_stamp)) {
    result.code = ConfigTransactionCode::kBackupFailed;
    result.phase = "backup";
    result.diagnostic = "Failed to generate CSPRNG transaction ID";
    return result;
  }

  const fs::path tx_dir =
      request.user_dir / L".hare-settings" / tx_stamp;
  const fs::path stage_tmp =
      request.user_dir / (L".hare-s9." + target_wname + L".tmp." + tx_stamp);
  const fs::path publish_swap =
      request.user_dir / (L".hare-s9." + target_wname + L".swap." + tx_stamp);

  // Step 4: Stage and flush proposed bytes on destination volume.
  result.phase = "stage";
  if (hooks.faults.fail_staging_write) {
    result.code = ConfigTransactionCode::kDeployFailedRolledBack;
    result.diagnostic = "Injected staging write failure";
    return result;
  }
  std::string stage_err;
  if (!WriteAndFlushFile(stage_tmp, request.proposed_bytes.data(),
                         request.proposed_bytes.size(), &stage_err)) {
    RecycleBestEffort(stage_tmp);
    result.code = ConfigTransactionCode::kDeployFailedRolledBack;
    result.diagnostic = "Failed to stage proposed YAML: " + stage_err;
    return result;
  }

  // Step 5: Acquire HareDeployerMutex once & enter checked maintenance mode.
  result.phase = "maintenance";
  ImportMaintenanceGuard maint(hooks.maintenance);
  const MaintenanceAcquireStatus maint_status = maint.Acquire();
  if (maint_status == MaintenanceAcquireStatus::kBusy) {
    RecycleBestEffort(stage_tmp);
    result.code = ConfigTransactionCode::kBusy;
    result.diagnostic = "Another deployment owns maintenance";
    return result;
  }
  if (maint_status == MaintenanceAcquireStatus::kServerUnreachable) {
    RecycleBestEffort(stage_tmp);
    result.code = ConfigTransactionCode::kMaintenanceFailed;
    result.diagnostic = "HareServer is running but unreachable";
    return result;
  }

  // M6: Checked maintenance release helper used on EVERY failure/rollback exit
  // path so EndMaintenance failure is never silently swallowed while preserving
  // the original error code.
  auto release_maint_on_error = [&]() {
    if (!maint.Release()) {
      result.reload_failed = true;
      if (!result.diagnostic.empty())
        result.diagnostic += "; ";
      result.diagnostic += "HareServer EndMaintenance failed";
    }
  };

  // H9: Mandatory transaction-layer in-lock re-verification helper executed
  // unconditionally inside the maintenance lock (both after lock acquisition
  // and immediately before target rename-out). Verifies bound user directory
  // identity, fresh schema membership (for schema targets), and caller
  // domain-specific dependency verification callback.
  auto verify_in_lock = [&](std::string* out_err) -> bool {
    DirFileIdentity locked_user_dir_id;
    if (!IsSafeDirectoryNoReparse(request.user_dir) ||
        !QueryDirFinalPathAndIdNoReparse(request.user_dir, nullptr,
                                         &locked_user_dir_id) ||
        !(locked_user_dir_id == initial_user_dir_id)) {
      if (out_err)
        *out_err = "Bound Hare user directory identity drifted inside lock";
      return false;
    }
    if (hooks.check_user_dir_unchanged && !hooks.check_user_dir_unchanged()) {
      if (out_err)
        *out_err = "Bound Hare user directory drifted before publish";
      return false;
    }
    if (request.target.kind == ConfigTargetKind::kSchema) {
      if (!IsEnumeratedEnabledSchema(rime, effective_target.schema_id)) {
        if (out_err)
          *out_err =
              "Schema is no longer an enumerated enabled member inside lock";
        return false;
      }
      fs::path locked_src_schema;
      if (!LocateVerifiedSourceSchemaFile(request.user_dir, request.shared_dir,
                                          effective_target.schema_id,
                                          &locked_src_schema) ||
          locked_src_schema != source_schema_path) {
        if (out_err)
          *out_err = "Verified source schema file changed or vanished inside lock";
        return false;
      }
    }
    if (request.pre_publish_verify) {
      std::string pre_err;
      if (!request.pre_publish_verify(&pre_err)) {
        if (out_err) {
          *out_err = pre_err.empty()
                         ? "In-lock pre-publish verification failed"
                         : pre_err;
        }
        return false;
      }
    }
    return true;
  };

  // Step 6: Recheck user dir identity + 3-state target snapshot + mandatory
  // schema/dependency verification under maintenance (H9).
  {
    std::string lock_err;
    if (!verify_in_lock(&lock_err)) {
      RecycleBestEffort(stage_tmp);
      result.code = ConfigTransactionCode::kConflict;
      result.diagnostic = lock_err;
      release_maint_on_error();
      return result;
    }
  }
  std::string recheck_bytes;
  std::string recheck_sha;
  const weasel::FileHashSnapshot recheck_snap =
      ReadTargetFileSnapshot(target_path, &recheck_bytes, &recheck_sha);
  if (!FileHashSnapshotsEqual(recheck_snap, request.expected_snapshot) ||
      (!request.expected_sha256.empty() &&
       recheck_sha != request.expected_sha256)) {
    RecycleBestEffort(stage_tmp);
    result.code = ConfigTransactionCode::kConflict;
    result.diagnostic = "Target file changed immediately before publication";
    release_maint_on_error();
    return result;
  }

  // Step 7: Create, flush, and verify backup in .hare-settings/<UTC>-<GUID>/
  // with component-by-component no-reparse & sync_dir separation checks (H10).
  result.phase = "backup";
  const bool existed_before =
      (recheck_snap.state == weasel::FileHashState::kPresent);
  if (hooks.faults.fail_backup_create) {
    RecycleBestEffort(stage_tmp);
    result.code = ConfigTransactionCode::kBackupFailed;
    result.diagnostic = "Injected backup creation failure";
    release_maint_on_error();
    return result;
  }
  {
    fs::path verified_tx_dir;
    std::string dir_err;
    if (!EnsureSafeBackupDirs(request.user_dir, tx_stamp,
                              hooks.configured_sync_dir, &verified_tx_dir,
                              &dir_err)) {
      RecycleBestEffort(stage_tmp);
      result.code = ConfigTransactionCode::kBackupFailed;
      result.diagnostic =
          dir_err.empty() ? "Failed to verify .hare-settings backup directory"
                          : dir_err;
      release_maint_on_error();
      return result;
    }
  }
  result.backup_dir = tx_dir;
  if (existed_before) {
    const fs::path backup_file = tx_dir / target_wname;
    std::string bak_err;
    if (!WriteAndFlushFile(backup_file, recheck_bytes.data(),
                           recheck_bytes.size(), &bak_err)) {
      RecycleBestEffort(stage_tmp);
      result.code = ConfigTransactionCode::kBackupFailed;
      result.diagnostic = "Failed to write backup file: " + bak_err;
      release_maint_on_error();
      return result;
    }
    // Verify backup hash matches original bytes.
    std::string verified_bak_sha;
    const auto bak_snap =
        ReadTargetFileSnapshot(backup_file, nullptr, &verified_bak_sha);
    if (bak_snap.state != weasel::FileHashState::kPresent ||
        verified_bak_sha != recheck_sha) {
      RecycleBestEffort(stage_tmp);
      result.code = ConfigTransactionCode::kBackupFailed;
      result.diagnostic = "Backup verification SHA-256 mismatch";
      release_maint_on_error();
      return result;
    }
    result.backup_file = backup_file;
  }
  WriteTransactionRecordBestEffort(tx_dir, request.target, existed_before,
                                   recheck_sha, proposed_sha, "backup_ready",
                                   ConfigTransactionCode::kOk, "");

  // Step 8: Adjust staged file's integer-second mtime BEFORE final locked
  // verification + rename-out + non-replacing publish.
  result.phase = "publish";
  EnsureNewerIntegerSecondThan(stage_tmp, all_build_paths,
                               hooks.faults.during_publish_mtime_wait);

  if (hooks.faults.before_publish_lock) {
    hooks.faults.before_publish_lock();
  }
  // H9: Final in-lock identity, schema membership, and dependency recheck
  // right before target rename-out.
  {
    std::string pre_err;
    if (!verify_in_lock(&pre_err)) {
      RecycleBestEffort(stage_tmp);
      result.code = ConfigTransactionCode::kConflict;
      result.diagnostic = pre_err;
      WriteTransactionRecordBestEffort(tx_dir, request.target, existed_before,
                                       recheck_sha, proposed_sha, "publish",
                                       result.code, result.diagnostic);
      release_maint_on_error();
      return result;
    }
  }
  if (hooks.faults.fail_publish) {
    RecycleBestEffort(stage_tmp);
    result.code = ConfigTransactionCode::kDeployFailedRolledBack;
    result.diagnostic = "Injected publication failure";
    WriteTransactionRecordBestEffort(tx_dir, request.target, existed_before,
                                     recheck_sha, proposed_sha, "publish",
                                     result.code, result.diagnostic);
    release_maint_on_error();
    return result;
  }

  std::string publish_err;
  const LockedPublishStatus pub_res = PublishStagedFileChecked(
      stage_tmp, proposed_sha, target_path, recheck_snap, recheck_sha,
      publish_swap, hooks.faults.after_publish_rename_out, &publish_err);
  if (pub_res != LockedPublishStatus::kOk) {
    RecycleBestEffort(stage_tmp);
    if (pub_res == LockedPublishStatus::kConflict) {
      result.code = ConfigTransactionCode::kConflict;
    } else if (pub_res == LockedPublishStatus::kRecoveryRequired) {
      result.code = ConfigTransactionCode::kRecoveryRequired;
      result.recovery_required = true;
      if (result.backup_file.empty())
        result.backup_file = publish_swap;
    } else {
      result.code = ConfigTransactionCode::kDeployFailedRolledBack;
    }
    result.diagnostic = publish_err;
    WriteTransactionRecordBestEffort(tx_dir, request.target, existed_before,
                                     recheck_sha, proposed_sha, "publish",
                                     result.code, result.diagnostic);
    release_maint_on_error();
    return result;
  }

  weasel::FileHashSnapshot published_snap;
  published_snap.state = weasel::FileHashState::kPresent;
  published_snap.hash = weasel::ComputeContentHash64(request.proposed_bytes);
  result.published_snapshot = published_snap;
  result.published_sha256 = proposed_sha;
  result.changed_targets.push_back(target_path);

  // Helper running the appropriate checked Rime deployment.
  auto run_deploy_once = [&](std::string* out_err) -> bool {
    if (request.target.kind == ConfigTargetKind::kSchema) {
      const std::string src_utf8 = WideToUtf8(source_schema_path.wstring());
      if (!rime->deploy_schema(src_utf8.c_str())) {
        if (out_err)
          *out_err = "rime->deploy_schema returned False";
        return false;
      }
      if (need_workspace_update) {
        if (!RIME_PROVIDED(rime, run_task) ||
            !rime->run_task("workspace_update")) {
          if (out_err)
            *out_err = "workspace_update failed for dependent schemas";
          return false;
        }
      } else {
        for (const auto& [dep_id, dep_src] : dep_graph.dependents) {
          const std::string dep_utf8 = WideToUtf8(dep_src.wstring());
          if (!rime->deploy_schema(dep_utf8.c_str())) {
            if (out_err)
              *out_err = "Failed to redeploy dependent schema: " + dep_id;
            return false;
          }
        }
      }
      return true;
    }
    if (request.target.kind == ConfigTargetKind::kWeasel) {
      if (!RIME_PROVIDED(rime, deploy_config_file) ||
          !rime->deploy_config_file("weasel.yaml", "config_version")) {
        if (out_err)
          *out_err = "deploy_config_file(weasel.yaml) failed";
        return false;
      }
      return true;
    }
    if (request.target.kind == ConfigTargetKind::kDefault) {
      if (!RIME_PROVIDED(rime, deploy_config_file) ||
          !rime->deploy_config_file("default.yaml", "config_version")) {
        if (out_err)
          *out_err = "deploy_config_file(default.yaml) failed";
        return false;
      }
      if (!RIME_PROVIDED(rime, run_task)) {
        if (out_err)
          *out_err = "rime->run_task unavailable";
        return false;
      }
      if (rime->run_task("workspace_update")) {
        return true;
      }
      // librime's workspace_update returns False when schema_list preserves a
      // missing-but-selected schema entry. Distinguish that case from a real
      // schema build failure by verifying every available selected schema
      // deploys cleanly (and at least one available schema exists).
      if (!RIME_PROVIDED(rime, config_open) ||
          !RIME_PROVIDED(rime, config_close) ||
          !RIME_PROVIDED(rime, config_list_size) ||
          !RIME_PROVIDED(rime, config_get_string) ||
          !RIME_PROVIDED(rime, deploy_schema)) {
        if (out_err)
          *out_err = "workspace_update failed after default.custom.yaml update";
        return false;
      }
      RimeConfig def_cfg = {nullptr};
      if (!rime->config_open("default", &def_cfg)) {
        if (out_err)
          *out_err = "workspace_update failed and default config is unreadable";
        return false;
      }
      bool has_missing_entry = false;
      std::vector<fs::path> available_sources;
      const size_t n = rime->config_list_size(&def_cfg, "schema_list");
      for (size_t i = 0; i < n; ++i) {
        const std::string key =
            "schema_list/@" + std::to_string(i) + "/schema";
        char buf[128] = {};
        if (!rime->config_get_string(&def_cfg, key.c_str(), buf, sizeof(buf)) ||
            buf[0] == '\0') {
          continue;
        }
        fs::path src;
        if (LocateVerifiedSourceSchemaFile(request.user_dir, request.shared_dir,
                                           buf, &src)) {
          available_sources.push_back(std::move(src));
        } else {
          has_missing_entry = true;
        }
      }
      rime->config_close(&def_cfg);
      if (!has_missing_entry || available_sources.empty()) {
        if (out_err)
          *out_err = "workspace_update failed after default.custom.yaml update";
        return false;
      }
      for (const auto& src : available_sources) {
        const std::string src_utf8 = WideToUtf8(src.wstring());
        if (!rime->deploy_schema(src_utf8.c_str())) {
          if (out_err) {
            *out_err = "Failed to deploy available schema: " + src_utf8;
          }
          return false;
        }
      }
      return true;
    }
    if (out_err)
      *out_err = "Unsupported target kind";
    return false;
  };

  // Step 9-10: Checked deployment + readback verification (1 bounded retry
  // across integer-second boundary if stale build detected).
  result.phase = "deploy";
  std::string deploy_err;
  bool deploy_ok = false;

  for (int attempt = 0; attempt < 2; ++attempt) {
    if (attempt > 0) {
      EnsureNewerIntegerSecondThan(target_path, all_build_paths);
    }
    deploy_err.clear();
    if (hooks.faults.fail_deploy) {
      deploy_err = "Injected deployment failure";
      deploy_ok = false;
      break;
    }
    if (!run_deploy_once(&deploy_err)) {
      deploy_ok = false;
      break;
    }
    result.phase = "verify";
    if (!request.verify_deployed ||
        request.verify_deployed(rime, &deploy_err)) {
      deploy_ok = true;
      break;
    }
    deploy_ok = false;
  }

  // Step 11: Conditional rollback on deployment/verification failure.
  if (!deploy_ok) {
    result.phase = "rollback";
    if (hooks.faults.fail_rollback) {
      result.code = ConfigTransactionCode::kRecoveryRequired;
      result.recovery_required = true;
      result.diagnostic = deploy_err + "; injected rollback failure";
      WriteTransactionRecordBestEffort(tx_dir, request.target, existed_before,
                                       recheck_sha, proposed_sha, result.phase,
                                       result.code, result.diagnostic);
      release_maint_on_error();
      return result;
    }

    if (!existed_before) {
      if (hooks.faults.during_rollback_mtime_wait) {
        hooks.faults.during_rollback_mtime_wait();
      }
      if (hooks.faults.before_rollback_lock) {
        hooks.faults.before_rollback_lock();
      }
      const fs::path relocate_path =
          tx_dir / (L"rolled-back-" + target_wname);
      bool rb_conflict = false;
      std::string rb_err;
      if (!RollbackAbsentRelocateChecked(target_path, relocate_path,
                                         published_snap.hash, proposed_sha,
                                         &rb_conflict, &rb_err)) {
        result.code = ConfigTransactionCode::kRecoveryRequired;
        result.recovery_required = true;
        result.diagnostic = deploy_err + "; " + rb_err;
        WriteTransactionRecordBestEffort(tx_dir, request.target, existed_before,
                                         recheck_sha, proposed_sha,
                                         result.phase, result.code,
                                         result.diagnostic);
        release_maint_on_error();
        return result;
      }
      if (ReadTargetFileSnapshot(target_path).state !=
          weasel::FileHashState::kAbsent) {
        result.code = ConfigTransactionCode::kRecoveryRequired;
        result.recovery_required = true;
        result.diagnostic =
            deploy_err + "; target still present after absent rollback";
        WriteTransactionRecordBestEffort(tx_dir, request.target, existed_before,
                                         recheck_sha, proposed_sha,
                                         result.phase, result.code,
                                         result.diagnostic);
        release_maint_on_error();
        return result;
      }
    } else {
      const fs::path restore_tmp =
          request.user_dir /
          (L".hare-s9." + target_wname + L".restore." + tx_stamp);
      const fs::path rollback_swap =
          request.user_dir /
          (L".hare-s9." + target_wname + L".rb-swap." + tx_stamp);
      std::string rest_err;
      if (!WriteAndFlushFile(restore_tmp, recheck_bytes.data(),
                             recheck_bytes.size(), &rest_err)) {
        RecycleBestEffort(restore_tmp);
        result.code = ConfigTransactionCode::kRecoveryRequired;
        result.recovery_required = true;
        result.diagnostic =
            deploy_err + "; failed to stage rollback bytes: " + rest_err;
        WriteTransactionRecordBestEffort(tx_dir, request.target, existed_before,
                                         recheck_sha, proposed_sha,
                                         result.phase, result.code,
                                         result.diagnostic);
        release_maint_on_error();
        return result;
      }

      EnsureNewerIntegerSecondThan(restore_tmp, all_build_paths,
                                   hooks.faults.during_rollback_mtime_wait);
      if (hooks.faults.before_rollback_lock) {
        hooks.faults.before_rollback_lock();
      }

      std::string rb_err;
      const LockedPublishStatus rb_res = PublishStagedFileChecked(
          restore_tmp, recheck_sha, target_path, published_snap, proposed_sha,
          rollback_swap, hooks.faults.after_rollback_rename_out, &rb_err);
      if (rb_res != LockedPublishStatus::kOk) {
        RecycleBestEffort(restore_tmp);
        result.code = ConfigTransactionCode::kRecoveryRequired;
        result.recovery_required = true;
        result.diagnostic = deploy_err + "; " + rb_err;
        WriteTransactionRecordBestEffort(tx_dir, request.target, existed_before,
                                         recheck_sha, proposed_sha,
                                         result.phase, result.code,
                                         result.diagnostic);
        release_maint_on_error();
        return result;
      }
    }

    result.phase = "rollback_deploy";
    bool rb_deploy_ok = false;
    std::string rb_deploy_err;
    if (!hooks.faults.fail_rollback_redeploy) {
      for (int attempt = 0; attempt < 2; ++attempt) {
        if (attempt > 0 && existed_before) {
          EnsureNewerIntegerSecondThan(target_path, all_build_paths);
        }
        rb_deploy_err.clear();
        if (run_deploy_once(&rb_deploy_err) &&
            (!request.verify_rollback ||
             request.verify_rollback(rime, &rb_deploy_err))) {
          rb_deploy_ok = true;
          break;
        }
      }
    } else {
      rb_deploy_err = "Injected rollback redeploy failure";
    }

    if (!rb_deploy_ok) {
      result.code = ConfigTransactionCode::kRecoveryRequired;
      result.recovery_required = true;
      result.diagnostic =
          deploy_err + "; rollback redeploy failed: " + rb_deploy_err;
      WriteTransactionRecordBestEffort(tx_dir, request.target, existed_before,
                                       recheck_sha, proposed_sha, result.phase,
                                       result.code, result.diagnostic);
      release_maint_on_error();
      return result;
    }

    result.rolled_back = true;
    result.code = ConfigTransactionCode::kDeployFailedRolledBack;
    result.diagnostic = deploy_err + "; rolled back to previous configuration";
    result.final_snapshot =
        ReadTargetFileSnapshot(target_path, nullptr, &result.final_sha256);
    result.final_snapshot_matches_published = false;
    release_maint_on_error();
    WriteTransactionRecordBestEffort(tx_dir, request.target, existed_before,
                                     recheck_sha, proposed_sha, result.phase,
                                     result.code, result.diagnostic);
    return result;
  }

  // Step 12: Release mutex before EndMaintenance and inspect release outcome.
  result.phase = "resume";
  result.reload_pending = maint.IsReloadPending();
  const bool release_ok = maint.Release();
  if (hooks.faults.after_maintenance_release) {
    hooks.faults.after_maintenance_release();
  }
  result.final_snapshot =
      ReadTargetFileSnapshot(target_path, nullptr, &result.final_sha256);
  // H2: Compare post-release snapshot against the exact published snapshot and
  // proposed SHA-256 so external modifications occurring after publish are
  // never silently bound to the caller's submitted text or a writable revision.
  result.final_snapshot_matches_published =
      (result.final_snapshot.state == weasel::FileHashState::kPresent &&
       FileHashSnapshotsEqual(result.final_snapshot, published_snap) &&
       result.final_sha256 == proposed_sha);
  if (!release_ok) {
    result.code = ConfigTransactionCode::kReloadFailed;
    result.reload_failed = true;
    result.diagnostic =
        "Configuration verified on disk, but HareServer EndMaintenance failed";
  } else {
    result.code = result.reload_pending
                      ? ConfigTransactionCode::kSavedPendingReload
                      : ConfigTransactionCode::kOk;
  }
  if (!result.final_snapshot_matches_published) {
    if (!result.diagnostic.empty())
      result.diagnostic += "; ";
    result.diagnostic +=
        "Target file was modified externally after publish; reload required "
        "before further edits";
  }
  WriteTransactionRecordBestEffort(tx_dir, request.target, existed_before,
                                   recheck_sha, proposed_sha, result.phase,
                                   result.code, result.diagnostic);
  return result;
}

namespace {

constexpr size_t kMaxBatchManifestTargets = 520u;
constexpr uint64_t kMaxBatchManifestBytes = 256u * 1024u;
constexpr const wchar_t* kBatchManifestName = L"batch-manifest.txt";

bool ParseTargetFromManifestFilename(std::string_view fname,
                                     ConfigTarget* out) {
  if (!out)
    return false;
  if (fname == "default.custom.yaml") {
    *out = ConfigTarget{ConfigTargetKind::kDefault, ""};
    return true;
  }
  if (fname == "weasel.custom.yaml") {
    *out = ConfigTarget{ConfigTargetKind::kWeasel, ""};
    return true;
  }
  constexpr std::string_view kSuffix = ".custom.yaml";
  if (fname.size() > kSuffix.size() &&
      fname.substr(fname.size() - kSuffix.size()) == kSuffix) {
    const std::string sid(fname.substr(0, fname.size() - kSuffix.size()));
    const ConfigTarget cand{ConfigTargetKind::kSchema, sid};
    if (IsAllowedConfigTarget(cand)) {
      *out = cand;
      return true;
    }
  }
  return false;
}

bool WriteBatchManifest(const fs::path& manifest_path,
                        const std::string& batch_id,
                        const std::string& phase,
                        const std::string& outcome,
                        const std::vector<SettingsBatchTargetResult>& targets,
                        const std::string& diagnostic) {
  if (targets.empty() || targets.size() > kMaxBatchManifestTargets)
    return false;
  std::string body;
  body += "version=1\r\n";
  body += "batch_id=" + batch_id + "\r\n";
  body += "phase=" + phase + "\r\n";
  body += "outcome=" + outcome + "\r\n";
  body += "target_count=" + std::to_string(targets.size()) + "\r\n";
  for (size_t i = 0; i < targets.size(); ++i) {
    const auto& t = targets[i];
    body += "target." + std::to_string(i) + "=" +
            ConfigTargetFilename(t.target) + "|" +
            (t.existed_before ? "PRESENT" : "ABSENT") + "|" +
            t.original_sha256 + "|" + t.published_sha256 + "|" +
            (t.published ? "1" : "0") + "|" + (t.rolled_back ? "1" : "0") +
            "|" + (t.recovery_required ? "1" : "0") + "\r\n";
  }
  if (body.size() > kMaxBatchManifestBytes)
    return false;
  if (!diagnostic.empty()) {
    std::string safe_diag = diagnostic;
    for (char& ch : safe_diag) {
      if (ch == '\r' || ch == '\n')
        ch = ' ';
    }
    const std::string prefix = "diagnostic=";
    const std::string suffix = "\r\n";
    if (body.size() + prefix.size() + suffix.size() < kMaxBatchManifestBytes) {
      const size_t avail =
          static_cast<size_t>(kMaxBatchManifestBytes) -
          (body.size() + prefix.size() + suffix.size());
      if (safe_diag.size() > avail)
        safe_diag.resize(avail);
      body += prefix + safe_diag + suffix;
    }
  }
  return WriteAndFlushFile(manifest_path, body.data(), body.size(), nullptr);
}

bool IsBatchOutcomeTerminal(std::string_view outcome) {
  return outcome == "completed" || outcome == "rolled_back" ||
         outcome == "reconciled" || outcome == "aborted_pre_publish";
}

bool RunBatchDeployOnce(RimeApi* rime,
                        const fs::path& user_dir,
                        const fs::path& shared_dir,
                        bool need_weasel,
                        bool need_default,
                        bool need_workspace_update,
                        const std::map<std::string, fs::path>& schema_sources,
                        std::string* out_err) {
  if (!rime) {
    if (out_err)
      *out_err = "RimeApi unavailable";
    return false;
  }
  if (need_weasel) {
    if (!RIME_PROVIDED(rime, deploy_config_file) ||
        !rime->deploy_config_file("weasel.yaml", "config_version")) {
      if (out_err)
        *out_err = "deploy_config_file(weasel.yaml) failed";
      return false;
    }
  }
  if (need_default) {
    if (!RIME_PROVIDED(rime, deploy_config_file) ||
        !rime->deploy_config_file("default.yaml", "config_version")) {
      if (out_err)
        *out_err = "deploy_config_file(default.yaml) failed";
      return false;
    }
  }
  if (need_workspace_update) {
    if (!RIME_PROVIDED(rime, run_task)) {
      if (out_err)
        *out_err = "rime->run_task unavailable";
      return false;
    }
    if (rime->run_task("workspace_update")) {
      return true;
    }
    // Missing-but-selected schema fallback matching single-target deployment.
    if (!RIME_PROVIDED(rime, config_open) ||
        !RIME_PROVIDED(rime, config_close) ||
        !RIME_PROVIDED(rime, config_list_size) ||
        !RIME_PROVIDED(rime, config_get_string) ||
        !RIME_PROVIDED(rime, deploy_schema)) {
      if (out_err)
        *out_err = "workspace_update failed during batch deploy";
      return false;
    }
    RimeConfig def_cfg = {nullptr};
    if (!rime->config_open("default", &def_cfg)) {
      if (out_err)
        *out_err = "workspace_update failed and default config unreadable";
      return false;
    }
    bool has_missing = false;
    std::vector<fs::path> available;
    const size_t n = rime->config_list_size(&def_cfg, "schema_list");
    for (size_t i = 0; i < n; ++i) {
      const std::string key = "schema_list/@" + std::to_string(i) + "/schema";
      char buf[128] = {};
      if (!rime->config_get_string(&def_cfg, key.c_str(), buf, sizeof(buf)) ||
          buf[0] == '\0') {
        continue;
      }
      fs::path src;
      if (LocateVerifiedSourceSchemaFile(user_dir, shared_dir, buf, &src)) {
        available.push_back(std::move(src));
      } else {
        has_missing = true;
      }
    }
    rime->config_close(&def_cfg);
    if (!has_missing || available.empty()) {
      if (out_err)
        *out_err = "workspace_update failed during batch deploy";
      return false;
    }
    for (const auto& src : available) {
      const std::string src_utf8 = WideToUtf8(src.wstring());
      if (!rime->deploy_schema(src_utf8.c_str())) {
        if (out_err)
          *out_err = "Failed to deploy available schema: " + src_utf8;
        return false;
      }
    }
    return true;
  }

  for (const auto& [sid, src] : schema_sources) {
    if (!RIME_PROVIDED(rime, deploy_schema)) {
      if (out_err)
        *out_err = "rime->deploy_schema unavailable";
      return false;
    }
    const std::string src_utf8 = WideToUtf8(src.wstring());
    if (!rime->deploy_schema(src_utf8.c_str())) {
      if (out_err)
        *out_err = "Failed to deploy schema: " + sid;
      return false;
    }
  }
  return true;
}

}  // namespace

bool IsLowerHexSha256(std::string_view s) {
  if (s.size() != 64u)
    return false;
  for (char ch : s) {
    const bool ok = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
    if (!ok)
      return false;
  }
  return true;
}

bool ParseStrictDecimalSize(std::string_view s, size_t* out) {
  if (s.empty() || (s.size() > 1u && s[0] == '0'))
    return false;
  size_t val = 0;
  for (char ch : s) {
    if (ch < '0' || ch > '9')
      return false;
    const size_t digit = static_cast<size_t>(ch - '0');
    if (val > (SIZE_MAX - digit) / 10u)
      return false;
    val = val * 10u + digit;
  }
  if (out)
    *out = val;
  return true;
}

struct ParsedBatchManifest {
  std::string batch_id;
  std::string phase;
  std::string outcome;
  std::string diagnostic;
  std::string raw_sha256;
  size_t target_count = 0;
  std::vector<ConfigTarget> targets;
  std::set<ConfigTarget> target_set;
};

// R3-P1-06: Single strict manifest parser shared by both startup scan and
// reconciliation to reject duplicate keys, truncated/extra pipe-delimited
// target fields, invalid flags/SHAs, and non-canonical target.N indices.
bool ParseBatchManifestStrict(std::string_view bytes,
                              std::string_view dir_batch_id,
                              ParsedBatchManifest* out,
                              std::string* out_err) {
  if (!out)
    return false;
  *out = ParsedBatchManifest{};
  if (!ComputeSha256HexString(bytes, &out->raw_sha256)) {
    if (out_err)
      *out_err = "Failed to hash batch manifest";
    return false;
  }

  std::map<std::string, std::string> kv;
  size_t pos = 0;
  while (pos <= bytes.size()) {
    const size_t nl = bytes.find('\n', pos);
    const size_t line_end = (nl == std::string_view::npos) ? bytes.size() : nl;
    size_t trim_end = line_end;
    if (trim_end > pos && bytes[trim_end - 1u] == '\r')
      --trim_end;
    const std::string_view line(bytes.data() + pos, trim_end - pos);
    if (!line.empty()) {
      const size_t eq = line.find('=');
      if (eq == std::string_view::npos || eq == 0) {
        if (out_err)
          *out_err = "Malformed line in batch manifest";
        return false;
      }
      const std::string key(line.substr(0, eq));
      const std::string val(line.substr(eq + 1u));
      if (!kv.emplace(key, val).second) {
        if (out_err)
          *out_err = "Duplicate key in batch manifest: " + key;
        return false;
      }
    }
    if (nl == std::string_view::npos)
      break;
    pos = nl + 1u;
  }

  auto get_req = [&](const char* k) -> std::string_view {
    const auto it = kv.find(k);
    return (it == kv.end()) ? std::string_view{} : std::string_view(it->second);
  };
  const std::string_view version = get_req("version");
  const std::string_view batch_id = get_req("batch_id");
  const std::string_view phase = get_req("phase");
  const std::string_view outcome = get_req("outcome");
  const std::string_view target_count_s = get_req("target_count");
  if (version != "1" || batch_id.empty() || phase.empty() || outcome.empty() ||
      target_count_s.empty()) {
    if (out_err)
      *out_err = "Incomplete or invalid batch manifest header";
    return false;
  }
  if (!dir_batch_id.empty() && batch_id != dir_batch_id) {
    if (out_err)
      *out_err = "Manifest batch_id does not match directory name";
    return false;
  }
  if (outcome != "in_progress" && outcome != "recovery_required" &&
      !IsBatchOutcomeTerminal(outcome)) {
    if (out_err)
      *out_err = "Invalid outcome in batch manifest: " + std::string(outcome);
    return false;
  }
  size_t target_count = 0;
  if (!ParseStrictDecimalSize(target_count_s, &target_count) ||
      target_count == 0 || target_count > kMaxBatchManifestTargets) {
    if (out_err) {
      *out_err = target_count == 0
                     ? "target_count is zero in batch manifest"
                     : "Invalid or excessive target_count in batch manifest";
    }
    return false;
  }

  out->batch_id = std::string(batch_id);
  out->phase = std::string(phase);
  out->outcome = std::string(outcome);
  out->diagnostic = std::string(get_req("diagnostic"));
  out->target_count = target_count;

  for (size_t i = 0; i < target_count; ++i) {
    const std::string key = "target." + std::to_string(i);
    const auto tit = kv.find(key);
    if (tit == kv.end()) {
      if (out_err)
        *out_err = "Missing target entry in batch manifest: " + key;
      return false;
    }
    std::vector<std::string_view> fields;
    const std::string_view val(tit->second);
    size_t fpos = 0;
    while (true) {
      const size_t bar = val.find('|', fpos);
      if (bar == std::string_view::npos) {
        fields.push_back(val.substr(fpos));
        break;
      }
      fields.push_back(val.substr(fpos, bar - fpos));
      fpos = bar + 1u;
    }
    if (fields.size() != 7u) {
      if (out_err)
        *out_err = "Malformed target field count in batch manifest: " + key;
      return false;
    }
    ConfigTarget t;
    if (!ParseTargetFromManifestFilename(fields[0], &t)) {
      if (out_err) {
        *out_err =
            "Disallowed target in batch manifest: " + std::string(fields[0]);
      }
      return false;
    }
    const ConfigTarget canon = CanonicalizeConfigTarget(t);
    if (!out->target_set.insert(canon).second) {
      if (out_err) {
        *out_err =
            "Duplicate target entry in batch manifest: " + std::string(fields[0]);
      }
      return false;
    }
    const std::string_view exist_flag = fields[1];
    const std::string_view orig_sha = fields[2];
    const std::string_view pub_sha = fields[3];
    const std::string_view pub_flag = fields[4];
    const std::string_view rb_flag = fields[5];
    const std::string_view rec_flag = fields[6];
    if (exist_flag == "ABSENT") {
      if (!orig_sha.empty()) {
        if (out_err)
          *out_err = "ABSENT target has non-empty original SHA: " + key;
        return false;
      }
    } else if (exist_flag == "PRESENT") {
      if (!IsLowerHexSha256(orig_sha)) {
        if (out_err)
          *out_err = "PRESENT target has invalid original SHA: " + key;
        return false;
      }
    } else {
      if (out_err)
        *out_err = "Invalid existence flag in batch manifest: " + key;
      return false;
    }
    if (pub_flag != "0" && pub_flag != "1") {
      if (out_err)
        *out_err = "Invalid published flag in batch manifest: " + key;
      return false;
    }
    if (rb_flag != "0" && rb_flag != "1") {
      if (out_err)
        *out_err = "Invalid rolled_back flag in batch manifest: " + key;
      return false;
    }
    if (rec_flag != "0" && rec_flag != "1") {
      if (out_err)
        *out_err = "Invalid recovery_required flag in batch manifest: " + key;
      return false;
    }
    if (!pub_sha.empty() && !IsLowerHexSha256(pub_sha)) {
      if (out_err)
        *out_err = "Invalid published SHA in batch manifest: " + key;
      return false;
    }
    if (pub_flag == "1" && pub_sha.empty()) {
      if (out_err)
        *out_err = "Published target missing published SHA: " + key;
      return false;
    }
    out->targets.push_back(canon);
  }

  for (const auto& [k, _] : kv) {
    if (k.rfind("target.", 0) == 0) {
      size_t idx = 0;
      if (!ParseStrictDecimalSize(std::string_view(k).substr(7u), &idx) ||
          idx >= target_count) {
        if (out_err)
          *out_err = "Unexpected extra target entry in batch manifest: " + k;
        return false;
      }
    }
  }
  return true;
}

std::vector<UnresolvedBatchInfo> DiscoverUnresolvedBatchTransactions(
    const fs::path& user_dir) {
  std::vector<UnresolvedBatchInfo> out;
  if (user_dir.empty() || !IsSafeDirectoryNoReparse(user_dir))
    return out;
  const fs::path root = user_dir / L".hare-settings";
  if (!IsSafeDirectoryNoReparse(root))
    return out;

  std::error_code ec;
  for (fs::directory_iterator it(root, ec), end; !ec && it != end;
       it.increment(ec)) {
    const fs::path tx_dir = it->path();
    if (!IsSafeDirectoryNoReparse(tx_dir))
      continue;
    const fs::path manifest_path = tx_dir / kBatchManifestName;
    if (!RegularFileExistsNoReparse(manifest_path))
      continue;

    UnresolvedBatchInfo info;
    info.transaction_dir = tx_dir;
    info.manifest_path = manifest_path;
    const std::string dir_batch_id = WideToUtf8(tx_dir.filename().wstring());
    info.batch_id = dir_batch_id;

    std::string bytes;
    const auto snap = ReadTargetFileSnapshot(manifest_path, &bytes, nullptr,
                                             kMaxBatchManifestBytes);
    if (snap.state != weasel::FileHashState::kPresent) {
      info.corrupt = true;
      info.diagnostic = "Unreadable or oversized batch manifest";
      out.push_back(std::move(info));
      continue;
    }

    ParsedBatchManifest parsed;
    std::string perr;
    if (!ParseBatchManifestStrict(bytes, dir_batch_id, &parsed, &perr)) {
      info.corrupt = true;
      info.diagnostic = perr;
      ComputeSha256HexString(bytes, &info.manifest_sha256);
      out.push_back(std::move(info));
      continue;
    }
    if (IsBatchOutcomeTerminal(parsed.outcome)) {
      continue;
    }
    info.batch_id = std::move(parsed.batch_id);
    info.phase = std::move(parsed.phase);
    info.outcome = std::move(parsed.outcome);
    info.diagnostic = std::move(parsed.diagnostic);
    info.expected_target_count = parsed.target_count;
    info.manifest_sha256 = std::move(parsed.raw_sha256);
    info.targets = std::move(parsed.targets);
    out.push_back(std::move(info));
  }
  return out;
}

bool MarkBatchTransactionReconciled(
    const fs::path& manifest_path,
    std::string* out_err,
    std::string_view expected_batch_id,
    size_t expected_target_count,
    const std::vector<ConfigTarget>& expected_targets,
    std::string_view expected_manifest_sha256) {
  if (manifest_path.empty() ||
      !IsSafeDirectoryNoReparse(manifest_path.parent_path())) {
    if (out_err)
      *out_err = "Batch manifest missing or unsafe";
    return false;
  }

  // R4-P1-04: Hold ONE exclusive handle across read -> strict verify ->
  // in-place rewrite/truncate/flush to eliminate the TOCTOU window.
  HandleGuard fh{::CreateFileW(
      manifest_path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
      nullptr)};
  if (fh.h == INVALID_HANDLE_VALUE || fh.h == nullptr) {
    if (out_err)
      *out_err = "Failed to open batch manifest exclusively";
    return false;
  }

  BY_HANDLE_FILE_INFORMATION bhfi{};
  if (!::GetFileInformationByHandle(fh.h, &bhfi)) {
    if (out_err)
      *out_err = "Failed to inspect batch manifest handle";
    return false;
  }
  if ((bhfi.dwFileAttributes &
       (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0 ||
      bhfi.nNumberOfLinks > 1u) {
    if (out_err)
      *out_err = "Batch manifest is not a safe unlinked regular file";
    return false;
  }
  const uint64_t file_size =
      (static_cast<uint64_t>(bhfi.nFileSizeHigh) << 32) | bhfi.nFileSizeLow;
  if (file_size == 0 || file_size > kMaxBatchManifestBytes) {
    if (out_err)
      *out_err = "Batch manifest is empty or oversized";
    return false;
  }

  std::string bytes;
  bytes.resize(static_cast<size_t>(file_size));
  size_t total_read = 0;
  while (total_read < bytes.size()) {
    const size_t rem = bytes.size() - total_read;
    const DWORD chunk =
        static_cast<DWORD>((std::min)(rem, static_cast<size_t>(65536u)));
    DWORD got = 0;
    if (!::ReadFile(fh.h, bytes.data() + total_read, chunk, &got, nullptr) ||
        got == 0) {
      if (out_err)
        *out_err = "Failed to read batch manifest";
      return false;
    }
    total_read += got;
  }

  const std::string dir_batch_id =
      WideToUtf8(manifest_path.parent_path().filename().wstring());
  ParsedBatchManifest parsed;
  if (!ParseBatchManifestStrict(bytes, dir_batch_id, &parsed, out_err)) {
    return false;
  }
  if (!expected_batch_id.empty() && parsed.batch_id != expected_batch_id) {
    if (out_err)
      *out_err = "Batch manifest identity mismatch";
    return false;
  }
  if (expected_target_count > 0 &&
      parsed.target_count != expected_target_count) {
    if (out_err)
      *out_err = "Batch manifest target_count invalid or mismatched";
    return false;
  }
  if (!expected_manifest_sha256.empty() &&
      parsed.raw_sha256 != expected_manifest_sha256) {
    if (out_err)
      *out_err = "Batch manifest SHA-256 changed before reconciliation";
    return false;
  }
  if (!expected_targets.empty()) {
    std::set<ConfigTarget> exp_set;
    for (const auto& t : expected_targets) {
      exp_set.insert(CanonicalizeConfigTarget(t));
    }
    if (exp_set != parsed.target_set) {
      if (out_err)
        *out_err = "Batch manifest target set mismatch";
      return false;
    }
  }

  const size_t pos = bytes.find("\noutcome=");
  const size_t eff_pos = (pos != std::string::npos)
                             ? (pos + 1u)
                             : (bytes.rfind("outcome=", 0) == 0 ? 0u
                                                                 : std::string::npos);
  if (eff_pos == std::string::npos) {
    if (out_err)
      *out_err = "Manifest missing outcome field";
    return false;
  }
  size_t eol_pos = bytes.find('\n', eff_pos);
  if (eol_pos == std::string::npos)
    eol_pos = bytes.size();
  const std::string rep =
      (eol_pos > eff_pos && bytes[eol_pos - 1] == '\r') ? "outcome=reconciled\r"
                                                        : "outcome=reconciled";
  bytes.replace(eff_pos, eol_pos - eff_pos, rep);
  if (bytes.size() > kMaxBatchManifestBytes) {
    if (out_err)
      *out_err = "Reconciled batch manifest exceeds size limit";
    return false;
  }

  LARGE_INTEGER zero{};
  if (!::SetFilePointerEx(fh.h, zero, nullptr, FILE_BEGIN)) {
    if (out_err)
      *out_err = "Failed to rewind batch manifest";
    return false;
  }
  size_t total_written = 0;
  while (total_written < bytes.size()) {
    const size_t rem = bytes.size() - total_written;
    const DWORD chunk =
        static_cast<DWORD>((std::min)(rem, static_cast<size_t>(65536u)));
    DWORD put = 0;
    if (!::WriteFile(fh.h, bytes.data() + total_written, chunk, &put,
                     nullptr) ||
        put == 0) {
      if (out_err)
        *out_err = "Failed to write reconciled batch manifest";
      return false;
    }
    total_written += put;
  }
  if (!::SetEndOfFile(fh.h) || !::FlushFileBuffers(fh.h)) {
    if (out_err)
      *out_err = "Failed to truncate or flush reconciled batch manifest";
    return false;
  }
  return true;
}

SettingsBatchResult ExecuteSettingsBatchTransaction(
    const SettingsBatchRequest& request,
    RimeApi* rime,
    const SettingsDeploymentHooks& hooks) {
  SettingsBatchResult result;
  result.phase = "validate";

  DirFileIdentity initial_user_dir_id;
  if (!IsSafeDirectoryNoReparse(request.user_dir) ||
      !QueryDirFinalPathAndIdNoReparse(request.user_dir, nullptr,
                                       &initial_user_dir_id) ||
      !initial_user_dir_id.valid) {
    result.code = ConfigTransactionCode::kValidationFailed;
    result.diagnostic = "Target user directory is missing or unsafe";
    return result;
  }
  if (hooks.check_user_dir_unchanged && !hooks.check_user_dir_unchanged()) {
    result.code = ConfigTransactionCode::kConflict;
    result.diagnostic = "Bound Hare user directory drifted externally";
    return result;
  }
  if (!rime) {
    result.code = ConfigTransactionCode::kDeployFailed;
    result.diagnostic = "RimeApi unavailable";
    return result;
  }
  if (!request.skip_unresolved_batch_check) {
    const auto unresolved = DiscoverUnresolvedBatchTransactions(request.user_dir);
    if (!unresolved.empty()) {
      result.code = ConfigTransactionCode::kRecoveryRequired;
      result.recovery_required = true;
      result.diagnostic =
          "Unresolved batch transaction exists; reconcile before writing";
      return result;
    }
  }

  // Deduplicate and order documents canonically by ConfigTarget.
  std::map<ConfigTarget, SettingsBatchDocument> ordered;
  for (const auto& doc : request.documents) {
    if (!IsAllowedConfigTarget(doc.target)) {
      result.code = ConfigTransactionCode::kValidationFailed;
      result.diagnostic = "Batch target is outside allowlist";
      return result;
    }
    const ConfigTarget canon = CanonicalizeConfigTarget(doc.target);
    if (ordered.count(canon) > 0) {
      result.code = ConfigTransactionCode::kValidationFailed;
      result.diagnostic =
          "Duplicate target in batch: " + ConfigTargetFilename(canon);
      return result;
    }
    if (doc.expected_snapshot.state == weasel::FileHashState::kReadError) {
      result.code = ConfigTransactionCode::kConflict;
      result.diagnostic =
          "Read error snapshot cannot authorize batch edit for " +
          ConfigTargetFilename(canon);
      return result;
    }
    // P2-01: Use canonical lowercase key ONLY for map/lock deduplication;
    // preserve caller's exact schema_id spelling (e.g. MySchema) for strict
    // membership checks, filenames, and deploy.
    SettingsBatchDocument copy = doc;
    if (copy.target.kind != ConfigTargetKind::kSchema) {
      copy.target.schema_id.clear();
    }
    ordered[canon] = std::move(copy);
  }
  if (ordered.size() > kMaxBatchManifestTargets) {
    result.code = ConfigTransactionCode::kValidationFailed;
    result.diagnostic = "Batch exceeds maximum supported target count";
    return result;
  }

  // Phase 1: Validate snapshots, drop byte-identical docs, parse all changed.
  struct WorkDoc {
    ConfigTarget target;
    std::string filename;
    std::wstring wname;
    fs::path target_path;
    weasel::FileHashSnapshot orig_snap;
    std::string orig_bytes;
    std::string orig_sha;
    bool existed_before = false;
    std::string proposed_bytes;
    std::string proposed_sha;
    weasel::FileHashSnapshot published_snap;
    fs::path stage_tmp;
    fs::path publish_swap;
    fs::path source_schema_path;
    bool published = false;
  };
  std::vector<WorkDoc> docs;
  for (auto& [canon, doc] : ordered) {
    const fs::path tp = ResolveConfigTargetPath(request.user_dir, canon);
    if (tp.empty()) {
      result.code = ConfigTransactionCode::kValidationFailed;
      result.diagnostic =
          "Failed to resolve target path: " + ConfigTargetFilename(canon);
      return result;
    }
    std::string cur_bytes;
    std::string cur_sha;
    const auto cur_snap = ReadTargetFileSnapshot(tp, &cur_bytes, &cur_sha);
    if (cur_snap.state == weasel::FileHashState::kReadError) {
      result.code = ConfigTransactionCode::kConflict;
      result.diagnostic = "Target unreadable: " + ConfigTargetFilename(canon);
      return result;
    }
    if (!FileHashSnapshotsEqual(doc.expected_snapshot, cur_snap) ||
        (!doc.expected_sha256.empty() && cur_sha != doc.expected_sha256)) {
      result.code = ConfigTransactionCode::kConflict;
      result.diagnostic =
          "Target changed externally since read: " + ConfigTargetFilename(canon);
      return result;
    }
    if (cur_snap.state == weasel::FileHashState::kPresent &&
        cur_bytes == doc.proposed_bytes) {
      continue;  // Drop byte-identical document.
    }
    const CustomYamlValidationResult val =
        ValidateCustomYaml(doc.proposed_bytes, canon.kind, rime);
    if (!val.ok) {
      result.code = (val.code == "unsupported_yaml")
                        ? ConfigTransactionCode::kUnsupportedYaml
                        : ConfigTransactionCode::kValidationFailed;
      result.diagnostic =
          ConfigTargetFilename(canon) + ": " + val.diagnostic;
      return result;
    }
    std::string prop_sha;
    if (!ComputeSha256HexString(doc.proposed_bytes, &prop_sha)) {
      result.code = ConfigTransactionCode::kValidationFailed;
      result.diagnostic = "Failed to hash proposed bytes";
      return result;
    }
    WorkDoc wd;
    wd.target = doc.target;
    wd.filename = ConfigTargetFilename(doc.target);
    wd.wname = AsciiToWide(wd.filename);
    wd.target_path = tp;
    wd.orig_snap = cur_snap;
    wd.orig_bytes = std::move(cur_bytes);
    wd.orig_sha = std::move(cur_sha);
    wd.existed_before = (cur_snap.state == weasel::FileHashState::kPresent);
    wd.proposed_bytes = std::move(doc.proposed_bytes);
    wd.proposed_sha = std::move(prop_sha);
    docs.push_back(std::move(wd));
  }

  if (docs.empty()) {
    result.code = ConfigTransactionCode::kUnchanged;
    return result;
  }

  // Compute deployment dependency closure.
  bool need_weasel = false;
  bool need_default = false;
  bool need_workspace_update = false;
  std::map<std::string, fs::path> schema_sources;
  std::vector<fs::path> all_build_paths;

  for (auto& wd : docs) {
    if (wd.target.kind == ConfigTargetKind::kWeasel) {
      need_weasel = true;
      all_build_paths.push_back(request.user_dir / L"build" / L"weasel.yaml");
    } else if (wd.target.kind == ConfigTargetKind::kDefault) {
      need_default = true;
      need_workspace_update = true;
      all_build_paths.push_back(request.user_dir / L"build" / L"default.yaml");
    } else if (wd.target.kind == ConfigTargetKind::kSchema) {
      if (!RIME_PROVIDED(rime, deploy_schema)) {
        result.code = ConfigTransactionCode::kDeployFailed;
        result.diagnostic = "rime->deploy_schema unavailable";
        return result;
      }
      if (!IsEnumeratedEnabledSchema(rime, wd.target.schema_id)) {
        result.code = ConfigTransactionCode::kValidationFailed;
        result.diagnostic =
            "Schema is not an enabled member: " + wd.target.schema_id;
        return result;
      }
      if (!LocateVerifiedSourceSchemaFile(request.user_dir, request.shared_dir,
                                          wd.target.schema_id,
                                          &wd.source_schema_path)) {
        result.code = ConfigTransactionCode::kDeployFailed;
        result.diagnostic =
            "Source schema file not found: " + wd.target.schema_id;
        return result;
      }
      schema_sources[wd.target.schema_id] = wd.source_schema_path;
      all_build_paths.push_back(
          request.user_dir / L"build" /
          (AsciiToWide(wd.target.schema_id) + L".schema.yaml"));
      const DependentSchemaGraph dep = FindTransitiveDependentEnabledSchemas(
          rime, request.user_dir, request.shared_dir, wd.target.schema_id);
      if (!dep.complete) {
        need_workspace_update = true;
      } else {
        for (const auto& [dep_id, dep_src] : dep.dependents) {
          schema_sources[dep_id] = dep_src;
          all_build_paths.push_back(
              request.user_dir / L"build" /
              (AsciiToWide(dep_id) + L".schema.yaml"));
        }
      }
    }
  }
  if (need_workspace_update) {
    const SymbolSchemaListResult all_enabled = ListSymbolSchemas(rime);
    if (all_enabled.ok) {
      for (const auto& item : all_enabled.schemas) {
        all_build_paths.push_back(
            request.user_dir / L"build" /
            (AsciiToWide(item.schema_id) + L".schema.yaml"));
      }
    }
  }

  // Preflight protected base-file collision policy.
  for (const auto& wd : docs) {
    std::string collision_detail;
    if (HasProtectedBaseFileCollision(request.user_dir, request.shared_dir,
                                      wd.target.kind, need_workspace_update,
                                      &collision_detail)) {
      result.code = ConfigTransactionCode::kBaseFileConflict;
      result.diagnostic = collision_detail;
      return result;
    }
  }

  // Phase 2: Generate CSPRNG batch ID and stage ALL documents before lock.
  result.phase = "stage";
  std::wstring tx_stamp;
  if (!GenerateUtcGuidStamp(request.faults.fail_guid_rng ||
                                hooks.faults.fail_guid_rng,
                            &tx_stamp)) {
    result.code = ConfigTransactionCode::kBackupFailed;
    result.phase = "backup";
    result.diagnostic = "Failed to generate CSPRNG batch transaction ID";
    return result;
  }
  result.batch_id = WideToUtf8(tx_stamp);
  const fs::path tx_dir = request.user_dir / L".hare-settings" / tx_stamp;
  const fs::path manifest_path = tx_dir / kBatchManifestName;

  auto cleanup_stage_files = [&]() {
    for (const auto& wd : docs) {
      if (!wd.published && !wd.stage_tmp.empty()) {
        RecycleBestEffort(wd.stage_tmp);
      }
    }
  };

  for (size_t i = 0; i < docs.size(); ++i) {
    auto& wd = docs[i];
    if (request.faults.fail_stage_at_index == static_cast<int>(i)) {
      cleanup_stage_files();
      result.code = ConfigTransactionCode::kDeployFailedRolledBack;
      result.diagnostic =
          "Injected staging failure at target " + wd.filename;
      return result;
    }
    wd.stage_tmp =
        request.user_dir / (L".hare-hk." + wd.wname + L".tmp." + tx_stamp);
    wd.publish_swap =
        request.user_dir / (L".hare-hk." + wd.wname + L".swap." + tx_stamp);
    std::string stage_err;
    if (!WriteAndFlushFile(wd.stage_tmp, wd.proposed_bytes.data(),
                           wd.proposed_bytes.size(), &stage_err)) {
      cleanup_stage_files();
      result.code = ConfigTransactionCode::kDeployFailedRolledBack;
      result.diagnostic =
          "Failed to stage " + wd.filename + ": " + stage_err;
      return result;
    }
    std::string staged_sha;
    const auto staged_snap =
        ReadTargetFileSnapshot(wd.stage_tmp, nullptr, &staged_sha);
    if (staged_snap.state != weasel::FileHashState::kPresent ||
        staged_sha != wd.proposed_sha) {
      cleanup_stage_files();
      result.code = ConfigTransactionCode::kDeployFailedRolledBack;
      result.diagnostic = "Staged file hash mismatch for " + wd.filename;
      return result;
    }
  }

  // Phase 3: Acquire ONE ImportMaintenanceGuard.
  result.phase = "maintenance";
  ImportMaintenanceGuard maint(hooks.maintenance);
  const MaintenanceAcquireStatus maint_status = maint.Acquire();
  if (maint_status == MaintenanceAcquireStatus::kBusy) {
    cleanup_stage_files();
    result.code = ConfigTransactionCode::kBusy;
    result.diagnostic = "Another deployment owns maintenance";
    return result;
  }
  if (maint_status == MaintenanceAcquireStatus::kServerUnreachable) {
    cleanup_stage_files();
    result.code = ConfigTransactionCode::kMaintenanceFailed;
    result.diagnostic = "HareServer is running but unreachable";
    return result;
  }

  auto release_maint_on_error = [&]() {
    if (request.faults.fail_end_maintenance || !maint.Release()) {
      result.reload_failed = true;
      if (!result.diagnostic.empty())
        result.diagnostic += "; ";
      result.diagnostic += "HareServer EndMaintenance failed";
    }
  };

  auto verify_in_lock = [&](const std::vector<ConfigTarget>& already_published,
                            bool* out_is_base_conflict,
                            std::string* out_err) -> bool {
    if (out_is_base_conflict)
      *out_is_base_conflict = false;
    DirFileIdentity locked_id;
    if (!IsSafeDirectoryNoReparse(request.user_dir) ||
        !QueryDirFinalPathAndIdNoReparse(request.user_dir, nullptr,
                                         &locked_id) ||
        !(locked_id == initial_user_dir_id)) {
      if (out_err)
        *out_err = "Bound user directory identity drifted inside batch lock";
      return false;
    }
    if (hooks.check_user_dir_unchanged && !hooks.check_user_dir_unchanged()) {
      if (out_err)
        *out_err = "Bound user directory drifted before batch publish";
      return false;
    }
    // P1-08: Re-check protected base-file collision policy inside the lock.
    for (const auto& wd : docs) {
      std::string collision_detail;
      if (HasProtectedBaseFileCollision(request.user_dir, request.shared_dir,
                                        wd.target.kind, need_workspace_update,
                                        &collision_detail)) {
        if (out_is_base_conflict)
          *out_is_base_conflict = true;
        if (out_err)
          *out_err = collision_detail;
        return false;
      }
      if (wd.target.kind == ConfigTargetKind::kSchema) {
        if (!IsEnumeratedEnabledSchema(rime, wd.target.schema_id)) {
          if (out_err)
            *out_err = "Schema no longer enabled: " + wd.target.schema_id;
          return false;
        }
        fs::path locked_src;
        if (!LocateVerifiedSourceSchemaFile(request.user_dir, request.shared_dir,
                                            wd.target.schema_id, &locked_src) ||
            locked_src != wd.source_schema_path) {
          if (out_err)
            *out_err = "Source schema changed inside lock: " + wd.target.schema_id;
          return false;
        }
      }
      // P1-08: Verify every already-published sibling still matches proposed
      // SHA-256, and every not-yet-published target still matches original SHA.
      std::string live_sha;
      const auto live_snap =
          ReadTargetFileSnapshot(wd.target_path, nullptr, &live_sha);
      if (wd.published) {
        if (live_snap.state != weasel::FileHashState::kPresent ||
            !FileHashSnapshotsEqual(live_snap, wd.published_snap) ||
            live_sha != wd.proposed_sha) {
          if (out_err) {
            *out_err = "Published sibling modified externally inside lock: " +
                       wd.filename;
          }
          return false;
        }
      } else {
        if (!FileHashSnapshotsEqual(live_snap, wd.orig_snap) ||
            live_sha != wd.orig_sha) {
          if (out_err) {
            *out_err = "Unpublished target modified externally inside lock: " +
                       wd.filename;
          }
          return false;
        }
      }
    }
    if (request.pre_publish_verify) {
      std::string pre_err;
      if (!request.pre_publish_verify(already_published, &pre_err)) {
        if (out_err)
          *out_err = pre_err.empty() ? "Batch pre-publish verification failed"
                                     : pre_err;
        return false;
      }
    }
    return true;
  };

  // Recheck directory identity and ALL target snapshots inside lock.
  {
    std::string lock_err;
    bool is_base = false;
    if (!verify_in_lock({}, &is_base, &lock_err)) {
      cleanup_stage_files();
      result.code = is_base ? ConfigTransactionCode::kBaseFileConflict
                            : ConfigTransactionCode::kConflict;
      result.diagnostic = lock_err;
      release_maint_on_error();
      return result;
    }
  }
  for (const auto& wd : docs) {
    std::string recheck_sha;
    const auto recheck_snap =
        ReadTargetFileSnapshot(wd.target_path, nullptr, &recheck_sha);
    if (!FileHashSnapshotsEqual(recheck_snap, wd.orig_snap) ||
        recheck_sha != wd.orig_sha) {
      cleanup_stage_files();
      result.code = ConfigTransactionCode::kConflict;
      result.diagnostic =
          "Target changed before batch backup: " + wd.filename;
      release_maint_on_error();
      return result;
    }
  }

  // Phase 4: Back up EVERY existing target and write batch manifest.
  result.phase = "backup";
  if (request.faults.fail_backup_create || hooks.faults.fail_backup_create) {
    cleanup_stage_files();
    result.code = ConfigTransactionCode::kBackupFailed;
    result.diagnostic = "Injected batch backup creation failure";
    release_maint_on_error();
    return result;
  }
  {
    fs::path verified_tx_dir;
    std::string dir_err;
    if (!EnsureSafeBackupDirs(request.user_dir, tx_stamp,
                              hooks.configured_sync_dir, &verified_tx_dir,
                              &dir_err)) {
      cleanup_stage_files();
      result.code = ConfigTransactionCode::kBackupFailed;
      result.diagnostic =
          dir_err.empty() ? "Failed to create verified batch backup directory"
                          : dir_err;
      release_maint_on_error();
      return result;
    }
  }
  result.transaction_dir = tx_dir;
  result.manifest_path = manifest_path;
  result.target_results.resize(docs.size());

  for (size_t i = 0; i < docs.size(); ++i) {
    auto& wd = docs[i];
    auto& tr = result.target_results[i];
    tr.target = wd.target;
    tr.original_snapshot = wd.orig_snap;
    tr.original_sha256 = wd.orig_sha;
    tr.existed_before = wd.existed_before;
    tr.published_sha256 = wd.proposed_sha;
    if (wd.existed_before) {
      const fs::path bak = tx_dir / wd.wname;
      std::string bak_err;
      if (!WriteAndFlushFile(bak, wd.orig_bytes.data(), wd.orig_bytes.size(),
                             &bak_err)) {
        cleanup_stage_files();
        result.code = ConfigTransactionCode::kBackupFailed;
        result.diagnostic =
            "Failed to write backup for " + wd.filename + ": " + bak_err;
        release_maint_on_error();
        return result;
      }
      std::string verified_bak_sha;
      const auto bak_snap =
          ReadTargetFileSnapshot(bak, nullptr, &verified_bak_sha);
      if (bak_snap.state != weasel::FileHashState::kPresent ||
          verified_bak_sha != wd.orig_sha) {
        cleanup_stage_files();
        result.code = ConfigTransactionCode::kBackupFailed;
        result.diagnostic = "Backup SHA-256 mismatch for " + wd.filename;
        release_maint_on_error();
        return result;
      }
      tr.backup_file = bak;
    }
  }
  if (!WriteBatchManifest(manifest_path, result.batch_id, "backup_ready",
                          "in_progress", result.target_results, "")) {
    cleanup_stage_files();
    result.code = ConfigTransactionCode::kBackupFailed;
    result.diagnostic = "Failed to write durable batch manifest";
    release_maint_on_error();
    return result;
  }

  // Helper: reverse-order checked rollback of all already-published targets.
  auto rollback_published = [&](const std::string& trigger_err) {
    result.phase = "rollback";
    bool any_rb_failure = false;
    std::string combined_err = trigger_err;

    for (size_t rev = docs.size(); rev > 0; --rev) {
      const size_t i = rev - 1u;
      auto& wd = docs[i];
      auto& tr = result.target_results[i];
      if (!wd.published)
        continue;

      if (request.faults.fail_rollback_at_index == static_cast<int>(i)) {
        any_rb_failure = true;
        tr.recovery_required = true;
        tr.diagnostic = "Injected rollback failure";
        result.recovery_records.push_back(SettingsBatchRecoveryRecord{
            wd.target, tr.backup_file.empty() ? tx_dir : tr.backup_file,
            tr.diagnostic});
        combined_err += "; rollback failed for " + wd.filename;
        continue;
      }

      if (!wd.existed_before) {
        if (request.faults.during_rollback_mtime_wait)
          request.faults.during_rollback_mtime_wait(i);
        if (request.faults.before_rollback_lock)
          request.faults.before_rollback_lock(i);
        const fs::path relocate = tx_dir / (L"rolled-back-" + wd.wname);
        bool rb_conflict = false;
        std::string rb_err;
        if (!RollbackAbsentRelocateChecked(wd.target_path, relocate,
                                           wd.published_snap.hash,
                                           wd.proposed_sha, &rb_conflict,
                                           &rb_err) ||
            ReadTargetFileSnapshot(wd.target_path).state !=
                weasel::FileHashState::kAbsent) {
          any_rb_failure = true;
          tr.recovery_required = true;
          tr.diagnostic =
              rb_err.empty() ? "Failed to roll back newly created file" : rb_err;
          result.recovery_records.push_back(
              SettingsBatchRecoveryRecord{wd.target, tx_dir, tr.diagnostic});
          combined_err += "; " + wd.filename + ": " + tr.diagnostic;
          continue;
        }
        tr.rolled_back = true;
      } else {
        const fs::path restore_tmp =
            request.user_dir /
            (L".hare-hk." + wd.wname + L".restore." + tx_stamp);
        const fs::path rb_swap =
            request.user_dir /
            (L".hare-hk." + wd.wname + L".rb-swap." + tx_stamp);
        std::string rest_err;
        if (!WriteAndFlushFile(restore_tmp, wd.orig_bytes.data(),
                               wd.orig_bytes.size(), &rest_err)) {
          RecycleBestEffort(restore_tmp);
          any_rb_failure = true;
          tr.recovery_required = true;
          tr.diagnostic = "Failed to stage restore bytes: " + rest_err;
          result.recovery_records.push_back(SettingsBatchRecoveryRecord{
              wd.target, tr.backup_file, tr.diagnostic});
          combined_err += "; " + wd.filename + ": " + tr.diagnostic;
          continue;
        }
        EnsureNewerIntegerSecondThan(
            restore_tmp, all_build_paths,
            request.faults.during_rollback_mtime_wait
                ? std::function<void()>([&]() {
                    request.faults.during_rollback_mtime_wait(i);
                  })
                : std::function<void()>{});
        if (request.faults.before_rollback_lock)
          request.faults.before_rollback_lock(i);

        std::string rb_err;
        const LockedPublishStatus rb_res = PublishStagedFileChecked(
            restore_tmp, wd.orig_sha, wd.target_path, wd.published_snap,
            wd.proposed_sha, rb_swap, {}, &rb_err);
        if (rb_res != LockedPublishStatus::kOk) {
          RecycleBestEffort(restore_tmp);
          any_rb_failure = true;
          tr.recovery_required = true;
          tr.diagnostic = rb_err;
          result.recovery_records.push_back(SettingsBatchRecoveryRecord{
              wd.target, tr.backup_file, tr.diagnostic});
          combined_err += "; " + wd.filename + ": " + tr.diagnostic;
          continue;
        }
        tr.rolled_back = true;
      }
    }

    // Combined rollback redeploy + verification.
    result.phase = "rollback_deploy";
    bool rb_deploy_ok = false;
    std::string rb_deploy_err;
    if (request.faults.fail_rollback_redeploy) {
      rb_deploy_err = "Injected rollback redeploy failure";
    } else if (!any_rb_failure) {
      for (int attempt = 0; attempt < 2; ++attempt) {
        if (attempt > 0) {
          for (const auto& wd : docs) {
            if (wd.published && wd.existed_before) {
              EnsureNewerIntegerSecondThan(wd.target_path, all_build_paths);
            }
          }
        }
        rb_deploy_err.clear();
        if (RunBatchDeployOnce(rime, request.user_dir, request.shared_dir,
                               need_weasel, need_default, need_workspace_update,
                               schema_sources, &rb_deploy_err)) {
          if (request.faults.after_rollback_deploy_before_verify) {
            request.faults.after_rollback_deploy_before_verify();
          }
          if (!request.verify_rollback ||
              request.verify_rollback(rime, &rb_deploy_err)) {
            rb_deploy_ok = true;
            break;
          }
        }
      }
    }

    if (any_rb_failure || !rb_deploy_ok) {
      result.code = ConfigTransactionCode::kRecoveryRequired;
      result.recovery_required = true;
      if (!rb_deploy_err.empty())
        combined_err += "; rollback redeploy failed: " + rb_deploy_err;
      // If rollback redeploy failed, lock ALL published targets whose effective
      // runtime state is uncertain.
      if (!rb_deploy_ok) {
        for (size_t i = 0; i < docs.size(); ++i) {
          if (docs[i].published && !result.target_results[i].recovery_required) {
            result.target_results[i].recovery_required = true;
            result.recovery_records.push_back(SettingsBatchRecoveryRecord{
                docs[i].target,
                result.target_results[i].backup_file.empty()
                    ? tx_dir
                    : result.target_results[i].backup_file,
                rb_deploy_err});
          }
        }
      }
      result.diagnostic = combined_err;
      WriteBatchManifest(manifest_path, result.batch_id, result.phase,
                         "recovery_required", result.target_results,
                         result.diagnostic);
      ReadTargetFileSnapshot(manifest_path, nullptr, &result.manifest_sha256,
                             kMaxBatchManifestBytes);
      return;
    }

    result.rolled_back = true;
    result.code = ConfigTransactionCode::kDeployFailedRolledBack;
    result.diagnostic = combined_err + "; batch rolled back cleanly";
    result.all_final_snapshots_match_published = false;
    WriteBatchManifest(manifest_path, result.batch_id, result.phase,
                       "rolled_back", result.target_results, result.diagnostic);
  };

  auto verify_post_rollback_snapshots = [&]() {
    if (!result.rolled_back)
      return;
    if (request.faults.after_rollback_release) {
      request.faults.after_rollback_release();
    }
    result.all_final_snapshots_match_original = true;
    for (size_t i = 0; i < docs.size(); ++i) {
      auto& wd = docs[i];
      auto& tr = result.target_results[i];
      tr.final_snapshot =
          ReadTargetFileSnapshot(wd.target_path, nullptr, &tr.final_sha256);
      tr.final_snapshot_matches_published = false;
      if (!wd.existed_before) {
        tr.final_snapshot_matches_original =
            (tr.final_snapshot.state == weasel::FileHashState::kAbsent);
      } else {
        tr.final_snapshot_matches_original =
            (tr.final_snapshot.state == weasel::FileHashState::kPresent &&
             FileHashSnapshotsEqual(tr.final_snapshot, wd.orig_snap) &&
             tr.final_sha256 == wd.orig_sha);
      }
      if (!tr.final_snapshot_matches_original) {
        result.all_final_snapshots_match_original = false;
      }
    }
    if (!result.all_final_snapshots_match_original) {
      result.diagnostic +=
          "; external modification detected after rollback release";
    }
  };

  // Phase 5: Publish sequentially in deterministic ConfigTarget order.
  result.phase = "publish";
  WriteBatchManifest(manifest_path, result.batch_id, "publishing",
                     "in_progress", result.target_results, "");
  std::vector<ConfigTarget> already_published;
  for (size_t i = 0; i < docs.size(); ++i) {
    auto& wd = docs[i];
    auto& tr = result.target_results[i];

    EnsureNewerIntegerSecondThan(
        wd.stage_tmp, all_build_paths,
        request.faults.during_publish_mtime_wait
            ? std::function<void()>([&]() {
                request.faults.during_publish_mtime_wait(i);
              })
            : std::function<void()>{});
    if (request.faults.before_publish_lock)
      request.faults.before_publish_lock(i);

    std::string pre_err;
    bool is_base = false;
    if (!verify_in_lock(already_published, &is_base, &pre_err)) {
      cleanup_stage_files();
      if (already_published.empty()) {
        result.code = is_base ? ConfigTransactionCode::kBaseFileConflict
                              : ConfigTransactionCode::kConflict;
        result.diagnostic = pre_err;
        WriteBatchManifest(manifest_path, result.batch_id, "publish",
                           "aborted_pre_publish", result.target_results,
                           result.diagnostic);
      } else {
        rollback_published(pre_err);
      }
      release_maint_on_error();
      verify_post_rollback_snapshots();
      return result;
    }

    if (request.faults.fail_publish_at_index == static_cast<int>(i)) {
      cleanup_stage_files();
      if (already_published.empty()) {
        result.code = ConfigTransactionCode::kDeployFailedRolledBack;
        result.diagnostic = "Injected publish failure at " + wd.filename;
        WriteBatchManifest(manifest_path, result.batch_id, "publish",
                           "aborted_pre_publish", result.target_results,
                           result.diagnostic);
      } else {
        rollback_published("Injected publish failure at " + wd.filename);
      }
      release_maint_on_error();
      verify_post_rollback_snapshots();
      return result;
    }

    std::function<void()> after_ro;
    if (request.faults.after_publish_rename_out) {
      after_ro = [&]() { request.faults.after_publish_rename_out(i); };
    }
    std::string pub_err;
    const LockedPublishStatus pub_res = PublishStagedFileChecked(
        wd.stage_tmp, wd.proposed_sha, wd.target_path, wd.orig_snap,
        wd.orig_sha, wd.publish_swap, after_ro, &pub_err);
    if (pub_res != LockedPublishStatus::kOk) {
      cleanup_stage_files();
      if (pub_res == LockedPublishStatus::kRecoveryRequired) {
        tr.recovery_required = true;
        tr.diagnostic = pub_err;
        result.recovery_records.push_back(SettingsBatchRecoveryRecord{
            wd.target, tr.backup_file.empty() ? wd.publish_swap : tr.backup_file,
            pub_err});
        // Roll back previously published siblings where safe, then lock all.
        if (!already_published.empty()) {
          rollback_published(pub_err);
        }
        result.code = ConfigTransactionCode::kRecoveryRequired;
        result.recovery_required = true;
        result.diagnostic = pub_err;
        WriteBatchManifest(manifest_path, result.batch_id, "publish",
                           "recovery_required", result.target_results,
                           result.diagnostic);
        ReadTargetFileSnapshot(manifest_path, nullptr, &result.manifest_sha256,
                               kMaxBatchManifestBytes);
      } else if (already_published.empty()) {
        result.code = (pub_res == LockedPublishStatus::kConflict)
                          ? ConfigTransactionCode::kConflict
                          : ConfigTransactionCode::kDeployFailedRolledBack;
        result.diagnostic = pub_err;
        WriteBatchManifest(manifest_path, result.batch_id, "publish",
                           "aborted_pre_publish", result.target_results,
                           result.diagnostic);
      } else {
        rollback_published(pub_err);
      }
      release_maint_on_error();
      verify_post_rollback_snapshots();
      return result;
    }

    wd.published = true;
    wd.published_snap.state = weasel::FileHashState::kPresent;
    wd.published_snap.hash = weasel::ComputeContentHash64(wd.proposed_bytes);
    tr.published = true;
    tr.published_snapshot = wd.published_snap;
    already_published.push_back(wd.target);
    WriteBatchManifest(manifest_path, result.batch_id, "publishing",
                       "in_progress", result.target_results, "");
  }

  // Phase 6–7: ONE combined deployment pass + readback verification (1 retry).
  result.phase = "deploy";
  std::string deploy_err;
  bool deploy_ok = false;
  for (int attempt = 0; attempt < 2; ++attempt) {
    if (attempt > 0) {
      for (const auto& wd : docs) {
        EnsureNewerIntegerSecondThan(wd.target_path, all_build_paths);
      }
    }
    deploy_err.clear();
    if (request.faults.fail_deploy) {
      deploy_err = "Injected batch deployment failure";
      break;
    }
    if (!RunBatchDeployOnce(rime, request.user_dir, request.shared_dir,
                            need_weasel, need_default, need_workspace_update,
                            schema_sources, &deploy_err)) {
      break;
    }
    if (request.faults.after_deploy_before_verify) {
      request.faults.after_deploy_before_verify();
    }
    result.phase = "verify";
    if (!request.verify_deployed ||
        request.verify_deployed(rime, &deploy_err)) {
      deploy_ok = true;
      break;
    }
  }

  // Phase 8: Conditional reverse rollback on deploy/verify failure.
  if (!deploy_ok) {
    rollback_published(deploy_err);
    release_maint_on_error();
    verify_post_rollback_snapshots();
    return result;
  }

  // Phase 9: Release mutex before EndMaintenance, then verify final on-disk
  // snapshots match what Hare just published.
  result.phase = "resume";
  result.reload_pending = maint.IsReloadPending();
  const bool release_ok =
      !request.faults.fail_end_maintenance && maint.Release();
  if (request.faults.after_maintenance_release) {
    request.faults.after_maintenance_release();
  }

  result.all_final_snapshots_match_published = true;
  for (size_t i = 0; i < docs.size(); ++i) {
    auto& wd = docs[i];
    auto& tr = result.target_results[i];
    tr.final_snapshot =
        ReadTargetFileSnapshot(wd.target_path, nullptr, &tr.final_sha256);
    tr.final_snapshot_matches_published =
        (tr.final_snapshot.state == weasel::FileHashState::kPresent &&
         FileHashSnapshotsEqual(tr.final_snapshot, wd.published_snap) &&
         tr.final_sha256 == wd.proposed_sha);
    if (!tr.final_snapshot_matches_published) {
      result.all_final_snapshots_match_published = false;
    }
  }

  if (!release_ok) {
    result.code = ConfigTransactionCode::kReloadFailed;
    result.reload_failed = true;
    result.diagnostic =
        "Batch verified on disk, but HareServer EndMaintenance failed";
  } else {
    result.code = result.reload_pending
                      ? ConfigTransactionCode::kSavedPendingReload
                      : ConfigTransactionCode::kOk;
  }
  if (!result.all_final_snapshots_match_published) {
    if (!result.diagnostic.empty())
      result.diagnostic += "; ";
    result.diagnostic +=
        "One or more targets were modified externally after publish";
  }
  WriteBatchManifest(manifest_path, result.batch_id, "done", "completed",
                     result.target_results, result.diagnostic);
  return result;
}

}  // namespace hare
