// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "AppearanceSettingsController.h"

#include <algorithm>
#include <cctype>
#include <utility>

namespace hare {

namespace {

constexpr const char* kAppearanceOwner = "appearance";

ConfigTarget WeaselConfigTarget() {
  return ConfigTarget{ConfigTargetKind::kWeasel, ""};
}

std::string ToLowerAscii(std::string s) {
  for (char& ch : s) {
    if (static_cast<unsigned char>(ch) < 0x80u) {
      ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
  }
  return s;
}

bool ContainsCaseInsensitiveUtf8(const std::string& haystack,
                                 const std::string& needle_lower) {
  if (needle_lower.empty())
    return true;
  return ToLowerAscii(haystack).find(needle_lower) != std::string::npos;
}

std::string ConfigCodeToStatusCode(ConfigTransactionCode code) {
  switch (code) {
    case ConfigTransactionCode::kOk:
      return "ok";
    case ConfigTransactionCode::kUnchanged:
      return "unchanged";
    case ConfigTransactionCode::kSavedPendingReload:
      return "saved_pending_reload";
    case ConfigTransactionCode::kReloadFailed:
      return "reload_failed";
    case ConfigTransactionCode::kBusy:
      return "busy";
    case ConfigTransactionCode::kConflict:
    case ConfigTransactionCode::kBaseFileConflict:
      return "conflict";
    case ConfigTransactionCode::kValidationFailed:
      return "validation_failed";
    case ConfigTransactionCode::kUnsupportedYaml:
      return "unsupported_yaml";
    case ConfigTransactionCode::kRecoveryRequired:
      return "recovery_required";
    case ConfigTransactionCode::kDeployFailedRolledBack:
    case ConfigTransactionCode::kDeployFailed:
    case ConfigTransactionCode::kBackupFailed:
    case ConfigTransactionCode::kMaintenanceFailed:
    default:
      return "deploy_failed";
  }
}

bool IsSchemeKnown(const std::vector<ColorSchemeSummary>& schemes,
                   const std::string& id) {
  if (id.empty())
    return true;
  return std::any_of(schemes.begin(), schemes.end(),
                     [&](const ColorSchemeSummary& s) { return s.id == id; });
}

}  // namespace

AppearanceSettingsController::AppearanceSettingsController(
    AppearanceControllerCallbacks callbacks)
    : callbacks_(std::move(callbacks)),
      alive_(std::make_shared<std::atomic<bool>>(true)) {
  if (callbacks_.get_window_dpi) {
    const UINT dpi = callbacks_.get_window_dpi();
    if (dpi >= 48 && dpi <= 960)
      state_.preview_dpi = dpi;
  }
}

AppearanceSettingsController::~AppearanceSettingsController() {
  Shutdown();
}

void AppearanceSettingsController::Shutdown() {
  if (alive_)
    alive_->store(false);
  CancelQueuedPreviews();
  preview_renderer_.reset();
}

bool AppearanceSettingsController::EnsurePreviewRenderer() {
  if (callbacks_.disable_preview_renderer_for_test)
    return false;
  if (!preview_renderer_) {
    preview_renderer_ = std::make_unique<weasel::PreviewRenderer>();
  }
  return true;
}

void AppearanceSettingsController::EmitState() {
  if (callbacks_.on_state_changed) {
    callbacks_.on_state_changed(state_);
  }
}

void AppearanceSettingsController::EmitBusy(bool busy, const char* op) {
  state_.busy = busy;
  if (callbacks_.on_busy_changed) {
    callbacks_.on_busy_changed(busy, op);
  }
}

void AppearanceSettingsController::SetStatus(const std::string& level,
                                             const std::string& code,
                                             const std::string& diagnostic,
                                             bool ok) {
  state_.last_ok = ok;
  state_.status_level = level;
  state_.status_code = code;
  state_.diagnostic = diagnostic;
}

bool AppearanceSettingsController::CheckUserDirDrift() {
  if (!callbacks_.resolve_live_user_dir)
    return false;
  const UserDirectoryResolution live = callbacks_.resolve_live_user_dir();
  const bool drifted = !callbacks_.bound_user_dir.ok() || !live.ok() ||
                       !PathsEqualOrdinal(live.path,
                                          callbacks_.bound_user_dir.path);
  state_.drift_locked = drifted;
  return drifted;
}

void AppearanceSettingsController::SyncLockFlags() {
  const ConfigTarget target = WeaselConfigTarget();
  if (callbacks_.coordinator) {
    std::wstring backup_display;
    const bool recovery =
        callbacks_.coordinator->IsRecoveryRequired(target, &backup_display);
    state_.recovery_locked = recovery;
    state_.recovery_backup_path = recovery ? backup_display : std::wstring{};

    std::string owner;
    const bool locked_by_other =
        callbacks_.coordinator->IsTargetLockedByOtherWorkspace(
            target, kAppearanceOwner, &owner);
    state_.conflict_locked = locked_by_other;
    state_.conflict_owner = locked_by_other ? owner : std::string{};
  } else {
    state_.recovery_locked = false;
    state_.recovery_backup_path.clear();
    state_.conflict_locked = false;
    state_.conflict_owner.clear();
  }
  CheckUserDirDrift();
}

void AppearanceSettingsController::RefreshLockFlags() {
  SyncLockFlags();
  EmitState();
}

void AppearanceSettingsController::RebuildFilteredSchemes() {
  const std::string filter_lower = ToLowerAscii(state_.scheme_filter);
  state_.filtered_schemes.clear();
  for (const auto& s : state_.snapshot.schemes) {
    if (filter_lower.empty() ||
        ContainsCaseInsensitiveUtf8(s.id, filter_lower) ||
        ContainsCaseInsensitiveUtf8(s.name, filter_lower) ||
        ContainsCaseInsensitiveUtf8(s.author, filter_lower)) {
      state_.filtered_schemes.push_back(s);
    }
  }
}

void AppearanceSettingsController::RecomputeEffectiveValues() {
  state_.effective_values =
      ApplyAppearanceOverridesToValues(state_.snapshot.values, overrides_);
  if (!state_.snapshot.schemes.empty()) {
    state_.light_scheme_missing =
        !state_.effective_values.color_scheme.empty() &&
        !IsSchemeKnown(state_.snapshot.schemes,
                       state_.effective_values.color_scheme);
    state_.dark_scheme_missing =
        !state_.effective_values.color_scheme_dark.empty() &&
        !IsSchemeKnown(state_.snapshot.schemes,
                       state_.effective_values.color_scheme_dark);
  } else {
    state_.light_scheme_missing = state_.snapshot.light_scheme_missing;
    state_.dark_scheme_missing = state_.snapshot.dark_scheme_missing;
  }
}

void AppearanceSettingsController::SyncDirtyFlag(bool emit_callback) {
  const bool next_dirty = !overrides_.empty();
  const bool changed = (state_.dirty != next_dirty);
  state_.dirty = next_dirty;
  if (emit_callback && changed && callbacks_.on_dirty_changed) {
    callbacks_.on_dirty_changed(next_dirty);
  }
}

bool AppearanceSettingsController::CanEditTarget() {
  SyncLockFlags();
  if (state_.busy)
    return false;
  if (state_.drift_locked) {
    SetStatus("error", "user_dir_changed", "user_dir_changed", false);
    EmitState();
    return false;
  }
  if (state_.recovery_locked) {
    SetStatus("recovery", "recovery_required", "", false);
    EmitState();
    return false;
  }
  if (state_.conflict_reload_required) {
    SetStatus("warn", "conflict_reload_required", "", false);
    EmitState();
    return false;
  }
  if (state_.unsupported_yaml) {
    SetStatus("warn", "unsupported_yaml", "", false);
    EmitState();
    return false;
  }
  if (state_.conflict_locked) {
    SetStatus("warn", "cross_workspace_conflict", state_.conflict_owner, false);
    EmitState();
    return false;
  }
  return true;
}

bool AppearanceSettingsController::EnsureCoordinatorDraft() {
  if (!callbacks_.coordinator)
    return true;
  if (!active_draft_token_.empty()) {
    return callbacks_.coordinator->MarkDraftDirty(active_draft_token_, true);
  }
  if (last_revision_.empty()) {
    SetStatus("warn", "conflict_reload_required", "missing_revision", false);
    state_.conflict_reload_required = true;
    EmitState();
    return false;
  }
  std::string draft_token;
  std::string err_code;
  if (!callbacks_.coordinator->BeginDraft(
          kAppearanceOwner, WeaselConfigTarget(), last_revision_,
          &draft_token, &err_code)) {
    SyncLockFlags();
    SetStatus("warn", err_code.empty() ? "cross_workspace_conflict" : err_code,
              state_.conflict_owner, false);
    EmitState();
    return false;
  }
  active_draft_token_ = std::move(draft_token);
  return callbacks_.coordinator->MarkDraftDirty(active_draft_token_, true);
}

void AppearanceSettingsController::ReleaseCoordinatorDraft() {
  if (callbacks_.coordinator && !active_draft_token_.empty()) {
    callbacks_.coordinator->DiscardDraft(active_draft_token_);
  }
  active_draft_token_.clear();
}

void AppearanceSettingsController::CancelQueuedPreviews() {
  ++latest_preview_sequence_;
  pending_preview_req_.reset();
  state_.preview_loading = false;
}

bool AppearanceSettingsController::EnsureLoaded() {
  if (state_.loaded || state_.loading)
    return false;
  return Refresh(/*reconcile_recovery=*/false);
}

bool AppearanceSettingsController::Refresh(bool reconcile_recovery) {
  if (!callbacks_.worker || !callbacks_.rime)
    return false;
  if (callbacks_.is_external_busy && callbacks_.is_external_busy()) {
    SetStatus("warn", "busy", "", false);
    EmitState();
    return false;
  }

  // NOTE: Do NOT call ClearRecoveryRequired() or drop active drafts before
  // the reload worker job actually succeeds!
  const bool preserve_draft = !reconcile_recovery && HasDirtyDraft();
  auto snap_out = std::make_shared<StyleSettingsSnapshot>();
  auto alive = alive_;

  state_.loading = true;
  EmitBusy(true, "appearance_load");
  SetStatus("busy", "loading", "", true);
  EmitState();

  SettingsRime* rime = callbacks_.rime;
  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kRimeRead,
      [rime, snap_out]() {
        *snap_out = rime->ReadAppearanceSettings();
      },
      [this, alive, snap_out, reconcile_recovery,
       preserve_draft](bool worker_ok) {
        if (!alive || !alive->load())
          return;
        state_.loading = false;
        EmitBusy(false, "appearance_load");

        if (!worker_ok || !snap_out->ok) {
          SyncLockFlags();
          SetStatus("error",
                    snap_out->code.empty() ? "load_failed" : snap_out->code,
                    snap_out->diagnostic, false);
          EmitState();
          return;
        }

        const ConfigTarget target = WeaselConfigTarget();
        if (reconcile_recovery && callbacks_.coordinator) {
          callbacks_.coordinator->ClearRecoveryRequired(target);
        }

        if (!preserve_draft) {
          ReleaseCoordinatorDraft();
          overrides_.clear();
          state_.field_errors.clear();
          ++draft_revision_;
          state_.draft_revision = draft_revision_;
          state_.post_publish_conflict = false;
          state_.conflict_reload_required = false;
        }

        state_.snapshot = *snap_out;
        state_.loaded = true;
        state_.unsupported_yaml = snap_out->unsupported_yaml;
        state_.has_active_skin = snap_out->has_active_skin;
        state_.active_skin_id = snap_out->active_skin_id;
        state_.schema_override_applied = snap_out->schema_override.has_override;
        state_.schema_override_schema_name =
            snap_out->schema_override.schema_name;

        if (!preserve_draft && callbacks_.coordinator) {
          DocumentRevision doc_rev;
          if (callbacks_.coordinator->IssueRevision(
                  target, snap_out->weasel_custom_snapshot,
                  snap_out->weasel_custom_sha256,
                  snap_out->dependency_fingerprint, &doc_rev)) {
            last_revision_ = doc_rev.token;
          }
        }

        RebuildFilteredSchemes();
        RecomputeEffectiveValues();
        SyncDirtyFlag();
        SyncLockFlags();
        SetStatus("ok", reconcile_recovery ? "reloaded" : "loaded", "", true);
        EmitState();
        RequestPreviewRefresh();
      },
      /*exclusive=*/false);

