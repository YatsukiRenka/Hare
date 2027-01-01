// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "AppearancePanel.h"

#include <algorithm>
#include <set>
#include <utility>

namespace hare {

namespace {

constexpr size_t kMaxAppearanceQueryChars = 128u;
constexpr size_t kMaxAppearanceValueChars = 512u;

std::wstring FieldVal(const SkinFields& fields, const wchar_t* key) {
  const auto it = fields.find(key);
  return it == fields.end() ? std::wstring() : it->second;
}

bool HasKey(const SkinFields& fields, const wchar_t* key) {
  return fields.find(key) != fields.end();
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

bool IsAppearanceVerb(const std::wstring& verb) {
  return verb == L"appearance.read" || verb == L"appearance.schemes" ||
         verb == L"appearance.fonts" || verb == L"appearance.begin" ||
         verb == L"appearance.set" || verb == L"appearance.preview" ||
         verb == L"appearance.apply" || verb == L"appearance.discard";
}

bool IsPrimaryFontMetaItem(const std::string& item) {
  return item == "font_face_primary" || item == "label_font_face_primary" ||
         item == "comment_font_face_primary";
}

bool IsAllowedAppearanceSetItem(const std::string& item) {
  if (IsPrimaryFontMetaItem(item))
    return true;
  return !AppearanceItemToRimePath(item).empty();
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

}  // namespace

bool ValidateAppearanceVerbFields(const std::wstring& verb,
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
          *out_error = "Disallowed field for appearance verb";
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

  if (verb == L"appearance.read") {
    if (!check_only({L"request", L"refresh", L"reconcile"}))
      return false;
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

  if (verb == L"appearance.schemes") {
    if (!check_only({L"request", L"revision", L"page", L"query"}) ||
        !check_token(L"revision") || !check_optional_page()) {
      return false;
    }
    if (HasKey(fields, L"query") &&
        FieldVal(fields, L"query").size() > kMaxAppearanceQueryChars) {
      if (out_error)
        *out_error = "Query exceeds 128 characters";
      return false;
    }
    return true;
  }

  if (verb == L"appearance.fonts") {
    if (!check_only({L"request", L"page", L"query", L"refresh"}) ||
        !check_optional_page()) {
      return false;
    }
    if (HasKey(fields, L"query") &&
        FieldVal(fields, L"query").size() > kMaxAppearanceQueryChars) {
      if (out_error)
        *out_error = "Query exceeds 128 characters";
      return false;
    }
    if (HasKey(fields, L"refresh")) {
      const std::wstring r = FieldVal(fields, L"refresh");
      if (r != L"0" && r != L"1")
        return false;
    }
    return true;
  }

  if (verb == L"appearance.begin") {
    return check_only({L"request", L"revision"}) && check_token(L"revision");
  }

  if (verb == L"appearance.set") {
    std::string item;
    if (!check_only({L"request", L"draft", L"item", L"value"}) ||
        !check_token(L"draft") || !HasKey(fields, L"item") ||
        !HasKey(fields, L"value") ||
        !ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"item"),
                                                     &item, 64u) ||
        !IsAllowedAppearanceSetItem(item)) {
      if (out_error)
        *out_error = "Invalid appearance.set field or item ID";
      return false;
    }
    if (FieldVal(fields, L"value").size() > kMaxAppearanceValueChars) {
      if (out_error)
        *out_error = "Value exceeds maximum allowed length";
      return false;
    }
    return true;
  }

  if (verb == L"appearance.preview") {
    uint64_t seq = 0;
    if (!check_only({L"request", L"draft", L"sequence", L"theme", L"mode",
                     L"scope"}) ||
        !HasKey(fields, L"sequence") ||
        !ConfigurationCoordinator::ParsePositiveUint64(
            FieldVal(fields, L"sequence"), &seq)) {
      if (out_error)
        *out_error = "Missing or invalid sequence";
      return false;
    }
    if (HasKey(fields, L"draft") && !FieldVal(fields, L"draft").empty()) {
      if (!check_token(L"draft"))
        return false;
    }
    const std::wstring theme = FieldVal(fields, L"theme");
    const std::wstring mode = FieldVal(fields, L"mode");
    if ((theme != L"light" && theme != L"dark") ||
        (mode != L"plain" && mode != L"activeSkin")) {
      if (out_error)
        *out_error = "Invalid theme or mode enum";
      return false;
    }
    if (HasKey(fields, L"scope")) {
      const std::wstring sc = FieldVal(fields, L"scope");
      if (sc != L"base" && sc != L"schema") {
        if (out_error)
          *out_error = "Invalid scope enum";
        return false;
      }
    }
    return true;
  }

  if (verb == L"appearance.apply") {
    return check_only({L"request", L"draft", L"revision", L"confirm"}) &&
           check_token(L"draft") && check_token(L"revision") &&
           HasKey(fields, L"confirm") && FieldVal(fields, L"confirm") == L"1";
  }

  if (verb == L"appearance.discard") {
    return check_only({L"request", L"draft"}) && check_token(L"draft");
  }

  if (out_error)
    *out_error = "Unknown appearance verb";
  return false;
}

AppearancePanelController::AppearancePanelController(
    AppearancePanelHostCallbacks callbacks,
    ConfigurationCoordinator* coordinator)
    : callbacks_(std::move(callbacks)),
      alive_(std::make_shared<std::atomic<bool>>(true)),
      preview_renderer_(std::make_unique<weasel::PreviewRenderer>()) {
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

AppearancePanelController::~AppearancePanelController() {
  Shutdown();
}

void AppearancePanelController::Shutdown() {
  if (alive_)
    alive_->store(false);
  InvalidateQueuedPreviews();
  ClearLocalDraft();
  snapshot_loaded_ = false;
  last_revision_.clear();
  // Explicitly destroy PreviewRenderer BEFORE ResetPreviewGraphicsResources()
  // and COM teardown!
  preview_renderer_.reset();
}

void AppearancePanelController::InvalidateCache(bool preserve_dirty_drafts) {
  InvalidateQueuedPreviews();
  if (preserve_dirty_drafts && HasDirtyDraft()) {
    return;
  }
  ClearLocalDraft();
  snapshot_loaded_ = false;
  last_revision_.clear();
}

void AppearancePanelController::InvalidateQueuedPreviews() {
  ++latest_preview_sequence_;
  pending_preview_req_.reset();
}

void AppearancePanelController::InvalidateFontCatalog() {
  fonts_force_reload_next_ = true;
}

void AppearancePanelController::ClearLocalDraft() {
  if (!active_draft_token_.empty() && coordinator_) {
    coordinator_->DiscardDraft(active_draft_token_);
  }
  active_draft_token_.clear();
  active_draft_ = DraftState{};
}

bool AppearancePanelController::HasDirtyDraft() const {
  return !active_draft_token_.empty() && !active_draft_.overrides.empty();
}

bool AppearancePanelController::TryDiscardDraft(
    uint64_t request_id,
    const std::string& draft_token) {
  if (active_draft_token_.empty() || active_draft_token_ != draft_token)
    return false;
  ClearLocalDraft();
  if (callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"appearance";
    out[L"ok"] = L"1";
    out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_token);
    out[L"dirty"] = L"0";
    out[L"sequence"] = L"0";
    callbacks_.post_message(EncodeSkinMessage(L"config.draft", out));
  }
  if (snapshot_loaded_) {
    PostAppearanceState(request_id);
  }
  return true;
}

bool AppearancePanelController::HandleMessage(const std::wstring& raw_message) {
  const size_t sep = raw_message.find(kSkinWireSeparator);
  const std::wstring raw_verb = raw_message.substr(0, sep);
  if (!IsAppearanceVerb(raw_verb))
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
  if (!ValidateAppearanceVerbFields(verb, fields, &val_err)) {
    PostProtocolError(request_id, verb);
    return true;
  }

  if (verb == L"appearance.read") {
    HandleRead(request_id, fields);
  } else if (verb == L"appearance.schemes") {
    HandleSchemes(request_id, fields);
  } else if (verb == L"appearance.fonts") {
    HandleFonts(request_id, fields);
  } else if (verb == L"appearance.begin") {
    HandleBegin(request_id, fields);
  } else if (verb == L"appearance.set") {
    HandleSet(request_id, fields);
  } else if (verb == L"appearance.preview") {
    HandlePreview(request_id, fields);
  } else if (verb == L"appearance.apply") {
    HandleApply(request_id, fields);
  } else if (verb == L"appearance.discard") {
    HandleDiscard(request_id, fields);
  }
  return true;
}

SkinWorkerSubmitStatus AppearancePanelController::SubmitJob(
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

void AppearancePanelController::PostConfigResult(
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
  out[L"operation"] = operation ? operation : L"appearance.apply";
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

void AppearancePanelController::PostProtocolError(uint64_t request_id,
                                                  const std::wstring& verb) {
  if (!callbacks_.post_message)
    return;
  if (verb == L"appearance.apply") {
    PostConfigResult(request_id, L"appearance.apply", false,
                     L"validation_failed", "validate");
    return;
  }
  SkinFields out;
  out[L"request"] = std::to_wstring(request_id);
  out[L"ok"] = L"0";
  out[L"code"] = L"validation_failed";
  const std::wstring reply_verb =
      (verb == L"appearance.schemes" || verb == L"appearance.fonts")
          ? verb
          : L"config.result";
  callbacks_.post_message(EncodeSkinMessage(reply_verb, out));
}

void AppearancePanelController::PostAppearanceState(uint64_t request_id) {
  if (!callbacks_.post_message || !snapshot_loaded_)
    return;
  const AppearanceStyleValues eff =
      !active_draft_token_.empty()
          ? ApplyAppearanceOverridesToValues(snapshot_.values,
                                             active_draft_.overrides)
          : snapshot_.values;

  SkinFields out;
  out[L"request"] = std::to_wstring(request_id);
  out[L"ok"] = L"1";
  out[L"revision"] = ConfigurationCoordinator::AsciiToWide(last_revision_);
  out[L"dirty"] = HasDirtyDraft() ? L"1" : L"0";
  out[L"unsupportedYaml"] = snapshot_.unsupported_yaml ? L"1" : L"0";

  out[L"color_scheme"] = ConfigurationCoordinator::Utf8ToWide(eff.color_scheme);
  out[L"color_scheme_dark"] =
      ConfigurationCoordinator::Utf8ToWide(eff.color_scheme_dark);
  out[L"lightSchemeMissing"] = snapshot_.light_scheme_missing ? L"1" : L"0";
  out[L"darkSchemeMissing"] = snapshot_.dark_scheme_missing ? L"1" : L"0";

  out[L"font_face"] = ConfigurationCoordinator::Utf8ToWide(eff.font_face);
  out[L"font_point"] = std::to_wstring(eff.font_point);
  out[L"label_font_face"] =
      ConfigurationCoordinator::Utf8ToWide(eff.label_font_face);
  out[L"label_font_point"] =
      eff.label_font_point.has_value()
          ? std::to_wstring(*eff.label_font_point)
          : L"";
  out[L"comment_font_face"] =
      ConfigurationCoordinator::Utf8ToWide(eff.comment_font_face);
  out[L"comment_font_point"] =
      eff.comment_font_point.has_value()
          ? std::to_wstring(*eff.comment_font_point)
          : L"";

  out[L"layout_type"] = ConfigurationCoordinator::AsciiToWide(eff.layout_type);
  out[L"align_type"] = ConfigurationCoordinator::AsciiToWide(eff.align_type);
  out[L"margin_x"] = std::to_wstring(eff.margin_x);
  out[L"margin_y"] = std::to_wstring(eff.margin_y);
  out[L"spacing"] = std::to_wstring(eff.spacing);
  out[L"candidate_spacing"] = std::to_wstring(eff.candidate_spacing);
  out[L"hilite_spacing"] = std::to_wstring(eff.hilite_spacing);
  out[L"hilite_padding_x"] = std::to_wstring(eff.hilite_padding_x);
  out[L"hilite_padding_y"] = std::to_wstring(eff.hilite_padding_y);
  out[L"border"] = std::to_wstring(eff.border);
  out[L"corner_radius"] = std::to_wstring(eff.corner_radius);
  out[L"hilited_corner_radius"] = std::to_wstring(eff.hilited_corner_radius);
  out[L"shadow_radius"] = std::to_wstring(eff.shadow_radius);
  out[L"shadow_offset_x"] = std::to_wstring(eff.shadow_offset_x);
  out[L"shadow_offset_y"] = std::to_wstring(eff.shadow_offset_y);
  out[L"min_width"] = std::to_wstring(eff.min_width);
  out[L"min_height"] = std::to_wstring(eff.min_height);
  out[L"max_width"] = std::to_wstring(eff.max_width);
  out[L"max_height"] = std::to_wstring(eff.max_height);
  out[L"inline_preedit"] = eff.inline_preedit ? L"1" : L"0";
  out[L"vertical_auto_reverse"] = eff.vertical_auto_reverse ? L"1" : L"0";
  out[L"preedit_type"] =
      ConfigurationCoordinator::AsciiToWide(eff.preedit_type);
  out[L"label_format"] = ConfigurationCoordinator::Utf8ToWide(eff.label_format);
  out[L"mark_text"] = ConfigurationCoordinator::Utf8ToWide(eff.mark_text);

  // Resolved normalized metrics & skin/schema indicators
  out[L"res_spacing"] = std::to_wstring(snapshot_.resolved.spacing);
  out[L"res_candidate_spacing"] =
      std::to_wstring(snapshot_.resolved.candidate_spacing);
  out[L"res_hilite_spacing"] =
      std::to_wstring(snapshot_.resolved.hilite_spacing);
  out[L"res_margin_x"] = std::to_wstring(snapshot_.resolved.margin_x);
  out[L"res_margin_y"] = std::to_wstring(snapshot_.resolved.margin_y);
  out[L"spacingAdjusted"] = snapshot_.resolved.spacing_adjusted ? L"1" : L"0";

  out[L"activeSkinId"] =
      ConfigurationCoordinator::Utf8ToWide(snapshot_.active_skin_id);
  out[L"hasActiveSkin"] = snapshot_.has_active_skin ? L"1" : L"0";
  out[L"skinThemePref"] =
      ConfigurationCoordinator::AsciiToWide(snapshot_.skin_theme_pref);

  out[L"schemaId"] =
      ConfigurationCoordinator::AsciiToWide(snapshot_.schema_override.schema_id);
  out[L"schemaName"] = ConfigurationCoordinator::Utf8ToWide(
      snapshot_.schema_override.schema_name);
  out[L"hasSchemaOverride"] =
      snapshot_.schema_override.has_override ? L"1" : L"0";
  out[L"schemaOverrideKeys"] =
      JoinPipeUtf8(snapshot_.schema_override.override_keys);
  out[L"schemeCount"] = std::to_wstring(snapshot_.schemes.size());

  // Cross-workspace conflict awareness for weasel.custom.yaml
  std::string lock_owner;
  const ConfigTarget target{ConfigTargetKind::kWeasel, ""};
  if (coordinator_ && coordinator_->IsTargetLockedByOtherWorkspace(
                          target, "appearance", &lock_owner)) {
    out[L"lockedBy"] = ConfigurationCoordinator::AsciiToWide(lock_owner);
  } else {
    out[L"lockedBy"] = L"";
  }

  callbacks_.post_message(EncodeSkinMessage(L"appearance.state", out));
}

void AppearancePanelController::PostSchemesPage(
    uint64_t request_id,
    uint64_t page,
    const std::wstring& query_lower) {
  if (!callbacks_.post_message || !snapshot_loaded_)
    return;

  std::vector<const ColorSchemeSummary*> filtered;
  for (const auto& s : snapshot_.schemes) {
    if (!query_lower.empty()) {
      const std::wstring hay =
          ConfigurationCoordinator::Utf8ToWide(s.name) + L" " +
          ConfigurationCoordinator::Utf8ToWide(s.id) + L" " +
          ConfigurationCoordinator::Utf8ToWide(s.author);
      if (!ContainsCaseInsensitive(hay, query_lower))
        continue;
    }
    filtered.push_back(&s);
  }

  // 7 header fields + 4 fields * 12 rows = 55 <= 64 fields!
  const PageSlice slice =
      ComputePageSlice(filtered.size(), page, kAppearanceSchemesPageSize);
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
    out[pfx + L"id"] = ConfigurationCoordinator::Utf8ToWide(s.id);
    out[pfx + L"name"] = ConfigurationCoordinator::Utf8ToWide(s.name);
    out[pfx + L"author"] = ConfigurationCoordinator::Utf8ToWide(s.author);
    out[pfx + L"sw"] = ConfigurationCoordinator::AsciiToWide(
        s.back_color_hex + "," + s.text_color_hex + "," + s.hilited_back_hex);
  }

  callbacks_.post_message(EncodeSkinMessage(L"appearance.schemes", out));
}

void AppearancePanelController::HandleRead(uint64_t request_id,
                                           const SkinFields& fields) {
  const bool force_refresh = (FieldVal(fields, L"refresh") == L"1");
  const bool reconcile = (FieldVal(fields, L"reconcile") == L"1");
  if (snapshot_loaded_ && !force_refresh && !reconcile) {
    PostAppearanceState(request_id);
    return;
  }

  auto snap = std::make_shared<StyleSettingsSnapshot>();
  auto alive = alive_;
  auto read_fn = callbacks_.read_appearance_settings;

  const SkinWorkerSubmitStatus status = SubmitJob(
      /*job_mode=*/0,
      [snap, read_fn]() {
        if (read_fn)
          *snap = read_fn();
      },
      [this, alive, request_id, reconcile, snap](bool work_ok) {
        if (!alive->load() || !callbacks_.post_message)
          return;
        if (!work_ok || !snap->ok) {
          SkinFields out;
          out[L"request"] = std::to_wstring(request_id);
          out[L"ok"] = L"0";
          out[L"code"] = ConfigurationCoordinator::AsciiToWide(
              snap->code.empty() ? "read_failed" : snap->code);
          callbacks_.post_message(EncodeSkinMessage(L"appearance.state", out));
          return;
        }

        const ConfigTarget target{ConfigTargetKind::kWeasel, ""};
        if (reconcile && coordinator_) {
          coordinator_->ClearRecoveryRequired(target);
        }
        DocumentRevision rev;
        if (!coordinator_->IssueRevision(target, snap->weasel_custom_snapshot,
                                         snap->weasel_custom_sha256,
                                         snap->dependency_fingerprint, &rev)) {
          SkinFields out;
          out[L"request"] = std::to_wstring(request_id);
          out[L"ok"] = L"0";
          out[L"code"] = L"read_failed";
          callbacks_.post_message(EncodeSkinMessage(L"appearance.state", out));
          return;
        }

        ClearLocalDraft();
        snapshot_ = *snap;
        snapshot_loaded_ = true;
        last_revision_ = rev.token;

        PostAppearanceState(request_id);
        PostSchemesPage(request_id, 1, L"");
      });

  if (status != SkinWorkerSubmitStatus::kAccepted && callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"ok"] = L"0";
    out[L"code"] =
        (status == SkinWorkerSubmitStatus::kBusy) ? L"busy" : L"conflict";
    callbacks_.post_message(EncodeSkinMessage(L"appearance.state", out));
  }
}

void AppearancePanelController::HandleSchemes(uint64_t request_id,
                                              const SkinFields& fields) {
  std::string rev;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"revision"),
                                              &rev);
  const ConfigTarget target{ConfigTargetKind::kWeasel, ""};
  if (!snapshot_loaded_ || !coordinator_->ValidateRevision(target, rev)) {
    PostProtocolError(request_id, L"appearance.schemes");
    return;
  }
  uint64_t page = 1;
  if (HasKey(fields, L"page")) {
    ConfigurationCoordinator::ParsePositiveUint64(FieldVal(fields, L"page"),
                                                  &page);
  }
  PostSchemesPage(request_id, page, ToLowerCopy(FieldVal(fields, L"query")));
}

