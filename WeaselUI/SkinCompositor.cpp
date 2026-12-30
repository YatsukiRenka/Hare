// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SkinCompositor.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace weasel {

void SkinCompositor::Clear() {
  for (auto& entry : cache_) {
    entry.bitmap.Reset();
  }
  cache_.clear();
  for (auto& entry : patch_cache_) {
    entry.bitmap.Reset();
  }
  patch_cache_.clear();
  cached_bytes_ = 0;
  cache_clock_ = 0;
  bound_dc_ = nullptr;
  device_generation_ = 0;
}

void SkinCompositor::EnsureDeviceSync(D2D& d2d) {
  const uint64_t gen = DeviceResources::Get().Generation();
  if (device_generation_ != gen || bound_dc_ != d2d.dc.Get()) {
    Clear();
    device_generation_ = gen;
    bound_dc_ = d2d.dc.Get();
  }
}

ComPtr<ID2D1Bitmap1> SkinCompositor::AcquireBitmap(
    D2D& d2d,
    const SkinDecodedImage& image) {
  if (!d2d.dc || image.width == 0 || image.height == 0 ||
      image.pbgra.empty()) {
    return nullptr;
  }
  EnsureDeviceSync(d2d);

  for (auto& entry : cache_) {
    if (entry.unique_id == image.unique_id &&
        entry.asset_revision == image.asset_revision &&
        entry.width == image.width && entry.height == image.height &&
        entry.bitmap) {
      entry.last_used = ++cache_clock_;
      ++bitmap_cache_hits_;
      return entry.bitmap;
    }
  }

  D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
      D2D1_BITMAP_OPTIONS_NONE,
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                        D2D1_ALPHA_MODE_PREMULTIPLIED),
      96.0f, 96.0f);
  ComPtr<ID2D1Bitmap1> bmp;
  const HRESULT hr = d2d.dc->CreateBitmap(
      D2D1::SizeU(image.width, image.height), image.pbgra.data(), image.stride,
      props, bmp.ReleaseAndGetAddressOf());
  if (FAILED(hr) || !bmp) {
    return nullptr;
  }

  ++bitmap_uploads_;
  const uint64_t byte_size =
      static_cast<uint64_t>(image.stride) * static_cast<uint64_t>(image.height);
  while (!cache_.empty() &&
         (cache_.size() >= kMaxDeviceBitmaps ||
          cached_bytes_ + byte_size > kMaxDeviceBitmapBytes)) {
    auto oldest = std::min_element(
        cache_.begin(), cache_.end(),
        [](const CacheEntry& a, const CacheEntry& b) {
          return a.last_used < b.last_used;
        });
    if (oldest->byte_size <= cached_bytes_)
      cached_bytes_ -= oldest->byte_size;
    else
      cached_bytes_ = 0;
    oldest->bitmap.Reset();
    cache_.erase(oldest);
  }
  if (byte_size <= kMaxDeviceBitmapBytes) {
    cache_.push_back({image.unique_id, image.asset_revision, image.width,
                      image.height, byte_size, ++cache_clock_, bmp});
    cached_bytes_ += byte_size;
  }
  return bmp;
}

