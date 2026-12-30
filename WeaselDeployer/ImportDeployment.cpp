// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "ImportDeployment.h"

#include "UserDictionarySnapshot.h"

#include <HareUserDirectory.h>
#include <WeaselIPC.h>

#include <fstream>
#include <set>
#include <string>
#include <utility>

namespace fs = std::filesystem;

namespace hare {

namespace {

constexpr DWORD kPipeConnectTimeoutMs = 5000u;
constexpr DWORD kPipeEndMaintenanceTimeoutMs = 60000u;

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

bool IsHareServerWindowPresent() {
  return ::FindWindowW(WEASEL_IPC_WINDOW, nullptr) != nullptr;
}

struct PipeExchangeResult {
  MaintenanceAcquireStatus status = MaintenanceAcquireStatus::kServerUnreachable;
  bool request_sent = false;
  bool reply_received = false;
};

// Executes one overlapped ReadFile or WriteFile bounded by `deadline`.
// On timeout, cancels the pending IRP via CancelIoEx and waits for kernel
// completion before returning so the stack OVERLAPPED is never freed early (H5).
bool OverlappedPipeIoWithDeadline(HANDLE pipe,
                                  bool is_write,
                                  void* buf,
                                  DWORD len,
                                  ULONGLONG deadline,
                                  DWORD* out_transferred) {
  if (out_transferred)
    *out_transferred = 0;

  HANDLE ev = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!ev)
    return false;
  struct EventCloser {
    HANDLE h;
    ~EventCloser() {
      if (h)
        ::CloseHandle(h);
    }
  } ev_guard{ev};

