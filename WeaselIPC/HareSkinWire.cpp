// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "stdafx.h"
#include <HareSkinWire.h>
#include <WeaselStyleColor.h>

#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace weasel {
namespace {

bool WideToUtf8Strict(const std::wstring& input, std::string* out) {
  if (!out)
    return false;
  out->clear();
  if (input.empty())
    return true;
  if (input.size() > static_cast<size_t>((std::numeric_limits<int>::max)()))
    return false;
  const int needed = WideCharToMultiByte(
      CP_UTF8, WC_ERR_INVALID_CHARS, input.data(),
      static_cast<int>(input.size()), nullptr, 0, nullptr, nullptr);
  if (needed <= 0)
    return false;
  std::string utf8(static_cast<size_t>(needed), '\0');
  const int written = WideCharToMultiByte(
      CP_UTF8, WC_ERR_INVALID_CHARS, input.data(),
      static_cast<int>(input.size()), &utf8[0], needed, nullptr, nullptr);
  if (written != needed)
    return false;
  *out = std::move(utf8);
  return true;
}

bool Utf8ToWideStrict(const std::string& input, std::wstring* out) {
  if (!out)
    return false;
  out->clear();
  if (input.empty())
    return true;
  if (input.size() > static_cast<size_t>((std::numeric_limits<int>::max)()))
    return false;
  const int needed = MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, input.data(),
      static_cast<int>(input.size()), nullptr, 0);
  if (needed <= 0)
    return false;
  std::wstring wide(static_cast<size_t>(needed), L'\0');
  const int written = MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, input.data(),
      static_cast<int>(input.size()), &wide[0], needed);
  if (written != needed)
    return false;
  *out = std::move(wide);
  return true;
}

