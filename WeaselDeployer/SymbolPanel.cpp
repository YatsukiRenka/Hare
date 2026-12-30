// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SymbolPanel.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <set>
#include <utility>

#pragma comment(lib, "bcrypt.lib")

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

std::wstring Utf8ToWide(const std::string& utf8) {
  if (utf8.empty())
    return {};
  const int needed = ::MultiByteToWideChar(
      CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
  if (needed <= 0)
    return {};
  std::wstring out(static_cast<size_t>(needed), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                        &out[0], needed);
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

bool WideToAsciiStrict(const std::wstring& w, std::string* out) {
  if (!out)
    return false;
  out->clear();
  if (w.empty() || w.size() > 128u)
    return false;
  for (wchar_t ch : w) {
    if (ch < 0x20 || ch >= 0x7F)
      return false;
    out->push_back(static_cast<char>(ch));
  }
  return true;
}

bool IsValidOpaqueRevision(const std::string& rev) {
  if (rev.size() < 16u || rev.size() > 64u)
    return false;
  for (unsigned char c : rev) {
    const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                    (c >= 'A' && c <= 'Z') || c == '-' || c == '_';
    if (!ok)
      return false;
  }
  return true;
}

// M8: Strictly requires OS CSPRNG (BCryptGenRandom). Never falls back to
// predictable PID/tick values; returns false so callers refuse revision
// issuance and block writes.
bool GenerateSessionRevisionToken(bool fail_for_test, std::string* out) {
  if (!out)
    return false;
  out->clear();
  if (fail_for_test)
    return false;
  uint8_t raw[16] = {};
  if (::BCryptGenRandom(nullptr, raw, sizeof(raw),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
    return false;
  }
  static constexpr char kHex[] = "0123456789abcdef";
  out->reserve(36);
  *out += "rev_";
  for (uint8_t b : raw) {
    out->push_back(kHex[(b >> 4) & 0x0F]);
    out->push_back(kHex[b & 0x0F]);
  }
  return true;
}

}  // namespace

bool AssembleFullSettingsPageHtml(const std::string& shell_html,
                                  const std::string& skin_css,
                                  const std::string& skin_html,
                                  const std::string& skin_js,
                                  const std::string& import_css,
                                  const std::string& import_html,
                                  const std::string& import_js,
                                  const std::string& plugins_css,
                                  const std::string& plugins_html,
                                  const std::string& plugins_js,
                                  std::string* out_html,
                                  size_t max_bytes) {
  if (!out_html)
    return false;
  out_html->clear();

  std::string intermediate;
  if (!AssembleFullSettingsPageHtml(shell_html, skin_css, skin_html, skin_js,
                                    import_css, import_html, import_js,
                                    &intermediate, max_bytes)) {
    return false;
  }

  static constexpr const char* kPluginsCssMarker =
      "/* __PLUGINS_PANEL_CSS__ */";
  static constexpr const char* kPluginsHtmlMarker =
      "<!-- __PLUGINS_PANEL_HTML__ -->";
  static constexpr const char* kPluginsJsMarker =
      "/* __PLUGINS_PANEL_JS__ */";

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

  if (!replace_once(kPluginsCssMarker, plugins_css) ||
      !replace_once(kPluginsHtmlMarker, plugins_html) ||
      !replace_once(kPluginsJsMarker, plugins_js)) {
    return false;
  }

  if (intermediate.size() > max_bytes) {
    return false;
  }

  *out_html = std::move(intermediate);
  return true;
}

bool ValidateSymbolVerbFields(const std::wstring& verb,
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
          *out_error = "Disallowed field for symbols verb";
        return false;
      }
    }
    return true;
  };

  if (verb == L"symbols.list") {
    if (!check_only({L"request", L"page"}))
      return false;
    if (HasKey(fields, L"page")) {
      uint64_t page = 0;
      if (!ParsePositiveUint64(FieldVal(fields, L"page"), &page)) {
        if (out_error)
          *out_error = "Invalid page number";
        return false;
      }
    }
    return true;
  }

  if (verb == L"symbols.read") {
    if (!check_only({L"request", L"schema"}))
      return false;
    std::string schema_id;
    if (!HasKey(fields, L"schema") ||
        !WideToAsciiStrict(FieldVal(fields, L"schema"), &schema_id) ||
        !IsValidSchemaId(schema_id)) {
      if (out_error)
        *out_error = "Missing or invalid schema ID";
      return false;
    }
    return true;
  }

  if (verb == L"symbols.apply") {
    if (!check_only(
            {L"request", L"schema", L"revision", L"enabled", L"expandKey"})) {
      return false;
    }
    std::string schema_id;
    std::string rev;
    std::string key;
    if (!HasKey(fields, L"schema") ||
        !WideToAsciiStrict(FieldVal(fields, L"schema"), &schema_id) ||
        !IsValidSchemaId(schema_id)) {
      if (out_error)
        *out_error = "Missing or invalid schema ID";
      return false;
    }
    if (!HasKey(fields, L"revision") ||
        !WideToAsciiStrict(FieldVal(fields, L"revision"), &rev) ||
        !IsValidOpaqueRevision(rev)) {
      if (out_error)
        *out_error = "Missing or invalid revision token";
      return false;
    }
    const std::wstring en = FieldVal(fields, L"enabled");
    if (!HasKey(fields, L"enabled") || (en != L"0" && en != L"1")) {
      if (out_error)
        *out_error = "enabled must be 0 or 1";
      return false;
    }
    if (!HasKey(fields, L"expandKey") ||
        !WideToAsciiStrict(FieldVal(fields, L"expandKey"), &key) ||
        !IsAllowedSymbolExpandKey(key)) {
      if (out_error)
        *out_error = "expandKey is not in the canonical allowlist";
      return false;
    }
    return true;
  }

  if (out_error)
    *out_error = "Unknown symbols message verb";
  return false;
}

