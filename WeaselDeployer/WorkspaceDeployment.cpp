// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "WorkspaceDeployment.h"

#ifndef YAML_DECLARE_STATIC
#define YAML_DECLARE_STATIC
#endif
#include "../third_party/libyaml/include/yaml.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <string_view>
#include <vector>

#pragma comment(lib, "bcrypt.lib")

namespace fs = std::filesystem;

namespace hare {

namespace {

constexpr uint64_t kMaxYamlCheckBytes = 4u * 1024u * 1024u;
constexpr const wchar_t* kWeaselFingerprintSidecarName =
    L".hare-weasel-inputs.sha256";

bool IsLowerHex64(std::string_view s) {
  if (s.size() != 64u)
    return false;
  for (char c : s) {
    const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    if (!ok)
      return false;
  }
  return true;
}

bool ComputeSha256Hex(std::string_view data, std::string* out_hex) {
  if (!out_hex)
    return false;
  out_hex->clear();

  BCRYPT_ALG_HANDLE alg = nullptr;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) <
      0) {
    return false;
  }
  struct AlgGuard {
    BCRYPT_ALG_HANDLE h;
    ~AlgGuard() {
      if (h)
        BCryptCloseAlgorithmProvider(h, 0);
    }
  } alg_guard{alg};

  DWORD obj_len = 0;
  DWORD got = 0;
  if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH,
                        reinterpret_cast<PUCHAR>(&obj_len), sizeof(obj_len),
                        &got, 0) < 0 ||
      obj_len == 0) {
    return false;
  }

  std::vector<UCHAR> hash_obj(obj_len);
  BCRYPT_HASH_HANDLE hash = nullptr;
  if (BCryptCreateHash(alg, &hash, hash_obj.data(), obj_len, nullptr, 0, 0) <
      0) {
    return false;
  }
  struct HashGuard {
    BCRYPT_HASH_HANDLE h;
    ~HashGuard() {
      if (h)
        BCryptDestroyHash(h);
    }
  } hash_guard{hash};

  if (!data.empty()) {
    if (data.size() > (std::numeric_limits<ULONG>::max)())
      return false;
    if (BCryptHashData(
            hash, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())),
            static_cast<ULONG>(data.size()), 0) < 0) {
      return false;
    }
  }

  UCHAR digest[32] = {};
  if (BCryptFinishHash(hash, digest, sizeof(digest), 0) < 0) {
    return false;
  }

  static constexpr char kHex[] = "0123456789abcdef";
  out_hex->resize(64u);
  for (size_t i = 0; i < sizeof(digest); ++i) {
    (*out_hex)[i * 2] = kHex[(digest[i] >> 4) & 0x0Fu];
    (*out_hex)[i * 2 + 1] = kHex[digest[i] & 0x0Fu];
  }
  return true;
}

bool ComputeInputsFingerprintHex(bool has_shared_weasel,
                                 std::string_view shared_weasel_bytes,
                                 bool has_user_weasel,
                                 std::string_view user_weasel_bytes,
                                 bool has_custom,
                                 std::string_view custom_bytes,
                                 std::string* out_hex) {
  std::string buf;
  static constexpr char kTag[] = "HARE_WEASEL_INPUTS_V1";
  buf.append(kTag, sizeof(kTag));
  auto append_entry = [&](bool present, std::string_view bytes) {
    buf.push_back(present ? '\x01' : '\x00');
    const uint64_t len = present ? static_cast<uint64_t>(bytes.size()) : 0u;
    for (int i = 0; i < 8; ++i) {
      buf.push_back(static_cast<char>((len >> (i * 8)) & 0xFFu));
    }
    if (present && !bytes.empty()) {
      buf.append(bytes.data(), bytes.size());
    }
  };
  buf.reserve(sizeof(kTag) + 27u + shared_weasel_bytes.size() +
              user_weasel_bytes.size() + custom_bytes.size());
  append_entry(has_shared_weasel, shared_weasel_bytes);
  append_entry(has_user_weasel, user_weasel_bytes);
  append_entry(has_custom, custom_bytes);
  return ComputeSha256Hex(buf, out_hex);
}

std::string FormatFingerprintSidecar(const std::string& inputs_hex,
                                     const std::string& output_hex) {
  return "v1\ninputs=" + inputs_hex + "\noutput=" + output_hex + "\n";
}

