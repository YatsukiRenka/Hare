// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "GeneralPanel.h"

#include "SymbolSettings.h"

#include <windows.h>

#include <algorithm>
#include <set>
#include <utility>

namespace hare {

namespace {

constexpr size_t kMaxGeneralQueryChars = 128u;
constexpr size_t kMaxGeneralValueChars = 512u;

std::wstring FieldVal(const SkinFields& fields, const wchar_t* key) {
  const auto it = fields.find(key);
  return it == fields.end() ? std::wstring() : it->second;
}

bool HasKey(const SkinFields& fields, const wchar_t* key) {
  return fields.find(key) != fields.end();
}

bool ParseNonNegativeUint64(const std::wstring& text, uint64_t* out) {
  if (!out || text.empty() || text.size() > 10u)
    return false;
  uint64_t val = 0;
  for (wchar_t ch : text) {
    if (ch < L'0' || ch > L'9')
      return false;
    val = val * 10u + static_cast<uint64_t>(ch - L'0');
  }
  *out = val;
  return true;
}

bool ParseTargetFromFields(const SkinFields& fields, ConfigTarget* out) {
  if (!out)
    return false;
  const std::wstring t = FieldVal(fields, L"target");
  if (t == L"default") {
    if (HasKey(fields, L"schema") && !FieldVal(fields, L"schema").empty())
      return false;
    *out = ConfigTarget{ConfigTargetKind::kDefault, ""};
    return true;
  }
  if (t == L"weasel") {
    if (HasKey(fields, L"schema") && !FieldVal(fields, L"schema").empty())
      return false;
    *out = ConfigTarget{ConfigTargetKind::kWeasel, ""};
    return true;
  }
  if (t == L"schema") {
    std::string sid;
    if (!HasKey(fields, L"schema") ||
        !ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"schema"),
                                                     &sid, 128u)) {
      return false;
    }
    const ConfigTarget candidate{ConfigTargetKind::kSchema, sid};
    if (!IsAllowedConfigTarget(candidate))
      return false;
    *out = candidate;
    return true;
  }
  return false;
}

bool IsPhase94Verb(const std::wstring& verb) {
  return verb == L"general.list" || verb == L"general.search" ||
         verb == L"general.detail" || verb == L"general.begin" ||
         verb == L"general.set" || verb == L"general.apply" ||
         verb == L"text.open" || verb == L"text.read" ||
         verb == L"text.dirty" || verb == L"text.begin" ||
         verb == L"text.part" || verb == L"text.validate" ||
         verb == L"text.apply" || verb == L"text.cancel";
}

std::string TargetKindName(ConfigTargetKind k) {
  switch (k) {
    case ConfigTargetKind::kDefault:
      return "default";
    case ConfigTargetKind::kWeasel:
      return "weasel";
    case ConfigTargetKind::kSchema:
      return "schema";
  }
  return "default";
}

std::string FormatTargetKey(const ConfigTarget& target) {
  if (target.kind == ConfigTargetKind::kDefault)
    return "default";
  if (target.kind == ConfigTargetKind::kWeasel)
    return "weasel";
  return "schema:" + target.schema_id;
}

// H10: Parses a single explicit reconcileTarget ("default", "weasel",
// "schema" with `schema` field, or "schema:<id>").
bool ParseReconcileTargetField(const SkinFields& fields, ConfigTarget* out) {
  if (!out || !HasKey(fields, L"reconcileTarget"))
    return false;
  const std::wstring rt = FieldVal(fields, L"reconcileTarget");
  if (rt == L"default") {
    *out = ConfigTarget{ConfigTargetKind::kDefault, ""};
    return true;
  }
  if (rt == L"weasel") {
    *out = ConfigTarget{ConfigTargetKind::kWeasel, ""};
    return true;
  }
  if (rt == L"schema") {
    std::string sid;
    if (!HasKey(fields, L"schema") ||
        !ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"schema"),
                                                     &sid, 128u)) {
      return false;
    }
    const ConfigTarget candidate{ConfigTargetKind::kSchema, sid};
    if (!IsAllowedConfigTarget(candidate))
      return false;
    *out = candidate;
    return true;
  }
  if (rt.size() > 7u && rt.compare(0, 7, L"schema:") == 0) {
    std::string sid;
    if (!ConfigurationCoordinator::WideToAsciiStrict(rt.substr(7u), &sid,
                                                     128u)) {
      return false;
    }
    const ConfigTarget candidate{ConfigTargetKind::kSchema, sid};
    if (!IsAllowedConfigTarget(candidate))
      return false;
    if (HasKey(fields, L"schema") && !FieldVal(fields, L"schema").empty()) {
      std::string explicit_sid;
      if (!ConfigurationCoordinator::WideToAsciiStrict(
              FieldVal(fields, L"schema"), &explicit_sid, 128u) ||
          CanonicalizeConfigTargetSchemaId(explicit_sid) !=
              CanonicalizeConfigTargetSchemaId(sid)) {
        return false;
      }
    }
    *out = candidate;
    return true;
  }
  return false;
}

// M8: Exact wire percent-encoded length matching SkinPanel::EncodeSkinMessage
// (unreserved ASCII [A-Za-z0-9-_.~] = 1 char; all other UTF-8 bytes = 3 chars).
size_t PercentEncodedWireLength(std::string_view utf8) {
  size_t total = 0;
  for (unsigned char c : utf8) {
    const bool unreserved =
        (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
    total += unreserved ? 1u : 3u;
  }
  return total;
}

std::string TruncateUtf8ToMaxWireEncodedLength(std::string_view utf8,
                                               size_t max_encoded_chars) {
  size_t encoded = 0;
  size_t out_len = 0;
  size_t i = 0;
  while (i < utf8.size()) {
    const unsigned char lead = static_cast<unsigned char>(utf8[i]);
    size_t cp_len = 1u;
    if ((lead & 0xE0u) == 0xC0u && i + 1u < utf8.size()) {
      cp_len = 2u;
    } else if ((lead & 0xF0u) == 0xE0u && i + 2u < utf8.size()) {
      cp_len = 3u;
    } else if ((lead & 0xF8u) == 0xF0u && i + 3u < utf8.size()) {
      cp_len = 4u;
    }
    const size_t cp_wire = PercentEncodedWireLength(utf8.substr(i, cp_len));
    if (encoded + cp_wire > max_encoded_chars) {
      break;
    }
    encoded += cp_wire;
    i += cp_len;
    out_len = i;
  }
  return std::string(utf8.substr(0, out_len));
}

// M8: Escape '%', '|', '=' so enum choice values containing delimiters never
// corrupt wire packing, and bound ACTUAL percent-encoded wire length <= 4,096!
std::string EscapeEnumWireAtom(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    if (c == '%') {
      out += "%25";
    } else if (c == '|') {
      out += "%7C";
    } else if (c == '=') {
      out += "%3D";
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
  return out;
}

std::string FormatDescriptorDomain(const SettingDescriptor& d) {
  if (d.type == DescriptorValueType::kInt) {
    return std::to_string(d.min_int) + ".." + std::to_string(d.max_int);
  }
  if (d.type == DescriptorValueType::kString) {
    return std::to_string(d.max_length);
  }
  if (d.type == DescriptorValueType::kEnum) {
    std::string out;
    for (size_t i = 0; i < d.choices.size(); ++i) {
      if (i > 0)
        out += "|";
      out += EscapeEnumWireAtom(d.choices[i]);
      if (i < d.choice_labels.size() && !d.choice_labels[i].empty()) {
        out += "=" + EscapeEnumWireAtom(d.choice_labels[i]);
      }
      if (PercentEncodedWireLength(out) > 4096u) {
        return "__detail__";
      }
    }
    return out;
  }
  return {};
}

}  // namespace

bool ValidateGeneralVerbFields(const std::wstring& verb,
                               const SkinFields& fields,
                               std::string* out_error) {
  uint64_t req_id = 0;
  if (!HasKey(fields, L"request") ||
      !ConfigurationCoordinator::ParsePositiveUint64(
          FieldVal(fields, L"request"), &req_id)) {
    if (out_error)
      *out_error = "Missing or invalid positive decimal request ID";
    return false;
  }

  auto check_only = [&](const std::set<std::wstring>& allowed) -> bool {
    for (const auto& kv : fields) {
      if (allowed.count(kv.first) == 0) {
        if (out_error)
          *out_error = "Disallowed field for Phase 9.4 verb";
        return false;
      }
    }
    return true;
  };

  auto check_token = [&](const wchar_t* key) -> bool {
    std::string tok;
    if (!HasKey(fields, key) ||
        !ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, key),
                                                     &tok) ||
        !IsValidOpaqueSessionToken(tok)) {
      if (out_error)
        *out_error = "Missing or invalid session token";
      return false;
    }
    return true;
  };

  auto check_optional_page = [&]() -> bool {
    if (!HasKey(fields, L"page"))
      return true;
    uint64_t p = 0;
    if (!ConfigurationCoordinator::ParsePositiveUint64(
            FieldVal(fields, L"page"), &p)) {
      if (out_error)
        *out_error = "Invalid 1-based page number";
      return false;
    }
    return true;
  };

  auto check_optional_schema = [&]() -> bool {
    if (!HasKey(fields, L"schema") || FieldVal(fields, L"schema").empty())
      return true;
    std::string sid;
    if (!ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"schema"),
                                                     &sid, 128u) ||
        !IsAllowedConfigTarget({ConfigTargetKind::kSchema, sid})) {
      if (out_error)
        *out_error = "Invalid schema ID";
      return false;
    }
    return true;
  };

  auto check_optional_flag = [&](const wchar_t* key) -> bool {
    if (!HasKey(fields, key))
      return true;
    const std::wstring v = FieldVal(fields, key);
    return v == L"0" || v == L"1";
  };

  if (verb == L"general.list") {
    if (!check_only({L"request", L"schema", L"group", L"page", L"refresh",
                     L"reconcile", L"reconcileTarget"}) ||
        !check_optional_schema() || !check_optional_page() ||
        !check_optional_flag(L"refresh") ||
        !check_optional_flag(L"reconcile")) {
      return false;
    }
    if (HasKey(fields, L"group") && FieldVal(fields, L"group").size() > 64u)
      return false;
    // H10: reconcile=1 MUST explicitly specify ONE single reconcileTarget!
    const bool reconcile = (FieldVal(fields, L"reconcile") == L"1");
    if (reconcile) {
      ConfigTarget rt;
      if (!ParseReconcileTargetField(fields, &rt)) {
        if (out_error)
          *out_error = "reconcile=1 requires a valid single reconcileTarget";
        return false;
      }
    } else if (HasKey(fields, L"reconcileTarget") &&
               !FieldVal(fields, L"reconcileTarget").empty()) {
      if (out_error)
        *out_error = "reconcileTarget is only valid when reconcile=1";
      return false;
    }
    return true;
  }

  if (verb == L"general.search") {
    if (!check_only({L"request", L"schema", L"query", L"group", L"page"}) ||
        !check_optional_schema() || !check_optional_page()) {
      return false;
    }
    if (HasKey(fields, L"query") &&
        FieldVal(fields, L"query").size() > kMaxGeneralQueryChars) {
      if (out_error)
        *out_error = "Query exceeds 128 characters";
      return false;
    }
    if (HasKey(fields, L"group") && FieldVal(fields, L"group").size() > 64u)
      return false;
    return true;
  }

  if (verb == L"general.detail") {
    std::string item;
    return check_only({L"request", L"schema", L"revision", L"item"}) &&
           check_optional_schema() && check_token(L"revision") &&
           HasKey(fields, L"item") &&
           ConfigurationCoordinator::WideToAsciiStrict(
               FieldVal(fields, L"item"), &item, 160u) &&
           !item.empty();
  }

  if (verb == L"general.begin") {
    ConfigTarget t;
    return check_only({L"request", L"target", L"schema", L"revision"}) &&
           ParseTargetFromFields(fields, &t) && check_token(L"revision");
  }

  if (verb == L"general.set") {
    std::string item;
    if (!check_only({L"request", L"draft", L"item", L"value"}) ||
        !check_token(L"draft") || !HasKey(fields, L"item") ||
        !HasKey(fields, L"value") ||
        !ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"item"),
                                                     &item, 160u) ||
        item.empty()) {
      return false;
    }
    return FieldVal(fields, L"value").size() <= kMaxGeneralValueChars;
  }

  if (verb == L"general.apply") {
    return check_only({L"request", L"draft", L"revision", L"confirm"}) &&
           check_token(L"draft") && check_token(L"revision") &&
           HasKey(fields, L"confirm") && FieldVal(fields, L"confirm") == L"1";
  }

  if (verb == L"text.open") {
    ConfigTarget t;
    return check_only({L"request", L"target", L"schema", L"reconcile"}) &&
           ParseTargetFromFields(fields, &t) &&
           check_optional_flag(L"reconcile");
  }

  if (verb == L"text.read") {
    uint64_t off = 0;
    return check_only({L"request", L"document", L"offset"}) &&
           check_token(L"document") && HasKey(fields, L"offset") &&
           ParseNonNegativeUint64(FieldVal(fields, L"offset"), &off) &&
           off <= kAdvancedDocumentMaxBytes;
  }

  if (verb == L"text.dirty") {
    return check_only({L"request", L"document", L"revision", L"dirty"}) &&
           check_token(L"document") && check_token(L"revision") &&
           HasKey(fields, L"dirty") &&
           (FieldVal(fields, L"dirty") == L"0" ||
            FieldVal(fields, L"dirty") == L"1");
  }

  if (verb == L"text.begin") {
    uint64_t total_bytes = 0;
    if (!check_only({L"request", L"document", L"revision", L"bytes", L"target",
                     L"schema"}) ||
        !check_token(L"document") || !check_token(L"revision") ||
        !HasKey(fields, L"bytes") ||
        !ParseNonNegativeUint64(FieldVal(fields, L"bytes"), &total_bytes) ||
        total_bytes > kAdvancedDocumentMaxBytes) {
      return false;
    }
    if (HasKey(fields, L"target") || HasKey(fields, L"schema")) {
      ConfigTarget t;
      if (!ParseTargetFromFields(fields, &t)) {
        if (out_error)
          *out_error = "Invalid target/schema on text.begin";
        return false;
      }
    }
    return true;
  }

  if (verb == L"text.part") {
    uint64_t off = 0;
    if (!check_only({L"request", L"upload", L"offset", L"data"}) ||
        !check_token(L"upload") || !HasKey(fields, L"offset") ||
        !HasKey(fields, L"data") ||
        !ParseNonNegativeUint64(FieldVal(fields, L"offset"), &off) ||
        off > kAdvancedDocumentMaxBytes) {
      return false;
    }
    return FieldVal(fields, L"data").size() <= 4096u;
  }

  if (verb == L"text.validate") {
    return check_only({L"request", L"upload"}) && check_token(L"upload");
  }

  if (verb == L"text.apply") {
    if (!check_only({L"request", L"upload", L"revision", L"validation",
                     L"confirm", L"confirmEmpty", L"confirmMixedEol", L"target",
                     L"schema"}) ||
        !check_token(L"upload") || !check_token(L"revision") ||
        !check_token(L"validation") || !HasKey(fields, L"confirm") ||
        FieldVal(fields, L"confirm") != L"1" ||
        !check_optional_flag(L"confirmEmpty") ||
        !check_optional_flag(L"confirmMixedEol")) {
      return false;
    }
    if (HasKey(fields, L"target") || HasKey(fields, L"schema")) {
      ConfigTarget t;
      if (!ParseTargetFromFields(fields, &t)) {
        if (out_error)
          *out_error = "Invalid target/schema on text.apply";
        return false;
      }
    }
    return true;
  }

  if (verb == L"text.cancel") {
    return check_only({L"request", L"upload"}) && check_token(L"upload");
  }

  if (out_error)
    *out_error = "Unknown Phase 9.4 verb";
  return false;
}