  if (submitted != SettingsSubmitResult::kAccepted) {
    state_.loading = false;
    EmitBusy(false, "appearance_load");
    SetStatus("warn", "busy", "", false);
    EmitState();
    return false;
  }
  return true;
}

void AppearanceSettingsController::OnWeaselTargetInvalidated(
    bool preserve_dirty_drafts) {
  if (preserve_dirty_drafts && HasDirtyDraft()) {
    SyncLockFlags();
    EmitState();
    return;
  }
  ReleaseCoordinatorDraft();
  last_revision_.clear();
  state_.loaded = false;
  overrides_.clear();
  state_.field_errors.clear();
  SyncDirtyFlag();
  SyncLockFlags();
  EmitState();
}

void AppearanceSettingsController::SetSchemeFilter(const std::string& filter) {
  state_.scheme_filter = filter;
  RebuildFilteredSchemes();
  EmitState();
}

void AppearanceSettingsController::OpenFontPicker(
    AppearanceFontPickerTarget target) {
  state_.font_picker_target = target;
  EmitState();
  if (target != AppearanceFontPickerTarget::kNone) {
    QueryFonts(state_.font_query, 1, fonts_force_reload_next_);
  }
}

void AppearanceSettingsController::CloseFontPicker() {
  if (state_.font_picker_target == AppearanceFontPickerTarget::kNone)
    return;
  state_.font_picker_target = AppearanceFontPickerTarget::kNone;
  EmitState();
}

void AppearanceSettingsController::InvalidateFontCatalog() {
  fonts_force_reload_next_ = true;
  if (state_.font_picker_target != AppearanceFontPickerTarget::kNone) {
    QueryFonts(state_.font_query, state_.font_page, /*force_reload=*/true);
  }
}

bool AppearanceSettingsController::QueryFonts(const std::wstring& query,
                                              uint64_t page,
                                              bool force_reload) {
  if (!callbacks_.worker || !callbacks_.rime)
    return false;
  if (callbacks_.is_external_busy && callbacks_.is_external_busy()) {
    return false;
  }

  const bool do_force = force_reload || fonts_force_reload_next_;
  if (do_force)
    fonts_force_reload_next_ = false;
  state_.font_query = query;
  state_.font_loading = true;
  state_.font_error.clear();
  const uint64_t seq = ++font_query_seq_;
  EmitState();

  auto res_out = std::make_shared<FontPageResult>();
  auto alive = alive_;
  SettingsRime* rime = callbacks_.rime;
  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kRimeRead,
      [rime, query, page, do_force, res_out]() {
        *res_out = rime->QueryFonts(query, page, do_force);
      },
      [this, alive, seq, res_out](bool worker_ok) {
        if (!alive || !alive->load() || seq != font_query_seq_)
          return;
        state_.font_loading = false;
        if (!worker_ok || !res_out->ok) {
          state_.font_error = res_out->diagnostic.empty()
                                  ? "font_enum_failed"
                                  : res_out->diagnostic;
          EmitState();
          return;
        }
        state_.font_page = res_out->page;
        state_.font_total_pages = res_out->total_pages;
        state_.font_total_items = res_out->total_items;
        state_.fonts = res_out->items;
        state_.font_error.clear();
        EmitState();
      },
      /*exclusive=*/false);

