// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <HareSkinStyle.h>
#include <WeaselIPCData.h>
#include <windows.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace weasel {

// Abstraction supplying raw compressed image bytes for a validated SkinAssetRef.
// Allows live rendering to read safely from disk while PreviewRenderer and
// automated tests inject in-memory assets without touching the filesystem.
class ISkinAssetProvider {
 public:
  virtual ~ISkinAssetProvider() = default;
  virtual bool LoadAssetBytes(const SkinAssetRef& asset,
                              std::vector<uint8_t>* out_bytes,
                              std::string* error_detail) = 0;
  // Optional cache epoch; increment when in-memory bytes for the same
  // SkinAssetRef identity change.
  virtual uint64_t CacheEpoch() const { return 0; }
};

struct SkinSourceCounters {
  uint64_t prepare_calls = 0;
  uint64_t cache_hits = 0;
  uint64_t failure_cache_hits = 0;
  uint64_t asset_opens = 0;
  uint64_t wic_decodes = 0;
};

struct PreviewRequest {
  UIStyle style;
  SkinStylePtr skin;  // If non-null, overrides style.skin for this preview.
  ISkinAssetProvider* asset_provider = nullptr;  // Optional; defaults to disk.
  Context context;
  Status status;
  UINT dpi = 96;
  RECT work_area{0, 0, 1920, 1080};
  bool vertical_reversed = false;
  bool include_png = true;
  bool include_pixels = false;
  uint64_t animation_time_ms = 0;
  uint64_t draft_revision = 0;
  uint64_t request_id = 0;
};

struct PreviewResult {
  bool ok = false;
  bool skin_applied = false;
  std::string diagnostic;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0;
  std::vector<uint8_t> pbgra_pixels;
  std::vector<uint8_t> png_bytes;
  RECT padded_body_rect{0, 0, 0, 0};
  RECT preedit_body_rect{0, 0, 0, 0};
  RECT original_body_rect{0, 0, 0, 0};
  RECT sprite_rect{0, 0, 0, 0};
  std::vector<RECT> sprite_rects;
  RECT preedit_rect{0, 0, 0, 0};
  std::vector<RECT> candidate_rects;
  RECT prepage_rect{0, 0, 0, 0};
  RECT nextpage_rect{0, 0, 0, 0};
  RECT visible_surface_rect{0, 0, 0, 0};
  POINT translation{0, 0};
  UINT effective_dpi = 96;
  bool is_animated = false;
  uint32_t frame_count = 1;
  uint32_t first_delay_ms = 0;
  std::vector<uint32_t> frame_delays_ms;
  uint64_t draft_revision = 0;
  uint64_t request_id = 0;
};

// Reusable offscreen preview renderer using the exact same layout and Direct2D
// scene path as the live candidate window. Must be used on its owning
// COM-initialized thread.
class PreviewRenderer {
 public:
  PreviewRenderer();
  ~PreviewRenderer();

  PreviewRenderer(const PreviewRenderer&) = delete;
  PreviewRenderer& operator=(const PreviewRenderer&) = delete;

  PreviewResult Render(const PreviewRequest& request);

  const SkinSourceCounters& SourceCounters() const;
  size_t CachedBitmapCount() const;
  uint64_t CachedBitmapBytes() const;
  uint64_t BitmapUploads() const;
  uint64_t BitmapCacheHits() const;
  void ResetCounters();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// One-shot convenience entry point for offscreen preview rendering.
PreviewResult RenderPreview(const PreviewRequest& request);

// Releases shared Direct2D/D3D/WIC graphics resources owned by PreviewRenderer.
// Call before CoUninitialize() during process or panel teardown.
void ResetPreviewGraphicsResources();

}  // namespace weasel