void AppearancePanelController::HandleFonts(uint64_t request_id,
                                            const SkinFields& fields) {
  uint64_t page = 1;
  if (HasKey(fields, L"page")) {
    ConfigurationCoordinator::ParsePositiveUint64(FieldVal(fields, L"page"),
                                                  &page);
  }
  const std::wstring query = FieldVal(fields, L"query");
  const bool force_reload =
      (FieldVal(fields, L"refresh") == L"1") || fonts_force_reload_next_;
  fonts_force_reload_next_ = false;

  auto result = std::make_shared<FontPageResult>();
  auto alive = alive_;
  auto query_fn = callbacks_.query_fonts;

  const SkinWorkerSubmitStatus status = SubmitJob(
      /*job_mode=*/1,
      [result, query_fn, query, page, force_reload]() {
        if (query_fn) {
          *result = query_fn(query, page, force_reload);
        }
      },
      [this, alive, request_id, result](bool work_ok) {
        if (!alive->load() || !callbacks_.post_message)
          return;
        if (!work_ok || !result->ok) {
          SkinFields out;
          out[L"request"] = std::to_wstring(request_id);
          out[L"ok"] = L"0";
          out[L"code"] = L"font_enumeration_failed";
          out[L"page"] = L"1";
          out[L"totalPages"] = L"1";
          out[L"totalItems"] = L"0";
          out[L"count"] = L"0";
          callbacks_.post_message(EncodeSkinMessage(L"appearance.fonts", out));
          return;
        }
        // 7 header fields + 2 fields * 20 rows = 47 <= 64 fields!
        SkinFields out;
        out[L"request"] = std::to_wstring(request_id);
        out[L"ok"] = L"1";
        out[L"revision"] = std::to_wstring(result->generation);
        out[L"page"] = std::to_wstring(result->page);
        out[L"totalPages"] = std::to_wstring(result->total_pages);
        out[L"totalItems"] = std::to_wstring(result->total_items);
        out[L"count"] = std::to_wstring(result->items.size());
        for (size_t i = 0; i < result->items.size(); ++i) {
          const std::wstring pfx = L"item" + std::to_wstring(i) + L"_";
          out[pfx + L"token"] =
              ConfigurationCoordinator::AsciiToWide(result->items[i].token);
          out[pfx + L"name"] = result->items[i].localized_name;
        }
        callbacks_.post_message(EncodeSkinMessage(L"appearance.fonts", out));
      });

  if (status != SkinWorkerSubmitStatus::kAccepted && callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"ok"] = L"0";
    out[L"code"] =
        (status == SkinWorkerSubmitStatus::kBusy) ? L"busy" : L"conflict";
    callbacks_.post_message(EncodeSkinMessage(L"appearance.fonts", out));
  }
}

