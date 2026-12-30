// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SsfArchive.h"

#include <windows.h>
#include <bcrypt.h>

#define MINIZ_NO_STDIO
#define MINIZ_NO_ZLIB_APIS
#define MINIZ_NO_DEFLATE_APIS
#define MINIZ_NO_TIME
#include <miniz.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#pragma comment(lib, "bcrypt.lib")

namespace weasel {
namespace {

bool CheckedAddU64(uint64_t a, uint64_t b, uint64_t* out) {
  if (!out)
    return false;
  if (a > (std::numeric_limits<uint64_t>::max)() - b)
    return false;
  *out = a + b;
  return true;
}

uint32_t ReadU32LE(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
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

bool HasSupportedImageExtension(const std::wstring& filename_lower) {
  auto ends = [&](const wchar_t* ext) {
    const size_t elen = wcslen(ext);
    return filename_lower.size() > elen &&
           filename_lower.compare(filename_lower.size() - elen, elen, ext) == 0;
  };
  return ends(L".png") || ends(L".jpg") || ends(L".jpeg") || ends(L".bmp");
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

bool DecodeUtf16LeNameStrict(const uint8_t* bytes,
                             size_t byte_len,
                             std::wstring* out) {
  if (!bytes || !out || byte_len < 2 || (byte_len % 2) != 0)
    return false;
  out->clear();
  const size_t unit_count = byte_len / 2;
  out->reserve(unit_count);
  for (size_t i = 0; i < byte_len; i += 2) {
    const uint16_t u = static_cast<uint16_t>(bytes[i]) |
                       (static_cast<uint16_t>(bytes[i + 1]) << 8);
    if (u == 0)
      return false;  // Embedded NUL is forbidden.
    if (u >= 0xD800 && u <= 0xDBFF) {
      if (i + 3 >= byte_len)
        return false;
      const uint16_t low = static_cast<uint16_t>(bytes[i + 2]) |
                           (static_cast<uint16_t>(bytes[i + 3]) << 8);
      if (low < 0xDC00 || low > 0xDFFF)
        return false;
      out->push_back(static_cast<wchar_t>(u));
      out->push_back(static_cast<wchar_t>(low));
      i += 2;
    } else if (u >= 0xDC00 && u <= 0xDFFF) {
      return false;
    } else {
      out->push_back(static_cast<wchar_t>(u));
    }
  }
  return !out->empty();
}

bool HasDisallowedZipAttributes(const mz_zip_archive_file_stat& st,
                                bool is_dir,
                                const char** out_code,
                                const char** out_msg) {
  const uint8_t host_os = static_cast<uint8_t>(st.m_version_made_by >> 8);
  if (host_os == 3 /* UNIX */ || host_os == 19 /* OSX */) {
    const uint32_t mode = (st.m_external_attr >> 16) & 0xF000u;
    if (mode == 0xA000u) {
      if (out_code)
        *out_code = "symlink_entry";
      if (out_msg)
        *out_msg = "Symlink entries are not permitted";
      return true;
    }
    if (mode != 0u && mode != 0x8000u && mode != 0x4000u) {
      if (out_code)
        *out_code = "unsupported_entry_type";
      if (out_msg)
        *out_msg = "Special filesystem entry types are not permitted";
      return true;
    }
    if ((mode == 0x4000u && !is_dir) || (mode == 0x8000u && is_dir)) {
      if (out_code)
        *out_code = "unsupported_entry_type";
      if (out_msg)
        *out_msg = "Entry directory flag disagrees with UNIX mode bits";
      return true;
    }
  }
  if (host_os == 0 || host_os == 10 || host_os == 11 || host_os == 14) {
    if ((st.m_external_attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
      if (out_code)
        *out_code = "symlink_entry";
      if (out_msg)
        *out_msg = "Reparse-point entries are not permitted";
      return true;
    }
    if ((st.m_external_attr & FILE_ATTRIBUTE_DEVICE) != 0) {
      if (out_code)
        *out_code = "unsupported_entry_type";
      if (out_msg)
        *out_msg = "Device entries are not permitted";
      return true;
    }
  }
  return false;
}

struct BcryptAlgGuard {
  BCRYPT_ALG_HANDLE h = nullptr;
  ~BcryptAlgGuard() {
    if (h)
      BCryptCloseAlgorithmProvider(h, 0);
  }
};

struct BcryptKeyGuard {
  BCRYPT_KEY_HANDLE h = nullptr;
  ~BcryptKeyGuard() {
    if (h)
      BCryptDestroyKey(h);
  }
};

// Isolated Sogou Skin v3 AES-256-CBC + zlib decoder boundary.
// Key material is never logged, formatted, or surfaced in diagnostics.
bool DecryptAndInflateSkinV3(const uint8_t* ciphertext,
                             size_t ciphertext_len,
                             const SkinImportLimits& limits,
                             std::vector<uint8_t>* out_inner,
                             std::string* err_code,
                             std::string* err_msg) {
  if (!ciphertext || !out_inner)
    return false;
  out_inner->clear();

  if (ciphertext_len == 0 || (ciphertext_len % 16) != 0 ||
      ciphertext_len > limits.max_archive_bytes ||
      ciphertext_len > static_cast<size_t>((std::numeric_limits<ULONG>::max)())) {
    if (err_code)
      *err_code = "v3_invalid_ciphertext";
    if (err_msg)
      *err_msg = "Skin v3 payload is empty, unaligned, or exceeds archive limit";
    return false;
  }

  static constexpr uint8_t kSkinV3Key[32] = {
      0x52, 0x36, 0x46, 0x1A, 0xD3, 0x85, 0x03, 0x66,
      0x90, 0x45, 0x16, 0x28, 0x79, 0x03, 0x36, 0x23,
      0xDD, 0xBE, 0x6F, 0x03, 0xFF, 0x04, 0xE3, 0xCA,
      0xD5, 0x7F, 0xFC, 0xA3, 0x50, 0xE4, 0x9E, 0xD9,
  };
  static constexpr uint8_t kSkinV3Iv[16] = {
      0xE0, 0x7A, 0xAD, 0x35, 0xE0, 0x90, 0xAA, 0x03,
      0x8A, 0x51, 0xFD, 0x05, 0xDF, 0x8C, 0x5D, 0x0F,
  };

  BcryptAlgGuard alg;
  if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(
          &alg.h, BCRYPT_AES_ALGORITHM, nullptr, 0))) {
    if (err_code)
      *err_code = "v3_crypto_unavailable";
    if (err_msg)
      *err_msg = "Windows CNG AES provider unavailable";
    return false;
  }
  if (!BCRYPT_SUCCESS(BCryptSetProperty(
          alg.h, BCRYPT_CHAINING_MODE,
          reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_CBC)),
          sizeof(BCRYPT_CHAIN_MODE_CBC), 0))) {
    if (err_code)
      *err_code = "v3_crypto_unavailable";
    if (err_msg)
      *err_msg = "Failed to configure AES-CBC chaining mode";
    return false;
  }

