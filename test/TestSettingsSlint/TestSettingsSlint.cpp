// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <bcrypt.h>
#include <objbase.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>
#include <wrl/client.h>

#pragma comment(lib, "bcrypt.lib")

#pragma warning(push)
#pragma warning(disable : 4060 4099 4244 4267 4305)
#include <slint-platform.h>
#include <slint.h>
#include "SettingsApp.h"
#pragma warning(pop)

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "PreviewImageAdapter.h"
#include "SettingsBindings.h"
#include "SettingsDropTarget.h"

namespace {

using Microsoft::WRL::ComPtr;

int g_failures = 0;

void Check(bool cond, const std::string& msg) {
  if (!cond) {
    std::cerr << "[FAIL] " << msg << "\n";
    ++g_failures;
  }
}

class HeadlessWindowAdapter final : public slint::platform::WindowAdapter {
 public:
  HeadlessWindowAdapter(uint32_t width, uint32_t height, float scale)
      : renderer_(slint::platform::SoftwareRenderer::RepaintBufferType::
                      NewBuffer),
        size_({width, height}),
        scale_(scale) {}

  slint::platform::AbstractRenderer& renderer() override { return renderer_; }
  slint::PhysicalSize size() override { return size_; }

  void set_size(slint::PhysicalSize new_size) override {
    if (new_size.width > 0 && new_size.height > 0) {
      size_ = new_size;
      window().dispatch_resize_event(
          slint::LogicalSize({static_cast<float>(size_.width) / scale_,
                              static_cast<float>(size_.height) / scale_}));
    }
  }

  void Configure(uint32_t phys_w, uint32_t phys_h, float scale) {
    scale_ = scale;
    size_ = slint::PhysicalSize({phys_w, phys_h});
    window().dispatch_scale_factor_change_event(scale_);
    window().dispatch_resize_event(
        slint::LogicalSize({static_cast<float>(phys_w) / scale_,
                            static_cast<float>(phys_h) / scale_}));
  }

  void RenderTo(std::vector<slint::Rgb8Pixel>* out_pixels) {
    out_pixels->assign(static_cast<size_t>(size_.width) * size_.height,
                       slint::Rgb8Pixel{0, 0, 0});
    slint::platform::update_timers_and_animations();
    renderer_.render(*out_pixels, size_.width);
  }

  void SettleAndRenderTo(std::vector<slint::Rgb8Pixel>* out_pixels,
                         uint32_t max_wait_ms = 600) {
    RenderTo(out_pixels);
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(max_wait_ms);
    while (window().has_active_animations() &&
           std::chrono::steady_clock::now() < deadline) {
      ::Sleep(16);
      slint::platform::update_timers_and_animations();
      renderer_.render(*out_pixels, size_.width);
    }
    slint::platform::update_timers_and_animations();
    renderer_.render(*out_pixels, size_.width);
  }

 private:
  slint::platform::SoftwareRenderer renderer_;
  slint::PhysicalSize size_;
  float scale_ = 1.0f;
};

class HeadlessPlatform final : public slint::platform::Platform {
 public:
  explicit HeadlessPlatform(HeadlessWindowAdapter** out_last_adapter)
      : out_last_adapter_(out_last_adapter) {}

  std::unique_ptr<slint::platform::WindowAdapter> create_window_adapter()
      override {
    auto adapter = std::make_unique<HeadlessWindowAdapter>(1380, 1140, 1.5f);
    if (out_last_adapter_) {
      *out_last_adapter_ = adapter.get();
    }
    return adapter;
  }

 private:
  HeadlessWindowAdapter** out_last_adapter_ = nullptr;
};

bool SaveRgb8Png(const std::filesystem::path& path,
                 uint32_t width,
                 uint32_t height,
                 const std::vector<slint::Rgb8Pixel>& rgb) {
  if (width == 0 || height == 0 ||
      rgb.size() < static_cast<size_t>(width) * height) {
    return false;
  }
  std::filesystem::create_directories(path.parent_path());

  ComPtr<IWICImagingFactory> wic;
  if (FAILED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(wic.ReleaseAndGetAddressOf())))) {
    return false;
  }
  ComPtr<IWICStream> stream;
  if (FAILED(wic->CreateStream(stream.ReleaseAndGetAddressOf())) ||
      FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) {
    return false;
  }
  ComPtr<IWICBitmapEncoder> encoder;
  if (FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr,
                                encoder.ReleaseAndGetAddressOf())) ||
      FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) {
    return false;
  }
  ComPtr<IWICBitmapFrameEncode> frame;
  if (FAILED(encoder->CreateNewFrame(frame.ReleaseAndGetAddressOf(), nullptr)) ||
      FAILED(frame->Initialize(nullptr)) ||
      FAILED(frame->SetSize(width, height))) {
    return false;
  }
  WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
  if (FAILED(frame->SetPixelFormat(&fmt)) ||
      !IsEqualGUID(fmt, GUID_WICPixelFormat24bppBGR)) {
    return false;
  }
  const uint32_t stride = width * 3u;
  std::vector<uint8_t> bgr(static_cast<size_t>(stride) * height);
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      const slint::Rgb8Pixel& p = rgb[static_cast<size_t>(y) * width + x];
      const size_t off = static_cast<size_t>(y) * stride + x * 3u;
      bgr[off + 0] = p.b;
      bgr[off + 1] = p.g;
      bgr[off + 2] = p.r;
    }
  }
  return SUCCEEDED(frame->WritePixels(
             height, stride, static_cast<UINT>(bgr.size()), bgr.data())) &&
         SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
}

bool LoadRgb8Png(const std::filesystem::path& path,
                 uint32_t* out_width,
                 uint32_t* out_height,
                 std::vector<slint::Rgb8Pixel>* out_rgb) {
  if (!out_width || !out_height || !out_rgb ||
      !std::filesystem::is_regular_file(path)) {
    return false;
  }
  ComPtr<IWICImagingFactory> wic;
  if (FAILED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(wic.ReleaseAndGetAddressOf())))) {
    return false;
  }
  ComPtr<IWICBitmapDecoder> decoder;
  if (FAILED(wic->CreateDecoderFromFilename(
          path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad,
          decoder.ReleaseAndGetAddressOf()))) {
    return false;
  }
  ComPtr<IWICBitmapFrameDecode> frame;
  if (FAILED(decoder->GetFrame(0, frame.ReleaseAndGetAddressOf()))) {
    return false;
  }
  UINT w = 0;
  UINT h = 0;
  if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0) {
    return false;
  }
  ComPtr<IWICFormatConverter> converter;
  if (FAILED(wic->CreateFormatConverter(converter.ReleaseAndGetAddressOf())) ||
      FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat24bppRGB,
                                   WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeCustom))) {
    return false;
  }
  const uint32_t stride = w * 3u;
  std::vector<uint8_t> rgb_bytes(static_cast<size_t>(stride) * h);
  if (FAILED(converter->CopyPixels(nullptr, stride,
                                   static_cast<UINT>(rgb_bytes.size()),
                                   rgb_bytes.data()))) {
    return false;
  }
  out_rgb->resize(static_cast<size_t>(w) * h);
  for (uint32_t y = 0; y < h; ++y) {
    for (uint32_t x = 0; x < w; ++x) {
      const size_t off = static_cast<size_t>(y) * stride + x * 3u;
      (*out_rgb)[static_cast<size_t>(y) * w + x] =
          slint::Rgb8Pixel{rgb_bytes[off + 0], rgb_bytes[off + 1],
                           rgb_bytes[off + 2]};
    }
  }
  *out_width = w;
  *out_height = h;
  return true;
}

std::string ComputeFileSha256Hex(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) {
    return {};
  }
  BCRYPT_ALG_HANDLE alg = nullptr;
  if (::BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr,
                                    0) != 0) {
    return {};
  }
  DWORD hash_obj_len = 0;
  DWORD got = 0;
  DWORD hash_len = 0;
  BCRYPT_HASH_HANDLE hash = nullptr;
  std::string hex;
  if (::BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH,
                          reinterpret_cast<PUCHAR>(&hash_obj_len),
                          sizeof(hash_obj_len), &got, 0) == 0 &&
      ::BCryptGetProperty(alg, BCRYPT_HASH_LENGTH,
                          reinterpret_cast<PUCHAR>(&hash_len),
                          sizeof(hash_len), &got, 0) == 0) {
    std::vector<UCHAR> hash_obj(hash_obj_len);
    std::vector<UCHAR> digest(hash_len);
    if (::BCryptCreateHash(alg, &hash, hash_obj.data(), hash_obj_len, nullptr,
                           0, 0) == 0) {
      char buf[65536];
      bool read_ok = true;
      while (in) {
        in.read(buf, sizeof(buf));
        const std::streamsize n = in.gcount();
        if (n > 0) {
          if (::BCryptHashData(hash, reinterpret_cast<PUCHAR>(buf),
                               static_cast<ULONG>(n), 0) != 0) {
            read_ok = false;
            break;
          }
        }
      }
      if (read_ok && ::BCryptFinishHash(hash, digest.data(), hash_len, 0) == 0) {
        static constexpr char kHex[] = "0123456789abcdef";
        hex.reserve(static_cast<size_t>(hash_len) * 2u);
        for (UCHAR b : digest) {
          hex.push_back(kHex[(b >> 4) & 0x0F]);
          hex.push_back(kHex[b & 0x0F]);
        }
      }
      ::BCryptDestroyHash(hash);
    }
  }
  ::BCryptCloseAlgorithmProvider(alg, 0);
  return hex;
}

std::filesystem::path ResolveRepoRoot() {
  std::wstring buf(MAX_PATH, L'\0');
  for (;;) {
    const DWORD n = ::GetModuleFileNameW(
        nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0) {
      return std::filesystem::current_path();
    }
    if (n < buf.size()) {
      buf.resize(n);
      break;
    }
    buf.resize(buf.size() * 2u);
  }
  std::filesystem::path cur = std::filesystem::path(buf).parent_path();
  while (!cur.empty()) {
    if (std::filesystem::is_regular_file(cur / L"weasel.sln") &&
        std::filesystem::is_regular_file(cur / L"VERSION")) {
      return cur;
    }
    const auto parent = cur.parent_path();
    if (parent == cur) {
      break;
    }
    cur = parent;
  }
  return std::filesystem::current_path();
}

struct BaselineRecord {
  std::string name;
  uint32_t width = 0;
  uint32_t height = 0;
  std::string sha256;
};

struct FrameCompareResult {
  bool matched = false;
  bool size_mismatch = false;
  size_t mismatched_pixels = 0;
  uint8_t max_channel_delta = 0;
  uint32_t diff_width = 0;
  uint32_t diff_height = 0;
  std::vector<slint::Rgb8Pixel> diff_rgb;
};

FrameCompareResult CompareRgb8Frames(
    uint32_t exp_w,
    uint32_t exp_h,
    const std::vector<slint::Rgb8Pixel>& exp_rgb,
    uint32_t act_w,
    uint32_t act_h,
    const std::vector<slint::Rgb8Pixel>& act_rgb) {
  FrameCompareResult res;
  res.diff_width = (std::max)(exp_w, act_w);
  res.diff_height = (std::max)(exp_h, act_h);
  res.diff_rgb.assign(static_cast<size_t>(res.diff_width) * res.diff_height,
                      slint::Rgb8Pixel{255, 0, 255});
  if (exp_w != act_w || exp_h != act_h) {
    res.size_mismatch = true;
  }
  for (uint32_t y = 0; y < res.diff_height; ++y) {
    for (uint32_t x = 0; x < res.diff_width; ++x) {
      const bool in_exp = (x < exp_w && y < exp_h);
      const bool in_act = (x < act_w && y < act_h);
      const size_t d_idx = static_cast<size_t>(y) * res.diff_width + x;
      if (!in_exp || !in_act) {
        ++res.mismatched_pixels;
        res.max_channel_delta = 255;
        res.diff_rgb[d_idx] = slint::Rgb8Pixel{255, 0, 255};
        continue;
      }
      const slint::Rgb8Pixel& e = exp_rgb[static_cast<size_t>(y) * exp_w + x];
      const slint::Rgb8Pixel& a = act_rgb[static_cast<size_t>(y) * act_w + x];
      const uint8_t dr = static_cast<uint8_t>(e.r > a.r ? e.r - a.r : a.r - e.r);
      const uint8_t dg = static_cast<uint8_t>(e.g > a.g ? e.g - a.g : a.g - e.g);
      const uint8_t db = static_cast<uint8_t>(e.b > a.b ? e.b - a.b : a.b - e.b);
      const uint8_t md = (std::max)(dr, (std::max)(dg, db));
      if (md > 0) {
        ++res.mismatched_pixels;
        if (md > res.max_channel_delta) {
          res.max_channel_delta = md;
        }
        const uint8_t boosted = static_cast<uint8_t>((std::min)(255, 96 + md * 4));
        res.diff_rgb[d_idx] = slint::Rgb8Pixel{boosted, 0, 96};
      } else {
        const uint8_t lum = static_cast<uint8_t>(
            (static_cast<uint32_t>(a.r) * 30u +
             static_cast<uint32_t>(a.g) * 59u +
             static_cast<uint32_t>(a.b) * 11u) /
            400u);
        res.diff_rgb[d_idx] = slint::Rgb8Pixel{lum, lum, lum};
      }
    }
  }
  res.matched = !res.size_mismatch && res.mismatched_pixels == 0;
  return res;
}

std::string ShotStem(const std::string& filename) {
  return std::filesystem::path(filename).stem().string();
}

bool WriteDiffTriplet(const std::filesystem::path& diff_dir,
                      const std::string& filename,
                      uint32_t exp_w,
                      uint32_t exp_h,
                      const std::vector<slint::Rgb8Pixel>& exp_rgb,
                      uint32_t act_w,
                      uint32_t act_h,
                      const std::vector<slint::Rgb8Pixel>& act_rgb,
                      const FrameCompareResult& cmp) {
  const std::string stem = ShotStem(filename);
  std::filesystem::create_directories(diff_dir);
  const bool ok_e =
      SaveRgb8Png(diff_dir / (stem + ".expected.png"), exp_w, exp_h, exp_rgb);
  const bool ok_a =
      SaveRgb8Png(diff_dir / (stem + ".actual.png"), act_w, act_h, act_rgb);
  const bool ok_d = SaveRgb8Png(diff_dir / (stem + ".diff.png"), cmp.diff_width,
                                cmp.diff_height, cmp.diff_rgb);
  return ok_e && ok_a && ok_d;
}

bool ParseBaselineManifest(const std::filesystem::path& manifest_path,
                           std::map<std::string, BaselineRecord>* out_records,
                           std::string* out_error) {
  out_records->clear();
  std::ifstream in(manifest_path, std::ios::binary);
  if (!in.is_open()) {
    if (out_error) *out_error = "Missing baseline manifest: " + manifest_path.string();
    return false;
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  const std::string text = ss.str();

  size_t pos = text.find("\"shots\"");
  if (pos == std::string::npos) {
    if (out_error) *out_error = "baseline-manifest.json missing \"shots\" array";
    return false;
  }
  while ((pos = text.find('{', pos)) != std::string::npos) {
    const size_t end = text.find('}', pos);
    if (end == std::string::npos) break;
    const std::string obj = text.substr(pos, end - pos + 1);
    pos = end + 1;

    auto read_str = [&](const char* key) -> std::string {
      const std::string pat = std::string("\"") + key + "\"";
      size_t k = obj.find(pat);
      if (k == std::string::npos) return {};
      k = obj.find(':', k + pat.size());
      if (k == std::string::npos) return {};
      k = obj.find('"', k + 1);
      if (k == std::string::npos) return {};
      const size_t v_end = obj.find('"', k + 1);
      if (v_end == std::string::npos) return {};
      return obj.substr(k + 1, v_end - k - 1);
    };
    auto read_u32 = [&](const char* key) -> uint32_t {
      const std::string pat = std::string("\"") + key + "\"";
      size_t k = obj.find(pat);
      if (k == std::string::npos) return 0;
      k = obj.find(':', k + pat.size());
      if (k == std::string::npos) return 0;
      ++k;
      while (k < obj.size() && (obj[k] == ' ' || obj[k] == '\t' || obj[k] == '\r' || obj[k] == '\n')) ++k;
      return static_cast<uint32_t>(std::strtoul(obj.c_str() + k, nullptr, 10));
    };

    BaselineRecord rec;
    rec.name = read_str("name");
    rec.width = read_u32("width");
    rec.height = read_u32("height");
    rec.sha256 = read_str("sha256");
    if (!rec.name.empty()) {
      (*out_records)[rec.name] = rec;
    }
  }
  if (out_records->empty()) {
    if (out_error) *out_error = "baseline-manifest.json contains 0 shot records";
    return false;
  }
  return true;
}

bool WriteBaselineManifest(const std::filesystem::path& manifest_path,
                           const std::vector<BaselineRecord>& records) {
  std::vector<BaselineRecord> sorted = records;
  std::sort(sorted.begin(), sorted.end(),
            [](const BaselineRecord& a, const BaselineRecord& b) {
              return a.name < b.name;
            });
  std::filesystem::create_directories(manifest_path.parent_path());
  std::ofstream out(manifest_path, std::ios::binary | std::ios::trunc);
  if (!out.is_open()) {
    return false;
  }
  out << "{\n";
  out << "  \"slint_version\": \"1.19.1\",\n";
  out << "  \"renderer\": \"winit-software\",\n";
  out << "  \"scale\": 1.5,\n";
  out << "  \"fonts\": [\"Microsoft YaHei UI\", \"Segoe UI\", \"Consolas\"],\n";
  out << "  \"shot_count\": " << sorted.size() << ",\n";
  out << "  \"shots\": [\n";
  for (size_t i = 0; i < sorted.size(); ++i) {
    const auto& r = sorted[i];
    out << "    {\"name\": \"" << r.name << "\", \"width\": " << r.width
        << ", \"height\": " << r.height << ", \"sha256\": \"" << r.sha256
        << "\"}" << (i + 1 < sorted.size() ? "," : "") << "\n";
  }
  out << "  ]\n";
  out << "}\n";
  return static_cast<bool>(out);
}

void RunBaselineComparatorSelfTest(const std::filesystem::path& out_dir) {
  std::cout << "Running baseline comparator self-tests...\n";
  const auto scratch = out_dir / "comparator_self_test";
  const auto diff_dir = scratch / "diffs";
  std::vector<slint::Rgb8Pixel> base(4u * 3u, slint::Rgb8Pixel{40, 80, 120});
  base[5] = slint::Rgb8Pixel{200, 100, 50};

  // 1) Identical frame passes
  const auto same_res = CompareRgb8Frames(4, 3, base, 4, 3, base);
  Check(same_res.matched && !same_res.size_mismatch &&
            same_res.mismatched_pixels == 0 && same_res.max_channel_delta == 0,
        "Comparator self-test: identical frames must match");

  // 2) Single-pixel modification fails and writes valid .expected/.actual/.diff PNGs
  std::vector<slint::Rgb8Pixel> tweaked = base;
  tweaked[5].r = static_cast<uint8_t>(tweaked[5].r + 0x2A);
  const auto diff_res = CompareRgb8Frames(4, 3, base, 4, 3, tweaked);
  Check(!diff_res.matched && !diff_res.size_mismatch &&
            diff_res.mismatched_pixels == 1 &&
            diff_res.max_channel_delta == 0x2A,
        "Comparator self-test: 1-pixel delta must report count=1 max=42");
  Check(WriteDiffTriplet(diff_dir, "single_px.png", 4, 3, base, 4, 3, tweaked,
                         diff_res),
        "Comparator self-test: writing 1-pixel diff triplet failed");
  for (const char* suffix : {".expected.png", ".actual.png", ".diff.png"}) {
    uint32_t w = 0, h = 0;
    std::vector<slint::Rgb8Pixel> decoded;
    const auto p = diff_dir / (std::string("single_px") + suffix);
    Check(LoadRgb8Png(p, &w, &h, &decoded) && w == 4 && h == 3,
          "Comparator self-test: unreadable or wrong-size artifact " +
              p.string());
  }

  // 3) Dimension mismatch fails and writes valid .expected/.actual/.diff PNGs
  std::vector<slint::Rgb8Pixel> smaller(2u * 2u, slint::Rgb8Pixel{10, 20, 30});
  const auto sz_res = CompareRgb8Frames(4, 3, base, 2, 2, smaller);
  Check(!sz_res.matched && sz_res.size_mismatch,
        "Comparator self-test: dimension mismatch must fail");
  Check(WriteDiffTriplet(diff_dir, "size_mismatch.png", 4, 3, base, 2, 2,
                         smaller, sz_res),
        "Comparator self-test: writing size-mismatch diff triplet failed");
  uint32_t dw = 0, dh = 0;
  std::vector<slint::Rgb8Pixel> ddec;
  Check(LoadRgb8Png(diff_dir / "size_mismatch.diff.png", &dw, &dh, &ddec) &&
            dw == 4 && dh == 3,
        "Comparator self-test: unreadable size_mismatch.diff.png");
}

struct BaselineContext {
  std::filesystem::path baselines_dir;
  bool update_baselines = false;
  bool manifest_ok = false;
  std::map<std::string, BaselineRecord> manifest;
  std::vector<BaselineRecord> captured;
};

BaselineContext* g_baseline_ctx = nullptr;

void RunPreviewAdapterUnitTests() {
  std::cout << "Running PreviewImageAdapter unit tests...\n";
  slint::SharedPixelBuffer<slint::Rgba8Pixel> buf;
  std::string err;

  const uint32_t w = 3, h = 2, stride = 16;
  std::vector<uint8_t> src(stride * h, 0xAA);
  auto set_px = [&](uint32_t x, uint32_t y, uint8_t b, uint8_t g, uint8_t r,
                    uint8_t a) {
    uint8_t* p = src.data() + y * stride + x * 4;
    p[0] = b;
    p[1] = g;
    p[2] = r;
    p[3] = a;
  };
  set_px(0, 0, 200, 150, 100, 0);
  set_px(1, 0, 10, 20, 30, 255);
  set_px(2, 0, 64, 32, 16, 128);
  set_px(0, 1, 200, 10, 250, 100);
  set_px(1, 1, 100, 150, 200, 254);
  set_px(2, 1, 0, 0, 0, 0);

  Check(hare::ConvertPbgraToSlintBuffer(w, h, stride, src.data(), src.size(),
                                        &buf, &err),
        "Valid padded-stride conversion failed: " + err);
  const slint::Rgba8Pixel* px = buf.begin();
  Check(px[0].r == 0 && px[0].g == 0 && px[0].b == 0 && px[0].a == 0,
        "Zero-alpha pixel must become transparent black");
  Check(px[1].r == 30 && px[1].g == 20 && px[1].b == 10 && px[1].a == 255,
        "Opaque pixel B/R swap mismatch");
  Check(px[2].r == 32 && px[2].g == 64 && px[2].b == 128 && px[2].a == 128,
        "Translucent unpremultiplication mismatch");
  Check(px[3].r == 255 && px[3].g == 26 && px[3].b == 255 && px[3].a == 100,
        "Over-bright premul clamping mismatch");

  Check(!hare::ConvertPbgraToSlintBuffer(0, 2, 16, src.data(), src.size(), &buf,
                                         &err),
        "Width 0 should fail");
  Check(!hare::ConvertPbgraToSlintBuffer(3, 0, 16, src.data(), src.size(), &buf,
                                         &err),
        "Height 0 should fail");
  Check(!hare::ConvertPbgraToSlintBuffer(3, 2, 8, src.data(), src.size(), &buf,
                                         &err),
        "Stride < width*4 should fail");
  Check(!hare::ConvertPbgraToSlintBuffer(3, 2, 16, nullptr, src.size(), &buf,
                                         &err),
        "Null source should fail");
  Check(!hare::ConvertPbgraToSlintBuffer(3, 2, 16, src.data(), 10, &buf, &err),
        "Truncated buffer should fail");
}

class SyntheticHdropDataObject final : public IDataObject {
 public:
  explicit SyntheticHdropDataObject(std::vector<std::wstring> paths)
      : paths_(std::move(paths)) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv)
      return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IDataObject) {
      *ppv = static_cast<IDataObject*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG next = --ref_;
    if (next == 0)
      delete this;
    return next;
  }
  HRESULT STDMETHODCALLTYPE GetData(FORMATETC* fmt, STGMEDIUM* med) override {
    if (!fmt || !med)
      return E_POINTER;
    if (fmt->cfFormat != CF_HDROP || (fmt->tymed & TYMED_HGLOBAL) == 0)
      return DV_E_FORMATETC;
    std::wstring multi;
    for (const auto& p : paths_) {
      multi.append(p);
      multi.push_back(L'\0');
    }
    multi.push_back(L'\0');
    const size_t bytes =
        sizeof(DROPFILES) + multi.size() * sizeof(wchar_t);
    HGLOBAL mem = ::GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!mem)
      return E_OUTOFMEMORY;
    auto* df = static_cast<DROPFILES*>(::GlobalLock(mem));
    df->pFiles = sizeof(DROPFILES);
    df->pt = {0, 0};
    df->fNC = FALSE;
    df->fWide = TRUE;
    std::memcpy(reinterpret_cast<uint8_t*>(df) + sizeof(DROPFILES),
                multi.data(), multi.size() * sizeof(wchar_t));
    ::GlobalUnlock(mem);
    med->tymed = TYMED_HGLOBAL;
    med->hGlobal = mem;
    med->pUnkForRelease = nullptr;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* fmt) override {
    return (fmt && fmt->cfFormat == CF_HDROP) ? S_OK : DV_E_FORMATETC;
  }
  HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*,
                                                  FORMATETC*) override {
    return DATA_S_SAMEFORMATETC;
  }
  HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD, IEnumFORMATETC**) override {
    return E_NOTIMPL;
  }
  HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*,
                                    DWORD,
                                    IAdviseSink*,
                                    DWORD*) override {
    return OLE_E_ADVISENOTSUPPORTED;
  }
  HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override {
    return OLE_E_ADVISENOTSUPPORTED;
  }
  HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override {
    return OLE_E_ADVISENOTSUPPORTED;
  }

 private:
  ~SyntheticHdropDataObject() = default;
  std::vector<std::wstring> paths_;
  ULONG ref_ = 1;
};