void AppearancePanelController::HandleBegin(uint64_t request_id,
                                            const SkinFields& fields) {
  std::string rev;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"revision"),
                                              &rev);
  const ConfigTarget target{ConfigTargetKind::kWeasel, ""};
  std::wstring rec_bak;
  if (coordinator_->IsRecoveryRequired(target, &rec_bak)) {
    if (callbacks_.post_message) {
      SkinFields out;
      out[L"request"] = std::to_wstring(request_id);
      out[L"workspace"] = L"appearance";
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
      !coordinator_->BeginDraft("appearance", target, rev, &draft_token,
                                &conflict_ws)) {
    if (callbacks_.post_message) {
      SkinFields out;
      out[L"request"] = std::to_wstring(request_id);
      out[L"workspace"] = L"appearance";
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

  if (callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"appearance";
    out[L"ok"] = L"1";
    out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_token);
    out[L"revision"] = ConfigurationCoordinator::AsciiToWide(rev);
    out[L"dirty"] = L"0";
    out[L"sequence"] = L"1";
    callbacks_.post_message(EncodeSkinMessage(L"config.draft", out));
  }
}

void AppearancePanelController::HandleSet(uint64_t request_id,
                                          const SkinFields& fields) {
  std::string draft_token;
  std::string item_id;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"draft"),
                                              &draft_token);
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"item"),
                                              &item_id, 64u);
  std::string utf8_val =
      ConfigurationCoordinator::WideToUtf8(FieldVal(fields, L"value"));

  auto reply_err = [&](const wchar_t* code, const std::string& diag) {
    if (!callbacks_.post_message)
      return;
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"appearance";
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
  if (coordinator_->IsRecoveryRequired({ConfigTargetKind::kWeasel, ""})) {
    reply_err(L"recovery_required", "Target is locked pending manual recovery");
    return;
  }

  // Primary family picker helper: preserves compound fallback/range/style
  // expressions unless the user edits the complete font expression directly!
  std::string target_item = item_id;
  if (IsPrimaryFontMetaItem(item_id)) {
    const AppearanceStyleValues cur = ApplyAppearanceOverridesToValues(
        snapshot_.values, active_draft_.overrides);
    if (item_id == "font_face_primary") {
      target_item = "font_face";
      utf8_val =
          ReplacePrimaryFontFamilyPreservingCompound(cur.font_face, utf8_val);
    } else if (item_id == "label_font_face_primary") {
      target_item = "label_font_face";
      if (!utf8_val.empty() && utf8_val != kAppearanceInheritSentinel) {
        utf8_val = ReplacePrimaryFontFamilyPreservingCompound(
            cur.label_font_face, utf8_val);
      }
    } else if (item_id == "comment_font_face_primary") {
      target_item = "comment_font_face";
      if (!utf8_val.empty() && utf8_val != kAppearanceInheritSentinel) {
        utf8_val = ReplacePrimaryFontFamilyPreservingCompound(
            cur.comment_font_face, utf8_val);
      }
    }
  }

  const AppearanceValidationResult item_val = ValidateAppearanceItemEdit(
      target_item, utf8_val, snapshot_.values, &snapshot_.schemes);
  if (!item_val.ok) {
    reply_err(L"validation_failed", item_val.diagnostic);
    return;
  }

  AppearanceOverrideMap candidate = active_draft_.overrides;
  candidate[target_item] = item_val.normalized_value;

  const AppearanceValidationResult cross_val = ValidateAppearanceDraft(
      snapshot_.values, candidate, &snapshot_.schemes);
  if (!cross_val.ok) {
    reply_err(L"validation_failed", cross_val.diagnostic);
    return;
  }

  active_draft_.overrides = std::move(candidate);
  coordinator_->MarkDraftDirty(active_draft_token_, HasDirtyDraft());

  if (callbacks_.post_message) {
    SkinFields out;
    out[L"request"] = std::to_wstring(request_id);
    out[L"workspace"] = L"appearance";
    out[L"ok"] = L"1";
    out[L"draft"] = ConfigurationCoordinator::AsciiToWide(draft_token);
    out[L"item"] = ConfigurationCoordinator::AsciiToWide(target_item);
    out[L"value"] =
        ConfigurationCoordinator::Utf8ToWide(item_val.normalized_value);
    out[L"dirty"] = HasDirtyDraft() ? L"1" : L"0";
    callbacks_.post_message(EncodeSkinMessage(L"config.updated", out));
  }
}

