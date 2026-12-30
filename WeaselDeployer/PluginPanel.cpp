// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "PluginPanel.h"

#include <algorithm>
#include <cctype>
#include <limits>
#include <set>
#include <utility>

namespace hare {

namespace {

std::wstring FieldVal(const SkinFields& fields, const wchar_t* key) {
  const auto it = fields.find(key);
  return it == fields.end() ? std::wstring() : it->second;
}

bool HasKey(const SkinFields& fields, const wchar_t* key) {
  return fields.find(key) != fields.end();
}

bool IsValidPluginKind(const std::wstring& kind) {
  return kind == L"switch" || kind == L"processor" || kind == L"filter" ||
         kind == L"translator" || kind == L"all";
}

bool ParseSignedInt(const std::wstring& text, int* out) {
  if (!out || text.empty() || text.size() > 12u)
    return false;
  size_t i = 0;
  bool neg = false;
  if (text[0] == L'-') {
    neg = true;
    i = 1;
  }
  if (i >= text.size())
    return false;
  int64_t val = 0;
  for (; i < text.size(); ++i) {
    if (text[i] < L'0' || text[i] > L'9')
      return false;
    val = val * 10 + (text[i] - L'0');
    if (val > 1000000)
      return false;
  }
  *out = static_cast<int>(neg ? -val : val);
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

std::wstring JoinWithPipe(const std::vector<std::string>& items,
                          size_t max_chars = 256u) {
  std::wstring out;
  for (size_t i = 0; i < items.size(); ++i) {
    std::wstring w = ConfigurationCoordinator::Utf8ToWide(items[i]);
    if (i > 0)
      out += L"|";
    if (out.size() + w.size() > max_chars) {
      out += w.substr(0, max_chars > out.size() ? max_chars - out.size() : 0u);
      break;
    }
    out += w;
  }
  return out;
}

std::string MakeLuaDisplayLabel(const LuaComponentInfo& c) {
  if (c.module_name.empty())
    return c.prescription;
  if (!c.subcomponent.empty())
    return c.module_name + "*" + c.subcomponent;
  return c.module_name;
}

std::string AbbreviatePrescription(const std::string& p) {
  if (p.size() <= 72u)
    return p;
  return p.substr(0, 69u) + "...";
}

const char* OwnershipString(PluginItemOwnership o) {
  switch (o) {
    case PluginItemOwnership::kActive:
      return "active";
    case PluginItemOwnership::kDisabledManaged:
      return "disabled_managed";
    case PluginItemOwnership::kSpecializedStage8:
      return "specialized";
    case PluginItemOwnership::kReadOnlyConditional:
      return "conditional";
    case PluginItemOwnership::kReadOnlyStaleOwnership:
      return "stale_ownership";
    case PluginItemOwnership::kReadOnlyUnsupportedYaml:
      return "unsupported_yaml";
  }
  return "active";
}

const char* SwitchKindString(SwitchKind k) {
  switch (k) {
    case SwitchKind::kBinary:
      return "binary";
    case SwitchKind::kRadioOptions:
      return "radio";
    case SwitchKind::kUnsupported:
      return "unsupported";
  }
  return "unsupported";
}

std::string SwitchDisplayLabel(const SchemaSwitchInfo& sw) {
  if (!sw.states.empty()) {
    std::string out = sw.states[0];
    if (sw.states.size() >= 2u) {
      out += " / " + sw.states[1];
      if (sw.states.size() > 2u) {
        out += " …";
      }
    }
    return out;
  }
  if (!sw.name.empty())
    return sw.name;
  if (!sw.options.empty())
    return sw.options[0];
  return sw.item_id;
}

}  // namespace

bool ValidatePluginVerbFields(const std::wstring& verb,
                              const SkinFields& fields,
                              std::string* out_error) {
  uint64_t req_id = 0;
  if (!HasKey(fields, L"request") ||
      !ConfigurationCoordinator::ParsePositiveUint64(FieldVal(fields, L"request"),
                                                     &req_id)) {
    if (out_error)
      *out_error = "Missing or invalid positive decimal request ID";
    return false;
  }

  auto check_only = [&](const std::set<std::wstring>& allowed) -> bool {
    for (const auto& kv : fields) {
      if (allowed.count(kv.first) == 0) {
        if (out_error)
          *out_error = "Disallowed field for Stage 9 plugin verb";
        return false;
      }
    }
    return true;
  };

  auto check_schema = [&]() -> bool {
    std::string sid;
    if (!HasKey(fields, L"schema") ||
        !ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"schema"),
                                                     &sid) ||
        !IsAllowedConfigTarget({ConfigTargetKind::kSchema, sid})) {
      if (out_error)
        *out_error = "Missing or invalid schema ID";
      return false;
    }
    return true;
  };

  auto check_optional_page = [&]() -> bool {
    if (!HasKey(fields, L"page"))
      return true;
    uint64_t page = 0;
    if (!ConfigurationCoordinator::ParsePositiveUint64(
            FieldVal(fields, L"page"), &page)) {
      if (out_error)
        *out_error = "Invalid 1-based page number";
      return false;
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
        *out_error = "Missing or invalid opaque session token";
      return false;
    }
    return true;
  };

  if (verb == L"config.schemas") {
    return check_only({L"request", L"page"}) && check_optional_page();
  }
  if (verb == L"config.select") {
    if (!check_only({L"request", L"schema", L"revision"}) || !check_schema())
      return false;
    if (HasKey(fields, L"revision") && !FieldVal(fields, L"revision").empty()) {
      std::string rev;
      if (!ConfigurationCoordinator::WideToAsciiStrict(
              FieldVal(fields, L"revision"), &rev)) {
        if (out_error)
          *out_error = "Invalid revision format";
        return false;
      }
    }
    return true;
  }
  if (verb == L"config.discard") {
    return check_only({L"request", L"draft"}) && check_token(L"draft");
  }
  if (verb == L"plugins.read") {
    if (!check_only({L"request", L"schema", L"reconcile"}) || !check_schema())
      return false;
    if (HasKey(fields, L"reconcile")) {
      const std::wstring r = FieldVal(fields, L"reconcile");
      if (r != L"0" && r != L"1")
        return false;
    }
    return true;
  }
  if (verb == L"plugins.list") {
    if (!check_only({L"request", L"schema", L"kind", L"page", L"query"}) ||
        !check_schema() || !check_optional_page()) {
      return false;
    }
    if (!HasKey(fields, L"kind") ||
        !IsValidPluginKind(FieldVal(fields, L"kind"))) {
      if (out_error)
        *out_error = "Invalid plugins.list kind";
      return false;
    }
    if (HasKey(fields, L"query") &&
        FieldVal(fields, L"query").size() > kMaxSearchQueryChars) {
      if (out_error)
        *out_error = "Search query exceeds 128 character limit";
      return false;
    }
    return true;
  }
  if (verb == L"plugins.detail") {
    if (!check_only({L"request", L"schema", L"revision", L"item"}) ||
        !check_schema() || !check_token(L"revision")) {
      return false;
    }
    std::string item;
    if (!HasKey(fields, L"item") ||
        !ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"item"),
                                                     &item, 64u)) {
      if (out_error)
        *out_error = "Missing or invalid item ID";
      return false;
    }
    return true;
  }
  if (verb == L"plugins.begin") {
    return check_only({L"request", L"schema", L"revision"}) && check_schema() &&
           check_token(L"revision");
  }
  if (verb == L"plugins.set") {
    if (!check_only({L"request", L"draft", L"item", L"value"}) ||
        !check_token(L"draft")) {
      return false;
    }
    std::string item;
    std::string val;
    if (!HasKey(fields, L"item") ||
        !ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"item"),
                                                     &item, 64u) ||
        !HasKey(fields, L"value") ||
        !ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"value"),
                                                     &val, 32u)) {
      if (out_error)
        *out_error = "Missing or invalid item or value";
      return false;
    }
    return true;
  }
  if (verb == L"plugins.apply") {
    if (!check_only({L"request", L"draft", L"revision", L"confirm"}) ||
        !check_token(L"draft") || !check_token(L"revision")) {
      return false;
    }
    if (!HasKey(fields, L"confirm") || FieldVal(fields, L"confirm") != L"1") {
      if (out_error)
        *out_error = "plugins.apply requires confirm=1";
      return false;
    }
    return true;
  }

  if (out_error)
    *out_error = "Unknown Stage 9 plugin verb";
  return false;
}