GeneralPanelController::GeneralPanelController(
    GeneralPanelHostCallbacks callbacks,
    ConfigurationCoordinator* coordinator)
    : callbacks_(std::move(callbacks)),
      alive_(std::make_shared<std::atomic<bool>>(true)) {
  if (coordinator) {
    coordinator_ = coordinator;
  } else {
    owned_coordinator_ = std::make_unique<ConfigurationCoordinator>();
    coordinator_ = owned_coordinator_.get();
  }
  if (callbacks_.fail_rng_for_test) {
    coordinator_->SetFailRngForTest(true);
  }
}

GeneralPanelController::~GeneralPanelController() {
  Shutdown();
}

void GeneralPanelController::Shutdown() {
  if (alive_)
    alive_->store(false);
  ClearGeneralDraft();
  ClearTextUpload();
  catalog_loaded_ = false;
  target_revisions_.clear();
  active_doc_token_.clear();
  active_doc_revision_.clear();
}

void GeneralPanelController::InvalidateCache(
    bool preserve_dirty_drafts,
    std::optional<ConfigTarget> mutated_target) {
  const bool general_dirty =
      !general_draft_token_.empty() && !general_draft_.overrides.empty();
  const bool text_dirty =
      text_dirty_ || (!text_draft_token_.empty() && text_upload_.IsActive());

  if (mutated_target.has_value()) {
    const ConfigTarget canon = CanonicalizeConfigTarget(*mutated_target);
    target_revisions_.erase(canon);
    const bool general_affected =
        !general_draft_token_.empty() && (general_draft_.target == canon);
    const bool text_affected =
        !active_doc_token_.empty() && (active_doc_.target == canon);

    const bool keep_general =
        preserve_dirty_drafts && general_dirty && !general_affected;
    const bool keep_text =
        preserve_dirty_drafts && text_dirty && !text_affected;

    if (!keep_general && (general_affected || !preserve_dirty_drafts)) {
      ClearGeneralDraft();
    }
    if (!keep_general) {
      catalog_loaded_ = false;
    }
    if (!keep_text && (text_affected || !preserve_dirty_drafts)) {
      ClearTextUpload();
      active_doc_token_.clear();
      active_doc_revision_.clear();
    }
    return;
  }

  const bool keep_general = preserve_dirty_drafts && general_dirty;
  const bool keep_text = preserve_dirty_drafts && text_dirty;
  if (!keep_general) {
    ClearGeneralDraft();
    catalog_loaded_ = false;
    if (!keep_text) {
      target_revisions_.clear();
    }
  }
  if (!keep_text) {
    ClearTextUpload();
    active_doc_token_.clear();
    active_doc_revision_.clear();
  }
}

void GeneralPanelController::ClearGeneralDraft() {
  if (!general_draft_token_.empty() && coordinator_) {
    coordinator_->DiscardDraft(general_draft_token_);
  }
  general_draft_token_.clear();
  general_draft_ = GeneralDraftState{};
}

void GeneralPanelController::ClearTextUpload() {
  if (!text_draft_token_.empty() && coordinator_) {
    coordinator_->DiscardDraft(text_draft_token_);
  }
  text_draft_token_.clear();
  text_dirty_ = false;
  text_upload_.Reset();
}

bool GeneralPanelController::HasDirtyGeneralDraft() const {
  return !general_draft_token_.empty() && !general_draft_.overrides.empty();
}

bool GeneralPanelController::HasDirtyDraft() const {
  if (HasDirtyGeneralDraft())
    return true;
  if (text_dirty_)
    return true;
  if (!text_draft_token_.empty() && text_upload_.IsActive())
    return true;
  return false;
}

std::string GeneralPanelController::LatestRevisionFor(
    const ConfigTarget& target) const {
  const auto it = target_revisions_.find(target);
  return it == target_revisions_.end() ? std::string() : it->second;
}

uint64_t GeneralPanelController::NowMs() const {
  return callbacks_.now_ms ? callbacks_.now_ms() : ::GetTickCount64();
}

bool GeneralPanelController::TryDiscardDraft(uint64_t request_id,
                                             const std::string& draft_token) {
  if (!general_draft_token_.empty() && general_draft_token_ == draft_token) {
    ClearGeneralDraft();
    if (callbacks_.post_message) {
      SkinFields out;
      out[L"request"] = std::to_wstring(request_id);
      out[L"workspace"] = L"general";
      out[L"ok"] = L"1";
      out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_token);
      out[L"dirty"] = L"0";
      out[L"sequence"] = L"0";
      callbacks_.post_message(EncodeSkinMessage(L"config.draft", out));
    }
    return true;
  }
  if (!text_draft_token_.empty() && text_draft_token_ == draft_token) {
    ClearTextUpload();
    if (callbacks_.post_message) {
      SkinFields out;
      out[L"request"] = std::to_wstring(request_id);
      out[L"workspace"] = L"advanced";
      out[L"ok"] = L"1";
      out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_token);
      out[L"dirty"] = L"0";
      out[L"sequence"] = L"0";
      callbacks_.post_message(EncodeSkinMessage(L"config.draft", out));
    }
    return true;
  }
  return false;
}