void AppearancePanelController::HandlePreview(uint64_t request_id,
                                              const SkinFields& fields) {
  if (!snapshot_loaded_) {
    PostProtocolError(request_id, L"appearance.preview");
    return;
  }

  uint64_t sequence = 0;
  ConfigurationCoordinator::ParsePositiveUint64(FieldVal(fields, L"sequence"),
                                                &sequence);
  if (sequence < latest_preview_sequence_) {
    // Stale preview request: drop silently!
    return;
  }
  latest_preview_sequence_ = sequence;

  std::string draft_token;
  if (HasKey(fields, L"draft") && !FieldVal(fields, L"draft").empty()) {
    ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"draft"),
                                                &draft_token);
    if (!active_draft_token_.empty() && draft_token != active_draft_token_) {
      // Stale draft preview request: ignore.
      return;
    }
  }

  AppearancePreviewRequest req;
  req.request_id = request_id;
  req.draft_token = draft_token;
  req.sequence = sequence;
  req.theme = (FieldVal(fields, L"theme") == L"dark")
                  ? AppearancePreviewTheme::kDark
                  : AppearancePreviewTheme::kLight;
  req.mode = (FieldVal(fields, L"mode") == L"activeSkin")
                 ? AppearancePreviewMode::kActiveSkin
                 : AppearancePreviewMode::kPlain;
  req.scope = (FieldVal(fields, L"scope") == L"schema")
                  ? AppearancePreviewScope::kEffectiveSchema
                  : AppearancePreviewScope::kBase;
  req.schema_id = snapshot_.schema_override.schema_id;
  req.base_values = snapshot_.values;
  if (!draft_token.empty() && draft_token == active_draft_token_) {
    req.overrides = active_draft_.overrides;
  }

  if (preview_worker_in_flight_) {
    // Revision coalescing: replace any older queued request with the newest!
    pending_preview_req_ = std::move(req);
    return;
  }

  DispatchPreviewRequest(std::move(req));
}

