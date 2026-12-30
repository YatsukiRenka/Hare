// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SchemasPanel.h"

#include "SymbolSettings.h"

#include <algorithm>
#include <set>
#include <utility>

namespace hare {

namespace {

constexpr size_t kMaxSchemasQueryChars = 128u;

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

std::wstring ToLowerCopy(const std::wstring& s) {
  std::wstring out = s;
  for (wchar_t& ch : out) {
    if (ch >= L'A' && ch <= L'Z') {
      ch = static_cast<wchar_t>(ch - L'A' + L'a');
    }
  }
  return out;
}

bool ContainsCaseInsensitive(const std::wstring& haystack,
                             const std::wstring& needle_lower) {
  if (needle_lower.empty())
    return true;
  return ToLowerCopy(haystack).find(needle_lower) != std::wstring::npos;
}

std::wstring JoinPipeUtf8(const std::vector<std::string>& items) {
  std::wstring out;
  for (size_t i = 0; i < items.size(); ++i) {
    if (i > 0)
      out += L"|";
    out += ConfigurationCoordinator::Utf8ToWide(items[i]);
  }
  return out;
}

std::string SanitizeTabNewline(const std::string& text) {
  std::string out = text;
  for (char& c : out) {
    if (c == '\t' || c == '\r' || c == '\n') {
      c = ' ';
    }
  }
  return out;
}

bool ParseSyncSchemaIdList(const std::wstring& raw,
                           std::vector<std::string>* out_ids,
                           std::string* out_error) {
  if (out_ids)
    out_ids->clear();
  if (raw.empty())
    return true;
  std::set<std::string> seen;
  size_t pos = 0;
  while (pos <= raw.size()) {
    const size_t bar = raw.find(L'|', pos);
    const std::wstring part = (bar == std::wstring::npos)
                                  ? raw.substr(pos)
                                  : raw.substr(pos, bar - pos);
    std::string id;
    if (part.empty() ||
        !ConfigurationCoordinator::WideToAsciiStrict(part, &id, 128u) ||
        !IsValidSchemaId(id)) {
      if (out_error)
        *out_error = "Invalid schema ID in syncPageSizeSchemas";
      return false;
    }
    if (!seen.insert(id).second) {
      if (out_error)
        *out_error = "Duplicate schema ID in syncPageSizeSchemas";
      return false;
    }
    if (out_ids) {
      if (out_ids->size() >= 64u) {
        if (out_error)
          *out_error = "Too many schema IDs in syncPageSizeSchemas";
        return false;
      }
      out_ids->push_back(std::move(id));
    }
    if (bar == std::wstring::npos)
      break;
    pos = bar + 1u;
  }
  return true;
}

bool IsPhase92Verb(const std::wstring& verb) {
  return verb == L"schemas.list" || verb == L"schemas.detail" ||
         verb == L"schemas.begin" || verb == L"schemas.toggle" ||
         verb == L"schemas.move" || verb == L"schemas.options" ||
         verb == L"schemas.apply" || verb == L"schemas.deploy" ||
         verb == L"deploy.workspace" || verb == L"maintenance.tools" ||
         verb == L"tools.list" || verb == L"maintenance.launch" ||
         verb == L"tools.launch" || verb == L"maintenance.dict" ||
         verb == L"maintenance.dict_handoff" ||
         verb == L"maintenance.open_dir";
}

}  // namespace

bool ValidateSchemasVerbFields(const std::wstring& verb,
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
          *out_error = "Disallowed field for Phase 9.2 verb";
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

  if (verb == L"schemas.list") {
    if (!check_only({L"request", L"page", L"query", L"refresh", L"reconcile"}) ||
        !check_optional_page()) {
      return false;
    }
    if (HasKey(fields, L"query") &&
        FieldVal(fields, L"query").size() > kMaxSchemasQueryChars) {
      if (out_error)
        *out_error = "Query exceeds 128 characters";
      return false;
    }
    if (HasKey(fields, L"refresh")) {
      const std::wstring r = FieldVal(fields, L"refresh");
      if (r != L"0" && r != L"1")
        return false;
    }
    if (HasKey(fields, L"reconcile")) {
      const std::wstring r = FieldVal(fields, L"reconcile");
      if (r != L"0" && r != L"1")
        return false;
    }
    return true;
  }

  if (verb == L"schemas.detail") {
    std::string item;
    return check_only({L"request", L"revision", L"item"}) &&
           check_token(L"revision") && HasKey(fields, L"item") &&
           ConfigurationCoordinator::WideToAsciiStrict(
               FieldVal(fields, L"item"), &item, 128u) &&
           IsValidSchemaId(item);
  }

  if (verb == L"schemas.begin") {
    return check_only({L"request", L"revision"}) && check_token(L"revision");
  }

  if (verb == L"schemas.toggle") {
    std::string item;
    const std::wstring en = FieldVal(fields, L"enabled");
    return check_only({L"request", L"draft", L"item", L"enabled"}) &&
           check_token(L"draft") && HasKey(fields, L"item") &&
           ConfigurationCoordinator::WideToAsciiStrict(
               FieldVal(fields, L"item"), &item, 128u) &&
           IsValidSchemaId(item) && HasKey(fields, L"enabled") &&
           (en == L"0" || en == L"1");
  }

  if (verb == L"schemas.move") {
    std::string item;
    uint64_t pos = 0;
    return check_only({L"request", L"draft", L"item", L"position"}) &&
           check_token(L"draft") && HasKey(fields, L"item") &&
           ConfigurationCoordinator::WideToAsciiStrict(
               FieldVal(fields, L"item"), &item, 128u) &&
           IsValidSchemaId(item) && HasKey(fields, L"position") &&
           ParseNonNegativeUint64(FieldVal(fields, L"position"), &pos) &&
           pos < 512u;
  }

  if (verb == L"schemas.options") {
    std::set<std::wstring> allowed = {L"request", L"draft", L"pageSize",
                                      L"hotkeyCount", L"syncPageSizeSchemas"};
    for (size_t i = 0; i < kMaxSwitcherHotkeys; ++i) {
      allowed.insert(L"hotkey" + std::to_wstring(i));
    }
    if (!check_only(allowed) || !check_token(L"draft"))
      return false;
    if (HasKey(fields, L"syncPageSizeSchemas")) {
      std::vector<std::string> parsed_ids;
      if (!ParseSyncSchemaIdList(FieldVal(fields, L"syncPageSizeSchemas"),
                                 &parsed_ids, out_error)) {
        return false;
      }
    }
    if (HasKey(fields, L"pageSize")) {
      uint64_t ps = 0;
      if (!ConfigurationCoordinator::ParsePositiveUint64(
              FieldVal(fields, L"pageSize"), &ps) ||
          ps < static_cast<uint64_t>(kMinPageSize) ||
          ps > static_cast<uint64_t>(kMaxPageSize)) {
        if (out_error)
          *out_error = "pageSize must be between 1 and 10";
        return false;
      }
    }
    if (HasKey(fields, L"hotkeyCount")) {
      uint64_t cnt = 0;
      if (!ParseNonNegativeUint64(FieldVal(fields, L"hotkeyCount"), &cnt) ||
          cnt > kMaxSwitcherHotkeys) {
        if (out_error)
          *out_error = "hotkeyCount must be 0..8";
        return false;
      }
      for (size_t i = 0; i < cnt; ++i) {
        const std::wstring k = L"hotkey" + std::to_wstring(i);
        std::string hk;
        if (!HasKey(fields, k.c_str()) ||
            !ConfigurationCoordinator::WideToAsciiStrict(
                FieldVal(fields, k.c_str()), &hk, kMaxHotkeyAsciiLen)) {
          if (out_error)
            *out_error = "Missing or non-ASCII hotkey field";
          return false;
        }
      }
    }
    return true;
  }

  if (verb == L"schemas.apply") {
    return check_only({L"request", L"draft", L"revision", L"confirm"}) &&
           check_token(L"draft") && check_token(L"revision") &&
           HasKey(fields, L"confirm") && FieldVal(fields, L"confirm") == L"1";
  }

  if (verb == L"schemas.deploy" || verb == L"deploy.workspace") {
    if (!check_only({L"request", L"revision", L"confirm"}) ||
        !HasKey(fields, L"confirm") || FieldVal(fields, L"confirm") != L"1") {
      return false;
    }
    if (HasKey(fields, L"revision") && !FieldVal(fields, L"revision").empty()) {
      std::string rev;
      if (!ConfigurationCoordinator::WideToAsciiStrict(
              FieldVal(fields, L"revision"), &rev)) {
        return false;
      }
    }
    return true;
  }

  if (verb == L"maintenance.tools" || verb == L"tools.list") {
    return check_only({L"request", L"page"}) && check_optional_page();
  }

  if (verb == L"maintenance.launch" || verb == L"tools.launch") {
    const std::wstring cf = FieldVal(fields, L"confirm");
    return check_only({L"request", L"tool", L"confirm"}) &&
           check_token(L"tool") && HasKey(fields, L"confirm") &&
           (cf == L"0" || cf == L"1");
  }

  if (verb == L"maintenance.dict" || verb == L"maintenance.dict_handoff") {
    return check_only({L"request", L"confirm"}) && HasKey(fields, L"confirm") &&
           FieldVal(fields, L"confirm") == L"1";
  }

  if (verb == L"maintenance.open_dir") {
    if (!check_only({L"request", L"dir"}) || !HasKey(fields, L"dir")) {
      if (out_error)
        *out_error = "Missing or disallowed field for maintenance.open_dir";
      return false;
    }
    const std::wstring dir = FieldVal(fields, L"dir");
    if (dir != L"user" && dir != L"install" && dir != L"log") {
      if (out_error)
        *out_error = "dir must be one of user, install, log";
      return false;
    }
    return true;
  }

  if (out_error)
    *out_error = "Unknown Phase 9.2 verb";
  return false;
}

SchemasPanelController::SchemasPanelController(
    SchemasPanelHostCallbacks callbacks,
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

SchemasPanelController::~SchemasPanelController() {
  Shutdown();
}

void SchemasPanelController::Shutdown() {
  if (alive_)
    alive_->store(false);
  ClearLocalDraft();
  snapshot_loaded_ = false;
  last_revision_.clear();
  tool_catalog_ = ExternalToolCatalog{};
}

void SchemasPanelController::InvalidateCache(bool preserve_dirty_drafts) {
  if (preserve_dirty_drafts && HasDirtyDraft()) {
    return;
  }
  ClearLocalDraft();
  snapshot_loaded_ = false;
  last_revision_.clear();
}

void SchemasPanelController::ClearLocalDraft() {
  if (!active_draft_token_.empty() && coordinator_) {
    coordinator_->DiscardDraft(active_draft_token_);
  }
  active_draft_token_.clear();
  active_draft_ = DraftState{};
}

bool SchemasPanelController::HasDirtyDraft() const {
  return !active_draft_token_.empty() &&
         (active_draft_.schemas_modified || active_draft_.hotkeys_modified ||
          active_draft_.page_size_modified ||
          !active_draft_.sync_page_size_schemas.empty());
}

bool SchemasPanelController::TryDiscardDraft(uint64_t request_id,
                                             const std::string& draft_token) {
  if (active_draft_token_.empty() || active_draft_token_ != draft_token)
    return false;
  ClearLocalDraft();
  if (callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"schemas";
    out[L"ok"] = L"1";
    out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_token);
    out[L"dirty"] = L"0";
    out[L"sequence"] = L"0";
    callbacks_.post_message(EncodeSkinMessage(L"config.draft", out));
  }
  if (snapshot_loaded_) {
    PostSchemasState(request_id);
  }
  return true;
}

bool SchemasPanelController::HandleMessage(const std::wstring& raw_message) {
  const size_t sep = raw_message.find(kSkinWireSeparator);
  const std::wstring raw_verb = raw_message.substr(0, sep);
  if (!IsPhase92Verb(raw_verb))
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
  if (!ValidateSchemasVerbFields(verb, fields, &val_err)) {
    PostProtocolError(request_id, verb);
    return true;
  }

  if (verb == L"schemas.list") {
    HandleSchemasList(request_id, fields);
  } else if (verb == L"schemas.detail") {
    HandleSchemasDetail(request_id, fields);
  } else if (verb == L"schemas.begin") {
    HandleSchemasBegin(request_id, fields);
  } else if (verb == L"schemas.toggle") {
    HandleSchemasToggle(request_id, fields);
  } else if (verb == L"schemas.move") {
    HandleSchemasMove(request_id, fields);
  } else if (verb == L"schemas.options") {
    HandleSchemasOptions(request_id, fields);
  } else if (verb == L"schemas.apply") {
    HandleSchemasApply(request_id, fields);
  } else if (verb == L"schemas.deploy" || verb == L"deploy.workspace") {
    HandleSchemasDeploy(request_id, fields);
  } else if (verb == L"maintenance.tools" || verb == L"tools.list") {
    HandleMaintenanceTools(request_id, fields);
  } else if (verb == L"maintenance.launch" || verb == L"tools.launch") {
    HandleMaintenanceLaunch(request_id, fields);
  } else if (verb == L"maintenance.dict" ||
             verb == L"maintenance.dict_handoff") {
    HandleMaintenanceDict(request_id, fields);
  } else if (verb == L"maintenance.open_dir") {
    HandleMaintenanceOpenDir(request_id, fields);
  }
  return true;
}

SkinWorkerSubmitStatus SchemasPanelController::SubmitJob(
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

void SchemasPanelController::PostConfigResult(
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
    bool post_publish_conflict) {
  if (!callbacks_.post_message)
    return;
  SkinFields out;
  out[L"request"] = std::to_wstring(request_id);
  out[L"operation"] = operation ? operation : L"schemas.apply";
  out[L"ok"] = ok ? L"1" : L"0";
  out[L"code"] = code ? code : L"conflict";
  out[L"phase"] = ConfigurationCoordinator::AsciiToWide(phase);
  out[L"revision"] = ConfigurationCoordinator::AsciiToWide(revision);
  out[L"backupDisplay"] = backup_display;
  out[L"rolledBack"] = rolled_back ? L"1" : L"0";
  out[L"recoveryRequired"] = recovery_required ? L"1" : L"0";
  out[L"reloadPending"] = reload_pending ? L"1" : L"0";
  out[L"reloadFailed"] = reload_failed ? L"1" : L"0";
  if (post_publish_conflict) {
    out[L"postPublishConflict"] = L"1";
  }
  if (!diagnostic.empty()) {
    out[L"diagnostic"] = ConfigurationCoordinator::Utf8ToWide(
        diagnostic.size() > 256u ? diagnostic.substr(0, 256u) : diagnostic);
  }
  callbacks_.post_message(EncodeSkinMessage(L"config.result", out));
}

void SchemasPanelController::PostProtocolError(uint64_t request_id,
                                               const std::wstring& verb) {
  if (!callbacks_.post_message)
    return;
  if (verb == L"schemas.apply" || verb == L"schemas.deploy" ||
      verb == L"deploy.workspace" || verb == L"maintenance.launch" ||
      verb == L"tools.launch" || verb == L"maintenance.dict" ||
      verb == L"maintenance.dict_handoff" ||
      verb == L"maintenance.open_dir") {
    PostConfigResult(request_id, verb.c_str(), false, L"validation_failed",
                     "validate");
    return;
  }
  SkinFields out;
  out[L"request"] = std::to_wstring(request_id);
  out[L"ok"] = L"0";
  out[L"code"] = L"validation_failed";
  const std::wstring reply_verb =
      (verb == L"schemas.list" || verb == L"schemas.detail" ||
       verb == L"maintenance.tools")
          ? verb
          : L"config.result";
  callbacks_.post_message(EncodeSkinMessage(reply_verb, out));
}

void SchemasPanelController::PostSchemasState(uint64_t request_id) {
  if (!callbacks_.post_message || !snapshot_loaded_)
    return;
  const std::vector<std::string>& enabled =
      !active_draft_token_.empty() ? active_draft_.enabled_schema_ids
                                   : snapshot_.enabled_schema_ids;
  const std::vector<std::string>& hotkeys =
      !active_draft_token_.empty() ? active_draft_.hotkeys : snapshot_.hotkeys;
  const int page_size = !active_draft_token_.empty()
                            ? active_draft_.page_size
                            : snapshot_.global_page_size;

  std::map<std::string, const SwitcherSchemaItem*> by_id;
  for (const auto& s : snapshot_.schemas) {
    by_id[s.schema_id] = &s;
  }

  std::map<std::string, const SchemaPageSizeOverride*> ov_by_id;
  for (const auto& ov : snapshot_.page_size_overrides) {
    ov_by_id[ov.schema_id] = &ov;
  }

  std::vector<std::string> enabled_names;
  std::vector<std::string> enabled_avail;
  std::string schema_ps_overrides_encoded;
  for (const auto& id : enabled) {
    const auto it = by_id.find(id);
    if (it != by_id.end()) {
      enabled_names.push_back(it->second->name);
      enabled_avail.push_back(it->second->source_available ? "1" : "0");
      const auto oit = ov_by_id.find(id);
      if (oit != ov_by_id.end()) {
        if (!schema_ps_overrides_encoded.empty()) {
          schema_ps_overrides_encoded.push_back('\n');
        }
        schema_ps_overrides_encoded += oit->second->schema_id;
        schema_ps_overrides_encoded.push_back('\t');
        schema_ps_overrides_encoded +=
            std::to_string(oit->second->effective_page_size);
        schema_ps_overrides_encoded.push_back('\t');
        schema_ps_overrides_encoded +=
            oit->second->direct_custom_patch ? "1" : "0";
        schema_ps_overrides_encoded.push_back('\t');
        schema_ps_overrides_encoded += oit->second->source_defined ? "1" : "0";
        schema_ps_overrides_encoded.push_back('\t');
        schema_ps_overrides_encoded +=
            SanitizeTabNewline(oit->second->schema_name);
      }
    } else {
      enabled_names.push_back(id);
      enabled_avail.push_back("0");
    }
  }

  std::vector<std::string> s8_pairs;
  for (const auto& [k, sids] : snapshot_.stage8_expand_keys) {
    if (!sids.empty()) {
      s8_pairs.push_back(k + "=" + sids.front());
    }
  }

  SkinFields out;
  out[L"request"] = std::to_wstring(request_id);
  out[L"ok"] = L"1";
  out[L"revision"] = ConfigurationCoordinator::AsciiToWide(last_revision_);
  out[L"userDir"] = snapshot_.user_dir.wstring();
  out[L"enabledIds"] = JoinPipeUtf8(enabled);
  out[L"enabledNames"] = JoinPipeUtf8(enabled_names);
  out[L"enabledAvail"] = JoinPipeUtf8(enabled_avail);
  out[L"hotkeys"] = JoinPipeUtf8(hotkeys);
  out[L"defaultHotkeys"] = JoinPipeUtf8(snapshot_.default_hotkeys);
  out[L"pageSize"] = std::to_wstring(page_size);
  out[L"savedPageSize"] = std::to_wstring(snapshot_.global_page_size);
  out[L"syncPageSizeSchemas"] = JoinPipeUtf8(
      active_draft_token_.empty() ? std::vector<std::string>{}
                                  : active_draft_.sync_page_size_schemas);
  out[L"fixOrder"] = snapshot_.fix_schema_list_order ? L"1" : L"0";
  out[L"unsupportedYaml"] = snapshot_.unsupported_yaml ? L"1" : L"0";
  out[L"schemaPageOverrides"] =
      ConfigurationCoordinator::Utf8ToWide(schema_ps_overrides_encoded);
  out[L"stage8Keys"] = JoinPipeUtf8(s8_pairs);
  out[L"dirty"] = HasDirtyDraft() ? L"1" : L"0";
  callbacks_.post_message(EncodeSkinMessage(L"schemas.state", out));
}

void SchemasPanelController::PostSchemasListPage(
    uint64_t request_id,
    uint64_t page,
    const std::wstring& query_lower) {
  if (!callbacks_.post_message || !snapshot_loaded_)
    return;

  const std::vector<std::string>& enabled =
      !active_draft_token_.empty() ? active_draft_.enabled_schema_ids
                                   : snapshot_.enabled_schema_ids;
  std::map<std::string, int> order_map;
  for (size_t i = 0; i < enabled.size(); ++i) {
    order_map[enabled[i]] = static_cast<int>(i);
  }

  // Filter available schemas (including disabled ones) for right-hand pane.
  std::vector<const SwitcherSchemaItem*> filtered;
  for (const auto& s : snapshot_.schemas) {
    if (!s.source_available)
      continue;
    if (!query_lower.empty()) {
      const std::wstring hay =
          ConfigurationCoordinator::Utf8ToWide(s.name) + L" " +
          ConfigurationCoordinator::AsciiToWide(s.schema_id) + L" " +
          ConfigurationCoordinator::Utf8ToWide(s.description);
      if (!ContainsCaseInsensitive(hay, query_lower))
        continue;
    }
    filtered.push_back(&s);
  }

  // 8 header fields + 6 fields * 8 rows = 56 <= 64 fields!
  const PageSlice slice =
      ComputePageSlice(filtered.size(), page, kSchemasCatalogPageSize);
  SkinFields out;
  out[L"request"] = std::to_wstring(request_id);
  out[L"ok"] = L"1";
  out[L"revision"] = ConfigurationCoordinator::AsciiToWide(last_revision_);
  out[L"page"] = std::to_wstring(slice.page);
  out[L"totalPages"] = std::to_wstring(slice.total_pages);
  out[L"totalItems"] = std::to_wstring(slice.total_items);
  out[L"count"] = std::to_wstring(slice.end - slice.start);

  for (size_t i = slice.start; i < slice.end; ++i) {
    const auto& s = *filtered[i];
    const size_t idx = i - slice.start;
    const std::wstring pfx = L"item" + std::to_wstring(idx) + L"_";
    const auto oit = order_map.find(s.schema_id);
    const bool is_en = (oit != order_map.end());
    out[pfx + L"id"] = ConfigurationCoordinator::AsciiToWide(s.schema_id);
    out[pfx + L"name"] = ConfigurationCoordinator::Utf8ToWide(s.name);
    out[pfx + L"ver"] = ConfigurationCoordinator::Utf8ToWide(s.version);
    out[pfx + L"desc"] = ConfigurationCoordinator::Utf8ToWide(
        s.description.size() > 140u ? s.description.substr(0, 140u)
                                    : s.description);
    out[pfx + L"enabled"] = is_en ? L"1" : L"0";
    out[pfx + L"order"] = is_en ? std::to_wstring(oit->second) : L"-1";
  }

  callbacks_.post_message(EncodeSkinMessage(L"schemas.list", out));
}

void SchemasPanelController::HandleSchemasList(uint64_t request_id,
                                               const SkinFields& fields) {
  uint64_t page = 1;
  if (HasKey(fields, L"page")) {
    ConfigurationCoordinator::ParsePositiveUint64(FieldVal(fields, L"page"),
                                                  &page);
  }
  const std::wstring query_lower = ToLowerCopy(FieldVal(fields, L"query"));
  const bool force_refresh = (FieldVal(fields, L"refresh") == L"1");
  const bool reconcile = (FieldVal(fields, L"reconcile") == L"1");

  if (snapshot_loaded_ && !force_refresh && !reconcile) {
    PostSchemasListPage(request_id, page, query_lower);
    return;
  }

  auto snap = std::make_shared<SwitcherSnapshot>();
  auto alive = alive_;
  auto read_fn = callbacks_.read_switcher;

  const SkinWorkerSubmitStatus status = SubmitJob(
      /*job_mode=*/0,
      [snap, read_fn]() {
        if (read_fn)
          *snap = read_fn();
      },
      [this, alive, request_id, page, query_lower, reconcile, snap](bool work_ok) {
        if (!alive->load() || !callbacks_.post_message)
          return;
        if (!work_ok || !snap->ok) {
          SkinFields out;
          out[L"request"] = std::to_wstring(request_id);
          out[L"ok"] = L"0";
          out[L"code"] = ConfigurationCoordinator::AsciiToWide(
              snap->code.empty() ? "schema_list_failed" : snap->code);
          out[L"page"] = L"1";
          out[L"totalPages"] = L"1";
          out[L"totalItems"] = L"0";
          out[L"count"] = L"0";
          callbacks_.post_message(EncodeSkinMessage(L"schemas.list", out));
          return;
        }

        const ConfigTarget target{ConfigTargetKind::kDefault, ""};
        if (reconcile && coordinator_) {
          coordinator_->ClearRecoveryRequired(target);
        }
        DocumentRevision rev;
        if (!coordinator_->IssueRevision(target, snap->default_custom_snapshot,
                                         snap->default_custom_sha256,
                                         snap->dependency_fingerprint, &rev)) {
          SkinFields out;
          out[L"request"] = std::to_wstring(request_id);
          out[L"ok"] = L"0";
          out[L"code"] = L"read_failed";
          callbacks_.post_message(EncodeSkinMessage(L"schemas.list", out));
          return;
        }

        ClearLocalDraft();
        snapshot_ = *snap;
        snapshot_loaded_ = true;
        last_revision_ = rev.token;

        PostSchemasState(request_id);
        PostSchemasListPage(request_id, page, query_lower);
      });

  if (status != SkinWorkerSubmitStatus::kAccepted && callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"ok"] = L"0";
    out[L"code"] = (status == SkinWorkerSubmitStatus::kBusy) ? L"busy"
                                                             : L"conflict";
    callbacks_.post_message(EncodeSkinMessage(L"schemas.list", out));
  }
}

void SchemasPanelController::HandleSchemasDetail(uint64_t request_id,
                                                 const SkinFields& fields) {
  std::string rev;
  std::string item_id;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"revision"),
                                              &rev);
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"item"),
                                              &item_id, 128u);

  const ConfigTarget target{ConfigTargetKind::kDefault, ""};
  if (!snapshot_loaded_ || !coordinator_->ValidateRevision(target, rev)) {
    PostProtocolError(request_id, L"schemas.detail");
    return;
  }

  for (const auto& s : snapshot_.schemas) {
    if (s.schema_id == item_id) {
      SkinFields out;
      out[L"request"] = std::to_wstring(request_id);
      out[L"ok"] = L"1";
      out[L"item"] = ConfigurationCoordinator::AsciiToWide(s.schema_id);
      out[L"name"] = ConfigurationCoordinator::Utf8ToWide(s.name);
      out[L"version"] = ConfigurationCoordinator::Utf8ToWide(s.version);
      out[L"author"] = ConfigurationCoordinator::Utf8ToWide(s.author);
      out[L"description"] = ConfigurationCoordinator::Utf8ToWide(
          s.description.size() > 512u ? s.description.substr(0, 512u)
                                      : s.description);
      out[L"available"] = s.source_available ? L"1" : L"0";
      out[L"effectivePageSize"] =
          s.effective_page_size.has_value()
              ? std::to_wstring(*s.effective_page_size)
              : L"";
      if (callbacks_.post_message) {
        callbacks_.post_message(EncodeSkinMessage(L"schemas.detail", out));
      }
      return;
    }
  }
  PostProtocolError(request_id, L"schemas.detail");
}