PluginPanelController::PluginPanelController(
    PluginPanelHostCallbacks callbacks,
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

PluginPanelController::~PluginPanelController() {
  Shutdown();
}

void PluginPanelController::Shutdown() {
  if (alive_)
    alive_->store(false);
  ClearLocalDraft();
  snapshots_.clear();
  last_revisions_.clear();
}

void PluginPanelController::InvalidateCache(bool preserve_dirty_drafts) {
  if (preserve_dirty_drafts && HasDirtyDraft()) {
    catalog_loaded_ = false;
    return;
  }
  catalog_loaded_ = false;
  known_schemas_.clear();
  known_schema_ids_.clear();
  selected_schema_id_.clear();
  snapshots_.clear();
  last_revisions_.clear();
  ClearLocalDraft();
}

void PluginPanelController::ClearLocalDraft() {
  if (!active_draft_token_.empty() && coordinator_) {
    coordinator_->DiscardDraft(active_draft_token_);
  }
  active_draft_token_.clear();
  active_draft_ = DraftBuffer{};
}

bool PluginPanelController::HasDirtyDraft() const {
  return !active_draft_token_.empty() &&
         (!active_draft_.lua_edits.empty() ||
          !active_draft_.switch_edits.empty());
}

bool PluginPanelController::HasDirtyDraftForTarget(
    const ConfigTarget& target) const {
  if (!HasDirtyDraft())
    return false;
  return target.kind == ConfigTargetKind::kSchema &&
         target.schema_id == active_draft_.schema_id;
}

std::string PluginPanelController::LatestRevisionForSchema(
    const std::string& schema_id) const {
  const auto it = last_revisions_.find(schema_id);
  return it == last_revisions_.end() ? std::string() : it->second;
}

bool PluginPanelController::HandleMessage(const std::wstring& raw_message) {
  const bool is_plugins =
      raw_message.size() >= 8u && raw_message.compare(0, 8, L"plugins.") == 0;
  const bool is_config =
      raw_message.size() >= 7u && raw_message.compare(0, 7, L"config.") == 0;
  if (!is_plugins && !is_config)
    return false;

  if (!alive_ || !alive_->load())
    return true;

  std::wstring verb;
  SkinFields fields;
  std::string parse_err;
  if (!ParseSkinMessageStrict(raw_message, &verb, &fields, &parse_err)) {
    PostProtocolError(0, is_plugins ? L"plugins.result" : L"config.result");
    return true;
  }

  // Only consume `config.*` verbs owned by Phase 9.1.
  if (is_config && verb != L"config.schemas" && verb != L"config.select" &&
      verb != L"config.discard") {
    return false;
  }

  uint64_t request_id = 0;
  ConfigurationCoordinator::ParsePositiveUint64(FieldVal(fields, L"request"),
                                                &request_id);

  std::string val_err;
  if (!ValidatePluginVerbFields(verb, fields, &val_err)) {
    PostProtocolError(request_id, verb);
    return true;
  }

  if (verb == L"config.schemas") {
    HandleConfigSchemas(request_id, fields);
  } else if (verb == L"config.select") {
    HandleConfigSelect(request_id, fields);
  } else if (verb == L"config.discard") {
    HandleConfigDiscard(request_id, fields);
  } else if (verb == L"plugins.read") {
    HandlePluginsRead(request_id, fields);
  } else if (verb == L"plugins.list") {
    HandlePluginsList(request_id, fields);
  } else if (verb == L"plugins.detail") {
    HandlePluginsDetail(request_id, fields);
  } else if (verb == L"plugins.begin") {
    HandlePluginsBegin(request_id, fields);
  } else if (verb == L"plugins.set") {
    HandlePluginsSet(request_id, fields);
  } else if (verb == L"plugins.apply") {
    HandlePluginsApply(request_id, fields);
  }
  return true;
}

SkinWorkerSubmitStatus PluginPanelController::SubmitJob(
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

void PluginPanelController::PostConfigResult(
    uint64_t request_id,
    const wchar_t* operation,
    const std::string& schema_id,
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
  out[L"operation"] = operation ? operation : L"plugins.apply";
  out[L"schema"] = ConfigurationCoordinator::AsciiToWide(schema_id);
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

void PluginPanelController::PostProtocolError(uint64_t request_id,
                                              const std::wstring& verb) {
  if (!callbacks_.post_message)
    return;
  if (verb == L"plugins.apply") {
    PostConfigResult(request_id, L"plugins.apply", "", false,
                     L"validation_failed", "validate");
    return;
  }
  SkinFields out;
  out[L"request"] = std::to_wstring(request_id);
  out[L"ok"] = L"0";
  out[L"code"] = L"validation_failed";
  const std::wstring reply_verb =
      (verb == L"plugins.list" || verb == L"plugins.detail" ||
       verb == L"config.schemas")
          ? verb
          : L"config.result";
  callbacks_.post_message(EncodeSkinMessage(reply_verb, out));
}

void PluginPanelController::HandleConfigSchemas(uint64_t request_id,
                                                const SkinFields& fields) {
  uint64_t page = 1;
  if (HasKey(fields, L"page")) {
    ConfigurationCoordinator::ParsePositiveUint64(FieldVal(fields, L"page"),
                                                  &page);
  }

  auto result = std::make_shared<SchemaCatalogResult>();
  auto alive = alive_;
  auto read_fn = callbacks_.read_schema_catalog;

  const SkinWorkerSubmitStatus status = SubmitJob(
      /*is_deploy=*/false,
      [result, read_fn]() {
        if (read_fn)
          *result = read_fn();
      },
      [this, alive, request_id, page, result](bool work_ok) {
        if (!alive->load() || !callbacks_.post_message)
          return;
        if (!work_ok || !result->ok) {
          SkinFields out;
          out[L"request"] = std::to_wstring(request_id);
          out[L"ok"] = L"0";
          out[L"code"] = ConfigurationCoordinator::AsciiToWide(
              result->error_code.empty() ? "schema_list_failed"
                                         : result->error_code);
          out[L"page"] = L"1";
          out[L"totalPages"] = L"1";
          out[L"totalItems"] = L"0";
          out[L"count"] = L"0";
          callbacks_.post_message(EncodeSkinMessage(L"config.schemas", out));
          return;
        }

        known_schemas_ = result->schemas;
        known_schema_ids_.clear();
        for (const auto& s : known_schemas_) {
          known_schema_ids_.insert(s.schema_id);
        }
        if (selected_schema_id_.empty() ||
            known_schema_ids_.count(selected_schema_id_) == 0) {
          selected_schema_id_ = result->selected_schema_id;
        }
        if (coordinator_ && !selected_schema_id_.empty()) {
          coordinator_->SetSelectedSchemaId(selected_schema_id_);
        }
        catalog_generation_ = coordinator_->Generation();
        catalog_loaded_ = true;

        const PageSlice slice =
            ComputePageSlice(known_schemas_.size(), page, kConfigSchemasPageSize);
        SkinFields out;
        out[L"request"] = std::to_wstring(request_id);
        out[L"ok"] = L"1";
        out[L"revision"] = std::to_wstring(catalog_generation_);
        out[L"selected"] =
            ConfigurationCoordinator::AsciiToWide(selected_schema_id_);
        out[L"page"] = std::to_wstring(slice.page);
        out[L"totalPages"] = std::to_wstring(slice.total_pages);
        out[L"totalItems"] = std::to_wstring(slice.total_items);
        out[L"count"] = std::to_wstring(slice.end - slice.start);
        for (size_t i = slice.start; i < slice.end; ++i) {
          const size_t idx = i - slice.start;
          const std::wstring pfx = L"item" + std::to_wstring(idx) + L"_";
          out[pfx + L"id"] =
              ConfigurationCoordinator::AsciiToWide(known_schemas_[i].schema_id);
          out[pfx + L"name"] =
              ConfigurationCoordinator::Utf8ToWide(known_schemas_[i].display_name);
          out[pfx + L"available"] =
              known_schemas_[i].source_path.empty() ? L"0" : L"1";
        }
        callbacks_.post_message(EncodeSkinMessage(L"config.schemas", out));
      });

  if (status != SkinWorkerSubmitStatus::kAccepted && callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"ok"] = L"0";
    out[L"code"] = (status == SkinWorkerSubmitStatus::kBusy) ? L"busy"
                                                             : L"conflict";
    callbacks_.post_message(EncodeSkinMessage(L"config.schemas", out));
  }
}

void PluginPanelController::HandleConfigSelect(uint64_t request_id,
                                               const SkinFields& fields) {
  std::string schema_id;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"schema"),
                                              &schema_id);

  // H8: Always verify schema membership against a freshly enumerated catalog!
  if (!callbacks_.read_schema_catalog) {
    if (!catalog_loaded_ || known_schema_ids_.count(schema_id) == 0) {
      PostProtocolError(request_id, L"config.select");
      return;
    }
    selected_schema_id_ = schema_id;
    if (coordinator_) {
      coordinator_->SetSelectedSchemaId(schema_id);
    }
    if (callbacks_.post_message) {
      SkinFields out;
      out[L"request"] = std::to_wstring(request_id);
      out[L"ok"] = L"1";
      out[L"schema"] = ConfigurationCoordinator::AsciiToWide(schema_id);
      out[L"generation"] = std::to_wstring(coordinator_->Generation());
      callbacks_.post_message(EncodeSkinMessage(L"config.selected", out));
    }
    return;
  }

  auto cat = std::make_shared<SchemaCatalogResult>();
  auto alive = alive_;
  auto read_cat = callbacks_.read_schema_catalog;

  const SkinWorkerSubmitStatus status = SubmitJob(
      /*is_deploy=*/false,
      [cat, read_cat]() {
        if (read_cat)
          *cat = read_cat();
      },
      [this, alive, request_id, schema_id, cat](bool work_ok) {
        if (!alive->load() || !callbacks_.post_message)
          return;
        if (!work_ok || !cat->ok) {
          SkinFields out;
          out[L"request"] = std::to_wstring(request_id);
          out[L"ok"] = L"0";
          out[L"code"] = ConfigurationCoordinator::AsciiToWide(
              cat->error_code.empty() ? "schema_list_failed" : cat->error_code);
          callbacks_.post_message(EncodeSkinMessage(L"config.selected", out));
          return;
        }
        known_schemas_ = cat->schemas;
        known_schema_ids_.clear();
        for (const auto& s : known_schemas_) {
          known_schema_ids_.insert(s.schema_id);
        }
        catalog_loaded_ = true;
        if (known_schema_ids_.count(schema_id) == 0) {
          SkinFields out;
          out[L"request"] = std::to_wstring(request_id);
          out[L"ok"] = L"0";
          out[L"code"] = L"schema_not_enabled";
          callbacks_.post_message(EncodeSkinMessage(L"config.selected", out));
          return;
        }
        selected_schema_id_ = schema_id;
        if (coordinator_) {
          coordinator_->SetSelectedSchemaId(schema_id);
        }
        SkinFields out;
        out[L"request"] = std::to_wstring(request_id);
        out[L"ok"] = L"1";
        out[L"schema"] = ConfigurationCoordinator::AsciiToWide(schema_id);
        out[L"generation"] = std::to_wstring(coordinator_->Generation());
        callbacks_.post_message(EncodeSkinMessage(L"config.selected", out));
      });

  if (status != SkinWorkerSubmitStatus::kAccepted && callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"ok"] = L"0";
    out[L"code"] =
        (status == SkinWorkerSubmitStatus::kBusy) ? L"busy" : L"conflict";
    callbacks_.post_message(EncodeSkinMessage(L"config.selected", out));
  }
}

