// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "ImportFileTransaction.h"

#include "CloudCrypto.h"
#include "UserDictionarySnapshot.h"

#include <HareUserDirectory.h>
#include <bcrypt.h>
#include <shellapi.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <utility>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "shell32.lib")

namespace fs = std::filesystem;

namespace hare {

namespace {

constexpr size_t kCopyChunkBytes = 64u * 1024u;
constexpr const wchar_t* kImportWorkBaseName = L".hare-import";

struct HandleCloser {
  HANDLE h = INVALID_HANDLE_VALUE;
  ~HandleCloser() {
    if (h != INVALID_HANDLE_VALUE && h != nullptr)
      ::CloseHandle(h);
  }
  HandleCloser() = default;
  explicit HandleCloser(HANDLE handle) : h(handle) {}
  HandleCloser(const HandleCloser&) = delete;
  HandleCloser& operator=(const HandleCloser&) = delete;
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

std::wstring FormatUtcTimestampAndGuid() {
  SYSTEMTIME st = {};
  ::GetSystemTime(&st);
  wchar_t ts[32] = {};
  std::swprintf(ts, _countof(ts), L"%04u%02u%02uT%02u%02u%02uZ", st.wYear,
                st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  const std::string tok = GenerateImportTokenHex(8);
  std::wstring wtok(tok.begin(), tok.end());
  return std::wstring(ts) + L"-" + (wtok.empty() ? L"0000000000000000" : wtok);
}

bool EnsureDirectoryChainSafeAndCreate(const fs::path& root,
                                       const std::wstring& relative_file_path,
                                       std::string* out_error) {
  if (!IsSafeRelativeImportPath(relative_file_path)) {
    if (out_error)
      *out_error = "unsafe_relative_path";
    return false;
  }
  fs::path cur = root;
  size_t pos = 0;
  for (;;) {
    const size_t sep = relative_file_path.find_first_of(L"\\/", pos);
    if (sep == std::wstring::npos)
      break;
    cur /= relative_file_path.substr(pos, sep - pos);
    const DWORD attrs = ::GetFileAttributesW(cur.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
      if (!::CreateDirectoryW(cur.c_str(), nullptr)) {
        const DWORD err = ::GetLastError();
        if (err != ERROR_ALREADY_EXISTS) {
          if (out_error)
            *out_error = "create_dir_failed";
          return false;
        }
      }
      const DWORD created_attrs = ::GetFileAttributesW(cur.c_str());
      if (created_attrs == INVALID_FILE_ATTRIBUTES ||
          (created_attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
          (created_attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        if (out_error)
          *out_error = "unsafe_created_dir";
        return false;
      }
    } else if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
               (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
      if (out_error)
        *out_error = "unsafe_existing_dir";
      return false;
    }
    pos = sep + 1;
  }
  return true;
}

bool QueryHandleIdentity(HANDLE h, FileIdentity* out_id) {
  if (!out_id)
    return false;
  BY_HANDLE_FILE_INFORMATION fi = {};
  if (!::GetFileInformationByHandle(h, &fi))
    return false;
  out_id->volume_serial = fi.dwVolumeSerialNumber;
  out_id->index_high = fi.nFileIndexHigh;
  out_id->index_low = fi.nFileIndexLow;
  out_id->valid = true;
  return true;
}

bool OpenSafeNoFollowFileWithShare(const fs::path& path,
                                   DWORD access,
                                   DWORD share_mode,
                                   HANDLE* out_handle,
                                   FileIdentity* out_id = nullptr,
                                   DWORD* out_win32_error = nullptr) {
  if (out_handle)
    *out_handle = INVALID_HANDLE_VALUE;
  if (out_id)
    *out_id = {};
  if (out_win32_error)
    *out_win32_error = ERROR_SUCCESS;

  HANDLE h = ::CreateFileW(path.c_str(), access, share_mode, nullptr,
                           OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT,
                           nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    if (out_win32_error)
      *out_win32_error = ::GetLastError();
    return false;
  }
  if (::GetFileType(h) != FILE_TYPE_DISK) {
    ::CloseHandle(h);
    if (out_win32_error)
      *out_win32_error = ERROR_INVALID_HANDLE;
    return false;
  }
  BY_HANDLE_FILE_INFORMATION fi = {};
  if (!::GetFileInformationByHandle(h, &fi)) {
    const DWORD err = ::GetLastError();
    ::CloseHandle(h);
    if (out_win32_error)
      *out_win32_error = err;
    return false;
  }
  if ((fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
      (fi.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
      fi.nNumberOfLinks > 1u) {
    ::CloseHandle(h);
    if (out_win32_error)
      *out_win32_error = ERROR_ACCESS_DENIED;
    return false;
  }
  if (out_id) {
    out_id->volume_serial = fi.dwVolumeSerialNumber;
    out_id->index_high = fi.nFileIndexHigh;
    out_id->index_low = fi.nFileIndexLow;
    out_id->valid = true;
  }
  if (out_handle)
    *out_handle = h;
  else
    ::CloseHandle(h);
  return true;
}

// Atomically renames an already-verified open file handle (opened with DELETE)
// to `dst_path`. When `replace_existing` is true, uses POSIX-semantics
// FileRenameInfoEx so an existing target handle opened with
// FILE_SHARE_READ | FILE_SHARE_DELETE (denying FILE_SHARE_WRITE) can stay
// locked right up to kernel replacement with zero TOCTOU window.
bool AtomicRenameByHandle(HANDLE src_handle,
                          const fs::path& dst_path,
                          bool replace_existing) {
  const std::wstring dst_w = dst_path.wstring();
  if (dst_w.empty())
    return false;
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
    return false;
  }
  // Fallback for filesystems without FileRenameInfoEx support.
  info->Flags = 0;
  info->ReplaceIfExists = replace_existing ? TRUE : FALSE;
  return ::SetFileInformationByHandle(src_handle, FileRenameInfo, info,
                                      static_cast<DWORD>(buf.size())) != FALSE;
}

bool StreamCopyAndHash(HANDLE src_handle,
                       const fs::path& dst_path,
                       uint64_t max_bytes,
                       const std::atomic<bool>* cancel,
                       std::array<uint8_t, 32>* out_sha256,
                       uint64_t* out_bytes,
                       bool* out_cancelled,
                       FileIdentity* out_dst_identity = nullptr) {
  if (out_cancelled)
    *out_cancelled = false;
  if (out_dst_identity)
    *out_dst_identity = {};
  if (!out_sha256 || !out_bytes)
    return false;
  out_sha256->fill(0);
  *out_bytes = 0;

  LARGE_INTEGER zero = {};
  if (!::SetFilePointerEx(src_handle, zero, nullptr, FILE_BEGIN))
    return false;

  HandleCloser dst(::CreateFileW(dst_path.c_str(), GENERIC_WRITE | GENERIC_READ,
                                 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL,
                                 nullptr));
  if (dst.h == INVALID_HANDLE_VALUE)
    return false;

  BCRYPT_ALG_HANDLE alg = nullptr;
  if (!BCRYPT_SUCCESS(::BCryptOpenAlgorithmProvider(
          &alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) {
    return false;
  }
  struct AlgCloser {
    BCRYPT_ALG_HANDLE h;
    ~AlgCloser() {
      if (h)
        ::BCryptCloseAlgorithmProvider(h, 0);
    }
  } alg_guard{alg};

  DWORD obj_size = 0;
  DWORD cb = 0;
  if (!BCRYPT_SUCCESS(::BCryptGetProperty(
          alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_size),
          sizeof(obj_size), &cb, 0))) {
    return false;
  }
  std::vector<uint8_t> hash_obj(obj_size);
  BCRYPT_HASH_HANDLE hash = nullptr;
  if (!BCRYPT_SUCCESS(::BCryptCreateHash(
          alg, &hash, hash_obj.data(), static_cast<ULONG>(hash_obj.size()),
          nullptr, 0, 0))) {
    return false;
  }
  struct HashCloser {
    BCRYPT_HASH_HANDLE h;
    ~HashCloser() {
      if (h)
        ::BCryptDestroyHash(h);
    }
  } hash_guard{hash};

  std::vector<uint8_t> buf(kCopyChunkBytes);
  uint64_t total = 0;
  for (;;) {
    if (cancel && cancel->load(std::memory_order_acquire)) {
      if (out_cancelled)
        *out_cancelled = true;
      return false;
    }
    DWORD got = 0;
    if (!::ReadFile(src_handle, buf.data(), static_cast<DWORD>(buf.size()),
                    &got, nullptr)) {
      return false;
    }
    if (got == 0)
      break;
    if (total > max_bytes || static_cast<uint64_t>(got) > max_bytes - total)
      return false;
    if (!BCRYPT_SUCCESS(::BCryptHashData(hash, buf.data(), got, 0)))
      return false;

    DWORD written_total = 0;
    while (written_total < got) {
      DWORD written = 0;
      if (!::WriteFile(dst.h, buf.data() + written_total, got - written_total,
                       &written, nullptr) ||
          written == 0) {
        return false;
      }
      written_total += written;
    }
    total += got;
  }

  if (!::FlushFileBuffers(dst.h))
    return false;
  if (out_dst_identity && !QueryHandleIdentity(dst.h, out_dst_identity))
    return false;
  if (!BCRYPT_SUCCESS(::BCryptFinishHash(
          hash, out_sha256->data(), static_cast<ULONG>(out_sha256->size()),
          0))) {
    return false;
  }
  *out_bytes = total;
  return true;
}

// Resolves a directory (or its nearest existing verified local ancestor plus
// remaining lexical components) so overlap checks work even across junctions,
// subst drives, or not-yet-created sync_dir paths (M7).
bool ResolveDirOrVerifiedAncestor(const fs::path& input_path,
                                  fs::path* out_canonical_path,
                                  FileIdentity* out_existing_id,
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
      if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
          (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return false;
      }
      std::wstring final_p;
      FileIdentity id;
      bool is_rep = false;
      bool is_loc = false;
      if (!QueryDirectoryFinalPathAndId(probe, &final_p, &id, &is_rep,
                                        &is_loc) ||
          is_rep || !is_loc || !id.valid) {
        return false;
      }
      fs::path rebuilt(final_p);
      for (auto it = tail.rbegin(); it != tail.rend(); ++it) {
        rebuilt /= *it;
      }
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
    if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
      return false;
    }
    const fs::path parent = probe.parent_path();
    if (parent.empty() || parent == probe)
      return false;
    const std::wstring leaf = probe.filename().wstring();
    if (!leaf.empty() && leaf != L".")
      tail.push_back(leaf);
    probe = parent;
  }
}

bool VerifySeparatedFromSyncDir(const fs::path& import_base,
                                const fs::path& configured_sync_dir) {
  if (configured_sync_dir.empty())
    return true;
  if (PathsOverlapOrdinal(import_base, configured_sync_dir))
    return false;

  fs::path canon_import;
  FileIdentity import_id;
  bool import_exists = false;
  if (!ResolveDirOrVerifiedAncestor(import_base, &canon_import, &import_id,
                                    &import_exists)) {
    return false;
  }
  fs::path canon_sync;
  FileIdentity sync_id;
  bool sync_exists = false;
  if (!ResolveDirOrVerifiedAncestor(configured_sync_dir, &canon_sync, &sync_id,
                                    &sync_exists)) {
    return false;
  }
  if (PathsOverlapOrdinal(canon_import, canon_sync))
    return false;
  if (import_exists && sync_exists && import_id == sync_id)
    return false;
  return true;
}

bool RecyclePathRecoverably(const fs::path& path) {
  if (path.empty())
    return true;
  if (::GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
    return true;
  std::wstring from = path.wstring();
  from.push_back(L'\0');
  from.push_back(L'\0');
  SHFILEOPSTRUCTW op = {};
  op.wFunc = FO_DELETE;
  op.pFrom = from.c_str();
  op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
  return ::SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
}

}  // namespace

UnresolvedJournalScanResult InspectUnresolvedImportJournals(
    const fs::path& target_root) {
  UnresolvedJournalScanResult res;
  if (target_root.empty())
    return res;

  const fs::path base = target_root / kImportWorkBaseName;
  const DWORD attrs = ::GetFileAttributesW(base.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES) {
    const DWORD err = ::GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
      return res;
    res.status = UnresolvedJournalScanStatus::kInspectionError;
    res.error_detail = "import_base_probe_failed";
    return res;
  }
  if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
      (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    res.status = UnresolvedJournalScanStatus::kInspectionError;
    res.error_detail = "import_base_not_safe_dir";
    return res;
  }

  const std::wstring pattern = (base / L"*").wstring();
  WIN32_FIND_DATAW fd = {};
  HANDLE fh = ::FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd,
                                 FindExSearchNameMatch, nullptr, 0);
  if (fh == INVALID_HANDLE_VALUE) {
    const DWORD err = ::GetLastError();
    if (err == ERROR_FILE_NOT_FOUND)
      return res;
    res.status = UnresolvedJournalScanStatus::kInspectionError;
    res.error_detail = "import_base_enum_failed";
    return res;
  }
  struct FindCloser {
    HANDLE h;
    ~FindCloser() {
      if (h != INVALID_HANDLE_VALUE)
        ::FindClose(h);
    }
  } fguard{fh};

  for (;;) {
    const std::wstring name(fd.cFileName);
    if (name != L"." && name != L"..") {
      if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        res.status = UnresolvedJournalScanStatus::kInspectionError;
        res.error_detail = "import_tx_reparse_point";
        return res;
      }
      if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        const fs::path jpath = base / name / L"journal.txt";
        DWORD open_err = ERROR_SUCCESS;
        HANDLE jh = INVALID_HANDLE_VALUE;
        if (!OpenSafeNoFollowFileWithShare(jpath, GENERIC_READ,
                                           FILE_SHARE_READ | FILE_SHARE_WRITE,
                                           &jh, nullptr, &open_err)) {
          if (open_err == ERROR_FILE_NOT_FOUND ||
              open_err == ERROR_PATH_NOT_FOUND) {
            // A transaction directory without journal.txt may be an interrupted
            // transaction dir; surface it as an unresolved recovery artifact.
            res.journals.push_back(jpath);
          } else {
            res.status = UnresolvedJournalScanStatus::kInspectionError;
            res.error_detail = "journal_open_failed";
            res.journals.push_back(jpath);
            return res;
          }
        } else {
          HandleCloser jguard(jh);
          std::string content;
          std::vector<char> chunk(8192);
          bool read_ok = true;
          for (;;) {
            DWORD got = 0;
            if (!::ReadFile(jh, chunk.data(),
                            static_cast<DWORD>(chunk.size()), &got, nullptr)) {
              read_ok = false;
              break;
            }
            if (got == 0)
              break;
            if (content.size() + got > 16u * 1024u * 1024u) {
              read_ok = false;
              break;
            }
            content.append(chunk.data(), got);
          }
          if (!read_ok) {
            res.status = UnresolvedJournalScanStatus::kInspectionError;
            res.error_detail = "journal_read_failed";
            res.journals.push_back(jpath);
            return res;
          }
          std::istringstream in(content);
          std::string last_state;
          std::string line;
          while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r')
              line.pop_back();
            if (line.rfind("STATE=", 0) == 0) {
              last_state = line.substr(6);
            }
          }
          if (last_state != "COMMITTED" && last_state != "ROLLED_BACK") {
            res.journals.push_back(jpath);
          }
        }
      }
    }
    if (!::FindNextFileW(fh, &fd)) {
      const DWORD err = ::GetLastError();
      if (err != ERROR_NO_MORE_FILES) {
        res.status = UnresolvedJournalScanStatus::kInspectionError;
        res.error_detail = "import_base_enum_interrupted";
        return res;
      }
      break;
    }
  }