void SchemasPanelController::HandleSchemasBegin(uint64_t request_id,
                                                const SkinFields& fields) {
  std::string rev;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"revision"),
                                              &rev);
  const ConfigTarget target{ConfigTargetKind::kDefault, ""};
  std::wstring rec_bak;
  if (coordinator_->IsRecoveryRequired(target, &rec_bak)) {
    if (callbacks_.post_message) {
      SkinFields out;
      out[L"request"] = std::to_wstring(request_id);
      out[L"workspace"] = L"schemas";
      out[L"ok"] = L"0";
      out[L"code"] = L"recovery_required";
      out[L"recoveryRequired"] = L"1";
      out[L"backupDisplay"] = rec_bak;
      callbacks_.post_message(EncodeSkinMessage(L"config.draft", out));
    }
    return;
  }
  std::string draft_token;
  std::string conflict_ws;
  if (!snapshot_loaded_ ||
      !coordinator_->BeginDraft("schemas", target, rev, &draft_token,
                                &conflict_ws)) {
    if (callbacks_.post_message) {
      SkinFields out;
      out[L"request"] = std::to_wstring(request_id);
      out[L"workspace"] = L"schemas";
      out[L"ok"] = L"0";
      out[L"code"] = conflict_ws.empty() ? L"conflict" : L"draft_conflict";
      out[L"conflictOwner"] =
          ConfigurationCoordinator::AsciiToWide(conflict_ws);
      callbacks_.post_message(EncodeSkinMessage(L"config.draft", out));
    }
    return;
  }

  active_draft_token_ = draft_token;
  active_draft_ = DraftState{};
  active_draft_.draft_token = draft_token;
  active_draft_.revision_token = rev;
  active_draft_.enabled_schema_ids = snapshot_.enabled_schema_ids;
  active_draft_.hotkeys = snapshot_.hotkeys;
  active_draft_.schema_custom_baselines = snapshot_.schema_custom_baselines;
  active_draft_.page_size = snapshot_.global_page_size;

  if (callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"schemas";
    out[L"ok"] = L"1";
    out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_token);
    out[L"revision"] = ConfigurationCoordinator::AsciiToWide(rev);
    out[L"dirty"] = L"0";
    out[L"sequence"] = L"1";
    callbacks_.post_message(EncodeSkinMessage(L"config.draft", out));
  }
}