ComPtr<ID2D1Bitmap1> SkinCompositor::AcquireIsolatedPatchBitmap(
    D2D& d2d,
    const SkinDecodedImage& image,
    uint32_t sx,
    uint32_t sy,
    uint32_t sw,
    uint32_t sh) {
  if (!d2d.dc || sw == 0 || sh == 0 || sx + sw > image.width ||
      sy + sh > image.height || image.pbgra.empty()) {
    return nullptr;
  }
  EnsureDeviceSync(d2d);

  for (auto& entry : patch_cache_) {
    if (entry.image_unique_id == image.unique_id && entry.sx == sx &&
        entry.sy == sy && entry.sw == sw && entry.sh == sh && entry.bitmap) {
      entry.last_used = ++cache_clock_;
      return entry.bitmap;
    }
  }

  const uint32_t patch_stride = sw * 4u;
  std::vector<uint8_t> sub(static_cast<size_t>(patch_stride) * sh);
  for (uint32_t row = 0; row < sh; ++row) {
    const uint8_t* src_row =
        image.pbgra.data() +
        static_cast<size_t>(sy + row) * image.stride +
        static_cast<size_t>(sx) * 4u;
    std::memcpy(sub.data() + static_cast<size_t>(row) * patch_stride, src_row,
                patch_stride);
  }

  D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
      D2D1_BITMAP_OPTIONS_NONE,
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                        D2D1_ALPHA_MODE_PREMULTIPLIED),
      96.0f, 96.0f);
  ComPtr<ID2D1Bitmap1> bmp;
  const HRESULT hr = d2d.dc->CreateBitmap(D2D1::SizeU(sw, sh), sub.data(),
                                          patch_stride, props,
                                          bmp.ReleaseAndGetAddressOf());
  if (FAILED(hr) || !bmp)
    return nullptr;

  if (patch_cache_.size() >= kMaxPatchBitmaps) {
    auto oldest = std::min_element(
        patch_cache_.begin(), patch_cache_.end(),
        [](const PatchCacheEntry& a, const PatchCacheEntry& b) {
          return a.last_used < b.last_used;
        });
    oldest->bitmap.Reset();
    patch_cache_.erase(oldest);
  }
  patch_cache_.push_back(
      {image.unique_id, sx, sy, sw, sh, ++cache_clock_, bmp});
  return bmp;
}