bool GeneralPanelController::HandleMessage(const std::wstring& raw_message) {
  const size_t sep = raw_message.find(kSkinWireSeparator);
  const std::wstring raw_verb = raw_message.substr(0, sep);
  if (!IsPhase94Verb(raw_verb))
    return false;
  if (!alive_ || !alive_->load())
    return true;

  std::wstring verb;
  SkinFields fields;
  std::string parse_err;
  if (!ParseSkinMessageStrict(raw_message, &verb, &fields, &parse_err)) {
    PostProtocolError(0, raw_verb);
    return true;
  }

  uint64_t request_id = 0;
  ConfigurationCoordinator::ParsePositiveUint64(FieldVal(fields, L"request"),
                                                &request_id);

  std::string val_err;
  if (!ValidateGeneralVerbFields(verb, fields, &val_err)) {
    PostProtocolError(request_id, verb);
    return true;
  }

  if (verb == L"general.list")
    HandleGeneralList(request_id, fields);
  else if (verb == L"general.search")
    HandleGeneralSearch(request_id, fields);
  else if (verb == L"general.detail")
    HandleGeneralDetail(request_id, fields);
  else if (verb == L"general.begin")
    HandleGeneralBegin(request_id, fields);
  else if (verb == L"general.set")
    HandleGeneralSet(request_id, fields);
  else if (verb == L"general.apply")
    HandleGeneralApply(request_id, fields);
  else if (verb == L"text.open")
    HandleTextOpen(request_id, fields);
  else if (verb == L"text.read")
    HandleTextRead(request_id, fields);
  else if (verb == L"text.dirty")
    HandleTextDirty(request_id, fields);
  else if (verb == L"text.begin")
    HandleTextBegin(request_id, fields);
  else if (verb == L"text.part")
    HandleTextPart(request_id, fields);
  else if (verb == L"text.validate")
    HandleTextValidate(request_id, fields);
  else if (verb == L"text.apply")
    HandleTextApply(request_id, fields);
  else if (verb == L"text.cancel")
    HandleTextCancel(request_id, fields);
  return true;
}

SkinWorkerSubmitStatus GeneralPanelController::SubmitJob(
    int job_mode,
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
  return callbacks_.submit_worker_job(job_mode, std::move(work),
                                      std::move(on_done));
}

void GeneralPanelController::PostConfigResult(
    uint64_t request_id,
    const wchar_t* operation,
    bool ok,
    const wchar_t* code,
    const std::string& phase,
    const std::string& revision,
    const std::wstring& backup_display,
    bool rolled_back,
    bool recovery_required,
    bool reload_pending,
    bool reload_failed,
    const std::string& diagnostic,
    size_t err_line,
    size_t err_col,
    bool post_publish_conflict,
    const std::string& recovery_target) {
  if (!callbacks_.post_message)
    return;
  SkinFields out;
  out[L"request"] = std::to_wstring(request_id);
  out[L"operation"] = operation ? operation : L"general.apply";
  out[L"ok"] = ok ? L"1" : L"0";
  out[L"code"] = code ? code : L"conflict";
  out[L"phase"] = ConfigurationCoordinator::AsciiToWide(phase);
  out[L"revision"] = ConfigurationCoordinator::AsciiToWide(revision);
  out[L"backupDisplay"] = backup_display;
  out[L"rolledBack"] = rolled_back ? L"1" : L"0";
  out[L"recoveryRequired"] = recovery_required ? L"1" : L"0";
  out[L"reloadPending"] = reload_pending ? L"1" : L"0";
  out[L"reloadFailed"] = reload_failed ? L"1" : L"0";
  if (post_publish_conflict)
    out[L"postPublishConflict"] = L"1";
  if (!recovery_target.empty())
    out[L"recoveryTarget"] =
        ConfigurationCoordinator::AsciiToWide(recovery_target);
  if (err_line > 0)
    out[L"line"] = std::to_wstring(err_line);
  if (err_col > 0)
    out[L"column"] = std::to_wstring(err_col);
  if (!diagnostic.empty()) {
    out[L"diagnostic"] = ConfigurationCoordinator::Utf8ToWide(
        diagnostic.size() > 256u ? diagnostic.substr(0, 256u) : diagnostic);
  }
  callbacks_.post_message(EncodeSkinMessage(L"config.result", out));
}

void GeneralPanelController::PostProtocolError(uint64_t request_id,
                                               const std::wstring& verb) {
  if (!callbacks_.post_message)
    return;
  if (verb == L"general.apply" || verb == L"text.apply") {
    PostConfigResult(request_id, verb.c_str(), false, L"validation_failed",
                     "validate");
    return;
  }
  SkinFields out;
  out[L"request"] = std::to_wstring(request_id);
  out[L"ok"] = L"0";
  out[L"code"] = L"validation_failed";
  std::wstring reply = L"config.result";
  if (verb == L"general.list" || verb == L"general.search" ||
      verb == L"general.detail" || verb == L"text.document" ||
      verb == L"text.part" || verb == L"text.upload" ||
      verb == L"text.validation") {
    reply = verb;
  } else if (verb == L"text.open") {
    reply = L"text.document";
  } else if (verb == L"text.read") {
    reply = L"text.part";
  }
  callbacks_.post_message(EncodeSkinMessage(reply, out));
}

void GeneralPanelController::PostDescriptorPage(
    const wchar_t* reply_verb,
    uint64_t request_id,
    const std::vector<const SettingDescriptor*>& items,
    uint64_t page) {
  if (!callbacks_.post_message)
    return;
  const PageSlice slice =
      ComputePageSlice(items.size(), page, kGeneralListPageSize);

  // 14 header fields + 6 rows * 8 fields = 62 <= 64 fields!
  SkinFields out;
  out[L"request"] = std::to_wstring(request_id);
  out[L"ok"] = L"1";
  out[L"revision"] = ConfigurationCoordinator::AsciiToWide(
      LatestRevisionFor({ConfigTargetKind::kWeasel, ""}));
  out[L"revDefault"] = ConfigurationCoordinator::AsciiToWide(
      LatestRevisionFor({ConfigTargetKind::kDefault, ""}));
  out[L"revWeasel"] = ConfigurationCoordinator::AsciiToWide(
      LatestRevisionFor({ConfigTargetKind::kWeasel, ""}));
  out[L"revSchema"] = ConfigurationCoordinator::AsciiToWide(
      catalog_.schema_id.empty()
          ? std::string()
          : LatestRevisionFor({ConfigTargetKind::kSchema, catalog_.schema_id}));
  out[L"schemaId"] = ConfigurationCoordinator::AsciiToWide(catalog_.schema_id);
  out[L"schemaName"] =
      ConfigurationCoordinator::Utf8ToWide(catalog_.schema_name);
  out[L"contribBad"] = catalog_.contributed_invalid ? L"1" : L"0";
  if (catalog_.contributed_invalid) {
    out[L"contribDiag"] = ConfigurationCoordinator::Utf8ToWide(
        catalog_.contributed_diagnostic.size() > 160u
            ? catalog_.contributed_diagnostic.substr(0, 160u)
            : catalog_.contributed_diagnostic);
  }
  // H10: Report per-target recovery lock status individually (fits within 64-field wire cap).
  if (coordinator_) {
    std::string locked_targets;
    auto append_locked = [&](const ConfigTarget& t) {
      if (coordinator_->IsRecoveryRequired(t)) {
        if (!locked_targets.empty())
          locked_targets += "|";
        locked_targets += FormatTargetKey(t);
      }
    };
    append_locked({ConfigTargetKind::kDefault, ""});
    append_locked({ConfigTargetKind::kWeasel, ""});
    if (!catalog_.schema_id.empty()) {
      append_locked({ConfigTargetKind::kSchema, catalog_.schema_id});
    }
    out[L"recoveryTargets"] =
        ConfigurationCoordinator::AsciiToWide(locked_targets);
  }
  out[L"page"] = std::to_wstring(slice.page);
  out[L"totalPages"] = std::to_wstring(slice.total_pages);
  out[L"totalItems"] = std::to_wstring(slice.total_items);
  out[L"count"] = std::to_wstring(slice.end - slice.start);

  for (size_t i = slice.start; i < slice.end; ++i) {
    const SettingDescriptor& d = *items[i];
    const size_t idx = i - slice.start;
    const std::wstring pfx = L"item" + std::to_wstring(idx) + L"_";

    std::string cur_val = d.value;
    if (!general_draft_token_.empty() && general_draft_.target == d.target) {
      const auto oit = general_draft_.overrides.find(d.id);
      if (oit != general_draft_.overrides.end()) {
        cur_val = oit->second;
      }
    }

    const std::string meta =
        std::string(DescriptorSourceString(d.source)) + "|" +
        DescriptorValueTypeString(d.type) + "|" +
        TargetKindName(d.target.kind) + "|" + (d.writable ? "1" : "0") + "|" +
        DescriptorOverrideStateString(d.override_state) + "|" + d.group;
    const std::string nav =
        d.owner + "|" + d.focus_subtab + "|" + d.focus_item;

    out[pfx + L"id"] = ConfigurationCoordinator::AsciiToWide(d.id);
    out[pfx + L"label"] = ConfigurationCoordinator::Utf8ToWide(d.label);
    out[pfx + L"meta"] = ConfigurationCoordinator::Utf8ToWide(meta);
    out[pfx + L"val"] = ConfigurationCoordinator::Utf8ToWide(cur_val);
    out[pfx + L"path"] = ConfigurationCoordinator::Utf8ToWide(d.path);
    out[pfx + L"help"] = ConfigurationCoordinator::Utf8ToWide(
        d.help.size() > 140u ? d.help.substr(0, 140u) : d.help);
    out[pfx + L"dom"] =
        ConfigurationCoordinator::Utf8ToWide(FormatDescriptorDomain(d));
    out[pfx + L"nav"] = ConfigurationCoordinator::Utf8ToWide(nav);
  }

  callbacks_.post_message(EncodeSkinMessage(reply_verb, out));
}

