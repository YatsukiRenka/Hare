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
#include <WeaselStyleColor.h>

#include "../../WeaselUI/SkinCompositor.h"
#include "../../WeaselUI/SkinGeometry.h"
#include "../../WeaselUI/SkinPng.h"
#include "../../WeaselUI/SkinRowLayout.h"
#include "../../WeaselUI/SkinScene.h"
#include "../../WeaselUI/SkinSource.h"
#include "../../WeaselUI/WeaselPanel.h"
#include "../../WeaselUI/d2d.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace weasel;
using Microsoft::WRL::ComPtr;

constexpr int kFastSustainedFrames = 200;
constexpr int kStressSustainedFrames = 10000;
bool g_stress_mode = false;

int SustainedFrameCount() {
  return g_stress_mode ? kStressSustainedFrames : kFastSustainedFrames;
}

bool HasStressEnvVar() {
  wchar_t buf[16] = {};
  const DWORD n = GetEnvironmentVariableW(
      L"HARE_TEST_STRESS", buf, static_cast<DWORD>(std::size(buf)));
  return n == 1 && buf[0] == L'1';
}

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
  SkinSprite sp;
  sp.asset = {SkinRootKind::User, "test-nine", L"sp.png", 0, 0, 0, 12};
  sp.anchor = SkinAnchor::TopRight;
  sp.pivot = SkinAnchor::BottomLeft;
  sp.offset_x = 8;
  sp.offset_y = -8;
  sp.scale_thousandths = 1000;
  sp.z_order = SkinSpriteZOrder::BehindText;
  sk.sprites.push_back(sp);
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
  SkinSprite cover_sp;
  cover_sp.asset = {SkinRootKind::User, "z-test", L"cover.png", 0, 0, 0, 22};
  cover_sp.anchor = SkinAnchor::Center;
  cover_sp.pivot = SkinAnchor::Center;
  cover_sp.scale_thousandths = 1000;
  sk.sprites.push_back(cover_sp);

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
  sk.sprites[0].z_order = SkinSpriteZOrder::BehindText;
  req.skin = std::make_shared<const SkinStyle>(sk);
  const PreviewResult behind = renderer.Render(req);
  BOOST_TEST(behind.ok && behind.skin_applied);

  // Foreground: opaque red cover sprite draws OVER text -> ALL pixels inside sprite rect are pure red
  sk.revision = 202;
  sk.sprites[0].z_order = SkinSpriteZOrder::Foreground;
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
  sk.sprites.clear();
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
  SkinSprite parity_sp;
  parity_sp.asset = {SkinRootKind::User, "parity", L"sp.png", 0, 0, 0, 32};
  parity_sp.anchor = SkinAnchor::TopRight;
  parity_sp.pivot = SkinAnchor::BottomLeft;
  parity_sp.offset_x = 4;
  parity_sp.offset_y = -4;
  parity_sp.scale_thousandths = 1000;
  parity_sp.z_order = SkinSpriteZOrder::BehindText;
  sk.sprites.push_back(parity_sp);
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
  SkinSprite cache_sp;
  cache_sp.asset = {SkinRootKind::User, "cache-test", L"sp.png", 0, 0, 0, 42};
  cache_sp.anchor = SkinAnchor::TopRight;
  cache_sp.pivot = SkinAnchor::BottomLeft;
  sk.sprites.push_back(cache_sp);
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
  const int kSustainedFrames = SustainedFrameCount();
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
  std::cout << "TestSkinRender: " << kSustainedFrames
            << "-frame stability passed | ordinary: median="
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
  SkinSprite big_sp;
  big_sp.asset = {SkinRootKind::User, "big-pair", L"sp.png", 0, 0, 0, 72};
  sk.sprites.push_back(big_sp);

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

// ---------------------------------------------------------------------------
// Helpers for Wave C visual parity, tiling, APNG, and timer tests
// ---------------------------------------------------------------------------
namespace fs = std::filesystem;

bool ReadFileBytes(const fs::path& path, std::vector<uint8_t>* out) {
  if (!out)
    return false;
  out->clear();
  std::ifstream ifs(path, std::ios::binary);
  if (!ifs)
    return false;
  ifs.seekg(0, std::ios::end);
  const std::streamoff sz = ifs.tellg();
  if (sz <= 0 || sz > 32 * 1024 * 1024)
    return false;
  ifs.seekg(0, std::ios::beg);
  out->resize(static_cast<size_t>(sz));
  ifs.read(reinterpret_cast<char*>(out->data()), sz);
  return ifs.good();
}

bool WriteFileBytes(const fs::path& path, const std::vector<uint8_t>& bytes) {
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
  if (!ofs)
    return false;
  ofs.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  return ofs.good();
}

bool WriteTextFile(const fs::path& path, const std::string& text) {
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
  if (!ofs)
    return false;
  ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
  return ofs.good();
}

// CRC32 + minimal APNG builder (pure C++, zero external dependencies) for
// synthetic multi-frame animation and 10k-frame APNG stability tests.
uint32_t TestCrc32(const uint8_t* data, size_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (int b = 0; b < 8; ++b) {
      crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
    }
  }
  return crc ^ 0xFFFFFFFFu;
}

void AppendBe32(std::vector<uint8_t>* out, uint32_t v) {
  out->push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
  out->push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
  out->push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
  out->push_back(static_cast<uint8_t>(v & 0xFFu));
}

void AppendBe16(std::vector<uint8_t>* out, uint16_t v) {
  out->push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
  out->push_back(static_cast<uint8_t>(v & 0xFFu));
}

void AppendPngChunk(std::vector<uint8_t>* out,
                    const char type[4],
                    const std::vector<uint8_t>& payload) {
  AppendBe32(out, static_cast<uint32_t>(payload.size()));
  const size_t type_pos = out->size();
  out->insert(out->end(), type, type + 4);
  out->insert(out->end(), payload.begin(), payload.end());
  const uint32_t crc =
      TestCrc32(out->data() + type_pos, 4 + payload.size());
  AppendBe32(out, crc);
}

std::vector<uint8_t> ExtractIdatPayloadFromPng(const std::vector<uint8_t>& png) {
  std::vector<uint8_t> idat;
  size_t pos = 8;
  while (pos + 12 <= png.size()) {
    const uint32_t len = (static_cast<uint32_t>(png[pos]) << 24) |
                         (static_cast<uint32_t>(png[pos + 1]) << 16) |
                         (static_cast<uint32_t>(png[pos + 2]) << 8) |
                         static_cast<uint32_t>(png[pos + 3]);
    if (pos + 12 + len > png.size())
      break;
    if (std::memcmp(png.data() + pos + 4, "IDAT", 4) == 0) {
      idat.insert(idat.end(), png.begin() + pos + 8,
                  png.begin() + pos + 8 + len);
    }
    pos += 12 + len;
  }
  return idat;
}

std::vector<uint8_t> ExtractIhdrPayloadFromPng(const std::vector<uint8_t>& png) {
  if (png.size() < 33)
    return {};
  return std::vector<uint8_t>(png.begin() + 16, png.begin() + 29);
}

std::vector<uint8_t> MakeSyntheticApng(uint32_t w,
                                       uint32_t h,
                                       const std::vector<Rgba>& frame_colors,
                                       uint16_t delay_num,
                                       uint16_t delay_den,
                                       uint32_t num_plays) {
  BOOST_TEST(!frame_colors.empty());
  std::vector<std::vector<uint8_t>> idats;
  std::vector<uint8_t> ihdr;
  for (size_t i = 0; i < frame_colors.size(); ++i) {
    const auto png = MakeSolidPng(w, h, frame_colors[i]);
    if (i == 0)
      ihdr = ExtractIhdrPayloadFromPng(png);
    idats.push_back(ExtractIdatPayloadFromPng(png));
  }

  std::vector<uint8_t> out = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  AppendPngChunk(&out, "IHDR", ihdr);

  std::vector<uint8_t> actl;
  AppendBe32(&actl, static_cast<uint32_t>(frame_colors.size()));
  AppendBe32(&actl, num_plays);
  AppendPngChunk(&out, "acTL", actl);

  uint32_t seq = 0;
  for (size_t i = 0; i < frame_colors.size(); ++i) {
    std::vector<uint8_t> fctl;
    AppendBe32(&fctl, seq++);
    AppendBe32(&fctl, w);
    AppendBe32(&fctl, h);
    AppendBe32(&fctl, 0);
    AppendBe32(&fctl, 0);
    AppendBe16(&fctl, delay_num);
    AppendBe16(&fctl, delay_den);
    fctl.push_back(0);  // DISPOSE_OP_NONE
    fctl.push_back(0);  // BLEND_OP_SOURCE
    AppendPngChunk(&out, "fcTL", fctl);

    if (i == 0) {
      AppendPngChunk(&out, "IDAT", idats[i]);
    } else {
      std::vector<uint8_t> fdat;
      AppendBe32(&fdat, seq++);
      fdat.insert(fdat.end(), idats[i].begin(), idats[i].end());
      AppendPngChunk(&out, "fdAT", fdat);
    }
  }
  AppendPngChunk(&out, "IEND", {});
  return out;
}

SkinStyle MakeMikuStyleContract(const std::string& skin_id,
                                uint64_t revision,
                                const std::wstring& bg_file,
                                const std::wstring& sp_file) {
  SkinStyle sk;
  sk.version = 1;
  sk.root = SkinRootKind::User;
  sk.skin_id = skin_id;
  sk.variant = SkinVariant::Light;
  sk.revision = revision;
  sk.has_background = true;
  sk.background.asset = {SkinRootKind::User, skin_id, bg_file, 352, 164, 0,
                         revision + 1};
  sk.background.mode = SkinBgMode::NineSlice;
  sk.background.repeat_x = SkinBgRepeat::Stretch;
  sk.background.repeat_y = SkinBgRepeat::Stretch;
  sk.background.slice = {65, 136, 280, 22};
  sk.background.padding = {46, 94, 181, 14};

  SkinSprite sp;
  sp.asset = {SkinRootKind::User, skin_id, sp_file, 181, 154, 0, revision + 2};
  sp.anchor = SkinAnchor::TopRight;
  sp.pivot = SkinAnchor::TopRight;
  sp.offset_x = 0;
  sp.offset_y = 0;
  sp.scale_thousandths = 1000;
  sp.z_order = SkinSpriteZOrder::Foreground;
  sk.sprites.push_back(sp);

  // Exact SPEC §4.6 colors (matching miku-imported.yaml)
  const auto& keys = GetColorKeys();
  auto set_color = [&](const char* key, uint32_t abgr) {
    for (size_t i = 0; i < keys.size(); ++i) {
      if (std::strcmp(keys[i], key) == 0) {
        sk.color_mask |= (1u << i);
        sk.colors[i] = abgr;
        return;
      }
    }
  };
  set_color("back_color", 0x00000000u);
  set_color("shadow_color", 0x00000000u);
  set_color("border_color", 0x00000000u);
  set_color("candidate_back_color", 0x00000000u);
  set_color("candidate_shadow_color", 0x00000000u);
  set_color("candidate_border_color", 0x00000000u);
  set_color("hilited_back_color", 0x00000000u);
  set_color("hilited_shadow_color", 0x00000000u);
  set_color("hilited_candidate_back_color", 0x00000000u);
  set_color("hilited_candidate_shadow_color", 0x00000000u);
  set_color("hilited_candidate_border_color", 0x00000000u);
  set_color("hilited_mark_color", 0x00000000u);
  set_color("text_color", 0xFF5C2E2Eu);
  set_color("hilited_text_color", 0xFF5C2E2Eu);
  set_color("hilited_candidate_text_color", 0xFF793E3Eu);
  set_color("hilited_label_color", 0xFF793E3Eu);
  set_color("candidate_text_color", 0xFF6F4000u);
  set_color("label_color", 0xFF6F4000u);
  set_color("prevpage_color", 0xFF6F4000u);
  set_color("nextpage_color", 0xFF6F4000u);
  set_color("comment_text_color", 0xFF800040u);
  set_color("hilited_comment_text_color", 0xFF800040u);

  // Exact SPEC §4.5 layout
  sk.layout.mask =
      kSkinLayoutInlinePreedit | kSkinLayoutHorizontal | kSkinLayoutSpacing |
      kSkinLayoutCandidateSpacing | kSkinLayoutHiliteSpacing |
      kSkinLayoutMarginX | kSkinLayoutMarginY | kSkinLayoutHilitePaddingX |
      kSkinLayoutHilitePaddingY | kSkinLayoutMinWidth | kSkinLayoutMinHeight |
      kSkinLayoutBorder | kSkinLayoutRoundCorner | kSkinLayoutRoundCornerEx |
      kSkinLayoutShadowRadius | kSkinLayoutFontFace | kSkinLayoutFontPoint |
      kSkinLayoutLabelFormat;
  sk.layout.inline_preedit = false;
  sk.layout.horizontal = true;
  sk.layout.spacing = 22;
  sk.layout.candidate_spacing = 25;
  sk.layout.hilite_spacing = 0;
  sk.layout.margin_x = 0;
  sk.layout.margin_y = 0;
  sk.layout.hilite_padding_x = 0;
  sk.layout.hilite_padding_y = 0;
  sk.layout.min_width = 0;
  sk.layout.min_height = 0;
  sk.layout.border = 0;
  sk.layout.round_corner = 0;
  sk.layout.round_corner_ex = 0;
  sk.layout.shadow_radius = 0;
  sk.layout.font_face = L"Arial:0000:007f,幼圆";
  sk.layout.font_point = 12;
  sk.layout.label_format = L"%s.";
  sk.layout.rows.present = true;
  sk.layout.rows.preedit_margins = {48, 94, 39, 0};
  sk.layout.rows.candidate_margins = {46, 22, 0, 14};
  sk.layout.rows.font_size_px = 16;
  return sk;
}

