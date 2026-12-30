// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "FontCatalog.h"

#include "ConfigurationPanel.h"

#include <dwrite.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <utility>

#pragma comment(lib, "dwrite.lib")

namespace hare {

namespace {

using Microsoft::WRL::ComPtr;

std::wstring TrimWhitespaceW(const std::wstring& s) {
  size_t start = 0;
  while (start < s.size() &&
         (s[start] == L' ' || s[start] == L'\t' || s[start] == L'\r' ||
          s[start] == L'\n')) {
    ++start;
  }
  size_t end = s.size();
  while (end > start &&
         (s[end - 1] == L' ' || s[end - 1] == L'\t' || s[end - 1] == L'\r' ||
          s[end - 1] == L'\n')) {
    --end;
  }
  return s.substr(start, end - start);
}

std::string_view TrimAsciiView(std::string_view s) {
  size_t start = 0;
  while (start < s.size() &&
         (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' ||
          s[start] == '\n')) {
    ++start;
  }
  size_t end = s.size();
  while (end > start &&
         (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' ||
          s[end - 1] == '\n')) {
    --end;
  }
  return s.substr(start, end - start);
}

std::wstring ToLowerUnicode(const std::wstring& s) {
  if (s.empty())
    return {};
  const int needed = ::LCMapStringEx(
      LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, s.data(),
      static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr, 0);
  if (needed <= 0) {
    std::wstring fallback = s;
    for (wchar_t& ch : fallback) {
      if (ch >= L'A' && ch <= L'Z')
        ch = static_cast<wchar_t>(ch - L'A' + L'a');
    }
    return fallback;
  }
  std::wstring out(static_cast<size_t>(needed), L'\0');
  ::LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, s.data(),
                  static_cast<int>(s.size()), &out[0], needed, nullptr, nullptr,
                  0);
  return out;
}

bool ExtractLocalizedName(IDWriteLocalizedStrings* names,
                          const wchar_t* locale_name,
                          bool fallback_first,
                          std::wstring* out) {
  if (!names || !out)
    return false;
  out->clear();
  UINT32 index = 0;
  BOOL exists = FALSE;
  if (locale_name && *locale_name != L'\0') {
    if (FAILED(names->FindLocaleName(locale_name, &index, &exists)))
      exists = FALSE;
  }
  if (!exists) {
    if (!fallback_first)
      return false;
    if (names->GetCount() == 0)
      return false;
    index = 0;
  }
  UINT32 length = 0;
  if (FAILED(names->GetStringLength(index, &length)) || length == 0)
    return false;
  std::wstring buf(static_cast<size_t>(length) + 1u, L'\0');
  if (FAILED(names->GetString(index, &buf[0], length + 1u)))
    return false;
  buf.resize(length);
  *out = TrimWhitespaceW(buf);
  return !out->empty();
}

int CompareOrdinalIgnoreCase(const std::wstring& a, const std::wstring& b) {
  return ::CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
                                static_cast<int>(b.size()), TRUE);
}

void NormalizeAndAssignTokens(std::vector<FontFamilyEntry>* families) {
  if (!families)
    return;
  // Remove empty entries.
  families->erase(
      std::remove_if(families->begin(), families->end(),
                     [](const FontFamilyEntry& e) {
                       return e.localized_name.empty();
                     }),
      families->end());

  // Sort deterministically by localized_name ordinal case-insensitive.
  std::sort(families->begin(), families->end(),
            [](const FontFamilyEntry& a, const FontFamilyEntry& b) {
              const int cmp =
                  CompareOrdinalIgnoreCase(a.localized_name, b.localized_name);
              if (cmp != CSTR_EQUAL)
                return cmp == CSTR_LESS_THAN;
              return a.localized_name < b.localized_name;
            });

  // Deduplicate with ordinal case-insensitive comparison.
  std::vector<FontFamilyEntry> deduped;
  deduped.reserve(families->size());
  for (auto& entry : *families) {
    if (!deduped.empty() &&
        CompareOrdinalIgnoreCase(deduped.back().localized_name,
                                 entry.localized_name) == CSTR_EQUAL) {
      if (deduped.back().english_name.empty() && !entry.english_name.empty()) {
        deduped.back().english_name = std::move(entry.english_name);
      }
      continue;
    }
    deduped.push_back(std::move(entry));
  }

  for (size_t i = 0; i < deduped.size(); ++i) {
    deduped[i].token = "f" + std::to_string(i);
  }
  *families = std::move(deduped);
}

}  // namespace