bool IsUnreservedUriByte(unsigned char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
         (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
}

int HexDigitValue(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F')
    return 10 + (c - 'A');
  return -1;
}

void AppendPercentEncodedUtf8(const std::string& utf8, std::wstring* out) {
  static constexpr wchar_t kHex[] = L"0123456789ABCDEF";
  for (unsigned char c : utf8) {
    if (IsUnreservedUriByte(c)) {
      out->push_back(static_cast<wchar_t>(c));
    } else {
      out->push_back(L'%');
      out->push_back(kHex[(c >> 4) & 0x0F]);
      out->push_back(kHex[c & 0x0F]);
    }
  }
}

bool DecodePercentEncodedUtf8(const std::string& token, std::string* out) {
  if (!out)
    return false;
  out->clear();
  out->reserve(token.size());
  for (size_t i = 0; i < token.size(); ++i) {
    const char c = token[i];
    if (c == '%') {
      if (i + 2 >= token.size())
        return false;
      const int hi = HexDigitValue(token[i + 1]);
      const int lo = HexDigitValue(token[i + 2]);
      if (hi < 0 || lo < 0)
        return false;
      const unsigned char byte = static_cast<unsigned char>((hi << 4) | lo);
      if (byte == 0)
        return false;
      out->push_back(static_cast<char>(byte));
      i += 2;
    } else if (IsUnreservedUriByte(static_cast<unsigned char>(c))) {
      out->push_back(c);
    } else {
      return false;
    }
  }
  return true;
}

void AppendHex64(uint64_t value, std::wstring* out) {
  static constexpr wchar_t kHex[] = L"0123456789abcdef";
  if (value == 0) {
    out->push_back(L'0');
    return;
  }
  wchar_t buf[16];
  int len = 0;
  while (value != 0) {
    buf[len++] = kHex[value & 0x0F];
    value >>= 4;
  }
  for (int i = len - 1; i >= 0; --i)
    out->push_back(buf[i]);
}

void AppendHex32Fixed8(uint32_t value, std::wstring* out) {
  static constexpr wchar_t kHex[] = L"0123456789abcdef";
  for (int shift = 28; shift >= 0; shift -= 4) {
    out->push_back(kHex[(value >> shift) & 0x0F]);
  }
}

void AppendDecUint64(uint64_t value, std::wstring* out) {
  out->append(std::to_wstring(value));
}

void AppendDecInt(int value, std::wstring* out) {
  out->append(std::to_wstring(value));
}

bool ParseDecUint64(const std::string& token, uint64_t* out) {
  if (!out || token.empty() || token.size() > 20)
    return false;
  uint64_t value = 0;
  for (char c : token) {
    if (c < '0' || c > '9')
      return false;
    const uint64_t digit = static_cast<uint64_t>(c - '0');
    if (value > ((std::numeric_limits<uint64_t>::max)() - digit) / 10)
      return false;
    value = value * 10 + digit;
  }
  *out = value;
  return true;
}

bool ParseDecUint32(const std::string& token, uint32_t* out) {
  uint64_t value = 0;
  if (!ParseDecUint64(token, &value) ||
      value > (std::numeric_limits<uint32_t>::max)())
    return false;
  *out = static_cast<uint32_t>(value);
  return true;
}

bool ParseDecInt(const std::string& token, int* out) {
  if (!out || token.empty())
    return false;
  bool negative = false;
  size_t pos = 0;
  if (token[0] == '-') {
    negative = true;
    pos = 1;
  }
  if (pos >= token.size() || token.size() - pos > 11)
    return false;
  uint64_t mag = 0;
  for (size_t i = pos; i < token.size(); ++i) {
    const char c = token[i];
    if (c < '0' || c > '9')
      return false;
    const uint64_t digit = static_cast<uint64_t>(c - '0');
    if (mag > ((std::numeric_limits<uint64_t>::max)() - digit) / 10)
      return false;
    mag = mag * 10 + digit;
  }
  if (negative) {
    if (mag == 0)
      return false;
    const uint64_t min_mag =
        static_cast<uint64_t>((std::numeric_limits<int>::max)()) + 1ULL;
    if (mag > min_mag)
      return false;
    if (mag == min_mag) {
      *out = (std::numeric_limits<int>::min)();
    } else {
      *out = -static_cast<int>(mag);
    }
  } else {
    if (mag > static_cast<uint64_t>((std::numeric_limits<int>::max)()))
      return false;
    *out = static_cast<int>(mag);
  }
  return true;
}

bool ParseHexUint64(const std::string& token, uint64_t* out) {
  if (!out || token.empty() || token.size() > 16)
    return false;
  uint64_t value = 0;
  for (char c : token) {
    const int d = HexDigitValue(c);
    if (d < 0)
      return false;
    value = (value << 4) | static_cast<uint64_t>(d);
  }
  *out = value;
  return true;
}

bool ParseHexUint32(const std::string& token, uint32_t* out) {
  if (!out || token.empty() || token.size() > 8)
    return false;
  uint64_t value = 0;
  if (!ParseHexUint64(token, &value) ||
      value > (std::numeric_limits<uint32_t>::max)())
    return false;
  *out = static_cast<uint32_t>(value);
  return true;
}

bool SplitAsciiRecord(const std::wstring& record,
                      std::vector<std::string>* fields) {
  if (!fields || record.empty() || record.size() > kSkinWireMaxLength)
    return false;
  fields->clear();
  std::string current;
  for (wchar_t wc : record) {
    if (wc < 0x21 || wc > 0x7E)
      return false;
    const char c = static_cast<char>(wc);
    if (c == '|') {
      fields->push_back(std::move(current));
      current.clear();
    } else {
      current.push_back(c);
    }
  }
  fields->push_back(std::move(current));
  return true;
}

constexpr uint32_t kWireLayoutRowsBit = 1u << 21;
constexpr uint32_t kWireLayoutAllowedMask =
    kSkinLayoutAllMask | kWireLayoutRowsBit;

int Base64UrlValue(wchar_t c) {
  if (c >= L'A' && c <= L'Z')
    return static_cast<int>(c - L'A');
  if (c >= L'a' && c <= L'z')
    return 26 + static_cast<int>(c - L'a');
  if (c >= L'0' && c <= L'9')
    return 52 + static_cast<int>(c - L'0');
  if (c == L'-')
    return 62;
  if (c == L'_')
    return 63;
  return -1;
}

void EncodeBase64UrlWide(const std::vector<uint8_t>& bytes, std::wstring* out) {
  static constexpr wchar_t kAlphabet[] =
      L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  const size_t n = bytes.size();
  out->reserve(out->size() + (n * 4 + 2) / 3);
  size_t i = 0;
  while (i + 3 <= n) {
    const uint32_t v = (static_cast<uint32_t>(bytes[i]) << 16) |
                       (static_cast<uint32_t>(bytes[i + 1]) << 8) |
                       static_cast<uint32_t>(bytes[i + 2]);
    out->push_back(kAlphabet[(v >> 18) & 0x3F]);
    out->push_back(kAlphabet[(v >> 12) & 0x3F]);
    out->push_back(kAlphabet[(v >> 6) & 0x3F]);
    out->push_back(kAlphabet[v & 0x3F]);
    i += 3;
  }
  const size_t rem = n - i;
  if (rem == 1) {
    const uint32_t v = static_cast<uint32_t>(bytes[i]) << 16;
    out->push_back(kAlphabet[(v >> 18) & 0x3F]);
    out->push_back(kAlphabet[(v >> 12) & 0x3F]);
  } else if (rem == 2) {
    const uint32_t v = (static_cast<uint32_t>(bytes[i]) << 16) |
                       (static_cast<uint32_t>(bytes[i + 1]) << 8);
    out->push_back(kAlphabet[(v >> 18) & 0x3F]);
    out->push_back(kAlphabet[(v >> 12) & 0x3F]);
    out->push_back(kAlphabet[(v >> 6) & 0x3F]);
  }
}

bool DecodeBase64UrlWideStrict(const std::wstring& record,
                               size_t start_pos,
                               std::vector<uint8_t>* out) {
  if (!out || start_pos >= record.size())
    return false;
  out->clear();
  const size_t len = record.size() - start_pos;
  const size_t rem = len % 4;
  if (len == 0 || rem == 1)
    return false;
  const size_t out_len = (len / 4) * 3 + (rem == 2 ? 1 : (rem == 3 ? 2 : 0));
  if (out_len == 0 || out_len > kSkinWireV2MaxDecodedBytes)
    return false;
  out->reserve(out_len);

  size_t i = start_pos;
  const size_t full_end = start_pos + (len / 4) * 4;
  while (i < full_end) {
    const int a = Base64UrlValue(record[i]);
    const int b = Base64UrlValue(record[i + 1]);
    const int c = Base64UrlValue(record[i + 2]);
    const int d = Base64UrlValue(record[i + 3]);
    if (a < 0 || b < 0 || c < 0 || d < 0)
      return false;
    const uint32_t v = (static_cast<uint32_t>(a) << 18) |
                       (static_cast<uint32_t>(b) << 12) |
                       (static_cast<uint32_t>(c) << 6) |
                       static_cast<uint32_t>(d);
    out->push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out->push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out->push_back(static_cast<uint8_t>(v & 0xFF));
    i += 4;
  }
  if (rem == 2) {
    const int a = Base64UrlValue(record[i]);
    const int b = Base64UrlValue(record[i + 1]);
    if (a < 0 || b < 0 || (b & 0x0F) != 0)
      return false;
    out->push_back(static_cast<uint8_t>((a << 2) | (b >> 4)));
  } else if (rem == 3) {
    const int a = Base64UrlValue(record[i]);
    const int b = Base64UrlValue(record[i + 1]);
    const int c = Base64UrlValue(record[i + 2]);
    if (a < 0 || b < 0 || c < 0 || (c & 0x03) != 0)
      return false;
    out->push_back(static_cast<uint8_t>((a << 2) | (b >> 4)));
    out->push_back(static_cast<uint8_t>(((b & 0x0F) << 4) | (c >> 2)));
  }
  return out->size() == out_len;
}

class BinaryWriter {
 public:
  std::vector<uint8_t> buf;

  void WriteU8(uint8_t v) { buf.push_back(v); }
  void WriteU16(uint16_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
  }
  void WriteI16(int16_t v) { WriteU16(static_cast<uint16_t>(v)); }
  void WriteU32(uint32_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
  }
  void WriteU64(uint64_t v) {
    for (int i = 0; i < 8; ++i)
      buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
  }
  bool WriteUtf16(const std::wstring& s) {
    if (s.size() > 0xFFFFu)
      return false;
    WriteU16(static_cast<uint16_t>(s.size()));
    for (wchar_t wc : s) {
      WriteU16(static_cast<uint16_t>(wc));
    }
    return true;
  }
};

class BinaryReader {
 public:
  explicit BinaryReader(const std::vector<uint8_t>& data) : data_(data) {}

  bool AtEnd() const { return pos_ == data_.size(); }

  bool ReadU8(uint8_t* out) {
    if (pos_ + 1 > data_.size())
      return false;
    *out = data_[pos_++];
    return true;
  }
  bool ReadU16(uint16_t* out) {
    if (pos_ + 2 > data_.size())
      return false;
    *out = static_cast<uint16_t>(data_[pos_]) |
           (static_cast<uint16_t>(data_[pos_ + 1]) << 8);
    pos_ += 2;
    return true;
  }
  bool ReadI16(int16_t* out) {
    uint16_t raw = 0;
    if (!ReadU16(&raw))
      return false;
    *out = static_cast<int16_t>(raw);
    return true;
  }
  bool ReadU32(uint32_t* out) {
    if (pos_ + 4 > data_.size())
      return false;
    *out = static_cast<uint32_t>(data_[pos_]) |
           (static_cast<uint32_t>(data_[pos_ + 1]) << 8) |
           (static_cast<uint32_t>(data_[pos_ + 2]) << 16) |
           (static_cast<uint32_t>(data_[pos_ + 3]) << 24);
    pos_ += 4;
    return true;
  }
  bool ReadU64(uint64_t* out) {
    if (pos_ + 8 > data_.size())
      return false;
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i)
      v |= static_cast<uint64_t>(data_[pos_ + i]) << (i * 8);
    pos_ += 8;
    *out = v;
    return true;
  }
  bool ReadAscii(size_t len, std::string* out) {
    if (len > data_.size() - pos_)
      return false;
    out->assign(reinterpret_cast<const char*>(data_.data() + pos_), len);
    pos_ += len;
    return true;
  }
  bool ReadUtf16(size_t max_units, std::wstring* out) {
    uint16_t units = 0;
    if (!ReadU16(&units) || units == 0 || units > max_units)
      return false;
    const size_t byte_len = static_cast<size_t>(units) * 2;
    if (byte_len > data_.size() - pos_)
      return false;
    out->resize(units);
    for (uint16_t i = 0; i < units; ++i) {
      uint16_t u = 0;
      if (!ReadU16(&u))
        return false;
      (*out)[i] = static_cast<wchar_t>(u);
    }
    return true;
  }

 private:
  const std::vector<uint8_t>& data_;
  size_t pos_ = 0;
};

