// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "UserDataImport.h"

#include "CloudCrypto.h"
#include "SettingsDescriptors.h"
#include "SkinCatalog.h"
#include "UserDictionarySnapshot.h"
#include "../RimeWithWeasel/SkinConfig.h"
#include "../RimeWithWeasel/SkinYaml.h"

#include <HareUserDirectory.h>
#include <bcrypt.h>

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <limits>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#pragma comment(lib, "bcrypt.lib")

namespace fs = std::filesystem;

namespace hare {

namespace {

constexpr size_t kStreamChunkBytes = 64u * 1024u;
constexpr size_t kMaxConfigYamlBytes = 16u * 1024u * 1024u;
constexpr size_t kMaxDictHeaderScanBytes = 512u * 1024u;

struct HandleCloser {
  HANDLE h = INVALID_HANDLE_VALUE;
  ~HandleCloser() {
    if (h != INVALID_HANDLE_VALUE && h != nullptr)
      ::CloseHandle(h);
  }
  HandleCloser() = default;
  explicit HandleCloser(HANDLE handle) : h(handle) {}
  HandleCloser(const HandleCloser&) = delete;
  HandleCloser& operator=(const HandleCloser&) = delete;
};

struct FindCloser {
  HANDLE h = INVALID_HANDLE_VALUE;
  ~FindCloser() {
    if (h != INVALID_HANDLE_VALUE && h != nullptr)
      ::FindClose(h);
  }
};

std::wstring ToLowerAsciiWide(std::wstring_view in) {
  std::wstring out;
  out.reserve(in.size());
  for (wchar_t ch : in) {
    if (ch >= L'A' && ch <= L'Z')
      out.push_back(static_cast<wchar_t>(ch - L'A' + L'a'));
    else
      out.push_back(ch);
  }
  return out;
}

std::string ToLowerAscii(std::string_view in) {
  std::string out;
  out.reserve(in.size());
  for (char ch : in) {
    if (ch >= 'A' && ch <= 'Z')
      out.push_back(static_cast<char>(ch - 'A' + 'a'));
    else
      out.push_back(ch);
  }
  return out;
}

bool EndsWithInsensitive(std::wstring_view text, std::wstring_view suffix) {
  if (text.size() < suffix.size())
    return false;
  const std::wstring_view tail = text.substr(text.size() - suffix.size());
  return ::CompareStringOrdinal(tail.data(), static_cast<int>(tail.size()),
                                suffix.data(), static_cast<int>(suffix.size()),
                                TRUE) == CSTR_EQUAL;
}

bool StartsWithInsensitive(std::wstring_view text, std::wstring_view prefix) {
  if (text.size() < prefix.size())
    return false;
  const std::wstring_view head = text.substr(0, prefix.size());
  return ::CompareStringOrdinal(head.data(), static_cast<int>(head.size()),
                                prefix.data(), static_cast<int>(prefix.size()),
                                TRUE) == CSTR_EQUAL;
}

bool EqualOrdinalInsensitive(std::wstring_view a, std::wstring_view b) {
  if (a.size() != b.size())
    return false;
  return ::CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
                                static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

std::wstring LowerOrdinalKey(const std::wstring& s) {
  if (s.empty())
    return {};
  std::wstring out = s;
  ::LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, s.c_str(),
                  static_cast<int>(s.size()), &out[0],
                  static_cast<int>(out.size()), nullptr, nullptr, 0);
  return out;
}

bool IsWindowsReservedComponent(const std::wstring& comp) {
  const size_t dot = comp.find(L'.');
  const std::wstring stem =
      ToLowerAsciiWide(dot == std::wstring::npos ? comp : comp.substr(0, dot));
  if (stem == L"con" || stem == L"prn" || stem == L"aux" || stem == L"nul")
    return true;
  if (stem.size() == 4 && stem[3] >= L'1' && stem[3] <= L'9' &&
      (stem.compare(0, 3, L"com") == 0 || stem.compare(0, 3, L"lpt") == 0)) {
    return true;
  }
  return false;
}

bool IsSafePathComponent(const std::wstring& comp) {
  if (comp.empty() || comp.size() > 255u || comp == L"." || comp == L"..")
    return false;
  if (comp.back() == L'.' || comp.back() == L' ')
    return false;
  if (comp.find_first_of(L"/\\:*?\"<>|") != std::wstring::npos)
    return false;
  for (wchar_t ch : comp) {
    if (ch < 0x20u || ch == 0x7Fu)
      return false;
  }
  if (IsWindowsReservedComponent(comp))
    return false;
  // Validate UTF-16 -> UTF-8 round-trip (reject unpaired surrogates).
  if (::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, comp.data(),
                            static_cast<int>(comp.size()), nullptr, 0, nullptr,
                            nullptr) <= 0) {
    return false;
  }
  return true;
}

bool GetFinalPathFromHandle(HANDLE h, std::wstring* out) {
  if (!out || h == INVALID_HANDLE_VALUE)
    return false;
  const DWORD len =
      ::GetFinalPathNameByHandleW(h, nullptr, 0, FILE_NAME_NORMALIZED);
  if (len == 0)
    return false;
  std::wstring buf(len, L'\0');
  const DWORD written =
      ::GetFinalPathNameByHandleW(h, &buf[0], len, FILE_NAME_NORMALIZED);
  if (written == 0 || written >= len)
    return false;
  buf.resize(written);
  *out = std::move(buf);
  return true;
}

std::wstring StripExtendedPrefix(const std::wstring& path) {
  if (path.rfind(L"\\\\?\\UNC\\", 0) == 0)
    return L"\\\\" + path.substr(8);
  if (path.rfind(L"\\\\?\\", 0) == 0)
    return path.substr(4);
  return path;
}

bool IsLocalSupportedVolumeHandle(HANDLE hdir) {
  std::wstring final_path;
  if (!GetFinalPathFromHandle(hdir, &final_path))
    return false;
  // Reject UNC / network shares for transactional local import.
  if (final_path.rfind(L"\\\\?\\UNC\\", 0) == 0)
    return false;
  const std::wstring stripped = StripExtendedPrefix(final_path);
  if (stripped.size() < 3 || stripped[1] != L':' || stripped[2] != L'\\')
    return false;
  const std::wstring root_drive = stripped.substr(0, 3);
  const UINT drive_type = ::GetDriveTypeW(root_drive.c_str());
  if (drive_type != DRIVE_FIXED && drive_type != DRIVE_REMOVABLE &&
      drive_type != DRIVE_RAMDISK) {
    return false;
  }
  wchar_t fs_name[64] = {};
  DWORD flags = 0;
  if (!::GetVolumeInformationByHandleW(hdir, nullptr, 0, nullptr, nullptr,
                                       &flags, fs_name, _countof(fs_name))) {
    return false;
  }
  // Require NTFS / ReFS / local filesystem supporting file IDs & atomic rename.
  return EqualOrdinalInsensitive(fs_name, L"NTFS") ||
         EqualOrdinalInsensitive(fs_name, L"ReFS");
}

bool CheckAncestorsOverlapByIdentity(const fs::path& candidate_path,
                                     const FileIdentity& other_id) {
  if (!other_id.valid)
    return false;
  fs::path cur = candidate_path;
  for (int depth = 0; depth < 64 && !cur.empty(); ++depth) {
    std::wstring fp;
    FileIdentity id;
    bool is_reparse = false;
    bool local = false;
    if (QueryDirectoryFinalPathAndId(cur, &fp, &id, &is_reparse, &local)) {
      if (id == other_id)
        return true;
    }
    const fs::path parent = cur.parent_path();
    if (parent == cur)
      break;
    cur = parent;
  }
  return false;
}

bool IsHardExcludedDirectoryName(const std::wstring& name, size_t depth) {
  const std::wstring lower = ToLowerAsciiWide(name);
  if (lower == L"build" || lower == L"trash" || lower == L".git" ||
      lower == L".hg" || lower == L".svn") {
    return true;
  }
  if (StartsWithInsensitive(lower, L".hare-"))
    return true;
  if (EndsWithInsensitive(lower, L".userdb"))
    return true;
  // M3: Top-level sync/ is routed solely through snapshot discovery; any nested
  // sync/ directory inside dicts/, lua/, opencc/, etc. is hard-excluded.
  if (depth > 0 && lower == L"sync")
    return true;
  return false;
}

bool IsHardExcludedFile(const std::wstring& filename,
                        size_t /*depth*/,
                        std::string* out_reason) {
  const std::wstring lower = ToLowerAsciiWide(filename);

  // M3: Hard-exclude machine/distribution files at root AND every recursive
  // depth so files like dicts\installation.yaml never enter the ordinary plan.
  if (lower == L"installation.yaml" || lower == L"user.yaml" ||
      lower == L"weasel.yaml" || lower == L"default.yaml" ||
      lower == L"weasel.log") {
    if (out_reason)
      *out_reason = "excluded_machine_or_distribution_file";
    return true;
  }

  if (lower == L"current" || lower == L"lock" || lower == L"log" ||
      StartsWithInsensitive(lower, L"manifest-")) {
    if (out_reason)
      *out_reason = "excluded_raw_database_file";
    return true;
  }

  if (!lower.empty() && lower.back() == L'~') {
    if (out_reason)
      *out_reason = "excluded_backup_or_temp";
    return true;
  }

  static const wchar_t* const kExcludedExts[] = {
      L".log",  L".bak",  L".tmp",  L".temp", L".part", L".swp",  L".swo",
      L".lock", L".exe",  L".dll",  L".sys",  L".com",  L".bat",  L".cmd",
      L".ps1",  L".vbs",  L".js",   L".lnk",  L".zip",  L".7z",   L".rar",
      L".tar",  L".gz",   L".ssf",  L".ldb",  L".sst",
  };
  for (const wchar_t* ext : kExcludedExts) {
    if (EndsWithInsensitive(lower, ext)) {
      if (out_reason)
        *out_reason = "hard_excluded";
      return true;
    }
  }
  return false;
}

bool ReadHandleBoundedString(HANDLE hfile,
                             size_t max_bytes,
                             std::string* out,
                             bool* out_too_large = nullptr) {
  if (!out)
    return false;
  out->clear();
  if (out_too_large)
    *out_too_large = false;

  LARGE_INTEGER zero = {};
  if (!::SetFilePointerEx(hfile, zero, nullptr, FILE_BEGIN))
    return false;

  LARGE_INTEGER file_size = {};
  if (!::GetFileSizeEx(hfile, &file_size) || file_size.QuadPart < 0)
    return false;
  if (static_cast<uint64_t>(file_size.QuadPart) > max_bytes) {
    if (out_too_large)
      *out_too_large = true;
    return false;
  }

  const size_t expected = static_cast<size_t>(file_size.QuadPart);
  out->resize(expected);
  size_t total_read = 0;
  while (total_read < expected) {
    const DWORD to_read = static_cast<DWORD>(
        (std::min<size_t>)(expected - total_read, kStreamChunkBytes));
    DWORD got = 0;
    if (!::ReadFile(hfile, &(*out)[total_read], to_read, &got, nullptr)) {
      out->clear();
      return false;
    }
    if (got == 0)
      break;
    total_read += got;
  }
  out->resize(total_read);
  return true;
}

bool ValidateOrdinaryYamlAndExtractDeps(
    const std::string& content,
    bool allow_empty_placeholder,
    bool* out_is_empty_placeholder,
    bool* out_uses_lua,
    std::vector<std::string>* out_root_yaml_deps,
    std::string* out_error) {
  if (out_is_empty_placeholder)
    *out_is_empty_placeholder = false;
  if (out_uses_lua)
    *out_uses_lua = false;

  weasel::SkinYamlLimits limits;
  limits.max_bytes = kMaxConfigYamlBytes;
  limits.max_depth = 64;
  limits.max_scalars = 500000;
  limits.reject_duplicate_keys = false;
  limits.reject_aliases = false;
  limits.reject_tags = false;
  limits.reject_merge_keys = false;
  limits.require_single_document = false;

  std::vector<weasel::SkinYamlEvent> events;
  weasel::SkinYamlError err = weasel::SkinYamlError::kOk;
  std::string detail;
  if (!weasel::InspectYamlEvents(content, limits, &events, &err, &detail)) {
    if (err == weasel::SkinYamlError::kEmptyDocument && allow_empty_placeholder) {
      if (out_is_empty_placeholder)
        *out_is_empty_placeholder = true;
      return true;
    }
    if (out_error)
      *out_error = detail.empty() ? "yaml_parse_error" : detail;
    return false;
  }

  bool has_meaningful_node = false;
  std::string pending_key;
  bool expect_value = false;
  int mapping_depth = 0;
  bool in_dependencies_seq = false;
  int deps_seq_depth = 0;

  auto record_ref = [&](const std::string& raw_ref) {
    if (!out_root_yaml_deps || raw_ref.empty())
      return;
    // Handle __include / __patch syntax like "preset_file:/section"
    std::string base = raw_ref;
    const size_t colon = base.find(':');
    if (colon != std::string::npos)
      base = base.substr(0, colon);
    if (base.empty() || base.find_first_of("/\\:*?\"<>|") != std::string::npos)
      return;
    if (base == "." || base == "..")
      return;
    // Normalize to root YAML filename
    if (base.size() < 5 ||
        ToLowerAscii(base.substr(base.size() - 5)) != ".yaml") {
      base += ".yaml";
    }
    out_root_yaml_deps->push_back(base);
  };

  for (const auto& ev : events) {
    if (ev.kind == weasel::SkinYamlEventKind::kMappingStart) {
      has_meaningful_node = true;
      ++mapping_depth;
      expect_value = false;
    } else if (ev.kind == weasel::SkinYamlEventKind::kMappingEnd) {
      if (mapping_depth > 0)
        --mapping_depth;
      expect_value = false;
    } else if (ev.kind == weasel::SkinYamlEventKind::kSequenceStart) {
      has_meaningful_node = true;
      if (expect_value && pending_key == "dependencies") {
        in_dependencies_seq = true;
        deps_seq_depth = 1;
      } else if (in_dependencies_seq) {
        ++deps_seq_depth;
      }
      expect_value = false;
    } else if (ev.kind == weasel::SkinYamlEventKind::kSequenceEnd) {
      if (in_dependencies_seq) {
        --deps_seq_depth;
        if (deps_seq_depth <= 0)
          in_dependencies_seq = false;
      }
      expect_value = false;
    } else if (ev.kind == weasel::SkinYamlEventKind::kScalar) {
      if (!ev.value.empty())
        has_meaningful_node = true;

      if (ev.value.rfind("lua_processor@", 0) == 0 ||
          ev.value.rfind("lua_segmentor@", 0) == 0 ||
          ev.value.rfind("lua_translator@", 0) == 0 ||
          ev.value.rfind("lua_filter@", 0) == 0) {
        if (out_uses_lua)
          *out_uses_lua = true;
      }

      if (in_dependencies_seq && deps_seq_depth == 1) {
        record_ref(ev.value);
      } else if (expect_value) {
        if (pending_key == "import_preset" || pending_key == "__include" ||
            pending_key == "__patch" || pending_key == "include") {
          record_ref(ev.value);
        }
        expect_value = false;
        pending_key.clear();
      } else if (mapping_depth > 0) {
        pending_key = ev.value;
        expect_value = true;
      }
    }
  }

  if (!has_meaningful_node && allow_empty_placeholder &&
      out_is_empty_placeholder) {
    *out_is_empty_placeholder = true;
  }
  return true;
}

bool ValidateDictYamlHeader(HANDLE hfile, std::string* out_error) {
  LARGE_INTEGER zero = {};
  if (!::SetFilePointerEx(hfile, zero, nullptr, FILE_BEGIN))
    return false;

  std::string head;
  head.reserve(64u * 1024u);
  std::vector<char> chunk(kStreamChunkBytes);
  while (head.size() < kMaxDictHeaderScanBytes) {
    const DWORD to_read = static_cast<DWORD>(
        (std::min<size_t>)(chunk.size(), kMaxDictHeaderScanBytes - head.size()));
    DWORD got = 0;
    if (!::ReadFile(hfile, chunk.data(), to_read, &got, nullptr))
      return false;
    if (got == 0)
      break;
    head.append(chunk.data(), got);
    // Stop once we see the YAML document-end marker "..." on its own line.
    size_t pos = 0;
    while (pos < head.size()) {
      const size_t nl = head.find('\n', pos);
      const size_t line_end = (nl == std::string::npos) ? head.size() : nl;
      size_t trimmed_end = line_end;
      if (trimmed_end > pos && head[trimmed_end - 1] == '\r')
        --trimmed_end;
      if (trimmed_end - pos == 3 && head.compare(pos, 3, "...") == 0) {
        head.resize(line_end);
        goto parse_header;
      }
      if (nl == std::string::npos)
        break;
      pos = nl + 1;
    }
  }

parse_header:
  weasel::SkinYamlLimits limits;
  limits.max_bytes = kMaxDictHeaderScanBytes;
  limits.max_depth = 32;
  limits.max_scalars = 50000;
  limits.reject_duplicate_keys = false;
  limits.reject_aliases = false;
  limits.reject_tags = false;
  limits.reject_merge_keys = false;
  limits.require_single_document = false;
  std::vector<weasel::SkinYamlEvent> events;
  weasel::SkinYamlError err = weasel::SkinYamlError::kOk;
  std::string detail;
  if (!weasel::InspectYamlEvents(head, limits, &events, &err, &detail)) {
    if (out_error)
      *out_error = detail.empty() ? "invalid_dict_yaml_header" : detail;
    return false;
  }
  return true;
}

bool IsKnownSharedBuiltInYaml(const std::string& filename,
                              const fs::path& shared_dir) {
  const std::string lower = ToLowerAscii(filename);
  if (lower == "default.yaml" || lower == "weasel.yaml" ||
      lower == "symbols.yaml" || lower == "punctuation.yaml" ||
      lower == "key_bindings.yaml") {
    return true;
  }
  if (!shared_dir.empty()) {
    const fs::path p = shared_dir / fs::u8path(filename);
    if (::GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES)
      return true;
  }
  return false;
}

void InspectTargetFileState(const fs::path& target_root,
                            bool target_exists,
                            const std::wstring& relative_path,
                            const std::array<uint8_t, 32>& source_sha256,
                            uint64_t max_bytes,
                            const std::atomic<bool>* cancel,
                            DestinationFileState* out_state,
                            std::array<uint8_t, 32>* out_target_sha256,
                            uint64_t* out_target_size,
                            FileIdentity* out_target_identity) {
  *out_state = DestinationFileState::kMissing;
  out_target_sha256->fill(0);
  if (out_target_size)
    *out_target_size = 0;
  if (out_target_identity)
    *out_target_identity = {};
  if (!target_exists)
    return;

  std::string chain_err;
  if (!VerifyExistingDirectoryChainNoReparse(target_root, relative_path,
                                             &chain_err)) {
    *out_state = DestinationFileState::kReadError;
    return;
  }

  const fs::path dst = target_root / relative_path;
  const DWORD attrs = ::GetFileAttributesW(dst.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES) {
    const DWORD err = ::GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
      *out_state = DestinationFileState::kMissing;
    } else {
      *out_state = DestinationFileState::kReadError;
    }
    return;
  }
  if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
      (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    *out_state = DestinationFileState::kReadError;
    return;
  }

