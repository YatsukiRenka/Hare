// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "AdvancedSettings.h"
#include "ConfigurationPanel.h"
#include "SettingsDescriptors.h"
#include "SkinPanel.h"

#include <HareUserDirectory.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace hare {

// Strict allowlist validation for page->host Phase 9.4 bridge verbs:
// general.list, general.search, general.detail, general.begin, general.set,
// general.apply, text.open, text.read, text.begin, text.part, text.validate,
// text.apply, text.cancel.
bool ValidateGeneralVerbFields(const std::wstring& verb,
                               const SkinFields& fields,
                               std::string* out_error = nullptr);

struct GeneralPanelHostCallbacks {
  std::function<UserDirectoryResolution()> resolve_target_dir;
  std::function<UserDirectoryResolution()> resolve_live_target_dir;
  std::filesystem::path shared_dir;

  std::function<void(const std::wstring&)> post_message;

  // Worker job submission:
  // `job_mode`: 0 = kRimeRead (non-exclusive), 1 = kSettingsIo (non-exclusive),
  //             2 = kSettingsDeploy (exclusive).
  std::function<SkinWorkerSubmitStatus(int job_mode,
                                       std::function<void()> work,
                                       std::function<void(bool)> on_done)>
      submit_worker_job;
  std::function<bool()> is_host_busy;
  std::function<void(bool busy, const wchar_t* operation)> set_host_busy;

  // Worker-side operations.
  std::function<DescriptorCatalogSnapshot(const std::string& schema_id)>
      read_descriptors;
  std::function<GeneralApplyResult(const GeneralApplyRequest& req)>
      apply_general;
  std::function<AdvancedDocumentSnapshot(const ConfigTarget& target)>
      open_text_document;
  std::function<AdvancedTextValidationResult(std::string_view proposed,
                                             std::string_view original,
                                             const ConfigTarget& target)>
      validate_text;
  std::function<AdvancedTextApplyResult(const AdvancedTextApplyRequest& req)>
      apply_text;

  // UI-thread notifications & test hooks.
  std::function<void(const ConfigTarget& target)> on_config_committed;
  std::function<uint64_t()> now_ms;
  bool synchronous_workers_for_test = false;
  bool fail_rng_for_test = false;
};

// Native UI-thread controller for Phase 9.4 General Settings (`常用与搜索`)
// and Allowlisted Chunked Advanced Text Editor (`高级文本`).
class GeneralPanelController {
 public:
  GeneralPanelController(GeneralPanelHostCallbacks callbacks,
                         ConfigurationCoordinator* coordinator = nullptr);
  ~GeneralPanelController();

  GeneralPanelController(const GeneralPanelController&) = delete;
  GeneralPanelController& operator=(const GeneralPanelController&) = delete;

  // Returns true if the message belongs to `general.*` or `text.*` and was
  // handled.
  bool HandleMessage(const std::wstring& raw_message);

  // Handles `config.discard` if `draft_token` is owned by this controller.
  bool TryDiscardDraft(uint64_t request_id, const std::string& draft_token);

  void Shutdown();
  void InvalidateCache(bool preserve_dirty_drafts = false,
                       std::optional<ConfigTarget> mutated_target =
                           std::nullopt);

  bool HasDirtyDraft() const;
  std::string ActiveGeneralDraftToken() const { return general_draft_token_; }
  std::string ActiveTextUploadToken() const {
    return text_upload_.IsActive() ? text_upload_.UploadToken() : std::string();
  }
  std::string LatestRevisionFor(const ConfigTarget& target) const;
  std::string ActiveDocumentToken() const { return active_doc_token_; }

 private:
  struct GeneralDraftState {
    std::string draft_token;
    std::string revision_token;
    ConfigTarget target;
    GeneralOverrideMap overrides;
  };

  void HandleGeneralList(uint64_t request_id, const SkinFields& fields);
  void HandleGeneralSearch(uint64_t request_id, const SkinFields& fields);
  void HandleGeneralDetail(uint64_t request_id, const SkinFields& fields);
  void HandleGeneralBegin(uint64_t request_id, const SkinFields& fields);
  void HandleGeneralSet(uint64_t request_id, const SkinFields& fields);
  void HandleGeneralApply(uint64_t request_id, const SkinFields& fields);

  void HandleTextOpen(uint64_t request_id, const SkinFields& fields);
  void HandleTextRead(uint64_t request_id, const SkinFields& fields);
  void HandleTextDirty(uint64_t request_id, const SkinFields& fields);
  void HandleTextBegin(uint64_t request_id, const SkinFields& fields);
  void HandleTextPart(uint64_t request_id, const SkinFields& fields);
  void HandleTextValidate(uint64_t request_id, const SkinFields& fields);
  void HandleTextApply(uint64_t request_id, const SkinFields& fields);
  void HandleTextCancel(uint64_t request_id, const SkinFields& fields);

  void PostDescriptorPage(const wchar_t* reply_verb,
                          uint64_t request_id,
                          const std::vector<const SettingDescriptor*>& items,
                          uint64_t page);
  void PostConfigResult(uint64_t request_id,
                        const wchar_t* operation,
                        bool ok,
                        const wchar_t* code,
                        const std::string& phase = {},
                        const std::string& revision = {},
                        const std::wstring& backup_display = {},
                        bool rolled_back = false,
                        bool recovery_required = false,
                        bool reload_pending = false,
                        bool reload_failed = false,
                        const std::string& diagnostic = {},
                        size_t err_line = 0,
                        size_t err_col = 0,
                        bool post_publish_conflict = false,
                        const std::string& recovery_target = {});
  void PostProtocolError(uint64_t request_id, const std::wstring& verb);
  bool HasDirtyGeneralDraft() const;
  void ClearGeneralDraft();
  void ClearTextUpload();
  uint64_t NowMs() const;

  SkinWorkerSubmitStatus SubmitJob(int job_mode,
                                   std::function<void()> work,
                                   std::function<void(bool)> on_done);

  GeneralPanelHostCallbacks callbacks_;
  std::unique_ptr<ConfigurationCoordinator> owned_coordinator_;
  ConfigurationCoordinator* coordinator_ = nullptr;
  std::shared_ptr<std::atomic<bool>> alive_;

  bool catalog_loaded_ = false;
  DescriptorCatalogSnapshot catalog_;
  std::map<ConfigTarget, std::string> target_revisions_;

  std::string general_draft_token_;
  GeneralDraftState general_draft_;

  // Active opened advanced document & upload state.
  std::string active_doc_token_;
  std::string active_doc_revision_;
  AdvancedDocumentSnapshot active_doc_;
  std::string text_draft_token_;
  bool text_dirty_ = false;
  ChunkedTextUpload text_upload_;
};

}  // namespace hare
