// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "CustomYamlPatch.h"
#include "SettingsDeployment.h"

#include <rime_api.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace hare {

struct SchemaTarget {
  std::string schema_id;
  std::string display_name;
  std::filesystem::path source_path;
  uint64_t catalog_generation = 0;
};

struct DocumentRevision {
  std::string token;
  ConfigTarget target;
  weasel::FileHashSnapshot file_snapshot;
  std::string sha256;
  uint64_t deployed_generation = 0;
  uint64_t dependency_fingerprint = 0;
};

struct CustomDocumentSnapshot {
  bool ok = false;
  ConfigTarget target;
  std::string display_filename;
  weasel::FileHashSnapshot file_snapshot;
  std::string sha256;
  std::string utf8_bytes;
  bool has_bom = false;
  std::string eol = "\r\n";
  bool editable = true;
  std::string diagnostic;
};

struct SchemaCatalogResult {
  bool ok = false;
  std::string error_code;
  std::vector<SchemaTarget> schemas;
  std::string selected_schema_id;
  uint64_t catalog_generation = 0;
};

// Strictly CSPRNG-only session token generator via BCryptGenRandom.
// Never falls back to PID/ticks/counters; returns false on RNG failure so
// callers block writes rather than issuing predictable tokens.
bool GenerateCsprngSessionToken(const char* prefix,
                                bool fail_for_test,
                                std::string* out_token);

// Validates that an opaque token has safe ASCII token syntax.
bool IsValidOpaqueSessionToken(const std::string& token,
                               size_t min_len = 16u,
                               size_t max_len = 64u);

// Enumerates enabled schemas via RimeApi::get_schema_list and selects the
// active editing target per SPEC-STAGE9 §5.4:
// 1. Enumerate effective enabled schemas via get_schema_list.
// 2. If switcher/fix_schema_list_order is true, pick first enabled schema.
// 3. Otherwise prefer valid user.yaml var/previously_selected_schema.
// 4. Fall back to first enabled schema.
SchemaCatalogResult ReadSchemaCatalog(RimeApi* rime,
                                      const std::filesystem::path& user_dir,
                                      const std::filesystem::path& shared_dir,
                                      uint64_t catalog_generation = 1);

// Reads an allowlisted custom document snapshot without creating absent files.
CustomDocumentSnapshot ReadCustomDocumentSnapshot(
    const std::filesystem::path& user_dir,
    const ConfigTarget& target);

}  // namespace hare