void AppearancePanelController::DispatchPreviewRequest(
    AppearancePreviewRequest req) {
  preview_worker_in_flight_ = true;
  auto snap = std::make_shared<StylePreviewSnapshot>();
  auto alive = alive_;
  auto resolve_fn = callbacks_.resolve_preview;

  const SkinWorkerSubmitStatus status = SubmitJob(
      /*job_mode=*/0,
      [snap, resolve_fn, req]() {
        if (resolve_fn) {
          *snap = resolve_fn(req);
        }
      },
      [this, alive, snap](bool work_ok) {
        if (!alive->load())
          return;
        preview_worker_in_flight_ = false;

        // If a newer preview was coalesced while worker was busy, discard this
        // obsolete snapshot and immediately dispatch the newest one!
        if (pending_preview_req_.has_value()) {
          AppearancePreviewRequest next = std::move(*pending_preview_req_);
          pending_preview_req_.reset();
          if (next.sequence >= latest_preview_sequence_) {
            DispatchPreviewRequest(std::move(next));
            return;
          }
        }

        if (snap->sequence < latest_preview_sequence_) {
          return;
        }

        if (!work_ok || !snap->ok || !preview_renderer_) {
          if (callbacks_.post_message) {
            SkinFields out;
            out[L"request"] = std::to_wstring(snap->request_id);
            out[L"sequence"] = std::to_wstring(snap->sequence);
            out[L"ok"] = L"0";
            out[L"code"] = L"preview_failed";
            callbacks_.post_message(
                EncodeSkinMessage(L"appearance.frame", out));
          }
          return;
        }

        const UINT dpi =
            callbacks_.get_window_dpi ? callbacks_.get_window_dpi() : 96u;
        const RECT work_area = callbacks_.get_work_area
                                   ? callbacks_.get_work_area()
                                   : RECT{0, 0, 1920, 1080};

        const weasel::PreviewResult pr = RenderAppearancePreview(
            *preview_renderer_, *snap, dpi, work_area,
            /*include_pixels=*/false,
            callbacks_.preview_asset_provider_for_test);
        if (!pr.ok || pr.png_bytes.empty()) {
          if (callbacks_.post_message) {
            SkinFields out;
            out[L"request"] = std::to_wstring(snap->request_id);
            out[L"sequence"] = std::to_wstring(snap->sequence);
            out[L"ok"] = L"0";
            out[L"code"] = L"preview_failed";
            out[L"diagnostic"] =
                ConfigurationCoordinator::Utf8ToWide(pr.diagnostic);
            callbacks_.post_message(
                EncodeSkinMessage(L"appearance.frame", out));
          }
          return;
        }

        std::vector<std::wstring> msgs;
        const uint64_t fid = next_frame_id_++;
        if (!BuildAppearancePreviewFrameMessages(*snap, fid, pr, &msgs)) {
          if (callbacks_.post_message) {
            SkinFields out;
            out[L"request"] = std::to_wstring(snap->request_id);
            out[L"sequence"] = std::to_wstring(snap->sequence);
            out[L"ok"] = L"0";
            out[L"code"] = L"preview_failed";
            callbacks_.post_message(
                EncodeSkinMessage(L"appearance.frame", out));
          }
          return;
        }

        ++rendered_frame_count_;
        if (callbacks_.post_message) {
          for (const auto& m : msgs) {
            callbacks_.post_message(m);
          }
        }
      });

  if (status != SkinWorkerSubmitStatus::kAccepted) {
    preview_worker_in_flight_ = false;
  }
}

