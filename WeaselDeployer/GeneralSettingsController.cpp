// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "GeneralSettingsController.h"

#include <algorithm>
#include <utility>

namespace hare {

namespace {

constexpr const char* kGeneralOwner = "general";
constexpr const char* kAdvancedOwner = "advanced";

bool HasEffectiveDescriptorChange(const SettingDescriptor& desc,
                                  const std::string& normalized_value) {
  return desc.value != normalized_value ||
         desc.override_state != DescriptorOverrideState::kExplicit;
}

bool PathsDifferOrdinal(const std::filesystem::path& a,
                        const std::filesystem::path& b) {
  return !PathsEqualOrdinal(a, b);
}

bool HasUtf8Bom(std::string_view s) {
  return s.size() >= 3u && static_cast<unsigned char>(s[0]) == 0xEFu &&
         static_cast<unsigned char>(s[1]) == 0xBBu &&
         static_cast<unsigned char>(s[2]) == 0xBFu;
}

std::string DetectEolKind(std::string_view s) {
  bool saw_crlf = false;
  bool saw_lf = false;
  bool saw_cr = false;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\r') {
      if (i + 1u < s.size() && s[i + 1u] == '\n') {
        saw_crlf = true;
        ++i;
      } else {
        saw_cr = true;
      }
    } else if (s[i] == '\n') {
      saw_lf = true;
    }
  }
  const int kinds = (saw_crlf ? 1 : 0) + (saw_lf ? 1 : 0) + (saw_cr ? 1 : 0);
  if (kinds > 1 || saw_cr)
    return "mixed";
  if (saw_lf)
    return "\n";
  return "\r\n";
}

std::string NormalizeEolToCrlf(std::string_view s) {
  std::string out;
  out.reserve(s.size() + s.size() / 16u + 4u);
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\r') {
      if (i + 1u < s.size() && s[i + 1u] == '\n') {
        ++i;
      }
      out += "\r\n";
    } else if (s[i] == '\n') {
      out += "\r\n";
    } else {
      out.push_back(s[i]);
    }
  }
  return out;
}

bool ContainsManagedRegion(std::string_view bytes) {
  return bytes.find("hare_stage9") != std::string_view::npos ||
         bytes.find("hare_symbols") != std::string_view::npos ||
         bytes.find("hare_shortcuts") != std::string_view::npos;
}

bool IsTargetSnapshotTrusted(const weasel::FileHashSnapshot& fs,
                             const std::string& sha) {
  if (fs.state == weasel::FileHashState::kReadError)
    return false;
  if (fs.state == weasel::FileHashState::kPresent && sha.empty())
    return false;
  return true;
}

}  // namespace

GeneralNavTarget ResolveDescriptorNavigation(const SettingDescriptor& desc) {
  GeneralNavTarget nav;
  nav.focus_item = desc.focus_item;
  if (desc.target.kind == ConfigTargetKind::kSchema &&
      !desc.target.schema_id.empty()) {
    nav.target_schema_id = desc.target.schema_id;
  }
  if (desc.owner == "cloud") {
    nav.section = static_cast<int>(SettingsSection::kCloudSync);
    nav.subview = static_cast<int>(SettingsSubview::kNone);
    return nav;
  }
  if (desc.owner == "appearance") {
    nav.section = static_cast<int>(SettingsSection::kAppearance);
    if (desc.focus_subtab == "skin") {
      nav.subview = static_cast<int>(SettingsSubview::kAppearanceSkinsCatalog);
    } else {
      nav.subview = static_cast<int>(SettingsSubview::kNone);
    }
    return nav;
  }
  if (desc.owner == "schemas") {
    nav.section = static_cast<int>(SettingsSection::kSchemas);
    if (desc.focus_subtab == "dict") {
      nav.subview = static_cast<int>(SettingsSubview::kSchemasDictManagement);
    } else {
      nav.subview = static_cast<int>(SettingsSubview::kNone);
    }
    return nav;
  }
  if (desc.owner == "plugins") {
    nav.section = static_cast<int>(SettingsSection::kPlugins);
    nav.subview = static_cast<int>(SettingsSubview::kNone);
    return nav;
  }
  if (desc.owner == "shortcuts") {
    nav.section = static_cast<int>(SettingsSection::kShortcuts);
    nav.subview = static_cast<int>(SettingsSubview::kNone);
    return nav;
  }
  if (desc.owner == "import") {
    nav.section = static_cast<int>(SettingsSection::kImport);
    nav.subview = static_cast<int>(SettingsSubview::kNone);
    return nav;
  }
  nav.section = static_cast<int>(SettingsSection::kGeneral);
  if (desc.focus_subtab == "advanced") {
    nav.subview = static_cast<int>(SettingsSubview::kGeneralAdvanced);
  } else {
    nav.subview = static_cast<int>(SettingsSubview::kNone);
  }
  return nav;
}

GeneralSettingsController::GeneralSettingsController(
    GeneralControllerCallbacks callbacks)
    : callbacks_(std::move(callbacks)), alive_(std::make_shared<bool>(true)) {
  state_.adv_target = ConfigTarget{ConfigTargetKind::kWeasel, ""};
  state_.adv_filename = ConfigTargetFilename(state_.adv_target);
}

bool GeneralSettingsController::IsAnyBusy() const {
  return state_.busy || state_.loading || state_.adv_loading ||
         state_.adv_validating ||
         (callbacks_.is_external_busy && callbacks_.is_external_busy()) ||
         (callbacks_.worker && callbacks_.worker->IsBusy());
}

bool GeneralSettingsController::CheckLiveUserDirDrift(bool for_advanced) {
  if (!callbacks_.resolve_live_user_dir)
    return false;
  const UserDirectoryResolution live = callbacks_.resolve_live_user_dir();
  const bool drifted = !callbacks_.bound_user_dir.ok() || !live.ok() ||
                       PathsDifferOrdinal(live.path,
                                          callbacks_.bound_user_dir.path);
  if (drifted) {
    state_.drift_locked = true;
    state_.adv_drift_locked = true;
    if (for_advanced) {
      state_.adv_status_level = "error";
      state_.adv_status_code = "user_dir_changed";
    } else {
      state_.status_level = "error";
      state_.status_code = "user_dir_changed";
    }
    EmitState();
  }
  return drifted;
}

void GeneralSettingsController::NotifyDirtyChanged() {
  if (callbacks_.on_dirty_changed) {
    callbacks_.on_dirty_changed(HasDirtyDraft());
  }
}

void GeneralSettingsController::EmitState() {
  if (callbacks_.on_state_changed) {
    callbacks_.on_state_changed(state_);
  }
}

std::string GeneralSettingsController::GroupKeyToChineseLabel(
    const std::string& key) {
  if (key == "status")
    return "状态与提示";
  if (key == "behavior")
    return "行为与热键";
  if (key == "render")
    return "渲染与交互";
  if (key == "schema")
    return "方案扩展";
  if (key == "appearance")
    return "外观与皮肤";
  if (key == "schemas_plugins")
    return "方案与插件";
  return "";
}

void GeneralSettingsController::RebuildFilteredIndices() {
  state_.filtered_indices.clear();
  const std::string group_label = GroupKeyToChineseLabel(state_.active_group);
  const auto hits = SearchSettingDescriptors(state_.catalog, state_.search_query,
                                             group_label);
  state_.filtered_indices.reserve(hits.size());
  const SettingDescriptor* base = state_.catalog.data();
  for (const auto& h : hits) {
    if (h.descriptor >= base &&
        h.descriptor < base + state_.catalog.size()) {
      state_.filtered_indices.push_back(
          static_cast<size_t>(h.descriptor - base));
    }
  }
}

const SettingDescriptor* GeneralSettingsController::FindDescriptor(
    const std::string& item_id) const {
  for (const auto& d : state_.catalog) {
    if (d.id == item_id)
      return &d;
  }
  return nullptr;
}

size_t GeneralSettingsController::CountLines(std::string_view text) {
  size_t lines = 1;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\r') {
      ++lines;
      if (i + 1 < text.size() && text[i + 1] == '\n')
        ++i;
    } else if (text[i] == '\n') {
      ++lines;
    }
  }
  return lines;
}

bool GeneralSettingsController::IsWhitespaceOnly(std::string_view text) {
  size_t i = 0;
  if (text.size() >= 3 &&
      static_cast<unsigned char>(text[0]) == 0xEF &&
      static_cast<unsigned char>(text[1]) == 0xBB &&
      static_cast<unsigned char>(text[2]) == 0xBF) {
    i = 3;
  }
  for (; i < text.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
      return false;
  }
  return true;
}