SymbolPanelController::SymbolPanelController(SymbolPanelHostCallbacks callbacks)
    : callbacks_(std::move(callbacks)),
      alive_(std::make_shared<std::atomic<bool>>(true)) {}

SymbolPanelController::~SymbolPanelController() {
  Shutdown();
}

void SymbolPanelController::Shutdown() {
  if (alive_)
    alive_->store(false);
  active_revisions_.clear();
}

void SymbolPanelController::InvalidateCache(
    std::optional<ConfigTarget> mutated_target,
    bool preserve_active_revisions) {
  if (mutated_target.has_value()) {
    const ConfigTarget canon = CanonicalizeConfigTarget(*mutated_target);
    if (canon.kind == ConfigTargetKind::kSchema) {
      for (auto it = active_revisions_.begin();
           it != active_revisions_.end();) {
        if (CanonicalizeConfigTargetSchemaId(it->first) == canon.schema_id) {
          it = active_revisions_.erase(it);
        } else {
          ++it;
        }
      }
    }
    // H6: kWeasel, kDefault, and other schemas do not mutate an active
    // schema's <schema>.custom.yaml; preserve cached schema membership and
    // unrelated revisions so unsaved symbol edits remain submittable.
    return;
  }

  if (preserve_active_revisions && !active_revisions_.empty()) {
    // Non-mutating workspace redeploy: keep active revisions and schema
    // membership intact so unsaved symbol edits remain submittable.
    return;
  }

  schemas_loaded_ = false;
  known_schemas_.clear();
  known_schema_ids_.clear();
  default_selected_schema_id_.clear();
  active_revisions_.clear();
}

std::string SymbolPanelController::LatestRevisionForSchema(
    const std::string& schema_id) const {
  const auto it = active_revisions_.find(schema_id);
  return it == active_revisions_.end() ? std::string() : it->second.revision;
}

