// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include <windows.h>
#include <psapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#pragma comment(lib, "psapi.lib")

#include <boost/detail/lightweight_test.hpp>

#include <HareSkinPreview.h>
#include <HareSkinStyle.h>
#include <WeaselIPCData.h>

#include "../../WeaselUI/SkinCompositor.h"
#include "../../WeaselUI/SkinGeometry.h"
#include "../../WeaselUI/SkinScene.h"
#include "../../WeaselUI/SkinSource.h"
#include "../../WeaselUI/d2d.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace weasel;
using Microsoft::WRL::ComPtr;

struct Rgba {
  uint8_t r;
  uint8_t g;
  uint8_t b;
  uint8_t a;
};

// Encodes straight-alpha BGRA pixels into an in-memory PNG using WIC.
std::vector<uint8_t> EncodeTestPng(uint32_t w,
                                   uint32_t h,
                                   const std::vector<uint8_t>& bgra_straight) {
  BOOST_TEST(SUCCEEDED(DeviceResources::Get().EnsureInitialized()));
  IWICImagingFactory* wic = DeviceResources::Get().wicFactory.Get();
  BOOST_TEST(wic != nullptr);

  ComPtr<IStream> stream;
  BOOST_TEST(SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)));
  ComPtr<IWICBitmapEncoder> enc;
  BOOST_TEST(SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)));
  BOOST_TEST(SUCCEEDED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)));
  ComPtr<IWICBitmapFrameEncode> frame;
  BOOST_TEST(SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)));
  BOOST_TEST(SUCCEEDED(frame->Initialize(nullptr)));
  BOOST_TEST(SUCCEEDED(frame->SetSize(w, h)));
  WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
  BOOST_TEST(SUCCEEDED(frame->SetPixelFormat(&fmt)));
  BOOST_TEST(SUCCEEDED(frame->WritePixels(
      h, w * 4, static_cast<UINT>(bgra_straight.size()),
      const_cast<BYTE*>(bgra_straight.data()))));
  BOOST_TEST(SUCCEEDED(frame->Commit()));
  BOOST_TEST(SUCCEEDED(enc->Commit()));

  STATSTG stat{};
  BOOST_TEST(SUCCEEDED(stream->Stat(&stat, STATFLAG_NONAME)));
  LARGE_INTEGER zero{};
  BOOST_TEST(SUCCEEDED(stream->Seek(zero, STREAM_SEEK_SET, nullptr)));
  std::vector<uint8_t> out(static_cast<size_t>(stat.cbSize.QuadPart));
  ULONG got = 0;
  BOOST_TEST(SUCCEEDED(stream->Read(out.data(), static_cast<ULONG>(out.size()), &got)));
  BOOST_TEST_EQ(got, out.size());
  return out;
}

// 9-color 60x60 PNG with slice=[16,16,16,16] so corners and edges are unmistakable.
std::vector<uint8_t> MakeNineColorSlicePng() {
  constexpr uint32_t W = 60, H = 60;
  const Rgba palette[3][3] = {
      {{220, 30, 30, 255}, {30, 220, 30, 255}, {30, 30, 220, 255}},
      {{220, 220, 30, 255}, {240, 240, 245, 255}, {30, 220, 220, 255}},
      {{220, 30, 220, 255}, {120, 80, 200, 255}, {240, 140, 30, 255}},
  };
  std::vector<uint8_t> bgra(W * H * 4);
  for (uint32_t y = 0; y < H; ++y) {
    const int ry = (y < 16) ? 0 : (y < 44 ? 1 : 2);
    for (uint32_t x = 0; x < W; ++x) {
      const int rx = (x < 16) ? 0 : (x < 44 ? 1 : 2);
      const Rgba c = palette[ry][rx];
      const size_t off = (y * W + x) * 4;
      bgra[off + 0] = c.b;
      bgra[off + 1] = c.g;
      bgra[off + 2] = c.r;
      bgra[off + 3] = c.a;
    }
  }
  return EncodeTestPng(W, H, bgra);
}

std::vector<uint8_t> MakeSolidPng(uint32_t w, uint32_t h, Rgba c) {
  std::vector<uint8_t> bgra(w * h * 4);
  for (uint32_t i = 0; i < w * h; ++i) {
    bgra[i * 4 + 0] = c.b;
    bgra[i * 4 + 1] = c.g;
    bgra[i * 4 + 2] = c.r;
    bgra[i * 4 + 3] = c.a;
  }
  return EncodeTestPng(w, h, bgra);
}

// 40x40 sprite PNG:
// - top-left 10x10: opaque magenta marker (255, 0, 200, 255)
// - top-right 10x10: 50% alpha red (200, 40, 20, 128) for premul alpha check
// - bottom-right 10x10: opaque cyan marker (0, 220, 220, 255)
// - rest: fully transparent (0, 0, 0, 0)
std::vector<uint8_t> MakeMarkerSpritePng() {
  constexpr uint32_t W = 40, H = 40;
  std::vector<uint8_t> bgra(W * H * 4, 0);
  auto fill = [&](uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, Rgba c) {
    for (uint32_t y = y0; y < y1; ++y) {
      for (uint32_t x = x0; x < x1; ++x) {
        const size_t off = (y * W + x) * 4;
        bgra[off + 0] = c.b;
        bgra[off + 1] = c.g;
        bgra[off + 2] = c.r;
        bgra[off + 3] = c.a;
      }
    }
  };
  fill(0, 0, 10, 10, {255, 0, 200, 255});
  fill(30, 0, 40, 10, {200, 40, 20, 128});
  fill(30, 30, 40, 40, {0, 220, 220, 255});
  return EncodeTestPng(W, H, bgra);
}

