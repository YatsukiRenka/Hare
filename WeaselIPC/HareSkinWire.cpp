// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "stdafx.h"
#include <HareSkinWire.h>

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

  std::wstring rec;
  rec.reserve(256);

  // Header: version|root|skin_id|variant|revision
  AppendDecUint64(skin->version, &rec);
  rec.push_back(L'|');
  AppendDecUint64(static_cast<uint64_t>(skin->root), &rec);
  rec.push_back(L'|');
  AppendPercentEncodedUtf8(skin->skin_id, &rec);
  rec.push_back(L'|');
  AppendDecUint64(static_cast<uint64_t>(skin->variant), &rec);
  rec.push_back(L'|');
  AppendHex64(skin->revision, &rec);

  // Background section
  rec.push_back(L'|');
  if (!skin->has_background) {
    rec.push_back(L'0');
  } else {
    std::string bg_name_utf8;
    if (!WideToUtf8Strict(skin->background.asset.filename, &bg_name_utf8))
      return false;
    rec.push_back(L'1');
    rec.push_back(L'|');
    AppendPercentEncodedUtf8(bg_name_utf8, &rec);
    rec.push_back(L'|');
    AppendDecUint64(skin->background.asset.width, &rec);
    rec.push_back(L'|');
    AppendDecUint64(skin->background.asset.height, &rec);
    rec.push_back(L'|');
    AppendDecUint64(skin->background.asset.file_size, &rec);
    rec.push_back(L'|');
    AppendHex64(skin->background.asset.revision, &rec);
    rec.push_back(L'|');
    AppendDecUint64(static_cast<uint64_t>(skin->background.mode), &rec);
    rec.push_back(L'|');
    AppendDecInt(skin->background.slice.left, &rec);
    rec.push_back(L'|');
    AppendDecInt(skin->background.slice.top, &rec);
    rec.push_back(L'|');
    AppendDecInt(skin->background.slice.right, &rec);
    rec.push_back(L'|');
    AppendDecInt(skin->background.slice.bottom, &rec);
    rec.push_back(L'|');
    AppendDecInt(skin->background.padding.left, &rec);
    rec.push_back(L'|');
    AppendDecInt(skin->background.padding.top, &rec);
    rec.push_back(L'|');
    AppendDecInt(skin->background.padding.right, &rec);
    rec.push_back(L'|');
    AppendDecInt(skin->background.padding.bottom, &rec);
  }

  // Sprite section
  rec.push_back(L'|');
  if (!skin->has_sprite) {
    rec.push_back(L'0');
  } else {
    std::string sp_name_utf8;
    if (!WideToUtf8Strict(skin->sprite.asset.filename, &sp_name_utf8))
      return false;
    rec.push_back(L'1');
    rec.push_back(L'|');
    AppendPercentEncodedUtf8(sp_name_utf8, &rec);
    rec.push_back(L'|');
    AppendDecUint64(skin->sprite.asset.width, &rec);
    rec.push_back(L'|');
    AppendDecUint64(skin->sprite.asset.height, &rec);
    rec.push_back(L'|');
    AppendDecUint64(skin->sprite.asset.file_size, &rec);
    rec.push_back(L'|');
    AppendHex64(skin->sprite.asset.revision, &rec);
    rec.push_back(L'|');
    AppendDecUint64(static_cast<uint64_t>(skin->sprite.anchor), &rec);
    rec.push_back(L'|');
    AppendDecUint64(static_cast<uint64_t>(skin->sprite.pivot), &rec);
    rec.push_back(L'|');
    AppendDecInt(skin->sprite.offset_x, &rec);
    rec.push_back(L'|');
    AppendDecInt(skin->sprite.offset_y, &rec);
    rec.push_back(L'|');
    AppendDecInt(skin->sprite.scale_thousandths, &rec);
    rec.push_back(L'|');
    AppendDecUint64(static_cast<uint64_t>(skin->sprite.z_order), &rec);
  }

  // Color mask and present values in GetColorKeys() order
  rec.push_back(L'|');
  AppendHex64(skin->color_mask, &rec);
  for (size_t i = 0; i < kSkinColorCount; ++i) {
    if (skin->color_mask & (1u << i)) {
      rec.push_back(L'|');
      AppendHex32Fixed8(skin->colors[i], &rec);
    }
  }

  if (rec.size() > kSkinWireMaxLength)
    return false;
  *out = std::move(rec);
  return true;
}

SkinWireDecodeStatus DecodeSkinWireRecord(const std::wstring& record,
                                          SkinStylePtr* out) {
  if (out)
    out->reset();

  std::vector<std::string> fields;
  if (!SplitAsciiRecord(record, &fields))
    return SkinWireDecodeStatus::kInvalid;

  if (fields.size() == 1 && fields[0] == "0")
    return SkinWireDecodeStatus::kCleared;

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
  parsed.has_sprite = (has_sp == 1);
  if (parsed.has_sprite) {
    parsed.sprite.asset.root = parsed.root;
    parsed.sprite.asset.skin_id = parsed.skin_id;
    std::string fname_utf8;
    if (!next(&tok) || !DecodePercentEncodedUtf8(*tok, &fname_utf8) ||
        !Utf8ToWideStrict(fname_utf8, &parsed.sprite.asset.filename))
      return SkinWireDecodeStatus::kInvalid;
    uint32_t anchor_raw = 0;
    uint32_t pivot_raw = 0;
    uint32_t zorder_raw = 0;
    if (!next(&tok) || !ParseDecUint32(*tok, &parsed.sprite.asset.width) ||
        !next(&tok) || !ParseDecUint32(*tok, &parsed.sprite.asset.height) ||
        !next(&tok) || !ParseDecUint64(*tok, &parsed.sprite.asset.file_size) ||
        !next(&tok) || !ParseHexUint64(*tok, &parsed.sprite.asset.revision) ||
        !next(&tok) || !ParseDecUint32(*tok, &anchor_raw) || anchor_raw > 8 ||
        !next(&tok) || !ParseDecUint32(*tok, &pivot_raw) || pivot_raw > 8 ||
        !next(&tok) || !ParseDecInt(*tok, &parsed.sprite.offset_x) ||
        !next(&tok) || !ParseDecInt(*tok, &parsed.sprite.offset_y) ||
        !next(&tok) || !ParseDecInt(*tok, &parsed.sprite.scale_thousandths) ||
        !next(&tok) || !ParseDecUint32(*tok, &zorder_raw) || zorder_raw > 1)
      return SkinWireDecodeStatus::kInvalid;
    parsed.sprite.anchor = static_cast<SkinAnchor>(anchor_raw);
    parsed.sprite.pivot = static_cast<SkinAnchor>(pivot_raw);
    parsed.sprite.z_order = static_cast<SkinSpriteZOrder>(zorder_raw);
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

}  // namespace weasel