void GeneralPanelController::HandleGeneralList(uint64_t request_id,
                                               const SkinFields& fields) {
  std::string schema_id;
  if (HasKey(fields, L"schema")) {
    ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"schema"),
                                                &schema_id, 128u);
  }
  // M10: Default to the active dirty draft's schema if one exists; otherwise
  // fall back to the host-shared active selected schema when not specified.
  if (schema_id.empty()) {
    if (HasDirtyGeneralDraft() && catalog_loaded_) {
      schema_id = catalog_.schema_id;
    } else if (coordinator_ && !coordinator_->SelectedSchemaId().empty()) {
      schema_id = coordinator_->SelectedSchemaId();
    }
  }
  const std::string group_utf8 =
      ConfigurationCoordinator::WideToUtf8(FieldVal(fields, L"group"));
  uint64_t page = 1;
  if (HasKey(fields, L"page")) {
    ConfigurationCoordinator::ParsePositiveUint64(FieldVal(fields, L"page"),
                                                  &page);
  }
  const bool force_refresh = (FieldVal(fields, L"refresh") == L"1");
  const bool reconcile = (FieldVal(fields, L"reconcile") == L"1");
  ConfigTarget reconcile_target;
  if (reconcile && !ParseReconcileTargetField(fields, &reconcile_target)) {
    PostProtocolError(request_id, L"general.list");
    return;
  }

  const bool same_schema =
      schema_id.empty() ||
      CanonicalizeConfigTargetSchemaId(schema_id) ==
          CanonicalizeConfigTargetSchemaId(catalog_.schema_id);
  if (catalog_loaded_ && !force_refresh && !reconcile && same_schema) {
    const auto hits =
        SearchSettingDescriptors(catalog_.descriptors, "", group_utf8);
    std::vector<const SettingDescriptor*> items;
    items.reserve(hits.size());
    for (const auto& h : hits)
      items.push_back(h.descriptor);
    PostDescriptorPage(L"general.list", request_id, items, page);
    return;
  }

  // M10: Never silently drop an active dirty general draft on catalog reload /
  // schema switch (except explicit single-target recovery reconciliation).
  if (!reconcile && HasDirtyGeneralDraft()) {
    if (callbacks_.post_message) {
      SkinFields out;
      out[L"request"] = std::to_wstring(request_id);
      out[L"ok"] = L"0";
      out[L"code"] = L"draft_conflict";
      out[L"diagnostic"] =
          L"Active dirty general draft exists; save or discard before reloading or switching schema";
      callbacks_.post_message(EncodeSkinMessage(L"general.list", out));
    }
    return;
  }

  auto snap = std::make_shared<DescriptorCatalogSnapshot>();
  auto alive = alive_;
  auto read_fn = callbacks_.read_descriptors;

  const SkinWorkerSubmitStatus status = SubmitJob(
      /*job_mode=*/0,
      [snap, read_fn, schema_id]() {
        if (read_fn)
          *snap = read_fn(schema_id);
      },
      [this, alive, request_id, group_utf8, page, reconcile, reconcile_target,
       snap](bool work_ok) {
        if (!alive->load() || !callbacks_.post_message)
          return;
        if (!work_ok || !snap->ok) {
          SkinFields out;
          out[L"request"] = std::to_wstring(request_id);
          out[L"ok"] = L"0";
          out[L"code"] = L"read_failed";
          callbacks_.post_message(EncodeSkinMessage(L"general.list", out));
          return;
        }

        // M10: Re-check in case a general draft became dirty while reading.
        if (!reconcile && HasDirtyGeneralDraft()) {
          SkinFields out;
          out[L"request"] = std::to_wstring(request_id);
          out[L"ok"] = L"0";
          out[L"code"] = L"draft_conflict";
          out[L"diagnostic"] =
              L"Active dirty general draft exists; save or discard before reloading or switching schema";
          callbacks_.post_message(EncodeSkinMessage(L"general.list", out));
          return;
        }

        // H10: Clear ONLY the single explicitly requested reconcileTarget!
        if (reconcile && coordinator_) {
          coordinator_->ClearRecoveryRequired(reconcile_target);
        }

        const bool preserve_unrelated_draft =
            reconcile && HasDirtyGeneralDraft() &&
            !(general_draft_.target == reconcile_target) &&
            CanonicalizeConfigTargetSchemaId(snap->schema_id) ==
                CanonicalizeConfigTargetSchemaId(catalog_.schema_id);

        // Issue revisions for targets without a preserved unrelated dirty draft
        // (H4: non-revoking when unchanged; M10/H10: keep preserved draft's
        // original revision token intact so external edits cannot be silently
        // rebound and overwritten!).
        const ConfigTarget t_def{ConfigTargetKind::kDefault, ""};
        const ConfigTarget t_wsl{ConfigTargetKind::kWeasel, ""};
        const bool keep_def_rev =
            preserve_unrelated_draft && (general_draft_.target == t_def);
        const bool keep_wsl_rev =
            preserve_unrelated_draft && (general_draft_.target == t_wsl);

        std::map<ConfigTarget, std::string> next_revisions;
        DocumentRevision rev_def, rev_wsl, rev_sc;
        if (keep_def_rev) {
          next_revisions[t_def] = general_draft_.revision_token;
        } else {
          if (!coordinator_->IssueRevision(t_def, snap->default_custom_snapshot,
                                           snap->default_custom_sha256, 1,
                                           &rev_def)) {
            SkinFields out;
            out[L"request"] = std::to_wstring(request_id);
            out[L"ok"] = L"0";
            out[L"code"] = L"read_failed";
            callbacks_.post_message(EncodeSkinMessage(L"general.list", out));
            return;
          }
          next_revisions[t_def] = rev_def.token;
        }
        if (keep_wsl_rev) {
          next_revisions[t_wsl] = general_draft_.revision_token;
        } else {
          if (!coordinator_->IssueRevision(t_wsl, snap->weasel_custom_snapshot,
                                           snap->weasel_custom_sha256, 1,
                                           &rev_wsl)) {
            SkinFields out;
            out[L"request"] = std::to_wstring(request_id);
            out[L"ok"] = L"0";
            out[L"code"] = L"read_failed";
            callbacks_.post_message(EncodeSkinMessage(L"general.list", out));
            return;
          }
          next_revisions[t_wsl] = rev_wsl.token;
        }

        if (!snap->schema_id.empty()) {
          const ConfigTarget st{ConfigTargetKind::kSchema, snap->schema_id};
          if (preserve_unrelated_draft && general_draft_.target == st) {
            next_revisions[st] = general_draft_.revision_token;
          } else if (coordinator_->IssueRevision(st,
                                                 snap->schema_custom_snapshot,
                                                 snap->schema_custom_sha256, 1,
                                                 &rev_sc)) {
            next_revisions[st] = rev_sc.token;
          }
        }

        target_revisions_ = std::move(next_revisions);
        if (!preserve_unrelated_draft) {
          ClearGeneralDraft();
        }
        catalog_ = *snap;
        catalog_loaded_ = true;

        const auto hits =
            SearchSettingDescriptors(catalog_.descriptors, "", group_utf8);
        std::vector<const SettingDescriptor*> items;
        items.reserve(hits.size());
        for (const auto& h : hits)
          items.push_back(h.descriptor);
        PostDescriptorPage(L"general.list", request_id, items, page);
      });

  if (status != SkinWorkerSubmitStatus::kAccepted && callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"ok"] = L"0";
    out[L"code"] =
        (status == SkinWorkerSubmitStatus::kBusy) ? L"busy" : L"conflict";
    callbacks_.post_message(EncodeSkinMessage(L"general.list", out));
  }
}

void GeneralPanelController::HandleGeneralSearch(uint64_t request_id,
                                                 const SkinFields& fields) {
  std::string schema_id;
  if (HasKey(fields, L"schema") && !FieldVal(fields, L"schema").empty()) {
    ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"schema"),
                                                &schema_id, 128u);
  }
  if (schema_id.empty()) {
    if (HasDirtyGeneralDraft() && catalog_loaded_) {
      schema_id = catalog_.schema_id;
    } else if (coordinator_ && !coordinator_->SelectedSchemaId().empty()) {
      schema_id = coordinator_->SelectedSchemaId();
    }
  }
  const std::string query_utf8 =
      ConfigurationCoordinator::WideToUtf8(FieldVal(fields, L"query"));
  const std::string group_utf8 =
      ConfigurationCoordinator::WideToUtf8(FieldVal(fields, L"group"));
  uint64_t page = 1;
  if (HasKey(fields, L"page")) {
    ConfigurationCoordinator::ParsePositiveUint64(FieldVal(fields, L"page"),
                                                  &page);
  }

  // M10: If catalog is unloaded OR requested schema differs from the loaded
  // catalog's schema_id, reload catalog for requested schema first (with fresh
  // catalog membership verification via read_descriptors) and then run the
  // search against the new schema's catalog — UNLESS an active dirty general
  // draft exists, in which case we MUST refuse without dropping the draft!
  const bool schema_mismatch =
      !schema_id.empty() &&
      CanonicalizeConfigTargetSchemaId(schema_id) !=
          CanonicalizeConfigTargetSchemaId(catalog_.schema_id);
  if (!catalog_loaded_ || schema_mismatch) {
    if (HasDirtyGeneralDraft()) {
      if (callbacks_.post_message) {
        SkinFields out;
        out[L"request"] = std::to_wstring(request_id);
        out[L"ok"] = L"0";
        out[L"code"] = L"draft_conflict";
        out[L"diagnostic"] =
            L"Active dirty general draft exists; save or discard before switching schema";
        callbacks_.post_message(EncodeSkinMessage(L"general.search", out));
      }
      return;
    }

    auto snap = std::make_shared<DescriptorCatalogSnapshot>();
    auto alive = alive_;
    auto read_fn = callbacks_.read_descriptors;

    const SkinWorkerSubmitStatus status = SubmitJob(
        /*job_mode=*/0,
        [snap, read_fn, schema_id]() {
          if (read_fn)
            *snap = read_fn(schema_id);
        },
        [this, alive, request_id, query_utf8, group_utf8, page,
         snap](bool work_ok) {
          if (!alive->load() || !callbacks_.post_message)
            return;
          if (!work_ok || !snap->ok) {
            SkinFields out;
            out[L"request"] = std::to_wstring(request_id);
            out[L"ok"] = L"0";
            out[L"code"] = ConfigurationCoordinator::AsciiToWide(
                snap->code.empty() ? "read_failed" : snap->code);
            callbacks_.post_message(EncodeSkinMessage(L"general.search", out));
            return;
          }

          // M10: Re-check in case a general draft became dirty while reading.
          if (HasDirtyGeneralDraft()) {
            SkinFields out;
            out[L"request"] = std::to_wstring(request_id);
            out[L"ok"] = L"0";
            out[L"code"] = L"draft_conflict";
            out[L"diagnostic"] =
                L"Active dirty general draft exists; save or discard before switching schema";
            callbacks_.post_message(EncodeSkinMessage(L"general.search", out));
            return;
          }

          target_revisions_.clear();
          DocumentRevision rev_def, rev_wsl, rev_sc;
          if (!coordinator_->IssueRevision({ConfigTargetKind::kDefault, ""},
                                           snap->default_custom_snapshot,
                                           snap->default_custom_sha256, 1,
                                           &rev_def) ||
              !coordinator_->IssueRevision({ConfigTargetKind::kWeasel, ""},
                                           snap->weasel_custom_snapshot,
                                           snap->weasel_custom_sha256, 1,
                                           &rev_wsl)) {
            SkinFields out;
            out[L"request"] = std::to_wstring(request_id);
            out[L"ok"] = L"0";
            out[L"code"] = L"read_failed";
            callbacks_.post_message(EncodeSkinMessage(L"general.search", out));
            return;
          }
          target_revisions_[{ConfigTargetKind::kDefault, ""}] = rev_def.token;
          target_revisions_[{ConfigTargetKind::kWeasel, ""}] = rev_wsl.token;

          if (!snap->schema_id.empty()) {
            const ConfigTarget st{ConfigTargetKind::kSchema, snap->schema_id};
            if (coordinator_->IssueRevision(st, snap->schema_custom_snapshot,
                                            snap->schema_custom_sha256, 1,
                                            &rev_sc)) {
              target_revisions_[st] = rev_sc.token;
            }
          }

          ClearGeneralDraft();
          catalog_ = *snap;
          catalog_loaded_ = true;

          const auto hits = SearchSettingDescriptors(catalog_.descriptors,
                                                     query_utf8, group_utf8);
          std::vector<const SettingDescriptor*> items;
          items.reserve(hits.size());
          for (const auto& h : hits)
            items.push_back(h.descriptor);
          PostDescriptorPage(L"general.search", request_id, items, page);
        });

    if (status != SkinWorkerSubmitStatus::kAccepted && callbacks_.post_message) {
      SkinFields out;
      out[L"request"] = std::to_wstring(request_id);
      out[L"ok"] = L"0";
      out[L"code"] =
          (status == SkinWorkerSubmitStatus::kBusy) ? L"busy" : L"conflict";
      callbacks_.post_message(EncodeSkinMessage(L"general.search", out));
    }
    return;
  }

  const auto hits =
      SearchSettingDescriptors(catalog_.descriptors, query_utf8, group_utf8);
  std::vector<const SettingDescriptor*> items;
  items.reserve(hits.size());
  for (const auto& h : hits)
    items.push_back(h.descriptor);
  PostDescriptorPage(L"general.search", request_id, items, page);
}

