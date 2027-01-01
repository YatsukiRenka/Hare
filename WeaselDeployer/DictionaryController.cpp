// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "DictionaryController.h"

#include "ConfigurationPanel.h"
#include "UserDictionaryService.h"
#include "UserDictionarySnapshot.h"

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <fstream>
#include <utility>

namespace hare {

namespace {

constexpr uintmax_t kMaxTextSnapshotValidationBytes = 64ULL * 1024ULL * 1024ULL;

bool EndsWithCaseInsensitive(std::wstring_view text, std::wstring_view suffix) {
  if (text.size() < suffix.size())
    return false;
  const size_t offset = text.size() - suffix.size();
  for (size_t i = 0; i < suffix.size(); ++i) {
    if (std::towlower(text[offset + i]) != std::towlower(suffix[i]))
      return false;
  }
  return true;
}

bool HasRequiredDictLeversApis(RimeLeversApi* levers) {
  return RIME_PROVIDED(levers, user_dict_iterator_init) &&
         RIME_PROVIDED(levers, next_user_dict) &&
         RIME_PROVIDED(levers, user_dict_iterator_destroy) &&
         RIME_PROVIDED(levers, backup_user_dict) &&
         RIME_PROVIDED(levers, restore_user_dict) &&
         RIME_PROVIDED(levers, export_user_dict) &&
         RIME_PROVIDED(levers, import_user_dict);
}

bool ReadFileBounded(const std::filesystem::path& path,
                     std::string* out_data,
                     std::string* out_diag) {
  if (!out_data)
    return false;
  out_data->clear();
  std::error_code ec;
  const uintmax_t sz = std::filesystem::file_size(path, ec);
  if (ec || sz == 0 || sz > kMaxTextSnapshotValidationBytes) {
    if (out_diag) {
      *out_diag = ec ? "failed_to_stat_snapshot"
                     : (sz == 0 ? "snapshot_empty" : "snapshot_too_large");
    }
    return false;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) {
    if (out_diag)
      *out_diag = "failed_to_open_snapshot";
    return false;
  }
  out_data->resize(static_cast<size_t>(sz));
  in.read(out_data->data(), static_cast<std::streamsize>(sz));
  if (!in || static_cast<uintmax_t>(in.gcount()) != sz) {
    out_data->clear();
    if (out_diag)
      *out_diag = "failed_to_read_snapshot";
    return false;
  }
  return true;
}

std::filesystem::path DefaultSyncDir(RimeApi* rime,
                                     const std::filesystem::path& bound_dir) {
  if (rime && RIME_PROVIDED(rime, get_user_data_sync_dir)) {
    char buf[MAX_PATH] = {};
    rime->get_user_data_sync_dir(buf, _countof(buf));
    if (buf[0] != '\0') {
      return std::filesystem::path(ConfigurationCoordinator::Utf8ToWide(buf));
    }
  }
  if (!bound_dir.empty()) {
    return bound_dir / L"sync";
  }
  return {};
}

bool IsRegularExistingFile(const std::filesystem::path& path) {
  if (path.empty())
    return false;
  std::error_code ec;
  return std::filesystem::exists(path, ec) &&
         std::filesystem::is_regular_file(path, ec);
}

bool IsExistingDirectory(const std::filesystem::path& path) {
  if (path.empty())
    return false;
  std::error_code ec;
  return std::filesystem::exists(path, ec) &&
         std::filesystem::is_directory(path, ec);
}

}  // namespace

DictionaryResult ExecuteDictionaryOperationWithRime(
    const DictionaryRequest& request,
    RimeApi* rime,
    RimeLeversApi* levers,
    const std::filesystem::path& bound_user_dir,
    const DictionaryExecutionHooks& hooks) {
  DictionaryResult result;
  result.operation = request.operation;

  if (hooks.check_user_dir_unchanged && !hooks.check_user_dir_unchanged()) {
    result.status_code = "dict_user_dir_changed";
    result.diagnostic = "user_dir_changed";
    return result;
  }

  if (!rime || !HasRequiredDictLeversApis(levers)) {
    result.status_code = "dict_levers_unavailable";
    result.diagnostic = "levers_api_unavailable";
    return result;
  }

  // Validate request arguments strictly before acquiring maintenance.
  switch (request.operation) {
    case DictionaryOperationKind::kRefresh:
      break;
    case DictionaryOperationKind::kBackup:
      if (request.dict_name.empty()) {
        result.status_code = "dict_selection_required";
        result.diagnostic = "empty_dict_name";
        return result;
      }
      break;
    case DictionaryOperationKind::kRestore: {
      if (!IsRegularExistingFile(request.file_path)) {
        result.status_code = "dict_invalid_snapshot";
        result.diagnostic = "snapshot_file_missing_or_directory";
        return result;
      }
      const std::wstring filename = request.file_path.filename().wstring();
      if (EndsWithCaseInsensitive(filename, L".userdb.txt")) {
        std::string content;
        std::string read_diag;
        if (!ReadFileBounded(request.file_path, &content, &read_diag)) {
          result.status_code = "dict_invalid_snapshot";
          result.diagnostic = read_diag;
          return result;
        }
        const SnapshotValidation val = ValidateUserDictionarySnapshot(
            content, {}, /*strict_import_checks=*/false);
        if (!val.ok) {
          result.status_code = "dict_invalid_snapshot";
          result.diagnostic = "invalid_userdb_txt_snapshot";
          return result;
        }
      }
      break;
    }
    case DictionaryOperationKind::kExport:
      if (request.dict_name.empty()) {
        result.status_code = "dict_selection_required";
        result.diagnostic = "empty_dict_name";
        return result;
      }
      if (request.file_path.empty() || IsExistingDirectory(request.file_path)) {
        result.status_code = "dict_invalid_destination";
        result.diagnostic = "invalid_export_destination";
        return result;
      }
      break;
    case DictionaryOperationKind::kImport:
      if (request.dict_name.empty()) {
        result.status_code = "dict_selection_required";
        result.diagnostic = "empty_dict_name";
        return result;
      }
      if (!IsRegularExistingFile(request.file_path)) {
        result.status_code = "dict_invalid_source";
        result.diagnostic = "import_source_missing_or_directory";
        return result;
      }
      break;
  }

  ImportMaintenanceGuard guard(hooks.maintenance);
  const MaintenanceAcquireStatus acq = guard.Acquire();
  if (acq == MaintenanceAcquireStatus::kBusy) {
    result.status_code = "dict_maintenance_busy";
    result.diagnostic = "maintenance_busy";
    return result;
  }
  if (acq == MaintenanceAcquireStatus::kServerUnreachable) {
    result.status_code = "dict_server_unreachable";
    result.diagnostic = "server_unreachable";
    return result;
  }

  std::string diag;
  bool op_ok = false;
  try {
    if (RIME_PROVIDED(rime, run_task)) {
      rime->run_task("installation_update");
    }

    result.sync_dir = hooks.resolve_sync_dir
                          ? hooks.resolve_sync_dir(rime)
                          : DefaultSyncDir(rime, bound_user_dir);

    switch (request.operation) {
      case DictionaryOperationKind::kRefresh: {
        op_ok = ListUserDicts(levers, &result.dictionaries, &diag);
        if (op_ok) {
          result.has_dictionaries = true;
          result.status_code =
              result.dictionaries.empty() ? "dict_empty" : "dict_refreshed";
        } else {
          result.status_code = "dict_list_failed";
        }
        break;
      }
      case DictionaryOperationKind::kBackup: {
        op_ok = BackupUserDict(levers, request.dict_name, &diag);
        if (op_ok) {
          result.status_code = "dict_backup_ok";
          if (!result.sync_dir.empty()) {
            result.snapshot_path =
                result.sync_dir /
                (ConfigurationCoordinator::Utf8ToWide(request.dict_name) +
                 L".userdb.txt");
          }
        } else {
          result.status_code = "dict_backup_failed";
        }
        break;
      }
      case DictionaryOperationKind::kRestore: {
        op_ok = RestoreUserDict(levers, request.file_path, &diag);
        if (op_ok) {
          result.status_code = "dict_restore_ok";
          result.snapshot_path = request.file_path;
          std::string list_diag;
          if (ListUserDicts(levers, &result.dictionaries, &list_diag)) {
            result.has_dictionaries = true;
          } else {
            result.list_refresh_failed = true;
            if (!list_diag.empty()) {
              diag = list_diag;
            }
          }
        } else {
          result.status_code = "dict_restore_failed";
        }
        break;
      }
      case DictionaryOperationKind::kExport: {
        int count = 0;
        op_ok = ExportUserDict(levers, request.dict_name, request.file_path,
                               &count, &diag);
        if (op_ok) {
          if (!IsRegularExistingFile(request.file_path)) {
            op_ok = false;
            result.status_code = "dict_export_file_lost";
            diag = "exported_file_missing";
          } else {
            result.record_count = count;
            result.snapshot_path = request.file_path;
            result.status_code = "dict_export_ok";
          }
        } else {
          result.status_code = "dict_export_failed";
        }
        break;
      }
      case DictionaryOperationKind::kImport: {
        int count = 0;
        op_ok = ImportUserDict(levers, request.dict_name, request.file_path,
                               &count, &diag);
        if (op_ok) {
          result.record_count = count;
          result.snapshot_path = request.file_path;
          result.status_code = "dict_import_ok";
          std::string list_diag;
          if (ListUserDicts(levers, &result.dictionaries, &list_diag)) {
            result.has_dictionaries = true;
          } else {
            result.list_refresh_failed = true;
            if (!list_diag.empty()) {
              diag = list_diag;
            }
          }
        } else {
          result.status_code = "dict_import_failed";
        }
        break;
      }
    }
  } catch (const std::exception& ex) {
    result.ok = false;
    result.status_code = "dict_operation_failed";
    result.diagnostic =
        ex.what() && *ex.what() ? ex.what() : "dictionary_exception";
    const bool released_ok = guard.Release();
    result.reload_pending = guard.IsReloadPending();
    result.reload_failed = !released_ok;
    return result;
  } catch (...) {
    result.ok = false;
    result.status_code = "dict_operation_failed";
    result.diagnostic = "dictionary_unknown_exception";
    const bool released_ok = guard.Release();
    result.reload_pending = guard.IsReloadPending();
    result.reload_failed = !released_ok;
    return result;
  }

  result.ok = op_ok;
  result.diagnostic = diag;

  const bool released_ok = guard.Release();
  result.reload_pending = guard.IsReloadPending();
  result.reload_failed = !released_ok;
  if (result.reload_failed && result.ok && result.diagnostic.empty()) {
    result.diagnostic = "end_maintenance_failed";
  }
  return result;
}

DictionaryController::DictionaryController(
    DictionaryControllerCallbacks callbacks)
    : callbacks_(std::move(callbacks)), alive_(std::make_shared<bool>(true)) {}

bool DictionaryController::IsDictInCatalog(const std::string& dict_name) const {
  if (dict_name.empty())
    return false;
  return std::find(snapshot_.dictionaries.begin(), snapshot_.dictionaries.end(),
                   dict_name) != snapshot_.dictionaries.end();
}

void DictionaryController::SelectDictionary(const std::string& dict_name) {
  if (snapshot_.busy)
    return;
  if (dict_name.empty() || IsDictInCatalog(dict_name)) {
    if (dict_name != snapshot_.selected_dict) {
      snapshot_.pending_confirm.reset();
    }
    snapshot_.selected_dict = dict_name;
    EmitState();
  }
}

bool DictionaryController::Refresh() {
  DictionaryRequest req;
  req.operation = DictionaryOperationKind::kRefresh;
  return SubmitOperation(std::move(req));
}

bool DictionaryController::BackupSelected() {
  if (!IsDictInCatalog(snapshot_.selected_dict)) {
    ReportLocalError(DictionaryOperationKind::kBackup,
                     "dict_selection_required");
    return false;
  }
  DictionaryRequest req;
  req.operation = DictionaryOperationKind::kBackup;
  req.dict_name = snapshot_.selected_dict;
  return SubmitOperation(std::move(req));
}

bool DictionaryController::ExportSelected(
    const std::filesystem::path& dest_path) {
  if (!IsDictInCatalog(snapshot_.selected_dict)) {
    ReportLocalError(DictionaryOperationKind::kExport,
                     "dict_selection_required");
    return false;
  }
  if (dest_path.empty())
    return false;
  DictionaryRequest req;
  req.operation = DictionaryOperationKind::kExport;
  req.dict_name = snapshot_.selected_dict;
  req.file_path = dest_path;
  return SubmitOperation(std::move(req));
}

bool DictionaryController::StageRestoreConfirmation(
    const std::filesystem::path& snapshot_path) {
  if (snapshot_.busy || snapshot_path.empty())
    return false;
  DictionaryPendingConfirmation pending;
  pending.operation = DictionaryOperationKind::kRestore;
  pending.file_path = snapshot_path;
  snapshot_.pending_confirm = std::move(pending);
  EmitState();
  return true;
}

bool DictionaryController::StageImportConfirmation(
    const std::filesystem::path& src_path) {
  if (snapshot_.busy || src_path.empty())
    return false;
  if (!IsDictInCatalog(snapshot_.selected_dict)) {
    ReportLocalError(DictionaryOperationKind::kImport,
                     "dict_selection_required");
    return false;
  }
  DictionaryPendingConfirmation pending;
  pending.operation = DictionaryOperationKind::kImport;
  pending.dict_name = snapshot_.selected_dict;
  pending.file_path = src_path;
  snapshot_.pending_confirm = std::move(pending);
  EmitState();
  return true;
}

void DictionaryController::CancelPendingConfirmation() {
  if (!snapshot_.pending_confirm.has_value())
    return;
  snapshot_.pending_confirm.reset();
  EmitState();
}

bool DictionaryController::ConfirmPendingOperation() {
  if (!snapshot_.pending_confirm.has_value())
    return false;
  const DictionaryPendingConfirmation pending = *snapshot_.pending_confirm;
  snapshot_.pending_confirm.reset();

  DictionaryRequest req;
  req.operation = pending.operation;
  req.dict_name = pending.dict_name;
  req.file_path = pending.file_path;
  if (req.operation == DictionaryOperationKind::kImport) {
    if (pending.dict_name != snapshot_.selected_dict ||
        !IsDictInCatalog(req.dict_name)) {
      ReportLocalError(req.operation, "dict_selection_mismatch");
      return false;
    }
  }
  return SubmitOperation(std::move(req));
}

bool DictionaryController::SubmitOperation(DictionaryRequest request) {
  if (snapshot_.busy ||
      (callbacks_.is_external_busy && callbacks_.is_external_busy()) ||
      (callbacks_.worker && callbacks_.worker->IsBusy())) {
    ReportLocalError(request.operation, "busy_conflict");
    return false;
  }
  if (!callbacks_.worker || !callbacks_.rime) {
    ReportLocalError(request.operation, "dict_unavailable");
    return false;
  }

  snapshot_.busy = true;
  snapshot_.loading = (request.operation == DictionaryOperationKind::kRefresh);
  snapshot_.pending_confirm.reset();
  if (callbacks_.on_busy_changed)
    callbacks_.on_busy_changed(true, "dict");
  EmitState();

  auto result = std::make_shared<DictionaryResult>();
  result->operation = request.operation;
  result->status_code = "dict_operation_failed";
  std::weak_ptr<bool> weak_alive = alive_;
  SettingsRime* rime = callbacks_.rime;

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSettingsDeploy,
      [rime, req = std::move(request), result]() {
        *result = rime->RunDictionaryOperation(req);
      },
      [this, weak_alive, result](bool work_ok) {
        if (weak_alive.expired())
          return;
        if (!work_ok && result->ok) {
          result->ok = false;
          result->status_code = "dict_operation_failed";
          result->diagnostic = "worker_exception";
        }
        snapshot_.busy = false;
        snapshot_.loading = false;
        if (callbacks_.on_busy_changed)
          callbacks_.on_busy_changed(false, "");
        HandleOperationResult(*result);
      },
      /*exclusive=*/true);

