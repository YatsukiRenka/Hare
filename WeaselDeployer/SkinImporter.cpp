// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SkinImporter.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#define MINIZ_NO_STDIO
#define MINIZ_NO_ZLIB_APIS
#define MINIZ_NO_DEFLATE_APIS
#define MINIZ_NO_TIME
#include <miniz.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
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

struct ZipReaderGuard {
  mz_zip_archive zip{};
  bool active = false;
  ~ZipReaderGuard() {
    if (active)
      mz_zip_reader_end(&zip);
  }
};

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

bool DecodeZipFilenameStrict(const std::string& raw,
                             bool is_utf8,
                             std::wstring* out) {
  if (!out || raw.empty())
    return false;
  out->clear();
  if (raw.size() > static_cast<size_t>((std::numeric_limits<int>::max)()))
    return false;

  const UINT cp = is_utf8 ? CP_UTF8 : 936u;
  const int wlen = MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, raw.data(),
                                       static_cast<int>(raw.size()), nullptr, 0);
  if (wlen <= 0)
    return false;
  std::wstring wide(static_cast<size_t>(wlen), L'\0');
  const int written =
      MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, raw.data(),
                          static_cast<int>(raw.size()), &wide[0], wlen);
  if (written != wlen)
    return false;

  if (!is_utf8) {
    // Strict CP936 round-trip check: reject ambiguous or lossy mappings.
    BOOL used_default = FALSE;
    const int blen = WideCharToMultiByte(
        936u, WC_NO_BEST_FIT_CHARS, wide.data(), static_cast<int>(wide.size()),
        nullptr, 0, nullptr, &used_default);
    if (blen <= 0 || used_default)
      return false;
    std::string rt(static_cast<size_t>(blen), '\0');
    used_default = FALSE;
    const int bwritten = WideCharToMultiByte(
        936u, WC_NO_BEST_FIT_CHARS, wide.data(), static_cast<int>(wide.size()),
        &rt[0], blen, nullptr, &used_default);
    if (bwritten != blen || used_default || rt != raw)
      return false;
  }

  *out = std::move(wide);
  return true;
}