bool SymbolPanelController::HandleMessage(const std::wstring& raw_message) {
  if (raw_message.size() < 8u || raw_message.compare(0, 8, L"symbols.") != 0) {
    return false;
  }
  if (!alive_ || !alive_->load())
    return true;

  std::wstring verb;
  SkinFields fields;
  std::string parse_err;
  if (!ParseSkinMessageStrict(raw_message, &verb, &fields, &parse_err)) {
    PostProtocolError(0, L"symbols.result");
    return true;
  }

  uint64_t request_id = 0;
  ParsePositiveUint64(FieldVal(fields, L"request"), &request_id);

  std::string val_err;
  if (!ValidateSymbolVerbFields(verb, fields, &val_err)) {
    if (verb == L"symbols.apply") {
      std::string schema_id;
      WideToAsciiStrict(FieldVal(fields, L"schema"), &schema_id);
      const std::wstring key_w = FieldVal(fields, L"expandKey");
      std::string key;
      const bool bad_key = HasKey(fields, L"expandKey") &&
                           (!WideToAsciiStrict(key_w, &key) ||
                            !IsAllowedSymbolExpandKey(key));
      PostApplyError(request_id, IsValidSchemaId(schema_id) ? schema_id : "",
                     bad_key ? L"invalid_key" : L"conflict");
    } else {
      PostProtocolError(request_id, verb);
    }
    return true;
  }

  if (verb == L"symbols.list") {
    HandleList(request_id, fields);
  } else if (verb == L"symbols.read") {
    HandleRead(request_id, fields);
  } else if (verb == L"symbols.apply") {
    HandleApply(request_id, fields);
  }
  return true;
}

SkinWorkerSubmitStatus SymbolPanelController::SubmitJob(
    bool is_deploy,
    std::function<void()> work,
    std::function<void(bool)> on_done) {
  if (callbacks_.synchronous_workers_for_test) {
    if (work)
      work();
    if (on_done)
      on_done(true);
    return SkinWorkerSubmitStatus::kAccepted;
  }
  if (!callbacks_.submit_worker_job)
    return SkinWorkerSubmitStatus::kUnavailable;
  return callbacks_.submit_worker_job(is_deploy, std::move(work),
                                      std::move(on_done));
}

bool SymbolPanelController::IssueRevision(const SymbolSettingsSnapshot& snap,
                                          std::string* out_revision) {
  if (out_revision)
    out_revision->clear();
  std::string token;
  if (!GenerateSessionRevisionToken(callbacks_.fail_rng_for_test, &token)) {
    active_revisions_.erase(snap.schema_id);
    return false;
  }
  IssuedRevision rec;
  rec.revision = token;
  rec.schema_id = snap.schema_id;
  rec.source_snapshot = snap.source_snapshot;
  rec.pipeline_fingerprint = snap.pipeline_fingerprint;
  active_revisions_[snap.schema_id] = std::move(rec);
  if (out_revision)
    *out_revision = std::move(token);
  return true;
}

void SymbolPanelController::PostStateMessage(uint64_t request_id,
                                             const SymbolSettingsSnapshot& snap,
                                             const std::string& revision) {
  if (!callbacks_.post_message)
    return;
  SkinFields out;
  out[L"request"] = std::to_wstring(request_id);
  out[L"schema"] = AsciiToWide(snap.schema_id);
  out[L"schemaName"] = Utf8ToWide(snap.schema_name);
  out[L"revision"] = AsciiToWide(revision);
  out[L"enabled"] = snap.enabled ? L"1" : L"0";
  out[L"expandKey"] = AsciiToWide(snap.expand_key);
  out[L"ownership"] = AsciiToWide(SymbolOwnershipCode(snap.ownership));
  out[L"modulesPresent"] = snap.modules_present ? L"1" : L"0";
  out[L"code"] = AsciiToWide(snap.code);

  std::wstring avail_csv;
  for (size_t i = 0; i < snap.available_keys.size(); ++i) {
    const auto& k = snap.available_keys[i];
    if (k.available) {
      if (!avail_csv.empty())
        avail_csv.push_back(L',');
      avail_csv += AsciiToWide(k.key);
    }
    const std::wstring prefix = L"key_" + std::to_wstring(i) + L"_";
    out[prefix + L"id"] = AsciiToWide(k.key);
    out[prefix + L"ok"] = k.available ? L"1" : L"0";
    out[prefix + L"reason"] = AsciiToWide(k.conflict_reason);
  }
  out[L"availableKeys"] = avail_csv;
  out[L"keyCount"] = std::to_wstring(snap.available_keys.size());

  callbacks_.post_message(EncodeSkinMessage(L"symbols.state", out));
}