void GeneralSettingsController::UpdateGeneralLockFlags() {
  state_.target_recovery_backups.clear();
  state_.recovery_locked = false;
  state_.recovery_target.reset();
  state_.recovery_backup_path.clear();

  if (callbacks_.coordinator) {
    auto check_target = [&](const ConfigTarget& t) {
      std::wstring bak;
      if (callbacks_.coordinator->IsRecoveryRequired(t, &bak)) {
        state_.target_recovery_backups[t] = bak;
      }
    };
    check_target(ConfigTarget{ConfigTargetKind::kDefault, ""});
    check_target(ConfigTarget{ConfigTargetKind::kWeasel, ""});
    if (!state_.schema_id.empty()) {
      check_target(ConfigTarget{ConfigTargetKind::kSchema, state_.schema_id});
    }
  }

  if (state_.has_general_draft_target) {
    const auto it =
        state_.target_recovery_backups.find(state_.general_draft_target);
    if (it != state_.target_recovery_backups.end()) {
      state_.recovery_locked = true;
      state_.recovery_target = it->first;
      state_.recovery_backup_path = it->second;
    }
  } else if (!state_.target_recovery_backups.empty()) {
    const auto it = state_.target_recovery_backups.begin();
    state_.recovery_locked = true;
    state_.recovery_target = it->first;
    state_.recovery_backup_path = it->second;
  }

  if (callbacks_.coordinator && state_.has_general_draft_target) {
    std::string owner;
    const bool ext_locked = callbacks_.coordinator->IsTargetLockedByOtherWorkspace(
        state_.general_draft_target, kGeneralOwner, &owner);
    if (ext_locked) {
      state_.conflict_locked = true;
      state_.conflict_owner = owner;
      state_.conflict_target_filename =
          ConfigTargetFilename(state_.general_draft_target);
    } else if (state_.conflict_owner != kGeneralOwner) {
      state_.conflict_locked = false;
      state_.conflict_owner.clear();
      state_.conflict_target_filename.clear();
    }
  } else if (state_.conflict_owner != kGeneralOwner) {
    state_.conflict_locked = false;
    state_.conflict_owner.clear();
    state_.conflict_target_filename.clear();
  }
}

void GeneralSettingsController::UpdateAdvancedLockFlags() {
  state_.adv_recovery_locked = false;
  state_.adv_recovery_backup_path.clear();
  state_.adv_conflict_locked = false;
  state_.adv_conflict_owner.clear();

  if (callbacks_.coordinator) {
    std::wstring bak;
    if (callbacks_.coordinator->IsRecoveryRequired(state_.adv_target, &bak)) {
      state_.adv_recovery_locked = true;
      state_.adv_recovery_backup_path = bak;
    }
    std::string owner;
    if (callbacks_.coordinator->IsTargetLockedByOtherWorkspace(
            state_.adv_target, kAdvancedOwner, &owner)) {
      state_.adv_conflict_locked = true;
      state_.adv_conflict_owner = owner;
    }
  }

  state_.adv_editable =
      state_.adv_loaded && state_.adv_doc_editable && !state_.adv_loading &&
      !state_.adv_oversized_readonly && !state_.adv_recovery_locked &&
      !state_.adv_conflict_locked && !state_.adv_drift_locked &&
      !state_.adv_conflict_reload_required;
}

void GeneralSettingsController::RefreshLockFlags() {
  UpdateGeneralLockFlags();
  UpdateAdvancedLockFlags();
  EmitState();
}

void GeneralSettingsController::ReleaseGeneralDraftLock() {
  if (!general_draft_token_.empty() && callbacks_.coordinator) {
    callbacks_.coordinator->DiscardDraft(general_draft_token_);
  }
  general_draft_token_.clear();
  general_draft_revision_.clear();
  state_.has_general_draft_target = false;
  state_.general_draft_target = ConfigTarget{};
}

bool GeneralSettingsController::EnsureGeneralDraftLock(
    const ConfigTarget& target) {
  const ConfigTarget canon = CanonicalizeConfigTarget(target);
  if (state_.has_general_draft_target &&
      !(state_.general_draft_target == canon) &&
      (!state_.general_overrides.empty() || !state_.general_removals.empty())) {
    state_.conflict_locked = true;
    state_.conflict_owner = kGeneralOwner;
    state_.conflict_target_filename =
        ConfigTargetFilename(state_.general_draft_target);
    state_.status_level = "warn";
    state_.status_code = "general_single_target_lock";
    ++state_.sync_generation;
    EmitState();
    return false;
  }

  if (!callbacks_.coordinator) {
    state_.has_general_draft_target = true;
    state_.general_draft_target = canon;
    return true;
  }

  std::wstring rec_bak;
  if (callbacks_.coordinator->IsRecoveryRequired(canon, &rec_bak)) {
    state_.recovery_locked = true;
    state_.recovery_target = canon;
    state_.recovery_backup_path = rec_bak;
    state_.status_level = "recovery";
    state_.status_code = "recovery_required";
    ++state_.sync_generation;
    EmitState();
    return false;
  }

  if (!general_draft_token_.empty() && state_.general_draft_target == canon &&
      callbacks_.coordinator->FindDraft(general_draft_token_).has_value()) {
    return true;
  }

  const auto rev_it = target_revisions_.find(canon);
  if (rev_it == target_revisions_.end() || rev_it->second.empty()) {
    state_.conflict_reload_required = true;
    state_.status_level = "warn";
    state_.status_code = "stale_revision";
    ++state_.sync_generation;
    EmitState();
    return false;
  }

  std::string draft_tok;
  std::string conflict_ws;
  if (!callbacks_.coordinator->BeginDraft(kGeneralOwner, canon, rev_it->second,
                                          &draft_tok, &conflict_ws)) {
    state_.conflict_locked = !conflict_ws.empty();
    state_.conflict_owner = conflict_ws;
    state_.conflict_target_filename = ConfigTargetFilename(canon);
    state_.status_level = "warn";
    state_.status_code = conflict_ws.empty() ? "conflict" : "draft_conflict";
    ++state_.sync_generation;
    EmitState();
    return false;
  }

  general_draft_token_ = std::move(draft_tok);
  general_draft_revision_ = rev_it->second;
  state_.has_general_draft_target = true;
  state_.general_draft_target = canon;
  state_.conflict_locked = false;
  state_.conflict_owner.clear();
  state_.conflict_target_filename.clear();
  return true;
}

void GeneralSettingsController::ReleaseAdvancedDraftLock() {
  if (!adv_draft_token_.empty() && callbacks_.coordinator) {
    callbacks_.coordinator->DiscardDraft(adv_draft_token_);
  }
  adv_draft_token_.clear();
}

bool GeneralSettingsController::EnsureAdvancedDraftLock() {
  if (!callbacks_.coordinator)
    return true;
  std::wstring bak;
  if (callbacks_.coordinator->IsRecoveryRequired(state_.adv_target, &bak)) {
    state_.adv_recovery_locked = true;
    state_.adv_recovery_backup_path = bak;
    state_.adv_editable = false;
    state_.adv_status_level = "recovery";
    state_.adv_status_code = "recovery_required";
    EmitState();
    return false;
  }
  if (!adv_draft_token_.empty() &&
      callbacks_.coordinator->FindDraft(adv_draft_token_).has_value()) {
    return true;
  }
  if (adv_doc_revision_.empty()) {
    state_.adv_conflict_reload_required = true;
    state_.adv_status_level = "warn";
    state_.adv_status_code = "stale_revision";
    EmitState();
    return false;
  }
  std::string draft_tok;
  std::string conflict_ws;
  if (!callbacks_.coordinator->BeginDraft(kAdvancedOwner, state_.adv_target,
                                          adv_doc_revision_, &draft_tok,
                                          &conflict_ws)) {
    state_.adv_conflict_locked = !conflict_ws.empty();
    state_.adv_conflict_owner = conflict_ws;
    state_.adv_editable = false;
    state_.adv_status_level = "warn";
    state_.adv_status_code =
        conflict_ws.empty() ? "conflict" : "draft_conflict";
    EmitState();
    return false;
  }
  adv_draft_token_ = std::move(draft_tok);
  state_.adv_conflict_locked = false;
  state_.adv_conflict_owner.clear();
  return true;
}

bool GeneralSettingsController::EnsureLoaded() {
  if (state_.loaded || state_.loading)
    return true;
  return Refresh(/*reconcile_recovery=*/false, std::nullopt);
}

