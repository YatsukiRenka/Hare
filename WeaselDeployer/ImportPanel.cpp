// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "ImportPanel.h"

#include <algorithm>
#include <cstring>
#include <set>
#include <sstream>
#include <utility>

namespace fs = std::filesystem;

namespace hare {

namespace {

bool ParsePositiveUint64(const std::wstring& text, uint64_t* out) {
  if (!out || text.empty() || text.size() > 20u)
    return false;
  uint64_t value = 0;
  for (wchar_t ch : text) {
    if (ch < L'0' || ch > L'9')
      return false;
    const uint64_t digit = static_cast<uint64_t>(ch - L'0');
    if (value > ((std::numeric_limits<uint64_t>::max)() - digit) / 10u)
      return false;
    value = value * 10u + digit;
  }
  if (value == 0)
    return false;
  *out = value;
  return true;
}

std::wstring FieldVal(const SkinFields& fields, const wchar_t* key) {
  const auto it = fields.find(key);
  return it == fields.end() ? std::wstring() : it->second;
}

bool HasKey(const SkinFields& fields, const wchar_t* key) {
  return fields.find(key) != fields.end();
}

std::wstring AsciiToWide(const std::string& s) {
  std::wstring out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    out.push_back(c < 128u ? static_cast<wchar_t>(c) : L'?');
  }
  return out;
}

bool WideToAsciiToken(const std::wstring& w, std::string* out) {
  if (!out)
    return false;
  out->clear();
  if (w.empty() || w.size() > 128u)
    return false;
  for (wchar_t ch : w) {
    const bool ok = (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') ||
                    (ch >= L'0' && ch <= L'9') || ch == L'_' || ch == L'-';
    if (!ok)
      return false;
    out->push_back(static_cast<char>(ch));
  }
  return true;
}

const wchar_t* CategoryKeyWide(ImportCategory cat) {
  switch (cat) {
    case ImportCategory::kConfig:
      return L"config";
    case ImportCategory::kDicts:
      return L"dicts";
    case ImportCategory::kLua:
      return L"lua";
    case ImportCategory::kOpenCC:
      return L"opencc";
    case ImportCategory::kGram:
      return L"gram";
    case ImportCategory::kSkins:
      return L"skins";
    case ImportCategory::kSnapshots:
      return L"snapshots";
  }
  return L"config";
}

bool ParseCategoriesCsv(const std::wstring& csv,
                        ImportOptions* opts,
                        std::wstring* normalized_csv) {
  if (!opts || !normalized_csv)
    return false;
  opts->include_config = false;
  opts->include_dicts = false;
  opts->include_lua = false;
  opts->include_opencc = false;
  opts->include_gram = false;
  opts->include_skins = false;
  opts->include_snapshots = false;
  normalized_csv->clear();

  if (csv.empty())
    return true;

  std::set<std::wstring> seen;
  size_t pos = 0;
  while (pos <= csv.size()) {
    const size_t comma = csv.find(L',', pos);
    const std::wstring token =
        (comma == std::wstring::npos) ? csv.substr(pos)
                                      : csv.substr(pos, comma - pos);
    if (token.empty() || !seen.insert(token).second)
      return false;

    if (token == L"config")
      opts->include_config = true;
    else if (token == L"dicts")
      opts->include_dicts = true;
    else if (token == L"lua")
      opts->include_lua = true;
    else if (token == L"opencc")
      opts->include_opencc = true;
    else if (token == L"gram")
      opts->include_gram = true;
    else if (token == L"skins")
      opts->include_skins = true;
    else if (token == L"snapshots")
      opts->include_snapshots = true;
    else
      return false;

    if (comma == std::wstring::npos)
      break;
    pos = comma + 1;
  }

  static const wchar_t* const kOrder[] = {
      L"config", L"dicts", L"opencc", L"skins", L"snapshots", L"lua", L"gram"};
  for (const wchar_t* key : kOrder) {
    if (seen.count(key)) {
      if (!normalized_csv->empty())
        normalized_csv->push_back(L',');
      normalized_csv->append(key);
    }
  }
  return true;
}

const wchar_t* MapScanErrorCode(ImportScanStatus st) {
  switch (st) {
    case ImportScanStatus::kOk:
      return L"";
    case ImportScanStatus::kSourceUnavailable:
      return L"import_source_unavailable";
    case ImportScanStatus::kSourceUnsafe:
      return L"import_source_unsafe";
    case ImportScanStatus::kTargetUnavailable:
    case ImportScanStatus::kTargetUnsafe:
      return L"import_target_error";
    case ImportScanStatus::kTargetSharesWeaselDir:
      return L"import_shared_dir";
    case ImportScanStatus::kRootsOverlap:
      return L"import_source_overlap";
    case ImportScanStatus::kUnsupportedVolume:
      return L"import_volume_unsupported";
    case ImportScanStatus::kCancelled:
      return L"import_cancelled";
    case ImportScanStatus::kLimitExceeded:
      return L"import_source_limit_exceeded";
    case ImportScanStatus::kEnumerationError:
    default:
      return L"import_source_unavailable";
  }
}

const wchar_t* MapResultCode(const ImportResult& res, size_t skipped_files) {
  switch (res.status) {
    case ImportResultStatus::kOk:
      if (res.reload_pending)
        return L"import_ok_reload_pending";
      if (skipped_files > 0)
        return L"import_ok_with_skipped";
      return L"import_ok";
    case ImportResultStatus::kCancelled:
      return L"import_cancelled";
    case ImportResultStatus::kBusy:
      return L"import_busy";
    case ImportResultStatus::kServerUnreachable:
      return L"import_server_unreachable";
    case ImportResultStatus::kUnresolvedJournal:
      return L"import_unresolved_journal";
    case ImportResultStatus::kSyncDirConflict:
      return L"import_target_error";
    case ImportResultStatus::kInsufficientSpace:
      return L"import_space_insufficient";
    case ImportResultStatus::kPreconditionFailed:
      if (res.failure_phase == "installation_identity")
        return L"import_invalid_installation";
      if (res.error_detail == "source_root_changed" ||
          res.error_detail == "target_root_changed" ||
          res.error_detail == "source_file_hash_changed" ||
          res.error_detail == "source_file_identity_changed" ||
          res.error_detail == "target_modified_before_backup") {
        return L"import_plan_expired";
      }
      return L"import_rolled_back";
    case ImportResultStatus::kRolledBack:
      if (res.failure_phase == "deployment" ||
          res.failure_phase == "installation_update") {
        return L"import_deploy_failed";
      }
      return L"import_rolled_back";
    case ImportResultStatus::kPartialDictionaryImport:
      return L"partial_dictionary_import";
    case ImportResultStatus::kRecoveryRequired:
    default:
      return L"recovery_required";
  }
}

std::wstring MapPhaseToWire(const std::string& phase) {
  if (phase == "scanning")
    return L"scanning";
  if (phase == "staging")
    return L"staging";
  if (phase == "backup")
    return L"backup";
  if (phase == "publishing")
    return L"publishing";
  if (phase == "deployment" || phase == "deploying")
    return L"deploying";
  if (phase == "dictionaries" || phase == "restoring_dicts")
    return L"restoring_dicts";
  if (phase == "reloading")
    return L"reloading";
  return L"staging";
}

std::wstring MapSkippedReasonToUiKey(const std::string& reason) {
  if (reason == "excluded_raw_userdb_dir" ||
      reason == "excluded_raw_database_file") {
    return L"raw_userdb";
  }
  if (reason == "excluded_machine_or_distribution_file")
    return L"machine_state";
  if (reason == "excluded_backup_or_temp")
    return L"temp_or_backup";
  if (reason == "reparse_point" || reason == "multi_link")
    return L"reparse_point";
  if (reason == "empty_placeholder")
    return L"empty_placeholder";
  if (reason == "invalid_yaml")
    return L"invalid_yaml";
  if (reason == "invalid_snapshot")
    return L"invalid_snapshot";
  if (reason == "invalid_skin")
    return L"invalid_skin";
  if (reason == "replacer_snapshot")
    return L"replacer_excluded";
  if (reason == "hard_excluded")
    return L"compiled_build";
  if (reason == "unrecognized_type" || reason == "unrecognized_dir" ||
      reason == "unreferenced_yaml") {
    return L"unsupported_type";
  }
  return AsciiToWide(reason);
}

bool DirectoryExistsAccessible(const fs::path& dir) {
  if (dir.empty())
    return false;
  const DWORD attrs = ::GetFileAttributesW(dir.c_str());
  return attrs != INVALID_FILE_ATTRIBUTES &&
         (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
         (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

}  // namespace

bool AssembleFullSettingsPageHtml(const std::string& shell_html,
                                  const std::string& skin_css,
                                  const std::string& skin_html,
                                  const std::string& skin_js,
                                  const std::string& import_css,
                                  const std::string& import_html,
                                  const std::string& import_js,
                                  std::string* out_html,
                                  size_t max_bytes) {
  if (!out_html)
    return false;
  out_html->clear();

  std::string intermediate;
  if (!AssembleSettingsPageHtml(shell_html, skin_css, skin_html, skin_js,
                                &intermediate)) {
    return false;
  }

  static constexpr const char* kImportCssMarker = "/* __IMPORT_PANEL_CSS__ */";
  static constexpr const char* kImportHtmlMarker =
      "<!-- __IMPORT_PANEL_HTML__ -->";
  static constexpr const char* kImportJsMarker = "/* __IMPORT_PANEL_JS__ */";

  auto replace_once = [&](const char* marker,
                          const std::string& replacement) -> bool {
    const size_t pos = intermediate.find(marker);
    if (pos == std::string::npos)
      return false;
    if (intermediate.find(marker, pos + std::strlen(marker)) !=
        std::string::npos) {
      return false;
    }
    intermediate.replace(pos, std::strlen(marker), replacement);
    return true;
  };

  if (!replace_once(kImportCssMarker, import_css) ||
      !replace_once(kImportHtmlMarker, import_html) ||
      !replace_once(kImportJsMarker, import_js)) {
    return false;
  }

  if (intermediate.size() > max_bytes) {
    return false;
  }

  *out_html = std::move(intermediate);
  return true;
}

bool ValidateImportVerbFields(const std::wstring& verb,
                              const SkinFields& fields,
                              std::string* out_error) {
  uint64_t req_id = 0;
  if (!HasKey(fields, L"request") ||
      !ParsePositiveUint64(FieldVal(fields, L"request"), &req_id)) {
    if (out_error)
      *out_error = "Missing or invalid positive decimal request ID";
    return false;
  }

  auto check_only = [&](const std::set<std::wstring>& allowed) -> bool {
    for (const auto& kv : fields) {
      if (allowed.count(kv.first) == 0) {
        if (out_error)
          *out_error = "Disallowed field for import verb";
        return false;
      }
    }
    return true;
  };

  if (verb == L"import.info")
    return check_only({L"request"});
  if (verb == L"import.pick")
    return check_only({L"request"});
  if (verb == L"import.scan")
    return check_only({L"request", L"source", L"categories", L"conflict"});
  if (verb == L"import.details")
    return check_only({L"request", L"plan", L"page"});
  if (verb == L"import.commit")
    return check_only({L"request", L"plan", L"confirm", L"trustLua"});
  if (verb == L"import.cancel")
    return check_only({L"request", L"operation"});

  if (out_error)
    *out_error = "Unknown import message verb";
  return false;
}

ImportPanelController::ImportPanelController(ImportPanelHostCallbacks callbacks)
    : callbacks_(std::move(callbacks)),
      alive_(std::make_shared<std::atomic<bool>>(true)) {}

ImportPanelController::~ImportPanelController() { Shutdown(); }

void ImportPanelController::CancelActiveForShutdown() {
  if (active_cancel_)
    active_cancel_->store(true, std::memory_order_release);
}

void ImportPanelController::Shutdown() {
  if (alive_)
    alive_->store(false);
  if (active_cancel_)
    active_cancel_->store(true, std::memory_order_release);
  InvalidateActivePlan();
  picked_sources_.clear();
  active_operation_id_.clear();
  active_cancellable_ = false;
}

void ImportPanelController::InvalidateActivePlan() {
  active_plan_.reset();
  active_plan_source_token_.clear();
  active_plan_categories_csv_.clear();
  active_detail_rows_.clear();
}

void ImportPanelController::SendProtocolError(uint64_t request_id) {
  if (!callbacks_.post_message)
    return;
  SkinFields f;
  f[L"request"] = std::to_wstring(request_id);
  f[L"ok"] = L"0";
  f[L"code"] = L"import_protocol_error";
  callbacks_.post_message(EncodeSkinMessage(L"import.result", f));
}

void ImportPanelController::SendImportErrorResult(
    uint64_t request_id,
    const std::string& operation_id,
    const wchar_t* code) {
  if (!callbacks_.post_message)
    return;
  SkinFields f;
  f[L"request"] = std::to_wstring(request_id);
  f[L"operation"] = AsciiToWide(operation_id);
  f[L"ok"] = L"0";
  f[L"code"] = code ? code : L"import_rolled_back";
  f[L"recoveryRequired"] = L"0";
  f[L"reloadPending"] = L"0";
  callbacks_.post_message(EncodeSkinMessage(L"import.result", f));
}

void ImportPanelController::PostProgressToUi(
    const std::string& operation_id,
    const TransactionProgress& progress) {
  auto alive = alive_;
  auto post_msg = callbacks_.post_message;
  const std::wstring op_w = AsciiToWide(operation_id);
  const std::wstring phase_w = MapPhaseToWire(progress.phase);
  const size_t completed = progress.completed;
  const size_t total = progress.total;
  const bool cancellable = progress.cancellable;

  auto deliver = [this, alive, post_msg, operation_id, op_w, phase_w, completed,
                  total, cancellable]() {
    if (!alive || !alive->load())
      return;
    if (active_operation_id_ == operation_id) {
      active_cancellable_ = cancellable;
    }
    if (!post_msg)
      return;
    SkinFields f;
    f[L"operation"] = op_w;
    f[L"phase"] = phase_w;
    f[L"completed"] = std::to_wstring(completed);
    f[L"total"] = std::to_wstring(total);
    f[L"cancellable"] = cancellable ? L"1" : L"0";
    post_msg(EncodeSkinMessage(L"import.progress", f));
  };

  if (callbacks_.synchronous_workers_for_test || !callbacks_.post_ui_task) {
    deliver();
  } else {
    callbacks_.post_ui_task(std::move(deliver));
  }
}

SkinWorkerSubmitStatus ImportPanelController::SubmitJob(
    std::function<void()> work,
    std::function<void(bool)> on_done) {
  if (callbacks_.synchronous_workers_for_test) {
    bool ok = true;
    try {
      if (work)
        work();
    } catch (...) {
      ok = false;
    }
    if (on_done)
      on_done(ok);
    return SkinWorkerSubmitStatus::kAccepted;
  }
  if (!callbacks_.submit_worker_job)
    return SkinWorkerSubmitStatus::kUnavailable;
  return callbacks_.submit_worker_job(std::move(work), std::move(on_done));
}

bool ImportPanelController::HandleMessage(const std::wstring& raw_message) {
  const size_t sep = raw_message.find(kSkinWireSeparator);
  const std::wstring raw_verb = raw_message.substr(0, sep);
  if (raw_verb.size() < 7u || raw_verb.compare(0, 7, L"import.") != 0) {
    return false;
  }

  std::wstring verb;
  SkinFields fields;
  std::string err;
  if (!ParseSkinMessageStrict(raw_message, &verb, &fields, &err) ||
      !ValidateImportVerbFields(verb, fields, &err)) {
    uint64_t req = 0;
    ParsePositiveUint64(FieldVal(fields, L"request"), &req);
    SendProtocolError(req);
    return true;
  }

  uint64_t request_id = 0;
  ParsePositiveUint64(FieldVal(fields, L"request"), &request_id);

  if (verb == L"import.info") {
    HandleInfo(request_id);
  } else if (verb == L"import.pick") {
    HandlePick(request_id);
  } else if (verb == L"import.scan") {
    HandleScan(request_id, fields);
  } else if (verb == L"import.details") {
    HandleDetails(request_id, fields);
  } else if (verb == L"import.commit") {
    HandleCommit(request_id, fields);
  } else if (verb == L"import.cancel") {
    HandleCancel(request_id, fields);
  } else {
    SendProtocolError(request_id);
  }
  return true;
}

void ImportPanelController::HandleInfo(uint64_t request_id) {
  const UserDirectoryResolution target =
      callbacks_.resolve_target_dir ? callbacks_.resolve_target_dir()
                                    : ResolveHareUserDirectory();
  const UserDirectoryResolution weasel =
      callbacks_.resolve_weasel_source_dir
          ? callbacks_.resolve_weasel_source_dir()
          : ResolveWeaselImportSource();

  bool target_exists = false;
  bool shared = false;
  bool unresolved_journal = false;
  std::wstring unresolved_display;
  std::wstring err_code;

  if (!target.ok()) {
    err_code = L"import_target_error";
  } else {
    target_exists = DirectoryExistsAccessible(target.path);
    if (weasel.ok() && PathsOverlapOrdinal(target.path, weasel.path)) {
      shared = true;
      err_code = L"import_shared_dir";
    }
    if (target_exists) {
      const UnresolvedJournalScanResult jscan =
          InspectUnresolvedImportJournals(target.path);
      if (jscan.BlocksCommit()) {
        unresolved_journal = true;
        if (!jscan.journals.empty()) {
          unresolved_display = jscan.journals.front().parent_path().wstring();
        } else {
          unresolved_display = (target.path / L".hare-import").wstring();
        }
        if (err_code.empty())
          err_code = L"import_unresolved_journal";
      }
    }
  }

  const bool source_available =
      weasel.ok() && DirectoryExistsAccessible(weasel.path);
  const bool can_import = target.ok() && !shared && !unresolved_journal;

  if (callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"targetDisplay"] = target.ok() ? target.path.wstring() : L"";
    out[L"targetOrigin"] =
        (target.origin == UserDirectoryOrigin::kExplicit) ? L"explicit"
                                                          : L"default";
    out[L"targetExists"] = target_exists ? L"1" : L"0";
    out[L"sourceDisplay"] = weasel.ok() ? weasel.path.wstring() : L"";
    out[L"sourceAvailable"] = source_available ? L"1" : L"0";
    out[L"shared"] = shared ? L"1" : L"0";
    out[L"unresolvedJournal"] = unresolved_journal ? L"1" : L"0";
    out[L"unresolvedBackupDisplay"] = unresolved_display;
    out[L"canImport"] = can_import ? L"1" : L"0";
    out[L"code"] = err_code;
    callbacks_.post_message(EncodeSkinMessage(L"import.info", out));
  }
}

void ImportPanelController::HandlePick(uint64_t request_id) {
  if (callbacks_.is_host_busy && callbacks_.is_host_busy()) {
    SendImportErrorResult(request_id, "", L"import_busy");
    return;
  }
  if (!callbacks_.pick_import_folder) {
    if (callbacks_.post_message) {
      SkinFields out;
      out[L"request"] = std::to_wstring(request_id);
      out[L"source"] = L"";
      out[L"display"] = L"";
      out[L"code"] = L"import_pick_cancelled";
      callbacks_.post_message(EncodeSkinMessage(L"import.source", out));
    }
    return;
  }

  auto alive = alive_;
  auto run_picker = [this, alive, request_id]() {
    if (!alive || !alive->load())
      return;
    fs::path picked;
    const bool ok = callbacks_.pick_import_folder(&picked) && !picked.empty();
    if (!alive->load())
      return;

    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    if (!ok) {
      out[L"source"] = L"";
      out[L"display"] = L"";
      out[L"code"] = L"import_pick_cancelled";
    } else {
      const std::string token = "folder_" + GenerateImportTokenHex(12);
      picked_sources_[token] = picked;
      InvalidateActivePlan();
      out[L"source"] = AsciiToWide(token);
      out[L"display"] = picked.wstring();
      out[L"code"] = L"";
    }
    if (callbacks_.post_message) {
      callbacks_.post_message(EncodeSkinMessage(L"import.source", out));
    }
  };

  // Post picker onto UI thread after message dispatch returns so modal dialog
  // execution does not re-enter message handling.
  if (callbacks_.synchronous_workers_for_test || !callbacks_.post_ui_task) {
    run_picker();
  } else if (!callbacks_.post_ui_task(std::move(run_picker))) {
    SendImportErrorResult(request_id, "", L"import_pick_cancelled");
  }
}

void ImportPanelController::HandleScan(uint64_t request_id,
                                       const SkinFields& fields) {
  if (callbacks_.is_host_busy && callbacks_.is_host_busy()) {
    SendImportErrorResult(request_id, "", L"import_busy");
    return;
  }

  std::string source_token;
  if (!WideToAsciiToken(FieldVal(fields, L"source"), &source_token)) {
    SendProtocolError(request_id);
    return;
  }

  ImportOptions opts;
  std::wstring norm_categories;
  if (!HasKey(fields, L"categories") ||
      !ParseCategoriesCsv(FieldVal(fields, L"categories"), &opts,
                          &norm_categories)) {
    SendProtocolError(request_id);
    return;
  }

  const std::wstring conflict_w = FieldVal(fields, L"conflict");
  if (conflict_w == L"keep") {
    opts.conflict_policy = ConflictPolicy::kKeep;
  } else if (conflict_w == L"replace") {
    opts.conflict_policy = ConflictPolicy::kReplace;
  } else {
    SendProtocolError(request_id);
    return;
  }

  const UserDirectoryResolution target =
      callbacks_.resolve_target_dir ? callbacks_.resolve_target_dir()
                                    : ResolveHareUserDirectory();
  const UserDirectoryResolution weasel =
      callbacks_.resolve_weasel_source_dir
          ? callbacks_.resolve_weasel_source_dir()
          : ResolveWeaselImportSource();

  if (!target.ok()) {
    SendImportErrorResult(request_id, "", L"import_target_error");
    return;
  }

  // H6: Detect mid-session external user-directory configuration drift.
  if (callbacks_.resolve_live_target_dir) {
    const UserDirectoryResolution live = callbacks_.resolve_live_target_dir();
    if (!live.ok() || !PathsEqualOrdinal(live.path, target.path)) {
      InvalidateActivePlan();
      SendImportErrorResult(request_id, "", L"import_target_changed");
      return;
    }
  }

  ImportSource src;
  src.target_dir = target.path;
  src.shared_dir = callbacks_.shared_dir;
  if (weasel.ok())
    src.official_weasel_dir_override = weasel.path;
  else
    src.official_weasel_dir_override = fs::path();
  src.available_bytes_override = callbacks_.available_bytes_override_for_test;

  if (source_token == "weasel") {
    src.kind = ImportSourceKind::kOfficialWeasel;
    if (!weasel.ok()) {
      SendImportErrorResult(request_id, "", L"import_source_unavailable");
      return;
    }
    src.source_dir = weasel.path;
  } else {
    const auto it = picked_sources_.find(source_token);
    if (it == picked_sources_.end()) {
      SendImportErrorResult(request_id, "", L"import_source_unavailable");
      return;
    }
    src.kind = ImportSourceKind::kFolder;
    src.source_dir = it->second;
  }

  // Invalidate any prior plan before scanning.
  InvalidateActivePlan();

  const std::string op_id = "scan_" + GenerateImportTokenHex(8);
  auto cancel = std::make_shared<std::atomic<bool>>(false);
  auto scan_res = std::make_shared<ImportScanResult>();
  auto alive = alive_;

  active_operation_id_ = op_id;
  active_cancel_ = cancel;
  active_cancellable_ = true;

  if (callbacks_.set_host_busy)
    callbacks_.set_host_busy(true, L"import");

  const SkinWorkerSubmitStatus submitted = SubmitJob(
      [this, src, opts, cancel, scan_res, op_id]() {
        PostProgressToUi(op_id, {"scanning", 0, 0, true});
        *scan_res = ScanImport(src, opts, cancel.get());
      },
      [this, alive, request_id, op_id, source_token, norm_categories,
       conflict_w, scan_res](bool work_ok) {
        if (!alive || !alive->load())
          return;
        active_operation_id_.clear();
        active_cancel_.reset();
        active_cancellable_ = false;
        if (callbacks_.set_host_busy)
          callbacks_.set_host_busy(false, L"");

        if (!work_ok) {
          SendImportErrorResult(request_id, op_id, L"import_source_unavailable");
          return;
        }
        if (scan_res->status != ImportScanStatus::kOk) {
          SendImportErrorResult(request_id, op_id,
                                MapScanErrorCode(scan_res->status));
          return;
        }

        const ImportPlan& plan = scan_res->plan;
        active_plan_ = plan;
        active_plan_source_token_ = source_token;
        active_plan_categories_csv_ = norm_categories;
        RebuildDetailRows(plan);

        const size_t total_count =
            plan.total_selected_files + plan.total_selected_snapshots;
        const bool leveldb_only =
            (total_count == 0 && plan.saw_raw_userdb &&
             plan.snapshots.empty());

        SkinFields out;
        out[L"request"] = std::to_wstring(request_id);
        out[L"ok"] = L"1";
        out[L"code"] = L"";
        out[L"plan"] = AsciiToWide(plan.plan_id);
        out[L"source"] = AsciiToWide(source_token);
        out[L"sourceDisplay"] = plan.source_root.wstring();
        out[L"targetDisplay"] = plan.target_root.wstring();
        out[L"categories"] = norm_categories;
        out[L"conflict"] = conflict_w;

        static const ImportCategory kAllCats[] = {
            ImportCategory::kConfig,   ImportCategory::kDicts,
            ImportCategory::kOpenCC,   ImportCategory::kSkins,
            ImportCategory::kSnapshots, ImportCategory::kLua,
            ImportCategory::kGram};
        for (ImportCategory c : kAllCats) {
          const std::wstring key = CategoryKeyWide(c);
          const auto it = plan.category_summary.find(c);
          const size_t cnt = (it != plan.category_summary.end())
                                 ? it->second.file_count
                                 : 0u;
          const uint64_t bytes = (it != plan.category_summary.end())
                                     ? it->second.total_bytes
                                     : 0ULL;
          const size_t conf = (it != plan.category_summary.end())
                                  ? it->second.conflict_count
                                  : 0u;
          out[L"cat." + key + L".count"] = std::to_wstring(cnt);
          out[L"cat." + key + L".bytes"] = std::to_wstring(bytes);
          out[L"cat." + key + L".conflicts"] = std::to_wstring(conf);
        }

        out[L"totalCount"] = std::to_wstring(total_count);
        out[L"selectedFiles"] = std::to_wstring(plan.total_selected_files);
        out[L"selectedSnapshots"] =
            std::to_wstring(plan.total_selected_snapshots);
        out[L"totalBytes"] = std::to_wstring(plan.total_selected_bytes);
        out[L"conflicts"] = std::to_wstring(plan.conflict_count);
        out[L"replacements"] = std::to_wstring(plan.replacement_count);
        out[L"excluded"] = std::to_wstring(plan.excluded.size());
        out[L"invalid"] = std::to_wstring(plan.invalid_items.size());
        out[L"missingDeps"] = std::to_wstring(plan.missing_dependencies.size());
        out[L"requiredBytes"] = std::to_wstring(plan.required_bytes);
        out[L"availableBytes"] = std::to_wstring(plan.available_bytes);
        out[L"spaceSufficient"] = plan.has_insufficient_space ? L"0" : L"1";
        out[L"requiresLuaTrust"] =
            (plan.lua_trust_required || plan.options.include_lua) ? L"1" : L"0";
        out[L"leveldbOnly"] = leveldb_only ? L"1" : L"0";
        out[L"canCommit"] = plan.can_commit ? L"1" : L"0";
        out[L"backupPreview"] =
            (plan.target_root / L".hare-import" / L"<timestamp>").wstring();

        if (callbacks_.post_message) {
          callbacks_.post_message(EncodeSkinMessage(L"import.plan", out));
        }
      });

  if (submitted != SkinWorkerSubmitStatus::kAccepted) {
    active_operation_id_.clear();
    active_cancel_.reset();
    active_cancellable_ = false;
    if (callbacks_.set_host_busy)
      callbacks_.set_host_busy(false, L"");
    SendImportErrorResult(
        request_id, op_id,
        submitted == SkinWorkerSubmitStatus::kBusy ? L"import_busy"
                                                   : L"import_source_unavailable");
  }
}

void ImportPanelController::RebuildDetailRows(const ImportPlan& plan) {
  active_detail_rows_.clear();

  for (const auto& f : plan.files) {
    DetailRow row;
    row.category = CategoryKeyWide(f.category);
    row.relative_path = f.relative_path;
    row.size_bytes = f.size_bytes;
    if (f.will_skip) {
      if (f.target_state == DestinationFileState::kPresentIdentical) {
        row.action = L"identical_skip";
      } else if (f.is_empty_placeholder) {
        row.action = L"keep_skip";
        row.reason = L"empty_placeholder";
      } else {
        row.action = L"keep_skip";
      }
    } else if (f.will_replace) {
      row.action = L"replace";
    } else {
      row.action = L"add";
    }
    active_detail_rows_.push_back(std::move(row));
  }

  for (const auto& s : plan.snapshots) {
    DetailRow row;
    row.category = L"snapshots";
    row.relative_path = s.relative_path;
    row.size_bytes = s.size_bytes;
    row.action = L"merge";
    active_detail_rows_.push_back(std::move(row));
  }

  for (const auto& dep : plan.missing_dependencies) {
    DetailRow row;
    row.category = L"config";
    row.relative_path = dep;
    row.size_bytes = 0;
    row.action = L"missing_dep";
    active_detail_rows_.push_back(std::move(row));
  }

  for (const auto& inv : plan.invalid_items) {
    DetailRow row;
    row.category = L"invalid";
    row.relative_path = inv.relative_path;
    row.size_bytes = 0;
    row.action = L"invalid";
    row.reason = MapSkippedReasonToUiKey(inv.reason);
    active_detail_rows_.push_back(std::move(row));
  }

  for (const auto& ex : plan.excluded) {
    if (ex.reason == "identical" || ex.reason == "conflict_keep" ||
        ex.reason == "empty_placeholder") {
      continue;  // Already represented in plan.files rows above.
    }
    DetailRow row;
    row.category = L"excluded";
    row.relative_path = ex.relative_path;
    row.size_bytes = 0;
    row.action = L"excluded";
    row.reason = MapSkippedReasonToUiKey(ex.reason);
    active_detail_rows_.push_back(std::move(row));
  }
}

void ImportPanelController::HandleDetails(uint64_t request_id,
                                          const SkinFields& fields) {
  std::string plan_id;
  uint64_t page = 0;
  if (!WideToAsciiToken(FieldVal(fields, L"plan"), &plan_id) ||
      !ParsePositiveUint64(FieldVal(fields, L"page"), &page)) {
    SendProtocolError(request_id);
    return;
  }

  if (!active_plan_ || active_plan_->plan_id != plan_id) {
    if (callbacks_.post_message) {
      SkinFields out;
      out[L"request"] = std::to_wstring(request_id);
      out[L"ok"] = L"0";
      out[L"code"] = L"import_plan_expired";
      out[L"plan"] = AsciiToWide(plan_id);
      out[L"page"] = L"1";
      out[L"totalPages"] = L"1";
      out[L"count"] = L"0";
      callbacks_.post_message(EncodeSkinMessage(L"import.details", out));
    }
    return;
  }

  const size_t total = active_detail_rows_.size();
  const size_t total_pages =
      total == 0 ? 1u
                 : (total + kImportDetailsPageSize - 1u) /
                       kImportDetailsPageSize;
  const size_t clamped_page =
      static_cast<size_t>((std::min<uint64_t>)(page, total_pages));
  const size_t start = (clamped_page - 1u) * kImportDetailsPageSize;
  const size_t end = (std::min)(start + kImportDetailsPageSize, total);

  SkinFields out;
  out[L"request"] = std::to_wstring(request_id);
  out[L"ok"] = L"1";
  out[L"code"] = L"";
  out[L"plan"] = AsciiToWide(plan_id);
  out[L"page"] = std::to_wstring(clamped_page);
  out[L"totalPages"] = std::to_wstring(total_pages);
  out[L"totalItems"] = std::to_wstring(total);
  out[L"count"] = std::to_wstring(end - start);

  for (size_t i = start; i < end; ++i) {
    const auto& r = active_detail_rows_[i];
    const std::wstring idx = std::to_wstring(i - start);
    out[L"cat." + idx] = r.category;
    out[L"path." + idx] = r.relative_path;
    out[L"size." + idx] = std::to_wstring(r.size_bytes);
    out[L"action." + idx] = r.action;
    out[L"reason." + idx] = r.reason;
  }

  if (callbacks_.post_message) {
    callbacks_.post_message(EncodeSkinMessage(L"import.details", out));
  }
}

void ImportPanelController::HandleCommit(uint64_t request_id,
                                         const SkinFields& fields) {
  if (callbacks_.is_host_busy && callbacks_.is_host_busy()) {
    SendImportErrorResult(request_id, "", L"import_busy");
    return;
  }

  std::string plan_id;
  if (!WideToAsciiToken(FieldVal(fields, L"plan"), &plan_id)) {
    SendProtocolError(request_id);
    return;
  }
  const std::wstring confirm = FieldVal(fields, L"confirm");
  const std::wstring trust_lua = FieldVal(fields, L"trustLua");
  if (confirm != L"1" || (trust_lua != L"0" && trust_lua != L"1")) {
    SendProtocolError(request_id);
    return;
  }

  if (!active_plan_ || active_plan_->plan_id != plan_id) {
    SendImportErrorResult(request_id, "", L"import_plan_expired");
    return;
  }

  // H6: Re-check live registry resolution before commit; if the configured
  // Hare user directory drifted mid-session, invalidate plan and refuse commit.
  if (callbacks_.resolve_live_target_dir) {
    const UserDirectoryResolution bound =
        callbacks_.resolve_target_dir ? callbacks_.resolve_target_dir()
                                      : ResolveHareUserDirectory();
    const UserDirectoryResolution live = callbacks_.resolve_live_target_dir();
    if (!bound.ok() || !live.ok() ||
        !PathsEqualOrdinal(live.path, bound.path)) {
      InvalidateActivePlan();
      SendImportErrorResult(request_id, "", L"import_target_changed");
      return;
    }
  }

  if (!active_plan_->can_commit) {
    SendImportErrorResult(request_id, "",
                          active_plan_->has_insufficient_space
                              ? L"import_space_insufficient"
                              : L"import_plan_expired");
    return;
  }
  if ((active_plan_->lua_trust_required || active_plan_->options.include_lua) &&
      trust_lua != L"1") {
    SendImportErrorResult(request_id, "", L"import_lua_trust_required");
    return;
  }

  // Block commit if Skin tab holds an unsaved draft and the plan modifies
  // skins or configuration (SPEC 6.1).
  const bool touches_skin_or_config =
      active_plan_->category_summary.count(ImportCategory::kSkins) > 0 ||
      active_plan_->category_summary.count(ImportCategory::kConfig) > 0;
  if (touches_skin_or_config && callbacks_.has_dirty_skin_draft &&
      callbacks_.has_dirty_skin_draft()) {
    SendImportErrorResult(request_id, "", L"import_skin_draft_dirty");
    return;
  }

  // H6: Block commit if ANY Stage 8/9 workspace (Symbols, Plugins, Schemas,
  // Appearance, General, Advanced) holds an unsaved draft affecting targets
  // modified by this import plan!
  if (callbacks_.check_dirty_config_drafts) {
    const std::string dirty_ws =
        callbacks_.check_dirty_config_drafts(*active_plan_);
    if (!dirty_ws.empty()) {
      SendImportErrorResult(request_id, "", L"import_config_draft_dirty");
      return;
    }
  }

  if (!callbacks_.execute_import) {
    SendImportErrorResult(request_id, "", L"import_rolled_back");
    return;
  }

  // M8: Invalidate queued Skin thumbnail/preview ticks before mutating files.
  if (callbacks_.before_import_commit) {
    callbacks_.before_import_commit();
  }

  // Consume & invalidate the plan immediately so duplicate commits are rejected
  const ImportPlan plan_copy = *active_plan_;
  size_t skipped_count = 0;
  for (const auto& f : plan_copy.files) {
    if (f.will_skip)
      ++skipped_count;
  }
  InvalidateActivePlan();

  const std::string op_id = "commit_" + GenerateImportTokenHex(8);
  auto cancel = std::make_shared<std::atomic<bool>>(false);
  auto result_box = std::make_shared<ImportResult>();
  auto alive = alive_;
  auto exec_fn = callbacks_.execute_import;

  active_operation_id_ = op_id;
  active_cancel_ = cancel;
  active_cancellable_ = true;

  if (callbacks_.set_host_busy)
    callbacks_.set_host_busy(true, L"import");

  const SkinWorkerSubmitStatus submitted = SubmitJob(
      [this, plan_copy, cancel, result_box, op_id, exec_fn]() {
        *result_box = exec_fn(
            plan_copy, cancel.get(),
            [this, op_id](const TransactionProgress& prog) {
              PostProgressToUi(op_id, prog);
            });
      },
      [this, alive, request_id, op_id, skipped_count, result_box](bool work_ok) {
        if (!alive || !alive->load())
          return;
        active_operation_id_.clear();
        active_cancel_.reset();
        active_cancellable_ = false;
        if (callbacks_.set_host_busy)
          callbacks_.set_host_busy(false, L"");

        if (!work_ok) {
          SendImportErrorResult(request_id, op_id, L"recovery_required");
          return;
        }

        const ImportResult& res = *result_box;
        const bool ok = (res.status == ImportResultStatus::kOk);
        const wchar_t* code = MapResultCode(res, skipped_count);

        SkinFields out;
        out[L"request"] = std::to_wstring(request_id);
        out[L"operation"] = AsciiToWide(op_id);
        out[L"ok"] = ok ? L"1" : L"0";
        out[L"code"] = code;
        out[L"failurePhase"] = AsciiToWide(res.failure_phase);
        out[L"filesPublished"] = std::to_wstring(res.files_published);
        out[L"skippedFiles"] = std::to_wstring(skipped_count);
        out[L"filesBackedUp"] = std::to_wstring(res.files_backed_up);
        out[L"dictsRestored"] = std::to_wstring(res.dictionaries_restored);
        out[L"dictsFailed"] = std::to_wstring(res.dictionaries_failed);
        out[L"dictsUnattempted"] =
            std::to_wstring(res.dictionaries_unattempted);
        out[L"backupDisplay"] = res.backup_dir.wstring();
        out[L"journalDisplay"] = res.journal_path.wstring();
        out[L"recoveryRequired"] = res.recovery_required ? L"1" : L"0";
        out[L"reloadPending"] = res.reload_pending ? L"1" : L"0";
        out[L"cleanupPending"] = res.cleanup_pending ? L"1" : L"0";

        const size_t max_aff = (std::min<size_t>)(res.affected_paths.size(), 12u);
        out[L"affectedCount"] = std::to_wstring(max_aff);
        for (size_t i = 0; i < max_aff; ++i) {
          out[L"affected." + std::to_wstring(i)] =
              res.affected_paths[i].wstring();
        }

        if (callbacks_.post_message) {
          callbacks_.post_message(EncodeSkinMessage(L"import.result", out));
        }

        if ((ok || res.status == ImportResultStatus::kPartialDictionaryImport) &&
            callbacks_.on_import_committed) {
          callbacks_.on_import_committed();
        }
      });

  if (submitted != SkinWorkerSubmitStatus::kAccepted) {
    active_operation_id_.clear();
    active_cancel_.reset();
    active_cancellable_ = false;
    if (callbacks_.set_host_busy)
      callbacks_.set_host_busy(false, L"");
    SendImportErrorResult(
        request_id, op_id,
        submitted == SkinWorkerSubmitStatus::kBusy ? L"import_busy"
                                                   : L"import_rolled_back");
  }
}

void ImportPanelController::HandleCancel(uint64_t request_id,
                                         const SkinFields& fields) {
  std::string op_id;
  if (!WideToAsciiToken(FieldVal(fields, L"operation"), &op_id)) {
    SendProtocolError(request_id);
    return;
  }
  if (!active_operation_id_.empty() && active_operation_id_ == op_id &&
      active_cancellable_ && active_cancel_) {
    active_cancel_->store(true, std::memory_order_release);
  }
}

}  // namespace hare