  OVERLAPPED ov = {};
  ov.hEvent = ev;
  DWORD transferred = 0;
  BOOL ok = is_write ? ::WriteFile(pipe, buf, len, &transferred, &ov)
                     : ::ReadFile(pipe, buf, len, &transferred, &ov);
  if (!ok) {
    const DWORD err = ::GetLastError();
    if (err != ERROR_IO_PENDING)
      return false;
    const ULONGLONG now = ::GetTickCount64();
    const DWORD remain =
        (now >= deadline) ? 0u : static_cast<DWORD>(deadline - now);
    const DWORD wait_rc = ::WaitForSingleObject(ev, remain);
    if (wait_rc != WAIT_OBJECT_0) {
      ::CancelIoEx(pipe, &ov);
      // MUST wait for kernel completion before stack OVERLAPPED goes out of scope.
      ::GetOverlappedResult(pipe, &ov, &transferred, TRUE);
      return false;
    }
    if (!::GetOverlappedResult(pipe, &ov, &transferred, FALSE))
      return false;
  }
  if (out_transferred)
    *out_transferred = transferred;
  return transferred == len;
}

// Performs one checked overlapped named-pipe maintenance command exchange
// against HareServer using the existing wire format (PipeMessage -> DWORD),
// bounded by a single total deadline across connect, write, and read (H5).
PipeExchangeResult CheckedPipeMaintenanceExchange(
    WEASEL_IPC_COMMAND command,
    const std::wstring& pipe_name_override,
    DWORD total_timeout_ms) {
  PipeExchangeResult res;
  const std::wstring pipe_name =
      pipe_name_override.empty() ? weasel::GetPipeName() : pipe_name_override;
  if (pipe_name.empty())
    return res;

  const DWORD bounded_ms = total_timeout_ms == 0 ? kPipeConnectTimeoutMs
                                                 : total_timeout_ms;
  const ULONGLONG deadline = ::GetTickCount64() + bounded_ms;
  HANDLE pipe = INVALID_HANDLE_VALUE;
  for (;;) {
    pipe = ::CreateFileW(pipe_name.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                         nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (pipe != INVALID_HANDLE_VALUE)
      break;
    const DWORD err = ::GetLastError();
    if (err == ERROR_FILE_NOT_FOUND) {
      if (pipe_name_override.empty() && !IsHareServerWindowPresent()) {
        res.status = MaintenanceAcquireStatus::kServerAbsent;
        return res;
      }
      if (!pipe_name_override.empty()) {
        res.status = MaintenanceAcquireStatus::kServerAbsent;
        return res;
      }
      // Server window exists but pipe is not reachable: treat as unreachable.
      return res;
    }
    if (err == ERROR_PIPE_BUSY) {
      const ULONGLONG now = ::GetTickCount64();
      if (now >= deadline)
        return res;
      const DWORD remain = static_cast<DWORD>(deadline - now);
      ::WaitNamedPipeW(pipe_name.c_str(), remain > 250u ? 250u : remain);
      continue;
    }
    // Access denied or other transport error on an active pipe endpoint.
    return res;
  }

  struct PipeCloser {
    HANDLE h;
    ~PipeCloser() {
      if (h != INVALID_HANDLE_VALUE)
        ::CloseHandle(h);
    }
  } closer{pipe};

  DWORD mode = PIPE_READMODE_MESSAGE;
  if (!::SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr)) {
    return res;
  }

  weasel::PipeMessage req = {command, 0, 0};
  DWORD written = 0;
  if (!OverlappedPipeIoWithDeadline(pipe, true, &req, sizeof(req), deadline,
                                    &written)) {
    return res;
  }
  res.request_sent = true;

  DWORD response = 0;
  DWORD read_bytes = 0;
  if (!OverlappedPipeIoWithDeadline(pipe, false, &response, sizeof(response),
                                    deadline, &read_bytes)) {
    return res;
  }
  res.reply_received = true;
  res.status = MaintenanceAcquireStatus::kRunningOk;
  return res;
}

bool HasRequiredImportRimeApis(RimeApi* rime, RimeLeversApi* levers) {
  if (!rime || !RIME_PROVIDED(rime, run_task) ||
      !RIME_PROVIDED(rime, deploy_config_file) ||
      !RIME_PROVIDED(rime, config_open) || !RIME_PROVIDED(rime, config_close) ||
      !RIME_PROVIDED(rime, config_begin_list) ||
      !RIME_PROVIDED(rime, config_next) || !RIME_PROVIDED(rime, config_end)) {
    return false;
  }
  if (!levers || !RIME_PROVIDED(levers, restore_user_dict) ||
      !RIME_PROVIDED(levers, user_dict_iterator_init) ||
      !RIME_PROVIDED(levers, next_user_dict) ||
      !RIME_PROVIDED(levers, user_dict_iterator_destroy)) {
    return false;
  }
  return true;
}

enum class InstallationYamlState {
  kAbsent,
  kValid,
  kMalformed,
};

InstallationYamlState InspectInstallationYaml(const fs::path& target_root,
                                              std::string* out_id) {
  if (out_id)
    out_id->clear();
  const fs::path path = target_root / L"installation.yaml";
  const DWORD attrs = ::GetFileAttributesW(path.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES) {
    const DWORD err = ::GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
      return InstallationYamlState::kAbsent;
    return InstallationYamlState::kMalformed;
  }
  if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
      (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    return InstallationYamlState::kMalformed;
  }

  std::ifstream in(path, std::ios::binary);
  if (!in.is_open())
    return InstallationYamlState::kMalformed;

  std::string found_id;
  bool saw_id_key = false;
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (line.find('\0') != std::string::npos)
      return InstallationYamlState::kMalformed;
    if (line.rfind("installation_id:", 0) == 0) {
      if (saw_id_key)
        return InstallationYamlState::kMalformed;
      saw_id_key = true;
      std::string val = line.substr(16);
      const size_t first = val.find_first_not_of(" \t");
      if (first == std::string::npos)
        return InstallationYamlState::kMalformed;
      size_t last = val.find_last_not_of(" \t");
      val = val.substr(first, last - first + 1);
      if (val.size() >= 2 &&
          ((val.front() == '"' && val.back() == '"') ||
           (val.front() == '\'' && val.back() == '\''))) {
        val = val.substr(1, val.size() - 2);
      }
      if (val.empty())
        return InstallationYamlState::kMalformed;
      found_id = std::move(val);
    }
  }
  if (!saw_id_key || found_id.empty())
    return InstallationYamlState::kMalformed;
  if (out_id)
    *out_id = std::move(found_id);
  return InstallationYamlState::kValid;
}

bool VerifyDeployedConfiguration(RimeApi* rime) {
  if (!rime)
    return false;
  // Verify deployed default config has a readable schema_list.
  {
    RimeConfig def_cfg = {nullptr};
    if (!rime->config_open("default", &def_cfg))
      return false;
    RimeConfigIterator it = {};
    const bool has_list =
        rime->config_begin_list(&it, &def_cfg, "schema_list") != False;
    bool has_entry = false;
    if (has_list) {
      has_entry = rime->config_next(&it) != False;
      rime->config_end(&it);
    }
    rime->config_close(&def_cfg);
    if (!has_list || !has_entry)
      return false;
  }

  // Verify deployed weasel config is readable.
  {
    RimeConfig weasel_cfg = {nullptr};
    if (!rime->config_open("weasel", &weasel_cfg))
      return false;
    rime->config_close(&weasel_cfg);
  }
  return true;
}

