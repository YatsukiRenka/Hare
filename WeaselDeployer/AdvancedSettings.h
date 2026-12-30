// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "CustomYamlPatch.h"
#include "SettingsConfiguration.h"
#include "SettingsDeployment.h"

#include <rime_api.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace hare {

// SPEC-STAGE9 §12.4 chunked Base64URL transfer limits for Advanced Text Editor.
constexpr size_t kAdvancedRawChunkMaxBytes = 3072u;
constexpr size_t kAdvancedDocumentMaxBytes = kCustomYamlMaxBytes;  // 262,144 B
constexpr size_t kAdvancedMaxChunks = 86u;
constexpr uint64_t kAdvancedUploadExpiryMs = 5u * 60u * 1000u;

struct AdvancedDocumentSnapshot {
  bool ok = false;
  std::string code;
  std::string diagnostic;
  ConfigTarget target;
  std::string display_filename;
  weasel::FileHashSnapshot file_snapshot;
  std::string sha256;
  std::string raw_bytes;
  uint64_t actual_file_size = 0;
  bool has_bom = false;
  std::string eol = "\r\n";  // "\r\n", "\n", or "mixed"
  bool editable = true;
  bool oversized_readonly = false;
  bool has_managed_regions = false;
  bool initial_syntax_invalid = false;
  size_t initial_error_line = 0;
  size_t initial_error_column = 0;
  std::string initial_error_diagnostic;
};

struct AdvancedTextValidationResult {
  bool ok = false;
  std::string code;  // "ok", "validation_failed", "unsupported_yaml"
  size_t line = 0;   // 1-based
  size_t column = 0; // 1-based
  std::string diagnostic;
  bool empty_transition_warning = false;
  bool managed_region_warning = false;
  std::string sha256;
};

struct AdvancedTextApplyRequest {
  std::filesystem::path user_dir;
  std::filesystem::path shared_dir;
  ConfigTarget target;
  weasel::FileHashSnapshot expected_snapshot;
  std::string expected_sha256;
  std::string proposed_bytes;
  bool confirm_empty_transition = false;
  bool confirm_mixed_eol_normalization = false;
};

struct AdvancedTextApplyResult {
  ConfigTransactionCode code = ConfigTransactionCode::kDeployFailedRolledBack;
  std::string phase;
  std::string diagnostic;
  size_t error_line = 0;
  size_t error_column = 0;
  std::filesystem::path backup_dir;
  std::filesystem::path backup_file;
  weasel::FileHashSnapshot final_snapshot;
  std::string final_sha256;
  bool final_snapshot_matches_published = true;
  bool rolled_back = false;
  bool recovery_required = false;
  bool reload_pending = false;
  bool reload_failed = false;

  bool Succeeded() const {
    return code == ConfigTransactionCode::kOk ||
           code == ConfigTransactionCode::kUnchanged ||
           code == ConfigTransactionCode::kSavedPendingReload ||
           code == ConfigTransactionCode::kReloadFailed;
  }
};

// Opens an allowlisted custom YAML file (`default.custom.yaml`,
// `weasel.custom.yaml`, or `<validated_schema>.custom.yaml`) without creating
// absent files. Files > 256 KiB open in read-only diagnostic mode without
// altering disk; initially malformed files remain safely editable for repair.
AdvancedDocumentSnapshot OpenAdvancedDocument(
    const std::filesystem::path& user_dir,
    const ConfigTarget& target,
    RimeApi* rime = nullptr);

// Validates proposed raw text bytes with strict UTF-8, NUL-free, 256 KiB limit,
// libyaml 1-based line/column diagnostics, and librime pre-save parsing
// WITHOUT mutating disk.
AdvancedTextValidationResult ValidateAdvancedTextDraft(
    std::string_view proposed_bytes,
    std::string_view original_bytes,
    const ConfigTarget& target,
    RimeApi* rime = nullptr);

// Executes checked publication, backup, Rime deployment, verification,
// rollback, and recovery for a validated Advanced Text Editor upload.
AdvancedTextApplyResult ExecuteAdvancedTextApplyTransaction(
    const AdvancedTextApplyRequest& request,
    RimeApi* rime,
    const SettingsDeploymentHooks& hooks = {});

// Stateful chunked Base64URL upload assembler enforcing SPEC-STAGE9 §12.4:
// - Max raw chunk 3,072 bytes (<= 4,096 encoded chars)
// - Max document 262,144 bytes (256 KiB), max 86 chunks
// - Rejects gaps, overlaps, duplicates, invalid Base64URL, wrong offsets,
//   expiration (> 5 min), and post-commit/cancel replay.
class ChunkedTextUpload {
 public:
  bool Begin(std::string upload_token,
             std::string document_token,
             ConfigTarget target,
             std::string revision_token,
             size_t expected_bytes,
             uint64_t now_ms,
             std::string* out_error = nullptr);

  bool AppendPart(size_t offset,
                  std::string_view base64url_data,
                  uint64_t now_ms,
                  size_t* out_next_offset = nullptr,
                  bool* out_complete = nullptr,
                  std::string* out_error = nullptr);

  bool IsActive() const { return active_ && !consumed_; }
  bool IsComplete() const {
    return active_ && !consumed_ && received_bytes_ == expected_bytes_;
  }
  bool IsExpired(uint64_t now_ms) const;

  void BindValidation(std::string validation_token, std::string sha256);
  bool VerifyValidationToken(const std::string& validation_token,
                             const std::string& expected_revision,
                             uint64_t now_ms,
                             std::string* out_error = nullptr) const;
  void MarkConsumed();
  void Reset();

  const std::string& UploadToken() const { return upload_token_; }
  const std::string& DocumentToken() const { return document_token_; }
  const ConfigTarget& Target() const { return target_; }
  const std::string& RevisionToken() const { return revision_token_; }
  size_t ExpectedBytes() const { return expected_bytes_; }
  size_t ReceivedBytes() const { return received_bytes_; }
  const std::string& Bytes() const { return buffer_; }

 private:
  bool active_ = false;
  bool consumed_ = false;
  std::string upload_token_;
  std::string document_token_;
  ConfigTarget target_;
  std::string revision_token_;
  size_t expected_bytes_ = 0;
  size_t received_bytes_ = 0;
  size_t chunk_count_ = 0;
  uint64_t last_activity_ms_ = 0;
  std::string buffer_;
  std::string validation_token_;
  std::string validated_sha256_;
};

}  // namespace hare
