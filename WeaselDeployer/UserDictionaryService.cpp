// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "UserDictionaryService.h"

#include <windows.h>

#include <cctype>
#include <limits>

namespace hare {

namespace {

void SetDiag(std::string* out_diag, const std::string& msg) {
  if (out_diag) {
    *out_diag = msg;
  }
}

bool ValidateDictName(const std::string& dict_name, std::string* out_diag) {
  if (dict_name.empty()) {
    SetDiag(out_diag, "User dictionary name must not be empty.");
    return false;
  }
  if (dict_name.find('\0') != std::string::npos) {
    SetDiag(out_diag, "User dictionary name must not contain NUL bytes.");
    return false;
  }
  bool has_non_space = false;
  for (unsigned char ch : dict_name) {
    if (!std::isspace(ch)) {
      has_non_space = true;
      break;
    }
  }
  if (!has_non_space) {
    SetDiag(out_diag, "User dictionary name must not be whitespace-only.");
    return false;
  }
  return true;
}

bool PathToUtf8Strict(const std::filesystem::path& path,
                      std::string* out_utf8,
                      std::string* out_diag) {
  if (!out_utf8) {
    SetDiag(out_diag, "Internal error: null UTF-8 output buffer.");
    return false;
  }
  out_utf8->clear();
  const std::wstring wide = path.wstring();
  if (wide.empty()) {
    SetDiag(out_diag, "File path must not be empty.");
    return false;
  }
  if (wide.find(L'\0') != std::wstring::npos) {
    SetDiag(out_diag, "File path must not contain NUL characters.");
    return false;
  }
  if (wide.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) {
    SetDiag(out_diag, "File path exceeds maximum supported length.");
    return false;
  }
  const int needed = ::WideCharToMultiByte(
      CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()),
      nullptr, 0, nullptr, nullptr);
  if (needed <= 0) {
    SetDiag(out_diag, "File path contains invalid Unicode characters.");
    return false;
  }
  out_utf8->resize(static_cast<size_t>(needed));
  const int written = ::WideCharToMultiByte(
      CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()),
      &(*out_utf8)[0], needed, nullptr, nullptr);
  if (written != needed) {
    out_utf8->clear();
    SetDiag(out_diag, "Failed to encode file path as UTF-8.");
    return false;
  }
  return true;
}

struct UserDictIteratorGuard {
  RimeLeversApi* api = nullptr;
  RimeUserDictIterator* iter = nullptr;
  bool active = false;

  ~UserDictIteratorGuard() {
    if (active && api && iter) {
      api->user_dict_iterator_destroy(iter);
    }
  }
};

}  // namespace

bool ListUserDicts(RimeLeversApi* api,
                   std::vector<std::string>* out_dicts,
                   std::string* out_diag) {
  SetDiag(out_diag, {});
  if (!out_dicts) {
    SetDiag(out_diag, "Output dictionary list pointer must not be null.");
    return false;
  }
  out_dicts->clear();
  if (!RIME_PROVIDED(api, user_dict_iterator_init) ||
      !RIME_PROVIDED(api, next_user_dict) ||
      !RIME_PROVIDED(api, user_dict_iterator_destroy)) {
    SetDiag(out_diag,
            "Rime levers user dictionary iterator API is unavailable.");
    return false;
  }

  RimeUserDictIterator iter = {0};
  if (!api->user_dict_iterator_init(&iter)) {
    if (iter.ptr != nullptr) {
      api->user_dict_iterator_destroy(&iter);
      SetDiag(out_diag, "Failed to enumerate user dictionaries.");
      return false;
    }
    // librime returns False with iter.ptr == nullptr when no user dicts exist.
    return true;
  }
  UserDictIteratorGuard guard{api, &iter, true};
  while (const char* dict = api->next_user_dict(&iter)) {
    out_dicts->emplace_back(dict);
  }
  return true;
}

bool BackupUserDict(RimeLeversApi* api,
                    const std::string& dict_name,
                    std::string* out_diag) {
  SetDiag(out_diag, {});
  if (!RIME_PROVIDED(api, backup_user_dict)) {
    SetDiag(out_diag, "Rime levers backup_user_dict API is unavailable.");
    return false;
  }
  if (!ValidateDictName(dict_name, out_diag)) {
    return false;
  }
  if (!api->backup_user_dict(dict_name.c_str())) {
    SetDiag(out_diag, "Failed to backup user dictionary: " + dict_name);
    return false;
  }
  return true;
}

bool RestoreUserDict(RimeLeversApi* api,
                     const std::filesystem::path& snapshot_path,
                     std::string* out_diag) {
  SetDiag(out_diag, {});
  if (!RIME_PROVIDED(api, restore_user_dict)) {
    SetDiag(out_diag, "Rime levers restore_user_dict API is unavailable.");
    return false;
  }
  std::string snapshot_utf8;
  if (!PathToUtf8Strict(snapshot_path, &snapshot_utf8, out_diag)) {
    return false;
  }
  if (!api->restore_user_dict(snapshot_utf8.c_str())) {
    SetDiag(out_diag, "Failed to restore user dictionary: " + snapshot_utf8);
    return false;
  }
  return true;
}

bool ExportUserDict(RimeLeversApi* api,
                    const std::string& dict_name,
                    const std::filesystem::path& dest_path,
                    int* out_count,
                    std::string* out_diag) {
  SetDiag(out_diag, {});
  if (out_count) {
    *out_count = 0;
  }
  if (!RIME_PROVIDED(api, export_user_dict)) {
    SetDiag(out_diag, "Rime levers export_user_dict API is unavailable.");
    return false;
  }
  if (!ValidateDictName(dict_name, out_diag)) {
    return false;
  }
  std::string dest_utf8;
  if (!PathToUtf8Strict(dest_path, &dest_utf8, out_diag)) {
    return false;
  }
  const int count = api->export_user_dict(dict_name.c_str(), dest_utf8.c_str());
  if (count < 0) {
    SetDiag(out_diag, "Failed to export user dictionary: " + dict_name);
    return false;
  }
  if (out_count) {
    *out_count = count;
  }
  return true;
}

bool ImportUserDict(RimeLeversApi* api,
                    const std::string& dict_name,
                    const std::filesystem::path& src_path,
                    int* out_count,
                    std::string* out_diag) {
  SetDiag(out_diag, {});
  if (out_count) {
    *out_count = 0;
  }
  if (!RIME_PROVIDED(api, import_user_dict)) {
    SetDiag(out_diag, "Rime levers import_user_dict API is unavailable.");
    return false;
  }
  if (!ValidateDictName(dict_name, out_diag)) {
    return false;
  }
  std::string src_utf8;
  if (!PathToUtf8Strict(src_path, &src_utf8, out_diag)) {
    return false;
  }
  const int count = api->import_user_dict(dict_name.c_str(), src_utf8.c_str());
  if (count < 0) {
    SetDiag(out_diag, "Failed to import user dictionary: " + dict_name);
    return false;
  }
  if (out_count) {
    *out_count = count;
  }
  return true;
}

}  // namespace hare
