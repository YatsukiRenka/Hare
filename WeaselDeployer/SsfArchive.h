// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <HareSkinStyle.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace weasel {

enum class SsfContainerKind : uint8_t {
  kZip = 0,
  kSkinV1 = 1,
  kSkinV3 = 2,
};

enum class SsfRefResolveStatus : uint8_t {
  kOk = 0,
  kEmpty = 1,
  kUnsafePath = 2,
  kNotFound = 3,
};

struct SkinImportLimits {
  uint64_t max_archive_bytes = 32ULL * 1024 * 1024;
  uint32_t max_total_entries = 256;
  uint32_t max_image_resources = 64;
  uint64_t max_uncompressed_per_file = 16ULL * 1024 * 1024;
  uint64_t max_total_uncompressed_bytes = 64ULL * 1024 * 1024;
  uint64_t max_skin_ini_bytes = 256ULL * 1024;
  size_t max_entry_name_bytes = 512;
};

struct SsfEntryInfo {
  uint32_t file_index = 0;
  std::wstring archive_path;
  uint64_t uncompressed_size = 0;
  uint32_t crc32 = 0;
  bool is_directory = false;
  bool is_skin_ini = false;
  bool is_candidate_image = false;
};

// Validates an archive-relative path (no backslashes, no leading slash, no
// colons/drive/ADS, no control characters, no dot segments, no Windows
// reserved device names) and splits it into validated path segments plus a
// Windows-invariant lowercase lookup key.
bool IsSafeSsfRelativePath(const std::wstring& path,
                           bool is_directory,
                           std::vector<std::wstring>* segments,
                           std::wstring* normalized_key);

// Owned, validated multi-format .ssf archive reader (Plain ZIP, Skin v1,
// encrypted Skin v3). Never extracts directly to disk.
class SsfArchive {
 public:
  SsfArchive();
  ~SsfArchive();
  SsfArchive(SsfArchive&&) noexcept;
  SsfArchive& operator=(SsfArchive&&) noexcept;
  SsfArchive(const SsfArchive&) = delete;
  SsfArchive& operator=(const SsfArchive&) = delete;

  bool IsOpen() const;
  SsfContainerKind ContainerKind() const;
  std::wstring CommonPrefix() const;
  uint32_t SkinIniIndex() const;
  bool HasSkinIni() const;
  uint64_t TotalDeclaredUncompressed() const;
  uint32_t ImageCandidateCount() const;
  const std::vector<SsfEntryInfo>& Entries() const;

  // Reads an entry's payload into memory with per-file and running aggregate
  // byte bounds, plus integrity (CRC/size) verification.
  bool ReadEntry(uint32_t entry_index,
                 uint64_t max_bytes,
                 uint64_t* running_total,
                 uint64_t max_total_bytes,
                 std::vector<uint8_t>* out,
                 std::string* err_code = nullptr,
                 std::string* err_msg = nullptr) const;

  // Resolves a safe INI-relative asset reference strictly against the
  // validated archive index, honoring CommonPrefix() when skin.ini resides
  // inside a single enclosing directory.
  SsfRefResolveStatus ResolveReference(const std::wstring& name,
                                       uint32_t* out_entry_index) const;

  struct Impl;

 private:
  std::unique_ptr<Impl> impl_;
  std::vector<SsfEntryInfo> empty_entries_;

  friend bool OpenSsfArchive(const uint8_t* data,
                             size_t size,
                             const SkinImportLimits& limits,
                             SsfArchive* out,
                             std::string* err_code,
                             std::string* err_msg);
};

// Detects the container solely from file bytes (Plain ZIP, Skin v1, or
// encrypted Skin v3), validates all security and resource limits, and returns
// an owned SsfArchive index.
bool OpenSsfArchive(const uint8_t* data,
                    size_t size,
                    const SkinImportLimits& limits,
                    SsfArchive* out,
                    std::string* err_code = nullptr,
                    std::string* err_msg = nullptr);

}  // namespace weasel