bool EnumerateSystemFontsDirectWrite(std::vector<FontFamilyEntry>* out_families,
                                     bool check_for_updates,
                                     std::string* out_error) {
  if (!out_families)
    return false;
  out_families->clear();

  wchar_t user_locale[LOCALE_NAME_MAX_LENGTH] = {};
  const bool has_user_locale =
      ::GetUserDefaultLocaleName(user_locale, LOCALE_NAME_MAX_LENGTH) > 0;

  ComPtr<IDWriteFactory> factory;
  HRESULT hr = ::DWriteCreateFactory(
      DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
      reinterpret_cast<IUnknown**>(factory.ReleaseAndGetAddressOf()));
  if (FAILED(hr) || !factory) {
    if (out_error)
      *out_error = "dwrite_factory_failed";
    return false;
  }

  ComPtr<IDWriteFontCollection> collection;
  hr = factory->GetSystemFontCollection(collection.ReleaseAndGetAddressOf(),
                                        check_for_updates ? TRUE : FALSE);
  if (FAILED(hr) || !collection) {
    if (out_error)
      *out_error = "dwrite_collection_failed";
    return false;
  }

  const UINT32 count = collection->GetFontFamilyCount();
  std::vector<FontFamilyEntry> list;
  list.reserve(count);

  for (UINT32 i = 0; i < count; ++i) {
    ComPtr<IDWriteFontFamily> family;
    if (FAILED(collection->GetFontFamily(i, family.ReleaseAndGetAddressOf())) ||
        !family) {
      continue;
    }
    ComPtr<IDWriteLocalizedStrings> names;
    if (FAILED(family->GetFamilyNames(names.ReleaseAndGetAddressOf())) ||
        !names) {
      continue;
    }

    std::wstring en_name;
    ExtractLocalizedName(names.Get(), L"en-us", /*fallback_first=*/false,
                         &en_name);

    std::wstring chosen;
    if (has_user_locale) {
      ExtractLocalizedName(names.Get(), user_locale, /*fallback_first=*/false,
                           &chosen);
    }
    if (chosen.empty() && !en_name.empty()) {
      chosen = en_name;
    }
    if (chosen.empty()) {
      ExtractLocalizedName(names.Get(), nullptr, /*fallback_first=*/true,
                           &chosen);
    }
    if (chosen.empty())
      continue;

    FontFamilyEntry entry;
    entry.localized_name = std::move(chosen);
    entry.english_name = std::move(en_name);
    list.push_back(std::move(entry));
  }

  NormalizeAndAssignTokens(&list);
  *out_families = std::move(list);
  return true;
}

std::string ExtractPrimaryFontFamily(std::string_view expression) {
  const size_t comma = expression.find(',');
  std::string_view first =
      (comma == std::string_view::npos) ? expression : expression.substr(0, comma);
  const size_t colon = first.find(':');
  if (colon != std::string_view::npos) {
    first = first.substr(0, colon);
  }
  return std::string(TrimAsciiView(first));
}