bool ParseFingerprintSidecar(std::string_view text,
                             std::string* out_inputs_hex,
                             std::string* out_output_hex) {
  if (!out_inputs_hex || !out_output_hex)
    return false;
  out_inputs_hex->clear();
  out_output_hex->clear();

  std::vector<std::string_view> lines;
  size_t pos = 0;
  while (pos < text.size()) {
    const size_t nl = text.find('\n', pos);
    std::string_view line =
        (nl == std::string_view::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
    if (!line.empty() && line.back() == '\r')
      line.remove_suffix(1u);
    lines.push_back(line);
    if (nl == std::string_view::npos)
      break;
    pos = nl + 1u;
  }
  if (lines.size() != 3u || lines[0] != "v1")
    return false;
  constexpr std::string_view kInPrefix = "inputs=";
  constexpr std::string_view kOutPrefix = "output=";
  if (lines[1].compare(0, kInPrefix.size(), kInPrefix) != 0 ||
      lines[2].compare(0, kOutPrefix.size(), kOutPrefix) != 0) {
    return false;
  }
  const std::string_view in_hex = lines[1].substr(kInPrefix.size());
  const std::string_view out_hex = lines[2].substr(kOutPrefix.size());
  if (!IsLowerHex64(in_hex) || !IsLowerHex64(out_hex))
    return false;
  *out_inputs_hex = std::string(in_hex);
  *out_output_hex = std::string(out_hex);
  return true;
}

bool WriteRegularFileAtomically(const fs::path& target,
                                std::string_view bytes,
                                std::string* out_error) {
  const fs::path tmp = target.wstring() + L".tmp." +
                       std::to_wstring(::GetCurrentProcessId()) + L"." +
                       std::to_wstring(::GetTickCount64());
  HANDLE h = ::CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    if (out_error)
      *out_error = "failed to create temp fingerprint sidecar";
    return false;
  }
  size_t offset = 0;
  bool write_ok = true;
  while (offset < bytes.size()) {
    const DWORD chunk = static_cast<DWORD>(
        (std::min<size_t>)(bytes.size() - offset, 64u * 1024u));
    DWORD written = 0;
    if (!::WriteFile(h, bytes.data() + offset, chunk, &written, nullptr) ||
        written == 0) {
      write_ok = false;
      break;
    }
    offset += written;
  }
  ::CloseHandle(h);
  if (!write_ok) {
    ::DeleteFileW(tmp.c_str());
    if (out_error)
      *out_error = "failed to write temp fingerprint sidecar";
    return false;
  }
  if (!::MoveFileExW(tmp.c_str(), target.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    ::DeleteFileW(tmp.c_str());
    if (out_error)
      *out_error = "failed to replace fingerprint sidecar atomically";
    return false;
  }
  return true;
}

struct FileHandleGuard {
  HANDLE h = INVALID_HANDLE_VALUE;
  ~FileHandleGuard() {
    if (h != INVALID_HANDLE_VALUE && h != nullptr) {
      ::CloseHandle(h);
    }
  }
};

enum class FileReadStatus {
  kOk,
  kAbsent,
  kError,
};

FileReadStatus ReadRegularFileNoReparse(const fs::path& path,
                                        std::string* out_bytes,
                                        std::string* out_error) {
  if (out_bytes)
    out_bytes->clear();
  if (path.empty()) {
    if (out_error)
      *out_error = "empty path";
    return FileReadStatus::kError;
  }

  FileHandleGuard guard;
  guard.h = ::CreateFileW(path.c_str(), GENERIC_READ,
                          FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                          OPEN_EXISTING,
                          FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                          nullptr);
  if (guard.h == INVALID_HANDLE_VALUE) {
    const DWORD gle = ::GetLastError();
    if (gle == ERROR_FILE_NOT_FOUND || gle == ERROR_PATH_NOT_FOUND) {
      return FileReadStatus::kAbsent;
    }
    if (out_error)
      *out_error = "failed to open file";
    return FileReadStatus::kError;
  }

  BY_HANDLE_FILE_INFORMATION info{};
  if (!::GetFileInformationByHandle(guard.h, &info) ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    if (out_error)
      *out_error = "path is a directory or reparse point";
    return FileReadStatus::kError;
  }

  const uint64_t size =
      (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
  if (size > kMaxYamlCheckBytes) {
    if (out_error)
      *out_error = "file exceeds YAML validation size limit";
    return FileReadStatus::kError;
  }

  std::string data;
  data.resize(static_cast<size_t>(size));
  size_t offset = 0;
  while (offset < data.size()) {
    const DWORD chunk = static_cast<DWORD>(
        (std::min<size_t>)(data.size() - offset, 64u * 1024u));
    DWORD got = 0;
    if (!::ReadFile(guard.h, &data[offset], chunk, &got, nullptr) || got == 0) {
      if (out_error)
        *out_error = "failed to read file";
      return FileReadStatus::kError;
    }
    offset += got;
  }

  if (out_bytes)
    *out_bytes = std::move(data);
  return FileReadStatus::kOk;
}

bool ValidateYamlStreamSyntax(std::string_view yaml_bytes,
                              std::string* out_error) {
  if (yaml_bytes.find('\0') != std::string_view::npos) {
    if (out_error)
      *out_error = "YAML contains embedded NUL byte";
    return false;
  }

  if (yaml_bytes.size() >= 3u &&
      static_cast<unsigned char>(yaml_bytes[0]) == 0xEFu &&
      static_cast<unsigned char>(yaml_bytes[1]) == 0xBBu &&
      static_cast<unsigned char>(yaml_bytes[2]) == 0xBFu) {
    yaml_bytes.remove_prefix(3u);
  }

  if (yaml_bytes.empty()) {
    return true;
  }

  yaml_parser_t parser;
  if (!yaml_parser_initialize(&parser)) {
    if (out_error)
      *out_error = "failed to initialize YAML parser";
    return false;
  }
  struct ParserGuard {
    yaml_parser_t* p;
    ~ParserGuard() { yaml_parser_delete(p); }
  } guard{&parser};

  yaml_parser_set_encoding(&parser, YAML_UTF8_ENCODING);
  yaml_parser_set_input_string(
      &parser, reinterpret_cast<const unsigned char*>(yaml_bytes.data()),
      yaml_bytes.size());

  for (;;) {
    yaml_event_t ev;
    if (!yaml_parser_parse(&parser, &ev)) {
      if (out_error) {
        *out_error = parser.problem ? parser.problem : "invalid YAML syntax";
      }
      return false;
    }
    const yaml_event_type_t type = ev.type;
    yaml_event_delete(&ev);
    if (type == YAML_STREAM_END_EVENT) {
      return true;
    }
  }
}

bool ValidateOptionalCustomYaml(const fs::path& path,
                                const char* label,
                                std::string* out_error) {
  std::string bytes;
  std::string read_err;
  const FileReadStatus st = ReadRegularFileNoReparse(path, &bytes, &read_err);
  if (st == FileReadStatus::kAbsent) {
    return true;
  }
  if (st != FileReadStatus::kOk) {
    if (out_error) {
      *out_error = std::string(label) + ": " + read_err;
    }
    return false;
  }
  std::string yaml_err;
  if (!ValidateYamlStreamSyntax(bytes, &yaml_err)) {
    if (out_error) {
      *out_error = std::string(label) + " invalid YAML: " + yaml_err;
    }
    return false;
  }
  return true;
}

bool RegularNonEmptyFileExists(const fs::path& path) {
  WIN32_FILE_ATTRIBUTE_DATA data{};
  if (!::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
    return false;
  }
  if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
      (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    return false;
  }
  const uint64_t size =
      (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
  return size > 0;
}

fs::path Utf8ToPath(const std::string& utf8) {
  if (utf8.empty())
    return {};
  const int needed = ::MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
      static_cast<int>(utf8.size()), nullptr, 0);
  if (needed <= 0)
    return {};
  std::wstring wide(static_cast<size_t>(needed), L'\0');
  ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                       static_cast<int>(utf8.size()), &wide[0], needed);
  return fs::path(wide);
}

fs::path ResolveStagingDir(RimeApi* rime, const fs::path& user_dir) {
  if (rime && RIME_PROVIDED(rime, get_staging_dir_s)) {
    char buf[1024] = {};
    rime->get_staging_dir_s(buf, sizeof(buf));
    if (buf[0] != '\0') {
      fs::path p = Utf8ToPath(buf);
      if (!p.empty())
        return p;
    }
  }
  return user_dir / L"build";
}

bool HasRequiredApis(RimeApi* rime) {
  return rime && RIME_PROVIDED(rime, deploy) &&
         RIME_PROVIDED(rime, deploy_config_file) &&
         RIME_PROVIDED(rime, config_open) &&
         RIME_PROVIDED(rime, config_close) &&
         RIME_PROVIDED(rime, config_begin_list) &&
         RIME_PROVIDED(rime, config_next) && RIME_PROVIDED(rime, config_end);
}

bool GetRegularFileUnixMtimeSeconds(const fs::path& path,
                                    bool* out_exists,
                                    int64_t* out_unix_sec) {
  if (out_exists)
    *out_exists = false;
  if (out_unix_sec)
    *out_unix_sec = 0;

  WIN32_FILE_ATTRIBUTE_DATA data{};
  if (!::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
    const DWORD gle = ::GetLastError();
    if (gle == ERROR_FILE_NOT_FOUND || gle == ERROR_PATH_NOT_FOUND) {
      return true;
    }
    return false;
  }
  if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
      (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    return false;
  }
  const uint64_t ticks =
      (static_cast<uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) |
      data.ftLastWriteTime.dwLowDateTime;
  constexpr uint64_t kWindowsToUnixEpochTicks = 116444736000000000ULL;
  if (ticks < kWindowsToUnixEpochTicks) {
    return false;
  }
  if (out_exists)
    *out_exists = true;
  if (out_unix_sec) {
    *out_unix_sec =
        static_cast<int64_t>((ticks - kWindowsToUnixEpochTicks) / 10000000ULL);
  }
  return true;
}

bool LoadYamlDocument(std::string_view yaml_bytes,
                      yaml_document_t* out_doc,
                      std::string* out_error) {
  if (!out_doc)
    return false;
  std::memset(out_doc, 0, sizeof(*out_doc));
  if (yaml_bytes.find('\0') != std::string_view::npos) {
    if (out_error)
      *out_error = "YAML contains embedded NUL byte";
    return false;
  }
  if (yaml_bytes.size() >= 3u &&
      static_cast<unsigned char>(yaml_bytes[0]) == 0xEFu &&
      static_cast<unsigned char>(yaml_bytes[1]) == 0xBBu &&
      static_cast<unsigned char>(yaml_bytes[2]) == 0xBFu) {
    yaml_bytes.remove_prefix(3u);
  }
  if (yaml_bytes.empty()) {
    return true;
  }

  yaml_parser_t parser;
  if (!yaml_parser_initialize(&parser)) {
    if (out_error)
      *out_error = "failed to initialize YAML parser";
    return false;
  }
  struct ParserGuard {
    yaml_parser_t* p;
    ~ParserGuard() { yaml_parser_delete(p); }
  } guard{&parser};

  yaml_parser_set_encoding(&parser, YAML_UTF8_ENCODING);
  yaml_parser_set_input_string(
      &parser, reinterpret_cast<const unsigned char*>(yaml_bytes.data()),
      yaml_bytes.size());
  if (!yaml_parser_load(&parser, out_doc)) {
    if (out_error) {
      *out_error = parser.problem ? parser.problem : "invalid YAML document";
    }
    return false;
  }
  return true;
}

std::string NodeScalarText(const yaml_node_t* node) {
  if (!node || node->type != YAML_SCALAR_NODE || !node->data.scalar.value) {
    return {};
  }
  return std::string(
      reinterpret_cast<const char*>(node->data.scalar.value),
      node->data.scalar.length);
}

const yaml_node_t* FindMapValue(yaml_document_t* doc,
                                const yaml_node_t* map_node,
                                std::string_view key) {
  if (!doc || !map_node || map_node->type != YAML_MAPPING_NODE) {
    return nullptr;
  }
  for (const yaml_node_pair_t* pair = map_node->data.mapping.pairs.start;
       pair < map_node->data.mapping.pairs.top; ++pair) {
    const yaml_node_t* k = yaml_document_get_node(doc, pair->key);
    if (k && k->type == YAML_SCALAR_NODE && NodeScalarText(k) == key) {
      return yaml_document_get_node(doc, pair->value);
    }
  }
  return nullptr;
}

bool ParseNonNegativeInt64Strict(std::string_view text, int64_t* out_val) {
  if (!out_val || text.empty())
    return false;
  int64_t val = 0;
  for (char ch : text) {
    if (ch < '0' || ch > '9')
      return false;
    const int64_t digit = static_cast<int64_t>(ch - '0');
    if (val > ((std::numeric_limits<int64_t>::max)() - digit) / 10)
      return false;
    val = val * 10 + digit;
  }
  *out_val = val;
  return true;
}

bool VerifyBuildInfoTimestamps(std::string_view staging_weasel_bytes,
                               const fs::path& user_dir,
                               const fs::path& shared_dir,
                               std::string* out_diag) {
  yaml_document_t doc{};
  struct DocGuard {
    yaml_document_t* d;
    ~DocGuard() { yaml_document_delete(d); }
  } doc_guard{&doc};

  std::string err;
  if (!LoadYamlDocument(staging_weasel_bytes, &doc, &err)) {
    if (out_diag)
      *out_diag = "staging weasel.yaml failed YAML load: " + err;
    return false;
  }
  yaml_node_t* root = yaml_document_get_root_node(&doc);
  if (!root || root->type != YAML_MAPPING_NODE) {
    if (out_diag)
      *out_diag = "staging weasel.yaml root is not a mapping";
    return false;
  }
  const yaml_node_t* build_info = FindMapValue(&doc, root, "__build_info");
  const yaml_node_t* timestamps =
      FindMapValue(&doc, build_info, "timestamps");
  if (!timestamps || timestamps->type != YAML_MAPPING_NODE) {
    if (out_diag)
      *out_diag = "staging weasel.yaml missing __build_info/timestamps";
    return false;
  }

  std::map<std::string, int64_t> recorded;
  for (const yaml_node_pair_t* pair = timestamps->data.mapping.pairs.start;
       pair < timestamps->data.mapping.pairs.top; ++pair) {
    const yaml_node_t* k = yaml_document_get_node(&doc, pair->key);
    const yaml_node_t* v = yaml_document_get_node(&doc, pair->value);
    if (!k || !v || k->type != YAML_SCALAR_NODE ||
        v->type != YAML_SCALAR_NODE) {
      if (out_diag)
        *out_diag = "malformed __build_info/timestamps entry";
      return false;
    }
    int64_t ts = 0;
    const std::string key = NodeScalarText(k);
    const std::string val = NodeScalarText(v);
    if (key.empty() || !ParseNonNegativeInt64Strict(val, &ts)) {
      if (out_diag)
        *out_diag = "invalid timestamp in __build_info/timestamps for " + key;
      return false;
    }
    recorded[key] = ts;
  }

  // Verify active weasel.yaml source timestamp matches recorded "weasel".
  const auto weasel_it = recorded.find("weasel");
  if (weasel_it == recorded.end()) {
    if (out_diag)
      *out_diag = "staging weasel.yaml missing timestamps/weasel entry";
    return false;
  }
  bool user_weasel_exists = false;
  int64_t user_weasel_mtime = 0;
  if (!GetRegularFileUnixMtimeSeconds(user_dir / L"weasel.yaml",
                                      &user_weasel_exists,
                                      &user_weasel_mtime)) {
    if (out_diag)
      *out_diag = "failed to inspect user/weasel.yaml timestamp";
    return false;
  }
  bool active_weasel_exists = user_weasel_exists;
  int64_t active_weasel_mtime = user_weasel_mtime;
  if (!active_weasel_exists) {
    if (!GetRegularFileUnixMtimeSeconds(shared_dir / L"weasel.yaml",
                                        &active_weasel_exists,
                                        &active_weasel_mtime)) {
      if (out_diag)
        *out_diag = "failed to inspect shared/weasel.yaml timestamp";
      return false;
    }
  }
  if (!active_weasel_exists ||
      std::llabs(active_weasel_mtime - weasel_it->second) > 1) {
    if (out_diag) {
      *out_diag = "stale staging weasel.yaml: weasel source timestamp mismatch";
    }
    return false;
  }

  // Verify user/weasel.custom.yaml presence & timestamp match.
  bool custom_exists = false;
  int64_t custom_mtime = 0;
  if (!GetRegularFileUnixMtimeSeconds(user_dir / L"weasel.custom.yaml",
                                      &custom_exists, &custom_mtime)) {
    if (out_diag)
      *out_diag = "failed to inspect user/weasel.custom.yaml timestamp";
    return false;
  }
  const auto custom_it = recorded.find("weasel.custom");
  if (custom_exists) {
    if (custom_it == recorded.end() ||
        std::llabs(custom_it->second - custom_mtime) > 1) {
      if (out_diag) {
        *out_diag =
            "stale staging weasel.yaml: weasel.custom timestamp mismatch";
      }
      return false;
    }
  } else if (custom_it != recorded.end() && custom_it->second != 0) {
    if (out_diag) {
      *out_diag =
          "stale staging weasel.yaml: weasel.custom removed after build";
    }
    return false;
  }

  // Verify every additional recorded dependency entry.
  for (const auto& [dep_key, dep_ts] : recorded) {
    if (dep_key == "weasel" || dep_key == "weasel.custom")
      continue;
    const fs::path rel = Utf8ToPath(dep_key + ".yaml");
    if (rel.empty()) {
      if (out_diag)
        *out_diag = "invalid dependency key in __build_info/timestamps";
      return false;
    }
    bool found = false;
    int64_t actual_ts = 0;
    if (!GetRegularFileUnixMtimeSeconds(user_dir / rel, &found, &actual_ts)) {
      if (out_diag)
        *out_diag = "failed to inspect dependency timestamp for " + dep_key;
      return false;
    }
    if (!found &&
        !GetRegularFileUnixMtimeSeconds(shared_dir / rel, &found, &actual_ts)) {
      if (out_diag)
        *out_diag = "failed to inspect shared dependency timestamp for " +
                    dep_key;
      return false;
    }
    if (found) {
      if (std::llabs(actual_ts - dep_ts) > 1) {
        if (out_diag) {
          *out_diag = "stale staging weasel.yaml: timestamp mismatch for " +
                      dep_key;
        }
        return false;
      }
    } else if (dep_ts != 0) {
      if (out_diag) {
        *out_diag = "stale staging weasel.yaml: missing dependency " + dep_key;
      }
      return false;
    }
  }
  return true;
}

bool ShouldSkipDirectiveKey(std::string_view key) {
  if (key.empty())
    return true;
  if (key.find(':') != std::string_view::npos)
    return true;
  if (key.find("/@") != std::string_view::npos)
    return true;
  size_t pos = 0;
  while (pos <= key.size()) {
    const size_t slash = key.find('/', pos);
    const size_t end = (slash == std::string_view::npos) ? key.size() : slash;
    const std::string_view seg = key.substr(pos, end - pos);
    if (seg.empty() || seg == "+" || seg.find('@') != std::string_view::npos ||
        (seg.size() >= 2 && seg[0] == '_' && seg[1] == '_'))
      return true;
    if (slash == std::string_view::npos)
      break;
    pos = slash + 1;
  }
  return false;
}

bool EqualsIgnoreAsciiCase(std::string_view a, std::string_view b) {
  if (a.size() != b.size())
    return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

bool TryParsePlainBool(std::string_view s, bool* out_bool) {
  if (EqualsIgnoreAsciiCase(s, "true")) {
    *out_bool = true;
    return true;
  }
  if (EqualsIgnoreAsciiCase(s, "false")) {
    *out_bool = false;
    return true;
  }
  return false;
}

bool TryParsePlainInt(std::string_view s, int* out_int) {
  if (s.empty())
    return false;
  std::string copy(s);
  char* end = nullptr;
  errno = 0;
  long long v = 0;
  if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    v = std::strtoll(copy.c_str(), &end, 16);
  } else {
    size_t start = (s[0] == '-') ? 1u : 0u;
    if (start >= s.size())
      return false;
    for (size_t i = start; i < s.size(); ++i) {
      if (s[i] < '0' || s[i] > '9')
        return false;
    }
    v = std::strtoll(copy.c_str(), &end, 10);
  }
  if (errno != 0 || !end || *end != '\0' ||
      v < (std::numeric_limits<int>::min)() ||
      v > (std::numeric_limits<int>::max)()) {
    return false;
  }
  *out_int = static_cast<int>(v);
  return true;
}

bool TryParsePlainDouble(std::string_view s, double* out_double) {
  if (s.find('.') == std::string_view::npos)
    return false;
  std::string copy(s);
  char* end = nullptr;
  errno = 0;
  const double v = std::strtod(copy.c_str(), &end);
  if (errno != 0 || !end || *end != '\0' || !std::isfinite(v))
    return false;
  *out_double = v;
  return true;
}

bool TryParsePlainUint64(std::string_view s,
                         uint64_t* out_val,
                         bool hex_only) {
  if (!out_val || s.empty())
    return false;
  int base = 10;
  size_t digits_start = 0;
  if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    base = 16;
    digits_start = 2;
    for (size_t i = digits_start; i < s.size(); ++i) {
      const char c = s[i];
      const bool is_hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                          (c >= 'A' && c <= 'F');
      if (!is_hex)
        return false;
    }
  } else {
    if (hex_only)
      return false;
    for (char c : s) {
      if (c < '0' || c > '9')
        return false;
    }
  }
  std::string copy(s);
  char* end = nullptr;
  errno = 0;
  const unsigned long long v = std::strtoull(copy.c_str(), &end, base);
  if (errno != 0 || !end || *end != '\0')
    return false;
  *out_val = static_cast<uint64_t>(v);
  return true;
}