  if (submitted != SettingsSubmitResult::kAccepted) {
    state_.font_loading = false;
    EmitState();
    return false;
  }
  return true;
}

bool AppearanceSettingsController::PickFontFamily(
    AppearanceFontPickerTarget target,
    const std::string& family_name) {
  if (target == AppearanceFontPickerTarget::kNone)
    return false;
  std::string item_id;
  std::string existing_expr;
  switch (target) {
    case AppearanceFontPickerTarget::kPrimary:
      item_id = "font_face";
      existing_expr = state_.effective_values.font_face;
      break;
    case AppearanceFontPickerTarget::kLabel:
      item_id = "label_font_face";
      existing_expr = state_.effective_values.label_font_face;
      break;
    case AppearanceFontPickerTarget::kComment:
      item_id = "comment_font_face";
      existing_expr = state_.effective_values.comment_font_face;
      break;
    default:
      return false;
  }

  std::string next_value;
  if (family_name.empty() || family_name == kAppearanceInheritSentinel) {
    if (target == AppearanceFontPickerTarget::kPrimary)
      return false;
    next_value = kAppearanceInheritSentinel;
  } else {
    next_value = ReplacePrimaryFontFamilyPreservingCompound(existing_expr,
                                                           family_name);
  }
  return SetField(item_id, next_value);
}