void RunDropTargetUnitTests(const std::filesystem::path& base_dir) {
  std::cout << "Running SettingsDropTarget unit tests...\n";
  const auto drop_dir = base_dir / L"drop-test";
  std::filesystem::create_directories(drop_dir);
  const auto file_a = drop_dir / L"sample_a.ssf";
  const auto file_b = drop_dir / L"sample_b.ssf";
  {
    std::ofstream out(file_a, std::ios::binary | std::ios::trunc);
    out << "test";
  }
  {
    std::ofstream out(file_b, std::ios::binary | std::ios::trunc);
    out << "test";
  }

  int hover_on = 0;
  int hover_off = 0;
  std::vector<std::filesystem::path> dropped;
  hare::SettingsDropCallbacks cbs;
  cbs.on_drag_state_changed = [&](bool active, const std::filesystem::path&) {
    if (active)
      ++hover_on;
    else
      ++hover_off;
  };
  cbs.on_file_dropped = [&](const std::filesystem::path& p) {
    dropped.push_back(p);
  };

  ComPtr<hare::SettingsDropTarget> target;
  target.Attach(new hare::SettingsDropTarget(std::move(cbs)));

  ComPtr<SyntheticHdropDataObject> single_file;
  single_file.Attach(new SyntheticHdropDataObject({file_a.wstring()}));
  DWORD eff = DROPEFFECT_COPY | DROPEFFECT_MOVE;
  Check(SUCCEEDED(target->DragEnter(single_file.Get(), 0, {0, 0}, &eff)) &&
            eff == DROPEFFECT_COPY,
        "Single file DragEnter must return DROPEFFECT_COPY");
  eff = DROPEFFECT_COPY | DROPEFFECT_MOVE;
  Check(SUCCEEDED(target->DragOver(0, {0, 0}, &eff)) && eff == DROPEFFECT_COPY,
        "Single file DragOver must return DROPEFFECT_COPY");
  eff = DROPEFFECT_COPY;
  Check(SUCCEEDED(target->Drop(single_file.Get(), 0, {0, 0}, &eff)) &&
            eff == DROPEFFECT_COPY,
        "Single file Drop must return DROPEFFECT_COPY");
  Check(hover_on == 1 && hover_off == 1 && dropped.size() == 1 &&
            dropped[0] == file_a,
        "Single file Drop callbacks mismatch");

  // Allowed-effect masks without DROPEFFECT_COPY must be rejected.
  for (DWORD disallowed :
       {DWORD(DROPEFFECT_MOVE), DWORD(DROPEFFECT_LINK), DWORD(DROPEFFECT_NONE)}) {
    eff = disallowed;
    Check(SUCCEEDED(target->DragEnter(single_file.Get(), 0, {0, 0}, &eff)) &&
              eff == DROPEFFECT_NONE,
          "Disallowed mask DragEnter must return DROPEFFECT_NONE");
    eff = disallowed;
    Check(SUCCEEDED(target->DragOver(0, {0, 0}, &eff)) && eff == DROPEFFECT_NONE,
          "Disallowed mask DragOver must return DROPEFFECT_NONE");
    eff = disallowed;
    Check(SUCCEEDED(target->Drop(single_file.Get(), 0, {0, 0}, &eff)) &&
              eff == DROPEFFECT_NONE,
          "Disallowed mask Drop must return DROPEFFECT_NONE");
  }
  Check(hover_on == 1 && hover_off == 1 && dropped.size() == 1,
        "Disallowed masks must not trigger hover or drop callbacks");

  // Transition from allowed DROPEFFECT_COPY to disallowed DROPEFFECT_MOVE clears hover.
  eff = DROPEFFECT_COPY;
  Check(SUCCEEDED(target->DragEnter(single_file.Get(), 0, {0, 0}, &eff)) &&
            eff == DROPEFFECT_COPY && hover_on == 2,
        "DragEnter before DragOver mask drop failed");
  eff = DROPEFFECT_MOVE;
  Check(SUCCEEDED(target->DragOver(0, {0, 0}, &eff)) &&
            eff == DROPEFFECT_NONE && hover_off == 2,
        "DragOver without DROPEFFECT_COPY must return DROPEFFECT_NONE and clear hover");
  Check(SUCCEEDED(target->DragLeave()) && hover_off == 2,
        "DragLeave after cleared hover must not double-notify");

  // DragLeave cancels hover without firing drop.
  eff = DROPEFFECT_COPY;
  Check(SUCCEEDED(target->DragEnter(single_file.Get(), 0, {0, 0}, &eff)) &&
            eff == DROPEFFECT_COPY,
        "DragEnter before DragLeave failed");
  Check(SUCCEEDED(target->DragLeave()), "DragLeave failed");
  Check(hover_on == 3 && hover_off == 3 && dropped.size() == 1,
        "DragLeave must clear hover without dropping");

  // Multi-file drop rejected.
  ComPtr<SyntheticHdropDataObject> multi_file;
  multi_file.Attach(
      new SyntheticHdropDataObject({file_a.wstring(), file_b.wstring()}));
  eff = DROPEFFECT_COPY;
  Check(SUCCEEDED(target->DragEnter(multi_file.Get(), 0, {0, 0}, &eff)) &&
            eff == DROPEFFECT_NONE,
        "Multi-file DragEnter must return DROPEFFECT_NONE");
  eff = DROPEFFECT_COPY;
  Check(SUCCEEDED(target->Drop(multi_file.Get(), 0, {0, 0}, &eff)) &&
            eff == DROPEFFECT_NONE && dropped.size() == 1,
        "Multi-file Drop must be rejected");

  // Directory drop rejected.
  ComPtr<SyntheticHdropDataObject> dir_obj;
  dir_obj.Attach(new SyntheticHdropDataObject({drop_dir.wstring()}));
  eff = DROPEFFECT_COPY;
  Check(SUCCEEDED(target->DragEnter(dir_obj.Get(), 0, {0, 0}, &eff)) &&
            eff == DROPEFFECT_NONE,
        "Directory DragEnter must return DROPEFFECT_NONE");
  eff = DROPEFFECT_COPY;
  Check(SUCCEEDED(target->Drop(dir_obj.Get(), 0, {0, 0}, &eff)) &&
            eff == DROPEFFECT_NONE && dropped.size() == 1,
        "Directory Drop must be rejected");
}

void RunLocalizationUnitTests() {
  std::cout << "Running Phase 1 localization unit tests...\n";
  const auto has = [](const std::string& s, const char* needle) {
    return s.find(needle) != std::string::npos;
  };
  for (hare::SettingsLocale loc : {hare::SettingsLocale::kZhCn,
                                   hare::SettingsLocale::kZhTw,
                                   hare::SettingsLocale::kEnUs}) {
    for (const char* code :
         {"key_unreachable", "key_wrong_password", "key_publish_failed"}) {
      const std::string msg =
          hare::LocalizedCloudStatusText(loc, code, true);
      Check(!msg.empty(), "Partial-commit cloud message must not be empty");
      Check(!has(msg, "未做任何改动") && !has(msg, "未做任何變更") &&
                !has(msg, "no changes made"),
            "Partial-commit cloud message must not contradict saved config: " +
                msg);
      if (loc == hare::SettingsLocale::kZhCn) {
        Check(has(msg, "配置已保存"), "zh-CN partial-commit missing prefix");
      } else if (loc == hare::SettingsLocale::kZhTw) {
        Check(has(msg, "設定已儲存"), "zh-TW partial-commit missing prefix");
      } else {
        Check(has(msg, "Configuration saved"),
              "en-US partial-commit missing prefix");
      }
    }

    hare::DictionarySnapshot snap;
    snap.has_result = true;
    snap.last_ok = true;
    snap.list_refresh_failed = true;
    snap.last_record_count = 12;

    for (const char* dict_code : {"dict_restore_ok", "dict_import_ok"}) {
      snap.last_status_code = dict_code;
      const std::string msg = hare::LocalizedDictionaryStatusText(loc, snap);
      Check(!has(msg, "列表已刷新") && !has(msg, "清單已重新整理") &&
                !has(msg, "Catalog refreshed"),
            "List-refresh-failed message must not claim refreshed: " + msg);
      if (loc == hare::SettingsLocale::kZhCn) {
        Check(has(msg, "刷新词典列表失败"),
              "zh-CN list-refresh-failed warning missing");
      } else if (loc == hare::SettingsLocale::kZhTw) {
        Check(has(msg, "重新整理詞典清單失敗"),
              "zh-TW list-refresh-failed warning missing");
      } else {
        Check(has(msg, "refreshing the dictionary list failed"),
              "en-US list-refresh-failed warning missing");
      }
    }
  }
}

bool HasNonTrivialVariance(const std::vector<slint::Rgb8Pixel>& pixels) {
  if (pixels.empty())
    return false;
  const slint::Rgb8Pixel first = pixels[0];
  size_t diff = 0;
  for (size_t i = 1; i < pixels.size(); i += 19) {
    const auto& p = pixels[i];
    if (std::abs(int(p.r) - int(first.r)) + std::abs(int(p.g) - int(first.g)) +
            std::abs(int(p.b) - int(first.b)) >
        18) {
      ++diff;
    }
  }
  return diff > 100;
}

void ResetUiState(SettingsApp& ui,
                  hare::SettingsLocale loc,
                  bool dark,
                  uint32_t section,
                  uint32_t subview) {
  ui.invoke_sync_color_scheme(dark);
  ui.global<Theme>().set_high_contrast(false);
  hare::ApplySettingsLocalization(ui, loc);
  ui.set_active_section(static_cast<int>(section));
  ui.set_active_subview(static_cast<int>(subview));
  ui.set_global_busy(false);
  ui.set_banner_visible(false);
  ui.set_banner_message("");
  ui.set_banner_detail("");
  ui.set_close_modal_visible(false);
  ui.set_footer_status("");
  ui.set_footer_status_level("");
  ui.set_cloud_interval_error(false);
  ui.set_cloud_password_error(false);
  ui.set_cloud_password_error_text("");
  ui.set_active_focus_target("");
  ui.set_active_focus_gen(0);
  ui.set_focused_control_id("");
  ui.set_gen_search_focus_pending(false);
  ui.set_plugins_focus_switch_index(-1);
  ui.set_shortcuts_switcher_input("");
  ui.set_shortcuts_rule_search_query("");
  ui.set_shortcuts_capture_manual_text("");
  ui.set_shortcuts_proc_add_error("");
  ui.set_shortcuts_rule_editor_open(false);
  ui.set_shortcuts_conflicts_panel_open(false);
  ui.set_shortcuts_ctx_capture_active(false);
  ui.set_shortcuts_capture_state(0);
  ui.set_shortcuts_ascii_pin_confirm_open(false);
  ui.invoke_set_workspace_scroll_y(0.0f);
  hare::ApplyDirtyStateToUi(ui, {}, loc);
}

bool WaitDrain(hare::SettingsSession& session, int timeout_ms = 5000) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (session.HasPendingWork() &&
         std::chrono::steady_clock::now() < deadline) {
    session.DrainCompletions();
    slint::platform::update_timers_and_animations();
    if (session.HasPendingWork())
      ::Sleep(5);
  }
  session.DrainCompletions();
  return !session.HasPendingWork();
}

void RunBackgroundTabCloudTest(slint::ComponentHandle<SettingsApp> ui) {
  std::cout << "Running P1-1 background-tab Cloud projection test...\n";
  ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 0, 0);
  ui->set_cloud_backend_index(0);
  ui->set_cloud_endpoint("");
  ui->set_cloud_bucket("");
  ui->set_cloud_interval_text("60");
  ui->set_cloud_sync_on_startup(true);

  std::mutex mu;
  std::condition_variable cv;
  bool load_started = false;
  bool release_load = false;
  bool save_started = false;
  bool release_save = false;

  hare::UserDirectoryResolution bound;
  bound.path = L"D:\\BgCloudTest";
  bound.origin = hare::UserDirectoryOrigin::kDefault;

  hare::SettingsRimeOps rime_ops;
  rime_ops.ensure_user_dir = [](std::string*) { return true; };
  rime_ops.initialize_rime = [](std::string*) { return true; };
  rime_ops.read_descriptors = [](const std::string&) {
    hare::DescriptorCatalogSnapshot snap;
    snap.ok = true;
    return snap;
  };
  rime_ops.finalize_rime = []() {};

  std::unique_ptr<hare::SettingsBindings> bindings;
  hare::SettingsSessionCallbacks sess_cbs;
  sess_cbs.on_route_changed = [&](const hare::SettingsRoute& r) {
    if (bindings)
      bindings->HandleRouteChanged(r);
  };
  sess_cbs.on_cloud_changed = [&](const hare::CloudSnapshot& s) {
    if (bindings)
      bindings->HandleCloudChanged(s);
  };
  sess_cbs.on_dirty_changed = [&](const std::set<hare::SettingsSection>& d) {
    if (bindings)
      bindings->HandleDirtyChanged(d);
  };
  sess_cbs.on_operation_changed = [&](const hare::SessionOperationState& op) {
    if (bindings)
      bindings->HandleOperationChanged(op);
  };

  hare::SettingsSession session(
      bound, std::move(rime_ops),
      [&](hare::SettingsRime*) {
        hare::CloudSettingsOps ops;
        ops.load_for_editing = [&]() {
          std::unique_lock<std::mutex> lk(mu);
          load_started = true;
          cv.notify_all();
          cv.wait(lk, [&]() { return release_load; });
          hare::SyncConfig cfg;
          cfg.backend = hare::SyncConfig::Backend::kS3;
          cfg.endpoint = "https://bg.example.r2.cloudflarestorage.com";
          cfg.bucket = "bg-bucket";
          cfg.prefix = "bg/";
          cfg.access_key = "saved-ak";
          cfg.secret_key = "saved-sk";
          return cfg;
        };
        ops.read_interval_minutes = []() { return 15u; };
        ops.read_sync_on_startup = []() { return false; };
        ops.has_cached_data_key = []() { return true; };
        ops.save_config_and_schedule = [&](const hare::SyncConfig&, unsigned,
                                           bool) {
          std::unique_lock<std::mutex> lk(mu);
          save_started = true;
          cv.notify_all();
          cv.wait(lk, [&]() { return release_save; });
          return true;
        };
        return ops;
      },
      std::move(sess_cbs));

  bindings = std::make_unique<hare::SettingsBindings>(
      ui, &session, hare::SettingsLocale::kZhCn,
      hare::SettingsPlatformCallbacks{});
  bindings->Attach();
  Check(session.Start([]() { return true; }, /*auto_load_cloud=*/false),
        "P1-1 session.Start failed");
  bindings->StartInitialCloudLoad();
  {
    std::unique_lock<std::mutex> lk(mu);
    Check(cv.wait_for(lk, std::chrono::seconds(5),
                      [&]() { return load_started; }),
          "P1-1 LoadAsync did not start");
  }
  // Navigate away BEFORE LoadAsync completes.
  ui->invoke_navigate(static_cast<int>(hare::SettingsSection::kGeneral), 0);
  Check(ui->get_active_section() ==
            static_cast<int>(hare::SettingsSection::kGeneral),
        "P1-1 navigate to General failed");
  {
    std::lock_guard<std::mutex> lk(mu);
    release_load = true;
    cv.notify_all();
  }
  Check(WaitDrain(session), "P1-1 LoadAsync drain timeout");
  // Non-Cloud footer must NOT be clobbered by background Cloud load.
  Check(std::string(ui->get_footer_status()).empty(),
        "P1-1 background Cloud load must not overwrite General footer");
  // Navigate back -> persisted fields MUST be present (not defaults!).
  ui->invoke_navigate(static_cast<int>(hare::SettingsSection::kCloudSync), 0);
  Check(ui->get_cloud_backend_index() == 2,
        "P1-1 persisted S3 backend missing after background load");
  Check(std::string(ui->get_cloud_endpoint()) ==
            "https://bg.example.r2.cloudflarestorage.com",
        "P1-1 persisted endpoint missing after background load");
  Check(std::string(ui->get_cloud_bucket()) == "bg-bucket",
        "P1-1 persisted bucket missing after background load");
  Check(std::string(ui->get_cloud_interval_text()) == "15",
        "P1-1 persisted interval missing after background load");
  Check(!ui->get_cloud_sync_on_startup(),
        "P1-1 persisted sync_on_startup missing after background load");
  Check(ui->get_cloud_has_access_key(),
        "P1-1 persisted has_access_key missing after background load");

  // Save in-flight while user navigates away -> secrets MUST still be wiped!
  ui->set_cloud_access_key("new-ak");
  ui->set_cloud_secret_key("new-sk");
  ui->set_cloud_dav_password("new-dp");
  ui->set_cloud_worker_token("new-wt");
  ui->invoke_cloud_draft_edited();
  ui->invoke_cloud_save();
  {
    std::unique_lock<std::mutex> lk(mu);
    Check(cv.wait_for(lk, std::chrono::seconds(5),
                      [&]() { return save_started; }),
          "P1-1 Cloud Save did not start");
  }
  ui->invoke_navigate(static_cast<int>(hare::SettingsSection::kGeneral), 0);
  {
    std::lock_guard<std::mutex> lk(mu);
    release_save = true;
    cv.notify_all();
  }
  Check(WaitDrain(session), "P1-1 Cloud Save drain timeout");
  Check(std::string(ui->get_cloud_access_key()).empty() &&
            std::string(ui->get_cloud_secret_key()).empty() &&
            std::string(ui->get_cloud_dav_password()).empty() &&
            std::string(ui->get_cloud_worker_token()).empty(),
        "P1-1 background Cloud Save completion must still wipe UI secrets");
  Check(!session.IsSectionDirty(hare::SettingsSection::kCloudSync),
        "P1-1 committed Cloud Save must clear dirty flag");
  Check(std::string(ui->get_footer_status()).empty(),
        "P1-1 background Cloud Save must not overwrite General footer");

  bindings.reset();
  session.Shutdown();
}

void RunPluginsComboBoxSyncTest(slint::ComponentHandle<SettingsApp> ui) {
  std::cout << "Running P2-3 Plugins ComboBox sync & revert test...\n";
  ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 3, 0);

  hare::SchemaCatalogResult cat;
  cat.ok = true;
  cat.schemas = {
      {"luna_pinyin", "朙月拼音", {}, 1},
      {"wanxiang_pro", "万象拼音", {}, 1},
  };
  auto make_ps = [](const std::string& sid) {
    hare::PluginSnapshot ps;
    ps.ok = true;
    ps.schema_id = sid;
    ps.target_filename = sid + ".custom.yaml";
    ps.source_sha256 = "sha-" + sid;
    ps.base_translators = {"lua_translator@*demo*T"};
    hare::SchemaSwitchInfo sw;
    sw.item_id = "sw:0";
    sw.kind = hare::SwitchKind::kBinary;
    sw.name = "ascii_mode";
    sw.states = {"中文", "英文"};
    sw.writable = true;
    ps.switches.push_back(sw);
    hare::LuaComponentInfo f;
    f.item_id = "lua:f:0";
    f.pipeline = hare::LuaPipelineKind::kFilter;
    f.module_name = "demo";
    f.subcomponent = "F";
    f.prescription = "lua_filter@*demo*F";
    f.enabled = true;
    f.writable = true;
    ps.lua_components.push_back(f);
    ps.symbol_snapshot.ok = true;
    ps.symbol_snapshot.schema_id = sid;
    ps.symbol_snapshot.modules_present = true;
    ps.symbol_snapshot.ownership = hare::SymbolOwnershipStatus::kAbsent;
    ps.symbol_snapshot.enabled = false;
    ps.symbol_snapshot.expand_key = "F8";
    return ps;
  };
  std::map<std::string, hare::PluginSnapshot> store;
  store["luna_pinyin"] = make_ps("luna_pinyin");
  store["wanxiang_pro"] = make_ps("wanxiang_pro");
  std::string applied_schema_id;

  hare::SettingsRimeOps rime_ops;
  rime_ops.ensure_user_dir = [](std::string*) { return true; };
  rime_ops.initialize_rime = [](std::string*) { return true; };
  rime_ops.read_schema_catalog = [&]() { return cat; };
  rime_ops.read_plugins = [&](const std::string& sid) { return store[sid]; };
  rime_ops.apply_plugins = [&](const hare::PluginApplyRequest& req) {
    applied_schema_id = req.schema_id;
    hare::PluginApplyResult r;
    r.code = hare::ConfigTransactionCode::kOk;
    r.refreshed_snapshot = store[req.schema_id];
    return r;
  };
  rime_ops.finalize_rime = []() {};

  hare::UserDirectoryResolution bound;
  bound.path = L"D:\\ComboTest";
  bound.origin = hare::UserDirectoryOrigin::kDefault;

  std::unique_ptr<hare::SettingsBindings> bindings;
  hare::SettingsSessionCallbacks sess_cbs;
  sess_cbs.on_route_changed = [&](const hare::SettingsRoute& r) {
    if (bindings)
      bindings->HandleRouteChanged(r);
  };
  sess_cbs.on_plugins_changed = [&](const hare::PluginsViewState& st) {
    if (bindings)
      bindings->HandlePluginsChanged(st);
  };
  sess_cbs.on_dirty_changed = [&](const std::set<hare::SettingsSection>& d) {
    if (bindings)
      bindings->HandleDirtyChanged(d);
  };
  sess_cbs.on_operation_changed = [&](const hare::SessionOperationState& op) {
    if (bindings)
      bindings->HandleOperationChanged(op);
  };

  hare::SettingsSession session(
      bound, std::move(rime_ops),
      [](hare::SettingsRime*) { return hare::CloudSettingsOps{}; },
      std::move(sess_cbs));
  bindings = std::make_unique<hare::SettingsBindings>(
      ui, &session, hare::SettingsLocale::kZhCn,
      hare::SettingsPlatformCallbacks{});
  bindings->Attach();
  Check(session.Start([]() { return true; }, /*auto_load_cloud=*/false),
        "P2-3 session.Start failed");
  ui->invoke_navigate(static_cast<int>(hare::SettingsSection::kPlugins), 0);
  Check(WaitDrain(session), "P2-3 plugins load drain timeout");
  Check(ui->get_plugins_schema_index() == 0,
        "P2-3 initial schema index must be 0");

  // Dirty schema A (switch) and simulate ComboBox selecting schema B.
  const int gen_before_sw = ui->get_plugins_sync_generation();
  ui->invoke_plugins_switch_value_selected("sw:0", 1);
  Check(session.Plugins().State().plugins_dirty,
        "P2-3 switch edit must dirty plugins");
  ui->set_plugins_schema_index(1);
  ui->invoke_plugins_schema_selected(1);
  Check(ui->get_plugins_switch_guard_open(),
        "P2-3 switch guard must open on dirty schema switch");
  Check(ui->get_plugins_schema_index() == 0,
        "P2-3 schema ComboBox must snap back to index 0 on guard");
  ui->invoke_plugins_switch_guard_stay();
  slint::platform::update_timers_and_animations();
  Check(ui->get_plugins_schema_index() == 0,
        "P2-3 schema ComboBox must stay at index 0 after Stay");
  // Discard reverts switch ComboBox model & increments sync generation.
  ui->invoke_plugins_discard();
  Check(ui->get_plugins_sync_generation() > gen_before_sw,
        "P2-3 sync_generation must increment on discard");
  if (auto sw_model = ui->get_plugins_switches()) {
    Check(sw_model->row_count() == 1 &&
              sw_model->row_data(0)->selected_index == 0,
          "P2-3 switch row selected_index must revert to 0 on discard");
  }

  // Read-only symbol expand key badge & jump callback to Shortcuts.
  Check(std::string(ui->get_plugins_symbols_key_label()) == "F8",
        "P2-3 symbols read-only key label must be F8");
  ui->invoke_plugins_open_shortcuts_symbol_key();
  Check(session.CurrentRoute().section == hare::SettingsSection::kShortcuts &&
            session.CurrentRoute().target_schema_id == "luna_pinyin" &&
            session.CurrentRoute().focus_item == "hk-symbol-expand",
        "P2-3 open-shortcuts-symbol-key must navigate to Shortcuts/hk-symbol-expand");
  ui->invoke_navigate(static_cast<int>(hare::SettingsSection::kPlugins), 0);
  Check(WaitDrain(session), "P2-3 return to plugins drain timeout");

  // Re-dirty schema A, attempt B -> Stay -> Apply must target schema A!
  ui->invoke_plugins_lua_toggled("lua:f:0", false);
  ui->set_plugins_schema_index(1);
  ui->invoke_plugins_schema_selected(1);
  ui->invoke_plugins_switch_guard_stay();
  Check(ui->get_plugins_schema_index() == 0,
        "P2-3 schema ComboBox index must still be 0 before Apply");
  ui->invoke_plugins_apply();
  Check(WaitDrain(session), "P2-3 apply drain timeout");
  Check(applied_schema_id == "luna_pinyin",
        "P2-3 Apply must target luna_pinyin, not wanxiang_pro");

  bindings.reset();
  session.Shutdown();
}

hare::CloudSnapshot MakeS3Fixture(const std::string& status_level = "ok",
                                  const std::string& status_code = "test_ok") {
  hare::CloudSnapshot s;
  s.loaded = true;
  s.projection = hare::CloudSnapshotProjection::kInitialLoad;
  s.backend = hare::SyncConfig::Backend::kS3;
  s.endpoint = "https://abc123456.r2.cloudflarestorage.com";
  s.bucket = "hare-sync-backup";
  s.prefix = "hare/";
  s.has_access_key = true;
  s.has_secret_key = true;
  s.has_data_key = true;
  s.interval_minutes = 30;
  s.sync_on_startup = true;
  s.installation_id = L"hare-win-a1b2c3d4";
  s.sync_dir = L"C:\\Users\\Demo\\AppData\\Roaming\\Hare\\sync\\hare-win-a1b2c3d4";
  s.status_level = status_level;
  s.status_code = status_code;
  return s;
}

hare::DictionarySnapshot MakePopulatedDictFixture() {
  hare::DictionarySnapshot d;
  d.loaded = true;
  d.dictionaries = {"luna_pinyin", "terra_pinyin", "wanxiang_pro"};
  d.selected_dict = "luna_pinyin";
  d.sync_dir = L"C:\\Users\\Demo\\AppData\\Roaming\\Hare\\sync\\hare-win-a1b2c3d4";
  d.has_result = true;
  d.last_ok = true;
  d.last_operation = hare::DictionaryOperationKind::kBackup;
  d.last_status_code = "dict_backup_ok";
  d.last_snapshot_path =
      L"C:\\Users\\Demo\\AppData\\Roaming\\Hare\\sync\\hare-win-a1b2c3d4\\luna_pinyin.userdb.txt";
  return d;
}