void SchemasPanelController::HandleSchemasToggle(uint64_t request_id,
                                                 const SkinFields& fields) {
  std::string draft_token;
  std::string item_id;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"draft"),
                                              &draft_token);
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"item"),
                                              &item_id, 128u);
  const bool enable = (FieldVal(fields, L"enabled") == L"1");

  auto reply_err = [&](const wchar_t* code, const std::string& diag) {
    if (!callbacks_.post_message)
      return;
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"schemas";
    out[L"ok"] = L"0";
    out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_token);
    out[L"item"] = ConfigurationCoordinator::AsciiToWide(item_id);
    out[L"code"] = code;
    out[L"diagnostic"] = ConfigurationCoordinator::Utf8ToWide(diag);
    callbacks_.post_message(EncodeSkinMessage(L"config.updated", out));
  };

  if (active_draft_token_.empty() || active_draft_token_ != draft_token ||
      !snapshot_loaded_) {
    reply_err(L"conflict", "Draft token missing or expired");
    return;
  }
  if (coordinator_->IsRecoveryRequired({ConfigTargetKind::kDefault, ""})) {
    reply_err(L"recovery_required", "default.custom.yaml is locked pending manual recovery");
    return;
  }

  bool known = false;
  bool avail = false;
  for (const auto& s : snapshot_.schemas) {
    if (s.schema_id == item_id) {
      known = true;
      avail = s.source_available;
      break;
    }
  }
  if (!known) {
    reply_err(L"validation_failed", "Unknown schema ID");
    return;
  }

  auto& list = active_draft_.enabled_schema_ids;
  auto it = std::find(list.begin(), list.end(), item_id);
  if (enable) {
    if (!avail) {
      reply_err(L"validation_failed", "Cannot enable unavailable schema");
      return;
    }
    if (it == list.end()) {
      list.push_back(item_id);
    }
  } else {
    if (it != list.end()) {
      if (list.size() <= 1u) {
        reply_err(L"validation_failed",
                  "At least one enabled schema is required");
        return;
      }
      // Ensure at least one available schema remains.
      size_t avail_rem = 0;
      for (const auto& id : list) {
        if (id == item_id)
          continue;
        for (const auto& s : snapshot_.schemas) {
          if (s.schema_id == id && s.source_available) {
            ++avail_rem;
            break;
          }
        }
      }
      if (avail_rem == 0) {
        reply_err(L"validation_failed",
                  "At least one available schema must remain enabled");
        return;
      }
      list.erase(it);
      auto sit = std::find(active_draft_.sync_page_size_schemas.begin(),
                           active_draft_.sync_page_size_schemas.end(), item_id);
      if (sit != active_draft_.sync_page_size_schemas.end()) {
        active_draft_.sync_page_size_schemas.erase(sit);
      }
    }
  }

  active_draft_.schemas_modified = (list != snapshot_.enabled_schema_ids);
  if (HasKey(fields, L"syncPageSizeSchemas")) {
    std::vector<std::string> sync_ids;
    std::string sync_err;
    if (!ParseSyncSchemaIdList(FieldVal(fields, L"syncPageSizeSchemas"),
                               &sync_ids, &sync_err)) {
      reply_err(L"validation_failed", sync_err);
      return;
    }
    std::set<std::string> enabled_set(active_draft_.enabled_schema_ids.begin(),
                                      active_draft_.enabled_schema_ids.end());
    std::set<std::string> avail_set;
    for (const auto& s : snapshot_.schemas) {
      if (s.source_available)
        avail_set.insert(s.schema_id);
    }
    for (const auto& sid : sync_ids) {
      if (enabled_set.count(sid) == 0 || avail_set.count(sid) == 0) {
        reply_err(L"validation_failed",
                  "Schema not enabled or unavailable: " + sid);
        return;
      }
    }
    active_draft_.sync_page_size_schemas = std::move(sync_ids);
  }

  const bool dirty = HasDirtyDraft();
  coordinator_->MarkDraftDirty(draft_token, dirty);
  const auto info = coordinator_->FindDraft(draft_token);

  PostSchemasState(request_id);
  if (callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"schemas";
    out[L"ok"] = L"1";
    out[L"code"] = L"ok";
    out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_token);
    out[L"item"] = ConfigurationCoordinator::AsciiToWide(item_id);
    out[L"value"] = enable ? L"1" : L"0";
    out[L"dirty"] = dirty ? L"1" : L"0";
    out[L"sequence"] = std::to_wstring(info ? info->sequence : 1u);
    callbacks_.post_message(EncodeSkinMessage(L"config.updated", out));
  }
}