void GeneralPanelController::HandleGeneralDetail(uint64_t request_id,
                                                 const SkinFields& fields) {
  std::string item_id;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"item"),
                                              &item_id, 160u);
  if (!catalog_loaded_) {
    PostProtocolError(request_id, L"general.detail");
    return;
  }
  for (const auto& d : catalog_.descriptors) {
    if (d.id == item_id) {
      SkinFields out;
      out[L"request"] = std::to_wstring(request_id);
      out[L"ok"] = L"1";
      out[L"id"] = ConfigurationCoordinator::AsciiToWide(d.id);
      out[L"label"] = ConfigurationCoordinator::Utf8ToWide(d.label);
      out[L"help"] = ConfigurationCoordinator::Utf8ToWide(d.help);
      out[L"group"] = ConfigurationCoordinator::Utf8ToWide(d.group);
      out[L"source"] =
          ConfigurationCoordinator::AsciiToWide(DescriptorSourceString(d.source));
      out[L"type"] = ConfigurationCoordinator::AsciiToWide(
          DescriptorValueTypeString(d.type));
      out[L"path"] = ConfigurationCoordinator::Utf8ToWide(d.path);
      out[L"value"] = ConfigurationCoordinator::Utf8ToWide(d.value);
      out[L"overrideState"] = ConfigurationCoordinator::AsciiToWide(
          DescriptorOverrideStateString(d.override_state));
      out[L"writable"] = d.writable ? L"1" : L"0";
      out[L"readonlyReason"] =
          ConfigurationCoordinator::Utf8ToWide(d.readonly_reason);
      out[L"domain"] =
          ConfigurationCoordinator::Utf8ToWide(FormatDescriptorDomain(d));
      // M8: Structured indexed enum choices (no delimiter collision, bounded
      // <= 4096 percent-encoded wire chars per field, <= 64 total fields).
      if (d.type == DescriptorValueType::kEnum && !d.choices.empty()) {
        const size_t n = (std::min<size_t>)(d.choices.size(), 16u);
        out[L"choiceCount"] = std::to_wstring(n);
        for (size_t k = 0; k < n; ++k) {
          const std::wstring cp = L"c" + std::to_wstring(k);
          out[cp + L"_v"] = ConfigurationCoordinator::Utf8ToWide(
              TruncateUtf8ToMaxWireEncodedLength(d.choices[k], 4096u));
          const std::string& lbl =
              (k < d.choice_labels.size() && !d.choice_labels[k].empty())
                  ? d.choice_labels[k]
                  : d.choices[k];
          out[cp + L"_l"] = ConfigurationCoordinator::Utf8ToWide(
              TruncateUtf8ToMaxWireEncodedLength(lbl, 4096u));
        }
      }
      out[L"owner"] = ConfigurationCoordinator::AsciiToWide(d.owner);
      out[L"subtab"] = ConfigurationCoordinator::AsciiToWide(d.focus_subtab);
      out[L"focusItem"] = ConfigurationCoordinator::Utf8ToWide(d.focus_item);
      if (callbacks_.post_message) {
        callbacks_.post_message(EncodeSkinMessage(L"general.detail", out));
      }
      return;
    }
  }
  PostProtocolError(request_id, L"general.detail");
}

void GeneralPanelController::HandleGeneralBegin(uint64_t request_id,
                                                const SkinFields& fields) {
  ConfigTarget target;
  std::string rev;
  if (!ParseTargetFromFields(fields, &target) ||
      !ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"revision"),
                                                   &rev)) {
    PostProtocolError(request_id, L"general.begin");
    return;
  }

  std::wstring rec_bak;
  if (coordinator_->IsRecoveryRequired(target, &rec_bak)) {
    if (callbacks_.post_message) {
      SkinFields out;
      out[L"request"] = std::to_wstring(request_id);
      out[L"workspace"] = L"general";
      out[L"ok"] = L"0";
      out[L"code"] = L"recovery_required";
      out[L"recoveryRequired"] = L"1";
      out[L"backupDisplay"] = rec_bak;
      out[L"target"] =
          ConfigurationCoordinator::AsciiToWide(ConfigTargetFilename(target));
      out[L"recoveryTarget"] =
          ConfigurationCoordinator::AsciiToWide(FormatTargetKey(target));
      callbacks_.post_message(EncodeSkinMessage(L"config.draft", out));
    }
    return;
  }

  std::string draft_tok;
  std::string conflict_ws;
  if (!catalog_loaded_ ||
      !coordinator_->BeginDraft("general", target, rev, &draft_tok,
                                &conflict_ws)) {
    if (callbacks_.post_message) {
      SkinFields out;
      out[L"request"] = std::to_wstring(request_id);
      out[L"workspace"] = L"general";
      out[L"ok"] = L"0";
      out[L"code"] = conflict_ws.empty() ? L"conflict" : L"draft_conflict";
      out[L"conflictOwner"] =
          ConfigurationCoordinator::AsciiToWide(conflict_ws);
      out[L"target"] =
          ConfigurationCoordinator::AsciiToWide(ConfigTargetFilename(target));
      callbacks_.post_message(EncodeSkinMessage(L"config.draft", out));
    }
    return;
  }

  general_draft_token_ = draft_tok;
  general_draft_ = GeneralDraftState{};
  general_draft_.draft_token = draft_tok;
  general_draft_.revision_token = rev;
  general_draft_.target = target;

  if (callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"general";
    out[L"ok"] = L"1";
    out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_tok);
    out[L"revision"] = ConfigurationCoordinator::AsciiToWide(rev);
    out[L"target"] =
        ConfigurationCoordinator::AsciiToWide(TargetKindName(target.kind));
    out[L"dirty"] = L"0";
    out[L"sequence"] = L"1";
    callbacks_.post_message(EncodeSkinMessage(L"config.draft", out));
  }
}

void GeneralPanelController::HandleGeneralSet(uint64_t request_id,
                                              const SkinFields& fields) {
  std::string draft_tok;
  std::string item_id;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"draft"),
                                              &draft_tok);
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"item"),
                                              &item_id, 160u);
  const std::string val_utf8 =
      ConfigurationCoordinator::WideToUtf8(FieldVal(fields, L"value"));

  auto reply_err = [&](const wchar_t* code, const std::string& diag) {
    if (!callbacks_.post_message)
      return;
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"general";
    out[L"ok"] = L"0";
    out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_tok);
    out[L"item"] = ConfigurationCoordinator::AsciiToWide(item_id);
    out[L"code"] = code;
    out[L"diagnostic"] = ConfigurationCoordinator::Utf8ToWide(diag);
    callbacks_.post_message(EncodeSkinMessage(L"config.updated", out));
  };

  if (general_draft_token_.empty() || general_draft_token_ != draft_tok ||
      !catalog_loaded_) {
    reply_err(L"conflict", "Draft missing or expired");
    return;
  }
  if (coordinator_->IsRecoveryRequired(general_draft_.target)) {
    reply_err(L"recovery_required", "Target is locked pending manual recovery");
    return;
  }

  const SettingDescriptor* found = nullptr;
  for (const auto& d : catalog_.descriptors) {
    if (d.id == item_id) {
      found = &d;
      break;
    }
  }
  if (!found || !(found->target == general_draft_.target)) {
    reply_err(L"validation_failed",
              "Descriptor not found or targets a different file");
    return;
  }

  const auto vres = ValidateDescriptorValue(*found, val_utf8);
  if (!vres.ok) {
    reply_err(L"validation_failed", vres.diagnostic);
    return;
  }

  general_draft_.overrides[item_id] = vres.normalized_value;
  coordinator_->MarkDraftDirty(general_draft_token_,
                               !general_draft_.overrides.empty());

  if (callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"general";
    out[L"ok"] = L"1";
    out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_tok);
    out[L"item"] = ConfigurationCoordinator::AsciiToWide(item_id);
    out[L"value"] = ConfigurationCoordinator::Utf8ToWide(vres.normalized_value);
    out[L"dirty"] = L"1";
    callbacks_.post_message(EncodeSkinMessage(L"config.updated", out));
  }
}