bool GeneralSettingsController::Refresh(
    bool reconcile_recovery,
    std::optional<ConfigTarget> reconcile_target) {
  if (IsAnyBusy() || !callbacks_.worker || !callbacks_.rime) {
    if (!reconcile_recovery && state_.loaded)
      return false;
    state_.status_level = "error";
    state_.status_code = "busy";
    EmitState();
    return false;
  }
  if (CheckLiveUserDirDrift(false))
    return false;

  std::string schema_id;
  if (state_.general_dirty || (state_.adv_dirty && !state_.schema_id.empty())) {
    schema_id = state_.schema_id;
  } else if (callbacks_.coordinator &&
             !callbacks_.coordinator->SelectedSchemaId().empty()) {
    schema_id = callbacks_.coordinator->SelectedSchemaId();
  }

  state_.loading = true;
  state_.status_level = "busy";
  state_.status_code = "loading";
  EmitState();

  auto snap = std::make_shared<DescriptorCatalogSnapshot>();
  SettingsRime* rime = callbacks_.rime;
  std::weak_ptr<bool> weak_alive = alive_;
  const std::optional<ConfigTarget> canon_rec_target =
      reconcile_target.has_value()
          ? std::optional<ConfigTarget>(
                CanonicalizeConfigTarget(*reconcile_target))
          : std::nullopt;

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kRimeRead,
      [rime, schema_id, snap]() {
        *snap = rime->ReadDescriptors(schema_id);
      },
      [this, weak_alive, reconcile_recovery, canon_rec_target,
       snap](bool work_ok) {
        if (weak_alive.expired())
          return;
        state_.loading = false;
        if (!work_ok || !snap->ok) {
          // NEVER call ClearRecoveryRequired before verified reload succeeds!
          state_.status_level = "error";
          state_.status_code =
              snap->code.empty() ? "read_failed" : snap->code;
          state_.status_diagnostic = snap->diagnostic;
          UpdateGeneralLockFlags();
          EmitState();
          return;
        }

        const ConfigTarget t_def{ConfigTargetKind::kDefault, ""};
        const ConfigTarget t_wsl{ConfigTargetKind::kWeasel, ""};
        const bool def_trusted = IsTargetSnapshotTrusted(
            snap->default_custom_snapshot, snap->default_custom_sha256);
        const bool wsl_trusted = IsTargetSnapshotTrusted(
            snap->weasel_custom_snapshot, snap->weasel_custom_sha256);
        const bool schema_trusted =
            !snap->schema_id.empty() &&
            IsTargetSnapshotTrusted(snap->schema_custom_snapshot,
                                    snap->schema_custom_sha256);

        const bool clearing_dirty =
            reconcile_recovery && state_.general_dirty &&
            canon_rec_target.has_value() &&
            state_.general_draft_target == *canon_rec_target;
        const bool preserve_draft =
            state_.general_dirty && !clearing_dirty &&
            !state_.conflict_reload_required &&
            (state_.general_draft_target.kind != ConfigTargetKind::kSchema ||
             CanonicalizeConfigTargetSchemaId(snap->schema_id) ==
                 CanonicalizeConfigTargetSchemaId(
                     state_.general_draft_target.schema_id));

        std::map<ConfigTarget, std::string> next_revs;
        if (callbacks_.coordinator) {
          auto issue_or_keep = [&](const ConfigTarget& t,
                                   const weasel::FileHashSnapshot& fs,
                                   const std::string& sha,
                                   bool trusted) -> bool {
            if (!trusted)
              return false;
            if (preserve_draft && state_.has_general_draft_target &&
                state_.general_draft_target == t &&
                !general_draft_revision_.empty()) {
              next_revs[t] = general_draft_revision_;
              return true;
            }
            DocumentRevision rev;
            if (!callbacks_.coordinator->IssueRevision(t, fs, sha, 1, &rev))
              return false;
            next_revs[t] = rev.token;
            return true;
          };
          issue_or_keep(t_def, snap->default_custom_snapshot,
                        snap->default_custom_sha256, def_trusted);
          issue_or_keep(t_wsl, snap->weasel_custom_snapshot,
                        snap->weasel_custom_sha256, wsl_trusted);
          if (!snap->schema_id.empty()) {
            issue_or_keep(ConfigTarget{ConfigTargetKind::kSchema,
                                       snap->schema_id},
                          snap->schema_custom_snapshot,
                          snap->schema_custom_sha256, schema_trusted);
          }
          target_revisions_ = next_revs;
        }

        // R-P1-3: NEVER bulk-clear recovery locks! Only clear the single
        // explicitly requested target when THAT target passed per-target read
        // verification AND received a valid coordinator revision.
        bool rec_target_cleared = false;
        if (reconcile_recovery && canon_rec_target.has_value() &&
            callbacks_.coordinator) {
          bool target_trusted = false;
          if (canon_rec_target->kind == ConfigTargetKind::kDefault) {
            target_trusted = def_trusted;
          } else if (canon_rec_target->kind == ConfigTargetKind::kWeasel) {
            target_trusted = wsl_trusted;
          } else if (canon_rec_target->kind == ConfigTargetKind::kSchema &&
                     !snap->schema_id.empty() &&
                     CanonicalizeConfigTargetSchemaId(
                         canon_rec_target->schema_id) ==
                         CanonicalizeConfigTargetSchemaId(snap->schema_id)) {
            target_trusted = schema_trusted;
          }
          if (target_trusted && next_revs.count(*canon_rec_target) > 0) {
            callbacks_.coordinator->ClearRecoveryRequired(*canon_rec_target);
            rec_target_cleared = true;
          }
        }

        const bool should_clear_draft =
            !preserve_draft &&
            (!reconcile_recovery || !canon_rec_target.has_value() ||
             rec_target_cleared ||
             !(state_.general_draft_target == *canon_rec_target));
        if (should_clear_draft) {
          const bool was_dirty = HasDirtyDraft();
          ReleaseGeneralDraftLock();
          state_.general_overrides.clear();
          state_.general_removals.clear();
          state_.field_errors.clear();
          state_.general_dirty = false;
          state_.conflict_reload_required = false;
          state_.post_publish_conflict = false;
          state_.conflict_locked = false;
          state_.conflict_owner.clear();
          state_.conflict_target_filename.clear();
          if (was_dirty != HasDirtyDraft())
            NotifyDirtyChanged();
        }

        state_.loaded = true;
        state_.schema_id = snap->schema_id;
        state_.schema_name = snap->schema_name;
        state_.contributed_invalid = snap->contributed_invalid;
        state_.contributed_diagnostic = snap->contributed_diagnostic;
        state_.contributed_source_path = snap->contributed_source_path;
        state_.catalog = snap->descriptors;
        // Defense-in-depth: mark descriptors targeting unreadable files read-only.
        for (auto& d : state_.catalog) {
          if (d.type == DescriptorValueType::kAction ||
              d.type == DescriptorValueType::kSwitch ||
              d.type == DescriptorValueType::kPlugin) {
            continue;
          }
          const bool dt_trusted =
              (d.target.kind == ConfigTargetKind::kDefault)
                  ? def_trusted
                  : (d.target.kind == ConfigTargetKind::kWeasel
                         ? wsl_trusted
                         : schema_trusted);
          if (!dt_trusted) {
            d.writable = false;
            d.override_state = DescriptorOverrideState::kUnsupported;
            d.readonly_reason = "目标文件读取失败，已锁定为只读";
          }
        }
        state_.reload_pending = false;
        state_.reload_failed = false;
        if (!def_trusted || !wsl_trusted ||
            (!snap->schema_id.empty() && !schema_trusted)) {
          state_.status_level = "warn";
          state_.status_code = "read_failed";
        } else {
          state_.status_level.clear();
          state_.status_code.clear();
          state_.status_diagnostic.clear();
        }
        ++state_.sync_generation;
        RebuildFilteredIndices();
        UpdateGeneralLockFlags();
        EmitState();
      },
      /*exclusive=*/false);

  if (submitted != SettingsSubmitResult::kAccepted) {
    state_.loading = false;
    state_.status_level = "error";
    state_.status_code =
        submitted == SettingsSubmitResult::kBusy ? "busy" : "read_failed";
    EmitState();
    return false;
  }
  return true;
}

void GeneralSettingsController::SetSearchQuery(const std::string& query_utf8) {
  std::string trimmed = query_utf8;
  if (trimmed.size() > 256u)
    trimmed.resize(256u);
  if (state_.search_query == trimmed)
    return;
  state_.search_query = std::move(trimmed);
  RebuildFilteredIndices();
  EmitState();
}

void GeneralSettingsController::SetGroupFilter(const std::string& group_key) {
  static const std::set<std::string> kValidGroups = {
      "all", "status", "behavior", "render", "schema", "appearance",
      "schemas_plugins"};
  const std::string next = kValidGroups.count(group_key) ? group_key : "all";
  if (state_.active_group == next)
    return;
  state_.active_group = next;
  RebuildFilteredIndices();
  EmitState();
}

bool GeneralSettingsController::SetDescriptorValue(
    const std::string& item_id,
    const std::string& raw_value) {
  if (!state_.loaded || IsAnyBusy() || state_.drift_locked ||
      state_.conflict_reload_required) {
    ++state_.sync_generation;
    EmitState();
    return false;
  }
  const SettingDescriptor* desc = FindDescriptor(item_id);
  if (!desc || !desc->writable || desc->type == DescriptorValueType::kAction ||
      desc->type == DescriptorValueType::kSwitch ||
      desc->type == DescriptorValueType::kPlugin) {
    ++state_.sync_generation;
    EmitState();
    return false;
  }

  if (!EnsureGeneralDraftLock(desc->target)) {
    return false;
  }

  const bool was_dirty = HasDirtyDraft();
  const auto vres = ValidateDescriptorValue(*desc, raw_value);
  if (!vres.ok) {
    state_.field_errors[item_id] = vres.diagnostic;
    state_.general_overrides[item_id] = raw_value;
    state_.general_removals.erase(item_id);
    if (callbacks_.coordinator && !general_draft_token_.empty()) {
      callbacks_.coordinator->MarkDraftDirty(general_draft_token_, true);
    }
    state_.general_dirty = true;
    ++general_draft_rev_num_;
    state_.status_level = "error";
    state_.status_code = "validation_failed";
    state_.status_diagnostic = vres.diagnostic;
    EmitState();
    if (was_dirty != HasDirtyDraft())
      NotifyDirtyChanged();
    return false;
  }

  state_.field_errors.erase(item_id);
  state_.general_removals.erase(item_id);
  if (HasEffectiveDescriptorChange(*desc, vres.normalized_value)) {
    state_.general_overrides[item_id] = vres.normalized_value;
  } else {
    state_.general_overrides.erase(item_id);
  }

  const bool now_general_dirty =
      !state_.general_overrides.empty() || !state_.general_removals.empty();
  state_.general_dirty = now_general_dirty;
  ++general_draft_rev_num_;

  if (now_general_dirty) {
    if (callbacks_.coordinator && !general_draft_token_.empty()) {
      if (!callbacks_.coordinator->MarkDraftDirty(general_draft_token_, true)) {
        state_.conflict_reload_required = true;
        state_.status_level = "warn";
        state_.status_code = "stale_revision";
        EmitState();
        return false;
      }
    }
  } else {
    ReleaseGeneralDraftLock();
    state_.conflict_locked = false;
    state_.conflict_owner.clear();
    state_.conflict_target_filename.clear();
  }

  if (state_.field_errors.empty() && state_.status_level == "error" &&
      state_.status_code == "validation_failed") {
    state_.status_level.clear();
    state_.status_code.clear();
    state_.status_diagnostic.clear();
  } else if (state_.status_code == "general_single_target_lock") {
    state_.status_level.clear();
    state_.status_code.clear();
  }
  state_.reload_pending = false;
  state_.reload_failed = false;
  EmitState();
  if (was_dirty != HasDirtyDraft())
    NotifyDirtyChanged();
  return true;
}