bool ScalarStringsMatch(std::string_view expected, std::string_view actual) {
  if (expected == actual)
    return true;
  uint64_t expected_hex = 0;
  uint64_t actual_num = 0;
  if (TryParsePlainUint64(expected, &expected_hex, true) &&
      TryParsePlainUint64(actual, &actual_num, false)) {
    return expected_hex == actual_num;
  }
  return false;
}

bool VerifyCompiledScalar(RimeApi* rime,
                          RimeConfig* weasel_cfg,
                          const std::string& key,
                          const yaml_node_t* scalar_node,
                          std::string* out_diag) {
  const std::string text = NodeScalarText(scalar_node);
  const bool is_plain = (scalar_node->data.scalar.style == YAML_PLAIN_SCALAR_STYLE);

  if (is_plain &&
      (text.empty() || text == "~" || EqualsIgnoreAsciiCase(text, "null"))) {
    if (RIME_PROVIDED(rime, config_get_item)) {
      RimeConfig item = {nullptr};
      if (rime->config_get_item(weasel_cfg, key.c_str(), &item) != False) {
        rime->config_close(&item);
        if (out_diag)
          *out_diag = "stale compiled weasel config: key not cleared: " + key;
        return false;
      }
      return true;
    }
    if (RIME_PROVIDED(rime, config_get_string)) {
      char buf[512] = {};
      if (rime->config_get_string(weasel_cfg, key.c_str(), buf, sizeof(buf)) !=
          False) {
        if (out_diag)
          *out_diag = "stale compiled weasel config: key not cleared: " + key;
        return false;
      }
    }
    return true;
  }

  if (is_plain && RIME_PROVIDED(rime, config_get_bool)) {
    bool expected = false;
    if (TryParsePlainBool(text, &expected)) {
      Bool actual = False;
      if (rime->config_get_bool(weasel_cfg, key.c_str(), &actual) == False ||
          (!!actual) != expected) {
        if (out_diag) {
          *out_diag = "stale compiled weasel config: bool mismatch at " + key;
        }
        return false;
      }
      return true;
    }
  }

  if (is_plain && RIME_PROVIDED(rime, config_get_int)) {
    int expected = 0;
    if (TryParsePlainInt(text, &expected)) {
      int actual = 0;
      if (rime->config_get_int(weasel_cfg, key.c_str(), &actual) == False ||
          actual != expected) {
        if (out_diag) {
          *out_diag = "stale compiled weasel config: int mismatch at " + key;
        }
        return false;
      }
      return true;
    }
  }

  if (is_plain && RIME_PROVIDED(rime, config_get_double)) {
    double expected = 0.0;
    if (TryParsePlainDouble(text, &expected)) {
      double actual = 0.0;
      if (rime->config_get_double(weasel_cfg, key.c_str(), &actual) == False ||
          std::fabs(actual - expected) > 1e-9) {
        if (out_diag) {
          *out_diag =
              "stale compiled weasel config: double mismatch at " + key;
        }
        return false;
      }
      return true;
    }
  }

  if (RIME_PROVIDED(rime, config_get_cstring)) {
    const char* actual = rime->config_get_cstring(weasel_cfg, key.c_str());
    if (!actual || !ScalarStringsMatch(text, actual)) {
      if (out_diag) {
        *out_diag = "stale compiled weasel config: string mismatch at " + key;
      }
      return false;
    }
    return true;
  }

  if (RIME_PROVIDED(rime, config_get_string)) {
    std::string buf((std::max<size_t>)(text.size() + 64u, 2048u), '\0');
    if (rime->config_get_string(weasel_cfg, key.c_str(), &buf[0],
                                buf.size()) == False ||
        !ScalarStringsMatch(text, std::string_view(buf.c_str()))) {
      if (out_diag) {
        *out_diag = "stale compiled weasel config: string mismatch at " + key;
      }
      return false;
    }
    return true;
  }
  return true;
}