std::string ReplacePrimaryFontFamilyPreservingCompound(
    std::string_view existing_expression,
    std::string_view new_primary_family) {
  const std::string_view trimmed_new = TrimAsciiView(new_primary_family);
  if (trimmed_new.empty())
    return std::string(existing_expression);

  const std::string_view trimmed_existing = TrimAsciiView(existing_expression);
  if (trimmed_existing.empty())
    return std::string(trimmed_new);

  const size_t comma = trimmed_existing.find(',');
  const std::string_view first_seg =
      (comma == std::string_view::npos)
          ? trimmed_existing
          : trimmed_existing.substr(0, comma);
  const std::string_view rest =
      (comma == std::string_view::npos) ? std::string_view()
                                        : trimmed_existing.substr(comma);

  const size_t colon = first_seg.find(':');
  const std::string_view modifiers =
      (colon == std::string_view::npos) ? std::string_view()
                                        : first_seg.substr(colon);

  std::string result;
  result.reserve(trimmed_new.size() + modifiers.size() + rest.size());
  result.append(trimmed_new);
  result.append(modifiers);
  result.append(rest);
  return result;
}

bool IsValidFontExpression(std::string_view expression) {
  if (expression.size() > kMaxFontExpressionBytes)
    return false;
  for (unsigned char ch : expression) {
    if (ch < 0x20u || ch == 0x7Fu)
      return false;
  }
  if (!expression.empty()) {
    const int wide_len = ::MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, expression.data(),
        static_cast<int>(expression.size()), nullptr, 0);
    if (wide_len <= 0)
      return false;
  }
  return true;
}

FontCatalog::FontCatalog(EnumerateFn enumerator)
    : enumerator_(std::move(enumerator)) {}

bool FontCatalog::EnsureLoaded(bool force_reload, std::string* out_error) {
  if (loaded_ && !force_reload)
    return true;
  std::vector<FontFamilyEntry> next;
  std::string err;
  const bool ok = enumerator_
                      ? enumerator_(force_reload, &next, &err)
                      : EnumerateSystemFontsDirectWrite(&next, force_reload,
                                                        &err);
  if (!ok) {
    if (out_error)
      *out_error = err.empty() ? "font_enumeration_failed" : err;
    return false;
  }
  NormalizeAndAssignTokens(&next);
  families_ = std::move(next);
  loaded_ = true;
  ++generation_;
  return true;
}

void FontCatalog::Invalidate() {
  loaded_ = false;
  families_.clear();
}

FontPageResult FontCatalog::QueryPage(const std::wstring& query,
                                      uint64_t page,
                                      size_t page_size) const {
  FontPageResult res;
  res.ok = loaded_;
  res.generation = generation_;
  if (!loaded_) {
    res.diagnostic = "font_catalog_not_loaded";
    return res;
  }
  const size_t effective_page_size =
      (page_size == 0 || page_size > kFontCatalogPageSize)
          ? kFontCatalogPageSize
          : page_size;

  const std::wstring needle = ToLowerUnicode(TrimWhitespaceW(query));
  std::vector<const FontFamilyEntry*> matched;
  matched.reserve(families_.size());
  for (const auto& entry : families_) {
    if (needle.empty()) {
      matched.push_back(&entry);
      continue;
    }
    const std::wstring loc_low = ToLowerUnicode(entry.localized_name);
    if (loc_low.find(needle) != std::wstring::npos) {
      matched.push_back(&entry);
      continue;
    }
    if (!entry.english_name.empty()) {
      const std::wstring en_low = ToLowerUnicode(entry.english_name);
      if (en_low.find(needle) != std::wstring::npos) {
        matched.push_back(&entry);
      }
    }
  }

  const PageSlice slice =
      ComputePageSlice(matched.size(), page, effective_page_size);
  res.page = slice.page;
  res.total_pages = slice.total_pages;
  res.total_items = slice.total_items;
  res.items.reserve(slice.end - slice.start);
  for (size_t i = slice.start; i < slice.end; ++i) {
    res.items.push_back(*matched[i]);
  }
  return res;
}

const FontFamilyEntry* FontCatalog::FindByToken(
    const std::string& token) const {
  for (const auto& entry : families_) {
    if (entry.token == token)
      return &entry;
  }
  return nullptr;
}

}  // namespace hare