void PluginPanelController::HandleConfigDiscard(uint64_t request_id,
                                                const SkinFields& fields) {
  std::string draft_token;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"draft"),
                                              &draft_token);
  const bool matched =
      (!active_draft_token_.empty() && active_draft_token_ == draft_token);
  if (matched) {
    ClearLocalDraft();
  } else {
    coordinator_->DiscardDraft(draft_token);
  }
  if (callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"plugins";
    out[L"ok"] = L"1";
    out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_token);
    out[L"dirty"] = L"0";
    out[L"sequence"] = L"0";
    callbacks_.post_message(EncodeSkinMessage(L"config.draft", out));
  }
}

void PluginPanelController::HandlePluginsRead(uint64_t request_id,
                                              const SkinFields& fields) {
  std::string schema_id;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"schema"),
                                              &schema_id);
  const bool reconcile = (FieldVal(fields, L"reconcile") == L"1");

  // H8: Never allow reading an unverified schema when no fresh catalog
  // enumerator is available!
  if (!callbacks_.read_schema_catalog &&
      (!catalog_loaded_ || known_schema_ids_.count(schema_id) == 0)) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"ok"] = L"0";
    out[L"schema"] = ConfigurationCoordinator::AsciiToWide(schema_id);
    out[L"code"] = L"schema_not_enabled";
    if (callbacks_.post_message) {
      callbacks_.post_message(EncodeSkinMessage(L"plugins.state", out));
    }
    return;
  }

  auto snap = std::make_shared<PluginSnapshot>();
  auto fresh_cat = std::make_shared<SchemaCatalogResult>();
  auto alive = alive_;
  auto read_cat_fn = callbacks_.read_schema_catalog;
  auto read_fn = callbacks_.read_plugins;

  const SkinWorkerSubmitStatus status = SubmitJob(
      /*is_deploy=*/false,
      [snap, fresh_cat, read_cat_fn, read_fn, schema_id]() {
        // H8: Always verify fresh catalog membership BEFORE reading plugins!
        if (read_cat_fn) {
          *fresh_cat = read_cat_fn();
          if (!fresh_cat->ok) {
            snap->ok = false;
            snap->code = fresh_cat->error_code.empty() ? "schema_list_failed"
                                                       : fresh_cat->error_code;
            snap->diagnostic = "Failed to enumerate enabled schemas";
            return;
          }
          bool member = false;
          for (const auto& s : fresh_cat->schemas) {
            if (s.schema_id == schema_id) {
              member = true;
              break;
            }
          }
          if (!member) {
            snap->ok = false;
            snap->code = "schema_not_enabled";
            snap->diagnostic =
                "Schema is not an enumerated enabled schema member";
            return;
          }
        }
        if (read_fn)
          *snap = read_fn(schema_id);
      },
      [this, alive, request_id, schema_id, reconcile, snap,
       fresh_cat](bool work_ok) {
        if (!alive->load() || !callbacks_.post_message)
          return;
        if (fresh_cat->ok) {
          known_schemas_ = fresh_cat->schemas;
          known_schema_ids_.clear();
          for (const auto& s : known_schemas_) {
            known_schema_ids_.insert(s.schema_id);
          }
          catalog_loaded_ = true;
        }
        if (!work_ok || !snap->ok) {
          SkinFields out;
          out[L"request"] = std::to_wstring(request_id);
          out[L"ok"] = L"0";
          out[L"schema"] = ConfigurationCoordinator::AsciiToWide(schema_id);
          out[L"code"] = ConfigurationCoordinator::AsciiToWide(
              snap->code.empty() ? "schema_open_failed" : snap->code);
          out[L"diagnostic"] =
              ConfigurationCoordinator::Utf8ToWide(snap->diagnostic);
          callbacks_.post_message(EncodeSkinMessage(L"plugins.state", out));
          return;
        }

        const ConfigTarget target{ConfigTargetKind::kSchema, schema_id};
        if (reconcile && coordinator_) {
          coordinator_->ClearRecoveryRequired(target);
        }
        DocumentRevision rev;
        if (!coordinator_->IssueRevision(
                target, snap->source_snapshot, snap->source_sha256,
                snap->combined_dependency_fingerprint, &rev)) {
          SkinFields out;
          out[L"request"] = std::to_wstring(request_id);
          out[L"ok"] = L"0";
          out[L"schema"] = ConfigurationCoordinator::AsciiToWide(schema_id);
          out[L"code"] = L"read_failed";
          callbacks_.post_message(EncodeSkinMessage(L"plugins.state", out));
          return;
        }

        // Discard stale draft if schema switched or revision changed.
        if (active_draft_.schema_id == schema_id &&
            active_draft_.revision_token != rev.token) {
          ClearLocalDraft();
        }
        snapshots_[schema_id] = *snap;
        last_revisions_[schema_id] = rev.token;

        size_t proc_cnt = 0;
        size_t filt_cnt = 0;
        size_t trans_cnt = 0;
        for (const auto& c : snap->lua_components) {
          if (c.pipeline == LuaPipelineKind::kProcessor)
            ++proc_cnt;
          else if (c.pipeline == LuaPipelineKind::kFilter)
            ++filt_cnt;
          else
            ++trans_cnt;
        }

        SkinFields out;
        out[L"request"] = std::to_wstring(request_id);
        out[L"ok"] = L"1";
        out[L"code"] = L"ok";
        out[L"schema"] = ConfigurationCoordinator::AsciiToWide(schema_id);
        out[L"schemaName"] =
            ConfigurationCoordinator::Utf8ToWide(snap->schema_name);
        out[L"targetFile"] =
            ConfigurationCoordinator::AsciiToWide(snap->target_filename);
        out[L"revision"] = ConfigurationCoordinator::AsciiToWide(rev.token);
        out[L"switchCount"] = std::to_wstring(snap->switches.size());
        out[L"processorCount"] = std::to_wstring(proc_cnt);
        out[L"filterCount"] = std::to_wstring(filt_cnt);
        out[L"translatorCount"] = std::to_wstring(trans_cnt);
        out[L"luaCount"] = std::to_wstring(snap->lua_components.size());
        out[L"staleOwnership"] = snap->stale_managed_ownership ? L"1" : L"0";
        out[L"unsupportedYaml"] = snap->unsupported_yaml ? L"1" : L"0";
        out[L"hasStage8"] = (snap->has_stage8_processor ||
                             snap->has_stage8_filter || snap->has_stage8_switch)
                                ? L"1"
                                : L"0";
        if (!snap->ownership_diagnostic.empty()) {
          out[L"diagnostic"] =
              ConfigurationCoordinator::Utf8ToWide(snap->ownership_diagnostic);
        }
        callbacks_.post_message(EncodeSkinMessage(L"plugins.state", out));
      });

  if (status != SkinWorkerSubmitStatus::kAccepted && callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"ok"] = L"0";
    out[L"schema"] = ConfigurationCoordinator::AsciiToWide(schema_id);
    out[L"code"] = (status == SkinWorkerSubmitStatus::kBusy) ? L"busy"
                                                             : L"conflict";
    callbacks_.post_message(EncodeSkinMessage(L"plugins.state", out));
  }
}

