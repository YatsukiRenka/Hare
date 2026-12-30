// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SsfSkinConfig.h"

#include <WeaselStyleColor.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace weasel {
namespace {

std::wstring TrimWhitespace(const std::wstring& s) {
  size_t a = 0;
  size_t b = s.size();
  while (a < b && (s[a] == L' ' || s[a] == L'\t'))
    ++a;
  while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t'))
    --b;
  return s.substr(a, b - a);
}

std::string ToLowerAscii(const std::wstring& s, bool* all_ascii = nullptr) {
  if (all_ascii)
    *all_ascii = true;
  std::string out;
  out.reserve(s.size());
  for (wchar_t c : s) {
    if (c > 0x7F) {
      if (all_ascii)
        *all_ascii = false;
      out.push_back('?');
      continue;
    }
    if (c >= L'A' && c <= L'Z')
      out.push_back(static_cast<char>(c - L'A' + L'a'));
    else
      out.push_back(static_cast<char>(c));
  }
  return out;
}

std::string WideToUtf8LossyForDiag(const std::wstring& w) {
  if (w.empty())
    return std::string();
  const int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(),
                                         static_cast<int>(w.size()), nullptr, 0,
                                         nullptr, nullptr);
  if (needed <= 0)
    return "<non-utf8>";
  std::string out(static_cast<size_t>(needed), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                      &out[0], needed, nullptr, nullptr);
  return out;
}

bool ValidateUtf16SequenceNoNul(const std::wstring& s) {
  for (size_t i = 0; i < s.size(); ++i) {
    const wchar_t c = s[i];
    if (c == 0)
      return false;
    if (c >= 0xD800 && c <= 0xDBFF) {
      if (i + 1 >= s.size())
        return false;
      const wchar_t low = s[i + 1];
      if (low < 0xDC00 || low > 0xDFFF)
        return false;
      ++i;
    } else if (c >= 0xDC00 && c <= 0xDFFF) {
      return false;
    }
  }
  return true;
}