bool AppearanceSettingsController::ClearFieldError(const std::string& item_id) {
  return state_.field_errors.erase(item_id) > 0;
}

bool AppearanceSettingsController::SetField(const std::string& item_id,
                                            const std::string& raw_value) {
  if (!state_.loaded)
    return false;
  if (!CanEditTarget())
    return false;

  const AppearanceValidationResult val = ValidateAppearanceItemEdit(
      item_id, raw_value, state_.effective_values,
      state_.snapshot.schemes.empty() ? nullptr : &state_.snapshot.schemes);
  if (!val.ok) {
    state_.field_errors[item_id] = val.diagnostic;
    SetStatus("warn", "validation_failed", val.diagnostic, false);
    EmitState();
    return false;
  }

  if (!EnsureCoordinatorDraft())
    return false;

  AppearanceOverrideMap next_overrides = overrides_;
  next_overrides[item_id] = val.normalized_value;

  const AppearanceValidationResult draft_check = ValidateAppearanceDraft(
      state_.snapshot.values, next_overrides,
      state_.snapshot.schemes.empty() ? nullptr : &state_.snapshot.schemes);
  if (!draft_check.ok) {
    state_.field_errors[draft_check.item.empty() ? item_id : draft_check.item] =
        draft_check.diagnostic;
    SetStatus("warn", "validation_failed", draft_check.diagnostic, false);
    EmitState();
    return false;
  }

  overrides_ = std::move(next_overrides);
  state_.field_errors.erase(item_id);
  if (item_id == "min_width" || item_id == "max_width") {
    state_.field_errors.erase("min_width");
    state_.field_errors.erase("max_width");
  }
  if (item_id == "min_height" || item_id == "max_height") {
    state_.field_errors.erase("min_height");
    state_.field_errors.erase("max_height");
  }

  ++draft_revision_;
  state_.draft_revision = draft_revision_;
  state_.reload_pending = false;
  state_.reload_failed = false;
  RecomputeEffectiveValues();
  SyncDirtyFlag();
  SetStatus("", "", "", true);
  EmitState();
  RequestPreviewRefresh();
  return true;
}