UIStyle MakeBaseUIStyle() {
  UIStyle s;
  s.font_face = L"Segoe UI";
  s.label_font_face = L"Segoe UI";
  s.comment_font_face = L"Segoe UI";
  s.font_point = 14;
  s.label_font_point = 12;
  s.comment_font_point = 12;
  s.layout_type = UIStyle::LAYOUT_VERTICAL;
  s.margin_x = 12;
  s.margin_y = 10;
  s.spacing = 8;
  s.candidate_spacing = 6;
  s.hilite_spacing = 4;
  s.hilite_padding_x = 4;
  s.hilite_padding_y = 2;
  s.round_corner = 0;
  s.round_corner_ex = 0;
  s.border = 0;
  s.shadow_radius = 0;
  // ABGR colors
  s.back_color = static_cast<int>(0xFFFFFFFFu);
  s.text_color = static_cast<int>(0xFF202020u);
  s.candidate_text_color = static_cast<int>(0xFF101010u);
  s.label_text_color = static_cast<int>(0xFF404040u);
  s.comment_text_color = static_cast<int>(0xFF606060u);
  s.hilited_text_color = static_cast<int>(0xFF000000u);
  s.hilited_back_color = static_cast<int>(0xFFE0E0E0u);
  s.hilited_candidate_text_color = static_cast<int>(0xFF000000u);
  s.hilited_candidate_back_color = static_cast<int>(0xFFCCCCCCu);
  s.hilited_label_text_color = static_cast<int>(0xFF202020u);
  s.hilited_comment_text_color = static_cast<int>(0xFF505050u);
  s.prevpage_color = static_cast<int>(0xFF303030u);
  s.nextpage_color = static_cast<int>(0xFF303030u);
  return s;
}

Context MakeSampleContext() {
  Context ctx;
  ctx.preedit.str = L"zihao";
  ctx.cinfo.highlighted = 0;
  ctx.cinfo.currentPage = 0;
  ctx.cinfo.is_last_page = false;
  ctx.cinfo.candies = {Text(L"紫毫"), Text(L"Hare"), Text(L"皮肤测试")};
  ctx.cinfo.labels = {Text(L"1"), Text(L"2"), Text(L"3")};
  ctx.cinfo.comments = {Text(L"zi hao"), Text(L"en"), Text(L"")};
  return ctx;
}

Status MakeSampleStatus() {
  Status st;
  st.composing = true;
  st.ascii_mode = false;
  st.schema_id = L"luna_pinyin";
  return st;
}

Rgba SamplePixelPbgra(const PreviewResult& r, int x, int y) {
  BOOST_TEST(x >= 0 && y >= 0 && x < static_cast<int>(r.width) &&
             y < static_cast<int>(r.height));
  const size_t off =
      static_cast<size_t>(y) * r.stride + static_cast<size_t>(x) * 4;
  return {r.pbgra_pixels[off + 2], r.pbgra_pixels[off + 1],
          r.pbgra_pixels[off + 0], r.pbgra_pixels[off + 3]};
}

bool NearColor(Rgba actual, Rgba expected, int tol = 4) {
  return std::abs(static_cast<int>(actual.r) - static_cast<int>(expected.r)) <= tol &&
         std::abs(static_cast<int>(actual.g) - static_cast<int>(expected.g)) <= tol &&
         std::abs(static_cast<int>(actual.b) - static_cast<int>(expected.b)) <= tol &&
         std::abs(static_cast<int>(actual.a) - static_cast<int>(expected.a)) <= tol;
}

