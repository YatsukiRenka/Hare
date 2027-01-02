// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "ConfigurationPanel.h"

#include <windows.h>

#include <algorithm>
#include <limits>
#include <utility>

namespace hare {

std::string EncodeBase64Url(const uint8_t* data, size_t size) {
  static constexpr char kAlphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  if (!data || size == 0)
    return {};
  std::string out;
  out.reserve(((size + 2u) / 3u) * 4u);
  size_t i = 0;
  while (i + 3u <= size) {
    const uint32_t triple = (static_cast<uint32_t>(data[i]) << 16) |
                            (static_cast<uint32_t>(data[i + 1]) << 8) |
                            static_cast<uint32_t>(data[i + 2]);
    out.push_back(kAlphabet[(triple >> 18) & 0x3Fu]);
    out.push_back(kAlphabet[(triple >> 12) & 0x3Fu]);
    out.push_back(kAlphabet[(triple >> 6) & 0x3Fu]);
    out.push_back(kAlphabet[triple & 0x3Fu]);
    i += 3u;
  }
  const size_t rem = size - i;
  if (rem == 1u) {
    const uint32_t v = static_cast<uint32_t>(data[i]) << 16;
    out.push_back(kAlphabet[(v >> 18) & 0x3Fu]);
    out.push_back(kAlphabet[(v >> 12) & 0x3Fu]);
  } else if (rem == 2u) {
    const uint32_t v = (static_cast<uint32_t>(data[i]) << 16) |
                       (static_cast<uint32_t>(data[i + 1]) << 8);
    out.push_back(kAlphabet[(v >> 18) & 0x3Fu]);
    out.push_back(kAlphabet[(v >> 12) & 0x3Fu]);
    out.push_back(kAlphabet[(v >> 6) & 0x3Fu]);
  }
  return out;
}

bool DecodeBase64Url(const std::string& encoded, std::vector<uint8_t>* out) {
  if (!out)
    return false;
  out->clear();
  if (encoded.empty())
    return true;
  if ((encoded.size() % 4u) == 1u)
    return false;

  auto val = [](char c) -> int {
    if (c >= 'A' && c <= 'Z')
      return c - 'A';
    if (c >= 'a' && c <= 'z')
      return c - 'a' + 26;
    if (c >= '0' && c <= '9')
      return c - '0' + 52;
    if (c == '-')
      return 62;
    if (c == '_')
      return 63;
    return -1;
  };

  out->reserve((encoded.size() * 3u) / 4u);
  size_t i = 0;
  while (i + 4u <= encoded.size()) {
    const int a = val(encoded[i]);
    const int b = val(encoded[i + 1]);
    const int c = val(encoded[i + 2]);
    const int d = val(encoded[i + 3]);
    if (a < 0 || b < 0 || c < 0 || d < 0) {
      out->clear();
      return false;
    }
    const uint32_t t = (static_cast<uint32_t>(a) << 18) |
                       (static_cast<uint32_t>(b) << 12) |
                       (static_cast<uint32_t>(c) << 6) |
                       static_cast<uint32_t>(d);
    out->push_back(static_cast<uint8_t>((t >> 16) & 0xFFu));
    out->push_back(static_cast<uint8_t>((t >> 8) & 0xFFu));
    out->push_back(static_cast<uint8_t>(t & 0xFFu));
    i += 4u;
  }

  const size_t rem = encoded.size() - i;
  if (rem == 2u) {
    const int a = val(encoded[i]);
    const int b = val(encoded[i + 1]);
    if (a < 0 || b < 0 || (b & 0x0F) != 0) {
      out->clear();
      return false;
    }
    out->push_back(static_cast<uint8_t>((a << 2) | (b >> 4)));
  } else if (rem == 3u) {
    const int a = val(encoded[i]);
    const int b = val(encoded[i + 1]);
    const int c = val(encoded[i + 2]);
    if (a < 0 || b < 0 || c < 0 || (c & 0x03) != 0) {
      out->clear();
      return false;
    }
    out->push_back(static_cast<uint8_t>((a << 2) | (b >> 4)));
    out->push_back(static_cast<uint8_t>(((b & 0x0F) << 4) | (c >> 2)));
  }
  return true;
}

PageSlice ComputePageSlice(size_t total_items,
                           uint64_t requested_page,
                           size_t page_size) {
  PageSlice slice;
  slice.total_items = total_items;
  const size_t effective_size = page_size == 0 ? 1u : page_size;
  slice.total_pages =
      total_items == 0 ? 1u
                       : ((total_items + effective_size - 1u) / effective_size);
  const uint64_t req = requested_page == 0 ? 1u : requested_page;
  slice.page = static_cast<size_t>((std::min<uint64_t>)(req, slice.total_pages));
  slice.start = (slice.page - 1u) * effective_size;
  slice.end = (std::min)(slice.start + effective_size, total_items);
  return slice;
}

void ConfigurationCoordinator::AddInvalidateListener(InvalidateCallback cb) {
  if (cb)
    invalidate_listeners_.push_back(std::move(cb));
}

bool ConfigurationCoordinator::IssueRevision(
    const ConfigTarget& target,
    const weasel::FileHashSnapshot& file_snapshot,
    const std::string& sha256,
    uint64_t dependency_fingerprint,
    DocumentRevision* out_revision) {
  if (!IsAllowedConfigTarget(target))
    return false;
  const ConfigTarget canon = CanonicalizeConfigTarget(target);
  std::string token;
  if (!GenerateCsprngSessionToken("rev_", fail_rng_for_test_, &token)) {
    revisions_.erase(canon);
    return false;
  }

  auto& bucket = revisions_[canon];
  // H4: Read-only browsing by another workspace on the same unchanged on-disk
  // file MUST NOT revoke an active draft's revision token. Only prune entries
  // whose on-disk snapshot/sha256 differs from the newly observed snapshot.
  auto snapshots_match = [&](const DocumentRevision& r) {
    if (r.file_snapshot.state != file_snapshot.state)
      return false;
    if (r.file_snapshot.state == weasel::FileHashState::kPresent &&
        r.file_snapshot.hash != file_snapshot.hash) {
      return false;
    }
    return r.sha256 == sha256;
  };
  bucket.erase(
      std::remove_if(bucket.begin(), bucket.end(),
                     [&](const DocumentRevision& r) {
                       return !snapshots_match(r);
                     }),
      bucket.end());

  DocumentRevision rev;
  rev.token = token;
  rev.target = canon;
  rev.file_snapshot = file_snapshot;
  rev.sha256 = sha256;
  rev.deployed_generation = generation_;
  rev.dependency_fingerprint = dependency_fingerprint;

  if (bucket.size() >= kMaxValidRevisionsPerTarget) {
    // Evict the oldest revision NOT currently referenced by an active draft.
    std::string pinned_rev;
    const auto dit = draft_token_by_target_.find(canon);
    if (dit != draft_token_by_target_.end()) {
      const auto d = drafts_by_token_.find(dit->second);
      if (d != drafts_by_token_.end()) {
        pinned_rev = d->second.revision_token;
      }
    }
    auto evict_it = bucket.begin();
    for (auto it = bucket.begin(); it != bucket.end(); ++it) {
      if (it->token != pinned_rev) {
        evict_it = it;
        break;
      }
    }
    bucket.erase(evict_it);
  }
  bucket.push_back(rev);
  if (out_revision)
    *out_revision = std::move(rev);
  return true;
}

bool ConfigurationCoordinator::ValidateRevision(
    const ConfigTarget& target,
    const std::string& revision_token,
    DocumentRevision* out_revision) const {
  if (!IsValidOpaqueSessionToken(revision_token))
    return false;
  const ConfigTarget canon = CanonicalizeConfigTarget(target);
  const auto it = revisions_.find(canon);
  if (it == revisions_.end())
    return false;
  for (const auto& rev : it->second) {
    if (rev.token == revision_token) {
      if (out_revision)
        *out_revision = rev;
      return true;
    }
  }
  return false;
}

void ConfigurationCoordinator::InvalidateTarget(const ConfigTarget& target) {
  const ConfigTarget canon = CanonicalizeConfigTarget(target);
  ++generation_;
  revisions_.erase(canon);
  const auto dit = draft_token_by_target_.find(canon);
  if (dit != draft_token_by_target_.end()) {
    drafts_by_token_.erase(dit->second);
    draft_token_by_target_.erase(dit);
  }
  const std::vector<ConfigTarget> changed = {canon};
  for (const auto& cb : invalidate_listeners_) {
    cb(changed, generation_);
  }
}

void ConfigurationCoordinator::InvalidateAll(
    const std::vector<ConfigTarget>& changed_targets) {
  ++generation_;
  revisions_.clear();
  drafts_by_token_.clear();
  draft_token_by_target_.clear();
  for (const auto& cb : invalidate_listeners_) {
    cb(changed_targets, generation_);
  }
}

void ConfigurationCoordinator::MarkRecoveryRequired(
    const ConfigTarget& target,
    const std::wstring& backup_display) {
  if (!IsAllowedConfigTarget(target))
    return;
  const ConfigTarget canon = CanonicalizeConfigTarget(target);
  recovery_required_targets_[canon] = backup_display;
  InvalidateTarget(canon);
}

bool ConfigurationCoordinator::IsRecoveryRequired(
    const ConfigTarget& target,
    std::wstring* out_backup_display) const {
  const ConfigTarget canon = CanonicalizeConfigTarget(target);
  const auto it = recovery_required_targets_.find(canon);
  if (it != recovery_required_targets_.end()) {
    if (out_backup_display)
      *out_backup_display = it->second;
    return true;
  }
  // R2-P1-08: Any corrupt, empty, or truncated unresolved recovery group locks
  // all targets across all workspaces until manually resolved.
  for (const auto& [gid, grp] : recovery_groups_) {
    if (grp.resolved)
      continue;
    if (grp.corrupt || grp.targets.empty() || grp.expected_target_count == 0 ||
        grp.targets.size() != grp.expected_target_count) {
      if (out_backup_display)
        *out_backup_display = grp.backup_dir;
      return true;
    }
  }
  return false;
}

void ConfigurationCoordinator::ClearRecoveryRequired(
    const ConfigTarget& target) {
  const ConfigTarget canon = CanonicalizeConfigTarget(target);
  if (IsTargetInRecoveryGroup(canon)) {
    return;
  }
  recovery_required_targets_.erase(canon);
}

void ConfigurationCoordinator::MarkRecoveryGroup(const RecoveryGroup& group) {
  if (group.group_id.empty())
    return;
  RecoveryGroup stored = group;
  stored.resolved = false;
  stored.targets.clear();
  for (const auto& t : group.targets) {
    if (!IsAllowedConfigTarget(t))
      continue;
    const ConfigTarget canon = CanonicalizeConfigTarget(t);
    stored.targets.push_back(canon);
    recovery_required_targets_[canon] = group.backup_dir;
    InvalidateTarget(canon);
  }
  recovery_groups_[stored.group_id] = std::move(stored);
}

bool ConfigurationCoordinator::IsTargetInRecoveryGroup(
    const ConfigTarget& target,
    std::string* out_group_id) const {
  const ConfigTarget canon = CanonicalizeConfigTarget(target);
  for (const auto& [gid, grp] : recovery_groups_) {
    if (grp.resolved)
      continue;
    for (const auto& gt : grp.targets) {
      if (gt == canon) {
        if (out_group_id)
          *out_group_id = gid;
        return true;
      }
    }
  }
  return false;
}

std::optional<RecoveryGroup> ConfigurationCoordinator::FindRecoveryGroup(
    const std::string& group_id) const {
  const auto it = recovery_groups_.find(group_id);
  if (it == recovery_groups_.end())
    return std::nullopt;
  return it->second;
}

std::vector<RecoveryGroup> ConfigurationCoordinator::ActiveRecoveryGroups()
    const {
  std::vector<RecoveryGroup> out;
  for (const auto& [gid, grp] : recovery_groups_) {
    if (!grp.resolved)
      out.push_back(grp);
  }
  return out;
}

void ConfigurationCoordinator::ClearRecoveryGroup(const std::string& group_id) {
  const auto it = recovery_groups_.find(group_id);
  if (it == recovery_groups_.end())
    return;
  const std::vector<ConfigTarget> targets = it->second.targets;
  recovery_groups_.erase(it);
  for (const auto& t : targets) {
    if (!IsTargetInRecoveryGroup(t)) {
      recovery_required_targets_.erase(t);
    }
  }
}

bool ConfigurationCoordinator::BeginDraftSet(
    const std::string& owner_workspace,
    const std::vector<DraftAcquireItem>& items,
    std::map<ConfigTarget, std::string>* out_draft_tokens,
    ConfigTarget* out_failed_target,
    std::string* out_conflicting_workspace) {
  if (out_draft_tokens)
    out_draft_tokens->clear();
  if (out_failed_target)
    *out_failed_target = {};
  if (out_conflicting_workspace)
    out_conflicting_workspace->clear();

  // Deduplicate and sort in canonical ConfigTarget order.
  std::map<ConfigTarget, std::string> ordered;
  for (const auto& item : items) {
    if (!IsAllowedConfigTarget(item.target)) {
      if (out_failed_target)
        *out_failed_target = item.target;
      return false;
    }
    ordered[CanonicalizeConfigTarget(item.target)] = item.revision_token;
  }

  // Preflight every target before acquiring any new lock.
  std::vector<ConfigTarget> to_acquire;
  std::map<ConfigTarget, std::string> result_tokens;
  for (const auto& [canon, rev_tok] : ordered) {
    auto existing = FindDraftForTarget(canon);
    if (existing.has_value() && existing->owner_workspace == owner_workspace) {
      result_tokens[canon] = existing->draft_token;
      continue;
    }
    if (!ValidateRevision(canon, rev_tok) || IsRecoveryRequired(canon)) {
      if (out_failed_target)
        *out_failed_target = canon;
      return false;
    }
    std::string conflict_ws;
    if (IsTargetLockedByOtherWorkspace(canon, owner_workspace, &conflict_ws)) {
      if (out_failed_target)
        *out_failed_target = canon;
      if (out_conflicting_workspace)
        *out_conflicting_workspace = std::move(conflict_ws);
      return false;
    }
    to_acquire.push_back(canon);
  }

  // Acquire missing targets, rolling back ONLY newly acquired drafts on failure.
  std::vector<std::string> newly_acquired;
  for (const auto& canon : to_acquire) {
    std::string tok;
    std::string conflict_ws;
    if (!BeginDraft(owner_workspace, canon, ordered[canon], &tok,
                    &conflict_ws)) {
      for (const auto& undo_tok : newly_acquired) {
        DiscardDraft(undo_tok);
      }
      if (out_failed_target)
        *out_failed_target = canon;
      if (out_conflicting_workspace)
        *out_conflicting_workspace = std::move(conflict_ws);
      return false;
    }
    newly_acquired.push_back(tok);
    result_tokens[canon] = std::move(tok);
  }

  if (out_draft_tokens)
    *out_draft_tokens = std::move(result_tokens);
  return true;
}

void ConfigurationCoordinator::SetSelectedSchemaId(
    const std::string& schema_id) {
  if (schema_id.empty() ||
      IsAllowedConfigTarget(ConfigTarget{ConfigTargetKind::kSchema, schema_id})) {
    selected_schema_id_ = schema_id;
  }
}

bool ConfigurationCoordinator::HasAnyDirtyDraft() const {
  for (const auto& [tok, draft] : drafts_by_token_) {
    if (draft.dirty)
      return true;
  }
  return false;
}

void ConfigurationCoordinator::RegisterExternalDirtyChecker(
    const std::string& workspace_name,
    std::function<bool(const ConfigTarget&)> checker) {
  if (checker) {
    external_dirty_checkers_.emplace_back(workspace_name, std::move(checker));
  }
}

bool ConfigurationCoordinator::IsTargetLockedByOtherWorkspace(
    const ConfigTarget& target,
    const std::string& requesting_workspace,
    std::string* out_owner_workspace) const {
  const auto dit = draft_token_by_target_.find(target);
  if (dit != draft_token_by_target_.end()) {
    const auto it = drafts_by_token_.find(dit->second);
    if (it != drafts_by_token_.end() &&
        it->second.owner_workspace != requesting_workspace &&
        it->second.dirty) {
      if (out_owner_workspace)
        *out_owner_workspace = it->second.owner_workspace;
      return true;
    }
  }
  for (const auto& [ws, fn] : external_dirty_checkers_) {
    if (ws != requesting_workspace && fn && fn(target)) {
      if (out_owner_workspace)
        *out_owner_workspace = ws;
      return true;
    }
  }
  return false;
}

bool ConfigurationCoordinator::BeginDraft(
    const std::string& owner_workspace,
    const ConfigTarget& target,
    const std::string& revision_token,
    std::string* out_draft_token,
    std::string* out_conflicting_workspace) {
  if (out_draft_token)
    out_draft_token->clear();
  if (out_conflicting_workspace)
    out_conflicting_workspace->clear();

  if (!ValidateRevision(target, revision_token))
    return false;

  const ConfigTarget canon = CanonicalizeConfigTarget(target);
  if (IsRecoveryRequired(canon))
    return false;

  if (IsTargetLockedByOtherWorkspace(canon, owner_workspace,
                                     out_conflicting_workspace)) {
    return false;
  }

  // Replace any prior non-dirty or same-workspace draft for this target.
  const auto existing_it = draft_token_by_target_.find(canon);
  if (existing_it != draft_token_by_target_.end()) {
    drafts_by_token_.erase(existing_it->second);
    draft_token_by_target_.erase(existing_it);
  }

  std::string token;
  if (!GenerateCsprngSessionToken("dft_", fail_rng_for_test_, &token)) {
    return false;
  }

  ActiveTargetDraft draft;
  draft.draft_token = token;
  draft.owner_workspace = owner_workspace;
  draft.target = canon;
  draft.revision_token = revision_token;
  draft.sequence = 1;
  draft.dirty = false;

  drafts_by_token_[token] = draft;
  draft_token_by_target_[canon] = token;
  if (out_draft_token)
    *out_draft_token = std::move(token);
  return true;
}

bool ConfigurationCoordinator::MarkDraftDirty(const std::string& draft_token,
                                              bool dirty) {
  const auto it = drafts_by_token_.find(draft_token);
  if (it == drafts_by_token_.end())
    return false;
  it->second.dirty = dirty;
  ++it->second.sequence;
  return true;
}

bool ConfigurationCoordinator::DiscardDraft(const std::string& draft_token) {
  const auto it = drafts_by_token_.find(draft_token);
  if (it == drafts_by_token_.end())
    return false;
  draft_token_by_target_.erase(it->second.target);
  drafts_by_token_.erase(it);
  return true;
}

void ConfigurationCoordinator::DiscardWorkspaceDrafts(
    const std::string& owner_workspace) {
  for (auto it = drafts_by_token_.begin(); it != drafts_by_token_.end();) {
    if (it->second.owner_workspace == owner_workspace) {
      draft_token_by_target_.erase(it->second.target);
      it = drafts_by_token_.erase(it);
    } else {
      ++it;
    }
  }
}

std::optional<ActiveTargetDraft> ConfigurationCoordinator::FindDraft(
    const std::string& draft_token) const {
  const auto it = drafts_by_token_.find(draft_token);
  if (it == drafts_by_token_.end())
    return std::nullopt;
  return it->second;
}

std::optional<ActiveTargetDraft> ConfigurationCoordinator::FindDraftForTarget(
    const ConfigTarget& target) const {
  const auto dit = draft_token_by_target_.find(target);
  if (dit == draft_token_by_target_.end())
    return std::nullopt;
  return FindDraft(dit->second);
}

bool ConfigurationCoordinator::ParsePositiveUint64(const std::wstring& text,
                                                   uint64_t* out) {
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

bool ConfigurationCoordinator::WideToAsciiStrict(const std::wstring& w,
                                                 std::string* out,
                                                 size_t max_len) {
  if (!out)
    return false;
  out->clear();
  if (w.empty() || w.size() > max_len)
    return false;
  for (wchar_t ch : w) {
    if (ch < 0x20 || ch >= 0x7F)
      return false;
    out->push_back(static_cast<char>(ch));
  }
  return true;
}

std::wstring ConfigurationCoordinator::Utf8ToWide(const std::string& utf8) {
  if (utf8.empty())
    return {};
  const int n = ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(),
                                      static_cast<int>(utf8.size()), nullptr, 0);
  if (n <= 0)
    return {};
  std::wstring out(static_cast<size_t>(n), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                        &out[0], n);
  return out;
}

std::string ConfigurationCoordinator::WideToUtf8(const std::wstring& w) {
  if (w.empty())
    return {};
  const int n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(),
                                      static_cast<int>(w.size()), nullptr, 0,
                                      nullptr, nullptr);
  if (n <= 0)
    return {};
  std::string out(static_cast<size_t>(n), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        &out[0], n, nullptr, nullptr);
  return out;
}

std::wstring ConfigurationCoordinator::AsciiToWide(const std::string& s) {
  std::wstring out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    out.push_back(c < 128u ? static_cast<wchar_t>(c) : L'?');
  }
  return out;
}

}  // namespace hare
