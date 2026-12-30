// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SkinImporter.h"
#include "../WeaselUI/SkinPng.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace weasel {
namespace {

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

struct HandleGuard {
  HANDLE h = INVALID_HANDLE_VALUE;
  ~HandleGuard() {
    if (h != INVALID_HANDLE_VALUE && h != nullptr)
      CloseHandle(h);
  }
};

bool CheckedAddU64(uint64_t a, uint64_t b, uint64_t* out) {
  if (!out)
    return false;
  if (a > (std::numeric_limits<uint64_t>::max)() - b)
    return false;
  *out = a + b;
  return true;
}

bool ReadRegularBoundedFile(const fs::path& file_path,
                            uint64_t max_bytes,
                            std::vector<uint8_t>* out,
                            std::string* err_code,
                            std::string* err_msg) {
  if (!out)
    return false;
  out->clear();

  HandleGuard fh;
  fh.h = CreateFileW(file_path.c_str(), GENERIC_READ,
                     FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                     OPEN_EXISTING,
                     FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                     nullptr);
  if (fh.h == INVALID_HANDLE_VALUE) {
    if (err_code)
      *err_code = "open_failed";
    if (err_msg)
      *err_msg = "Failed to open input file";
    return false;
  }
  if (GetFileType(fh.h) != FILE_TYPE_DISK) {
    if (err_code)
      *err_code = "not_regular_file";
    if (err_msg)
      *err_msg = "Input is not a regular disk file";
    return false;
  }
  BY_HANDLE_FILE_INFORMATION info{};
  if (!GetFileInformationByHandle(fh.h, &info) ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
    if (err_code)
      *err_code = "unsafe_file";
    if (err_msg)
      *err_msg = "Reparse points and directories are not allowed";
    return false;
  }
  const uint64_t file_size =
      (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
  if (file_size == 0 || file_size > max_bytes) {
    if (err_code)
      *err_code = "size_out_of_range";
    if (err_msg)
      *err_msg = "File is empty or exceeds maximum allowed size";
    return false;
  }

  std::vector<uint8_t> buf;
  buf.reserve(static_cast<size_t>(file_size));
  uint8_t chunk[32768];
  uint64_t total = 0;
  for (;;) {
    DWORD got = 0;
    if (!ReadFile(fh.h, chunk, sizeof(chunk), &got, nullptr)) {
      if (err_code)
        *err_code = "read_failed";
      if (err_msg)
        *err_msg = "Failed reading file bytes";
      return false;
    }
    if (got == 0)
      break;
    total += got;
    if (total > max_bytes) {
      if (err_code)
        *err_code = "size_out_of_range";
      if (err_msg)
        *err_msg = "File grew past maximum allowed size while reading";
      return false;
    }
    buf.insert(buf.end(), chunk, chunk + got);
  }
  if (buf.empty()) {
    if (err_code)
      *err_code = "size_out_of_range";
    if (err_msg)
      *err_msg = "File is empty";
    return false;
  }
  *out = std::move(buf);
  return true;
}

std::wstring ToLowerOrdinal(const std::wstring& s) {
  std::wstring out = s;
  if (!out.empty()) {
    LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, s.c_str(),
                  static_cast<int>(s.size()), &out[0],
                  static_cast<int>(out.size()), nullptr, nullptr, 0);
  }
  return out;
}

std::wstring ExtractLeafLower(const std::wstring& archive_path) {
  const size_t slash = archive_path.rfind(L'/');
  const std::wstring leaf =
      (slash == std::wstring::npos) ? archive_path : archive_path.substr(slash + 1);
  return ToLowerOrdinal(leaf);
}

bool IsExcludedHeuristicFilename(const std::wstring& leaf_lower) {
  if (leaf_lower.compare(0, 5, L"comp_") == 0)
    return true;
  if (leaf_lower.compare(0, 7, L"status_") == 0 ||
      leaf_lower.compare(0, 8, L"toolbar_") == 0) {
    return true;
  }
  const size_t dot = leaf_lower.rfind(L'.');
  if (dot != std::wstring::npos && dot >= 7) {
    if (leaf_lower.compare(dot - 7, 7, L"_former") == 0)
      return true;
  }
  return false;
}

bool IsSupportedContainer(const GUID& container) {
  return IsEqualGUID(container, GUID_ContainerFormatPng) ||
         IsEqualGUID(container, GUID_ContainerFormatJpeg) ||
         IsEqualGUID(container, GUID_ContainerFormatBmp);
}

bool TranscodeImageToCanonicalPng(IWICImagingFactory* wic,
                                  const uint8_t* data,
                                  size_t size,
                                  bool apply_bmp_color_key,
                                  uint32_t bmp_color_key_bgr,
                                  uint32_t* out_width,
                                  uint32_t* out_height,
                                  bool* out_is_animated,
                                  uint32_t* out_frame_count,
                                  uint32_t* out_first_delay_ms,
                                  std::vector<uint32_t>* out_frame_delays_ms,
                                  std::vector<uint8_t>* out_png,
                                  std::string* err_code,
                                  std::string* err_msg) {
  if (!wic || !data || size == 0 || size > kSkinImageMaxFileBytes ||
      !out_width || !out_height || !out_png) {
    if (err_code)
      *err_code = "invalid_image_input";
    if (err_msg)
      *err_msg = "Image size is empty or exceeds 16 MiB limit";
    return false;
  }
  *out_width = 0;
  *out_height = 0;
  if (out_is_animated)
    *out_is_animated = false;
  if (out_frame_count)
    *out_frame_count = 1;
  if (out_first_delay_ms)
    *out_first_delay_ms = 0;
  if (out_frame_delays_ms)
    out_frame_delays_ms->clear();
  out_png->clear();

  // Recognize PNG/APNG before static WIC frame_count != 1 checks.
  if (HasPngSignature(data, size)) {
    SkinPngLimits limits;
    SkinPngInfo info;
    std::string png_err;
    if (!InspectSkinPng(data, size, limits, &info, &png_err)) {
      if (err_code) {
        *err_code =
            (png_err.find("limit") != std::string::npos ||
             png_err.find("budget") != std::string::npos ||
             png_err.find("exceed") != std::string::npos ||
             png_err.find("bounds") != std::string::npos)
                ? "image_limit_exceeded"
                : "invalid_image";
      }
      if (err_msg)
        *err_msg = png_err;
      return false;
    }
    if (info.has_actl) {
      if (!SanitizeSkinPng(data, size, limits, wic, out_png, &info, &png_err)) {
        if (err_code)
          *err_code = "invalid_image";
        if (err_msg)
          *err_msg = png_err;
        return false;
      }
      *out_width = info.width;
      *out_height = info.height;
      if (out_is_animated)
        *out_is_animated = info.is_animated;
      if (out_frame_count)
        *out_frame_count = info.num_frames;
      if (out_first_delay_ms) {
        *out_first_delay_ms =
            info.frame_delays_ms.empty() ? 0u : info.frame_delays_ms[0];
      }
      if (out_frame_delays_ms) {
        *out_frame_delays_ms = info.frame_delays_ms;
      }
      return true;
    }
  }

  ComPtr<IWICStream> in_stream;
  HRESULT hr = wic->CreateStream(in_stream.ReleaseAndGetAddressOf());
  if (FAILED(hr) ||
      FAILED(in_stream->InitializeFromMemory(
          const_cast<BYTE*>(reinterpret_cast<const BYTE*>(data)),
          static_cast<DWORD>(size)))) {
    if (err_code)
      *err_code = "wic_stream_failed";
    if (err_msg)
      *err_msg = "Failed to open WIC memory stream";
    return false;
  }

  ComPtr<IWICBitmapDecoder> decoder;
  hr = wic->CreateDecoderFromStream(
      in_stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
      decoder.ReleaseAndGetAddressOf());
  if (FAILED(hr) || !decoder) {
    if (err_code)
      *err_code = "invalid_image";
    if (err_msg)
      *err_msg = "Image could not be decoded";
    return false;
  }

  GUID container = GUID_NULL;
  if (FAILED(decoder->GetContainerFormat(&container)) ||
      !IsSupportedContainer(container)) {
    if (err_code)
      *err_code = "unsupported_image_format";
    if (err_msg)
      *err_msg = "Only PNG, APNG, JPEG, and BMP images are supported";
    return false;
  }

  UINT frame_count = 0;
  if (FAILED(decoder->GetFrameCount(&frame_count)) || frame_count != 1) {
    if (err_code)
      *err_code = "animated_image_not_supported";
    if (err_msg)
      *err_msg = "Multi-frame non-APNG images are not supported";
    return false;
  }

  ComPtr<IWICBitmapFrameDecode> frame;
  if (FAILED(decoder->GetFrame(0, frame.ReleaseAndGetAddressOf())) || !frame) {
    if (err_code)
      *err_code = "invalid_image";
    if (err_msg)
      *err_msg = "Failed to decode frame 0";
    return false;
  }

  UINT width = 0;
  UINT height = 0;
  if (FAILED(frame->GetSize(&width, &height)) || width == 0 || height == 0 ||
      width > kSkinImageMaxDimension || height > kSkinImageMaxDimension ||
      static_cast<uint64_t>(width) * static_cast<uint64_t>(height) >
          kSkinImageMaxPixels) {
    if (err_code)
      *err_code = "image_dimensions_exceeded";
    if (err_msg)
      *err_msg = "Image dimensions or pixel count exceed policy limits";
    return false;
  }

  ComPtr<IWICFormatConverter> converter;
  if (FAILED(wic->CreateFormatConverter(converter.ReleaseAndGetAddressOf())) ||
      FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeMedianCut))) {
    if (err_code)
      *err_code = "wic_convert_failed";
    if (err_msg)
      *err_msg = "Failed to convert image to 32bpp BGRA";
    return false;
  }

  const uint32_t stride = width * 4;
  std::vector<uint8_t> pixels(static_cast<size_t>(stride) * height);
  if (FAILED(converter->CopyPixels(
          nullptr, stride, static_cast<UINT>(pixels.size()), pixels.data()))) {
    if (err_code)
      *err_code = "wic_copy_failed";
    if (err_msg)
      *err_msg = "Failed to read decoded pixels";
    return false;
  }

  // BMP color-key transparency (SPEC §3.5): compare unpremultiplied RGB pixels
  // against decoded Sogou BGR key (0xBBGGRR -> R=bits 0..7, G=8..15, B=16..23)
  // and replace exact matches with transparent black (0, 0, 0, 0).
  if (apply_bmp_color_key && IsEqualGUID(container, GUID_ContainerFormatBmp)) {
    const uint8_t key_r = static_cast<uint8_t>(bmp_color_key_bgr & 0xFFu);
    const uint8_t key_g = static_cast<uint8_t>((bmp_color_key_bgr >> 8) & 0xFFu);
    const uint8_t key_b =
        static_cast<uint8_t>((bmp_color_key_bgr >> 16) & 0xFFu);
    for (size_t i = 0; i + 3 < pixels.size(); i += 4) {
      if (pixels[i + 0] == key_b && pixels[i + 1] == key_g &&
          pixels[i + 2] == key_r) {
        pixels[i + 0] = 0;
        pixels[i + 1] = 0;
        pixels[i + 2] = 0;
        pixels[i + 3] = 0;
      }
    }
  }

  ComPtr<IStream> out_stream;
  if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE,
                                   out_stream.ReleaseAndGetAddressOf())) ||
      !out_stream) {
    if (err_code)
      *err_code = "png_encode_failed";
    if (err_msg)
      *err_msg = "Failed to allocate PNG output stream";
    return false;
  }

  ComPtr<IWICBitmapEncoder> encoder;
  ComPtr<IWICBitmapFrameEncode> out_frame;
  WICPixelFormatGUID out_fmt = GUID_WICPixelFormat32bppBGRA;
  if (FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr,
                                encoder.ReleaseAndGetAddressOf())) ||
      FAILED(encoder->Initialize(out_stream.Get(), WICBitmapEncoderNoCache)) ||
      FAILED(encoder->CreateNewFrame(out_frame.ReleaseAndGetAddressOf(),
                                     nullptr)) ||
      FAILED(out_frame->Initialize(nullptr)) ||
      FAILED(out_frame->SetSize(width, height)) ||
      FAILED(out_frame->SetPixelFormat(&out_fmt)) ||
      !IsEqualGUID(out_fmt, GUID_WICPixelFormat32bppBGRA) ||
      FAILED(out_frame->WritePixels(
          height, stride, static_cast<UINT>(pixels.size()), pixels.data())) ||
      FAILED(out_frame->Commit()) || FAILED(encoder->Commit())) {
    if (err_code)
      *err_code = "png_encode_failed";
    if (err_msg)
      *err_msg = "Failed to re-encode canonical PNG";
    return false;
  }

  STATSTG stat{};
  LARGE_INTEGER zero{};
  if (FAILED(out_stream->Stat(&stat, STATFLAG_NONAME)) ||
      stat.cbSize.QuadPart == 0 ||
      stat.cbSize.QuadPart > kSkinImageMaxFileBytes ||
      FAILED(out_stream->Seek(zero, STREAM_SEEK_SET, nullptr))) {
    if (err_code)
      *err_code = "png_encode_failed";
    if (err_msg)
      *err_msg = "Invalid canonical PNG output stream";
    return false;
  }

  const size_t png_len = static_cast<size_t>(stat.cbSize.QuadPart);
  out_png->resize(png_len);
  ULONG got = 0;
  if (FAILED(out_stream->Read(out_png->data(), static_cast<ULONG>(png_len),
                              &got)) ||
      got != png_len) {
    out_png->clear();
    if (err_code)
      *err_code = "png_encode_failed";
    if (err_msg)
      *err_msg = "Failed reading canonical PNG bytes";
    return false;
  }

  *out_width = width;
  *out_height = height;
  return true;
}