void SymbolPanelController::PostApplyError(uint64_t request_id,
                                           const std::string& schema_id,
                                           const wchar_t* code,
                                           const std::string& revision,
                                           const std::wstring& backup_display) {
  if (!callbacks_.post_message)
    return;
  SkinFields out;
  out[L"request"] = std::to_wstring(request_id);
  out[L"schema"] = AsciiToWide(schema_id);
  out[L"ok"] = L"0";
  out[L"code"] = code ? code : L"conflict";
  out[L"revision"] = AsciiToWide(revision);
  out[L"reloadPending"] = L"0";
  out[L"backupDisplay"] = backup_display;
  callbacks_.post_message(EncodeSkinMessage(L"symbols.result", out));
}

void SymbolPanelController::PostProtocolError(uint64_t request_id,
                                              const std::wstring& verb) {
  if (!callbacks_.post_message)
    return;
  SkinFields out;
  out[L"request"] = std::to_wstring(request_id);
  out[L"ok"] = L"0";
  out[L"code"] = L"conflict";
  callbacks_.post_message(
      EncodeSkinMessage(verb == L"symbols.list"
                            ? L"symbols.list"
                            : (verb == L"symbols.read" ? L"symbols.state"
                                                       : L"symbols.result"),
                        out));
}

void SymbolPanelController::HandleList(uint64_t request_id,
                                       const SkinFields& fields) {
  uint64_t page = 1;
  if (HasKey(fields, L"page")) {
    ParsePositiveUint64(FieldVal(fields, L"page"), &page);
  }

  auto result = std::make_shared<SymbolSchemaListResult>();
  auto alive = alive_;
  auto list_fn = callbacks_.list_schemas;

  const SkinWorkerSubmitStatus status = SubmitJob(
      /*is_deploy=*/false,
      [result, list_fn]() {
        if (list_fn)
          *result = list_fn();
      },
      [this, alive, request_id, page, result](bool work_ok) {
        if (!alive->load())
          return;
        if (!work_ok || !result->ok) {
          SkinFields out;
          out[L"request"] = std::to_wstring(request_id);
          out[L"page"] = L"1";
          out[L"totalPages"] = L"1";
          out[L"count"] = L"0";
          out[L"selected"] = L"";
          out[L"code"] = AsciiToWide(result->error_code.empty()
                                         ? "schema_list_failed"
                                         : result->error_code);
          if (callbacks_.post_message) {
            callbacks_.post_message(EncodeSkinMessage(L"symbols.list", out));
          }
          return;
        }

        known_schemas_ = result->schemas;
        known_schema_ids_.clear();
        for (const auto& item : known_schemas_) {
          known_schema_ids_.insert(item.schema_id);
        }
        default_selected_schema_id_ = result->default_selected_schema_id;
        schemas_loaded_ = true;

        const size_t total = known_schemas_.size();
        const size_t total_pages =
            total == 0
                ? 1u
                : ((total + kSymbolSchemasPageSize - 1u) / kSymbolSchemasPageSize);
        const size_t clamped_page =
            static_cast<size_t>((std::min<uint64_t>)(page, total_pages));
        const size_t start = (clamped_page - 1u) * kSymbolSchemasPageSize;
        const size_t end = (std::min)(start + kSymbolSchemasPageSize, total);

        SkinFields out;
        out[L"request"] = std::to_wstring(request_id);
        out[L"page"] = std::to_wstring(clamped_page);
        out[L"totalPages"] = std::to_wstring(total_pages);
        out[L"selected"] = AsciiToWide(default_selected_schema_id_);
        out[L"count"] = std::to_wstring(end - start);
        for (size_t i = start; i < end; ++i) {
          const size_t idx = i - start;
          out[L"schema_" + std::to_wstring(idx) + L"_id"] =
              AsciiToWide(known_schemas_[i].schema_id);
          out[L"schema_" + std::to_wstring(idx) + L"_name"] =
              Utf8ToWide(known_schemas_[i].name);
        }
        if (callbacks_.post_message) {
          callbacks_.post_message(EncodeSkinMessage(L"symbols.list", out));
        }
      });

  if (status != SkinWorkerSubmitStatus::kAccepted && callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"page"] = L"1";
    out[L"totalPages"] = L"1";
    out[L"count"] = L"0";
    out[L"selected"] = L"";
    out[L"code"] = (status == SkinWorkerSubmitStatus::kBusy) ? L"busy"
                                                             : L"conflict";
    callbacks_.post_message(EncodeSkinMessage(L"symbols.list", out));
  }
}