// ---------------------------------------------------------------------------
// 1. 9-slice corner fidelity at 100/125/150/200% DPI + zero seams + PNG check
// ---------------------------------------------------------------------------
void TestNineSliceDpiAndSeams() {
  MemorySkinAssetProvider provider;
  provider.PutAsset(SkinRootKind::User, "test-nine", L"bg.png",
                    MakeNineColorSlicePng());
  provider.PutAsset(SkinRootKind::User, "test-nine", L"sp.png",
                    MakeMarkerSpritePng());

  SkinStyle sk;
  sk.version = 1;
  sk.root = SkinRootKind::User;
  sk.skin_id = "test-nine";
  sk.variant = SkinVariant::Light;
  sk.revision = 101;
  sk.has_background = true;
  sk.background.asset = {SkinRootKind::User, "test-nine", L"bg.png", 0, 0, 0, 11};
  sk.background.mode = SkinBgMode::NineSlice;
  sk.background.slice = {16, 16, 16, 16};
  sk.background.padding = {20, 20, 20, 20};
  sk.has_sprite = true;
  sk.sprite.asset = {SkinRootKind::User, "test-nine", L"sp.png", 0, 0, 0, 12};
  sk.sprite.anchor = SkinAnchor::TopRight;
  sk.sprite.pivot = SkinAnchor::BottomLeft;
  sk.sprite.offset_x = 8;
  sk.sprite.offset_y = -8;
  sk.sprite.scale_thousandths = 1000;
  sk.sprite.z_order = SkinSpriteZOrder::BehindText;
  const SkinStylePtr skin_ptr = std::make_shared<const SkinStyle>(sk);

  PreviewRenderer renderer;
  const UINT dpis[4] = {96, 120, 144, 192};
  const int corner_px[4] = {16, 20, 24, 32};

  for (int i = 0; i < 4; ++i) {
    PreviewRequest req;
    req.style = MakeBaseUIStyle();
    req.skin = skin_ptr;
    req.asset_provider = &provider;
    req.context = MakeSampleContext();
    req.status = MakeSampleStatus();
    req.dpi = dpis[i];
    req.include_png = (i == 0);
    req.include_pixels = true;

    const PreviewResult res = renderer.Render(req);
    BOOST_TEST(res.ok);
    BOOST_TEST(res.skin_applied);
    BOOST_TEST_EQ(res.effective_dpi, dpis[i]);
    BOOST_TEST(res.width > 0 && res.height > 0);

    // Check PNG signature on first DPI
    if (req.include_png) {
      BOOST_TEST(res.png_bytes.size() > 64);
      BOOST_TEST_EQ(res.png_bytes[0], 0x89);
      BOOST_TEST_EQ(res.png_bytes[1], 'P');
      BOOST_TEST_EQ(res.png_bytes[2], 'N');
      BOOST_TEST_EQ(res.png_bytes[3], 'G');
    }

    const RECT b = res.padded_body_rect;
    const int c = corner_px[i];

    // TL corner (red: 220,30,30)
    BOOST_TEST(NearColor(SamplePixelPbgra(res, b.left + 2, b.top + 2),
                         {220, 30, 30, 255}));
    BOOST_TEST(NearColor(SamplePixelPbgra(res, b.left + c - 2, b.top + c - 2),
                         {220, 30, 30, 255}));
    // Top edge just right of TL corner (green: 30,220,30)
    BOOST_TEST(NearColor(SamplePixelPbgra(res, b.left + c + 2, b.top + 2),
                         {30, 220, 30, 255}));
    // TR corner (blue: 30,30,220)
    BOOST_TEST(NearColor(SamplePixelPbgra(res, b.right - 2, b.top + 2),
                         {30, 30, 220, 255}));
    // BL corner (magenta: 220,30,220)
    BOOST_TEST(NearColor(SamplePixelPbgra(res, b.left + 2, b.bottom - 2),
                         {220, 30, 220, 255}));
    // BR corner (orange: 240,140,30)
    BOOST_TEST(NearColor(SamplePixelPbgra(res, b.right - 2, b.bottom - 2),
                         {240, 140, 30, 255}));

    // Zero seams along vertical & horizontal slice boundaries inside padded_body
    for (int y = b.top; y < b.bottom; ++y) {
      BOOST_TEST_EQ(SamplePixelPbgra(res, b.left + c - 1, y).a, 255);
      BOOST_TEST_EQ(SamplePixelPbgra(res, b.left + c, y).a, 255);
      BOOST_TEST_EQ(SamplePixelPbgra(res, b.right - c - 1, y).a, 255);
      BOOST_TEST_EQ(SamplePixelPbgra(res, b.right - c, y).a, 255);
    }
    for (int x = b.left; x < b.right; ++x) {
      BOOST_TEST_EQ(SamplePixelPbgra(res, x, b.top + c - 1).a, 255);
      BOOST_TEST_EQ(SamplePixelPbgra(res, x, b.top + c).a, 255);
      BOOST_TEST_EQ(SamplePixelPbgra(res, x, b.bottom - c - 1).a, 255);
      BOOST_TEST_EQ(SamplePixelPbgra(res, x, b.bottom - c).a, 255);
    }

    // Sprite markers in transparent overflow region outside padded_body!
    const RECT sr = res.sprite_rect;
    BOOST_TEST(sr.right > sr.left && sr.bottom > sr.top);
    // Top-left opaque magenta marker
    BOOST_TEST(NearColor(SamplePixelPbgra(res, sr.left + 2, sr.top + 2),
                         {255, 0, 200, 255}));
    // Center of sprite is transparent (over transparent overflow canvas)
    BOOST_TEST_EQ(
        SamplePixelPbgra(res, (sr.left + sr.right) / 2, (sr.top + sr.bottom) / 2)
            .a,
        0);
    // Top-right 50% alpha region: straight (200,40,20,128) -> premultiplied ~(100,20,10,128)
    const Rgba semi = SamplePixelPbgra(res, sr.right - 2, sr.top + 2);
    BOOST_TEST(NearColor(semi, {100, 20, 10, 128}, 3));
  }
}