bool VerifyDictionaryExistsViaLevers(RimeLeversApi* levers,
                                     const std::string& effective_db_name) {
  if (!levers)
    return false;
  RimeUserDictIterator iter = {nullptr, 0};
  if (!levers->user_dict_iterator_init(&iter))
    return false;

  struct IterGuard {
    RimeLeversApi* api;
    RimeUserDictIterator* it;
    ~IterGuard() { api->user_dict_iterator_destroy(it); }
  } guard{levers, &iter};

  const std::string norm_expected = NormalizeSnapshotDbName(effective_db_name);
  while (const char* dict = levers->next_user_dict(&iter)) {
    if (NormalizeSnapshotDbName(dict) == norm_expected)
      return true;
  }
  return false;
}

bool VerifyUserDbDestinationSafe(const fs::path& target_root,
                                 const fs::path& shared_dir,
                                 const std::string& effective_db_name,
                                 std::string* out_error) {
  if (!IsSafeSnapshotDbName(effective_db_name)) {
    if (out_error)
      *out_error = "unsafe_db_name";
    return false;
  }

  // Refuse unexpected pre-existing librime .temp.userdb directory/file, and
  // distinguish missing from access/I/O probe errors (M6).
  const fs::path temp_db = target_root / L".temp.userdb";
  const DWORD temp_attrs = ::GetFileAttributesW(temp_db.c_str());
  if (temp_attrs != INVALID_FILE_ATTRIBUTES) {
    if (out_error)
      *out_error = "unexpected_temp_userdb";
    return false;
  } else {
    const DWORD err = ::GetLastError();
    if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
      if (out_error)
        *out_error = "temp_userdb_probe_error";
      return false;
    }
  }

  const std::wstring db_folder_name =
      fs::u8path(effective_db_name).wstring() + L".userdb";

  // Verify destination <name>.userdb (if it exists) is a real directory and not
  // a reparse point or ordinary file; fail on access/I/O errors (M6).
  const fs::path db_dir = target_root / db_folder_name;
  const DWORD attrs = ::GetFileAttributesW(db_dir.c_str());
  if (attrs != INVALID_FILE_ATTRIBUTES) {
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
      if (out_error)
        *out_error = "unsafe_target_userdb";
      return false;
    }
  } else {
    const DWORD err = ::GetLastError();
    if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
      if (out_error)
        *out_error = "target_userdb_probe_error";
      return false;
    }
  }

  // M6: Reject conflicting shared-data userdb paths when shared_dir is known.
  if (!shared_dir.empty()) {
    const fs::path shared_db = shared_dir / db_folder_name;
    const DWORD shared_attrs = ::GetFileAttributesW(shared_db.c_str());
    if (shared_attrs != INVALID_FILE_ATTRIBUTES) {
      if (out_error)
        *out_error = "shared_userdb_conflict";
      return false;
    } else {
      const DWORD err = ::GetLastError();
      if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
        if (out_error)
          *out_error = "shared_userdb_probe_error";
        return false;
      }
    }
  }
  return true;
}