void PluginPanelController::HandlePluginsList(uint64_t request_id,
                                              const SkinFields& fields) {
  std::string schema_id;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"schema"),
                                              &schema_id);
  const std::wstring kind = FieldVal(fields, L"kind");
  const std::wstring query_lower = ToLowerCopy(FieldVal(fields, L"query"));
  uint64_t page = 1;
  if (HasKey(fields, L"page")) {
    ConfigurationCoordinator::ParsePositiveUint64(FieldVal(fields, L"page"),
                                                  &page);
  }

  const auto snap_it = snapshots_.find(schema_id);
  if (snap_it == snapshots_.end() || !snap_it->second.ok) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"ok"] = L"0";
    out[L"code"] = L"conflict";
    out[L"page"] = L"1";
    out[L"totalPages"] = L"1";
    out[L"totalItems"] = L"0";
    out[L"count"] = L"0";
    if (callbacks_.post_message) {
      callbacks_.post_message(EncodeSkinMessage(L"plugins.list", out));
    }
    return;
  }

  const PluginSnapshot& snap = snap_it->second;
  const std::string rev_token = LatestRevisionForSchema(schema_id);

  // Filter rows on host so pagination works across full catalog.
  if (kind == L"switch") {
    std::vector<const SchemaSwitchInfo*> filtered;
    for (const auto& sw : snap.switches) {
      if (!query_lower.empty()) {
        const std::wstring hay =
            ConfigurationCoordinator::Utf8ToWide(sw.name) + L" " +
            ConfigurationCoordinator::Utf8ToWide(SwitchDisplayLabel(sw)) +
            L" " + JoinWithPipe(sw.options) + L" " + JoinWithPipe(sw.states);
        if (!ContainsCaseInsensitive(hay, query_lower))
          continue;
      }
      filtered.push_back(&sw);
    }

    // Respect 64-field wire limit (10 header fields + 8 fields per switch row
    // -> max 6 rows fits within 58 fields!).
    const PageSlice slice =
        ComputePageSlice(filtered.size(), page, kPluginsListPageSize);
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"ok"] = L"1";
    out[L"schema"] = ConfigurationCoordinator::AsciiToWide(schema_id);
    out[L"kind"] = kind;
    out[L"revision"] = ConfigurationCoordinator::AsciiToWide(rev_token);
    out[L"page"] = std::to_wstring(slice.page);
    out[L"totalPages"] = std::to_wstring(slice.total_pages);
    out[L"totalItems"] = std::to_wstring(slice.total_items);
    out[L"count"] = std::to_wstring(slice.end - slice.start);

    for (size_t i = slice.start; i < slice.end; ++i) {
      const auto& sw = *filtered[i];
      const size_t idx = i - slice.start;
      const std::wstring pfx = L"item" + std::to_wstring(idx) + L"_";
      out[pfx + L"id"] = ConfigurationCoordinator::AsciiToWide(sw.item_id);
      out[pfx + L"swKind"] =
          ConfigurationCoordinator::AsciiToWide(SwitchKindString(sw.kind));
      out[pfx + L"name"] = ConfigurationCoordinator::Utf8ToWide(
          !sw.name.empty() ? sw.name : JoinWithPipe(sw.options, 96u).empty()
                                           ? sw.item_id
                                           : ConfigurationCoordinator::WideToUtf8(
                                                 JoinWithPipe(sw.options, 96u)));
      out[pfx + L"label"] =
          ConfigurationCoordinator::Utf8ToWide(SwitchDisplayLabel(sw));
      out[pfx + L"states"] = JoinWithPipe(sw.states, 160u);
      // Effective value considering local active draft if any.
      std::wstring val_str =
          sw.has_reset ? std::to_wstring(sw.reset) : L"inherit";
      if (!active_draft_token_.empty() && active_draft_.schema_id == schema_id) {
        const auto eit = active_draft_.switch_edits.find(sw.item_id);
        if (eit != active_draft_.switch_edits.end()) {
          val_str = eit->second.has_value() ? std::to_wstring(*eit->second)
                                            : L"inherit";
        }
      }
      out[pfx + L"value"] = val_str;
      // Pack compact metadata flags:
      // writable|persisted|hasReset|customOverride|optionCount
      out[pfx + L"meta"] =
          std::wstring(sw.writable ? L"1" : L"0") + L"," +
          (sw.runtime_persisted ? L"1" : L"0") + L"," +
          (sw.has_reset ? L"1" : L"0") + L"," +
          (sw.has_custom_reset_override ? L"1" : L"0") + L"," +
          std::to_wstring(sw.options.size());
      out[pfx + L"reason"] =
          ConfigurationCoordinator::AsciiToWide(sw.readonly_reason);
    }

    if (callbacks_.post_message) {
      callbacks_.post_message(EncodeSkinMessage(L"plugins.list", out));
    }
    return;
  }

  // Lua component list (`processor`, `filter`, `translator`, or `all`).
  std::vector<const LuaComponentInfo*> filtered;
  for (const auto& c : snap.lua_components) {
    if (kind != L"all" &&
        ConfigurationCoordinator::AsciiToWide(LuaPipelineKindName(c.pipeline)) !=
            kind) {
      continue;
    }
    if (!query_lower.empty()) {
      const std::wstring hay =
          ConfigurationCoordinator::Utf8ToWide(MakeLuaDisplayLabel(c)) + L" " +
          ConfigurationCoordinator::Utf8ToWide(c.prescription) + L" " +
          ConfigurationCoordinator::AsciiToWide(LuaPipelineKindName(c.pipeline));
      if (!ContainsCaseInsensitive(hay, query_lower))
        continue;
    }
    filtered.push_back(&c);
  }

  // 9 header fields + 8 fields per row * 6 rows = 57 <= 64 fields!
  const PageSlice slice =
      ComputePageSlice(filtered.size(), page, kPluginsListPageSize);
  SkinFields out;
  out[L"request"] = std::to_wstring(request_id);
  out[L"ok"] = L"1";
  out[L"schema"] = ConfigurationCoordinator::AsciiToWide(schema_id);
  out[L"kind"] = kind;
  out[L"revision"] = ConfigurationCoordinator::AsciiToWide(rev_token);
  out[L"page"] = std::to_wstring(slice.page);
  out[L"totalPages"] = std::to_wstring(slice.total_pages);
  out[L"totalItems"] = std::to_wstring(slice.total_items);
  out[L"count"] = std::to_wstring(slice.end - slice.start);

  for (size_t i = slice.start; i < slice.end; ++i) {
    const auto& c = *filtered[i];
    const size_t idx = i - slice.start;
    const std::wstring pfx = L"item" + std::to_wstring(idx) + L"_";
    bool effective_enabled = c.enabled;
    if (!active_draft_token_.empty() && active_draft_.schema_id == schema_id) {
      const auto eit = active_draft_.lua_edits.find(c.item_id);
      if (eit != active_draft_.lua_edits.end())
        effective_enabled = eit->second;
    }
    out[pfx + L"id"] = ConfigurationCoordinator::AsciiToWide(c.item_id);
    out[pfx + L"kind"] =
        ConfigurationCoordinator::AsciiToWide(LuaPipelineKindName(c.pipeline));
    out[pfx + L"label"] =
        ConfigurationCoordinator::Utf8ToWide(MakeLuaDisplayLabel(c));
    out[pfx + L"abbr"] = ConfigurationCoordinator::Utf8ToWide(
        AbbreviatePrescription(c.prescription));
    out[pfx + L"enabled"] = effective_enabled ? L"1" : L"0";
    out[pfx + L"owner"] =
        ConfigurationCoordinator::AsciiToWide(OwnershipString(c.ownership));
    // Pack compact flags: writable,conditional,paired
    out[pfx + L"flags"] = std::wstring(c.writable ? L"1" : L"0") + L"," +
                          (c.is_conditional ? L"1" : L"0") + L"," +
                          (c.has_paired_component ? L"1" : L"0");
    out[pfx + L"reason"] =
        ConfigurationCoordinator::AsciiToWide(c.readonly_reason);
  }

  if (callbacks_.post_message) {
    callbacks_.post_message(EncodeSkinMessage(L"plugins.list", out));
  }
}