void SkinCompositor::DrawBackgroundRect(D2D& d2d,
                                        const SkinDecodedImage& image,
                                        const SkinBackground& bg,
                                        const SkinRect& dst_rect) {
  if (!d2d.dc || dst_rect.Empty())
    return;

  ComPtr<ID2D1Bitmap1> bmp = AcquireBitmap(d2d, image);
  if (!bmp)
    return;

  const D2D1_RECT_F body_rf =
      D2D1::RectF(static_cast<float>(dst_rect.left),
                  static_cast<float>(dst_rect.top),
                  static_cast<float>(dst_rect.right),
                  static_cast<float>(dst_rect.bottom));

  // Unclipped transparent image backgrounds: bypass rounded geometry layers so
  // overhanging transparent artwork is never clipped by round_corner_ex, while
  // keeping rectangular clipping strictly to the calculated background body.
  d2d.dc->PushAxisAlignedClip(body_rf, D2D1_ANTIALIAS_MODE_ALIASED);

  if (bg.mode == SkinBgMode::NineSlice) {
    const double dpi =
        (d2d.m_dpiScaleLayout > 0.0f) ? static_cast<double>(d2d.m_dpiScaleLayout)
                                      : 1.0;
    const auto patches = ComputeNineSlicePatches(
        image.width, image.height, bg.slice, dst_rect, dpi);
    const float img_w = static_cast<float>(image.width);
    const float img_h = static_cast<float>(image.height);

    for (const auto& patch : patches) {
      const D2D1_RECT_F dst_rf = D2D1::RectF(
          patch.dst.left, patch.dst.top, patch.dst.right, patch.dst.bottom);
      const bool tile_x =
          (patch.col == 1 && bg.repeat_x == SkinBgRepeat::Tile);
      const bool tile_y =
          (patch.row == 1 && bg.repeat_y == SkinBgRepeat::Tile);

      // Clamp internal slice source edges to texel centers so linear
      // interpolation never bleeds adjacent slice colors across seams.
      float sl = patch.src.left;
      float sr = patch.src.right;
      float st = patch.src.top;
      float sb = patch.src.bottom;
      const float inset_x = (std::min)(0.5f, (sr - sl) * 0.49f);
      const float inset_y = (std::min)(0.5f, (sb - st) * 0.49f);
      if (sl > 0.0f)
        sl += inset_x;
      if (sr < img_w)
        sr -= inset_x;
      if (st > 0.0f)
        st += inset_y;
      if (sb < img_h)
        sb -= inset_y;
      const D2D1_RECT_F src_rf = D2D1::RectF(sl, st, sr, sb);

      if (!tile_x && !tile_y) {
        d2d.dc->DrawBitmap(bmp.Get(), &dst_rf, 1.0f,
                           D2D1_INTERPOLATION_MODE_LINEAR, &src_rf);
        continue;
      }

      const int dst_l = static_cast<int>(std::llround(patch.dst.left));
      const int dst_t = static_cast<int>(std::llround(patch.dst.top));
      const int dst_r = static_cast<int>(std::llround(patch.dst.right));
      const int dst_b = static_cast<int>(std::llround(patch.dst.bottom));
      const int dst_w = dst_r - dst_l;
      const int dst_h = dst_b - dst_t;
      if (dst_w <= 0 || dst_h <= 0)
        continue;

      const float raw_src_w = patch.src.right - patch.src.left;
      const float raw_src_h = patch.src.bottom - patch.src.top;
      const int tile_w_px =
          tile_x ? (std::max)(1, static_cast<int>(std::llround(
                                     static_cast<double>(raw_src_w) * dpi)))
                 : dst_w;
      const int tile_h_px =
          tile_y ? (std::max)(1, static_cast<int>(std::llround(
                                     static_cast<double>(raw_src_h) * dpi)))
                 : dst_h;
      const int64_t nx =
          tile_x ? ((static_cast<int64_t>(dst_w) + tile_w_px - 1) / tile_w_px)
                 : 1;
      const int64_t ny =
          tile_y ? ((static_cast<int64_t>(dst_h) + tile_h_px - 1) / tile_h_px)
                 : 1;

      constexpr int64_t kMaxDirectTileDraws = 256;
      if (nx * ny <= kMaxDirectTileDraws) {
        d2d.dc->PushAxisAlignedClip(dst_rf, D2D1_ANTIALIAS_MODE_ALIASED);
        for (int64_t iy = 0; iy < ny; ++iy) {
          const int y0 = dst_t + static_cast<int>(iy * tile_h_px);
          const int y1 = tile_y ? (y0 + tile_h_px) : dst_b;
          for (int64_t ix = 0; ix < nx; ++ix) {
            const int x0 = dst_l + static_cast<int>(ix * tile_w_px);
            const int x1 = tile_x ? (x0 + tile_w_px) : dst_r;
            const D2D1_RECT_F tile_dst = D2D1::RectF(
                static_cast<float>(x0), static_cast<float>(y0),
                static_cast<float>(x1), static_cast<float>(y1));
            d2d.dc->DrawBitmap(bmp.Get(), &tile_dst, 1.0f,
                               D2D1_INTERPOLATION_MODE_LINEAR, &src_rf);
          }
        }
        d2d.dc->PopAxisAlignedClip();
      } else {
        // Bounded GPU brush over an isolated patch bitmap for excessive tile
        // counts (never wraps the full source bitmap across patch edges).
        const uint32_t sx = static_cast<uint32_t>(
            (std::max)(0, static_cast<int>(std::floor(patch.src.left))));
        const uint32_t sy = static_cast<uint32_t>(
            (std::max)(0, static_cast<int>(std::floor(patch.src.top))));
        const uint32_t sw = (std::max)(
            1u, static_cast<uint32_t>(std::ceil(patch.src.right)) - sx);
        const uint32_t sh = (std::max)(
            1u, static_cast<uint32_t>(std::ceil(patch.src.bottom)) - sy);
        ComPtr<ID2D1Bitmap1> patch_bmp =
            AcquireIsolatedPatchBitmap(d2d, image, sx, sy, sw, sh);
        if (patch_bmp) {
          D2D1_BITMAP_BRUSH_PROPERTIES1 bprops = D2D1::BitmapBrushProperties1(
              tile_x ? D2D1_EXTEND_MODE_WRAP : D2D1_EXTEND_MODE_CLAMP,
              tile_y ? D2D1_EXTEND_MODE_WRAP : D2D1_EXTEND_MODE_CLAMP,
              D2D1_INTERPOLATION_MODE_LINEAR);
          const float scale_x =
              static_cast<float>(tile_w_px) / static_cast<float>(sw);
          const float scale_y =
              static_cast<float>(tile_h_px) / static_cast<float>(sh);
          D2D1_BRUSH_PROPERTIES props = D2D1::BrushProperties(
              1.0f,
              D2D1::Matrix3x2F::Scale(scale_x, scale_y) *
                  D2D1::Matrix3x2F::Translation(patch.dst.left, patch.dst.top));
          ComPtr<ID2D1BitmapBrush1> brush;
          if (SUCCEEDED(d2d.dc->CreateBitmapBrush(
                  patch_bmp.Get(), &bprops, &props,
                  brush.ReleaseAndGetAddressOf())) &&
              brush) {
            d2d.dc->FillRectangle(&dst_rf, brush.Get());
          }
        }
      }
    }
  } else {
    const D2D1_RECT_F src_rf =
        D2D1::RectF(0.0f, 0.0f, static_cast<float>(image.width),
                    static_cast<float>(image.height));
    d2d.dc->DrawBitmap(bmp.Get(), &body_rf, 1.0f,
                       D2D1_INTERPOLATION_MODE_LINEAR, &src_rf);
  }

  d2d.dc->PopAxisAlignedClip();
}