void GeneralPanelController::HandleGeneralApply(uint64_t request_id,
                                                const SkinFields& fields) {
  std::string draft_tok;
  std::string rev_tok;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"draft"),
                                              &draft_tok);
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"revision"),
                                              &rev_tok);

  if (callbacks_.is_host_busy && callbacks_.is_host_busy()) {
    PostConfigResult(request_id, L"general.apply", false, L"busy", "validate");
    return;
  }
  if (!catalog_loaded_ || general_draft_token_.empty() ||
      general_draft_token_ != draft_tok || rev_tok.empty() ||
      rev_tok != general_draft_.revision_token) {
    PostConfigResult(request_id, L"general.apply", false, L"conflict",
                     "validate");
    return;
  }

  const ConfigTarget target = general_draft_.target;
  std::wstring rec_bak;
  if (coordinator_->IsRecoveryRequired(target, &rec_bak)) {
    PostConfigResult(request_id, L"general.apply", false, L"recovery_required",
                     "validate", "", rec_bak, false, true, false, false,
                     "Target file is locked pending manual recovery", 0, 0,
                     false, FormatTargetKey(target));
    return;
  }
  DocumentRevision doc_rev;
  if (!coordinator_->ValidateRevision(target, rev_tok, &doc_rev)) {
    PostConfigResult(request_id, L"general.apply", false, L"conflict",
                     "validate");
    return;
  }

  std::string lock_owner;
  if (coordinator_->IsTargetLockedByOtherWorkspace(target, "general",
                                                   &lock_owner)) {
    PostConfigResult(request_id, L"general.apply", false, L"conflict",
                     "validate", "", L"", false, false, false, false,
                     "Competing dirty draft in " + lock_owner);
    return;
  }

  GeneralApplyRequest req;
  req.user_dir = catalog_.user_dir;
  req.shared_dir = callbacks_.shared_dir;
  req.target = target;
  req.expected_snapshot = doc_rev.file_snapshot;
  req.expected_sha256 = doc_rev.sha256;
  req.overrides = general_draft_.overrides;

  auto apply_res = std::make_shared<GeneralApplyResult>();
  auto alive = alive_;
  auto apply_fn = callbacks_.apply_general;

  if (callbacks_.set_host_busy)
    callbacks_.set_host_busy(true, L"general.apply");

  const SkinWorkerSubmitStatus status = SubmitJob(
      /*job_mode=*/2,
      [apply_res, apply_fn, req]() {
        if (apply_fn)
          *apply_res = apply_fn(req);
      },
      [this, alive, request_id, target, apply_res](bool work_ok) {
        if (!alive->load())
          return;
        if (callbacks_.set_host_busy)
          callbacks_.set_host_busy(false, L"");

        if (!work_ok) {
          PostConfigResult(request_id, L"general.apply", false,
                           L"deploy_failed_rolled_back", "deploy");
          return;
        }

        const bool ok = apply_res->Succeeded();
        const std::wstring code_w = ConfigurationCoordinator::AsciiToWide(
            ConfigTransactionCodeString(apply_res->code));
        const std::wstring bak_display =
            !apply_res->backup_file.empty()
                ? apply_res->backup_file.wstring()
                : (apply_res->backup_dir.empty()
                       ? L""
                       : apply_res->backup_dir.wstring());
        std::string new_rev;
        bool post_publish_conflict = false;

        if (apply_res->recovery_required) {
          ClearGeneralDraft();
          target_revisions_.erase(target);
          coordinator_->MarkRecoveryRequired(target, bak_display);
        } else if (ok) {
          if (apply_res->final_snapshot_matches_published) {
            for (const auto& [item_id, val] : general_draft_.overrides) {
              for (auto& d : catalog_.descriptors) {
                if (d.id == item_id) {
                  d.value = val;
                  d.override_state = DescriptorOverrideState::kExplicit;
                  break;
                }
              }
            }
          }
          ClearGeneralDraft();
          // H3: Keep catalog_loaded_ == true and ALWAYS call InvalidateTarget
          // BEFORE IssueRevision so an immediate second edit & save succeeds
          // without forcing a full reload!
          coordinator_->InvalidateTarget(target);
          if (!apply_res->final_snapshot_matches_published) {
            // H2: External modification occurred after publish — NEVER bind
            // caller's edits or issue a writable revision from an unmerged
            // post-deploy snapshot! Require explicit reload before further edits.
            post_publish_conflict = true;
            catalog_loaded_ = false;
            target_revisions_.erase(target);
          } else {
            DocumentRevision rev;
            if (coordinator_->IssueRevision(target, apply_res->final_snapshot,
                                            apply_res->final_sha256, 1, &rev)) {
              target_revisions_[target] = rev.token;
              new_rev = rev.token;
            }
          }
          if (callbacks_.on_config_committed) {
            callbacks_.on_config_committed(target);
          }
        } else if (apply_res->code == ConfigTransactionCode::kConflict) {
          // H2: Do NOT advance writable revision on external conflict!
          coordinator_->InvalidateTarget(target);
          target_revisions_.erase(target);
        } else {
          new_rev = LatestRevisionFor(target);
        }

        const bool reload_failed =
            apply_res->reload_failed ||
            (apply_res->code == ConfigTransactionCode::kReloadFailed);
        PostConfigResult(
            request_id, L"general.apply", ok, code_w.c_str(), apply_res->phase,
            new_rev, bak_display, apply_res->rolled_back,
            apply_res->recovery_required, apply_res->reload_pending,
            reload_failed, apply_res->diagnostic, 0, 0, post_publish_conflict,
            apply_res->recovery_required ? FormatTargetKey(target)
                                         : std::string());
      });

  if (status != SkinWorkerSubmitStatus::kAccepted) {
    if (callbacks_.set_host_busy)
      callbacks_.set_host_busy(false, L"");
    PostConfigResult(
        request_id, L"general.apply", false,
        (status == SkinWorkerSubmitStatus::kBusy) ? L"busy" : L"conflict",
        "validate");
  }
}

void GeneralPanelController::HandleTextOpen(uint64_t request_id,
                                            const SkinFields& fields) {
  ConfigTarget target;
  if (!ParseTargetFromFields(fields, &target)) {
    PostProtocolError(request_id, L"text.open");
    return;
  }
  const bool reconcile = (FieldVal(fields, L"reconcile") == L"1");

  auto snap = std::make_shared<AdvancedDocumentSnapshot>();
  auto alive = alive_;
  auto open_fn = callbacks_.open_text_document;

  const SkinWorkerSubmitStatus status = SubmitJob(
      /*job_mode=*/1,
      [snap, open_fn, target]() {
        if (open_fn)
          *snap = open_fn(target);
      },
      [this, alive, request_id, target, reconcile, snap](bool work_ok) {
        if (!alive->load() || !callbacks_.post_message)
          return;
        if (!work_ok || !snap->ok) {
          SkinFields out;
          out[L"request"] = std::to_wstring(request_id);
          out[L"ok"] = L"0";
          out[L"code"] = ConfigurationCoordinator::AsciiToWide(
              snap->code.empty() ? "read_failed" : snap->code);
          out[L"diagnostic"] =
              ConfigurationCoordinator::Utf8ToWide(snap->diagnostic);
          callbacks_.post_message(EncodeSkinMessage(L"text.document", out));
          return;
        }

        if (reconcile && coordinator_) {
          coordinator_->ClearRecoveryRequired(target);
        }

        std::string doc_tok;
        DocumentRevision rev;
        if (!GenerateCsprngSessionToken("doc", callbacks_.fail_rng_for_test,
                                        &doc_tok) ||
            !coordinator_->IssueRevision(target, snap->file_snapshot,
                                         snap->sha256, 1, &rev)) {
          SkinFields out;
          out[L"request"] = std::to_wstring(request_id);
          out[L"ok"] = L"0";
          out[L"code"] = L"read_failed";
          callbacks_.post_message(EncodeSkinMessage(L"text.document", out));
          return;
        }

        ClearTextUpload();
        active_doc_token_ = doc_tok;
        active_doc_revision_ = rev.token;
        active_doc_ = *snap;
        target_revisions_[target] = rev.token;

        std::string lock_owner;
        const bool locked = coordinator_->IsTargetLockedByOtherWorkspace(
            target, "advanced", &lock_owner);
        std::wstring rec_bak;
        const bool rec_locked =
            coordinator_->IsRecoveryRequired(target, &rec_bak);

        SkinFields out;
        out[L"request"] = std::to_wstring(request_id);
        out[L"ok"] = L"1";
        out[L"document"] = ConfigurationCoordinator::AsciiToWide(doc_tok);
        out[L"target"] =
            ConfigurationCoordinator::AsciiToWide(TargetKindName(target.kind));
        if (target.kind == ConfigTargetKind::kSchema) {
          out[L"schema"] =
              ConfigurationCoordinator::AsciiToWide(target.schema_id);
        }
        out[L"filename"] =
            ConfigurationCoordinator::AsciiToWide(snap->display_filename);
        out[L"revision"] = ConfigurationCoordinator::AsciiToWide(rev.token);
        out[L"bytes"] = std::to_wstring(snap->raw_bytes.size());
        out[L"actualSize"] = std::to_wstring(snap->actual_file_size);
        out[L"bom"] = snap->has_bom ? L"1" : L"0";
        out[L"eol"] = (snap->eol == "\n")
                          ? L"LF"
                          : ((snap->eol == "mixed") ? L"MIXED" : L"CRLF");
        out[L"editable"] = (snap->editable && !locked && !rec_locked) ? L"1" : L"0";
        out[L"oversized"] = snap->oversized_readonly ? L"1" : L"0";
        out[L"managed"] = snap->has_managed_regions ? L"1" : L"0";
        out[L"lockedBy"] =
            locked ? ConfigurationCoordinator::AsciiToWide(lock_owner) : L"";
        out[L"recoveryRequired"] = rec_locked ? L"1" : L"0";
        if (rec_locked && !rec_bak.empty()) {
          out[L"backupDisplay"] = rec_bak;
        }
        out[L"initialInvalid"] = snap->initial_syntax_invalid ? L"1" : L"0";
        if (snap->initial_syntax_invalid) {
          out[L"errorLine"] = std::to_wstring(snap->initial_error_line);
          out[L"errorCol"] = std::to_wstring(snap->initial_error_column);
          out[L"errorDiag"] = ConfigurationCoordinator::Utf8ToWide(
              snap->initial_error_diagnostic);
        }
        callbacks_.post_message(EncodeSkinMessage(L"text.document", out));
      });

  if (status != SkinWorkerSubmitStatus::kAccepted && callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"ok"] = L"0";
    out[L"code"] =
        (status == SkinWorkerSubmitStatus::kBusy) ? L"busy" : L"conflict";
    callbacks_.post_message(EncodeSkinMessage(L"text.document", out));
  }
}

void GeneralPanelController::HandleTextRead(uint64_t request_id,
                                            const SkinFields& fields) {
  std::string doc_tok;
  uint64_t offset = 0;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"document"),
                                              &doc_tok);
  ParseNonNegativeUint64(FieldVal(fields, L"offset"), &offset);

  if (active_doc_token_.empty() || active_doc_token_ != doc_tok ||
      offset > active_doc_.raw_bytes.size()) {
    PostProtocolError(request_id, L"text.read");
    return;
  }

  const size_t total = active_doc_.raw_bytes.size();
  const size_t len = (std::min)(kAdvancedRawChunkMaxBytes,
                                total - static_cast<size_t>(offset));
  const std::string encoded =
      len > 0 ? EncodeBase64Url(reinterpret_cast<const uint8_t*>(
                                    active_doc_.raw_bytes.data() + offset),
                                len)
              : std::string();
  const size_t next_off = static_cast<size_t>(offset) + len;
  const bool done = (next_off >= total);

  if (callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"ok"] = L"1";
    out[L"document"] = ConfigurationCoordinator::AsciiToWide(doc_tok);
    out[L"offset"] = std::to_wstring(offset);
    out[L"nextOffset"] = std::to_wstring(next_off);
    out[L"totalBytes"] = std::to_wstring(total);
    out[L"done"] = done ? L"1" : L"0";
    out[L"data"] = ConfigurationCoordinator::AsciiToWide(encoded);
    callbacks_.post_message(EncodeSkinMessage(L"text.part", out));
  }
}