bool GeneralSettingsController::ResetDescriptorToInherited(
    const std::string& item_id) {
  if (!state_.loaded || IsAnyBusy() || state_.drift_locked ||
      state_.conflict_reload_required) {
    return false;
  }
  const SettingDescriptor* desc = FindDescriptor(item_id);
  if (!desc || !desc->writable || desc->type == DescriptorValueType::kAction ||
      desc->type == DescriptorValueType::kSwitch ||
      desc->type == DescriptorValueType::kPlugin) {
    return false;
  }
  if (!EnsureGeneralDraftLock(desc->target))
    return false;

  const bool was_dirty = HasDirtyDraft();
  state_.field_errors.erase(item_id);
  state_.general_overrides.erase(item_id);
  if (desc->override_state == DescriptorOverrideState::kExplicit) {
    state_.general_removals.insert(item_id);
  } else {
    state_.general_removals.erase(item_id);
  }

  const bool now_dirty =
      !state_.general_overrides.empty() || !state_.general_removals.empty();
  state_.general_dirty = now_dirty;
  ++general_draft_rev_num_;
  if (now_dirty) {
    if (callbacks_.coordinator && !general_draft_token_.empty()) {
      callbacks_.coordinator->MarkDraftDirty(general_draft_token_, true);
    }
  } else {
    ReleaseGeneralDraftLock();
  }
  ++state_.sync_generation;
  EmitState();
  if (was_dirty != HasDirtyDraft())
    NotifyDirtyChanged();
  return true;
}

void GeneralSettingsController::DiscardGeneralDraft() {
  const bool was_dirty = HasDirtyDraft();
  ReleaseGeneralDraftLock();
  state_.general_overrides.clear();
  state_.general_removals.clear();
  state_.field_errors.clear();
  state_.general_dirty = false;
  state_.conflict_locked = false;
  state_.conflict_owner.clear();
  state_.conflict_target_filename.clear();
  if (state_.conflict_reload_required || state_.post_publish_conflict) {
    state_.conflict_reload_required = false;
    state_.post_publish_conflict = false;
    deferred_refresh_general_ = true;
  }
  state_.status_level.clear();
  state_.status_code.clear();
  state_.status_diagnostic.clear();
  ++state_.sync_generation;
  UpdateGeneralLockFlags();
  EmitState();
  if (was_dirty != HasDirtyDraft())
    NotifyDirtyChanged();
}

bool GeneralSettingsController::ApplyGeneral() {
  if (!state_.general_dirty || !state_.has_general_draft_target ||
      IsAnyBusy() || !callbacks_.worker || !callbacks_.rime) {
    return false;
  }
  if (CheckLiveUserDirDrift(false))
    return false;
  if (!state_.field_errors.empty()) {
    state_.status_level = "error";
    state_.status_code = "validation_failed";
    state_.status_diagnostic = state_.field_errors.begin()->second;
    EmitState();
    return false;
  }
  if (state_.conflict_reload_required || state_.recovery_locked) {
    state_.status_level = state_.recovery_locked ? "recovery" : "warn";
    state_.status_code =
        state_.recovery_locked ? "recovery_required" : "stale_revision";
    EmitState();
    return false;
  }

  const ConfigTarget target = state_.general_draft_target;
  std::wstring rec_bak;
  if (callbacks_.coordinator &&
      callbacks_.coordinator->IsRecoveryRequired(target, &rec_bak)) {
    state_.recovery_locked = true;
    state_.recovery_target = target;
    state_.recovery_backup_path = rec_bak;
    state_.status_level = "recovery";
    state_.status_code = "recovery_required";
    EmitState();
    return false;
  }

  DocumentRevision doc_rev;
  if (callbacks_.coordinator &&
      !callbacks_.coordinator->ValidateRevision(target, general_draft_revision_,
                                                &doc_rev)) {
    state_.conflict_reload_required = true;
    state_.status_level = "warn";
    state_.status_code = "stale_revision";
    EmitState();
    return false;
  }

  if (callbacks_.coordinator) {
    std::string lock_owner;
    if (callbacks_.coordinator->IsTargetLockedByOtherWorkspace(
            target, kGeneralOwner, &lock_owner)) {
      state_.conflict_locked = true;
      state_.conflict_owner = lock_owner;
      state_.conflict_target_filename = ConfigTargetFilename(target);
      state_.status_level = "warn";
      state_.status_code = "draft_conflict";
      EmitState();
      return false;
    }
  }

  GeneralApplyRequest req;
  req.user_dir = callbacks_.bound_user_dir.path;
  req.shared_dir = callbacks_.shared_dir;
  req.target = target;
  req.expected_snapshot = doc_rev.file_snapshot;
  req.expected_sha256 = doc_rev.sha256;
  req.overrides = state_.general_overrides;
  req.removals = state_.general_removals;

  const uint64_t submitted_rev = general_draft_rev_num_;
  const auto submitted_overrides = req.overrides;
  const auto submitted_removals = req.removals;

  state_.busy = true;
  state_.status_level = "busy";
  state_.status_code = "applying";
  if (callbacks_.on_busy_changed)
    callbacks_.on_busy_changed(true, "general");
  EmitState();

  auto res_box = std::make_shared<GeneralApplyResult>();
  SettingsRime* rime = callbacks_.rime;
  std::weak_ptr<bool> weak_alive = alive_;
  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSettingsDeploy,
      [rime, req, res_box]() { *res_box = rime->ApplyGeneral(req); },
      [this, weak_alive, target, submitted_rev, submitted_overrides,
       submitted_removals, res_box](bool work_ok) {
        if (weak_alive.expired())
          return;
        state_.busy = false;
        if (callbacks_.on_busy_changed)
          callbacks_.on_busy_changed(false, "");

        const bool was_dirty = HasDirtyDraft();
        if (!work_ok) {
          state_.status_level = "error";
          state_.status_code = "deploy_failed_rolled_back";
          EmitState();
          return;
        }

        const GeneralApplyResult& res = *res_box;
        const std::wstring bak_display =
            !res.backup_file.empty()
                ? res.backup_file.wstring()
                : (res.backup_dir.empty() ? L"" : res.backup_dir.wstring());
        state_.reload_pending = res.reload_pending;
        state_.reload_failed =
            res.reload_failed ||
            res.code == ConfigTransactionCode::kReloadFailed;

        if (res.recovery_required) {
          ReleaseGeneralDraftLock();
          target_revisions_.erase(target);
          if (callbacks_.coordinator) {
            callbacks_.coordinator->MarkRecoveryRequired(target, bak_display);
          }
          state_.recovery_locked = true;
          state_.recovery_target = target;
          state_.recovery_backup_path = bak_display;
          state_.status_level = "recovery";
          state_.status_code = "recovery_required";
          state_.status_diagnostic = res.diagnostic;
          UpdateGeneralLockFlags();
          EmitState();
          return;
        }

        if (res.Succeeded() && !res.final_snapshot_matches_published) {
          // Post-publish snapshot conflict: revoke invalidated token/revision,
          // keep in-memory edits & dirty flag intact!
          ReleaseGeneralDraftLock();
          target_revisions_.erase(target);
          if (callbacks_.coordinator) {
            callbacks_.coordinator->InvalidateTarget(target);
          }
          state_.post_publish_conflict = true;
          state_.conflict_reload_required = true;
          state_.status_level = "warn";
          state_.status_code = "post_publish_conflict";
          state_.status_diagnostic = res.diagnostic;
          EmitState();
          return;
        }

        if (res.Succeeded()) {
          if (submitted_rev == general_draft_rev_num_) {
            for (const auto& [id, val] : submitted_overrides) {
              for (auto& d : state_.catalog) {
                if (d.id == id) {
                  d.value = val;
                  d.override_state = DescriptorOverrideState::kExplicit;
                  break;
                }
              }
            }
            for (const auto& id : submitted_removals) {
              for (auto& d : state_.catalog) {
                if (d.id == id) {
                  d.override_state = DescriptorOverrideState::kInherited;
                  break;
                }
              }
            }
            ReleaseGeneralDraftLock();
            state_.general_overrides.clear();
            state_.general_removals.clear();
            state_.general_dirty = false;
            state_.conflict_reload_required = false;
            state_.post_publish_conflict = false;
          }
          if (callbacks_.coordinator) {
            callbacks_.coordinator->InvalidateTarget(target);
            DocumentRevision fresh;
            if (res.final_snapshot.state != weasel::FileHashState::kReadError &&
                callbacks_.coordinator->IssueRevision(
                    target, res.final_snapshot, res.final_sha256, 1, &fresh)) {
              target_revisions_[target] = fresh.token;
            }
          }
          state_.status_level =
              state_.reload_failed
                  ? "error"
                  : (state_.reload_pending ? "warn" : "ok");
          state_.status_code = ConfigTransactionCodeString(res.code);
          state_.status_diagnostic = res.diagnostic;
          if (!submitted_removals.empty()) {
            // Re-read inherited defaults from librime after removing patch keys.
            deferred_refresh_general_ = true;
          }
          if (callbacks_.on_config_committed) {
            callbacks_.on_config_committed(target);
          }
          ++state_.sync_generation;
          UpdateGeneralLockFlags();
          EmitState();
          if (was_dirty != HasDirtyDraft())
            NotifyDirtyChanged();
          return;
        }

        if (res.code == ConfigTransactionCode::kConflict) {
          if (res.diagnostic == "user_dir_changed") {
            state_.drift_locked = true;
            state_.adv_drift_locked = true;
          }
          ReleaseGeneralDraftLock();
          target_revisions_.erase(target);
          if (callbacks_.coordinator) {
            callbacks_.coordinator->InvalidateTarget(target);
          }
          state_.conflict_reload_required = true;
          state_.status_level = "warn";
          state_.status_code = res.diagnostic == "user_dir_changed"
                                   ? "user_dir_changed"
                                   : "conflict";
          state_.status_diagnostic = res.diagnostic;
          EmitState();
          return;
        }

        state_.status_level = "error";
        state_.status_code = ConfigTransactionCodeString(res.code);
        state_.status_diagnostic = res.diagnostic;
        EmitState();
      },
      /*exclusive=*/true);

  if (submitted != SettingsSubmitResult::kAccepted) {
    state_.busy = false;
    if (callbacks_.on_busy_changed)
      callbacks_.on_busy_changed(false, "");
    state_.status_level = "error";
    state_.status_code =
        submitted == SettingsSubmitResult::kBusy ? "busy" : "deploy_failed";
    EmitState();
    return false;
  }
  return true;
}