  if (submitted == SettingsSubmitResult::kAccepted) {
    return true;
  }

  snapshot_.busy = false;
  snapshot_.loading = false;
  if (callbacks_.on_busy_changed)
    callbacks_.on_busy_changed(false, "");
  ReportLocalError(result->operation,
                   submitted == SettingsSubmitResult::kBusy
                       ? "busy_conflict"
                       : "dict_unavailable");
  return false;
}

void DictionaryController::HandleOperationResult(
    const DictionaryResult& result) {
  if (!result.sync_dir.empty()) {
    snapshot_.sync_dir = result.sync_dir;
  }
  if (result.has_dictionaries) {
    const std::string prev = snapshot_.selected_dict;
    snapshot_.dictionaries = result.dictionaries;
    snapshot_.loaded = true;
    if (!prev.empty() && IsDictInCatalog(prev)) {
      snapshot_.selected_dict = prev;
    } else if (!snapshot_.dictionaries.empty()) {
      snapshot_.selected_dict = snapshot_.dictionaries.front();
    } else {
      snapshot_.selected_dict.clear();
    }
  } else if (result.operation == DictionaryOperationKind::kRefresh &&
             result.ok) {
    snapshot_.loaded = true;
  }

  snapshot_.has_result = true;
  snapshot_.last_ok = result.ok;
  snapshot_.last_operation = result.operation;
  snapshot_.last_status_code = result.status_code;
  snapshot_.last_record_count = result.record_count;
  snapshot_.last_snapshot_path = result.snapshot_path;
  snapshot_.last_diagnostic = result.diagnostic;
  snapshot_.reload_pending = result.reload_pending;
  snapshot_.reload_failed = result.reload_failed;
  snapshot_.list_refresh_failed = result.list_refresh_failed;
  EmitState();
}

