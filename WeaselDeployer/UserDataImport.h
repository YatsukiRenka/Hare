// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace hare {

constexpr size_t kImportDefaultMaxEntries = 50000u;
constexpr size_t kImportDefaultMaxDepth = 32u;
constexpr uint64_t kImportDefaultMaxGramBytes = 4ULL * 1024ULL * 1024ULL * 1024ULL;
constexpr uint64_t kImportDefaultMaxOrdinaryBytes = 512ULL * 1024ULL * 1024ULL;
constexpr uint64_t kImportDefaultMaxTotalBytes = 16ULL * 1024ULL * 1024ULL * 1024ULL;
constexpr uint64_t kImportDiskHeadroomBytes = 32ULL * 1024ULL * 1024ULL;

enum class ImportSourceKind {
  kOfficialWeasel = 0,
  kFolder = 1,
};

enum class ImportCategory {
  kConfig = 0,
  kDicts,
  kLua,
  kOpenCC,
  kGram,
  kSkins,
  kSnapshots,
};

enum class ConflictPolicy {
  kKeep = 0,
  kReplace = 1,
};

enum class DestinationFileState {
  kMissing = 0,
  kPresentIdentical,
  kPresentDifferent,
  kReadError,
};

enum class ImportScanStatus {
  kOk = 0,
  kSourceUnavailable,
  kSourceUnsafe,
  kTargetUnavailable,
  kTargetUnsafe,
  kTargetSharesWeaselDir,
  kRootsOverlap,
  kUnsupportedVolume,
  kCancelled,
  kLimitExceeded,
  kEnumerationError,
};

struct FileIdentity {
  DWORD volume_serial = 0;
  DWORD index_high = 0;
  DWORD index_low = 0;
  bool valid = false;

  bool operator==(const FileIdentity& other) const {
    return valid && other.valid && volume_serial == other.volume_serial &&
           index_high == other.index_high && index_low == other.index_low;
  }

  bool operator!=(const FileIdentity& other) const { return !(*this == other); }
};

struct ImportLimits {
  size_t max_entries = kImportDefaultMaxEntries;
  size_t max_depth = kImportDefaultMaxDepth;
  uint64_t max_gram_file_bytes = kImportDefaultMaxGramBytes;
  uint64_t max_ordinary_file_bytes = kImportDefaultMaxOrdinaryBytes;
  uint64_t max_total_bytes = kImportDefaultMaxTotalBytes;
  uint64_t disk_headroom_bytes = kImportDiskHeadroomBytes;
};

struct ImportOptions {
  bool include_config = true;
  bool include_dicts = true;
  bool include_lua = false;
  bool include_opencc = true;
  bool include_gram = false;
  bool include_skins = true;
  bool include_snapshots = true;
  ConflictPolicy conflict_policy = ConflictPolicy::kKeep;
  ImportLimits limits;
};

struct ImportSource {
  ImportSourceKind kind = ImportSourceKind::kOfficialWeasel;
  std::filesystem::path source_dir;
  std::filesystem::path target_dir;
  // Optional shared data directory used to recognize built-in presets during
  // YAML dependency resolution.
  std::filesystem::path shared_dir;
  // Optional override for tests so scanning never touches live HKCU Weasel key.
  // When empty, ScanImport resolves official Weasel directory from registry.
  std::optional<std::filesystem::path> official_weasel_dir_override;
  // Optional override for available target disk bytes (for disk-full tests).
  std::optional<uint64_t> available_bytes_override;
};

struct ImportFileRecord {
  ImportCategory category = ImportCategory::kConfig;
  std::wstring relative_path;
  std::string skin_unit_id;
  FileIdentity source_identity;
  uint64_t size_bytes = 0;
  std::array<uint8_t, 32> sha256 = {};
  DestinationFileState target_state = DestinationFileState::kMissing;
  FileIdentity expected_target_identity;
  uint64_t target_size_bytes = 0;
  std::array<uint8_t, 32> target_sha256 = {};
  bool is_empty_placeholder = false;
  bool will_skip = false;
  bool will_replace = false;
};