void SymbolPanelController::HandleRead(uint64_t request_id,
                                       const SkinFields& fields) {
  std::string schema_id;
  WideToAsciiStrict(FieldVal(fields, L"schema"), &schema_id);

  if (schemas_loaded_ && known_schema_ids_.count(schema_id) == 0) {
    SymbolSettingsSnapshot err;
    err.schema_id = schema_id;
    err.code = "schema_not_enabled";
    PostStateMessage(request_id, err, "");
    return;
  }

  auto snap = std::make_shared<SymbolSettingsSnapshot>();
  auto alive = alive_;
  auto read_fn = callbacks_.read_symbols;

  const SkinWorkerSubmitStatus status = SubmitJob(
      /*is_deploy=*/false,
      [snap, read_fn, schema_id]() {
        if (read_fn)
          *snap = read_fn(schema_id);
      },
      [this, alive, request_id, snap](bool work_ok) {
        if (!alive->load())
          return;
        if (!work_ok || !snap->ok) {
          SymbolSettingsSnapshot err = *snap;
          if (err.code.empty())
            err.code = "schema_open_failed";
          PostStateMessage(request_id, err, "");
          return;
        }
        std::string rev;
        if (!IssueRevision(*snap, &rev)) {
          SymbolSettingsSnapshot err = *snap;
          err.code = "read_failed";
          PostStateMessage(request_id, err, "");
          return;
        }
        PostStateMessage(request_id, *snap, rev);
      });

  if (status != SkinWorkerSubmitStatus::kAccepted) {
    SymbolSettingsSnapshot err;
    err.schema_id = schema_id;
    err.code = (status == SkinWorkerSubmitStatus::kBusy) ? "busy" : "conflict";
    PostStateMessage(request_id, err, "");
  }
}

