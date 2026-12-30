// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SkinPng.h"

#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>

namespace weasel {
namespace {

using Microsoft::WRL::ComPtr;

constexpr uint8_t kPngSignature[8] = {0x89, 'P', 'N', 'G',
                                      0x0D, 0x0A, 0x1A, 0x0A};

constexpr uint8_t kApngDisposeNone = 0;
constexpr uint8_t kApngDisposeBackground = 1;
constexpr uint8_t kApngDisposePrevious = 2;

constexpr uint8_t kApngBlendSource = 0;
constexpr uint8_t kApngBlendOver = 1;

constexpr std::array<uint32_t, 256> MakeCrc32Table() {
  std::array<uint32_t, 256> table{};
  for (uint32_t i = 0; i < 256; ++i) {
    uint32_t c = i;
    for (int k = 0; k < 8; ++k) {
      c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
    }
    table[i] = c;
  }
  return table;
}

constexpr std::array<uint32_t, 256> kCrc32Table = MakeCrc32Table();

uint32_t Crc32Update(uint32_t crc, const uint8_t* data, size_t len) {
  for (size_t i = 0; i < len; ++i) {
    crc = kCrc32Table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
  }
  return crc;
}

uint32_t ComputeChunkCrc(const char type[4], const uint8_t* data, size_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  crc = Crc32Update(crc, reinterpret_cast<const uint8_t*>(type), 4);
  if (len > 0 && data)
    crc = Crc32Update(crc, data, len);
  return crc ^ 0xFFFFFFFFu;
}

uint32_t ReadBE32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) |
         (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

uint16_t ReadBE16(const uint8_t* p) {
  return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

void AppendBE32(std::vector<uint8_t>* out, uint32_t v) {
  out->push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
  out->push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
  out->push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
  out->push_back(static_cast<uint8_t>(v & 0xFFu));
}

void AppendBE16(std::vector<uint8_t>* out, uint16_t v) {
  out->push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
  out->push_back(static_cast<uint8_t>(v & 0xFFu));
}

void AppendChunk(std::vector<uint8_t>* out,
                 const char type[4],
                 const uint8_t* data,
                 size_t len) {
  AppendBE32(out, static_cast<uint32_t>(len));
  out->insert(out->end(), reinterpret_cast<const uint8_t*>(type),
              reinterpret_cast<const uint8_t*>(type) + 4);
  if (len > 0 && data)
    out->insert(out->end(), data, data + len);
  AppendBE32(out, ComputeChunkCrc(type, data, len));
}

bool ChunkTypeEquals(const char type[4], const char expected[4]) {
  return type[0] == expected[0] && type[1] == expected[1] &&
         type[2] == expected[2] && type[3] == expected[3];
}

bool IsValidChunkTypeBytes(const char type[4]) {
  for (int i = 0; i < 4; ++i) {
    const unsigned char c = static_cast<unsigned char>(type[i]);
    if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')))
      return false;
  }
  return true;
}

bool IsValidColorAndBitDepth(uint8_t color_type, uint8_t bit_depth) {
  switch (color_type) {
    case 0:
      return bit_depth == 1 || bit_depth == 2 || bit_depth == 4 ||
             bit_depth == 8 || bit_depth == 16;
    case 2:
      return bit_depth == 8 || bit_depth == 16;
    case 3:
      return bit_depth == 1 || bit_depth == 2 || bit_depth == 4 ||
             bit_depth == 8;
    case 4:
      return bit_depth == 8 || bit_depth == 16;
    case 6:
      return bit_depth == 8 || bit_depth == 16;
    default:
      return false;
  }
}

uint32_t ComputeClampedDelayMs(uint16_t delay_num, uint16_t delay_den) {
  const uint64_t den =
      (delay_den == 0) ? 100ULL : static_cast<uint64_t>(delay_den);
  const uint64_t num = static_cast<uint64_t>(delay_num);
  uint64_t ms = (num * 1000ULL + den / 2ULL) / den;
  if (ms < kSkinApngMinDelayMs)
    ms = kSkinApngMinDelayMs;
  if (ms > kSkinApngMaxDelayMs)
    ms = kSkinApngMaxDelayMs;
  return static_cast<uint32_t>(ms);
}

struct ByteSlice {
  size_t offset = 0;
  size_t length = 0;
};

struct ParsedApngFrame {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t x_offset = 0;
  uint32_t y_offset = 0;
  uint16_t delay_num = 0;
  uint16_t delay_den = 0;
  uint32_t delay_ms = 0;
  uint8_t dispose_op = 0;
  uint8_t blend_op = 0;
  bool uses_idat = false;
  std::vector<ByteSlice> data_slices;
  uint64_t total_data_bytes = 0;
};

struct ParsedSkinPng {
  uint32_t width = 0;
  uint32_t height = 0;
  uint8_t bit_depth = 0;
  uint8_t color_type = 0;
  uint8_t compression_method = 0;
  uint8_t filter_method = 0;
  uint8_t interlace_method = 0;

  bool has_plte = false;
  ByteSlice plte;
  bool has_trns = false;
  ByteSlice trns;

  bool has_actl = false;
  uint32_t actl_num_frames = 1;
  uint32_t actl_num_plays = 0;
  bool default_image_is_frame0 = false;

  std::vector<ByteSlice> poster_idat_slices;
  uint64_t poster_idat_bytes = 0;

  std::vector<ParsedApngFrame> frames;
  uint64_t total_frame_memory_bytes = 0;
  uint64_t cycle_duration_ms = 0;
};

bool ParseSkinPngStructure(const uint8_t* data,
                           size_t size,
                           const SkinPngLimits& limits,
                           ParsedSkinPng* out,
                           std::string* err) {
  if (!out)
    return false;
  *out = ParsedSkinPng{};
  if (err)
    err->clear();

  if (!data || size < 8 || size > limits.max_file_bytes ||
      !HasPngSignature(data, size)) {
    if (err)
      *err = "Invalid PNG signature or file size out of bounds";
    return false;
  }

  size_t offset = 8;
  uint32_t chunk_count = 0;
  bool seen_ihdr = false;
  bool seen_idat = false;
  bool idat_closed = false;
  bool seen_iend = false;
  uint32_t expected_seq = 0;
  bool seen_fctl_before_idat = false;

  while (offset < size) {
    if (++chunk_count > limits.max_chunks) {
      if (err)
        *err = "PNG exceeds maximum chunk count";
      return false;
    }
    if (size - offset < 12) {
      if (err)
        *err = "Truncated PNG chunk header";
      return false;
    }

    const uint32_t length = ReadBE32(data + offset);
    if (length > 0x7FFFFFFFu ||
        static_cast<uint64_t>(length) > size - offset - 12) {
      if (err)
        *err = "PNG chunk length exceeds input bounds";
      return false;
    }

    const char* type = reinterpret_cast<const char*>(data + offset + 4);
    if (!IsValidChunkTypeBytes(type)) {
      if (err)
        *err = "PNG chunk type contains non-ASCII-letter bytes";
      return false;
    }

    const size_t data_offset = offset + 8;
    const uint8_t* payload = data + data_offset;
    const uint32_t stored_crc = ReadBE32(data + data_offset + length);
    const uint32_t actual_crc = ComputeChunkCrc(type, payload, length);
    if (stored_crc != actual_crc) {
      if (err)
        *err = "PNG chunk CRC mismatch";
      return false;
    }

    offset = data_offset + length + 4;

    if (!seen_ihdr) {
      if (!ChunkTypeEquals(type, "IHDR") || length != 13) {
        if (err)
          *err = "PNG must begin with a valid 13-byte IHDR chunk";
        return false;
      }
      out->width = ReadBE32(payload + 0);
      out->height = ReadBE32(payload + 4);
      out->bit_depth = payload[8];
      out->color_type = payload[9];
      out->compression_method = payload[10];
      out->filter_method = payload[11];
      out->interlace_method = payload[12];

      if (out->width == 0 || out->height == 0 ||
          out->width > limits.max_dimension ||
          out->height > limits.max_dimension) {
        if (err)
          *err = "PNG IHDR dimensions out of bounds";
        return false;
      }
      const uint64_t pixels =
          static_cast<uint64_t>(out->width) * static_cast<uint64_t>(out->height);
      if (pixels > limits.max_pixels) {
        if (err)
          *err = "PNG pixel count exceeds limit";
        return false;
      }
      if (!IsValidColorAndBitDepth(out->color_type, out->bit_depth) ||
          out->compression_method != 0 || out->filter_method != 0 ||
          (out->interlace_method != 0 && out->interlace_method != 1)) {
        if (err)
          *err = "PNG IHDR has unsupported color/bit/compression/interlace "
                 "parameters";
        return false;
      }
      seen_ihdr = true;
      continue;
    }

    if (ChunkTypeEquals(type, "IHDR")) {
      if (err)
        *err = "Duplicate IHDR chunk";
      return false;
    }

    if (seen_idat && !ChunkTypeEquals(type, "IDAT")) {
      idat_closed = true;
    }

    if (ChunkTypeEquals(type, "IEND")) {
      if (length != 0) {
        if (err)
          *err = "IEND chunk must have zero length";
        return false;
      }
      if (offset != size) {
        if (err)
          *err = "Trailing bytes after IEND chunk are not allowed";
        return false;
      }
      seen_iend = true;
      break;
    }

    if (ChunkTypeEquals(type, "PLTE")) {
      if (out->has_plte || seen_idat || out->has_trns) {
        if (err)
          *err = "Misplaced or duplicate PLTE chunk";
        return false;
      }
      if (out->color_type == 0 || out->color_type == 4) {
        if (err)
          *err = "PLTE chunk is forbidden for grayscale PNG";
        return false;
      }
      if (length == 0 || (length % 3) != 0 || length > 3u * 256u) {
        if (err)
          *err = "Invalid PLTE chunk length";
        return false;
      }
      const uint32_t entries = length / 3u;
      if (out->color_type == 3 && entries > (1u << out->bit_depth)) {
        if (err)
          *err = "PLTE entries exceed bit-depth palette capacity";
        return false;
      }
      out->has_plte = true;
      out->plte = {data_offset, length};
      continue;
    }

    if (ChunkTypeEquals(type, "tRNS")) {
      if (out->has_trns || seen_idat) {
        if (err)
          *err = "Misplaced or duplicate tRNS chunk";
        return false;
      }
      if (out->color_type == 4 || out->color_type == 6) {
        if (err)
          *err = "tRNS chunk is forbidden for PNG with alpha channel";
        return false;
      }
      if (out->color_type == 0 && length != 2) {
        if (err)
          *err = "Invalid grayscale tRNS length";
        return false;
      }
      if (out->color_type == 2 && length != 6) {
        if (err)
          *err = "Invalid truecolor tRNS length";
        return false;
      }
      if (out->color_type == 3) {
        if (!out->has_plte || length == 0 || length > out->plte.length / 3u) {
          if (err)
            *err = "Invalid indexed tRNS chunk";
          return false;
        }
      }
      out->has_trns = true;
      out->trns = {data_offset, length};
      continue;
    }

    if (ChunkTypeEquals(type, "acTL")) {
      if (out->has_actl || seen_idat) {
        if (err)
          *err = "Duplicate or misplaced acTL chunk";
        return false;
      }
      if (length != 8) {
        if (err)
          *err = "acTL chunk must be 8 bytes";
        return false;
      }
      const uint32_t num_frames = ReadBE32(payload + 0);
      const uint32_t num_plays = ReadBE32(payload + 4);
      if (num_frames == 0 || num_frames > limits.max_frames) {
        if (err)
          *err = "APNG num_frames is zero or exceeds maximum";
        return false;
      }
      const uint64_t frame_bytes = static_cast<uint64_t>(out->width) *
                                   static_cast<uint64_t>(out->height) * 4ULL;
      if (num_frames > 1 &&
          frame_bytes > limits.max_animation_memory_bytes / num_frames) {
        if (err)
          *err = "APNG decoded frame memory exceeds budget";
        return false;
      }
      out->has_actl = true;
      out->actl_num_frames = num_frames;
      out->actl_num_plays = num_plays;
      continue;
    }

    if (ChunkTypeEquals(type, "fcTL")) {
      if (length != 26) {
        if (err)
          *err = "fcTL chunk must be 26 bytes";
        return false;
      }
      if (seen_idat && !out->has_actl) {
        if (err)
          *err = "fcTL chunk encountered without acTL";
        return false;
      }
      const uint32_t seq = ReadBE32(payload + 0);
      if (seq != expected_seq) {
        if (err)
          *err = "APNG fcTL sequence number out of order";
        return false;
      }
      if (expected_seq == (std::numeric_limits<uint32_t>::max)()) {
        if (err)
          *err = "APNG sequence number overflow";
        return false;
      }
      ++expected_seq;

      ParsedApngFrame f;
      f.width = ReadBE32(payload + 4);
      f.height = ReadBE32(payload + 8);
      f.x_offset = ReadBE32(payload + 12);
      f.y_offset = ReadBE32(payload + 16);
      f.delay_num = ReadBE16(payload + 20);
      f.delay_den = ReadBE16(payload + 22);
      f.dispose_op = payload[24];
      f.blend_op = payload[25];
      f.delay_ms = ComputeClampedDelayMs(f.delay_num, f.delay_den);

      if (f.width == 0 || f.height == 0 ||
          static_cast<uint64_t>(f.x_offset) + f.width > out->width ||
          static_cast<uint64_t>(f.y_offset) + f.height > out->height) {
        if (err)
          *err = "APNG fcTL frame rectangle exceeds canvas bounds";
        return false;
      }
      if (f.dispose_op > kApngDisposePrevious || f.blend_op > kApngBlendOver) {
        if (err)
          *err = "APNG fcTL has invalid dispose_op or blend_op";
        return false;
      }

      if (!seen_idat) {
        if (seen_fctl_before_idat) {
          if (err)
            *err = "Multiple fcTL chunks before IDAT are not allowed";
          return false;
        }
        if (f.x_offset != 0 || f.y_offset != 0 || f.width != out->width ||
            f.height != out->height) {
          if (err)
            *err = "APNG frame 0 fcTL before IDAT must match canvas size";
          return false;
        }
        seen_fctl_before_idat = true;
        out->default_image_is_frame0 = true;
        f.uses_idat = true;
      } else {
        // Previous frame must already have image data before starting a new
        // frame.
        if (!out->frames.empty() && out->frames.back().total_data_bytes == 0) {
          if (err)
            *err = "APNG frame missing image data before next fcTL";
          return false;
        }
        f.uses_idat = false;
      }

      const uint32_t max_allowed =
          out->has_actl ? out->actl_num_frames : limits.max_frames;
      if (out->frames.size() >= max_allowed) {
        if (err)
          *err = "APNG fcTL count exceeds declared num_frames";
        return false;
      }
      out->frames.push_back(std::move(f));
      continue;
    }

    if (ChunkTypeEquals(type, "IDAT")) {
      if (idat_closed) {
        if (err)
          *err = "Non-consecutive IDAT chunks are not allowed";
        return false;
      }
      seen_idat = true;
      if (out->default_image_is_frame0 && !out->frames.empty()) {
        out->frames[0].data_slices.push_back({data_offset, length});
        out->frames[0].total_data_bytes += length;
      } else {
        out->poster_idat_slices.push_back({data_offset, length});
        out->poster_idat_bytes += length;
      }
      continue;
    }

    if (ChunkTypeEquals(type, "fdAT")) {
      if (!out->has_actl || !seen_idat || out->frames.empty()) {
        if (err)
          *err = "Misplaced fdAT chunk";
        return false;
      }
      if (out->frames.back().uses_idat) {
        if (err)
          *err = "fdAT chunk cannot follow frame 0 IDAT without a new fcTL";
        return false;
      }
      if (length < 4) {
        if (err)
          *err = "fdAT chunk too short for sequence number";
        return false;
      }
      const uint32_t seq = ReadBE32(payload + 0);
      if (seq != expected_seq) {
        if (err)
          *err = "APNG fdAT sequence number out of order";
        return false;
      }
      if (expected_seq == (std::numeric_limits<uint32_t>::max)()) {
        if (err)
          *err = "APNG sequence number overflow";
        return false;
      }
      ++expected_seq;

      const size_t zlen = length - 4;
      out->frames.back().data_slices.push_back({data_offset + 4, zlen});
      out->frames.back().total_data_bytes += zlen;
      continue;
    }

    // Reject unknown critical chunks (uppercase first byte).
    const bool is_critical = ((static_cast<unsigned char>(type[0]) & 0x20u) == 0);
    if (is_critical) {
      if (err)
        *err = "Unsupported critical PNG chunk";
      return false;
    }
    // Safe unknown ancillary chunks are validated for CRC (already done) and
    // skipped.
  }

  if (!seen_ihdr || !seen_iend) {
    if (err)
      *err = "PNG missing IHDR or IEND chunk";
    return false;
  }
  if (!seen_idat) {
    if (err)
      *err = "PNG missing IDAT chunk";
    return false;
  }
  if (out->color_type == 3 && !out->has_plte) {
    if (err)
      *err = "Indexed-color PNG missing required PLTE chunk";
    return false;
  }

  const uint64_t single_frame_bytes = static_cast<uint64_t>(out->width) *
                                      static_cast<uint64_t>(out->height) * 4ULL;

  if (!out->has_actl) {
    if (!out->frames.empty()) {
      if (err)
        *err = "APNG control chunks present without acTL";
      return false;
    }
    if (out->poster_idat_bytes == 0) {
      if (err)
        *err = "PNG IDAT payload is empty";
      return false;
    }
    out->actl_num_frames = 1;
    out->actl_num_plays = 0;
    out->total_frame_memory_bytes = single_frame_bytes;
    out->cycle_duration_ms = 0;
    return true;
  }

  if (out->frames.size() != out->actl_num_frames) {
    if (err)
      *err = "APNG frame count does not match acTL num_frames";
    return false;
  }
  if (!out->default_image_is_frame0 && out->poster_idat_bytes == 0) {
    if (err)
      *err = "APNG default poster IDAT payload is empty";
    return false;
  }

  uint64_t cycle = 0;
  for (const auto& f : out->frames) {
    if (f.data_slices.empty() || f.total_data_bytes == 0) {
      if (err)
        *err = "APNG frame has empty image payload";
      return false;
    }
    cycle += f.delay_ms;
  }
  out->cycle_duration_ms = cycle;
  out->total_frame_memory_bytes =
      single_frame_bytes * static_cast<uint64_t>(out->actl_num_frames);
  if (out->actl_num_frames > 1 &&
      out->total_frame_memory_bytes > limits.max_animation_memory_bytes) {
    if (err)
      *err = "APNG decoded frame memory exceeds budget";
    return false;
  }

  return true;
}

void BuildMinimalSingleFramePng(const ParsedSkinPng& parsed,
                                const uint8_t* src_bytes,
                                uint32_t frame_w,
                                uint32_t frame_h,
                                const std::vector<ByteSlice>& idat_slices,
                                std::vector<uint8_t>* scratch_png) {
  scratch_png->clear();
  size_t total_idat = 0;
  for (const auto& s : idat_slices)
    total_idat += s.length;
  scratch_png->reserve(64 + parsed.plte.length + parsed.trns.length +
                       total_idat + idat_slices.size() * 12);

  scratch_png->insert(scratch_png->end(), kPngSignature, kPngSignature + 8);

  uint8_t ihdr[13] = {};
  ihdr[0] = static_cast<uint8_t>((frame_w >> 24) & 0xFFu);
  ihdr[1] = static_cast<uint8_t>((frame_w >> 16) & 0xFFu);
  ihdr[2] = static_cast<uint8_t>((frame_w >> 8) & 0xFFu);
  ihdr[3] = static_cast<uint8_t>(frame_w & 0xFFu);
  ihdr[4] = static_cast<uint8_t>((frame_h >> 24) & 0xFFu);
  ihdr[5] = static_cast<uint8_t>((frame_h >> 16) & 0xFFu);
  ihdr[6] = static_cast<uint8_t>((frame_h >> 8) & 0xFFu);
  ihdr[7] = static_cast<uint8_t>(frame_h & 0xFFu);
  ihdr[8] = parsed.bit_depth;
  ihdr[9] = parsed.color_type;
  ihdr[10] = parsed.compression_method;
  ihdr[11] = parsed.filter_method;
  ihdr[12] = parsed.interlace_method;
  AppendChunk(scratch_png, "IHDR", ihdr, 13);

  if (parsed.has_plte) {
    AppendChunk(scratch_png, "PLTE", src_bytes + parsed.plte.offset,
                parsed.plte.length);
  }
  if (parsed.has_trns) {
    AppendChunk(scratch_png, "tRNS", src_bytes + parsed.trns.offset,
                parsed.trns.length);
  }
  for (const auto& s : idat_slices) {
    if (s.length > 0) {
      AppendChunk(scratch_png, "IDAT", src_bytes + s.offset, s.length);
    }
  }
  AppendChunk(scratch_png, "IEND", nullptr, 0);
}

bool DecodeSingleFrameWithWic(IWICImagingFactory* wic,
                              const std::vector<uint8_t>& single_png,
                              uint32_t expected_w,
                              uint32_t expected_h,
                              std::vector<uint8_t>* out_pbgra,
                              std::string* err) {
  if (!wic || single_png.empty() || !out_pbgra) {
    if (err)
      *err = "WIC factory or frame buffer unavailable";
    return false;
  }

  ComPtr<IWICStream> stream;
  HRESULT hr = wic->CreateStream(stream.ReleaseAndGetAddressOf());
  if (FAILED(hr) || !stream) {
    if (err)
      *err = "Failed to create WIC stream for PNG frame";
    return false;
  }
  hr = stream->InitializeFromMemory(
      const_cast<BYTE*>(reinterpret_cast<const BYTE*>(single_png.data())),
      static_cast<DWORD>(single_png.size()));
  if (FAILED(hr)) {
    if (err)
      *err = "Failed to initialize WIC stream for PNG frame";
    return false;
  }

  ComPtr<IWICBitmapDecoder> decoder;
  hr = wic->CreateDecoderFromStream(
      stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
      decoder.ReleaseAndGetAddressOf());
  if (FAILED(hr) || !decoder) {
    if (err)
      *err = "WIC failed to decode reconstructed PNG frame";
    return false;
  }

  GUID container = GUID_NULL;
  UINT frame_count = 0;
  if (FAILED(decoder->GetContainerFormat(&container)) ||
      !IsEqualGUID(container, GUID_ContainerFormatPng) ||
      FAILED(decoder->GetFrameCount(&frame_count)) || frame_count != 1) {
    if (err)
      *err = "Reconstructed frame is not a valid single-frame PNG";
    return false;
  }

  ComPtr<IWICBitmapFrameDecode> frame;
  UINT w = 0;
  UINT h = 0;
  if (FAILED(decoder->GetFrame(0, frame.ReleaseAndGetAddressOf())) || !frame ||
      FAILED(frame->GetSize(&w, &h)) || w != expected_w || h != expected_h) {
    if (err)
      *err = "Decoded PNG frame dimensions mismatch";
    return false;
  }

  ComPtr<IWICFormatConverter> converter;
  if (FAILED(wic->CreateFormatConverter(converter.ReleaseAndGetAddressOf())) ||
      FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeMedianCut))) {
    if (err)
      *err = "WIC failed to convert PNG frame to 32bpp PBGRA";
    return false;
  }

  const uint64_t stride64 = static_cast<uint64_t>(expected_w) * 4ULL;
  const uint64_t total64 = stride64 * static_cast<uint64_t>(expected_h);
  if (stride64 > (std::numeric_limits<uint32_t>::max)() ||
      total64 > (std::numeric_limits<uint32_t>::max)()) {
    if (err)
      *err = "Decoded frame buffer overflow";
    return false;
  }

  out_pbgra->resize(static_cast<size_t>(total64));
  hr = converter->CopyPixels(nullptr, static_cast<UINT>(stride64),
                             static_cast<UINT>(total64), out_pbgra->data());
  if (FAILED(hr)) {
    out_pbgra->clear();
    if (err)
      *err = "WIC CopyPixels failed for PNG frame";
    return false;
  }
  return true;
}

void CopyCanvasRect(const std::vector<uint8_t>& canvas,
                    uint32_t canvas_stride,
                    uint32_t x_off,
                    uint32_t y_off,
                    uint32_t w,
                    uint32_t h,
                    std::vector<uint8_t>* dst) {
  const size_t row_bytes = static_cast<size_t>(w) * 4u;
  dst->resize(row_bytes * h);
  for (uint32_t y = 0; y < h; ++y) {
    const uint8_t* src_row = canvas.data() +
                             static_cast<size_t>(y_off + y) * canvas_stride +
                             static_cast<size_t>(x_off) * 4u;
    std::memcpy(dst->data() + static_cast<size_t>(y) * row_bytes, src_row,
                row_bytes);
  }
}

void RestoreCanvasRect(std::vector<uint8_t>* canvas,
                       uint32_t canvas_stride,
                       uint32_t x_off,
                       uint32_t y_off,
                       uint32_t w,
                       uint32_t h,
                       const std::vector<uint8_t>& src) {
  const size_t row_bytes = static_cast<size_t>(w) * 4u;
  for (uint32_t y = 0; y < h; ++y) {
    uint8_t* dst_row = canvas->data() +
                       static_cast<size_t>(y_off + y) * canvas_stride +
                       static_cast<size_t>(x_off) * 4u;
    std::memcpy(dst_row, src.data() + static_cast<size_t>(y) * row_bytes,
                row_bytes);
  }
}

void ClearCanvasRect(std::vector<uint8_t>* canvas,
                     uint32_t canvas_stride,
                     uint32_t x_off,
                     uint32_t y_off,
                     uint32_t w,
                     uint32_t h) {
  const size_t row_bytes = static_cast<size_t>(w) * 4u;
  for (uint32_t y = 0; y < h; ++y) {
    uint8_t* dst_row = canvas->data() +
                       static_cast<size_t>(y_off + y) * canvas_stride +
                       static_cast<size_t>(x_off) * 4u;
    std::memset(dst_row, 0, row_bytes);
  }
}

void BlendFrameRect(std::vector<uint8_t>* canvas,
                    uint32_t canvas_stride,
                    uint32_t x_off,
                    uint32_t y_off,
                    uint32_t w,
                    uint32_t h,
                    uint8_t blend_op,
                    const std::vector<uint8_t>& frame_pbgra) {
  const size_t row_bytes = static_cast<size_t>(w) * 4u;
  if (blend_op == kApngBlendSource) {
    for (uint32_t y = 0; y < h; ++y) {
      uint8_t* dst_row = canvas->data() +
                         static_cast<size_t>(y_off + y) * canvas_stride +
                         static_cast<size_t>(x_off) * 4u;
      const uint8_t* src_row =
          frame_pbgra.data() + static_cast<size_t>(y) * row_bytes;
      std::memcpy(dst_row, src_row, row_bytes);
    }
    return;
  }

  // APNG_BLEND_OP_OVER in premultiplied 32bpp PBGRA with round-to-nearest.
  for (uint32_t y = 0; y < h; ++y) {
    uint8_t* dst_row = canvas->data() +
                       static_cast<size_t>(y_off + y) * canvas_stride +
                       static_cast<size_t>(x_off) * 4u;
    const uint8_t* src_row =
        frame_pbgra.data() + static_cast<size_t>(y) * row_bytes;
    for (uint32_t x = 0; x < w; ++x) {
      const size_t idx = static_cast<size_t>(x) * 4u;
      const uint32_t sb = src_row[idx + 0];
      const uint32_t sg = src_row[idx + 1];
      const uint32_t sr = src_row[idx + 2];
      const uint32_t sa = src_row[idx + 3];
      if (sa == 0)
        continue;
      if (sa == 255) {
        dst_row[idx + 0] = static_cast<uint8_t>(sb);
        dst_row[idx + 1] = static_cast<uint8_t>(sg);
        dst_row[idx + 2] = static_cast<uint8_t>(sr);
        dst_row[idx + 3] = 255u;
        continue;
      }
      const uint32_t inv_a = 255u - sa;
      const uint32_t db = dst_row[idx + 0];
      const uint32_t dg = dst_row[idx + 1];
      const uint32_t dr = dst_row[idx + 2];
      const uint32_t da = dst_row[idx + 3];
      const uint32_t oa =
          (std::min)(255u, sa + (da * inv_a + 127u) / 255u);
      const uint32_t ob = (std::min)(oa, sb + (db * inv_a + 127u) / 255u);
      const uint32_t og = (std::min)(oa, sg + (dg * inv_a + 127u) / 255u);
      const uint32_t or_ = (std::min)(oa, sr + (dr * inv_a + 127u) / 255u);
      dst_row[idx + 0] = static_cast<uint8_t>(ob);
      dst_row[idx + 1] = static_cast<uint8_t>(og);
      dst_row[idx + 2] = static_cast<uint8_t>(or_);
      dst_row[idx + 3] = static_cast<uint8_t>(oa);
    }
  }
}

void FillSkinPngInfo(const ParsedSkinPng& parsed, SkinPngInfo* out_info) {
  if (!out_info)
    return;
  *out_info = SkinPngInfo{};
  out_info->width = parsed.width;
  out_info->height = parsed.height;
  out_info->bit_depth = parsed.bit_depth;
  out_info->color_type = parsed.color_type;
  out_info->interlace_method = parsed.interlace_method;
  out_info->has_actl = parsed.has_actl;
  out_info->is_animated = parsed.has_actl && (parsed.actl_num_frames > 1);
  out_info->has_separate_poster =
      parsed.has_actl && !parsed.default_image_is_frame0;
  out_info->num_frames = parsed.actl_num_frames;
  out_info->num_plays = parsed.actl_num_plays;
  out_info->total_frame_memory_bytes = parsed.total_frame_memory_bytes;
  out_info->cycle_duration_ms = parsed.cycle_duration_ms;
  out_info->frame_delays_ms.reserve(parsed.frames.size());
  for (const auto& f : parsed.frames) {
    out_info->frame_delays_ms.push_back(f.delay_ms);
  }
}

}  // namespace