bool EncodeSkinWireRecordV1(const SkinStyle& skin, std::wstring* out) {
  std::wstring rec;
  rec.reserve(256);

  // Header: version|root|skin_id|variant|revision
  AppendDecUint64(skin.version, &rec);
  rec.push_back(L'|');
  AppendDecUint64(static_cast<uint64_t>(skin.root), &rec);
  rec.push_back(L'|');
  AppendPercentEncodedUtf8(skin.skin_id, &rec);
  rec.push_back(L'|');
  AppendDecUint64(static_cast<uint64_t>(skin.variant), &rec);
  rec.push_back(L'|');
  AppendHex64(skin.revision, &rec);

  // Background section
  rec.push_back(L'|');
  if (!skin.has_background) {
    rec.push_back(L'0');
  } else {
    std::string bg_name_utf8;
    if (!WideToUtf8Strict(skin.background.asset.filename, &bg_name_utf8))
      return false;
    rec.push_back(L'1');
    rec.push_back(L'|');
    AppendPercentEncodedUtf8(bg_name_utf8, &rec);
    rec.push_back(L'|');
    AppendDecUint64(skin.background.asset.width, &rec);
    rec.push_back(L'|');
    AppendDecUint64(skin.background.asset.height, &rec);
    rec.push_back(L'|');
    AppendDecUint64(skin.background.asset.file_size, &rec);
    rec.push_back(L'|');
    AppendHex64(skin.background.asset.revision, &rec);
    rec.push_back(L'|');
    AppendDecUint64(static_cast<uint64_t>(skin.background.mode), &rec);
    rec.push_back(L'|');
    AppendDecInt(skin.background.slice.left, &rec);
    rec.push_back(L'|');
    AppendDecInt(skin.background.slice.top, &rec);
    rec.push_back(L'|');
    AppendDecInt(skin.background.slice.right, &rec);
    rec.push_back(L'|');
    AppendDecInt(skin.background.slice.bottom, &rec);
    rec.push_back(L'|');
    AppendDecInt(skin.background.padding.left, &rec);
    rec.push_back(L'|');
    AppendDecInt(skin.background.padding.top, &rec);
    rec.push_back(L'|');
    AppendDecInt(skin.background.padding.right, &rec);
    rec.push_back(L'|');
    AppendDecInt(skin.background.padding.bottom, &rec);
  }

  // Sprite section (single sprite only in v1)
  rec.push_back(L'|');
  if (skin.sprites.empty()) {
    rec.push_back(L'0');
  } else {
    const SkinSprite& sp = skin.sprites[0];
    std::string sp_name_utf8;
    if (!WideToUtf8Strict(sp.asset.filename, &sp_name_utf8))
      return false;
    rec.push_back(L'1');
    rec.push_back(L'|');
    AppendPercentEncodedUtf8(sp_name_utf8, &rec);
    rec.push_back(L'|');
    AppendDecUint64(sp.asset.width, &rec);
    rec.push_back(L'|');
    AppendDecUint64(sp.asset.height, &rec);
    rec.push_back(L'|');
    AppendDecUint64(sp.asset.file_size, &rec);
    rec.push_back(L'|');
    AppendHex64(sp.asset.revision, &rec);
    rec.push_back(L'|');
    AppendDecUint64(static_cast<uint64_t>(sp.anchor), &rec);
    rec.push_back(L'|');
    AppendDecUint64(static_cast<uint64_t>(sp.pivot), &rec);
    rec.push_back(L'|');
    AppendDecInt(sp.offset_x, &rec);
    rec.push_back(L'|');
    AppendDecInt(sp.offset_y, &rec);
    rec.push_back(L'|');
    AppendDecInt(sp.scale_thousandths, &rec);
    rec.push_back(L'|');
    AppendDecUint64(static_cast<uint64_t>(sp.z_order), &rec);
  }

  // Color mask and present values in GetColorKeys() order
  rec.push_back(L'|');
  AppendHex64(skin.color_mask, &rec);
  for (size_t i = 0; i < kSkinColorCount; ++i) {
    if (skin.color_mask & (1u << i)) {
      rec.push_back(L'|');
      AppendHex32Fixed8(skin.colors[i], &rec);
    }
  }

  if (rec.size() > kSkinWireMaxLength)
    return false;
  *out = std::move(rec);
  return true;
}