// --- Direct Bounded Advanced YAML Editor ---

bool GeneralSettingsController::EnsureAdvancedLoaded() {
  if (state_.adv_loaded || state_.adv_loading)
    return true;
  return OpenAdvancedTargetInternal(state_.adv_target,
                                    /*reconcile_recovery=*/false);
}

bool GeneralSettingsController::OpenAdvancedTargetInternal(
    const ConfigTarget& raw_target,
    bool reconcile_recovery) {
  const ConfigTarget target = CanonicalizeConfigTarget(raw_target);
  if (!IsAllowedConfigTarget(target)) {
    state_.adv_status_level = "error";
    state_.adv_status_code = "validation_failed";
    EmitState();
    return false;
  }
  if (IsAnyBusy() || !callbacks_.worker || !callbacks_.rime) {
    state_.adv_status_level = "error";
    state_.adv_status_code = "busy";
    EmitState();
    return false;
  }
  if (CheckLiveUserDirDrift(true))
    return false;

  const uint64_t load_gen = ++adv_load_generation_;
  adv_loading_target_ = target;
  state_.adv_loading = true;
  state_.adv_status_level = "busy";
  state_.adv_status_code = "loading";
  UpdateAdvancedLockFlags();
  EmitState();

  auto snap = std::make_shared<AdvancedDocumentSnapshot>();
  SettingsRime* rime = callbacks_.rime;
  std::weak_ptr<bool> weak_alive = alive_;

  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSettingsIo,
      [rime, target, snap]() { *snap = rime->OpenTextDocument(target); },
      [this, weak_alive, load_gen, target, reconcile_recovery,
       snap](bool work_ok) {
        if (weak_alive.expired())
          return;
        if (load_gen != adv_load_generation_ ||
            !adv_loading_target_.has_value() ||
            !(*adv_loading_target_ == target)) {
          return;
        }
        adv_loading_target_.reset();
        state_.adv_loading = false;
        if (!work_ok || !snap->ok) {
          // NEVER clear recovery lock unless trusted reload succeeded!
          state_.adv_status_level = "error";
          state_.adv_status_code =
              snap->code.empty() ? "read_failed" : snap->code;
          state_.adv_status_diagnostic = snap->diagnostic;
          UpdateAdvancedLockFlags();
          EmitState();
          return;
        }

        const bool snap_hash_trusted = IsTargetSnapshotTrusted(
            snap->file_snapshot, snap->sha256);
        const bool trusted_editable_read =
            work_ok && snap->ok && snap->editable && snap_hash_trusted;

        const bool was_dirty = HasDirtyDraft();
        ReleaseAdvancedDraftLock();
        state_.adv_target = target;
        state_.adv_filename = snap->display_filename.empty()
                                  ? ConfigTargetFilename(target)
                                  : snap->display_filename;
        state_.adv_file_state = snap->file_snapshot.state;
        state_.adv_actual_file_size = snap->actual_file_size;
        state_.adv_oversized_readonly = snap->oversized_readonly;
        state_.adv_doc_editable = snap->editable;
        state_.adv_dirty = false;
        state_.adv_conflict_reload_required = false;
        state_.adv_post_publish_conflict = false;
        state_.adv_confirm_mixed_eol = false;
        state_.adv_empty_confirm_open = false;
        state_.adv_pending_guard = PendingAdvancedGuardKind::kNone;
        pending_post_save_guard_ = PendingAdvancedGuardKind::kNone;
        state_.adv_reload_pending = false;
        state_.adv_reload_failed = false;

        adv_doc_revision_.clear();
        if (!snap->editable) {
          // R-P1-2: Never expose oversized / invalid UTF-8 / embedded NUL
          // files as an empty editable buffer, and never clear recovery lock!
          state_.adv_original_text.clear();
          state_.adv_text.clear();
          state_.adv_line_count = 1;
          state_.adv_has_bom = false;
          adv_original_eol_ = "\r\n";
          state_.adv_eol = "\r\n";
          state_.adv_has_managed_regions = false;
          state_.adv_readonly_diagnostic =
              snap->diagnostic.empty()
                  ? (snap->oversized_readonly
                         ? "File exceeds 256 KiB safety limit; read-only mode"
                         : "File contains invalid UTF-8 or embedded NUL bytes; read-only mode")
                  : snap->diagnostic;
          state_.adv_has_validation = false;
          state_.adv_validation_ok = false;
          state_.adv_error_line = 0;
          state_.adv_error_column = 0;
          state_.adv_error_diagnostic.clear();
          ++state_.adv_text_sync_gen;
          ++adv_edit_generation_;
          state_.adv_loaded = true;
          state_.adv_status_level = "error";
          state_.adv_status_code =
              snap->oversized_readonly ? "oversized" : "encoding_readonly";
          state_.adv_status_diagnostic = state_.adv_readonly_diagnostic;
          UpdateAdvancedLockFlags();
          EmitState();
          if (was_dirty != HasDirtyDraft())
            NotifyDirtyChanged();
          return;
        }

        bool issued_revision = false;
        if (callbacks_.coordinator && trusted_editable_read) {
          DocumentRevision rev;
          if (callbacks_.coordinator->IssueRevision(
                  target, snap->file_snapshot, snap->sha256, 1, &rev)) {
            adv_doc_revision_ = rev.token;
            target_revisions_[target] = rev.token;
            issued_revision = true;
          }
        }
        if (reconcile_recovery && trusted_editable_read &&
            callbacks_.coordinator && issued_revision) {
          callbacks_.coordinator->ClearRecoveryRequired(target);
        }

        state_.adv_readonly_diagnostic.clear();
        state_.adv_original_text = snap->raw_bytes;
        state_.adv_text = snap->raw_bytes;
        ++state_.adv_text_sync_gen;
        ++adv_edit_generation_;
        state_.adv_line_count = CountLines(snap->raw_bytes);
        state_.adv_has_bom = snap->has_bom || HasUtf8Bom(snap->raw_bytes);
        adv_original_eol_ =
            snap->eol.empty() ? DetectEolKind(snap->raw_bytes) : snap->eol;
        state_.adv_eol = adv_original_eol_;
        state_.adv_has_managed_regions =
            snap->has_managed_regions || ContainsManagedRegion(snap->raw_bytes);

        if (snap->initial_syntax_invalid) {
          state_.adv_has_validation = true;
          state_.adv_validation_ok = false;
          state_.adv_error_line = snap->initial_error_line;
          state_.adv_error_column = snap->initial_error_column;
          state_.adv_error_diagnostic = snap->initial_error_diagnostic;
        } else {
          state_.adv_has_validation = false;
          state_.adv_validation_ok = true;
          state_.adv_error_line = 0;
          state_.adv_error_column = 0;
          state_.adv_error_diagnostic.clear();
        }

        state_.adv_loaded = true;
        state_.adv_status_level.clear();
        state_.adv_status_code.clear();
        state_.adv_status_diagnostic.clear();
        UpdateAdvancedLockFlags();
        EmitState();
        if (was_dirty != HasDirtyDraft())
          NotifyDirtyChanged();
      },
      /*exclusive=*/false);

  if (submitted != SettingsSubmitResult::kAccepted) {
    adv_loading_target_.reset();
    state_.adv_loading = false;
    state_.adv_status_level = "error";
    state_.adv_status_code =
        submitted == SettingsSubmitResult::kBusy ? "busy" : "read_failed";
    UpdateAdvancedLockFlags();
    EmitState();
    return false;
  }
  return true;
}