SkinAnimationSample SkinAnimation::FrameAt(uint64_t elapsed_ms) const {
  SkinAnimationSample sample;
  if (frames.empty()) {
    sample.frame_index = 0;
    sample.completed = true;
    sample.has_next_deadline = false;
    sample.next_deadline_ms = 0;
    return sample;
  }
  if (frames.size() == 1 || !is_animated || cycle_duration_ms == 0 ||
      cumulative_end_ms.size() != frames.size()) {
    sample.frame_index = 0;
    sample.completed = true;
    sample.has_next_deadline = false;
    sample.next_deadline_ms = 0;
    return sample;
  }

  if (num_plays > 0) {
    const uint64_t max_u64 = (std::numeric_limits<uint64_t>::max)();
    const bool overflows =
        static_cast<uint64_t>(num_plays) > max_u64 / cycle_duration_ms;
    if (!overflows) {
      const uint64_t total_duration =
          static_cast<uint64_t>(num_plays) * cycle_duration_ms;
      if (elapsed_ms >= total_duration) {
        sample.frame_index = frames.size() - 1;
        sample.completed = true;
        sample.has_next_deadline = false;
        sample.next_deadline_ms = 0;
        return sample;
      }
    }
  }

  const uint64_t play_index = elapsed_ms / cycle_duration_ms;
  const uint64_t in_cycle_ms = elapsed_ms % cycle_duration_ms;
  const uint64_t cycle_start_ms = play_index * cycle_duration_ms;

  const auto it = std::upper_bound(cumulative_end_ms.begin(),
                                   cumulative_end_ms.end(), in_cycle_ms);
  size_t idx = (it == cumulative_end_ms.end())
                   ? (frames.size() - 1)
                   : static_cast<size_t>(it - cumulative_end_ms.begin());

  sample.frame_index = idx;
  sample.completed = false;

  // On the final frame of the final play of a finite animation, no further
  // visual transition will occur.
  if (num_plays > 0 && play_index + 1 == static_cast<uint64_t>(num_plays) &&
      idx + 1 == frames.size()) {
    sample.has_next_deadline = false;
    sample.next_deadline_ms = 0;
  } else {
    sample.has_next_deadline = true;
    sample.next_deadline_ms = cycle_start_ms + cumulative_end_ms[idx];
  }
  return sample;
}

