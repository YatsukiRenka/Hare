// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SettingsResources.h"

#include "resource.h"

#include <limits>
#include <utility>

namespace hare {

namespace {

bool ContainsEmbeddedNul(std::string_view text) {
  return text.find('\0') != std::string_view::npos;
}

bool ValidateUtf8AndConvertToWide(std::string_view utf8,
                                  std::wstring* out_wide,
                                  bool* out_embedded_nul) {
  if (out_embedded_nul)
    *out_embedded_nul = false;
  if (out_wide)
    out_wide->clear();
  if (ContainsEmbeddedNul(utf8)) {
    if (out_embedded_nul)
      *out_embedded_nul = true;
    return false;
  }
  if (utf8.empty()) {
    return true;
  }
  if (utf8.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) {
    return false;
  }
  const int needed = ::MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()),
      nullptr, 0);
  if (needed <= 0) {
    return false;
  }
  if (out_wide) {
    out_wide->assign(static_cast<size_t>(needed), L'\0');
    const int written = ::MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
        static_cast<int>(utf8.size()), &(*out_wide)[0], needed);
    if (written != needed) {
      out_wide->clear();
      return false;
    }
  }
  return true;
}

// Detects any unresolved comment-wrapped placeholder token such as
// `/* __FOO_BAR__ */` or `<!-- __FOO_BAR__ -->`.
bool FindUnresolvedPlaceholderMarker(std::string_view doc,
                                     std::string* out_marker) {
  auto is_upper_token = [](std::string_view token) -> bool {
    if (token.size() < 5u)
      return false;
    if (token.substr(0, 2) != "__" || token.substr(token.size() - 2) != "__")
      return false;
    bool has_alpha = false;
    for (size_t i = 2; i + 2 < token.size(); ++i) {
      const char c = token[i];
      if (c >= 'A' && c <= 'Z') {
        has_alpha = true;
      } else if ((c >= '0' && c <= '9') || c == '_') {
        continue;
      } else {
        return false;
      }
    }
    return has_alpha;
  };

  size_t pos = 0;
  while (pos < doc.size()) {
    const size_t hit = doc.find("__", pos);
    if (hit == std::string_view::npos)
      break;
    size_t end = hit + 2;
    while (end < doc.size()) {
      const char c = doc[end];
      if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') {
        ++end;
      } else {
        break;
      }
    }
    const std::string_view tok = doc.substr(hit, end - hit);
    if (is_upper_token(tok)) {
      // Check if wrapped in /* ... */ or <!-- ... -->
      const bool has_css_wrap =
          hit >= 3 && doc.substr(hit - 3, 3) == "/* " &&
          end + 3 <= doc.size() && doc.substr(end, 3) == " */";
      const bool has_html_wrap =
          hit >= 5 && doc.substr(hit - 5, 5) == "<!-- " &&
          end + 4 <= doc.size() && doc.substr(end, 4) == " -->";
      if (has_css_wrap || has_html_wrap) {
        if (out_marker)
          *out_marker = std::string(tok);
        return true;
      }
    }
    pos = (end > hit + 2) ? end : (hit + 2);
  }
  return false;
}

}  // namespace

const char* SettingsDocumentErrorCode(SettingsDocumentError err) {
  switch (err) {
    case SettingsDocumentError::kOk:
      return "ok";
    case SettingsDocumentError::kMissingResource:
      return "missing_resource";
    case SettingsDocumentError::kInvalidUtf8:
      return "invalid_utf8";
    case SettingsDocumentError::kEmbeddedNul:
      return "embedded_nul";
    case SettingsDocumentError::kMissingMarker:
      return "missing_marker";
    case SettingsDocumentError::kDuplicateMarker:
      return "duplicate_marker";
    case SettingsDocumentError::kUnresolvedMarker:
      return "unresolved_marker";
    case SettingsDocumentError::kSizeLimitExceeded:
      return "size_limit_exceeded";
    case SettingsDocumentError::kUtf16ConversionFailed:
      return "utf16_conversion_failed";
  }
  return "unknown";
}

SettingsPageSize MeasureSettingsDocument(std::string_view utf8) {
  SettingsPageSize size;
  size.utf8_bytes = utf8.size();
  if (ContainsEmbeddedNul(utf8)) {
    size.valid_utf8 = false;
    return size;
  }
  if (utf8.empty()) {
    size.valid_utf8 = true;
    size.utf16_code_units = 0;
    size.utf16le_bytes = sizeof(wchar_t);
    return size;
  }
  if (utf8.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) {
    size.valid_utf8 = false;
    return size;
  }
  const int units = ::MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()),
      nullptr, 0);
  if (units <= 0) {
    size.valid_utf8 = false;
    return size;
  }
  size.valid_utf8 = true;
  size.utf16_code_units = static_cast<size_t>(units);
  size.utf16le_bytes = (size.utf16_code_units + 1u) * sizeof(wchar_t);
  return size;
}