bool WriteAssetV2(BinaryWriter& w, const SkinAssetRef& asset) {
  if (asset.width > 0xFFFFu || asset.height > 0xFFFFu ||
      asset.file_size > 0xFFFFFFFFULL)
    return false;
  if (!w.WriteUtf16(asset.filename))
    return false;
  w.WriteU16(static_cast<uint16_t>(asset.width));
  w.WriteU16(static_cast<uint16_t>(asset.height));
  w.WriteU32(static_cast<uint32_t>(asset.file_size));
  w.WriteU64(asset.revision);
  return true;
}

bool ReadAssetV2(BinaryReader& r,
                 SkinRootKind root,
                 const std::string& skin_id,
                 SkinAssetRef* out) {
  out->root = root;
  out->skin_id = skin_id;
  uint16_t width = 0;
  uint16_t height = 0;
  uint32_t file_size = 0;
  uint64_t revision = 0;
  if (!r.ReadUtf16(kSkinAssetFilenameMaxUnits, &out->filename) ||
      !r.ReadU16(&width) || !r.ReadU16(&height) || !r.ReadU32(&file_size) ||
      !r.ReadU64(&revision)) {
    return false;
  }
  out->width = width;
  out->height = height;
  out->file_size = file_size;
  out->revision = revision;
  return true;
}

bool WriteBackgroundV2(BinaryWriter& w, const SkinBackground& bg) {
  if (!WriteAssetV2(w, bg.asset))
    return false;
  w.WriteU8(static_cast<uint8_t>(bg.mode));
  w.WriteU8(static_cast<uint8_t>(bg.repeat_x));
  w.WriteU8(static_cast<uint8_t>(bg.repeat_y));
  w.WriteU16(static_cast<uint16_t>(bg.slice.left));
  w.WriteU16(static_cast<uint16_t>(bg.slice.top));
  w.WriteU16(static_cast<uint16_t>(bg.slice.right));
  w.WriteU16(static_cast<uint16_t>(bg.slice.bottom));
  w.WriteU16(static_cast<uint16_t>(bg.padding.left));
  w.WriteU16(static_cast<uint16_t>(bg.padding.top));
  w.WriteU16(static_cast<uint16_t>(bg.padding.right));
  w.WriteU16(static_cast<uint16_t>(bg.padding.bottom));
  return true;
}

bool ReadBackgroundV2(BinaryReader& r,
                      SkinRootKind root,
                      const std::string& skin_id,
                      SkinBackground* out) {
  if (!ReadAssetV2(r, root, skin_id, &out->asset))
    return false;
  uint8_t mode = 0;
  uint8_t rx = 0;
  uint8_t ry = 0;
  uint16_t sl = 0, st = 0, sr = 0, sb = 0;
  uint16_t pl = 0, pt = 0, pr = 0, pb = 0;
  if (!r.ReadU8(&mode) || mode > 1 || !r.ReadU8(&rx) || rx > 1 ||
      !r.ReadU8(&ry) || ry > 1 || !r.ReadU16(&sl) || !r.ReadU16(&st) ||
      !r.ReadU16(&sr) || !r.ReadU16(&sb) || !r.ReadU16(&pl) ||
      !r.ReadU16(&pt) || !r.ReadU16(&pr) || !r.ReadU16(&pb)) {
    return false;
  }
  out->mode = static_cast<SkinBgMode>(mode);
  out->repeat_x = static_cast<SkinBgRepeat>(rx);
  out->repeat_y = static_cast<SkinBgRepeat>(ry);
  out->slice = {sl, st, sr, sb};
  out->padding = {pl, pt, pr, pb};
  return true;
}