bool HasPngSignature(const uint8_t* data, size_t size) {
  return data != nullptr && size >= 8 &&
         std::memcmp(data, kPngSignature, 8) == 0;
}

bool InspectSkinPng(const uint8_t* data,
                    size_t size,
                    const SkinPngLimits& limits,
                    SkinPngInfo* out_info,
                    std::string* error_detail) {
  ParsedSkinPng parsed;
  if (!ParseSkinPngStructure(data, size, limits, &parsed, error_detail)) {
    if (out_info)
      *out_info = SkinPngInfo{};
    return false;
  }
  FillSkinPngInfo(parsed, out_info);
  return true;
}

bool DecodeSkinPng(const uint8_t* data,
                   size_t size,
                   const SkinPngLimits& limits,
                   IWICImagingFactory* wic,
                   uint64_t asset_revision,
                   uint64_t* next_unique_id,
                   SkinAnimation* out_animation,
                   std::string* error_detail) {
  if (!out_animation || !wic) {
    if (error_detail)
      *error_detail = "Missing output animation or WIC factory";
    return false;
  }
  *out_animation = SkinAnimation{};

  ParsedSkinPng parsed;
  if (!ParseSkinPngStructure(data, size, limits, &parsed, error_detail)) {
    return false;
  }

  const uint64_t stride64 = static_cast<uint64_t>(parsed.width) * 4ULL;
  const uint64_t canvas_bytes64 =
      stride64 * static_cast<uint64_t>(parsed.height);
  if (stride64 > (std::numeric_limits<uint32_t>::max)() ||
      canvas_bytes64 > (std::numeric_limits<uint32_t>::max)()) {
    if (error_detail)
      *error_detail = "Canvas buffer size overflow";
    return false;
  }
  if (canvas_bytes64 * 2ULL > limits.max_working_memory_bytes) {
    if (error_detail)
      *error_detail = "PNG working buffer exceeds allowed memory budget";
    return false;
  }

  uint64_t local_id = 1;
  uint64_t* id_gen = next_unique_id ? next_unique_id : &local_id;

  std::vector<uint8_t> scratch_png;
  std::vector<uint8_t> frame_pbgra;

  // Static PNG (no acTL): decode single frame directly.
  if (!parsed.has_actl) {
    BuildMinimalSingleFramePng(parsed, data, parsed.width, parsed.height,
                               parsed.poster_idat_slices, &scratch_png);
    if (!DecodeSingleFrameWithWic(wic, scratch_png, parsed.width, parsed.height,
                                  &frame_pbgra, error_detail)) {
      return false;
    }

    auto img = std::make_shared<SkinDecodedImage>();
    img->width = parsed.width;
    img->height = parsed.height;
    img->stride = static_cast<uint32_t>(stride64);
    img->asset_revision = asset_revision;
    img->unique_id = (*id_gen)++;
    img->pbgra = std::move(frame_pbgra);

    out_animation->width = parsed.width;
    out_animation->height = parsed.height;
    out_animation->num_plays = 0;
    out_animation->is_animated = false;
    out_animation->cycle_duration_ms = 0;
    out_animation->retained_memory_bytes = canvas_bytes64;
    out_animation->frames.push_back(std::move(img));
    return true;
  }

  // APNG with separate default poster image: validate the poster independently.
  if (!parsed.default_image_is_frame0) {
    BuildMinimalSingleFramePng(parsed, data, parsed.width, parsed.height,
                               parsed.poster_idat_slices, &scratch_png);
    if (!DecodeSingleFrameWithWic(wic, scratch_png, parsed.width, parsed.height,
                                  &frame_pbgra, error_detail)) {
      if (error_detail && !error_detail->empty())
        *error_detail = "APNG default poster failed decode: " + *error_detail;
      return false;
    }
    frame_pbgra.clear();
  }

  const uint32_t canvas_stride = static_cast<uint32_t>(stride64);
  std::vector<uint8_t> canvas(static_cast<size_t>(canvas_bytes64), 0);
  std::vector<uint8_t> prev_rect;

  out_animation->width = parsed.width;
  out_animation->height = parsed.height;
  out_animation->num_plays = parsed.actl_num_plays;
  out_animation->is_animated = (parsed.actl_num_frames > 1);
  out_animation->cycle_duration_ms = parsed.cycle_duration_ms;
  out_animation->retained_memory_bytes = parsed.total_frame_memory_bytes;
  out_animation->frames.reserve(parsed.frames.size());
  out_animation->frame_delays_ms.reserve(parsed.frames.size());
  out_animation->cumulative_end_ms.reserve(parsed.frames.size());

  uint64_t cumulative = 0;
  for (size_t i = 0; i < parsed.frames.size(); ++i) {
    const ParsedApngFrame& f = parsed.frames[i];

    BuildMinimalSingleFramePng(parsed, data, f.width, f.height, f.data_slices,
                               &scratch_png);
    if (!DecodeSingleFrameWithWic(wic, scratch_png, f.width, f.height,
                                  &frame_pbgra, error_detail)) {
      *out_animation = SkinAnimation{};
      return false;
    }

    // Per PNG-3: on frame 0, APNG_DISPOSE_OP_PREVIOUS behaves as BACKGROUND.
    const uint8_t effective_dispose =
        (i == 0 && f.dispose_op == kApngDisposePrevious) ? kApngDisposeBackground
                                                         : f.dispose_op;
    if (effective_dispose == kApngDisposePrevious) {
      CopyCanvasRect(canvas, canvas_stride, f.x_offset, f.y_offset, f.width,
                     f.height, &prev_rect);
    }

    BlendFrameRect(&canvas, canvas_stride, f.x_offset, f.y_offset, f.width,
                   f.height, f.blend_op, frame_pbgra);

    // Save complete displayed canvas BEFORE disposal.
    auto composed = std::make_shared<SkinDecodedImage>();
    composed->width = parsed.width;
    composed->height = parsed.height;
    composed->stride = canvas_stride;
    composed->asset_revision = asset_revision;
    composed->unique_id = (*id_gen)++;
    composed->pbgra = canvas;
    out_animation->frames.push_back(std::move(composed));

    cumulative += f.delay_ms;
    out_animation->frame_delays_ms.push_back(f.delay_ms);
    out_animation->cumulative_end_ms.push_back(cumulative);

    if (effective_dispose == kApngDisposeBackground) {
      ClearCanvasRect(&canvas, canvas_stride, f.x_offset, f.y_offset, f.width,
                      f.height);
    } else if (effective_dispose == kApngDisposePrevious) {
      RestoreCanvasRect(&canvas, canvas_stride, f.x_offset, f.y_offset, f.width,
                        f.height, prev_rect);
    }
  }

  return true;
}