// ---------------------------------------------------------------------------
// 2. Z-order (behind_text vs foreground), dark variant, and invalid fallback
// ---------------------------------------------------------------------------
void TestZOrderVariantsAndFallback() {
  MemorySkinAssetProvider provider;
  provider.PutAsset(SkinRootKind::User, "z-test", L"bg-light.png",
                    MakeSolidPng(32, 32, {250, 250, 250, 255}));
  provider.PutAsset(SkinRootKind::User, "z-test", L"bg-dark.png",
                    MakeSolidPng(32, 32, {20, 25, 35, 255}));
  provider.PutAsset(SkinRootKind::User, "z-test", L"cover.png",
                    MakeSolidPng(80, 80, {220, 10, 10, 255}));
  provider.PutAsset(SkinRootKind::User, "z-test", L"corrupt.png",
                    std::vector<uint8_t>{0x00, 0x01, 0x02, 0x03});

  SkinStyle sk;
  sk.version = 1;
  sk.root = SkinRootKind::User;
  sk.skin_id = "z-test";
  sk.variant = SkinVariant::Light;
  sk.revision = 201;
  sk.has_background = true;
  sk.background.asset = {SkinRootKind::User, "z-test", L"bg-light.png", 0, 0, 0, 21};
  sk.background.mode = SkinBgMode::Stretch;
  sk.has_sprite = true;
  sk.sprite.asset = {SkinRootKind::User, "z-test", L"cover.png", 0, 0, 0, 22};
  sk.sprite.anchor = SkinAnchor::Center;
  sk.sprite.pivot = SkinAnchor::Center;
  sk.sprite.scale_thousandths = 1000;

  PreviewRenderer renderer;
  PreviewRequest req;
  req.style = MakeBaseUIStyle();
  req.asset_provider = &provider;
  req.context = MakeSampleContext();
  req.status = MakeSampleStatus();
  req.dpi = 96;
  req.include_png = false;
  req.include_pixels = true;

  // BehindText: text/highlight draws OVER red cover sprite -> non-red pixels exist inside sprite rect
  sk.sprite.z_order = SkinSpriteZOrder::BehindText;
  req.skin = std::make_shared<const SkinStyle>(sk);
  const PreviewResult behind = renderer.Render(req);
  BOOST_TEST(behind.ok && behind.skin_applied);

  // Foreground: opaque red cover sprite draws OVER text -> ALL pixels inside sprite rect are pure red
  sk.revision = 202;
  sk.sprite.z_order = SkinSpriteZOrder::Foreground;
  req.skin = std::make_shared<const SkinStyle>(sk);
  const PreviewResult fg = renderer.Render(req);
  BOOST_TEST(fg.ok && fg.skin_applied);

  int non_red_behind = 0;
  int non_red_fg = 0;
  for (int y = fg.sprite_rect.top + 2; y < fg.sprite_rect.bottom - 2; ++y) {
    for (int x = fg.sprite_rect.left + 2; x < fg.sprite_rect.right - 2; ++x) {
      if (!NearColor(SamplePixelPbgra(behind, x, y), {220, 10, 10, 255}, 5))
        ++non_red_behind;
      if (!NearColor(SamplePixelPbgra(fg, x, y), {220, 10, 10, 255}, 5))
        ++non_red_fg;
    }
  }
  BOOST_TEST(non_red_behind > 50);
  BOOST_TEST_EQ(non_red_fg, 0);

  // Dark variant switches background image cleanly
  sk.revision = 203;
  sk.variant = SkinVariant::Dark;
  sk.has_sprite = false;
  sk.background.asset = {SkinRootKind::User, "z-test", L"bg-dark.png", 0, 0, 0, 23};
  req.skin = std::make_shared<const SkinStyle>(sk);
  const PreviewResult dark = renderer.Render(req);
  BOOST_TEST(dark.ok && dark.skin_applied);
  BOOST_TEST(NearColor(SamplePixelPbgra(dark, dark.padded_body_rect.left + 2,
                                        dark.padded_body_rect.top + 2),
                       {20, 25, 35, 255}));

  // Ordinary (no skin) baseline
  req.skin = nullptr;
  const PreviewResult ordinary = renderer.Render(req);
  BOOST_TEST(ordinary.ok && !ordinary.skin_applied);

  // Corrupt / missing asset falls back to ordinary style AND caches failure!
  SkinStyle bad = sk;
  bad.revision = 204;
  bad.background.asset = {SkinRootKind::User, "z-test", L"corrupt.png", 0, 0, 0, 24};
  req.skin = std::make_shared<const SkinStyle>(bad);
  renderer.ResetCounters();
  const PreviewResult fb1 = renderer.Render(req);
  BOOST_TEST(fb1.ok);
  BOOST_TEST(!fb1.skin_applied);
  BOOST_TEST(!fb1.diagnostic.empty());
  BOOST_TEST_EQ(fb1.width, ordinary.width);
  BOOST_TEST_EQ(fb1.height, ordinary.height);
  BOOST_TEST(fb1.pbgra_pixels == ordinary.pbgra_pixels);

  const uint64_t opens_after_first = renderer.SourceCounters().asset_opens;
  const uint64_t decodes_after_first = renderer.SourceCounters().wic_decodes;
  const PreviewResult fb2 = renderer.Render(req);
  BOOST_TEST(fb2.ok && !fb2.skin_applied);
  BOOST_TEST_EQ(renderer.SourceCounters().asset_opens, opens_after_first);
  BOOST_TEST_EQ(renderer.SourceCounters().wic_decodes, decodes_after_first);
  BOOST_TEST_EQ(renderer.SourceCounters().failure_cache_hits, 1u);
}

