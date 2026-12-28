// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <HareSkinStyle.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace weasel {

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

struct SsfInspectionResult {
  bool ok = false;
  std::string error_code;
  std::string diagnostic;
  std::wstring common_prefix;
  uint32_t skin_ini_index = 0;
  bool has_skin_ini = false;
  uint64_t total_declared_uncompressed = 0;
  uint32_t image_candidate_count = 0;
  std::vector<SsfEntryInfo> entries;
};

struct ImportedSkinAsset {
  std::wstring canonical_filename;  // Generated e.g. asset-001.png
  std::wstring source_label;        // Display-only label (never a disk path)
  uint32_t width = 0;
  uint32_t height = 0;
  std::vector<uint8_t> png_bytes;
};

struct SkinImportResult {
  bool ok = false;
  std::string error_code;
  std::string diagnostic;
  std::vector<ImportedSkinAsset> assets;
  int suggested_background_index = -1;
};

// Inspects the central directory of an in-memory .ssf (ZIP) buffer without
// extracting any files. Validates all archive limits, filename encodings
// (UTF-8 / strict CP936), path safety, case-insensitive collisions, and
// presence of a single recognizable skin.ini.
SsfInspectionResult InspectSsfBytes(
    const uint8_t* data,
    size_t size,
    const SkinImportLimits& limits = SkinImportLimits{});

// Reads a regular .ssf file (rejecting reparse points and oversized files) and
// inspects its central directory.
SsfInspectionResult InspectSsfFile(
    const std::filesystem::path& file_path,
    const SkinImportLimits& limits = SkinImportLimits{});

// Imports an in-memory .ssf buffer: validates central directory, validates
// UTF-16LE skin.ini, extracts candidate images with streaming bounds + CRC
// checks, decodes via WIC with SkinSource limits, and re-encodes to canonical
// PNG bytes with generated filenames (asset-001.png, ...).
SkinImportResult ImportSsfBytes(
    const uint8_t* data,
    size_t size,
    const SkinImportLimits& limits = SkinImportLimits{});

SkinImportResult ImportSsfFile(
    const std::filesystem::path& file_path,
    const SkinImportLimits& limits = SkinImportLimits{});

// Validates and re-encodes a single standalone image buffer (PNG/JPEG/BMP)
// into a canonical PNG asset.
SkinImportResult ImportStandaloneImageBytes(
    const uint8_t* data,
    size_t size,
    const std::wstring& source_label,
    const std::wstring& canonical_filename = L"asset-001.png");

SkinImportResult ImportStandaloneImageFile(
    const std::filesystem::path& file_path,
    const std::wstring& canonical_filename = L"asset-001.png");

}  // namespace weasel
