// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "PreviewImageAdapter.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <WeaselIPCData.h>
#include <WeaselStyleColor.h>
#include <WeaselUI.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>

namespace hare {

namespace {

std::atomic<uint64_t> g_png_thumb_decode_count{0};

uint8_t UnpremultiplyChannel(uint8_t c, uint8_t a) {
  const uint32_t v =
      (static_cast<uint32_t>(c) * 255u + static_cast<uint32_t>(a) / 2u) /
      static_cast<uint32_t>(a);
  return static_cast<uint8_t>((std::min)(v, 255u));
}

}  // namespace

bool ConvertPbgraToSlintBuffer(
    uint32_t width,
    uint32_t height,
    uint32_t stride,
    const uint8_t* pbgra_data,
    size_t pbgra_size,
    slint::SharedPixelBuffer<slint::Rgba8Pixel>* out_buffer,
    std::string* out_error) {
  if (!out_buffer) {
    if (out_error)
      *out_error = "out_buffer is null";
    return false;
  }
  if (!pbgra_data) {
    if (out_error)
      *out_error = "pbgra_data is null";
    return false;
  }
  if (width == 0 || height == 0) {
    if (out_error)
      *out_error = "image dimensions must be non-zero";
    return false;
  }
  if (width > weasel::kSkinSurfaceMaxDimension ||
      height > weasel::kSkinSurfaceMaxDimension) {
    if (out_error)
      *out_error = "image dimensions exceed kSkinSurfaceMaxDimension";
    return false;
  }

  const uint64_t pixel_count =
      static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
  if (pixel_count > weasel::kSkinSurfaceMaxPixels) {
    if (out_error)
      *out_error = "image pixel count exceeds kSkinSurfaceMaxPixels";
    return false;
  }

  const uint64_t min_row_bytes = static_cast<uint64_t>(width) * 4u;
  if (static_cast<uint64_t>(stride) < min_row_bytes) {
    if (out_error)
      *out_error = "stride is smaller than width * 4";
    return false;
  }

  const uint64_t required_bytes =
      static_cast<uint64_t>(height - 1u) * static_cast<uint64_t>(stride) +
      min_row_bytes;
  if (required_bytes > static_cast<uint64_t>((std::numeric_limits<size_t>::max)()) ||
      pbgra_size < static_cast<size_t>(required_bytes)) {
    if (out_error)
      *out_error = "pbgra_data buffer is smaller than required stride * height";
    return false;
  }

  slint::SharedPixelBuffer<slint::Rgba8Pixel> buffer(width, height);
  slint::Rgba8Pixel* dst = buffer.begin();

  for (uint32_t y = 0; y < height; ++y) {
    const uint8_t* src_row = pbgra_data + static_cast<size_t>(y) * stride;
    slint::Rgba8Pixel* dst_row = dst + static_cast<size_t>(y) * width;
    for (uint32_t x = 0; x < width; ++x) {
      const uint8_t b = src_row[x * 4u + 0u];
      const uint8_t g = src_row[x * 4u + 1u];
      const uint8_t r = src_row[x * 4u + 2u];
      const uint8_t a = src_row[x * 4u + 3u];
      if (a == 0u) {
        dst_row[x] = slint::Rgba8Pixel{0, 0, 0, 0};
      } else if (a == 255u) {
        dst_row[x] = slint::Rgba8Pixel{r, g, b, 255};
      } else {
        dst_row[x] = slint::Rgba8Pixel{
            UnpremultiplyChannel(r, a),
            UnpremultiplyChannel(g, a),
            UnpremultiplyChannel(b, a),
            a,
        };
      }
    }
  }

  *out_buffer = std::move(buffer);
  return true;
}

bool ConvertPreviewResultToSlintBuffer(
    const weasel::PreviewResult& result,
    slint::SharedPixelBuffer<slint::Rgba8Pixel>* out_buffer,
    std::string* out_error) {
  if (!result.ok) {
    if (out_error) {
      *out_error = result.diagnostic.empty() ? "PreviewResult::ok is false"
                                             : result.diagnostic;
    }
    return false;
  }
  return ConvertPbgraToSlintBuffer(result.width, result.height, result.stride,
                                   result.pbgra_pixels.data(),
                                   result.pbgra_pixels.size(), out_buffer,
                                   out_error);
}

bool PresentPreviewImage(const weasel::PreviewResult& result,
                         slint::Image* out_image,
                         std::string* out_error) {
  if (!out_image) {
    if (out_error)
      *out_error = "out_image is null";
    return false;
  }
  slint::SharedPixelBuffer<slint::Rgba8Pixel> buffer;
  if (!ConvertPreviewResultToSlintBuffer(result, &buffer, out_error)) {
    return false;
  }
  *out_image = slint::Image(buffer);
  return true;
}

slint::Image MakeCheckerboardTileImage(bool dark_mode) {
  constexpr uint32_t kCell = 8u;
  constexpr uint32_t kSize = kCell * 2u;
  const slint::Rgba8Pixel c0 = dark_mode ? slint::Rgba8Pixel{0x28, 0x26, 0x30, 0xFF}
                                         : slint::Rgba8Pixel{0xEC, 0xEA, 0xEF, 0xFF};
  const slint::Rgba8Pixel c1 = dark_mode ? slint::Rgba8Pixel{0x20, 0x1E, 0x26, 0xFF}
                                         : slint::Rgba8Pixel{0xFF, 0xFF, 0xFF, 0xFF};
  slint::SharedPixelBuffer<slint::Rgba8Pixel> buffer(kSize, kSize);
  slint::Rgba8Pixel* dst = buffer.begin();
  for (uint32_t y = 0; y < kSize; ++y) {
    for (uint32_t x = 0; x < kSize; ++x) {
      const bool alt = (((x / kCell) + (y / kCell)) & 1u) != 0u;
      dst[static_cast<size_t>(y) * kSize + x] = alt ? c1 : c0;
    }
  }
  return slint::Image(buffer);
}

bool DecodePngBytesToSlintImage(const std::vector<uint8_t>& png_bytes,
                                uint32_t max_w,
                                uint32_t max_h,
                                slint::Image* out_image,
                                std::string* out_error) {
  using Microsoft::WRL::ComPtr;
  if (!out_image) {
    if (out_error)
      *out_error = "out_image is null";
    return false;
  }
  if (png_bytes.empty()) {
    if (out_error)
      *out_error = "png_bytes is empty";
    return false;
  }
  if (png_bytes.size() > static_cast<size_t>((std::numeric_limits<DWORD>::max)())) {
    if (out_error)
      *out_error = "png_bytes exceeds DWORD limit";
    return false;
  }

  const HRESULT com_hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  const bool need_uninit = SUCCEEDED(com_hr);
  struct ScopedUninit {
    bool active = false;
    ~ScopedUninit() {
      if (active)
        ::CoUninitialize();
    }
  } uninit{need_uninit};

  ComPtr<IWICImagingFactory> wic;
  if (FAILED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(wic.ReleaseAndGetAddressOf()))) ||
      !wic) {
    if (out_error)
      *out_error = "failed to create WIC factory";
    return false;
  }

  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  UINT w = 0;
  UINT h = 0;
  if (FAILED(wic->CreateStream(stream.ReleaseAndGetAddressOf())) ||
      FAILED(stream->InitializeFromMemory(
          const_cast<BYTE*>(png_bytes.data()),
          static_cast<DWORD>(png_bytes.size()))) ||
      FAILED(wic->CreateDecoderFromStream(
          stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
          decoder.ReleaseAndGetAddressOf())) ||
      FAILED(decoder->GetFrame(0, frame.ReleaseAndGetAddressOf())) ||
      FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0 ||
      w > weasel::kSkinSurfaceMaxDimension ||
      h > weasel::kSkinSurfaceMaxDimension) {
    if (out_error)
      *out_error = "failed to decode PNG stream";
    return false;
  }

  UINT dst_w = w;
  UINT dst_h = h;
  if (max_w > 0 && max_h > 0 && (w > max_w || h > max_h)) {
    const double sx = static_cast<double>(max_w) / static_cast<double>(w);
    const double sy = static_cast<double>(max_h) / static_cast<double>(h);
    const double scale = (std::min)(1.0, (std::min)(sx, sy));
    dst_w = (std::max<UINT>)(1u, static_cast<UINT>(std::llround(w * scale)));
    dst_h = (std::max<UINT>)(1u, static_cast<UINT>(std::llround(h * scale)));
  }

  ComPtr<IWICBitmapSource> source = frame;
  if (dst_w != w || dst_h != h) {
    ComPtr<IWICBitmapScaler> scaler;
    if (FAILED(wic->CreateBitmapScaler(scaler.ReleaseAndGetAddressOf())) ||
        FAILED(scaler->Initialize(frame.Get(), dst_w, dst_h,
                                  WICBitmapInterpolationModeFant))) {
      if (out_error)
        *out_error = "failed to scale PNG frame";
      return false;
    }
    source = scaler;
  }

  ComPtr<IWICFormatConverter> converter;
  if (FAILED(wic->CreateFormatConverter(converter.ReleaseAndGetAddressOf())) ||
      FAILED(converter->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeMedianCut))) {
    if (out_error)
      *out_error = "failed to convert PNG to PBGRA";
    return false;
  }

  const uint32_t stride = static_cast<uint32_t>(dst_w) * 4u;
  std::vector<uint8_t> pbgra(static_cast<size_t>(stride) * dst_h);
  if (FAILED(converter->CopyPixels(nullptr, stride,
                                   static_cast<UINT>(pbgra.size()),
                                   pbgra.data()))) {
    if (out_error)
      *out_error = "failed to copy PNG pixels";
    return false;
  }

  slint::SharedPixelBuffer<slint::Rgba8Pixel> buffer;
  if (!ConvertPbgraToSlintBuffer(dst_w, dst_h, stride, pbgra.data(),
                                 pbgra.size(), &buffer, out_error)) {
    return false;
  }
  *out_image = slint::Image(buffer);
  g_png_thumb_decode_count.fetch_add(1, std::memory_order_relaxed);
  return true;
}

