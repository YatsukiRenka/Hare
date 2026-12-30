// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <HareSkinStyle.h>
#include <wincodec.h>

#include <cstddef>
#include <cstdint>
#include <memory>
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

using SkinDecodedImagePtr = std::shared_ptr<const SkinDecodedImage>;

struct SkinPngLimits {
  uint64_t max_file_bytes = kSkinImageMaxFileBytes;
  uint32_t max_dimension = kSkinImageMaxDimension;
  uint64_t max_pixels = kSkinImageMaxPixels;
  uint32_t max_frames = kSkinApngMaxFrames;
  uint32_t max_chunks = kSkinApngMaxChunks;
  uint64_t max_animation_memory_bytes = kSkinApngMaxMemoryBytes;
  uint64_t max_working_memory_bytes = kSkinImageMaxPixels * 4ULL * 2ULL;
};

struct SkinPngInfo {
  uint32_t width = 0;
  uint32_t height = 0;
  uint8_t bit_depth = 0;
  uint8_t color_type = 0;
  uint8_t interlace_method = 0;
  bool has_actl = false;
  bool is_animated = false;
  bool has_separate_poster = false;
  uint32_t num_frames = 1;
  uint32_t num_plays = 0;
  uint64_t total_frame_memory_bytes = 0;
  uint64_t cycle_duration_ms = 0;
  std::vector<uint32_t> frame_delays_ms;
};

struct SkinAnimationSample {
  size_t frame_index = 0;
  bool completed = false;
  bool has_next_deadline = false;
  uint64_t next_deadline_ms = 0;
};

struct SkinAnimation {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t num_plays = 0;
  bool is_animated = false;
  uint64_t cycle_duration_ms = 0;
  uint64_t retained_memory_bytes = 0;
  std::vector<SkinDecodedImagePtr> frames;
  std::vector<uint32_t> frame_delays_ms;
  std::vector<uint64_t> cumulative_end_ms;

  SkinAnimationSample FrameAt(uint64_t elapsed_ms) const;
};

using SkinAnimationPtr = std::shared_ptr<const SkinAnimation>;

// Returns true if bytes begin with the 8-byte PNG signature.
bool HasPngSignature(const uint8_t* data, size_t size);
inline bool HasPngSignature(const std::vector<uint8_t>& bytes) {
  return HasPngSignature(bytes.data(), bytes.size());
}

// Validates PNG/APNG chunk structure, CRCs, sequencing, dimensions, and memory
// bounds without invoking WIC pixel decoding.
bool InspectSkinPng(const uint8_t* data,
                    size_t size,
                    const SkinPngLimits& limits,
                    SkinPngInfo* out_info,
                    std::string* error_detail = nullptr);

inline bool InspectSkinPng(const std::vector<uint8_t>& bytes,
                           const SkinPngLimits& limits,
                           SkinPngInfo* out_info,
                           std::string* error_detail = nullptr) {
  return InspectSkinPng(bytes.data(), bytes.size(), limits, out_info,
                        error_detail);
}

// Decodes a validated PNG or APNG into composed full-canvas 32bpp PBGRA frames
// using pure C++ chunk parsing and Windows system WIC. Malformed APNG fails
// explicitly without falling back to a static frame.
bool DecodeSkinPng(const uint8_t* data,
                   size_t size,
                   const SkinPngLimits& limits,
                   IWICImagingFactory* wic,
                   uint64_t asset_revision,
                   uint64_t* next_unique_id,
                   SkinAnimation* out_animation,
                   std::string* error_detail = nullptr);

inline bool DecodeSkinPng(const std::vector<uint8_t>& bytes,
                          const SkinPngLimits& limits,
                          IWICImagingFactory* wic,
                          uint64_t asset_revision,
                          uint64_t* next_unique_id,
                          SkinAnimation* out_animation,
                          std::string* error_detail = nullptr) {
  return DecodeSkinPng(bytes.data(), bytes.size(), limits, wic, asset_revision,
                       next_unique_id, out_animation, error_detail);
}

// Validates PNG/APNG structure AND decodes every frame through WIC, then emits
// canonical safe PNG/APNG bytes preserving only IHDR, required PLTE/tRNS,
// acTL/fcTL/IDAT/fdAT, and IEND with freshly computed CRCs and zero trailing
// payload.
bool SanitizeSkinPng(const uint8_t* data,
                     size_t size,
                     const SkinPngLimits& limits,
                     IWICImagingFactory* wic,
                     std::vector<uint8_t>* out_bytes,
                     SkinPngInfo* out_info = nullptr,
                     std::string* error_detail = nullptr);

inline bool SanitizeSkinPng(const std::vector<uint8_t>& bytes,
                            const SkinPngLimits& limits,
                            IWICImagingFactory* wic,
                            std::vector<uint8_t>* out_bytes,
                            SkinPngInfo* out_info = nullptr,
                            std::string* error_detail = nullptr) {
  return SanitizeSkinPng(bytes.data(), bytes.size(), limits, wic, out_bytes,
                         out_info, error_detail);
}

}  // namespace weasel