void PluginPanelController::HandlePluginsDetail(uint64_t request_id,
                                                const SkinFields& fields) {
  std::string schema_id;
  std::string rev;
  std::string item_id;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"schema"),
                                              &schema_id);
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"revision"),
                                              &rev);
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"item"),
                                              &item_id, 64u);

  const ConfigTarget target{ConfigTargetKind::kSchema, schema_id};
  if (!coordinator_->ValidateRevision(target, rev)) {
    PostProtocolError(request_id, L"plugins.detail");
    return;
  }
  const auto snap_it = snapshots_.find(schema_id);
  if (snap_it == snapshots_.end()) {
    PostProtocolError(request_id, L"plugins.detail");
    return;
  }
  const PluginSnapshot& snap = snap_it->second;

  for (const auto& c : snap.lua_components) {
    if (c.item_id == item_id) {
      SkinFields out;
      out[L"request"] = std::to_wstring(request_id);
      out[L"ok"] = L"1";
      out[L"item"] = ConfigurationCoordinator::AsciiToWide(c.item_id);
      out[L"kind"] =
          ConfigurationCoordinator::AsciiToWide(LuaPipelineKindName(c.pipeline));
      out[L"prescription"] =
          ConfigurationCoordinator::Utf8ToWide(c.prescription);
      out[L"module"] = ConfigurationCoordinator::Utf8ToWide(c.module_name);
      out[L"subcomponent"] =
          ConfigurationCoordinator::Utf8ToWide(c.subcomponent);
      out[L"namespace"] =
          ConfigurationCoordinator::Utf8ToWide(c.namespace_name);
      out[L"conditional"] = c.is_conditional ? L"1" : L"0";
      out[L"when"] = ConfigurationCoordinator::Utf8ToWide(c.condition_when);
      out[L"enabled"] = c.enabled ? L"1" : L"0";
      out[L"writable"] = c.writable ? L"1" : L"0";
      out[L"owner"] =
          ConfigurationCoordinator::AsciiToWide(OwnershipString(c.ownership));
      out[L"paired"] = JoinWithPipe(c.paired_item_ids, 256u);
      out[L"reason"] =
          ConfigurationCoordinator::AsciiToWide(c.readonly_reason);
      if (callbacks_.post_message) {
        callbacks_.post_message(EncodeSkinMessage(L"plugins.detail", out));
      }
      return;
    }
  }

  for (const auto& sw : snap.switches) {
    if (sw.item_id == item_id) {
      SkinFields out;
      out[L"request"] = std::to_wstring(request_id);
      out[L"ok"] = L"1";
      out[L"item"] = ConfigurationCoordinator::AsciiToWide(sw.item_id);
      out[L"kind"] = L"switch";
      out[L"swKind"] =
          ConfigurationCoordinator::AsciiToWide(SwitchKindString(sw.kind));
      out[L"name"] = ConfigurationCoordinator::Utf8ToWide(sw.name);
      out[L"options"] = JoinWithPipe(sw.options, 512u);
      out[L"states"] = JoinWithPipe(sw.states, 512u);
      out[L"abbrev"] = JoinWithPipe(sw.abbrev, 256u);
      out[L"hasReset"] = sw.has_reset ? L"1" : L"0";
      out[L"reset"] = sw.has_reset ? std::to_wstring(sw.reset) : L"inherit";
      out[L"customOverride"] = sw.has_custom_reset_override ? L"1" : L"0";
      out[L"persisted"] = sw.runtime_persisted ? L"1" : L"0";
      out[L"writable"] = sw.writable ? L"1" : L"0";
      out[L"reason"] =
          ConfigurationCoordinator::AsciiToWide(sw.readonly_reason);
      if (callbacks_.post_message) {
        callbacks_.post_message(EncodeSkinMessage(L"plugins.detail", out));
      }
      return;
    }
  }

  PostProtocolError(request_id, L"plugins.detail");
}