bool VerifyCompiledNodeRecursive(RimeApi* rime,
                                 RimeConfig* weasel_cfg,
                                 yaml_document_t* doc,
                                 const yaml_node_t* node,
                                 const std::string& path,
                                 const std::set<std::string>* skip_prefixes,
                                 std::set<std::string>* recorded_keys,
                                 std::string* out_diag) {
  if (!node)
    return true;

  auto is_overridden = [&](const std::string& p) -> bool {
    if (!skip_prefixes)
      return false;
    for (const auto& ov : *skip_prefixes) {
      if (p == ov)
        return true;
      if (p.size() > ov.size() && p.compare(0, ov.size(), ov) == 0 &&
          p[ov.size()] == '/') {
        return true;
      }
    }
    return false;
  };

  if (node->type == YAML_MAPPING_NODE) {
    for (const yaml_node_pair_t* pair = node->data.mapping.pairs.start;
         pair < node->data.mapping.pairs.top; ++pair) {
      const yaml_node_t* k = yaml_document_get_node(doc, pair->key);
      const yaml_node_t* v = yaml_document_get_node(doc, pair->value);
      if (!k || k->type != YAML_SCALAR_NODE || !v)
        continue;
      const std::string key = NodeScalarText(k);
      const std::string child_path = path.empty() ? key : (path + "/" + key);
      if (ShouldSkipDirectiveKey(child_path))
        continue;
      if (recorded_keys && path.empty())
        recorded_keys->insert(child_path);
      if (is_overridden(child_path))
        continue;
      if (!VerifyCompiledNodeRecursive(rime, weasel_cfg, doc, v, child_path,
                                       skip_prefixes, recorded_keys,
                                       out_diag)) {
        return false;
      }
    }
    return true;
  }

  if (is_overridden(path))
    return true;

  if (node->type == YAML_SCALAR_NODE) {
    return VerifyCompiledScalar(rime, weasel_cfg, path, node, out_diag);
  }

  if (node->type == YAML_SEQUENCE_NODE &&
      RIME_PROVIDED(rime, config_list_size)) {
    const size_t expected_count =
        static_cast<size_t>(node->data.sequence.items.top -
                            node->data.sequence.items.start);
    const size_t actual_count =
        rime->config_list_size(weasel_cfg, path.c_str());
    if (actual_count != expected_count) {
      if (out_diag) {
        *out_diag = "stale compiled weasel config: list size mismatch at " +
                    path;
      }
      return false;
    }
    size_t idx = 0;
    for (const yaml_node_item_t* item = node->data.sequence.items.start;
         item < node->data.sequence.items.top; ++item, ++idx) {
      const yaml_node_t* elem = yaml_document_get_node(doc, *item);
      if (elem && elem->type == YAML_SCALAR_NODE) {
        const std::string elem_path = path + "/@" + std::to_string(idx);
        if (!VerifyCompiledScalar(rime, weasel_cfg, elem_path, elem,
                                  out_diag)) {
          return false;
        }
      }
    }
  }
  return true;
}