SettingsPageResult AssembleSettingsDocument(
    const SettingsResourceProvider& provider) {
  SettingsPageResult result;

  if (provider.shell_html.empty()) {
    result.error = SettingsDocumentError::kMissingResource;
    result.error_detail = "Missing shell resource: " + provider.shell_name;
    return result;
  }

  bool has_nul = false;
  if (!ValidateUtf8AndConvertToWide(provider.shell_html, nullptr, &has_nul)) {
    result.error = has_nul ? SettingsDocumentError::kEmbeddedNul
                           : SettingsDocumentError::kInvalidUtf8;
    result.error_detail = "Invalid UTF-8 or embedded NUL in " +
                          provider.shell_name;
    return result;
  }

  result.resource_sizes.emplace_back(provider.shell_name,
                                     provider.shell_html.size());

  std::string assembled = provider.shell_html;

  for (const auto& entry : provider.substitutions) {
    if (entry.marker.empty() || entry.content.empty()) {
      result.error = SettingsDocumentError::kMissingResource;
      result.error_detail = "Missing resource or marker: " + entry.name;
      return result;
    }
    bool entry_nul = false;
    if (!ValidateUtf8AndConvertToWide(entry.content, nullptr, &entry_nul)) {
      result.error = entry_nul ? SettingsDocumentError::kEmbeddedNul
                               : SettingsDocumentError::kInvalidUtf8;
      result.error_detail =
          "Invalid UTF-8 or embedded NUL in resource: " + entry.name;
      return result;
    }

    const size_t first = assembled.find(entry.marker);
    if (first == std::string::npos) {
      result.error = SettingsDocumentError::kMissingMarker;
      result.error_detail = "Missing marker: " + entry.marker;
      return result;
    }
    const size_t second = assembled.find(entry.marker, first + entry.marker.size());
    if (second != std::string::npos) {
      result.error = SettingsDocumentError::kDuplicateMarker;
      result.error_detail = "Duplicate marker: " + entry.marker;
      return result;
    }

    assembled.replace(first, entry.marker.size(), entry.content);
    result.resource_sizes.emplace_back(entry.name, entry.content.size());

    if (assembled.size() > provider.max_bytes) {
      result.error = SettingsDocumentError::kSizeLimitExceeded;
      result.error_detail =
          "Assembled UTF-8 document exceeds safety ceiling after inserting " +
          entry.name;
      return result;
    }
  }

  std::string unresolved;
  if (FindUnresolvedPlaceholderMarker(assembled, &unresolved)) {
    result.error = SettingsDocumentError::kUnresolvedMarker;
    result.error_detail = "Unresolved placeholder marker: " + unresolved;
    return result;
  }

  std::wstring wide;
  bool final_nul = false;
  if (!ValidateUtf8AndConvertToWide(assembled, &wide, &final_nul)) {
    result.error = final_nul ? SettingsDocumentError::kEmbeddedNul
                             : SettingsDocumentError::kUtf16ConversionFailed;
    result.error_detail = "Failed UTF-16LE conversion of assembled document";
    return result;
  }

  result.size.valid_utf8 = true;
  result.size.utf8_bytes = assembled.size();
  result.size.utf16_code_units = wide.size();
  result.size.utf16le_bytes = (wide.size() + 1u) * sizeof(wchar_t);

  if (result.size.utf8_bytes > provider.max_bytes ||
      result.size.utf16le_bytes > provider.max_bytes) {
    result.error = SettingsDocumentError::kSizeLimitExceeded;
    result.error_detail =
        "Assembled document exceeds 1.5 MiB ceiling (utf8=" +
        std::to_string(result.size.utf8_bytes) +
        ", utf16le=" + std::to_string(result.size.utf16le_bytes) + ")";
    return result;
  }

  result.utf8 = std::move(assembled);
  result.utf16 = std::move(wide);
  result.ok = true;
  result.error = SettingsDocumentError::kOk;
  return result;
}

bool LoadEmbeddedResourceUtf8(UINT resource_id,
                              std::string* out_utf8,
                              HMODULE module) {
  if (!out_utf8)
    return false;
  out_utf8->clear();
  HMODULE mod = module ? module : ::GetModuleHandleW(nullptr);
  HRSRC resource =
      ::FindResourceW(mod, MAKEINTRESOURCEW(resource_id), RT_RCDATA);
  if (!resource)
    return false;
  const DWORD size = ::SizeofResource(mod, resource);
  HGLOBAL loaded = ::LoadResource(mod, resource);
  const char* bytes = static_cast<const char*>(::LockResource(loaded));
  if (!bytes || size == 0)
    return false;
  out_utf8->assign(bytes, size);
  return true;
}