uint64_t GetPngThumbnailDecodeCountForTest() {
  return g_png_thumb_decode_count.load(std::memory_order_relaxed);
}

void ResetPngThumbnailDecodeCountForTest() {
  g_png_thumb_decode_count.store(0, std::memory_order_relaxed);
}

weasel::PreviewResult RenderPhase0SamplePreview(
    bool dark_mode,
    UINT dpi,
    weasel::PreviewRenderer& renderer) {
  weasel::PreviewRequest req;
  req.dpi = (dpi >= 48 && dpi <= 960) ? dpi : 96;
  req.include_pixels = true;
  req.include_png = false;

  weasel::UIStyle& style = req.style;
  style.font_face = L"Segoe UI, Microsoft YaHei UI";
  style.label_font_face = L"Segoe UI, Microsoft YaHei UI";
  style.comment_font_face = L"Segoe UI, Microsoft YaHei UI";
  style.font_point = 16;
  style.label_font_point = 13;
  style.comment_font_point = 13;
  style.layout_type = weasel::UIStyle::LAYOUT_HORIZONTAL;
  style.align_type = weasel::UIStyle::ALIGN_CENTER;
  style.min_width = 0;
  style.min_height = 0;
  style.border = 1;
  style.margin_x = 12;
  style.margin_y = 10;
  style.spacing = 10;
  style.candidate_spacing = 10;
  style.hilite_spacing = 4;
  style.hilite_padding_x = 8;
  style.hilite_padding_y = 4;
  style.round_corner = 6;
  style.round_corner_ex = 8;
  style.shadow_radius = 4;
  style.shadow_offset_x = 0;
  style.shadow_offset_y = 2;
  style.label_text_format = L"%s.";
  style.client_caps |= weasel::INLINE_PREEDIT_CAPABLE;

  if (dark_mode) {
    style.back_color = 0xFF282423;            // #232428 (ABGR)
    style.border_color = 0xFF5C4A4F;          // #4F4A5C
    style.text_color = 0xFFEEE4E8;            // #E8E4EE
    style.hilited_text_color = 0xFFEEE4E8;
    style.hilited_back_color = 0xFF452B33;    // #332B45
    style.candidate_text_color = 0xFFEEE4E8;
    style.label_text_color = 0xFFAF9DA2;      // #A29DAF
    style.comment_text_color = 0xFFAF9DA2;
    style.hilited_candidate_back_color = 0xFFE8A2B9;  // #B9A2E8 Hare dark accent
    style.hilited_candidate_text_color = 0xFF3A1A24;  // #241A3A
    style.hilited_label_text_color = 0xFF3A1A24;
    style.hilited_comment_text_color = 0xFF3A1A24;
    style.shadow_color = 0x66000000;
  } else {
    style.back_color = 0xFFFFFFFF;
    style.border_color = 0xFFE3D9DC;          // #DCD9E3
    style.text_color = 0xFF1F1B1C;            // #1C1B1F
    style.hilited_text_color = 0xFF1F1B1C;
    style.hilited_back_color = 0xFFF6E7EC;    // #ECE7F6
    style.candidate_text_color = 0xFF1F1B1C;
    style.label_text_color = 0xFF665B5F;      // #5F5B66
    style.comment_text_color = 0xFF665B5F;
    style.hilited_candidate_back_color = 0xFFA84E6B;  // #6B4EA8 Hare light accent
    style.hilited_candidate_text_color = 0xFFFFFFFF;
    style.hilited_label_text_color = 0xFFE8DDF7;
    style.hilited_comment_text_color = 0xFFE8DDF7;
    style.shadow_color = 0x24000000;
  }

  req.context.preedit.str = L"zihao shuru";
  req.context.preedit.attributes.push_back(
      weasel::TextAttribute{0, 11, weasel::HIGHLIGHTED});
  req.context.cinfo.currentPage = 0;
  req.context.cinfo.is_last_page = false;
  req.context.cinfo.highlighted = 0;
  req.context.cinfo.candies = {
      {L"\u7D2B\u6BEB"},
      {L"\u8F93\u5165\u6CD5"},
      {L"\u5B57\u4F53"},
      {L"Slint"},
      {L"Direct2D"},
  };
  req.context.cinfo.comments = {
      {L"Hare"},
      {L"IME"},
      {L""},
      {L"1.19"},
      {L"WARP"},
  };
  req.context.cinfo.labels = {{L"1"}, {L"2"}, {L"3"}, {L"4"}, {L"5"}};
  req.status.schema_name = L"\u7D2B\u6BEB\u62FC\u97F3";
  req.status.schema_id = L"hare_pinyin";
  req.status.composing = true;

  return renderer.Render(req);
}

}  // namespace hare