void DictionaryController::ReportLocalError(DictionaryOperationKind op,
                                            const std::string& status_code,
                                            const std::string& diagnostic) {
  snapshot_.has_result = true;
  snapshot_.last_ok = false;
  snapshot_.last_operation = op;
  snapshot_.last_status_code = status_code;
  snapshot_.last_record_count.reset();
  snapshot_.last_snapshot_path.clear();
  snapshot_.last_diagnostic = diagnostic;
  snapshot_.reload_pending = false;
  snapshot_.reload_failed = false;
  snapshot_.list_refresh_failed = false;
  EmitState();
}

void DictionaryController::EmitState() {
  if (callbacks_.on_state_changed) {
    callbacks_.on_state_changed(snapshot_);
  }
}

void DictionaryController::InvalidateCatalog(bool schedule_deferred_refresh) {
  snapshot_.loaded = false;
  snapshot_.pending_confirm.reset();
  if (schedule_deferred_refresh) {
    deferred_refresh_ = true;
  }
  EmitState();
}

void DictionaryController::FlushDeferredWork() {
  if (!deferred_refresh_ || snapshot_.busy || snapshot_.loading ||
      (callbacks_.is_external_busy && callbacks_.is_external_busy()) ||
      (callbacks_.worker && callbacks_.worker->IsBusy())) {
    return;
  }
  deferred_refresh_ = false;
  Refresh();
}

void DictionaryController::Shutdown() {
  deferred_refresh_ = false;
  alive_.reset();
}

}  // namespace hare