void SchemasPanelController::HandleSchemasMove(uint64_t request_id,
                                               const SkinFields& fields) {
  std::string draft_token;
  std::string item_id;
  uint64_t target_pos = 0;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"draft"),
                                              &draft_token);
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"item"),
                                              &item_id, 128u);
  ParseNonNegativeUint64(FieldVal(fields, L"position"), &target_pos);

  auto reply_err = [&](const wchar_t* code, const std::string& diag) {
    if (!callbacks_.post_message)
      return;
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"schemas";
    out[L"ok"] = L"0";
    out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_token);
    out[L"item"] = ConfigurationCoordinator::AsciiToWide(item_id);
    out[L"code"] = code;
    out[L"diagnostic"] = ConfigurationCoordinator::Utf8ToWide(diag);
    callbacks_.post_message(EncodeSkinMessage(L"config.updated", out));
  };

  if (active_draft_token_.empty() || active_draft_token_ != draft_token ||
      !snapshot_loaded_) {
    reply_err(L"conflict", "Draft token missing or expired");
    return;
  }
  if (coordinator_->IsRecoveryRequired({ConfigTargetKind::kDefault, ""})) {
    reply_err(L"recovery_required", "default.custom.yaml is locked pending manual recovery");
    return;
  }

  auto& list = active_draft_.enabled_schema_ids;
  auto it = std::find(list.begin(), list.end(), item_id);
  if (it == list.end() || target_pos >= list.size()) {
    reply_err(L"validation_failed", "Invalid move item or target position");
    return;
  }
  const std::string val = *it;
  list.erase(it);
  list.insert(list.begin() + static_cast<ptrdiff_t>(target_pos), val);

  active_draft_.schemas_modified = (list != snapshot_.enabled_schema_ids);
  if (HasKey(fields, L"syncPageSizeSchemas")) {
    std::vector<std::string> sync_ids;
    std::string sync_err;
    if (!ParseSyncSchemaIdList(FieldVal(fields, L"syncPageSizeSchemas"),
                               &sync_ids, &sync_err)) {
      reply_err(L"validation_failed", sync_err);
      return;
    }
    std::set<std::string> enabled_set(active_draft_.enabled_schema_ids.begin(),
                                      active_draft_.enabled_schema_ids.end());
    std::set<std::string> avail_set;
    for (const auto& s : snapshot_.schemas) {
      if (s.source_available)
        avail_set.insert(s.schema_id);
    }
    for (const auto& sid : sync_ids) {
      if (enabled_set.count(sid) == 0 || avail_set.count(sid) == 0) {
        reply_err(L"validation_failed",
                  "Schema not enabled or unavailable: " + sid);
        return;
      }
    }
    active_draft_.sync_page_size_schemas = std::move(sync_ids);
  }

  const bool dirty = HasDirtyDraft();
  coordinator_->MarkDraftDirty(draft_token, dirty);
  const auto info = coordinator_->FindDraft(draft_token);

  PostSchemasState(request_id);
  if (callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"schemas";
    out[L"ok"] = L"1";
    out[L"code"] = L"ok";
    out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_token);
    out[L"item"] = ConfigurationCoordinator::AsciiToWide(item_id);
    out[L"value"] = std::to_wstring(target_pos);
    out[L"dirty"] = dirty ? L"1" : L"0";
    out[L"sequence"] = std::to_wstring(info ? info->sequence : 1u);
    callbacks_.post_message(EncodeSkinMessage(L"config.updated", out));
  }
}

