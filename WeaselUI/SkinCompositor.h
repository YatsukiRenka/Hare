// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "SkinGeometry.h"
#include "SkinSource.h"
#include "d2d.h"

#include <cstdint>
#include <vector>

namespace weasel {

// Device-dependent bitmap cache and image drawing helper owned per D2D
// instance (never static). Automatically invalidates cached D2D bitmaps when
// DeviceResources::Generation() or the owning ID2D1DeviceContext changes.
class SkinCompositor {
 public:
  SkinCompositor() = default;
  ~SkinCompositor() { Clear(); }

  SkinCompositor(const SkinCompositor&) = delete;
  SkinCompositor& operator=(const SkinCompositor&) = delete;

  void Clear();

  ComPtr<ID2D1Bitmap1> AcquireBitmap(D2D& d2d, const SkinDecodedImage& image);

  void DrawBackgroundImage(D2D& d2d,
                           const SkinFrame& frame,
                           const SkinGeometry& geom,
                           float corner_radius,
                           const IsToRoundStruct& round_info);

  void DrawSprite(D2D& d2d,
                  const SkinFrame& frame,
                  const SkinGeometry& geom,
                  SkinSpriteZOrder z_order);

  uint64_t BitmapUploads() const { return bitmap_uploads_; }
  uint64_t BitmapCacheHits() const { return bitmap_cache_hits_; }
  void ResetCounters() {
    bitmap_uploads_ = 0;
    bitmap_cache_hits_ = 0;
  }

 private:
  struct CacheEntry {
    uint64_t unique_id = 0;
    uint64_t asset_revision = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t last_used = 0;
    ComPtr<ID2D1Bitmap1> bitmap;
  };

  static constexpr size_t kMaxDeviceBitmaps = 4;

  void EnsureDeviceSync(D2D& d2d);

  uint64_t device_generation_ = 0;
  ID2D1DeviceContext* bound_dc_ = nullptr;
  std::vector<CacheEntry> cache_;
  uint64_t cache_clock_ = 0;
  uint64_t bitmap_uploads_ = 0;
  uint64_t bitmap_cache_hits_ = 0;
};

}  // namespace weasel