bool GeneralSettingsController::RequestSelectAdvancedTarget(
    const ConfigTarget& raw_target) {
  const ConfigTarget target = CanonicalizeConfigTarget(raw_target);
  if (!IsAllowedConfigTarget(target))
    return false;
  if (state_.adv_loading || IsAnyBusy()) {
    ++state_.sync_generation;
    EmitState();
    return false;
  }
  if (state_.adv_loaded && state_.adv_target == target)
    return true;
  if (state_.adv_dirty) {
    state_.adv_pending_guard = PendingAdvancedGuardKind::kSwitchTarget;
    state_.adv_pending_target = target;
    ++state_.sync_generation;
    EmitState();
    return true;
  }
  return OpenAdvancedTargetInternal(target, /*reconcile_recovery=*/false);
}

bool GeneralSettingsController::RequestReloadAdvanced(bool reconcile_recovery) {
  if (state_.adv_loading || IsAnyBusy())
    return false;
  if (state_.adv_dirty && !reconcile_recovery) {
    state_.adv_pending_guard = PendingAdvancedGuardKind::kReload;
    state_.adv_pending_target = state_.adv_target;
    EmitState();
    return true;
  }
  return OpenAdvancedTargetInternal(state_.adv_target, reconcile_recovery);
}

bool GeneralSettingsController::ConfirmAdvancedGuardSaveAndContinue() {
  if (state_.adv_loading || IsAnyBusy() ||
      state_.adv_pending_guard == PendingAdvancedGuardKind::kNone) {
    return false;
  }
  pending_post_save_guard_ = state_.adv_pending_guard;
  pending_post_save_target_ = state_.adv_pending_target;
  state_.adv_pending_guard = PendingAdvancedGuardKind::kNone;
  const AdvancedApplyOutcome outcome =
      ApplyAdvancedWithOutcome(/*confirm_empty=*/false);
  if (outcome == AdvancedApplyOutcome::kRejectedOrFailed) {
    pending_post_save_guard_ = PendingAdvancedGuardKind::kNone;
    return false;
  }
  // Retain pending_post_save_guard_ across kAwaitingConfirmation!
  return true;
}

bool GeneralSettingsController::ConfirmAdvancedGuardDiscardAndContinue() {
  if (state_.adv_loading || IsAnyBusy())
    return false;
  const PendingAdvancedGuardKind kind = state_.adv_pending_guard;
  const ConfigTarget target = state_.adv_pending_target;
  state_.adv_pending_guard = PendingAdvancedGuardKind::kNone;
  pending_post_save_guard_ = PendingAdvancedGuardKind::kNone;
  if (kind == PendingAdvancedGuardKind::kNone)
    return false;
  const bool was_dirty = HasDirtyDraft();
  ReleaseAdvancedDraftLock();
  state_.adv_dirty = false;
  if (was_dirty != HasDirtyDraft())
    NotifyDirtyChanged();
  if (kind == PendingAdvancedGuardKind::kSwitchTarget) {
    return OpenAdvancedTargetInternal(target, /*reconcile_recovery=*/false);
  }
  return OpenAdvancedTargetInternal(state_.adv_target,
                                    /*reconcile_recovery=*/false);
}

void GeneralSettingsController::CancelAdvancedGuard() {
  if (state_.adv_pending_guard == PendingAdvancedGuardKind::kNone &&
      pending_post_save_guard_ == PendingAdvancedGuardKind::kNone) {
    return;
  }
  state_.adv_pending_guard = PendingAdvancedGuardKind::kNone;
  pending_post_save_guard_ = PendingAdvancedGuardKind::kNone;
  EmitState();
}

bool GeneralSettingsController::SetAdvancedText(const std::string& utf8_text) {
  const bool ext_busy =
      callbacks_.is_external_busy && callbacks_.is_external_busy();
  if (!state_.adv_loaded || !state_.adv_doc_editable || state_.adv_loading ||
      state_.busy || ext_busy || state_.adv_oversized_readonly ||
      state_.adv_recovery_locked || state_.adv_conflict_locked ||
      state_.adv_drift_locked || state_.adv_conflict_reload_required) {
    ++state_.adv_text_sync_gen;
    EmitState();
    return false;
  }
  if (utf8_text.size() > kAdvancedDocumentMaxBytes) {
    state_.adv_status_level = "error";
    state_.adv_status_code = "oversized";
    ++state_.adv_text_sync_gen;
    EmitState();
    return false;
  }
  if (utf8_text == state_.adv_text)
    return true;

  const bool was_dirty = HasDirtyDraft();
  const bool now_dirty = (utf8_text != state_.adv_original_text);
  if (now_dirty && !state_.adv_conflict_reload_required) {
    if (!EnsureAdvancedDraftLock()) {
      ++state_.adv_text_sync_gen;
      return false;
    }
    if (callbacks_.coordinator && !adv_draft_token_.empty()) {
      if (!callbacks_.coordinator->MarkDraftDirty(adv_draft_token_, true)) {
        state_.adv_conflict_reload_required = true;
        state_.adv_status_level = "warn";
        state_.adv_status_code = "stale_revision";
        UpdateAdvancedLockFlags();
        EmitState();
        return false;
      }
    }
  } else if (!now_dirty) {
    ReleaseAdvancedDraftLock();
  }

  state_.adv_text = utf8_text;
  state_.adv_actual_file_size = utf8_text.size();
  state_.adv_line_count = CountLines(utf8_text);
  state_.adv_has_bom = HasUtf8Bom(utf8_text);
  state_.adv_eol = (adv_original_eol_ == "mixed")
                       ? "mixed"
                       : DetectEolKind(utf8_text);
  state_.adv_has_managed_regions =
      ContainsManagedRegion(utf8_text) ||
      ContainsManagedRegion(state_.adv_original_text);
  state_.adv_dirty = now_dirty;
  state_.adv_empty_confirm_open = false;
  state_.adv_has_validation = false;
  state_.adv_error_line = 0;
  state_.adv_error_column = 0;
  state_.adv_error_diagnostic.clear();
  ++adv_edit_generation_;
  ++adv_draft_rev_num_;
  state_.adv_reload_pending = false;
  state_.adv_reload_failed = false;
  EmitState();
  if (was_dirty != HasDirtyDraft())
    NotifyDirtyChanged();
  return true;
}

void GeneralSettingsController::SetAdvancedConfirmMixedEol(bool confirmed) {
  if (state_.adv_loading || IsAnyBusy())
    return;
  if (state_.adv_confirm_mixed_eol == confirmed)
    return;
  state_.adv_confirm_mixed_eol = confirmed;
  EmitState();
}

void GeneralSettingsController::CancelAdvancedEmptyConfirm() {
  if (!state_.adv_empty_confirm_open &&
      pending_post_save_guard_ == PendingAdvancedGuardKind::kNone) {
    return;
  }
  state_.adv_empty_confirm_open = false;
  pending_post_save_guard_ = PendingAdvancedGuardKind::kNone;
  EmitState();
}

bool GeneralSettingsController::ValidateAdvanced() {
  if (!state_.adv_loaded || !state_.adv_doc_editable || !state_.adv_editable ||
      state_.adv_loading || state_.adv_oversized_readonly || IsAnyBusy() ||
      !callbacks_.worker || !callbacks_.rime) {
    return false;
  }

  const std::string proposed = state_.adv_text;
  const std::string original = state_.adv_original_text;
  const ConfigTarget target = state_.adv_target;
  const uint64_t gen = adv_edit_generation_;

  state_.adv_validating = true;
  state_.adv_status_level = "busy";
  state_.adv_status_code = "validating";
  EmitState();

  auto vres = std::make_shared<AdvancedTextValidationResult>();
  SettingsRime* rime = callbacks_.rime;
  std::weak_ptr<bool> weak_alive = alive_;
  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kRimeRead,
      [rime, proposed, original, target, vres]() {
        *vres = rime->ValidateText(proposed, original, target);
      },
      [this, weak_alive, gen, target, vres](bool work_ok) {
        if (weak_alive.expired())
          return;
        state_.adv_validating = false;
        // Discard stale validation if buffer changed while validating.
        if (gen != adv_edit_generation_ || !(state_.adv_target == target)) {
          EmitState();
          return;
        }
        if (!work_ok) {
          state_.adv_has_validation = true;
          state_.adv_validation_ok = false;
          state_.adv_status_level = "error";
          state_.adv_status_code = "validation_failed";
          EmitState();
          return;
        }
        state_.adv_has_validation = true;
        state_.adv_validation_ok = vres->ok;
        state_.adv_has_managed_regions = vres->managed_region_warning;
        state_.adv_error_line = vres->line;
        state_.adv_error_column = vres->column;
        state_.adv_error_diagnostic = vres->diagnostic;
        state_.adv_status_level = vres->ok ? "ok" : "error";
        state_.adv_status_code = vres->ok ? "validation_ok" : "validation_failed";
        state_.adv_status_diagnostic = vres->diagnostic;
        EmitState();
      },
      /*exclusive=*/false);

  if (submitted != SettingsSubmitResult::kAccepted) {
    state_.adv_validating = false;
    state_.adv_status_level = "error";
    state_.adv_status_code =
        submitted == SettingsSubmitResult::kBusy ? "busy" : "validation_failed";
    EmitState();
    return false;
  }
  return true;
}