  DWORD key_obj_size = 0;
  DWORD got_prop = 0;
  if (!BCRYPT_SUCCESS(BCryptGetProperty(
          alg.h, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&key_obj_size),
          sizeof(key_obj_size), &got_prop, 0)) ||
      key_obj_size == 0) {
    if (err_code)
      *err_code = "v3_crypto_unavailable";
    if (err_msg)
      *err_msg = "Failed to query CNG key object length";
    return false;
  }

  std::vector<uint8_t> key_obj(key_obj_size, 0);
  BcryptKeyGuard key;
  if (!BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(
          alg.h, &key.h, key_obj.data(), key_obj_size,
          const_cast<PUCHAR>(kSkinV3Key), sizeof(kSkinV3Key), 0))) {
    if (err_code)
      *err_code = "v3_crypto_unavailable";
    if (err_msg)
      *err_msg = "Failed to initialize AES-256 decryption key";
    return false;
  }

  uint8_t iv[16];
  std::memcpy(iv, kSkinV3Iv, sizeof(iv));
  std::vector<uint8_t> plain(ciphertext_len, 0);
  ULONG plain_len = 0;
  if (!BCRYPT_SUCCESS(BCryptDecrypt(
          key.h, const_cast<PUCHAR>(ciphertext),
          static_cast<ULONG>(ciphertext_len), nullptr, iv, sizeof(iv),
          plain.data(), static_cast<ULONG>(plain.size()), &plain_len, 0)) ||
      plain_len != ciphertext_len) {
    if (err_code)
      *err_code = "v3_decrypt_failed";
    if (err_msg)
      *err_msg = "Skin v3 payload decryption failed";
    return false;
  }

  // Plaintext starts with u32 LE uncompLen followed by a zlib stream
  // (at least 2-byte header + 4-byte Adler-32 trailer).
  if (plain.size() < 10) {
    if (err_code)
      *err_code = "v3_corrupt_payload";
    if (err_msg)
      *err_msg = "Decrypted Skin v3 payload is too short";
    return false;
  }

  const uint32_t declared_uncomp_len = ReadU32LE(plain.data());
  if (declared_uncomp_len < 8 ||
      declared_uncomp_len > limits.max_total_uncompressed_bytes) {
    if (err_code)
      *err_code = "v3_uncompressed_size_invalid";
    if (err_msg)
      *err_msg = "Skin v3 declared uncompressed length is invalid or exceeds limit";
    return false;
  }

  // Stream-inflate through a 32 KiB dictionary so a forged declared length
  // cannot force a large upfront allocation before verifying compressed data.
  std::unique_ptr<tinfl_decompressor> decomp(new tinfl_decompressor());
  tinfl_init(decomp.get());
  std::vector<uint8_t> dict(TINFL_LZ_DICT_SIZE, 0);
  size_t dict_ofs = 0;
  size_t in_ofs = 4;

  std::vector<uint8_t> inner;
  inner.reserve((std::min<size_t>)(declared_uncomp_len, 256u * 1024u));

  tinfl_status status = TINFL_STATUS_FAILED;
  for (;;) {
    size_t in_bytes = plain.size() - in_ofs;
    size_t out_bytes = TINFL_LZ_DICT_SIZE - dict_ofs;
    status = tinfl_decompress(
        decomp.get(), plain.data() + in_ofs, &in_bytes, dict.data(),
        dict.data() + dict_ofs, &out_bytes,
        TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_COMPUTE_ADLER32);
    in_ofs += in_bytes;
    if (out_bytes > 0) {
      uint64_t next_size = 0;
      if (!CheckedAddU64(inner.size(), out_bytes, &next_size) ||
          next_size > declared_uncomp_len ||
          next_size > limits.max_total_uncompressed_bytes) {
        if (err_code)
          *err_code = "v3_decompress_overflow";
        if (err_msg)
          *err_msg = "Skin v3 decompressed stream exceeded declared length";
        return false;
      }
      inner.insert(inner.end(), dict.data() + dict_ofs,
                   dict.data() + dict_ofs + out_bytes);
      dict_ofs = (dict_ofs + out_bytes) & (TINFL_LZ_DICT_SIZE - 1);
    }
    if (status == TINFL_STATUS_DONE) {
      break;
    }
    if (status == TINFL_STATUS_HAS_MORE_OUTPUT) {
      continue;
    }
    if (err_code) {
      *err_code = (status == TINFL_STATUS_ADLER32_MISMATCH)
                      ? "v3_checksum_mismatch"
                      : "v3_decompress_failed";
    }
    if (err_msg)
      *err_msg = "Skin v3 zlib decompression failed";
    return false;
  }

  if (inner.size() != declared_uncomp_len) {
    if (err_code)
      *err_code = "v3_size_mismatch";
    if (err_msg)
      *err_msg = "Skin v3 decompressed length does not match header";
    return false;
  }

  // Validate trailing decrypted padding bytes beyond the exact end of the zlib
  // stream: accept empty (0), valid PKCS#7 padding (1..16 bytes all equal to
  // trailing_len), or zero padding (1..15 zero bytes).
  const size_t trailing_len = plain.size() - in_ofs;
  if (trailing_len > 16) {
    if (err_code)
      *err_code = "v3_invalid_padding";
    if (err_msg)
      *err_msg = "Unexpected trailing bytes after Skin v3 zlib stream";
    return false;
  }
  if (trailing_len > 0) {
    bool is_pkcs7 = true;
    bool is_zero = (trailing_len < 16);
    const uint8_t pad_byte = static_cast<uint8_t>(trailing_len);
    for (size_t i = 0; i < trailing_len; ++i) {
      const uint8_t b = plain[in_ofs + i];
      if (b != pad_byte)
        is_pkcs7 = false;
      if (b != 0x00)
        is_zero = false;
    }
    if (!is_pkcs7 && !is_zero) {
      if (err_code)
        *err_code = "v3_invalid_padding";
      if (err_msg)
        *err_msg = "Invalid block padding after Skin v3 zlib stream";
      return false;
    }
  }

  *out_inner = std::move(inner);
  return true;
}