bool EncodeSkinWireRecordV2(const SkinStyle& skin, std::wstring* out) {
  BinaryWriter w;
  w.buf.reserve(256);

  // 1. Root, variant, revision, ASCII skin_id
  w.WriteU8(static_cast<uint8_t>(skin.root));
  w.WriteU8(static_cast<uint8_t>(skin.variant));
  w.WriteU64(skin.revision);
  if (skin.skin_id.empty() || skin.skin_id.size() > kSkinIdMaxLength)
    return false;
  w.WriteU8(static_cast<uint8_t>(skin.skin_id.size()));
  w.buf.insert(w.buf.end(), skin.skin_id.begin(), skin.skin_id.end());

  // 2. Background presence flags and illustration count
  uint8_t bg_flags = 0;
  if (skin.has_background)
    bg_flags |= 0x01u;
  if (skin.has_preedit_background)
    bg_flags |= 0x02u;
  w.WriteU8(bg_flags);
  if (skin.sprites.size() > kSkinMaxSprites)
    return false;
  w.WriteU8(static_cast<uint8_t>(skin.sprites.size()));

  // 3. Background records in main / preedit order
  if (skin.has_background && !WriteBackgroundV2(w, skin.background))
    return false;
  if (skin.has_preedit_background &&
      !WriteBackgroundV2(w, skin.preedit_background))
    return false;

  // 4. Illustration records in sequence order
  for (const auto& sp : skin.sprites) {
    if (!WriteAssetV2(w, sp.asset))
      return false;
    w.WriteU8(static_cast<uint8_t>(sp.anchor));
    w.WriteU8(static_cast<uint8_t>(sp.pivot));
    w.WriteI16(static_cast<int16_t>(sp.offset_x));
    w.WriteI16(static_cast<int16_t>(sp.offset_y));
    w.WriteU16(static_cast<uint16_t>(sp.scale_thousandths));
    w.WriteU8(static_cast<uint8_t>(sp.z_order));
  }

  // 5. Color mask + present ABGR values
  w.WriteU32(skin.color_mask);
  for (size_t i = 0; i < kSkinColorCount; ++i) {
    if (skin.color_mask & (1u << i))
      w.WriteU32(skin.colors[i]);
  }

  // 6. Layout presence mask + fields in SPEC §4.2 declaration order + rows
  const auto& l = skin.layout;
  const uint32_t wire_layout_mask =
      l.mask | (l.rows.present ? kWireLayoutRowsBit : 0u);
  w.WriteU32(wire_layout_mask);
  if (l.has(kSkinLayoutInlinePreedit))
    w.WriteU8(l.inline_preedit ? 1u : 0u);
  if (l.has(kSkinLayoutHorizontal))
    w.WriteU8(l.horizontal ? 1u : 0u);
  if (l.has(kSkinLayoutSpacing))
    w.WriteU16(static_cast<uint16_t>(l.spacing));
  if (l.has(kSkinLayoutCandidateSpacing))
    w.WriteU16(static_cast<uint16_t>(l.candidate_spacing));
  if (l.has(kSkinLayoutHiliteSpacing))
    w.WriteU16(static_cast<uint16_t>(l.hilite_spacing));
  if (l.has(kSkinLayoutMarginX))
    w.WriteU16(static_cast<uint16_t>(l.margin_x));
  if (l.has(kSkinLayoutMarginY))
    w.WriteU16(static_cast<uint16_t>(l.margin_y));
  if (l.has(kSkinLayoutHilitePaddingX))
    w.WriteU16(static_cast<uint16_t>(l.hilite_padding_x));
  if (l.has(kSkinLayoutHilitePaddingY))
    w.WriteU16(static_cast<uint16_t>(l.hilite_padding_y));
  if (l.has(kSkinLayoutMinWidth))
    w.WriteU16(static_cast<uint16_t>(l.min_width));
  if (l.has(kSkinLayoutMinHeight))
    w.WriteU16(static_cast<uint16_t>(l.min_height));
  if (l.has(kSkinLayoutBorder))
    w.WriteU16(static_cast<uint16_t>(l.border));
  if (l.has(kSkinLayoutRoundCorner))
    w.WriteU16(static_cast<uint16_t>(l.round_corner));
  if (l.has(kSkinLayoutRoundCornerEx))
    w.WriteU16(static_cast<uint16_t>(l.round_corner_ex));
  if (l.has(kSkinLayoutShadowRadius))
    w.WriteU16(static_cast<uint16_t>(l.shadow_radius));
  if (l.has(kSkinLayoutFontFace) && !w.WriteUtf16(l.font_face))
    return false;
  if (l.has(kSkinLayoutFontPoint))
    w.WriteU16(static_cast<uint16_t>(l.font_point));
  if (l.has(kSkinLayoutLabelFormat) && !w.WriteUtf16(l.label_format))
    return false;
  if (l.has(kSkinLayoutSeparatorColor))
    w.WriteU32(l.separator_color);
  if (l.has(kSkinLayoutSeparatorLeft))
    w.WriteU16(static_cast<uint16_t>(l.separator_left));
  if (l.has(kSkinLayoutSeparatorRight))
    w.WriteU16(static_cast<uint16_t>(l.separator_right));
  if (l.rows.present) {
    w.WriteU16(static_cast<uint16_t>(l.rows.preedit_margins.top));
    w.WriteU16(static_cast<uint16_t>(l.rows.preedit_margins.bottom));
    w.WriteU16(static_cast<uint16_t>(l.rows.preedit_margins.left));
    w.WriteU16(static_cast<uint16_t>(l.rows.preedit_margins.right));
    w.WriteU16(static_cast<uint16_t>(l.rows.candidate_margins.top));
    w.WriteU16(static_cast<uint16_t>(l.rows.candidate_margins.bottom));
    w.WriteU16(static_cast<uint16_t>(l.rows.candidate_margins.left));
    w.WriteU16(static_cast<uint16_t>(l.rows.candidate_margins.right));
    w.WriteU16(static_cast<uint16_t>(l.rows.font_size_px));
  }

  if (w.buf.size() > kSkinWireV2MaxDecodedBytes)
    return false;

  std::wstring rec = L"2|";
  EncodeBase64UrlWide(w.buf, &rec);
  if (rec.size() > kSkinWireMaxLength)
    return false;
  *out = std::move(rec);
  return true;
}