bool GeneralSettingsController::ApplyAdvanced(bool confirm_empty) {
  return ApplyAdvancedWithOutcome(confirm_empty) ==
         AdvancedApplyOutcome::kSubmitted;
}

AdvancedApplyOutcome GeneralSettingsController::ApplyAdvancedWithOutcome(
    bool confirm_empty) {
  if (!state_.adv_loaded || !state_.adv_doc_editable || !state_.adv_editable ||
      state_.adv_loading || state_.adv_oversized_readonly || IsAnyBusy() ||
      !callbacks_.worker || !callbacks_.rime) {
    return AdvancedApplyOutcome::kRejectedOrFailed;
  }
  if (CheckLiveUserDirDrift(true))
    return AdvancedApplyOutcome::kRejectedOrFailed;
  if (state_.adv_recovery_locked || state_.adv_conflict_locked ||
      state_.adv_conflict_reload_required) {
    state_.adv_status_level = state_.adv_recovery_locked ? "recovery" : "warn";
    state_.adv_status_code =
        state_.adv_recovery_locked ? "recovery_required" : "stale_revision";
    EmitState();
    return AdvancedApplyOutcome::kRejectedOrFailed;
  }
  // R-P2-1: Enforce mixed-EOL confirmation BEFORE empty-doc gate even when
  // confirm_empty == true!
  const bool mixed_eol = (adv_original_eol_ == "mixed" ||
                          state_.adv_eol == "mixed" ||
                          DetectEolKind(state_.adv_text) == "mixed");
  if (mixed_eol && !state_.adv_confirm_mixed_eol) {
    state_.adv_status_level = "warn";
    state_.adv_status_code = "mixed_eol_confirm_required";
    EmitState();
    return AdvancedApplyOutcome::kAwaitingConfirmation;
  }
  if (!confirm_empty && !IsWhitespaceOnly(state_.adv_original_text) &&
      IsWhitespaceOnly(state_.adv_text)) {
    state_.adv_empty_confirm_open = true;
    EmitState();
    return AdvancedApplyOutcome::kAwaitingConfirmation;
  }
  state_.adv_empty_confirm_open = false;

  const ConfigTarget target = state_.adv_target;
  DocumentRevision doc_rev;
  if (callbacks_.coordinator &&
      !callbacks_.coordinator->ValidateRevision(target, adv_doc_revision_,
                                                &doc_rev)) {
    state_.adv_conflict_reload_required = true;
    state_.adv_status_level = "warn";
    state_.adv_status_code = "stale_revision";
    UpdateAdvancedLockFlags();
    EmitState();
    return AdvancedApplyOutcome::kRejectedOrFailed;
  }

  std::string proposed = state_.adv_text;
  if (mixed_eol && state_.adv_confirm_mixed_eol) {
    proposed = NormalizeEolToCrlf(proposed);
  }

  AdvancedTextApplyRequest req;
  req.user_dir = callbacks_.bound_user_dir.path;
  req.shared_dir = callbacks_.shared_dir;
  req.target = target;
  req.expected_snapshot = doc_rev.file_snapshot;
  req.expected_sha256 = doc_rev.sha256;
  req.proposed_bytes = std::move(proposed);
  req.confirm_empty_transition = confirm_empty;
  req.confirm_mixed_eol_normalization = state_.adv_confirm_mixed_eol;

  const uint64_t submitted_rev = adv_draft_rev_num_;

  state_.busy = true;
  state_.adv_status_level = "busy";
  state_.adv_status_code = "applying";
  if (callbacks_.on_busy_changed)
    callbacks_.on_busy_changed(true, "advanced");
  EmitState();

  struct AdvApplyPayload {
    AdvancedTextApplyResult res;
    std::string committed_bytes;
    uint64_t committed_size = 0;
    bool reread_mismatch = false;
  };
  auto payload = std::make_shared<AdvApplyPayload>();
  SettingsRime* rime = callbacks_.rime;
  std::weak_ptr<bool> weak_alive = alive_;
  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kSettingsDeploy,
      [rime, req, payload]() {
        payload->res = rime->ApplyText(req);
        if (payload->res.Succeeded() &&
            payload->res.final_snapshot_matches_published) {
          std::string disk_bytes;
          std::string disk_sha;
          const auto disk_path =
              ResolveConfigTargetPath(req.user_dir, req.target);
          const weasel::FileHashSnapshot disk_snap =
              !disk_path.empty()
                  ? ReadTargetFileSnapshot(disk_path, &disk_bytes, &disk_sha,
                                           kAdvancedDocumentMaxBytes)
                  : weasel::FileHashSnapshot{};
          if (payload->res.final_snapshot.state ==
              weasel::FileHashState::kPresent) {
            const bool snap_ok =
                disk_snap.state == weasel::FileHashState::kPresent &&
                FileHashSnapshotsEqual(disk_snap,
                                       payload->res.final_snapshot) &&
                !disk_sha.empty() &&
                (payload->res.final_sha256.empty() ||
                 disk_sha == payload->res.final_sha256) &&
                disk_bytes == req.proposed_bytes;
            if (snap_ok) {
              payload->committed_bytes = std::move(disk_bytes);
              payload->committed_size = payload->committed_bytes.size();
              payload->res.final_sha256 = std::move(disk_sha);
            } else {
              payload->reread_mismatch = true;
            }
          } else if (payload->res.final_snapshot.state ==
                     weasel::FileHashState::kAbsent) {
            if (disk_snap.state == weasel::FileHashState::kAbsent &&
                req.proposed_bytes.empty()) {
              payload->committed_bytes.clear();
              payload->committed_size = 0;
            } else {
              payload->reread_mismatch = true;
            }
          } else {
            payload->reread_mismatch = true;
          }
        }
      },
      [this, weak_alive, target, submitted_rev, payload](bool work_ok) {
        if (weak_alive.expired())
          return;
        state_.busy = false;
        if (callbacks_.on_busy_changed)
          callbacks_.on_busy_changed(false, "");

        const bool was_dirty = HasDirtyDraft();
        if (!work_ok) {
          pending_post_save_guard_ = PendingAdvancedGuardKind::kNone;
          state_.adv_status_level = "error";
          state_.adv_status_code = "deploy_failed_rolled_back";
          EmitState();
          return;
        }

        const AdvancedTextApplyResult& res = payload->res;
        const std::wstring bak_display =
            !res.backup_file.empty()
                ? res.backup_file.wstring()
                : (res.backup_dir.empty() ? L"" : res.backup_dir.wstring());
        state_.adv_reload_pending = res.reload_pending;
        state_.adv_reload_failed =
            res.reload_failed ||
            res.code == ConfigTransactionCode::kReloadFailed;

        if (res.recovery_required) {
          pending_post_save_guard_ = PendingAdvancedGuardKind::kNone;
          ReleaseAdvancedDraftLock();
          adv_doc_revision_.clear();
          target_revisions_.erase(target);
          if (callbacks_.coordinator) {
            callbacks_.coordinator->MarkRecoveryRequired(target, bak_display);
          }
          state_.adv_recovery_locked = true;
          state_.adv_recovery_backup_path = bak_display;
          state_.adv_editable = false;
          state_.adv_status_level = "recovery";
          state_.adv_status_code = "recovery_required";
          state_.adv_status_diagnostic = res.diagnostic;
          UpdateAdvancedLockFlags();
          EmitState();
          return;
        }

        if (res.Succeeded() &&
            (!res.final_snapshot_matches_published ||
             payload->reread_mismatch)) {
          pending_post_save_guard_ = PendingAdvancedGuardKind::kNone;
          ReleaseAdvancedDraftLock();
          adv_doc_revision_.clear();
          target_revisions_.erase(target);
          if (callbacks_.coordinator) {
            callbacks_.coordinator->InvalidateTarget(target);
          }
          state_.adv_post_publish_conflict = true;
          state_.adv_conflict_reload_required = true;
          state_.adv_status_level = "warn";
          state_.adv_status_code = "post_publish_conflict";
          state_.adv_status_diagnostic =
              (payload->reread_mismatch && res.diagnostic.empty())
                  ? "Target file changed externally after publish"
                  : res.diagnostic;
          UpdateAdvancedLockFlags();
          EmitState();
          return;
        }

        if (res.Succeeded()) {
          if (submitted_rev == adv_draft_rev_num_) {
            ReleaseAdvancedDraftLock();
            const bool text_changed =
                (state_.adv_text != payload->committed_bytes);
            state_.adv_original_text = payload->committed_bytes;
            state_.adv_text = payload->committed_bytes;
            if (text_changed) {
              ++state_.adv_text_sync_gen;
            }
            state_.adv_actual_file_size = payload->committed_size;
            state_.adv_line_count = CountLines(payload->committed_bytes);
            state_.adv_has_bom = HasUtf8Bom(payload->committed_bytes);
            adv_original_eol_ = DetectEolKind(payload->committed_bytes);
            state_.adv_eol = adv_original_eol_;
            state_.adv_confirm_mixed_eol = false;
            state_.adv_has_managed_regions =
                ContainsManagedRegion(payload->committed_bytes);
            state_.adv_file_state = res.final_snapshot.state;
            state_.adv_dirty = false;
            state_.adv_conflict_reload_required = false;
            state_.adv_post_publish_conflict = false;
            state_.adv_has_validation = true;
            state_.adv_validation_ok = true;
            state_.adv_error_line = 0;
            state_.adv_error_column = 0;
            state_.adv_error_diagnostic.clear();
          }
          if (callbacks_.coordinator) {
            callbacks_.coordinator->InvalidateTarget(target);
            DocumentRevision fresh;
            if (IsTargetSnapshotTrusted(res.final_snapshot, res.final_sha256) &&
                callbacks_.coordinator->IssueRevision(
                    target, res.final_snapshot, res.final_sha256, 1, &fresh)) {
              adv_doc_revision_ = fresh.token;
              target_revisions_[target] = fresh.token;
            }
          }
          state_.adv_status_level =
              state_.adv_reload_failed
                  ? "error"
                  : (state_.adv_reload_pending ? "warn" : "ok");
          state_.adv_status_code = ConfigTransactionCodeString(res.code);
          state_.adv_status_diagnostic = res.diagnostic;
          if (pending_post_save_guard_ != PendingAdvancedGuardKind::kNone) {
            deferred_post_save_guard_ = true;
          }
          if (callbacks_.on_config_committed) {
            callbacks_.on_config_committed(target);
          }
          UpdateAdvancedLockFlags();
          EmitState();
          if (was_dirty != HasDirtyDraft())
            NotifyDirtyChanged();
          return;
        }

        pending_post_save_guard_ = PendingAdvancedGuardKind::kNone;
        if (res.code == ConfigTransactionCode::kConflict) {
          if (res.diagnostic == "user_dir_changed") {
            state_.drift_locked = true;
            state_.adv_drift_locked = true;
          }
          ReleaseAdvancedDraftLock();
          adv_doc_revision_.clear();
          target_revisions_.erase(target);
          if (callbacks_.coordinator) {
            callbacks_.coordinator->InvalidateTarget(target);
          }
          state_.adv_conflict_reload_required = true;
          state_.adv_status_level = "warn";
          state_.adv_status_code = res.diagnostic == "user_dir_changed"
                                       ? "user_dir_changed"
                                       : "conflict";
          state_.adv_status_diagnostic = res.diagnostic;
          UpdateAdvancedLockFlags();
          EmitState();
          return;
        }

        if (res.error_line > 0) {
          state_.adv_has_validation = true;
          state_.adv_validation_ok = false;
          state_.adv_error_line = res.error_line;
          state_.adv_error_column = res.error_column;
          state_.adv_error_diagnostic = res.diagnostic;
        }
        state_.adv_status_level = "error";
        state_.adv_status_code = ConfigTransactionCodeString(res.code);
        state_.adv_status_diagnostic = res.diagnostic;
        EmitState();
      },
      /*exclusive=*/true);

  if (submitted != SettingsSubmitResult::kAccepted) {
    state_.busy = false;
    pending_post_save_guard_ = PendingAdvancedGuardKind::kNone;
    if (callbacks_.on_busy_changed)
      callbacks_.on_busy_changed(false, "");
    state_.adv_status_level = "error";
    state_.adv_status_code =
        submitted == SettingsSubmitResult::kBusy ? "busy" : "deploy_failed";
    EmitState();
    return AdvancedApplyOutcome::kRejectedOrFailed;
  }
  return AdvancedApplyOutcome::kSubmitted;
}