void CaptureShot(SettingsApp& ui,
                 HeadlessWindowAdapter* adapter,
                 const std::filesystem::path& out_dir,
                 const std::string& filename,
                 uint32_t logical_w,
                 uint32_t logical_h = 760) {
  constexpr float kScale = 1.5f;
  const uint32_t pw = static_cast<uint32_t>(std::lround(logical_w * kScale));
  const uint32_t ph = static_cast<uint32_t>(std::lround(logical_h * kScale));
  adapter->Configure(pw, ph, kScale);
  std::vector<slint::Rgb8Pixel> frame;
  adapter->RenderTo(&frame);
  // Wait for Slint/Fluent transition animations to settle before capturing so
  // pixel comparisons are deterministic across runs and architectures.
  adapter->SettleAndRenderTo(&frame);
  Check(HasNonTrivialVariance(frame), "Blank screenshot: " + filename);
  const auto full = out_dir / filename;
  Check(SaveRgb8Png(full, pw, ph, frame), "Failed saving: " + full.string());
  std::cout << "[SHOT] " << full.string() << " (" << pw << "x" << ph << ")\n";

  if (!g_baseline_ctx) {
    return;
  }
  const auto baseline_path = g_baseline_ctx->baselines_dir / filename;
  if (g_baseline_ctx->update_baselines) {
    Check(SaveRgb8Png(baseline_path, pw, ph, frame),
          "Failed saving baseline: " + baseline_path.string());
    const std::string sha = ComputeFileSha256Hex(baseline_path);
    Check(!sha.empty(), "Failed hashing baseline: " + baseline_path.string());
    g_baseline_ctx->captured.push_back(BaselineRecord{filename, pw, ph, sha});
    std::cout << "[BASELINE-UPDATED] " << filename << " sha256="
              << sha.substr(0, 12) << "...\n";
    return;
  }

  g_baseline_ctx->captured.push_back(BaselineRecord{filename, pw, ph, {}});
  const auto diff_dir = out_dir / "diffs";
  if (!std::filesystem::is_regular_file(baseline_path)) {
    std::filesystem::create_directories(diff_dir);
    SaveRgb8Png(diff_dir / (ShotStem(filename) + ".actual.png"), pw, ph, frame);
    Check(false, "Missing baseline PNG: " + baseline_path.string());
    return;
  }

  uint32_t exp_w = 0, exp_h = 0;
  std::vector<slint::Rgb8Pixel> exp_rgb;
  if (!LoadRgb8Png(baseline_path, &exp_w, &exp_h, &exp_rgb)) {
    std::filesystem::create_directories(diff_dir);
    SaveRgb8Png(diff_dir / (ShotStem(filename) + ".actual.png"), pw, ph, frame);
    Check(false, "Failed decoding baseline PNG: " + baseline_path.string());
    return;
  }

  const auto it = g_baseline_ctx->manifest.find(filename);
  if (it == g_baseline_ctx->manifest.end()) {
    Check(false, "Baseline missing from baseline-manifest.json: " + filename);
  } else {
    const std::string actual_sha = ComputeFileSha256Hex(baseline_path);
    Check(it->second.width == exp_w && it->second.height == exp_h &&
              it->second.sha256 == actual_sha,
          "Baseline integrity mismatch against manifest for " + filename);
  }

  const auto cmp = CompareRgb8Frames(exp_w, exp_h, exp_rgb, pw, ph, frame);
  if (!cmp.matched) {
    const bool wrote = WriteDiffTriplet(diff_dir, filename, exp_w, exp_h,
                                        exp_rgb, pw, ph, frame, cmp);
    Check(false,
          "Baseline pixel mismatch for " + filename + ": size_mismatch=" +
              (cmp.size_mismatch ? "true" : "false") +
              " mismatched_pixels=" + std::to_string(cmp.mismatched_pixels) +
              " max_channel_delta=" + std::to_string(cmp.max_channel_delta) +
              " diff_triplet_written=" + (wrote ? "true" : "false"));
  } else {
    std::cout << "[BASELINE-OK] " << filename << " (0px diff)\n";
  }
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
  const std::filesystem::path repo_root = ResolveRepoRoot();
#ifdef _WIN64
  const wchar_t* kArchSubdir = L"x64";
#else
  const wchar_t* kArchSubdir = L"Win32";
#endif
  std::filesystem::path out_dir =
      repo_root / L".temp" / L"settings-slint" / kArchSubdir;
  BaselineContext baseline_ctx;
  baseline_ctx.baselines_dir =
      repo_root / L"test" / L"TestSettingsSlint" / L"baselines";
  for (int i = 1; i < argc; ++i) {
    const std::wstring arg(argv[i]);
    if ((arg == L"--out" || arg == L"--out-dir") && i + 1 < argc) {
      out_dir = argv[++i];
    } else if (arg == L"--baselines" && i + 1 < argc) {
      baseline_ctx.baselines_dir = argv[++i];
    } else if (arg == L"--update-baselines") {
      baseline_ctx.update_baselines = true;
    }
  }
  if (!baseline_ctx.update_baselines) {
    std::string merr;
    baseline_ctx.manifest_ok = ParseBaselineManifest(
        baseline_ctx.baselines_dir / L"baseline-manifest.json",
        &baseline_ctx.manifest, &merr);
    Check(baseline_ctx.manifest_ok, merr);
  }
  g_baseline_ctx = &baseline_ctx;

  const HRESULT co_hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  Check(SUCCEEDED(co_hr), "CoInitializeEx failed");

  HeadlessWindowAdapter* adapter = nullptr;
  slint::platform::set_platform(std::make_unique<HeadlessPlatform>(&adapter));

  RunPreviewAdapterUnitTests();
  RunDropTargetUnitTests(out_dir);
  RunLocalizationUnitTests();
  RunBaselineComparatorSelfTest(out_dir);

  // Phase 2/5 hotkey capture canonicalization unit tests.
  Check(hare::FormatCapturedRimeHotkey(true, false, false, "`") ==
            "Control+grave",
        "Ctrl+` must format as Control+grave");
  Check(hare::FormatCapturedRimeHotkey(true, false, true, "~") ==
            "Control+Shift+asciitilde",
        "Ctrl+Shift+~ must preserve exact Shift symbol as Control+Shift+asciitilde");
  Check(hare::FormatCapturedRimeHotkey(true, false, false, ".") ==
            "Control+period",
        "Ctrl+. must format as Control+period");
  Check(hare::FormatCapturedRimeHotkey(false, false, true, "\t") == "Shift+Tab",
        "Shift+Tab must format as Shift+Tab");
  Check(hare::FormatCapturedRimeHotkey(false, false, false, "\x1B") == "Escape",
        "Escape must format as Escape");
  Check(hare::FormatCapturedRimeHotkey(false, false, false, "\n") == "Return",
        "Return must format as Return");
  Check(hare::FormatCapturedRimeHotkey(false, false, false, "\xEF\x9C\x87") ==
            "F4",
        "Slint F4 must format as F4");
  Check(hare::FormatCapturedRimeHotkey(false, true, false, " ") == "Alt+space",
        "Alt+space must format as Alt+space");
  Check(hare::FormatCapturedRimeHotkey(true, false, false, "A") == "Control+a",
        "Ctrl+A must lowercase base key");
  Check(hare::FormatCapturedRimeHotkey(false, false, false, "").empty(),
        "Empty key capture must return empty");
  {
    const auto p_num = hare::ParseShortcutKey(
        "Control+Shift+3", hare::ShortcutKeyPurpose::kAccept);
    Check(p_num.ok, "ParseShortcutKey Control+Shift+3");
    const auto pair3 = hare::GetShortcutCompatibilityPair(p_num.key);
    Check(pair3.alternate.has_value() &&
              pair3.alternate->canonical == "Control+Shift+numbersign",
          "Control+Shift+3 compat pair must be Control+Shift+numbersign");
    const auto p_tab =
        hare::ParseShortcutKey("Shift+Tab", hare::ShortcutKeyPurpose::kAccept);
    Check(p_tab.ok, "ParseShortcutKey Shift+Tab");
    const auto pair_tab = hare::GetShortcutCompatibilityPair(p_tab.key);
    Check(pair_tab.alternate.has_value() &&
              pair_tab.alternate->canonical == "ISO_Left_Tab",
          "Shift+Tab compat pair must be ISO_Left_Tab");
  }

  {
    weasel::PreviewRenderer d2d_renderer;
    const auto p96 = hare::RenderPhase0SamplePreview(false, 96, d2d_renderer);
    Check(p96.ok && p96.width > 0 && p96.height > 0,
          "96 DPI Direct2D preview check failed");
    slint::Image img;
    std::string err;
    Check(hare::PresentPreviewImage(p96, &img, &err),
          "PresentPreviewImage failed: " + err);

    auto ui = SettingsApp::create();
    Check(adapter != nullptr, "HeadlessWindowAdapter missing");

    // 1. p1_cloud_populated_920_light_zhCN.png (S3 + saved secret placeholders)
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 0, 0);
    hare::ApplyCloudSnapshotToUi(*ui, MakeS3Fixture("ok", "test_ok"),
                                 hare::SettingsLocale::kZhCn);
    CaptureShot(*ui, adapter, out_dir, "p1_cloud_populated_920_light_zhCN.png",
                920);

    // 2. p1_cloud_populated_920_dark_zhCN.png (WebDAV dark mode)
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, true, 0, 0);
    auto dav = MakeS3Fixture("ok", "saved");
    dav.backend = hare::SyncConfig::Backend::kWebDav;
    dav.dav_url = "https://dav.jianguoyun.com/dav/hare/";
    dav.dav_username = "demo@example.com";
    dav.has_dav_password = true;
    hare::ApplyCloudSnapshotToUi(*ui, dav, hare::SettingsLocale::kZhCn);
    CaptureShot(*ui, adapter, out_dir, "p1_cloud_populated_920_dark_zhCN.png",
                920);

    // 3. p1_cloud_compact_680_light_zhCN.png (Compact top nav + stacked S3)
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 0, 0);
    hare::ApplyCloudSnapshotToUi(*ui, MakeS3Fixture("", ""),
                                 hare::SettingsLocale::kZhCn);
    CaptureShot(*ui, adapter, out_dir, "p1_cloud_compact_680_light_zhCN.png",
                680);

    // 4. p1_cloud_wide_1280_light_enUS.png (en-US wide expansion)
    ResetUiState(*ui, hare::SettingsLocale::kEnUs, false, 0, 0);
    hare::ApplyCloudSnapshotToUi(*ui, MakeS3Fixture("ok", "sync_ok"),
                                 hare::SettingsLocale::kEnUs);
    CaptureShot(*ui, adapter, out_dir, "p1_cloud_wide_1280_light_enUS.png",
                1280);

    // 5. p1_cloud_error_recovery_920_light_zhCN.png (Recovery banner + pw err)
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 0, 0);
    auto rec = MakeS3Fixture("recovery", "sync_unsupported_snapshot_format");
    rec.has_data_key = false;
    hare::ApplyCloudSnapshotToUi(*ui, rec, hare::SettingsLocale::kZhCn);
    ui->set_cloud_password_error(true);
    ui->set_cloud_password_error_text(
        hare::LocalizedCloudStatusText(hare::SettingsLocale::kZhCn, "key_short")
            .c_str());
    CaptureShot(*ui, adapter, out_dir,
                "p1_cloud_error_recovery_920_light_zhCN.png", 920);

    // 6. p1_dict_populated_920_light_zhCN.png (Selected + backup path card)
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 2, 1);
    hare::ApplyDictionarySnapshotToUi(*ui, MakePopulatedDictFixture(),
                                      hare::SettingsLocale::kZhCn);
    CaptureShot(*ui, adapter, out_dir, "p1_dict_populated_920_light_zhCN.png",
                920);

    // 7. p1_dict_empty_680_dark_zhCN.png (Empty catalog, Restore enabled!)
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, true, 2, 1);
    hare::DictionarySnapshot empty_d;
    empty_d.loaded = true;
    empty_d.sync_dir =
        L"C:\\Users\\Demo\\AppData\\Roaming\\Hare\\sync\\hare-win-a1b2c3d4";
    hare::ApplyDictionarySnapshotToUi(*ui, empty_d,
                                      hare::SettingsLocale::kZhCn);
    CaptureShot(*ui, adapter, out_dir, "p1_dict_empty_680_dark_zhCN.png", 680);

    // 8. p1_dict_confirm_920_light_zhCN.png (Inline import confirm + dirty dot)
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 2, 1);
    auto conf_d = MakePopulatedDictFixture();
    conf_d.has_result = false;
    conf_d.pending_confirm = hare::DictionaryPendingConfirmation{
        hare::DictionaryOperationKind::kImport, "luna_pinyin",
        L"D:\\Backup\\luna_pinyin_export.txt"};
    hare::ApplyDictionarySnapshotToUi(*ui, conf_d, hare::SettingsLocale::kZhCn);
    hare::ApplyDirtyStateToUi(
        *ui,
        {hare::SettingsSection::kCloudSync, hare::SettingsSection::kAppearance},
        hare::SettingsLocale::kZhCn);
    CaptureShot(*ui, adapter, out_dir, "p1_dict_confirm_920_light_zhCN.png",
                920);

    // 9. p1_shell_close_modal_920_dark_zhCN.png (Multi-tab dirty close modal)
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, true, 0, 0);
    hare::ApplyCloudSnapshotToUi(*ui, MakeS3Fixture("", ""),
                                 hare::SettingsLocale::kZhCn);
    hare::ApplyDirtyStateToUi(
        *ui,
        {hare::SettingsSection::kCloudSync, hare::SettingsSection::kSchemas,
         hare::SettingsSection::kGeneral},
        hare::SettingsLocale::kZhCn);
    ui->set_close_modal_visible(true);
    CaptureShot(*ui, adapter, out_dir,
                "p1_shell_close_modal_920_dark_zhCN.png", 920);

    // -----------------------------------------------------------------------
    // Phase 2 fixtures & 7 required screenshots (#10-#16)
    // -----------------------------------------------------------------------
    auto make_schemas_fixture = []() {
      hare::SchemasViewState st;
      st.loaded = true;
      st.user_dir = L"C:\\Users\\Demo\\AppData\\Roaming\\Hare";
      st.fix_schema_list_order = true;
      st.enabled_schema_ids = {"luna_pinyin", "wanxiang_pro"};
      st.hotkeys = {"Control+grave", "Control+Shift+grave", "F4"};
      st.page_size = 5;
      hare::SwitcherSchemaItem s1;
      s1.schema_id = "luna_pinyin";
      s1.name = "朙月拼音";
      s1.selected = true;
      s1.configured_order = 0;
      s1.version = "2024.08";
      s1.author = "Rime";
      s1.description = "Classic Mandarin pinyin input schema.";
      hare::SwitcherSchemaItem s2;
      s2.schema_id = "wanxiang_pro";
      s2.name = "万象拼音 Pro";
      s2.selected = true;
      s2.configured_order = 1;
      s2.effective_page_size = 9;
      hare::SwitcherSchemaItem s3;
      s3.schema_id = "terra_pinyin";
      s3.name = "地球拼音";
      s3.selected = false;
      s3.configured_order = -1;
      st.all_schemas = {s1, s2, s3};
      hare::SchemaPageSizeOverride ov;
      ov.schema_id = "wanxiang_pro";
      ov.schema_name = "万象拼音 Pro";
      ov.effective_page_size = 9;
      st.page_size_overrides.push_back(ov);
      st.sync_page_size_schemas.insert("wanxiang_pro");
      hare::ExternalToolInfo t1;
      t1.tool_id = "official_weasel";
      t1.display_name = "WeaselDeployer";
      t1.launch_token = "tok_demo_01";
      t1.executable_path = L"C:\\Program Files (x86)\\Rime\\weasel\\WeaselDeployer.exe";
      t1.target_directory = L"C:\\Users\\Demo\\AppData\\Roaming\\Rime";
      t1.relation = hare::ExternalToolDirectoryRelation::kDifferentFromHare;
      t1.requires_confirmation = true;
      hare::ExternalToolInfo t2;
      t2.tool_id = "weasel_tune";
      t2.display_name = "WeaselTune";
      t2.launch_token = "tok_demo_02";
      t2.executable_path = L"E:\\Tools\\WeaselTune\\WeaselTune.exe";
      t2.target_directory = L"C:\\Users\\Demo\\AppData\\Roaming\\Hare";
      t2.relation = hare::ExternalToolDirectoryRelation::kSameAsHare;
      t2.requires_confirmation = false;
      st.tool_catalog.tools = {t1, t2};
      return st;
    };

    auto make_plugins_fixture = []() {
      hare::PluginsViewState st;
      st.loaded = true;
      st.schemas = {
          {"luna_pinyin_very_long_display_variant",
           "朙月拼音（长名称省略验证版）", {}, 1},
          {"wanxiang_pro", "万象拼音 Pro", {}, 1},
      };
      st.selected_schema_id = "luna_pinyin_very_long_display_variant";
      st.selected_schema_name = "朙月拼音（长名称省略验证版）";
      st.target_filename = "luna_pinyin.custom.yaml";
      st.symbol_snapshot.ok = true;
      st.symbol_snapshot.modules_present = true;
      st.symbol_snapshot.ownership = hare::SymbolOwnershipStatus::kManaged;
      st.symbol_snapshot.enabled = true;
      st.symbol_snapshot.expand_key = "F8";
      st.symbols_enabled = true;
      st.symbols_expand_key = "F8";
      st.symbols_editable = true;
      st.plugins_editable = true;

      hare::SchemaSwitchInfo sw1;
      sw1.item_id = "sw:0";
      sw1.kind = hare::SwitchKind::kBinary;
      sw1.name = "ascii_mode";
      sw1.states = {"中文", "英文"};
      sw1.writable = true;
      hare::SchemaSwitchInfo sw2;
      sw2.item_id = "sw:1";
      sw2.kind = hare::SwitchKind::kBinary;
      sw2.name = "simplification";
      sw2.states = {"汉字", "漢字"};
      sw2.has_custom_reset_override = true;
      sw2.has_reset = true;
      sw2.reset = 1;
      sw2.writable = true;
      st.filtered_switches = {sw1, sw2};

      hare::LuaComponentInfo l1;
      l1.item_id = "lua:p:0";
      l1.pipeline = hare::LuaPipelineKind::kProcessor;
      l1.module_name = "wanxiang.super_sequence";
      l1.subcomponent = "P";
      l1.prescription = "lua_processor@*wanxiang.super_sequence*P";
      l1.enabled = true;
      l1.writable = true;
      l1.has_paired_component = true;
      hare::LuaComponentInfo l2;
      l2.item_id = "lua:f:0";
      l2.pipeline = hare::LuaPipelineKind::kFilter;
      l2.module_name = "wanxiang.super_sequence";
      l2.subcomponent = "F";
      l2.prescription = "lua_filter@*wanxiang.super_sequence*F";
      l2.enabled = true;
      l2.writable = true;
      l2.has_paired_component = true;
      hare::LuaComponentInfo l3;
      l3.item_id = "lua:t:0";
      l3.pipeline = hare::LuaPipelineKind::kTranslator;
      l3.module_name = "date_translator";
      l3.prescription = "lua_translator@*date_translator";
      l3.enabled = true;
      l3.writable = false;
      l3.ownership = hare::PluginItemOwnership::kReadOnlyConditional;
      st.filtered_lua_components = {l1, l2, l3};
      st.expanded_lua_ids.insert("lua:f:0");
      st.count_switch = 2;
      st.count_processor = 1;
      st.count_filter = 1;
      st.count_translator = 1;
      st.count_all = 5;
      return st;
    };

    // 10. p2_schemas_populated_920_light_zhCN.png
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 2, 0);
    hare::ApplySchemasStateToUi(*ui, make_schemas_fixture(),
                                hare::SettingsLocale::kZhCn, true);
    CaptureShot(*ui, adapter, out_dir,
                "p2_schemas_populated_920_light_zhCN.png", 920);

    // 11. p2_schemas_compact_680_light_zhCN.png
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 2, 0);
    hare::ApplySchemasStateToUi(*ui, make_schemas_fixture(),
                                hare::SettingsLocale::kZhCn, true);
    CaptureShot(*ui, adapter, out_dir, "p2_schemas_compact_680_light_zhCN.png",
                680);

    // 12. p2_schemas_dirty_guard_920_dark_zhCN.png
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, true, 2, 0);
    auto sc_dirty = make_schemas_fixture();
    sc_dirty.dirty = true;
    sc_dirty.redeploy_guard_open = true;
    sc_dirty.pending_tool_launch = sc_dirty.tool_catalog.tools.front();
    hare::ApplyDirtyStateToUi(*ui, {hare::SettingsSection::kSchemas},
                              hare::SettingsLocale::kZhCn);
    hare::ApplySchemasStateToUi(*ui, sc_dirty, hare::SettingsLocale::kZhCn,
                                true);
    CaptureShot(*ui, adapter, out_dir,
                "p2_schemas_dirty_guard_920_dark_zhCN.png", 920);

    // 13. p2_schemas_wide_1280_light_zhTW.png
    ResetUiState(*ui, hare::SettingsLocale::kZhTw, false, 2, 0);
    auto sc_tw = make_schemas_fixture();
    sc_tw.detail_schema_id = "luna_pinyin";
    hare::ApplySchemasStateToUi(*ui, sc_tw, hare::SettingsLocale::kZhTw, true);
    CaptureShot(*ui, adapter, out_dir, "p2_schemas_wide_1280_light_zhTW.png",
                1280);

    // 14. p2_plugins_populated_920_light_zhCN.png
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 3, 0);
    hare::ApplyPluginsStateToUi(*ui, make_plugins_fixture(),
                                hare::SettingsLocale::kZhCn, true);
    CaptureShot(*ui, adapter, out_dir,
                "p2_plugins_populated_920_light_zhCN.png", 920);

    // 15. p2_plugins_conflict_920_dark_zhCN.png
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, true, 3, 0);
    auto pl_conf = make_plugins_fixture();
    pl_conf.dirty = true;
    pl_conf.symbols_readonly_by_conflict = true;
    pl_conf.symbols_conflict_owner = "plugins";
    pl_conf.symbols_editable = false;
    pl_conf.paired_warning = true;
    pl_conf.pending_schema_switch = "wanxiang_pro";
    hare::ApplyDirtyStateToUi(*ui, {hare::SettingsSection::kPlugins},
                              hare::SettingsLocale::kZhCn);
    hare::ApplyPluginsStateToUi(*ui, pl_conf, hare::SettingsLocale::kZhCn,
                                true);
    CaptureShot(*ui, adapter, out_dir, "p2_plugins_conflict_920_dark_zhCN.png",
                920);

    // 16. p2_plugins_compact_680_light_enUS.png
    ResetUiState(*ui, hare::SettingsLocale::kEnUs, false, 3, 0);
    hare::ApplyPluginsStateToUi(*ui, make_plugins_fixture(),
                                hare::SettingsLocale::kEnUs, true);
    CaptureShot(*ui, adapter, out_dir, "p2_plugins_compact_680_light_enUS.png",
                680);

    // 17. p2_schemas_tools_920_light_zhCN.png (Row 3 Dict + External Tools + inline confirm)
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 2, 0);
    auto sc_tools = make_schemas_fixture();
    sc_tools.pending_tool_launch = sc_tools.tool_catalog.tools.front();
    hare::ApplySchemasStateToUi(*ui, sc_tools, hare::SettingsLocale::kZhCn,
                                true);
    adapter->Configure(1380, 1140, 1.5f);
    {
      std::vector<slint::Rgb8Pixel> warm;
      adapter->RenderTo(&warm);
    }
    ui->invoke_scroll_workspace_to_bottom();
    CaptureShot(*ui, adapter, out_dir, "p2_schemas_tools_920_light_zhCN.png",
                920);

    // 18. p2_schemas_tools_680_dark_zhCN.png (680px dark Row 3 wrapped dirs + badges)
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, true, 2, 0);
    hare::ApplySchemasStateToUi(*ui, make_schemas_fixture(),
                                hare::SettingsLocale::kZhCn, true);
    adapter->Configure(1020, 1140, 1.5f);
    {
      std::vector<slint::Rgb8Pixel> warm;
      adapter->RenderTo(&warm);
    }
    ui->invoke_scroll_workspace_to_bottom();
    CaptureShot(*ui, adapter, out_dir, "p2_schemas_tools_680_dark_zhCN.png",
                680);

    // 19. p2_plugins_lua_expanded_920_light_zhCN.png (Switches & Lua + paired-warn + long wrap)
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 3, 0);
    auto pl_exp = make_plugins_fixture();
    pl_exp.paired_warning = true;
    pl_exp.filtered_lua_components[1].prescription =
        "lua_filter@*wanxiang.super_sequence_pro_extended_pipeline_namespace*F_primary_fallback_ordering_filter_with_context_weight_and_long_display_check";
    pl_exp.expanded_lua_ids.insert("lua:f:0");
    hare::ApplyPluginsStateToUi(*ui, pl_exp, hare::SettingsLocale::kZhCn, true);
    adapter->Configure(1380, 1140, 1.5f);
    {
      std::vector<slint::Rgb8Pixel> warm;
      adapter->RenderTo(&warm);
    }
    ui->invoke_scroll_workspace_to_bottom();
    CaptureShot(*ui, adapter, out_dir,
                "p2_plugins_lua_expanded_920_light_zhCN.png", 920);

    // Interactive SettingsBindings tests (P1-1, P2-3)
    RunBackgroundTabCloudTest(ui);
    RunPluginsComboBoxSyncTest(ui);

    // ------------------------------------------------------------------
    // Phase 3 unit tests: Checkerboard, DecodePngBytes, is_drop_eligible
    // ------------------------------------------------------------------
    {
      const auto cb_light = hare::MakeCheckerboardTileImage(false);
      const auto cb_dark = hare::MakeCheckerboardTileImage(true);
      Check(cb_light.size().width == 16 && cb_light.size().height == 16,
            "Checkerboard light tile must be 16x16");
      Check(cb_dark.size().width == 16 && cb_dark.size().height == 16,
            "Checkerboard dark tile must be 16x16");

      // SettingsDropTarget is_drop_eligible gate
      const auto drop_probe = out_dir / L"p3_drop_probe.png";
      std::filesystem::create_directories(out_dir);
      {
        std::ofstream f(drop_probe, std::ios::binary | std::ios::trunc);
        f << "probe";
      }
      struct SingleDropObj final : public IDataObject {
        std::atomic<LONG> refs{1};
        std::wstring path;
        explicit SingleDropObj(std::wstring p) : path(std::move(p)) {}
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
          if (riid == IID_IUnknown || riid == IID_IDataObject) {
            *ppv = this;
            AddRef();
            return S_OK;
          }
          *ppv = nullptr;
          return E_NOINTERFACE;
        }
        ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
        ULONG STDMETHODCALLTYPE Release() override {
          ULONG r = --refs;
          if (!r) delete this;
          return r;
        }
        HRESULT STDMETHODCALLTYPE GetData(FORMATETC* fmt, STGMEDIUM* med) override {
          if (!fmt || !med || fmt->cfFormat != CF_HDROP) return DV_E_FORMATETC;
          const size_t bytes =
              sizeof(DROPFILES) + (path.size() + 2u) * sizeof(wchar_t);
          HGLOBAL h = ::GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
          if (!h) return E_OUTOFMEMORY;
          auto* df = static_cast<DROPFILES*>(::GlobalLock(h));
          df->pFiles = sizeof(DROPFILES);
          df->fWide = TRUE;
          auto* dst = reinterpret_cast<wchar_t*>(
              reinterpret_cast<uint8_t*>(df) + sizeof(DROPFILES));
          std::memcpy(dst, path.c_str(), path.size() * sizeof(wchar_t));
          ::GlobalUnlock(h);
          med->tymed = TYMED_HGLOBAL;
          med->hGlobal = h;
          med->pUnkForRelease = nullptr;
          return S_OK;
        }
        HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC*) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC*) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD, IEnumFORMATETC**) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return E_NOTIMPL; }
      };

      bool eligible = false;
      int dropped_count = 0;
      hare::SettingsDropCallbacks dcb;
      dcb.is_drop_eligible = [&]() { return eligible; };
      dcb.on_file_dropped = [&](const std::filesystem::path&) { ++dropped_count; };
      ComPtr<hare::SettingsDropTarget> dt;
      dt.Attach(new hare::SettingsDropTarget(std::move(dcb)));
      ComPtr<IDataObject> obj;
      obj.Attach(new SingleDropObj(drop_probe.wstring()));
      DWORD eff = DROPEFFECT_COPY;
      dt->DragEnter(obj.Get(), 0, {0, 0}, &eff);
      Check(eff == DROPEFFECT_NONE, "Ineligible drop target must reject DragEnter");
      eff = DROPEFFECT_COPY;
      dt->Drop(obj.Get(), 0, {0, 0}, &eff);
      Check(eff == DROPEFFECT_NONE && dropped_count == 0,
            "Ineligible drop target must reject Drop");
      eligible = true;
      eff = DROPEFFECT_COPY;
      dt->DragEnter(obj.Get(), 0, {0, 0}, &eff);
      Check(eff == DROPEFFECT_COPY, "Eligible drop target must accept DragEnter");
      eff = DROPEFFECT_COPY;
      dt->Drop(obj.Get(), 0, {0, 0}, &eff);
      Check(eff == DROPEFFECT_COPY && dropped_count == 1,
            "Eligible drop target must invoke Drop callback");
    }

    // ------------------------------------------------------------------
    // Phase 3 interactive Appearance SyncedComboBox + Background tab test
    // ------------------------------------------------------------------
    {
      hare::StyleSettingsSnapshot ap_base;
      ap_base.ok = true;
      ap_base.weasel_custom_sha256 = "sha-p3-ui";
      ap_base.values.color_scheme = "aqua";
      ap_base.values.font_face = "Microsoft YaHei UI";
      ap_base.values.font_point = 14;
      ap_base.schemes = {{"aqua", "Aqua", "", "", "", "", ""},
                         {"nord", "Nord", "", "", "", "", ""}};
      hare::SettingsRimeOps ops;
      ops.ensure_user_dir = [](std::string*) { return true; };
      ops.initialize_rime = [](std::string*) { return true; };
      ops.read_appearance_settings = [&]() { return ap_base; };
      ops.resolve_appearance_preview = [&](const hare::AppearancePreviewRequest& req) {
        hare::StylePreviewSnapshot s;
        s.ok = true;
        s.sequence = req.sequence;
        s.resolved_scheme_id = "aqua";
        return s;
      };
      ops.validate_shortcut_key = [](const std::string& raw,
                                         hare::ShortcutKeyPurpose purpose) {
        hare::ShortcutKeyResolver ext;
        ext.get_keycode_by_name = [](const char* name) -> int {
          return (name && std::string(name) == "XF86Launch1") ? 0x1008FF41 : 0;
        };
        ext.get_key_name = [](int kc) -> const char* {
          return (kc == 0x1008FF41) ? "XF86Launch1" : nullptr;
        };
        if (raw.find("XF86Launch1") != std::string::npos) {
          return hare::ParseShortcutKey(raw, purpose, &ext);
        }
        hare::ShortcutKeyParseResult res;
        res.ok = false;
        res.code = "unknown_key";
        res.diagnostic = "Unknown extended key";
        return res;
      };
      ops.finalize_rime = []() {};
      hare::UserDirectoryResolution bound;
      bound.path = L"D:\\FakeP3";
      bound.origin = hare::UserDirectoryOrigin::kDefault;
      std::unique_ptr<hare::SettingsBindings> bindings;
      hare::SettingsSessionCallbacks scbs;
      scbs.disable_preview_renderers_for_test = true;
      scbs.on_appearance_changed = [&](const hare::AppearanceViewState& st) {
        if (bindings) bindings->HandleAppearanceChanged(st);
      };
      scbs.on_skins_changed = [&](const hare::SkinsViewState& st) {
        if (bindings) bindings->HandleSkinsChanged(st);
      };
      scbs.on_skin_preview_frame_updated = [&](const hare::SkinsViewState& st) {
        if (bindings) bindings->HandleSkinPreviewFrameUpdated(st);
      };
      scbs.on_route_changed = [&](const hare::SettingsRoute& r) {
        if (bindings) bindings->HandleRouteChanged(r);
      };
      scbs.on_dirty_changed = [&](const std::set<hare::SettingsSection>& d) {
        if (bindings) bindings->HandleDirtyChanged(d);
      };
      scbs.on_operation_changed = [&](const hare::SessionOperationState& op) {
        if (bindings) bindings->HandleOperationChanged(op);
      };
      hare::SettingsSession session(
          bound, std::move(ops),
          [](hare::SettingsRime*) { return hare::CloudSettingsOps{}; },
          std::move(scbs));
      bindings = std::make_unique<hare::SettingsBindings>(
          ui, &session, hare::SettingsLocale::kZhCn,
          hare::SettingsPlatformCallbacks{});
      bindings->Attach();
      Check(session.Start([]() { return true; }, false), "P3 session start");

      // Background tab completion test: trigger load, immediately leave to General
      session.Appearance().EnsureLoaded();
      session.Navigate({hare::SettingsSection::kGeneral,
                        hare::SettingsSubview::kNone});
      ui->set_footer_status("KEEP_ME");
      Check(WaitDrain(session), "P3 bg appearance load drain");
      Check(ui->get_ap_scheme_count() == 2,
            "P3 background-tab appearance load must project scheme count");
      Check(std::string(ui->get_footer_status()) == "KEEP_ME",
            "P3 background-tab appearance load must not overwrite footer");

      // SyncedComboBox snap-back on DiscardDraft()
      session.Navigate({hare::SettingsSection::kAppearance,
                        hare::SettingsSubview::kNone});
      ui->set_ap_light_scheme_index(1);
      ui->invoke_ap_light_scheme_selected(1);
      Check(ui->get_ap_light_scheme_index() == 1, "Select Nord index 1");
      ui->invoke_ap_discard();
      Check(ui->get_ap_light_scheme_index() == 0,
            "SyncedComboBox must snap back to index 0 (Aqua) on DiscardDraft");

      // P2-4: Zero WIC thumbnail decode during 10 APNG frame ticks
      {
        const auto& sample_apng_png = hare::RenderPhase0SamplePreview(
            false, 96, d2d_renderer);
        std::vector<uint8_t> png_bytes;
        {
          ComPtr<IWICImagingFactory> wic;
          ComPtr<IStream> mem_stream;
          ComPtr<IWICBitmapEncoder> enc;
          ComPtr<IWICBitmapFrameEncode> frm;
          if (SUCCEEDED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                           CLSCTX_INPROC_SERVER,
                                           IID_PPV_ARGS(&wic))) &&
              SUCCEEDED(::CreateStreamOnHGlobal(nullptr, TRUE, &mem_stream)) &&
              SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr,
                                           &enc)) &&
              SUCCEEDED(enc->Initialize(mem_stream.Get(),
                                        WICBitmapEncoderNoCache)) &&
              SUCCEEDED(enc->CreateNewFrame(&frm, nullptr)) &&
              SUCCEEDED(frm->Initialize(nullptr)) &&
              SUCCEEDED(frm->SetSize(32, 32))) {
            WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
            frm->SetPixelFormat(&pf);
            std::vector<uint8_t> px(32u * 32u * 4u, 200u);
            frm->WritePixels(32, 32 * 4, static_cast<UINT>(px.size()), px.data());
            frm->Commit();
            enc->Commit();
            STATSTG stg{};
            if (SUCCEEDED(mem_stream->Stat(&stg, STATFLAG_NONAME))) {
              LARGE_INTEGER zero{};
              mem_stream->Seek(zero, STREAM_SEEK_SET, nullptr);
              png_bytes.resize(static_cast<size_t>(stg.cbSize.QuadPart));
              ULONG rd = 0;
              mem_stream->Read(png_bytes.data(),
                               static_cast<ULONG>(png_bytes.size()), &rd);
            }
          }
        }
        (void)sample_apng_png;
        Check(!png_bytes.empty(), "P2-4 generated test PNG bytes");
        hare::SkinsViewState base_st;
        base_st.in_editor = true;
        base_st.loaded = true;
        base_st.apng_animated = true;
        base_st.apng_playing = true;
        base_st.apng_frame_count = 3;
        base_st.apng_frame_delay_ms = 90;
        base_st.apng_next_delay_ms = 90;
        weasel::SkinDraft d;
        d.draft_id = "d-p24";
        d.skin_id = "skin-p24";
        d.name = L"P24 APNG";
        weasel::SkinDraftAsset a;
        a.asset_id = "a1";
        a.filename = L"bg.png";
        a.source_label = L"bg.png";
        a.width = 32;
        a.height = 32;
        a.is_animated = true;
        a.frame_count = 3;
        a.frame_delays_ms = {90, 300, 90};
        a.png_bytes = png_bytes;
        a.content_revision = 42;
        d.assets.push_back(std::move(a));
        d.light.background_image = L"bg.png";
        base_st.draft = std::move(d);

        hare::ResetPngThumbnailDecodeCountForTest();
        bindings->HandleSkinsChanged(base_st);
        const uint64_t after_initial = hare::GetPngThumbnailDecodeCountForTest();
        Check(after_initial == 1u,
              "P2-4 initial HandleSkinsChanged should decode asset thumbnail once");
        hare::ResetPngThumbnailDecodeCountForTest();
        for (int tick = 0; tick < 10; ++tick) {
          base_st.apng_frame_index = static_cast<uint32_t>(tick % 3);
          base_st.apng_frame_delay_ms = (tick % 3 == 1) ? 300u : 90u;
          bindings->HandleSkinPreviewFrameUpdated(base_st);
        }
        Check(hare::GetPngThumbnailDecodeCountForTest() == 0u,
              "P2-4 APNG frame ticks must perform 0 WIC thumbnail decodes");
        Check(ui->get_skin_ed_apng_frame_index() == 0,
              "P2-4 APNG frame index should reflect latest fast-path update");
        // Re-project full state with same asset revision: cache hit -> 0 decodes.
        bindings->HandleSkinsChanged(base_st);
        Check(hare::GetPngThumbnailDecodeCountForTest() == 0u,
              "P2-4 cached asset thumbnail must not re-decode");

        // P2-2: Thumbnail cache pruning across catalog generations, asset swaps, and draft close.
        auto make_tiny_preview = [](uint8_t r, uint8_t g, uint8_t b) {
          weasel::PreviewResult pr;
          pr.ok = true;
          pr.width = 2;
          pr.height = 2;
          pr.stride = 8;
          pr.pbgra_pixels.resize(16);
          for (size_t i = 0; i < 16; i += 4) {
            pr.pbgra_pixels[i + 0] = b;
            pr.pbgra_pixels[i + 1] = g;
            pr.pbgra_pixels[i + 2] = r;
            pr.pbgra_pixels[i + 3] = 255;
          }
          return pr;
        };
        hare::SkinsViewState cat_st = base_st;
        cat_st.catalog_generation = 1;
        hare::SkinCatalogItemView c1, c2;
        c1.entry.skin_id = "s1";
        c1.entry.saved_revision = 1;
        c1.has_thumb = true;
        c1.thumb_result = make_tiny_preview(10, 20, 30);
        c2.entry.skin_id = "s2";
        c2.entry.saved_revision = 1;
        c2.has_thumb = true;
        c2.thumb_result = make_tiny_preview(40, 50, 60);
        cat_st.catalog = {c1, c2};
        bindings->HandleSkinsChanged(cat_st);
        size_t cat_sz = 0, asset_sz = 0;
        bindings->GetThumbnailCacheSizesForTest(&cat_sz, &asset_sz);
        Check(cat_sz == 2u && asset_sz == 1u,
              "P2-2 expected 2 catalog & 1 asset cached thumbnails");

        cat_st.catalog_generation = 2;
        cat_st.catalog = {c1};
        cat_st.draft->assets[0].asset_id = "a2";
        cat_st.draft->assets[0].content_revision = 99;
        bindings->HandleSkinsChanged(cat_st);
        bindings->GetThumbnailCacheSizesForTest(&cat_sz, &asset_sz);
        Check(cat_sz == 1u && asset_sz == 1u,
              "P2-2 stale catalog gen 1 & asset a1 must be pruned");

        cat_st.draft.reset();
        cat_st.in_editor = false;
        bindings->HandleSkinsChanged(cat_st);
        bindings->GetThumbnailCacheSizesForTest(&cat_sz, &asset_sz);
        Check(asset_sz == 0u,
              "P2-2 closing draft must clear cached asset thumbnails");
      }

      // P2-3: APNG close-modal pause sync & 1ms remaining-delay floor.
      {
        auto append_be32 = [](std::vector<uint8_t>& v, uint32_t x) {
          v.push_back(static_cast<uint8_t>((x >> 24) & 0xFF));
          v.push_back(static_cast<uint8_t>((x >> 16) & 0xFF));
          v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
          v.push_back(static_cast<uint8_t>(x & 0xFF));
        };
        auto append_be16 = [](std::vector<uint8_t>& v, uint16_t x) {
          v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
          v.push_back(static_cast<uint8_t>(x & 0xFF));
        };
        auto crc32_png = [](const char type[4], const uint8_t* data, size_t len) {
          uint32_t crc = 0xFFFFFFFFu;
          auto feed = [&](uint8_t b) {
            crc ^= b;
            for (int k = 0; k < 8; ++k)
              crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
          };
          for (int i = 0; i < 4; ++i) feed(static_cast<uint8_t>(type[i]));
          for (size_t i = 0; i < len; ++i) feed(data[i]);
          return crc ^ 0xFFFFFFFFu;
        };
        auto append_chunk = [&](std::vector<uint8_t>& dst, const char type[4],
                                const std::vector<uint8_t>& payload) {
          append_be32(dst, static_cast<uint32_t>(payload.size()));
          dst.insert(dst.end(), type, type + 4);
          dst.insert(dst.end(), payload.begin(), payload.end());
          append_be32(dst, crc32_png(type, payload.data(), payload.size()));
        };
        std::vector<uint8_t> raw_png;
        {
          ComPtr<IWICImagingFactory> wic;
          ComPtr<IStream> mem;
          ComPtr<IWICBitmapEncoder> enc;
          ComPtr<IWICBitmapFrameEncode> frm;
          if (SUCCEEDED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                           CLSCTX_INPROC_SERVER,
                                           IID_PPV_ARGS(&wic))) &&
              SUCCEEDED(::CreateStreamOnHGlobal(nullptr, TRUE, &mem)) &&
              SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
              SUCCEEDED(enc->Initialize(mem.Get(), WICBitmapEncoderNoCache)) &&
              SUCCEEDED(enc->CreateNewFrame(&frm, nullptr)) &&
              SUCCEEDED(frm->Initialize(nullptr)) &&
              SUCCEEDED(frm->SetSize(8, 8))) {
            WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
            frm->SetPixelFormat(&pf);
            std::vector<uint8_t> px(8u * 8u * 4u, 180u);
            frm->WritePixels(8, 32, static_cast<UINT>(px.size()), px.data());
            frm->Commit();
            enc->Commit();
            STATSTG stg{};
            if (SUCCEEDED(mem->Stat(&stg, STATFLAG_NONAME))) {
              LARGE_INTEGER zero{};
              mem->Seek(zero, STREAM_SEEK_SET, nullptr);
              raw_png.resize(static_cast<size_t>(stg.cbSize.QuadPart));
              ULONG rd = 0;
              mem->Read(raw_png.data(), static_cast<ULONG>(raw_png.size()), &rd);
            }
          }
        }
        std::vector<uint8_t> ihdr, idat;
        for (size_t off = 8; off + 12 <= raw_png.size();) {
          const uint32_t len = (uint32_t(raw_png[off]) << 24) |
                               (uint32_t(raw_png[off + 1]) << 16) |
                               (uint32_t(raw_png[off + 2]) << 8) |
                               uint32_t(raw_png[off + 3]);
          const char* t = reinterpret_cast<const char*>(raw_png.data() + off + 4);
          if (std::memcmp(t, "IHDR", 4) == 0)
            ihdr.assign(raw_png.begin() + off + 8, raw_png.begin() + off + 8 + len);
          else if (std::memcmp(t, "IDAT", 4) == 0)
            idat.insert(idat.end(), raw_png.begin() + off + 8, raw_png.begin() + off + 8 + len);
          off += 12u + len;
        }
        std::vector<uint8_t> apng = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
        append_chunk(apng, "IHDR", ihdr);
        std::vector<uint8_t> actl;
        append_be32(actl, 2);
        append_be32(actl, 0);
        append_chunk(apng, "acTL", actl);
        uint32_t seq = 0;
        for (int f = 0; f < 2; ++f) {
          std::vector<uint8_t> fctl;
          append_be32(fctl, seq++);
          append_be32(fctl, 8);
          append_be32(fctl, 8);
          append_be32(fctl, 0);
          append_be32(fctl, 0);
          append_be16(fctl, 90);
          append_be16(fctl, 1000);
          fctl.push_back(0);
          fctl.push_back(0);
          append_chunk(apng, "fcTL", fctl);
          if (f == 0) {
            append_chunk(apng, "IDAT", idat);
          } else {
            std::vector<uint8_t> fdat;
            append_be32(fdat, seq++);
            fdat.insert(fdat.end(), idat.begin(), idat.end());
            append_chunk(apng, "fdAT", fdat);
          }
        }
        append_chunk(apng, "IEND", {});
        const auto apng_file = out_dir / L"p23_modal_test.apng";
        {
          std::ofstream f(apng_file, std::ios::binary | std::ios::trunc);
          f.write(reinterpret_cast<const char*>(apng.data()),
                  static_cast<std::streamsize>(apng.size()));
        }
        Check(session.Skins().ImportFromFile(apng_file),
              "P2-3 ImportFromFile animated APNG");
        Check(WaitDrain(session), "P2-3 WaitDrain APNG import");
        Check(session.Skins().State().apng_animated, "P2-3 apng_animated");
        Check(session.Skins().ToggleApngPlay(1000), "P2-3 start APNG play");
        uint32_t rem_ms = 0;
        Check(!session.Skins().AdvanceApng(1085, &rem_ms),
              "P2-3 AdvanceApng at 1085ms should stay on frame 0");
        Check(rem_ms == 5u && session.Skins().State().apng_next_delay_ms == 5u,
              "P2-3 remaining delay must be 5ms");
        bindings->SyncApngTimerForTest(true);
        Check(bindings->IsApngTimerRunningForTest() &&
                  bindings->LastScheduledApngDelayMsForTest() == 5u,
              "P2-3 timer floor must preserve 5ms (<20ms) remaining delay");

        Check(session.RequestClose() ==
                  hare::CloseDecision::kPromptDirtyConfirmation,
              "P2-3 RequestClose with dirty draft must prompt modal");
        Check(!session.Skins().State().apng_playing &&
                  !ui->get_skin_ed_apng_playing() &&
                  !bindings->IsApngTimerRunningForTest(),
              "P2-3 close modal must pause APNG controller & stop timer");
        session.CancelCloseModal();
        Check(!session.Skins().State().apng_playing &&
                  !ui->get_skin_ed_apng_playing() &&
                  !bindings->IsApngTimerRunningForTest(),
              "P2-3 canceling close modal must keep APNG paused & timer stopped");

        // Recycle temporary APNG probe safely.
        ComPtr<IFileOperation> op;
        ComPtr<IShellItem> item;
        if (SUCCEEDED(::CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL,
                                         IID_PPV_ARGS(&op))) &&
            SUCCEEDED(op->SetOperationFlags(
                FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOFX_EARLYFAILURE |
                FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT)) &&
            SUCCEEDED(::SHCreateItemFromParsingName(apng_file.c_str(), nullptr,
                                                    IID_PPV_ARGS(&item)))) {
          op->DeleteItem(item.Get(), nullptr);
          op->PerformOperations();
        }
      }

      bindings.reset();
      session.Shutdown();
    }

    // ------------------------------------------------------------------
    // Phase 3 Headless Screenshots (#17–#25) with REAL WARP Direct2D pixels
    // ------------------------------------------------------------------
    const auto p_light = hare::RenderPhase0SamplePreview(false, 144, d2d_renderer);
    const auto p_dark = hare::RenderPhase0SamplePreview(true, 144, d2d_renderer);
    Check(p_light.ok && p_dark.ok, "Phase 3 WARP Direct2D preview failed");
    slint::Image img_light, img_dark;
    Check(hare::PresentPreviewImage(p_light, &img_light, &err), err);
    Check(hare::PresentPreviewImage(p_dark, &img_dark, &err), err);

    // Helper generating a crisp RGBA thumbnail in memory for editor/catalog fixtures
    auto make_swatch_img = [](uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
      slint::SharedPixelBuffer<slint::Rgba8Pixel> buf(160, 96);
      auto* d = buf.begin();
      for (uint32_t y = 0; y < 96; ++y) {
        for (uint32_t x = 0; x < 160; ++x) {
          const bool border = (x < 4 || x >= 156 || y < 4 || y >= 92);
          d[y * 160 + x] = border ? slint::Rgba8Pixel{255, 255, 255, 255}
                                  : slint::Rgba8Pixel{r, g, b, a};
        }
      }
      return slint::Image(buf);
    };

    auto make_ap_fixture = [&](bool dark_preview, bool with_skin) {
      hare::AppearanceViewState s;
      s.loaded = true;
      s.snapshot.schemes = {
          {"aqua", "Aqua", "", "", "", "", ""},
          {"hare_purple", "紫毫紫", "", "", "", "", ""},
          {"nord_night", "Nord Night", "", "", "", "", ""},
      };
      s.filtered_schemes = s.snapshot.schemes;
      s.effective_values.color_scheme = dark_preview ? "nord_night" : "hare_purple";
      s.effective_values.color_scheme_dark = "nord_night";
      s.effective_values.font_face = "Microsoft YaHei UI";
      s.effective_values.font_point = 15;
      s.effective_values.corner_radius = 8;
      s.effective_values.hilited_corner_radius = 6;
      s.effective_values.border = 1;
      s.effective_values.margin_x = 12;
      s.effective_values.margin_y = 10;
      s.effective_values.candidate_spacing = 10;
      s.effective_values.spacing = 10;
      s.effective_values.hilite_spacing = 4;
      s.effective_values.shadow_radius = 4;
      s.preview_theme = dark_preview ? hare::AppearancePreviewTheme::kDark
                                     : hare::AppearancePreviewTheme::kLight;
      s.preview_mode = with_skin ? hare::AppearancePreviewMode::kActiveSkin
                                 : hare::AppearancePreviewMode::kPlain;
      s.preview_dpi = 144;
      s.resolved_scheme_id = dark_preview ? "nord_night" : "hare_purple";
      s.has_active_skin = with_skin;
      s.active_skin_id = with_skin ? "stardust-bunny" : "";
      s.schema_override_applied = true;
      s.schema_override_schema_name = "朙月拼音";
      s.status_level = "ok";
      s.status_code = "loaded";
      return s;
    };

    auto set_ap_preview = [&](bool dark) {
      const auto& pr = dark ? p_dark : p_light;
      ui->set_ap_preview_image(dark ? img_dark : img_light);
      ui->set_ap_preview_px_width(static_cast<int>(pr.width));
      ui->set_ap_preview_px_height(static_cast<int>(pr.height));
      ui->set_ap_preview_has_image(true);
      ui->set_checkerboard_image(hare::MakeCheckerboardTileImage(dark));
    };

    // #17 p3_appearance_style_920_light_zhCN.png (7+5 sticky preview + font picker open)
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 1, 0);
    auto ap17 = make_ap_fixture(false, true);
    ap17.font_picker_target = hare::AppearanceFontPickerTarget::kPrimary;
    ap17.fonts = {{"yahei", L"Microsoft YaHei UI", L"Microsoft YaHei UI"},
                  {"segoe", L"Segoe UI", L"Segoe UI"},
                  {"noto", L"Noto Sans CJK SC", L"Noto Sans CJK SC"},
                  {"cascadia", L"Cascadia Mono", L"Cascadia Mono"}};
    hare::ApplyAppearanceStateToUi(*ui, ap17, hare::SettingsLocale::kZhCn);
    set_ap_preview(false);
    CaptureShot(*ui, adapter, out_dir, "p3_appearance_style_920_light_zhCN.png", 920);

    // #18 p3_appearance_style_1280_dark_zhCN.png (dark + active skin card)
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, true, 1, 0);
    hare::ApplyAppearanceStateToUi(*ui, make_ap_fixture(true, true),
                                   hare::SettingsLocale::kZhCn);
    set_ap_preview(true);
    CaptureShot(*ui, adapter, out_dir, "p3_appearance_style_1280_dark_zhCN.png", 1280);

    // #19 p3_appearance_style_680_light_zhCN.png (compact top collapsible drawer)
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 1, 0);
    hare::ApplyAppearanceStateToUi(*ui, make_ap_fixture(false, false),
                                   hare::SettingsLocale::kZhCn);
    set_ap_preview(false);
    CaptureShot(*ui, adapter, out_dir, "p3_appearance_style_680_light_zhCN.png", 680);

    auto make_cards = [&]() {
      std::vector<SkinCatalogCardData> cards;
      auto push_card = [&](const char* id, const char* name, const char* author,
                           bool shared, bool active, bool apng,
                           slint::Image thumb) {
        SkinCatalogCardData c;
        c.skin_id = id;
        c.display_name = name;
        c.author = author;
        c.shared = shared;
        c.active = active;
        c.valid = true;
        c.has_apng = apng;
        c.has_thumb = true;
        c.thumb_image = thumb;
        cards.push_back(std::move(c));
      };
      push_card("stardust-bunny", "星尘物语", "Yatsuki", false, true, true, img_light);
      push_card("hare-classic", "紫毫经典", "Hare Team", true, false, false, img_dark);
      push_card("mist-lavender", "雾紫轻盈", "Renka", false, false, false, make_swatch_img(155, 130, 210));
      push_card("obsidian-ink", "玄墨夜色", "Hare Team", true, false, true, make_swatch_img(45, 40, 62));
      return std::make_shared<slint::VectorModel<SkinCatalogCardData>>(std::move(cards));
    };

    // #20 p3_skin_catalog_920_light_zhCN.png (3-column grid + dropzone + badges)
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 1, 2);
    ui->set_checkerboard_image(hare::MakeCheckerboardTileImage(false));
    ui->set_skins_cards(make_cards());
    ui->set_skins_drop_active(false);
    CaptureShot(*ui, adapter, out_dir, "p3_skin_catalog_920_light_zhCN.png", 920);

    // #21 p3_skin_catalog_1280_dark_zhCN.png (4-column wide dark grid + hover dropzone)
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, true, 1, 2);
    ui->set_checkerboard_image(hare::MakeCheckerboardTileImage(true));
    ui->set_skins_cards(make_cards());
    ui->set_skins_drop_active(true);
    ui->set_skins_drop_preview_name("stardust.ssf");
    CaptureShot(*ui, adapter, out_dir, "p3_skin_catalog_1280_dark_zhCN.png", 1280);

    // #22 p3_skin_catalog_empty_680_light_enUS.png (empty state en-US)
    ResetUiState(*ui, hare::SettingsLocale::kEnUs, false, 1, 2);
    ui->set_checkerboard_image(hare::MakeCheckerboardTileImage(false));
    ui->set_skins_drop_active(false);
    ui->set_skins_cards(std::make_shared<slint::VectorModel<SkinCatalogCardData>>());
    CaptureShot(*ui, adapter, out_dir, "p3_skin_catalog_empty_680_light_enUS.png", 680);

    auto setup_editor_fixture = [&](bool dark_mode, bool editing_dark,
                                    bool shared_readonly, bool slice_err,
                                    int zoom_mode = 0, int sp_z = 0,
                                    bool bg_dark_ov = false) {
      ui->set_checkerboard_image(hare::MakeCheckerboardTileImage(dark_mode));
      ui->set_skin_ed_id("skin-stardust-01");
      ui->set_skin_ed_name("星尘物语");
      ui->set_skin_ed_author("Yatsuki");
      ui->set_skin_ed_dirty(!shared_readonly);
      ui->set_skin_ed_leave_guard_open(false);
      ui->set_skin_ed_shared_readonly(shared_readonly);
      ui->set_skin_ed_editing_dark(editing_dark);
      ui->set_skin_ed_bg_dark_overridden(editing_dark && (shared_readonly || bg_dark_ov));
      ui->set_skin_ed_sp_dark_overridden(false);
      ui->set_skin_ed_layout_dark_overridden(false);
      std::vector<SkinAssetItem> assets;
      assets.push_back({"a1", "bg.png", "320×120", false, true, make_swatch_img(220, 210, 240)});
      assets.push_back({"a2", "bunny.apng", "128×128", true, true, make_swatch_img(107, 78, 168)});
      assets.push_back({"a3", "star.png", "64×64", false, true, make_swatch_img(240, 200, 120)});
      ui->set_skin_ed_assets(
          std::make_shared<slint::VectorModel<SkinAssetItem>>(std::move(assets)));
      ui->set_skin_ed_bg_asset_label("bg.png");
      ui->set_skin_ed_bg_asset_width(320);
      ui->set_skin_ed_bg_asset_height(120);
      ui->set_skin_ed_bg_has_thumb(true);
      ui->set_skin_ed_bg_thumb_image(make_swatch_img(210, 198, 236));
      ui->set_skin_ed_bg_mode(1);
      ui->set_skin_ed_bg_slice_l(slice_err ? "200" : "24");
      ui->set_skin_ed_bg_slice_t("16");
      ui->set_skin_ed_bg_slice_r(slice_err ? "160" : "24");
      ui->set_skin_ed_bg_slice_b("16");
      ui->set_skin_ed_slice_invalid(slice_err);
      ui->set_skin_ed_slice_error(
          slice_err ? "左 + 右 (360) 必须小于原图宽度 (320)。" : "");
      ui->set_skin_ed_bg_pad_l("12");
      ui->set_skin_ed_bg_pad_t("8");
      ui->set_skin_ed_bg_pad_r("12");
      ui->set_skin_ed_bg_pad_b("8");
      std::vector<SkinSpriteSlotItem> slots;
      slots.push_back({0, "槽位 1"});
      ui->set_skin_ed_sprite_slots(
          std::make_shared<slint::VectorModel<SkinSpriteSlotItem>>(std::move(slots)));
      ui->set_skin_ed_selected_sprite(0);
      ui->set_skin_ed_sp_asset_label("bunny.apng");
      ui->set_skin_ed_sp_anchor(2);
      ui->set_skin_ed_sp_pivot(6);
      ui->set_skin_ed_sp_offset_x("12");
      ui->set_skin_ed_sp_offset_y("-8");
      ui->set_skin_ed_sp_scale(1250);
      ui->set_skin_ed_sp_z(sp_z);
      ui->set_skin_ed_preview_dark(dark_mode);
      ui->set_skin_ed_zoom_mode(zoom_mode);
      ui->set_skin_ed_preview_dpi(144);
      const auto& pr = dark_mode ? p_dark : p_light;
      ui->set_skin_ed_preview_image(dark_mode ? img_dark : img_light);
      ui->set_skin_ed_preview_px_width(static_cast<int>(pr.width));
      ui->set_skin_ed_preview_px_height(static_cast<int>(pr.height));
      ui->set_skin_ed_preview_has_image(true);
      ui->set_skin_ed_show_guides(true);
      ui->set_skin_ed_has_body_guide(true);
      ui->set_skin_ed_body_gx(0.08f);
      ui->set_skin_ed_body_gy(0.18f);
      ui->set_skin_ed_body_gw(0.84f);
      ui->set_skin_ed_body_gh(0.68f);
      ui->set_skin_ed_has_sprite_guide(true);
      ui->set_skin_ed_sprite_gx(0.62f);
      ui->set_skin_ed_sprite_gy(0.10f);
      ui->set_skin_ed_sprite_gw(0.26f);
      ui->set_skin_ed_sprite_gh(0.45f);
      ui->set_skin_ed_apng_animated(true);
      ui->set_skin_ed_apng_playing(false);
      ui->set_skin_ed_apng_frame_index(1);
      ui->set_skin_ed_apng_frame_count(3);
      ui->set_skin_ed_apng_frame_delay_ms(300);
      ui->set_skin_ed_drawer_open(true);
      ui->invoke_set_skin_editor_scroll_y(0.0f);
    };

    // #23 p3_skin_editor_1280_light_zhCN.png (split sticky preview + 9-slice + 3x3 + APNG bar)
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 1, 3);
    hare::ApplyDirtyStateToUi(*ui, {hare::SettingsSection::kAppearance},
                              hare::SettingsLocale::kZhCn);
    setup_editor_fixture(false, false, false, false);
    CaptureShot(*ui, adapter, out_dir, "p3_skin_editor_1280_light_zhCN.png", 1280);

    // #24 p3_skin_editor_dark_override_920_dark_zhCN.png (dark override + built-in RO banner + docked preview)
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, true, 1, 3);
    setup_editor_fixture(true, true, true, false);
    CaptureShot(*ui, adapter, out_dir, "p3_skin_editor_dark_override_920_dark_zhCN.png", 920);

    // #25 p3_skin_editor_error_680_light_zhCN.png (compact scrolled to red 9-slice error banner & inspector)
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 1, 3);
    setup_editor_fixture(false, false, false, true);
    adapter->Configure(1020, 1140, 1.5f);
    {
      std::vector<slint::Rgb8Pixel> warm;
      adapter->RenderTo(&warm);
    }
    ui->invoke_set_skin_editor_scroll_y(-420.0f);
    CaptureShot(*ui, adapter, out_dir, "p3_skin_editor_error_680_light_zhCN.png", 680);

    // #26 p3_skin_editor_sprites_1280_light_zhCN.png (sprites card + fg overlay warn + HareSlider + 150% zoom)
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 1, 3);
    hare::ApplyDirtyStateToUi(*ui, {hare::SettingsSection::kAppearance},
                              hare::SettingsLocale::kZhCn);
    setup_editor_fixture(false, false, false, false, /*zoom_mode=*/2,
                         /*sp_z=*/1);
    adapter->Configure(1920, 1140, 1.5f);
    {
      std::vector<slint::Rgb8Pixel> warm;
      adapter->RenderTo(&warm);
    }
    ui->invoke_set_skin_editor_scroll_y(-760.0f);
    CaptureShot(*ui, adapter, out_dir,
                "p3_skin_editor_sprites_1280_light_zhCN.png", 1280);

    // #27 p3_skin_editor_dark_badges_920_dark_zhCN.png (writable dark override vs inherit badges)
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, true, 1, 3);
    hare::ApplyDirtyStateToUi(*ui, {hare::SettingsSection::kAppearance},
                              hare::SettingsLocale::kZhCn);
    setup_editor_fixture(true, true, false, false, /*zoom_mode=*/0,
                         /*sp_z=*/0, /*bg_dark_ov=*/true);
    ui->set_skin_ed_drawer_open(false);
    adapter->Configure(1380, 1140, 1.5f);
    {
      std::vector<slint::Rgb8Pixel> warm;
      adapter->RenderTo(&warm);
    }
    ui->invoke_set_skin_editor_scroll_y(-410.0f);
    CaptureShot(*ui, adapter, out_dir,
                "p3_skin_editor_dark_badges_920_dark_zhCN.png", 920);

  // =========================================================================
  // Phase 4: Interactive Binding Checks + 9 Required 150% DPI Screenshots
  // =========================================================================
  {
    // Interactive check: Ctrl+K/F jumps to General Search from other tabs,
    // Ctrl+F does NOT hijack Advanced Editor, nav.schemas.dict jumps to Dict,
    // Advanced Editor gates & Import Lua trust gate work accurately.
    hare::UserDirectoryResolution bound;
    bound.path = out_dir / L"p4-slint-bind";
    bound.origin = hare::UserDirectoryOrigin::kDefault;
    hare::SettingsRimeOps rime_ops;
    rime_ops.ensure_user_dir = [](std::string*) { return true; };
    rime_ops.initialize_rime = [](std::string*) { return true; };
    rime_ops.read_descriptors = [&](const std::string&) {
      hare::DescriptorCatalogSnapshot snap;
      snap.ok = true;
      snap.schema_id = "luna_pinyin";
      snap.schema_name = "明月拼音";
      hare::SettingDescriptor nav_dict;
      nav_dict.id = "nav.schemas.dict";
      nav_dict.source = hare::DescriptorSource::kSpecialized;
      nav_dict.target = hare::ConfigTarget{hare::ConfigTargetKind::kDefault, ""};
      nav_dict.path = "user_dictionary";
      nav_dict.type = hare::DescriptorValueType::kAction;
      nav_dict.label = "用户词典管理";
      nav_dict.group = "方案与插件";
      nav_dict.owner = "schemas";
      nav_dict.focus_subtab = "dict";
      nav_dict.focus_item = "dict-list";
      nav_dict.keywords = {"词典"};
      nav_dict.writable = false;
      snap.descriptors.push_back(nav_dict);
      return snap;
    };
    rime_ops.finalize_rime = []() {};

    auto& bind_ui = ui;
    ResetUiState(*bind_ui, hare::SettingsLocale::kZhCn, false, 0, 0);
    hare::SettingsSessionCallbacks scbs;
    hare::SettingsBindings* bind_ptr = nullptr;
    scbs.on_route_changed = [&](const hare::SettingsRoute& r) {
      if (bind_ptr) bind_ptr->HandleRouteChanged(r);
    };
    scbs.on_general_changed = [&](const hare::GeneralViewState& st) {
      if (bind_ptr) bind_ptr->HandleGeneralChanged(st);
    };
    hare::SettingsSession sess(
        bound, std::move(rime_ops),
        [](hare::SettingsRime*) { return hare::CloudSettingsOps{}; },
        std::move(scbs));
    hare::SettingsBindings bindings(bind_ui, &sess, hare::SettingsLocale::kZhCn,
                                    hare::SettingsPlatformCallbacks{});
    bind_ptr = &bindings;
    bindings.Attach();
    Check(sess.Start([]() { return true; }, /*auto_load_cloud=*/false),
          "P4 interactive session started");

    // nav.schemas.dict click jumps directly to (kSchemas, kSchemasDictManagement)
    sess.Navigate(hare::SettingsRoute{hare::SettingsSection::kGeneral,
                                      hare::SettingsSubview::kNone});
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
      sess.DrainCompletions();
      if (sess.General().State().loaded) break;
      ::Sleep(10);
    }
    Check(sess.General().State().loaded, "P4 interactive catalog loaded");
    bind_ui->invoke_gen_action_clicked("nav.schemas.dict");
    Check(sess.CurrentRoute().section == hare::SettingsSection::kSchemas &&
              sess.CurrentRoute().subview ==
                  hare::SettingsSubview::kSchemasDictManagement,
          "nav.schemas.dict jumps to Schemas -> DictManagement");

    // D4-4: Cross-section search focus from Cloud Sync via open_general_search()
    sess.Navigate(hare::SettingsRoute{hare::SettingsSection::kCloudSync,
                                      hare::SettingsSubview::kNone});
    adapter->Configure(1380, 1140, 1.5f);
    {
      std::vector<slint::Rgb8Pixel> warm;
      adapter->RenderTo(&warm);
    }
    bind_ui->invoke_open_general_search();
    {
      std::vector<slint::Rgb8Pixel> warm;
      adapter->RenderTo(&warm);
    }
    Check(sess.CurrentRoute().section == hare::SettingsSection::kGeneral &&
              sess.CurrentRoute().subview == hare::SettingsSubview::kNone,
          "open_general_search navigates to General -> Common");
    Check(!bind_ui->get_gen_search_focus_pending(),
          "open_general_search clears focus-pending flag on mount");
    Check(bind_ui->get_gen_search_focused(),
          "open_general_search focuses search-input across section mount");

    // Import Lua trust gate disables imp-can-commit until checked
    hare::ImportViewState imp_gate;
    imp_gate.stage = hare::ImportStage::kPlanReview;
    imp_gate.has_plan = true;
    imp_gate.can_commit = true;
    imp_gate.space_sufficient = true;
    imp_gate.requires_lua_trust = true;
    imp_gate.trust_lua_confirmed = false;
    hare::ApplyImportStateToUi(*bind_ui, imp_gate, hare::SettingsLocale::kZhCn,
                               true);
    Check(!bind_ui->get_imp_can_commit(),
          "Import commit disabled without Lua trust confirmation");
    imp_gate.trust_lua_confirmed = true;
    hare::ApplyImportStateToUi(*bind_ui, imp_gate, hare::SettingsLocale::kZhCn,
                               true);
    Check(bind_ui->get_imp_can_commit(),
          "Import commit enabled after Lua trust confirmation");

    // focus_general_search increments gen-focus-search-gen
    const int before_focus_gen = bind_ui->get_gen_focus_search_gen();
    bind_ui->invoke_focus_general_search();
    Check(bind_ui->get_gen_focus_search_gen() == before_focus_gen + 1,
          "focus_general_search bumps gen-focus-search-gen");

    sess.Shutdown();
    bind_ptr = nullptr;
  }

  // R-P2-5 (nav.general.advanced + schema switch focus) + Cloud secret
  // preservation across post-import RefreshMetadataAsync()
  {
    hare::UserDirectoryResolution bound;
    bound.path = out_dir / L"p4-slint-bind-remed";
    bound.origin = hare::UserDirectoryOrigin::kDefault;
    bool cloud_data_key = false;
    hare::SettingsRimeOps ops;
    ops.ensure_user_dir = [](std::string*) { return true; };
    ops.initialize_rime = [](std::string*) { return true; };
    ops.read_descriptors = [&](const std::string&) {
      hare::DescriptorCatalogSnapshot s;
      s.ok = true;
      s.schema_id = "sc_one";
      s.schema_name = "One";
      hare::SettingDescriptor d_adv;
      d_adv.id = "nav.general.advanced";
      d_adv.source = hare::DescriptorSource::kSpecialized;
      d_adv.target = hare::ConfigTarget{hare::ConfigTargetKind::kWeasel, ""};
      d_adv.type = hare::DescriptorValueType::kAction;
      d_adv.label = "高级文本编辑";
      d_adv.owner = "general";
      d_adv.focus_subtab = "advanced";
      d_adv.focus_item = "adv-editor";
      s.descriptors.push_back(d_adv);
      hare::SettingDescriptor d_sw;
      d_sw.id = "switch:sc_two:sw_ascii";
      d_sw.source = hare::DescriptorSource::kSwitch;
      d_sw.target = hare::ConfigTarget{hare::ConfigTargetKind::kSchema, "sc_two"};
      d_sw.type = hare::DescriptorValueType::kSwitch;
      d_sw.label = "中英文开关";
      d_sw.owner = "plugins";
      d_sw.focus_item = "sw_ascii";
      s.descriptors.push_back(d_sw);
      hare::SettingDescriptor d_lua;
      d_lua.id = "plugin:sc_two:lua:f:0";
      d_lua.source = hare::DescriptorSource::kSpecialized;
      d_lua.target =
          hare::ConfigTarget{hare::ConfigTargetKind::kSchema, "sc_two"};
      d_lua.type = hare::DescriptorValueType::kAction;
      d_lua.label = "自定义过滤插件";
      d_lua.owner = "plugins";
      d_lua.focus_item = "lua:f:0";
      s.descriptors.push_back(d_lua);
      hare::SettingDescriptor d_ap;
      d_ap.id = "nav.appearance.font_point";
      d_ap.source = hare::DescriptorSource::kSpecialized;
      d_ap.target = hare::ConfigTarget{hare::ConfigTargetKind::kWeasel, ""};
      d_ap.type = hare::DescriptorValueType::kAction;
      d_ap.label = "候选字号与字体";
      d_ap.owner = "appearance";
      d_ap.focus_subtab = "style";
      d_ap.focus_item = "ap-font-point";
      s.descriptors.push_back(d_ap);
      hare::SettingDescriptor d_hk;
      d_hk.id = "nav.schemas.hotkeys";
      d_hk.source = hare::DescriptorSource::kSpecialized;
      d_hk.target = hare::ConfigTarget{hare::ConfigTargetKind::kDefault, ""};
      d_hk.type = hare::DescriptorValueType::kAction;
      d_hk.label = "方案切换快捷键";
      d_hk.owner = "shortcuts";
      d_hk.focus_item = "sc-hk-input";
      s.descriptors.push_back(d_hk);
      hare::SettingDescriptor d_ps;
      d_ps.id = "nav.schemas.page_size";
      d_ps.source = hare::DescriptorSource::kSpecialized;
      d_ps.target = hare::ConfigTarget{hare::ConfigTargetKind::kDefault, ""};
      d_ps.type = hare::DescriptorValueType::kAction;
      d_ps.label = "每页候选数量";
      d_ps.owner = "schemas";
      d_ps.focus_item = "sc-page-size";
      s.descriptors.push_back(d_ps);
      return s;
    };
    ops.read_appearance_settings = []() {
      hare::StyleSettingsSnapshot a;
      a.ok = true;
      a.weasel_custom_sha256 = "sha_wsl_fp";
      a.values.font_face = "Microsoft YaHei";
      a.values.font_point = 9;
      a.values.color_scheme = "aqua";
      return a;
    };
    ops.read_switcher = []() {
      hare::SwitcherSnapshot sw;
      sw.ok = true;
      sw.default_custom_sha256 = "sha_def_sw";
      sw.global_page_size = 5;
      sw.hotkeys = {"F4"};
      hare::SwitcherSchemaItem s1;
      s1.schema_id = "sc_one";
      s1.name = "One";
      s1.selected = true;
      s1.configured_order = 0;
      sw.schemas = {s1};
      sw.enabled_schema_ids = {"sc_one"};
      return sw;
    };
    ops.open_text_document = [](const hare::ConfigTarget& t) {
      hare::AdvancedDocumentSnapshot d;
      d.ok = true;
      d.target = t;
      d.display_filename = hare::ConfigTargetFilename(t);
      d.editable = true;
      d.raw_bytes = "patch:\r\n";
      d.sha256 = "sha_adv";
      d.file_snapshot.state = weasel::FileHashState::kPresent;
      return d;
    };
    ops.read_schema_catalog = []() {
      hare::SchemaCatalogResult c;
      c.ok = true;
      c.selected_schema_id = "sc_one";
      hare::SchemaTarget s1;
      s1.schema_id = "sc_one";
      s1.display_name = "One";
      hare::SchemaTarget s2;
      s2.schema_id = "sc_two";
      s2.display_name = "Two";
      c.schemas = {s1, s2};
      return c;
    };
    ops.read_plugins = [](const std::string& sid) {
      hare::PluginSnapshot p;
      p.ok = true;
      p.schema_id = sid;
      p.source_sha256 = "sha_" + sid;
      hare::SchemaSwitchInfo sw;
      sw.item_id = "sw_ascii";
      sw.name = "ascii_mode";
      sw.kind = hare::SwitchKind::kBinary;
      sw.states = {"中文", "英文"};
      sw.has_reset = true;
      sw.reset = 0;
      sw.writable = true;
      p.switches.push_back(sw);
      hare::LuaComponentInfo lc;
      lc.item_id = "lua:f:0";
      lc.pipeline = hare::LuaPipelineKind::kFilter;
      lc.module_name = "custom_filter";
      lc.prescription = "lua_filter@*custom_filter";
      lc.enabled = true;
      lc.writable = true;
      p.lua_components.push_back(lc);
      return p;
    };
    ops.read_symbols = [](const hare::SymbolReadRequest& req) {
      hare::SymbolSettingsSnapshot sym;
      sym.ok = true;
      sym.schema_id = req.schema_id;
      return sym;
    };
    ops.read_shortcuts = [](const hare::ShortcutReadRequest& req) {
      hare::ShortcutSnapshot snap;
      snap.ok = true;
      snap.user_dir = req.user_dir;
      snap.shared_dir = req.shared_dir;
      snap.catalog.ok = true;
      hare::SchemaTarget s1;
      s1.schema_id = "sc_one";
      s1.display_name = "One";
      snap.catalog.schemas = {s1};
      snap.catalog.selected_schema_id = "sc_one";
      snap.selected_schema_id = "sc_one";
      snap.global.switcher_hotkeys = {"Control+grave", "F4"};
      snap.global.default_switcher_hotkeys = {"Control+grave", "F4"};
      snap.global.page_size = 5;
      hare::ShortcutSchemaSnapshot ss;
      ss.target = s1;
      ss.source_verified = true;
      ss.page_size = 5;
      ss.symbol_snapshot.ok = true;
      ss.symbol_snapshot.schema_id = "sc_one";
      ss.symbol_snapshot.enabled = true;
      ss.symbol_snapshot.ownership = hare::SymbolOwnershipStatus::kManaged;
      ss.symbol_snapshot.modules_present = true;
      ss.symbol_snapshot.expand_key = "F8";
      snap.schemas["sc_one"] = ss;
      hare::ShortcutDocument doc_def;
      doc_def.doc.ok = true;
      doc_def.doc.target = hare::ConfigTarget{hare::ConfigTargetKind::kDefault, ""};
      doc_def.doc.sha256 = "sha_def_sc";
      doc_def.doc.file_snapshot.state = weasel::FileHashState::kPresent;
      snap.documents[doc_def.doc.target] = doc_def;
      hare::ShortcutDocument doc_s1;
      doc_s1.doc.ok = true;
      doc_s1.doc.target = hare::ConfigTarget{hare::ConfigTargetKind::kSchema, "sc_one"};
      doc_s1.doc.sha256 = "sha_s1_sc";
      doc_s1.doc.file_snapshot.state = weasel::FileHashState::kPresent;
      snap.documents[doc_s1.doc.target] = doc_s1;
      return snap;
    };
    ops.finalize_rime = []() {};

    auto& bind_ui = ui;
    ResetUiState(*bind_ui, hare::SettingsLocale::kZhCn, false, 5, 0);
    hare::SettingsBindings* bind_ptr = nullptr;
    hare::SettingsSessionCallbacks scbs;
    scbs.on_route_changed = [&](const hare::SettingsRoute& r) {
      if (bind_ptr) bind_ptr->HandleRouteChanged(r);
    };
    scbs.on_general_changed = [&](const hare::GeneralViewState& st) {
      if (bind_ptr) bind_ptr->HandleGeneralChanged(st);
    };
    scbs.on_plugins_changed = [&](const hare::PluginsViewState& st) {
      if (bind_ptr) bind_ptr->HandlePluginsChanged(st);
    };
    scbs.on_shortcuts_changed = [&](const hare::ShortcutsViewState& st) {
      if (bind_ptr) bind_ptr->HandleShortcutsChanged(st);
    };
    scbs.on_appearance_changed = [&](const hare::AppearanceViewState& st) {
      if (bind_ptr) bind_ptr->HandleAppearanceChanged(st);
    };
    scbs.on_schemas_changed = [&](const hare::SchemasViewState& st) {
      if (bind_ptr) bind_ptr->HandleSchemasChanged(st);
    };
    scbs.on_cloud_changed = [&](const hare::CloudSnapshot& cs) {
      if (bind_ptr) bind_ptr->HandleCloudChanged(cs);
    };
    scbs.disable_preview_renderers_for_test = true;
    hare::SettingsSession sess(
        bound, std::move(ops),
        [&](hare::SettingsRime*) {
          hare::CloudSettingsOps cops;
          cops.load_for_editing = []() {
            hare::SyncConfig c;
            c.backend = hare::SyncConfig::Backend::kS3;
            c.endpoint = "https://meta.example.com";
            return c;
          };
          cops.has_cached_data_key = [&]() { return cloud_data_key; };
          return cops;
        },
        std::move(scbs));
    hare::SettingsBindings bindings(bind_ui, &sess, hare::SettingsLocale::kZhCn,
                                    hare::SettingsPlatformCallbacks{});
    bind_ptr = &bindings;
    bindings.Attach();
    Check(sess.Start([]() { return true; }, false), "P4 remed session start");

    auto wait_cond = [&](auto&& fn) {
      const auto dl =
          std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (std::chrono::steady_clock::now() < dl) {
        sess.DrainCompletions();
        if (fn()) return true;
        ::Sleep(10);
      }
      return false;
    };

    auto pump_ui = [&]() {
      std::vector<slint::Rgb8Pixel> warm;
      adapter->RenderTo(&warm);
    };
    adapter->Configure(1380, 1140, 1.5f);
    bind_ui->window().dispatch_window_active_changed_event(true);

    sess.Navigate({hare::SettingsSection::kGeneral, hare::SettingsSubview::kNone});
    Check(wait_cond([&]() { return sess.General().State().loaded; }),
          "P4 remed catalog loaded");

    // nav.general.advanced jump + REAL widget focus "adv-editor"
    bind_ui->invoke_gen_action_clicked("nav.general.advanced");
    Check(wait_cond([&]() {
            pump_ui();
            return sess.General().State().adv_loaded &&
                   bindings.LastAppliedFocusItemForTest() == "adv-editor" &&
                   std::string(bind_ui->get_focused_control_id()) ==
                       "adv-editor";
          }),
          "nav.general.advanced routes and really focuses adv-editor");
    bind_ui->window().dispatch_key_press_event("#");
    bind_ui->window().dispatch_key_release_event("#");
    pump_ui();
    Check(sess.General().State().adv_text.find('#') != std::string::npos,
          "adv-editor receives real keyboard input after semantic focus");
    sess.General().RequestReloadAdvanced(false);
    sess.General().ConfirmAdvancedGuardDiscardAndContinue();
    Check(wait_cond([&]() {
            return sess.General().State().adv_loaded &&
                   !sess.General().HasDirtyAdvancedDraft();
          }),
          "adv-editor reloaded cleanly after focus key test");

    // R2-P2-1: ap-font-point real widget focus + keyboard input
    sess.Navigate({hare::SettingsSection::kGeneral, hare::SettingsSubview::kNone});
    bind_ui->invoke_gen_action_clicked("nav.appearance.font_point");
    Check(wait_cond([&]() {
            pump_ui();
            return sess.Appearance().State().loaded &&
                   std::string(bind_ui->get_focused_control_id()) ==
                       "ap-font-point" &&
                   bindings.LastAppliedFocusItemForTest() == "ap-font-point";
          }),
          "nav.appearance.font_point really focuses ap-font-point");
    bind_ui->window().dispatch_key_press_event("8");
    bind_ui->window().dispatch_key_release_event("8");
    pump_ui();
    Check(std::string(bind_ui->get_ap_primary_font_point()).find('8') !=
              std::string::npos,
          "ap-font-point receives real keyboard input after semantic focus");
    Check(sess.Appearance().HasDirtyDraft(),
          "ap-font-point keyboard edit marks Appearance draft dirty");
    sess.Appearance().DiscardDraft();

    // R2-P2-1: sc-hk-input real widget focus + keyboard input (now in Shortcuts)
    sess.Navigate({hare::SettingsSection::kGeneral, hare::SettingsSubview::kNone});
    bind_ui->invoke_gen_action_clicked("nav.schemas.hotkeys");
    Check(wait_cond([&]() {
            pump_ui();
            return sess.CurrentRoute().section ==
                       hare::SettingsSection::kShortcuts &&
                   sess.Shortcuts().State().loaded &&
                   std::string(bind_ui->get_focused_control_id()) ==
                       "sc-hk-input" &&
                   bindings.LastAppliedFocusItemForTest() == "sc-hk-input";
          }),
          "nav.schemas.hotkeys really focuses sc-hk-input in Shortcuts");
    bind_ui->window().dispatch_key_press_event("F");
    bind_ui->window().dispatch_key_release_event("F");
    pump_ui();
    Check(std::string(bind_ui->get_shortcuts_switcher_input()).find('F') !=
              std::string::npos,
          "sc-hk-input receives real keyboard input after semantic focus");

    // R2-P2-1: sc-page-size real widget focus + Space key increments 5 -> 6
    sess.Navigate({hare::SettingsSection::kGeneral, hare::SettingsSubview::kNone});
    bind_ui->invoke_gen_action_clicked("nav.schemas.page_size");
    Check(wait_cond([&]() {
            pump_ui();
            return std::string(bind_ui->get_focused_control_id()) ==
                       "sc-page-size" &&
                   bindings.LastAppliedFocusItemForTest() == "sc-page-size";
          }),
          "nav.schemas.page_size really focuses sc-page-size");
    const int before_ps = bind_ui->get_schemas_page_size();
    bind_ui->window().dispatch_key_press_event(" ");
    bind_ui->window().dispatch_key_release_event(" ");
    pump_ui();
    Check(bind_ui->get_schemas_page_size() == before_ps + 1,
          "sc-page-size responds to Space key after semantic focus");
    sess.Schemas().DiscardDraft();

    // Schema switch jump preserves target_schema_id="sc_two" and really focuses sw_ascii
    sess.Navigate({hare::SettingsSection::kGeneral, hare::SettingsSubview::kNone});
    bind_ui->invoke_gen_action_clicked("switch:sc_two:sw_ascii");
    Check(wait_cond([&]() {
            pump_ui();
            return sess.Plugins().State().loaded &&
                   sess.Plugins().State().selected_schema_id == "sc_two" &&
                   std::string(bind_ui->get_focused_control_id()) ==
                       "sw_ascii" &&
                   bindings.LastAppliedFocusItemForTest() == "sw_ascii";
          }),
          "schema switch nav selects sc_two and really focuses sw_ascii");

    // Filtered-out switch (category P + non-matching search) clears conflicting
    // filters, syncs UI search input, renders the row, and focuses sw_ascii.
    bind_ui->invoke_plugins_filter_changed(2);  // P (Processor)
    bind_ui->set_plugins_search_query("zzz_no_match");
    bind_ui->invoke_plugins_search_edited("zzz_no_match");
    pump_ui();
    Check(bind_ui->get_plugins_filter_kind() == 2,
          "filtered switch setup sets filter_kind=P");
    Check(std::string(bind_ui->get_plugins_search_query()) == "zzz_no_match",
          "filtered switch setup sets search query");
    Check(bind_ui->get_plugins_switches()->row_count() == 0,
          "filtered switch setup hides sw_ascii row");

    sess.Navigate({hare::SettingsSection::kGeneral, hare::SettingsSubview::kNone});
    bind_ui->invoke_gen_action_clicked("switch:sc_two:sw_ascii");
    Check(wait_cond([&]() {
            pump_ui();
            return sess.Plugins().State().loaded &&
                   sess.Plugins().State().selected_schema_id == "sc_two" &&
                   sess.Plugins().State().filter_kind ==
                       hare::PluginFilterKind::kAll &&
                   sess.Plugins().State().search_query.empty() &&
                   bind_ui->get_plugins_filter_kind() == 0 &&
                   std::string(bind_ui->get_plugins_search_query()).empty() &&
                   bind_ui->get_plugins_switches()->row_count() == 1 &&
                   std::string(bind_ui->get_focused_control_id()) ==
                       "sw_ascii" &&
                   bindings.LastAppliedFocusItemForTest() == "sw_ascii";
          }),
          "filtered switch nav clears filter+search, renders row, focuses sw_ascii");
    const slint::SharedString down_key(slint::platform::key_codes::DownArrow);
    const slint::SharedString return_key(slint::platform::key_codes::Return);
    bind_ui->window().dispatch_key_press_event(down_key);
    bind_ui->window().dispatch_key_release_event(down_key);
    pump_ui();
    if (!sess.Plugins().HasDirtyDraft()) {
      std::cout << "  [info] sw_ascii single DownArrow did not commit; "
                   "trying DownArrow + Return\n";
      bind_ui->window().dispatch_key_press_event(down_key);
      bind_ui->window().dispatch_key_release_event(down_key);
      bind_ui->window().dispatch_key_press_event(return_key);
      bind_ui->window().dispatch_key_release_event(return_key);
      pump_ui();
    }
    Check(sess.Plugins().HasDirtyDraft(),
          "sw_ascii receives real keyboard input after revealing filtered row");
    Check(sess.Plugins().State().effective_switches[0].has_custom_reset_override,
          "sw_ascii keyboard input creates custom reset override");
    sess.Plugins().DiscardDraft();

    // Filtered-out Lua component (category P + non-matching search) clears
    // conflicting filters, expands prescription, renders row, and focuses it.
    bind_ui->invoke_plugins_filter_changed(2);  // P (Processor), hides Filter
    bind_ui->set_plugins_search_query("zzz_no_match");
    bind_ui->invoke_plugins_search_edited("zzz_no_match");
    pump_ui();
    Check(bind_ui->get_plugins_lua()->row_count() == 0,
          "filtered Lua setup hides lua:f:0 row");

    sess.Navigate({hare::SettingsSection::kGeneral, hare::SettingsSubview::kNone});
    bind_ui->invoke_gen_action_clicked("plugin:sc_two:lua:f:0");
    Check(wait_cond([&]() {
            pump_ui();
            return sess.Plugins().State().loaded &&
                   sess.Plugins().State().selected_schema_id == "sc_two" &&
                   sess.Plugins().State().filter_kind ==
                       hare::PluginFilterKind::kAll &&
                   sess.Plugins().State().search_query.empty() &&
                   bind_ui->get_plugins_filter_kind() == 0 &&
                   std::string(bind_ui->get_plugins_search_query()).empty() &&
                   bind_ui->get_plugins_lua()->row_count() == 1 &&
                   sess.Plugins().State().expanded_lua_ids.count("lua:f:0") ==
                       1u &&
                   std::string(bind_ui->get_focused_control_id()) ==
                       "lua:f:0" &&
                   bindings.LastAppliedFocusItemForTest() == "lua:f:0";
          }),
          "filtered Lua nav clears filter+search, expands, renders, focuses lua:f:0");
    bind_ui->window().dispatch_key_press_event(" ");
    bind_ui->window().dispatch_key_release_event(" ");
    pump_ui();
    Check(!sess.Plugins().State().effective_lua_components[0].enabled,
          "lua:f:0 Space key toggles enabled=false after revealing filtered row");
    Check(sess.Plugins().HasDirtyDraft(),
          "lua:f:0 Space key marks Plugins draft dirty");
    sess.Plugins().DiscardDraft();

    // R2-P2-1: Unhandled focus_item must NOT falsely claim success
    hare::SettingsRoute bad_focus_route;
    bad_focus_route.section = hare::SettingsSection::kGeneral;
    bad_focus_route.subview = hare::SettingsSubview::kNone;
    bad_focus_route.focus_item = "nonexistent-focus-xyz";
    sess.Navigate(bad_focus_route);
    pump_ui();
    Check(bindings.LastAppliedFocusItemForTest().empty(),
          "unhandled focus_item leaves LastAppliedFocusItemForTest empty");
    Check(std::string(bind_ui->get_focused_control_id()) !=
              "nonexistent-focus-xyz",
          "unhandled focus_item does not set focused_control_id");

    // R2-P2-2: Advanced target dropdown single source of truth
    // General cached schema "sc_one"; Plugins switches to "sc_two" without commit;
    // selecting displayed "sc_one.custom.yaml" opens "sc_one.custom.yaml" (NOT "sc_two").
    sess.Navigate({hare::SettingsSection::kGeneral,
                   hare::SettingsSubview::kGeneralAdvanced});
    Check(wait_cond([&]() { return sess.General().State().adv_loaded; }),
          "R2-P2-2 advanced loaded");
    auto adv_labels = bind_ui->get_adv_target_labels();
    Check(adv_labels && adv_labels->row_count() >= 3 &&
              std::string(*adv_labels->row_data(2)) == "sc_one.custom.yaml",
          "R2-P2-2 dropdown index 2 displays sc_one.custom.yaml");
    Check(sess.Coordinator().SelectedSchemaId() == "sc_two",
          "R2-P2-2 coordinator SelectedSchemaId is sc_two");
    bind_ui->invoke_adv_target_selected(2);
    Check(wait_cond([&]() {
            return sess.General().State().adv_loaded &&
                   sess.General().State().adv_target.kind ==
                       hare::ConfigTargetKind::kSchema &&
                   sess.General().State().adv_target.schema_id == "sc_one";
          }),
          "R2-P2-2 selecting sc_one.custom.yaml opens sc_one (not sc_two)");
    Check(sess.General().State().adv_filename == "sc_one.custom.yaml",
          "R2-P2-2 adv_filename matches displayed label sc_one.custom.yaml");

    // Typed Cloud UI secrets survive RefreshMetadataAsync()
    bind_ui->set_cloud_access_key("ak_unsaved_typed");
    bind_ui->set_cloud_secret_key("sk_unsaved_typed");
    bind_ui->set_cloud_password("pw_unsaved_typed");
    cloud_data_key = true;
    Check(sess.Cloud().RefreshMetadataAsync(), "RefreshMetadataAsync submitted");
    Check(wait_cond([&]() { return bind_ui->get_cloud_has_data_key(); }),
          "RefreshMetadataAsync updates has_data_key");
    Check(std::string(bind_ui->get_cloud_access_key()) == "ak_unsaved_typed",
          "cloud_access_key preserved across RefreshMetadataAsync");
    Check(std::string(bind_ui->get_cloud_secret_key()) == "sk_unsaved_typed",
          "cloud_secret_key preserved across RefreshMetadataAsync");
    Check(std::string(bind_ui->get_cloud_password()) == "pw_unsaved_typed",
          "cloud_password preserved across RefreshMetadataAsync");

    sess.Shutdown();
    bind_ptr = nullptr;
  }

  // Build deterministic Phase 4 visual fixture states & capture all 11 PNGs
  {
    auto make_general_fixture = [](bool empty) {
      hare::GeneralViewState st;
      st.loaded = true;
      st.schema_id = "luna_pinyin";
      st.schema_name = "明月拼音";
      st.active_group = "all";
      st.sync_generation = 1;
      if (empty) {
        st.search_query = "nonexistent_xyz";
        return st;
      }

      hare::SettingDescriptor d1;
      d1.id = "weasel.global_ascii";
      d1.source = hare::DescriptorSource::kBuiltin;
      d1.target = hare::ConfigTarget{hare::ConfigTargetKind::kWeasel, ""};
      d1.path = "global_ascii";
      d1.type = hare::DescriptorValueType::kBool;
      d1.label = "全局中英文状态";
      d1.help = "在所有应用窗口之间共享中英文切换状态，而不是按应用独立记忆。";
      d1.group = "行为与热键";
      d1.value = "true";
      d1.override_state = hare::DescriptorOverrideState::kExplicit;
      d1.writable = true;

      hare::SettingDescriptor d2;
      d2.id = "weasel.show_notifications_time";
      d2.source = hare::DescriptorSource::kBuiltin;
      d2.target = hare::ConfigTarget{hare::ConfigTargetKind::kWeasel, ""};
      d2.path = "show_notifications_time";
      d2.type = hare::DescriptorValueType::kInt;
      d2.min_int = 0;
      d2.max_int = 10000;
      d2.label = "提示显示时长";
      d2.help = "状态提示气泡的停留时长（毫秒，0–10000）。";
      d2.group = "状态与提示";
      d2.value = "1200";
      d2.override_state = hare::DescriptorOverrideState::kInherited;
      d2.writable = true;

      hare::SettingDescriptor d3;
      d3.id = "weasel.antialias_mode";
      d3.source = hare::DescriptorSource::kBuiltin;
      d3.target = hare::ConfigTarget{hare::ConfigTargetKind::kWeasel, ""};
      d3.path = "style/antialias_mode";
      d3.type = hare::DescriptorValueType::kEnum;
      d3.choices = {"default", "cleartype", "grayscale"};
      d3.choice_labels = {"默认 (default)", "ClearType", "灰度 (grayscale)"};
      d3.label = "字体渲染";
      d3.help = "控制 DirectWrite 渲染候选文字时的抗锯齿模式。";
      d3.group = "渲染与交互";
      d3.value = "cleartype";
      d3.override_state = hare::DescriptorOverrideState::kExplicit;
      d3.writable = true;

      hare::SettingDescriptor d4;
      d4.id = "schema:luna_pinyin:custom_ext";
      d4.source = hare::DescriptorSource::kSchema;
      d4.target = hare::ConfigTarget{hare::ConfigTargetKind::kSchema, "luna_pinyin"};
      d4.path = "speller/auto_select";
      d4.type = hare::DescriptorValueType::kBool;
      d4.label = "方案扩展：自动上屏";
      d4.help = "来自 hare-settings.yaml 的方案自定义开关（纯文本展示）。";
      d4.group = "方案扩展";
      d4.value = "false";
      d4.override_state = hare::DescriptorOverrideState::kInherited;
      d4.writable = true;

      hare::SettingDescriptor d5;
      d5.id = "nav.schemas.dict";
      d5.source = hare::DescriptorSource::kSpecialized;
      d5.target = hare::ConfigTarget{hare::ConfigTargetKind::kDefault, ""};
      d5.path = "user_dictionary";
      d5.type = hare::DescriptorValueType::kAction;
      d5.label = "用户词典管理";
      d5.help = "在当前窗口内备份、恢复、导出或导入 Rime 用户词典快照，保留未保存设置草稿。";
      d5.group = "方案与插件";
      d5.owner = "schemas";
      d5.focus_subtab = "dict";
      d5.focus_item = "dict-list";
      d5.writable = false;

      st.catalog = {d1, d2, d5, d3, d4};
      st.filtered_indices = {0, 1, 2, 3, 4};
      return st;
    };

    // #26 p4_general_search_920_light_zhCN.png
    ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 5, 0);
    hare::ApplyGeneralStateToUi(*ui, make_general_fixture(false),
                                hare::SettingsLocale::kZhCn, true, false, true);
    CaptureShot(*ui, adapter, out_dir, "p4_general_search_920_light_zhCN.png",
                920);

    // #27 p4_general_empty_680_dark_enUS.png
    ResetUiState(*ui, hare::SettingsLocale::kEnUs, true, 5, 0);
    hare::ApplyGeneralStateToUi(*ui, make_general_fixture(true),
                                hare::SettingsLocale::kEnUs, true, false, true);
    CaptureShot(*ui, adapter, out_dir, "p4_general_empty_680_dark_enUS.png",
                680);

    // #28 p4_general_advanced_920_light_zhCN.png
    {
      ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 5, 4);
      hare::GeneralViewState st;
      st.schema_id = "luna_pinyin";
      st.adv_loaded = true;
      st.adv_editable = true;
      st.adv_dirty = true;
      st.adv_target = hare::ConfigTarget{hare::ConfigTargetKind::kWeasel, ""};
      st.adv_filename = "weasel.custom.yaml";
      st.adv_text =
          "patch:\n"
          "  style/color_scheme: aqua\n"
          "  style/font_point: 14\n"
          "  style/layout: [invalid\n"
          "  style/spacing: 8\n";
      st.adv_line_count = 5;
      st.adv_actual_file_size = st.adv_text.size();
      st.adv_eol = "\r\n";
      st.adv_has_validation = true;
      st.adv_validation_ok = false;
      st.adv_error_line = 4;
      st.adv_error_column = 18;
      st.adv_error_diagnostic = "YAML 语法错误（未闭合序列）";
      st.adv_status_level = "error";
      st.adv_status_code = "validation_failed";
      st.adv_status_diagnostic = st.adv_error_diagnostic;
      hare::ApplyDirtyStateToUi(*ui, {hare::SettingsSection::kGeneral},
                                hare::SettingsLocale::kZhCn);
      hare::ApplyGeneralStateToUi(*ui, st, hare::SettingsLocale::kZhCn, true,
                                  true, false);
      CaptureShot(*ui, adapter, out_dir,
                  "p4_general_advanced_920_light_zhCN.png", 920);
    }

    // #29 p4_general_advanced_guards_920_dark_zhCN.png
    {
      ResetUiState(*ui, hare::SettingsLocale::kZhCn, true, 5, 4);
      hare::GeneralViewState st;
      st.schema_id = "luna_pinyin";
      st.adv_loaded = true;
      st.adv_editable = true;
      st.adv_dirty = true;
      st.adv_target = hare::ConfigTarget{hare::ConfigTargetKind::kDefault, ""};
      st.adv_filename = "default.custom.yaml";
      st.adv_text = "";
      st.adv_line_count = 1;
      st.adv_actual_file_size = 512;
      st.adv_eol = "mixed";
      st.adv_has_managed_regions = true;
      st.adv_confirm_mixed_eol = false;
      st.adv_empty_confirm_open = true;
      st.adv_status_level = "warn";
      st.adv_status_code = "mixed_eol_confirm_required";
      hare::ApplyDirtyStateToUi(*ui, {hare::SettingsSection::kGeneral},
                                hare::SettingsLocale::kZhCn);
      hare::ApplyGeneralStateToUi(*ui, st, hare::SettingsLocale::kZhCn, true,
                                  true, false);
      CaptureShot(*ui, adapter, out_dir,
                  "p4_general_advanced_guards_920_dark_zhCN.png", 920);
    }

    // #30 p4_general_advanced_oversized_1280_light_zhCN.png
    {
      ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 5, 4);
      hare::GeneralViewState st;
      st.schema_id = "luna_pinyin";
      st.adv_loaded = true;
      st.adv_editable = false;
      st.adv_oversized_readonly = true;
      st.adv_target = hare::ConfigTarget{hare::ConfigTargetKind::kSchema,
                                         "luna_pinyin"};
      st.adv_filename = "luna_pinyin.custom.yaml";
      st.adv_text = "# oversized preview locked read-only\n# (268 KB > 256 KiB)\n";
      st.adv_line_count = 2;
      st.adv_actual_file_size = 274432u;
      st.adv_eol = "\n";
      st.adv_status_level = "error";
      st.adv_status_code = "oversized";
      hare::ApplyGeneralStateToUi(*ui, st, hare::SettingsLocale::kZhCn, true,
                                  true, false);
      CaptureShot(*ui, adapter, out_dir,
                  "p4_general_advanced_oversized_1280_light_zhCN.png", 1280);
    }

    // #31 p4_import_plan_920_light_zhCN.png
    {
      ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 6, 0);
      hare::ImportViewState st;
      st.loaded = true;
      st.stage = hare::ImportStage::kPlanReview;
      st.has_plan = true;
      st.target_dir = L"C:\\Users\\Demo\\AppData\\Roaming\\Hare";
      st.weasel_source_dir = L"C:\\Users\\Demo\\AppData\\Roaming\\Rime";
      st.weasel_source_available = true;
      st.plan_source_root = st.weasel_source_dir;
      st.plan_target_root = st.target_dir;
      st.plan_backup_preview = st.target_dir / L".hare-import" / L"<timestamp>";
      st.total_selected_files = 14;
      st.total_selected_snapshots = 2;
      st.total_selected_bytes = 2854000;
      st.conflict_count = 3;
      st.replacement_count = 0;
      st.excluded_count = 5;
      st.invalid_count = 1;
      st.required_bytes = 4200000;
      st.available_bytes = 64ULL * 1024ULL * 1024ULL * 1024ULL;
      st.space_sufficient = true;
      st.requires_lua_trust = true;
      st.trust_lua_confirmed = false;
      st.can_commit = true;
      st.details_expanded = true;
      st.options.include_config = true;
      st.options.include_dicts = true;
      st.options.include_opencc = true;
      st.options.include_skins = true;
      st.options.include_snapshots = true;
      st.options.include_lua = true;
      st.options.include_gram = false;
      st.category_stats = {
          {hare::ImportCategory::kConfig, true, 4, 18400, 2},
          {hare::ImportCategory::kDicts, true, 3, 1920000, 0},
          {hare::ImportCategory::kOpenCC, true, 2, 120000, 0},
          {hare::ImportCategory::kSkins, true, 4, 780000, 1},
          {hare::ImportCategory::kSnapshots, true, 2, 14800, 0},
          {hare::ImportCategory::kLua, true, 1, 800, 0},
          {hare::ImportCategory::kGram, false, 0, 0, 0},
      };
      st.detail_rows = {
          {"config", L"default.custom.yaml", 2048, "keep_skip", ""},
          {"config", L"weasel.custom.yaml", 4096, "add", ""},
          {"snapshots", L"sync\\hare\\luna_pinyin.userdb.txt", 14800, "merge", ""},
          {"lua", L"lua\\custom_date.lua", 800, "add", ""},
          {"excluded", L"build\\luna_pinyin.prism.bin", 0, "excluded", "compiled_build"},
      };
      hare::ApplyImportStateToUi(*ui, st, hare::SettingsLocale::kZhCn, true);
      CaptureShot(*ui, adapter, out_dir, "p4_import_plan_920_light_zhCN.png",
                  920);

      // D4-2 scrolled shot: p4_import_plan_details_920_light_zhCN.png
      adapter->Configure(1380, 1140, 1.5f);
      {
        std::vector<slint::Rgb8Pixel> warm;
        adapter->RenderTo(&warm);
      }
      ui->invoke_scroll_workspace_to_bottom();
      CaptureShot(*ui, adapter, out_dir,
                  "p4_import_plan_details_920_light_zhCN.png", 920);
    }

    // #32 p4_import_progress_920_dark_zhCN.png
    {
      ResetUiState(*ui, hare::SettingsLocale::kZhCn, true, 6, 0);
      hare::ImportViewState st;
      st.loaded = true;
      st.busy = true;
      st.stage = hare::ImportStage::kProgress;
      st.target_dir = L"C:\\Users\\Demo\\AppData\\Roaming\\Hare";
      st.weasel_source_dir = L"C:\\Users\\Demo\\AppData\\Roaming\\Rime";
      st.weasel_source_available = true;
      st.progress_stage_index = 4;
      st.progress_phase = "publishing";
      st.progress_completed = 11;
      st.progress_total = 16;
      st.progress_cancellable = false;
      st.status_level = "busy";
      st.status_code = "importing";
      hare::ApplyImportStateToUi(*ui, st, hare::SettingsLocale::kZhCn, true);
      ui->set_global_busy(true);
      CaptureShot(*ui, adapter, out_dir, "p4_import_progress_920_dark_zhCN.png",
                  920);
    }

    // #33 p4_import_recovery_680_light_zhCN.png
    {
      ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 6, 0);
      hare::ImportViewState st;
      st.loaded = true;
      st.stage = hare::ImportStage::kResult;
      st.target_dir = L"C:\\Users\\Demo\\AppData\\Roaming\\Hare";
      st.weasel_source_dir = L"C:\\Users\\Demo\\AppData\\Roaming\\Rime";
      st.weasel_source_available = true;
      st.unresolved_journal_blocked = true;
      st.unresolved_journal_dir =
          st.target_dir / L".hare-import" / L"20261231-101500";
      st.result_status = hare::ImportResultStatus::kRecoveryRequired;
      st.result_code = "recovery_required";
      st.recovery_required = true;
      st.files_published = 3;
      st.files_backed_up = 2;
      st.files_skipped = 1;
      st.dicts_restored = 0;
      st.dicts_failed = 1;
      st.dicts_unattempted = 1;
      st.backup_dir = st.unresolved_journal_dir / L"backup";
      st.journal_path = st.unresolved_journal_dir / L"journal.json";
      st.affected_paths = {
          st.target_dir / L"weasel.custom.yaml",
          st.target_dir / L"luna_pinyin.userdb.txt",
      };
      st.status_level = "recovery";
      st.status_code = "recovery_required";
      hare::ApplyImportStateToUi(*ui, st, hare::SettingsLocale::kZhCn, true);
      CaptureShot(*ui, adapter, out_dir, "p4_import_recovery_680_light_zhCN.png",
                  680);

      // D4-2 scrolled 680px shot: p4_import_recovery_result_680_light_zhCN.png
      adapter->Configure(1020, 1140, 1.5f);
      {
        std::vector<slint::Rgb8Pixel> warm;
        adapter->RenderTo(&warm);
      }
      ui->invoke_scroll_workspace_to_bottom();
      CaptureShot(*ui, adapter, out_dir,
                  "p4_import_recovery_result_680_light_zhCN.png", 680);
    }

    // #34 p4_import_empty_leveldb_1280_light_enUS.png
    {
      ResetUiState(*ui, hare::SettingsLocale::kEnUs, false, 6, 0);
      hare::ImportViewState st;
      st.loaded = true;
      st.stage = hare::ImportStage::kEmptyOrLevelDbOnly;
      st.leveldb_only = true;
      st.target_dir = L"C:\\Users\\Demo\\AppData\\Roaming\\Hare";
      st.weasel_source_dir = L"C:\\Users\\Demo\\AppData\\Roaming\\Rime";
      st.weasel_source_available = true;
      hare::ApplyImportStateToUi(*ui, st, hare::SettingsLocale::kEnUs, true);
      CaptureShot(*ui, adapter, out_dir,
                  "p4_import_empty_leveldb_1280_light_enUS.png", 1280);
    }

    // =========================================================================
    // Phase 5: Shortcuts / Hotkeys — 12 Baselines + 680x560 Check + Key Tests
    // =========================================================================
    auto make_shortcut_rule = [](const std::string& id,
                                 const std::string& key_spec,
                                 hare::ShortcutCondition cond,
                                 hare::ShortcutActionKind ak,
                                 const std::string& payload,
                                 hare::ShortcutOrigin origin,
                                 const std::string& src_path,
                                 bool shadowed = false,
                                 bool disabled_managed = false,
                                 bool unsupported = false) {
      hare::ShortcutRule r;
      r.id = id;
      const auto pk = hare::ParseShortcutKey(
          key_spec, hare::ShortcutKeyPurpose::kAccept);
      if (pk.ok) {
        r.event = pk.key;
      } else {
        r.event.canonical = key_spec;
        r.event.original = key_spec;
      }
      r.condition = cond;
      r.action.kind = ak;
      r.action.payload = payload;
      r.action.original_payload = payload;
      r.origin = origin;
      r.source_path = src_path;
      r.shadowed = shadowed;
      r.disabled_managed = disabled_managed;
      r.unsupported = unsupported;
      r.writable = !unsupported;
      r.original_target =
          (origin == hare::ShortcutOrigin::kDefault)
              ? hare::ConfigTarget{hare::ConfigTargetKind::kDefault, ""}
              : hare::ConfigTarget{hare::ConfigTargetKind::kSchema,
                                   "luna_pinyin"};
      return r;
    };

    auto make_shortcuts_fixture = [&](hare::ShortcutCategory cat,
                                      hare::ShortcutScope scope =
                                          hare::ShortcutScope::kSchema) {
      hare::ShortcutsViewState st;
      st.loaded = true;
      st.scope = scope;
      st.active_category = cat;
      st.selected_schema_id = "luna_pinyin";
      st.selected_schema_name = "Luna Pinyin";
      st.schemas = {
          {"luna_pinyin", "Luna Pinyin"},
          {"wanxiang_pro", "Wanxiang Pro"},
      };
      st.page_size = 5;
      st.alternative_select_keys = "asdfg";
      st.alternative_select_labels = {"A", "S", "D", "F", "G"};
      st.switcher_hotkeys = {"Control+grave", "Control+Shift+grave", "F4"};
      st.global.switcher_hotkeys = st.switcher_hotkeys;
      st.global.switcher_overridden = true;
      st.paging_on_scroll = true;
      st.global.paging_on_scroll_overridden = true;
      st.has_local_ascii_switch_map = false;
      st.ascii_switch_keys = {
          {"Shift_L", "inline_ascii"},
          {"Shift_R", "commit_text"},
          {"Control_L", "noop"},
          {"Control_R", "noop"},
          {"Caps_Lock", "clear"},
          {"Eisu_toggle", "clear"},
      };
      st.ascii_good_old_caps_lock = true;
      st.ascii_inline_uppercase = false;
      st.ascii_inline_keypad = true;

      hare::SchemaSwitchInfo sw_punct;
      sw_punct.name = "ascii_punct";
      sw_punct.states = {"。", "."};
      hare::SchemaSwitchInfo sw_conv;
      sw_conv.kind = hare::SwitchKind::kRadioOptions;
      sw_conv.name = "conversion";
      sw_conv.options = {"s2s", "s2t", "s2hk", "s2tw"};
      sw_conv.states = {"简", "繁", "港", "台"};
      st.switches = {sw_punct, sw_conv};

      st.symbol_snapshot.ok = true;
      st.symbol_snapshot.schema_id = "luna_pinyin";
      st.symbol_snapshot.enabled = true;
      st.symbol_snapshot.ownership = hare::SymbolOwnershipStatus::kManaged;
      st.symbol_snapshot.modules_present = true;
      st.symbol_snapshot.expand_key = "F8";

      st.presets = {
          {hare::ShortcutPresetId::kPagingMinusEqual,
           hare::ShortcutPresetStatus::kOn, {}, {}, {}},
          {hare::ShortcutPresetId::kPagingBrackets,
           hare::ShortcutPresetStatus::kPartial,
           {},
           {{"paging", "bracketleft", "send", "Page_Up"}},
           {"Missing bracketleft binding"},
           {}},
          {hare::ShortcutPresetId::kPagingCommaPeriod,
           hare::ShortcutPresetStatus::kOff, {}, {}, {}},
          {hare::ShortcutPresetId::kPagingTab,
           hare::ShortcutPresetStatus::kOverridden, {}, {}, {}},
          {hare::ShortcutPresetId::kEmacsEditing,
           hare::ShortcutPresetStatus::kOn, {}, {}, {}},
          {hare::ShortcutPresetId::kMoveByWordWithTab,
           hare::ShortcutPresetStatus::kOn, {}, {}, {}},
          {hare::ShortcutPresetId::kRotateCandidateWithTab,
           hare::ShortcutPresetStatus::kPartial, {}, {}, {"vertical"}},
      };

      st.effective_rules = {
          make_shortcut_rule("r_punct", "Control+period",
                             hare::ShortcutCondition::kAlways,
                             hare::ShortcutActionKind::kToggle, "ascii_punct",
                             hare::ShortcutOrigin::kHareManaged,
                             "luna_pinyin.custom.yaml"),
          make_shortcut_rule("r_ascii", "Control+Shift+space",
                             hare::ShortcutCondition::kAlways,
                             hare::ShortcutActionKind::kToggle, "ascii_mode",
                             hare::ShortcutOrigin::kDefault, "default.yaml"),
          make_shortcut_rule("r_full", "Shift+space",
                             hare::ShortcutCondition::kAlways,
                             hare::ShortcutActionKind::kToggle, "full_shape",
                             hare::ShortcutOrigin::kDefault, "default.yaml"),
          make_shortcut_rule("r_conv", "Control+Shift+4",
                             hare::ShortcutCondition::kAlways,
                             hare::ShortcutActionKind::kSetOption, "s2t",
                             hare::ShortcutOrigin::kUserCustom,
                             "luna_pinyin.custom.yaml"),
          make_shortcut_rule("r_next", "Control+Shift+2",
                             hare::ShortcutCondition::kAlways,
                             hare::ShortcutActionKind::kSelect, ".next",
                             hare::ShortcutOrigin::kDefault, "default.yaml"),
          make_shortcut_rule("r_dir", "Control+Alt+1",
                             hare::ShortcutCondition::kAlways,
                             hare::ShortcutActionKind::kSelect, "wanxiang_pro",
                             hare::ShortcutOrigin::kUserCustom,
                             "luna_pinyin.custom.yaml"),
          make_shortcut_rule("r_prev", "minus",
                             hare::ShortcutCondition::kHasMenu,
                             hare::ShortcutActionKind::kSend, "Page_Up",
                             hare::ShortcutOrigin::kDefault, "default.yaml",
                             /*shadowed=*/true),
          make_shortcut_rule("r_nextp", "equal",
                             hare::ShortcutCondition::kHasMenu,
                             hare::ShortcutActionKind::kSend, "Page_Down",
                             hare::ShortcutOrigin::kDefault, "default.yaml"),
          make_shortcut_rule("r_dis", "comma",
                             hare::ShortcutCondition::kPaging,
                             hare::ShortcutActionKind::kSend, "Page_Up",
                             hare::ShortcutOrigin::kHareManaged,
                             "luna_pinyin.custom.yaml", false,
                             /*disabled_managed=*/true),
          make_shortcut_rule("r_unsup", "Control+F12",
                             hare::ShortcutCondition::kUnsupported,
                             hare::ShortcutActionKind::kUnsupported,
                             "custom_expr", hare::ShortcutOrigin::kUnresolved,
                             "external.yaml", false, false,
                             /*unsupported=*/true),
      };
      st.filtered_rules = st.effective_rules;

      st.global_impacts = {
          {"luna_pinyin", "Luna Pinyin",
           hare::ShortcutGlobalImpactKind::kEffective, "Inherits defaults"},
          {"wanxiang_pro", "Wanxiang Pro",
           hare::ShortcutGlobalImpactKind::kOverriddenLocally, "Local overrides"},
      };

      hare::ShortcutConflict cf1;
      cf1.id = "cf_sw_sym";
      cf1.severity = hare::ShortcutConflictSeverity::kError;
      cf1.code = "switcher_symbol_conflict";
      cf1.normalized_event = "F4";
      cf1.winner_code = "switcher";
      cf1.winner_description = "switcher/hotkeys wins";
      cf1.rule_ids = {"r_punct"};
      hare::ShortcutConflict cf2;
      cf2.id = "cf_tab";
      cf2.schema_id = "luna_pinyin";
      cf2.severity = hare::ShortcutConflictSeverity::kReview;
      cf2.code = "tab_competition";
      cf2.normalized_event = "Tab";
      cf2.winner_code = "selector";
      cf2.winner_description = "selector runs before key_binder";
      hare::ShortcutResolution tab_res;
      tab_res.kind = hare::ShortcutResolutionKind::kKeepTabWord;
      cf2.resolutions = {tab_res};
      hare::ShortcutConflict cf3;
      cf3.id = "cf_dup";
      cf3.severity = hare::ShortcutConflictSeverity::kReview;
      cf3.code = "rule_shadowed";
      cf3.normalized_event = "Control+period";
      cf3.winner_code = "later_rule";
      cf3.winner_description = "Later rule overrides earlier rule";
      hare::ShortcutResolution dis_res;
      dis_res.kind = hare::ShortcutResolutionKind::kDisableInherited;
      cf3.resolutions = {dis_res};
      st.conflicts = {cf1, cf2, cf3};
      st.error_conflict_count = 1;
      st.review_conflict_count = 2;

      hare::ShortcutTargetStatus dt1;
      dt1.target = hare::ConfigTarget{hare::ConfigTargetKind::kDefault, ""};
      dt1.filename = "default.custom.yaml";
      dt1.dirty = true;
      dt1.mutation_count = 1;
      hare::ShortcutTargetStatus dt2;
      dt2.target = hare::ConfigTarget{hare::ConfigTargetKind::kSchema,
                                      "luna_pinyin"};
      dt2.filename = "luna_pinyin.custom.yaml";
      dt2.dirty = true;
      dt2.mutation_count = 2;
      st.dirty_targets = {dt1, dt2};
      st.dirty = true;
      st.can_apply = true;
      return st;
    };

    // #35 p5_modes_920_light_zhCN.png
    {
      ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 4, 0);
      auto st = make_shortcuts_fixture(hare::ShortcutCategory::kModes);
      hare::ApplyDirtyStateToUi(*ui, {hare::SettingsSection::kShortcuts},
                                hare::SettingsLocale::kZhCn);
      hare::ApplyShortcutsStateToUi(*ui, st, hare::SettingsLocale::kZhCn, true,
                                    true);
      CaptureShot(*ui, adapter, out_dir, "p5_modes_920_light_zhCN.png", 920);
    }

    // #36 p5_modes_1280_dark_zhTW.png
    {
      ResetUiState(*ui, hare::SettingsLocale::kZhTw, true, 4, 0);
      auto st = make_shortcuts_fixture(hare::ShortcutCategory::kModes,
                                       hare::ShortcutScope::kGlobal);
      hare::ApplyDirtyStateToUi(*ui, {hare::SettingsSection::kShortcuts},
                                hare::SettingsLocale::kZhTw);
      hare::ApplyShortcutsStateToUi(*ui, st, hare::SettingsLocale::kZhTw, true,
                                    true);
      // Scroll Card M2 into full view so D4's dynamic radio group selector
      // (s2t) and untruncated compat keycaps sit cleanly above the fold.
      ui->set_shortcuts_requested_scroll_y(-196.0f);
      ui->set_shortcuts_scroll_gen(ui->get_shortcuts_scroll_gen() + 1);
      CaptureShot(*ui, adapter, out_dir, "p5_modes_1280_dark_zhTW.png", 1280);
      ui->set_shortcuts_requested_scroll_y(0.0f);
      ui->set_shortcuts_scroll_gen(ui->get_shortcuts_scroll_gen() + 1);
    }

    // #37 p5_candidates_680_light_enUS.png
    {
      ResetUiState(*ui, hare::SettingsLocale::kEnUs, false, 4, 0);
      auto st = make_shortcuts_fixture(hare::ShortcutCategory::kCandidates);
      hare::ApplyDirtyStateToUi(
          *ui, {hare::SettingsSection::kShortcuts, hare::SettingsSection::kImport},
          hare::SettingsLocale::kEnUs);
      hare::ApplyShortcutsStateToUi(*ui, st, hare::SettingsLocale::kEnUs, true,
                                    true);
      CaptureShot(*ui, adapter, out_dir, "p5_candidates_680_light_enUS.png",
                  680);
    }

    // #38 p5_candidates_920_dark_zhCN.png
    {
      ResetUiState(*ui, hare::SettingsLocale::kZhCn, true, 4, 0);
      auto st = make_shortcuts_fixture(hare::ShortcutCategory::kCandidates);
      hare::ApplyDirtyStateToUi(*ui, {hare::SettingsSection::kShortcuts},
                                hare::SettingsLocale::kZhCn);
      hare::ApplyShortcutsStateToUi(*ui, st, hare::SettingsLocale::kZhCn, true,
                                    true);
      CaptureShot(*ui, adapter, out_dir, "p5_candidates_920_dark_zhCN.png",
                  920);
    }

    // #39 p5_ascii_920_light_zhCN.png
    {
      ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 4, 0);
      auto st = make_shortcuts_fixture(hare::ShortcutCategory::kAscii);
      st.ascii_switch_keys["Caps_Lock"] = "inline_ascii";
      hare::ApplyDirtyStateToUi(*ui, {hare::SettingsSection::kShortcuts},
                                hare::SettingsLocale::kZhCn);
      hare::ApplyShortcutsStateToUi(*ui, st, hare::SettingsLocale::kZhCn, true,
                                    true);
      ui->set_shortcuts_ascii_pin_confirm_open(true);
      ui->set_shortcuts_ascii_pin_preview_text(
          "Shift_L: inline_ascii, Shift_R: commit_text, Caps_Lock: clear");
      CaptureShot(*ui, adapter, out_dir, "p5_ascii_920_light_zhCN.png", 920);
      ui->set_shortcuts_ascii_pin_confirm_open(false);
    }

    // #40 p5_features_680_dark_zhTW.png (8 hotkeys to verify 4-row wrap)
    {
      ResetUiState(*ui, hare::SettingsLocale::kZhTw, true, 4, 0);
      auto st = make_shortcuts_fixture(hare::ShortcutCategory::kFeatures);
      st.switcher_hotkeys = {"Control+grave", "Control+Shift+grave", "F4",
                             "F5",            "F6",                  "F7",
                             "F8",            "F9"};
      hare::ApplyDirtyStateToUi(*ui, {hare::SettingsSection::kShortcuts},
                                hare::SettingsLocale::kZhTw);
      hare::ApplyShortcutsStateToUi(*ui, st, hare::SettingsLocale::kZhTw, true,
                                    true);
      CaptureShot(*ui, adapter, out_dir, "p5_features_680_dark_zhTW.png", 680);
    }

    // #41 p5_editing_920_light_enUS.png
    {
      ResetUiState(*ui, hare::SettingsLocale::kEnUs, false, 4, 0);
      auto st = make_shortcuts_fixture(hare::ShortcutCategory::kEditing);
      hare::ApplyDirtyStateToUi(*ui, {hare::SettingsSection::kShortcuts},
                                hare::SettingsLocale::kEnUs);
      hare::ApplyShortcutsStateToUi(*ui, st, hare::SettingsLocale::kEnUs, true,
                                    true);
      CaptureShot(*ui, adapter, out_dir, "p5_editing_920_light_enUS.png", 920);
    }

    // #42 p5_rules_1280_light_zhCN.png
    {
      ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 4, 0);
      auto st = make_shortcuts_fixture(hare::ShortcutCategory::kRules);
      hare::ApplyDirtyStateToUi(*ui, {hare::SettingsSection::kShortcuts},
                                hare::SettingsLocale::kZhCn);
      hare::ApplyShortcutsStateToUi(*ui, st, hare::SettingsLocale::kZhCn, true,
                                    true);
      CaptureShot(*ui, adapter, out_dir, "p5_rules_1280_light_zhCN.png", 1280);
    }

    // #43 p5_rule_editor_920_dark_enUS.png
    {
      ResetUiState(*ui, hare::SettingsLocale::kEnUs, true, 4, 0);
      auto st = make_shortcuts_fixture(hare::ShortcutCategory::kRules);
      hare::ApplyDirtyStateToUi(*ui, {hare::SettingsSection::kShortcuts},
                                hare::SettingsLocale::kEnUs);
      hare::ApplyShortcutsStateToUi(*ui, st, hare::SettingsLocale::kEnUs, true,
                                    true);
      ui->set_shortcuts_rule_editor_open(true);
      ui->set_shortcuts_rule_editor_mode(0);
      ui->set_shortcuts_rule_editor_when_index(2);
      ui->set_shortcuts_rule_editor_action_index(2);
      ui->set_shortcuts_rule_editor_accept("Control+Shift+3");
      ui->set_shortcuts_rule_editor_payload("ascii_punct");
      ui->set_shortcuts_rule_editor_target("luna_pinyin.custom.yaml");
      ui->set_shortcuts_rule_editor_preview(
          "{ when: has_menu, accept: Control+Shift+3, toggle: ascii_punct }");
      ui->set_shortcuts_rule_editor_can_save(true);
      CaptureShot(*ui, adapter, out_dir, "p5_rule_editor_920_dark_enUS.png",
                  920);
      ui->set_shortcuts_rule_editor_open(false);
    }

    // #44 p5_capture_680_light_zhCN.png (Armed state per SPEC-shortcuts.md §10.3)
    {
      ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 4, 0);
      auto st = make_shortcuts_fixture(hare::ShortcutCategory::kModes);
      hare::ApplyDirtyStateToUi(*ui, {hare::SettingsSection::kShortcuts},
                                hare::SettingsLocale::kZhCn);
      hare::ApplyShortcutsStateToUi(*ui, st, hare::SettingsLocale::kZhCn, true,
                                    true);
      ui->set_shortcuts_ctx_capture_active(true);
      ui->set_shortcuts_ctx_capture_title("中英文标点切换");
      ui->set_shortcuts_capture_state(1);
      ui->set_shortcuts_capture_countdown(8);
      CaptureShot(*ui, adapter, out_dir, "p5_capture_680_light_zhCN.png", 680);
      ui->set_shortcuts_ctx_capture_active(false);
      ui->set_shortcuts_capture_state(0);
    }

    // #44b p5_capture_preview_680_light_zhCN.png (Candidate Preview state)
    {
      ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 4, 0);
      auto st = make_shortcuts_fixture(hare::ShortcutCategory::kModes);
      hare::ApplyDirtyStateToUi(*ui, {hare::SettingsSection::kShortcuts},
                                hare::SettingsLocale::kZhCn);
      hare::ApplyShortcutsStateToUi(*ui, st, hare::SettingsLocale::kZhCn, true,
                                    true);
      ui->set_shortcuts_ctx_capture_active(true);
      ui->set_shortcuts_ctx_capture_title("中英文标点切换");
      ui->set_shortcuts_capture_state(2);
      ui->set_shortcuts_capture_candidate_key("Control+Shift+3");
      ui->set_shortcuts_capture_target_filename("luna_pinyin.custom.yaml");
      ui->set_shortcuts_capture_has_compat_pair(true);
      ui->set_shortcuts_capture_compat_pair_key("Control+Shift+numbersign");
      ui->set_shortcuts_capture_include_compat_pair(true);
      ui->set_shortcuts_capture_conflict_text(
          "注意：该按键可能覆盖现有方案规则。");
      ui->set_shortcuts_capture_conflict_blocking(false);
      CaptureShot(*ui, adapter, out_dir,
                  "p5_capture_preview_680_light_zhCN.png", 680);
      ui->set_shortcuts_ctx_capture_active(false);
      ui->set_shortcuts_capture_state(0);
    }

    // #45 p5_conflicts_920_light_zhCN.png
    {
      ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 4, 0);
      auto st = make_shortcuts_fixture(hare::ShortcutCategory::kRules);
      hare::ApplyDirtyStateToUi(*ui, {hare::SettingsSection::kShortcuts},
                                hare::SettingsLocale::kZhCn);
      hare::ApplyShortcutsStateToUi(*ui, st, hare::SettingsLocale::kZhCn, true,
                                    true);
      ui->set_shortcuts_conflicts_panel_open(true);
      CaptureShot(*ui, adapter, out_dir, "p5_conflicts_920_light_zhCN.png",
                  920);
      ui->set_shortcuts_conflicts_panel_open(false);
    }

    // #46 p5_recovery_680_dark_enUS.png
    {
      ResetUiState(*ui, hare::SettingsLocale::kEnUs, true, 4, 0);
      auto st = make_shortcuts_fixture(hare::ShortcutCategory::kModes);
      st.recovery_locked = true;
      st.recovery_backup_path =
          L"C:\\Users\\Demo\\Hare\\.hare-settings\\batch-20270101";
      st.dirty = false;
      st.dirty_targets.clear();
      st.can_apply = false;
      st.target_statuses.push_back(hare::ShortcutTargetStatus{
          hare::ConfigTarget{hare::ConfigTargetKind::kDefault, ""},
          "default.custom.yaml", false, 0, true, st.recovery_backup_path,
          "batch-20270101"});
      st.target_statuses.push_back(hare::ShortcutTargetStatus{
          hare::ConfigTarget{hare::ConfigTargetKind::kSchema, "luna_pinyin"},
          "luna_pinyin.custom.yaml", false, 0, true, st.recovery_backup_path,
          "batch-20270101"});
      st.status_level = "recovery";
      st.status_code = "recovery_required";
      hare::ApplyShortcutsStateToUi(*ui, st, hare::SettingsLocale::kEnUs, true,
                                    true);
      CaptureShot(*ui, adapter, out_dir, "p5_recovery_680_dark_enUS.png", 680);
    }

    // Non-baseline 680x560 minimum-height visual verification render
    {
      ResetUiState(*ui, hare::SettingsLocale::kZhCn, false, 4, 0);
      auto st = make_shortcuts_fixture(hare::ShortcutCategory::kModes);
      hare::ApplyDirtyStateToUi(*ui, {hare::SettingsSection::kShortcuts},
                                hare::SettingsLocale::kZhCn);
      hare::ApplyShortcutsStateToUi(*ui, st, hare::SettingsLocale::kZhCn, true,
                                    true);
      const uint32_t pw = static_cast<uint32_t>(std::lround(680 * 1.5f));
      const uint32_t ph = static_cast<uint32_t>(std::lround(560 * 1.5f));
      adapter->Configure(pw, ph, 1.5f);
      std::vector<slint::Rgb8Pixel> frame;
      adapter->RenderTo(&frame);
      adapter->SettleAndRenderTo(&frame);
      Check(HasNonTrivialVariance(frame), "Blank 680x560 screenshot");
      const auto min_path = out_dir / "p5_minheight_680x560_light_zhCN.png";
      Check(SaveRgb8Png(min_path, pw, ph, frame),
            "Failed saving 680x560 screenshot");
      std::cout << "[SHOT-EXTRA] " << min_path.string() << " (" << pw << "x"
                << ph << ")\n";
    }

    // Phase 5 Interactive Shortcuts & Real Slint Key-Dispatch Tests
    {
      hare::UserDirectoryResolution bound;
      bound.path = L"D:\\ShortcutsInteractiveTest";
      bound.origin = hare::UserDirectoryOrigin::kDefault;

      int shortcuts_apply_calls = 0;
      bool include_inh_eq = false;
      bool include_tab_conflict = false;
      bool tab_only_on_wanxiang = false;
      hare::SettingsRimeOps ops;
      ops.initialize_rime = [](std::string*) { return true; };
      ops.read_schema_catalog = []() {
        hare::SchemaCatalogResult c;
        c.ok = true;
        c.selected_schema_id = "luna_pinyin";
        c.schemas = {{"luna_pinyin", "Luna Pinyin"},
                     {"wanxiang_pro", "Wanxiang Pro"}};
        return c;
      };
      ops.ensure_user_dir = [](std::string*) { return true; };
      ops.read_descriptors = [](const std::string& sid) {
        hare::DescriptorCatalogSnapshot s;
        s.ok = true;
        s.schema_id = sid;
        s.schema_name = "Luna Pinyin";
        s.default_custom_snapshot = {weasel::FileHashState::kPresent, 101};
        s.default_custom_sha256 = "sha_def_p5";
        s.weasel_custom_snapshot = {weasel::FileHashState::kPresent, 102};
        s.weasel_custom_sha256 = "sha_wsl_p5";
        s.schema_custom_snapshot = {weasel::FileHashState::kPresent, 103};
        s.schema_custom_sha256 = "sha_s1_p5";
        auto add_nav = [&](const char* id, const char* focus) {
          hare::SettingDescriptor d;
          d.id = id;
          d.source = hare::DescriptorSource::kSpecialized;
          d.target = hare::ConfigTarget{hare::ConfigTargetKind::kDefault, ""};
          d.type = hare::DescriptorValueType::kAction;
          d.label = id;
          d.owner = "shortcuts";
          d.focus_item = focus;
          s.descriptors.push_back(d);
        };
        add_nav("nav.shortcuts.punct", "hk-ascii-punct");
        add_nav("nav.shortcuts.select_keys", "hk-select-keys");
        add_nav("nav.shortcuts.rules", "hk-rule-search");
        add_nav("nav.shortcuts.symbol_expand", "hk-symbol-expand");
        return s;
      };
      ops.read_shortcuts = [&](const hare::ShortcutReadRequest& req) {
        hare::ShortcutSnapshot snap;
        snap.ok = true;
        snap.default_source_verified = true;
        snap.default_attribution_exact = true;
        snap.user_dir = req.user_dir;
        snap.shared_dir = req.shared_dir;
        snap.catalog.ok = true;
        snap.catalog.schemas = {{"luna_pinyin", "Luna Pinyin"},
                                {"wanxiang_pro", "Wanxiang Pro"}};
        snap.catalog.selected_schema_id = "luna_pinyin";
        snap.selected_schema_id = "luna_pinyin";
        snap.global.switcher_hotkeys = {"Control+grave", "F4"};
        snap.global.default_switcher_hotkeys = {"Control+grave", "F4"};
        snap.global.page_size = 5;
        hare::ShortcutSchemaSnapshot ss;
        ss.target = {"luna_pinyin", "Luna Pinyin"};
        ss.source_verified = true;
        ss.attribution_exact = true;
        ss.can_safely_materialize_detached = true;
        ss.can_safely_materialize_local = true;
        ss.import_preset = "default";
        ss.has_key_binder = true;
        ss.has_ascii_composer = true;
        ss.has_selector = true;
        ss.has_editor = true;
        ss.has_navigator = true;
        ss.has_local_ascii_switch_map = false;
        ss.ascii_switch_keys = {
            {"Shift_L", "inline_ascii"},
            {"Shift_R", "commit_text"},
            {"Control_L", "noop"},
            {"Control_R", "noop"},
            {"Caps_Lock", "inline_ascii"},
            {"Eisu_toggle", "clear"},
        };
        ss.page_size = 5;
        ss.symbol_snapshot.ok = true;
        ss.symbol_snapshot.schema_id = "luna_pinyin";
        ss.symbol_snapshot.enabled = true;
        ss.symbol_snapshot.ownership = hare::SymbolOwnershipStatus::kManaged;
        ss.symbol_snapshot.modules_present = true;
        ss.symbol_snapshot.expand_key = "F8";
        auto r_inh = make_shortcut_rule(
            "r_inh", "minus", hare::ShortcutCondition::kHasMenu,
            hare::ShortcutActionKind::kSend, "Page_Up",
            hare::ShortcutOrigin::kDefault, "default.yaml");
        r_inh.semantic_fingerprint = hare::ComputeBindingSemanticId(
            "has_menu", "minus", "send", "Page_Up");
        auto r_inh_eq = make_shortcut_rule(
            "r_inh_eq", "equal", hare::ShortcutCondition::kHasMenu,
            hare::ShortcutActionKind::kSend, "Page_Down",
            hare::ShortcutOrigin::kDefault, "default.yaml");
        r_inh_eq.semantic_fingerprint = hare::ComputeBindingSemanticId(
            "has_menu", "equal", "send", "Page_Down");
        snap.global.default_effective_rules = {r_inh};
        ss.effective_rules = {r_inh};
        if (include_inh_eq) {
          snap.global.default_effective_rules.push_back(r_inh_eq);
          ss.effective_rules.push_back(r_inh_eq);
        }
        ss.effective_rules.push_back(make_shortcut_rule(
            "r_cust", "Control+q", hare::ShortcutCondition::kComposing,
            hare::ShortcutActionKind::kSend, "Escape",
            hare::ShortcutOrigin::kUserCustom, "luna_pinyin.custom.yaml"));
        if (include_tab_conflict) {
          auto add_tab = [&](const char* id, const char* key, const char* pay) {
            auto rt = make_shortcut_rule(
                id, key, hare::ShortcutCondition::kHasMenu,
                hare::ShortcutActionKind::kSend, pay,
                hare::ShortcutOrigin::kDefault, "default.yaml");
            rt.semantic_fingerprint =
                hare::ComputeBindingSemanticId("has_menu", key, "send", pay);
            snap.global.default_effective_rules.push_back(rt);
            ss.effective_rules.push_back(rt);
          };
          add_tab("r_tab_0", "Tab", "Page_Down");
          add_tab("r_tab_1", "Shift+Tab", "Page_Up");
          add_tab("r_tab_2", "ISO_Left_Tab", "Page_Up");
          hare::ShortcutProcessorBinding sb;
          sb.processor = "selector";
          sb.config_path = "selector/bindings";
          sb.key = hare::ParseShortcutKey("Tab",
                                          hare::ShortcutKeyPurpose::kProcessorMap)
                       .key;
          sb.action = "next_candidate";
          sb.origin = hare::ShortcutOrigin::kDefault;
          ss.selector_bindings.push_back(sb);
          snap.global.selector_bindings.push_back(sb);
        }
        snap.schemas["luna_pinyin"] = ss;
        hare::ShortcutSchemaSnapshot ss2 = ss;
        ss2.target = {"wanxiang_pro", "Wanxiang Pro"};
        if (tab_only_on_wanxiang) {
          auto add_wx_tab = [&](const char* id, const char* key,
                                const char* pay) {
            auto rt = make_shortcut_rule(
                id, key, hare::ShortcutCondition::kHasMenu,
                hare::ShortcutActionKind::kSend, pay,
                hare::ShortcutOrigin::kDefault, "default.yaml");
            rt.semantic_fingerprint =
                hare::ComputeBindingSemanticId("has_menu", key, "send", pay);
            ss2.effective_rules.push_back(rt);
          };
          add_wx_tab("wx_tab_0", "Tab", "Page_Down");
          add_wx_tab("wx_tab_1", "Shift+Tab", "Page_Up");
          add_wx_tab("wx_tab_2", "ISO_Left_Tab", "Page_Up");
          hare::ShortcutProcessorBinding sb;
          sb.processor = "selector";
          sb.config_path = "selector/bindings";
          sb.key = hare::ParseShortcutKey("Tab",
                                          hare::ShortcutKeyPurpose::kProcessorMap)
                       .key;
          sb.action = "next_candidate";
          sb.origin = hare::ShortcutOrigin::kDefault;
          ss2.selector_bindings.push_back(sb);
        }
        snap.schemas["wanxiang_pro"] = ss2;
        hare::ShortcutDocument doc_def;
        doc_def.doc.ok = true;
        doc_def.doc.target =
            hare::ConfigTarget{hare::ConfigTargetKind::kDefault, ""};
        doc_def.doc.sha256 = "sha_def_p5";
        doc_def.doc.file_snapshot.state = weasel::FileHashState::kPresent;
        doc_def.doc.file_snapshot.hash = 101;
        snap.documents[doc_def.doc.target] = doc_def;
        hare::ShortcutDocument doc_wsl;
        doc_wsl.doc.ok = true;
        doc_wsl.doc.target =
            hare::ConfigTarget{hare::ConfigTargetKind::kWeasel, ""};
        doc_wsl.doc.sha256 = "sha_wsl_p5";
        doc_wsl.doc.file_snapshot.state = weasel::FileHashState::kPresent;
        doc_wsl.doc.file_snapshot.hash = 102;
        snap.documents[doc_wsl.doc.target] = doc_wsl;
        hare::ShortcutDocument doc_s1;
        doc_s1.doc.ok = true;
        doc_s1.doc.target = hare::ConfigTarget{hare::ConfigTargetKind::kSchema,
                                               "luna_pinyin"};
        doc_s1.doc.sha256 = "sha_s1_p5";
        doc_s1.doc.file_snapshot.state = weasel::FileHashState::kPresent;
        doc_s1.doc.file_snapshot.hash = 103;
        snap.documents[doc_s1.doc.target] = doc_s1;
        hare::ShortcutDocument doc_s2;
        doc_s2.doc.ok = true;
        doc_s2.doc.target = hare::ConfigTarget{hare::ConfigTargetKind::kSchema,
                                               "wanxiang_pro"};
        doc_s2.doc.sha256 = "sha_s2_p5";
        doc_s2.doc.file_snapshot.state = weasel::FileHashState::kPresent;
        doc_s2.doc.file_snapshot.hash = 104;
        snap.documents[doc_s2.doc.target] = doc_s2;
        return snap;
      };
      ops.apply_shortcuts = [&](const hare::ShortcutApplyRequest& req) {
        ++shortcuts_apply_calls;
        hare::ShortcutApplyResult res;
        res.code = hare::ConfigTransactionCode::kOk;
        res.all_final_snapshots_match_published = true;
        res.has_trusted_refresh = true;
        res.refreshed_snapshot = ops.read_shortcuts(hare::ShortcutReadRequest{
            req.user_dir, req.shared_dir, req.preferred_schema_id, {}});
        for (const auto& [t, _] : req.drafts) {
          hare::SettingsBatchTargetResult tr;
          tr.target = t;
          tr.published = true;
          tr.final_snapshot_matches_published = true;
          res.target_results.push_back(tr);
        }
        return res;
      };
      ops.validate_shortcut_key = [](const std::string& raw,
                                         hare::ShortcutKeyPurpose purpose) {
        hare::ShortcutKeyResolver ext;
        ext.get_keycode_by_name = [](const char* name) -> int {
          return (name && std::string(name) == "XF86Launch1") ? 0x1008FF41 : 0;
        };
        ext.get_key_name = [](int kc) -> const char* {
          return (kc == 0x1008FF41) ? "XF86Launch1" : nullptr;
        };
        if (raw.find("XF86Launch1") != std::string::npos) {
          return hare::ParseShortcutKey(raw, purpose, &ext);
        }
        hare::ShortcutKeyParseResult res;
        res.ok = false;
        res.code = "unknown_key";
        res.diagnostic = "Unknown extended key";
        return res;
      };
      ops.finalize_rime = []() {};

      ResetUiState(*ui, hare::SettingsLocale::kEnUs, false, 0, 0);
      hare::SettingsBindings* bptr = nullptr;
      hare::SettingsSessionCallbacks scbs;
      scbs.on_route_changed = [&](const hare::SettingsRoute& r) {
        if (bptr) bptr->HandleRouteChanged(r);
      };
      scbs.on_general_changed = [&](const hare::GeneralViewState& s) {
        if (bptr) bptr->HandleGeneralChanged(s);
      };
      scbs.on_shortcuts_changed = [&](const hare::ShortcutsViewState& s) {
        if (bptr) bptr->HandleShortcutsChanged(s);
      };
      scbs.on_dirty_changed = [&](const std::set<hare::SettingsSection>& d) {
        if (bptr) bptr->HandleDirtyChanged(d);
      };
      scbs.disable_preview_renderers_for_test = true;
      hare::SettingsSession sess(
          bound, std::move(ops),
          [](hare::SettingsRime*) { return hare::CloudSettingsOps{}; },
          std::move(scbs));
      hare::SettingsBindings bindings(ui, &sess, hare::SettingsLocale::kEnUs,
                                      hare::SettingsPlatformCallbacks{});
      bptr = &bindings;
      bindings.Attach();
      Check(sess.Start([]() { return true; }, /*auto_load_cloud=*/false),
            "P5 interactive session started");

      auto pump = [&]() {
        sess.DrainCompletions();
        slint::platform::update_timers_and_animations();
        std::vector<slint::Rgb8Pixel> frame;
        adapter->RenderTo(&frame);
      };
      auto wait_ok = [&](const std::function<bool()>& pred) {
        const auto dl =
            std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < dl) {
          pump();
          if (pred()) return true;
          ::Sleep(10);
        }
        return false;
      };
      const slint::SharedString kCtrl(slint::platform::key_codes::Control);
      const slint::SharedString kAlt(slint::platform::key_codes::Alt);
      const slint::SharedString kShift(slint::platform::key_codes::Shift);
      const slint::SharedString kTab(slint::platform::key_codes::Tab);
      const slint::SharedString kBacktab(slint::platform::key_codes::Backtab);
      const slint::SharedString kEsc(slint::platform::key_codes::Escape);
      const slint::SharedString kRet(slint::platform::key_codes::Return);
      const slint::SharedString kBksp(slint::platform::key_codes::Backspace);
      const slint::SharedString kUp(slint::platform::key_codes::UpArrow);
      const slint::SharedString kF8(slint::platform::key_codes::F8);
      auto press_combo = [&](bool c, bool a, bool s,
                             const slint::SharedString& key) {
        if (c) ui->window().dispatch_key_press_event(kCtrl);
        if (a) ui->window().dispatch_key_press_event(kAlt);
        if (s) ui->window().dispatch_key_press_event(kShift);
        ui->window().dispatch_key_press_event(key);
        ui->window().dispatch_key_release_event(key);
        if (s) ui->window().dispatch_key_release_event(kShift);
        if (a) ui->window().dispatch_key_release_event(kAlt);
        if (c) ui->window().dispatch_key_release_event(kCtrl);
        pump();
      };

      adapter->Configure(1380, 1140, 1.5f);
      pump();
      ui->invoke_focus_global_keys();
      pump();

      // Exact Ctrl+1..7 routing & modifier rejection
      press_combo(true, false, false, "5");
      Check(wait_ok([&]() {
              return sess.CurrentRoute().section ==
                         hare::SettingsSection::kShortcuts &&
                     sess.Shortcuts().State().loaded;
            }),
            "Ctrl+5 navigates to Shortcuts and loads it");
      press_combo(true, false, false, "6");
      Check(wait_ok([&]() {
              return sess.CurrentRoute().section ==
                         hare::SettingsSection::kGeneral &&
                     sess.General().State().loaded;
            }),
            "Ctrl+6 navigates to General");
      press_combo(true, false, false, "7");
      Check(sess.CurrentRoute().section == hare::SettingsSection::kImport,
            "Ctrl+7 navigates to Import");
      press_combo(true, true, false, "5");
      Check(sess.CurrentRoute().section == hare::SettingsSection::kImport,
            "Ctrl+Alt+5 must NOT navigate away from Import");
      press_combo(true, false, true, "5");
      Check(sess.CurrentRoute().section == hare::SettingsSection::kImport,
            "Ctrl+Shift+5 must NOT navigate away from Import");
      press_combo(true, false, false, "k");
      Check(sess.CurrentRoute().section == hare::SettingsSection::kGeneral,
            "Ctrl+K opens General search");

      // General search semantic focus jumps into Shortcuts
      ui->invoke_gen_action_clicked("nav.shortcuts.punct");
      Check(wait_ok([&]() {
              return sess.CurrentRoute().section ==
                         hare::SettingsSection::kShortcuts &&
                     sess.Shortcuts().State().active_category ==
                         hare::ShortcutCategory::kModes &&
                     bindings.LastAppliedFocusItemForTest() == "hk-ascii-punct";
            }),
            "nav.shortcuts.punct jumps to kModes and focuses hk-ascii-punct");
      sess.Navigate({hare::SettingsSection::kGeneral, hare::SettingsSubview::kNone});
      pump();
      ui->invoke_gen_action_clicked("nav.shortcuts.select_keys");
      Check(wait_ok([&]() {
              return sess.Shortcuts().State().active_category ==
                         hare::ShortcutCategory::kCandidates &&
                     bindings.LastAppliedFocusItemForTest() == "hk-select-keys";
            }),
            "nav.shortcuts.select_keys focuses hk-select-keys");
      ui->window().dispatch_key_press_event("a");
      ui->window().dispatch_key_release_event("a");
      pump();
      Check(std::string(ui->get_shortcuts_alt_select_keys_text()).find('a') !=
                std::string::npos,
            "hk-select-keys receives keyboard input after jump");
      sess.Shortcuts().DiscardDrafts();

      sess.Navigate({hare::SettingsSection::kGeneral, hare::SettingsSubview::kNone});
      pump();
      ui->invoke_gen_action_clicked("nav.shortcuts.rules");
      Check(wait_ok([&]() {
              return sess.Shortcuts().State().active_category ==
                         hare::ShortcutCategory::kRules &&
                     bindings.LastAppliedFocusItemForTest() == "hk-rule-search";
            }),
            "nav.shortcuts.rules focuses hk-rule-search");
      ui->window().dispatch_key_press_event("p");
      ui->window().dispatch_key_release_event("p");
      pump();
      Check(std::string(ui->get_shortcuts_rule_search_query()).find('p') !=
                std::string::npos,
            "hk-rule-search receives keyboard input after jump");
      ui->invoke_shortcuts_rule_search_cleared();

      sess.Navigate({hare::SettingsSection::kGeneral, hare::SettingsSubview::kNone});
      pump();
      ui->invoke_gen_action_clicked("nav.shortcuts.symbol_expand");
      Check(wait_ok([&]() {
              return sess.Shortcuts().State().active_category ==
                         hare::ShortcutCategory::kFeatures &&
                     bindings.LastAppliedFocusItemForTest() ==
                         "hk-symbol-expand";
            }),
            "nav.shortcuts.symbol_expand focuses hk-symbol-expand");

      // Shortcuts symbol-key F6..F9 edit & discard reverts cleanly
      ui->invoke_shortcuts_symbol_key_selected("F6");
      pump();
      Check(sess.Shortcuts().State().dirty &&
                std::string(ui->get_shortcuts_symbol_current_key()) == "F6",
            "Shortcuts symbol key edit sets F6 dirty");
      ui->invoke_shortcuts_discard();
      pump();
      Check(!sess.Shortcuts().State().dirty &&
                std::string(ui->get_shortcuts_symbol_current_key()) == "F8",
            "Shortcuts discard reverts symbol key back to F8");

      // HareKeyCapture real key dispatch: Tab, Shift+Tab, Escape, Return, BackSpace,
      // Control+period, Control+Shift+3/#, brackets, arrows, F8, autorepeat, modifier-only,
      // unsupported, cancel on route change / CancelActiveShortcutCapture.
      ui->invoke_shortcuts_category_selected(0);
      pump();
      auto arm_row = [&]() {
        ui->invoke_shortcuts_start_row_capture("punct:ascii_punct");
        pump();
        Check(ui->get_shortcuts_capture_armed() &&
                  ui->get_shortcuts_capture_state() == 1,
              "HareKeyCapture armed state");
      };
      arm_row();
      press_combo(true, false, false, ".");
      Check(ui->get_shortcuts_capture_state() == 2 &&
                std::string(ui->get_shortcuts_capture_candidate_key()) ==
                    "Control+period",
            "HareKeyCapture captures Control+period");
      // Ctrl+S suppressed in armed state; confirm key marks dirty without auto-saving
      ui->invoke_shortcuts_confirm_capture(false);
      pump();
      Check(ui->get_shortcuts_capture_state() == 0 &&
                sess.Shortcuts().State().dirty && shortcuts_apply_calls == 0,
            "Confirm capture stages draft without auto-saving");

      arm_row();
      press_combo(true, false, true, "3");
      Check(ui->get_shortcuts_capture_state() == 2 &&
                std::string(ui->get_shortcuts_capture_candidate_key()) ==
                    "Control+Shift+3" &&
                ui->get_shortcuts_capture_has_compat_pair() &&
                std::string(ui->get_shortcuts_capture_compat_pair_key()) ==
                    "Control+Shift+numbersign",
            "HareKeyCapture exposes Shift compat pair for Control+Shift+3");
      ui->invoke_shortcuts_cancel_capture();
      pump();

      for (const auto& [label, key, expected] :
           std::vector<std::tuple<const char*, slint::SharedString, const char*>>{
               {"Tab", kTab, "Tab"},
               {"Shift+Tab", kBacktab, "ISO_Left_Tab"},
               {"Escape", kEsc, "Escape"},
               {"Return", kRet, "Return"},
               {"BackSpace", kBksp, "BackSpace"},
               {"UpArrow", kUp, "Up"},
               {"F8", kF8, "F8"},
               {"bracketleft", "[", "bracketleft"},
               {"bracketright", "]", "bracketright"},
           }) {
        arm_row();
        ui->window().dispatch_key_press_event(key);
        ui->window().dispatch_key_release_event(key);
        pump();
        Check(ui->get_shortcuts_capture_state() == 2 &&
                  std::string(ui->get_shortcuts_capture_candidate_key()) ==
                      expected,
              std::string("HareKeyCapture captures ") + label + " as " +
                  expected + " (got " +
                  std::string(ui->get_shortcuts_capture_candidate_key()) + ")");
        ui->invoke_shortcuts_cancel_capture();
        pump();
      }

      // Modifier-only & autorepeat ignored while armed
      arm_row();
      ui->window().dispatch_key_press_event(kCtrl);
      ui->window().dispatch_key_release_event(kCtrl);
      ui->invoke_shortcuts_key_captured(true, false, false, false, false, true, "a");
      pump();
      Check(ui->get_shortcuts_capture_state() == 1,
            "Modifier-only and autorepeat keep capture Armed");
      // AltGr-composed event rejected -> state 3 (P2-04)
      ui->invoke_shortcuts_key_captured(true, true, false, false, true, false, "@");
      pump();
      Check(ui->get_shortcuts_capture_state() == 3,
            "AltGr capture transitions to unsupported state 3");
      // Unsupported event -> state 3
      arm_row();
      ui->invoke_shortcuts_key_captured(false, false, false, false, false, false, "");
      pump();
      Check(ui->get_shortcuts_capture_state() == 3,
            "Unsupported capture transitions to state 3");
      ui->invoke_shortcuts_cancel_capture();
      pump();

      // P2-04: Switcher compat pairing adds BOTH keys respecting 8-key cap.
      ui->invoke_shortcuts_category_selected(3);
      pump();
      ui->invoke_shortcuts_start_switcher_capture();
      pump();
      press_combo(true, false, true, "3");
      Check(ui->get_shortcuts_capture_state() == 2 &&
                ui->get_shortcuts_capture_has_compat_pair() &&
                std::string(ui->get_shortcuts_capture_compat_pair_key()) ==
                    "Control+Shift+numbersign",
            "Switcher capture offers compat pair when room exists");
      ui->invoke_shortcuts_confirm_capture(true);
      pump();
      {
        const auto& hks = sess.Shortcuts().State().switcher_hotkeys;
        Check(std::find(hks.begin(), hks.end(), "Control+Shift+3") != hks.end() &&
                  std::find(hks.begin(), hks.end(),
                            "Control+Shift+numbersign") != hks.end(),
              "Switcher confirm(true) adds BOTH primary and compat hotkeys");
      }
      sess.Shortcuts().DiscardDrafts();
      pump();

      // D1: Custom paging `when` dropdown indices 0..4 round-trip accurately.
      // Add a schema-local Page_Down rule (no inherited Page_Down in fixture)
      // so editing its condition via the dropdown runs directly without
      // requiring detached projection confirmation or unshadowing r_inh.
      ui->invoke_shortcuts_rule_open_add();
      pump();
      ui->invoke_shortcuts_rule_editor_when_changed(2);    // has_menu
      ui->invoke_shortcuts_rule_editor_action_changed(0);  // send
      ui->invoke_shortcuts_rule_editor_payload_edited("Page_Down");
      ui->set_shortcuts_rule_editor_accept("equal");
      ui->invoke_shortcuts_rule_editor_accept_edited("equal");
      pump();
      ui->invoke_shortcuts_rule_editor_save();
      pump();
      for (int ci = 0; ci < 5; ++ci) {
        static const char* const kExpected[5] = {
            "predicting", "paging", "has_menu", "composing", "always"};
        ui->invoke_shortcuts_custom_paging_condition_changed("paging:next", ci);
        pump();
        auto cp_model = ui->get_shortcuts_custom_paging_rows();
        Check(cp_model && cp_model->row_count() >= 2 &&
                  cp_model->row_data(1)->condition_index == ci &&
                  std::string(cp_model->row_data(1)->condition_text) ==
                      kExpected[ci],
              std::string("D1 custom paging condition index ") +
                  std::to_string(ci) + " maps to " + kExpected[ci]);
      }
      sess.Shortcuts().DiscardDrafts();
      pump();

      // D2: Caps_Lock coerced legacy value displays labeled item at idx 4,
      // and picking idx 3 (clear) removes legacy item and warning.
      {
        auto am = ui->get_shortcuts_ascii_primary_keys();
        bool found_legacy = false;
        for (size_t i = 0; i < am->row_count(); ++i) {
          const auto row = *am->row_data(i);
          if (std::string(row.key_name) == "Caps_Lock") {
            found_legacy = row.coerced_warning && row.value_index == 4 &&
                           row.value_labels && row.value_labels->row_count() == 5;
          }
        }
        Check(found_legacy,
              "D2 Caps_Lock legacy value shown at index 4 with warning");
        ui->invoke_shortcuts_ascii_key_changed("Caps_Lock", 3);
        pump();
        if (ui->get_shortcuts_ascii_pin_confirm_open()) {
          ui->invoke_shortcuts_ascii_pin_confirm();
          pump();
        }
        auto am2 = ui->get_shortcuts_ascii_primary_keys();
        bool cleared = false;
        for (size_t i = 0; i < am2->row_count(); ++i) {
          const auto row = *am2->row_data(i);
          if (std::string(row.key_name) == "Caps_Lock") {
            cleared = !row.coerced_warning && row.value_index == 3 &&
                      row.value_labels && row.value_labels->row_count() == 4;
          }
        }
        Check(cleared,
              "D2 selecting clear removes Caps_Lock legacy item and warning");
      }
      sess.Shortcuts().DiscardDrafts();
      pump();

      // D6: toggle-expand flips row.expanded on real rule rows.
      ui->invoke_shortcuts_rule_action("r_inh", "toggle-expand");
      pump();
      {
        auto rm = ui->get_shortcuts_rule_rows();
        bool exp = false;
        for (size_t i = 0; i < rm->row_count(); ++i) {
          if (std::string(rm->row_data(i)->rule_id) == "r_inh")
            exp = rm->row_data(i)->expanded;
        }
        Check(exp, "D6 rule-action toggle-expand expands rule details");
      }
      ui->invoke_shortcuts_rule_action("r_inh", "toggle-expand");
      pump();

      // P1-13: Rule editor manual input works WITHOUT arming capture.
      ui->invoke_shortcuts_rule_open_add();
      pump();
      ui->invoke_shortcuts_rule_editor_payload_edited("ascii_punct");
      ui->invoke_shortcuts_rule_editor_action_changed(2);  // toggle
      ui->invoke_shortcuts_rule_editor_accept_edited("F9");
      pump();
      Check(ui->get_shortcuts_rule_editor_can_save() &&
                std::string(ui->get_shortcuts_rule_editor_preview())
                        .find("F9") != std::string::npos,
            "P1-13 manual rule editor input updates preview & can-save");
      ui->invoke_shortcuts_rule_editor_save();
      pump();
      {
        bool saw_f9 = false;
        for (const auto& r : sess.Shortcuts().State().effective_rules) {
          if (r.event.canonical == "F9")
            saw_f9 = true;
        }
        Check(saw_f9, "P1-13 rule editor saves manually entered key F9");
      }
      sess.Shortcuts().DiscardDrafts();
      pump();

      // P2-03 + R2-P2-01: Async extended key validation, REAL save into draft
      // effective rules, and stale callback rejection.
      ui->invoke_shortcuts_rule_open_add();
      pump();
      ui->invoke_shortcuts_rule_editor_payload_edited("ascii_punct");
      ui->invoke_shortcuts_rule_editor_action_changed(2);
      ui->set_shortcuts_rule_editor_accept("XF86Launch1");
      ui->invoke_shortcuts_rule_editor_accept_edited("XF86Launch1");
      Check(wait_ok([&]() { return ui->get_shortcuts_rule_editor_can_save(); }),
            "P2-03 async worker validates extended key XF86Launch1");
      ui->invoke_shortcuts_rule_editor_save();
      pump();
      {
        bool saw_xf86 = false;
        for (const auto& r : sess.Shortcuts().State().effective_rules) {
          if (r.event.canonical == "XF86Launch1")
            saw_xf86 = true;
        }
        Check(sess.Shortcuts().State().dirty && saw_xf86,
              "R2-P2-01 validated extended key XF86Launch1 saves into draft");
      }
      sess.Shortcuts().DiscardDrafts();
      pump();
      ui->invoke_shortcuts_rule_open_add();
      pump();
      ui->invoke_shortcuts_rule_editor_payload_edited("ascii_punct");
      ui->invoke_shortcuts_rule_editor_action_changed(2);
      ui->set_shortcuts_rule_editor_accept("XF86Launch1");
      ui->invoke_shortcuts_rule_editor_accept_edited("XF86Launch1");
      ui->set_shortcuts_rule_editor_accept("F6");
      ui->invoke_shortcuts_rule_editor_accept_edited("F6");
      pump();
      Check(std::string(ui->get_shortcuts_rule_editor_accept()) == "F6" &&
                ui->get_shortcuts_rule_editor_can_save(),
            "P2-03 stale async callback does not overwrite newer key F6");
      ui->invoke_shortcuts_rule_editor_cancel();
      pump();

      // R3-P2-01: Modifier + extended key async validation, preview, and draft
      // save without double-prefixing modifiers!
      for (const char* mod_key : {"Control+XF86Launch1", "Shift+XF86Launch1"}) {
        ui->invoke_shortcuts_rule_open_add();
        pump();
        ui->invoke_shortcuts_rule_editor_payload_edited("ascii_punct");
        ui->invoke_shortcuts_rule_editor_action_changed(2);
        ui->set_shortcuts_rule_editor_accept(mod_key);
        ui->invoke_shortcuts_rule_editor_accept_edited(mod_key);
        Check(wait_ok([&]() { return ui->get_shortcuts_rule_editor_can_save(); }),
              std::string("R3-P2-01 validates ") + mod_key);
        Check(std::string(ui->get_shortcuts_rule_editor_preview()).find(mod_key) !=
                  std::string::npos,
              std::string("R3-P2-01 preview keeps canonical ") + mod_key);
        ui->invoke_shortcuts_rule_editor_save();
        pump();
        bool saw_mk = false;
        for (const auto& r : sess.Shortcuts().State().effective_rules) {
          if (r.event.canonical == mod_key)
            saw_mk = true;
        }
        Check(sess.Shortcuts().State().dirty && saw_mk,
              std::string("R3-P2-01 saves ") + mod_key + " into draft");
        sess.Shortcuts().DiscardDrafts();
        pump();
      }

      // R2-P1-05 UI: Inherited preset disable confirmation & cancel/commit.
      include_inh_eq = true;
      sess.Shortcuts().Refresh();
      Check(wait_ok([&]() {
        return sess.Shortcuts().State().effective_rules.size() == 3u;
      }), "R2-P1-05 inherited minus/equal fixture refreshed");
      ui->invoke_shortcuts_preset_toggled(0, false);
      pump();
      Check(ui->get_shortcuts_disable_confirm_open() &&
                !sess.Shortcuts().State().dirty,
            "R2-P1-05 inherited preset disable opens confirm banner cleanly");
      ui->invoke_shortcuts_disable_confirm_no();
      pump();
      Check(!ui->get_shortcuts_disable_confirm_open() &&
                !sess.Shortcuts().State().dirty,
            "R2-P1-05 cancel leaves draft clean");
      ui->invoke_shortcuts_preset_toggled(0, false);
      pump();
      Check(ui->get_shortcuts_disable_confirm_open(),
            "R2-P1-05 re-trigger opens confirm banner");
      ui->invoke_shortcuts_disable_confirm_yes();
      pump();
      Check(!ui->get_shortcuts_disable_confirm_open() &&
                sess.Shortcuts().State().dirty,
            "R2-P1-05 confirm commits inherited preset disable");
      sess.Shortcuts().DiscardDrafts();
      pump();

      // R2-P1-05 UI: Atomic Tab conflict resolution through confirmation banner.
      include_tab_conflict = true;
      sess.Shortcuts().Refresh();
      Check(wait_ok([&]() {
        return sess.Shortcuts().State().selector_bindings.size() == 1u;
      }), "R2-P1-05 Tab conflict fixture refreshed");
      ui->invoke_shortcuts_resolve_tab_conflict(0);
      pump();
      Check(ui->get_shortcuts_disable_confirm_open() &&
                !sess.Shortcuts().State().dirty &&
                sess.Shortcuts().State().selector_bindings.size() == 1u,
            "R2-P1-05 Tab conflict resolution holds pending banner atomically");
      ui->invoke_shortcuts_disable_confirm_yes();
      pump();
      Check(!ui->get_shortcuts_disable_confirm_open() &&
                sess.Shortcuts().State().dirty &&
                sess.Shortcuts().State().selector_bindings.empty(),
            "R2-P1-05 Tab conflict confirm commits all 3 steps atomically");
      include_inh_eq = false;
      include_tab_conflict = false;
      sess.Shortcuts().DiscardDrafts();
      sess.Shortcuts().Refresh();
      Check(wait_ok([&]() {
        return sess.Shortcuts().State().selector_bindings.empty() &&
               sess.Shortcuts().State().effective_rules.size() == 2u;
      }), "R2-P1-05 Tab conflict fixture restored");

      // R3-P1-04: Tab conflict banner & resolution strictly scoped to target
      // schema (ONLY wanxiang_pro has Tab conflict while luna_pinyin is active).
      include_inh_eq = true;
      tab_only_on_wanxiang = true;
      sess.Shortcuts().Refresh();
      Check(wait_ok([&]() {
        return sess.Shortcuts().State().effective_rules.size() == 3u;
      }), "R3-P1-04 wanxiang-only Tab conflict fixture refreshed");
      Check(!ui->get_shortcuts_tab_conflict_visible() &&
                std::string(ui->get_shortcuts_tab_conflict_id()).empty(),
            "R3-P1-04 Tab conflict banner hidden on clean luna_pinyin");
      sess.Shortcuts().SelectSchema("wanxiang_pro");
      pump();
      const std::string wx_cid(ui->get_shortcuts_tab_conflict_id());
      Check(ui->get_shortcuts_tab_conflict_visible() && !wx_cid.empty(),
            "R3-P1-04 Tab conflict banner visible on wanxiang_pro");
      sess.Shortcuts().SelectSchema("luna_pinyin");
      pump();
      Check(!ui->get_shortcuts_tab_conflict_visible(),
            "R3-P1-04 Tab conflict banner hidden again on luna_pinyin");
      ui->invoke_shortcuts_conflict_resolve(wx_cid.c_str(), "keep_word");
      pump();
      Check(ui->get_shortcuts_disable_confirm_open() &&
                !sess.Shortcuts().State().dirty,
            "R3-P1-04 resolving wanxiang_pro holds pending banner");
      ui->invoke_shortcuts_disable_confirm_yes();
      pump();
      Check(sess.Shortcuts().HasDirtyTarget(
                hare::ConfigTarget{hare::ConfigTargetKind::kSchema,
                                   "wanxiang_pro"}) &&
                !sess.Shortcuts().HasDirtyTarget(
                    hare::ConfigTarget{hare::ConfigTargetKind::kSchema,
                                       "luna_pinyin"}) &&
                !sess.Shortcuts().HasDirtyTarget(
                    hare::ConfigTarget{hare::ConfigTargetKind::kDefault, ""}),
            "R3-P1-04 resolves ONLY wanxiang_pro, never luna_pinyin or global");
      {
        hare::ShortcutResolution bad_res;
        bad_res.kind = hare::ShortcutResolutionKind::kKeepTabWord;
        Check(!sess.Shortcuts().ResolveConflict("stale_conflict_id", bad_res),
              "R3-P1-04 rejects stale conflict_id");
      }
      include_inh_eq = false;
      tab_only_on_wanxiang = false;
      sess.Shortcuts().DiscardDrafts();
      sess.Shortcuts().Refresh();
      Check(wait_ok([&]() {
        return sess.Shortcuts().State().effective_rules.size() == 2u;
      }), "R3-P1-04 fixture restored");

      // P2-02: Processor add/edit/remove for ascii_composer, editor, navigator.
      ui->invoke_shortcuts_processor_add("ascii_composer", "", "Return", 0);
      pump();
      Check(ui->get_shortcuts_ascii_binding_rows()->row_count() >= 1,
            "P2-02 ascii_composer binding added");
      {
        const std::string rid(
            ui->get_shortcuts_ascii_binding_rows()->row_data(0)->row_id);
        ui->invoke_shortcuts_processor_action_changed(rid.c_str(), 2);  // noop
        pump();
        Check(std::string(ui->get_shortcuts_ascii_binding_rows()
                              ->row_data(0)
                              ->action) == "noop",
              "P2-02 ascii_composer binding edited to noop");
        ui->invoke_shortcuts_processor_remove(rid.c_str());
        pump();
      }
      ui->invoke_shortcuts_processor_add("editor", "", "Control+k", 0);
      ui->invoke_shortcuts_processor_add("navigator", "", "Control+j", 1);
      pump();
      Check(sess.Shortcuts().State().dirty,
            "P2-02 editor & navigator bindings added to draft");
      sess.Shortcuts().DiscardDrafts();
      pump();

      // Re-dirty via capture so Ctrl+S check below has a clean dirty draft.
      arm_row();
      press_combo(true, false, false, ".");
      ui->invoke_shortcuts_confirm_capture(false);
      pump();

      // Capture cancels on Ctrl+S suppression check, CancelActiveShortcutCapture, and route change
      arm_row();
      press_combo(true, false, false, "s");
      Check(shortcuts_apply_calls == 0,
            "Ctrl+S must NOT apply while capture is armed");
      bindings.CancelActiveShortcutCapture();
      pump();
      Check(ui->get_shortcuts_capture_state() == 0,
            "CancelActiveShortcutCapture disarms capture");
      arm_row();
      sess.Navigate({hare::SettingsSection::kGeneral, hare::SettingsSubview::kNone});
      pump();
      Check(ui->get_shortcuts_capture_state() == 0,
            "Navigating away cancels active capture");

      // Blocking confirmation cards (inherited disable / custom delete / ascii pin)
      sess.Navigate({hare::SettingsSection::kShortcuts, hare::SettingsSubview::kNone});
      pump();
      ui->invoke_shortcuts_rule_action("r_inh", "disable");
      pump();
      Check(ui->get_shortcuts_disable_confirm_open() &&
                ui->get_shortcuts_blocking_confirm_open(),
            "Disabling inherited rule opens blocking confirmation");
      press_combo(true, false, false, "s");
      Check(shortcuts_apply_calls == 0,
            "Ctrl+S suppressed while blocking confirmation open");
      ui->invoke_shortcuts_disable_confirm_no();
      pump();
      ui->invoke_shortcuts_rule_action("r_cust", "delete");
      pump();
      Check(ui->get_shortcuts_delete_confirm_open() &&
                ui->get_shortcuts_blocking_confirm_open(),
            "Deleting user custom rule opens blocking confirmation");
      ui->invoke_shortcuts_delete_confirm_no();
      pump();
      // D8: 3 pending dirty targets render safely & can-apply tracks dirty-shortcuts.
      ui->invoke_shortcuts_wheel_toggled(true);
      ui->invoke_shortcuts_switcher_add("F6");
      ui->invoke_shortcuts_suggest_punct("Control+period", false);
      pump();
      Check(ui->get_shortcuts_dirty_targets() &&
                ui->get_shortcuts_dirty_targets()->row_count() == 3 &&
                ui->get_dirty_shortcuts() && ui->get_shortcuts_can_apply(),
            "D8 3 dirty targets populate strip and sync dirty-shortcuts");
      sess.Shortcuts().DiscardDrafts();
      pump();

      ui->invoke_shortcuts_ascii_key_changed("Shift_L", 1);
      pump();
      Check(ui->get_shortcuts_ascii_pin_confirm_open() &&
                ui->get_shortcuts_blocking_confirm_open(),
            "Schema-level ascii switch edit opens pin confirmation");
      ui->invoke_shortcuts_ascii_pin_cancel();
      pump();
      arm_row();
      press_combo(true, false, false, ".");
      ui->invoke_shortcuts_confirm_capture(false);
      pump();

      // Ctrl+S DOES apply when clean of blockers and dirty
      ui->invoke_focus_global_keys();
      pump();
      Check(ui->get_shortcuts_can_apply(), "Shortcuts draft should be applyable");
      press_combo(true, false, false, "s");
      Check(wait_ok([&]() { return shortcuts_apply_calls == 1; }),
            "Ctrl+S applies Shortcuts draft when unblocked");

      // 680px en-US compact 7-section nav reachability check for Data Import
      adapter->Configure(1020, 1140, 1.5f);
      hare::ApplyDirtyStateToUi(*ui, {hare::SettingsSection::kImport},
                                hare::SettingsLocale::kEnUs);
      sess.Navigate({hare::SettingsSection::kImport, hare::SettingsSubview::kNone});
      pump();
      Check(ui->get_active_section() == 6 && ui->get_dirty_import(),
            "680px en-US compact nav reaches section 6 (Data Import) with dirty flag");

      sess.Shutdown();
      bptr = nullptr;
    }
  }
  }

  weasel::ResetPreviewGraphicsResources();
  g_baseline_ctx = nullptr;
  Check(baseline_ctx.captured.size() == 54u,
        "Expected 54 captured screenshots, got " +
            std::to_string(baseline_ctx.captured.size()));
  if (baseline_ctx.update_baselines) {
    Check(WriteBaselineManifest(
              baseline_ctx.baselines_dir / L"baseline-manifest.json",
              baseline_ctx.captured),
          "Failed writing baseline-manifest.json");
  }
  if (SUCCEEDED(co_hr)) {
    ::CoUninitialize();
  }

  if (g_failures > 0) {
    std::cerr << "TestSettingsSlint FAILED with " << g_failures
              << " failure(s).\n";
    return 1;
  }
  std::cout
      << "TestSettingsSlint PASSED (all unit tests, 9 P1 + 10 P2 + 11 P3 + 11 P4 + 13 P5 PNGs (54 total)).\n";
  return 0;
}