std::wstring FormatGeneratedAssetName(size_t one_based_index) {
  wchar_t buf[32] = {};
  swprintf_s(buf, L"asset-%03zu.png", one_based_index);
  return std::wstring(buf);
}

int PickSuggestedBackgroundIndex(const std::vector<ImportedSkinAsset>& assets) {
  int best_landscape = -1;
  uint64_t best_landscape_area = 0;
  int best_any = -1;
  uint64_t best_any_area = 0;
  for (size_t i = 0; i < assets.size(); ++i) {
    if (assets[i].is_gallery_only)
      continue;
    const uint64_t area = static_cast<uint64_t>(assets[i].width) *
                          static_cast<uint64_t>(assets[i].height);
    if (area > best_any_area) {
      best_any_area = area;
      best_any = static_cast<int>(i);
    }
    if (assets[i].width >= assets[i].height && area > best_landscape_area) {
      best_landscape_area = area;
      best_landscape = static_cast<int>(i);
    }
  }
  return best_landscape >= 0 ? best_landscape : best_any;
}

}  // namespace

SsfInspectionResult InspectSsfBytes(const uint8_t* data,
                                    size_t size,
                                    const SkinImportLimits& limits) {
  SsfInspectionResult res;
  SsfArchive archive;
  if (!OpenSsfArchive(data, size, limits, &archive, &res.error_code,
                      &res.diagnostic)) {
    res.ok = false;
    return res;
  }

  res.ok = true;
  res.container_kind = archive.ContainerKind();
  res.common_prefix = archive.CommonPrefix();
  res.skin_ini_index = archive.SkinIniIndex();
  res.has_skin_ini = archive.HasSkinIni();
  res.total_declared_uncompressed = archive.TotalDeclaredUncompressed();
  res.image_candidate_count = archive.ImageCandidateCount();
  res.entries = archive.Entries();
  return res;
}