struct BoundedZipExtractContext {
  std::vector<uint8_t>* out = nullptr;
  uint64_t max_file_bytes = 0;
  uint64_t* running_total = nullptr;
  uint64_t max_total_bytes = 0;
  bool overflow = false;
};

size_t BoundedZipWriteCallback(void* pOpaque,
                               mz_uint64 /*file_ofs*/,
                               const void* pBuf,
                               size_t n) {
  auto* ctx = static_cast<BoundedZipExtractContext*>(pOpaque);
  if (!ctx || !ctx->out || n == 0)
    return 0;
  uint64_t next_file = 0;
  if (!CheckedAddU64(ctx->out->size(), n, &next_file) ||
      next_file > ctx->max_file_bytes) {
    ctx->overflow = true;
    return 0;
  }
  if (ctx->running_total) {
    uint64_t next_total = 0;
    if (!CheckedAddU64(*ctx->running_total, n, &next_total) ||
        next_total > ctx->max_total_bytes) {
      ctx->overflow = true;
      return 0;
    }
  }
  const auto* bytes = static_cast<const uint8_t*>(pBuf);
  ctx->out->insert(ctx->out->end(), bytes, bytes + n);
  if (ctx->running_total)
    *ctx->running_total += n;
  return n;
}

}  // namespace