void SchemasPanelController::HandleSchemasOptions(uint64_t request_id,
                                                  const SkinFields& fields) {
  std::string draft_token;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"draft"),
                                              &draft_token);

  auto reply_err = [&](const wchar_t* code, const std::string& diag) {
    if (!callbacks_.post_message)
      return;
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"schemas";
    out[L"ok"] = L"0";
    out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_token);
    out[L"code"] = code;
    out[L"diagnostic"] = ConfigurationCoordinator::Utf8ToWide(diag);
    callbacks_.post_message(EncodeSkinMessage(L"config.updated", out));
  };

  if (active_draft_token_.empty() || active_draft_token_ != draft_token ||
      !snapshot_loaded_) {
    reply_err(L"conflict", "Draft token missing or expired");
    return;
  }
  if (coordinator_->IsRecoveryRequired({ConfigTargetKind::kDefault, ""})) {
    reply_err(L"recovery_required", "default.custom.yaml is locked pending manual recovery");
    return;
  }

  if (HasKey(fields, L"pageSize")) {
    uint64_t ps = 5;
    ConfigurationCoordinator::ParsePositiveUint64(FieldVal(fields, L"pageSize"),
                                                  &ps);
    active_draft_.page_size = static_cast<int>(ps);
    active_draft_.page_size_modified =
        (active_draft_.page_size != snapshot_.global_page_size);
  }

  if (HasKey(fields, L"hotkeyCount")) {
    uint64_t cnt = 0;
    ParseNonNegativeUint64(FieldVal(fields, L"hotkeyCount"), &cnt);
    std::vector<std::string> hks;
    hks.reserve(static_cast<size_t>(cnt));
    for (size_t i = 0; i < cnt; ++i) {
      std::string hk;
      ConfigurationCoordinator::WideToAsciiStrict(
          FieldVal(fields, (L"hotkey" + std::to_wstring(i)).c_str()), &hk,
          kMaxHotkeyAsciiLen);
      hks.push_back(std::move(hk));
    }

    // Filter Stage 8 conflicts to currently enabled draft schemas.
    std::set<std::string> active_set(active_draft_.enabled_schema_ids.begin(),
                                     active_draft_.enabled_schema_ids.end());
    std::map<std::string, std::vector<std::string>> rel_s8;
    for (const auto& [k, sids] : snapshot_.stage8_expand_keys) {
      for (const auto& sid : sids) {
        if (active_set.count(sid) > 0)
          rel_s8[k].push_back(sid);
      }
    }

    std::string err_code;
    std::string diag;
    if (!ValidateSwitcherHotkeyList(hks, rel_s8, &err_code, &diag)) {
      reply_err(err_code == "key_conflict" ? L"key_conflict" : L"invalid_key",
                diag);
      return;
    }
    active_draft_.hotkeys = std::move(hks);
    active_draft_.hotkeys_modified = (active_draft_.hotkeys != snapshot_.hotkeys);
  }

  if (HasKey(fields, L"syncPageSizeSchemas")) {
    std::vector<std::string> sync_ids;
    std::string sync_err;
    if (!ParseSyncSchemaIdList(FieldVal(fields, L"syncPageSizeSchemas"),
                               &sync_ids, &sync_err)) {
      reply_err(L"validation_failed", sync_err);
      return;
    }
    std::set<std::string> enabled_set(active_draft_.enabled_schema_ids.begin(),
                                      active_draft_.enabled_schema_ids.end());
    std::set<std::string> avail_set;
    for (const auto& s : snapshot_.schemas) {
      if (s.source_available)
        avail_set.insert(s.schema_id);
    }
    for (const auto& sid : sync_ids) {
      if (enabled_set.count(sid) == 0 || avail_set.count(sid) == 0) {
        reply_err(L"validation_failed",
                  "Schema not enabled or unavailable: " + sid);
        return;
      }
    }
    active_draft_.sync_page_size_schemas = std::move(sync_ids);
  }

  const bool dirty = HasDirtyDraft();
  coordinator_->MarkDraftDirty(draft_token, dirty);
  const auto info = coordinator_->FindDraft(draft_token);

  PostSchemasState(request_id);
  if (callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"schemas";
    out[L"ok"] = L"1";
    out[L"code"] = L"ok";
    out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_token);
    out[L"dirty"] = dirty ? L"1" : L"0";
    out[L"sequence"] = std::to_wstring(info ? info->sequence : 1u);
    callbacks_.post_message(EncodeSkinMessage(L"config.updated", out));
  }
}