SkinWireDecodeStatus DecodeSkinWireRecordV2(const std::wstring& record,
                                            SkinStylePtr* out) {
  std::vector<uint8_t> bytes;
  if (!DecodeBase64UrlWideStrict(record, 2, &bytes))
    return SkinWireDecodeStatus::kInvalid;

  BinaryReader r(bytes);
  SkinStyle parsed;
  parsed.version = kSkinFormatVersion;

  uint8_t root_raw = 0;
  uint8_t variant_raw = 0;
  uint8_t id_len = 0;
  if (!r.ReadU8(&root_raw) || root_raw > 1 || !r.ReadU8(&variant_raw) ||
      variant_raw > 1 || !r.ReadU64(&parsed.revision) || !r.ReadU8(&id_len) ||
      id_len == 0 || id_len > kSkinIdMaxLength ||
      !r.ReadAscii(id_len, &parsed.skin_id) ||
      !IsValidSkinId(parsed.skin_id)) {
    return SkinWireDecodeStatus::kInvalid;
  }
  parsed.root = static_cast<SkinRootKind>(root_raw);
  parsed.variant = static_cast<SkinVariant>(variant_raw);

  uint8_t bg_flags = 0;
  uint8_t sprite_count = 0;
  if (!r.ReadU8(&bg_flags) || (bg_flags & ~0x03u) != 0 ||
      !r.ReadU8(&sprite_count) || sprite_count > kSkinMaxSprites) {
    return SkinWireDecodeStatus::kInvalid;
  }
  parsed.has_background = (bg_flags & 0x01u) != 0;
  parsed.has_preedit_background = (bg_flags & 0x02u) != 0;

  if (parsed.has_background &&
      !ReadBackgroundV2(r, parsed.root, parsed.skin_id, &parsed.background)) {
    return SkinWireDecodeStatus::kInvalid;
  }
  if (parsed.has_preedit_background &&
      !ReadBackgroundV2(r, parsed.root, parsed.skin_id,
                        &parsed.preedit_background)) {
    return SkinWireDecodeStatus::kInvalid;
  }

  parsed.sprites.reserve(sprite_count);
  for (uint8_t i = 0; i < sprite_count; ++i) {
    SkinSprite sp;
    if (!ReadAssetV2(r, parsed.root, parsed.skin_id, &sp.asset))
      return SkinWireDecodeStatus::kInvalid;
    uint8_t anchor_raw = 0;
    uint8_t pivot_raw = 0;
    int16_t ox = 0;
    int16_t oy = 0;
    uint16_t scale_t = 0;
    uint8_t z_raw = 0;
    if (!r.ReadU8(&anchor_raw) || anchor_raw > 8 || !r.ReadU8(&pivot_raw) ||
        pivot_raw > 8 || !r.ReadI16(&ox) || !r.ReadI16(&oy) ||
        !r.ReadU16(&scale_t) || !r.ReadU8(&z_raw) || z_raw > 1) {
      return SkinWireDecodeStatus::kInvalid;
    }
    sp.anchor = static_cast<SkinAnchor>(anchor_raw);
    sp.pivot = static_cast<SkinAnchor>(pivot_raw);
    sp.offset_x = ox;
    sp.offset_y = oy;
    sp.scale_thousandths = scale_t;
    sp.z_order = static_cast<SkinSpriteZOrder>(z_raw);
    parsed.sprites.push_back(std::move(sp));
  }

  if (!r.ReadU32(&parsed.color_mask) ||
      (parsed.color_mask & ~kSkinColorAllMask) != 0) {
    return SkinWireDecodeStatus::kInvalid;
  }
  for (size_t i = 0; i < kSkinColorCount; ++i) {
    if (parsed.color_mask & (1u << i)) {
      if (!r.ReadU32(&parsed.colors[i]))
        return SkinWireDecodeStatus::kInvalid;
    }
  }

  uint32_t wire_layout_mask = 0;
  if (!r.ReadU32(&wire_layout_mask) ||
      (wire_layout_mask & ~kWireLayoutAllowedMask) != 0) {
    return SkinWireDecodeStatus::kInvalid;
  }
  auto& l = parsed.layout;
  l.mask = wire_layout_mask & kSkinLayoutAllMask;

  auto read_bool_field = [&](uint32_t bit, bool* field) -> bool {
    if (!l.has(bit))
      return true;
    uint8_t v = 0;
    if (!r.ReadU8(&v) || v > 1)
      return false;
    *field = (v == 1);
    return true;
  };
  auto read_u16_field = [&](uint32_t bit, int* field) -> bool {
    if (!l.has(bit))
      return true;
    uint16_t v = 0;
    if (!r.ReadU16(&v))
      return false;
    *field = v;
    return true;
  };

  if (!read_bool_field(kSkinLayoutInlinePreedit, &l.inline_preedit) ||
      !read_bool_field(kSkinLayoutHorizontal, &l.horizontal) ||
      !read_u16_field(kSkinLayoutSpacing, &l.spacing) ||
      !read_u16_field(kSkinLayoutCandidateSpacing, &l.candidate_spacing) ||
      !read_u16_field(kSkinLayoutHiliteSpacing, &l.hilite_spacing) ||
      !read_u16_field(kSkinLayoutMarginX, &l.margin_x) ||
      !read_u16_field(kSkinLayoutMarginY, &l.margin_y) ||
      !read_u16_field(kSkinLayoutHilitePaddingX, &l.hilite_padding_x) ||
      !read_u16_field(kSkinLayoutHilitePaddingY, &l.hilite_padding_y) ||
      !read_u16_field(kSkinLayoutMinWidth, &l.min_width) ||
      !read_u16_field(kSkinLayoutMinHeight, &l.min_height) ||
      !read_u16_field(kSkinLayoutBorder, &l.border) ||
      !read_u16_field(kSkinLayoutRoundCorner, &l.round_corner) ||
      !read_u16_field(kSkinLayoutRoundCornerEx, &l.round_corner_ex) ||
      !read_u16_field(kSkinLayoutShadowRadius, &l.shadow_radius)) {
    return SkinWireDecodeStatus::kInvalid;
  }
  if (l.has(kSkinLayoutFontFace) &&
      !r.ReadUtf16(kSkinLayoutFontFaceMaxUnits, &l.font_face)) {
    return SkinWireDecodeStatus::kInvalid;
  }
  if (!read_u16_field(kSkinLayoutFontPoint, &l.font_point)) {
    return SkinWireDecodeStatus::kInvalid;
  }
  if (l.has(kSkinLayoutLabelFormat) &&
      !r.ReadUtf16(kSkinLayoutLabelFormatMaxUnits, &l.label_format)) {
    return SkinWireDecodeStatus::kInvalid;
  }
  if (l.has(kSkinLayoutSeparatorColor) && !r.ReadU32(&l.separator_color)) {
    return SkinWireDecodeStatus::kInvalid;
  }
  if (!read_u16_field(kSkinLayoutSeparatorLeft, &l.separator_left) ||
      !read_u16_field(kSkinLayoutSeparatorRight, &l.separator_right)) {
    return SkinWireDecodeStatus::kInvalid;
  }

  if (wire_layout_mask & kWireLayoutRowsBit) {
    uint16_t pt = 0, pb = 0, pl = 0, pr = 0;
    uint16_t ct = 0, cb = 0, cl = 0, cr = 0;
    uint16_t fpx = 0;
    if (!r.ReadU16(&pt) || !r.ReadU16(&pb) || !r.ReadU16(&pl) ||
        !r.ReadU16(&pr) || !r.ReadU16(&ct) || !r.ReadU16(&cb) ||
        !r.ReadU16(&cl) || !r.ReadU16(&cr) || !r.ReadU16(&fpx)) {
      return SkinWireDecodeStatus::kInvalid;
    }
    l.rows.present = true;
    l.rows.preedit_margins = {pl, pt, pr, pb};
    l.rows.candidate_margins = {cl, ct, cr, cb};
    l.rows.font_size_px = fpx;
  }

  if (!r.AtEnd())
    return SkinWireDecodeStatus::kInvalid;
  if (!IsValidSkinStyle(parsed))
    return SkinWireDecodeStatus::kInvalid;

  if (out)
    *out = std::make_shared<const SkinStyle>(std::move(parsed));
  return SkinWireDecodeStatus::kSkin;
}

}  // namespace