void PluginPanelController::HandlePluginsBegin(uint64_t request_id,
                                               const SkinFields& fields) {
  std::string schema_id;
  std::string rev;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"schema"),
                                              &schema_id);
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"revision"),
                                              &rev);

  const ConfigTarget target{ConfigTargetKind::kSchema, schema_id};
  std::wstring rec_bak;
  if (coordinator_->IsRecoveryRequired(target, &rec_bak)) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"plugins";
    out[L"ok"] = L"0";
    out[L"code"] = L"recovery_required";
    out[L"recoveryRequired"] = L"1";
    out[L"backupDisplay"] = rec_bak;
    if (callbacks_.post_message) {
      callbacks_.post_message(EncodeSkinMessage(L"config.draft", out));
    }
    return;
  }
  std::string draft_token;
  std::string conflicting_ws;
  if (!coordinator_->BeginDraft("plugins", target, rev, &draft_token,
                                &conflicting_ws)) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"plugins";
    out[L"ok"] = L"0";
    out[L"code"] = conflicting_ws.empty() ? L"conflict" : L"draft_conflict";
    out[L"conflictOwner"] =
        ConfigurationCoordinator::AsciiToWide(conflicting_ws);
    if (callbacks_.post_message) {
      callbacks_.post_message(EncodeSkinMessage(L"config.draft", out));
    }
    return;
  }

  active_draft_token_ = draft_token;
  active_draft_ = DraftBuffer{};
  active_draft_.draft_token = draft_token;
  active_draft_.schema_id = schema_id;
  active_draft_.revision_token = rev;

  if (callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"plugins";
    out[L"ok"] = L"1";
    out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_token);
    out[L"revision"] = ConfigurationCoordinator::AsciiToWide(rev);
    out[L"dirty"] = L"0";
    out[L"sequence"] = L"1";
    callbacks_.post_message(EncodeSkinMessage(L"config.draft", out));
  }
}