// ---------------------------------------------------------------------------
// 3. Offscreen vs onscreen swap-chain parity (exact geometry & marker match)
// ---------------------------------------------------------------------------
void TestOffscreenVsSwapChainParity() {
  MemorySkinAssetProvider provider;
  provider.PutAsset(SkinRootKind::User, "parity", L"bg.png",
                    MakeNineColorSlicePng());
  provider.PutAsset(SkinRootKind::User, "parity", L"sp.png",
                    MakeMarkerSpritePng());

  SkinStyle sk;
  sk.version = 1;
  sk.root = SkinRootKind::User;
  sk.skin_id = "parity";
  sk.variant = SkinVariant::Light;
  sk.revision = 301;
  sk.has_background = true;
  sk.background.asset = {SkinRootKind::User, "parity", L"bg.png", 0, 0, 0, 31};
  sk.background.mode = SkinBgMode::NineSlice;
  sk.background.slice = {16, 16, 16, 16};
  sk.background.padding = {12, 12, 12, 12};
  sk.has_sprite = true;
  sk.sprite.asset = {SkinRootKind::User, "parity", L"sp.png", 0, 0, 0, 32};
  sk.sprite.anchor = SkinAnchor::TopRight;
  sk.sprite.pivot = SkinAnchor::BottomLeft;
  sk.sprite.offset_x = 4;
  sk.sprite.offset_y = -4;
  sk.sprite.scale_thousandths = 1000;
  sk.sprite.z_order = SkinSpriteZOrder::BehindText;
  const SkinStylePtr skin_ptr = std::make_shared<const SkinStyle>(sk);

  const UIStyle base_style = MakeBaseUIStyle();
  const Context ctx = MakeSampleContext();
  const Status status = MakeSampleStatus();

  // Render via offscreen PreviewRenderer at 96 DPI
  PreviewRequest req;
  req.style = base_style;
  req.skin = skin_ptr;
  req.asset_provider = &provider;
  req.context = ctx;
  req.status = status;
  req.dpi = 96;
  req.include_png = false;
  req.include_pixels = true;
  PreviewRenderer preview;
  const PreviewResult off = preview.Render(req);
  BOOST_TEST(off.ok && off.skin_applied);

  // Render the exact same scene into a real hidden HWND swap-chain backbuffer
  WNDCLASSW wc{};
  wc.lpfnWndProc = DefWindowProcW;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"HareTestParityWindow";
  RegisterClassW(&wc);
  HWND hwnd = CreateWindowExW(
      WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP,
      L"HareTestParityWindow", L"", WS_POPUP, -32000, -32000,
      static_cast<int>(off.width), static_cast<int>(off.height), nullptr,
      nullptr, wc.hInstance, nullptr);
  BOOST_TEST(hwnd != nullptr);

  UIStyle live_style = base_style;
  auto d2d = std::make_shared<D2D>(live_style);
  d2d->SetExplicitDpi(96.0f, 96.0f);
  d2d->AttachWindow(hwnd);
  BOOST_TEST(d2d->IsReady());
  BOOST_TEST(d2d->OnResize(off.width, off.height));

  SkinSource live_source;
  const SkinPrepareResult prep = live_source.Prepare(*skin_ptr, provider);
  BOOST_TEST(prep.ok && prep.frame != nullptr);
  ApplySkinColorsToStyle(prep.frame->style, &live_style);
  d2d->InitDirectWriteResources();

  const SkinInsets pad_px =
      ScaleSkinPaddingPx(prep.frame->style.background.padding, d2d->m_dpiScaleLayout);
  const CRect input_pos(0, 0, 2, 20);
  the<Layout> layout = CreateWeaselLayout(live_style, ctx, status, input_pos,
                                          d2d, pad_px);
  layout->DoLayout();

  const CSize sz = layout->GetContentSize();
  const CRect cr = layout->GetContentRect();
  const SkinGeometry geom = ComputeSkinGeometry(
      {{0, 0, sz.cx, sz.cy}, {cr.left, cr.top, cr.right, cr.bottom}, false},
      BuildSkinFrameGeometryInput(*prep.frame), d2d->m_dpiScaleLayout);
  BOOST_TEST(geom.valid);
  BOOST_TEST_EQ(static_cast<uint32_t>(geom.window_width), off.width);
  BOOST_TEST_EQ(static_cast<uint32_t>(geom.window_height), off.height);
  const SkinRect live_body = LayoutToClientRect(geom.padded_body, geom.translation);
  const SkinRect live_sprite = LayoutToClientRect(geom.sprite_rect, geom.translation);
  BOOST_TEST_EQ(live_body.left, off.padded_body_rect.left);
  BOOST_TEST_EQ(live_body.top, off.padded_body_rect.top);
  BOOST_TEST_EQ(live_body.right, off.padded_body_rect.right);
  BOOST_TEST_EQ(live_body.bottom, off.padded_body_rect.bottom);
  BOOST_TEST_EQ(live_sprite.left, off.sprite_rect.left);
  BOOST_TEST_EQ(live_sprite.top, off.sprite_rect.top);
  BOOST_TEST_EQ(live_sprite.right, off.sprite_rect.right);
  BOOST_TEST_EQ(live_sprite.bottom, off.sprite_rect.bottom);

  WeaselSceneParams scene;
  scene.d2d = d2d.get();
  scene.style = &live_style;
  scene.ctx = &ctx;
  scene.status = &status;
  scene.layout = layout.get();
  scene.skin_frame = prep.frame.get();
  scene.skin_geom = &geom;
  scene.client_translation = geom.translation;
  scene.hide_candidates = false;
  scene.is_reversed = false;

  d2d->dc->BeginDraw();
  DrawWeaselScene(scene);
  BOOST_TEST(SUCCEEDED(d2d->dc->EndDraw()));

  // Read back swap-chain backbuffer via D3D11 staging texture BEFORE Present
  ComPtr<ID3D11Texture2D> backbuffer;
  BOOST_TEST(SUCCEEDED(d2d->surface.As(&backbuffer)));
  D3D11_TEXTURE2D_DESC desc{};
  backbuffer->GetDesc(&desc);
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.MiscFlags = 0;

  ComPtr<ID3D11Texture2D> staging;
  BOOST_TEST(SUCCEEDED(d2d->direct3dDevice->CreateTexture2D(&desc, nullptr, &staging)));
  ComPtr<ID3D11DeviceContext> d3d_ctx;
  d2d->direct3dDevice->GetImmediateContext(&d3d_ctx);
  d3d_ctx->CopyResource(staging.Get(), backbuffer.Get());

  D3D11_MAPPED_SUBRESOURCE mapped{};
  BOOST_TEST(SUCCEEDED(d3d_ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
  int mismatched_pixels = 0;
  for (uint32_t y = 0; y < off.height; ++y) {
    const uint8_t* sw_row =
        static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch;
    const uint8_t* off_row = off.pbgra_pixels.data() + y * off.stride;
    for (uint32_t x = 0; x < off.width; ++x) {
      for (int ch = 0; ch < 4; ++ch) {
        if (std::abs(static_cast<int>(sw_row[x * 4 + ch]) -
                     static_cast<int>(off_row[x * 4 + ch])) > 2) {
          ++mismatched_pixels;
          break;
        }
      }
    }
  }
  d3d_ctx->Unmap(staging.Get(), 0);
  BOOST_TEST_EQ(mismatched_pixels, 0);

  d2d->ReleaseWindowResources();
  DestroyWindow(hwnd);
}

// ---------------------------------------------------------------------------
// 4. DeviceResources::Reset() recovery + 1,000-frame unchanged cache stability
// ---------------------------------------------------------------------------
void TestDeviceResetAndSustainedCacheStability() {
  MemorySkinAssetProvider provider;
  provider.PutAsset(SkinRootKind::User, "cache-test", L"bg.png",
                    MakeNineColorSlicePng());
  provider.PutAsset(SkinRootKind::User, "cache-test", L"sp.png",
                    MakeMarkerSpritePng());

  SkinStyle sk;
  sk.version = 1;
  sk.root = SkinRootKind::User;
  sk.skin_id = "cache-test";
  sk.variant = SkinVariant::Light;
  sk.revision = 401;
  sk.has_background = true;
  sk.background.asset = {SkinRootKind::User, "cache-test", L"bg.png", 0, 0, 0, 41};
  sk.background.mode = SkinBgMode::NineSlice;
  sk.background.slice = {16, 16, 16, 16};
  sk.has_sprite = true;
  sk.sprite.asset = {SkinRootKind::User, "cache-test", L"sp.png", 0, 0, 0, 42};
  sk.sprite.anchor = SkinAnchor::TopRight;
  sk.sprite.pivot = SkinAnchor::BottomLeft;
  const SkinStylePtr skin_ptr = std::make_shared<const SkinStyle>(sk);

  PreviewRenderer renderer;
  PreviewRequest req;
  req.style = MakeBaseUIStyle();
  req.skin = skin_ptr;
  req.asset_provider = &provider;
  req.context = MakeSampleContext();
  req.status = MakeSampleStatus();
  req.dpi = 96;
  req.include_png = false;
  req.include_pixels = true;

  // Warm-up frame 1: 2 opens, 2 decodes, 2 bitmap uploads.
  const PreviewResult frame1 = renderer.Render(req);
  BOOST_TEST(frame1.ok && frame1.skin_applied);
  BOOST_TEST_EQ(renderer.SourceCounters().asset_opens, 2u);
  BOOST_TEST_EQ(renderer.SourceCounters().wic_decodes, 2u);
  BOOST_TEST_EQ(renderer.BitmapUploads(), 2u);

  // Simulate device loss / reset: generation increments, device bitmaps are
  // recreated cleanly while CPU decoded pixels are reused (0 opens/decodes!).
  const uint64_t gen_before = DeviceResources::Get().Generation();
  DeviceResources::Get().Reset();
  BOOST_TEST_EQ(DeviceResources::Get().Generation(), gen_before + 1);

  const PreviewResult after_reset = renderer.Render(req);
  BOOST_TEST(after_reset.ok && after_reset.skin_applied);
  BOOST_TEST(after_reset.pbgra_pixels == frame1.pbgra_pixels);
  BOOST_TEST_EQ(renderer.SourceCounters().asset_opens, 2u);
  BOOST_TEST_EQ(renderer.SourceCounters().wic_decodes, 2u);
  BOOST_TEST_EQ(renderer.BitmapUploads(), 4u);  // 2 new uploads on new device

  // Sustained 10,000-frame ordinary-style baseline vs unchanged-skin loop:
  // ZERO opens, decodes, or uploads; bounded GDI/USER handle counts & working
  // set; record ordinary median/p95, skinned median/p95, and incremental delta.
  constexpr int kSustainedFrames = 10000;
  req.include_pixels = false;

  // Ordinary-style 10,000-frame baseline (same candidate context, no skin).
  PreviewRenderer ordinary_renderer;
  PreviewRequest ordinary_req = req;
  ordinary_req.skin = nullptr;
  ordinary_req.asset_provider = nullptr;
  BOOST_TEST(ordinary_renderer.Render(ordinary_req).ok);  // Warm-up
  std::vector<double> ord_frame_us;
  ord_frame_us.reserve(kSustainedFrames);
  for (int i = 0; i < kSustainedFrames; ++i) {
    const auto t0 = std::chrono::steady_clock::now();
    const PreviewResult r = ordinary_renderer.Render(ordinary_req);
    const auto t1 = std::chrono::steady_clock::now();
    BOOST_TEST(r.ok && !r.skin_applied);
    ord_frame_us.push_back(
        std::chrono::duration<double, std::micro>(t1 - t0).count());
  }
  std::sort(ord_frame_us.begin(), ord_frame_us.end());
  const double ord_median_us = ord_frame_us[ord_frame_us.size() / 2];
  const double ord_p95_us = ord_frame_us[(ord_frame_us.size() * 95) / 100];

  // Skinned 10,000-frame loop.
  renderer.ResetCounters();
  const HANDLE proc = GetCurrentProcess();
  const DWORD gdi_before = GetGuiResources(proc, GR_GDIOBJECTS);
  const DWORD user_before = GetGuiResources(proc, GR_USEROBJECTS);
  PROCESS_MEMORY_COUNTERS pmc_before{};
  GetProcessMemoryInfo(proc, &pmc_before, sizeof(pmc_before));

  std::vector<double> frame_us;
  frame_us.reserve(kSustainedFrames);
  for (int i = 0; i < kSustainedFrames; ++i) {
    const auto t0 = std::chrono::steady_clock::now();
    const PreviewResult r = renderer.Render(req);
    const auto t1 = std::chrono::steady_clock::now();
    BOOST_TEST(r.ok && r.skin_applied);
    frame_us.push_back(
        std::chrono::duration<double, std::micro>(t1 - t0).count());
  }

  const DWORD gdi_after = GetGuiResources(proc, GR_GDIOBJECTS);
  const DWORD user_after = GetGuiResources(proc, GR_USEROBJECTS);
  PROCESS_MEMORY_COUNTERS pmc_after{};
  GetProcessMemoryInfo(proc, &pmc_after, sizeof(pmc_after));

  BOOST_TEST_EQ(renderer.SourceCounters().prepare_calls,
                static_cast<uint64_t>(kSustainedFrames));
  BOOST_TEST_EQ(renderer.SourceCounters().cache_hits,
                static_cast<uint64_t>(kSustainedFrames));
  BOOST_TEST_EQ(renderer.SourceCounters().asset_opens, 0u);
  BOOST_TEST_EQ(renderer.SourceCounters().wic_decodes, 0u);
  BOOST_TEST_EQ(renderer.BitmapUploads(), 0u);
  BOOST_TEST_EQ(renderer.BitmapCacheHits(),
                static_cast<uint64_t>(kSustainedFrames) * 2u);

  // Bounded GDI/USER handles and working set growth across 10,000 frames.
  BOOST_TEST(gdi_after <= gdi_before + 32u);
  BOOST_TEST(user_after <= user_before + 32u);
  const size_t ws_growth_mb =
      (pmc_after.WorkingSetSize > pmc_before.WorkingSetSize)
          ? ((pmc_after.WorkingSetSize - pmc_before.WorkingSetSize) /
             (1024u * 1024u))
          : 0u;
  BOOST_TEST(ws_growth_mb < 64u);

  std::sort(frame_us.begin(), frame_us.end());
  const double median_us = frame_us[frame_us.size() / 2];
  const double p95_us = frame_us[(frame_us.size() * 95) / 100];
  const double delta_median_us = median_us - ord_median_us;
  const double delta_p95_us = p95_us - ord_p95_us;
  std::cout << "TestSkinRender: 10,000-frame stability passed | ordinary: median="
            << ord_median_us << " us, p95=" << ord_p95_us
            << " us | skinned: median=" << median_us << " us, p95=" << p95_us
            << " us | delta_median=" << delta_median_us
            << " us, delta_p95=" << delta_p95_us
            << " us | GDI " << gdi_before << "->" << gdi_after
            << ", USER " << user_before << "->" << user_after
            << ", WS_delta=" << ws_growth_mb << " MiB\n";
}

// ---------------------------------------------------------------------------
// 5. P0-2: FullScreenLayout with huge padding at 200% DPI terminates cleanly
// ---------------------------------------------------------------------------
void TestP02FullScreenLargePaddingTerminates() {
  MemorySkinAssetProvider provider;
  provider.PutAsset(SkinRootKind::User, "fs-pad", L"bg.png",
                    MakeNineColorSlicePng());

  SkinStyle sk;
  sk.version = 1;
  sk.root = SkinRootKind::User;
  sk.skin_id = "fs-pad";
  sk.variant = SkinVariant::Light;
  sk.revision = 501;
  sk.has_background = true;
  sk.background.asset = {SkinRootKind::User, "fs-pad", L"bg.png", 0, 0, 0, 51};
  sk.background.mode = SkinBgMode::NineSlice;
  sk.background.slice = {16, 16, 16, 16};
  sk.background.padding = {0, 256, 0, 256};  // 512+512 = 1024px at 200% DPI!

  PreviewRenderer renderer;
  for (int work_h : {1024, 600}) {
    PreviewRequest req;
    req.style = MakeBaseUIStyle();
    req.style.layout_type = UIStyle::LAYOUT_VERTICAL_FULLSCREEN;
    req.skin = std::make_shared<const SkinStyle>(sk);
    req.asset_provider = &provider;
    req.context = MakeSampleContext();
    req.status = MakeSampleStatus();
    req.dpi = 192;  // 200% DPI
    req.work_area = RECT{0, 0, 1280, work_h};
    req.include_png = false;
    req.include_pixels = true;

    const auto t0 = std::chrono::steady_clock::now();
    const PreviewResult res = renderer.Render(req);
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0)
            .count();

    BOOST_TEST(res.ok);
    BOOST_TEST(res.skin_applied);
    BOOST_TEST_EQ(res.width, 1280u);
    BOOST_TEST_EQ(res.height, static_cast<uint32_t>(work_h));
    BOOST_TEST(!res.pbgra_pixels.empty());
    BOOST_TEST(elapsed_ms < 5000);
  }
}

// ---------------------------------------------------------------------------
// 6. P2-9: FullScreenLayout empty-context icon-only tip stays compact
// ---------------------------------------------------------------------------
void TestP29FullScreenEmptyContextIconOnlyTipCompact() {
  MemorySkinAssetProvider provider;
  provider.PutAsset(SkinRootKind::User, "fs-tip", L"bg.png",
                    MakeNineColorSlicePng());

  UIStyle style = MakeBaseUIStyle();
  style.layout_type = UIStyle::LAYOUT_VERTICAL_FULLSCREEN;
  Context empty_ctx;
  Status tip_status;
  tip_status.composing = false;
  tip_status.ascii_mode = true;

  auto d2d = std::make_shared<D2D>(style);
  BOOST_TEST(d2d->InitOffscreen());
  d2d->SetExplicitDpi(96.0f, 96.0f);
  d2d->InitDirectWriteResources();

  const CRect work_area(0, 0, 1920, 1080);
  const CRect input_pos(400, 400, 402, 420);
  the<Layout> layout = CreateWeaselLayout(style, empty_ctx, tip_status,
                                          input_pos, d2d, SkinInsets{20, 20, 20, 20},
                                          &work_area);
  BOOST_TEST(layout != nullptr);
  layout->DoLayout();
  BOOST_TEST(!layout->IsFullscreenActive());

  const CSize sz = layout->GetContentSize();
  BOOST_TEST(sz.cx > 0 && sz.cx < 200);
  BOOST_TEST(sz.cy > 0 && sz.cy < 200);

  // Caret placement with IsFullscreenActive() == false keeps compact tip size!
  SkinLayoutMetrics metrics;
  metrics.original_surface = {0, 0, sz.cx, sz.cy};
  metrics.original_body = {0, 0, sz.cx, sz.cy};
  metrics.is_fullscreen = layout->IsFullscreenActive();
  CaretPlacementInput pin;
  pin.raw_caret = {400, 400, 402, 420};
  pin.work_area = {0, 0, 1920, 1080};
  pin.geometry = ComputeOrdinaryGeometry(metrics);
  pin.is_fullscreen = layout->IsFullscreenActive();
  const CaretPlacementResult placed = ComputeCaretPlacement(pin);
  BOOST_TEST_EQ(placed.window_rect.Width(), sz.cx);
  BOOST_TEST_EQ(placed.window_rect.Height(), sz.cy);

  // PreviewRenderer with skin on empty-context fullscreen tip also stays compact!
  SkinStyle sk;
  sk.version = 1;
  sk.root = SkinRootKind::User;
  sk.skin_id = "fs-tip";
  sk.variant = SkinVariant::Light;
  sk.revision = 601;
  sk.has_background = true;
  sk.background.asset = {SkinRootKind::User, "fs-tip", L"bg.png", 0, 0, 0, 61};
  sk.background.padding = {40, 40, 40, 40};

  PreviewRenderer renderer;
  PreviewRequest req;
  req.style = style;
  req.skin = std::make_shared<const SkinStyle>(sk);
  req.asset_provider = &provider;
  req.context = empty_ctx;
  req.status = tip_status;
  req.work_area = RECT{0, 0, 1920, 1080};
  req.include_png = false;
  req.include_pixels = false;
  const PreviewResult pr = renderer.Render(req);
  BOOST_TEST(pr.ok);
  BOOST_TEST_EQ(pr.width, static_cast<uint32_t>(sz.cx));
  BOOST_TEST_EQ(pr.height, static_cast<uint32_t>(sz.cy));
}

// ---------------------------------------------------------------------------
// 7. P2-11: Combined pixel budget rejected BEFORE allocating second 8M image
// ---------------------------------------------------------------------------
void TestP211CombinedPixelBudgetPreAllocationRejection() {
  // Two valid 4000x2000 (8,000,000 px each <= 8,388,608, combined 16M > 12,582,912)
  const uint32_t w = 4000;
  const uint32_t h = 2000;
  std::vector<uint8_t> solid(static_cast<size_t>(w) * h * 4u, 0xFFu);
  const auto big_png = EncodeTestPng(w, h, solid);
  solid.clear();
  solid.shrink_to_fit();

  MemorySkinAssetProvider provider;
  provider.PutAsset(SkinRootKind::User, "big-pair", L"bg.png", big_png);
  provider.PutAsset(SkinRootKind::User, "big-pair", L"sp.png", big_png);

  SkinStyle sk;
  sk.version = 1;
  sk.root = SkinRootKind::User;
  sk.skin_id = "big-pair";
  sk.variant = SkinVariant::Light;
  sk.revision = 701;
  sk.has_background = true;
  sk.background.asset = {SkinRootKind::User, "big-pair", L"bg.png", 0, 0, 0, 71};
  sk.has_sprite = true;
  sk.sprite.asset = {SkinRootKind::User, "big-pair", L"sp.png", 0, 0, 0, 72};

  SkinSource source;
  const SkinPrepareResult prep = source.Prepare(sk, provider);
  BOOST_TEST(!prep.ok);
  BOOST_TEST(prep.frame == nullptr);
  BOOST_TEST(prep.error_detail.find("Combined") != std::string::npos);

  // PreviewRenderer falls back cleanly to ordinary style!
  PreviewRenderer renderer;
  PreviewRequest req;
  req.style = MakeBaseUIStyle();
  req.skin = std::make_shared<const SkinStyle>(sk);
  req.asset_provider = &provider;
  req.context = MakeSampleContext();
  req.status = MakeSampleStatus();
  req.include_png = false;
  req.include_pixels = false;
  const PreviewResult pr = renderer.Render(req);
  BOOST_TEST(pr.ok);
  BOOST_TEST(!pr.skin_applied);
}

}  // namespace

int main() {
  const HRESULT hr_co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  BOOST_TEST(SUCCEEDED(hr_co));

  TestNineSliceDpiAndSeams();
  TestZOrderVariantsAndFallback();
  TestOffscreenVsSwapChainParity();
  TestDeviceResetAndSustainedCacheStability();
  TestP02FullScreenLargePaddingTerminates();
  TestP29FullScreenEmptyContextIconOnlyTipCompact();
  TestP211CombinedPixelBudgetPreAllocationRejection();

  DeviceResources::Get().Reset();
  CoUninitialize();

  const int errors = boost::report_errors();
  if (errors == 0) {
    std::cout << "TestSkinRender: all rendering tests passed.\n";
  }
  return errors;
}
