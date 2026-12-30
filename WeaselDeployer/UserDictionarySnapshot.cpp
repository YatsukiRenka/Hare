// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "UserDictionarySnapshot.h"

#include "CloudCrypto.h"

#include <windows.h>

#include <charconv>
#include <cmath>
#include <limits>
#include <string>

namespace hare {

namespace {

template <typename Integer>
bool ParseIntegerExact(std::string_view value, Integer* out = nullptr) {
  if (value.empty())
    return false;
  Integer parsed = 0;
  const char* begin = value.data();
  const char* end = begin + value.size();
  const auto result = std::from_chars(begin, end, parsed);
  if (result.ec != std::errc() || result.ptr != end)
    return false;
  if (out)
    *out = parsed;
  return true;
}

bool IsFiniteNumber(std::string_view value) {
  if (value.empty())
    return false;
  double parsed = 0;
  const char* begin = value.data();
  const char* end = begin + value.size();
  const auto result =
      std::from_chars(begin, end, parsed, std::chars_format::general);
  return result.ec == std::errc() && result.ptr == end && std::isfinite(parsed);
}

// UserDbValue::Pack writes exactly "c=<int> d=<double> t=<uint64>".
bool IsUserDbValue(std::string_view value) {
  if (value.rfind("c=", 0) != 0)
    return false;
  const size_t dee = value.find(" d=", 2);
  if (dee == std::string_view::npos)
    return false;
  const size_t tick = value.find(" t=", dee + 3);
  if (tick == std::string_view::npos)
    return false;
  return ParseIntegerExact<int>(value.substr(2, dee - 2)) &&
         IsFiniteNumber(value.substr(dee + 3, tick - dee - 3)) &&
         ParseIntegerExact<uint64_t>(value.substr(tick + 3));
}

bool EndsWithCaseInsensitiveAscii(std::string_view text,
                                  std::string_view suffix) {
  if (text.size() < suffix.size())
    return false;
  const size_t offset = text.size() - suffix.size();
  for (size_t i = 0; i < suffix.size(); ++i) {
    char a = text[offset + i];
    char b = suffix[i];
    if (a >= 'A' && a <= 'Z')
      a = static_cast<char>(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z')
      b = static_cast<char>(b - 'A' + 'a');
    if (a != b)
      return false;
  }
  return true;
}

bool Utf8ToWideStrict(std::string_view utf8, std::wstring* out) {
  if (!out)
    return false;
  out->clear();
  if (utf8.empty())
    return true;
  if (utf8.size() > static_cast<size_t>((std::numeric_limits<int>::max)()))
    return false;
  const int needed = ::MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()),
      nullptr, 0);
  if (needed <= 0)
    return false;
  out->resize(static_cast<size_t>(needed));
  const int written = ::MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()),
      &(*out)[0], needed);
  if (written != needed) {
    out->clear();
    return false;
  }
  return true;
}

bool WideToUtf8Strict(std::wstring_view wide, std::string* out) {
  if (!out)
    return false;
  out->clear();
  if (wide.empty())
    return true;
  if (wide.size() > static_cast<size_t>((std::numeric_limits<int>::max)()))
    return false;
  const int needed = ::WideCharToMultiByte(
      CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()),
      nullptr, 0, nullptr, nullptr);
  if (needed <= 0)
    return false;
  out->resize(static_cast<size_t>(needed));
  const int written = ::WideCharToMultiByte(
      CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()),
      &(*out)[0], needed, nullptr, nullptr);
  if (written != needed) {
    out->clear();
    return false;
  }
  return true;
}

bool IsWindowsReservedName(std::string_view component) {
  std::string stem(component.substr(0, component.find('.')));
  for (char& ch : stem) {
    if (ch >= 'a' && ch <= 'z')
      ch = static_cast<char>(ch - 'a' + 'A');
  }
  if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL")
    return true;
  if (stem.size() == 4 && stem[3] >= '1' && stem[3] <= '9' &&
      (stem.compare(0, 3, "COM") == 0 || stem.compare(0, 3, "LPT") == 0)) {
    return true;
  }
  return false;
}

bool EqualWideOrdinalIgnoreCase(const std::wstring& a, const std::wstring& b) {
  if (a.size() != b.size())
    return false;
  return ::CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()),
                                b.c_str(), static_cast<int>(b.size()),
                                TRUE) == CSTR_EQUAL;
}

}  // namespace

std::string NormalizeSnapshotDbName(std::string_view raw_name) {
  constexpr std::string_view kUserdbSuffix = ".userdb";
  if (raw_name.size() > kUserdbSuffix.size() &&
      EndsWithCaseInsensitiveAscii(raw_name, kUserdbSuffix)) {
    return std::string(
        raw_name.substr(0, raw_name.size() - kUserdbSuffix.size()));
  }
  return std::string(raw_name);
}