bool DecodeUtf16LeBuffer(const uint8_t* data,
                         size_t size,
                         size_t start_offset,
                         std::wstring* out) {
  if (!data || !out || start_offset >= size)
    return false;
  const size_t rem = size - start_offset;
  if ((rem % 2) != 0)
    return false;
  out->clear();
  out->reserve(rem / 2);
  for (size_t i = start_offset; i < size; i += 2) {
    const uint16_t u = static_cast<uint16_t>(data[i]) |
                       (static_cast<uint16_t>(data[i + 1]) << 8);
    if (u == 0)
      return false;
    if (u >= 0xD800 && u <= 0xDBFF) {
      if (i + 3 >= size)
        return false;
      const uint16_t low = static_cast<uint16_t>(data[i + 2]) |
                           (static_cast<uint16_t>(data[i + 3]) << 8);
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

bool DecodeMultiByteStrict(const uint8_t* data,
                           size_t size,
                           UINT code_page,
                           bool require_roundtrip,
                           std::wstring* out) {
  if (!data || !out || size == 0 ||
      size > static_cast<size_t>((std::numeric_limits<int>::max)())) {
    return false;
  }
  // Reject embedded NUL bytes (also prevents BOM-less UTF-16BE from slipping
  // through single/multi-byte code pages).
  if (std::memchr(data, '\0', size) != nullptr)
    return false;

  const char* src = reinterpret_cast<const char*>(data);
  const int wlen = MultiByteToWideChar(code_page, MB_ERR_INVALID_CHARS, src,
                                       static_cast<int>(size), nullptr, 0);
  if (wlen <= 0)
    return false;
  std::wstring wide(static_cast<size_t>(wlen), L'\0');
  const int written = MultiByteToWideChar(code_page, MB_ERR_INVALID_CHARS, src,
                                          static_cast<int>(size), &wide[0], wlen);
  if (written != wlen)
    return false;
  if (!ValidateUtf16SequenceNoNul(wide))
    return false;

  if (require_roundtrip) {
    BOOL used_default = FALSE;
    const int blen = WideCharToMultiByte(
        code_page, WC_NO_BEST_FIT_CHARS, wide.data(),
        static_cast<int>(wide.size()), nullptr, 0, nullptr, &used_default);
    if (blen <= 0 || used_default || static_cast<size_t>(blen) != size)
      return false;
    std::string rt(static_cast<size_t>(blen), '\0');
    used_default = FALSE;
    const int bwritten = WideCharToMultiByte(
        code_page, WC_NO_BEST_FIT_CHARS, wide.data(),
        static_cast<int>(wide.size()), &rt[0], blen, nullptr, &used_default);
    if (bwritten != blen || used_default ||
        std::memcmp(rt.data(), data, size) != 0) {
      return false;
    }
  }

  *out = std::move(wide);
  return true;
}

bool LooksLikeBomlessUtf16LeIni(const std::wstring& text) {
  bool has_lbracket = false;
  bool has_rbracket = false;
  bool has_equals = false;
  size_t ascii_count = 0;
  for (wchar_t c : text) {
    // Reject obvious byte-swapped UTF-16BE ASCII characters such as 0x5B00 ('['),
    // 0x0A00 ('\n'), 0x0D00 ('\r'), 0x3D00 ('=').
    if ((c & 0x00FFu) == 0 && (c >> 8) >= 0x09 && (c >> 8) <= 0x7E)
      return false;
    if (c == L'[')
      has_lbracket = true;
    else if (c == L']')
      has_rbracket = true;
    else if (c == L'=')
      has_equals = true;
    if (c <= 0x7F)
      ++ascii_count;
  }
  return ascii_count > 0 && ((has_lbracket && has_rbracket) || has_equals);
}

bool DecodeSsfIniText(const uint8_t* data,
                      size_t size,
                      std::wstring* out_text,
                      SsfIniEncoding* out_enc,
                      SsfIniDiagnostic* diag) {
  if (!data || size == 0 || !out_text || !out_enc) {
    if (diag) {
      diag->error_code = "invalid_skin_ini_encoding";
      diag->message = "skin.ini is empty";
    }
    return false;
  }
  out_text->clear();
  *out_enc = SsfIniEncoding::kUnknown;

  // Reject explicit UTF-16BE BOM immediately.
  if (size >= 2 && data[0] == 0xFE && data[1] == 0xFF) {
    if (diag) {
      diag->error_code = "invalid_skin_ini_encoding";
      diag->message = "UTF-16BE skin.ini encoding is not supported";
    }
    return false;
  }

  // 1. Explicit UTF-16LE BOM commits parser to UTF-16LE.
  if (size >= 2 && data[0] == 0xFF && data[1] == 0xFE) {
    if (!DecodeUtf16LeBuffer(data, size, 2, out_text)) {
      if (diag) {
        diag->error_code = "invalid_skin_ini_encoding";
        diag->message = "skin.ini has UTF-16LE BOM but invalid UTF-16LE payload";
      }
      return false;
    }
    *out_enc = SsfIniEncoding::kUtf16LeBom;
    return true;
  }

  // 2. Explicit UTF-8 BOM commits parser to UTF-8.
  if (size >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF) {
    if (size == 3 || !DecodeMultiByteStrict(data + 3, size - 3, CP_UTF8, false,
                                            out_text)) {
      if (diag) {
        diag->error_code = "invalid_skin_ini_encoding";
        diag->message = "skin.ini has UTF-8 BOM but invalid UTF-8 payload";
      }
      return false;
    }
    *out_enc = SsfIniEncoding::kUtf8Bom;
    return true;
  }

  // 3. BOM-less UTF-16LE with valid paired bytes and recognizable INI syntax.
  if (size >= 4 && (size % 2) == 0) {
    std::wstring candidate;
    if (DecodeUtf16LeBuffer(data, size, 0, &candidate) &&
        LooksLikeBomlessUtf16LeIni(candidate)) {
      *out_text = std::move(candidate);
      *out_enc = SsfIniEncoding::kUtf16LeNoBom;
      return true;
    }
  }

  // 4. Strict UTF-8.
  if (DecodeMultiByteStrict(data, size, CP_UTF8, false, out_text)) {
    *out_enc = SsfIniEncoding::kUtf8;
    return true;
  }

  // 5. Strict Windows CP936/GBK with exact round-trip verification.
  if (DecodeMultiByteStrict(data, size, 936u, true, out_text)) {
    *out_enc = SsfIniEncoding::kCp936;
    return true;
  }

  if (diag) {
    diag->error_code = "invalid_skin_ini_encoding";
    diag->message =
        "skin.ini failed strict UTF-16LE, UTF-8, and CP936 decoding";
  }
  return false;
}

bool ParseStrictIntRange(const std::wstring& raw,
                         int min_val,
                         int max_val,
                         int* out) {
  if (!out)
    return false;
  const std::wstring s = TrimWhitespace(raw);
  if (s.empty())
    return false;
  size_t i = 0;
  bool neg = false;
  if (s[0] == L'-') {
    neg = true;
    i = 1;
  } else if (s[0] == L'+') {
    i = 1;
  }
  if (i >= s.size())
    return false;

  uint64_t acc = 0;
  const uint64_t max_abs =
      neg ? (static_cast<uint64_t>((std::numeric_limits<int>::max)()) + 1ULL)
          : static_cast<uint64_t>((std::numeric_limits<int>::max)());
  for (; i < s.size(); ++i) {
    const wchar_t c = s[i];
    if (c < L'0' || c > L'9')
      return false;
    const uint64_t d = static_cast<uint64_t>(c - L'0');
    if (acc > (max_abs - d) / 10ULL)
      return false;
    acc = acc * 10ULL + d;
  }
  int64_t val = neg ? -static_cast<int64_t>(acc) : static_cast<int64_t>(acc);
  if (val < static_cast<int64_t>(min_val) || val > static_cast<int64_t>(max_val))
    return false;
  *out = static_cast<int>(val);
  return true;
}

bool SplitExactCommaTokens(const std::wstring& raw,
                           size_t expected_count,
                           std::vector<std::wstring>* out_tokens) {
  if (!out_tokens || expected_count == 0)
    return false;
  out_tokens->clear();
  size_t start = 0;
  while (start <= raw.size()) {
    size_t comma = raw.find(L',', start);
    if (comma == std::wstring::npos) {
      out_tokens->push_back(TrimWhitespace(raw.substr(start)));
      break;
    }
    out_tokens->push_back(TrimWhitespace(raw.substr(start, comma - start)));
    start = comma + 1;
  }
  return out_tokens->size() == expected_count;
}

bool ParseSogouBgrColor(const std::wstring& raw, uint32_t* out_bgr24) {
  if (!out_bgr24)
    return false;
  const std::wstring s = TrimWhitespace(raw);
  if (s.empty())
    return false;

  uint32_t val = 0;
  if (s.size() >= 3 && s[0] == L'0' && (s[1] == L'x' || s[1] == L'X')) {
    const size_t digits = s.size() - 2;
    if (digits == 0 || digits > 6)
      return false;
    for (size_t i = 2; i < s.size(); ++i) {
      const wchar_t c = s[i];
      uint32_t d = 0;
      if (c >= L'0' && c <= L'9')
        d = static_cast<uint32_t>(c - L'0');
      else if (c >= L'a' && c <= L'f')
        d = static_cast<uint32_t>(c - L'a' + 10);
      else if (c >= L'A' && c <= L'F')
        d = static_cast<uint32_t>(c - L'A' + 10);
      else
        return false;
      val = (val << 4) | d;
    }
    *out_bgr24 = val & 0x00FFFFFFu;
    return true;
  }

  if (s.size() == 7 && s[0] == L'#') {
    for (size_t i = 1; i < 7; ++i) {
      const wchar_t c = s[i];
      uint32_t d = 0;
      if (c >= L'0' && c <= L'9')
        d = static_cast<uint32_t>(c - L'0');
      else if (c >= L'a' && c <= L'f')
        d = static_cast<uint32_t>(c - L'a' + 10);
      else if (c >= L'A' && c <= L'F')
        d = static_cast<uint32_t>(c - L'A' + 10);
      else
        return false;
      val = (val << 4) | d;
    }
    *out_bgr24 = val & 0x00FFFFFFu;
    return true;
  }

  // Plain non-negative decimal in [0, 0xFFFFFF].
  int dec = 0;
  if (!ParseStrictIntRange(s, 0, 0x00FFFFFF, &dec))
    return false;
  *out_bgr24 = static_cast<uint32_t>(dec) & 0x00FFFFFFu;
  return true;
}

bool ParseLayoutTuple(const std::wstring& raw,
                      uint32_t line,
                      SsfLayoutTuple* out) {
  std::vector<std::wstring> tok;
  if (!SplitExactCommaTokens(raw, 3, &tok))
    return false;
  int mode = 0;
  int leading = 0;
  int trailing = 0;
  if (!ParseStrictIntRange(tok[0], 0, 1, &mode) ||
      !ParseStrictIntRange(tok[1], 0, static_cast<int>(kSkinImageMaxDimension),
                           &leading) ||
      !ParseStrictIntRange(tok[2], 0, static_cast<int>(kSkinImageMaxDimension),
                           &trailing)) {
    return false;
  }
  out->present = true;
  out->mode = mode;
  out->leading = leading;
  out->trailing = trailing;
  out->line = line;
  return true;
}

bool ParseMarginTuple(const std::wstring& raw,
                      uint32_t line,
                      SsfMarginTuple* out) {
  std::vector<std::wstring> tok;
  if (!SplitExactCommaTokens(raw, 4, &tok))
    return false;
  int t = 0, b = 0, l = 0, r = 0;
  if (!ParseStrictIntRange(tok[0], kSkinLayoutRowMarginMin,
                           kSkinLayoutRowMarginMax, &t) ||
      !ParseStrictIntRange(tok[1], kSkinLayoutRowMarginMin,
                           kSkinLayoutRowMarginMax, &b) ||
      !ParseStrictIntRange(tok[2], kSkinLayoutRowMarginMin,
                           kSkinLayoutRowMarginMax, &l) ||
      !ParseStrictIntRange(tok[3], kSkinLayoutRowMarginMin,
                           kSkinLayoutRowMarginMax, &r)) {
    return false;
  }
  out->present = true;
  out->top = t;
  out->bottom = b;
  out->left = l;
  out->right = r;
  out->line = line;
  return true;
}

bool ParseSeparatorTuple(const std::wstring& raw,
                         uint32_t line,
                         SsfSeparatorSpec* out) {
  std::vector<std::wstring> tok;
  if (!SplitExactCommaTokens(raw, 3, &tok))
    return false;
  uint32_t bgr = 0;
  int left = 0;
  int right = 0;
  if (!ParseSogouBgrColor(tok[0], &bgr) ||
      !ParseStrictIntRange(tok[1], kSkinLayoutSeparatorInsetMin,
                           kSkinLayoutSeparatorInsetMax, &left) ||
      !ParseStrictIntRange(tok[2], kSkinLayoutSeparatorInsetMin,
                           kSkinLayoutSeparatorInsetMax, &right)) {
    return false;
  }
  out->present = true;
  out->abgr = 0xFF000000u | bgr;
  out->left = left;
  out->right = right;
  out->line = line;
  return true;
}

enum class CustomKeySubfield {
  kNone = 0,
  kImage,
  kDisplay,
  kAlign,
};

// Matches custom<N>, custom<N>_display, custom<N>_align (and comp_ / cand_
// prefixed variants in Scheme_H2).
bool MatchCustomKey(const std::string& key,
                    bool allow_prefixed,
                    bool* out_is_preedit,
                    int* out_index,
                    CustomKeySubfield* out_sub) {
  size_t pos = 0;
  bool is_preedit = false;
  if (allow_prefixed && key.compare(0, 11, "comp_custom") == 0) {
    is_preedit = true;
    pos = 11;
  } else if (allow_prefixed && key.compare(0, 11, "cand_custom") == 0) {
    is_preedit = false;
    pos = 11;
  } else if (key.compare(0, 6, "custom") == 0) {
    is_preedit = false;
    pos = 6;
  } else {
    return false;
  }

  size_t num_end = pos;
  while (num_end < key.size() && key[num_end] >= '0' && key[num_end] <= '9') {
    ++num_end;
  }
  if (num_end == pos)
    return false;

  const std::string num_str = key.substr(pos, num_end - pos);
  if (num_str.size() > 2)
    return false;
  int idx = 0;
  for (char c : num_str) {
    idx = idx * 10 + (c - '0');
  }
  if (idx < 0 || idx >= 64)
    return false;

  const std::string suffix = key.substr(num_end);
  CustomKeySubfield sub = CustomKeySubfield::kNone;
  if (suffix.empty())
    sub = CustomKeySubfield::kImage;
  else if (suffix == "_display")
    sub = CustomKeySubfield::kDisplay;
  else if (suffix == "_align")
    sub = CustomKeySubfield::kAlign;
  else
    return false;

  *out_is_preedit = is_preedit;
  *out_index = idx;
  *out_sub = sub;
  return true;
}

bool IsRecognizedKey(const std::string& sec, const std::string& key) {
  if (sec == "general") {
    return key == "skin_name" || key == "skin_author" ||
           key == "preview_comp" || key == "preview_square";
  }
  if (sec == "display") {
    return key == "font_size" || key == "font_ch" || key == "font_en" ||
           key == "pinyin_color" || key == "zhongwen_first_color" ||
           key == "zhongwen_color" || key == "comphint_color" ||
           key == "transparent_color";
  }
  if (sec == "scheme_h1" || sec == "scheme_v1") {
    if (key == "pic" || key == "layout_horizontal" ||
        key == "layout_vertical" || key == "pinyin_marge" ||
        key == "zhongwen_marge" || key == "separator" ||
        key == "transparent_color_enable" || key == "transparent_color" ||
        key == "custom_cnt") {
      return true;
    }
    bool is_pre = false;
    int idx = 0;
    CustomKeySubfield sub = CustomKeySubfield::kNone;
    return MatchCustomKey(key, false, &is_pre, &idx, &sub);
  }
  if (sec == "scheme_h2") {
    if (key == "pinyin_pic" || key == "zhongwen_pic" ||
        key == "pinyin_layout_horizontal" || key == "pinyin_layout_vertical" ||
        key == "zhongwen_layout_horizontal" ||
        key == "zhongwen_layout_vertical" || key == "pinyin_marge" ||
        key == "zhongwen_marge" || key == "separator" ||
        key == "transparent_color_enable" || key == "transparent_color" ||
        key == "custom_cnt" || key == "comp_custom_cnt" ||
        key == "cand_custom_cnt") {
      return true;
    }
    bool is_pre = false;
    int idx = 0;
    CustomKeySubfield sub = CustomKeySubfield::kNone;
    return MatchCustomKey(key, true, &is_pre, &idx, &sub);
  }
  return false;
}

bool ValidateSingleFontFamily(const std::wstring& fam) {
  if (fam.empty() || fam.size() > kSkinLayoutFontFaceMaxUnits)
    return false;
  if (!IsValidSkinUtf16Text(fam))
    return false;
  for (wchar_t c : fam) {
    // Reject Hare font-expression delimiters inside an individual family name.
    if (c == L',' || c == L':')
      return false;
  }
  return true;
}

std::wstring SanitizeMetadataText(const std::wstring& raw) {
  std::wstring cleaned;
  cleaned.reserve(raw.size());
  for (size_t i = 0; i < raw.size(); ++i) {
    const wchar_t c = raw[i];
    if (c < 0x20 || c == 0x7F)
      continue;
    if (c >= 0xD800 && c <= 0xDBFF) {
      if (i + 1 < raw.size() && raw[i + 1] >= 0xDC00 && raw[i + 1] <= 0xDFFF) {
        cleaned.push_back(c);
        cleaned.push_back(raw[i + 1]);
        ++i;
      }
      continue;
    }
    if (c >= 0xDC00 && c <= 0xDFFF)
      continue;
    cleaned.push_back(c);
  }
  cleaned = TrimWhitespace(cleaned);
  // Enforce kSkinMetadataMaxChars code-point limit cleanly.
  size_t cp_count = 0;
  size_t cut_pos = cleaned.size();
  for (size_t i = 0; i < cleaned.size(); ++i) {
    if (cp_count >= kSkinMetadataMaxChars) {
      cut_pos = i;
      break;
    }
    ++cp_count;
    if (cleaned[i] >= 0xD800 && cleaned[i] <= 0xDBFF && i + 1 < cleaned.size()) {
      ++i;
    }
  }
  if (cut_pos < cleaned.size())
    cleaned.resize(cut_pos);
  return cleaned;
}

enum class AxisEdge : uint8_t {
  kUnknown = 0,
  kLeading,
  kCenter,
  kTrailing,
};

SkinAnchor MakeAnchor(AxisEdge vert, AxisEdge horiz) {
  int row = 0;
  if (vert == AxisEdge::kCenter)
    row = 1;
  else if (vert == AxisEdge::kTrailing)
    row = 2;
  int col = 0;
  if (horiz == AxisEdge::kCenter)
    col = 1;
  else if (horiz == AxisEdge::kTrailing)
    col = 2;
  return static_cast<SkinAnchor>(row * 3 + col);
}

// Interprets Sogou's 10-value customN_align tuple per SPEC §4.9:
//   [0..3] = top, bottom, left, right offsets
//   [4..5] = vertical alignment flags
//   [6..7] = horizontal alignment flags
//   [8]    = 9-region anchor area (1..9 row-major, or 0)
//   [9]    = target area (0 = candidate window)
// Returns true if the flag combination is verified and mapped deterministically;
// returns false if the flag combination is unverified (caller keeps artwork in
// gallery with an editable-placement warning).
bool ResolveSogouCustomAlign(const std::array<int, 10>& a,
                             SkinAnchor* out_anchor,
                             SkinAnchor* out_pivot,
                             int* out_offset_x,
                             int* out_offset_y,
                             bool* out_center_overlap_warning) {
  if (a[9] != 0)
    return false;
  if (a[8] < 0 || a[8] > 9)
    return false;

  const int top = a[0];
  const int bottom = a[1];
  const int left = a[2];
  const int right = a[3];
  const int vf1 = a[4];
  const int vf2 = a[5];
  const int hf1 = a[6];
  const int hf2 = a[7];
  const int region = a[8];

  AxisEdge vert = AxisEdge::kUnknown;
  if (vf1 == 1 && vf2 == 0) {
    vert = AxisEdge::kLeading;
  } else if (vf1 == 0 && vf2 == 2) {
    vert = AxisEdge::kTrailing;
  } else if (vf1 == 0 && vf2 == 0) {
    if (region >= 1 && region <= 3)
      vert = AxisEdge::kLeading;
    else if (region >= 4 && region <= 6)
      vert = AxisEdge::kCenter;
    else if (region >= 7 && region <= 9)
      vert = AxisEdge::kTrailing;
    else
      return false;
  } else {
    return false;
  }

  AxisEdge horiz = AxisEdge::kUnknown;
  if (hf1 == 1 && hf2 == 0) {
    horiz = AxisEdge::kLeading;
  } else if (hf1 == 0 && hf2 == 2) {
    horiz = AxisEdge::kTrailing;
  } else if (hf1 == 0 && hf2 == 0) {
    if (region == 1 || region == 4 || region == 7)
      horiz = AxisEdge::kLeading;
    else if (region == 2 || region == 5 || region == 8)
      horiz = AxisEdge::kCenter;
    else if (region == 3 || region == 6 || region == 9)
      horiz = AxisEdge::kTrailing;
    else
      return false;
  } else {
    return false;
  }

  int ox = 0;
  if (horiz == AxisEdge::kLeading)
    ox = left;
  else if (horiz == AxisEdge::kTrailing)
    ox = -right;
  else
    ox = left - right;

  int oy = 0;
  if (vert == AxisEdge::kLeading)
    oy = top;
  else if (vert == AxisEdge::kTrailing)
    oy = -bottom;
  else
    oy = top - bottom;

  if (ox < kSkinOffsetMin || ox > kSkinOffsetMax || oy < kSkinOffsetMin ||
      oy > kSkinOffsetMax) {
    return false;
  }

  const SkinAnchor anchor = MakeAnchor(vert, horiz);
  *out_anchor = anchor;
  *out_pivot = anchor;
  *out_offset_x = ox;
  *out_offset_y = oy;
  if (out_center_overlap_warning) {
    *out_center_overlap_warning = (horiz == AxisEdge::kCenter);
  }
  return true;
}

bool ValidateLayoutPairPresent(const SsfLayoutTuple& lh,
                               const SsfLayoutTuple& lv,
                               const char* label,
                               std::string* err_code,
                               std::string* err_msg) {
  if (lh.present != lv.present) {
    if (err_code)
      *err_code = "invalid_scheme_geometry";
    if (err_msg)
      *err_msg = std::string(label) +
                 " must specify both horizontal and vertical layout tuples";
    return false;
  }
  return true;
}

bool ValidateSchemeImageRef(const SsfArchive& archive,
                            const std::wstring& ref,
                            const char* label,
                            uint32_t* out_idx,
                            std::string* err_code,
                            std::string* err_msg) {
  uint32_t idx = 0;
  const SsfRefResolveStatus st = archive.ResolveReference(ref, &idx);
  if (st == SsfRefResolveStatus::kUnsafePath) {
    if (err_code)
      *err_code = "unsafe_ini_reference";
    if (err_msg)
      *err_msg = std::string(label) + " references an unsafe path";
    return false;
  }
  if (st != SsfRefResolveStatus::kOk) {
    if (err_code)
      *err_code = "missing_scheme_asset";
    if (err_msg)
      *err_msg = std::string(label) + " target asset was not found in archive";
    return false;
  }
  const auto& entries = archive.Entries();
  if (idx >= entries.size() || !entries[idx].is_candidate_image) {
    if (err_code)
      *err_code = "invalid_scheme_asset";
    if (err_msg)
      *err_msg = std::string(label) + " does not reference a supported image";
    return false;
  }
  *out_idx = idx;
  return true;
}

bool HasAnySingleSchemeGeometry(const SsfSchemeSection& sec) {
  return !sec.pic.empty() || sec.layout_horizontal.present ||
         sec.layout_vertical.present || sec.pinyin_marge.present ||
         sec.zhongwen_marge.present || !sec.customs.empty();
}

bool HasAnySplitSchemeGeometry(const SsfSchemeSection& sec) {
  return !sec.pinyin_pic.empty() || !sec.zhongwen_pic.empty() ||
         sec.pinyin_layout_horizontal.present ||
         sec.pinyin_layout_vertical.present ||
         sec.zhongwen_layout_horizontal.present ||
         sec.zhongwen_layout_vertical.present || sec.pinyin_marge.present ||
         sec.zhongwen_marge.present || !sec.customs.empty();
}

void ResolveBmpColorKey(const SsfSkinDocument& doc,
                        const SsfSchemeSection& sec,
                        SsfSelectedScheme* out_scheme) {
  if (sec.has_transparent_color_enable && !sec.transparent_color_enable) {
    out_scheme->has_bmp_color_key = false;
    return;
  }
  if (sec.has_transparent_color) {
    out_scheme->has_bmp_color_key = true;
    out_scheme->bmp_color_key_bgr = sec.transparent_color_bgr;
    return;
  }
  if (doc.has_transparent_color) {
    out_scheme->has_bmp_color_key = true;
    out_scheme->bmp_color_key_bgr = doc.transparent_color_bgr;
    return;
  }
}

bool ResolveSchemeCustomSprites(const SsfSchemeSection& sec,
                                const SsfArchive& archive,
                                SsfSelectedScheme* out_scheme,
                                std::vector<std::string>* out_warnings,
                                std::string* err_code,
                                std::string* err_msg) {
  std::vector<SsfCustomSpriteRaw> ordered = sec.customs;
  std::sort(ordered.begin(), ordered.end(),
            [](const SsfCustomSpriteRaw& a, const SsfCustomSpriteRaw& b) {
              if (a.is_preedit_panel != b.is_preedit_panel)
                return !a.is_preedit_panel && b.is_preedit_panel;
              return a.index < b.index;
            });

  for (const auto& item : ordered) {
    // Reject unsafe paths even on disabled custom items as defense-in-depth.
    if (!item.image_ref.empty()) {
      uint32_t probe = 0;
      if (archive.ResolveReference(item.image_ref, &probe) ==
          SsfRefResolveStatus::kUnsafePath) {
        if (err_code)
          *err_code = "unsafe_ini_reference";
        if (err_msg)
          *err_msg = "Custom illustration references an unsafe path";
        return false;
      }
    }

    if (item.has_display && !item.display)
      continue;
    if (item.image_ref.empty())
      continue;

    uint32_t entry_idx = 0;
    if (!ValidateSchemeImageRef(archive, item.image_ref, "custom illustration",
                                &entry_idx, err_code, err_msg)) {
      return false;
    }

    SkinAnchor anchor = SkinAnchor::TopRight;
    SkinAnchor pivot = SkinAnchor::TopRight;
    int ox = 0;
    int oy = 0;
    bool center_overlap = false;
    bool placement_verified = true;

    if (item.has_align) {
      placement_verified = ResolveSogouCustomAlign(
          item.align, &anchor, &pivot, &ox, &oy, &center_overlap);
    } else {
      placement_verified = false;
    }

    if (!placement_verified) {
      out_scheme->gallery_only_sprite_entries.push_back(entry_idx);
      if (out_warnings) {
        out_warnings->push_back(
            "Illustration '" + WideToUtf8LossyForDiag(item.image_ref) +
            "' uses an unverified or missing Sogou alignment and was kept in "
            "the asset gallery for manual placement.");
      }
      continue;
    }

    if (out_scheme->sprites.size() >= kSkinMaxSprites) {
      out_scheme->gallery_only_sprite_entries.push_back(entry_idx);
      if (out_warnings) {
        out_warnings->push_back(
            "More than 4 enabled illustrations were specified; '" +
            WideToUtf8LossyForDiag(item.image_ref) +
            "' was kept in the asset gallery.");
      }
      continue;
    }

    SsfResolvedSpriteBinding binding;
    binding.archive_entry_index = entry_idx;
    binding.is_preedit_panel = item.is_preedit_panel;
    binding.anchor = anchor;
    binding.pivot = pivot;
    binding.offset_x = ox;
    binding.offset_y = oy;
    binding.scale_thousandths = kSkinScaleThousandthsDefault;
    binding.z_order = SkinSpriteZOrder::Foreground;
    binding.center_overlap_warning = center_overlap;
    binding.source_ref = item.image_ref;
    out_scheme->sprites.push_back(std::move(binding));
  }

  return true;
}

int FindColorIndex(const char* name) {
  const auto& keys = GetColorKeys();
  for (size_t i = 0; i < keys.size(); ++i) {
    if (std::strcmp(keys[i], name) == 0)
      return static_cast<int>(i);
  }
  return -1;
}

void SetColorOverride(SkinColorOverrides* overrides,
                      const char* key_name,
                      uint32_t abgr) {
  const int idx = FindColorIndex(key_name);
  if (idx >= 0 && static_cast<size_t>(idx) < kSkinColorCount) {
    overrides->mask |= (1u << static_cast<size_t>(idx));
    overrides->colors[static_cast<size_t>(idx)] = abgr;
  }
}

bool IsRightEdgeAnchor(SkinAnchor a) {
  return a == SkinAnchor::TopRight || a == SkinAnchor::Right ||
         a == SkinAnchor::BottomRight;
}

bool IsLeftEdgeAnchor(SkinAnchor a) {
  return a == SkinAnchor::TopLeft || a == SkinAnchor::Left ||
         a == SkinAnchor::BottomLeft;
}

bool IsTopEdgeAnchor(SkinAnchor a) {
  return a == SkinAnchor::TopLeft || a == SkinAnchor::Top ||
         a == SkinAnchor::TopRight;
}

bool IsBottomEdgeAnchor(SkinAnchor a) {
  return a == SkinAnchor::BottomLeft || a == SkinAnchor::Bottom ||
         a == SkinAnchor::BottomRight;
}

void ComputeSpriteInwardReservation(
    const std::vector<SsfPlanSpriteBinding>& sprites,
    const std::vector<SsfAssetDimensions>& asset_dims,
    int panel_h,
    int text_top,
    int text_bottom,
    int* out_reserved_left,
    int* out_reserved_right) {
  int res_left = 0;
  int res_right = 0;
  for (const auto& sp : sprites) {
    if (sp.z_order != SkinSpriteZOrder::Foreground)
      continue;
    if (sp.asset_index < 0 ||
        static_cast<size_t>(sp.asset_index) >= asset_dims.size())
      continue;
    const auto& d = asset_dims[static_cast<size_t>(sp.asset_index)];
    const int sw = static_cast<int>(
        std::lround(static_cast<double>(d.width) * sp.scale_thousandths / 1000.0));
    const int sh = static_cast<int>(
        std::lround(static_cast<double>(d.height) * sp.scale_thousandths / 1000.0));
    if (sw <= 0 || sh <= 0)
      continue;

    int sp_top = 0;
    if (IsTopEdgeAnchor(sp.anchor) && IsTopEdgeAnchor(sp.pivot)) {
      sp_top = sp.offset_y;
    } else if (IsBottomEdgeAnchor(sp.anchor) && IsBottomEdgeAnchor(sp.pivot)) {
      sp_top = panel_h + sp.offset_y - sh;
    } else {
      sp_top = (panel_h - sh) / 2 + sp.offset_y;
    }
    const int sp_bottom = sp_top + sh;

    if (sp_bottom <= text_top || sp_top >= text_bottom)
      continue;

    if (IsRightEdgeAnchor(sp.anchor) && IsRightEdgeAnchor(sp.pivot)) {
      const int inward = sw - sp.offset_x;
      if (inward > res_right)
        res_right = inward;
    } else if (IsLeftEdgeAnchor(sp.anchor) && IsLeftEdgeAnchor(sp.pivot)) {
      const int inward = sw + sp.offset_x;
      if (inward > res_left)
        res_left = inward;
    }
  }
  *out_reserved_left = (std::max)(0, res_left);
  *out_reserved_right = (std::max)(0, res_right);
}

bool ValidateNineSliceForBackground(const SsfLayoutTuple& lh,
                                    const SsfLayoutTuple& lv,
                                    const SsfAssetDimensions& dims,
                                    const char* label,
                                    SkinBgMode* out_mode,
                                    SkinBgRepeat* out_rx,
                                    SkinBgRepeat* out_ry,
                                    SkinInsets* out_slice,
                                    std::string* err_code,
                                    std::string* err_msg) {
  if (!lh.present && !lv.present) {
    *out_mode = SkinBgMode::Stretch;
    *out_rx = SkinBgRepeat::Stretch;
    *out_ry = SkinBgRepeat::Stretch;
    *out_slice = SkinInsets{};
    return true;
  }
  if (!lh.present || !lv.present) {
    if (err_code)
      *err_code = "invalid_scheme_geometry";
    if (err_msg)
      *err_msg = std::string(label) + " nine-slice tuples are incomplete";
    return false;
  }
  if (static_cast<int64_t>(lh.leading) + lh.trailing >=
          static_cast<int64_t>(dims.width) ||
      static_cast<int64_t>(lv.leading) + lv.trailing >=
          static_cast<int64_t>(dims.height)) {
    if (err_code)
      *err_code = "invalid_nine_slice";
    if (err_msg)
      *err_msg = std::string(label) +
                 " nine-slice insets leave a non-positive center strip";
    return false;
  }
  *out_mode = SkinBgMode::NineSlice;
  *out_rx = (lh.mode == 1) ? SkinBgRepeat::Tile : SkinBgRepeat::Stretch;
  *out_ry = (lv.mode == 1) ? SkinBgRepeat::Tile : SkinBgRepeat::Stretch;
  *out_slice = SkinInsets{lh.leading, lv.leading, lh.trailing, lv.trailing};
  return true;
}

}  // namespace

std::string SsfIniDiagnostic::Format() const {
  std::ostringstream oss;
  if (!message.empty())
    oss << message;
  if (!section.empty() || !key.empty() || line > 0) {
    oss << " (";
    bool first = true;
    if (!section.empty()) {
      oss << "section=[" << section << "]";
      first = false;
    }
    if (!key.empty()) {
      if (!first)
        oss << ", ";
      oss << "key=" << key;
      first = false;
    }
    if (line > 0) {
      if (!first)
        oss << ", ";
      oss << "line=" << line;
    }
    oss << ")";
  }
  return oss.str();
}

bool BuildSogouFontExpression(const std::wstring& font_en,
                              const std::wstring& font_ch,
                              std::wstring* out_expr,
                              std::string* err_msg) {
  if (!out_expr)
    return false;
  out_expr->clear();

  const std::wstring en = TrimWhitespace(font_en);
  const std::wstring ch = TrimWhitespace(font_ch);
  if (en.empty() && ch.empty())
    return true;

  if (!en.empty() && !ValidateSingleFontFamily(en)) {
    if (err_msg)
      *err_msg = "Invalid font_en family name in skin.ini";
    return false;
  }
  if (!ch.empty() && !ValidateSingleFontFamily(ch)) {
    if (err_msg)
      *err_msg = "Invalid font_ch family name in skin.ini";
    return false;
  }

  std::wstring expr;
  if (!en.empty() && !ch.empty()) {
    if (en == ch)
      expr = ch;
    else
      expr = en + L":0000:007f," + ch;
  } else if (!ch.empty()) {
    expr = ch;
  } else {
    expr = en;
  }

  if (!IsValidSkinFontFace(expr)) {
    if (err_msg)
      *err_msg = "Constructed font_face expression exceeds validation bounds";
    return false;
  }
  *out_expr = std::move(expr);
  return true;
}

bool ParseSsfIni(const uint8_t* data,
                 size_t size,
                 const SsfIniLimits& limits,
                 SsfSkinDocument* out_doc,
                 SsfIniDiagnostic* out_diag) {
  if (!out_doc)
    return false;
  *out_doc = SsfSkinDocument{};
  if (out_diag)
    *out_diag = SsfIniDiagnostic{};

  auto fail = [&](const char* code, const std::string& msg,
                  const std::string& sec, const std::string& key,
                  uint32_t line) {
    if (out_diag) {
      out_diag->error_code = code;
      out_diag->message = msg;
      out_diag->section = sec;
      out_diag->key = key;
      out_diag->line = line;
    }
    return false;
  };

  if (!data || size == 0 || size > limits.max_bytes) {
    return fail("skin_ini_too_large",
                "skin.ini is empty or exceeds maximum byte limit", "", "", 0);
  }

  std::wstring text;
  SsfIniEncoding enc = SsfIniEncoding::kUnknown;
  if (!DecodeSsfIniText(data, size, &text, &enc, out_diag)) {
    return false;
  }
  out_doc->encoding = enc;

  // Map (section -> map of custom items) for H1/V1/H2.
  std::map<std::string, std::map<std::pair<bool, int>, SsfCustomSpriteRaw>>
      scheme_customs;
  std::set<std::string> seen_sections;
  std::map<std::string, std::set<std::string>> seen_recognized_keys;

  std::string current_section;
  size_t line_count = 0;
  size_t assignment_count = 0;

  size_t pos = 0;
  while (pos <= text.size()) {
    // Extract next line handling CRLF, LF, or lone CR.
    size_t line_end = pos;
    while (line_end < text.size() && text[line_end] != L'\n' &&
           text[line_end] != L'\r') {
      ++line_end;
    }
    const size_t line_len = line_end - pos;
    const bool at_eof = (line_end >= text.size());
    if (at_eof && line_len == 0 && pos == text.size()) {
      break;
    }
    ++line_count;
    const uint32_t line_no = static_cast<uint32_t>(line_count);
    if (line_count > limits.max_lines) {
      return fail("skin_ini_too_many_lines",
                  "skin.ini exceeds maximum line count (4096)", current_section,
                  "", line_no);
    }
    if (line_len > limits.max_line_units) {
      return fail("skin_ini_line_too_long",
                  "skin.ini line exceeds maximum length (4096 UTF-16 units)",
                  current_section, "", line_no);
    }

    const std::wstring raw_line = text.substr(pos, line_len);

    // Advance past line ending.
    if (line_end < text.size()) {
      if (text[line_end] == L'\r' && line_end + 1 < text.size() &&
          text[line_end + 1] == L'\n') {
        pos = line_end + 2;
      } else {
        pos = line_end + 1;
      }
    } else {
      pos = text.size() + 1;
    }

    const std::wstring trimmed = TrimWhitespace(raw_line);
    if (trimmed.empty() || trimmed[0] == L';' || trimmed[0] == L'#') {
      continue;
    }

    // Section header
    if (trimmed[0] == L'[') {
      if (trimmed.size() < 3 || trimmed.back() != L']') {
        return fail("invalid_ini_section", "Malformed section header",
                    current_section, "", line_no);
      }
      const std::wstring sec_inner =
          TrimWhitespace(trimmed.substr(1, trimmed.size() - 2));
      if (sec_inner.empty()) {
        return fail("invalid_ini_section", "Empty section name",
                    current_section, "", line_no);
      }
      current_section = ToLowerAscii(sec_inner);
      if (seen_sections.insert(current_section).second &&
          seen_sections.size() > limits.max_sections) {
        return fail("skin_ini_too_many_sections",
                    "skin.ini exceeds maximum section count (128)",
                    current_section, "", line_no);
      }
      if (current_section == "scheme_h1")
        out_doc->scheme_h1.present = true;
      else if (current_section == "scheme_v1")
        out_doc->scheme_v1.present = true;
      else if (current_section == "scheme_h2")
        out_doc->scheme_h2.present = true;
      continue;
    }

    // Key=Value assignment
    const size_t eq = trimmed.find(L'=');
    if (eq == std::wstring::npos) {
      return fail("invalid_ini_syntax",
                  "Expected key=value assignment in skin.ini", current_section,
                  "", line_no);
    }
    const std::wstring key_w = TrimWhitespace(trimmed.substr(0, eq));
    const std::wstring val_w = TrimWhitespace(trimmed.substr(eq + 1));
    if (key_w.empty()) {
      return fail("invalid_ini_syntax", "Empty key name in skin.ini",
                  current_section, "", line_no);
    }
    ++assignment_count;
    if (assignment_count > limits.max_assignments) {
      return fail("skin_ini_too_many_assignments",
                  "skin.ini exceeds maximum assignment count (2048)",
                  current_section, "", line_no);
    }

    const std::string key = ToLowerAscii(key_w);
    if (IsRecognizedKey(current_section, key)) {
      if (!seen_recognized_keys[current_section].insert(key).second) {
        return fail("duplicate_recognized_key",
                    "Duplicate recognized key in section", current_section, key,
                    line_no);
      }
    }

    // Dispatch recognized sections.
    if (current_section == "general") {
      if (key == "skin_name") {
        out_doc->skin_name = val_w;
      } else if (key == "skin_author") {
        out_doc->skin_author = val_w;
      } else if (key == "preview_comp") {
        out_doc->preview_comp = val_w;
      } else if (key == "preview_square") {
        out_doc->preview_square = val_w;
      }
      continue;
    }

    if (current_section == "display") {
      if (key == "font_size") {
        if (!val_w.empty()) {
          int fs = 0;
          if (!ParseStrictIntRange(val_w, kSkinLayoutRowFontSizeMin,
                                   kSkinLayoutRowFontSizeMax, &fs)) {
            return fail("invalid_ini_value",
                        "font_size must be an integer in [1, 128]",
                        current_section, key, line_no);
          }
          out_doc->has_font_size = true;
          out_doc->font_size = fs;
        }
      } else if (key == "font_ch") {
        out_doc->font_ch = val_w;
      } else if (key == "font_en") {
        out_doc->font_en = val_w;
      } else if (key == "pinyin_color") {
        if (!val_w.empty()) {
          uint32_t bgr = 0;
          if (!ParseSogouBgrColor(val_w, &bgr)) {
            return fail("invalid_ini_color", "Invalid Sogou BGR color value",
                        current_section, key, line_no);
          }
          out_doc->has_pinyin_color = true;
          out_doc->pinyin_color_abgr = 0xFF000000u | bgr;
        }
      } else if (key == "zhongwen_first_color") {
        if (!val_w.empty()) {
          uint32_t bgr = 0;
          if (!ParseSogouBgrColor(val_w, &bgr)) {
            return fail("invalid_ini_color", "Invalid Sogou BGR color value",
                        current_section, key, line_no);
          }
          out_doc->has_zhongwen_first_color = true;
          out_doc->zhongwen_first_color_abgr = 0xFF000000u | bgr;
        }
      } else if (key == "zhongwen_color") {
        if (!val_w.empty()) {
          uint32_t bgr = 0;
          if (!ParseSogouBgrColor(val_w, &bgr)) {
            return fail("invalid_ini_color", "Invalid Sogou BGR color value",
                        current_section, key, line_no);
          }
          out_doc->has_zhongwen_color = true;
          out_doc->zhongwen_color_abgr = 0xFF000000u | bgr;
        }
      } else if (key == "comphint_color") {
        if (!val_w.empty()) {
          uint32_t bgr = 0;
          if (!ParseSogouBgrColor(val_w, &bgr)) {
            return fail("invalid_ini_color", "Invalid Sogou BGR color value",
                        current_section, key, line_no);
          }
          out_doc->has_comphint_color = true;
          out_doc->comphint_color_abgr = 0xFF000000u | bgr;
        }
      } else if (key == "transparent_color") {
        if (!val_w.empty()) {
          uint32_t bgr = 0;
          if (!ParseSogouBgrColor(val_w, &bgr)) {
            return fail("invalid_ini_color",
                        "Invalid transparent_color BGR value", current_section,
                        key, line_no);
          }
          out_doc->has_transparent_color = true;
          out_doc->transparent_color_bgr = bgr;
        }
      }
      continue;
    }

    if (current_section == "scheme_h1" || current_section == "scheme_v1" ||
        current_section == "scheme_h2") {
      const bool is_h2 = (current_section == "scheme_h2");
      SsfSchemeSection& sec =
          (current_section == "scheme_h1")
              ? out_doc->scheme_h1
              : (current_section == "scheme_v1" ? out_doc->scheme_v1
                                                : out_doc->scheme_h2);
      if (!is_h2 && key == "pic") {
        sec.pic = val_w;
        sec.pic_line = line_no;
      } else if (!is_h2 && key == "layout_horizontal") {
        if (!val_w.empty() &&
            !ParseLayoutTuple(val_w, line_no, &sec.layout_horizontal)) {
          return fail("invalid_ini_tuple",
                      "layout_horizontal must be mode(0|1),leading,trailing",
                      current_section, key, line_no);
        }
      } else if (!is_h2 && key == "layout_vertical") {
        if (!val_w.empty() &&
            !ParseLayoutTuple(val_w, line_no, &sec.layout_vertical)) {
          return fail("invalid_ini_tuple",
                      "layout_vertical must be mode(0|1),leading,trailing",
                      current_section, key, line_no);
        }
      } else if (is_h2 && key == "pinyin_pic") {
        sec.pinyin_pic = val_w;
        sec.pinyin_pic_line = line_no;
      } else if (is_h2 && key == "zhongwen_pic") {
        sec.zhongwen_pic = val_w;
        sec.zhongwen_pic_line = line_no;
      } else if (is_h2 && key == "pinyin_layout_horizontal") {
        if (!val_w.empty() &&
            !ParseLayoutTuple(val_w, line_no, &sec.pinyin_layout_horizontal)) {
          return fail("invalid_ini_tuple",
                      "pinyin_layout_horizontal must be mode(0|1),leading,trailing",
                      current_section, key, line_no);
        }
      } else if (is_h2 && key == "pinyin_layout_vertical") {
        if (!val_w.empty() &&
            !ParseLayoutTuple(val_w, line_no, &sec.pinyin_layout_vertical)) {
          return fail("invalid_ini_tuple",
                      "pinyin_layout_vertical must be mode(0|1),leading,trailing",
                      current_section, key, line_no);
        }
      } else if (is_h2 && key == "zhongwen_layout_horizontal") {
        if (!val_w.empty() &&
            !ParseLayoutTuple(val_w, line_no,
                              &sec.zhongwen_layout_horizontal)) {
          return fail("invalid_ini_tuple",
                      "zhongwen_layout_horizontal must be mode(0|1),leading,trailing",
                      current_section, key, line_no);
        }
      } else if (is_h2 && key == "zhongwen_layout_vertical") {
        if (!val_w.empty() &&
            !ParseLayoutTuple(val_w, line_no, &sec.zhongwen_layout_vertical)) {
          return fail("invalid_ini_tuple",
                      "zhongwen_layout_vertical must be mode(0|1),leading,trailing",
                      current_section, key, line_no);
        }
      } else if (key == "pinyin_marge") {
        if (!val_w.empty() &&
            !ParseMarginTuple(val_w, line_no, &sec.pinyin_marge)) {
          return fail("invalid_ini_tuple",
                      "pinyin_marge must be 4 integers in [0, 512]",
                      current_section, key, line_no);
        }
      } else if (key == "zhongwen_marge") {
        if (!val_w.empty() &&
            !ParseMarginTuple(val_w, line_no, &sec.zhongwen_marge)) {
          return fail("invalid_ini_tuple",
                      "zhongwen_marge must be 4 integers in [0, 512]",
                      current_section, key, line_no);
        }
      } else if (key == "separator") {
        if (!val_w.empty() &&
            !ParseSeparatorTuple(val_w, line_no, &sec.separator)) {
          return fail("invalid_ini_tuple",
                      "separator must be bgr_color,left_inset,right_inset",
                      current_section, key, line_no);
        }
      } else if (key == "transparent_color_enable") {
        if (!val_w.empty()) {
          int flag = 0;
          if (!ParseStrictIntRange(val_w, 0, 1, &flag)) {
            return fail("invalid_ini_value",
                        "transparent_color_enable must be 0 or 1",
                        current_section, key, line_no);
          }
          sec.has_transparent_color_enable = true;
          sec.transparent_color_enable = (flag == 1);
        }
      } else if (key == "transparent_color") {
        if (!val_w.empty()) {
          uint32_t bgr = 0;
          if (!ParseSogouBgrColor(val_w, &bgr)) {
            return fail("invalid_ini_color",
                        "Invalid transparent_color BGR value", current_section,
                        key, line_no);
          }
          sec.has_transparent_color = true;
          sec.transparent_color_bgr = bgr;
        }
      } else if (key == "custom_cnt" ||
                 (is_h2 &&
                  (key == "comp_custom_cnt" || key == "cand_custom_cnt"))) {
        if (!val_w.empty()) {
          int cnt = 0;
          if (!ParseStrictIntRange(val_w, 0, 64, &cnt)) {
            return fail("invalid_ini_value",
                        "custom_cnt must be an integer in [0, 64]",
                        current_section, key, line_no);
          }
          if (key == "comp_custom_cnt") {
            sec.has_comp_custom_cnt = true;
            sec.comp_custom_cnt = cnt;
          } else if (key == "cand_custom_cnt") {
            sec.has_cand_custom_cnt = true;
            sec.cand_custom_cnt = cnt;
          } else {
            sec.has_custom_cnt = true;
            sec.custom_cnt = cnt;
          }
        }
      } else {
        bool is_pre = false;
        int idx = 0;
        CustomKeySubfield sub = CustomKeySubfield::kNone;
        if (MatchCustomKey(key, is_h2, &is_pre, &idx, &sub)) {
          auto& item = scheme_customs[current_section][{is_pre, idx}];
          item.index = idx;
          item.is_preedit_panel = is_pre;
          if (sub == CustomKeySubfield::kImage) {
            item.image_ref = val_w;
            item.image_line = line_no;
          } else if (sub == CustomKeySubfield::kDisplay) {
            if (!val_w.empty()) {
              int disp = 0;
              if (!ParseStrictIntRange(val_w, 0, 1, &disp)) {
                return fail("invalid_ini_value",
                            "customN_display must be 0 or 1", current_section,
                            key, line_no);
              }
              item.has_display = true;
              item.display = (disp == 1);
            }
          } else if (sub == CustomKeySubfield::kAlign) {
            if (!val_w.empty()) {
              std::vector<std::wstring> tok;
              if (!SplitExactCommaTokens(val_w, 10, &tok)) {
                return fail("invalid_ini_tuple",
                            "customN_align must be a 10-integer tuple",
                            current_section, key, line_no);
              }
              for (size_t k = 0; k < 10; ++k) {
                int v = 0;
                const int lo = (k < 4) ? kSkinOffsetMin : 0;
                const int hi = (k < 4) ? kSkinOffsetMax : 1024;
                if (!ParseStrictIntRange(tok[k], lo, hi, &v)) {
                  return fail("invalid_ini_tuple",
                              "customN_align contains invalid or out-of-range integer",
                              current_section, key, line_no);
                }
                item.align[k] = v;
              }
              item.has_align = true;
              item.align_line = line_no;
            }
          }
        }
      }
      continue;
    }

    if (current_section == "statusbar") {
      // Collect comma-separated image filenames referenced by [StatusBar] so
      // status-only assets are classified as gallery-only unless explicitly
      // referenced by the selected candidate scheme.
      size_t start = 0;
      while (start <= val_w.size()) {
        size_t comma = val_w.find(L',', start);
        const std::wstring token = TrimWhitespace(
            comma == std::wstring::npos ? val_w.substr(start)
                                        : val_w.substr(start, comma - start));
        if (!token.empty()) {
          const std::string lower_tok = ToLowerAscii(token);
          auto ends_with = [&](const char* ext) {
            const size_t elen = std::strlen(ext);
            return lower_tok.size() > elen &&
                   lower_tok.compare(lower_tok.size() - elen, elen, ext) == 0;
          };
          if (ends_with(".png") || ends_with(".jpg") || ends_with(".jpeg") ||
              ends_with(".bmp")) {
            out_doc->statusbar_refs.push_back(token);
          }
        }
        if (comma == std::wstring::npos)
          break;
        start = comma + 1;
      }
      continue;
    }
  }

  if (seen_sections.empty()) {
    return fail("invalid_ini_syntax", "skin.ini contains no valid sections", "",
                "", 0);
  }

  // Finalize custom sprite vectors in deterministic ascending order.
  auto finalize_customs = [&](const char* sec_name, SsfSchemeSection* sec) {
    auto it = scheme_customs.find(sec_name);
    if (it == scheme_customs.end())
      return;
    for (auto& kv : it->second) {
      sec->customs.push_back(std::move(kv.second));
    }
  };
  finalize_customs("scheme_h1", &out_doc->scheme_h1);
  finalize_customs("scheme_v1", &out_doc->scheme_v1);
  finalize_customs("scheme_h2", &out_doc->scheme_h2);

  return true;
}

bool SelectSsfScheme(const SsfSkinDocument& doc,
                     const SsfArchive& archive,
                     SsfSelectedScheme* out_scheme,
                     std::vector<std::string>* out_warnings,
                     std::string* err_code,
                     std::string* err_msg) {
  if (!out_scheme)
    return false;
  *out_scheme = SsfSelectedScheme{};

  // Defense-in-depth: reject unsafe paths in [General] preview references.
  for (const std::wstring* preview : {&doc.preview_comp, &doc.preview_square}) {
    if (!preview->empty()) {
      uint32_t probe = 0;
      if (archive.ResolveReference(*preview, &probe) ==
          SsfRefResolveStatus::kUnsafePath) {
        if (err_code)
          *err_code = "unsafe_ini_reference";
        if (err_msg)
          *err_msg = "Preview reference in [General] uses an unsafe path";
        return false;
      }
    }
  }

  auto try_single_scheme = [&](const SsfSchemeSection& sec,
                               SsfSchemeKind kind,
                               const char* label,
                               bool* out_matched) -> bool {
    *out_matched = false;
    if (!sec.present || !HasAnySingleSchemeGeometry(sec))
      return true;  // Absent/empty -> try next scheme.

    if (sec.pic.empty()) {
      if (err_code)
        *err_code = "incomplete_scheme";
      if (err_msg)
        *err_msg = std::string(label) + " specifies geometry without pic";
      return false;
    }

    if (!ValidateLayoutPairPresent(sec.layout_horizontal, sec.layout_vertical,
                                   label, err_code, err_msg)) {
      return false;
    }

    uint32_t bg_idx = 0;
    if (!ValidateSchemeImageRef(archive, sec.pic, label, &bg_idx, err_code,
                                err_msg)) {
      return false;
    }

    SsfSelectedScheme sel;
    sel.kind = kind;
    sel.has_background = true;
    sel.background_entry_index = bg_idx;
    sel.bg_lh = sec.layout_horizontal;
    sel.bg_lv = sec.layout_vertical;
    sel.pinyin_marge = sec.pinyin_marge;
    sel.zhongwen_marge = sec.zhongwen_marge;
    sel.separator = sec.separator;
    ResolveBmpColorKey(doc, sec, &sel);

    if (!ResolveSchemeCustomSprites(sec, archive, &sel, out_warnings, err_code,
                                    err_msg)) {
      return false;
    }

    *out_scheme = std::move(sel);
    *out_matched = true;
    return true;
  };

  // Priority order: H1 -> V1 -> H2. Never mix half of one scheme with another.
  bool matched = false;
  if (!try_single_scheme(doc.scheme_h1, SsfSchemeKind::kSchemeH1, "Scheme_H1",
                         &matched)) {
    return false;
  }
  if (matched)
    return true;

  if (!try_single_scheme(doc.scheme_v1, SsfSchemeKind::kSchemeV1, "Scheme_V1",
                         &matched)) {
    return false;
  }
  if (matched)
    return true;

  if (doc.scheme_h2.present && HasAnySplitSchemeGeometry(doc.scheme_h2)) {
    const auto& sec = doc.scheme_h2;
    if (sec.pinyin_pic.empty() || sec.zhongwen_pic.empty()) {
      if (err_code)
        *err_code = "incomplete_scheme";
      if (err_msg)
        *err_msg = "Scheme_H2 must specify both pinyin_pic and zhongwen_pic";
      return false;
    }
    if (!ValidateLayoutPairPresent(sec.pinyin_layout_horizontal,
                                   sec.pinyin_layout_vertical,
                                   "Scheme_H2 pinyin", err_code, err_msg) ||
        !ValidateLayoutPairPresent(sec.zhongwen_layout_horizontal,
                                   sec.zhongwen_layout_vertical,
                                   "Scheme_H2 zhongwen", err_code, err_msg)) {
      return false;
    }

    uint32_t preedit_idx = 0;
    uint32_t cand_idx = 0;
    if (!ValidateSchemeImageRef(archive, sec.pinyin_pic, "Scheme_H2 pinyin_pic",
                                &preedit_idx, err_code, err_msg) ||
        !ValidateSchemeImageRef(archive, sec.zhongwen_pic,
                                "Scheme_H2 zhongwen_pic", &cand_idx, err_code,
                                err_msg)) {
      return false;
    }

    SsfSelectedScheme sel;
    sel.kind = SsfSchemeKind::kSchemeH2;
    sel.has_preedit_background = true;
    sel.preedit_background_entry_index = preedit_idx;
    sel.preedit_lh = sec.pinyin_layout_horizontal;
    sel.preedit_lv = sec.pinyin_layout_vertical;
    sel.has_background = true;
    sel.background_entry_index = cand_idx;
    sel.bg_lh = sec.zhongwen_layout_horizontal;
    sel.bg_lv = sec.zhongwen_layout_vertical;
    sel.pinyin_marge = sec.pinyin_marge;
    sel.zhongwen_marge = sec.zhongwen_marge;
    sel.separator = sec.separator;
    ResolveBmpColorKey(doc, sec, &sel);

    if (!ResolveSchemeCustomSprites(sec, archive, &sel, out_warnings, err_code,
                                    err_msg)) {
      return false;
    }

    *out_scheme = std::move(sel);
    return true;
  }

  // No recognizable candidate scheme present: preserve legacy editable-image
  // import behavior with an explicit warning.
  out_scheme->kind = SsfSchemeKind::kLegacyFallback;
  if (doc.has_transparent_color) {
    out_scheme->has_bmp_color_key = true;
    out_scheme->bmp_color_key_bgr = doc.transparent_color_bgr;
  }
  if (out_warnings) {
    out_warnings->push_back(
        "No supported Sogou candidate scheme (Scheme_H1/V1/H2) found in "
        "skin.ini; imported using legacy image selection.");
  }
  return true;
}

bool BuildSsfImportPlan(const SsfSkinDocument& doc,
                        const SsfSelectedScheme& scheme,
                        const std::map<uint32_t, int>& archive_to_asset_index,
                        const std::vector<SsfAssetDimensions>& asset_dims,
                        SsfImportPlan* out_plan,
                        std::vector<std::string>* out_warnings,
                        std::string* err_code,
                        std::string* err_msg) {
  if (!out_plan)
    return false;
  *out_plan = SsfImportPlan{};

  if (scheme.kind == SsfSchemeKind::kLegacyFallback) {
    if (err_code)
      *err_code = "no_candidate_scheme";
    if (err_msg)
      *err_msg = "Cannot build structured import plan for legacy fallback";
    return false;
  }

  auto lookup_asset = [&](uint32_t entry_idx, int* out_idx) -> bool {
    const auto it = archive_to_asset_index.find(entry_idx);
    if (it == archive_to_asset_index.end() || it->second < 0 ||
        static_cast<size_t>(it->second) >= asset_dims.size()) {
      return false;
    }
    *out_idx = it->second;
    return true;
  };

  SsfImportPlan plan;
  plan.scheme_kind = scheme.kind;
  plan.name = SanitizeMetadataText(doc.skin_name);
  plan.author = SanitizeMetadataText(doc.skin_author);

  uint64_t combined_pixels = 0;

  // Main background
  if (!scheme.has_background ||
      !lookup_asset(scheme.background_entry_index, &plan.background_asset_index)) {
    if (err_code)
      *err_code = "missing_scheme_asset";
    if (err_msg)
      *err_msg = "Selected scheme background asset was not decoded";
    return false;
  }
  const auto& bg_dim =
      asset_dims[static_cast<size_t>(plan.background_asset_index)];
  if (!ValidateNineSliceForBackground(
          scheme.bg_lh, scheme.bg_lv, bg_dim, "Background",
          &plan.background_mode, &plan.background_repeat_x,
          &plan.background_repeat_y, &plan.background_slice, err_code,
          err_msg)) {
    return false;
  }
  combined_pixels +=
      static_cast<uint64_t>(bg_dim.width) * static_cast<uint64_t>(bg_dim.height);

  // Split H2 preedit background
  if (scheme.has_preedit_background) {
    if (!lookup_asset(scheme.preedit_background_entry_index,
                      &plan.preedit_background_asset_index)) {
      if (err_code)
        *err_code = "missing_scheme_asset";
      if (err_msg)
        *err_msg = "Scheme_H2 preedit background asset was not decoded";
      return false;
    }
    const auto& pbg_dim =
        asset_dims[static_cast<size_t>(plan.preedit_background_asset_index)];
    if (!ValidateNineSliceForBackground(
            scheme.preedit_lh, scheme.preedit_lv, pbg_dim, "Preedit background",
            &plan.preedit_background_mode, &plan.preedit_background_repeat_x,
            &plan.preedit_background_repeat_y, &plan.preedit_background_slice,
            err_code, err_msg)) {
      return false;
    }
    combined_pixels += static_cast<uint64_t>(pbg_dim.width) *
                       static_cast<uint64_t>(pbg_dim.height);
  }

  // Active sprites (up to 4)
  std::vector<SsfPlanSpriteBinding> cand_sprites;
  std::vector<SsfPlanSpriteBinding> preedit_sprites;
  for (const auto& sp : scheme.sprites) {
    int asset_idx = -1;
    if (!lookup_asset(sp.archive_entry_index, &asset_idx)) {
      if (err_code)
        *err_code = "missing_scheme_asset";
      if (err_msg)
        *err_msg = "Selected illustration asset was not decoded";
      return false;
    }
    const auto& sp_dim = asset_dims[static_cast<size_t>(asset_idx)];
    combined_pixels +=
        static_cast<uint64_t>(sp_dim.width) * static_cast<uint64_t>(sp_dim.height);

    SsfPlanSpriteBinding pb;
    pb.asset_index = asset_idx;
    pb.anchor = sp.anchor;
    pb.pivot = sp.pivot;
    pb.offset_x = sp.offset_x;
    pb.offset_y = sp.offset_y;
    pb.scale_thousandths = sp.scale_thousandths;
    pb.z_order = sp.z_order;
    if (sp.center_overlap_warning && out_warnings) {
      out_warnings->push_back(
          "Illustration '" + WideToUtf8LossyForDiag(sp.source_ref) +
          "' is centered over candidate content and may overlap text.");
    }
    if (sp.is_preedit_panel)
      preedit_sprites.push_back(pb);
    else
      cand_sprites.push_back(pb);
    plan.sprites.push_back(pb);
  }

  if (combined_pixels > kSkinCombinedMaxPixels) {
    if (err_code)
      *err_code = "limit_exceeded";
    if (err_msg)
      *err_msg = "Combined active skin image pixels exceed 12,582,912 limit";
    return false;
  }

  // Font expression and nominal point size
  const int nominal_font_px = doc.has_font_size ? doc.font_size : 16;
  std::wstring font_expr;
  std::string font_err;
  if (!BuildSogouFontExpression(doc.font_en, doc.font_ch, &font_expr,
                                &font_err)) {
    if (err_code)
      *err_code = "invalid_font_expression";
    if (err_msg)
      *err_msg = font_err;
    return false;
  }

  // Row geometry and padding calculation (SPEC §4.5 & §4.7)
  const SsfMarginTuple& P = scheme.pinyin_marge;
  const SsfMarginTuple& C = scheme.zhongwen_marge;

  if (scheme.kind == SsfSchemeKind::kSchemeH2) {
    int p_res_l = 0, p_res_r = 0;
    if (plan.preedit_background_asset_index >= 0) {
      const int ph = static_cast<int>(
          asset_dims[static_cast<size_t>(plan.preedit_background_asset_index)]
              .height);
      const int pt = P.present ? P.top : 0;
      const int pb = (std::max)(pt + 1, ph - (P.present ? P.bottom : 0));
      ComputeSpriteInwardReservation(preedit_sprites, asset_dims, ph, pt, pb,
                                     &p_res_l, &p_res_r);
    }
    plan.preedit_background_padding = SkinInsets{
        (std::min)(kSkinPaddingMax, (std::max)(P.present ? P.left : 0, p_res_l)),
        P.present ? P.top : 0,
        (std::min)(kSkinPaddingMax,
                   (std::max)(P.present ? P.right : 0, p_res_r)),
        P.present ? P.bottom : 0,
    };

    int c_res_l = 0, c_res_r = 0;
    const int ch = static_cast<int>(bg_dim.height);
    const int ct = C.present ? C.top : 0;
    const int cb = (std::max)(ct + 1, ch - (C.present ? C.bottom : 0));
    ComputeSpriteInwardReservation(cand_sprites, asset_dims, ch, ct, cb,
                                   &c_res_l, &c_res_r);
    plan.background_padding = SkinInsets{
        (std::min)(kSkinPaddingMax, (std::max)(C.present ? C.left : 0, c_res_l)),
        C.present ? C.top : 0,
        (std::min)(kSkinPaddingMax,
                   (std::max)(C.present ? C.right : 0, c_res_r)),
        C.present ? C.bottom : 0,
    };
  } else {
    // Combined H1 / V1 single background
    const int base_l =
        (P.present && C.present)
            ? (std::min)(P.left, C.left)
            : (P.present ? P.left : (C.present ? C.left : 0));
    const int base_t = P.present ? P.top : (C.present ? C.top : 0);
    const int base_b = C.present ? C.bottom : (P.present ? P.bottom : 0);
    const int base_r =
        (std::max)(P.present ? P.right : 0, C.present ? C.right : 0);

    int res_l = 0;
    int res_r = 0;
    const int bh = static_cast<int>(bg_dim.height);
    const int text_top = base_t;
    const int text_bottom = (std::max)(text_top + 1, bh - base_b);
    ComputeSpriteInwardReservation(plan.sprites, asset_dims, bh, text_top,
                                   text_bottom, &res_l, &res_r);

    const int eff_l = (std::max)(base_l, res_l);
    const int eff_r = (std::max)(base_r, res_r);
    if ((eff_l > kSkinPaddingMax || eff_r > kSkinPaddingMax) && out_warnings) {
      out_warnings->push_back(
          "Foreground illustration reservation exceeded 512 DIP and was "
          "clamped to the maximum padding limit.");
    }
    plan.background_padding = SkinInsets{
        (std::min)(kSkinPaddingMax, eff_l),
        (std::min)(kSkinPaddingMax, base_t),
        (std::min)(kSkinPaddingMax, eff_r),
        (std::min)(kSkinPaddingMax, base_b),
    };
  }

  // Populate SkinLayoutOverrides (SPEC §4.5)
  SkinLayoutOverrides& lo = plan.layout;
  lo.inline_preedit = false;
  lo.mask |= kSkinLayoutInlinePreedit;
  lo.horizontal = (scheme.kind != SsfSchemeKind::kSchemeV1);
  lo.mask |= kSkinLayoutHorizontal;

  lo.margin_x = 0;
  lo.mask |= kSkinLayoutMarginX;
  lo.margin_y = 0;
  lo.mask |= kSkinLayoutMarginY;
  lo.hilite_padding_x = 0;
  lo.mask |= kSkinLayoutHilitePaddingX;
  lo.hilite_padding_y = 0;
  lo.mask |= kSkinLayoutHilitePaddingY;
  lo.hilite_spacing = 0;
  lo.mask |= kSkinLayoutHiliteSpacing;

  const int row_spacing =
      (P.present ? P.bottom : 0) + (C.present ? C.top : 0);
  if (row_spacing > kSkinLayoutSpacingMax) {
    if (err_code)
      *err_code = "invalid_scheme_geometry";
    if (err_msg)
      *err_msg = "Combined inter-row spacing exceeds 512 DIP limit";
    return false;
  }
  lo.spacing = row_spacing;
  lo.mask |= kSkinLayoutSpacing;

  lo.candidate_spacing = 25;
  lo.mask |= kSkinLayoutCandidateSpacing;

  lo.min_width = 0;
  lo.mask |= kSkinLayoutMinWidth;
  lo.min_height = 0;
  lo.mask |= kSkinLayoutMinHeight;
  lo.border = 0;
  lo.mask |= kSkinLayoutBorder;
  lo.round_corner = 0;
  lo.mask |= kSkinLayoutRoundCorner;
  lo.round_corner_ex = 0;
  lo.mask |= kSkinLayoutRoundCornerEx;
  lo.shadow_radius = 0;
  lo.mask |= kSkinLayoutShadowRadius;

  if (!font_expr.empty()) {
    lo.font_face = font_expr;
    lo.mask |= kSkinLayoutFontFace;
  }

  int font_pt = static_cast<int>(
      std::lround(static_cast<double>(nominal_font_px) * 72.0 / 96.0));
  font_pt =
      (std::max)(kSkinLayoutFontPointMin,
                 (std::min)(kSkinLayoutFontPointMax, font_pt));
  lo.font_point = font_pt;
  lo.mask |= kSkinLayoutFontPoint;

  lo.label_format = L"%s.";
  lo.mask |= kSkinLayoutLabelFormat;

  if (scheme.separator.present) {
    lo.separator_color = scheme.separator.abgr;
    lo.mask |= kSkinLayoutSeparatorColor;
    lo.separator_left = scheme.separator.left;
    lo.mask |= kSkinLayoutSeparatorLeft;
    lo.separator_right = scheme.separator.right;
    lo.mask |= kSkinLayoutSeparatorRight;
  }

  if (P.present || C.present) {
    lo.rows.present = true;
    lo.rows.preedit_margins =
        P.present ? SkinInsets{P.left, P.top, P.right, P.bottom} : SkinInsets{};
    lo.rows.candidate_margins =
        C.present ? SkinInsets{C.left, C.top, C.right, C.bottom} : SkinInsets{};
    lo.rows.font_size_px = nominal_font_px;
  }

  if (!IsValidSkinLayoutOverrides(lo)) {
    if (err_code)
      *err_code = "invalid_scheme_geometry";
    if (err_msg)
      *err_msg = "Normalized layout overrides failed validation";
    return false;
  }

  // Color mapping (SPEC §4.6): Sogou BGR -> Hare ABGR, transparent chrome.
  static constexpr const char* kTransparentChromeKeys[] = {
      "back_color",
      "border_color",
      "shadow_color",
      "hilited_back_color",
      "hilited_shadow_color",
      "candidate_back_color",
      "candidate_border_color",
      "candidate_shadow_color",
      "hilited_candidate_back_color",
      "hilited_candidate_border_color",
      "hilited_candidate_shadow_color",
      "hilited_mark_color",
  };
  for (const char* k : kTransparentChromeKeys) {
    SetColorOverride(&plan.colors, k, 0x00000000u);
  }
  if (doc.has_pinyin_color) {
    SetColorOverride(&plan.colors, "text_color", doc.pinyin_color_abgr);
    SetColorOverride(&plan.colors, "hilited_text_color", doc.pinyin_color_abgr);
  }
  if (doc.has_zhongwen_first_color) {
    SetColorOverride(&plan.colors, "hilited_candidate_text_color",
                     doc.zhongwen_first_color_abgr);
    SetColorOverride(&plan.colors, "hilited_label_color",
                     doc.zhongwen_first_color_abgr);
  }
  if (doc.has_zhongwen_color) {
    SetColorOverride(&plan.colors, "candidate_text_color",
                     doc.zhongwen_color_abgr);
    SetColorOverride(&plan.colors, "label_color", doc.zhongwen_color_abgr);
    SetColorOverride(&plan.colors, "prevpage_color", doc.zhongwen_color_abgr);
    SetColorOverride(&plan.colors, "nextpage_color", doc.zhongwen_color_abgr);
  }
  if (doc.has_comphint_color) {
    SetColorOverride(&plan.colors, "comment_text_color",
                     doc.comphint_color_abgr);
    SetColorOverride(&plan.colors, "hilited_comment_text_color",
                     doc.comphint_color_abgr);
  }

  *out_plan = std::move(plan);
  return true;
}

}  // namespace weasel
