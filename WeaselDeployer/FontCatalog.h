// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace hare {

constexpr size_t kFontCatalogPageSize = 20u;
constexpr size_t kMaxFontExpressionBytes = 512u;

struct FontFamilyEntry {
  std::string token;
  std::wstring localized_name;
  std::wstring english_name;
};

struct FontPageResult {
  bool ok = false;
  uint64_t generation = 0;
  size_t page = 1;
  size_t total_pages = 1;
  size_t total_items = 0;
  std::vector<FontFamilyEntry> items;
  std::string diagnostic;
};

// Enumerates installed system font families via DirectWrite
// (IDWriteFactory::GetSystemFontCollection), resolving the user's default
// locale first, then en-us, then index 0, deduplicating with ordinal
// case-insensitive comparison, and sorting deterministically.
// Must run on a thread that manages its own COM/DWrite lifetime; releases all
// COM interfaces before returning.
bool EnumerateSystemFontsDirectWrite(std::vector<FontFamilyEntry>* out_families,
                                     bool check_for_updates = false,
                                     std::string* out_error = nullptr);

// Extracts the primary family name from a possibly compound Weasel font
// expression such as "Microsoft YaHei:bold:0:ffff, Segoe UI Emoji, Arial".
std::string ExtractPrimaryFontFamily(std::string_view expression);

// Replaces only the primary family name in the first comma-separated segment
// while preserving any `:style`, `:weight`, Unicode range modifiers, and all
// trailing fallback families.
std::string ReplacePrimaryFontFamilyPreservingCompound(
    std::string_view existing_expression,
    std::string_view new_primary_family);

// Validates UTF-8, length <= kMaxFontExpressionBytes, and absence of control
// characters or embedded NULs.
bool IsValidFontExpression(std::string_view expression);

// Worker-owned DirectWrite font catalog cache with injectable enumeration for
// deterministic testing and paginated substring search.
class FontCatalog {
 public:
  using EnumerateFn =
      std::function<bool(bool check_for_updates,
                         std::vector<FontFamilyEntry>* out_families,
                         std::string* out_error)>;

  explicit FontCatalog(EnumerateFn enumerator = {});
  ~FontCatalog() = default;

  FontCatalog(const FontCatalog&) = delete;
  FontCatalog& operator=(const FontCatalog&) = delete;

  // Loads system font families once per session unless `force_reload` is true
  // or `Invalidate()` was called (e.g. on WM_FONTCHANGE).
  bool EnsureLoaded(bool force_reload = false,
                    std::string* out_error = nullptr);

  void Invalidate();
  bool IsLoaded() const { return loaded_; }
  uint64_t Generation() const { return generation_; }
  size_t Count() const { return families_.size(); }

  // Searches localized and English family names (case-insensitive substring)
  // and returns a 1-based paginated slice.
  FontPageResult QueryPage(const std::wstring& query,
                           uint64_t page = 1,
                           size_t page_size = kFontCatalogPageSize) const;

  const FontFamilyEntry* FindByToken(const std::string& token) const;

 private:
  EnumerateFn enumerator_;
  bool loaded_ = false;
  uint64_t generation_ = 0;
  std::vector<FontFamilyEntry> families_;
};

}  // namespace hare
