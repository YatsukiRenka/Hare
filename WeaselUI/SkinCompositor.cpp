// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SkinCompositor.h"

#include <algorithm>

namespace weasel {

void SkinCompositor::Clear() {
  for (auto& entry : cache_) {
    entry.bitmap.Reset();
  }
  cache_.clear();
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
  if (cache_.size() >= kMaxDeviceBitmaps) {
    auto oldest = std::min_element(
        cache_.begin(), cache_.end(),
        [](const CacheEntry& a, const CacheEntry& b) {
          return a.last_used < b.last_used;
        });
    oldest->bitmap.Reset();
    cache_.erase(oldest);
  }
  cache_.push_back({image.unique_id, image.asset_revision, image.width,
                    image.height, ++cache_clock_, bmp});
  return bmp;
}

void SkinCompositor::DrawBackgroundImage(D2D& d2d,
                                         const SkinFrame& frame,
                                         const SkinGeometry& geom,
                                         float corner_radius,
                                         const IsToRoundStruct& round_info) {
  if (!d2d.dc || !frame.background || geom.padded_body.Empty())
    return;

  ComPtr<ID2D1Bitmap1> bmp = AcquireBitmap(d2d, *frame.background);
  if (!bmp)
    return;

  const RECT body_rc{geom.padded_body.left, geom.padded_body.top,
                     geom.padded_body.right, geom.padded_body.bottom};
  const D2D1_RECT_F body_rf =
      D2D1::RectF(static_cast<float>(body_rc.left),
                  static_cast<float>(body_rc.top),
                  static_cast<float>(body_rc.right),
                  static_cast<float>(body_rc.bottom));

  bool pushed_layer = false;
  bool pushed_clip = false;
  ComPtr<ID2D1PathGeometry> clip_path;
  if (corner_radius > 0.0f &&
      SUCCEEDED(d2d.CreateRoundedRectanglePath(body_rc, corner_radius,
                                               round_info, clip_path)) &&
      clip_path) {
    D2D1_LAYER_PARAMETERS1 params = D2D1::LayerParameters1(
        body_rf, clip_path.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
        D2D1::IdentityMatrix(), 1.0f, nullptr, D2D1_LAYER_OPTIONS1_NONE);
    d2d.dc->PushLayer(params, nullptr);
    pushed_layer = true;
  } else {
    d2d.dc->PushAxisAlignedClip(body_rf, D2D1_ANTIALIAS_MODE_ALIASED);
    pushed_clip = true;
  }

  if (frame.style.background.mode == SkinBgMode::NineSlice) {
    const auto patches = ComputeNineSlicePatches(
        frame.background->width, frame.background->height,
        frame.style.background.slice, geom.padded_body, d2d.m_dpiScaleLayout);
    const float img_w = static_cast<float>(frame.background->width);
    const float img_h = static_cast<float>(frame.background->height);
    for (const auto& patch : patches) {
      const D2D1_RECT_F dst_rf = D2D1::RectF(
          patch.dst.left, patch.dst.top, patch.dst.right, patch.dst.bottom);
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
      d2d.dc->DrawBitmap(bmp.Get(), &dst_rf, 1.0f,
                         D2D1_INTERPOLATION_MODE_LINEAR, &src_rf);
    }
  } else {
    const D2D1_RECT_F src_rf =
        D2D1::RectF(0.0f, 0.0f, static_cast<float>(frame.background->width),
                    static_cast<float>(frame.background->height));
    d2d.dc->DrawBitmap(bmp.Get(), &body_rf, 1.0f,
                       D2D1_INTERPOLATION_MODE_LINEAR, &src_rf);
  }

  if (pushed_layer) {
    d2d.dc->PopLayer();
  } else if (pushed_clip) {
    d2d.dc->PopAxisAlignedClip();
  }
}

void SkinCompositor::DrawSprite(D2D& d2d,
                                const SkinFrame& frame,
                                const SkinGeometry& geom,
                                SkinSpriteZOrder z_order) {
  if (!d2d.dc || !frame.sprite || !geom.has_sprite || geom.sprite_rect.Empty())
    return;
  if (frame.style.sprite.z_order != z_order)
    return;

  ComPtr<ID2D1Bitmap1> bmp = AcquireBitmap(d2d, *frame.sprite);
  if (!bmp)
    return;

  const D2D1_RECT_F dst_rf = D2D1::RectF(
      static_cast<float>(geom.sprite_rect.left),
      static_cast<float>(geom.sprite_rect.top),
      static_cast<float>(geom.sprite_rect.right),
      static_cast<float>(geom.sprite_rect.bottom));
  const D2D1_RECT_F src_rf =
      D2D1::RectF(0.0f, 0.0f, static_cast<float>(frame.sprite->width),
                  static_cast<float>(frame.sprite->height));
  d2d.dc->DrawBitmap(bmp.Get(), &dst_rf, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR,
                     &src_rf);
}

}  // namespace weasel