void SchemasPanelController::HandleSchemasApply(uint64_t request_id,
                                                const SkinFields& fields) {
  std::string draft_token;
  std::string rev;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"draft"),
                                              &draft_token);
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"revision"),
                                              &rev);

  if (active_draft_token_.empty() || active_draft_token_ != draft_token ||
      active_draft_.revision_token != rev) {
    PostConfigResult(request_id, L"schemas.apply", false, L"conflict",
                     "validate");
    return;
  }

  const ConfigTarget target{ConfigTargetKind::kDefault, ""};
  std::wstring rec_bak;
  if (coordinator_->IsRecoveryRequired(target, &rec_bak)) {
    PostConfigResult(request_id, L"schemas.apply", false, L"recovery_required",
                     "validate", "", rec_bak, false, true, false, false,
                     "default.custom.yaml is locked pending manual recovery");
    return;
  }
  DocumentRevision doc_rev;
  if (!coordinator_->ValidateRevision(target, rev, &doc_rev)) {
    PostConfigResult(request_id, L"schemas.apply", false, L"conflict",
                     "validate");
    return;
  }

  std::string conflict_ws;
  if (coordinator_->IsTargetLockedByOtherWorkspace(target, "schemas",
                                                   &conflict_ws)) {
    PostConfigResult(request_id, L"schemas.apply", false, L"conflict",
                     "validate", rev, L"", false, false, false, false,
                     "default.custom.yaml has unsaved draft in " + conflict_ws);
    return;
  }

  const UserDirectoryResolution bound =
      callbacks_.resolve_target_dir ? callbacks_.resolve_target_dir()
                                    : UserDirectoryResolution{};
  if (!bound.ok()) {
    PostConfigResult(request_id, L"schemas.apply", false, L"conflict",
                     "validate");
    return;
  }
  if (callbacks_.resolve_live_target_dir) {
    const UserDirectoryResolution live = callbacks_.resolve_live_target_dir();
    if (!live.ok() || !PathsEqualOrdinal(live.path, bound.path)) {
      PostConfigResult(request_id, L"schemas.apply", false, L"conflict",
                       "validate", "", L"", false, false, false, false,
                       "user_dir_changed");
      return;
    }
  }

  if (callbacks_.is_host_busy && callbacks_.is_host_busy()) {
    PostConfigResult(request_id, L"schemas.apply", false, L"busy", "validate",
                     rev);
    return;
  }

  for (const auto& sid : active_draft_.sync_page_size_schemas) {
    const ConfigTarget sc_target{ConfigTargetKind::kSchema, sid};
    std::wstring sc_bak;
    if (coordinator_->IsRecoveryRequired(sc_target, &sc_bak)) {
      PostConfigResult(request_id, L"schemas.apply", false,
                       L"recovery_required", "validate", "", sc_bak, false,
                       true, false, false,
                       sid + ".custom.yaml is locked pending manual recovery");
      return;
    }
    std::string sc_conflict_ws;
    if (coordinator_->IsTargetLockedByOtherWorkspace(sc_target, "schemas",
                                                     &sc_conflict_ws)) {
      PostConfigResult(request_id, L"schemas.apply", false, L"conflict",
                       "validate", rev, L"", false, false, false, false,
                       sid + ".custom.yaml has unsaved draft in " +
                           sc_conflict_ws);
      return;
    }
  }

  SwitcherApplyRequest req;
  req.user_dir = bound.path;
  req.shared_dir = callbacks_.shared_dir;
  req.expected_default_snapshot = doc_rev.file_snapshot;
  req.expected_default_sha256 = doc_rev.sha256;
  req.expected_dependency_fingerprint = doc_rev.dependency_fingerprint;
  req.expected_schema_custom_baselines = active_draft_.schema_custom_baselines;
  req.changes.update_schema_list = active_draft_.schemas_modified;
  req.changes.enabled_schema_ids = active_draft_.enabled_schema_ids;
  req.changes.update_hotkeys = active_draft_.hotkeys_modified;
  req.changes.hotkeys = active_draft_.hotkeys;
  req.changes.update_page_size = active_draft_.page_size_modified;
  req.changes.page_size = active_draft_.page_size;
  req.changes.sync_page_size_schemas = active_draft_.sync_page_size_schemas;

  auto apply_res = std::make_shared<SwitcherApplyResult>();
  auto alive = alive_;
  auto apply_fn = callbacks_.apply_switcher;

  if (callbacks_.set_host_busy)
    callbacks_.set_host_busy(true, L"schemas");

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
          PostConfigResult(request_id, L"schemas.apply", false,
                           L"deploy_failed_rolled_back", "deploy");
          return;
        }

        const SwitcherApplyResult& res = *apply_res;
        const bool ok = res.Succeeded();
        const bool reload_failed =
            res.reload_failed ||
            (res.code == ConfigTransactionCode::kReloadFailed);
        const std::wstring bak = !res.backup_file.empty()
                                     ? res.backup_file.wstring()
                                     : res.backup_dir.wstring();
        std::wstring effective_bak = bak;
        std::string effective_diag = res.diagnostic;

        std::string new_rev;
        bool post_publish_conflict = false;
        if (res.recovery_required) {
          ClearLocalDraft();
          last_revision_.clear();
          coordinator_->InvalidateTarget(target);
          for (const auto& sid : res.synced_page_size_schemas) {
            coordinator_->InvalidateTarget({ConfigTargetKind::kSchema, sid});
          }
          if (!res.recovery_targets.empty()) {
            std::wstring combined_bak;
            std::string affected_summary;
            for (const auto& rec : res.recovery_targets) {
              const std::wstring rec_bak =
                  !rec.backup_path.empty() ? rec.backup_path : bak;
              coordinator_->MarkRecoveryRequired(rec.target, rec_bak);
              coordinator_->InvalidateTarget(rec.target);
              if (!affected_summary.empty())
                affected_summary += ", ";
              affected_summary += ConfigTargetFilename(rec.target);
              if (!rec_bak.empty()) {
                affected_summary +=
                    " (backup=" + ConfigurationCoordinator::WideToUtf8(rec_bak) +
                    ")";
                if (!combined_bak.empty())
                  combined_bak += L"; ";
                combined_bak += rec_bak;
              }
            }
            if (!combined_bak.empty())
              effective_bak = combined_bak;
            if (!affected_summary.empty()) {
              if (!effective_diag.empty())
                effective_diag += "; ";
              effective_diag += "recovery_targets=[" + affected_summary + "]";
            }
          } else {
            coordinator_->MarkRecoveryRequired(target, bak);
          }
        } else if (ok && res.code != ConfigTransactionCode::kUnchanged) {
          ClearLocalDraft();
          // H3 & H6: InvalidateTarget(default) BEFORE IssueRevision; do NOT
          // wipe unrelated dirty drafts in other targets!
          coordinator_->InvalidateTarget(target);
          for (const auto& sid : res.synced_page_size_schemas) {
            coordinator_->InvalidateTarget({ConfigTargetKind::kSchema, sid});
          }
          if (!res.final_snapshot_matches_published) {
            // H2: External modification after publish — do NOT issue a
            // writable revision bound to the diverged post-deploy snapshot!
            post_publish_conflict = true;
            last_revision_.clear();
            snapshot_loaded_ = false;
          } else if (res.refreshed_snapshot.ok) {
            snapshot_ = res.refreshed_snapshot;
            snapshot_loaded_ = true;
            DocumentRevision dr;
            if (coordinator_->IssueRevision(
                    target, snapshot_.default_custom_snapshot,
                    snapshot_.default_custom_sha256,
                    snapshot_.dependency_fingerprint, &dr)) {
              new_rev = dr.token;
              last_revision_ = new_rev;
            }
            PostSchemasState(request_id);
          }
          if (callbacks_.on_switcher_committed) {
            callbacks_.on_switcher_committed();
          }
        } else if (res.code == ConfigTransactionCode::kConflict) {
          // H2: External conflict — do NOT issue a new writable revision from
          // unmerged external snapshot!
          coordinator_->InvalidateTarget(target);
          last_revision_.clear();
        } else if (ok && res.refreshed_snapshot.ok) {
          snapshot_ = res.refreshed_snapshot;
          snapshot_loaded_ = true;
          new_rev = last_revision_;
        } else {
          new_rev = last_revision_;
        }

        PostConfigResult(
            request_id, L"schemas.apply", ok,
            ConfigurationCoordinator::AsciiToWide(
                ConfigTransactionCodeString(res.code))
                .c_str(),
            res.phase, new_rev, effective_bak, res.rolled_back,
            res.recovery_required, res.reload_pending, reload_failed,
            effective_diag, post_publish_conflict);
      });

  if (status != SkinWorkerSubmitStatus::kAccepted) {
    if (callbacks_.set_host_busy)
      callbacks_.set_host_busy(false, L"");
    PostConfigResult(request_id, L"schemas.apply", false,
                     status == SkinWorkerSubmitStatus::kBusy
                         ? L"busy"
                         : L"deploy_failed_rolled_back",
                     "validate", rev);
  }
}