  std::sort(res.journals.begin(), res.journals.end());
  if (!res.journals.empty()) {
    res.status = UnresolvedJournalScanStatus::kFound;
  }
  return res;
}

std::vector<fs::path> FindUnresolvedImportJournals(const fs::path& target_root) {
  return InspectUnresolvedImportJournals(target_root).journals;
}

bool ImportFileTransaction::AppendJournalLine(const std::string& line) {
  if (journal_path_.empty())
    return false;
  HandleCloser h(::CreateFileW(journal_path_.c_str(), FILE_APPEND_DATA,
                               FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr));
  if (h.h == INVALID_HANDLE_VALUE)
    return false;
  const std::string record = line + "\n";
  DWORD written = 0;
  if (!::WriteFile(h.h, record.data(), static_cast<DWORD>(record.size()),
                   &written, nullptr) ||
      written != record.size()) {
    return false;
  }
  return ::FlushFileBuffers(h.h) != FALSE;
}

TransactionOutcome ImportFileTransaction::MakeOutcome(
    TransactionStatus status,
    const std::string& detail) const {
  TransactionOutcome out;
  out.status = status;
  out.error_detail = detail;
  out.transaction_dir = tx_dir_;
  out.backup_dir = backup_dir_;
  out.journal_path = journal_path_;
  out.affected_paths = affected_paths_;
  out.files_published = committed_entries_.size();
  out.files_backed_up = files_backed_up_;
  return out;
}

TransactionOutcome ImportFileTransaction::StageAndBackup(
    const ImportPlan& plan,
    const fs::path& configured_sync_dir,
    const std::atomic<bool>* cancel,
    const TransactionProgressCallback& progress,
    const ImportTransactionFaults& faults) {
  staged_files_.clear();
  staged_snapshots_.clear();
  committed_entries_.clear();
  affected_paths_.clear();
  files_backed_up_ = 0;
  dict_journal_writes_ = 0;
  fail_dict_journal_at_call_ = faults.fail_dict_journal_at_call;
  stage_ready_ = false;
  target_root_ = plan.target_root;

  // 1. Check for unresolved prior journals (or unreadable .hare-import state)
  //    before starting another commit (H7).
  const UnresolvedJournalScanResult journal_scan =
      InspectUnresolvedImportJournals(plan.target_root);
  if (journal_scan.BlocksCommit()) {
    TransactionOutcome out;
    out.status = TransactionStatus::kUnresolvedJournal;
    out.error_detail =
        journal_scan.status == UnresolvedJournalScanStatus::kInspectionError
            ? ("unresolved_journal_inspection_error:" +
               journal_scan.error_detail)
            : "unresolved_import_journal";
    if (!journal_scan.journals.empty())
      out.journal_path = journal_scan.journals.front();
    out.affected_paths = journal_scan.journals;
    return out;
  }

  // 2. Verify separation from configured synchronization directory using
  //    verified final paths / nearest existing local ancestors and IDs (M7).
  const fs::path import_base = plan.target_root / kImportWorkBaseName;
  if (!VerifySeparatedFromSyncDir(import_base, configured_sync_dir)) {
    return MakeOutcome(TransactionStatus::kSyncDirConflict,
                       "transaction_dir_overlaps_sync_dir");
  }

  // 3. Re-verify source root identity and target/ancestor identity.
  {
    std::wstring src_fp;
    FileIdentity src_id;
    bool src_rep = false;
    bool src_loc = false;
    if (!QueryDirectoryFinalPathAndId(plan.source_root, &src_fp, &src_id,
                                      &src_rep, &src_loc) ||
        src_id != plan.source_root_identity || !src_loc) {
      return MakeOutcome(TransactionStatus::kRootChanged,
                         "source_root_changed");
    }

    if (plan.target_exists) {
      std::wstring dst_fp;
      FileIdentity dst_id;
      bool dst_rep = false;
      bool dst_loc = false;
      if (!QueryDirectoryFinalPathAndId(plan.target_root, &dst_fp, &dst_id,
                                        &dst_rep, &dst_loc) ||
          dst_id != plan.target_root_identity || !dst_loc) {
        return MakeOutcome(TransactionStatus::kRootChanged,
                           "target_root_changed");
      }
    } else {
      std::wstring anc_fp;
      FileIdentity anc_id;
      bool anc_rep = false;
      bool anc_loc = false;
      if (!QueryDirectoryFinalPathAndId(plan.target_ancestor_path, &anc_fp,
                                        &anc_id, &anc_rep, &anc_loc) ||
          anc_id != plan.target_ancestor_identity || !anc_loc) {
        return MakeOutcome(TransactionStatus::kRootChanged,
                           "target_ancestor_changed");
      }
      // Never create target inside source.
      if (PathsOverlapOrdinal(plan.source_root, plan.target_root)) {
        return MakeOutcome(TransactionStatus::kRootChanged,
                           "target_overlaps_source");
      }
      std::error_code ec;
      fs::create_directories(plan.target_root, ec);
      if (ec) {
        return MakeOutcome(TransactionStatus::kStageFailed,
                           "create_target_root_failed");
      }
      std::wstring dst_fp;
      FileIdentity dst_id;
      bool dst_rep = false;
      bool dst_loc = false;
      if (!QueryDirectoryFinalPathAndId(plan.target_root, &dst_fp, &dst_id,
                                        &dst_rep, &dst_loc) ||
          !dst_loc) {
        return MakeOutcome(TransactionStatus::kRootChanged,
                           "created_target_unsafe");
      }
      target_root_ = fs::path(dst_fp);
    }
  }

  // 4. Recheck available disk space on target volume.
  uint64_t avail = 0;
  if (faults.available_bytes_override.has_value()) {
    avail = *faults.available_bytes_override;
  } else {
    ULARGE_INTEGER free_bytes = {};
    if (::GetDiskFreeSpaceExW(target_root_.c_str(), &free_bytes, nullptr,
                              nullptr)) {
      avail = free_bytes.QuadPart;
    }
  }
  if (avail < plan.required_bytes) {
    return MakeOutcome(TransactionStatus::kInsufficientSpace,
                       "insufficient_disk_space");
  }

  // 5. Create private transaction directory under <HareUserDir>\.hare-import\.
  const fs::path base_dir = target_root_ / kImportWorkBaseName;
  {
    const DWORD attrs = ::GetFileAttributesW(base_dir.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
      if (!::CreateDirectoryW(base_dir.c_str(), nullptr)) {
        return MakeOutcome(TransactionStatus::kStageFailed,
                           "create_import_base_failed");
      }
      ::SetFileAttributesW(base_dir.c_str(), FILE_ATTRIBUTE_HIDDEN);
    } else if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
               (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
      return MakeOutcome(TransactionStatus::kStageFailed,
                         "import_base_unsafe");
    }
  }

  tx_dir_ = base_dir / FormatUtcTimestampAndGuid();
  stage_dir_ = tx_dir_ / L"stage";
  backup_dir_ = tx_dir_ / L"backup";
  journal_path_ = tx_dir_ / L"journal.txt";

  if (!::CreateDirectoryW(tx_dir_.c_str(), nullptr) ||
      !::CreateDirectoryW(stage_dir_.c_str(), nullptr) ||
      !::CreateDirectoryW(backup_dir_.c_str(), nullptr)) {
    return MakeOutcome(TransactionStatus::kStageFailed,
                       "create_tx_dirs_failed");
  }

  if (!AppendJournalLine("PLAN=" + plan.plan_id) ||
      !AppendJournalLine("STATE=STAGING")) {
    return MakeOutcome(TransactionStatus::kStageFailed, "journal_init_failed");
  }

  // Helper: durably mark pre-publish abort in journal, escalating to
  // kRecoveryRequired if the journal cannot be closed cleanly (H7).
  auto abort_before_publish = [&](TransactionStatus status,
                                  const std::string& detail) {
    if (!AppendJournalLine("STATE=ROLLED_BACK")) {
      return MakeOutcome(TransactionStatus::kRecoveryRequired,
                         detail + ";journal_abort_write_failed");
    }
    return MakeOutcome(status, detail);
  };

  // 6. Stream selected regular files into stage\ verifying identity & SHA-256.
  std::vector<const ImportFileRecord*> active_files;
  for (const auto& f : plan.files) {
    if (!f.will_skip)
      active_files.push_back(&f);
  }
  const size_t total_stage = active_files.size() + plan.snapshots.size();
  size_t done_stage = 0;

  for (size_t i = 0; i < active_files.size(); ++i) {
    if (cancel && cancel->load(std::memory_order_acquire)) {
      return abort_before_publish(TransactionStatus::kCancelled,
                                  "cancelled_staging");
    }
    if (faults.fail_stage_at_index && *faults.fail_stage_at_index == i) {
      return abort_before_publish(TransactionStatus::kStageFailed,
                                  "injected_stage_failure");
    }

    const ImportFileRecord& rec = *active_files[i];
    const fs::path src_path = plan.source_root / rec.relative_path;
    const fs::path stg_path = stage_dir_ / rec.relative_path;
    std::string dir_err;
    if (!EnsureDirectoryChainSafeAndCreate(stage_dir_, rec.relative_path,
                                           &dir_err)) {
      return abort_before_publish(TransactionStatus::kStageFailed, dir_err);
    }

    HANDLE src_h = INVALID_HANDLE_VALUE;
    FileIdentity cur_id;
    uint64_t cur_size = 0;
    if (!OpenSafeNoFollowFile(src_path, GENERIC_READ, &src_h, &cur_id,
                              &cur_size)) {
      return abort_before_publish(TransactionStatus::kSourceChanged,
                                  "source_file_unavailable");
    }
    HandleCloser closer(src_h);
    if (cur_id != rec.source_identity) {
      return abort_before_publish(TransactionStatus::kSourceChanged,
                                  "source_file_identity_changed");
    }

    std::array<uint8_t, 32> staged_sha = {};
    uint64_t copied = 0;
    bool cancelled_copy = false;
    FileIdentity staged_id;
    const uint64_t max_bytes =
        (rec.category == ImportCategory::kGram)
            ? plan.options.limits.max_gram_file_bytes
            : plan.options.limits.max_ordinary_file_bytes;
    if (!StreamCopyAndHash(src_h, stg_path, max_bytes, cancel, &staged_sha,
                           &copied, &cancelled_copy, &staged_id)) {
      return abort_before_publish(
          cancelled_copy ? TransactionStatus::kCancelled
                         : TransactionStatus::kStageFailed,
          cancelled_copy ? "cancelled_staging" : "stage_copy_failed");
    }
    if (staged_sha != rec.sha256 || copied != rec.size_bytes ||
        !staged_id.valid) {
      return abort_before_publish(TransactionStatus::kSourceChanged,
                                  "source_file_hash_changed");
    }

    StagedRegularFile sf;
    sf.record = rec;
    sf.staged_path = stg_path;
    sf.staged_identity = staged_id;
    sf.target_path = target_root_ / rec.relative_path;
    staged_files_.push_back(std::move(sf));

    ++done_stage;
    if (progress) {
      progress({"staging", done_stage, total_stage, true});
    }
  }

  // 7. Stage validated snapshots under stage\_snapshots\<idx>_<db>.userdb.txt.
  if (!plan.snapshots.empty()) {
    const fs::path snap_stage_dir = stage_dir_ / L"_snapshots";
    if (!::CreateDirectoryW(snap_stage_dir.c_str(), nullptr)) {
      return abort_before_publish(TransactionStatus::kStageFailed,
                                  "create_snapshot_stage_failed");
    }
    for (size_t i = 0; i < plan.snapshots.size(); ++i) {
      if (cancel && cancel->load(std::memory_order_acquire)) {
        return abort_before_publish(TransactionStatus::kCancelled,
                                    "cancelled_staging");
      }
      const ImportSnapshotRecord& srec = plan.snapshots[i];
      const fs::path src_path = plan.source_root / srec.relative_path;
      HANDLE src_h = INVALID_HANDLE_VALUE;
      FileIdentity cur_id;
      if (!OpenSafeNoFollowFile(src_path, GENERIC_READ, &src_h, &cur_id) ||
          cur_id != srec.source_identity) {
        if (src_h != INVALID_HANDLE_VALUE)
          ::CloseHandle(src_h);
        return abort_before_publish(TransactionStatus::kSourceChanged,
                                    "snapshot_source_changed");
      }
      HandleCloser closer(src_h);

      const std::wstring safe_db_w =
          fs::u8path(srec.effective_db_name).wstring();
      const std::wstring staged_name =
          std::to_wstring(i) + L"_" + safe_db_w + L".userdb.txt";
      const fs::path staged_snap_path = snap_stage_dir / staged_name;

      std::array<uint8_t, 32> staged_sha = {};
      uint64_t copied = 0;
      bool cancelled_copy = false;
      FileIdentity staged_id;
      if (!StreamCopyAndHash(src_h, staged_snap_path,
                             kMaxSnapshotPlaintextBytes, cancel, &staged_sha,
                             &copied, &cancelled_copy, &staged_id)) {
        return abort_before_publish(
            cancelled_copy ? TransactionStatus::kCancelled
                           : TransactionStatus::kStageFailed,
            "stage_snapshot_failed");
      }
      if (staged_sha != srec.sha256 || copied != srec.size_bytes ||
          !staged_id.valid) {
        return abort_before_publish(TransactionStatus::kSourceChanged,
                                    "snapshot_hash_changed");
      }

      StagedSnapshotArtifact art;
      art.original_relative_path = srec.relative_path;
      art.staged_path = staged_snap_path;
      art.staged_identity = staged_id;
      art.staged_sha256 = staged_sha;
      art.staged_size_bytes = copied;
      art.db_name = srec.db_name;
      art.effective_db_name = srec.effective_db_name;
      art.entry_count = srec.entry_count;
      staged_snapshots_.push_back(std::move(art));

      ++done_stage;
      if (progress) {
        progress({"staging", done_stage, total_stage, true});
      }
    }
  }

  // 8. Create and verify retained backups for all replaced files BEFORE any
  //    destination mutation.
  size_t backup_idx = 0;
  for (auto& sf : staged_files_) {
    if (!sf.record.will_replace)
      continue;
    if (cancel && cancel->load(std::memory_order_acquire)) {
      return abort_before_publish(TransactionStatus::kCancelled,
                                  "cancelled_backup");
    }
    if (faults.fail_backup_at_index &&
        *faults.fail_backup_at_index == backup_idx) {
      return abort_before_publish(TransactionStatus::kBackupFailed,
                                  "injected_backup_failure");
    }

    std::string dir_err;
    if (!EnsureDirectoryChainSafeAndCreate(backup_dir_,
                                           sf.record.relative_path, &dir_err)) {
      return abort_before_publish(TransactionStatus::kBackupFailed, dir_err);
    }

    HANDLE dst_h = INVALID_HANDLE_VALUE;
    FileIdentity dst_id;
    if (!OpenSafeNoFollowFile(sf.target_path, GENERIC_READ, &dst_h, &dst_id) ||
        !dst_id.valid) {
      if (dst_h != INVALID_HANDLE_VALUE)
        ::CloseHandle(dst_h);
      return abort_before_publish(TransactionStatus::kTargetChanged,
                                  "target_missing_before_backup");
    }
    HandleCloser closer(dst_h);
    if (sf.record.expected_target_identity.valid &&
        dst_id != sf.record.expected_target_identity) {
      return abort_before_publish(TransactionStatus::kTargetChanged,
                                  "target_identity_changed_before_backup");
    }

    const fs::path bak_path = backup_dir_ / sf.record.relative_path;
    std::array<uint8_t, 32> bak_sha = {};
    uint64_t bak_bytes = 0;
    bool cancelled_copy = false;
    const uint64_t max_bytes =
        (sf.record.category == ImportCategory::kGram)
            ? plan.options.limits.max_gram_file_bytes
            : plan.options.limits.max_ordinary_file_bytes;
    if (!StreamCopyAndHash(dst_h, bak_path, max_bytes, cancel, &bak_sha,
                           &bak_bytes, &cancelled_copy)) {
      return abort_before_publish(
          cancelled_copy ? TransactionStatus::kCancelled
                         : TransactionStatus::kBackupFailed,
          "backup_copy_failed");
    }
    if (bak_sha != sf.record.target_sha256) {
      return abort_before_publish(TransactionStatus::kTargetChanged,
                                  "target_modified_before_backup");
    }

    sf.backup_path = bak_path;
    sf.target_identity = dst_id;
    sf.has_backup = true;
    ++files_backed_up_;
    ++backup_idx;
    if (progress) {
      progress({"backup", backup_idx, plan.replacement_count, true});
    }
  }

  if (!AppendJournalLine("STATE=STAGED")) {
    return MakeOutcome(TransactionStatus::kRecoveryRequired,
                       "journal_staged_failed");
  }
  stage_ready_ = true;
  return MakeOutcome(TransactionStatus::kOk);
}

TransactionOutcome ImportFileTransaction::Publish(
    const TransactionProgressCallback& progress,
    const ImportTransactionFaults& faults) {
  if (!stage_ready_) {
    return MakeOutcome(TransactionStatus::kStageFailed, "not_staged");
  }
  if (!AppendJournalLine("STATE=PUBLISHING")) {
    return MakeOutcome(TransactionStatus::kRecoveryRequired,
                       "journal_publish_failed");
  }

  for (size_t i = 0; i < staged_files_.size(); ++i) {
    auto& sf = staged_files_[i];
    if (faults.before_publish_hook) {
      faults.before_publish_hook(i, sf.target_path);
    }

    auto rollback_with = [&](const std::string& reason) -> TransactionOutcome {
      TransactionOutcome rb = Rollback(faults);
      if (rb.status == TransactionStatus::kRolledBack) {
        rb.error_detail = reason;
      }
      return rb;
    };

    if (faults.fail_publish_at_index && *faults.fail_publish_at_index == i) {
      return rollback_with("injected_publish_failure");
    }

    std::string dir_err;
    if (!EnsureDirectoryChainSafeAndCreate(target_root_,
                                           sf.record.relative_path, &dir_err)) {
      return rollback_with(dir_err);
    }

    // H2: Open the staged file denying write & delete, re-verify its identity
    // and SHA-256 through the open handle, and rename that exact handle.
    HANDLE stg_raw = INVALID_HANDLE_VALUE;
    FileIdentity cur_stg_id;
    if (!OpenSafeNoFollowFileWithShare(sf.staged_path,
                                       GENERIC_READ | DELETE | SYNCHRONIZE,
                                       FILE_SHARE_READ, &stg_raw,
                                       &cur_stg_id)) {
      return rollback_with("staged_file_unavailable_before_publish");
    }
    HandleCloser stg_h(stg_raw);
    std::array<uint8_t, 32> cur_stg_sha = {};
    uint64_t cur_stg_size = 0;
    if (cur_stg_id != sf.staged_identity ||
        !ComputeFileSha256Streaming(stg_h.h, kImportDefaultMaxGramBytes,
                                    nullptr, &cur_stg_sha, &cur_stg_size) ||
        cur_stg_sha != sf.record.sha256 ||
        cur_stg_size != sf.record.size_bytes) {
      return rollback_with("staged_file_tampered_before_publish");
    }

    if (!sf.record.will_replace) {
      // New-file publication: MUST fail if a destination appeared after scan.
      if (!AtomicRenameByHandle(stg_h.h, sf.target_path, false)) {
        return rollback_with("new_file_publish_conflict_or_error");
      }
      QueryHandleIdentity(stg_h.h, &sf.published_identity);
      committed_entries_.push_back({i, false});
    } else {
      // H1: Open target with DELETE | GENERIC_READ and FILE_SHARE_READ ONLY
      // (denying BOTH FILE_SHARE_WRITE and FILE_SHARE_DELETE!) so no external
      // writer can modify, unlink, or atomically rename-replace it while we
      // verify identity + SHA-256 and move THAT exact handle out.
      HANDLE tgt_raw = INVALID_HANDLE_VALUE;
      FileIdentity cur_tgt_id;
      if (!OpenSafeNoFollowFileWithShare(
              sf.target_path, GENERIC_READ | DELETE | SYNCHRONIZE,
              FILE_SHARE_READ, &tgt_raw, &cur_tgt_id)) {
        return rollback_with("target_unavailable_before_publish");
      }
      HandleCloser tgt_h(tgt_raw);
      std::array<uint8_t, 32> cur_sha = {};
      uint64_t cur_size = 0;
      if (cur_tgt_id != sf.target_identity ||
          (sf.record.expected_target_identity.valid &&
           cur_tgt_id != sf.record.expected_target_identity) ||
          !ComputeFileSha256Streaming(tgt_h.h, kImportDefaultMaxGramBytes,
                                      nullptr, &cur_sha, &cur_size) ||
          cur_sha != sf.record.target_sha256) {
        return rollback_with("target_modified_before_publish");
      }

      // Move the verified target handle out to a unique backup slot (never
      // replacing anything), close it, then move the staged file into the
      // vacated target path WITHOUT REPLACE_IF_EXISTS so any external file
      // racing into target_path can NEVER be overwritten!
      const fs::path displaced_dir = backup_dir_ / L"_replaced";
      ::CreateDirectoryW(displaced_dir.c_str(), nullptr);
      const std::string disp_tok = GenerateImportTokenHex(6);
      const fs::path displaced_path =
          displaced_dir /
          (std::wstring(disp_tok.begin(), disp_tok.end()) + L"_" +
           sf.target_path.filename().wstring());
      if (!AtomicRenameByHandle(tgt_h.h, displaced_path, false)) {
        return rollback_with("displace_target_before_publish_failed");
      }
      ::CloseHandle(tgt_h.h);
      tgt_h.h = INVALID_HANDLE_VALUE;

      if (faults.before_rename_into_target_hook) {
        faults.before_rename_into_target_hook(i, sf.target_path);
      }

      if (!AtomicRenameByHandle(stg_h.h, sf.target_path, false)) {
        // An external writer may have raced into target_path right after the
        // verified pre-image moved out. Attempt to restore displaced_path back
        // ONLY without REPLACE_IF_EXISTS; if target_path is now occupied,
        // preserve BOTH the external file at target_path AND displaced_path +
        // backup_path, and escalate cleanly to kRecoveryRequired!
        const bool restored_displaced =
            ::MoveFileExW(displaced_path.c_str(), sf.target_path.c_str(),
                          MOVEFILE_WRITE_THROUGH) != FALSE;
        if (restored_displaced) {
          return rollback_with("replace_publish_failed");
        }
        AppendJournalLine("PUBLISH_CONFLICT|" +
                          WideToUtf8(sf.record.relative_path));
        TransactionOutcome rb = Rollback(faults);
        affected_paths_ = rb.affected_paths;
        affected_paths_.push_back(sf.target_path);
        AppendJournalLine("STATE=RECOVERY_REQUIRED");
        return MakeOutcome(TransactionStatus::kRecoveryRequired,
                           "publish_external_race_detected");
      }
      QueryHandleIdentity(stg_h.h, &sf.published_identity);
      committed_entries_.push_back({i, true});
    }

    if (!AppendJournalLine("COMMITTED_FILE|" +
                           WideToUtf8(sf.record.relative_path) + "|" +
                           (sf.record.will_replace ? "1" : "0"))) {
      return rollback_with("journal_commit_line_failed");
    }

    if (progress) {
      progress({"publishing", i + 1, staged_files_.size(), false});
    }
  }

  return MakeOutcome(TransactionStatus::kOk);
}

TransactionOutcome ImportFileTransaction::Rollback(
    const ImportTransactionFaults& faults) {
  bool journal_ok = AppendJournalLine("STATE=ROLLING_BACK");
  bool all_restored = journal_ok;
  affected_paths_.clear();

  size_t reverse_idx = 0;
  for (auto it = committed_entries_.rbegin(); it != committed_entries_.rend();
       ++it, ++reverse_idx) {
    const auto& sf = staged_files_[it->staged_index];
    if (faults.before_rollback_hook) {
      faults.before_rollback_hook(reverse_idx, sf.target_path);
    }
    if (faults.fail_rollback_at_index &&
        *faults.fail_rollback_at_index == reverse_idx) {
      all_restored = false;
      affected_paths_.push_back(sf.target_path);
      continue;
    }

    if (it->replaced) {
      if (!sf.has_backup || sf.backup_path.empty()) {
        all_restored = false;
        affected_paths_.push_back(sf.target_path);
        continue;
      }

      // H1: Stage and flush restore temp file from backup BEFORE opening and
      // verifying target so target stays locked across check-and-replace.
      HANDLE bak_raw = INVALID_HANDLE_VALUE;
      if (!OpenSafeNoFollowFile(sf.backup_path, GENERIC_READ, &bak_raw)) {
        all_restored = false;
        affected_paths_.push_back(sf.target_path);
        continue;
      }
      HandleCloser bak_h(bak_raw);

      const std::string restore_tok = GenerateImportTokenHex(4);
      const fs::path restore_tmp =
          sf.target_path.wstring() + L".hare-restore-" +
          std::wstring(restore_tok.begin(), restore_tok.end());
      std::array<uint8_t, 32> restored_sha = {};
      uint64_t restored_bytes = 0;
      bool dummy_cancel = false;
      FileIdentity restore_id;
      if (!StreamCopyAndHash(bak_h.h, restore_tmp, kImportDefaultMaxGramBytes,
                             nullptr, &restored_sha, &restored_bytes,
                             &dummy_cancel, &restore_id) ||
          restored_sha != sf.record.target_sha256) {
        all_restored = false;
        affected_paths_.push_back(sf.target_path);
        continue;
      }

      HANDLE restore_raw = INVALID_HANDLE_VALUE;
      FileIdentity cur_res_id;
      if (!OpenSafeNoFollowFileWithShare(restore_tmp,
                                         GENERIC_READ | DELETE | SYNCHRONIZE,
                                         FILE_SHARE_READ, &restore_raw,
                                         &cur_res_id) ||
          cur_res_id != restore_id) {
        if (restore_raw != INVALID_HANDLE_VALUE)
          ::CloseHandle(restore_raw);
        all_restored = false;
        affected_paths_.push_back(sf.target_path);
        continue;
      }
      HandleCloser restore_h(restore_raw);

      // H1: Lock target with DELETE | GENERIC_READ and FILE_SHARE_READ ONLY
      // (denying BOTH FILE_SHARE_WRITE and FILE_SHARE_DELETE!) so no external
      // process can modify or atomically replace target while we verify
      // identity + hash and move THAT exact verified handle out.
      HANDLE tgt_raw = INVALID_HANDLE_VALUE;
      FileIdentity cur_tgt_id;
      DWORD open_err = ERROR_SUCCESS;
      const bool opened_target = OpenSafeNoFollowFileWithShare(
          sf.target_path, GENERIC_READ | DELETE | SYNCHRONIZE, FILE_SHARE_READ,
          &tgt_raw, &cur_tgt_id, &open_err);
      if (!opened_target) {
        if (open_err == ERROR_FILE_NOT_FOUND ||
            open_err == ERROR_PATH_NOT_FOUND) {
          // Target was removed externally; restore cleanly without replacing.
          if (!AtomicRenameByHandle(restore_h.h, sf.target_path, false)) {
            all_restored = false;
            affected_paths_.push_back(sf.target_path);
          }
          continue;
        }
        all_restored = false;
        affected_paths_.push_back(sf.target_path);
        continue;
      }
      HandleCloser tgt_h(tgt_raw);

      std::array<uint8_t, 32> cur_sha = {};
      uint64_t cur_size = 0;
      const bool matches_published =
          (!sf.published_identity.valid ||
           cur_tgt_id == sf.published_identity) &&
          ComputeFileSha256Streaming(tgt_h.h, kImportDefaultMaxGramBytes,
                                     nullptr, &cur_sha, &cur_size) &&
          cur_sha == sf.record.sha256;
      if (!matches_published) {
        // External writer modified the published file: preserve BOTH versions!
        const fs::path conflict_dir = backup_dir_ / L"_rollback_conflict";
        ::CreateDirectoryW(conflict_dir.c_str(), nullptr);
        std::string cdir_err;
        if (EnsureDirectoryChainSafeAndCreate(
                conflict_dir, sf.record.relative_path, &cdir_err)) {
          AtomicRenameByHandle(restore_h.h,
                               conflict_dir / sf.record.relative_path, true);
        }
        all_restored = false;
        affected_paths_.push_back(sf.target_path);
        if (!AppendJournalLine("ROLLBACK_CONFLICT|" +
                               WideToUtf8(sf.record.relative_path))) {
          journal_ok = false;
        }
        continue;
      }

      // Move the verified published target out to a unique backup slot without
      // replacing, close it, then move restore_h into target_path WITHOUT
      // REPLACE_IF_EXISTS so a racing external writer is NEVER overwritten!
      const fs::path rb_displaced_dir = backup_dir_ / L"_rolled_back";
      ::CreateDirectoryW(rb_displaced_dir.c_str(), nullptr);
      const std::string rb_tok = GenerateImportTokenHex(6);
      const fs::path rb_displaced =
          rb_displaced_dir /
          (std::wstring(rb_tok.begin(), rb_tok.end()) + L"_" +
           sf.target_path.filename().wstring());
      if (!AtomicRenameByHandle(tgt_h.h, rb_displaced, false)) {
        all_restored = false;
        affected_paths_.push_back(sf.target_path);
        continue;
      }
      ::CloseHandle(tgt_h.h);
      tgt_h.h = INVALID_HANDLE_VALUE;

      if (faults.before_rollback_rename_into_target_hook) {
        faults.before_rollback_rename_into_target_hook(reverse_idx,
                                                       sf.target_path);
      }

      if (!AtomicRenameByHandle(restore_h.h, sf.target_path, false)) {
        // External writer raced into target_path right after move-out!
        // Preserve the external file at target_path, move restore_h into
        // backup\_rollback_conflict\, and escalate to kRecoveryRequired.
        const fs::path conflict_dir = backup_dir_ / L"_rollback_conflict";
        ::CreateDirectoryW(conflict_dir.c_str(), nullptr);
        std::string cdir_err;
        if (EnsureDirectoryChainSafeAndCreate(
                conflict_dir, sf.record.relative_path, &cdir_err)) {
          AtomicRenameByHandle(restore_h.h,
                               conflict_dir / sf.record.relative_path, true);
        }
        all_restored = false;
        affected_paths_.push_back(sf.target_path);
        if (!AppendJournalLine("ROLLBACK_CONFLICT|" +
                               WideToUtf8(sf.record.relative_path))) {
          journal_ok = false;
        }
        continue;
      }
    } else {
      // Newly created file: open denying write & delete, verify identity +
      // hash, and move that exact handle into backup\_rolled_back\.
      HANDLE tgt_raw = INVALID_HANDLE_VALUE;
      FileIdentity cur_tgt_id;
      DWORD open_err = ERROR_SUCCESS;
      if (!OpenSafeNoFollowFileWithShare(
              sf.target_path, GENERIC_READ | DELETE | SYNCHRONIZE,
              FILE_SHARE_READ, &tgt_raw, &cur_tgt_id, &open_err)) {
        if (open_err == ERROR_FILE_NOT_FOUND ||
            open_err == ERROR_PATH_NOT_FOUND) {
          continue;  // Already absent
        }
        all_restored = false;
        affected_paths_.push_back(sf.target_path);
        continue;
      }
      HandleCloser tgt_h(tgt_raw);

      std::array<uint8_t, 32> cur_sha = {};
      uint64_t cur_size = 0;
      const bool matches_published =
          (!sf.published_identity.valid ||
           cur_tgt_id == sf.published_identity) &&
          ComputeFileSha256Streaming(tgt_h.h, kImportDefaultMaxGramBytes,
                                     nullptr, &cur_sha, &cur_size) &&
          cur_sha == sf.record.sha256;
      if (!matches_published) {
        all_restored = false;
        affected_paths_.push_back(sf.target_path);
        if (!AppendJournalLine("ROLLBACK_CONFLICT|" +
                               WideToUtf8(sf.record.relative_path))) {
          journal_ok = false;
        }
        continue;
      }

      const fs::path rb_dir = backup_dir_ / L"_rolled_back";
      ::CreateDirectoryW(rb_dir.c_str(), nullptr);
      std::string dir_err;
      if (!EnsureDirectoryChainSafeAndCreate(rb_dir, sf.record.relative_path,
                                             &dir_err)) {
        all_restored = false;
        affected_paths_.push_back(sf.target_path);
        continue;
      }
      const fs::path moved = rb_dir / sf.record.relative_path;
      if (!AtomicRenameByHandle(tgt_h.h, moved, true)) {
        all_restored = false;
        affected_paths_.push_back(sf.target_path);
        continue;
      }
    }
  }

  if (all_restored && journal_ok) {
    committed_entries_.clear();
    // H7: Write an intermediate unresolved state (NOT terminal ROLLED_BACK)
    // because deployment rollback/redeploy & verification may still be needed.
    // Callers write terminal STATE=ROLLED_BACK via Finalize() only once the
    // full rollback (including any required config redeploy) has succeeded.
    if (!AppendJournalLine("STATE=FILES_ROLLED_BACK")) {
      return MakeOutcome(TransactionStatus::kRecoveryRequired,
                         "journal_rollback_state_write_failed");
    }
    return MakeOutcome(TransactionStatus::kRolledBack, "rolled_back");
  }

  AppendJournalLine("STATE=RECOVERY_REQUIRED");
  return MakeOutcome(TransactionStatus::kRecoveryRequired,
                     "rollback_incomplete_or_external_modification");
}

bool ImportFileTransaction::RecordDictionaryProgress(
    const std::string& effective_db_name,
    const std::string& state_tag) {
  const size_t call_idx = dict_journal_writes_++;
  if (fail_dict_journal_at_call_ && *fail_dict_journal_at_call_ == call_idx) {
    return false;
  }
  return AppendJournalLine("DICT|" + effective_db_name + "|" + state_tag);
}

TransactionOutcome ImportFileTransaction::Finalize(
    const std::string& final_state,
    bool recycle_stage,
    const ImportTransactionFaults& faults) {
  if (faults.fail_finalize_state && *faults.fail_finalize_state == final_state) {
    return MakeOutcome(TransactionStatus::kRecoveryRequired,
                       "injected_journal_finalize_failed");
  }
  if (!AppendJournalLine("STATE=" + final_state)) {
    return MakeOutcome(TransactionStatus::kRecoveryRequired,
                       "journal_finalize_failed");
  }
  const TransactionStatus outcome_status =
      (final_state == "RECOVERY_REQUIRED")
          ? TransactionStatus::kRecoveryRequired
          : TransactionStatus::kOk;
  TransactionOutcome out = MakeOutcome(outcome_status);
  if (recycle_stage && !faults.skip_recycle_stage_for_test &&
      !stage_dir_.empty()) {
    if (!RecyclePathRecoverably(stage_dir_)) {
      out.cleanup_pending = true;
    }
  }
  return out;
}

}  // namespace hare
