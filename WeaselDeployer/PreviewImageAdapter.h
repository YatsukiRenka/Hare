// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <HareSkinPreview.h>
#pragma warning(push)
#pragma warning(disable : 4060 4099 4244 4267 4305)
#include <slint.h>
#pragma warning(pop)

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace hare {

// Converts a premultiplied BGRA pixel buffer (as produced by
// weasel::PreviewRenderer) into an unpremultiplied straight RGBA
// slint::SharedPixelBuffer<slint::Rgba8Pixel>.
//
// Rejects invalid dimensions, overflowing strides/sizes, null pointers, and
// buffers exceeding weasel::kSkinSurfaceMaxDimension.
bool ConvertPbgraToSlintBuffer(
    uint32_t width,
    uint32_t height,
    uint32_t stride,
    const uint8_t* pbgra_data,
    size_t pbgra_size,
    slint::SharedPixelBuffer<slint::Rgba8Pixel>* out_buffer,
    std::string* out_error = nullptr);

// Convenience wrapper validating PreviewResult::ok before converting.
bool ConvertPreviewResultToSlintBuffer(
    const weasel::PreviewResult& result,
    slint::SharedPixelBuffer<slint::Rgba8Pixel>* out_buffer,
    std::string* out_error = nullptr);

// Converts a validated Direct2D PreviewResult into an owned slint::Image.
bool PresentPreviewImage(const weasel::PreviewResult& result,
                         slint::Image* out_image,
                         std::string* out_error = nullptr);

// Generates a 16x16 (2x2 tiles of 8x8 px) checkerboard tile image matching
// UI-SPEC §3.2 tokens (Light #ECEAEF/#FFFFFF, Dark #282630/#201E26).
slint::Image MakeCheckerboardTileImage(bool dark_mode);

// Decodes raw PNG/APNG bytes via WIC into a straight RGBA slint::Image,
// optionally Fant-downscaling to fit within max_w x max_h (0 = no scaling).
bool DecodePngBytesToSlintImage(const std::vector<uint8_t>& png_bytes,
                                uint32_t max_w,
                                uint32_t max_h,
                                slint::Image* out_image,
                                std::string* out_error = nullptr);

uint64_t GetPngThumbnailDecodeCountForTest();
void ResetPngThumbnailDecodeCountForTest();

// Renders a canonical Phase 0 Hare candidate preview using WARP Direct2D
// (include_pixels=true, include_png=false) without requiring librime.
weasel::PreviewResult RenderPhase0SamplePreview(
    bool dark_mode,
    UINT dpi,
    weasel::PreviewRenderer& renderer);

}  // namespace hare