SsfInspectionResult InspectSsfFile(const fs::path& file_path,
                                   const SkinImportLimits& limits) {
  SsfInspectionResult res;
  std::vector<uint8_t> bytes;
  if (!ReadRegularBoundedFile(file_path, limits.max_archive_bytes, &bytes,
                              &res.error_code, &res.diagnostic)) {
    return res;
  }
  return InspectSsfBytes(bytes.data(), bytes.size(), limits);
}

SkinImportResult ImportSsfBytes(const uint8_t* data,
                                size_t size,
                                const SkinImportLimits& limits) {
  SkinImportResult res;
  auto fail = [&](const std::string& code, const std::string& msg) {
    res.ok = false;
    res.error_code = code;
    res.diagnostic = msg;
    res.ssf_plan.reset();
    res.assets.clear();
    res.suggested_background_index = -1;
    return res;
  };

  SsfArchive archive;
  std::string ec;
  std::string em;
  if (!OpenSsfArchive(data, size, limits, &archive, &ec, &em)) {
    return fail(ec, em);
  }
  res.container_kind = archive.ContainerKind();

  if (archive.ImageCandidateCount() == 0) {
    return fail("no_images", "Archive contains no supported image resources");
  }

  uint64_t running_actual_total = 0;

  // Extract and strictly parse skin.ini.
  SsfSkinDocument doc;
  {
    std::vector<uint8_t> ini_bytes;
    if (!archive.ReadEntry(archive.SkinIniIndex(), limits.max_skin_ini_bytes,
                           &running_actual_total,
                           limits.max_total_uncompressed_bytes, &ini_bytes, &ec,
                           &em)) {
      return fail(ec, em);
    }

    SsfIniLimits ini_limits;
    ini_limits.max_bytes = static_cast<size_t>(limits.max_skin_ini_bytes);
    SsfIniDiagnostic ini_diag;
    if (!ParseSsfIni(ini_bytes.data(), ini_bytes.size(), ini_limits, &doc,
                     &ini_diag)) {
      return fail(ini_diag.error_code.empty() ? "invalid_skin_ini"
                                              : ini_diag.error_code,
                  ini_diag.Format());
    }
  }

  // Select first complete valid candidate scheme (H1 -> V1 -> H2) or legacy.
  SsfSelectedScheme selected;
  if (!SelectSsfScheme(doc, archive, &selected, &res.warnings, &ec, &em)) {
    return fail(ec, em);
  }

  // Classify designated candidate-scheme assets vs excluded gallery-only assets.
  // Explicit candidate-scheme references take precedence over [StatusBar].
  std::set<uint32_t> designated_entries;
  if (selected.has_background)
    designated_entries.insert(selected.background_entry_index);
  if (selected.has_preedit_background)
    designated_entries.insert(selected.preedit_background_entry_index);
  for (const auto& sp : selected.sprites) {
    designated_entries.insert(sp.archive_entry_index);
  }

  std::set<uint32_t> excluded_entries;
  for (uint32_t idx : selected.gallery_only_sprite_entries) {
    excluded_entries.insert(idx);
  }
  auto mark_ref_excluded = [&](const std::wstring& ref) {
    if (ref.empty())
      return;
    uint32_t idx = 0;
    if (archive.ResolveReference(ref, &idx) == SsfRefResolveStatus::kOk) {
      excluded_entries.insert(idx);
    }
  };
  mark_ref_excluded(doc.preview_comp);
  mark_ref_excluded(doc.preview_square);
  for (const auto& sref : doc.statusbar_refs) {
    mark_ref_excluded(sref);
  }

  ComPtr<IWICImagingFactory> wic;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                              CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(wic.ReleaseAndGetAddressOf()))) ||
      !wic) {
    return fail("wic_unavailable", "WIC imaging factory unavailable");
  }

  std::map<uint32_t, int> archive_to_asset_index;
  std::vector<SsfAssetDimensions> asset_dims;
  uint64_t total_canonical_bytes = 0;
  size_t asset_seq = 0;

  for (const auto& entry : archive.Entries()) {
    if (!entry.is_candidate_image)
      continue;

    std::vector<uint8_t> raw_img;
    if (!archive.ReadEntry(entry.file_index, limits.max_uncompressed_per_file,
                           &running_actual_total,
                           limits.max_total_uncompressed_bytes, &raw_img, &ec,
                           &em)) {
      return fail(ec, em);
    }

    ImportedSkinAsset asset;
    if (!TranscodeImageToCanonicalPng(
            wic.Get(), raw_img.data(), raw_img.size(),
            selected.has_bmp_color_key, selected.bmp_color_key_bgr,
            &asset.width, &asset.height, &asset.is_animated, &asset.frame_count,
            &asset.first_delay_ms, &asset.frame_delays_ms, &asset.png_bytes,
            &ec, &em)) {
      return fail(ec, em);
    }
    raw_img.clear();
    raw_img.shrink_to_fit();

    uint64_t next_canonical = 0;
    if (!CheckedAddU64(total_canonical_bytes, asset.png_bytes.size(),
                       &next_canonical) ||
        next_canonical > limits.max_total_uncompressed_bytes) {
      return fail("canonical_assets_too_large",
                  "Aggregate canonical imported assets exceed 64 MiB limit");
    }
    total_canonical_bytes = next_canonical;

    const bool is_designated = (designated_entries.count(entry.file_index) != 0);
    if (is_designated) {
      asset.is_gallery_only = false;
    } else if (selected.kind != SsfSchemeKind::kLegacyFallback) {
      asset.is_gallery_only = true;
    } else {
      const std::wstring leaf_lower = ExtractLeafLower(entry.archive_path);
      asset.is_gallery_only = (excluded_entries.count(entry.file_index) != 0) ||
                              IsExcludedHeuristicFilename(leaf_lower);
    }

    ++asset_seq;
    asset.canonical_filename = FormatGeneratedAssetName(asset_seq);
    asset.source_label = entry.archive_path;

    const int asset_idx = static_cast<int>(res.assets.size());
    archive_to_asset_index[entry.file_index] = asset_idx;
    asset_dims.push_back({asset.width, asset.height});
    res.assets.push_back(std::move(asset));
  }

  if (res.assets.empty()) {
    return fail("no_images", "No valid images could be imported from archive");
  }

  if (selected.kind != SsfSchemeKind::kLegacyFallback) {
    SsfImportPlan plan;
    if (!BuildSsfImportPlan(doc, selected, archive_to_asset_index, asset_dims,
                            &plan, &res.warnings, &ec, &em)) {
      return fail(ec, em);
    }
    res.suggested_background_index = plan.background_asset_index;
    res.ssf_plan = std::move(plan);
  } else {
    res.suggested_background_index = PickSuggestedBackgroundIndex(res.assets);
  }

  res.ok = true;
  return res;
}