void SymbolPanelController::HandleApply(uint64_t request_id,
                                        const SkinFields& fields) {
  std::string schema_id;
  std::string rev;
  std::string expand_key;
  WideToAsciiStrict(FieldVal(fields, L"schema"), &schema_id);
  WideToAsciiStrict(FieldVal(fields, L"revision"), &rev);
  WideToAsciiStrict(FieldVal(fields, L"expandKey"), &expand_key);
  const bool enable = (FieldVal(fields, L"enabled") == L"1");

  // Reject schemas not enumerated by the host.
  if (!schemas_loaded_ || known_schema_ids_.count(schema_id) == 0) {
    PostApplyError(request_id, schema_id, L"conflict");
    return;
  }

  // Reject stale or mismatched session-bound revisions.
  const auto rev_it = active_revisions_.find(schema_id);
  if (rev_it == active_revisions_.end() || rev_it->second.revision != rev) {
    PostApplyError(request_id, schema_id, L"conflict");
    return;
  }

  // Check session-bound user directory drift (H6).
  const UserDirectoryResolution bound =
      callbacks_.resolve_target_dir ? callbacks_.resolve_target_dir()
                                    : UserDirectoryResolution{};
  if (!bound.ok()) {
    PostApplyError(request_id, schema_id, L"conflict");
    return;
  }
  if (callbacks_.resolve_live_target_dir) {
    const UserDirectoryResolution live = callbacks_.resolve_live_target_dir();
    if (!live.ok() || !PathsEqualOrdinal(live.path, bound.path)) {
      PostApplyError(request_id, schema_id, L"conflict");
      return;
    }
  }

  if (callbacks_.is_host_busy && callbacks_.is_host_busy()) {
    PostApplyError(request_id, schema_id, L"busy", rev);
    return;
  }

  SymbolApplyRequest req;
  req.user_dir = bound.path;
  req.shared_dir = callbacks_.shared_dir;
  req.schema_id = schema_id;
  req.enable = enable;
  req.expand_key = expand_key;
  req.expected_source_snapshot = rev_it->second.source_snapshot;
  req.expected_pipeline_fingerprint = rev_it->second.pipeline_fingerprint;

  auto deploy_result = std::make_shared<SymbolDeployResult>();
  auto alive = alive_;
  auto apply_fn = callbacks_.apply_symbols;

  if (callbacks_.set_host_busy)
    callbacks_.set_host_busy(true, L"symbols");

  const SkinWorkerSubmitStatus status = SubmitJob(
      /*is_deploy=*/true,
      [deploy_result, apply_fn, req]() {
        if (apply_fn)
          *deploy_result = apply_fn(req);
      },
      [this, alive, request_id, schema_id, deploy_result](bool work_ok) {
        if (!alive->load())
          return;
        if (callbacks_.set_host_busy)
          callbacks_.set_host_busy(false, L"");

        if (!work_ok) {
          PostApplyError(request_id, schema_id, L"deploy_failed_rolled_back");
          return;
        }

        const SymbolDeployResult& res = *deploy_result;
        const bool ok =
            (res.status == SymbolDeployStatus::kOk ||
             res.status == SymbolDeployStatus::kUnchanged ||
             res.status == SymbolDeployStatus::kSavedPendingReload ||
             res.status == SymbolDeployStatus::kReloadFailed);
        const bool reload_failed =
            (res.status == SymbolDeployStatus::kReloadFailed);

        // M6: Deploying one schema may redeploy dependent child schemas, so
        // invalidate other schemas' cached revisions on any successful deploy.
        if (ok && res.status != SymbolDeployStatus::kUnchanged) {
          active_revisions_.clear();
          if (callbacks_.on_symbols_committed) {
            callbacks_.on_symbols_committed(schema_id);
          }
        }

        std::string new_rev;
        if (res.refreshed_snapshot.ok) {
          IssueRevision(res.refreshed_snapshot, &new_rev);
        } else if (res.status == SymbolDeployStatus::kRecoveryRequired) {
          // Stop automatic writes against this target until refreshed.
          active_revisions_.erase(schema_id);
        }

        if (callbacks_.post_message) {
          SkinFields out;
          out[L"request"] = std::to_wstring(request_id);
          out[L"schema"] = AsciiToWide(schema_id);
          out[L"ok"] = ok ? L"1" : L"0";
          out[L"code"] = AsciiToWide(SymbolDeployStatusCode(res.status));
          out[L"revision"] = AsciiToWide(new_rev);
          out[L"reloadPending"] = res.reload_pending ? L"1" : L"0";
          out[L"reloadFailed"] = reload_failed ? L"1" : L"0";
          out[L"backupDisplay"] = res.backup_path.wstring();
          if (res.refreshed_snapshot.ok) {
            out[L"enabled"] = res.refreshed_snapshot.enabled ? L"1" : L"0";
            out[L"expandKey"] = AsciiToWide(res.refreshed_snapshot.expand_key);
            out[L"ownership"] = AsciiToWide(
                SymbolOwnershipCode(res.refreshed_snapshot.ownership));
          }
          callbacks_.post_message(EncodeSkinMessage(L"symbols.result", out));
        }
      });

  if (status != SkinWorkerSubmitStatus::kAccepted) {
    if (callbacks_.set_host_busy)
      callbacks_.set_host_busy(false, L"");
    PostApplyError(request_id, schema_id,
                   status == SkinWorkerSubmitStatus::kBusy
                       ? L"busy"
                       : L"deploy_failed_rolled_back",
                   rev);
  }
}

}  // namespace hare