Context MakeMikuSogouContext() {
  Context ctx;
  ctx.preedit.str = L"搜狗pinyin";
  ctx.cinfo.highlighted = 0;
  ctx.cinfo.currentPage = 0;
  ctx.cinfo.is_last_page = false;
  ctx.cinfo.candies = {Text(L"拼音"), Text(L"品"), Text(L"频"), Text(L"拼"),
                       Text(L"贫")};
  ctx.cinfo.labels = {Text(L"1"), Text(L"2"), Text(L"3"), Text(L"4"),
                      Text(L"5")};
  ctx.cinfo.comments = {Text(L""), Text(L""), Text(L""), Text(L""), Text(L"")};
  return ctx;
}

Context MakeMikuXContext() {
  Context ctx;
  ctx.preedit.str = L"x";
  ctx.cinfo.highlighted = 0;
  ctx.cinfo.currentPage = 0;
  ctx.cinfo.is_last_page = false;
  ctx.cinfo.candies = {Text(L"想"), Text(L"先"), Text(L"下"), Text(L"小"),
                       Text(L"↓")};
  ctx.cinfo.labels = {Text(L"1"), Text(L"2"), Text(L"3"), Text(L"4"),
                      Text(L"5")};
  ctx.cinfo.comments = {Text(L""), Text(L""), Text(L""), Text(L""), Text(L"")};
  return ctx;
}

// Measures ink bounding box inside [rx0, rx1) x [ry0, ry1) by diffing rendered
// surface against a background-only surface (same dimensions).
struct InkBBox {
  bool found = false;
  int min_x = 0;
  int min_y = 0;
  int max_x = 0;
  int max_y = 0;
  int pixel_count = 0;
};

InkBBox MeasureInkDiff(const PreviewResult& with_text,
                       const PreviewResult& bg_only,
                       int rx0,
                       int ry0,
                       int rx1,
                       int ry1) {
  InkBBox box;
  if (with_text.width != bg_only.width || with_text.height != bg_only.height)
    return box;
  const int x0 = (std::max)(0, rx0);
  const int y0 = (std::max)(0, ry0);
  const int x1 = (std::min)(static_cast<int>(with_text.width), rx1);
  const int y1 = (std::min)(static_cast<int>(with_text.height), ry1);
  for (int y = y0; y < y1; ++y) {
    for (int x = x0; x < x1; ++x) {
      const Rgba a = SamplePixelPbgra(with_text, x, y);
      const Rgba b = SamplePixelPbgra(bg_only, x, y);
      const int diff = std::abs(static_cast<int>(a.r) - static_cast<int>(b.r)) +
                       std::abs(static_cast<int>(a.g) - static_cast<int>(b.g)) +
                       std::abs(static_cast<int>(a.b) - static_cast<int>(b.b)) +
                       std::abs(static_cast<int>(a.a) - static_cast<int>(b.a));
      if (diff >= 24) {
        if (!box.found) {
          box.found = true;
          box.min_x = box.max_x = x;
          box.min_y = box.max_y = y;
        } else {
          box.min_x = (std::min)(box.min_x, x);
          box.max_x = (std::max)(box.max_x, x);
          box.min_y = (std::min)(box.min_y, y);
          box.max_y = (std::max)(box.max_y, y);
        }
        ++box.pixel_count;
      }
    }
  }
  return box;
}

// Decodes a PNG file into straight-alpha BGRA for composite comparison image.
bool DecodePngStraightBgra(const std::vector<uint8_t>& png_bytes,
                           uint32_t* out_w,
                           uint32_t* out_h,
                           std::vector<uint8_t>* out_bgra) {
  IWICImagingFactory* wic = DeviceResources::Get().wicFactory.Get();
  if (!wic || png_bytes.empty())
    return false;
  ComPtr<IWICStream> stream;
  if (FAILED(wic->CreateStream(&stream)))
    return false;
  if (FAILED(stream->InitializeFromMemory(
          const_cast<BYTE*>(png_bytes.data()),
          static_cast<DWORD>(png_bytes.size()))))
    return false;
  ComPtr<IWICBitmapDecoder> dec;
  if (FAILED(wic->CreateDecoderFromStream(
          stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &dec)))
    return false;
  ComPtr<IWICBitmapFrameDecode> fr;
  if (FAILED(dec->GetFrame(0, &fr)))
    return false;
  UINT w = 0, h = 0;
  if (FAILED(fr->GetSize(&w, &h)) || w == 0 || h == 0)
    return false;
  ComPtr<IWICFormatConverter> conv;
  if (FAILED(wic->CreateFormatConverter(&conv)))
    return false;
  if (FAILED(conv->Initialize(fr.Get(), GUID_WICPixelFormat32bppBGRA,
                              WICBitmapDitherTypeNone, nullptr, 0.0,
                              WICBitmapPaletteTypeMedianCut)))
    return false;
  out_bgra->resize(static_cast<size_t>(w) * h * 4u);
  if (FAILED(conv->CopyPixels(nullptr, w * 4u,
                              static_cast<UINT>(out_bgra->size()),
                              out_bgra->data())))
    return false;
  *out_w = w;
  *out_h = h;
  return true;
}

void BlitOverCheckerboard(std::vector<uint8_t>* canvas,
                          uint32_t canvas_w,
                          uint32_t dst_x,
                          uint32_t dst_y,
                          uint32_t src_w,
                          uint32_t src_h,
                          const std::vector<uint8_t>& src_bgra_straight) {
  for (uint32_t y = 0; y < src_h; ++y) {
    for (uint32_t x = 0; x < src_w; ++x) {
      const size_t soff = (static_cast<size_t>(y) * src_w + x) * 4u;
      const size_t doff =
          (static_cast<size_t>(dst_y + y) * canvas_w + (dst_x + x)) * 4u;
      const uint32_t sa = src_bgra_straight[soff + 3];
      const uint32_t inv_a = 255u - sa;
      const uint32_t sb = src_bgra_straight[soff + 0];
      const uint32_t sg = src_bgra_straight[soff + 1];
      const uint32_t sr = src_bgra_straight[soff + 2];
      (*canvas)[doff + 0] = static_cast<uint8_t>(
          (sb * sa + (*canvas)[doff + 0] * inv_a + 127u) / 255u);
      (*canvas)[doff + 1] = static_cast<uint8_t>(
          (sg * sa + (*canvas)[doff + 1] * inv_a + 127u) / 255u);
      (*canvas)[doff + 2] = static_cast<uint8_t>(
          (sr * sa + (*canvas)[doff + 2] * inv_a + 127u) / 255u);
      (*canvas)[doff + 3] = 255u;
    }
  }
}