void AppearanceSettingsController::SetPreviewTheme(
    AppearancePreviewTheme theme) {
  if (state_.preview_theme == theme)
    return;
  state_.preview_theme = theme;
  EmitState();
  RequestPreviewRefresh();
}

void AppearanceSettingsController::SetPreviewMode(AppearancePreviewMode mode) {
  if (state_.preview_mode == mode)
    return;
  state_.preview_mode = mode;
  EmitState();
  RequestPreviewRefresh();
}

void AppearanceSettingsController::SetPreviewScope(
    AppearancePreviewScope scope) {
  if (state_.preview_scope == scope)
    return;
  state_.preview_scope = scope;
  EmitState();
  RequestPreviewRefresh();
}

void AppearanceSettingsController::SetDpi(UINT dpi) {
  if (dpi < 48 || dpi > 960 || state_.preview_dpi == dpi)
    return;
  state_.preview_dpi = dpi;
  EmitState();
  RequestPreviewRefresh();
}

void AppearanceSettingsController::RequestPreviewRefresh() {
  if (!state_.loaded)
    return;
  AppearancePreviewRequest req;
  req.request_id = ++latest_preview_sequence_;
  req.draft_token = active_draft_token_;
  req.sequence = latest_preview_sequence_;
  req.theme = state_.preview_theme;
  req.mode = state_.preview_mode;
  req.scope = state_.preview_scope;
  req.schema_id = state_.snapshot.schema_override.schema_id;
  req.overrides = overrides_;
  req.base_values = state_.snapshot.values;

  if (preview_worker_in_flight_) {
    pending_preview_req_ = std::move(req);
    return;
  }
  DispatchPreviewRequest(std::move(req));
}