void SchemasPanelController::HandleSchemasDeploy(uint64_t request_id,
                                                 const SkinFields& /*fields*/) {
  if (callbacks_.is_host_busy && callbacks_.is_host_busy()) {
    PostConfigResult(request_id, L"schemas.deploy", false, L"busy", "validate",
                     last_revision_);
    return;
  }

  auto dep_res = std::make_shared<WorkspaceRedeployResult>();
  auto alive = alive_;
  auto dep_fn = callbacks_.redeploy_workspace;

  if (callbacks_.set_host_busy)
    callbacks_.set_host_busy(true, L"deploy");

  const SkinWorkerSubmitStatus status = SubmitJob(
      /*job_mode=*/2,
      [dep_res, dep_fn]() {
        if (dep_fn)
          *dep_res = dep_fn();
      },
      [this, alive, request_id, dep_res](bool work_ok) {
        if (!alive->load())
          return;
        if (callbacks_.set_host_busy)
          callbacks_.set_host_busy(false, L"");
        if (!work_ok) {
          PostConfigResult(request_id, L"schemas.deploy", false,
                           L"deploy_failed", "deploy");
          return;
        }
        const WorkspaceRedeployResult& res = *dep_res;
        const bool ok = res.Succeeded();
        const bool reload_failed =
            res.reload_failed ||
            (res.code == ConfigTransactionCode::kReloadFailed);
        if (ok && callbacks_.on_workspace_redeployed) {
          callbacks_.on_workspace_redeployed();
        }
        PostConfigResult(
            request_id, L"schemas.deploy", ok,
            ConfigurationCoordinator::AsciiToWide(
                ConfigTransactionCodeString(res.code))
                .c_str(),
            res.phase, last_revision_, L"", false, false, res.reload_pending,
            reload_failed, res.diagnostic);
      });

  if (status != SkinWorkerSubmitStatus::kAccepted) {
    if (callbacks_.set_host_busy)
      callbacks_.set_host_busy(false, L"");
    PostConfigResult(request_id, L"schemas.deploy", false,
                     status == SkinWorkerSubmitStatus::kBusy ? L"busy"
                                                             : L"deploy_failed",
                     "validate", last_revision_);
  }
}