void GeneralPanelController::HandleTextDirty(uint64_t request_id,
                                             const SkinFields& fields) {
  std::string doc_tok;
  std::string rev_tok;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"document"),
                                              &doc_tok);
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"revision"),
                                              &rev_tok);
  const bool dirty = (FieldVal(fields, L"dirty") == L"1");

  auto reply = [&](bool ok, const wchar_t* code, const std::string& owner,
                   const std::wstring& bak = L"") {
    if (!callbacks_.post_message)
      return;
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"advanced";
    out[L"ok"] = ok ? L"1" : L"0";
    if (code && code[0] != L'\0')
      out[L"code"] = code;
    if (!owner.empty())
      out[L"conflictOwner"] = ConfigurationCoordinator::AsciiToWide(owner);
    if (!bak.empty())
      out[L"backupDisplay"] = bak;
    out[L"draft"] = ConfigurationCoordinator::AsciiToWide(text_draft_token_);
    out[L"dirty"] = text_dirty_ ? L"1" : L"0";
    out[L"target"] = ConfigurationCoordinator::AsciiToWide(
        ConfigTargetFilename(active_doc_.target));
    callbacks_.post_message(EncodeSkinMessage(L"config.draft", out));
  };

  if (active_doc_token_.empty() || active_doc_token_ != doc_tok ||
      !active_doc_.editable) {
    reply(false, L"validation_failed", "");
    return;
  }
  if (!dirty) {
    text_dirty_ = false;
    if (!text_upload_.IsActive() && !text_draft_token_.empty() && coordinator_) {
      coordinator_->DiscardDraft(text_draft_token_);
      text_draft_token_.clear();
    } else if (!text_draft_token_.empty() && coordinator_) {
      coordinator_->MarkDraftDirty(text_draft_token_, false);
    }
    reply(true, L"ok", "");
    return;
  }

  std::wstring rec_bak;
  if (coordinator_->IsRecoveryRequired(active_doc_.target, &rec_bak)) {
    reply(false, L"recovery_required", "", rec_bak);
    return;
  }
  if (active_doc_revision_ != rev_tok) {
    reply(false, L"conflict", "");
    return;
  }

  if (text_draft_token_.empty()) {
    std::string draft_tok;
    std::string conflict_ws;
    if (!coordinator_->BeginDraft("advanced", active_doc_.target, rev_tok,
                                  &draft_tok, &conflict_ws)) {
      reply(false, conflict_ws.empty() ? L"conflict" : L"draft_conflict",
            conflict_ws);
      return;
    }
    text_draft_token_ = std::move(draft_tok);
  }
  text_dirty_ = true;
  coordinator_->MarkDraftDirty(text_draft_token_, true);
  reply(true, L"ok", "");
}

void GeneralPanelController::HandleTextBegin(uint64_t request_id,
                                             const SkinFields& fields) {
  std::string doc_tok;
  std::string rev_tok;
  uint64_t total_bytes = 0;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"document"),
                                              &doc_tok);
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"revision"),
                                              &rev_tok);
  ParseNonNegativeUint64(FieldVal(fields, L"bytes"), &total_bytes);

  auto reply_err = [&](const wchar_t* code, const std::string& owner,
                       const std::string& diag,
                       const std::wstring& bak = L"") {
    if (!callbacks_.post_message)
      return;
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"ok"] = L"0";
    out[L"code"] = code;
    out[L"conflictOwner"] = ConfigurationCoordinator::AsciiToWide(owner);
    out[L"diagnostic"] = ConfigurationCoordinator::Utf8ToWide(diag);
    if (!bak.empty())
      out[L"backupDisplay"] = bak;
    callbacks_.post_message(EncodeSkinMessage(L"text.upload", out));
  };

  if (active_doc_token_.empty() || active_doc_token_ != doc_tok ||
      !active_doc_.editable) {
    reply_err(L"validation_failed", "", "Document not open or read-only");
    return;
  }
  // M1: Verify requested target + schemaId agrees with the open document token!
  if (HasKey(fields, L"target")) {
    ConfigTarget req_target;
    if (!ParseTargetFromFields(fields, &req_target) ||
        !(req_target == active_doc_.target)) {
      reply_err(L"conflict", "",
                "Requested target does not match open document token");
      return;
    }
  }
  std::wstring rec_bak;
  if (coordinator_->IsRecoveryRequired(active_doc_.target, &rec_bak)) {
    reply_err(L"recovery_required", "",
              "Target file is locked pending manual recovery", rec_bak);
    return;
  }
  if (active_doc_revision_ != rev_tok ||
      !coordinator_->ValidateRevision(active_doc_.target, rev_tok)) {
    reply_err(L"conflict", "", "Document revision mismatch or expired");
    return;
  }

  // Acquire or reuse exclusive draft lock on this target file via
  // ConfigurationCoordinator (H1: preserve text_dirty_ ownership across
  // validation/retry cycles).
  text_upload_.Reset();
  std::string draft_tok = text_draft_token_;
  bool newly_acquired = false;
  if (draft_tok.empty() || !coordinator_->FindDraft(draft_tok).has_value()) {
    std::string conflict_ws;
    if (!coordinator_->BeginDraft("advanced", active_doc_.target, rev_tok,
                                  &draft_tok, &conflict_ws)) {
      reply_err(conflict_ws.empty() ? L"conflict" : L"draft_conflict",
                conflict_ws, "Target file locked by another workspace");
      return;
    }
    newly_acquired = true;
  }

  std::string upload_tok;
  std::string err;
  if (!GenerateCsprngSessionToken("upl", callbacks_.fail_rng_for_test,
                                  &upload_tok) ||
      !text_upload_.Begin(upload_tok, doc_tok, active_doc_.target, rev_tok,
                          static_cast<size_t>(total_bytes), NowMs(), &err)) {
    if (newly_acquired)
      coordinator_->DiscardDraft(draft_tok);
    reply_err(L"validation_failed", "", err);
    return;
  }

  text_draft_token_ = draft_tok;
  coordinator_->MarkDraftDirty(text_draft_token_, true);

  if (callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"ok"] = L"1";
    out[L"upload"] = ConfigurationCoordinator::AsciiToWide(upload_tok);
    out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_tok);
    out[L"nextOffset"] = L"0";
    out[L"complete"] = (total_bytes == 0) ? L"1" : L"0";
    callbacks_.post_message(EncodeSkinMessage(L"text.upload", out));
  }
}

void GeneralPanelController::HandleTextPart(uint64_t request_id,
                                            const SkinFields& fields) {
  std::string upload_tok;
  uint64_t offset = 0;
  std::string b64_data;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"upload"),
                                              &upload_tok);
  ParseNonNegativeUint64(FieldVal(fields, L"offset"), &offset);
  if (!ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"data"),
                                                   &b64_data, 4096u)) {
    PostProtocolError(request_id, L"text.part");
    return;
  }

  if (!text_upload_.IsActive() || text_upload_.UploadToken() != upload_tok) {
    if (callbacks_.post_message) {
      SkinFields out;
      out[L"request"] = std::to_wstring(request_id);
      out[L"ok"] = L"0";
      out[L"code"] = L"conflict";
      out[L"diagnostic"] = L"Upload session not active or expired";
      callbacks_.post_message(EncodeSkinMessage(L"text.upload", out));
    }
    return;
  }

  size_t next_off = 0;
  bool complete = false;
  std::string err;
  if (!text_upload_.AppendPart(static_cast<size_t>(offset), b64_data, NowMs(),
                               &next_off, &complete, &err)) {
    if (callbacks_.post_message) {
      SkinFields out;
      out[L"request"] = std::to_wstring(request_id);
      out[L"ok"] = L"0";
      out[L"upload"] = ConfigurationCoordinator::AsciiToWide(upload_tok);
      out[L"code"] = L"validation_failed";
      out[L"diagnostic"] = ConfigurationCoordinator::Utf8ToWide(err);
      callbacks_.post_message(EncodeSkinMessage(L"text.upload", out));
    }
    return;
  }

  if (callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"ok"] = L"1";
    out[L"upload"] = ConfigurationCoordinator::AsciiToWide(upload_tok);
    out[L"nextOffset"] = std::to_wstring(next_off);
    out[L"complete"] = complete ? L"1" : L"0";
    callbacks_.post_message(EncodeSkinMessage(L"text.upload", out));
  }
}

void GeneralPanelController::HandleTextValidate(uint64_t request_id,
                                                const SkinFields& fields) {
  std::string upload_tok;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"upload"),
                                              &upload_tok);

  if (!text_upload_.IsActive() || text_upload_.UploadToken() != upload_tok ||
      !text_upload_.IsComplete() || text_upload_.IsExpired(NowMs())) {
    if (callbacks_.post_message) {
      SkinFields out;
      out[L"request"] = std::to_wstring(request_id);
      out[L"ok"] = L"0";
      out[L"code"] = L"conflict";
      out[L"diagnostic"] = L"Upload incomplete or expired";
      callbacks_.post_message(EncodeSkinMessage(L"text.validation", out));
    }
    return;
  }

  const std::string proposed = text_upload_.Bytes();
  const std::string original = active_doc_.raw_bytes;
  const ConfigTarget target = text_upload_.Target();
  // M1: Verify document token AND requested target + schemaId match upload's
  // bound ConfigTarget so UI/backend can never save to a mismatched schema!
  if (active_doc_token_.empty() ||
      active_doc_token_ != text_upload_.DocumentToken() ||
      !(active_doc_.target == target)) {
    PostConfigResult(request_id, L"text.apply", false, L"conflict", "validate",
                     "", L"", false, false, false, false,
                     "Active document no longer matches uploaded target");
    return;
  }
  if (HasKey(fields, L"target")) {
    ConfigTarget req_target;
    if (!ParseTargetFromFields(fields, &req_target) || !(req_target == target)) {
      PostConfigResult(request_id, L"text.apply", false, L"conflict", "validate",
                       "", L"", false, false, false, false,
                       "Requested target does not match uploaded document target");
      return;
    }
  }
  auto vres = std::make_shared<AdvancedTextValidationResult>();
  auto alive = alive_;
  auto val_fn = callbacks_.validate_text;

  const SkinWorkerSubmitStatus status = SubmitJob(
      /*job_mode=*/0,
      [vres, val_fn, proposed, original, target]() {
        if (val_fn)
          *vres = val_fn(proposed, original, target);
      },
      [this, alive, request_id, upload_tok, vres](bool work_ok) {
        if (!alive->load() || !callbacks_.post_message)
          return;
        if (!work_ok || !text_upload_.IsActive() ||
            text_upload_.UploadToken() != upload_tok) {
          SkinFields out;
          out[L"request"] = std::to_wstring(request_id);
          out[L"ok"] = L"0";
          out[L"code"] = L"conflict";
          callbacks_.post_message(EncodeSkinMessage(L"text.validation", out));
          return;
        }

        std::string val_tok;
        if (vres->ok) {
          if (!GenerateCsprngSessionToken("val", callbacks_.fail_rng_for_test,
                                          &val_tok)) {
            SkinFields out;
            out[L"request"] = std::to_wstring(request_id);
            out[L"ok"] = L"0";
            out[L"code"] = L"validation_failed";
            callbacks_.post_message(EncodeSkinMessage(L"text.validation", out));
            return;
          }
          text_upload_.BindValidation(val_tok, vres->sha256);
        }

        SkinFields out;
        out[L"request"] = std::to_wstring(request_id);
        out[L"ok"] = vres->ok ? L"1" : L"0";
        out[L"upload"] = ConfigurationCoordinator::AsciiToWide(upload_tok);
        out[L"validation"] = ConfigurationCoordinator::AsciiToWide(val_tok);
        out[L"code"] = ConfigurationCoordinator::AsciiToWide(
            vres->code.empty() ? (vres->ok ? "ok" : "validation_failed")
                               : vres->code);
        out[L"line"] = std::to_wstring(vres->line);
        out[L"column"] = std::to_wstring(vres->column);
        out[L"diagnostic"] =
            ConfigurationCoordinator::Utf8ToWide(vres->diagnostic);
        out[L"emptyWarning"] = vres->empty_transition_warning ? L"1" : L"0";
        out[L"managedWarning"] = vres->managed_region_warning ? L"1" : L"0";
        callbacks_.post_message(EncodeSkinMessage(L"text.validation", out));
      });

  if (status != SkinWorkerSubmitStatus::kAccepted && callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"ok"] = L"0";
    out[L"code"] =
        (status == SkinWorkerSubmitStatus::kBusy) ? L"busy" : L"conflict";
    callbacks_.post_message(EncodeSkinMessage(L"text.validation", out));
  }
}