bool VerifyCompiledCustomPatches(RimeApi* rime,
                                 RimeConfig* weasel_cfg,
                                 std::string_view custom_bytes,
                                 bool has_custom,
                                 std::string_view base_weasel_bytes,
                                 std::string* out_diag) {
  std::set<std::string> custom_patch_keys;
  if (has_custom && !custom_bytes.empty()) {
    yaml_document_t doc{};
    struct DocGuard {
      yaml_document_t* d;
      ~DocGuard() { yaml_document_delete(d); }
    } doc_guard{&doc};
    std::string err;
    if (!LoadYamlDocument(custom_bytes, &doc, &err)) {
      if (out_diag)
        *out_diag = "weasel.custom.yaml failed YAML load: " + err;
      return false;
    }
    yaml_node_t* root = yaml_document_get_root_node(&doc);
    const yaml_node_t* patch = FindMapValue(&doc, root, "patch");
    if (patch && patch->type == YAML_MAPPING_NODE) {
      if (!VerifyCompiledNodeRecursive(rime, weasel_cfg, &doc, patch, "",
                                       nullptr, &custom_patch_keys, out_diag)) {
        return false;
      }
    }
  }

  if (!base_weasel_bytes.empty()) {
    yaml_document_t doc{};
    struct DocGuard {
      yaml_document_t* d;
      ~DocGuard() { yaml_document_delete(d); }
    } doc_guard{&doc};
    std::string err;
    if (!LoadYamlDocument(base_weasel_bytes, &doc, &err)) {
      if (out_diag)
        *out_diag = "base weasel.yaml failed YAML load: " + err;
      return false;
    }
    yaml_node_t* root = yaml_document_get_root_node(&doc);
    const yaml_node_t* style_node = FindMapValue(&doc, root, "style");
    if (style_node && style_node->type == YAML_MAPPING_NODE) {
      if (!VerifyCompiledNodeRecursive(rime, weasel_cfg, &doc, style_node,
                                       "style", &custom_patch_keys, nullptr,
                                       out_diag)) {
        return false;
      }
    }
  }
  return true;
}

}  // namespace