SkinImportResult ImportSsfFile(const fs::path& file_path,
                               const SkinImportLimits& limits) {
  SkinImportResult res;
  std::vector<uint8_t> bytes;
  if (!ReadRegularBoundedFile(file_path, limits.max_archive_bytes, &bytes,
                              &res.error_code, &res.diagnostic)) {
    return res;
  }
  return ImportSsfBytes(bytes.data(), bytes.size(), limits);
}

SkinImportResult ImportStandaloneImageBytes(
    const uint8_t* data,
    size_t size,
    const std::wstring& source_label,
    const std::wstring& canonical_filename) {
  SkinImportResult res;
  if (!IsValidSkinAssetFilename(canonical_filename)) {
    res.error_code = "invalid_canonical_name";
    res.diagnostic = "Invalid generated asset filename";
    return res;
  }

  ComPtr<IWICImagingFactory> wic;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                              CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(wic.ReleaseAndGetAddressOf()))) ||
      !wic) {
    res.error_code = "wic_unavailable";
    res.diagnostic = "WIC imaging factory unavailable";
    return res;
  }

  ImportedSkinAsset asset;
  if (!TranscodeImageToCanonicalPng(
          wic.Get(), data, size, false, 0, &asset.width, &asset.height,
          &asset.is_animated, &asset.frame_count, &asset.first_delay_ms,
          &asset.frame_delays_ms, &asset.png_bytes, &res.error_code,
          &res.diagnostic)) {
    return res;
  }
  asset.canonical_filename = canonical_filename;
  asset.source_label = source_label;
  res.assets.push_back(std::move(asset));
  res.suggested_background_index = 0;
  res.ok = true;
  return res;
}

SkinImportResult ImportStandaloneImageFile(
    const fs::path& file_path,
    const std::wstring& canonical_filename) {
  SkinImportResult res;
  std::vector<uint8_t> bytes;
  if (!ReadRegularBoundedFile(file_path, kSkinImageMaxFileBytes, &bytes,
                              &res.error_code, &res.diagnostic)) {
    return res;
  }
  return ImportStandaloneImageBytes(bytes.data(), bytes.size(),
                                    file_path.filename().wstring(),
                                    canonical_filename);
}

}  // namespace weasel
