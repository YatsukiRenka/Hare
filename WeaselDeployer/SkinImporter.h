// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "SsfArchive.h"
#include "SsfSkinConfig.h"

#include <HareSkinStyle.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace weasel {

struct SsfInspectionResult {
  bool ok = false;
  std::string error_code;
  std::string diagnostic;
  SsfContainerKind container_kind = SsfContainerKind::kZip;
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
  bool is_gallery_only = false;
  bool is_animated = false;
  uint32_t frame_count = 1;
  uint32_t first_delay_ms = 0;
  std::vector<uint32_t> frame_delays_ms;
  std::vector<uint8_t> png_bytes;
};

struct SkinImportResult {
  bool ok = false;
  std::string error_code;
  std::string diagnostic;
  SsfContainerKind container_kind = SsfContainerKind::kZip;
  std::optional<SsfImportPlan> ssf_plan;
  std::vector<std::string> warnings;
  std::vector<ImportedSkinAsset> assets;
  int suggested_background_index = -1;
};

// Inspects an in-memory .ssf buffer (Plain ZIP, Skin v1, or encrypted Skin v3)
// without writing to disk. Validates archive limits, filename encodings, path
// safety, case-insensitive collisions, and presence of a single skin.ini.
SsfInspectionResult InspectSsfBytes(
    const uint8_t* data,
    size_t size,
    const SkinImportLimits& limits = SkinImportLimits{});

// Reads a regular .ssf file (rejecting reparse points and oversized files) and
// inspects its container index.
SsfInspectionResult InspectSsfFile(
    const std::filesystem::path& file_path,
    const SkinImportLimits& limits = SkinImportLimits{});

// Imports an in-memory .ssf buffer: opens ZIP/v1/v3 container, parses skin.ini
// (UTF-16LE / UTF-8 / CP936), selects candidate scheme (H1 -> V1 -> H2 or
// legacy fallback), extracts images with bounds + integrity checks, applies
// BMP color-key transparency when configured, preserves APNG animations,
// transcodes static PNG/JPEG/BMP to canonical PNG, and builds SsfImportPlan.
SkinImportResult ImportSsfBytes(
    const uint8_t* data,
    size_t size,
    const SkinImportLimits& limits = SkinImportLimits{});

SkinImportResult ImportSsfFile(
    const std::filesystem::path& file_path,
    const SkinImportLimits& limits = SkinImportLimits{});

// Validates and re-encodes a single standalone image buffer (PNG/APNG/JPEG/BMP)
// into a canonical PNG/APNG asset.
SkinImportResult ImportStandaloneImageBytes(
    const uint8_t* data,
    size_t size,
    const std::wstring& source_label,
    const std::wstring& canonical_filename = L"asset-001.png");

SkinImportResult ImportStandaloneImageFile(
    const std::filesystem::path& file_path,
    const std::wstring& canonical_filename = L"asset-001.png");

}  // namespace weasel