SettingsPageResult LoadProductionSettingsDocument(HMODULE module) {
  SettingsResourceProvider provider;
  provider.shell_name = "settings.html";
  if (!LoadEmbeddedResourceUtf8(IDR_SETTINGS_PAGE, &provider.shell_html,
                                module)) {
    SettingsPageResult err;
    err.error = SettingsDocumentError::kMissingResource;
    err.error_detail = "Failed to load IDR_SETTINGS_PAGE";
    return err;
  }

  struct ResSpec {
    UINT id;
    const char* name;
    const char* marker;
  };
  static const ResSpec kResources[] = {
      {IDR_SKIN_PANEL_CSS, "skin-panel.css", "/* __SKIN_PANEL_CSS__ */"},
      {IDR_SKIN_PANEL_HTML, "skin-panel.html", "<!-- __SKIN_PANEL_HTML__ -->"},
      {IDR_SKIN_PANEL_JS, "skin-panel.js", "/* __SKIN_PANEL_JS__ */"},
      {IDR_IMPORT_PANEL_CSS, "import-panel.css", "/* __IMPORT_PANEL_CSS__ */"},
      {IDR_IMPORT_PANEL_HTML, "import-panel.html",
       "<!-- __IMPORT_PANEL_HTML__ -->"},
      {IDR_IMPORT_PANEL_JS, "import-panel.js", "/* __IMPORT_PANEL_JS__ */"},
      {IDR_PLUGINS_PANEL_CSS, "plugins-panel.css",
       "/* __PLUGINS_PANEL_CSS__ */"},
      {IDR_PLUGINS_PANEL_HTML, "plugins-panel.html",
       "<!-- __PLUGINS_PANEL_HTML__ -->"},
      {IDR_PLUGINS_PANEL_JS, "plugins-panel.js", "/* __PLUGINS_PANEL_JS__ */"},
      {IDR_PLUGIN_CATALOG_CSS, "plugin-catalog.css",
       "/* __PLUGIN_CATALOG_CSS__ */"},
      {IDR_PLUGIN_CATALOG_HTML, "plugin-catalog.html",
       "<!-- __PLUGIN_CATALOG_HTML__ -->"},
      {IDR_PLUGIN_CATALOG_JS, "plugin-catalog.js",
       "/* __PLUGIN_CATALOG_JS__ */"},
      {IDR_SCHEMAS_PANEL_CSS, "schemas-panel.css",
       "/* __SCHEMAS_PANEL_CSS__ */"},
      {IDR_SCHEMAS_PANEL_HTML, "schemas-panel.html",
       "<!-- __SCHEMAS_PANEL_HTML__ -->"},
      {IDR_SCHEMAS_PANEL_JS, "schemas-panel.js", "/* __SCHEMAS_PANEL_JS__ */"},
      {IDR_APPEARANCE_PANEL_CSS, "appearance-panel.css",
       "/* __APPEARANCE_PANEL_CSS__ */"},
      {IDR_APPEARANCE_PANEL_HTML, "appearance-panel.html",
       "<!-- __APPEARANCE_PANEL_HTML__ -->"},
      {IDR_APPEARANCE_PANEL_JS, "appearance-panel.js",
       "/* __APPEARANCE_PANEL_JS__ */"},
      {IDR_GENERAL_PANEL_CSS, "general-panel.css",
       "/* __GENERAL_PANEL_CSS__ */"},
      {IDR_GENERAL_PANEL_HTML, "general-panel.html",
       "<!-- __GENERAL_PANEL_HTML__ -->"},
      {IDR_GENERAL_PANEL_JS, "general-panel.js",
       "/* __GENERAL_PANEL_JS__ */"},
  };

  provider.substitutions.reserve(_countof(kResources));
  for (const auto& spec : kResources) {
    SettingsResourceEntry entry;
    entry.name = spec.name;
    entry.marker = spec.marker;
    if (!LoadEmbeddedResourceUtf8(spec.id, &entry.content, module)) {
      SettingsPageResult err;
      err.error = SettingsDocumentError::kMissingResource;
      err.error_detail = std::string("Failed to load resource: ") + spec.name;
      return err;
    }
    provider.substitutions.push_back(std::move(entry));
  }

  return AssembleSettingsDocument(provider);
}

}  // namespace hare
