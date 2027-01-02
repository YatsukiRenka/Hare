// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "CustomYamlPatch.h"
#include "SettingsConfiguration.h"
#include "SkinStore.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace hare {

// Unpadded Base64URL (RFC 4648 Section 5) encoding and decoding.
std::string EncodeBase64Url(const uint8_t* data, size_t size);
bool DecodeBase64Url(const std::string& encoded, std::vector<uint8_t>* out);

// Computes 1-based pagination slice [out_start, out_end) and total_pages.
struct PageSlice {
  size_t page = 1;
  size_t total_pages = 1;
  size_t total_items = 0;
  size_t start = 0;
  size_t end = 0;
};

PageSlice ComputePageSlice(size_t total_items,
                           uint64_t requested_page,
                           size_t page_size);

struct ActiveTargetDraft {
  std::string draft_token;
  std::string owner_workspace;  // e.g. "plugins", "symbols", "schemas", "appearance", "general"
  ConfigTarget target;
  std::string revision_token;
  uint64_t sequence = 0;
  bool dirty = false;
};

struct RecoveryGroup {
  std::string group_id;
  std::wstring manifest_path;
  std::wstring backup_dir;
  std::vector<ConfigTarget> targets;
  bool corrupt = false;
  size_t expected_target_count = 0;
  std::string manifest_sha256;
  std::string diagnostic;
  bool resolved = false;
};

// Shared Stage 9 coordinator for:
// - Per-target-file single writable draft rule (SPEC-STAGE9 §3.3).
// - CSPRNG-only session-bound revision & draft tokens (no weak fallback).
// - Cross-workspace invalidation notifications (`config.invalidated`).
class ConfigurationCoordinator {
 public:
  using InvalidateCallback =
      std::function<void(const std::vector<ConfigTarget>& changed_targets,
                         uint64_t generation)>;

  ConfigurationCoordinator() = default;
  ~ConfigurationCoordinator() = default;

  ConfigurationCoordinator(const ConfigurationCoordinator&) = delete;
  ConfigurationCoordinator& operator=(const ConfigurationCoordinator&) = delete;

  void SetFailRngForTest(bool fail) { fail_rng_for_test_ = fail; }
  void AddInvalidateListener(InvalidateCallback cb);

  // Issues a CSPRNG session revision token bound to `target`.
  bool IssueRevision(const ConfigTarget& target,
                     const weasel::FileHashSnapshot& file_snapshot,
                     const std::string& sha256,
                     uint64_t dependency_fingerprint,
                     DocumentRevision* out_revision);

  bool ValidateRevision(const ConfigTarget& target,
                        const std::string& revision_token,
                        DocumentRevision* out_revision = nullptr) const;

  void InvalidateTarget(const ConfigTarget& target);
  void InvalidateAll(const std::vector<ConfigTarget>& changed_targets = {});

  // Per-target persistent recovery_required lock (H10). Once marked, ALL
  // automatic writes/drafts targeting this file are rejected until explicit
  // user reconcile/reload clears it.
  void MarkRecoveryRequired(const ConfigTarget& target,
                            const std::wstring& backup_display);
  bool IsRecoveryRequired(const ConfigTarget& target,
                          std::wstring* out_backup_display = nullptr) const;
  void ClearRecoveryRequired(const ConfigTarget& target);

  // Multi-target recovery group tracking (SPEC-shortcuts.md §6.6). A target
  // belonging to an unresolved recovery group cannot be cleared unilaterally.
  void MarkRecoveryGroup(const RecoveryGroup& group);
  bool IsTargetInRecoveryGroup(const ConfigTarget& target,
                               std::string* out_group_id = nullptr) const;
  std::optional<RecoveryGroup> FindRecoveryGroup(
      const std::string& group_id) const;
  std::vector<RecoveryGroup> ActiveRecoveryGroups() const;
  void ClearRecoveryGroup(const std::string& group_id);

  // Shared active selected schema across Plugins and General Settings (M10).
  void SetSelectedSchemaId(const std::string& schema_id);
  std::string SelectedSchemaId() const { return selected_schema_id_; }

  // Per-target-file single writable draft lock.
  // Returns true and outputs `draft_token` iff no other workspace currently
  // holds a dirty/active writable draft for `target` and target is not
  // recovery-locked.
  bool BeginDraft(const std::string& owner_workspace,
                  const ConfigTarget& target,
                  const std::string& revision_token,
                  std::string* out_draft_token,
                  std::string* out_conflicting_workspace = nullptr);

  struct DraftAcquireItem {
    ConfigTarget target;
    std::string revision_token;
  };

  // Atomically acquires missing drafts for all requested targets in canonical
  // order. Reuses existing same-owner drafts. On any failure, rolls back ONLY
  // drafts newly acquired by this call without disturbing pre-existing drafts.
  bool BeginDraftSet(const std::string& owner_workspace,
                     const std::vector<DraftAcquireItem>& items,
                     std::map<ConfigTarget, std::string>* out_draft_tokens,
                     ConfigTarget* out_failed_target = nullptr,
                     std::string* out_conflicting_workspace = nullptr);

  bool MarkDraftDirty(const std::string& draft_token, bool dirty);
  bool DiscardDraft(const std::string& draft_token);
  void DiscardWorkspaceDrafts(const std::string& owner_workspace);

  std::optional<ActiveTargetDraft> FindDraft(
      const std::string& draft_token) const;
  std::optional<ActiveTargetDraft> FindDraftForTarget(
      const ConfigTarget& target) const;
  bool HasAnyDirtyDraft() const;

  // External dirty-state queries (e.g. Stage 8 symbols workspace targeting a
  // schema custom.yaml or Skin workspace targeting weasel.custom.yaml).
  void RegisterExternalDirtyChecker(
      const std::string& workspace_name,
      std::function<bool(const ConfigTarget&)> checker);
  bool IsTargetLockedByOtherWorkspace(
      const ConfigTarget& target,
      const std::string& requesting_workspace,
      std::string* out_owner_workspace = nullptr) const;

  uint64_t Generation() const { return generation_; }

  // Strict positive decimal uint64 parser shared across Stage 9 panels.
  static bool ParsePositiveUint64(const std::wstring& text, uint64_t* out);
  static bool WideToAsciiStrict(const std::wstring& w,
                                std::string* out,
                                size_t max_len = 128u);
  static std::wstring Utf8ToWide(const std::string& utf8);
  static std::string WideToUtf8(const std::wstring& w);
  static std::wstring AsciiToWide(const std::string& s);

 private:
  static constexpr size_t kMaxValidRevisionsPerTarget = 16u;

  bool fail_rng_for_test_ = false;
  uint64_t generation_ = 1;
  std::string selected_schema_id_;
  std::map<ConfigTarget, std::vector<DocumentRevision>> revisions_;
  std::map<std::string, ActiveTargetDraft> drafts_by_token_;
  std::map<ConfigTarget, std::string> draft_token_by_target_;
  std::map<ConfigTarget, std::wstring> recovery_required_targets_;
  std::map<std::string, RecoveryGroup> recovery_groups_;
  std::vector<std::pair<std::string, std::function<bool(const ConfigTarget&)>>>
      external_dirty_checkers_;
  std::vector<InvalidateCallback> invalidate_listeners_;
};

}  // namespace hare