void PluginPanelController::HandlePluginsSet(uint64_t request_id,
                                             const SkinFields& fields) {
  std::string draft_token;
  std::string item_id;
  std::string val;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"draft"),
                                              &draft_token);
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"item"),
                                              &item_id, 64u);
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"value"), &val,
                                              32u);

  auto reply_err = [&](const wchar_t* code, const std::string& diag) {
    if (!callbacks_.post_message)
      return;
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"plugins";
    out[L"ok"] = L"0";
    out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_token);
    out[L"item"] = ConfigurationCoordinator::AsciiToWide(item_id);
    out[L"code"] = code;
    out[L"diagnostic"] = ConfigurationCoordinator::Utf8ToWide(diag);
    callbacks_.post_message(EncodeSkinMessage(L"config.updated", out));
  };

  if (active_draft_token_.empty() || active_draft_token_ != draft_token) {
    reply_err(L"conflict", "Draft token is missing or expired");
    return;
  }
  if (coordinator_->IsRecoveryRequired(
          {ConfigTargetKind::kSchema, active_draft_.schema_id})) {
    reply_err(L"recovery_required", "Target is locked pending manual recovery");
    return;
  }
  const auto snap_it = snapshots_.find(active_draft_.schema_id);
  if (snap_it == snapshots_.end() || !snap_it->second.ok) {
    reply_err(L"conflict", "Schema snapshot unavailable");
    return;
  }
  const PluginSnapshot& snap = snap_it->second;

  bool paired_warning = false;

  // Match Lua component.
  for (const auto& c : snap.lua_components) {
    if (c.item_id == item_id) {
      if (val != "0" && val != "1") {
        reply_err(L"validation_failed", "Lua enabled value must be 0 or 1");
        return;
      }
      if (!c.writable) {
        reply_err(c.ownership == PluginItemOwnership::kReadOnlyStaleOwnership
                      ? L"conflict"
                      : L"unsupported_yaml",
                  "Lua component is read-only: " + c.readonly_reason);
        return;
      }
      const bool desired = (val == "1");

      // Check final-translator guard early in draft validation!
      if (c.pipeline == LuaPipelineKind::kTranslator && !desired) {
        std::set<size_t> disabled_t;
        for (const auto& de : snap.disabled_entries) {
          if (de.pipeline == LuaPipelineKind::kTranslator)
            disabled_t.insert(de.base_index);
        }
        for (const auto& lc : snap.lua_components) {
          if (lc.pipeline != LuaPipelineKind::kTranslator)
            continue;
          auto eit = active_draft_.lua_edits.find(lc.item_id);
          if (eit != active_draft_.lua_edits.end()) {
            if (!eit->second)
              disabled_t.insert(lc.base_index);
            else
              disabled_t.erase(lc.base_index);
          }
        }
        disabled_t.insert(c.base_index);
        if (!snap.base_translators.empty() &&
            disabled_t.size() >= snap.base_translators.size()) {
          reply_err(L"validation_failed",
                    "Cannot disable the final usable translator");
          return;
        }
      }

      if (desired == c.enabled) {
        active_draft_.lua_edits.erase(item_id);
      } else {
        active_draft_.lua_edits[item_id] = desired;
      }

      // Check if paired processor/filter components are now mismatched.
      if (c.has_paired_component) {
        for (const auto& pid : c.paired_item_ids) {
          for (const auto& other : snap.lua_components) {
            if (other.item_id == pid) {
              bool other_en = other.enabled;
              auto oit = active_draft_.lua_edits.find(pid);
              if (oit != active_draft_.lua_edits.end())
                other_en = oit->second;
              if (other_en != desired)
                paired_warning = true;
            }
          }
        }
      }

      const bool dirty = HasDirtyDraft();
      coordinator_->MarkDraftDirty(draft_token, dirty);
      const auto draft_info = coordinator_->FindDraft(draft_token);
      if (callbacks_.post_message) {
        SkinFields out;
        out[L"request"] = std::to_wstring(request_id);
        out[L"workspace"] = L"plugins";
        out[L"ok"] = L"1";
        out[L"code"] = L"ok";
        out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_token);
        out[L"item"] = ConfigurationCoordinator::AsciiToWide(item_id);
        out[L"value"] = ConfigurationCoordinator::AsciiToWide(val);
        out[L"dirty"] = dirty ? L"1" : L"0";
        out[L"dirtyCount"] = std::to_wstring(
            active_draft_.lua_edits.size() + active_draft_.switch_edits.size());
        out[L"sequence"] =
            std::to_wstring(draft_info ? draft_info->sequence : 1u);
        out[L"pairedWarning"] = paired_warning ? L"1" : L"0";
        callbacks_.post_message(EncodeSkinMessage(L"config.updated", out));
      }
      return;
    }
  }

  // Match schema switch.
  for (const auto& sw : snap.switches) {
    if (sw.item_id == item_id) {
      if (!sw.writable) {
        reply_err(L"unsupported_yaml",
                  "Switch is read-only: " + sw.readonly_reason);
        return;
      }
      std::optional<int> desired;
      if (val == "inherit") {
        desired = std::nullopt;
      } else {
        int parsed = 0;
        if (!ParseSignedInt(FieldVal(fields, L"value"), &parsed)) {
          reply_err(L"validation_failed", "Invalid switch reset integer");
          return;
        }
        if (sw.kind == SwitchKind::kBinary && (parsed != 0 && parsed != 1)) {
          reply_err(L"validation_failed", "Binary switch reset must be 0 or 1");
          return;
        }
        if (sw.kind == SwitchKind::kRadioOptions &&
            (parsed < 0 || static_cast<size_t>(parsed) >= sw.options.size())) {
          reply_err(L"validation_failed", "Radio switch index out of bounds");
          return;
        }
        desired = parsed;
      }

      const bool matches_saved =
          (!desired.has_value() && !sw.has_custom_reset_override) ||
          (desired.has_value() && sw.has_reset && sw.reset == *desired &&
           sw.has_custom_reset_override);
      if (matches_saved) {
        active_draft_.switch_edits.erase(item_id);
      } else {
        active_draft_.switch_edits[item_id] = desired;
      }

      const bool dirty = HasDirtyDraft();
      coordinator_->MarkDraftDirty(draft_token, dirty);
      const auto draft_info = coordinator_->FindDraft(draft_token);
      if (callbacks_.post_message) {
        SkinFields out;
        out[L"request"] = std::to_wstring(request_id);
        out[L"workspace"] = L"plugins";
        out[L"ok"] = L"1";
        out[L"code"] = L"ok";
        out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_token);
        out[L"item"] = ConfigurationCoordinator::AsciiToWide(item_id);
        out[L"value"] = ConfigurationCoordinator::AsciiToWide(val);
        out[L"dirty"] = dirty ? L"1" : L"0";
        out[L"dirtyCount"] = std::to_wstring(
            active_draft_.lua_edits.size() + active_draft_.switch_edits.size());
        out[L"sequence"] =
            std::to_wstring(draft_info ? draft_info->sequence : 1u);
        out[L"pairedWarning"] = L"0";
        callbacks_.post_message(EncodeSkinMessage(L"config.updated", out));
      }
      return;
    }
  }

  reply_err(L"validation_failed", "Unknown item ID: " + item_id);
}