void GeneralPanelController::HandleTextApply(uint64_t request_id,
                                             const SkinFields& fields) {
  std::string upload_tok;
  std::string rev_tok;
  std::string val_tok;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"upload"),
                                              &upload_tok);
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"revision"),
                                              &rev_tok);
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"validation"),
                                              &val_tok);
  const bool confirm_empty = (FieldVal(fields, L"confirmEmpty") == L"1");
  const bool confirm_mixed_eol = (FieldVal(fields, L"confirmMixedEol") == L"1");

  if (callbacks_.is_host_busy && callbacks_.is_host_busy()) {
    PostConfigResult(request_id, L"text.apply", false, L"busy", "validate");
    return;
  }

  std::string verr;
  if (!text_upload_.IsActive() || text_upload_.UploadToken() != upload_tok ||
      !text_upload_.VerifyValidationToken(val_tok, rev_tok, NowMs(), &verr)) {
    PostConfigResult(request_id, L"text.apply", false, L"conflict", "validate",
                     "", L"", false, false, false, false, verr);
    return;
  }

  const ConfigTarget target = text_upload_.Target();
  // M1: Verify document token AND requested target + schemaId match upload's
  // bound ConfigTarget so UI/backend can never save to a mismatched schema!
  if (active_doc_token_.empty() ||
      active_doc_token_ != text_upload_.DocumentToken() ||
      !(active_doc_.target == target)) {
    PostConfigResult(request_id, L"text.apply", false, L"conflict", "validate",
                     "", L"", false, false, false, false,
                     "Active document no longer matches uploaded target");
    return;
  }
  if (HasKey(fields, L"target")) {
    ConfigTarget req_target;
    if (!ParseTargetFromFields(fields, &req_target) || !(req_target == target)) {
      PostConfigResult(request_id, L"text.apply", false, L"conflict", "validate",
                       "", L"", false, false, false, false,
                       "Requested target does not match uploaded document target");
      return;
    }
  }
  std::wstring rec_bak;
  if (coordinator_->IsRecoveryRequired(target, &rec_bak)) {
    PostConfigResult(request_id, L"text.apply", false, L"recovery_required",
                     "validate", "", rec_bak, false, true, false, false,
                     "Target file is locked pending manual recovery");
    return;
  }
  DocumentRevision doc_rev;
  if (!coordinator_->ValidateRevision(target, rev_tok, &doc_rev)) {
    PostConfigResult(request_id, L"text.apply", false, L"conflict", "validate");
    return;
  }

  std::string lock_owner;
  if (coordinator_->IsTargetLockedByOtherWorkspace(target, "advanced",
                                                   &lock_owner)) {
    PostConfigResult(request_id, L"text.apply", false, L"conflict", "validate",
                     "", L"", false, false, false, false,
                     "Competing dirty draft in " + lock_owner);
    return;
  }

  AdvancedTextApplyRequest req;
  if (callbacks_.resolve_target_dir) {
    req.user_dir = callbacks_.resolve_target_dir().path;
  } else {
    req.user_dir = catalog_.user_dir;
  }
  req.shared_dir = callbacks_.shared_dir;
  req.target = target;
  req.expected_snapshot = doc_rev.file_snapshot;
  req.expected_sha256 = doc_rev.sha256;
  req.proposed_bytes = text_upload_.Bytes();
  req.confirm_empty_transition = confirm_empty;
  req.confirm_mixed_eol_normalization = confirm_mixed_eol;

  auto apply_res = std::make_shared<AdvancedTextApplyResult>();
  auto alive = alive_;
  auto apply_fn = callbacks_.apply_text;

  if (callbacks_.set_host_busy)
    callbacks_.set_host_busy(true, L"text.apply");

  const SkinWorkerSubmitStatus status = SubmitJob(
      /*job_mode=*/2,
      [apply_res, apply_fn, req]() {
        if (apply_fn)
          *apply_res = apply_fn(req);
      },
      [this, alive, request_id, target, apply_res,
       proposed = req.proposed_bytes](bool work_ok) {
        if (!alive->load())
          return;
        if (callbacks_.set_host_busy)
          callbacks_.set_host_busy(false, L"");

        if (!work_ok) {
          PostConfigResult(request_id, L"text.apply", false,
                           L"deploy_failed_rolled_back", "deploy");
          return;
        }

        const bool ok = apply_res->Succeeded();
        const std::wstring code_w = ConfigurationCoordinator::AsciiToWide(
            ConfigTransactionCodeString(apply_res->code));
        const std::wstring bak_display =
            !apply_res->backup_file.empty()
                ? apply_res->backup_file.wstring()
                : (apply_res->backup_dir.empty()
                       ? L""
                       : apply_res->backup_dir.wstring());
        std::string new_rev;
        bool post_publish_conflict = false;

        if (apply_res->recovery_required) {
          // H10: Lock target persistently until explicit user reconcile/reload!
          text_upload_.MarkConsumed();
          text_draft_token_.clear();
          active_doc_revision_.clear();
          target_revisions_.erase(target);
          coordinator_->MarkRecoveryRequired(target, bak_display);
        } else if (ok) {
          // Reject replay after successful commit!
          text_upload_.MarkConsumed();
          if (!text_draft_token_.empty() && coordinator_) {
            coordinator_->DiscardDraft(text_draft_token_);
          }
          text_draft_token_.clear();
          text_dirty_ = false;
          catalog_loaded_ = false;

          // H3: ALWAYS call InvalidateTarget BEFORE IssueRevision!
          coordinator_->InvalidateTarget(target);
          if (!apply_res->final_snapshot_matches_published) {
            // H2: External modification occurred after publish — NEVER bind
            // caller's submitted text or issue a writable revision from an
            // unmerged post-deploy snapshot! Require explicit reload before
            // further edits.
            post_publish_conflict = true;
            active_doc_revision_.clear();
            target_revisions_.erase(target);
          } else {
            active_doc_.raw_bytes = proposed;
            active_doc_.file_snapshot = apply_res->final_snapshot;
            active_doc_.sha256 = apply_res->final_sha256;
            DocumentRevision rev;
            if (apply_res->final_snapshot.state !=
                    weasel::FileHashState::kReadError &&
                coordinator_->IssueRevision(target, apply_res->final_snapshot,
                                            apply_res->final_sha256, 1, &rev)) {
              target_revisions_[target] = rev.token;
              active_doc_revision_ = rev.token;
              new_rev = rev.token;
            }
          }
          if (callbacks_.on_config_committed) {
            callbacks_.on_config_committed(target);
          }
        } else if (apply_res->code == ConfigTransactionCode::kConflict) {
          // H2: External conflict — NEVER issue a writable revision from the
          // unmerged external snapshot! Invalidate stale revision so retry is
          // rejected until explicit reload, while preserving text_dirty_!
          text_upload_.MarkConsumed();
          coordinator_->InvalidateTarget(target);
          target_revisions_.erase(target);
          text_draft_token_.clear();
          // Keep text_dirty_ = true so WM_CLOSE still guards the user's draft.
        } else {
          // Rolled back or validation failure: consume old upload while
          // preserving local dirty draft & valid revision for correction!
          text_upload_.MarkConsumed();
          new_rev = active_doc_revision_;
        }

        const bool reload_failed =
            apply_res->reload_failed ||
            (apply_res->code == ConfigTransactionCode::kReloadFailed);
        PostConfigResult(
            request_id, L"text.apply", ok, code_w.c_str(), apply_res->phase,
            new_rev, bak_display, apply_res->rolled_back,
            apply_res->recovery_required, apply_res->reload_pending,
            reload_failed, apply_res->diagnostic, apply_res->error_line,
            apply_res->error_column, post_publish_conflict);
      });

  if (status != SkinWorkerSubmitStatus::kAccepted) {
    if (callbacks_.set_host_busy)
      callbacks_.set_host_busy(false, L"");
    PostConfigResult(
        request_id, L"text.apply", false,
        (status == SkinWorkerSubmitStatus::kBusy) ? L"busy" : L"conflict",
        "validate");
  }
}

void GeneralPanelController::HandleTextCancel(uint64_t request_id,
                                              const SkinFields& fields) {
  std::string upload_tok;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"upload"),
                                              &upload_tok);
  if (!text_upload_.IsActive() || text_upload_.UploadToken() != upload_tok) {
    PostProtocolError(request_id, L"text.cancel");
    return;
  }
  const std::string draft_tok = text_draft_token_;
  text_upload_.MarkConsumed();
  // H1: Validation-only cancel MUST NOT clear native dirty draft ownership!
  if (!text_dirty_ && !text_draft_token_.empty() && coordinator_) {
    coordinator_->DiscardDraft(text_draft_token_);
    text_draft_token_.clear();
  }

  if (callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"advanced";
    out[L"ok"] = L"1";
    out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_tok);
    out[L"dirty"] = text_dirty_ ? L"1" : L"0";
    out[L"sequence"] = text_dirty_ ? L"1" : L"0";
    callbacks_.post_message(EncodeSkinMessage(L"config.draft", out));
  }
}

}  // namespace hare
