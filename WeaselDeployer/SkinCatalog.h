// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "SkinImporter.h"
#include "../RimeWithWeasel/SkinConfig.h"

#include <HareSkinStyle.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace weasel {

constexpr const wchar_t* kSkinStagingDirPrefix = L".hare-skin-tmp-";

struct SkinCatalogEntry {
  std::string skin_id;
  std::wstring display_name;
  std::wstring author;
  SkinRootKind root = SkinRootKind::User;
  bool active = false;
  bool shared = false;
  bool editable = false;
  bool valid = false;
  uint64_t saved_revision = 0;
  std::string diagnostic_code;
  std::string diagnostic_detail;
};

struct SkinDraftAsset {
  std::string asset_id;
  std::wstring filename;
  std::wstring source_label;
  uint32_t width = 0;
  uint32_t height = 0;
  bool is_new = false;
  bool is_gallery_only = false;
  bool is_animated = false;
  uint32_t frame_count = 1;
  uint32_t first_delay_ms = 0;
  std::vector<uint32_t> frame_delays_ms;
  uint64_t content_revision = 0;
  std::vector<uint8_t> png_bytes;
};

// Computes a deterministic non-zero 64-bit content revision hash for asset bytes.
uint64_t ComputeAssetContentRevision(const std::vector<uint8_t>& bytes);

struct SkinDraft {
  std::string draft_id;
  std::string skin_id;
  bool is_new_skin = false;
  bool copied_from_shared = false;
  uint64_t draft_revision = 1;
  uint64_t expected_saved_revision = 0;
  std::wstring name;
  std::wstring author;
  SkinVariantSpec light;
  bool has_dark_override = false;
  SkinVariantSpec dark;
  std::vector<SkinDraftAsset> assets;
  std::vector<std::string> import_warnings;
  std::string raw_source_yaml;

  void BumpRevision() { ++draft_revision; }
};

// Generates a valid lowercase ASCII skin ID of the form "skin-<32-hex-uuid>".
std::string GenerateNewSkinId();

// Generates a globally unique immutable asset filename of the form
// "asset-<32-hex-uuid>.png" (well within the 128-char filename limit).
std::wstring GenerateUniqueAssetFilename();

// Validates a skin ID under user_dir / shared_dir (user shadows shared,
// including manifest-less user dirs) including full WIC image decodability,
// dimensions, combined pixel budget, and positive 9-slice center.
bool ValidateSkinInCatalog(const std::filesystem::path& user_dir,
                           const std::filesystem::path& shared_dir,
                           const std::string& skin_id,
                           SkinCatalogEntry* out_entry = nullptr);

// Computes the deterministic saved revision of an on-disk skin directory
// (manifest content + referenced asset metadata). Returns 0 if the skin is
// missing or invalid.
uint64_t ComputeSavedSkinRevision(const std::filesystem::path& root_dir,
                                  const std::string& skin_id,
                                  std::string* error_detail = nullptr);

// Enumerates immediate child directories containing skin.yaml under user_dir
// and shared_dir. User entries completely shadow shared entries with the same
// ID (including invalid user skins). Ignores incomplete transaction dirs and
// sorts deterministically by display name then skin ID.
std::vector<SkinCatalogEntry> EnumerateSkinCatalog(
    const std::filesystem::path& user_dir,
    const std::filesystem::path& shared_dir,
    const std::string& active_skin_id);

// Opens an existing user or shared skin into an editable in-memory SkinDraft
// with opaque asset IDs and expected_saved_revision. When opening a shared
// skin with copy_shared_to_user == true, generates a new user skin ID and
// loads asset bytes into memory so publishing creates a user copy without
// modifying the read-only shared directory.
bool OpenSkinDraft(const std::filesystem::path& user_dir,
                   const std::filesystem::path& shared_dir,
                   const std::string& skin_id,
                   bool copy_shared_to_user,
                   SkinDraft* out_draft,
                   std::string* error_detail = nullptr);

// Creates a brand-new SkinDraft from imported canonical PNG assets with a
// generated "skin-<uuid>" ID and opaque asset IDs.
SkinDraft CreateDraftFromImport(const SkinImportResult& imported,
                                const std::wstring& display_name);

}  // namespace weasel