void PluginPanelController::HandlePluginsApply(uint64_t request_id,
                                               const SkinFields& fields) {
  std::string draft_token;
  std::string rev;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"draft"),
                                              &draft_token);
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"revision"),
                                              &rev);

  if (active_draft_token_.empty() || active_draft_token_ != draft_token ||
      active_draft_.revision_token != rev) {
    PostConfigResult(request_id, L"plugins.apply", active_draft_.schema_id,
                     false, L"conflict", "validate");
    return;
  }

  const std::string schema_id = active_draft_.schema_id;
  const ConfigTarget target{ConfigTargetKind::kSchema, schema_id};
  std::wstring rec_bak;
  if (coordinator_->IsRecoveryRequired(target, &rec_bak)) {
    PostConfigResult(request_id, L"plugins.apply", schema_id, false,
                     L"recovery_required", "validate", "", rec_bak, false, true,
                     false, false,
                     "Target file is locked pending manual recovery");
    return;
  }
  DocumentRevision doc_rev;
  if (!coordinator_->ValidateRevision(target, rev, &doc_rev)) {
    PostConfigResult(request_id, L"plugins.apply", schema_id, false,
                     L"conflict", "validate");
    return;
  }

  // Enforce per-target-file single writable draft rule against external
  // workspaces (e.g. dirty Stage 8 symbol draft for the same schema).
  std::string conflict_ws;
  if (coordinator_->IsTargetLockedByOtherWorkspace(target, "plugins",
                                                   &conflict_ws)) {
    PostConfigResult(request_id, L"plugins.apply", schema_id, false,
                     L"conflict", "validate", rev, L"", false, false, false,
                     false, "Target file has unsaved draft in " + conflict_ws);
    return;
  }

  // Verify session-bound user dir & live drift check.
  const UserDirectoryResolution bound =
      callbacks_.resolve_target_dir ? callbacks_.resolve_target_dir()
                                    : UserDirectoryResolution{};
  if (!bound.ok()) {
    PostConfigResult(request_id, L"plugins.apply", schema_id, false,
                     L"conflict", "validate");
    return;
  }
  if (callbacks_.resolve_live_target_dir) {
    const UserDirectoryResolution live = callbacks_.resolve_live_target_dir();
    if (!live.ok() || !PathsEqualOrdinal(live.path, bound.path)) {
      PostConfigResult(request_id, L"plugins.apply", schema_id, false,
                       L"conflict", "validate", "", L"", false, false, false,
                       false, "user_dir_changed");
      return;
    }
  }

  if (callbacks_.is_host_busy && callbacks_.is_host_busy()) {
    PostConfigResult(request_id, L"plugins.apply", schema_id, false, L"busy",
                     "validate", rev);
    return;
  }

  PluginApplyRequest req;
  req.user_dir = bound.path;
  req.shared_dir = callbacks_.shared_dir;
  req.schema_id = schema_id;
  req.expected_source_snapshot = doc_rev.file_snapshot;
  req.expected_source_sha256 = doc_rev.sha256;
  req.expected_dependency_fingerprint = doc_rev.dependency_fingerprint;
  for (const auto& [item_id, en] : active_draft_.lua_edits) {
    req.changes.lua_changes.push_back(PluginLuaChange{item_id, en});
  }
  for (const auto& [item_id, reset_val] : active_draft_.switch_edits) {
    req.changes.switch_changes.push_back(PluginSwitchChange{item_id, reset_val});
  }

  auto apply_result = std::make_shared<PluginApplyResult>();
  auto alive = alive_;
  auto read_cat_fn = callbacks_.read_schema_catalog;
  auto apply_fn = callbacks_.apply_plugins;

  if (callbacks_.set_host_busy)
    callbacks_.set_host_busy(true, L"plugins");

  const SkinWorkerSubmitStatus status = SubmitJob(
      /*is_deploy=*/true,
      [apply_result, read_cat_fn, apply_fn, req]() {
        // H8: Verify fresh catalog membership before apply!
        if (read_cat_fn) {
          const SchemaCatalogResult cat = read_cat_fn();
          bool member = false;
          if (cat.ok) {
            for (const auto& s : cat.schemas) {
              if (s.schema_id == req.schema_id) {
                member = true;
                break;
              }
            }
          }
          if (!cat.ok || !member) {
            apply_result->code = ConfigTransactionCode::kValidationFailed;
            apply_result->phase = "validate";
            apply_result->diagnostic =
                cat.ok ? "Schema is not an enumerated enabled schema member"
                       : "Failed to enumerate enabled schemas";
            return;
          }
        }
        if (apply_fn)
          *apply_result = apply_fn(req);
      },
      [this, alive, request_id, schema_id, target, apply_result](bool work_ok) {
        if (!alive->load())
          return;
        if (callbacks_.set_host_busy)
          callbacks_.set_host_busy(false, L"");

        if (!work_ok) {
          PostConfigResult(request_id, L"plugins.apply", schema_id, false,
                           L"deploy_failed_rolled_back", "deploy");
          return;
        }

        const PluginApplyResult& res = *apply_result;
        const bool ok = res.Succeeded();
        const bool reload_failed =
            res.reload_failed ||
            (res.code == ConfigTransactionCode::kReloadFailed);
        const std::wstring bak_display =
            !res.backup_file.empty() ? res.backup_file.wstring()
                                     : res.backup_dir.wstring();

        std::string new_rev_token;
        bool post_publish_conflict = false;
        if (res.recovery_required) {
          ClearLocalDraft();
          last_revisions_.erase(schema_id);
          coordinator_->MarkRecoveryRequired(target, bak_display);
        } else if (ok && res.code != ConfigTransactionCode::kUnchanged) {
          ClearLocalDraft();
          last_revisions_.erase(schema_id);
          // H3 & H6: InvalidateTarget(target) BEFORE IssueRevision; preserve
          // unrelated dirty drafts on other targets!
          coordinator_->InvalidateTarget(target);
          if (!res.final_snapshot_matches_published) {
            // H2: External modification occurred after publish — NEVER issue a
            // writable revision from an unmerged post-deploy snapshot!
            post_publish_conflict = true;
            snapshots_.erase(schema_id);
          } else if (res.refreshed_snapshot.ok) {
            snapshots_[schema_id] = res.refreshed_snapshot;
            DocumentRevision new_rev;
            if (coordinator_->IssueRevision(
                    target, res.refreshed_snapshot.source_snapshot,
                    res.refreshed_snapshot.source_sha256,
                    res.refreshed_snapshot.combined_dependency_fingerprint,
                    &new_rev)) {
              new_rev_token = new_rev.token;
              last_revisions_[schema_id] = new_rev_token;
            }
          }
          if (callbacks_.on_plugins_committed) {
            callbacks_.on_plugins_committed(schema_id);
          }
        } else if (res.code == ConfigTransactionCode::kConflict) {
          // H2: External conflict — do NOT issue a new writable revision from
          // unmerged external snapshot!
          coordinator_->InvalidateTarget(target);
          last_revisions_.erase(schema_id);
        } else {
          new_rev_token = LatestRevisionForSchema(schema_id);
        }

        PostConfigResult(
            request_id, L"plugins.apply", schema_id, ok,
            ConfigurationCoordinator::AsciiToWide(
                ConfigTransactionCodeString(res.code))
                .c_str(),
            res.phase, new_rev_token, bak_display, res.rolled_back,
            res.recovery_required, res.reload_pending, reload_failed,
            res.diagnostic, post_publish_conflict);
      });

  if (status != SkinWorkerSubmitStatus::kAccepted) {
    if (callbacks_.set_host_busy)
      callbacks_.set_host_busy(false, L"");
    PostConfigResult(request_id, L"plugins.apply", schema_id, false,
                     status == SkinWorkerSubmitStatus::kBusy
                         ? L"busy"
                         : L"deploy_failed_rolled_back",
                     "validate", rev);
  }
}

}  // namespace hare