void GeneralSettingsController::OnTargetsInvalidated(
    std::optional<ConfigTarget> mutated_target,
    bool preserve_dirty_drafts) {
  const bool was_dirty = HasDirtyDraft();
  const auto canon = mutated_target.has_value()
                         ? std::optional<ConfigTarget>(
                               CanonicalizeConfigTarget(*mutated_target))
                         : std::nullopt;

  if (canon.has_value()) {
    target_revisions_.erase(*canon);
    const bool general_affected =
        state_.has_general_draft_target && state_.general_draft_target == *canon;
    if (!preserve_dirty_drafts || !state_.general_dirty || general_affected) {
      if (!preserve_dirty_drafts || !state_.general_dirty) {
        ReleaseGeneralDraftLock();
        state_.general_overrides.clear();
        state_.general_removals.clear();
        state_.field_errors.clear();
        state_.general_dirty = false;
        state_.loaded = false;
      } else if (general_affected) {
        state_.conflict_reload_required = true;
      }
    } else {
      const bool unrelated_other_schema =
          canon->kind == ConfigTargetKind::kSchema &&
          !state_.schema_id.empty() &&
          CanonicalizeConfigTargetSchemaId(canon->schema_id) !=
              CanonicalizeConfigTargetSchemaId(state_.schema_id);
      if (!unrelated_other_schema) {
        state_.loaded = false;
      }
    }

    const bool adv_affected = state_.adv_loaded && state_.adv_target == *canon;
    if (adv_affected) {
      if (!preserve_dirty_drafts || !state_.adv_dirty) {
        ReleaseAdvancedDraftLock();
        adv_doc_revision_.clear();
        ++adv_load_generation_;
        adv_loading_target_.reset();
        state_.adv_loading = false;
        state_.adv_loaded = false;
        state_.adv_dirty = false;
      } else {
        state_.adv_conflict_reload_required = true;
      }
    }
  } else {
    target_revisions_.clear();
    if (!preserve_dirty_drafts || !state_.general_dirty) {
      ReleaseGeneralDraftLock();
      state_.general_overrides.clear();
      state_.general_removals.clear();
      state_.field_errors.clear();
      state_.general_dirty = false;
      state_.loaded = false;
    } else {
      state_.conflict_reload_required = true;
    }
    if (!preserve_dirty_drafts || !state_.adv_dirty) {
      ReleaseAdvancedDraftLock();
      adv_doc_revision_.clear();
      ++adv_load_generation_;
      adv_loading_target_.reset();
      state_.adv_loading = false;
      state_.adv_loaded = false;
      state_.adv_dirty = false;
    } else {
      state_.adv_conflict_reload_required = true;
    }
  }

  UpdateGeneralLockFlags();
  UpdateAdvancedLockFlags();
  EmitState();
  if (was_dirty != HasDirtyDraft())
    NotifyDirtyChanged();
}

void GeneralSettingsController::ScheduleDeferredGeneralRefresh() {
  deferred_refresh_general_ = true;
}

void GeneralSettingsController::ScheduleDeferredAdvancedRefresh() {
  deferred_refresh_advanced_ = true;
}

bool GeneralSettingsController::HasDeferredWork() const {
  return deferred_post_save_guard_ || deferred_refresh_general_ ||
         deferred_refresh_advanced_;
}

void GeneralSettingsController::FlushDeferredWork() {
  if (IsAnyBusy())
    return;
  if (deferred_post_save_guard_) {
    deferred_post_save_guard_ = false;
    const PendingAdvancedGuardKind kind = pending_post_save_guard_;
    const ConfigTarget target = pending_post_save_target_;
    pending_post_save_guard_ = PendingAdvancedGuardKind::kNone;
    if (kind == PendingAdvancedGuardKind::kSwitchTarget) {
      OpenAdvancedTargetInternal(target, /*reconcile_recovery=*/false);
    } else if (kind == PendingAdvancedGuardKind::kReload) {
      OpenAdvancedTargetInternal(state_.adv_target,
                                 /*reconcile_recovery=*/false);
    }
    return;
  }
  if (deferred_refresh_general_) {
    deferred_refresh_general_ = false;
    Refresh(/*reconcile_recovery=*/false, std::nullopt);
    return;
  }
  if (deferred_refresh_advanced_) {
    deferred_refresh_advanced_ = false;
    OpenAdvancedTargetInternal(state_.adv_target, /*reconcile_recovery=*/false);
  }
}

void GeneralSettingsController::Shutdown() {
  alive_.reset();
  ++adv_load_generation_;
  adv_loading_target_.reset();
  state_.adv_loading = false;
  ReleaseGeneralDraftLock();
  ReleaseAdvancedDraftLock();
  pending_post_save_guard_ = PendingAdvancedGuardKind::kNone;
  deferred_post_save_guard_ = false;
  deferred_refresh_general_ = false;
  deferred_refresh_advanced_ = false;
}

}  // namespace hare
