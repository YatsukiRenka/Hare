// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <windows.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hare {

// 1.5 MiB internal safety ceiling for both UTF-8 and UTF-16LE (including NUL
// terminator), safely below WebView2 NavigateToString's 2 MiB limit.
constexpr size_t kSettingsDocumentMaxBytes = 1536u * 1024u;

enum class SettingsDocumentError {
  kOk = 0,
  kMissingResource,
  kInvalidUtf8,
  kEmbeddedNul,
  kMissingMarker,
  kDuplicateMarker,
  kUnresolvedMarker,
  kSizeLimitExceeded,
  kUtf16ConversionFailed,
};

struct SettingsPageSize {
  bool valid_utf8 = false;
  size_t utf8_bytes = 0;
  size_t utf16_code_units = 0;
  // Byte length of UTF-16LE representation including 2-byte NUL terminator.
  size_t utf16le_bytes = 0;
};

struct SettingsResourceEntry {
  std::string name;
  std::string marker;
  std::string content;
};

struct SettingsResourceProvider {
  std::string shell_name = "settings.html";
  std::string shell_html;
  std::vector<SettingsResourceEntry> substitutions;
  size_t max_bytes = kSettingsDocumentMaxBytes;
};

struct SettingsPageResult {
  bool ok = false;
  SettingsDocumentError error = SettingsDocumentError::kOk;
  std::string error_detail;
  std::string utf8;
  std::wstring utf16;
  SettingsPageSize size;
  std::vector<std::pair<std::string, size_t>> resource_sizes;
};

const char* SettingsDocumentErrorCode(SettingsDocumentError err);

// Validates UTF-8 (rejecting embedded NULs and invalid sequences) and measures
// final UTF-8 and UTF-16LE (including terminator) byte sizes.
SettingsPageSize MeasureSettingsDocument(std::string_view utf8);

// Generalized embedded settings document assembler:
// - Validates every resource is non-empty, NUL-free, valid UTF-8.
// - Verifies every declared marker appears strictly once in substitution order.
// - Rejects any unresolved placeholder markers remaining after substitution.
// - Enforces `provider.max_bytes` (default 1.5 MiB) on both UTF-8 and UTF-16LE.
SettingsPageResult AssembleSettingsDocument(
    const SettingsResourceProvider& provider);

// Loads a UTF-8 RCDATA resource from the given module (or current executable
// when module == nullptr).
bool LoadEmbeddedResourceUtf8(UINT resource_id,
                              std::string* out_utf8,
                              HMODULE module = nullptr);

// Loads and assembles all production settings RCDATA resources (200..212).
SettingsPageResult LoadProductionSettingsDocument(HMODULE module = nullptr);

}  // namespace hare