struct ImportSnapshotRecord {
  std::wstring relative_path;
  FileIdentity source_identity;
  std::string db_name;
  std::string effective_db_name;
  std::string rime_version;
  size_t entry_count = 0;
  uint64_t size_bytes = 0;
  std::array<uint8_t, 32> sha256 = {};
};

struct ImportSkippedItem {
  std::wstring relative_path;
  std::string reason;
  std::string detail;
};

struct ImportCategorySummary {
  size_t file_count = 0;
  uint64_t total_bytes = 0;
  size_t conflict_count = 0;
};

struct ImportPlan {
  std::string plan_id;
  std::filesystem::path source_root;
  std::filesystem::path target_root;
  FileIdentity source_root_identity;
  FileIdentity target_root_identity;
  std::filesystem::path target_ancestor_path;
  FileIdentity target_ancestor_identity;
  bool target_exists = false;
  ImportOptions options;

  std::vector<ImportFileRecord> files;
  std::vector<ImportSnapshotRecord> snapshots;
  std::vector<ImportSkippedItem> excluded;
  std::vector<ImportSkippedItem> invalid_items;
  std::vector<std::wstring> missing_dependencies;
  std::map<ImportCategory, ImportCategorySummary> category_summary;

  size_t total_selected_files = 0;
  size_t total_selected_snapshots = 0;
  size_t conflict_count = 0;
  size_t replacement_count = 0;
  uint64_t total_selected_bytes = 0;
  uint64_t required_bytes = 0;
  uint64_t available_bytes = 0;
  bool lua_trust_required = false;
  bool saw_raw_userdb = false;
  bool has_insufficient_space = false;
  bool can_commit = false;
};

struct ImportScanResult {
  ImportScanStatus status = ImportScanStatus::kOk;
  std::string error_detail;
  ImportPlan plan;
};

// Generates an unpredictable lowercase hex token using Windows CNG CSPRNG.
std::string GenerateImportTokenHex(size_t byte_count = 16);

// Validates a relative Windows import path (no absolute prefix, traversal,
// drive/ADS colons, reserved device names, control chars, or trailing
// dot/space).
bool IsSafeRelativeImportPath(const std::wstring& rel_path);

// Opens an existing regular file with FILE_FLAG_OPEN_REPARSE_POINT, rejecting
// directories, reparse points, non-regular files, and multi-link files.
bool OpenSafeNoFollowFile(const std::filesystem::path& path,
                          DWORD access,
                          HANDLE* out_handle,
                          FileIdentity* out_id = nullptr,
                          uint64_t* out_size = nullptr,
                          bool* out_is_reparse = nullptr,
                          bool* out_is_multilink = nullptr,
                          DWORD* out_win32_error = nullptr);

// Queries an existing directory with FILE_FLAG_OPEN_REPARSE_POINT, returning
// its normalized final path, volume/file identity, reparse status, and whether
// it resides on a supported local filesystem volume.
bool QueryDirectoryFinalPathAndId(const std::filesystem::path& dir,
                                  std::wstring* out_final_path,
                                  FileIdentity* out_id,
                                  bool* out_is_reparse,
                                  bool* out_local_volume);

// Verifies every existing directory component along `root / relative_subpath`
// is a real directory with no reparse points.
bool VerifyExistingDirectoryChainNoReparse(
    const std::filesystem::path& root,
    const std::wstring& relative_subpath,
    std::string* out_error = nullptr);

// Streams a file handle in 64 KiB chunks to compute its SHA-256 fingerprint and
// exact 64-bit byte count with bounded memory and cooperative cancellation.
bool ComputeFileSha256Streaming(HANDLE hfile,
                                uint64_t max_bytes,
                                const std::atomic<bool>* cancel,
                                std::array<uint8_t, 32>* out_sha256,
                                uint64_t* out_size,
                                bool* out_limit_exceeded = nullptr,
                                bool* out_cancelled = nullptr);

// Read-only scan producing an immutable ImportPlan.
ImportScanResult ScanImport(const ImportSource& source,
                            const ImportOptions& options,
                            const std::atomic<bool>* cancel = nullptr);

}  // namespace hare