bool IsSafeSnapshotDbName(std::string_view effective_name) {
  if (effective_name.empty() || effective_name.size() > 128u)
    return false;
  if (effective_name == "." || effective_name == "..")
    return false;
  if (effective_name.front() == '.' || effective_name.back() == '.' ||
      effective_name.back() == ' ') {
    return false;
  }
  if (effective_name.find_first_of("/\\:*?\"<>|") != std::string_view::npos)
    return false;
  for (unsigned char ch : effective_name) {
    if (ch < 0x20u || ch == 0x7Fu)
      return false;
  }
  // Reject ambiguous nested ".userdb" suffix after single normalization.
  if (EndsWithCaseInsensitiveAscii(effective_name, ".userdb"))
    return false;
  // Reject reserved librime temporary db name ".temp" (already blocked by
  // leading dot) and Windows device names.
  if (IsWindowsReservedName(effective_name))
    return false;
  std::wstring wide;
  return Utf8ToWideStrict(effective_name, &wide);
}

bool ExtractSnapshotFilenameStem(std::wstring_view filename,
                                 std::string* out_stem_utf8) {
  if (!out_stem_utf8)
    return false;
  out_stem_utf8->clear();
  std::string name_utf8;
  if (!WideToUtf8Strict(filename, &name_utf8))
    return false;
  constexpr std::string_view kSuffix = ".userdb.txt";
  if (name_utf8.size() <= kSuffix.size() ||
      !EndsWithCaseInsensitiveAscii(name_utf8, kSuffix)) {
    return false;
  }
  const std::string_view stem(name_utf8.data(),
                              name_utf8.size() - kSuffix.size());
  if (stem.empty())
    return false;
  *out_stem_utf8 = std::string(stem);
  return true;
}