WorkspaceDeploymentResult ExecuteWorkspaceDeployment(
    RimeApi* rime,
    const fs::path& user_dir,
    const fs::path& shared_dir) {
  WorkspaceDeploymentResult res;

  if (!HasRequiredApis(rime)) {
    res.diagnostic = "required Rime deployment APIs unavailable";
    return res;
  }

  // Validate user custom YAML files before invoking deploy so malformed custom
  // files can never silently pass behind a stale compiled build artifact.
  if (!ValidateOptionalCustomYaml(user_dir / L"default.custom.yaml",
                                  "default.custom.yaml", &res.diagnostic)) {
    return res;
  }
  if (!ValidateOptionalCustomYaml(user_dir / L"weasel.custom.yaml",
                                  "weasel.custom.yaml", &res.diagnostic)) {
    return res;
  }

  const fs::path staging_dir = ResolveStagingDir(rime, user_dir);

  if (rime->deploy() == False) {
    res.diagnostic = "rime->deploy() returned False";
    return res;
  }

  if (!RegularNonEmptyFileExists(staging_dir / L"default.yaml")) {
    res.diagnostic = "compiled staging default.yaml is missing or empty";
    return res;
  }

  {
    RimeConfig def_cfg = {nullptr};
    if (rime->config_open("default", &def_cfg) == False) {
      res.diagnostic = "failed to open deployed default config";
      return res;
    }
    RimeConfigIterator it = {};
    const bool has_list =
        rime->config_begin_list(&it, &def_cfg, "schema_list") != False;
    bool has_entry = false;
    if (has_list) {
      has_entry = rime->config_next(&it) != False;
      rime->config_end(&it);
    }
    rime->config_close(&def_cfg);
    if (!has_list || !has_entry) {
      res.diagnostic = "deployed default config has empty or missing schema_list";
      return res;
    }
  }

  const bool weasel_deploy_ok =
      (rime->deploy_config_file("weasel.yaml", "config_version") != False);

  // Locate and syntax-check source weasel.yaml (user overrides shared).
  const fs::path user_weasel = user_dir / L"weasel.yaml";
  const fs::path shared_weasel = shared_dir / L"weasel.yaml";
  std::string user_weasel_bytes;
  std::string shared_weasel_bytes;
  std::string weasel_src_err;
  const FileReadStatus user_weasel_st =
      ReadRegularFileNoReparse(user_weasel, &user_weasel_bytes, &weasel_src_err);
  if (user_weasel_st == FileReadStatus::kError) {
    res.diagnostic = "failed to read user weasel.yaml: " + weasel_src_err;
    return res;
  }
  const FileReadStatus shared_weasel_st = ReadRegularFileNoReparse(
      shared_weasel, &shared_weasel_bytes, &weasel_src_err);
  if (shared_weasel_st == FileReadStatus::kError) {
    res.diagnostic = "failed to read shared weasel.yaml: " + weasel_src_err;
    return res;
  }
  const bool has_user_weasel = (user_weasel_st == FileReadStatus::kOk);
  const bool has_shared_weasel = (shared_weasel_st == FileReadStatus::kOk);
  if (!has_user_weasel && !has_shared_weasel) {
    res.diagnostic = "weasel.yaml source is missing from user and shared dirs";
    return res;
  }
  const std::string_view active_weasel_bytes =
      has_user_weasel ? std::string_view(user_weasel_bytes)
                      : std::string_view(shared_weasel_bytes);
  std::string weasel_yaml_err;
  if (!ValidateYamlStreamSyntax(active_weasel_bytes, &weasel_yaml_err)) {
    res.diagnostic = "source weasel.yaml invalid YAML: " + weasel_yaml_err;
    return res;
  }

  const fs::path staging_weasel = staging_dir / L"weasel.yaml";
  if (!RegularNonEmptyFileExists(staging_weasel)) {
    res.diagnostic = weasel_deploy_ok
                         ? "compiled staging weasel.yaml is missing or empty"
                         : "deploy_config_file(weasel.yaml) failed and staging weasel.yaml is missing or empty";
    return res;
  }

  const fs::path sidecar_path = staging_dir / kWeaselFingerprintSidecarName;
  bool should_write_sidecar = weasel_deploy_ok;
  {
    RimeConfig weasel_cfg = {nullptr};
    if (rime->config_open("weasel", &weasel_cfg) == False) {
      res.diagnostic = weasel_deploy_ok
                           ? "failed to open deployed weasel config"
                           : "deploy_config_file(weasel.yaml) failed and deployed weasel config is unreadable";
      return res;
    }

    std::string staging_bytes;
    std::string staging_err;
    if (ReadRegularFileNoReparse(staging_weasel, &staging_bytes,
                                 &staging_err) != FileReadStatus::kOk) {
      rime->config_close(&weasel_cfg);
      res.diagnostic =
          "failed to read staging weasel.yaml for staleness check: " +
          staging_err;
      return res;
    }

    std::string custom_bytes;
    std::string custom_err;
    const FileReadStatus custom_st = ReadRegularFileNoReparse(
        user_dir / L"weasel.custom.yaml", &custom_bytes, &custom_err);
    if (custom_st == FileReadStatus::kError) {
      rime->config_close(&weasel_cfg);
      res.diagnostic = "failed to read weasel.custom.yaml: " + custom_err;
      return res;
    }
    const bool has_custom = (custom_st == FileReadStatus::kOk);

    std::string current_inputs_hex;
    std::string current_output_hex;
    if (!ComputeInputsFingerprintHex(has_shared_weasel, shared_weasel_bytes,
                                     has_user_weasel, user_weasel_bytes,
                                     has_custom, custom_bytes,
                                     &current_inputs_hex) ||
        !ComputeSha256Hex(staging_bytes, &current_output_hex)) {
      rime->config_close(&weasel_cfg);
      res.diagnostic = "failed to compute SHA-256 fingerprint for weasel inputs";
      return res;
    }

    if (!weasel_deploy_ok) {
      std::string sidecar_bytes;
      std::string sidecar_err;
      const FileReadStatus sidecar_st =
          ReadRegularFileNoReparse(sidecar_path, &sidecar_bytes, &sidecar_err);
      if (sidecar_st == FileReadStatus::kError) {
        rime->config_close(&weasel_cfg);
        res.diagnostic =
            "failed to read weasel fingerprint sidecar: " + sidecar_err;
        return res;
      }
      if (sidecar_st == FileReadStatus::kOk) {
        std::string rec_inputs;
        std::string rec_output;
        if (!ParseFingerprintSidecar(sidecar_bytes, &rec_inputs, &rec_output) ||
            rec_inputs != current_inputs_hex ||
            rec_output != current_output_hex) {
          rime->config_close(&weasel_cfg);
          res.diagnostic =
              "stale staging weasel.yaml: input or output fingerprint mismatch";
          return res;
        }
      } else {
        should_write_sidecar = true;
      }
    }

    if (!VerifyBuildInfoTimestamps(staging_bytes, user_dir, shared_dir,
                                   &res.diagnostic)) {
      rime->config_close(&weasel_cfg);
      return res;
    }

    if (!VerifyCompiledCustomPatches(rime, &weasel_cfg, custom_bytes,
                                     has_custom, active_weasel_bytes,
                                     &res.diagnostic)) {
      rime->config_close(&weasel_cfg);
      return res;
    }
    if (!weasel_deploy_ok) {
      res.weasel_config_no_change_accepted = true;
    }
    rime->config_close(&weasel_cfg);

    if (should_write_sidecar) {
      std::string write_err;
      if (!WriteRegularFileAtomically(
              sidecar_path,
              FormatFingerprintSidecar(current_inputs_hex, current_output_hex),
              &write_err)) {
        res.ok = false;
        res.weasel_config_no_change_accepted = false;
        res.diagnostic = write_err;
        return res;
      }
    }
  }

  res.ok = true;
  return res;
}

}  // namespace hare
