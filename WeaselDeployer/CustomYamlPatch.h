// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "../RimeWithWeasel/SkinYaml.h"

#include <rime_api.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace hare {

constexpr size_t kCustomYamlMaxBytes = 256u * 1024u;
constexpr int kCustomYamlMaxDepth = 16;
constexpr int kCustomYamlMaxScalars = 4096;

enum class ConfigTargetKind {
  kDefault = 0,
  kWeasel,
  kSchema,
};

// Returns canonical ASCII-lowercase form of a valid schema ID (Windows
// ordinal case-insensitive key canonicalization).
std::string CanonicalizeConfigTargetSchemaId(std::string_view schema_id);

struct ConfigTarget {
  ConfigTargetKind kind = ConfigTargetKind::kDefault;
  std::string schema_id;

  bool operator==(const ConfigTarget& other) const {
    if (kind != other.kind)
      return false;
    if (kind != ConfigTargetKind::kSchema)
      return true;
    return CanonicalizeConfigTargetSchemaId(schema_id) ==
           CanonicalizeConfigTargetSchemaId(other.schema_id);
  }
  bool operator<(const ConfigTarget& other) const {
    if (kind != other.kind)
      return static_cast<int>(kind) < static_cast<int>(other.kind);
    if (kind != ConfigTargetKind::kSchema)
      return false;
    return CanonicalizeConfigTargetSchemaId(schema_id) <
           CanonicalizeConfigTargetSchemaId(other.schema_id);
  }
};

// Returns canonicalized ConfigTarget (empty schema_id for non-schema targets,
// ASCII-lowercased schema_id for schema targets).
ConfigTarget CanonicalizeConfigTarget(const ConfigTarget& target);

// Returns true iff `target` is in the strict Stage 9 allowlist:
// default.custom.yaml, weasel.custom.yaml, or <safe_schema_id>.custom.yaml.
bool IsAllowedConfigTarget(const ConfigTarget& target);

// Returns canonical display filename (e.g. "default.custom.yaml"). Empty if
// invalid.
std::string ConfigTargetFilename(const ConfigTarget& target);

// Resolves the exact target path under `user_dir`, returning empty path if
// invalid or unsafe.
std::filesystem::path ResolveConfigTargetPath(
    const std::filesystem::path& user_dir,
    const ConfigTarget& target);

struct CustomYamlValidationResult {
  bool ok = false;
  std::string code;  // "ok", "validation_failed", "unsupported_yaml"
  size_t line = 0;   // 1-based line when available
  size_t column = 0; // 1-based column when available
  std::string diagnostic;
};

// Validates a custom YAML document with strict libyaml bounds (256 KiB, depth
// 16, 4096 scalars, single document, UTF-8 with optional BOM, zero NULs, no
// duplicate keys, aliases, explicit tags, merge keys, or non-scalar keys) and
// optionally runs librime config_init + config_load_string + config_close.
CustomYamlValidationResult ValidateCustomYaml(std::string_view bytes,
                                              ConfigTargetKind target_kind,
                                              RimeApi* rime = nullptr);

enum class PatchValueKind {
  kNull = 0,
  kBool,
  kInt,
  kString,
  kRawYaml,
};

enum class PatchOpKind {
  kSetPatchValue = 0,
  kRemovePatchKey,
  kSetTopLevelRawYaml,
  kRemoveTopLevelKey,
};

struct PatchOp {
  PatchOpKind kind = PatchOpKind::kSetPatchValue;
  std::string key;
  PatchValueKind value_kind = PatchValueKind::kNull;
  std::string value;
  bool bool_value = false;
  int64_t int_value = 0;

  static PatchOp SetPatchNull(std::string key) {
    PatchOp op;
    op.kind = PatchOpKind::kSetPatchValue;
    op.key = std::move(key);
    op.value_kind = PatchValueKind::kNull;
    return op;
  }
  static PatchOp SetPatchBool(std::string key, bool v) {
    PatchOp op;
    op.kind = PatchOpKind::kSetPatchValue;
    op.key = std::move(key);
    op.value_kind = PatchValueKind::kBool;
    op.bool_value = v;
    return op;
  }
  static PatchOp SetPatchInt(std::string key, int64_t v) {
    PatchOp op;
    op.kind = PatchOpKind::kSetPatchValue;
    op.key = std::move(key);
    op.value_kind = PatchValueKind::kInt;
    op.int_value = v;
    return op;
  }
  static PatchOp SetPatchString(std::string key, std::string v) {
    PatchOp op;
    op.kind = PatchOpKind::kSetPatchValue;
    op.key = std::move(key);
    op.value_kind = PatchValueKind::kString;
    op.value = std::move(v);
    return op;
  }
  static PatchOp SetPatchRawYaml(std::string key, std::string raw_yaml) {
    PatchOp op;
    op.kind = PatchOpKind::kSetPatchValue;
    op.key = std::move(key);
    op.value_kind = PatchValueKind::kRawYaml;
    op.value = std::move(raw_yaml);
    return op;
  }
  static PatchOp RemovePatchKey(std::string key) {
    PatchOp op;
    op.kind = PatchOpKind::kRemovePatchKey;
    op.key = std::move(key);
    return op;
  }
  static PatchOp SetTopLevelRawYaml(std::string key, std::string raw_yaml) {
    PatchOp op;
    op.kind = PatchOpKind::kSetTopLevelRawYaml;
    op.key = std::move(key);
    op.value_kind = PatchValueKind::kRawYaml;
    op.value = std::move(raw_yaml);
    return op;
  }
  static PatchOp RemoveTopLevelKey(std::string key) {
    PatchOp op;
    op.kind = PatchOpKind::kRemoveTopLevelKey;
    op.key = std::move(key);
    return op;
  }
};