// ---------------------------------------------------------------------------
// 8. Real Miku Visual Parity + Controlled 510x165 + Live Swap-Chain Parity +
//    Pure-Color Restoration + Visual Comparison Artifacts (SPEC §8.3-8.5)
// ---------------------------------------------------------------------------
void TestMikuVisualParityAndPureColorRestoration() {
  const fs::path repo_root = fs::path(L"D:\\Work\\Test\\Indie\\Hare");
  const fs::path inspect_dir = repo_root / L".temp" / L"miku-inspect";
  const fs::path accept_dir = repo_root / L".temp" / L"ssf-acceptance";

  std::vector<uint8_t> skin2_bytes;
  std::vector<uint8_t> sprite_bytes;
  std::vector<uint8_t> ref_comp_bytes;
  const bool has_real_miku =
      ReadFileBytes(inspect_dir / L"skin2.png", &skin2_bytes) &&
      ReadFileBytes(inspect_dir / L"ov_custom01.png", &sprite_bytes);
  const bool has_ref_comp =
      ReadFileBytes(inspect_dir / L"comp_462086.png", &ref_comp_bytes);

  // Synthetic fallback assets (same 352x164 + 181x154 15-frame APNG geometry)
  // so this test ALWAYS executes even when the local user fixture is absent.
  if (!has_real_miku) {
    // 352x164 transparent sky + cream box [25,84,267,158) + yellow divider y=120
    std::vector<uint8_t> bg_px(352u * 164u * 4u, 0);
    for (uint32_t y = 84; y < 158; ++y) {
      for (uint32_t x = 25; x < 267; ++x) {
        const size_t off = (y * 352u + x) * 4u;
        bg_px[off + 0] = 246;
        bg_px[off + 1] = 250;
        bg_px[off + 2] = 255;
        bg_px[off + 3] = 255;
      }
    }
    for (uint32_t x = 50; x < 220; ++x) {
      const size_t off = (120u * 352u + x) * 4u;
      bg_px[off + 0] = 120;
      bg_px[off + 1] = 210;
      bg_px[off + 2] = 240;
      bg_px[off + 3] = 255;
    }
    skin2_bytes = EncodeTestPng(352, 164, bg_px);
    std::vector<Rgba> cols;
    for (int f = 0; f < 15; ++f) {
      cols.push_back({static_cast<uint8_t>(60 + f * 10),
                      static_cast<uint8_t>(200 - f * 4), 190, 255});
    }
    sprite_bytes = MakeSyntheticApng(181, 154, cols, 9, 100, 0);
  }

  MemorySkinAssetProvider provider;
  provider.PutAsset(SkinRootKind::User, "miku-parity", L"skin2.png",
                    skin2_bytes);
  provider.PutAsset(SkinRootKind::User, "miku-parity", L"ov_custom01.png",
                    sprite_bytes);

  const SkinStyle miku_natural = MakeMikuStyleContract(
      "miku-parity", 801, L"skin2.png", L"ov_custom01.png");
  SkinStyle miku_510 = miku_natural;
  miku_510.revision = 802;
  miku_510.layout.candidate_spacing = 21;
  miku_510.layout.min_width = 510;
  miku_510.layout.min_height = 165;

  // Deliberately distinctive ordinary style for pure-color restoration test:
  UIStyle ordinary_style = MakeBaseUIStyle();
  ordinary_style.font_face = L"Microsoft YaHei";
  ordinary_style.label_font_face = L"Microsoft YaHei";
  ordinary_style.comment_font_face = L"Microsoft YaHei";
  ordinary_style.font_point = 16;
  ordinary_style.label_font_point = 14;
  ordinary_style.comment_font_point = 12;
  ordinary_style.layout_type = UIStyle::LAYOUT_VERTICAL;
  ordinary_style.inline_preedit = false;
  ordinary_style.margin_x = 18;
  ordinary_style.margin_y = 14;
  ordinary_style.spacing = 12;
  ordinary_style.candidate_spacing = 10;
  ordinary_style.border = 2;
  ordinary_style.round_corner = 6;
  ordinary_style.round_corner_ex = 10;
  ordinary_style.border_color = static_cast<int>(0xFF3366AAu);
  ordinary_style.back_color = static_cast<int>(0xFFF2F6FCu);
  ordinary_style.hilited_candidate_back_color = static_cast<int>(0xFFDDEEFFu);
  ordinary_style.label_text_format = L"[%s]";

  const Context miku_ctx = MakeMikuSogouContext();
  const Status status = MakeSampleStatus();

  // 1. Pure-color baseline BEFORE applying Miku skin
  PreviewRenderer renderer;
  PreviewRequest ord_req;
  ord_req.style = ordinary_style;
  ord_req.skin = nullptr;
  ord_req.context = miku_ctx;
  ord_req.status = status;
  ord_req.dpi = 96;
  ord_req.include_png = true;
  ord_req.include_pixels = true;
  const PreviewResult pure_before = renderer.Render(ord_req);
  BOOST_TEST(pure_before.ok && !pure_before.skin_applied);

  // 2. Natural-size Miku render at 96 DPI (t = 0, 90, 1260, 1350 ms)
  PreviewRequest nat_req;
  nat_req.style = ordinary_style;
  nat_req.skin = std::make_shared<const SkinStyle>(miku_natural);
  nat_req.asset_provider = &provider;
  nat_req.context = miku_ctx;
  nat_req.status = status;
  nat_req.dpi = 96;
  nat_req.include_png = true;
  nat_req.include_pixels = true;
  nat_req.animation_time_ms = 0;

  const PreviewResult nat_f0 = renderer.Render(nat_req);
  BOOST_TEST(nat_f0.ok && nat_f0.skin_applied);
  BOOST_TEST(nat_f0.width >= 352u);
  BOOST_TEST(nat_f0.height >= 164u);
  BOOST_TEST(nat_f0.is_animated);
  BOOST_TEST_EQ(nat_f0.frame_count, 15u);
  BOOST_TEST_EQ(nat_f0.first_delay_ms, 90u);
  BOOST_TEST_EQ(nat_f0.sprite_rects.size(), 1u);
  BOOST_TEST_EQ(nat_f0.sprite_rect.left, static_cast<LONG>(nat_f0.width) - 181);
  BOOST_TEST_EQ(nat_f0.sprite_rect.top, 0);
  BOOST_TEST_EQ(nat_f0.sprite_rect.right, static_cast<LONG>(nat_f0.width));
  BOOST_TEST_EQ(nat_f0.sprite_rect.bottom, 154);

  // Zero candidate/comment/paging overlap with Miku on natural surface
  for (const RECT& cr : nat_f0.candidate_rects) {
    BOOST_TEST(cr.right <= nat_f0.sprite_rect.left);
  }
  BOOST_TEST(nat_f0.nextpage_rect.right <= nat_f0.sprite_rect.left);

  // Transparent sky corners around Rin & MEIKO
  BOOST_TEST_EQ(SamplePixelPbgra(nat_f0, 0, 0).a, 0);
  BOOST_TEST_EQ(SamplePixelPbgra(nat_f0, 100, 0).a, 0);
  BOOST_TEST_EQ(SamplePixelPbgra(nat_f0, 220, 0).a, 0);

  // 3. Controlled 510x165 comparison surface at t = 0, 90, 1260, 1350 ms
  PreviewRequest c510_req = nat_req;
  c510_req.skin = std::make_shared<const SkinStyle>(miku_510);
  c510_req.animation_time_ms = 0;
  const PreviewResult c510_f0 = renderer.Render(c510_req);
  BOOST_TEST(c510_f0.ok && c510_f0.skin_applied);
  BOOST_TEST_EQ(c510_f0.width, 510u);
  BOOST_TEST_EQ(c510_f0.height, 165u);
  BOOST_TEST_EQ(c510_f0.sprite_rect.left, 329);
  BOOST_TEST_EQ(c510_f0.sprite_rect.top, 0);
  BOOST_TEST_EQ(c510_f0.sprite_rect.right, 510);
  BOOST_TEST_EQ(c510_f0.sprite_rect.bottom, 154);

  for (const RECT& cr : c510_f0.candidate_rects) {
    BOOST_TEST(cr.right <= 329);
  }
  BOOST_TEST(c510_f0.prepage_rect.right <= 329);
  BOOST_TEST(c510_f0.nextpage_rect.right <= 329);

  c510_req.animation_time_ms = 90;
  const PreviewResult c510_f1 = renderer.Render(c510_req);
  BOOST_TEST(c510_f1.ok && c510_f1.skin_applied);
  c510_req.animation_time_ms = 1260;
  const PreviewResult c510_f14 = renderer.Render(c510_req);
  BOOST_TEST(c510_f14.ok && c510_f14.skin_applied);
  c510_req.animation_time_ms = 1350;
  c510_req.include_png = false;
  const PreviewResult c510_loop = renderer.Render(c510_req);
  BOOST_TEST(c510_loop.ok);
  BOOST_TEST(c510_f0.pbgra_pixels != c510_f1.pbgra_pixels);
  BOOST_TEST(c510_f0.pbgra_pixels != c510_f14.pbgra_pixels);
  BOOST_TEST(c510_f0.pbgra_pixels == c510_loop.pbgra_pixels);

  // Count opaque frame-0 sprite pixel agreement at [329, 0, 510, 154)
  uint64_t tmp_uid = 1;
  SkinAnimation sp_anim;
  BOOST_TEST(DecodeSkinPng(sprite_bytes, SkinPngLimits{},
                           DeviceResources::Get().wicFactory.Get(), 1, &tmp_uid,
                           &sp_anim));
  BOOST_TEST_EQ(sp_anim.frames.size(), 15u);
  BOOST_TEST_EQ(sp_anim.width, 181u);
  BOOST_TEST_EQ(sp_anim.height, 154u);
  const auto& sp_f0 = *sp_anim.frames[0];
  int opaque_sprite_total = 0;
  int opaque_sprite_mismatches = 0;
  for (uint32_t y = 0; y < 154; ++y) {
    for (uint32_t x = 0; x < 181; ++x) {
      const size_t off = static_cast<size_t>(y) * sp_f0.stride + x * 4u;
      if (sp_f0.pbgra[off + 3] == 255u) {
        ++opaque_sprite_total;
        const Rgba rendered = SamplePixelPbgra(c510_f0, 329 + x, y);
        if (rendered.b != sp_f0.pbgra[off + 0] ||
            rendered.g != sp_f0.pbgra[off + 1] ||
            rendered.r != sp_f0.pbgra[off + 2] ||
            rendered.a != 255u) {
          ++opaque_sprite_mismatches;
        }
      }
    }
  }
  BOOST_TEST(opaque_sprite_total > 10000);
  BOOST_TEST_EQ(opaque_sprite_mismatches, 0);

  // Measure preedit & candidate ink bounding boxes via background-only diff
  SkinStyle miku_bg_only = miku_510;
  miku_bg_only.revision = 803;
  miku_bg_only.layout.min_width = static_cast<int>(c510_f0.width);
  miku_bg_only.layout.min_height = static_cast<int>(c510_f0.height);
  PreviewRequest bg_only_req = c510_req;
  bg_only_req.skin = std::make_shared<const SkinStyle>(miku_bg_only);
  bg_only_req.animation_time_ms = 0;
  bg_only_req.include_png = false;
  bg_only_req.include_pixels = true;
  bg_only_req.context = Context{};
  bg_only_req.context.preedit.str = L" ";  // non-empty context, blank text
  const PreviewResult c510_bg_only = renderer.Render(bg_only_req);
  BOOST_TEST(c510_bg_only.ok && c510_bg_only.skin_applied);
  BOOST_TEST_EQ(c510_bg_only.width, c510_f0.width);
  BOOST_TEST_EQ(c510_bg_only.height, c510_f0.height);

  const InkBBox preedit_ink =
      MeasureInkDiff(c510_f0, c510_bg_only, 40, 86, 260, 119);
  const InkBBox cand_ink =
      MeasureInkDiff(c510_f0, c510_bg_only, 40, 122, 329, 160);
  BOOST_TEST(preedit_ink.found);
  BOOST_TEST(cand_ink.found);
  BOOST_TEST(preedit_ink.min_x >= 46 && preedit_ink.min_x <= 52);
  BOOST_TEST(preedit_ink.min_y >= 92 && preedit_ink.min_y <= 100);
  BOOST_TEST(preedit_ink.max_y >= 106 && preedit_ink.max_y <= 114);
  BOOST_TEST(cand_ink.min_x >= 44 && cand_ink.min_x <= 50);
  BOOST_TEST(cand_ink.min_y >= 131 && cand_ink.min_y <= 140);
  BOOST_TEST(cand_ink.max_y >= 145 && cand_ink.max_y <= 152);

  // Baked divider at y = 120 preserved outside foreground sprite
  int divider_opaque_px = 0;
  for (int x = 70; x < 200; ++x) {
    const Rgba px = SamplePixelPbgra(c510_f0, x, 120);
    if (px.a == 255 && px.r > 200 && px.g > 180)
      ++divider_opaque_px;
  }
  BOOST_TEST(divider_opaque_px > 100);

  // 4. PreviewRenderer vs live swap-chain WARP rendering: 0 mismatched pixels!
  int live_vs_preview_mismatches = 0;
  {
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"HareTestMikuParityWindow";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP,
        L"HareTestMikuParityWindow", L"", WS_POPUP, -32000, -32000,
        static_cast<int>(c510_f0.width), static_cast<int>(c510_f0.height),
        nullptr, nullptr, wc.hInstance, nullptr);
    BOOST_TEST(hwnd != nullptr);

    UIStyle live_style = ordinary_style;
    auto d2d = std::make_shared<D2D>(live_style);
    d2d->SetExplicitDpi(96.0f, 96.0f);
    d2d->AttachWindow(hwnd);
    BOOST_TEST(d2d->IsReady());
    BOOST_TEST(d2d->OnResize(c510_f0.width, c510_f0.height));

    SkinSource live_source;
    const SkinPrepareResult prep = live_source.Prepare(miku_510, provider);
    BOOST_TEST(prep.ok && prep.frame != nullptr);
    const auto live_frame0 = live_source.AdvanceAnimation(0);
    ApplySkinVisualStyle(live_frame0->style, &live_style);
    d2d->InitDirectWriteResources();

    const CRect input_pos(0, 0, 2, 20);
    the<Layout> layout = CreateWeaselLayout(
        live_style, miku_ctx, status, input_pos, d2d, SkinInsets{}, nullptr,
        live_frame0.get());
    layout->DoLayout();
    const CSize sz = layout->GetContentSize();
    const CRect cr = layout->GetContentRect();
    const SkinGeometry geom = ComputeSkinGeometry(
        {{0, 0, sz.cx, sz.cy}, {cr.left, cr.top, cr.right, cr.bottom}, false},
        BuildSkinFrameGeometryInput(*live_frame0, layout.get()),
        d2d->m_dpiScaleLayout);
    BOOST_TEST(geom.valid);
    BOOST_TEST_EQ(static_cast<uint32_t>(geom.window_width), c510_f0.width);
    BOOST_TEST_EQ(static_cast<uint32_t>(geom.window_height), c510_f0.height);

    WeaselSceneParams scene;
    scene.d2d = d2d.get();
    scene.style = &live_style;
    scene.ctx = &miku_ctx;
    scene.status = &status;
    scene.layout = layout.get();
    scene.skin_frame = live_frame0.get();
    scene.skin_geom = &geom;
    scene.client_translation = geom.translation;
    scene.hide_candidates = false;
    scene.is_reversed = false;

    d2d->dc->BeginDraw();
    DrawWeaselScene(scene);
    BOOST_TEST(SUCCEEDED(d2d->dc->EndDraw()));

    ComPtr<ID3D11Texture2D> backbuffer;
    BOOST_TEST(SUCCEEDED(d2d->surface.As(&backbuffer)));
    D3D11_TEXTURE2D_DESC desc{};
    backbuffer->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    BOOST_TEST(SUCCEEDED(
        d2d->direct3dDevice->CreateTexture2D(&desc, nullptr, &staging)));
    ComPtr<ID3D11DeviceContext> d3d_ctx;
    d2d->direct3dDevice->GetImmediateContext(&d3d_ctx);
    d3d_ctx->CopyResource(staging.Get(), backbuffer.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    BOOST_TEST(
        SUCCEEDED(d3d_ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
    for (uint32_t y = 0; y < c510_f0.height; ++y) {
      const uint8_t* sw_row =
          static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch;
      const uint8_t* off_row = c510_f0.pbgra_pixels.data() + y * c510_f0.stride;
      for (uint32_t x = 0; x < c510_f0.width; ++x) {
        if (std::memcmp(sw_row + x * 4u, off_row + x * 4u, 4u) != 0) {
          ++live_vs_preview_mismatches;
        }
      }
    }
    d3d_ctx->Unmap(staging.Get(), 0);
    d2d->ReleaseWindowResources();
    DestroyWindow(hwnd);
  }
  BOOST_TEST_EQ(live_vs_preview_mismatches, 0);

  // 5. Multi-DPI checks (100%, 125%, 150%, 200%) + short 'x' Sogou match
  PreviewResult dpi_results[4];
  const UINT dpis[4] = {96, 120, 144, 192};
  for (int i = 0; i < 4; ++i) {
    PreviewRequest dreq = nat_req;
    dreq.dpi = dpis[i];
    dreq.include_png = (dpis[i] == 96 || dpis[i] == 144);
    dreq.include_pixels = (dpis[i] == 96 || dpis[i] == 144);
    dpi_results[i] = renderer.Render(dreq);
    BOOST_TEST(dpi_results[i].ok && dpi_results[i].skin_applied);
    for (const RECT& cr : dpi_results[i].candidate_rects) {
      BOOST_TEST(cr.right <= dpi_results[i].sprite_rect.left);
    }
    BOOST_TEST(dpi_results[i].nextpage_rect.right <=
               dpi_results[i].sprite_rect.left);
  }

  // 5b. Real WeaselPanel HWND live-window captures (WM_PAINT -> DXGI SwapChain)
  auto unpremultiply_pbgra = [](uint32_t w, uint32_t h,
                                const std::vector<uint8_t>& pbgra) {
    std::vector<uint8_t> straight(static_cast<size_t>(w) * h * 4u, 0);
    for (size_t i = 0; i + 3 < straight.size(); i += 4) {
      const uint8_t b = pbgra[i + 0];
      const uint8_t g = pbgra[i + 1];
      const uint8_t r = pbgra[i + 2];
      const uint8_t a = pbgra[i + 3];
      if (a == 0) {
        continue;
      } else if (a == 255) {
        straight[i + 0] = b;
        straight[i + 1] = g;
        straight[i + 2] = r;
        straight[i + 3] = 255;
      } else {
        auto unp = [a](uint8_t c) -> uint8_t {
          const uint32_t v =
              (static_cast<uint32_t>(c) * 255u + static_cast<uint32_t>(a) / 2u) /
              static_cast<uint32_t>(a);
          return static_cast<uint8_t>(v > 255u ? 255u : v);
        };
        straight[i + 0] = unp(b);
        straight[i + 1] = unp(g);
        straight[i + 2] = unp(r);
        straight[i + 3] = a;
      }
    }
    return straight;
  };
  auto capture_real_panel = [&](const SkinStyle& sk, UINT dpi, uint32_t* out_w,
                                uint32_t* out_h,
                                std::vector<uint8_t>* out_pbgra) -> bool {
    UI ui;
    ui.style() = ordinary_style;
    ui.style().skin = std::make_shared<const SkinStyle>(sk);
    ui.ctx() = miku_ctx;
    ui.status() = status;

    WeaselPanel panel(ui);
    panel.SetSkinAssetProviderForTest(&provider);
    panel.SetExplicitDpiForTest(dpi);
    if (!panel.Create(nullptr, true))
      return false;
    SetWindowPos(panel.hwnd(), nullptr, -32000, -32000, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    panel.Refresh();
    panel.ShowWindow(SW_SHOWNA);
    RECT crc{};
    GetClientRect(panel.hwnd(), &crc);
    const bool ok = (crc.right > crc.left && crc.bottom > crc.top) &&
                    panel.CaptureLiveWindowSurfaceForTest(out_w, out_h, out_pbgra);
    panel.DestroyWindow();
    return ok;
  };
  auto count_pbgra_diff = [](uint32_t aw, uint32_t ah,
                             const std::vector<uint8_t>& apx, uint32_t bw,
                             uint32_t bh,
                             const std::vector<uint8_t>& bpx) -> int {
    if (aw != bw || ah != bh || apx.size() != bpx.size())
      return -1;
    int diff = 0;
    for (size_t i = 0; i + 3 < apx.size(); i += 4) {
      if (std::memcmp(&apx[i], &bpx[i], 4) != 0)
        ++diff;
    }
    return diff;
  };

  uint32_t live100_w = 0, live100_h = 0;
  std::vector<uint8_t> live100_pbgra;
  BOOST_TEST(capture_real_panel(miku_natural, 96, &live100_w, &live100_h,
                                &live100_pbgra));
  const int live100_diff = count_pbgra_diff(
      live100_w, live100_h, live100_pbgra, dpi_results[0].width,
      dpi_results[0].height, dpi_results[0].pbgra_pixels);
  BOOST_TEST_EQ(live100_diff, 0);

  uint32_t live150_w = 0, live150_h = 0;
  std::vector<uint8_t> live150_pbgra;
  BOOST_TEST(capture_real_panel(miku_natural, 144, &live150_w, &live150_h,
                                &live150_pbgra));
  const int live150_diff = count_pbgra_diff(
      live150_w, live150_h, live150_pbgra, dpi_results[2].width,
      dpi_results[2].height, dpi_results[2].pbgra_pixels);
  BOOST_TEST_EQ(live150_diff, 0);

  uint32_t live510_w = 0, live510_h = 0;
  std::vector<uint8_t> live510_pbgra;
  BOOST_TEST(capture_real_panel(miku_510, 96, &live510_w, &live510_h,
                                &live510_pbgra));
  const int live510_diff = count_pbgra_diff(
      live510_w, live510_h, live510_pbgra, c510_f0.width, c510_f0.height,
      c510_f0.pbgra_pixels);
  BOOST_TEST_EQ(live510_diff, 0);

  const auto live100_png = EncodeTestPng(
      live100_w, live100_h,
      unpremultiply_pbgra(live100_w, live100_h, live100_pbgra));
  const auto live150_png = EncodeTestPng(
      live150_w, live150_h,
      unpremultiply_pbgra(live150_w, live150_h, live150_pbgra));
  const auto live510_straight =
      unpremultiply_pbgra(live510_w, live510_h, live510_pbgra);

  PreviewRequest x_req = nat_req;
  x_req.context = MakeMikuXContext();
  x_req.include_png = true;
  x_req.include_pixels = false;
  const PreviewResult x_match = renderer.Render(x_req);
  BOOST_TEST(x_match.ok && x_match.skin_applied);
  BOOST_TEST(x_match.width >= 352u && x_match.height >= 164u);
  for (const RECT& cr : x_match.candidate_rects) {
    BOOST_TEST(cr.right <= x_match.sprite_rect.left);
  }

  // 6. Pure-color restoration AFTER applying Miku skin -> 0 mismatched pixels!
  const PreviewResult pure_restored = renderer.Render(ord_req);
  BOOST_TEST(pure_restored.ok && !pure_restored.skin_applied);
  BOOST_TEST_EQ(pure_restored.width, pure_before.width);
  BOOST_TEST_EQ(pure_restored.height, pure_before.height);
  int pure_mismatches = 0;
  for (size_t i = 0; i < pure_before.pbgra_pixels.size(); i += 4) {
    if (std::memcmp(&pure_before.pbgra_pixels[i],
                    &pure_restored.pbgra_pixels[i], 4) != 0) {
      ++pure_mismatches;
    }
  }
  BOOST_TEST_EQ(pure_mismatches, 0);

  // 7. Save visual acceptance artifacts when real Miku fixture is present
  if (has_real_miku) {
    BOOST_TEST(WriteFileBytes(accept_dir / L"miku-frame-00.png", c510_f0.png_bytes));
    BOOST_TEST(WriteFileBytes(accept_dir / L"miku-frame-01.png", c510_f1.png_bytes));
    BOOST_TEST(WriteFileBytes(accept_dir / L"miku-frame-14.png", c510_f14.png_bytes));
    BOOST_TEST(WriteFileBytes(accept_dir / L"miku-live-100.png", live100_png));
    BOOST_TEST(WriteFileBytes(accept_dir / L"miku-live-150.png", live150_png));
    BOOST_TEST(WriteFileBytes(accept_dir / L"miku-x-sogou-match.png", x_match.png_bytes));
    BOOST_TEST(WriteFileBytes(accept_dir / L"pure-color-before.png", pure_before.png_bytes));
    BOOST_TEST(WriteFileBytes(accept_dir / L"pure-color-restored.png", pure_restored.png_bytes));

    // True 3-panel side-by-side comparison PNG:
    //   [1] lossless Sogou comp_462086.png reference
    //   [2] WARP PreviewRenderer 510x165 render
    //   [3] real WeaselPanel HWND live window 510x165 capture
    if (has_ref_comp && live510_w > 0 && live510_h > 0) {
      uint32_t rw = 0, rh = 0, hw = 0, hh = 0;
      std::vector<uint8_t> ref_bgra, h510_bgra;
      if (DecodePngStraightBgra(ref_comp_bytes, &rw, &rh, &ref_bgra) &&
          DecodePngStraightBgra(c510_f0.png_bytes, &hw, &hh, &h510_bgra)) {
        const uint32_t pad = 16;
        const uint32_t cw = pad + rw + pad + hw + pad + live510_w + pad;
        const uint32_t ch = pad + (std::max)({rh, hh, live510_h}) + pad;
        std::vector<uint8_t> canvas(static_cast<size_t>(cw) * ch * 4u);
        for (uint32_t y = 0; y < ch; ++y) {
          for (uint32_t x = 0; x < cw; ++x) {
            const bool dark = (((x / 8u) + (y / 8u)) & 1u) != 0u;
            const uint8_t v = dark ? 232 : 248;
            const size_t off = (static_cast<size_t>(y) * cw + x) * 4u;
            canvas[off + 0] = v;
            canvas[off + 1] = v;
            canvas[off + 2] = v;
            canvas[off + 3] = 255;
          }
        }
        BlitOverCheckerboard(&canvas, cw, pad, pad, rw, rh, ref_bgra);
        BlitOverCheckerboard(&canvas, cw, pad + rw + pad, pad, hw, hh, h510_bgra);
        BlitOverCheckerboard(&canvas, cw, pad + rw + pad + hw + pad, pad,
                             live510_w, live510_h, live510_straight);
        const auto comp_png = EncodeTestPng(cw, ch, canvas);
        BOOST_TEST(WriteFileBytes(accept_dir / L"miku-reference-comparison.png", comp_png));
      }
    }

    auto rect_json = [](const RECT& r) {
      std::ostringstream os;
      os << "[" << r.left << ", " << r.top << ", " << r.right << ", "
         << r.bottom << "]";
      return os.str();
    };
    std::ostringstream gj;
    gj << "{\n"
       << "  \"fixture\": \"miku\",\n"
       << "  \"dpi\": 96,\n"
       << "  \"live_capture_source\": \"WeaselPanel_HWND_WM_PAINT_DXGI_SwapChain\",\n"
       << "  \"reference_comparison_layout\": \"3-panel-side-by-side: Sogou comp_462086.png | WARP PreviewRenderer | WeaselPanel live window\",\n"
       << "  \"font_face\": \"Arial:0000:007f,幼圆\",\n"
       << "  \"font_point\": 12,\n"
       << "  \"natural_size\": [" << nat_f0.width << ", " << nat_f0.height << "],\n"
       << "  \"natural_sprite_rect\": " << rect_json(nat_f0.sprite_rect) << ",\n"
       << "  \"controlled_size\": [" << c510_f0.width << ", " << c510_f0.height << "],\n"
       << "  \"controlled_sprite_rect\": " << rect_json(c510_f0.sprite_rect) << ",\n"
       << "  \"live_100_size\": [" << live100_w << ", " << live100_h << "],\n"
       << "  \"live_150_size\": [" << live150_w << ", " << live150_h << "],\n"
       << "  \"live_100_vs_warp_mismatched_pixels\": " << live100_diff << ",\n"
       << "  \"live_150_vs_warp_mismatched_pixels\": " << live150_diff << ",\n"
       << "  \"live_510_vs_warp_mismatched_pixels\": " << live510_diff << ",\n"
       << "  \"opaque_sprite_pixels\": " << opaque_sprite_total << ",\n"
       << "  \"opaque_sprite_mismatches\": " << opaque_sprite_mismatches << ",\n"
       << "  \"preedit_rect\": " << rect_json(c510_f0.preedit_rect) << ",\n"
       << "  \"preedit_ink_bbox\": [" << preedit_ink.min_x << ", "
       << preedit_ink.min_y << ", " << preedit_ink.max_x << ", "
       << preedit_ink.max_y << "],\n"
       << "  \"candidate_ink_bbox\": [" << cand_ink.min_x << ", "
       << cand_ink.min_y << ", " << cand_ink.max_x << ", "
       << cand_ink.max_y << "],\n"
       << "  \"prepage_rect\": " << rect_json(c510_f0.prepage_rect) << ",\n"
       << "  \"nextpage_rect\": " << rect_json(c510_f0.nextpage_rect) << ",\n"
       << "  \"divider_y120_opaque_pixels\": " << divider_opaque_px << ",\n"
       << "  \"sky_corner_alpha\": "
       << static_cast<int>(SamplePixelPbgra(c510_f0, 0, 0).a) << ",\n"
       << "  \"preview_vs_live_mismatched_pixels\": "
       << live_vs_preview_mismatches << ",\n"
       << "  \"pure_color_restoration_mismatched_pixels\": "
       << pure_mismatches << ",\n"
       << "  \"dpi_sizes\": {\n"
       << "    \"100\": [" << dpi_results[0].width << ", " << dpi_results[0].height << "],\n"
       << "    \"125\": [" << dpi_results[1].width << ", " << dpi_results[1].height << "],\n"
       << "    \"150\": [" << dpi_results[2].width << ", " << dpi_results[2].height << "],\n"
       << "    \"200\": [" << dpi_results[3].width << ", " << dpi_results[3].height << "]\n"
       << "  }\n"
       << "}\n";
    BOOST_TEST(WriteTextFile(accept_dir / L"miku-geometry.json", gj.str()));

    std::ostringstream aj;
    aj << "{\n"
       << "  \"frame_count\": " << sp_anim.frames.size() << ",\n"
       << "  \"width\": " << sp_anim.width << ",\n"
       << "  \"height\": " << sp_anim.height << ",\n"
       << "  \"num_plays\": " << sp_anim.num_plays << ",\n"
       << "  \"cycle_duration_ms\": " << sp_anim.cycle_duration_ms << ",\n"
       << "  \"first_delay_ms\": "
       << (sp_anim.frame_delays_ms.empty() ? 0 : sp_anim.frame_delays_ms[0])
       << ",\n"
       << "  \"retained_memory_bytes\": " << sp_anim.retained_memory_bytes << ",\n"
       << "  \"samples\": {\n"
       << "    \"0ms\": " << sp_anim.FrameAt(0).frame_index << ",\n"
       << "    \"89ms\": " << sp_anim.FrameAt(89).frame_index << ",\n"
       << "    \"90ms\": " << sp_anim.FrameAt(90).frame_index << ",\n"
       << "    \"1260ms\": " << sp_anim.FrameAt(1260).frame_index << ",\n"
       << "    \"1349ms\": " << sp_anim.FrameAt(1349).frame_index << ",\n"
       << "    \"1350ms\": " << sp_anim.FrameAt(1350).frame_index << "\n"
       << "  }\n"
       << "}\n";
    BOOST_TEST(WriteTextFile(accept_dir / L"miku-animation.json", aj.str()));

    std::cout << "TestSkinRender: real Miku visual parity passed | nat="
              << nat_f0.width << "x" << nat_f0.height
              << " | 510x165 opaque_sprite=" << opaque_sprite_total
              << " (mismatches=" << opaque_sprite_mismatches << ")"
              << " | preedit_ink=[" << preedit_ink.min_x << "," << preedit_ink.min_y
              << ".." << preedit_ink.max_x << "," << preedit_ink.max_y << "]"
              << " | cand_ink=[" << cand_ink.min_x << "," << cand_ink.min_y
              << ".." << cand_ink.max_x << "," << cand_ink.max_y << "]"
              << " | live_diff=" << live_vs_preview_mismatches
              << " | pure_restore_diff=" << pure_mismatches << "\n";
  }
}

// ---------------------------------------------------------------------------
// 9. Nine-Slice Tile Mode (1-px strips, partial final tiles, excessive repeat,
//    fractional DPI), Explicit Separator, V1, Split H2, Wrapped & Missing Preedit,
//    and 4-Sprite Source-Order Rendering
// ---------------------------------------------------------------------------
void TestTileNineSliceSeparatorH2AndMultiSprite() {
  // 9A. 9-slice tile mode: corners fixed, center column/row repeat cleanly
  // Build a 14x14 image: slice=[4,4,4,4], center 6x6 has alternating 3px red /
  // 3px blue vertical stripes so tiling vs stretching is unmistakable!
  {
    constexpr uint32_t W = 14, H = 14;
    std::vector<uint8_t> bgra(W * H * 4u, 255);
    for (uint32_t y = 0; y < H; ++y) {
      for (uint32_t x = 0; x < W; ++x) {
        const size_t off = (y * W + x) * 4u;
        Rgba c{255, 255, 255, 255};
        const bool in_cx = (x >= 4 && x < 10);
        const bool in_cy = (y >= 4 && y < 10);
        if (!in_cx && !in_cy) {
          c = {20, 200, 20, 255};  // green corners
        } else if (in_cx && !in_cy) {
          c = (((x - 4) < 3) ? Rgba{220, 20, 20, 255} : Rgba{20, 20, 220, 255});
        } else if (!in_cx && in_cy) {
          c = (((y - 4) < 3) ? Rgba{220, 200, 20, 255} : Rgba{180, 20, 200, 255});
        } else {
          c = (((x - 4) < 3) ? Rgba{240, 230, 220, 255} : Rgba{200, 210, 240, 255});
        }
        bgra[off + 0] = c.b;
        bgra[off + 1] = c.g;
        bgra[off + 2] = c.r;
        bgra[off + 3] = c.a;
      }
    }
    const auto tile_png = EncodeTestPng(W, H, bgra);

    // Also build a 1-px center strip PNG (9x9, slice=[4,4,4,4], center 1x1 cyan)
    // to exercise excessive repeat (>256 tiles -> isolated patch brush path!).
    std::vector<uint8_t> strip1_bgra(9u * 9u * 4u, 255);
    for (uint32_t y = 0; y < 9; ++y) {
      for (uint32_t x = 0; x < 9; ++x) {
        const size_t off = (y * 9u + x) * 4u;
        Rgba c = (x == 4 && y == 4) ? Rgba{0, 210, 230, 255}
                                    : Rgba{40, 40, 40, 255};
        strip1_bgra[off + 0] = c.b;
        strip1_bgra[off + 1] = c.g;
        strip1_bgra[off + 2] = c.r;
        strip1_bgra[off + 3] = c.a;
      }
    }
    const auto strip1_png = EncodeTestPng(9, 9, strip1_bgra);

    MemorySkinAssetProvider prov;
    prov.PutAsset(SkinRootKind::User, "tile-test", L"tile.png", tile_png);
    prov.PutAsset(SkinRootKind::User, "tile-test", L"strip1.png", strip1_png);

    SkinStyle sk;
    sk.version = 1;
    sk.root = SkinRootKind::User;
    sk.skin_id = "tile-test";
    sk.variant = SkinVariant::Light;
    sk.revision = 901;
    sk.has_background = true;
    sk.background.asset = {SkinRootKind::User, "tile-test", L"tile.png", 0, 0, 0, 91};
    sk.background.mode = SkinBgMode::NineSlice;
    sk.background.repeat_x = SkinBgRepeat::Tile;
    sk.background.repeat_y = SkinBgRepeat::Tile;
    sk.background.slice = {4, 4, 4, 4};
    sk.background.padding = {8, 8, 8, 8};

    PreviewRenderer renderer;
    for (UINT dpi : {96u, 120u, 144u}) {
      PreviewRequest req;
      req.style = MakeBaseUIStyle();
      req.skin = std::make_shared<const SkinStyle>(sk);
      req.asset_provider = &prov;
      req.context = MakeSampleContext();
      req.status = MakeSampleStatus();
      req.dpi = dpi;
      req.include_png = false;
      req.include_pixels = true;
      const PreviewResult res = renderer.Render(req);
      BOOST_TEST(res.ok && res.skin_applied);
      // Corner stays green at top-left and bottom-right
      BOOST_TEST(NearColor(
          SamplePixelPbgra(res, res.padded_body_rect.left + 1,
                           res.padded_body_rect.top + 1),
          {20, 200, 20, 255}, 8));
      BOOST_TEST(NearColor(
          SamplePixelPbgra(res, res.padded_body_rect.right - 2,
                           res.padded_body_rect.bottom - 2),
          {20, 200, 20, 255}, 8));
      // At 96 DPI, top edge repeats 3px red + 3px blue every 6px!
      if (dpi == 96u) {
        const int x_base = res.padded_body_rect.left + 4;
        const int y_top = res.padded_body_rect.top + 1;
        BOOST_TEST(NearColor(SamplePixelPbgra(res, x_base + 1, y_top),
                             {220, 20, 20, 255}, 8));
        BOOST_TEST(NearColor(SamplePixelPbgra(res, x_base + 4, y_top),
                             {20, 20, 220, 255}, 8));
        BOOST_TEST(NearColor(SamplePixelPbgra(res, x_base + 7, y_top),
                             {220, 20, 20, 255}, 8));
        BOOST_TEST(NearColor(SamplePixelPbgra(res, x_base + 10, y_top),
                             {20, 20, 220, 255}, 8));
      }
    }

    // Excessive repeat (1x1 center tiled over >256 px^2 -> isolated patch brush)
    SkinStyle sk1 = sk;
    sk1.revision = 902;
    sk1.background.asset = {SkinRootKind::User, "tile-test", L"strip1.png", 0, 0, 0, 92};
    sk1.color_mask = 1u << 0;  // back_color = transparent
    sk1.colors[0] = 0;
    PreviewRequest req1;
    req1.style = MakeBaseUIStyle();
    req1.skin = std::make_shared<const SkinStyle>(sk1);
    req1.asset_provider = &prov;
    req1.context = MakeSampleContext();
    req1.status = MakeSampleStatus();
    req1.dpi = 96;
    req1.include_png = false;
    req1.include_pixels = true;
    const PreviewResult res1 = renderer.Render(req1);
    BOOST_TEST(res1.ok && res1.skin_applied);
    // Center interior pixel must be pure cyan (0, 210, 230), never wrapped dark border!
    BOOST_TEST(NearColor(
        SamplePixelPbgra(res1, res1.padded_body_rect.left + 6,
                         res1.padded_body_rect.top + 6),
        {0, 210, 230, 255}, 10));
  }

  // 9B. Explicit separator + missing preedit + wrapped candidates + V1 + H2
  {
    MemorySkinAssetProvider prov;
    prov.PutAsset(SkinRootKind::User, "row-modes", L"bg.png",
                  MakeSolidPng(200, 100, {250, 250, 250, 255}));
    prov.PutAsset(SkinRootKind::User, "row-modes", L"pbg.png",
                  MakeSolidPng(120, 40, {235, 245, 255, 255}));

    // Explicit magenta separator line in inter-row gap
    SkinStyle sep_sk;
    sep_sk.version = 1;
    sep_sk.root = SkinRootKind::User;
    sep_sk.skin_id = "row-modes";
    sep_sk.variant = SkinVariant::Light;
    sep_sk.revision = 910;
    sep_sk.has_background = true;
    sep_sk.background.asset = {SkinRootKind::User, "row-modes", L"bg.png", 0, 0, 0, 910};
    sep_sk.background.mode = SkinBgMode::NineSlice;
    sep_sk.background.slice = {10, 10, 10, 10};
    sep_sk.layout.mask = kSkinLayoutInlinePreedit | kSkinLayoutHorizontal |
                         kSkinLayoutSpacing | kSkinLayoutCandidateSpacing |
                         kSkinLayoutSeparatorColor | kSkinLayoutSeparatorLeft |
                         kSkinLayoutSeparatorRight | kSkinLayoutFontFace |
                         kSkinLayoutFontPoint | kSkinLayoutLabelFormat;
    sep_sk.layout.inline_preedit = false;
    sep_sk.layout.horizontal = true;
    sep_sk.layout.spacing = 16;
    sep_sk.layout.candidate_spacing = 12;
    sep_sk.layout.separator_color = 0xFFFF00FFu;  // ABGR magenta (R=255, G=0, B=255)
    sep_sk.layout.separator_left = 20;
    sep_sk.layout.separator_right = 20;
    sep_sk.layout.font_face = L"Segoe UI";
    sep_sk.layout.font_point = 12;
    sep_sk.layout.label_format = L"%s.";
    sep_sk.layout.rows.present = true;
    sep_sk.layout.rows.preedit_margins = {16, 12, 16, 0};
    sep_sk.layout.rows.candidate_margins = {16, 16, 16, 12};
    sep_sk.layout.rows.font_size_px = 16;

    PreviewRenderer renderer;
    PreviewRequest req;
    req.style = MakeBaseUIStyle();
    req.skin = std::make_shared<const SkinStyle>(sep_sk);
    req.asset_provider = &prov;
    req.context = MakeSampleContext();
    req.status = MakeSampleStatus();
    req.dpi = 96;
    req.include_png = false;
    req.include_pixels = true;
    const PreviewResult sep_res = renderer.Render(req);
    BOOST_TEST(sep_res.ok && sep_res.skin_applied);
    // Separator sits at y = (12 + 16) + 16/2 = 36, x in [20, width - 20)
    BOOST_TEST(NearColor(SamplePixelPbgra(sep_res, 50, 36), {255, 0, 255, 255}, 5));
    // Left inset area (x=5) has no separator
    BOOST_TEST(NearColor(SamplePixelPbgra(sep_res, 5, 36), {250, 250, 250, 255}, 5));

    // Missing preedit still reserves preedit row so candidates stay at y = 44!
    PreviewRequest no_pre_req = req;
    no_pre_req.context.preedit.str.clear();
    const PreviewResult no_pre_res = renderer.Render(no_pre_req);
    BOOST_TEST(no_pre_res.ok && no_pre_res.skin_applied);
    BOOST_TEST(!no_pre_res.candidate_rects.empty());
    BOOST_TEST_EQ(no_pre_res.candidate_rects[0].top, 44);

    // Wrapped candidates when max_width is narrow
    PreviewRequest wrap_req = req;
    wrap_req.style.max_width = 160;
    const PreviewResult wrap_res = renderer.Render(wrap_req);
    BOOST_TEST(wrap_res.ok && wrap_res.skin_applied);
    BOOST_TEST(wrap_res.candidate_rects.size() >= 3u);
    BOOST_TEST(wrap_res.candidate_rects.back().top > wrap_res.candidate_rects[0].top);

    // Vertical V1 layout
    SkinStyle v1_sk = sep_sk;
    v1_sk.revision = 911;
    v1_sk.layout.horizontal = false;
    PreviewRequest v1_req = req;
    v1_req.skin = std::make_shared<const SkinStyle>(v1_sk);
    const PreviewResult v1_res = renderer.Render(v1_req);
    BOOST_TEST(v1_res.ok && v1_res.skin_applied);
    BOOST_TEST(v1_res.candidate_rects.size() >= 3u);
    BOOST_TEST(v1_res.candidate_rects[1].top > v1_res.candidate_rects[0].bottom);

    // Split H2 layout (independent preedit & candidate bodies; empty preedit omitted!)
    SkinStyle h2_sk = sep_sk;
    h2_sk.revision = 912;
    h2_sk.has_preedit_background = true;
    h2_sk.preedit_background.asset = {SkinRootKind::User, "row-modes", L"pbg.png", 0, 0, 0, 912};
    h2_sk.preedit_background.mode = SkinBgMode::NineSlice;
    h2_sk.preedit_background.slice = {8, 8, 8, 8};
    h2_sk.layout.spacing = 8;
    h2_sk.layout.mask &= ~kSkinLayoutSeparatorColor;
    PreviewRequest h2_req = req;
    h2_req.skin = std::make_shared<const SkinStyle>(h2_sk);
    const PreviewResult h2_both = renderer.Render(h2_req);
    BOOST_TEST(h2_both.ok && h2_both.skin_applied);
    BOOST_TEST(h2_both.preedit_body_rect.bottom > h2_both.preedit_body_rect.top);
    BOOST_TEST(h2_both.padded_body_rect.top >= h2_both.preedit_body_rect.bottom + 8);
    // Preedit panel background pixel is bluish (235, 245, 255)
    BOOST_TEST(NearColor(SamplePixelPbgra(h2_both, 2, 2), {235, 245, 255, 255}, 5));
    // Candidate panel background pixel is near-white (250, 250, 250)
    BOOST_TEST(NearColor(
        SamplePixelPbgra(h2_both, 2, h2_both.padded_body_rect.top + 2),
        {250, 250, 250, 255}, 5));

    // Empty preedit in H2 omits preedit panel completely!
    PreviewRequest h2_empty_pre = h2_req;
    h2_empty_pre.context.preedit.str.clear();
    const PreviewResult h2_cand_only = renderer.Render(h2_empty_pre);
    BOOST_TEST(h2_cand_only.ok && h2_cand_only.skin_applied);
    BOOST_TEST_EQ(h2_cand_only.preedit_body_rect.right - h2_cand_only.preedit_body_rect.left, 0);
    BOOST_TEST_EQ(h2_cand_only.padded_body_rect.top, 0);
  }

  // 9C. Multi-sprite (4 sprites) source-order rendering test
  {
    MemorySkinAssetProvider prov;
    prov.PutAsset(SkinRootKind::User, "multi4", L"bg.png",
                  MakeSolidPng(120, 80, {240, 240, 240, 255}));
    prov.PutAsset(SkinRootKind::User, "multi4", L"s0.png",
                  MakeSolidPng(40, 40, {200, 10, 10, 255}));
    prov.PutAsset(SkinRootKind::User, "multi4", L"s1.png",
                  MakeSolidPng(30, 30, {10, 200, 10, 255}));
    prov.PutAsset(SkinRootKind::User, "multi4", L"s2.png",
                  MakeSolidPng(40, 40, {10, 10, 220, 255}));
    prov.PutAsset(SkinRootKind::User, "multi4", L"s3.png",
                  MakeSolidPng(20, 20, {230, 210, 10, 255}));

    SkinStyle sk;
    sk.version = 1;
    sk.root = SkinRootKind::User;
    sk.skin_id = "multi4";
    sk.variant = SkinVariant::Light;
    sk.revision = 920;
    sk.has_background = true;
    sk.background.asset = {SkinRootKind::User, "multi4", L"bg.png", 0, 0, 0, 920};

    auto make_sp = [&](const wchar_t* file, uint64_t rev, SkinAnchor anc,
                       SkinAnchor piv, SkinSpriteZOrder z) {
      SkinSprite sp;
      sp.asset = {SkinRootKind::User, "multi4", file, 0, 0, 0, rev};
      sp.anchor = anc;
      sp.pivot = piv;
      sp.z_order = z;
      return sp;
    };
    // s0 (red, BehindText) then s1 (green, BehindText) overlapping at TopLeft -> s1 wins over s0
    // s2 (blue, Foreground) then s3 (yellow, Foreground) overlapping at BottomRight -> s3 wins over s2
    sk.sprites.push_back(make_sp(L"s0.png", 921, SkinAnchor::TopLeft, SkinAnchor::TopLeft, SkinSpriteZOrder::BehindText));
    sk.sprites.push_back(make_sp(L"s1.png", 922, SkinAnchor::TopLeft, SkinAnchor::TopLeft, SkinSpriteZOrder::BehindText));
    sk.sprites.push_back(make_sp(L"s2.png", 923, SkinAnchor::BottomRight, SkinAnchor::BottomRight, SkinSpriteZOrder::Foreground));
    sk.sprites.push_back(make_sp(L"s3.png", 924, SkinAnchor::BottomRight, SkinAnchor::BottomRight, SkinSpriteZOrder::Foreground));

    PreviewRenderer renderer;
    PreviewRequest req;
    req.style = MakeBaseUIStyle();
    req.skin = std::make_shared<const SkinStyle>(sk);
    req.asset_provider = &prov;
    req.context = MakeSampleContext();
    req.status = MakeSampleStatus();
    req.dpi = 96;
    req.include_png = false;
    req.include_pixels = true;
    const PreviewResult res = renderer.Render(req);
    BOOST_TEST(res.ok && res.skin_applied);
    BOOST_TEST_EQ(res.sprite_rects.size(), 4u);

    // Top-left (2,2): s1 (green) overlaps s0 (red)
    BOOST_TEST(NearColor(SamplePixelPbgra(res, res.padded_body_rect.left + 2,
                                          res.padded_body_rect.top + 2),
                         {10, 200, 10, 255}, 5));
    // Top-left (34,34) outside s1 (30x30) but inside s0 (40x40): s0 (red) visible
    BOOST_TEST(NearColor(SamplePixelPbgra(res, res.padded_body_rect.left + 34,
                                          res.padded_body_rect.top + 2),
                         {200, 10, 10, 255}, 5));
    // Bottom-right corner: s3 (yellow) overlaps s2 (blue)
    BOOST_TEST(NearColor(SamplePixelPbgra(res, res.padded_body_rect.right - 2,
                                          res.padded_body_rect.bottom - 2),
                         {230, 210, 10, 255}, 5));
    // Inside s2 (40x40) outside s3 (20x20): s2 (blue) visible
    BOOST_TEST(NearColor(SamplePixelPbgra(res, res.padded_body_rect.right - 30,
                                          res.padded_body_rect.bottom - 2),
                         {10, 10, 220, 255}, 5));
  }
}

// ---------------------------------------------------------------------------
// 10. WeaselPanel APNG Animation Timer Lifecycle + 10,000-Frame APNG Stability
// ---------------------------------------------------------------------------
void TestAnimationTimerLifecycleAnd10kApngStability() {
  const std::vector<Rgba> inf_colors = {
      {220, 40, 40, 255},  {40, 220, 40, 255},  {40, 40, 220, 255},
      {220, 220, 40, 255}, {220, 40, 220, 255}, {40, 220, 220, 255},
  };
  const auto apng_inf = MakeSyntheticApng(64, 64, inf_colors, 9, 100, 0);
  const auto apng_fin = MakeSyntheticApng(
      64, 64, {{200, 20, 20, 255}, {20, 200, 20, 255}}, 5, 100, 1);
  const auto static_bg = MakeSolidPng(120, 80, {245, 245, 245, 255});

  MemorySkinAssetProvider prov;
  prov.PutAsset(SkinRootKind::User, "anim-test", L"bg.png", static_bg);
  prov.PutAsset(SkinRootKind::User, "anim-test", L"sp_inf.png", apng_inf);
  prov.PutAsset(SkinRootKind::User, "anim-test", L"sp_fin.png", apng_fin);

  SkinStyle sk_inf;
  sk_inf.version = 1;
  sk_inf.root = SkinRootKind::User;
  sk_inf.skin_id = "anim-test";
  sk_inf.variant = SkinVariant::Light;
  sk_inf.revision = 1001;
  sk_inf.has_background = true;
  sk_inf.background.asset = {SkinRootKind::User, "anim-test", L"bg.png", 0, 0, 0, 1001};
  SkinSprite sp;
  sp.asset = {SkinRootKind::User, "anim-test", L"sp_inf.png", 0, 0, 0, 1002};
  sp.anchor = SkinAnchor::TopRight;
  sp.pivot = SkinAnchor::TopRight;
  sp.z_order = SkinSpriteZOrder::Foreground;
  sk_inf.sprites.push_back(sp);

  // 10A. Real WeaselPanel timer lifecycle
  {
    UI ui;
    ui.style() = MakeBaseUIStyle();
    ui.style().skin = std::make_shared<const SkinStyle>(sk_inf);
    ui.ctx() = MakeSampleContext();
    ui.status() = MakeSampleStatus();

    WeaselPanel panel(ui);
    panel.SetSkinAssetProviderForTest(&prov);
    BOOST_TEST(panel.Create(nullptr, true));
    // Position offscreen before showing so no window flashes on screen.
    SetWindowPos(panel.hwnd(), nullptr, -32000, -32000, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

    // Hidden panel: 0 active animation timer!
    panel.Refresh();
    BOOST_TEST(!panel.IsSkinAnimationTimerActive());
    BOOST_TEST_EQ(panel.SkinAnimationTickCount(), 0u);

    // Show panel: arms single timer at frame 0!
    panel.ShowWindow(SW_SHOWNA);
    BOOST_TEST(panel.IsSkinAnimationTimerActive());
    BOOST_TEST(panel.ActiveSkinFrameForTest() != nullptr);
    const uint64_t f0_uid = panel.ActiveSkinFrameForTest()->sprites[0]->unique_id;

    // Repeated Refresh() on unchanged skin preserves animation epoch & single timer
    panel.Refresh();
    panel.Refresh();
    BOOST_TEST(panel.IsSkinAnimationTimerActive());
    BOOST_TEST_EQ(panel.ActiveSkinFrameForTest()->sprites[0]->unique_id, f0_uid);

    // Late timer (+200 ms -> skips frame 1 [90..180), lands directly on frame 2!)
    const uint64_t t_now = ::GetTickCount64();
    panel.AdvanceSkinAnimationForTest(t_now + 200);
    BOOST_TEST(panel.IsSkinAnimationTimerActive());
    const uint64_t f2_uid = panel.ActiveSkinFrameForTest()->sprites[0]->unique_id;
    BOOST_TEST(f2_uid != f0_uid);

    // Device loss preserves current frame without resetting playback!
    DeviceResources::Get().Reset();
    BOOST_TEST_EQ(panel.ActiveSkinFrameForTest()->sprites[0]->unique_id, f2_uid);

    // Hide stops timer immediately!
    panel.ShowWindow(SW_HIDE);
    BOOST_TEST(!panel.IsSkinAnimationTimerActive());
    const uint64_t ticks_while_hidden = panel.SkinAnimationTickCount();
    // Stale WM_TIMER arriving after hide does nothing
    panel.AdvanceSkinAnimationForTest(t_now + 500);
    BOOST_TEST_EQ(panel.SkinAnimationTickCount(), ticks_while_hidden);
    BOOST_TEST(!panel.IsSkinAnimationTimerActive());

    // Reopen after hide restarts from frame 0!
    panel.ShowWindow(SW_SHOWNA);
    BOOST_TEST(panel.IsSkinAnimationTimerActive());
    BOOST_TEST_EQ(panel.ActiveSkinFrameForTest()->sprites[0]->unique_id, f0_uid);

    // Finite animation stops timer after completion
    SkinStyle sk_fin = sk_inf;
    sk_fin.revision = 1003;
    sk_fin.sprites[0].asset = {SkinRootKind::User, "anim-test", L"sp_fin.png", 0, 0, 0, 1003};
    ui.style().skin = std::make_shared<const SkinStyle>(sk_fin);
    panel.Refresh();
    BOOST_TEST(panel.IsSkinAnimationTimerActive());
    panel.AdvanceSkinAnimationForTest(::GetTickCount64() + 500);
    BOOST_TEST(!panel.IsSkinAnimationTimerActive());

    // Static skin replacement keeps 0 timers
    SkinStyle sk_static = sk_inf;
    sk_static.revision = 1004;
    sk_static.sprites.clear();
    ui.style().skin = std::make_shared<const SkinStyle>(sk_static);
    panel.Refresh();
    BOOST_TEST(!panel.IsSkinAnimationTimerActive());

    panel.DestroyWindow();
    BOOST_TEST(!panel.IsSkinAnimationTimerActive());
  }

  // 10B. 10,000-Frame APNG Steady-State Stability Test (20-frame APNG > 16 GPU slots!)
  {
    std::vector<Rgba> cols20;
    for (int i = 0; i < 20; ++i) {
      cols20.push_back({static_cast<uint8_t>(20 + i * 11),
                        static_cast<uint8_t>(240 - i * 10),
                        static_cast<uint8_t>(50 + (i * 17) % 180), 255});
    }
    const auto apng20 = MakeSyntheticApng(96, 96, cols20, 5, 100, 0);
    prov.PutAsset(SkinRootKind::User, "anim-test", L"sp20.png", apng20);

    SkinStyle sk20 = sk_inf;
    sk20.revision = 1010;
    sk20.sprites[0].asset = {SkinRootKind::User, "anim-test", L"sp20.png", 0, 0, 0, 1010};

    PreviewRenderer renderer;
    PreviewRequest req;
    req.style = MakeBaseUIStyle();
    req.skin = std::make_shared<const SkinStyle>(sk20);
    req.asset_provider = &prov;
    req.context = MakeSampleContext();
    req.status = MakeSampleStatus();
    req.dpi = 96;
    req.include_png = false;
    req.include_pixels = false;

    // Warm-up 1 full cycle (20 frames)
    for (int f = 0; f < 20; ++f) {
      req.animation_time_ms = static_cast<uint64_t>(f) * 50u;
      const PreviewResult wr = renderer.Render(req);
      BOOST_TEST(wr.ok && wr.skin_applied && wr.is_animated);
      BOOST_TEST_EQ(wr.frame_count, 20u);
    }

    renderer.ResetCounters();
    const HANDLE proc = GetCurrentProcess();
    const DWORD gdi_before = GetGuiResources(proc, GR_GDIOBJECTS);
    const DWORD user_before = GetGuiResources(proc, GR_USEROBJECTS);

    const int kApngFrames = SustainedFrameCount();
    for (int i = 0; i < kApngFrames; ++i) {
      req.animation_time_ms = static_cast<uint64_t>(i) * 50u;
      const PreviewResult r = renderer.Render(req);
      BOOST_TEST(r.ok && r.skin_applied);
      BOOST_TEST(renderer.CachedBitmapCount() <= 16u);
      BOOST_TEST(renderer.CachedBitmapBytes() <= 32ULL * 1024 * 1024);
    }

    const DWORD gdi_after = GetGuiResources(proc, GR_GDIOBJECTS);
    const DWORD user_after = GetGuiResources(proc, GR_USEROBJECTS);
    // Zero repeated file opens or WIC decodes across all 10,000 frames!
    BOOST_TEST_EQ(renderer.SourceCounters().asset_opens, 0u);
    BOOST_TEST_EQ(renderer.SourceCounters().wic_decodes, 0u);
    BOOST_TEST(gdi_after <= gdi_before + 32u);
    BOOST_TEST(user_after <= user_before + 32u);
    std::cout << "TestSkinRender: " << kApngFrames
              << "-frame APNG stability passed | "
              << "gpu_cache=" << renderer.CachedBitmapCount()
              << " (" << renderer.CachedBitmapBytes() << " B) | "
              << "opens=0, wic_decodes=0 | GDI " << gdi_before << "->"
              << gdi_after << ", USER " << user_before << "->" << user_after
              << "\n";
  }
}

// ---------------------------------------------------------------------------
// 11. P2-2: Aggregate 32 MiB APNG memory budget enforced BEFORE frame decode
// ---------------------------------------------------------------------------
void TestP22AggregateApngBudgetPreDecodeRejection() {
  // Two distinct 512x512x20-frame APNGs: 512*512*4*20 = 20 MiB decoded each
  // (combined 40 MiB > 32 MiB budget; pixel counts well below 12M pixel cap).
  std::vector<Rgba> cols_a;
  std::vector<Rgba> cols_b;
  for (int i = 0; i < 20; ++i) {
    cols_a.push_back({static_cast<uint8_t>(20 + i * 10), 120, 200, 255});
    cols_b.push_back({200, static_cast<uint8_t>(30 + i * 10), 90, 255});
  }
  const auto apng_a = MakeSyntheticApng(512, 512, cols_a, 9, 100, 0);
  const auto apng_b = MakeSyntheticApng(512, 512, cols_b, 9, 100, 0);
  const auto static_bg = MakeSolidPng(512, 512, {240, 240, 240, 255});

  MemorySkinAssetProvider prov;
  prov.PutAsset(SkinRootKind::User, "apng-budget", L"a.png", apng_a);
  prov.PutAsset(SkinRootKind::User, "apng-budget", L"b.png", apng_b);
  prov.PutAsset(SkinRootKind::User, "apng-budget", L"static.png", static_bg);

  auto make_style = [&](uint64_t rev, const wchar_t* bg_name,
                        const wchar_t* sp_name) {
    SkinStyle sk;
    sk.version = 1;
    sk.root = SkinRootKind::User;
    sk.skin_id = "apng-budget";
    sk.variant = SkinVariant::Light;
    sk.revision = rev;
    sk.has_background = true;
    sk.background.asset = {SkinRootKind::User, "apng-budget", bg_name, 0, 0, 0,
                           rev};
    SkinSprite sp;
    sp.asset = {SkinRootKind::User, "apng-budget", sp_name, 0, 0, 0, rev + 1};
    sk.sprites.push_back(sp);
    return sk;
  };

  // A: Two distinct 20 MiB APNGs -> rejected during pre-inspection BEFORE any WIC decode!
  {
    SkinSource source;
    const SkinStyle sk = make_style(1101, L"a.png", L"b.png");
    const SkinPrepareResult prep = source.Prepare(sk, prov);
    BOOST_TEST(!prep.ok);
    BOOST_TEST(prep.frame == nullptr);
    BOOST_TEST(prep.error_detail.find("32 MiB") != std::string::npos);
    BOOST_TEST_EQ(source.Counters().wic_decodes, 0u);
    BOOST_TEST_EQ(source.PeakResidentAnimatedBytes(), 0u);
    BOOST_TEST(source.CachedMemoryBytes() <= 32ULL * 1024 * 1024);
  }

  // B: Same 20 MiB APNG referenced in BOTH background & sprite -> counted once!
  {
    SkinSource source;
    SkinStyle sk = make_style(1102, L"a.png", L"a.png");
    sk.sprites[0].asset.revision = sk.background.asset.revision;
    const SkinPrepareResult prep = source.Prepare(sk, prov);
    BOOST_TEST(prep.ok);
    BOOST_TEST(prep.frame != nullptr && prep.frame->is_animated);
    BOOST_TEST_EQ(source.Counters().wic_decodes, 1u);
    BOOST_TEST_EQ(source.CachedMemoryBytes(), 20ULL * 1024 * 1024);
    BOOST_TEST_EQ(source.PeakResidentAnimatedBytes(), 20ULL * 1024 * 1024);
  }

  // C: 20 MiB animated APNG + static 512x512 PNG -> fits cleanly!
  {
    SkinSource source;
    const SkinStyle sk = make_style(1104, L"static.png", L"a.png");
    const SkinPrepareResult prep = source.Prepare(sk, prov);
    BOOST_TEST(prep.ok);
    BOOST_TEST(prep.frame != nullptr && prep.frame->is_animated);
    BOOST_TEST_EQ(source.Counters().wic_decodes, 2u);
    BOOST_TEST_EQ(source.PeakResidentAnimatedBytes(), 20ULL * 1024 * 1024);
  }

  // D: Pre-cached b.png (20 MiB) followed by skin referencing a.png + b.png ->
  //    rejected before decoding a.png; peak resident animated memory stays <= 32 MiB!
  {
    SkinSource source;
    SkinStyle only_b;
    only_b.version = 1;
    only_b.root = SkinRootKind::User;
    only_b.skin_id = "apng-budget";
    only_b.variant = SkinVariant::Light;
    only_b.revision = 1106;
    only_b.has_background = true;
    only_b.background.asset = {SkinRootKind::User, "apng-budget", L"b.png", 0,
                               0, 0, 1106};
    BOOST_TEST(source.Prepare(only_b, prov).ok);
    BOOST_TEST_EQ(source.Counters().wic_decodes, 1u);
    BOOST_TEST_EQ(source.PeakResidentAnimatedBytes(), 20ULL * 1024 * 1024);

    SkinStyle pair = make_style(1107, L"a.png", L"b.png");
    pair.sprites[0].asset.revision = 1106;
    const SkinPrepareResult prep = source.Prepare(pair, prov);
    BOOST_TEST(!prep.ok);
    BOOST_TEST(prep.error_detail.find("32 MiB") != std::string::npos);
    BOOST_TEST_EQ(source.Counters().wic_decodes, 1u);
    BOOST_TEST(source.PeakResidentAnimatedBytes() <= 32ULL * 1024 * 1024);
    BOOST_TEST_EQ(source.PeakResidentAnimatedBytes(), 20ULL * 1024 * 1024);
  }

  // E: Switching 20 MiB b.png -> 20 MiB a.png -> static.png -> 20 MiB b.png
  //    releases and evicts old animated frames BEFORE decoding incoming frames,
  //    so peak resident animated memory stays <= 32 MiB throughout!
  {
    SkinSource source;
    auto make_bg_only = [&](uint64_t rev, const wchar_t* name) {
      SkinStyle sk;
      sk.version = 1;
      sk.root = SkinRootKind::User;
      sk.skin_id = "apng-budget";
      sk.variant = SkinVariant::Light;
      sk.revision = rev;
      sk.has_background = true;
      sk.background.asset = {SkinRootKind::User, "apng-budget", name, 0, 0, 0,
                             rev};
      return sk;
    };

    SkinPrepareResult pb = source.Prepare(make_bg_only(1201, L"b.png"), prov);
    BOOST_TEST(pb.ok && pb.frame != nullptr && pb.frame->is_animated);
    BOOST_TEST_EQ(source.CurrentResidentAnimatedBytes(), 20ULL * 1024 * 1024);
    BOOST_TEST_EQ(source.PeakResidentAnimatedBytes(), 20ULL * 1024 * 1024);

    // Compliant caller drops previous SkinFrame before switching skins.
    std::weak_ptr<const SkinDecodedImage> weak_old_b = pb.frame->background;
    BOOST_TEST(!weak_old_b.expired());
    pb.frame.reset();
    struct SwitchProbeE {
      SkinSource* source = nullptr;
      std::weak_ptr<const SkinDecodedImage>* weak_old = nullptr;
      bool called = false;
      bool old_expired = false;
      uint64_t resident_before_decode = 0;
    } probe_e{&source, &weak_old_b};
    source.SetBeforeAnimatedDecodeHookForTest(
        [](void* ctx) {
          auto* p = static_cast<SwitchProbeE*>(ctx);
          p->called = true;
          p->old_expired = p->weak_old->expired();
          p->resident_before_decode = p->source->CurrentResidentAnimatedBytes();
        },
        &probe_e);

    const SkinPrepareResult pa = source.Prepare(make_bg_only(1202, L"a.png"), prov);
    source.SetBeforeAnimatedDecodeHookForTest(nullptr, nullptr);
    BOOST_TEST(probe_e.called);
    BOOST_TEST(probe_e.old_expired);
    BOOST_TEST_EQ(probe_e.resident_before_decode, 0u);
    BOOST_TEST(pa.ok && pa.frame != nullptr && pa.frame->is_animated);
    BOOST_TEST_EQ(source.CurrentResidentAnimatedBytes(), 20ULL * 1024 * 1024);
    BOOST_TEST_EQ(source.PeakResidentAnimatedBytes() <= 32ULL * 1024 * 1024, true);
    BOOST_TEST_EQ(source.PeakResidentAnimatedBytes(), 20ULL * 1024 * 1024);

    const SkinPrepareResult ps =
        source.Prepare(make_bg_only(1203, L"static.png"), prov);
    BOOST_TEST(ps.ok && ps.frame != nullptr && !ps.frame->is_animated);

    const SkinPrepareResult pb2 = source.Prepare(make_bg_only(1204, L"b.png"), prov);
    BOOST_TEST(pb2.ok && pb2.frame != nullptr && pb2.frame->is_animated);
    BOOST_TEST_EQ(source.CurrentResidentAnimatedBytes(), 20ULL * 1024 * 1024);
    BOOST_TEST(source.PeakResidentAnimatedBytes() <= 32ULL * 1024 * 1024);
    BOOST_TEST_EQ(source.PeakResidentAnimatedBytes(), 20ULL * 1024 * 1024);
  }

  // F: End-to-end WeaselPanel near-32 MiB switch (16 MiB -> exact 32 MiB APNG):
  //    WeaselPanel must release m_activeSkinFrame and stop the animation timer
  //    BEFORE Prepare() decodes incoming frames so weak_ptr to old 4 MiB frame
  //    expires prior to decoding (never 4 + 32 = 36 MiB live simultaneously!).
  {
    std::vector<Rgba> cols_16m;
    for (int i = 0; i < 4; ++i) {
      cols_16m.push_back({static_cast<uint8_t>(40 + i * 50), 100, 220, 255});
    }
    std::vector<Rgba> cols_32m;
    for (int i = 0; i < 8; ++i) {
      cols_32m.push_back({220, static_cast<uint8_t>(20 + i * 30), 80, 255});
    }
    const auto apng_16m = MakeSyntheticApng(1024, 1024, cols_16m, 9, 100, 0);
    const auto apng_32m = MakeSyntheticApng(1024, 1024, cols_32m, 9, 100, 0);
    MemorySkinAssetProvider panel_prov;
    panel_prov.PutAsset(SkinRootKind::User, "panel-switch", L"old_16m.png",
                        apng_16m);
    panel_prov.PutAsset(SkinRootKind::User, "panel-switch", L"new_32m.png",
                        apng_32m);

    auto make_panel_skin = [&](uint64_t rev, const wchar_t* name) {
      SkinStyle sk;
      sk.version = 1;
      sk.root = SkinRootKind::User;
      sk.skin_id = "panel-switch";
      sk.variant = SkinVariant::Light;
      sk.revision = rev;
      sk.has_background = true;
      sk.background.mode = SkinBgMode::Stretch;
      sk.background.asset = {SkinRootKind::User, "panel-switch", name, 0, 0, 0,
                             rev};
      return sk;
    };

    UI ui;
    ui.style() = MakeBaseUIStyle();
    ui.style().skin =
        std::make_shared<const SkinStyle>(make_panel_skin(1301, L"old_16m.png"));
    ui.ctx() = MakeSampleContext();
    ui.status() = MakeSampleStatus();

    WeaselPanel panel(ui);
    panel.SetSkinAssetProviderForTest(&panel_prov);
    BOOST_TEST(panel.Create(nullptr, true));
    SetWindowPos(panel.hwnd(), nullptr, -32000, -32000, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

    panel.Refresh();
    panel.ShowWindow(SW_SHOWNA);
    BOOST_TEST(panel.ActiveSkinFrameForTest() != nullptr);
    BOOST_TEST(panel.ActiveSkinFrameForTest()->is_animated);
    BOOST_TEST(panel.IsSkinAnimationTimerActive());
    BOOST_TEST_EQ(panel.SkinSourceForTest().CurrentResidentAnimatedBytes(),
                  16ULL * 1024 * 1024);

    std::weak_ptr<const SkinDecodedImage> weak_old_frame =
        panel.ActiveSkinFrameForTest()->background;
    BOOST_TEST(!weak_old_frame.expired());

    struct PanelSwitchProbe {
      WeaselPanel* panel = nullptr;
      std::weak_ptr<const SkinDecodedImage>* weak_old = nullptr;
      bool called = false;
      bool old_expired = false;
      bool panel_frame_null = false;
      bool timer_stopped = false;
      uint64_t resident_bytes = 0;
    } probe{&panel, &weak_old_frame};

    panel.SkinSourceForTest().SetBeforeAnimatedDecodeHookForTest(
        [](void* ctx) {
          auto* p = static_cast<PanelSwitchProbe*>(ctx);
          p->called = true;
          p->old_expired = p->weak_old->expired();
          p->panel_frame_null = (p->panel->ActiveSkinFrameForTest() == nullptr);
          p->timer_stopped = !p->panel->IsSkinAnimationTimerActive();
          p->resident_bytes =
              p->panel->SkinSourceForTest().CurrentResidentAnimatedBytes();
        },
        &probe);

    ui.style().skin =
        std::make_shared<const SkinStyle>(make_panel_skin(1302, L"new_32m.png"));
    panel.Refresh();

    BOOST_TEST(probe.called);
    BOOST_TEST(probe.old_expired);
    BOOST_TEST(probe.panel_frame_null);
    BOOST_TEST(probe.timer_stopped);
    BOOST_TEST_EQ(probe.resident_bytes, 0u);
    BOOST_TEST(panel.ActiveSkinFrameForTest() != nullptr);
    BOOST_TEST(panel.ActiveSkinFrameForTest()->is_animated);
    BOOST_TEST_EQ(panel.SkinSourceForTest().CurrentResidentAnimatedBytes(),
                  32ULL * 1024 * 1024);
    BOOST_TEST_EQ(panel.SkinSourceForTest().PeakResidentAnimatedBytes(),
                  32ULL * 1024 * 1024);

    // Unchanged-skin fast path keeps animation timer and frame intact without
    // triggering decode or releasing m_activeSkinFrame.
    probe.called = false;
    const uint64_t active_uid =
        panel.ActiveSkinFrameForTest()->background->unique_id;
    panel.Refresh();
    BOOST_TEST(!probe.called);
    BOOST_TEST(panel.ActiveSkinFrameForTest() != nullptr);
    BOOST_TEST_EQ(panel.ActiveSkinFrameForTest()->background->unique_id,
                  active_uid);
    BOOST_TEST(panel.IsSkinAnimationTimerActive());

    panel.SkinSourceForTest().SetBeforeAnimatedDecodeHookForTest(nullptr,
                                                                 nullptr);
    panel.DestroyWindow();
  }
}

}  // namespace

int main(int argc, char** argv) {
  g_stress_mode = HasStressEnvVar();
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--stress") == 0) {
      g_stress_mode = true;
    } else {
      std::cerr << "TestSkinRender: unknown argument: " << argv[i] << "\n";
      return 2;
    }
  }
  const char* mode_name = g_stress_mode ? "stress" : "fast";
  std::cout << "TestSkinRender: mode=" << mode_name << " ("
            << SustainedFrameCount() << " frames)\n";

  const HRESULT hr_co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  BOOST_TEST(SUCCEEDED(hr_co));

  TestNineSliceDpiAndSeams();
  TestZOrderVariantsAndFallback();
  TestOffscreenVsSwapChainParity();
  TestDeviceResetAndSustainedCacheStability();
  TestP02FullScreenLargePaddingTerminates();
  TestP29FullScreenEmptyContextIconOnlyTipCompact();
  TestP211CombinedPixelBudgetPreAllocationRejection();
  TestMikuVisualParityAndPureColorRestoration();
  TestTileNineSliceSeparatorH2AndMultiSprite();
  TestAnimationTimerLifecycleAnd10kApngStability();
  TestP22AggregateApngBudgetPreDecodeRejection();

  DeviceResources::Get().Reset();
  CoUninitialize();

  const int errors = boost::report_errors();
  if (errors == 0) {
    std::cout << "TestSkinRender: all rendering tests passed (mode="
              << mode_name << ", " << SustainedFrameCount() << " frames).\n";
  }
  return errors;
}