void AppearanceSettingsController::SchedulePreviewDispatch() {
  if (preview_worker_in_flight_ || !pending_preview_req_)
    return;
  AppearancePreviewRequest next = std::move(*pending_preview_req_);
  pending_preview_req_.reset();
  DispatchPreviewRequest(std::move(next));
}

void AppearanceSettingsController::DispatchPreviewRequest(
    AppearancePreviewRequest req) {
  if (!callbacks_.worker || !callbacks_.rime)
    return;
  if (state_.busy) {
    pending_preview_req_ = std::move(req);
    return;
  }

  preview_worker_in_flight_ = true;
  state_.preview_loading = true;
  auto snap_out = std::make_shared<StylePreviewSnapshot>();
  auto alive = alive_;
  SettingsRime* rime = callbacks_.rime;
  const uint64_t seq = req.sequence;

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kRimeRead,
      [rime, req, snap_out]() {
        *snap_out = rime->ResolveAppearancePreview(req);
      },
      [this, alive, seq, snap_out](bool worker_ok) {
        if (!alive || !alive->load())
          return;
        preview_worker_in_flight_ = false;

        if (seq < latest_preview_sequence_) {
          SchedulePreviewDispatch();
          return;
        }

        state_.preview_loading = false;
        if (!worker_ok || !snap_out->ok) {
          state_.preview_has_image = false;
          state_.preview_diagnostic = snap_out->diagnostic.empty()
                                          ? "preview_resolve_failed"
                                          : snap_out->diagnostic;
          EmitState();
          SchedulePreviewDispatch();
          return;
        }

        state_.resolved_scheme_id = snap_out->resolved_scheme_id;
        state_.dark_fallback_to_light = snap_out->dark_fallback_to_light;
        state_.has_active_skin = !snap_out->active_skin_id.empty();
        state_.active_skin_id = snap_out->active_skin_id;
        state_.schema_override_applied = snap_out->schema_override_applied;
        state_.skin_fallback_warning =
            snap_out->active_skin_requested && !snap_out->active_skin_resolved;

        if (EnsurePreviewRenderer()) {
          const UINT dpi =
              (state_.preview_dpi >= 48 && state_.preview_dpi <= 960)
                  ? state_.preview_dpi
                  : 96;
          RECT work_area{0, 0, 1920, 1080};
          if (callbacks_.get_work_area)
            work_area = callbacks_.get_work_area();
          weasel::PreviewResult pr = RenderAppearancePreview(
              *preview_renderer_, *snap_out, dpi, work_area,
              /*include_pixels=*/true,
              callbacks_.preview_asset_provider_for_test,
              /*include_png=*/false);
          if (pr.ok) {
            state_.latest_preview_result = std::move(pr);
            state_.preview_has_image = true;
            state_.preview_diagnostic.clear();
            state_.skin_fallback_warning =
                snap_out->active_skin_requested &&
                !state_.latest_preview_result.skin_applied;
            ++state_.preview_generation;
            ++rendered_frame_count_;
          } else {
            state_.preview_has_image = false;
            state_.preview_diagnostic = pr.diagnostic.empty()
                                            ? "preview_render_failed"
                                            : pr.diagnostic;
          }
        } else {
          state_.preview_has_image = false;
          state_.preview_diagnostic.clear();
        }

        EmitState();
        SchedulePreviewDispatch();
      },
      /*exclusive=*/false);

  if (submitted != SettingsSubmitResult::kAccepted) {
    preview_worker_in_flight_ = false;
    state_.preview_loading = false;
    pending_preview_req_ = std::move(req);
  }
}

