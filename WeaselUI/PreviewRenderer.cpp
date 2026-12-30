// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "PreviewRenderer.h"

#include "SkinCompositor.h"
#include "SkinGeometry.h"
#include "SkinScene.h"
#include "SkinSource.h"
#include "d2d.h"

#include <WeaselStyleColor.h>
#include <wincodec.h>

#include <algorithm>
#include <cstring>

namespace weasel {
namespace {

bool EncodeStraightBgraToPng(IWICImagingFactory* wic,
                             uint32_t width,
                             uint32_t height,
                             const uint8_t* pbgra_bits,
                             uint32_t pbgra_pitch,
                             std::vector<uint8_t>* out_png,
                             std::string* err) {
  if (!wic || !pbgra_bits || !out_png || width == 0 || height == 0)
    return false;
  out_png->clear();

  const uint32_t dst_stride = width * 4;
  std::vector<uint8_t> straight(static_cast<size_t>(dst_stride) * height);
  for (uint32_t y = 0; y < height; ++y) {
    const uint8_t* src_row = pbgra_bits + static_cast<size_t>(y) * pbgra_pitch;
    uint8_t* dst_row = straight.data() + static_cast<size_t>(y) * dst_stride;
    for (uint32_t x = 0; x < width; ++x) {
      const uint8_t b = src_row[x * 4 + 0];
      const uint8_t g = src_row[x * 4 + 1];
      const uint8_t r = src_row[x * 4 + 2];
      const uint8_t a = src_row[x * 4 + 3];
      if (a == 0) {
        dst_row[x * 4 + 0] = 0;
        dst_row[x * 4 + 1] = 0;
        dst_row[x * 4 + 2] = 0;
        dst_row[x * 4 + 3] = 0;
      } else if (a == 255) {
        dst_row[x * 4 + 0] = b;
        dst_row[x * 4 + 1] = g;
        dst_row[x * 4 + 2] = r;
        dst_row[x * 4 + 3] = 255;
      } else {
        auto unpremul = [a](uint8_t c) -> uint8_t {
          const uint32_t v =
              (static_cast<uint32_t>(c) * 255u + static_cast<uint32_t>(a) / 2u) /
              static_cast<uint32_t>(a);
          return static_cast<uint8_t>(v > 255u ? 255u : v);
        };
        dst_row[x * 4 + 0] = unpremul(b);
        dst_row[x * 4 + 1] = unpremul(g);
        dst_row[x * 4 + 2] = unpremul(r);
        dst_row[x * 4 + 3] = a;
      }
    }
  }

  ComPtr<IStream> mem_stream;
  HRESULT hr = CreateStreamOnHGlobal(nullptr, TRUE, mem_stream.ReleaseAndGetAddressOf());
  if (FAILED(hr) || !mem_stream) {
    if (err)
      *err = "CreateStreamOnHGlobal failed";
    return false;
  }

  ComPtr<IWICBitmapEncoder> encoder;
  hr = wic->CreateEncoder(GUID_ContainerFormatPng, nullptr,
                          encoder.ReleaseAndGetAddressOf());
  if (FAILED(hr) || !encoder) {
    if (err)
      *err = "CreateEncoder(PNG) failed";
    return false;
  }
  hr = encoder->Initialize(mem_stream.Get(), WICBitmapEncoderNoCache);
  if (FAILED(hr)) {
    if (err)
      *err = "PNG encoder Initialize failed";
    return false;
  }

  ComPtr<IWICBitmapFrameEncode> frame;
  hr = encoder->CreateNewFrame(frame.ReleaseAndGetAddressOf(), nullptr);
  if (FAILED(hr) || !frame) {
    if (err)
      *err = "PNG encoder CreateNewFrame failed";
    return false;
  }
  hr = frame->Initialize(nullptr);
  if (FAILED(hr)) {
    if (err)
      *err = "PNG frame Initialize failed";
    return false;
  }
  hr = frame->SetSize(width, height);
  if (FAILED(hr)) {
    if (err)
      *err = "PNG frame SetSize failed";
    return false;
  }
  WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
  hr = frame->SetPixelFormat(&format);
  if (FAILED(hr) || !IsEqualGUID(format, GUID_WICPixelFormat32bppBGRA)) {
    if (err)
      *err = "PNG frame SetPixelFormat failed";
    return false;
  }
  hr = frame->WritePixels(height, dst_stride,
                          static_cast<UINT>(straight.size()), straight.data());
  if (FAILED(hr)) {
    if (err)
      *err = "PNG frame WritePixels failed";
    return false;
  }
  hr = frame->Commit();
  if (FAILED(hr)) {
    if (err)
      *err = "PNG frame Commit failed";
    return false;
  }
  hr = encoder->Commit();
  if (FAILED(hr)) {
    if (err)
      *err = "PNG encoder Commit failed";
    return false;
  }

  STATSTG stat{};
  hr = mem_stream->Stat(&stat, STATFLAG_NONAME);
  if (FAILED(hr) || stat.cbSize.QuadPart == 0 ||
      stat.cbSize.QuadPart > 16ULL * 1024 * 1024) {
    if (err)
      *err = "Invalid encoded PNG stream size";
    return false;
  }

  LARGE_INTEGER zero{};
  hr = mem_stream->Seek(zero, STREAM_SEEK_SET, nullptr);
  if (FAILED(hr)) {
    if (err)
      *err = "Failed to rewind PNG stream";
    return false;
  }

  const size_t total = static_cast<size_t>(stat.cbSize.QuadPart);
  out_png->resize(total);
  ULONG read_bytes = 0;
  hr = mem_stream->Read(out_png->data(), static_cast<ULONG>(total), &read_bytes);
  if (FAILED(hr) || read_bytes != total) {
    out_png->clear();
    if (err)
      *err = "Failed reading encoded PNG stream";
    return false;
  }
  return true;
}

RECT ToWinRect(const SkinRect& r) {
  return RECT{r.left, r.top, r.right, r.bottom};
}

}  // namespace

struct PreviewRenderer::Impl {
  UIStyle style;
  an<D2D> d2d;
  FileSkinAssetProvider default_provider;
  SkinSource source;
  uint64_t device_generation = 0;
  ComPtr<ID2D1Bitmap1> target_bitmap;
  ComPtr<ID2D1Bitmap1> staging_bitmap;
  uint32_t target_w = 0;
  uint32_t target_h = 0;