  HANDLE h = INVALID_HANDLE_VALUE;
  bool is_reparse = false;
  bool is_multilink = false;
  FileIdentity target_id;
  if (!OpenSafeNoFollowFile(dst, GENERIC_READ, &h, &target_id, nullptr,
                            &is_reparse, &is_multilink, nullptr)) {
    *out_state = DestinationFileState::kReadError;
    return;
  }
  HandleCloser closer(h);
  uint64_t target_size = 0;
  if (!ComputeFileSha256Streaming(h, max_bytes, cancel, out_target_sha256,
                                  &target_size)) {
    *out_state = DestinationFileState::kReadError;
    return;
  }
  if (out_target_size)
    *out_target_size = target_size;
  if (out_target_identity)
    *out_target_identity = target_id;
  if (*out_target_sha256 == source_sha256) {
    *out_state = DestinationFileState::kPresentIdentical;
  } else {
    *out_state = DestinationFileState::kPresentDifferent;
  }
}

}  // namespace

std::string GenerateImportTokenHex(size_t byte_count) {
  if (byte_count == 0)
    byte_count = 16;
  std::vector<uint8_t> bytes(byte_count, 0);
  if (!BCRYPT_SUCCESS(::BCryptGenRandom(
          nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
          BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
    return {};
  }
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(byte_count * 2u);
  for (uint8_t b : bytes) {
    out.push_back(kHex[(b >> 4) & 0x0F]);
    out.push_back(kHex[b & 0x0F]);
  }
  return out;
}

bool IsSafeRelativeImportPath(const std::wstring& rel_path) {
  if (rel_path.empty() || rel_path.size() > 1024u)
    return false;
  if (rel_path.front() == L'\\' || rel_path.front() == L'/' ||
      rel_path.back() == L'\\' || rel_path.back() == L'/') {
    return false;
  }
  if (rel_path.find(L':') != std::wstring::npos)
    return false;

  size_t pos = 0;
  size_t depth = 0;
  while (pos < rel_path.size()) {
    const size_t sep = rel_path.find_first_of(L"\\/", pos);
    const std::wstring comp =
        (sep == std::wstring::npos) ? rel_path.substr(pos)
                                    : rel_path.substr(pos, sep - pos);
    if (!IsSafePathComponent(comp))
      return false;
    ++depth;
    if (depth > kImportDefaultMaxDepth + 4u)
      return false;
    if (sep == std::wstring::npos)
      break;
    pos = sep + 1;
  }
  return depth > 0;
}

bool OpenSafeNoFollowFile(const fs::path& path,
                          DWORD access,
                          HANDLE* out_handle,
                          FileIdentity* out_id,
                          uint64_t* out_size,
                          bool* out_is_reparse,
                          bool* out_is_multilink,
                          DWORD* out_win32_error) {
  if (out_handle)
    *out_handle = INVALID_HANDLE_VALUE;
  if (out_is_reparse)
    *out_is_reparse = false;
  if (out_is_multilink)
    *out_is_multilink = false;
  if (out_win32_error)
    *out_win32_error = ERROR_SUCCESS;

  const DWORD attrs = ::GetFileAttributesW(path.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES) {
    if (out_win32_error)
      *out_win32_error = ::GetLastError();
    return false;
  }
  if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    if (out_is_reparse)
      *out_is_reparse = true;
    return false;
  }
  if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
      (attrs & FILE_ATTRIBUTE_DEVICE) != 0) {
    return false;
  }

  HANDLE h = ::CreateFileW(
      path.c_str(), access,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN,
      nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    if (out_win32_error)
      *out_win32_error = ::GetLastError();
    return false;
  }

  BY_HANDLE_FILE_INFORMATION info = {};
  if (!::GetFileInformationByHandle(h, &info)) {
    if (out_win32_error)
      *out_win32_error = ::GetLastError();
    ::CloseHandle(h);
    return false;
  }
  if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    if (out_is_reparse)
      *out_is_reparse = true;
    ::CloseHandle(h);
    return false;
  }
  if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_DEVICE) != 0 ||
      ::GetFileType(h) != FILE_TYPE_DISK) {
    ::CloseHandle(h);
    return false;
  }
  if (info.nNumberOfLinks > 1u) {
    if (out_is_multilink)
      *out_is_multilink = true;
    ::CloseHandle(h);
    return false;
  }

  if (out_id) {
    out_id->volume_serial = info.dwVolumeSerialNumber;
    out_id->index_high = info.nFileIndexHigh;
    out_id->index_low = info.nFileIndexLow;
    out_id->valid = true;
  }
  if (out_size) {
    *out_size = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) |
                static_cast<uint64_t>(info.nFileSizeLow);
  }
  if (out_handle) {
    *out_handle = h;
  } else {
    ::CloseHandle(h);
  }
  return true;
}