bool EncodeSkinWireRecord(const SkinStylePtr& skin, std::wstring* out) {
  if (!out)
    return false;
  out->clear();
  if (!skin) {
    *out = L"0";
    return true;
  }
  if (!IsValidSkinStyle(*skin))
    return false;

  if (!skin->has_extended_fields()) {
    if (EncodeSkinWireRecordV1(*skin, out))
      return true;
  }
  return EncodeSkinWireRecordV2(*skin, out);
}

bool CanEncodeSkinWireRecord(const SkinStylePtr& skin) {
  if (!skin)
    return false;
  std::wstring encoded;
  return EncodeSkinWireRecord(skin, &encoded);
}

SkinWireDecodeStatus DecodeSkinWireRecord(const std::wstring& record,
                                          SkinStylePtr* out) {
  if (out)
    out->reset();

  if (record.empty() || record.size() > kSkinWireMaxLength)
    return SkinWireDecodeStatus::kInvalid;

  if (record == L"0")
    return SkinWireDecodeStatus::kCleared;

  if (record.size() >= 2 && record[0] == L'2' && record[1] == L'|') {
    return DecodeSkinWireRecordV2(record, out);
  }

  std::vector<std::string> fields;
  if (!SplitAsciiRecord(record, &fields))
    return SkinWireDecodeStatus::kInvalid;

  size_t idx = 0;
  auto next = [&](const std::string** token) -> bool {
    if (idx >= fields.size())
      return false;
    *token = &fields[idx++];
    return true;
  };

  const std::string* tok = nullptr;
  uint32_t version = 0;
  if (!next(&tok) || !ParseDecUint32(*tok, &version) ||
      version != kSkinFormatVersion)
    return SkinWireDecodeStatus::kInvalid;

  SkinStyle parsed;
  parsed.version = version;

  uint32_t root_raw = 0;
  if (!next(&tok) || !ParseDecUint32(*tok, &root_raw) || root_raw > 1)
    return SkinWireDecodeStatus::kInvalid;
  parsed.root = static_cast<SkinRootKind>(root_raw);

  if (!next(&tok) || !DecodePercentEncodedUtf8(*tok, &parsed.skin_id) ||
      !IsValidSkinId(parsed.skin_id))
    return SkinWireDecodeStatus::kInvalid;

  uint32_t variant_raw = 0;
  if (!next(&tok) || !ParseDecUint32(*tok, &variant_raw) || variant_raw > 1)
    return SkinWireDecodeStatus::kInvalid;
  parsed.variant = static_cast<SkinVariant>(variant_raw);

  if (!next(&tok) || !ParseHexUint64(*tok, &parsed.revision))
    return SkinWireDecodeStatus::kInvalid;

  // Background
  uint32_t has_bg = 0;
  if (!next(&tok) || !ParseDecUint32(*tok, &has_bg) || has_bg > 1)
    return SkinWireDecodeStatus::kInvalid;
  parsed.has_background = (has_bg == 1);
  if (parsed.has_background) {
    parsed.background.asset.root = parsed.root;
    parsed.background.asset.skin_id = parsed.skin_id;
    std::string fname_utf8;
    if (!next(&tok) || !DecodePercentEncodedUtf8(*tok, &fname_utf8) ||
        !Utf8ToWideStrict(fname_utf8, &parsed.background.asset.filename))
      return SkinWireDecodeStatus::kInvalid;
    uint32_t mode_raw = 0;
    if (!next(&tok) || !ParseDecUint32(*tok, &parsed.background.asset.width) ||
        !next(&tok) || !ParseDecUint32(*tok, &parsed.background.asset.height) ||
        !next(&tok) ||
        !ParseDecUint64(*tok, &parsed.background.asset.file_size) ||
        !next(&tok) ||
        !ParseHexUint64(*tok, &parsed.background.asset.revision) ||
        !next(&tok) || !ParseDecUint32(*tok, &mode_raw) || mode_raw > 1 ||
        !next(&tok) || !ParseDecInt(*tok, &parsed.background.slice.left) ||
        !next(&tok) || !ParseDecInt(*tok, &parsed.background.slice.top) ||
        !next(&tok) || !ParseDecInt(*tok, &parsed.background.slice.right) ||
        !next(&tok) || !ParseDecInt(*tok, &parsed.background.slice.bottom) ||
        !next(&tok) || !ParseDecInt(*tok, &parsed.background.padding.left) ||
        !next(&tok) || !ParseDecInt(*tok, &parsed.background.padding.top) ||
        !next(&tok) || !ParseDecInt(*tok, &parsed.background.padding.right) ||
        !next(&tok) || !ParseDecInt(*tok, &parsed.background.padding.bottom))
      return SkinWireDecodeStatus::kInvalid;
    parsed.background.mode = static_cast<SkinBgMode>(mode_raw);
  }

  // Sprite
  uint32_t has_sp = 0;
  if (!next(&tok) || !ParseDecUint32(*tok, &has_sp) || has_sp > 1)
    return SkinWireDecodeStatus::kInvalid;
  if (has_sp == 1) {
    SkinSprite sp;
    sp.asset.root = parsed.root;
    sp.asset.skin_id = parsed.skin_id;
    std::string fname_utf8;
    if (!next(&tok) || !DecodePercentEncodedUtf8(*tok, &fname_utf8) ||
        !Utf8ToWideStrict(fname_utf8, &sp.asset.filename))
      return SkinWireDecodeStatus::kInvalid;
    uint32_t anchor_raw = 0;
    uint32_t pivot_raw = 0;
    uint32_t zorder_raw = 0;
    if (!next(&tok) || !ParseDecUint32(*tok, &sp.asset.width) || !next(&tok) ||
        !ParseDecUint32(*tok, &sp.asset.height) || !next(&tok) ||
        !ParseDecUint64(*tok, &sp.asset.file_size) || !next(&tok) ||
        !ParseHexUint64(*tok, &sp.asset.revision) || !next(&tok) ||
        !ParseDecUint32(*tok, &anchor_raw) || anchor_raw > 8 || !next(&tok) ||
        !ParseDecUint32(*tok, &pivot_raw) || pivot_raw > 8 || !next(&tok) ||
        !ParseDecInt(*tok, &sp.offset_x) || !next(&tok) ||
        !ParseDecInt(*tok, &sp.offset_y) || !next(&tok) ||
        !ParseDecInt(*tok, &sp.scale_thousandths) || !next(&tok) ||
        !ParseDecUint32(*tok, &zorder_raw) || zorder_raw > 1)
      return SkinWireDecodeStatus::kInvalid;
    sp.anchor = static_cast<SkinAnchor>(anchor_raw);
    sp.pivot = static_cast<SkinAnchor>(pivot_raw);
    sp.z_order = static_cast<SkinSpriteZOrder>(zorder_raw);
    parsed.sprites.push_back(std::move(sp));
  }

  // Colors
  if (!next(&tok) || !ParseHexUint32(*tok, &parsed.color_mask) ||
      (parsed.color_mask & ~kSkinColorAllMask) != 0)
    return SkinWireDecodeStatus::kInvalid;
  for (size_t i = 0; i < kSkinColorCount; ++i) {
    if (parsed.color_mask & (1u << i)) {
      if (!next(&tok) || !ParseHexUint32(*tok, &parsed.colors[i]))
        return SkinWireDecodeStatus::kInvalid;
    }
  }

  if (idx != fields.size())
    return SkinWireDecodeStatus::kInvalid;
  if (!IsValidSkinStyle(parsed))
    return SkinWireDecodeStatus::kInvalid;

  if (out)
    *out = std::make_shared<const SkinStyle>(std::move(parsed));
  return SkinWireDecodeStatus::kSkin;
}