bool SanitizeSkinPng(const uint8_t* data,
                     size_t size,
                     const SkinPngLimits& limits,
                     IWICImagingFactory* wic,
                     std::vector<uint8_t>* out_bytes,
                     SkinPngInfo* out_info,
                     std::string* error_detail) {
  if (!out_bytes || !wic) {
    if (error_detail)
      *error_detail = "Missing output buffer or WIC factory";
    return false;
  }
  out_bytes->clear();

  ParsedSkinPng parsed;
  if (!ParseSkinPngStructure(data, size, limits, &parsed, error_detail)) {
    return false;
  }

  // Decode EVERY frame (and poster if separate) through WIC to guarantee there
  // are zero corrupt compressed frames before emitting sanitized output.
  std::vector<uint8_t> scratch_png;
  std::vector<uint8_t> probe_pbgra;
  if (!parsed.has_actl || !parsed.default_image_is_frame0) {
    BuildMinimalSingleFramePng(parsed, data, parsed.width, parsed.height,
                               parsed.poster_idat_slices, &scratch_png);
    if (!DecodeSingleFrameWithWic(wic, scratch_png, parsed.width, parsed.height,
                                  &probe_pbgra, error_detail)) {
      return false;
    }
  }
  for (const auto& f : parsed.frames) {
    BuildMinimalSingleFramePng(parsed, data, f.width, f.height, f.data_slices,
                               &scratch_png);
    if (!DecodeSingleFrameWithWic(wic, scratch_png, f.width, f.height,
                                  &probe_pbgra, error_detail)) {
      return false;
    }
  }
  probe_pbgra.clear();
  scratch_png.clear();

  std::vector<uint8_t> sanitized;
  sanitized.reserve((std::min)(size, static_cast<size_t>(limits.max_file_bytes)));
  sanitized.insert(sanitized.end(), kPngSignature, kPngSignature + 8);

  // IHDR
  uint8_t ihdr[13] = {};
  ihdr[0] = static_cast<uint8_t>((parsed.width >> 24) & 0xFFu);
  ihdr[1] = static_cast<uint8_t>((parsed.width >> 16) & 0xFFu);
  ihdr[2] = static_cast<uint8_t>((parsed.width >> 8) & 0xFFu);
  ihdr[3] = static_cast<uint8_t>(parsed.width & 0xFFu);
  ihdr[4] = static_cast<uint8_t>((parsed.height >> 24) & 0xFFu);
  ihdr[5] = static_cast<uint8_t>((parsed.height >> 16) & 0xFFu);
  ihdr[6] = static_cast<uint8_t>((parsed.height >> 8) & 0xFFu);
  ihdr[7] = static_cast<uint8_t>(parsed.height & 0xFFu);
  ihdr[8] = parsed.bit_depth;
  ihdr[9] = parsed.color_type;
  ihdr[10] = parsed.compression_method;
  ihdr[11] = parsed.filter_method;
  ihdr[12] = parsed.interlace_method;
  AppendChunk(&sanitized, "IHDR", ihdr, 13);

  if (parsed.has_plte) {
    AppendChunk(&sanitized, "PLTE", data + parsed.plte.offset,
                parsed.plte.length);
  }
  if (parsed.has_trns) {
    AppendChunk(&sanitized, "tRNS", data + parsed.trns.offset,
                parsed.trns.length);
  }

  auto append_fctl = [&](uint32_t seq, const ParsedApngFrame& f) {
    std::vector<uint8_t> buf;
    buf.reserve(26);
    AppendBE32(&buf, seq);
    AppendBE32(&buf, f.width);
    AppendBE32(&buf, f.height);
    AppendBE32(&buf, f.x_offset);
    AppendBE32(&buf, f.y_offset);
    AppendBE16(&buf, f.delay_num);
    AppendBE16(&buf, f.delay_den);
    buf.push_back(f.dispose_op);
    buf.push_back(f.blend_op);
    AppendChunk(&sanitized, "fcTL", buf.data(), buf.size());
  };

  auto append_fdat = [&](uint32_t seq, const ByteSlice& s) {
    std::vector<uint8_t> buf;
    buf.reserve(4 + s.length);
    AppendBE32(&buf, seq);
    if (s.length > 0)
      buf.insert(buf.end(), data + s.offset, data + s.offset + s.length);
    AppendChunk(&sanitized, "fdAT", buf.data(), buf.size());
  };

  if (!parsed.has_actl) {
    for (const auto& s : parsed.poster_idat_slices) {
      AppendChunk(&sanitized, "IDAT", data + s.offset, s.length);
    }
  } else {
    // Canonical acTL before IDAT/fcTL.
    std::vector<uint8_t> actl;
    actl.reserve(8);
    AppendBE32(&actl, parsed.actl_num_frames);
    AppendBE32(&actl, parsed.actl_num_plays);
    AppendChunk(&sanitized, "acTL", actl.data(), actl.size());

    uint32_t seq = 0;
    if (!parsed.default_image_is_frame0) {
      for (const auto& s : parsed.poster_idat_slices) {
        AppendChunk(&sanitized, "IDAT", data + s.offset, s.length);
      }
      for (const auto& f : parsed.frames) {
        append_fctl(seq++, f);
        for (const auto& s : f.data_slices) {
          append_fdat(seq++, s);
        }
      }
    } else {
      append_fctl(seq++, parsed.frames[0]);
      for (const auto& s : parsed.frames[0].data_slices) {
        AppendChunk(&sanitized, "IDAT", data + s.offset, s.length);
      }
      for (size_t i = 1; i < parsed.frames.size(); ++i) {
        append_fctl(seq++, parsed.frames[i]);
        for (const auto& s : parsed.frames[i].data_slices) {
          append_fdat(seq++, s);
        }
      }
    }
  }

  AppendChunk(&sanitized, "IEND", nullptr, 0);

  if (sanitized.size() > limits.max_file_bytes) {
    if (error_detail)
      *error_detail = "Sanitized PNG exceeds maximum allowed file size";
    return false;
  }

  FillSkinPngInfo(parsed, out_info);
  *out_bytes = std::move(sanitized);
  return true;
}

}  // namespace weasel