bool QueryDirectoryFinalPathAndId(const fs::path& dir,
                                  std::wstring* out_final_path,
                                  FileIdentity* out_id,
                                  bool* out_is_reparse,
                                  bool* out_local_volume) {
  if (out_final_path)
    out_final_path->clear();
  if (out_id)
    *out_id = FileIdentity{};
  if (out_is_reparse)
    *out_is_reparse = false;
  if (out_local_volume)
    *out_local_volume = false;

  const DWORD attrs = ::GetFileAttributesW(dir.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES)
    return false;
  if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    if (out_is_reparse)
      *out_is_reparse = true;
    return false;
  }
  if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0)
    return false;

  HandleCloser h(::CreateFileW(
      dir.c_str(), FILE_READ_ATTRIBUTES,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING,
      FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  if (h.h == INVALID_HANDLE_VALUE)
    return false;

  BY_HANDLE_FILE_INFORMATION info = {};
  if (!::GetFileInformationByHandle(h.h, &info))
    return false;
  if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    if (out_is_reparse)
      *out_is_reparse = true;
    return false;
  }
  if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
    return false;

  std::wstring final_path;
  if (!GetFinalPathFromHandle(h.h, &final_path))
    return false;

  if (out_final_path)
    *out_final_path = StripExtendedPrefix(final_path);
  if (out_id) {
    out_id->volume_serial = info.dwVolumeSerialNumber;
    out_id->index_high = info.nFileIndexHigh;
    out_id->index_low = info.nFileIndexLow;
    out_id->valid = true;
  }
  if (out_local_volume)
    *out_local_volume = IsLocalSupportedVolumeHandle(h.h);
  return true;
}

bool VerifyExistingDirectoryChainNoReparse(const fs::path& root,
                                           const std::wstring& relative_subpath,
                                           std::string* out_error) {
  if (!IsSafeRelativeImportPath(relative_subpath)) {
    if (out_error)
      *out_error = "unsafe_relative_path";
    return false;
  }
  fs::path current = root;
  size_t pos = 0;
  for (;;) {
    const size_t sep = relative_subpath.find_first_of(L"\\/", pos);
    if (sep == std::wstring::npos)
      break;  // Last component is the file itself, checked separately.
    current /= relative_subpath.substr(pos, sep - pos);
    const DWORD attrs = ::GetFileAttributesW(current.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
      const DWORD err = ::GetLastError();
      if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
        return true;  // Directory does not exist yet.
      if (out_error)
        *out_error = "directory_stat_failed";
      return false;
    }
    if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
        (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
      if (out_error)
        *out_error = "unsafe_destination_component";
      return false;
    }
    pos = sep + 1;
  }
  return true;
}