size_t ComputeResponseLengthWchars(const std::vector<const char*>& actions,
                                   const std::wstring& body,
                                   const char* extra_action,
                                   size_t extra_body_wchars) {
  // Header is "action=<list>\n" (or "action=noop\n" when empty), and response
  // ends with ".\n" (2 wchars).
  size_t action_chars = 0;
  size_t count = 0;
  for (const char* a : actions) {
    if (count > 0)
      action_chars += 1;
    action_chars += std::strlen(a);
    ++count;
  }
  if (extra_action) {
    if (count > 0)
      action_chars += 1;
    action_chars += std::strlen(extra_action);
    ++count;
  }
  const size_t header_wchars =
      (count == 0) ? 12 : (7 + action_chars + 1);  // "action=" + list + "\n"
  constexpr size_t kTerminatorWchars = 2;          // ".\n"
  return header_wchars + body.size() + extra_body_wchars + kTerminatorWchars;
}

SkinResponseAppendResult TryAppendSkinResponseAction(
    std::vector<const char*>& actions,
    std::wstring& body,
    const SkinStylePtr& skin,
    size_t max_response_wchars) {
  if (skin) {
    std::wstring encoded;
    if (EncodeSkinWireRecord(skin, &encoded)) {
      // "skin=" (5) + encoded + "\n" (1)
      const size_t line_len = 5 + encoded.size() + 1;
      const size_t total =
          ComputeResponseLengthWchars(actions, body, "skin", line_len);
      if (total <= max_response_wchars) {
        actions.push_back("skin");
        body.append(L"skin=").append(encoded).append(L"\n");
        return SkinResponseAppendResult::kAppendedSkin;
      }
    }
  }

  // Either skin is null or the encoded skin record would overflow the pipe
  // response capacity: emit explicit clear "skin=0\n" if it fits without
  // truncating candidates/commit text.
  constexpr size_t kClearLineLen = 7;  // "skin=0\n"
  if (ComputeResponseLengthWchars(actions, body, "skin", kClearLineLen) <=
      max_response_wchars) {
    actions.push_back("skin");
    body.append(L"skin=0\n");
    return SkinResponseAppendResult::kAppendedClear;
  }

  return SkinResponseAppendResult::kOmittedNoSpace;
}

SkinSyncPlan AppendConfigAndStyleResponseActions(
    std::vector<const char*>& actions,
    std::wstring& body,
    const UIStyle& style,
    const std::wstring& serialized_style,
    bool syncing_style,
    bool last_synced_skin_active,
    size_t max_response_wchars) {
  SkinSyncPlan plan;

  if (!syncing_style) {
    const SkinStyle* effective_skin =
        (last_synced_skin_active && CanEncodeSkinWireRecord(style.skin))
            ? style.skin.get()
            : nullptr;
    plan.effective_inline_preedit =
        ComputeEffectiveSkinInlinePreedit(style, effective_skin);
    plan.skin_transmitted = (effective_skin != nullptr);
    plan.skin_overflowed = (style.skin != nullptr && effective_skin == nullptr);
    actions.push_back("config");
    body.append(L"config.inline_preedit=")
        .append(plan.effective_inline_preedit ? L"1" : L"0")
        .append(L"\n");
    return plan;
  }

  // Reserve the fixed-width config.inline_preedit=<digit>\n slot first so
  // TryAppendSkinResponseAction measures the exact final response size, then
  // patch the single digit ('0' or '1') to match whether the skin fit.
  actions.push_back("config");
  const size_t config_digit_pos = body.size() + 22;  // len("config.inline_preedit=")
  body.append(L"config.inline_preedit=0\n");

  actions.push_back("style");
  body.append(L"style=").append(serialized_style).append(L"\n");

  plan.append_result =
      TryAppendSkinResponseAction(actions, body, style.skin, max_response_wchars);
  plan.skin_transmitted =
      (style.skin != nullptr &&
       plan.append_result == SkinResponseAppendResult::kAppendedSkin);
  plan.skin_overflowed = (style.skin != nullptr && !plan.skin_transmitted);
  plan.effective_inline_preedit = ComputeEffectiveSkinInlinePreedit(
      style, plan.skin_transmitted ? style.skin.get() : nullptr);
  body[config_digit_pos] = plan.effective_inline_preedit ? L'1' : L'0';
  return plan;
}

}  // namespace weasel