  void ReleaseTargets() {
    if (d2d && d2d->dc) {
      d2d->dc->SetTarget(nullptr);
    }
    target_bitmap.Reset();
    staging_bitmap.Reset();
    target_w = 0;
    target_h = 0;
  }

  bool EnsureOffscreenDevice() {
    if (IsLoaderLockHeld())
      return false;
    if (!d2d) {
      d2d = std::make_shared<D2D>(style);
    }
    const uint64_t gen = DeviceResources::Get().Generation();
    bool need_reinit = !d2d->IsOffscreenReady() || device_generation != gen;
    if (!need_reinit && d2d->direct3dDevice) {
      if (d2d->direct3dDevice->GetDeviceRemovedReason() != S_OK) {
        DeviceResources::Get().Reset();
        need_reinit = true;
      }
    }
    if (need_reinit) {
      ReleaseTargets();
      if (!d2d->InitOffscreen())
        return false;
      device_generation = DeviceResources::Get().Generation();
    }
    return d2d->IsOffscreenReady();
  }

  bool EnsureTargets(uint32_t width, uint32_t height) {
    if (width == 0 || height == 0 || !d2d || !d2d->dc)
      return false;
    if (target_bitmap && staging_bitmap && target_w == width &&
        target_h == height) {
      return true;
    }
    ReleaseTargets();

    const D2D1_BITMAP_PROPERTIES1 target_props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                          D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    HRESULT hr = d2d->dc->CreateBitmap(D2D1::SizeU(width, height), nullptr, 0,
                                       target_props,
                                       target_bitmap.ReleaseAndGetAddressOf());
    if (FAILED(hr) || !target_bitmap)
      return false;

    const D2D1_BITMAP_PROPERTIES1 staging_props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                          D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    hr = d2d->dc->CreateBitmap(D2D1::SizeU(width, height), nullptr, 0,
                               staging_props,
                               staging_bitmap.ReleaseAndGetAddressOf());
    if (FAILED(hr) || !staging_bitmap) {
      ReleaseTargets();
      return false;
    }
    target_w = width;
    target_h = height;
    return true;
  }
};

PreviewRenderer::PreviewRenderer() : impl_(std::make_unique<Impl>()) {}

PreviewRenderer::~PreviewRenderer() {
  if (impl_) {
    impl_->ReleaseTargets();
  }
}

const SkinSourceCounters& PreviewRenderer::SourceCounters() const {
  return impl_->source.Counters();
}

size_t PreviewRenderer::CachedBitmapCount() const {
  return (impl_ && impl_->d2d)
             ? impl_->d2d->GetSkinCompositor().CachedBitmapCount()
             : 0;
}

uint64_t PreviewRenderer::CachedBitmapBytes() const {
  return (impl_ && impl_->d2d)
             ? impl_->d2d->GetSkinCompositor().CachedBitmapBytes()
             : 0;
}

uint64_t PreviewRenderer::BitmapUploads() const {
  return (impl_ && impl_->d2d) ? impl_->d2d->GetSkinCompositor().BitmapUploads()
                               : 0;
}

uint64_t PreviewRenderer::BitmapCacheHits() const {
  return (impl_ && impl_->d2d)
             ? impl_->d2d->GetSkinCompositor().BitmapCacheHits()
             : 0;
}

void PreviewRenderer::ResetCounters() {
  if (!impl_)
    return;
  impl_->source.ResetCounters();
  if (impl_->d2d)
    impl_->d2d->GetSkinCompositor().ResetCounters();
}

PreviewResult PreviewRenderer::Render(const PreviewRequest& request) {
  PreviewResult result;
  result.draft_revision = request.draft_revision;
  result.request_id = request.request_id;
  result.effective_dpi =
      (request.dpi >= 48 && request.dpi <= 960) ? request.dpi : 96;

  if (IsLoaderLockHeld()) {
    result.diagnostic = "Preview rendering blocked under loader lock";
    return result;
  }

  for (int attempt = 0; attempt < 2; ++attempt) {
    impl_->style = request.style;
    if (!impl_->EnsureOffscreenDevice()) {
      result.diagnostic = "Failed to initialize offscreen Direct2D device";
      return result;
    }

    impl_->d2d->SetExplicitDpi(static_cast<float>(result.effective_dpi),
                               static_cast<float>(result.effective_dpi));
    impl_->d2d->dc->SetTextAntialiasMode(
        static_cast<D2D1_TEXT_ANTIALIAS_MODE>(impl_->style.antialias_mode));

    // Prepare optional skin frame and apply skin visual style only on success.
    std::shared_ptr<const SkinFrame> active_frame;
    const SkinStylePtr requested_skin =
        request.skin ? request.skin : request.style.skin;
    if (requested_skin) {
      ISkinAssetProvider* provider = request.asset_provider
                                         ? request.asset_provider
                                         : &impl_->default_provider;
      const SkinPrepareResult prep =
          impl_->source.Prepare(*requested_skin, *provider);
      if (prep.ok && prep.frame) {
        active_frame = prep.frame->is_animated
                           ? impl_->source.AdvanceAnimation(
                                 request.animation_time_ms)
                           : prep.frame;
        if (active_frame) {
          ApplySkinVisualStyle(active_frame->style, &impl_->style);
          result.skin_applied = true;
          result.is_animated = active_frame->is_animated;
          result.frame_count = active_frame->frame_count;
          result.first_delay_ms = active_frame->first_delay_ms;
          result.frame_delays_ms = active_frame->frame_delays_ms;
        }
      } else {
        result.skin_applied = false;
        result.diagnostic = prep.error_detail;
      }
    }

    if (!impl_->style.font_face.empty()) {
      impl_->d2d->InitDirectWriteResources();
    }

    const CRect work_area(request.work_area);
    const CRect input_pos(work_area.left, work_area.top, work_area.left + 2,
                          work_area.top + 20);
    SkinInsets padding_px;
    if (active_frame && active_frame->background &&
        active_frame->style.has_background &&
        !active_frame->style.layout.rows.present) {
      padding_px = ScaleSkinPaddingPx(active_frame->style.background.padding,
                                      impl_->d2d->m_dpiScaleLayout);
    }

    the<Layout> layout = CreateWeaselLayout(
        impl_->style, request.context, request.status, input_pos, impl_->d2d,
        padding_px, work_area.IsRectEmpty() ? nullptr : &work_area,
        active_frame.get());
    if (!layout) {
      result.diagnostic = "Failed to create layout";
      return result;
    }
    layout->DoLayout();

    const CSize sz = layout->GetContentSize();
    const CRect cr = layout->GetContentRect();
    SkinLayoutMetrics metrics;
    metrics.original_surface = {0, 0, sz.cx, sz.cy};
    metrics.original_body = {cr.left, cr.top, cr.right, cr.bottom};
    metrics.is_fullscreen = layout->IsFullscreenActive();

    SkinGeometry geom;
    if (active_frame && !request.context.empty()) {
      geom = ComputeSkinGeometry(
          metrics, BuildSkinFrameGeometryInput(*active_frame, layout.get()),
          impl_->d2d->m_dpiScaleLayout);
      if (!geom.valid) {
        active_frame.reset();
        impl_->style = request.style;
        result.skin_applied = false;
        result.is_animated = false;
        result.frame_count = 1;
        result.first_delay_ms = 0;
        result.frame_delays_ms.clear();
        result.diagnostic = "Expanded skin surface exceeds size limits";
        if (!impl_->style.font_face.empty()) {
          impl_->d2d->InitDirectWriteResources();
        }
        layout = CreateWeaselLayout(
            impl_->style, request.context, request.status, input_pos,
            impl_->d2d, SkinInsets{},
            work_area.IsRectEmpty() ? nullptr : &work_area, nullptr);
        layout->DoLayout();
        const CSize fsz = layout->GetContentSize();
        const CRect fcr = layout->GetContentRect();
        metrics.original_surface = {0, 0, fsz.cx, fsz.cy};
        metrics.original_body = {fcr.left, fcr.top, fcr.right, fcr.bottom};
        metrics.is_fullscreen = layout->IsFullscreenActive();
        geom = ComputeOrdinaryGeometry(metrics);
      }
    } else {
      geom = ComputeOrdinaryGeometry(metrics);
    }

    if (!geom.valid || geom.window_width <= 0 || geom.window_height <= 0) {
      result.diagnostic = "Layout produced empty surface";
      return result;
    }

    const uint32_t w = static_cast<uint32_t>(geom.window_width);
    const uint32_t h = static_cast<uint32_t>(geom.window_height);
    if (w > kSkinSurfaceMaxDimension || h > kSkinSurfaceMaxDimension ||
        static_cast<uint64_t>(w) * static_cast<uint64_t>(h) >
            kSkinSurfaceMaxPixels) {
      result.diagnostic = "Preview surface exceeds maximum allowed size";
      return result;
    }

    if (!impl_->EnsureTargets(w, h)) {
      result.diagnostic = "Failed to create offscreen render target";
      return result;
    }

    const bool hide = ComputeWeaselHideCandidates(
        impl_->style, request.context, request.status, false,
        impl_->d2d->m_dpiScaleLayout);
    WeaselReversedOffsets rev_offsets;
    ComputeWeaselReversedOffsets(impl_->style, request.context, *layout,
                                 impl_->d2d->m_dpiScaleLayout,
                                 request.vertical_reversed, &rev_offsets);

    WeaselSceneParams scene;
    scene.d2d = impl_->d2d.get();
    scene.style = &impl_->style;
    scene.ctx = &request.context;
    scene.status = &request.status;
    scene.layout = layout.get();
    scene.skin_frame = active_frame.get();
    scene.skin_geom = &geom;
    scene.client_translation = geom.translation;
    scene.hide_candidates = hide;
    scene.is_reversed = request.vertical_reversed;
    scene.hover_index = -1;
    scene.bar_scale = 1.0f;
    scene.reversed_offsets = &rev_offsets;
    scene.status_icon = nullptr;

    impl_->d2d->dc->SetTarget(impl_->target_bitmap.Get());
    impl_->d2d->dc->BeginDraw();
    DrawWeaselScene(scene);
    const HRESULT hr_end = impl_->d2d->dc->EndDraw();
    impl_->d2d->dc->SetTarget(nullptr);

    if (hr_end == D2DERR_RECREATE_TARGET && attempt == 0) {
      DeviceResources::Get().Reset();
      impl_->ReleaseTargets();
      continue;
    }
    if (FAILED(hr_end)) {
      result.diagnostic = "Offscreen EndDraw failed";
      return result;
    }

    const HRESULT hr_copy = impl_->staging_bitmap->CopyFromBitmap(
        nullptr, impl_->target_bitmap.Get(), nullptr);
    if (FAILED(hr_copy)) {
      result.diagnostic = "CopyFromBitmap to staging bitmap failed";
      return result;
    }

    D2D1_MAPPED_RECT mapped{};
    const HRESULT hr_map =
        impl_->staging_bitmap->Map(D2D1_MAP_OPTIONS_READ, &mapped);
    if (FAILED(hr_map) || !mapped.bits) {
      result.diagnostic = "Failed to map staging bitmap for readback";
      return result;
    }

    if (request.include_pixels) {
      const uint32_t row_bytes = w * 4;
      result.stride = row_bytes;
      result.pbgra_pixels.resize(static_cast<size_t>(row_bytes) * h);
      for (uint32_t y = 0; y < h; ++y) {
        std::memcpy(result.pbgra_pixels.data() + static_cast<size_t>(y) * row_bytes,
                    mapped.bits + static_cast<size_t>(y) * mapped.pitch,
                    row_bytes);
      }
    }

    bool png_ok = true;
    std::string png_err;
    if (request.include_png) {
      IWICImagingFactory* wic = DeviceResources::Get().wicFactory.Get();
      png_ok = EncodeStraightBgraToPng(wic, w, h, mapped.bits, mapped.pitch,
                                       &result.png_bytes, &png_err);
    }
    impl_->staging_bitmap->Unmap();

    if (!png_ok) {
      result.diagnostic =
          png_err.empty() ? "Failed to encode preview PNG" : png_err;
      return result;
    }

    result.width = w;
    result.height = h;
    result.padded_body_rect =
        ToWinRect(LayoutToClientRect(geom.padded_body, geom.translation));
    if (geom.has_preedit_body && !geom.preedit_body.Empty()) {
      result.preedit_body_rect =
          ToWinRect(LayoutToClientRect(geom.preedit_body, geom.translation));
    }
    result.original_body_rect =
        ToWinRect(LayoutToClientRect(geom.original_body, geom.translation));
    result.sprite_rects.clear();
    for (const auto& sr : geom.sprite_rects) {
      result.sprite_rects.push_back(
          ToWinRect(LayoutToClientRect(sr, geom.translation)));
    }
    if (geom.has_sprite) {
      result.sprite_rect =
          ToWinRect(LayoutToClientRect(geom.sprite_rect, geom.translation));
    }
    auto to_client_crect = [&](const CRect& r) -> RECT {
      if (r.IsRectNull())
        return RECT{0, 0, 0, 0};
      return RECT{r.left + geom.translation.x, r.top + geom.translation.y,
                  r.right + geom.translation.x, r.bottom + geom.translation.y};
    };
    result.preedit_rect = to_client_crect(layout->GetPreeditRect());
    result.prepage_rect = to_client_crect(layout->GetPrepageRect());
    result.nextpage_rect = to_client_crect(layout->GetNextpageRect());
    const int cand_n = MIN(static_cast<int>(request.context.cinfo.candies.size()),
                           MAX_CANDIDATES_COUNT);
    result.candidate_rects.clear();
    result.candidate_rects.reserve(cand_n);
    for (int i = 0; i < cand_n; ++i) {
      result.candidate_rects.push_back(
          to_client_crect(layout->GetCandidateRect(i)));
    }
    result.visible_surface_rect =
        RECT{0, 0, static_cast<LONG>(w), static_cast<LONG>(h)};
    result.translation = POINT{geom.translation.x, geom.translation.y};
    result.ok = true;
    return result;
  }

  result.diagnostic = "Preview render failed after device recovery";
  return result;
}

PreviewResult RenderPreview(const PreviewRequest& request) {
  PreviewRenderer renderer;
  return renderer.Render(request);
}

void ResetPreviewGraphicsResources() {
  if (!IsLoaderLockHeld()) {
    DeviceResources::Get().Reset();
  }
}

}  // namespace weasel