bool ComputeFileSha256Streaming(HANDLE hfile,
                                uint64_t max_bytes,
                                const std::atomic<bool>* cancel,
                                std::array<uint8_t, 32>* out_sha256,
                                uint64_t* out_size,
                                bool* out_limit_exceeded,
                                bool* out_cancelled) {
  if (out_limit_exceeded)
    *out_limit_exceeded = false;
  if (out_cancelled)
    *out_cancelled = false;
  if (!out_sha256 || !out_size || hfile == INVALID_HANDLE_VALUE)
    return false;

  out_sha256->fill(0);
  *out_size = 0;

  LARGE_INTEGER zero = {};
  if (!::SetFilePointerEx(hfile, zero, nullptr, FILE_BEGIN))
    return false;

  BCRYPT_ALG_HANDLE alg = nullptr;
  if (!BCRYPT_SUCCESS(::BCryptOpenAlgorithmProvider(
          &alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) {
    return false;
  }
  struct AlgCloser {
    BCRYPT_ALG_HANDLE h;
    ~AlgCloser() {
      if (h)
        ::BCryptCloseAlgorithmProvider(h, 0);
    }
  } alg_guard{alg};

  DWORD hash_obj_size = 0;
  DWORD cb_data = 0;
  if (!BCRYPT_SUCCESS(::BCryptGetProperty(
          alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&hash_obj_size),
          sizeof(hash_obj_size), &cb_data, 0))) {
    return false;
  }

  std::vector<uint8_t> hash_obj(hash_obj_size);
  BCRYPT_HASH_HANDLE hash = nullptr;
  if (!BCRYPT_SUCCESS(::BCryptCreateHash(
          alg, &hash, hash_obj.data(), static_cast<ULONG>(hash_obj.size()),
          nullptr, 0, 0))) {
    return false;
  }
  struct HashCloser {
    BCRYPT_HASH_HANDLE h;
    ~HashCloser() {
      if (h)
        ::BCryptDestroyHash(h);
    }
  } hash_guard{hash};

  std::vector<uint8_t> buffer(kStreamChunkBytes);
  uint64_t total = 0;
  for (;;) {
    if (cancel && cancel->load(std::memory_order_acquire)) {
      if (out_cancelled)
        *out_cancelled = true;
      return false;
    }
    DWORD got = 0;
    if (!::ReadFile(hfile, buffer.data(), static_cast<DWORD>(buffer.size()),
                    &got, nullptr)) {
      return false;
    }
    if (got == 0)
      break;
    if (total > max_bytes || static_cast<uint64_t>(got) > max_bytes - total) {
      if (out_limit_exceeded)
        *out_limit_exceeded = true;
      return false;
    }
    total += got;
    if (!BCRYPT_SUCCESS(::BCryptHashData(hash, buffer.data(), got, 0))) {
      return false;
    }
  }

  if (!BCRYPT_SUCCESS(::BCryptFinishHash(
          hash, out_sha256->data(), static_cast<ULONG>(out_sha256->size()),
          0))) {
    return false;
  }
  *out_size = total;
  return true;
}

ImportScanResult ScanImport(const ImportSource& source,
                            const ImportOptions& options,
                            const std::atomic<bool>* cancel) {
  ImportScanResult result;
  ImportPlan& plan = result.plan;
  plan.options = options;
  plan.plan_id = GenerateImportTokenHex(16);
  if (plan.plan_id.empty()) {
    result.status = ImportScanStatus::kEnumerationError;
    result.error_detail = "token_generation_failed";
    return result;
  }

  // 1. Resolve and verify source directory (no reparse points, local volume).
  fs::path raw_source = source.source_dir;
  if (source.kind == ImportSourceKind::kOfficialWeasel && raw_source.empty()) {
    const UserDirectoryResolution weasel_src = ResolveWeaselImportSource();
    if (!weasel_src.ok()) {
      result.status = ImportScanStatus::kSourceUnavailable;
      result.error_detail = "weasel_source_unavailable";
      return result;
    }
    raw_source = weasel_src.path;
  }
  if (raw_source.empty() || !raw_source.is_absolute()) {
    result.status = ImportScanStatus::kSourceUnavailable;
    result.error_detail = "invalid_source_path";
    return result;
  }

  std::wstring source_final;
  bool source_reparse = false;
  bool source_local = false;
  if (!QueryDirectoryFinalPathAndId(raw_source, &source_final,
                                    &plan.source_root_identity, &source_reparse,
                                    &source_local)) {
    result.status = source_reparse ? ImportScanStatus::kSourceUnsafe
                                   : ImportScanStatus::kSourceUnavailable;
    result.error_detail =
        source_reparse ? "source_is_reparse_point" : "source_not_accessible";
    return result;
  }
  if (!source_local) {
    result.status = ImportScanStatus::kUnsupportedVolume;
    result.error_detail = "source_volume_unsupported";
    return result;
  }
  plan.source_root = fs::path(source_final);

  // M3: Reject selecting a raw *.userdb LevelDB directory directly as source.
  if (EndsWithInsensitive(plan.source_root.filename().wstring(), L".userdb")) {
    result.status = ImportScanStatus::kSourceUnsafe;
    result.error_detail = "source_is_raw_userdb_dir";
    return result;
  }

  // Verify every ancestor of raw_source itself does not silently jump through a
  // reparse point when raw_source's leaf is checked; also check direct path.
  // 2. Resolve and verify target directory (or nearest existing ancestor).
  if (source.target_dir.empty() || !source.target_dir.is_absolute()) {
    result.status = ImportScanStatus::kTargetUnavailable;
    result.error_detail = "invalid_target_path";
    return result;
  }

  std::wstring target_final;
  bool target_reparse = false;
  bool target_local = false;
  if (QueryDirectoryFinalPathAndId(source.target_dir, &target_final,
                                   &plan.target_root_identity, &target_reparse,
                                   &target_local)) {
    if (!target_local) {
      result.status = ImportScanStatus::kUnsupportedVolume;
      result.error_detail = "target_volume_unsupported";
      return result;
    }
    plan.target_exists = true;
    plan.target_root = fs::path(target_final);
    plan.target_ancestor_path = plan.target_root;
    plan.target_ancestor_identity = plan.target_root_identity;
  } else if (target_reparse) {
    result.status = ImportScanStatus::kTargetUnsafe;
    result.error_detail = "target_is_reparse_point";
    return result;
  } else {
    const DWORD attrs = ::GetFileAttributesW(source.target_dir.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES) {
      result.status = ImportScanStatus::kTargetUnsafe;
      result.error_detail = "target_not_directory";
      return result;
    }
    // Walk up to nearest existing verified ancestor without creating anything.
    fs::path probe = source.target_dir;
    std::vector<std::wstring> missing_tail;
    bool found_ancestor = false;
    for (int depth = 0; depth < 64 && !probe.empty(); ++depth) {
      const fs::path parent = probe.parent_path();
      if (parent == probe)
        break;
      const std::wstring leaf = probe.filename().wstring();
      if (!IsSafePathComponent(leaf)) {
        result.status = ImportScanStatus::kTargetUnsafe;
        result.error_detail = "unsafe_target_component";
        return result;
      }
      missing_tail.push_back(leaf);
      probe = parent;

      std::wstring anc_final;
      bool anc_reparse = false;
      bool anc_local = false;
      if (QueryDirectoryFinalPathAndId(probe, &anc_final,
                                       &plan.target_ancestor_identity,
                                       &anc_reparse, &anc_local)) {
        if (!anc_local) {
          result.status = ImportScanStatus::kUnsupportedVolume;
          result.error_detail = "target_volume_unsupported";
          return result;
        }
        plan.target_ancestor_path = fs::path(anc_final);
        fs::path resolved_target = plan.target_ancestor_path;
        for (auto it = missing_tail.rbegin(); it != missing_tail.rend(); ++it) {
          resolved_target /= *it;
        }
        plan.target_root = resolved_target;
        plan.target_exists = false;
        found_ancestor = true;
        break;
      }
      if (anc_reparse) {
        result.status = ImportScanStatus::kTargetUnsafe;
        result.error_detail = "target_ancestor_reparse_point";
        return result;
      }
    }
    if (!found_ancestor) {
      result.status = ImportScanStatus::kTargetUnavailable;
      result.error_detail = "target_ancestor_unavailable";
      return result;
    }
  }

  // 3. Reject overlap between source and target in EITHER direction (both
  //    normalized final-path whole-component comparison AND volume/file IDs).
  if (PathsOverlapOrdinal(plan.source_root, plan.target_root) ||
      CheckAncestorsOverlapByIdentity(plan.source_root,
                                      plan.target_root_identity) ||
      CheckAncestorsOverlapByIdentity(plan.target_ancestor_path,
                                      plan.source_root_identity)) {
    result.status = ImportScanStatus::kRootsOverlap;
    result.error_detail = "source_and_target_overlap";
    return result;
  }

  // 4. Refuse automatic import into a target that overlaps official Weasel dir.
  fs::path official_weasel_path;
  if (source.official_weasel_dir_override.has_value()) {
    official_weasel_path = *source.official_weasel_dir_override;
  } else {
    const UserDirectoryResolution weasel_res = ResolveWeaselImportSource();
    if (weasel_res.ok())
      official_weasel_path = weasel_res.path;
  }
  if (!official_weasel_path.empty()) {
    std::wstring weasel_final;
    FileIdentity weasel_id;
    bool w_rep = false;
    bool w_loc = false;
    if (QueryDirectoryFinalPathAndId(official_weasel_path, &weasel_final,
                                     &weasel_id, &w_rep, &w_loc)) {
      if (PathsOverlapOrdinal(plan.target_root, fs::path(weasel_final)) ||
          (plan.target_exists && plan.target_root_identity == weasel_id) ||
          CheckAncestorsOverlapByIdentity(plan.target_ancestor_path,
                                          weasel_id)) {
        result.status = ImportScanStatus::kTargetSharesWeaselDir;
        result.error_detail = "target_overlaps_official_weasel_dir";
        return result;
      }
    } else if (PathsOverlapOrdinal(plan.target_root, official_weasel_path)) {
      result.status = ImportScanStatus::kTargetSharesWeaselDir;
      result.error_detail = "target_overlaps_official_weasel_dir";
      return result;
    }
  }

  // 5. Enumerate source directory safely (no reparse follow, bounded depth &
  //    entry count, case-insensitive destination collision tracking).
  size_t total_entries_seen = 0;
  std::unordered_set<std::wstring> seen_dest_keys;
  std::unordered_map<std::wstring, std::wstring> root_yaml_candidates;
  std::set<std::string> requested_root_yaml_deps;
  std::vector<std::wstring> discovered_snapshot_relpaths;
  std::vector<std::string> discovered_skin_ids;
  bool limit_exceeded = false;
  bool cancelled = false;
  bool enum_error = false;
  std::string enum_error_detail;

  auto add_file_record = [&](ImportCategory cat, const std::wstring& rel_path,
                             const fs::path& full_path,
                             const std::string& skin_unit_id,
                             bool allow_empty_placeholder,
                             bool validate_ordinary_yaml,
                             bool validate_dict_yaml) -> bool {
    const std::wstring lower_key = LowerOrdinalKey(rel_path);
    if (!seen_dest_keys.insert(lower_key).second) {
      plan.invalid_items.push_back(
          {rel_path, "case_collision", "Case-insensitive destination collision"});
      return false;
    }

    HANDLE h = INVALID_HANDLE_VALUE;
    FileIdentity id;
    uint64_t fsize = 0;
    bool is_reparse = false;
    bool is_multilink = false;
    DWORD werr = 0;
    if (!OpenSafeNoFollowFile(full_path, GENERIC_READ, &h, &id, &fsize,
                              &is_reparse, &is_multilink, &werr)) {
      const std::string reason =
          is_reparse ? "reparse_point"
                     : (is_multilink ? "multi_link" : "unreadable_file");
      plan.excluded.push_back({rel_path, reason, ""});
      return false;
    }
    HandleCloser closer(h);

    const uint64_t max_file_bytes =
        (cat == ImportCategory::kGram) ? options.limits.max_gram_file_bytes
                                       : options.limits.max_ordinary_file_bytes;
    if (fsize > max_file_bytes) {
      plan.invalid_items.push_back(
          {rel_path, "size_limit", "File exceeds maximum allowed byte limit"});
      return false;
    }

    if (validate_ordinary_yaml) {
      std::string content;
      bool too_large = false;
      if (!ReadHandleBoundedString(h, kMaxConfigYamlBytes, &content,
                                   &too_large)) {
        plan.invalid_items.push_back(
            {rel_path, too_large ? "size_limit" : "read_error",
             "Failed to read configuration YAML"});
        return false;
      }
      bool is_empty_ph = false;
      bool uses_lua = false;
      std::vector<std::string> deps;
      std::string yaml_err;
      if (!ValidateOrdinaryYamlAndExtractDeps(
              content, allow_empty_placeholder, &is_empty_ph, &uses_lua, &deps,
              &yaml_err)) {
        plan.invalid_items.push_back({rel_path, "invalid_yaml", yaml_err});
        return false;
      }
      if (uses_lua)
        plan.lua_trust_required = true;
      for (const std::string& dep : deps)
        requested_root_yaml_deps.insert(dep);

      std::array<uint8_t, 32> sha = {};
      uint64_t hashed_size = 0;
      bool lim = false;
      if (!ComputeFileSha256Streaming(h, max_file_bytes, cancel, &sha,
                                      &hashed_size, &lim, &cancelled)) {
        if (cancelled)
          return false;
        plan.invalid_items.push_back(
            {rel_path, lim ? "size_limit" : "hash_error", ""});
        return false;
      }

      ImportFileRecord rec;
      rec.category = cat;
      rec.relative_path = rel_path;
      rec.skin_unit_id = skin_unit_id;
      rec.source_identity = id;
      rec.size_bytes = hashed_size;
      rec.sha256 = sha;
      rec.is_empty_placeholder = is_empty_ph;
      InspectTargetFileState(plan.target_root, plan.target_exists, rel_path,
                             sha, max_file_bytes, cancel, &rec.target_state,
                             &rec.target_sha256, &rec.target_size_bytes,
                             &rec.expected_target_identity);
      plan.files.push_back(std::move(rec));
      return true;
    }

    if (validate_dict_yaml) {
      std::string dict_err;
      if (!ValidateDictYamlHeader(h, &dict_err)) {
        plan.invalid_items.push_back({rel_path, "invalid_yaml", dict_err});
        return false;
      }
    }

    std::array<uint8_t, 32> sha = {};
    uint64_t hashed_size = 0;
    bool lim = false;
    if (!ComputeFileSha256Streaming(h, max_file_bytes, cancel, &sha,
                                    &hashed_size, &lim, &cancelled)) {
      if (cancelled)
        return false;
      plan.invalid_items.push_back(
          {rel_path, lim ? "size_limit" : "hash_error", ""});
      return false;
    }

    ImportFileRecord rec;
    rec.category = cat;
    rec.relative_path = rel_path;
    rec.skin_unit_id = skin_unit_id;
    rec.source_identity = id;
    rec.size_bytes = hashed_size;
    rec.sha256 = sha;
    InspectTargetFileState(plan.target_root, plan.target_exists, rel_path, sha,
                           max_file_bytes, cancel, &rec.target_state,
                           &rec.target_sha256, &rec.target_size_bytes,
                           &rec.expected_target_identity);
    plan.files.push_back(std::move(rec));
    return true;
  };

  // M4: Checked directory enumerator enforcing cancellation, 50,000-entry
  // cap, and ERROR_NO_MORE_FILES verification across all scanned subtrees.
  auto enum_dir_checked =
      [&](const fs::path& abs_dir,
          std::vector<std::pair<std::wstring, DWORD>>* out_entries,
          const char* err_tag) -> bool {
    out_entries->clear();
    const std::wstring pat = (abs_dir / L"*").wstring();
    WIN32_FIND_DATAW efd = {};
    FindCloser efind;
    efind.h = ::FindFirstFileExW(pat.c_str(), FindExInfoBasic, &efd,
                                 FindExSearchNameMatch, nullptr,
                                 FIND_FIRST_EX_LARGE_FETCH);
    if (efind.h == INVALID_HANDLE_VALUE) {
      const DWORD err = ::GetLastError();
      if (err == ERROR_FILE_NOT_FOUND)
        return true;
      enum_error = true;
      enum_error_detail = err_tag;
      return false;
    }
    do {
      if (cancel && cancel->load(std::memory_order_acquire)) {
        cancelled = true;
        return false;
      }
      const std::wstring ename(efd.cFileName);
      if (ename == L"." || ename == L"..")
        continue;
      if (++total_entries_seen > options.limits.max_entries) {
        limit_exceeded = true;
        return false;
      }
      out_entries->emplace_back(ename, efd.dwFileAttributes);
    } while (::FindNextFileW(efind.h, &efd));

    if (::GetLastError() != ERROR_NO_MORE_FILES) {
      enum_error = true;
      enum_error_detail = err_tag;
      return false;
    }

    std::sort(out_entries->begin(), out_entries->end(),
              [](const auto& a, const auto& b) {
                return ::CompareStringOrdinal(
                           a.first.c_str(), static_cast<int>(a.first.size()),
                           b.first.c_str(), static_cast<int>(b.first.size()),
                           TRUE) == CSTR_LESS_THAN;
              });
    return true;
  };

  // Helper for safe recursive directory walking inside an allowed subtree.
  std::function<void(const fs::path&, const std::wstring&, size_t,
                     const std::function<void(const std::wstring&,
                                              const std::wstring&,
                                              const fs::path&,
                                              size_t)>&)>
      walk_dir = [&](const fs::path& abs_dir, const std::wstring& rel_prefix,
                     size_t depth,
                     const std::function<void(const std::wstring&,
                                              const std::wstring&,
                                              const fs::path&,
                                              size_t)>& on_file) {
        if (cancelled || limit_exceeded || enum_error)
          return;
        if (depth > options.limits.max_depth) {
          limit_exceeded = true;
          return;
        }
        const std::wstring pattern = (abs_dir / L"*").wstring();
        WIN32_FIND_DATAW fd = {};
        FindCloser finder;
        finder.h = ::FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd,
                                      FindExSearchNameMatch, nullptr,
                                      FIND_FIRST_EX_LARGE_FETCH);
        if (finder.h == INVALID_HANDLE_VALUE) {
          const DWORD err = ::GetLastError();
          if (err == ERROR_FILE_NOT_FOUND)
            return;
          enum_error = true;
          enum_error_detail = "find_first_failed";
          return;
        }

        // Collect entries sorted deterministically.
        std::vector<std::pair<std::wstring, DWORD>> entries;
        do {
          if (cancel && cancel->load(std::memory_order_acquire)) {
            cancelled = true;
            return;
          }
          const std::wstring name(fd.cFileName);
          if (name == L"." || name == L"..")
            continue;
          if (++total_entries_seen > options.limits.max_entries) {
            limit_exceeded = true;
            return;
          }
          entries.emplace_back(name, fd.dwFileAttributes);
        } while (::FindNextFileW(finder.h, &fd));

        const DWORD last_err = ::GetLastError();
        if (last_err != ERROR_NO_MORE_FILES) {
          enum_error = true;
          enum_error_detail = "find_next_failed";
          return;
        }

        std::sort(entries.begin(), entries.end(),
                  [](const auto& a, const auto& b) {
                    return ::CompareStringOrdinal(
                               a.first.c_str(), static_cast<int>(a.first.size()),
                               b.first.c_str(), static_cast<int>(b.first.size()),
                               TRUE) == CSTR_LESS_THAN;
                  });

        for (const auto& [name, attrs] : entries) {
          if (cancelled || limit_exceeded || enum_error)
            return;
          const std::wstring rel =
              rel_prefix.empty() ? name : (rel_prefix + L"\\" + name);
          const fs::path full = abs_dir / name;

          if (!IsSafePathComponent(name)) {
            plan.excluded.push_back({rel, "unsafe_path", ""});
            continue;
          }
          if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            plan.excluded.push_back({rel, "reparse_point", ""});
            continue;
          }
          if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if (EndsWithInsensitive(name, L".userdb")) {
              plan.saw_raw_userdb = true;
              plan.excluded.push_back({rel, "excluded_raw_userdb_dir", ""});
              continue;
            }
            if (IsHardExcludedDirectoryName(name, depth)) {
              plan.excluded.push_back({rel, "hard_excluded", ""});
              continue;
            }
            // Verify handle no-reparse before descending.
            std::wstring sub_final;
            FileIdentity sub_id;
            bool sub_rep = false;
            bool sub_loc = false;
            if (!QueryDirectoryFinalPathAndId(full, &sub_final, &sub_id,
                                              &sub_rep, &sub_loc)) {
              plan.excluded.push_back(
                  {rel, sub_rep ? "reparse_point" : "unreadable_dir", ""});
              continue;
            }
            walk_dir(full, rel, depth + 1, on_file);
          } else {
            on_file(name, rel, full, depth);
          }
        }
      };

  // Top-level scan of source_root
  {
    const std::wstring pattern = (plan.source_root / L"*").wstring();
    WIN32_FIND_DATAW fd = {};
    FindCloser finder;
    finder.h = ::FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd,
                                  FindExSearchNameMatch, nullptr,
                                  FIND_FIRST_EX_LARGE_FETCH);
    if (finder.h == INVALID_HANDLE_VALUE) {
      const DWORD err = ::GetLastError();
      if (err != ERROR_FILE_NOT_FOUND) {
        result.status = ImportScanStatus::kEnumerationError;
        result.error_detail = "source_root_enum_failed";
        return result;
      }
    } else {
      std::vector<std::pair<std::wstring, DWORD>> top_entries;
      do {
        if (cancel && cancel->load(std::memory_order_acquire)) {
          result.status = ImportScanStatus::kCancelled;
          return result;
        }
        const std::wstring name(fd.cFileName);
        if (name == L"." || name == L"..")
          continue;
        if (++total_entries_seen > options.limits.max_entries) {
          result.status = ImportScanStatus::kLimitExceeded;
          result.error_detail = "max_entries_exceeded";
          return result;
        }
        top_entries.emplace_back(name, fd.dwFileAttributes);
      } while (::FindNextFileW(finder.h, &fd));

      if (::GetLastError() != ERROR_NO_MORE_FILES) {
        result.status = ImportScanStatus::kEnumerationError;
        result.error_detail = "source_root_find_next_failed";
        return result;
      }

      std::sort(top_entries.begin(), top_entries.end(),
                [](const auto& a, const auto& b) {
                  return ::CompareStringOrdinal(
                             a.first.c_str(), static_cast<int>(a.first.size()),
                             b.first.c_str(), static_cast<int>(b.first.size()),
                             TRUE) == CSTR_LESS_THAN;
                });

      for (const auto& [name, attrs] : top_entries) {
        if (cancelled || limit_exceeded || enum_error)
          break;
        const fs::path full = plan.source_root / name;
        if (!IsSafePathComponent(name)) {
          plan.excluded.push_back({name, "unsafe_path", ""});
          continue;
        }
        if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
          plan.excluded.push_back({name, "reparse_point", ""});
          continue;
        }

        if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
          const std::wstring lower = ToLowerAsciiWide(name);
          if (EndsWithInsensitive(lower, L".userdb")) {
            plan.saw_raw_userdb = true;
            plan.excluded.push_back({name, "excluded_raw_userdb_dir", ""});
            continue;
          }
          if (IsHardExcludedDirectoryName(name, 0)) {
            plan.excluded.push_back({name, "hard_excluded", ""});
            continue;
          }

          // Verify directory handle before entering.
          std::wstring sub_final;
          FileIdentity sub_id;
          bool sub_rep = false;
          bool sub_loc = false;
          if (!QueryDirectoryFinalPathAndId(full, &sub_final, &sub_id, &sub_rep,
                                            &sub_loc)) {
            plan.excluded.push_back(
                {name, sub_rep ? "reparse_point" : "unreadable_dir", ""});
            continue;
          }

          if (lower == L"dicts" || lower == L"cn_dicts" ||
              lower == L"en_dicts") {
            walk_dir(
                full, name, 1,
                [&](const std::wstring& fname, const std::wstring& rel,
                    const fs::path& fpath, size_t d) {
                  std::string ex_reason;
                  if (IsHardExcludedFile(fname, d, &ex_reason)) {
                    plan.excluded.push_back({rel, ex_reason, ""});
                    return;
                  }
                  if (EndsWithInsensitive(fname, L".gram")) {
                    if (options.include_gram) {
                      add_file_record(ImportCategory::kGram, rel, fpath, "",
                                      false, false, false);
                    } else {
                      plan.excluded.push_back({rel, "category_unselected", ""});
                    }
                    return;
                  }
                  if (EndsWithInsensitive(fname, L".yaml") ||
                      EndsWithInsensitive(fname, L".txt")) {
                    if (options.include_dicts) {
                      const bool is_dict_yaml =
                          EndsWithInsensitive(fname, L".dict.yaml");
                      add_file_record(ImportCategory::kDicts, rel, fpath, "",
                                      false, false, is_dict_yaml);
                    } else {
                      plan.excluded.push_back({rel, "category_unselected", ""});
                    }
                    return;
                  }
                  plan.excluded.push_back({rel, "unrecognized_type", ""});
                });
          } else if (lower == L"lua") {
            walk_dir(
                full, name, 1,
                [&](const std::wstring& fname, const std::wstring& rel,
                    const fs::path& fpath, size_t d) {
                  std::string ex_reason;
                  if (IsHardExcludedFile(fname, d, &ex_reason)) {
                    plan.excluded.push_back({rel, ex_reason, ""});
                    return;
                  }
                  if (EndsWithInsensitive(fname, L".lua") ||
                      EndsWithInsensitive(fname, L".txt") ||
                      EndsWithInsensitive(fname, L".tsv") ||
                      EndsWithInsensitive(fname, L".csv") ||
                      EndsWithInsensitive(fname, L".json") ||
                      EndsWithInsensitive(fname, L".yaml")) {
                    if (options.include_lua) {
                      plan.lua_trust_required = true;
                      add_file_record(ImportCategory::kLua, rel, fpath, "",
                                      false, false, false);
                    } else {
                      plan.excluded.push_back({rel, "category_unselected", ""});
                    }
                    return;
                  }
                  plan.excluded.push_back({rel, "unrecognized_type", ""});
                });
          } else if (lower == L"opencc") {
            walk_dir(
                full, name, 1,
                [&](const std::wstring& fname, const std::wstring& rel,
                    const fs::path& fpath, size_t d) {
                  std::string ex_reason;
                  if (IsHardExcludedFile(fname, d, &ex_reason)) {
                    plan.excluded.push_back({rel, ex_reason, ""});
                    return;
                  }
                  if (EndsWithInsensitive(fname, L".json") ||
                      EndsWithInsensitive(fname, L".txt") ||
                      EndsWithInsensitive(fname, L".ocd") ||
                      EndsWithInsensitive(fname, L".ocd2")) {
                    if (options.include_opencc) {
                      add_file_record(ImportCategory::kOpenCC, rel, fpath, "",
                                      false, false, false);
                    } else {
                      plan.excluded.push_back({rel, "category_unselected", ""});
                    }
                    return;
                  }
                  plan.excluded.push_back({rel, "unrecognized_type", ""});
                });
          } else if (lower == L"hare-settings") {
            // M9: Narrowly recognize SPEC-STAGE9 §10.3 namespaced descriptor
            // layout `hare-settings\<schema_id>\hare-settings.yaml` after strict
            // validation via SettingsDescriptors (no recursive discovery!).
            std::vector<std::pair<std::wstring, DWORD>> hs_entries;
            if (enum_dir_checked(full, &hs_entries,
                                 "hare_settings_dir_enum_failed")) {
              for (const auto& [sname, sattrs] : hs_entries) {
                const std::wstring srel = name + L"\\" + sname;
                if (!IsSafePathComponent(sname)) {
                  plan.excluded.push_back({srel, "unsafe_path", ""});
                  continue;
                }
                if ((sattrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                  plan.excluded.push_back({srel, "reparse_point", ""});
                  continue;
                }
                if ((sattrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                  plan.excluded.push_back({srel, "unrecognized_type", ""});
                  continue;
                }
                std::string sid;
                bool ascii_ok = true;
                for (wchar_t ch : sname) {
                  if (ch >= 0x20 && ch < 0x7F)
                    sid.push_back(static_cast<char>(ch));
                  else
                    ascii_ok = false;
                }
                if (!ascii_ok ||
                    !IsAllowedConfigTarget({ConfigTargetKind::kSchema, sid})) {
                  plan.excluded.push_back({srel, "unrecognized_dir", ""});
                  continue;
                }
                const fs::path sdir = full / sname;
                std::vector<std::pair<std::wstring, DWORD>> sub_entries;
                if (!enum_dir_checked(sdir, &sub_entries,
                                      "hare_settings_schema_dir_enum_failed")) {
                  continue;
                }
                for (const auto& [fname, fattrs] : sub_entries) {
                  const std::wstring frel = srel + L"\\" + fname;
                  if ((fattrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                    plan.excluded.push_back({frel, "reparse_point", ""});
                    continue;
                  }
                  if ((fattrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                    plan.excluded.push_back({frel, "unrecognized_dir", ""});
                    continue;
                  }
                  if (!EqualOrdinalInsensitive(fname, L"hare-settings.yaml")) {
                    plan.excluded.push_back({frel, "unrecognized_type", ""});
                    continue;
                  }
                  if (!options.include_config) {
                    plan.excluded.push_back({frel, "category_unselected", ""});
                    continue;
                  }
                  const fs::path fpath = sdir / fname;
                  HANDLE dh = INVALID_HANDLE_VALUE;
                  if (!OpenSafeNoFollowFile(fpath, GENERIC_READ, &dh)) {
                    plan.invalid_items.push_back(
                        {frel, "invalid_settings_descriptor", "open_failed"});
                    continue;
                  }
                  std::string dbytes;
                  bool read_ok = false;
                  {
                    HandleCloser closer(dh);
                    read_ok = ReadHandleBoundedString(
                        dh, kSchemaDescriptorMaxBytes, &dbytes);
                  }
                  if (!read_ok) {
                    plan.invalid_items.push_back(
                        {frel, "invalid_settings_descriptor", "size_or_read"});
                    continue;
                  }
                  const auto parsed =
                      ParseContributedSettingsYaml(dbytes, sid, nullptr, nullptr);
                  if (!parsed.found || !parsed.ok) {
                    plan.invalid_items.push_back(
                        {frel, "invalid_settings_descriptor",
                         parsed.diagnostic.empty() ? parsed.code
                                                   : parsed.diagnostic});
                    continue;
                  }
                  add_file_record(ImportCategory::kConfig, frel, fpath, "",
                                  false, false, false);
                }
              }
            }
          } else if (lower == L"skins") {
            // M4: Enumerate immediate child skin directories via checked helper.
            std::vector<std::pair<std::wstring, DWORD>> skin_entries;
            if (enum_dir_checked(full, &skin_entries, "skins_dir_enum_failed")) {
              for (const auto& [sname, sattrs] : skin_entries) {
                const std::wstring srel = name + L"\\" + sname;
                if ((sattrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                  plan.excluded.push_back({srel, "reparse_point", ""});
                  continue;
                }
                if ((sattrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                  plan.excluded.push_back({srel, "unrecognized_type", ""});
                  continue;
                }
                std::string sid;
                bool ascii_ok = true;
                for (wchar_t ch : sname) {
                  if (ch > 0 && ch < 128)
                    sid.push_back(static_cast<char>(ch));
                  else
                    ascii_ok = false;
                }
                if (!ascii_ok || !weasel::IsValidSkinId(sid)) {
                  plan.excluded.push_back({srel, "invalid_skin", ""});
                  continue;
                }
                discovered_skin_ids.push_back(sid);
              }
            }
          } else if (lower == L"sync") {
            // M4: Snapshot discovery inside sync/ and immediate installation
            // subdirectories via checked enumerator.
            auto scan_sync_dir = [&](const fs::path& sdir,
                                     const std::wstring& sprefix,
                                     bool allow_subdirs) {
              std::vector<std::pair<std::wstring, DWORD>> syentries;
              if (!enum_dir_checked(sdir, &syentries, "sync_dir_enum_failed"))
                return;

              for (const auto& [sn, sattrs] : syentries) {
                if (cancelled || limit_exceeded || enum_error)
                  break;
                const std::wstring srel = sprefix + L"\\" + sn;
                const fs::path sfull = sdir / sn;
                if (!IsSafePathComponent(sn)) {
                  plan.excluded.push_back({srel, "unsafe_path", ""});
                  continue;
                }
                if ((sattrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                  plan.excluded.push_back({srel, "reparse_point", ""});
                  continue;
                }
                if ((sattrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                  if (EndsWithInsensitive(sn, L".userdb")) {
                    plan.saw_raw_userdb = true;
                    plan.excluded.push_back(
                        {srel, "excluded_raw_userdb_dir", ""});
                    continue;
                  }
                  // M3: Apply unified hard directory exclusions (build, trash,
                  // .hare-*, .git, nested sync, etc.) inside sync/ too.
                  if (IsHardExcludedDirectoryName(sn, 1)) {
                    plan.excluded.push_back({srel, "hard_excluded", ""});
                    continue;
                  }
                  if (!allow_subdirs) {
                    plan.excluded.push_back({srel, "hard_excluded", ""});
                    continue;
                  }
                  std::wstring inst_fp;
                  FileIdentity inst_id;
                  bool inst_rep = false;
                  bool inst_loc = false;
                  if (!QueryDirectoryFinalPathAndId(sfull, &inst_fp, &inst_id,
                                                    &inst_rep, &inst_loc)) {
                    plan.excluded.push_back(
                        {srel, inst_rep ? "reparse_point" : "unreadable_dir",
                         ""});
                    continue;
                  }
                  // Immediate installation subdirectory: files only!
                  std::vector<std::pair<std::wstring, DWORD>> ientries;
                  if (enum_dir_checked(sfull, &ientries,
                                       "sync_inst_dir_enum_failed")) {
                    for (const auto& [iname, iattrs] : ientries) {
                      const std::wstring irel = srel + L"\\" + iname;
                      if ((iattrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                        plan.excluded.push_back({irel, "reparse_point", ""});
                        continue;
                      }
                      if ((iattrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                        if (EndsWithInsensitive(iname, L".userdb"))
                          plan.saw_raw_userdb = true;
                        plan.excluded.push_back({irel, "hard_excluded", ""});
                        continue;
                      }
                      if (EndsWithInsensitive(iname, L".userdb.txt")) {
                        discovered_snapshot_relpaths.push_back(irel);
                      } else {
                        plan.excluded.push_back({irel, "hard_excluded", ""});
                      }
                    }
                  }
                } else {
                  if (EndsWithInsensitive(sn, L".userdb.txt")) {
                    discovered_snapshot_relpaths.push_back(srel);
                  } else {
                    plan.excluded.push_back({srel, "hard_excluded", ""});
                  }
                }
              }
            };
            scan_sync_dir(full, name, true);
          } else {
            // M4: Directly selected sync folder containing immediate
            // installation subdirectories with *.userdb.txt snapshots.
            bool found_inst_snapshot = false;
            std::vector<std::pair<std::wstring, DWORD>> ientries;
            if (enum_dir_checked(full, &ientries,
                                 "direct_snapshot_dir_enum_failed")) {
              for (const auto& [iname, iattrs] : ientries) {
                if ((iattrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
                    (iattrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                  continue;
                }
                if (EndsWithInsensitive(iname, L".userdb.txt")) {
                  found_inst_snapshot = true;
                  discovered_snapshot_relpaths.push_back(name + L"\\" + iname);
                }
              }
            }
            if (!found_inst_snapshot && !cancelled && !limit_exceeded &&
                !enum_error) {
              plan.excluded.push_back({name, "unrecognized_dir", ""});
            }
          }
          continue;
        }

        // Root-level regular files
        std::string ex_reason;
        if (IsHardExcludedFile(name, 0, &ex_reason)) {
          plan.excluded.push_back({name, ex_reason, ""});
          continue;
        }

        if (EndsWithInsensitive(name, L".userdb.txt")) {
          discovered_snapshot_relpaths.push_back(name);
          continue;
        }
        if (EndsWithInsensitive(name, L".schema.yaml")) {
          if (options.include_config) {
            add_file_record(ImportCategory::kConfig, name, full, "", false,
                            true, false);
          } else {
            plan.excluded.push_back({name, "category_unselected", ""});
          }
          continue;
        }
        if (EndsWithInsensitive(name, L".custom.yaml")) {
          if (options.include_config) {
            const bool is_placeholder_candidate =
                EqualOrdinalInsensitive(name, L"default.custom.yaml") ||
                EqualOrdinalInsensitive(name, L"weasel.custom.yaml");
            add_file_record(ImportCategory::kConfig, name, full, "",
                            is_placeholder_candidate, true, false);
          } else {
            plan.excluded.push_back({name, "category_unselected", ""});
          }
          continue;
        }
        if (EqualOrdinalInsensitive(name, L"custom_phrase.txt")) {
          if (options.include_config) {
            add_file_record(ImportCategory::kConfig, name, full, "", false,
                            false, false);
          } else {
            plan.excluded.push_back({name, "category_unselected", ""});
          }
          continue;
        }
        if (EndsWithInsensitive(name, L".dict.yaml")) {
          if (options.include_dicts) {
            add_file_record(ImportCategory::kDicts, name, full, "", false,
                            false, true);
          } else {
            plan.excluded.push_back({name, "category_unselected", ""});
          }
          continue;
        }
        if (EqualOrdinalInsensitive(name, L"rime.lua")) {
          if (options.include_lua) {
            plan.lua_trust_required = true;
            add_file_record(ImportCategory::kLua, name, full, "", false, false,
                            false);
          } else {
            plan.excluded.push_back({name, "category_unselected", ""});
          }
          continue;
        }
        if (EndsWithInsensitive(name, L".gram")) {
          if (options.include_gram) {
            add_file_record(ImportCategory::kGram, name, full, "", false, false,
                            false);
          } else {
            plan.excluded.push_back({name, "category_unselected", ""});
          }
          continue;
        }
        if (EqualOrdinalInsensitive(name, L"hare-settings.yaml")) {
          // M9: Narrowly recognize root SPEC-STAGE9 §10.3 `hare-settings.yaml`
          // after strict validation via SettingsDescriptors.
          if (!options.include_config) {
            plan.excluded.push_back({name, "category_unselected", ""});
            continue;
          }
          HANDLE dh = INVALID_HANDLE_VALUE;
          if (!OpenSafeNoFollowFile(full, GENERIC_READ, &dh)) {
            plan.invalid_items.push_back(
                {name, "invalid_settings_descriptor", "open_failed"});
            continue;
          }
          std::string dbytes;
          bool read_ok = false;
          {
            HandleCloser closer(dh);
            read_ok = ReadHandleBoundedString(dh, kSchemaDescriptorMaxBytes,
                                              &dbytes);
          }
          if (!read_ok) {
            plan.invalid_items.push_back(
                {name, "invalid_settings_descriptor", "size_or_read"});
            continue;
          }
          const auto parsed =
              ParseContributedSettingsYaml(dbytes, "", nullptr, nullptr);
          if (!parsed.found || !parsed.ok) {
            plan.invalid_items.push_back(
                {name, "invalid_settings_descriptor",
                 parsed.diagnostic.empty() ? parsed.code : parsed.diagnostic});
            continue;
          }
          add_file_record(ImportCategory::kConfig, name, full, "", false, false,
                          false);
          continue;
        }
        if (EndsWithInsensitive(name, L".yaml")) {
          // Hold candidate root supporting YAML files for schema dependency
          // resolution below.
          root_yaml_candidates[LowerOrdinalKey(name)] = name;
          continue;
        }

        plan.excluded.push_back({name, "unrecognized_type", ""});
      }
    }
  }

  if (cancelled) {
    result.status = ImportScanStatus::kCancelled;
    return result;
  }
  if (limit_exceeded) {
    result.status = ImportScanStatus::kLimitExceeded;
    result.error_detail = "scan_limit_exceeded";
    return result;
  }
  if (enum_error) {
    result.status = ImportScanStatus::kEnumerationError;
    result.error_detail = enum_error_detail;
    return result;
  }

  // 6. Resolve root supporting YAML dependencies referenced by selected schemas.
  if (options.include_config) {
    std::set<std::string> processed_deps;
    std::vector<std::string> dep_queue(requested_root_yaml_deps.begin(),
                                       requested_root_yaml_deps.end());
    while (!dep_queue.empty()) {
      const std::string dep_utf8 = dep_queue.back();
      dep_queue.pop_back();
      const std::string dep_lower = ToLowerAscii(dep_utf8);
      if (!processed_deps.insert(dep_lower).second)
        continue;
      if (dep_lower == "installation.yaml" || dep_lower == "user.yaml" ||
          dep_lower == "weasel.yaml" || dep_lower == "default.yaml") {
        continue;
      }

      // Convert dep filename to wide.
      const int wlen = ::MultiByteToWideChar(
          CP_UTF8, MB_ERR_INVALID_CHARS, dep_utf8.data(),
          static_cast<int>(dep_utf8.size()), nullptr, 0);
      if (wlen <= 0)
        continue;
      std::wstring dep_w(static_cast<size_t>(wlen), L'\0');
      ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, dep_utf8.data(),
                            static_cast<int>(dep_utf8.size()), &dep_w[0], wlen);
      if (!IsSafePathComponent(dep_w))
        continue;
      const std::wstring dep_key = LowerOrdinalKey(dep_w);
      if (seen_dest_keys.count(dep_key))
        continue;

      const auto it = root_yaml_candidates.find(dep_key);
      if (it != root_yaml_candidates.end()) {
        const size_t before_deps = requested_root_yaml_deps.size();
        add_file_record(ImportCategory::kConfig, it->second,
                        plan.source_root / it->second, "", false, true, false);
        root_yaml_candidates.erase(it);
        if (requested_root_yaml_deps.size() > before_deps) {
          for (const auto& new_dep : requested_root_yaml_deps) {
            if (!processed_deps.count(ToLowerAscii(new_dep)))
              dep_queue.push_back(new_dep);
          }
        }
      } else {
        // Also check if <stem>.schema.yaml or <stem>.dict.yaml already included
        const std::wstring stem =
            dep_w.size() > 5 ? dep_w.substr(0, dep_w.size() - 5) : dep_w;
        const bool satisfied_by_schema_or_dict =
            seen_dest_keys.count(LowerOrdinalKey(stem + L".schema.yaml")) ||
            seen_dest_keys.count(LowerOrdinalKey(stem + L".dict.yaml"));
        if (!satisfied_by_schema_or_dict &&
            !IsKnownSharedBuiltInYaml(dep_utf8, source.shared_dir)) {
          plan.missing_dependencies.push_back(dep_w);
        }
      }
    }
  }
  // Unreferenced root *.yaml files are excluded as unrecognized supporting files
  for (const auto& [k, fname] : root_yaml_candidates) {
    plan.excluded.push_back({fname, "unreferenced_yaml", ""});
  }

  // 7. Validate discovered skins as coherent directory units via SkinCatalog.
  std::sort(discovered_skin_ids.begin(), discovered_skin_ids.end());
  for (const std::string& sid : discovered_skin_ids) {
    const std::wstring skin_dir_rel =
        L"skins\\" + std::wstring(sid.begin(), sid.end());
    if (!options.include_skins) {
      plan.excluded.push_back({skin_dir_rel, "category_unselected", ""});
      continue;
    }
    weasel::SkinCatalogEntry entry;
    if (!weasel::ValidateSkinInCatalog(plan.source_root, fs::path(), sid,
                                       &entry)) {
      plan.invalid_items.push_back(
          {skin_dir_rel, "invalid_skin", entry.diagnostic_code});
      continue;
    }

    // Read manifest to enumerate exact referenced assets.
    const fs::path manifest_path =
        plan.source_root / L"skins" / fs::u8path(sid) / L"skin.yaml";
    HANDLE mh = INVALID_HANDLE_VALUE;
    if (!OpenSafeNoFollowFile(manifest_path, GENERIC_READ, &mh)) {
      plan.invalid_items.push_back({skin_dir_rel, "invalid_skin", "manifest"});
      continue;
    }
    std::string manifest_yaml;
    {
      HandleCloser closer(mh);
      if (!ReadHandleBoundedString(mh, weasel::kSkinManifestMaxBytes,
                                   &manifest_yaml)) {
        plan.invalid_items.push_back(
            {skin_dir_rel, "invalid_skin", "manifest_read"});
        continue;
      }
    }
    weasel::SkinManifest manifest;
    std::string perr;
    if (!weasel::ParseSkinManifestYaml(manifest_yaml, sid, &manifest, &perr)) {
      plan.invalid_items.push_back({skin_dir_rel, "invalid_skin", perr});
      continue;
    }

    std::vector<std::wstring> skin_rel_files;
    skin_rel_files.push_back(skin_dir_rel + L"\\skin.yaml");
    auto add_asset = [&](const std::wstring& fname) {
      if (fname.empty() || !IsSafePathComponent(fname))
        return;
      const std::wstring rel = skin_dir_rel + L"\\" + fname;
      for (const auto& existing : skin_rel_files) {
        if (EqualOrdinalInsensitive(existing, rel))
          return;
      }
      skin_rel_files.push_back(rel);
    };
    auto add_variant_assets = [&](const weasel::SkinVariantSpec& v) {
      add_asset(v.background_image);
      add_asset(v.preedit_background.image);
      for (const auto& sp : v.sprites) {
        add_asset(sp.image);
      }
    };
    add_variant_assets(manifest.light);
    add_variant_assets(manifest.dark);

    const size_t before_count = plan.files.size();
    bool skin_ok = true;
    for (const auto& srel : skin_rel_files) {
      if (!add_file_record(ImportCategory::kSkins, srel,
                           plan.source_root / srel, sid, false, false, false)) {
        skin_ok = false;
        break;
      }
    }
    if (!skin_ok) {
      // Roll back partial files of this skin unit so a skin is always coherent.
      plan.files.resize(before_count);
      plan.invalid_items.push_back(
          {skin_dir_rel, "invalid_skin", "skin_asset_failed"});
    }
  }

  // 8. Validate and deduplicate discovered *.userdb.txt snapshots.
  std::sort(discovered_snapshot_relpaths.begin(),
            discovered_snapshot_relpaths.end(),
            [](const std::wstring& a, const std::wstring& b) {
              return ::CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()),
                                            b.c_str(), static_cast<int>(b.size()),
                                            TRUE) == CSTR_LESS_THAN;
            });

  std::set<std::array<uint8_t, 32>> seen_snapshot_hashes;
  for (const std::wstring& srel : discovered_snapshot_relpaths) {
    if (cancel && cancel->load(std::memory_order_acquire)) {
      result.status = ImportScanStatus::kCancelled;
      return result;
    }
    const fs::path full = plan.source_root / srel;
    const std::wstring fname = full.filename().wstring();
    if (StartsWithInsensitive(fname, L"replacer")) {
      plan.excluded.push_back({srel, "replacer_snapshot", ""});
      continue;
    }
    if (!options.include_snapshots) {
      plan.excluded.push_back({srel, "category_unselected", ""});
      continue;
    }

    HANDLE h = INVALID_HANDLE_VALUE;
    FileIdentity id;
    uint64_t fsize = 0;
    bool is_reparse = false;
    bool is_multilink = false;
    if (!OpenSafeNoFollowFile(full, GENERIC_READ, &h, &id, &fsize, &is_reparse,
                              &is_multilink)) {
      plan.excluded.push_back(
          {srel,
           is_reparse ? "reparse_point"
                      : (is_multilink ? "multi_link" : "unreadable_file"),
           ""});
      continue;
    }
    HandleCloser closer(h);

    if (fsize > kMaxSnapshotPlaintextBytes) {
      plan.invalid_items.push_back(
          {srel, "invalid_snapshot", "snapshot_too_large"});
      continue;
    }

    std::string raw_text;
    bool too_large = false;
    if (!ReadHandleBoundedString(h, kMaxSnapshotPlaintextBytes, &raw_text,
                                 &too_large)) {
      plan.invalid_items.push_back(
          {srel, "invalid_snapshot", "snapshot_read_failed"});
      continue;
    }

    const SnapshotValidation val = ValidateUserDictionarySnapshot(
        raw_text, fname, /*strict_import_checks=*/true);
    if (!val.ok) {
      plan.invalid_items.push_back(
          {srel, "invalid_snapshot",
           "error_" + std::to_string(static_cast<int>(val.error))});
      continue;
    }
    if (val.is_empty_snapshot()) {
      plan.excluded.push_back({srel, "empty_snapshot", ""});
      continue;
    }

    std::array<uint8_t, 32> sha = {};
    uint64_t hashed_size = 0;
    if (!ComputeFileSha256Streaming(h, kMaxSnapshotPlaintextBytes, cancel, &sha,
                                    &hashed_size)) {
      plan.invalid_items.push_back({srel, "invalid_snapshot", "hash_failed"});
      continue;
    }
    if (!seen_snapshot_hashes.insert(sha).second) {
      plan.excluded.push_back({srel, "duplicate_snapshot", ""});
      continue;
    }

    ImportSnapshotRecord srec;
    srec.relative_path = srel;
    srec.source_identity = id;
    srec.db_name = val.db_name;
    srec.effective_db_name = val.effective_db_name;
    srec.rime_version = val.rime_version;
    srec.entry_count = val.entry_count;
    srec.size_bytes = hashed_size;
    srec.sha256 = sha;
    plan.snapshots.push_back(std::move(srec));
  }

  // 9. Enforce coherent skin conflict units and compute conflict / skip flags.
  std::unordered_map<std::string, bool> skin_unit_has_conflict;
  std::unordered_map<std::string, bool> skin_unit_all_identical;
  std::unordered_map<std::string, bool> skin_unit_has_read_error;
  for (const auto& f : plan.files) {
    if (f.skin_unit_id.empty())
      continue;
    if (skin_unit_all_identical.find(f.skin_unit_id) ==
        skin_unit_all_identical.end()) {
      skin_unit_all_identical[f.skin_unit_id] = true;
    }
    if (f.target_state != DestinationFileState::kPresentIdentical) {
      skin_unit_all_identical[f.skin_unit_id] = false;
    }
    if (f.target_state == DestinationFileState::kPresentDifferent) {
      skin_unit_has_conflict[f.skin_unit_id] = true;
    }
    if (f.target_state == DestinationFileState::kReadError) {
      skin_unit_has_read_error[f.skin_unit_id] = true;
      skin_unit_has_conflict[f.skin_unit_id] = true;
    }
  }
  // If destination skin directory already exists with any differing file (or
  // skin.yaml exists and differs), treat the whole skin unit as conflicting.
  for (const auto& [sid, all_id] : skin_unit_all_identical) {
    if (!all_id && plan.target_exists) {
      const fs::path dst_skin_dir =
          plan.target_root / L"skins" / fs::u8path(sid);
      if (::GetFileAttributesW(dst_skin_dir.c_str()) != INVALID_FILE_ATTRIBUTES) {
        skin_unit_has_conflict[sid] = true;
      }
    }
  }

  uint64_t total_selected_bytes = 0;
  uint64_t backup_bytes_estimate = 0;
  for (auto& f : plan.files) {
    const bool is_skin = !f.skin_unit_id.empty();
    // M5: If ANY member of a skin unit had a destination read error, reject
    // the ENTIRE skin unit coherently rather than partially publishing it.
    if (f.target_state == DestinationFileState::kReadError ||
        (is_skin && skin_unit_has_read_error[f.skin_unit_id])) {
      plan.invalid_items.push_back(
          {f.relative_path, "target_read_error",
           "Destination path cannot be read safely"});
      f.will_skip = true;
      continue;
    }

    const bool skin_conflict = is_skin && skin_unit_has_conflict[f.skin_unit_id];
    const bool skin_identical =
        is_skin && skin_unit_all_identical[f.skin_unit_id];

    if (skin_identical ||
        (!is_skin && f.target_state == DestinationFileState::kPresentIdentical)) {
      f.will_skip = true;
      plan.excluded.push_back({f.relative_path, "identical", ""});
      continue;
    }

    if (f.is_empty_placeholder &&
        f.target_state == DestinationFileState::kPresentDifferent) {
      f.will_skip = true;
      plan.excluded.push_back({f.relative_path, "empty_placeholder", ""});
      continue;
    }

    const bool is_conflict =
        skin_conflict ||
        f.target_state == DestinationFileState::kPresentDifferent;
    if (is_conflict) {
      if (options.conflict_policy == ConflictPolicy::kKeep) {
        ++plan.conflict_count;
        ++plan.category_summary[f.category].conflict_count;
        f.will_skip = true;
        plan.excluded.push_back({f.relative_path, "conflict_keep", ""});
        continue;
      }
      // M5: Under replace policy for a conflicting skin unit, skip rewriting
      // individual assets that are already byte-identical on disk so new-file
      // atomic rename never fails with ERROR_ALREADY_EXISTS.
      if (is_skin && f.target_state == DestinationFileState::kPresentIdentical) {
        f.will_skip = true;
        plan.excluded.push_back({f.relative_path, "identical", ""});
        continue;
      }
      ++plan.conflict_count;
      ++plan.category_summary[f.category].conflict_count;
      f.will_replace = (f.target_state == DestinationFileState::kPresentDifferent);
      if (f.will_replace) {
        ++plan.replacement_count;
        // M10: Accumulate actual existing destination file size for backup
        // space estimation (not source file size).
        backup_bytes_estimate += f.target_size_bytes;
      }
    }

    if (total_selected_bytes > options.limits.max_total_bytes ||
        f.size_bytes > options.limits.max_total_bytes - total_selected_bytes) {
      result.status = ImportScanStatus::kLimitExceeded;
      result.error_detail = "total_bytes_limit_exceeded";
      return result;
    }
    total_selected_bytes += f.size_bytes;
    ++plan.total_selected_files;
    ++plan.category_summary[f.category].file_count;
    plan.category_summary[f.category].total_bytes += f.size_bytes;
  }

  for (const auto& s : plan.snapshots) {
    if (total_selected_bytes > options.limits.max_total_bytes ||
        s.size_bytes > options.limits.max_total_bytes - total_selected_bytes) {
      result.status = ImportScanStatus::kLimitExceeded;
      result.error_detail = "total_bytes_limit_exceeded";
      return result;
    }
    total_selected_bytes += s.size_bytes;
    ++plan.total_selected_snapshots;
    ++plan.category_summary[ImportCategory::kSnapshots].file_count;
    plan.category_summary[ImportCategory::kSnapshots].total_bytes +=
        s.size_bytes;
  }

  plan.total_selected_bytes = total_selected_bytes;
  // Stage + retained backup + working headroom
  plan.required_bytes =
      total_selected_bytes + backup_bytes_estimate + options.limits.disk_headroom_bytes;

  if (source.available_bytes_override.has_value()) {
    plan.available_bytes = *source.available_bytes_override;
  } else {
    ULARGE_INTEGER free_bytes = {};
    if (::GetDiskFreeSpaceExW(plan.target_ancestor_path.c_str(), &free_bytes,
                              nullptr, nullptr)) {
      plan.available_bytes = free_bytes.QuadPart;
    }
  }
  plan.has_insufficient_space =
      (plan.total_selected_files > 0 || plan.total_selected_snapshots > 0) &&
      (plan.available_bytes < plan.required_bytes);

  plan.can_commit =
      (plan.total_selected_files > 0 || plan.total_selected_snapshots > 0) &&
      !plan.has_insufficient_space;

  result.status = ImportScanStatus::kOk;
  return result;
}

}  // namespace hare