bool IsSymlinkEntry(const mz_zip_archive_file_stat& st) {
  const uint8_t host_os = static_cast<uint8_t>(st.m_version_made_by >> 8);
  if (host_os == 3 /* UNIX */ || host_os == 19 /* OSX */) {
    const uint32_t mode = (st.m_external_attr >> 16) & 0xF000u;
    if (mode == 0xA000u)  // S_IFLNK
      return true;
  }
  if ((host_os == 0 || host_os == 10 || host_os == 11 || host_os == 14) &&
      (st.m_external_attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    return true;
  }
  return false;
}

bool ValidateArchivePathAndSplit(const std::wstring& path,
                                 bool is_directory,
                                 std::vector<std::wstring>* segments,
                                 std::wstring* normalized_key) {
  if (!segments || !normalized_key || path.empty())
    return false;
  segments->clear();
  normalized_key->clear();

  // Reject backslashes, colons (drive/ADS), leading slash, UNC/device prefixes.
  if (path[0] == L'/' || path[0] == L'\\')
    return false;
  for (wchar_t c : path) {
    if (c == L'\\' || c == L':' || c < 0x20 || c == 0x7F)
      return false;
  }

  std::wstring trimmed = path;
  if (is_directory && !trimmed.empty() && trimmed.back() == L'/') {
    trimmed.pop_back();
  }
  if (trimmed.empty() || trimmed.back() == L'/')
    return false;

  size_t start = 0;
  while (start <= trimmed.size()) {
    size_t slash = trimmed.find(L'/', start);
    if (slash == std::wstring::npos)
      slash = trimmed.size();
    std::wstring seg = trimmed.substr(start, slash - start);
    if (seg.empty())
      return false;  // rejects "//"
    if (!IsValidSkinAssetFilename(seg))
      return false;
    segments->push_back(std::move(seg));
    if (slash == trimmed.size())
      break;
    start = slash + 1;
  }

  if (segments->empty())
    return false;

  std::wstring norm;
  for (size_t i = 0; i < segments->size(); ++i) {
    if (i > 0)
      norm.push_back(L'/');
    norm.append(ToLowerOrdinal((*segments)[i]));
  }
  *normalized_key = std::move(norm);
  return true;
}

bool HasSupportedImageExtension(const std::wstring& filename_lower) {
  auto ends = [&](const wchar_t* ext) {
    const size_t elen = wcslen(ext);
    return filename_lower.size() > elen &&
           filename_lower.compare(filename_lower.size() - elen, elen, ext) == 0;
  };
  return ends(L".png") || ends(L".jpg") || ends(L".jpeg") || ends(L".bmp");
}

bool ValidateUtf16LeText(const std::vector<uint8_t>& bytes) {
  if (bytes.size() < 2 || (bytes.size() % 2) != 0)
    return false;
  size_t offset = 0;
  bool has_bom = false;
  // Reject UTF-16BE BOM.
  if (bytes[0] == 0xFE && bytes[1] == 0xFF)
    return false;
  // Detect UTF-16LE BOM.
  if (bytes[0] == 0xFF && bytes[1] == 0xFE) {
    offset = 2;
    has_bom = true;
  }
  if (offset >= bytes.size())
    return false;

  bool has_ini_marker = false;
  for (size_t i = offset; i < bytes.size(); i += 2) {
    const uint16_t u = static_cast<uint16_t>(bytes[i]) |
                       (static_cast<uint16_t>(bytes[i + 1]) << 8);
    if (u == 0)
      return false;  // Embedded NUL not valid in skin.ini text.
    if (u == L'[' || u == L'=')
      has_ini_marker = true;
    if (u >= 0xD800 && u <= 0xDBFF) {
      if (i + 3 >= bytes.size())
        return false;
      const uint16_t low = static_cast<uint16_t>(bytes[i + 2]) |
                           (static_cast<uint16_t>(bytes[i + 3]) << 8);
      if (low < 0xDC00 || low > 0xDFFF)
        return false;
      i += 2;
    } else if (u >= 0xDC00 && u <= 0xDFFF) {
      return false;
    }
  }
  // Without an explicit UTF-16LE BOM, require genuine UTF-16LE INI structure
  // markers so UTF-8/ASCII files (whose byte pairs would otherwise decode as
  // arbitrary CJK code units) are never misclassified as UTF-16LE.
  return has_bom || has_ini_marker;
}

struct BoundedExtractContext {
  std::vector<uint8_t>* out = nullptr;
  uint64_t max_file_bytes = 0;
  uint64_t* running_total = nullptr;
  uint64_t max_total_bytes = 0;
  bool overflow = false;
};

size_t BoundedExtractWriteCallback(void* pOpaque,
                                   mz_uint64 /*file_ofs*/,
                                   const void* pBuf,
                                   size_t n) {
  auto* ctx = static_cast<BoundedExtractContext*>(pOpaque);
  if (!ctx || !ctx->out)
    return 0;
  if (n == 0)
    return 0;
  if (ctx->out->size() + n > ctx->max_file_bytes) {
    ctx->overflow = true;
    return 0;
  }
  if (ctx->running_total &&
      (*ctx->running_total + n > ctx->max_total_bytes)) {
    ctx->overflow = true;
    return 0;
  }
  const auto* bytes = static_cast<const uint8_t*>(pBuf);
  ctx->out->insert(ctx->out->end(), bytes, bytes + n);
  if (ctx->running_total)
    *ctx->running_total += n;
  return n;
}

bool ExtractEntryBounded(mz_zip_archive* zip,
                         const SsfEntryInfo& entry,
                         uint64_t max_file_bytes,
                         uint64_t* running_total,
                         uint64_t max_total_bytes,
                         std::vector<uint8_t>* out,
                         std::string* err_code,
                         std::string* err_msg) {
  if (!zip || !out)
    return false;
  out->clear();
  if (entry.uncompressed_size > max_file_bytes) {
    if (err_code)
      *err_code = "entry_too_large";
    if (err_msg)
      *err_msg = "Archive entry exceeds size limit";
    return false;
  }
  out->reserve(static_cast<size_t>(
      (std::min<uint64_t>)(entry.uncompressed_size, 1024ULL * 1024)));

  BoundedExtractContext ctx;
  ctx.out = out;
  ctx.max_file_bytes = max_file_bytes;
  ctx.running_total = running_total;
  ctx.max_total_bytes = max_total_bytes;

  const mz_bool ok = mz_zip_reader_extract_to_callback(
      zip, entry.file_index, &BoundedExtractWriteCallback, &ctx, 0);
  if (ctx.overflow) {
    out->clear();
    if (err_code)
      *err_code = "aggregate_expansion_exceeded";
    if (err_msg)
      *err_msg = "Decompressed bytes exceeded configured limit";
    return false;
  }
  if (!ok) {
    out->clear();
    if (err_code)
      *err_code = "extract_failed";
    if (err_msg)
      *err_msg = "Failed to extract entry or CRC mismatch";
    return false;
  }
  if (out->size() != entry.uncompressed_size) {
    out->clear();
    if (err_code)
      *err_code = "size_mismatch";
    if (err_msg)
      *err_msg = "Actual uncompressed length does not match central directory";
    return false;
  }
  return true;
}

bool IsSupportedContainer(const GUID& container) {
  return IsEqualGUID(container, GUID_ContainerFormatPng) ||
         IsEqualGUID(container, GUID_ContainerFormatJpeg) ||
         IsEqualGUID(container, GUID_ContainerFormatBmp);
}

bool TranscodeImageToCanonicalPng(IWICImagingFactory* wic,
                                  const uint8_t* data,
                                  size_t size,
                                  uint32_t* out_width,
                                  uint32_t* out_height,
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
  out_png->clear();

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
      *err_msg = "Only static PNG, JPEG, and BMP images are supported";
    return false;
  }

  UINT frame_count = 0;
  if (FAILED(decoder->GetFrameCount(&frame_count)) || frame_count != 1) {
    if (err_code)
      *err_code = "animated_image_not_supported";
    if (err_msg)
      *err_msg = "Multi-frame or animated images are not supported";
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
  if (assets.empty())
    return -1;
  int best_landscape = -1;
  uint64_t best_landscape_area = 0;
  int best_any = 0;
  uint64_t best_any_area = 0;
  for (size_t i = 0; i < assets.size(); ++i) {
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
  auto fail = [&](const char* code, const std::string& msg) {
    res.ok = false;
    res.error_code = code;
    res.diagnostic = msg;
    return res;
  };

  if (!data || size == 0 || size > limits.max_archive_bytes) {
    return fail("archive_size_invalid",
                "Archive is empty or exceeds 32 MiB limit");
  }

  ZipReaderGuard guard;
  if (!mz_zip_reader_init_mem(&guard.zip, data, size, 0)) {
    return fail("invalid_archive", "File is not a valid ZIP/.ssf archive");
  }
  guard.active = true;

  const mz_uint num_files = mz_zip_reader_get_num_files(&guard.zip);
  if (num_files == 0 || num_files > limits.max_total_entries) {
    return fail("entry_count_invalid",
                "Archive entry count is zero or exceeds 256 limit");
  }

  std::set<std::wstring> seen_paths;
  int skin_ini_count = 0;
  std::wstring skin_ini_prefix;

  res.entries.reserve(num_files);
  for (mz_uint i = 0; i < num_files; ++i) {
    mz_zip_archive_file_stat st{};
    if (!mz_zip_reader_file_stat(&guard.zip, i, &st)) {
      return fail("corrupt_central_directory",
                  "Failed to stat central directory entry");
    }

    // Validate required full filename length (no silent truncation).
    const mz_uint req_len = mz_zip_reader_get_filename(&guard.zip, i, nullptr, 0);
    if (req_len <= 1 || (req_len - 1) > limits.max_entry_name_bytes) {
      return fail("entry_name_too_long",
                  "Archive entry filename is empty or exceeds 512 bytes");
    }
    std::vector<char> raw_buf(req_len, '\0');
    const mz_uint got_len =
        mz_zip_reader_get_filename(&guard.zip, i, raw_buf.data(), req_len);
    if (got_len != req_len) {
      return fail("entry_name_truncated", "Archive entry filename truncated");
    }
    if (std::memchr(raw_buf.data(), '\0', req_len - 1) != nullptr) {
      return fail("embedded_nul", "Archive entry filename contains NUL byte");
    }
    const std::string raw_name(raw_buf.data(), req_len - 1);

    // Security flags: encryption, compression method, symlink attributes.
    if (st.m_is_encrypted || (st.m_bit_flag & 0x0001u) != 0 ||
        (st.m_bit_flag & 0x0040u) != 0) {
      return fail("encrypted_entry", "Encrypted ZIP entries are not supported");
    }
    if (st.m_method != 0 && st.m_method != 8) {
      return fail("unsupported_compression",
                  "Only Stored (0) and Deflate (8) compression are permitted");
    }
    if (IsSymlinkEntry(st)) {
      return fail("symlink_entry", "Symlink entries are not permitted");
    }

    const bool is_utf8 = (st.m_bit_flag & 0x0800u) != 0;
    std::wstring decoded_name;
    if (!DecodeZipFilenameStrict(raw_name, is_utf8, &decoded_name)) {
      return fail("invalid_filename_encoding",
                  "Archive entry filename failed strict UTF-8/CP936 decoding");
    }

    const bool is_dir = (st.m_is_directory != 0);
    std::vector<std::wstring> segments;
    std::wstring normalized_key;
    if (!ValidateArchivePathAndSplit(decoded_name, is_dir, &segments,
                                     &normalized_key)) {
      return fail("unsafe_entry_path",
                  "Archive entry path failed safety validation");
    }
    if (!seen_paths.insert(normalized_key).second) {
      return fail("path_collision",
                  "Case-insensitive duplicate or conflicting archive path");
    }

    SsfEntryInfo info;
    info.file_index = i;
    info.archive_path = decoded_name;
    info.uncompressed_size = st.m_uncomp_size;
    info.crc32 = st.m_crc32;
    info.is_directory = is_dir;

    if (!is_dir) {
      if (st.m_uncomp_size > limits.max_uncompressed_per_file) {
        return fail("entry_too_large",
                    "Archive entry uncompressed size exceeds 16 MiB limit");
      }
      if (res.total_declared_uncompressed + st.m_uncomp_size >
          limits.max_total_uncompressed_bytes) {
        return fail("archive_expansion_too_large",
                    "Total declared uncompressed bytes exceed 64 MiB limit");
      }
      res.total_declared_uncompressed += st.m_uncomp_size;

      const std::wstring leaf_lower = ToLowerOrdinal(segments.back());
      if (leaf_lower == L"skin.ini" &&
          (segments.size() == 1 || segments.size() == 2)) {
        if (st.m_uncomp_size > limits.max_skin_ini_bytes) {
          return fail("skin_ini_too_large",
                      "skin.ini exceeds 256 KiB size limit");
        }
        info.is_skin_ini = true;
        res.has_skin_ini = true;
        res.skin_ini_index = i;
        ++skin_ini_count;
        skin_ini_prefix =
            (segments.size() == 2) ? ToLowerOrdinal(segments[0]) : L"";
      } else if (HasSupportedImageExtension(leaf_lower)) {
        info.is_candidate_image = true;
        ++res.image_candidate_count;
        if (res.image_candidate_count > limits.max_image_resources) {
          return fail("too_many_images",
                      "Archive exceeds 64 image resource limit");
        }
      }
    }

    res.entries.push_back(std::move(info));
  }

  if (skin_ini_count != 1) {
    return fail("missing_skin_ini",
                "Archive must contain exactly one recognizable skin.ini");
  }

  // If skin.ini lives inside one enclosing directory, verify all non-directory
  // entries share that same common enclosing directory.
  if (!skin_ini_prefix.empty()) {
    for (const auto& entry : res.entries) {
      if (entry.is_directory)
        continue;
      const size_t slash = entry.archive_path.find(L'/');
      if (slash == std::wstring::npos ||
          ToLowerOrdinal(entry.archive_path.substr(0, slash)) !=
              skin_ini_prefix) {
        return fail("inconsistent_enclosing_dir",
                    "Entries outside skin.ini enclosing directory are invalid");
      }
    }
    res.common_prefix = skin_ini_prefix;
  }

  res.ok = true;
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
    res.assets.clear();
    res.suggested_background_index = -1;
    return res;
  };

  const SsfInspectionResult inspect = InspectSsfBytes(data, size, limits);
  if (!inspect.ok) {
    return fail(inspect.error_code, inspect.diagnostic);
  }
  if (inspect.image_candidate_count == 0) {
    return fail("no_images", "Archive contains no supported image resources");
  }

  ZipReaderGuard guard;
  if (!mz_zip_reader_init_mem(&guard.zip, data, size, 0)) {
    return fail("invalid_archive", "Failed to reopen archive from memory");
  }
  guard.active = true;

  uint64_t running_actual_total = 0;

  // Validate skin.ini payload (UTF-16LE, bounded size; contents never used for
  // paths or layout geometry).
  {
    const SsfEntryInfo* ini_entry = nullptr;
    for (const auto& e : inspect.entries) {
      if (e.is_skin_ini) {
        ini_entry = &e;
        break;
      }
    }
    if (!ini_entry) {
      return fail("missing_skin_ini", "Missing skin.ini entry");
    }
    std::vector<uint8_t> ini_bytes;
    std::string ec, em;
    if (!ExtractEntryBounded(&guard.zip, *ini_entry, limits.max_skin_ini_bytes,
                             &running_actual_total,
                             limits.max_total_uncompressed_bytes, &ini_bytes,
                             &ec, &em)) {
      return fail(ec, em);
    }
    if (!ValidateUtf16LeText(ini_bytes)) {
      return fail("invalid_skin_ini_encoding",
                  "skin.ini is not valid UTF-16LE text");
    }
  }

  ComPtr<IWICImagingFactory> wic;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                              CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(wic.ReleaseAndGetAddressOf()))) ||
      !wic) {
    return fail("wic_unavailable", "WIC imaging factory unavailable");
  }

  size_t asset_seq = 0;
  for (const auto& entry : inspect.entries) {
    if (!entry.is_candidate_image)
      continue;

    std::vector<uint8_t> raw_img;
    std::string ec, em;
    if (!ExtractEntryBounded(&guard.zip, entry, limits.max_uncompressed_per_file,
                             &running_actual_total,
                             limits.max_total_uncompressed_bytes, &raw_img, &ec,
                             &em)) {
      return fail(ec, em);
    }

    ImportedSkinAsset asset;
    if (!TranscodeImageToCanonicalPng(wic.Get(), raw_img.data(), raw_img.size(),
                                      &asset.width, &asset.height,
                                      &asset.png_bytes, &ec, &em)) {
      return fail(ec, em);
    }
    ++asset_seq;
    asset.canonical_filename = FormatGeneratedAssetName(asset_seq);
    asset.source_label = entry.archive_path;
    res.assets.push_back(std::move(asset));
  }

  if (res.assets.empty()) {
    return fail("no_images", "No valid images could be imported from archive");
  }

  res.suggested_background_index = PickSuggestedBackgroundIndex(res.assets);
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
  if (!TranscodeImageToCanonicalPng(wic.Get(), data, size, &asset.width,
                                    &asset.height, &asset.png_bytes,
                                    &res.error_code, &res.diagnostic)) {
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