void AppearancePanelController::HandleApply(uint64_t request_id,
                                            const SkinFields& fields) {
  std::string draft_token;
  std::string rev_token;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"draft"),
                                              &draft_token);
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"revision"),
                                              &rev_token);

  if (callbacks_.is_host_busy && callbacks_.is_host_busy()) {
    PostConfigResult(request_id, L"appearance.apply", false, L"busy",
                     "validate");
    return;
  }

  const ConfigTarget target{ConfigTargetKind::kWeasel, ""};
  std::wstring rec_bak;
  if (coordinator_->IsRecoveryRequired(target, &rec_bak)) {
    PostConfigResult(request_id, L"appearance.apply", false,
                     L"recovery_required", "validate", "", rec_bak, false, true,
                     false, false,
                     "weasel.custom.yaml is locked pending manual recovery");
    return;
  }
  if (!snapshot_loaded_ || active_draft_token_.empty() ||
      active_draft_token_ != draft_token ||
      !coordinator_->ValidateRevision(target, rev_token)) {
    PostConfigResult(request_id, L"appearance.apply", false, L"conflict",
                     "validate");
    return;
  }

  // Cross-workspace guard: refuse if another workspace (e.g. Skin) holds a
  // competing dirty draft for weasel.custom.yaml.
  std::string lock_owner;
  if (coordinator_->IsTargetLockedByOtherWorkspace(target, "appearance",
                                                   &lock_owner)) {
    PostConfigResult(request_id, L"appearance.apply", false, L"conflict",
                     "validate", "", L"", false, false, false, false,
                     "Competing dirty draft in " + lock_owner);
    return;
  }

  if (callbacks_.resolve_target_dir && callbacks_.resolve_live_target_dir) {
    const UserDirectoryResolution bound = callbacks_.resolve_target_dir();
    const UserDirectoryResolution live = callbacks_.resolve_live_target_dir();
    if (!bound.ok() || !live.ok() || !PathsEqualOrdinal(bound.path, live.path)) {
      PostConfigResult(request_id, L"appearance.apply", false, L"conflict",
                       "validate", "", L"", false, false, false, false,
                       "user_dir_changed");
      return;
    }
  }

  InvalidateQueuedPreviews();

  AppearanceApplyRequest req;
  req.user_dir = snapshot_.user_dir;
  req.shared_dir = callbacks_.shared_dir;
  req.expected_custom_snapshot = snapshot_.weasel_custom_snapshot;
  req.expected_custom_sha256 = snapshot_.weasel_custom_sha256;
  req.overrides = active_draft_.overrides;

  auto apply_res = std::make_shared<AppearanceApplyResult>();
  auto refreshed = std::make_shared<StyleSettingsSnapshot>();
  auto alive = alive_;
  auto apply_fn = callbacks_.apply_appearance;
  auto read_fn = callbacks_.read_appearance_settings;

  if (callbacks_.set_host_busy)
    callbacks_.set_host_busy(true, L"appearance.apply");

  const SkinWorkerSubmitStatus status = SubmitJob(
      /*job_mode=*/2,
      [apply_res, refreshed, apply_fn, read_fn, req]() {
        if (apply_fn) {
          *apply_res = apply_fn(req);
        }
        // H2: Only refresh snapshot on success AND when post-release on-disk
        // file still matches what Hare published!
        if (read_fn && apply_res->Succeeded() &&
            apply_res->final_snapshot_matches_published) {
          *refreshed = read_fn();
        }
      },
      [this, alive, request_id, apply_res, refreshed](bool work_ok) {
        if (!alive->load())
          return;
        if (callbacks_.set_host_busy)
          callbacks_.set_host_busy(false, L"");

        if (!work_ok) {
          PostConfigResult(request_id, L"appearance.apply", false,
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
        const ConfigTarget target{ConfigTargetKind::kWeasel, ""};
        std::string new_rev;
        bool post_publish_conflict = false;

        if (apply_res->recovery_required) {
          ClearLocalDraft();
          last_revision_.clear();
          coordinator_->MarkRecoveryRequired(target, bak_display);
        } else if (ok) {
          ClearLocalDraft();
          // H3: ALWAYS call InvalidateTarget BEFORE IssueRevision!
          coordinator_->InvalidateTarget(target);
          bool matches_published = apply_res->final_snapshot_matches_published;
          if (matches_published && refreshed->ok &&
              (!FileHashSnapshotsEqual(refreshed->weasel_custom_snapshot,
                                       apply_res->final_snapshot) ||
               refreshed->weasel_custom_sha256 != apply_res->final_sha256)) {
            matches_published = false;
          }
          if (!matches_published) {
            // H2: External modification occurred after publish — NEVER bind
            // caller state or issue a writable revision from an unmerged
            // post-deploy snapshot! Require explicit reload before further edits.
            post_publish_conflict = true;
            last_revision_.clear();
            snapshot_loaded_ = false;
          } else if (refreshed->ok) {
            DocumentRevision rev;
            if (coordinator_->IssueRevision(
                    target, refreshed->weasel_custom_snapshot,
                    refreshed->weasel_custom_sha256,
                    refreshed->dependency_fingerprint, &rev)) {
              snapshot_ = *refreshed;
              snapshot_loaded_ = true;
              last_revision_ = rev.token;
              new_rev = rev.token;
            }
          } else if (apply_res->final_snapshot.state !=
                     weasel::FileHashState::kReadError) {
            DocumentRevision rev;
            if (coordinator_->IssueRevision(
                    target, apply_res->final_snapshot, apply_res->final_sha256,
                    snapshot_.dependency_fingerprint, &rev)) {
              snapshot_.weasel_custom_snapshot = apply_res->final_snapshot;
              snapshot_.weasel_custom_sha256 = apply_res->final_sha256;
              last_revision_ = rev.token;
              new_rev = rev.token;
            }
          }
          if (callbacks_.on_appearance_committed) {
            callbacks_.on_appearance_committed();
          }
        } else if (apply_res->code == ConfigTransactionCode::kConflict) {
          // H2: External conflict — invalidate stale revision, do NOT issue a
          // new writable revision from unmerged external content!
          coordinator_->InvalidateTarget(target);
          last_revision_.clear();
        } else {
          new_rev = last_revision_;
        }

        const bool reload_failed =
            apply_res->reload_failed ||
            (apply_res->code == ConfigTransactionCode::kReloadFailed);
        PostConfigResult(
            request_id, L"appearance.apply", ok, code_w.c_str(),
            apply_res->phase, new_rev, bak_display, apply_res->rolled_back,
            apply_res->recovery_required, apply_res->reload_pending,
            reload_failed, apply_res->diagnostic, post_publish_conflict);

        if (snapshot_loaded_ && ok && !post_publish_conflict) {
          PostAppearanceState(request_id);
        }
      });

  if (status != SkinWorkerSubmitStatus::kAccepted) {
    if (callbacks_.set_host_busy)
      callbacks_.set_host_busy(false, L"");
    PostConfigResult(
        request_id, L"appearance.apply", false,
        (status == SkinWorkerSubmitStatus::kBusy) ? L"busy" : L"conflict",
        "validate");
  }
}

void AppearancePanelController::HandleDiscard(uint64_t request_id,
                                              const SkinFields& fields) {
  std::string draft_token;
  ConfigurationCoordinator::WideToAsciiStrict(FieldVal(fields, L"draft"),
                                              &draft_token);
  if (!TryDiscardDraft(request_id, draft_token)) {
    PostProtocolError(request_id, L"appearance.discard");
  }
}

bool BuildAppearancePreviewFrameMessages(
    const StylePreviewSnapshot& snapshot,
    uint64_t frame_id,
    const weasel::PreviewResult& result,
    std::vector<std::wstring>* out_messages) {
  if (!out_messages)
    return false;
  out_messages->clear();

  const size_t raw_bytes = result.png_bytes.size();
  const size_t encoded_est = ((raw_bytes + 2u) / 3u) * 4u;
  if (encoded_est > kSkinFrameMaxEncodedBytes) {
    return false;
  }

  SkinFields frame;
  frame[L"request"] = std::to_wstring(snapshot.request_id);
  frame[L"draft"] = ConfigurationCoordinator::AsciiToWide(snapshot.draft_token);
  frame[L"sequence"] = std::to_wstring(snapshot.sequence);
  frame[L"frame_id"] = std::to_wstring(frame_id);
  frame[L"theme"] =
      (snapshot.theme == AppearancePreviewTheme::kDark) ? L"dark" : L"light";
  frame[L"mode"] = (snapshot.mode == AppearancePreviewMode::kActiveSkin)
                       ? L"activeSkin"
                       : L"plain";
  frame[L"scope"] = (snapshot.scope == AppearancePreviewScope::kEffectiveSchema)
                        ? L"schema"
                        : L"base";
  frame[L"scheme"] =
      ConfigurationCoordinator::Utf8ToWide(snapshot.resolved_scheme_id);
  frame[L"dark_fallback"] = snapshot.dark_fallback_to_light ? L"1" : L"0";
  frame[L"skin_requested"] = snapshot.active_skin_requested ? L"1" : L"0";
  frame[L"skin_applied"] = result.skin_applied ? L"1" : L"0";
  frame[L"fallback"] =
      (snapshot.active_skin_requested && !result.skin_applied) ? L"1" : L"0";
  frame[L"skin_id"] =
      ConfigurationCoordinator::Utf8ToWide(snapshot.active_skin_id);
  frame[L"schema_override"] = snapshot.schema_override_applied ? L"1" : L"0";
  frame[L"width"] = std::to_wstring(result.width);
  frame[L"height"] = std::to_wstring(result.height);
  frame[L"dpi"] = std::to_wstring(result.effective_dpi);
  frame[L"byte_length"] = std::to_wstring(raw_bytes);
  if (!result.diagnostic.empty()) {
    frame[L"diagnostic"] =
        ConfigurationCoordinator::Utf8ToWide(result.diagnostic);
  } else if (!snapshot.skin_warning.empty()) {
    frame[L"diagnostic"] =
        ConfigurationCoordinator::AsciiToWide(snapshot.skin_warning);
  }

  if (raw_bytes <= kSkinFrameInlineMaxBytes) {
    frame[L"chunked"] = L"0";
    frame[L"part_count"] = L"0";
    if (raw_bytes > 0) {
      frame[L"png"] = ConfigurationCoordinator::AsciiToWide(
          EncodeBase64Url(result.png_bytes.data(), result.png_bytes.size()));
    }
    out_messages->push_back(EncodeSkinMessage(L"appearance.frame", frame));
    return true;
  }

  const size_t part_count =
      (raw_bytes + kSkinFrameChunkRawBytes - 1u) / kSkinFrameChunkRawBytes;
  if (part_count == 0 || part_count > 64u)
    return false;

  frame[L"chunked"] = L"1";
  frame[L"part_count"] = std::to_wstring(part_count);
  out_messages->push_back(EncodeSkinMessage(L"appearance.frame", frame));

  for (size_t idx = 0; idx < part_count; ++idx) {
    const size_t offset = idx * kSkinFrameChunkRawBytes;
    const size_t len = (std::min)(kSkinFrameChunkRawBytes, raw_bytes - offset);
    SkinFields part;
    part[L"request"] = std::to_wstring(snapshot.request_id);
    part[L"draft"] =
        ConfigurationCoordinator::AsciiToWide(snapshot.draft_token);
    part[L"sequence"] = std::to_wstring(snapshot.sequence);
    part[L"frame_id"] = std::to_wstring(frame_id);
    part[L"index"] = std::to_wstring(idx);
    part[L"count"] = std::to_wstring(part_count);
    part[L"total_bytes"] = std::to_wstring(raw_bytes);
    part[L"data"] = ConfigurationCoordinator::AsciiToWide(
        EncodeBase64Url(result.png_bytes.data() + offset, len));
    out_messages->push_back(EncodeSkinMessage(L"appearance.frame_part", part));
  }
  return true;
}

}  // namespace hare
