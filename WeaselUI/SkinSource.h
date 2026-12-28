// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <HareSkinPreview.h>
#include <HareSkinStyle.h>
#include <WeaselIPCData.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace weasel {

struct SkinDecodedImage {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0;
  uint64_t asset_revision = 0;
  uint64_t unique_id = 0;
  std::vector<uint8_t> pbgra;
};

struct SkinFrame {
  uint64_t revision = 0;
  SkinStyle style;
  std::shared_ptr<const SkinDecodedImage> background;
  std::shared_ptr<const SkinDecodedImage> sprite;
  // Reserved for future animated sources; always std::nullopt in V1.
  std::optional<std::chrono::steady_clock::time_point> next_frame_time;
};

struct SkinPrepareResult {
  bool ok = false;
  std::shared_ptr<const SkinFrame> frame;
  std::string error_detail;
};

// Resolves user and shared skin root directories safely inside both EXE and
// TSF DLL host processes (never calling GetModuleFileNameW(NULL, ...) for
// shared assets).
std::filesystem::path ResolveSkinUserRootDir();
std::filesystem::path ResolveSkinSharedRootDir();

// Default disk-backed provider using reparse-point-checked, root-verified
// handle opens.
class FileSkinAssetProvider : public ISkinAssetProvider {
 public:
  FileSkinAssetProvider() = default;
  FileSkinAssetProvider(std::filesystem::path user_root_override,
                        std::filesystem::path shared_root_override);

  bool LoadAssetBytes(const SkinAssetRef& asset,
                      std::vector<uint8_t>* out_bytes,
                      std::string* error_detail) override;

 private:
  std::filesystem::path user_root_override_;
  std::filesystem::path shared_root_override_;
};

// In-memory provider for preview drafts and deterministic rendering tests.
class MemorySkinAssetProvider : public ISkinAssetProvider {
 public:
  void PutAsset(SkinRootKind root,
                const std::string& skin_id,
                const std::wstring& filename,
                std::vector<uint8_t> bytes);
  void Clear();

  bool LoadAssetBytes(const SkinAssetRef& asset,
                      std::vector<uint8_t>* out_bytes,
                      std::string* error_detail) override;
  uint64_t CacheEpoch() const override { return epoch_; }

 private:
  static std::wstring MakeKey(SkinRootKind root,
                              const std::string& skin_id,
                              const std::wstring& filename);
  std::map<std::wstring, std::vector<uint8_t>> assets_;
  uint64_t epoch_ = 1;
};

// Static image skin source owning a bounded CPU-side decoded pixel cache and
// per-revision failure cache. Zero COM/disk work under loader lock.
class SkinSource {
 public:
  SkinSource() = default;
  ~SkinSource() = default;

  SkinPrepareResult Prepare(const SkinStyle& skin,
                            ISkinAssetProvider& provider);

  // Returns the currently prepared static frame (V1 ignores time_point and
  // sets next_frame_time = std::nullopt).
  std::shared_ptr<const SkinFrame> FrameAt(
      std::chrono::steady_clock::time_point /*now*/) const {
    return last_frame_;
  }

  const SkinSourceCounters& Counters() const { return counters_; }
  void ResetCounters() { counters_ = SkinSourceCounters{}; }
  void ClearCache();

 private:
  struct ImageCacheEntry {
    std::wstring key;
    std::shared_ptr<const SkinDecodedImage> image;
    uint64_t last_used = 0;
  };

  static constexpr size_t kMaxCachedImages = 4;

  std::shared_ptr<const SkinDecodedImage> LoadOrDecodeImage(
      const SkinAssetRef& asset,
      ISkinAssetProvider& provider,
      uint64_t max_pixels,
      std::string* error_detail);

  bool has_last_ = false;
  uintptr_t last_provider_ptr_ = 0;
  uint64_t last_provider_epoch_ = 0;
  SkinStyle last_style_;
  bool last_ok_ = false;
  std::shared_ptr<const SkinFrame> last_frame_;
  std::string last_error_;

  std::vector<ImageCacheEntry> image_cache_;
  uint64_t cache_clock_ = 0;
  uint64_t next_image_id_ = 1;
  SkinSourceCounters counters_;
};

// Applies only the color keys explicitly present in skin.color_mask onto a
// render-time copy of UIStyle.
void ApplySkinColorsToStyle(const SkinStyle& skin, UIStyle* target);

}  // namespace weasel