void SkinCompositor::DrawBackgroundImage(D2D& d2d,
                                         const SkinFrame& frame,
                                         const SkinGeometry& geom,
                                         float /*corner_radius*/,
                                         const IsToRoundStruct& /*round_info*/) {
  if (!d2d.dc)
    return;
  if (geom.has_preedit_body && !geom.preedit_body.Empty() &&
      frame.preedit_background && frame.style.has_preedit_background) {
    DrawBackgroundRect(d2d, *frame.preedit_background,
                       frame.style.preedit_background, geom.preedit_body);
  }
  if (frame.background && frame.style.has_background &&
      !geom.padded_body.Empty()) {
    DrawBackgroundRect(d2d, *frame.background, frame.style.background,
                       geom.padded_body);
  }
}

void SkinCompositor::DrawSprite(D2D& d2d,
                                const SkinFrame& frame,
                                const SkinGeometry& geom,
                                SkinSpriteZOrder z_order) {
  if (!d2d.dc || frame.sprites.empty() || frame.style.sprites.empty())
    return;

  const size_t count = (std::min)(frame.sprites.size(), frame.style.sprites.size());
  for (size_t i = 0; i < count; ++i) {
    if (frame.style.sprites[i].z_order != z_order)
      continue;
    if (!frame.sprites[i])
      continue;

    SkinRect srect;
    if (i < geom.sprite_rects.size()) {
      srect = geom.sprite_rects[i];
    } else if (i == 0 && geom.has_sprite) {
      srect = geom.sprite_rect;
    } else {
      continue;
    }
    if (srect.Empty())
      continue;

    ComPtr<ID2D1Bitmap1> bmp = AcquireBitmap(d2d, *frame.sprites[i]);
    if (!bmp)
      continue;

    const D2D1_RECT_F dst_rf = D2D1::RectF(
        static_cast<float>(srect.left), static_cast<float>(srect.top),
        static_cast<float>(srect.right), static_cast<float>(srect.bottom));
    const D2D1_RECT_F src_rf =
        D2D1::RectF(0.0f, 0.0f, static_cast<float>(frame.sprites[i]->width),
                    static_cast<float>(frame.sprites[i]->height));
    d2d.dc->DrawBitmap(bmp.Get(), &dst_rf, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR,
                       &src_rf);
  }
}

}  // namespace weasel