// H2: Opens the staged snapshot with FILE_SHARE_READ ONLY (denying write and
// delete/rename), verifies handle identity, SHA-256, byte size, and strict
// snapshot metadata (/db_name match), and returns the locked handle so the
// caller keeps it open across RimeLeversApi::restore_user_dict().
bool LockAndVerifyStagedSnapshot(const StagedSnapshotArtifact& snap,
                                 HANDLE* out_locked_handle,
                                 std::string* out_error) {
  if (out_locked_handle)
    *out_locked_handle = INVALID_HANDLE_VALUE;
  HANDLE h = ::CreateFileW(snap.staged_path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    if (out_error)
      *out_error = "staged_snapshot_open_failed";
    return false;
  }
  if (::GetFileType(h) != FILE_TYPE_DISK) {
    ::CloseHandle(h);
    if (out_error)
      *out_error = "staged_snapshot_not_disk_file";
    return false;
  }
  BY_HANDLE_FILE_INFORMATION fi = {};
  if (!::GetFileInformationByHandle(h, &fi) ||
      (fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
      (fi.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
      fi.nNumberOfLinks > 1u) {
    ::CloseHandle(h);
    if (out_error)
      *out_error = "staged_snapshot_unsafe_handle";
    return false;
  }
  if (snap.staged_identity.valid) {
    FileIdentity cur_id;
    cur_id.volume_serial = fi.dwVolumeSerialNumber;
    cur_id.index_high = fi.nFileIndexHigh;
    cur_id.index_low = fi.nFileIndexLow;
    cur_id.valid = true;
    if (cur_id != snap.staged_identity) {
      ::CloseHandle(h);
      if (out_error)
        *out_error = "staged_snapshot_identity_mismatch";
      return false;
    }
  }

  std::array<uint8_t, 32> sha = {};
  uint64_t size = 0;
  if (!ComputeFileSha256Streaming(h, kImportDefaultMaxOrdinaryBytes, nullptr,
                                  &sha, &size) ||
      size != snap.staged_size_bytes || sha != snap.staged_sha256) {
    ::CloseHandle(h);
    if (out_error)
      *out_error = "staged_snapshot_hash_mismatch";
    return false;
  }

  // Re-read bytes through the same locked handle to verify snapshot /db_name.
  LARGE_INTEGER zero = {};
  if (!::SetFilePointerEx(h, zero, nullptr, FILE_BEGIN)) {
    ::CloseHandle(h);
    if (out_error)
      *out_error = "staged_snapshot_seek_failed";
    return false;
  }
  std::string content(static_cast<size_t>(size), '\0');
  size_t off = 0;
  while (off < content.size()) {
    DWORD got = 0;
    const DWORD to_read = static_cast<DWORD>(
        (std::min<size_t>)(content.size() - off, 64u * 1024u));
    if (!::ReadFile(h, &content[off], to_read, &got, nullptr) || got == 0) {
      ::CloseHandle(h);
      if (out_error)
        *out_error = "staged_snapshot_reread_failed";
      return false;
    }
    off += got;
  }

  const SnapshotValidation meta =
      ValidateUserDictionarySnapshot(content, {}, true);
  if (!meta.ok ||
      NormalizeSnapshotDbName(meta.effective_db_name) !=
          NormalizeSnapshotDbName(snap.effective_db_name)) {
    ::CloseHandle(h);
    if (out_error)
      *out_error = "staged_snapshot_metadata_mismatch";
    return false;
  }

  if (out_locked_handle)
    *out_locked_handle = h;
  else
    ::CloseHandle(h);
  return true;
}

ImportResultStatus MapTransactionStatus(TransactionStatus st) {
  switch (st) {
    case TransactionStatus::kOk:
      return ImportResultStatus::kOk;
    case TransactionStatus::kCancelled:
      return ImportResultStatus::kCancelled;
    case TransactionStatus::kUnresolvedJournal:
      return ImportResultStatus::kUnresolvedJournal;
    case TransactionStatus::kSyncDirConflict:
      return ImportResultStatus::kSyncDirConflict;
    case TransactionStatus::kInsufficientSpace:
      return ImportResultStatus::kInsufficientSpace;
    case TransactionStatus::kRecoveryRequired:
      return ImportResultStatus::kRecoveryRequired;
    case TransactionStatus::kRolledBack:
      return ImportResultStatus::kRolledBack;
    default:
      return ImportResultStatus::kPreconditionFailed;
  }
}

}  // namespace

ImportMaintenanceGuard::ImportMaintenanceGuard(MaintenanceIpcHooks hooks)
    : hooks_(std::move(hooks)) {}

ImportMaintenanceGuard::~ImportMaintenanceGuard() { Release(); }

MaintenanceAcquireStatus ImportMaintenanceGuard::Acquire() {
  if (acquired_) {
    return reload_pending_ ? MaintenanceAcquireStatus::kServerAbsent
                           : MaintenanceAcquireStatus::kRunningOk;
  }

  const std::wstring mutex_name = hooks_.mutex_name.empty()
                                      ? std::wstring(L"HareDeployerMutex")
                                      : hooks_.mutex_name;
  mutex_ = ::CreateMutexW(nullptr, TRUE, mutex_name.c_str());
  if (!mutex_)
    return MaintenanceAcquireStatus::kBusy;
  if (::GetLastError() == ERROR_ALREADY_EXISTS) {
    ::CloseHandle(mutex_);
    mutex_ = nullptr;
    return MaintenanceAcquireStatus::kBusy;
  }
  if (hooks_.order_observer)
    hooks_.order_observer("mutex_acquired");

  MaintenanceAcquireStatus ipc_status = MaintenanceAcquireStatus::kServerAbsent;
  bool unknown_server_state = false;
  if (hooks_.start_maintenance) {
    ipc_status = hooks_.start_maintenance();
  } else {
    const PipeExchangeResult ex = CheckedPipeMaintenanceExchange(
        WEASEL_IPC_START_MAINTENANCE, hooks_.pipe_name_override,
        hooks_.io_timeout_ms);
    ipc_status = ex.status;
    unknown_server_state = ex.request_sent && !ex.reply_received;
  }

  if (ipc_status == MaintenanceAcquireStatus::kRunningOk) {
    acquired_ = true;
    maintenance_started_ = true;
    reload_pending_ = false;
    if (hooks_.order_observer)
      hooks_.order_observer("maintenance_started");
    return MaintenanceAcquireStatus::kRunningOk;
  }
  if (ipc_status == MaintenanceAcquireStatus::kServerAbsent) {
    acquired_ = true;
    maintenance_started_ = false;
    reload_pending_ = true;
    return MaintenanceAcquireStatus::kServerAbsent;
  }

  // Server unreachable or busy: release mutex immediately and fail.
  ::ReleaseMutex(mutex_);
  ::CloseHandle(mutex_);
  mutex_ = nullptr;
  if (hooks_.order_observer)
    hooks_.order_observer("mutex_released");

  // H5: If StartMaintenance was transmitted to the pipe but the reply timed
  // out or was lost, server state is unknown — attempt a bounded best-effort
  // EndMaintenance after releasing the mutex so HareServer is not left stuck.
  if (unknown_server_state) {
    const DWORD recovery_ms =
        hooks_.io_timeout_ms > 500u ? 500u : hooks_.io_timeout_ms;
    CheckedPipeMaintenanceExchange(WEASEL_IPC_END_MAINTENANCE,
                                   hooks_.pipe_name_override, recovery_ms);
    if (hooks_.order_observer)
      hooks_.order_observer("maintenance_recovery_end_attempted");
  }
  return ipc_status;
}

bool ImportMaintenanceGuard::Release() {
  if (!acquired_ && !mutex_)
    return true;

  const bool need_end = maintenance_started_;
  acquired_ = false;
  maintenance_started_ = false;

  // CRITICAL INVARIANT (SPEC 5.3): Release and close HareDeployerMutex BEFORE
  // requesting EndMaintenance() so HareServer can reload cleanly.
  if (mutex_) {
    ::ReleaseMutex(mutex_);
    ::CloseHandle(mutex_);
    mutex_ = nullptr;
    if (hooks_.order_observer)
      hooks_.order_observer("mutex_released");
  }

  if (!need_end)
    return true;

  bool end_ok = false;
  if (hooks_.end_maintenance) {
    end_ok = hooks_.end_maintenance();
  } else {
    const DWORD end_timeout_ms = hooks_.end_maintenance_timeout_ms == 0
                                     ? kPipeEndMaintenanceTimeoutMs
                                     : hooks_.end_maintenance_timeout_ms;
    const PipeExchangeResult ex = CheckedPipeMaintenanceExchange(
        WEASEL_IPC_END_MAINTENANCE, hooks_.pipe_name_override, end_timeout_ms);
    end_ok = (ex.status == MaintenanceAcquireStatus::kRunningOk);
  }
  if (hooks_.order_observer)
    hooks_.order_observer("maintenance_ended");
  return end_ok;
}

DictionaryRestoreResult RestoreSnapshots(
    const fs::path& target_root,
    const std::vector<StagedSnapshotArtifact>& staged_snapshots,
    RimeApi* rime,
    RimeLeversApi* levers,
    ImportFileTransaction* tx,
    const TransactionProgressCallback& progress,
    const ImportDeploymentFaults& faults,
    const fs::path& shared_dir) {
  DictionaryRestoreResult res;
  res.entries.reserve(staged_snapshots.size());
  for (const auto& s : staged_snapshots) {
    DictionaryRestoreEntry entry;
    entry.effective_db_name = s.effective_db_name;
    entry.source_relative_path = s.original_relative_path;
    res.entries.push_back(std::move(entry));
  }

  if (!HasRequiredImportRimeApis(rime, levers)) {
    res.all_ok = false;
    res.unattempted_count = res.entries.size();
    return res;
  }

  for (size_t i = 0; i < staged_snapshots.size(); ++i) {
    const auto& snap = staged_snapshots[i];
    auto& entry = res.entries[i];
    entry.attempted = true;

    auto fail_remaining = [&](const std::string& detail,
                              const std::string& journal_tag) {
      entry.restored = false;
      entry.error_detail = detail;
      if (tx && !tx->RecordDictionaryProgress(snap.effective_db_name,
                                              journal_tag)) {
        res.journal_failed = true;
      }
      res.all_ok = false;
      ++res.failed_count;
      res.unattempted_count = staged_snapshots.size() - (i + 1);
      for (size_t j = i + 1; j < staged_snapshots.size(); ++j) {
        if (tx && !res.journal_failed) {
          if (!tx->RecordDictionaryProgress(
                  staged_snapshots[j].effective_db_name, "UNATTEMPTED")) {
            res.journal_failed = true;
          }
        }
      }
    };

    std::string safety_err;
    if (!VerifyUserDbDestinationSafe(target_root, shared_dir,
                                     snap.effective_db_name, &safety_err)) {
      fail_remaining(safety_err, "FAILED:" + safety_err);
      return res;
    }

    if (faults.before_restore_hook) {
      faults.before_restore_hook(i, snap.staged_path);
    }

    if (faults.fail_restore_at_index && *faults.fail_restore_at_index == i) {
      fail_remaining("injected_restore_failure", "FAILED:injected");
      return res;
    }

    // H2: Lock staged snapshot denying write/delete, re-verify identity,
    // SHA-256, and /db_name, and keep handle open until restore_user_dict()
    // returns.
    HANDLE locked_snap = INVALID_HANDLE_VALUE;
    std::string verify_err;
    if (!LockAndVerifyStagedSnapshot(snap, &locked_snap, &verify_err)) {
      fail_remaining(verify_err, "FAILED:" + verify_err);
      return res;
    }
    struct LockedSnapCloser {
      HANDLE h;
      ~LockedSnapCloser() {
        if (h != INVALID_HANDLE_VALUE)
          ::CloseHandle(h);
      }
    } snap_lock{locked_snap};

    const std::string staged_utf8 = WideToUtf8(snap.staged_path.wstring());
    if (staged_utf8.empty() || !levers->restore_user_dict(staged_utf8.c_str())) {
      fail_remaining("restore_user_dict_returned_false", "FAILED:restore");
      return res;
    }

    if (!VerifyDictionaryExistsViaLevers(levers, snap.effective_db_name)) {
      fail_remaining("restored_dict_not_enumerated", "FAILED:verify_enum");
      return res;
    }

    entry.restored = true;
    ++res.restored_count;
    // H7: Check RecordDictionaryProgress(); if persisting journal state fails,
    // immediately halt remaining dictionary restores and escalate to recovery.
    if (tx && !tx->RecordDictionaryProgress(snap.effective_db_name,
                                            "RESTORED")) {
      res.all_ok = false;
      res.journal_failed = true;
      res.unattempted_count = staged_snapshots.size() - (i + 1);
      return res;
    }
    if (progress) {
      progress({"dictionaries", i + 1, staged_snapshots.size(), false});
    }
  }

  res.all_ok = true;
  return res;
}

ImportResult ExecuteImportWithRime(
    const ImportPlan& plan,
    RimeApi* rime,
    RimeLeversApi* levers,
    const fs::path& configured_sync_dir,
    const std::atomic<bool>* cancel,
    const TransactionProgressCallback& progress,
    const ImportDeploymentHooks& hooks) {
  ImportResult out;

  // 1. Verify required Rime & levers function pointers.
  if (!HasRequiredImportRimeApis(rime, levers)) {
    out.status = ImportResultStatus::kPreconditionFailed;
    out.failure_phase = "rime_api";
    out.error_detail = "required_rime_or_levers_api_missing";
    return out;
  }

  // 2. Validate existing Hare installation.yaml if present (refuse malformed).
  std::string prior_install_id;
  if (plan.target_exists) {
    const InstallationYamlState inst_state =
        InspectInstallationYaml(plan.target_root, &prior_install_id);
    if (inst_state == InstallationYamlState::kMalformed) {
      out.status = ImportResultStatus::kPreconditionFailed;
      out.failure_phase = "installation_identity";
      out.error_detail = "malformed_existing_installation_yaml";
      return out;
    }
  }

  // 3. Stage selected files/snapshots and create retained backups BEFORE
  //    acquiring server maintenance mode.
  ImportFileTransaction tx;
  const TransactionOutcome stage_out = tx.StageAndBackup(
      plan, configured_sync_dir, cancel, progress, hooks.faults.tx_faults);
  out.backup_dir = stage_out.backup_dir;
  out.journal_path = stage_out.journal_path;
  out.affected_paths = stage_out.affected_paths;
  out.files_backed_up = stage_out.files_backed_up;
  if (stage_out.status != TransactionStatus::kOk) {
    out.status = MapTransactionStatus(stage_out.status);
    out.failure_phase = "staging";
    out.error_detail = stage_out.error_detail;
    out.recovery_required =
        (out.status == ImportResultStatus::kRecoveryRequired);
    return out;
  }

  // 4. Acquire maintenance guard (HareDeployerMutex + checked IPC exchange).
  ImportMaintenanceGuard guard(hooks.maintenance);
  const MaintenanceAcquireStatus maint_status = guard.Acquire();
  if (maint_status == MaintenanceAcquireStatus::kBusy) {
    const TransactionOutcome fin =
        tx.Finalize("ROLLED_BACK", true, hooks.faults.tx_faults);
    if (fin.status == TransactionStatus::kRecoveryRequired) {
      out.status = ImportResultStatus::kRecoveryRequired;
      out.failure_phase = "maintenance";
      out.error_detail = "deployer_mutex_busy;journal_finalize_failed";
      out.recovery_required = true;
      return out;
    }
    out.status = ImportResultStatus::kBusy;
    out.failure_phase = "maintenance";
    out.error_detail = "deployer_mutex_busy";
    return out;
  }
  if (maint_status == MaintenanceAcquireStatus::kServerUnreachable) {
    const TransactionOutcome fin =
        tx.Finalize("ROLLED_BACK", true, hooks.faults.tx_faults);
    if (fin.status == TransactionStatus::kRecoveryRequired) {
      out.status = ImportResultStatus::kRecoveryRequired;
      out.failure_phase = "maintenance";
      out.error_detail = "hare_server_unreachable;journal_finalize_failed";
      out.recovery_required = true;
      return out;
    }
    out.status = ImportResultStatus::kServerUnreachable;
    out.failure_phase = "maintenance";
    out.error_detail = "hare_server_unreachable";
    return out;
  }
  out.reload_pending = guard.IsReloadPending();

  // 5. Publish staged regular files.
  const TransactionOutcome pub_out = tx.Publish(progress, hooks.faults.tx_faults);
  out.files_published = pub_out.files_published;
  out.affected_paths = pub_out.affected_paths;
  if (pub_out.status != TransactionStatus::kOk) {
    guard.Release();
    if (pub_out.status == TransactionStatus::kRolledBack) {
      // H7: Publication rolled back cleanly before deployment started; now
      // durably seal terminal STATE=ROLLED_BACK (escalating if write fails).
      const TransactionOutcome fin =
          tx.Finalize("ROLLED_BACK", true, hooks.faults.tx_faults);
      if (fin.status == TransactionStatus::kRecoveryRequired) {
        out.status = ImportResultStatus::kRecoveryRequired;
        out.failure_phase = "publication";
        out.error_detail = pub_out.error_detail + ";journal_finalize_failed";
        out.recovery_required = true;
        return out;
      }
    }
    out.status = MapTransactionStatus(pub_out.status);
    out.failure_phase = "publication";
    out.error_detail = pub_out.error_detail;
    out.recovery_required =
        (out.status == ImportResultStatus::kRecoveryRequired);
    return out;
  }

  const bool had_published_files = (pub_out.files_published > 0);
  bool deployment_started = false;

  auto rollback_published_and_redeploy = [&](const std::string& phase,
                                             const std::string& detail) {
    const TransactionOutcome rb = tx.Rollback(hooks.faults.tx_faults);
    out.affected_paths = rb.affected_paths;
    if (rb.status != TransactionStatus::kRolledBack) {
      guard.Release();
      out.status = ImportResultStatus::kRecoveryRequired;
      out.failure_phase = phase;
      out.error_detail = detail + ";rollback_failed:" + rb.error_detail;
      out.recovery_required = true;
      return;
    }

    // H3: Redeploy and re-verify restored original configuration whenever
    // files were published (including add-only imports!) and deployment started.
    bool redeploy_ok = !hooks.faults.fail_rollback_redeploy;
    if (redeploy_ok && had_published_files && deployment_started) {
      redeploy_ok =
          (rime->run_task("workspace_update") != False) &&
          (rime->deploy_config_file("weasel.yaml", "config_version") != False) &&
          VerifyDeployedConfiguration(rime);
    }
    guard.Release();
    if (!redeploy_ok) {
      tx.Finalize("RECOVERY_REQUIRED", false, hooks.faults.tx_faults);
      out.status = ImportResultStatus::kRecoveryRequired;
      out.failure_phase = phase;
      out.error_detail = detail + ";redeploy_original_failed";
      out.recovery_required = true;
      return;
    }

    // H7: Only seal terminal STATE=ROLLED_BACK after BOTH file rollback AND
    // original config redeploy + verification succeeded.
    const TransactionOutcome rb_fin =
        tx.Finalize("ROLLED_BACK", true, hooks.faults.tx_faults);
    if (rb_fin.status == TransactionStatus::kRecoveryRequired) {
      out.status = ImportResultStatus::kRecoveryRequired;
      out.failure_phase = phase;
      out.error_detail = detail + ";journal_rollback_finalize_failed";
      out.recovery_required = true;
      return;
    }

    out.status = ImportResultStatus::kRolledBack;
    out.failure_phase = phase;
    out.error_detail = detail;
    out.files_published = 0;
  };

  // 6. Run installation_update and verify Hare installation_id created/preserved.
  if (progress) {
    progress({"deployment", 0, 2, false});
  }
  deployment_started = true;
  if (!rime->run_task("installation_update")) {
    rollback_published_and_redeploy("installation_update",
                                    "installation_update_failed");
    return out;
  }
  std::string current_install_id;
  if (InspectInstallationYaml(plan.target_root, &current_install_id) !=
          InstallationYamlState::kValid ||
      current_install_id.empty() ||
      (!prior_install_id.empty() && current_install_id != prior_install_id)) {
    rollback_published_and_redeploy("installation_update",
                                    "installation_id_missing_or_changed");
    return out;
  }
  out.installation_id = current_install_id;

  // 7. For published config/asset changes, run checked workspace_update +
  //    weasel.yaml deployment and verify deployed configs.
  if (pub_out.files_published > 0) {
    if (progress) {
      progress({"deployment", 1, 2, false});
    }
    const bool ws_ok = !hooks.faults.fail_workspace_update &&
                       (rime->run_task("workspace_update") != False);
    if (!ws_ok) {
      rollback_published_and_redeploy("deployment", "workspace_update_failed");
      return out;
    }
    const bool weasel_ok =
        !hooks.faults.fail_weasel_deploy &&
        (rime->deploy_config_file("weasel.yaml", "config_version") != False);
    if (!weasel_ok) {
      rollback_published_and_redeploy("deployment", "weasel_deploy_failed");
      return out;
    }
    if (!VerifyDeployedConfiguration(rime)) {
      rollback_published_and_redeploy("deployment",
                                      "deployed_config_verification_failed");
      return out;
    }
    if (progress) {
      progress({"deployment", 2, 2, false});
    }
  }

  // 8. Restore validated staged *.userdb.txt snapshots through librime levers.
  if (!tx.StagedSnapshots().empty()) {
    const DictionaryRestoreResult d_res =
        RestoreSnapshots(plan.target_root, tx.StagedSnapshots(), rime, levers,
                         &tx, progress, hooks.faults, hooks.shared_dir);
    out.dictionaries_restored = d_res.restored_count;
    out.dictionaries_failed = d_res.failed_count;
    out.dictionaries_unattempted = d_res.unattempted_count;
    out.dictionary_entries = d_res.entries;

    if (!d_res.all_ok) {
      if (d_res.journal_failed) {
        tx.Finalize("RECOVERY_REQUIRED", false, hooks.faults.tx_faults);
        guard.Release();
        out.status = ImportResultStatus::kRecoveryRequired;
        out.failure_phase = "dictionaries";
        out.error_detail = "dictionary_journal_write_failed";
        out.recovery_required = true;
        return out;
      }
      const TransactionOutcome pfin =
          tx.Finalize("PARTIAL_DICT", false, hooks.faults.tx_faults);
      guard.Release();
      if (pfin.status == TransactionStatus::kRecoveryRequired) {
        out.status = ImportResultStatus::kRecoveryRequired;
        out.failure_phase = "dictionaries";
        out.error_detail = "partial_dictionary_import;journal_finalize_failed";
        out.recovery_required = true;
        return out;
      }
      out.status = ImportResultStatus::kPartialDictionaryImport;
      out.failure_phase = "dictionaries";
      out.error_detail = "partial_dictionary_import";
      return out;
    }
  }

  // 9. Commit journal, recycle discarded staging artifacts, release guard.
  const TransactionOutcome fin =
      tx.Finalize("COMMITTED", true, hooks.faults.tx_faults);
  out.cleanup_pending = fin.cleanup_pending;
  const bool end_ok = guard.Release();
  if (!end_ok && !out.reload_pending) {
    out.reload_pending = true;
  }

  if (fin.status != TransactionStatus::kOk) {
    out.status = ImportResultStatus::kRecoveryRequired;
    out.failure_phase = "finalize";
    out.error_detail = fin.error_detail;
    out.recovery_required = true;
    return out;
  }

  out.status = ImportResultStatus::kOk;
  return out;
}

}  // namespace hare