void AppearanceSettingsController::DiscardDraft() {
  if (state_.busy)
    return;
  ReleaseCoordinatorDraft();
  overrides_.clear();
  state_.field_errors.clear();
  ++draft_revision_;
  state_.draft_revision = draft_revision_;
  state_.post_publish_conflict = false;
  state_.conflict_reload_required = false;
  state_.reload_pending = false;
  state_.reload_failed = false;
  RecomputeEffectiveValues();
  SyncDirtyFlag();
  SyncLockFlags();
  SetStatus("ok", "discarded", "", true);
  EmitState();
  RequestPreviewRefresh();
}

bool AppearanceSettingsController::Apply() {
  if (!state_.loaded || !HasDirtyDraft() || !callbacks_.worker ||
      !callbacks_.rime) {
    return false;
  }
  if (!CanEditTarget())
    return false;
  if (callbacks_.is_external_busy && callbacks_.is_external_busy()) {
    SetStatus("warn", "busy", "", false);
    EmitState();
    return false;
  }
  if (CheckUserDirDrift()) {
    SetStatus("error", "user_dir_changed", "user_dir_changed", false);
    EmitState();
    return false;
  }

  const AppearanceValidationResult val = ValidateAppearanceDraft(
      state_.snapshot.values, overrides_,
      state_.snapshot.schemes.empty() ? nullptr : &state_.snapshot.schemes);
  if (!val.ok) {
    if (!val.item.empty()) {
      state_.field_errors[val.item] = val.diagnostic;
    }
    SetStatus("warn", "validation_failed", val.diagnostic, false);
    EmitState();
    return false;
  }

  if (callbacks_.coordinator && !last_revision_.empty()) {
    if (!callbacks_.coordinator->ValidateRevision(WeaselConfigTarget(),
                                                  last_revision_)) {
      ReleaseCoordinatorDraft();
      last_revision_.clear();
      state_.conflict_reload_required = true;
      SetStatus("warn", "conflict_reload_required", "stale_revision", false);
      EmitState();
      return false;
    }
  }

  CancelQueuedPreviews();

  AppearanceApplyRequest req;
  req.user_dir = callbacks_.bound_user_dir.path;
  req.shared_dir = callbacks_.shared_dir;
  req.expected_custom_snapshot = state_.snapshot.weasel_custom_snapshot;
  req.expected_custom_sha256 = state_.snapshot.weasel_custom_sha256;
  req.overrides = overrides_;

  const uint64_t submitted_rev = draft_revision_;
  auto apply_out = std::make_shared<AppearanceApplyResult>();
  auto refreshed_snap = std::make_shared<StyleSettingsSnapshot>();
  auto alive = alive_;
  SettingsRime* rime = callbacks_.rime;

  EmitBusy(true, "appearance_apply");
  SetStatus("busy", "applying", "", true);
  EmitState();

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSettingsDeploy,
      [rime, req, apply_out, refreshed_snap]() {
        *apply_out = rime->ApplyAppearance(req);
        if (apply_out->Succeeded() &&
            apply_out->final_snapshot_matches_published) {
          *refreshed_snap = rime->ReadAppearanceSettings();
        }
      },
      [this, alive, submitted_rev, apply_out, refreshed_snap](bool /*ok*/) {
        if (!alive || !alive->load())
          return;
        EmitBusy(false, "appearance_apply");

        const ConfigTarget target = WeaselConfigTarget();
        if (apply_out->recovery_required) {
          if (callbacks_.coordinator) {
            callbacks_.coordinator->MarkRecoveryRequired(
                target, apply_out->backup_file.wstring());
          }
          SyncLockFlags();
          SetStatus("recovery", "recovery_required", apply_out->diagnostic,
                    false);
          EmitState();
          return;
        }

        if (apply_out->code == ConfigTransactionCode::kConflict) {
          active_draft_token_.clear();
          last_revision_.clear();
          if (callbacks_.coordinator) {
            callbacks_.coordinator->InvalidateTarget(target);
          }
          state_.conflict_reload_required = true;
          SyncLockFlags();
          SetStatus("warn", "conflict", apply_out->diagnostic, false);
          EmitState();
          return;
        }

        if (apply_out->Succeeded() &&
            !apply_out->final_snapshot_matches_published) {
          active_draft_token_.clear();
          last_revision_.clear();
          if (callbacks_.coordinator) {
            callbacks_.coordinator->InvalidateTarget(target);
          }
          state_.post_publish_conflict = true;
          state_.conflict_reload_required = true;
          state_.reload_pending = apply_out->reload_pending;
          state_.reload_failed = apply_out->reload_failed;
          SyncLockFlags();
          SetStatus("warn", "post_publish_conflict", apply_out->diagnostic,
                    false);
          EmitState();
          return;
        }

        if (!apply_out->Succeeded()) {
          SyncLockFlags();
          SetStatus("error", ConfigCodeToStatusCode(apply_out->code),
                    apply_out->diagnostic, false);
          EmitState();
          return;
        }

        // Verified success!
        state_.post_publish_conflict = false;
        state_.conflict_reload_required = false;
        state_.reload_pending = apply_out->reload_pending;
        state_.reload_failed = apply_out->reload_failed;

        if (refreshed_snap->ok) {
          state_.snapshot = *refreshed_snap;
          state_.unsupported_yaml = refreshed_snap->unsupported_yaml;
          state_.has_active_skin = refreshed_snap->has_active_skin;
          state_.active_skin_id = refreshed_snap->active_skin_id;
          state_.schema_override_applied =
              refreshed_snap->schema_override.has_override;
          state_.schema_override_schema_name =
              refreshed_snap->schema_override.schema_name;
          if (callbacks_.coordinator) {
            DocumentRevision doc_rev;
            if (callbacks_.coordinator->IssueRevision(
                    target, refreshed_snap->weasel_custom_snapshot,
                    refreshed_snap->weasel_custom_sha256,
                    refreshed_snap->dependency_fingerprint, &doc_rev)) {
              last_revision_ = doc_rev.token;
            }
          }
          RebuildFilteredSchemes();
        } else {
          state_.snapshot.weasel_custom_snapshot = apply_out->final_snapshot;
          state_.snapshot.weasel_custom_sha256 = apply_out->final_sha256;
          if (callbacks_.coordinator) {
            DocumentRevision doc_rev;
            if (callbacks_.coordinator->IssueRevision(
                    target, apply_out->final_snapshot, apply_out->final_sha256,
                    state_.snapshot.dependency_fingerprint, &doc_rev)) {
              last_revision_ = doc_rev.token;
            }
          }
        }

        if (submitted_rev == draft_revision_) {
          ReleaseCoordinatorDraft();
          overrides_.clear();
          state_.field_errors.clear();
          SyncDirtyFlag();
          RecomputeEffectiveValues();
        }

        SyncLockFlags();
        const std::string level =
            apply_out->reload_failed
                ? "error"
                : (apply_out->reload_pending ? "warn" : "ok");
        SetStatus(level, ConfigCodeToStatusCode(apply_out->code),
                  apply_out->diagnostic, !apply_out->reload_failed);
        EmitState();

        if (callbacks_.on_appearance_committed) {
          callbacks_.on_appearance_committed();
        }
        RequestPreviewRefresh();
      },
      /*exclusive=*/true);

  if (submitted != SettingsSubmitResult::kAccepted) {
    EmitBusy(false, "appearance_apply");
    SetStatus("warn", "busy", "", false);
    EmitState();
    return false;
  }
  return true;
}

}  // namespace hare