void SchemasPanelController::HandleMaintenanceTools(uint64_t request_id,
                                                    const SkinFields& fields) {
  uint64_t page = 1;
  if (HasKey(fields, L"page")) {
    ConfigurationCoordinator::ParsePositiveUint64(FieldVal(fields, L"page"),
                                                  &page);
  }
  const UserDirectoryResolution hare_dir =
      callbacks_.resolve_target_dir ? callbacks_.resolve_target_dir()
                                    : UserDirectoryResolution{};

  auto catalog = std::make_shared<ExternalToolCatalog>();
  auto alive = alive_;
  auto discover_fn = callbacks_.discover_tools;

  const SkinWorkerSubmitStatus status = SubmitJob(
      /*job_mode=*/1,
      [catalog, discover_fn, hare_dir]() {
        if (discover_fn) {
          *catalog = discover_fn(hare_dir);
        } else {
          *catalog = DiscoverExternalTools(hare_dir);
        }
      },
      [this, alive, request_id, page, catalog](bool work_ok) {
        if (!alive->load() || !callbacks_.post_message)
          return;
        if (!work_ok) {
          PostProtocolError(request_id, L"maintenance.tools");
          return;
        }
        tool_catalog_ = *catalog;

        const PageSlice slice = ComputePageSlice(tool_catalog_.tools.size(),
                                                 page, kExternalToolsPageSize);
        SkinFields out;
        out[L"request"] = std::to_wstring(request_id);
        out[L"ok"] = L"1";
        out[L"hareDir"] = tool_catalog_.hare_user_dir.wstring();
        out[L"page"] = std::to_wstring(slice.page);
        out[L"totalPages"] = std::to_wstring(slice.total_pages);
        out[L"totalItems"] = std::to_wstring(slice.total_items);
        out[L"count"] = std::to_wstring(slice.end - slice.start);

        for (size_t i = slice.start; i < slice.end; ++i) {
          const auto& t = tool_catalog_.tools[i];
          const size_t idx = i - slice.start;
          const std::wstring pfx = L"item" + std::to_wstring(idx) + L"_";
          out[pfx + L"token"] =
              ConfigurationCoordinator::AsciiToWide(t.launch_token);
          out[pfx + L"label"] =
              ConfigurationCoordinator::Utf8ToWide(t.display_name);
          out[pfx + L"exe"] = t.executable_path.wstring();
          out[pfx + L"target"] = t.target_directory.wstring();
          out[pfx + L"evidence"] = ConfigurationCoordinator::AsciiToWide(
              ExternalToolEvidenceString(t.evidence));
          out[pfx + L"relation"] = ConfigurationCoordinator::AsciiToWide(
              ExternalToolRelationString(t.relation));
          out[pfx + L"warn"] = t.requires_confirmation ? L"1" : L"0";
        }
        callbacks_.post_message(EncodeSkinMessage(L"maintenance.tools", out));
      });

  if (status != SkinWorkerSubmitStatus::kAccepted && callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"ok"] = L"0";
    out[L"code"] = (status == SkinWorkerSubmitStatus::kBusy) ? L"busy"
                                                             : L"conflict";
    callbacks_.post_message(EncodeSkinMessage(L"maintenance.tools", out));
  }
}

void SchemasPanelController::HandleMaintenanceLaunch(uint64_t request_id,
                                                     const SkinFields& fields) {
  std::string token;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"tool"), &token);
  const bool confirmed = (FieldVal(fields, L"confirm") == L"1");

  const ExternalToolLaunchResult res =
      callbacks_.launch_tool
          ? callbacks_.launch_tool(tool_catalog_, token, confirmed)
          : LaunchExternalTool(tool_catalog_, token, confirmed);

  PostConfigResult(request_id, L"maintenance.launch", res.ok,
                   ConfigurationCoordinator::AsciiToWide(res.code).c_str(),
                   "launch", last_revision_, L"", false, false, false, false,
                   res.diagnostic);
}

void SchemasPanelController::HandleMaintenanceDict(uint64_t request_id,
                                                   const SkinFields& /*fields*/) {
  if (callbacks_.is_host_busy && callbacks_.is_host_busy()) {
    PostConfigResult(request_id, L"maintenance.dict", false, L"busy", "handoff");
    return;
  }
  const bool accepted =
      callbacks_.request_dict_handoff && callbacks_.request_dict_handoff();
  PostConfigResult(request_id, L"maintenance.dict", accepted,
                   accepted ? L"ok" : L"dict_handoff_failed", "handoff");
}

void SchemasPanelController::HandleMaintenanceOpenDir(
    uint64_t request_id,
    const SkinFields& fields) {
  std::string dir_key;
  if (!ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"dir"),
                                                   &dir_key) ||
      (dir_key != "user" && dir_key != "install" && dir_key != "log")) {
    PostProtocolError(request_id, L"maintenance.open_dir");
    return;
  }
  std::string diag;
  const bool ok =
      callbacks_.open_directory && callbacks_.open_directory(dir_key, &diag);
  if (!ok && diag.empty()) {
    diag = "open_dir_unavailable";
  }
  PostConfigResult(request_id, L"maintenance.open_dir", ok,
                   ok ? L"ok" : L"open_dir_failed", "open_dir", last_revision_,
                   L"", false, false, false, false, diag);
}

}  // namespace hare
