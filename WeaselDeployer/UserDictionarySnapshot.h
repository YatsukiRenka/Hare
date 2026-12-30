// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace hare {

enum class SnapshotValidationError {
  kOk = 0,
  kEmptyInput,
  kTooLarge,
  kMissingTrailingNewline,
  kEmbeddedNul,
  kInvalidUtf8,
  kMalformedLineEnding,
  kMissingHeader,
  kInvalidMetadata,
  kDuplicateMetadata,
  kLateMetadata,
  kMissingRequiredMetadata,
  kInvalidDbType,
  kUnsafeDbName,
  kDbNameFilenameMismatch,
  kMalformedEntry,
};

struct SnapshotValidation {
  bool ok = false;
  SnapshotValidationError error = SnapshotValidationError::kOk;
  std::string db_name;
  std::string effective_db_name;
  std::string db_type;
  std::string rime_version;
  uint64_t tick = 0;
  std::string user_id;
  size_t entry_count = 0;

  bool is_empty_snapshot() const { return ok && entry_count == 0; }
};

// Strips a single trailing ".userdb" suffix (case-insensitive) when present.
std::string NormalizeSnapshotDbName(std::string_view raw_name);

// Checks whether a normalized dictionary name is safe as a single Windows/Rime
// database identifier (no separators, traversal, drive prefixes, reserved
// names, control characters, trailing dot/space, or ambiguous ".userdb"
// nesting).
bool IsSafeSnapshotDbName(std::string_view effective_name);

// Extracts the dictionary stem from a "*.userdb.txt" filename (ASCII/UTF-8
// case-insensitive suffix check). Returns false if the filename does not have a
// valid non-empty stem before ".userdb.txt".
bool ExtractSnapshotFilenameStem(std::wstring_view filename,
                                 std::string* out_stem_utf8);

// Strict native Rime user-dictionary snapshot validator shared by Cloud Sync
// and Stage 7 Local Import.
//
// When `expected_filename` is empty, validates structure and metadata without
// filename cross-checking (and without requiring safe db_name checks beyond
// Cloud Sync's rules unless `strict_import_checks` is true).
// When `strict_import_checks` is true (default for ValidateUserDictionarySnapshot),
// enforces safe effective `/db_name` and optional filename match.
SnapshotValidation ValidateUserDictionarySnapshot(
    std::string_view data,
    std::wstring_view expected_filename = {},
    bool strict_import_checks = true);

// Cloud Sync compatibility helper preserving the exact existing semantics of
// CloudSync.cpp's IsUserDictionarySnapshot().
bool IsUserDictionarySnapshot(std::string_view data);

}  // namespace hare