bool IsSafeSsfRelativePath(const std::wstring& path,
                           bool is_directory,
                           std::vector<std::wstring>* segments,
                           std::wstring* normalized_key) {
  if (!segments || !normalized_key || path.empty())
    return false;
  segments->clear();
  normalized_key->clear();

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
      return false;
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

struct SsfArchive::Impl {
  SsfContainerKind kind = SsfContainerKind::kZip;
  std::wstring common_prefix;
  uint32_t skin_ini_index = 0;
  bool has_skin_ini = false;
  uint64_t total_declared_uncompressed = 0;
  uint32_t image_candidate_count = 0;
  std::vector<SsfEntryInfo> entries;
  std::map<std::wstring, uint32_t> normalized_file_map;

  // ZIP backing storage
  std::vector<uint8_t> zip_bytes;
  mz_zip_archive zip{};
  bool zip_active = false;

  // Skin v1 / v3 backing storage
  std::vector<uint8_t> inner_bytes;
  struct InnerSpan {
    uint64_t offset = 0;
    uint64_t length = 0;
  };
  std::vector<InnerSpan> inner_spans;

  ~Impl() {
    if (zip_active) {
      mz_zip_reader_end(&zip);
      zip_active = false;
    }
  }
};

SsfArchive::SsfArchive() = default;
SsfArchive::~SsfArchive() = default;
SsfArchive::SsfArchive(SsfArchive&&) noexcept = default;
SsfArchive& SsfArchive::operator=(SsfArchive&&) noexcept = default;

bool SsfArchive::IsOpen() const { return impl_ != nullptr; }

SsfContainerKind SsfArchive::ContainerKind() const {
  return impl_ ? impl_->kind : SsfContainerKind::kZip;
}

std::wstring SsfArchive::CommonPrefix() const {
  return impl_ ? impl_->common_prefix : std::wstring();
}

uint32_t SsfArchive::SkinIniIndex() const {
  return impl_ ? impl_->skin_ini_index : 0;
}

bool SsfArchive::HasSkinIni() const {
  return impl_ ? impl_->has_skin_ini : false;
}

uint64_t SsfArchive::TotalDeclaredUncompressed() const {
  return impl_ ? impl_->total_declared_uncompressed : 0;
}

uint32_t SsfArchive::ImageCandidateCount() const {
  return impl_ ? impl_->image_candidate_count : 0;
}

const std::vector<SsfEntryInfo>& SsfArchive::Entries() const {
  return impl_ ? impl_->entries : empty_entries_;
}

bool SsfArchive::ReadEntry(uint32_t entry_index,
                           uint64_t max_bytes,
                           uint64_t* running_total,
                           uint64_t max_total_bytes,
                           std::vector<uint8_t>* out,
                           std::string* err_code,
                           std::string* err_msg) const {
  if (!out)
    return false;
  out->clear();
  if (!impl_ || entry_index >= impl_->entries.size()) {
    if (err_code)
      *err_code = "invalid_entry_index";
    if (err_msg)
      *err_msg = "Archive entry index out of range";
    return false;
  }

  const SsfEntryInfo& entry = impl_->entries[entry_index];
  if (entry.is_directory) {
    if (err_code)
      *err_code = "entry_is_directory";
    if (err_msg)
      *err_msg = "Cannot read payload of directory entry";
    return false;
  }
  if (entry.uncompressed_size > max_bytes) {
    if (err_code)
      *err_code = "entry_too_large";
    if (err_msg)
      *err_msg = "Archive entry exceeds size limit";
    return false;
  }

  if (impl_->kind == SsfContainerKind::kZip) {
    if (!impl_->zip_active) {
      if (err_code)
        *err_code = "invalid_archive";
      if (err_msg)
        *err_msg = "ZIP archive reader is not active";
      return false;
    }
    out->reserve(static_cast<size_t>(
        (std::min<uint64_t>)(entry.uncompressed_size, 1024ULL * 1024)));

    BoundedZipExtractContext ctx;
    ctx.out = out;
    ctx.max_file_bytes = max_bytes;
    ctx.running_total = running_total;
    ctx.max_total_bytes = max_total_bytes;

    const mz_bool ok = mz_zip_reader_extract_to_callback(
        &impl_->zip, entry.file_index, &BoundedZipWriteCallback, &ctx, 0);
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

  // Skin v1 / Skin v3 inner table slice
  if (entry_index >= impl_->inner_spans.size()) {
    if (err_code)
      *err_code = "corrupt_skin_table";
    if (err_msg)
      *err_msg = "Skin table entry span missing";
    return false;
  }
  const auto& span = impl_->inner_spans[entry_index];
  uint64_t span_end = 0;
  if (!CheckedAddU64(span.offset, span.length, &span_end) ||
      span_end > impl_->inner_bytes.size() ||
      span.length != entry.uncompressed_size) {
    if (err_code)
      *err_code = "corrupt_skin_table";
    if (err_msg)
      *err_msg = "Skin table entry span out of bounds";
    return false;
  }
  if (running_total) {
    uint64_t next_total = 0;
    if (!CheckedAddU64(*running_total, span.length, &next_total) ||
        next_total > max_total_bytes) {
      if (err_code)
        *err_code = "aggregate_expansion_exceeded";
      if (err_msg)
        *err_msg = "Extracted bytes exceeded configured aggregate limit";
      return false;
    }
    *running_total = next_total;
  }
  out->assign(impl_->inner_bytes.begin() + static_cast<ptrdiff_t>(span.offset),
              impl_->inner_bytes.begin() + static_cast<ptrdiff_t>(span_end));
  return true;
}

SsfRefResolveStatus SsfArchive::ResolveReference(
    const std::wstring& name,
    uint32_t* out_entry_index) const {
  if (out_entry_index)
    *out_entry_index = 0;
  if (!impl_ || name.empty())
    return SsfRefResolveStatus::kEmpty;

  std::vector<std::wstring> segments;
  std::wstring norm_key;
  if (!IsSafeSsfRelativePath(name, false, &segments, &norm_key)) {
    return SsfRefResolveStatus::kUnsafePath;
  }

  const std::wstring lookup =
      impl_->common_prefix.empty()
          ? norm_key
          : (impl_->common_prefix + L"/" + norm_key);
  const auto it = impl_->normalized_file_map.find(lookup);
  if (it == impl_->normalized_file_map.end()) {
    return SsfRefResolveStatus::kNotFound;
  }
  if (out_entry_index)
    *out_entry_index = it->second;
  return SsfRefResolveStatus::kOk;
}

namespace {

bool FinalizeArchiveIndex(SsfArchive::Impl* impl,
                          const std::set<std::wstring>& file_paths,
                          const std::set<std::wstring>& dir_ancestors,
                          int skin_ini_count,
                          const std::wstring& skin_ini_prefix,
                          std::string* err_code,
                          std::string* err_msg) {
  // Reject any file that occupies the parent directory path of another entry.
  for (const auto& fpath : file_paths) {
    if (dir_ancestors.count(fpath) != 0) {
      if (err_code)
        *err_code = "path_collision";
      if (err_msg)
        *err_msg = "A file occupies the parent directory path of another entry";
      return false;
    }
  }

  if (skin_ini_count != 1) {
    if (err_code)
      *err_code = (skin_ini_count > 1) ? "duplicate_skin_ini" : "missing_skin_ini";
    if (err_msg)
      *err_msg = "Archive must contain exactly one recognizable skin.ini";
    return false;
  }

  if (!skin_ini_prefix.empty()) {
    for (const auto& entry : impl->entries) {
      if (entry.is_directory) {
        std::wstring trimmed = entry.archive_path;
        if (!trimmed.empty() && trimmed.back() == L'/')
          trimmed.pop_back();
        const size_t slash = trimmed.find(L'/');
        const std::wstring top =
            ToLowerOrdinal(slash == std::wstring::npos ? trimmed
                                                       : trimmed.substr(0, slash));
        if (top != skin_ini_prefix) {
          if (err_code)
            *err_code = "inconsistent_enclosing_dir";
          if (err_msg)
            *err_msg = "Entries outside skin.ini enclosing directory are invalid";
          return false;
        }
        continue;
      }
      const size_t slash = entry.archive_path.find(L'/');
      if (slash == std::wstring::npos ||
          ToLowerOrdinal(entry.archive_path.substr(0, slash)) !=
              skin_ini_prefix) {
        if (err_code)
          *err_code = "inconsistent_enclosing_dir";
        if (err_msg)
          *err_msg = "Entries outside skin.ini enclosing directory are invalid";
        return false;
      }
    }
    impl->common_prefix = skin_ini_prefix;
  }

  return true;
}

bool RegisterArchiveEntryPath(const std::vector<std::wstring>& segments,
                              const std::wstring& normalized_key,
                              bool is_dir,
                              std::set<std::wstring>* seen_paths,
                              std::set<std::wstring>* file_paths,
                              std::set<std::wstring>* dir_ancestors) {
  if (!seen_paths->insert(normalized_key).second)
    return false;

  if (is_dir) {
    dir_ancestors->insert(normalized_key);
  } else {
    file_paths->insert(normalized_key);
  }

  // Record every strict parent prefix as a directory ancestor.
  std::wstring prefix;
  for (size_t i = 0; i + 1 < segments.size(); ++i) {
    if (i > 0)
      prefix.push_back(L'/');
    prefix.append(ToLowerOrdinal(segments[i]));
    dir_ancestors->insert(prefix);
  }
  return true;
}

bool OpenSkinV1InnerTable(std::vector<uint8_t> inner,
                          SsfContainerKind kind,
                          const SkinImportLimits& limits,
                          std::unique_ptr<SsfArchive::Impl>* out_impl,
                          std::string* err_code,
                          std::string* err_msg) {
  auto fail = [&](const char* code, const char* msg) {
    if (err_code)
      *err_code = code;
    if (err_msg)
      *err_msg = msg;
    return false;
  };

  if (inner.size() < 8) {
    return fail("corrupt_skin_table", "Skin inner table header is truncated");
  }

  const uint32_t total_size = ReadU32LE(inner.data());
  if (total_size != inner.size()) {
    return fail("corrupt_skin_table",
                "Skin table totalSize does not match inner buffer length");
  }

  const uint32_t offset_table_size = ReadU32LE(inner.data() + 4);
  if (offset_table_size < 4 || (offset_table_size % 4) != 0) {
    return fail("corrupt_skin_table",
                "Skin table offsetTableSize is zero or not divisible by 4");
  }
  uint64_t data_start = 0;
  if (!CheckedAddU64(8ULL, offset_table_size, &data_start) ||
      data_start > total_size) {
    return fail("corrupt_skin_table",
                "Skin offset table exceeds inner buffer bounds");
  }

  const uint32_t num_entries = offset_table_size / 4;
  if (num_entries == 0 || num_entries > limits.max_total_entries) {
    return fail("entry_count_invalid",
                "Archive entry count is zero or exceeds 256 limit");
  }

  auto impl = std::make_unique<SsfArchive::Impl>();
  impl->kind = kind;
  impl->entries.reserve(num_entries);
  impl->inner_spans.reserve(num_entries);

  std::set<std::wstring> seen_paths;
  std::set<std::wstring> file_paths;
  std::set<std::wstring> dir_ancestors;
  std::vector<std::pair<uint64_t, uint64_t>> entry_spans;
  entry_spans.reserve(num_entries);

  int skin_ini_count = 0;
  std::wstring skin_ini_prefix;

  for (uint32_t i = 0; i < num_entries; ++i) {
    const uint64_t ofs = ReadU32LE(inner.data() + 8 + static_cast<size_t>(i) * 4);
    uint64_t name_start = 0;
    if (ofs < data_start || !CheckedAddU64(ofs, 4ULL, &name_start) ||
        name_start > total_size) {
      return fail("corrupt_skin_table",
                  "Skin entry offset overlaps table header or exceeds bounds");
    }

    const uint32_t name_len =
        ReadU32LE(inner.data() + static_cast<size_t>(ofs));
    if (name_len < 2 || (name_len % 2) != 0 ||
        name_len > limits.max_entry_name_bytes) {
      return fail("entry_name_too_long",
                  "Skin entry UTF-16LE filename length is invalid or exceeds limit");
    }

    uint64_t content_len_ofs = 0;
    uint64_t content_start = 0;
    if (!CheckedAddU64(name_start, name_len, &content_len_ofs) ||
        !CheckedAddU64(content_len_ofs, 4ULL, &content_start) ||
        content_start > total_size) {
      return fail("corrupt_skin_table", "Skin entry header exceeds buffer bounds");
    }

    std::wstring decoded_name;
    if (!DecodeUtf16LeNameStrict(inner.data() + static_cast<size_t>(name_start),
                                 name_len, &decoded_name)) {
      return fail("invalid_filename_encoding",
                  "Skin entry filename failed strict UTF-16LE decoding");
    }

    const uint32_t content_len =
        ReadU32LE(inner.data() + static_cast<size_t>(content_len_ofs));
    if (content_len > limits.max_uncompressed_per_file) {
      return fail("entry_too_large",
                  "Archive entry uncompressed size exceeds 16 MiB limit");
    }

    uint64_t entry_end = 0;
    if (!CheckedAddU64(content_start, content_len, &entry_end) ||
        entry_end > total_size) {
      return fail("corrupt_skin_table",
                  "Skin entry content payload exceeds inner buffer bounds");
    }

    uint64_t next_declared = 0;
    if (!CheckedAddU64(impl->total_declared_uncompressed, content_len,
                       &next_declared) ||
        next_declared > limits.max_total_uncompressed_bytes) {
      return fail("archive_expansion_too_large",
                  "Total declared uncompressed bytes exceed 64 MiB limit");
    }
    impl->total_declared_uncompressed = next_declared;

    std::vector<std::wstring> segments;
    std::wstring normalized_key;
    if (!IsSafeSsfRelativePath(decoded_name, false, &segments, &normalized_key)) {
      return fail("unsafe_entry_path",
                  "Archive entry path failed safety validation");
    }
    if (!RegisterArchiveEntryPath(segments, normalized_key, false, &seen_paths,
                                  &file_paths, &dir_ancestors)) {
      return fail("path_collision",
                  "Case-insensitive duplicate or conflicting archive path");
    }

    entry_spans.push_back({ofs, entry_end});

    SsfEntryInfo info;
    info.file_index = i;
    info.archive_path = decoded_name;
    info.uncompressed_size = content_len;
    info.crc32 = 0;
    info.is_directory = false;

    const std::wstring leaf_lower = ToLowerOrdinal(segments.back());
    if (leaf_lower == L"skin.ini") {
      if (segments.size() > 2) {
        return fail("ambiguous_skin_ini",
                    "skin.ini appears at an unsupported nesting depth");
      }
      if (content_len > limits.max_skin_ini_bytes) {
        return fail("skin_ini_too_large",
                    "skin.ini exceeds 256 KiB size limit");
      }
      info.is_skin_ini = true;
      impl->has_skin_ini = true;
      impl->skin_ini_index = i;
      ++skin_ini_count;
      skin_ini_prefix =
          (segments.size() == 2) ? ToLowerOrdinal(segments[0]) : L"";
    } else if (HasSupportedImageExtension(leaf_lower)) {
      info.is_candidate_image = true;
      ++impl->image_candidate_count;
      if (impl->image_candidate_count > limits.max_image_resources) {
        return fail("too_many_images",
                    "Archive exceeds 64 image resource limit");
      }
    }

    impl->normalized_file_map[normalized_key] = i;
    impl->entries.push_back(std::move(info));
    impl->inner_spans.push_back({content_start, content_len});
  }

  // Require strictly non-overlapping entry spans.
  std::sort(entry_spans.begin(), entry_spans.end());
  for (size_t i = 1; i < entry_spans.size(); ++i) {
    if (entry_spans[i - 1].second > entry_spans[i].first) {
      return fail("overlapping_skin_entries",
                  "Skin table entries overlap in inner buffer");
    }
  }

  if (!FinalizeArchiveIndex(impl.get(), file_paths, dir_ancestors,
                            skin_ini_count, skin_ini_prefix, err_code,
                            err_msg)) {
    return false;
  }

  impl->inner_bytes = std::move(inner);
  *out_impl = std::move(impl);
  return true;
}

bool OpenZipArchive(const uint8_t* data,
                    size_t size,
                    const SkinImportLimits& limits,
                    std::unique_ptr<SsfArchive::Impl>* out_impl,
                    std::string* err_code,
                    std::string* err_msg) {
  auto fail = [&](const char* code, const char* msg) {
    if (err_code)
      *err_code = code;
    if (err_msg)
      *err_msg = msg;
    return false;
  };

  auto impl = std::make_unique<SsfArchive::Impl>();
  impl->kind = SsfContainerKind::kZip;
  impl->zip_bytes.assign(data, data + size);

  if (!mz_zip_reader_init_mem(&impl->zip, impl->zip_bytes.data(),
                              impl->zip_bytes.size(), 0)) {
    return fail("invalid_archive", "File is not a valid ZIP/.ssf archive");
  }
  impl->zip_active = true;

  const mz_uint num_files = mz_zip_reader_get_num_files(&impl->zip);
  if (num_files == 0 || num_files > limits.max_total_entries) {
    return fail("entry_count_invalid",
                "Archive entry count is zero or exceeds 256 limit");
  }

  std::set<std::wstring> seen_paths;
  std::set<std::wstring> file_paths;
  std::set<std::wstring> dir_ancestors;
  int skin_ini_count = 0;
  std::wstring skin_ini_prefix;

  impl->entries.reserve(num_files);
  for (mz_uint i = 0; i < num_files; ++i) {
    mz_zip_archive_file_stat st{};
    if (!mz_zip_reader_file_stat(&impl->zip, i, &st)) {
      return fail("corrupt_central_directory",
                  "Failed to stat central directory entry");
    }

    const mz_uint req_len =
        mz_zip_reader_get_filename(&impl->zip, i, nullptr, 0);
    if (req_len <= 1 || (req_len - 1) > limits.max_entry_name_bytes) {
      return fail("entry_name_too_long",
                  "Archive entry filename is empty or exceeds 512 bytes");
    }
    std::vector<char> raw_buf(req_len, '\0');
    const mz_uint got_len =
        mz_zip_reader_get_filename(&impl->zip, i, raw_buf.data(), req_len);
    if (got_len != req_len) {
      return fail("entry_name_truncated", "Archive entry filename truncated");
    }
    if (std::memchr(raw_buf.data(), '\0', req_len - 1) != nullptr) {
      return fail("embedded_nul", "Archive entry filename contains NUL byte");
    }
    const std::string raw_name(raw_buf.data(), req_len - 1);

    if (st.m_is_encrypted || (st.m_bit_flag & 0x0001u) != 0 ||
        (st.m_bit_flag & 0x0040u) != 0) {
      return fail("encrypted_entry", "Encrypted ZIP entries are not supported");
    }
    if (st.m_method != 0 && st.m_method != 8) {
      return fail("unsupported_compression",
                  "Only Stored (0) and Deflate (8) compression are permitted");
    }
    const bool is_dir = (st.m_is_directory != 0);
    const char* attr_code = nullptr;
    const char* attr_msg = nullptr;
    if (HasDisallowedZipAttributes(st, is_dir, &attr_code, &attr_msg)) {
      return fail(attr_code, attr_msg);
    }

    const bool is_utf8 = (st.m_bit_flag & 0x0800u) != 0;
    std::wstring decoded_name;
    if (!DecodeZipFilenameStrict(raw_name, is_utf8, &decoded_name)) {
      return fail("invalid_filename_encoding",
                  "Archive entry filename failed strict UTF-8/CP936 decoding");
    }

    std::vector<std::wstring> segments;
    std::wstring normalized_key;
    if (!IsSafeSsfRelativePath(decoded_name, is_dir, &segments,
                               &normalized_key)) {
      return fail("unsafe_entry_path",
                  "Archive entry path failed safety validation");
    }
    if (!RegisterArchiveEntryPath(segments, normalized_key, is_dir, &seen_paths,
                                  &file_paths, &dir_ancestors)) {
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
      uint64_t next_declared = 0;
      if (!CheckedAddU64(impl->total_declared_uncompressed, st.m_uncomp_size,
                         &next_declared) ||
          next_declared > limits.max_total_uncompressed_bytes) {
        return fail("archive_expansion_too_large",
                    "Total declared uncompressed bytes exceed 64 MiB limit");
      }
      impl->total_declared_uncompressed = next_declared;

      const std::wstring leaf_lower = ToLowerOrdinal(segments.back());
      if (leaf_lower == L"skin.ini") {
        if (segments.size() > 2) {
          return fail("ambiguous_skin_ini",
                      "skin.ini appears at an unsupported nesting depth");
        }
        if (st.m_uncomp_size > limits.max_skin_ini_bytes) {
          return fail("skin_ini_too_large",
                      "skin.ini exceeds 256 KiB size limit");
        }
        info.is_skin_ini = true;
        impl->has_skin_ini = true;
        impl->skin_ini_index = i;
        ++skin_ini_count;
        skin_ini_prefix =
            (segments.size() == 2) ? ToLowerOrdinal(segments[0]) : L"";
      } else if (HasSupportedImageExtension(leaf_lower)) {
        info.is_candidate_image = true;
        ++impl->image_candidate_count;
        if (impl->image_candidate_count > limits.max_image_resources) {
          return fail("too_many_images",
                      "Archive exceeds 64 image resource limit");
        }
      }

      impl->normalized_file_map[normalized_key] = i;
    }

    impl->entries.push_back(std::move(info));
  }

  if (!FinalizeArchiveIndex(impl.get(), file_paths, dir_ancestors,
                            skin_ini_count, skin_ini_prefix, err_code,
                            err_msg)) {
    return false;
  }

  *out_impl = std::move(impl);
  return true;
}

}  // namespace

bool OpenSsfArchive(const uint8_t* data,
                    size_t size,
                    const SkinImportLimits& limits,
                    SsfArchive* out,
                    std::string* err_code,
                    std::string* err_msg) {
  if (!out)
    return false;
  *out = SsfArchive();

  if (!data || size == 0 || size > limits.max_archive_bytes) {
    if (err_code)
      *err_code = "archive_size_invalid";
    if (err_msg)
      *err_msg = "Archive is empty or exceeds 32 MiB limit";
    return false;
  }

  std::unique_ptr<SsfArchive::Impl> impl;

  // Detect container strictly from file bytes (never filename or skin_version).
  if (size >= 8 && std::memcmp(data, "Skin", 4) == 0) {
    const uint32_t ver = ReadU32LE(data + 4);
    if (ver == 1u) {
      std::vector<uint8_t> inner(data + 8, data + size);
      if (!OpenSkinV1InnerTable(std::move(inner), SsfContainerKind::kSkinV1,
                                limits, &impl, err_code, err_msg)) {
        return false;
      }
    } else if (ver == 3u) {
      std::vector<uint8_t> inner;
      if (!DecryptAndInflateSkinV3(data + 8, size - 8, limits, &inner, err_code,
                                   err_msg)) {
        return false;
      }
      if (!OpenSkinV1InnerTable(std::move(inner), SsfContainerKind::kSkinV3,
                                limits, &impl, err_code, err_msg)) {
        return false;
      }
    } else {
      if (err_code)
        *err_code = "unsupported_skin_version";
      if (err_msg)
        *err_msg = "Unsupported Sogou Skin container version";
      return false;
    }
  } else {
    if (!OpenZipArchive(data, size, limits, &impl, err_code, err_msg)) {
      return false;
    }
  }

  out->impl_ = std::move(impl);
  return true;
}

}  // namespace weasel