struct PatchPlan {
  ConfigTargetKind target_kind = ConfigTargetKind::kSchema;
  std::vector<PatchOp> ops;
};

enum class PatchStatus {
  kOk = 0,
  kUnchanged,
  kUnsupportedYaml,
  kValidationFailed,
  kConflict,
};

struct PatchResult {
  PatchStatus status = PatchStatus::kUnsupportedYaml;
  bool changed = false;
  std::string patched_yaml;
  std::string diagnostic;
  size_t error_line = 0;
  size_t error_column = 0;
};

enum class PatchKeyOwnershipState {
  kAbsent = 0,
  kDirectKey,
  kOverlapped,
  kUnsupportedYaml,
};

struct PatchOwnershipInfo {
  PatchKeyOwnershipState state = PatchKeyOwnershipState::kAbsent;
  weasel::SkinYamlNode value_node;
  std::string diagnostic;
};

// Inspects whether `patch_key` exists unambiguously under `patch:` or is
// overlapped by an ancestor/nested definition.
PatchOwnershipInfo InspectPatchOwnership(std::string_view original_utf8,
                                         std::string_view patch_key);

// Source-preserving editor for allowlisted *.custom.yaml documents.
// Preserves BOM, CRLF/LF, comments, untouched slices, flow and block mappings.
// Applies byte-offset edits in descending order, reparses the complete result
// with libyaml and optionally librime, and returns kUnchanged on no-op.
PatchResult PatchCustomYaml(std::string_view original_utf8,
                            const PatchPlan& plan,
                            RimeApi* rime = nullptr);

// Formats a YAML double-quoted scalar safely (escaping quotes, backslashes,
// and control characters).
std::string FormatYamlDoubleQuoted(std::string_view value);

// Losslessly reorders/updates an existing block or flow sequence under
// `patch:<patch_key>` (`schema_list` or `switcher/hotkeys`), preserving raw
// item YAML (comments, extra map keys, scalar quoting) for every kept entry
// and synthesizing YAML only for newly appended entries. Sets *out_supported
// to false when existing YAML structure cannot be losslessly owned.
bool BuildLosslessSequencePatchYaml(std::string_view original_utf8,
                                    std::string_view patch_key,
                                    const std::vector<std::string>& desired_keys,
                                    bool is_schema_list,
                                    std::string* out_raw_yaml,
                                    bool* out_supported,
                                    std::string* out_diagnostic = nullptr);

// Reusable lossless YAML span helpers shared with ShortcutYaml.
struct YamlTextEdit {
  size_t start = 0;
  size_t end = 0;
  std::string replacement;
};

struct YamlMappingEntrySpan {
  std::string key;
  weasel::SkinYamlSpan key_span;
  weasel::SkinYamlSpan value_span;
  const weasel::SkinYamlNode* value_node = nullptr;
};

std::string DetectYamlEol(std::string_view text);
size_t DetectYamlUtf8Bom(std::string_view text);
bool ApplyDescendingYamlEdits(std::string* text,
                              std::vector<YamlTextEdit> edits,
                              std::string* out_diag);
bool ExtractYamlMappingEntrySpans(
    const std::vector<weasel::SkinYamlEvent>& events,
    const weasel::SkinYamlNode& mapping_node,
    std::vector<YamlMappingEntrySpan>* out_entries);
size_t FindYamlNodeLastContentEndByte(
    const std::vector<weasel::SkinYamlEvent>& events,
    const weasel::SkinYamlNode& node);
bool ComputeYamlBlockEntryEraseSpan(
    std::string_view text,
    const std::vector<weasel::SkinYamlEvent>& events,
    const YamlMappingEntrySpan& entry,
    size_t* out_start,
    size_t* out_end);

}  // namespace hare