SnapshotValidation ValidateUserDictionarySnapshot(
    std::string_view data,
    std::wstring_view expected_filename,
    bool strict_import_checks) {
  SnapshotValidation res;

  if (data.empty()) {
    res.error = SnapshotValidationError::kEmptyInput;
    return res;
  }
  if (data.size() > kMaxSnapshotPlaintextBytes) {
    res.error = SnapshotValidationError::kTooLarge;
    return res;
  }
  if (data.back() != '\n') {
    res.error = SnapshotValidationError::kMissingTrailingNewline;
    return res;
  }
  if (data.find('\0') != std::string_view::npos) {
    res.error = SnapshotValidationError::kEmbeddedNul;
    return res;
  }
  if (data.size() > static_cast<size_t>((std::numeric_limits<int>::max)()) ||
      ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data.data(),
                            static_cast<int>(data.size()), nullptr, 0) == 0) {
    res.error = SnapshotValidationError::kInvalidUtf8;
    return res;
  }

  bool saw_header = false;
  bool saw_entry = false;
  bool saw_db_name = false;
  bool saw_db_type = false;
  bool saw_rime_version = false;
  bool saw_tick = false;
  bool saw_user_id = false;

  size_t offset = 0;
  while (offset < data.size()) {
    const size_t newline = data.find('\n', offset);
    if (newline == std::string_view::npos) {
      res.error = SnapshotValidationError::kMissingTrailingNewline;
      return res;
    }
    size_t end = newline;
    if (end != offset && data[end - 1] == '\r')
      --end;
    const std::string_view line = data.substr(offset, end - offset);
    if (line.find('\r') != std::string_view::npos) {
      res.error = SnapshotValidationError::kMalformedLineEnding;
      return res;
    }
    offset = newline + 1;

    if (!saw_header) {
      if (line != "# Rime user dictionary") {
        res.error = SnapshotValidationError::kMissingHeader;
        return res;
      }
      saw_header = true;
      continue;
    }

    if (line.rfind("#@/", 0) == 0) {
      if (saw_entry) {
        res.error = SnapshotValidationError::kLateMetadata;
        return res;
      }
      const size_t tab = line.find('\t', 3);
      if (tab == std::string_view::npos || tab <= 3) {
        res.error = SnapshotValidationError::kInvalidMetadata;
        return res;
      }
      const std::string_view key = line.substr(2, tab - 2);
      const std::string_view value = line.substr(tab + 1);
      if (key == "/db_name") {
        if (saw_db_name) {
          res.error = SnapshotValidationError::kDuplicateMetadata;
          return res;
        }
        if (value.empty() || value.find('\t') != std::string_view::npos) {
          res.error = SnapshotValidationError::kInvalidMetadata;
          return res;
        }
        saw_db_name = true;
        res.db_name.assign(value);
      } else if (key == "/db_type") {
        if (saw_db_type) {
          res.error = SnapshotValidationError::kDuplicateMetadata;
          return res;
        }
        if (value != "userdb") {
          res.error = SnapshotValidationError::kInvalidDbType;
          return res;
        }
        saw_db_type = true;
        res.db_type.assign(value);
      } else if (key == "/rime_version") {
        if (saw_rime_version) {
          res.error = SnapshotValidationError::kDuplicateMetadata;
          return res;
        }
        if (value.empty() || value.find('\t') != std::string_view::npos) {
          res.error = SnapshotValidationError::kInvalidMetadata;
          return res;
        }
        saw_rime_version = true;
        res.rime_version.assign(value);
      } else if (key == "/tick") {
        if (saw_tick) {
          res.error = SnapshotValidationError::kDuplicateMetadata;
          return res;
        }
        uint64_t parsed_tick = 0;
        if (!ParseIntegerExact<uint64_t>(value, &parsed_tick)) {
          res.error = SnapshotValidationError::kInvalidMetadata;
          return res;
        }
        saw_tick = true;
        res.tick = parsed_tick;
      } else if (key == "/user_id") {
        if (saw_user_id) {
          res.error = SnapshotValidationError::kDuplicateMetadata;
          return res;
        }
        if (value.empty() || value.find('\t') != std::string_view::npos) {
          res.error = SnapshotValidationError::kInvalidMetadata;
          return res;
        }
        saw_user_id = true;
        res.user_id.assign(value);
      }
      continue;
    }

    saw_entry = true;
    if (line.empty() || line.front() == '#') {
      res.error = SnapshotValidationError::kMalformedEntry;
      return res;
    }
    const size_t first_tab = line.find('\t');
    if (first_tab == std::string_view::npos) {
      res.error = SnapshotValidationError::kMalformedEntry;
      return res;
    }
    const size_t second_tab = line.find('\t', first_tab + 1);
    if (second_tab == std::string_view::npos ||
        line.find('\t', second_tab + 1) != std::string_view::npos) {
      res.error = SnapshotValidationError::kMalformedEntry;
      return res;
    }
    const std::string_view code = line.substr(0, first_tab);
    const std::string_view phrase =
        line.substr(first_tab + 1, second_tab - first_tab - 1);
    const std::string_view value = line.substr(second_tab + 1);
    if (code.empty() || code.back() != ' ' || phrase.empty() ||
        !IsUserDbValue(value)) {
      res.error = SnapshotValidationError::kMalformedEntry;
      return res;
    }
    ++res.entry_count;
  }

  if (strict_import_checks) {
    // Local import requires the native header, exactly one /db_name and
    // /db_type=userdb; optional metadata such as /tick (omitted by librime
    // backup_user_dict when tick is 0) is validated when present above.
    if (!saw_header || !saw_db_name || !saw_db_type) {
      res.error = SnapshotValidationError::kMissingRequiredMetadata;
      return res;
    }
  } else {
    // Preserve exact Cloud Sync validation semantics.
    if (!saw_header || !saw_db_name || !saw_db_type || !saw_rime_version ||
        !saw_tick || !saw_user_id) {
      res.error = SnapshotValidationError::kMissingRequiredMetadata;
      return res;
    }
  }

  res.effective_db_name = NormalizeSnapshotDbName(res.db_name);

  if (strict_import_checks) {
    if (!IsSafeSnapshotDbName(res.effective_db_name)) {
      res.error = SnapshotValidationError::kUnsafeDbName;
      return res;
    }
    if (!expected_filename.empty()) {
      std::string file_stem;
      if (!ExtractSnapshotFilenameStem(expected_filename, &file_stem)) {
        res.error = SnapshotValidationError::kDbNameFilenameMismatch;
        return res;
      }
      const std::string normalized_file_stem =
          NormalizeSnapshotDbName(file_stem);
      std::wstring db_wide;
      std::wstring file_wide;
      if (!Utf8ToWideStrict(res.effective_db_name, &db_wide) ||
          !Utf8ToWideStrict(normalized_file_stem, &file_wide) ||
          !EqualWideOrdinalIgnoreCase(db_wide, file_wide)) {
        res.error = SnapshotValidationError::kDbNameFilenameMismatch;
        return res;
      }
    }
  }

  res.ok = true;
  res.error = SnapshotValidationError::kOk;
  return res;
}

bool IsUserDictionarySnapshot(std::string_view data) {
  return ValidateUserDictionarySnapshot(data, {},
                                        /*strict_import_checks=*/false)
      .ok;
}

}  // namespace hare
