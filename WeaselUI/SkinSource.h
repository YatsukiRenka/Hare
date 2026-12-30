// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <HareSkinPreview.h>
#include <HareSkinStyle.h>
#include <WeaselIPCData.h>

#include "SkinPng.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace weasel {

struct SkinFrame {
  uint64_t revision = 0;
  SkinStyle style;
  SkinDecodedImagePtr background;
  SkinDecodedImagePtr preedit_background;
  std::vector<SkinDecodedImagePtr> sprites;
  bool is_animated = false;
  bool has_next_deadline = false;
  uint64_t next_deadline_ms = 0;
  uint32_t frame_count = 1;
  uint32_t first_delay_ms = 0;
  std::vector<uint32_t> frame_delays_ms;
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

// Image and APNG skin source owning a bounded CPU-side decoded asset cache and
// per-revision failure cache. Zero COM/disk work under loader lock.
class SkinSource {
 public:
  SkinSource() = default;
  ~SkinSource() = default;

  // Callers holding a previous SkinFrame (e.g., WeaselPanel::m_activeSkinFrame)
  // must drop it before invoking Prepare() for a different skin so old
  // displayed pixel buffers are freed prior to decoding new animated frames.
  SkinPrepareResult Prepare(const SkinStyle& skin,
                            ISkinAssetProvider& provider);

  // Advances all active assets to elapsed_ms since the current animation epoch,
  // selecting each asset's composed frame and computing the earliest pending
  // deadline across all animated assets.
  std::shared_ptr<const SkinFrame> AdvanceAnimation(uint64_t elapsed_ms);

  // Returns the prepared frame at the given monotonic time point.
  std::shared_ptr<const SkinFrame> FrameAt(
      std::chrono::steady_clock::time_point now);

  void ResetAnimationEpoch(
      std::chrono::steady_clock::time_point now =
          std::chrono::steady_clock::now());
  std::chrono::steady_clock::time_point AnimationEpoch() const {
    return animation_epoch_;
  }

  size_t CachedAssetCount() const { return asset_cache_.size(); }
  uint64_t CachedMemoryBytes() const { return cached_memory_bytes_; }
  uint64_t CurrentResidentAnimatedBytes() const;
  uint64_t PeakResidentAnimatedBytes() const {
    return peak_resident_animated_bytes_;
  }
  void ResetPeakResidentAnimatedBytes() {
    peak_resident_animated_bytes_ = CurrentResidentAnimatedBytes();
  }
  using BeforeAnimatedDecodeHook = void (*)(void*);
  void SetBeforeAnimatedDecodeHookForTest(BeforeAnimatedDecodeHook hook,
                                          void* ctx) {
    before_animated_decode_hook_ = hook;
    before_animated_decode_ctx_ = ctx;
  }

  const SkinSourceCounters& Counters() const { return counters_; }
  void ResetCounters() { counters_ = SkinSourceCounters{}; }
  void ClearCache();

 private:
  struct AssetCacheEntry {
    std::wstring key;
    SkinAnimationPtr animation;
    uint64_t memory_bytes = 0;
    uint64_t last_used = 0;
  };

  static constexpr size_t kMaxCachedAssets = 16;
  static constexpr uint64_t kMaxCacheMemoryBytes = 48ULL * 1024 * 1024;

  SkinAnimationPtr LoadOrDecodeAsset(
      const SkinAssetRef& asset,
      ISkinAssetProvider& provider,
      uint64_t max_pixels,
      uint64_t max_anim_memory_bytes,
      const std::vector<uint8_t>* preloaded_bytes,
      const SkinPngInfo* preloaded_png_info,
      const std::set<std::wstring>* protected_keys,
      const std::vector<SkinAnimationPtr>* in_flight_anims,
      std::wstring* out_cache_key,
      std::string* error_detail);

  uint64_t CurrentResidentAnimatedBytesWithExtra(
      const std::vector<SkinAnimationPtr>* extra) const;
  void RecordResidentAnimatedPeak(
      uint64_t pending_decode_bytes = 0,
      const std::vector<SkinAnimationPtr>* extra = nullptr);
  void EvictAnimatedCacheForIncoming(uint64_t incoming_animated_bytes,
                                     const std::set<std::wstring>& keep_keys);
  void EvictCacheToBudget(uint64_t incoming_bytes,
                          bool incoming_is_animated,
                          const std::set<std::wstring>* protected_keys = nullptr);

  bool has_last_ = false;
  uintptr_t last_provider_ptr_ = 0;
  uint64_t last_provider_epoch_ = 0;
  SkinStyle last_style_;
  bool last_ok_ = false;
  std::shared_ptr<const SkinFrame> last_frame_;
  std::string last_error_;

  SkinStyle prepared_style_;
  SkinAnimationPtr active_background_;
  SkinAnimationPtr active_preedit_background_;
  std::vector<SkinAnimationPtr> active_sprites_;
  std::chrono::steady_clock::time_point animation_epoch_{};

  std::vector<AssetCacheEntry> asset_cache_;
  uint64_t cached_memory_bytes_ = 0;
  uint64_t peak_resident_animated_bytes_ = 0;
  uint64_t cache_clock_ = 0;
  uint64_t next_image_id_ = 1;
  BeforeAnimatedDecodeHook before_animated_decode_hook_ = nullptr;
  void* before_animated_decode_ctx_ = nullptr;
  SkinSourceCounters counters_;
};

// Applies only the color keys explicitly present in skin.color_mask onto a
// render-time copy of UIStyle.
void ApplySkinColorsToStyle(const SkinStyle& skin, UIStyle* target);

}  // namespace weasel
