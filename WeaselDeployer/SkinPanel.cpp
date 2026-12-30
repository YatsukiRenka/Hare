// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SkinPanel.h"

#include "../RimeWithWeasel/SkinConfig.h"
#include <WeaselUI.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <set>
#include <sstream>
#include <thread>
#include <utility>

namespace hare {
namespace {

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

std::string WideToUtf8(const std::wstring& w) {
  if (w.empty())
    return {};
  const int needed = WideCharToMultiByte(
      CP_UTF8, WC_ERR_INVALID_CHARS, w.data(), static_cast<int>(w.size()),
      nullptr, 0, nullptr, nullptr);
  if (needed <= 0)
    return {};
  std::string out(static_cast<size_t>(needed), '\0');
  const int written = WideCharToMultiByte(
      CP_UTF8, WC_ERR_INVALID_CHARS, w.data(), static_cast<int>(w.size()),
      &out[0], needed, nullptr, nullptr);
  if (written != needed)
    return {};
  return out;
}

bool Utf8ToWideStrict(const std::string& u8, std::wstring* out) {
  if (!out)
    return false;
  out->clear();
  if (u8.empty())
    return true;
  if (u8.size() > static_cast<size_t>((std::numeric_limits<int>::max)()))
    return false;
  for (char c : u8) {
    if (c == '\0')
      return false;
  }
  const int needed = MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, u8.data(), static_cast<int>(u8.size()),
      nullptr, 0);
  if (needed <= 0)
    return false;
  std::wstring w(static_cast<size_t>(needed), L'\0');
  const int written = MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, u8.data(), static_cast<int>(u8.size()),
      &w[0], needed);
  if (written != needed)
    return false;
  *out = std::move(w);
  return true;
}

std::wstring AsciiToWide(const std::string& s) {
  std::wstring out;
  out.reserve(s.size());
  for (char c : s)
    out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
  return out;
}

bool WideToAsciiStrict(const std::wstring& w, std::string* out) {
  if (!out)
    return false;
  out->clear();
  out->reserve(w.size());
  for (wchar_t c : w) {
    if (c == 0 || c > 0x7F)
      return false;
    out->push_back(static_cast<char>(c));
  }
  return true;
}

std::string PercentEncodeUtf8(const std::string& bytes) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(bytes.size());
  for (unsigned char c : bytes) {
    const bool unreserved =
        (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
    if (unreserved) {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(kHex[(c >> 4) & 0x0F]);
      out.push_back(kHex[c & 0x0F]);
    }
  }
  return out;
}

int HexDigit(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

bool PercentDecodeStrict(const std::wstring& raw_wire, std::string* out_utf8) {
  if (!out_utf8)
    return false;
  out_utf8->clear();
  out_utf8->reserve(raw_wire.size());
  for (size_t i = 0; i < raw_wire.size(); ++i) {
    const wchar_t wc = raw_wire[i];
    if (wc <= 0x1F || wc >= 0x7F)
      return false;
    const char c = static_cast<char>(wc);
    if (c == '%') {
      if (i + 2 >= raw_wire.size())
        return false;
      const wchar_t w1 = raw_wire[i + 1];
      const wchar_t w2 = raw_wire[i + 2];
      if (w1 >= 0x7F || w2 >= 0x7F)
        return false;
      const int hi = HexDigit(static_cast<char>(w1));
      const int lo = HexDigit(static_cast<char>(w2));
      if (hi < 0 || lo < 0)
        return false;
      const unsigned char b = static_cast<unsigned char>((hi << 4) | lo);
      if (b == 0)
        return false;
      out_utf8->push_back(static_cast<char>(b));
      i += 2;
    } else {
      out_utf8->push_back(c);
    }
  }
  return true;
}

bool IsValidWireKey(const std::wstring& key) {
  if (key.empty() || key.size() > 64u)
    return false;
  for (wchar_t c : key) {
    const bool ok = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
                    (c >= L'0' && c <= L'9') || c == L'_' || c == L'.' ||
                    c == L'-';
    if (!ok)
      return false;
  }
  return true;
}

bool ParseUint64Strict(const std::wstring& text, uint64_t* out) {
  if (!out || text.empty() || text.size() > 20u)
    return false;
  uint64_t val = 0;
  for (wchar_t c : text) {
    if (c < L'0' || c > L'9')
      return false;
    const uint64_t digit = static_cast<uint64_t>(c - L'0');
    if (val > ((std::numeric_limits<uint64_t>::max)() - digit) / 10ULL)
      return false;
    val = val * 10ULL + digit;
  }
  *out = val;
  return true;
}

bool ParseIntRangeStrict(const std::wstring& text,
                         int min_val,
                         int max_val,
                         int* out) {
  if (!out || text.empty() || text.size() > 12u)
    return false;
  size_t idx = 0;
  bool neg = false;
  if (text[0] == L'-') {
    neg = true;
    idx = 1;
  }
  if (idx >= text.size())
    return false;
  int64_t val = 0;
  for (; idx < text.size(); ++idx) {
    const wchar_t c = text[idx];
    if (c < L'0' || c > L'9')
      return false;
    val = val * 10 + (c - L'0');
    if (val > 10000000LL)
      return false;
  }
  if (neg)
    val = -val;
  if (val < min_val || val > max_val)
    return false;
  *out = static_cast<int>(val);
  return true;
}

bool ParseScaleToThousandthsStrict(const std::wstring& text, int* out) {
  if (!out || text.empty() || text.size() > 16u)
    return false;
  std::string ascii;
  if (!WideToAsciiStrict(text, &ascii))
    return false;
  for (char c : ascii) {
    if (!((c >= '0' && c <= '9') || c == '.'))
      return false;
  }
  char* end = nullptr;
  const double v = std::strtod(ascii.c_str(), &end);
  if (!end || *end != '\0' || !std::isfinite(v))
    return false;
  if (v < weasel::kSkinScaleMin - 1e-6 || v > weasel::kSkinScaleMax + 1e-6)
    return false;
  const int t = static_cast<int>(std::llround(v * 1000.0));
  if (t < weasel::kSkinScaleThousandthsMin ||
      t > weasel::kSkinScaleThousandthsMax)
    return false;
  *out = t;
  return true;
}

std::wstring FormatScaleDecimal(int thousandths) {
  wchar_t buf[32] = {};
  const int whole = thousandths / 1000;
  const int frac = thousandths % 1000;
  swprintf_s(buf, L"%d.%03d", whole, frac);
  std::wstring s(buf);
  while (s.size() > 3 && s.back() == L'0' && s[s.size() - 2] != L'.') {
    s.pop_back();
  }
  return s;
}

bool ParseBgMode(const std::wstring& text, weasel::SkinBgMode* out) {
  if (!out)
    return false;
  if (text == L"stretch") {
    *out = weasel::SkinBgMode::Stretch;
    return true;
  }
  if (text == L"nine_slice") {
    *out = weasel::SkinBgMode::NineSlice;
    return true;
  }
  return false;
}

const wchar_t* BgModeWireName(weasel::SkinBgMode m) {
  return m == weasel::SkinBgMode::NineSlice ? L"nine_slice" : L"stretch";
}

bool ParseAnchor(const std::wstring& text, weasel::SkinAnchor* out) {
  if (!out)
    return false;
  if (text == L"top_left") {
    *out = weasel::SkinAnchor::TopLeft;
    return true;
  }
  if (text == L"top") {
    *out = weasel::SkinAnchor::Top;
    return true;
  }
  if (text == L"top_right") {
    *out = weasel::SkinAnchor::TopRight;
    return true;
  }
  if (text == L"left") {
    *out = weasel::SkinAnchor::Left;
    return true;
  }
  if (text == L"center") {
    *out = weasel::SkinAnchor::Center;
    return true;
  }
  if (text == L"right") {
    *out = weasel::SkinAnchor::Right;
    return true;
  }
  if (text == L"bottom_left") {
    *out = weasel::SkinAnchor::BottomLeft;
    return true;
  }
  if (text == L"bottom") {
    *out = weasel::SkinAnchor::Bottom;
    return true;
  }
  if (text == L"bottom_right") {
    *out = weasel::SkinAnchor::BottomRight;
    return true;
  }
  return false;
}

const wchar_t* AnchorWireName(weasel::SkinAnchor a) {
  switch (a) {
    case weasel::SkinAnchor::TopLeft:
      return L"top_left";
    case weasel::SkinAnchor::Top:
      return L"top";
    case weasel::SkinAnchor::TopRight:
      return L"top_right";
    case weasel::SkinAnchor::Left:
      return L"left";
    case weasel::SkinAnchor::Center:
      return L"center";
    case weasel::SkinAnchor::Right:
      return L"right";
    case weasel::SkinAnchor::BottomLeft:
      return L"bottom_left";
    case weasel::SkinAnchor::Bottom:
      return L"bottom";
    case weasel::SkinAnchor::BottomRight:
      return L"bottom_right";
  }
  return L"top_right";
}

bool ParseZOrder(const std::wstring& text, weasel::SkinSpriteZOrder* out) {
  if (!out)
    return false;
  if (text == L"behind_text") {
    *out = weasel::SkinSpriteZOrder::BehindText;
    return true;
  }
  if (text == L"foreground") {
    *out = weasel::SkinSpriteZOrder::Foreground;
    return true;
  }
  return false;
}

const wchar_t* ZOrderWireName(weasel::SkinSpriteZOrder z) {
  return z == weasel::SkinSpriteZOrder::Foreground ? L"foreground"
                                                   : L"behind_text";
}

const std::set<std::wstring>& DraftParamFieldAllowlist() {
  static const std::set<std::wstring> kSet = {
      L"name",        L"author",      L"l_bg_asset",  L"l_bg_mode",
      L"l_bg_sl",     L"l_bg_st",     L"l_bg_sr",     L"l_bg_sb",
      L"l_bg_pl",     L"l_bg_pt",     L"l_bg_pr",     L"l_bg_pb",
      L"l_sp_asset",  L"l_sp_anchor", L"l_sp_pivot",  L"l_sp_ox",
      L"l_sp_oy",     L"l_sp_scale",  L"l_sp_z",      L"d_bg_asset",
      L"d_bg_mode",   L"d_bg_sl",     L"d_bg_st",     L"d_bg_sr",
      L"d_bg_sb",     L"d_bg_pl",     L"d_bg_pt",     L"d_bg_pr",
      L"d_bg_pb",     L"d_sp_asset",  L"d_sp_anchor", L"d_sp_pivot",
      L"d_sp_ox",     L"d_sp_oy",     L"d_sp_scale",  L"d_sp_z",
  };
  return kSet;
}

std::wstring FieldOrEmpty(const SkinFields& fields, const wchar_t* key) {
  const auto it = fields.find(key);
  return it == fields.end() ? std::wstring() : it->second;
}

bool HasField(const SkinFields& fields, const wchar_t* key) {
  return fields.find(key) != fields.end();
}

size_t CountCodePoints(const std::wstring& text) {
  size_t count = 0;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] >= 0xD800 && text[i] <= 0xDBFF && i + 1 < text.size() &&
        text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF) {
      ++i;
    }
    ++count;
  }
  return count;
}

std::wstring ToLowerExtension(const fs::path& p) {
  std::wstring ext = p.extension().wstring();
  for (wchar_t& c : ext) {
    if (c >= L'A' && c <= L'Z')
      c = static_cast<wchar_t>(c - L'A' + L'a');
  }
  return ext;
}

struct BusyReleaseGuard {
  std::function<void(bool)> set_busy;
  ~BusyReleaseGuard() {
    if (set_busy)
      set_busy(false);
  }
};

bool SkinColorsEqual(const weasel::SkinColorOverrides& a,
                     const weasel::SkinColorOverrides& b) {
  if (a.mask != b.mask)
    return false;
  for (size_t i = 0; i < weasel::kSkinColorCount; ++i) {
    if ((a.mask & (1u << i)) && a.colors[i] != b.colors[i])
      return false;
  }
  return true;
}

uint64_t EffectiveAssetContentRevision(const weasel::SkinDraftAsset* asset) {
  if (!asset)
    return 0;
  if (asset->content_revision != 0)
    return asset->content_revision;
  return weasel::ComputeAssetContentRevision(asset->png_bytes);
}

// Directory-scoped ISkinAssetProvider for catalog thumbnail rendering that
// honors explicit user_dir / shared_dir without touching live system paths.
class DirectorySkinAssetProvider final : public weasel::ISkinAssetProvider {
 public:
  DirectorySkinAssetProvider(fs::path user_dir, fs::path shared_dir)
      : user_dir_(std::move(user_dir)), shared_dir_(std::move(shared_dir)) {}

  bool LoadAssetBytes(const weasel::SkinAssetRef& asset,
                      std::vector<uint8_t>* out_bytes,
                      std::string* error_detail) override {
    if (!out_bytes)
      return false;
    const fs::path& root =
        (asset.root == weasel::SkinRootKind::Shared) ? shared_dir_ : user_dir_;
    weasel::SafeFileMetadata meta;
    std::string raw;
    if (!weasel::ReadSafeSkinFile(root, asset.skin_id, asset.filename,
                                  weasel::kSkinImageMaxFileBytes, &meta, &raw,
                                  error_detail)) {
      return false;
    }
    out_bytes->assign(raw.begin(), raw.end());
    return true;
  }

 private:
  fs::path user_dir_;
  fs::path shared_dir_;
};

const weasel::SkinDraftAsset* FindDraftAssetById(
    const weasel::SkinDraft& draft,
    const std::string& asset_id) {
  for (const auto& a : draft.assets) {
    if (a.asset_id == asset_id)
      return &a;
  }
  return nullptr;
}

const weasel::SkinDraftAsset* FindDraftAssetByFilename(
    const weasel::SkinDraft& draft,
    const std::wstring& filename) {
  for (const auto& a : draft.assets) {
    if (a.filename == filename)
      return &a;
  }
  return nullptr;
}

std::string AssetIdForFilename(const weasel::SkinDraft& draft,
                               const std::wstring& filename) {
  if (filename.empty())
    return {};
  const auto* a = FindDraftAssetByFilename(draft, filename);
  return a ? a->asset_id : std::string();
}

std::string MakeUniqueDraftAssetId(const weasel::SkinDraft& draft) {
  std::set<std::string> used;
  for (const auto& a : draft.assets) {
    used.insert(a.asset_id);
  }
  for (size_t i = 1; i < 10000; ++i) {
    std::string id = "asset-" + std::to_string(i);
    if (used.find(id) == used.end())
      return id;
  }
  return "asset-extra";
}

weasel::UIStyle MakeFallbackPreviewStyle(bool dark_theme) {
  weasel::UIStyle s;
  s.font_face = L"Microsoft YaHei UI";
  s.label_font_face = L"Microsoft YaHei UI";
  s.comment_font_face = L"Microsoft YaHei UI";
  s.font_point = 13;
  s.label_font_point = 12;
  s.comment_font_point = 11;
  s.layout_type = weasel::UIStyle::LAYOUT_VERTICAL;
  s.margin_x = 12;
  s.margin_y = 10;
  s.spacing = 8;
  s.candidate_spacing = 6;
  s.hilite_spacing = 4;
  s.hilite_padding_x = 6;
  s.hilite_padding_y = 3;
  s.round_corner = 6;
  s.round_corner_ex = 8;
  s.border = 1;
  s.shadow_radius = 4;
  s.shadow_offset_y = 2;
  s.client_caps |= weasel::INLINE_PREEDIT_CAPABLE;
  if (dark_theme) {
    s.back_color = static_cast<int>(0xFF282224u);
    s.border_color = static_cast<int>(0xFF4C4348u);
    s.shadow_color = static_cast<int>(0x55000000u);
    s.text_color = static_cast<int>(0xFFEEE4E8u);
    s.candidate_text_color = static_cast<int>(0xFFEEE4E8u);
    s.label_text_color = static_cast<int>(0xFFB8AEC0u);
    s.comment_text_color = static_cast<int>(0xFFA29DAFu);
    s.hilited_text_color = static_cast<int>(0xFFFFFFFFu);
    s.hilited_back_color = static_cast<int>(0xFF4A3B5Au);
    s.hilited_candidate_text_color = static_cast<int>(0xFFFFFFFFu);
    s.hilited_candidate_back_color = static_cast<int>(0xFF6B4EA8u);
    s.hilited_label_text_color = static_cast<int>(0xFFE8E0F8u);
    s.hilited_comment_text_color = static_cast<int>(0xFFD8D0E8u);
    s.prevpage_color = static_cast<int>(0xFFB8AEC0u);
    s.nextpage_color = static_cast<int>(0xFFB8AEC0u);
  } else {
    s.back_color = static_cast<int>(0xFFFCF8FAu);
    s.border_color = static_cast<int>(0xFFE3D9DCu);
    s.shadow_color = static_cast<int>(0x33000000u);
    s.text_color = static_cast<int>(0xFF322329u);
    s.candidate_text_color = static_cast<int>(0xFF322329u);
    s.label_text_color = static_cast<int>(0xFF665B5Fu);
    s.comment_text_color = static_cast<int>(0xFF7A7075u);
    s.hilited_text_color = static_cast<int>(0xFF2D1721u);
    s.hilited_back_color = static_cast<int>(0xFFF4E4ECu);
    s.hilited_candidate_text_color = static_cast<int>(0xFFFFFFFFu);
    s.hilited_candidate_back_color = static_cast<int>(0xFFA84E6Bu);
    s.hilited_label_text_color = static_cast<int>(0xFFF0E8FCu);
    s.hilited_comment_text_color = static_cast<int>(0xFFE8DCF8u);
    s.prevpage_color = static_cast<int>(0xFF665B5Fu);
    s.nextpage_color = static_cast<int>(0xFF665B5Fu);
  }
  return s;
}

}  // namespace

bool ParseSkinMessageStrict(const std::wstring& message,
                            std::wstring* out_verb,
                            SkinFields* out_fields,
                            std::string* out_error,
                            size_t max_message_chars,
                            size_t max_field_chars) {
  if (!out_verb || !out_fields)
    return false;
  out_verb->clear();
  out_fields->clear();

  if (message.empty() || message.size() > max_message_chars) {
    if (out_error)
      *out_error = "Message empty or exceeds maximum length";
    return false;
  }

  const size_t first_sep = message.find(kSkinWireSeparator);
  const std::wstring verb = message.substr(0, first_sep);
  if (!IsValidWireKey(verb)) {
    if (out_error)
      *out_error = "Invalid message verb";
    return false;
  }

  size_t pos = first_sep;
  size_t count = 0;
  while (pos != std::wstring::npos) {
    const size_t next_sep = message.find(kSkinWireSeparator, pos + 1);
    const std::wstring pair = message.substr(
        pos + 1, next_sep == std::wstring::npos ? std::wstring::npos
                                                : next_sep - pos - 1);
    ++count;
    if (count > kSkinWireMaxFields) {
      if (out_error)
        *out_error = "Too many message fields";
      return false;
    }
    const size_t eq = pair.find(L'=');
    if (eq == std::wstring::npos || eq == 0) {
      if (out_error)
        *out_error = "Malformed key=value field";
      return false;
    }
    const std::wstring key = pair.substr(0, eq);
    const std::wstring raw_val = pair.substr(eq + 1);
    if (!IsValidWireKey(key)) {
      if (out_error)
        *out_error = "Invalid field key";
      return false;
    }
    if (raw_val.size() > max_field_chars) {
      if (out_error)
        *out_error = "Field value exceeds size limit";
      return false;
    }
    if (out_fields->find(key) != out_fields->end()) {
      if (out_error)
        *out_error = "Duplicate key in skin message";
      return false;
    }

    std::string decoded_utf8;
    if (!PercentDecodeStrict(raw_val, &decoded_utf8)) {
      if (out_error)
        *out_error = "Malformed percent-encoding in field value";
      return false;
    }
    std::wstring decoded_wide;
    if (!Utf8ToWideStrict(decoded_utf8, &decoded_wide)) {
      if (out_error)
        *out_error = "Invalid UTF-8 in field value";
      return false;
    }
    (*out_fields)[key] = std::move(decoded_wide);
    pos = next_sep;
  }

  *out_verb = verb;
  return true;
}

bool ValidateSkinVerbFields(const std::wstring& verb,
                            const SkinFields& fields,
                            std::string* out_error) {
  static const std::set<std::wstring> kListAllowed = {L"request", L"page",
                                                      L"page_size"};
  static const std::set<std::wstring> kOpenAllowed = {L"request", L"id",
                                                      L"copy", L"new"};
  static const std::set<std::wstring> kImportAllowed = {
      L"request", L"source", L"mode", L"variant", L"draft", L"revision"};
  static const std::set<std::wstring> kClearAllowed = {L"request"};
  static const std::set<std::wstring> kDiscardAllowed = {L"request", L"draft",
                                                         L"revision"};

  const auto is_draft_param = [](const std::wstring& k) {
    return DraftParamFieldAllowlist().count(k) != 0;
  };

  auto check_set = [&](const std::set<std::wstring>& allowed,
                       bool allow_draft_params) -> bool {
    for (const auto& kv : fields) {
      if (allowed.count(kv.first) == 0 &&
          (!allow_draft_params || !is_draft_param(kv.first))) {
        if (out_error)
          *out_error = "Disallowed field for verb";
        return false;
      }
    }
    return true;
  };

  // Every page->host skin message requires a positive bounded request ID.
  uint64_t req_id = 0;
  if (!HasField(fields, L"request") ||
      !ParseUint64Strict(FieldOrEmpty(fields, L"request"), &req_id) ||
      req_id == 0) {
    if (out_error)
      *out_error = "Missing or invalid numeric request ID";
    return false;
  }

  if (verb == L"skin.list")
    return check_set(kListAllowed, false);
  if (verb == L"skin.open")
    return check_set(kOpenAllowed, false);
  if (verb == L"skin.import")
    return check_set(kImportAllowed, false);
  if (verb == L"skin.clear")
    return check_set(kClearAllowed, false);
  if (verb == L"skin.discard")
    return check_set(kDiscardAllowed, false);

  if (verb == L"skin.preview") {
    static const std::set<std::wstring> kPreviewCore = {
        L"request", L"draft", L"revision", L"preview_theme", L"dpi"};
    return check_set(kPreviewCore, true);
  }
  if (verb == L"skin.save") {
    static const std::set<std::wstring> kSaveCore = {L"request", L"draft",
                                                     L"revision"};
    return check_set(kSaveCore, true);
  }
  if (verb == L"skin.apply") {
    static const std::set<std::wstring> kApplyCore = {
        L"request", L"id", L"save", L"draft", L"revision"};
    return check_set(kApplyCore, true);
  }

  if (out_error)
    *out_error = "Unknown skin message verb";
  return false;
}

std::wstring EncodeSkinMessage(const std::wstring& verb,
                               const SkinFields& fields) {
  std::wstring out = verb;
  for (const auto& kv : fields) {
    const std::string encoded = PercentEncodeUtf8(WideToUtf8(kv.second));
    out.push_back(kSkinWireSeparator);
    out.append(kv.first);
    out.push_back(L'=');
    out.append(encoded.begin(), encoded.end());
  }
  return out;
}

std::string EncodeBase64Url(const uint8_t* data, size_t size) {
  static constexpr char kAlphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  if (!data || size == 0)
    return {};
  std::string out;
  out.reserve(((size + 2u) / 3u) * 4u);
  size_t i = 0;
  while (i + 3u <= size) {
    const uint32_t triple = (static_cast<uint32_t>(data[i]) << 16) |
                            (static_cast<uint32_t>(data[i + 1]) << 8) |
                            static_cast<uint32_t>(data[i + 2]);
    out.push_back(kAlphabet[(triple >> 18) & 0x3Fu]);
    out.push_back(kAlphabet[(triple >> 12) & 0x3Fu]);
    out.push_back(kAlphabet[(triple >> 6) & 0x3Fu]);
    out.push_back(kAlphabet[triple & 0x3Fu]);
    i += 3u;
  }
  const size_t rem = size - i;
  if (rem == 1u) {
    const uint32_t v = static_cast<uint32_t>(data[i]) << 16;
    out.push_back(kAlphabet[(v >> 18) & 0x3Fu]);
    out.push_back(kAlphabet[(v >> 12) & 0x3Fu]);
  } else if (rem == 2u) {
    const uint32_t v = (static_cast<uint32_t>(data[i]) << 16) |
                       (static_cast<uint32_t>(data[i + 1]) << 8);
    out.push_back(kAlphabet[(v >> 18) & 0x3Fu]);
    out.push_back(kAlphabet[(v >> 12) & 0x3Fu]);
    out.push_back(kAlphabet[(v >> 6) & 0x3Fu]);
  }
  return out;
}

bool DecodeBase64Url(const std::string& encoded, std::vector<uint8_t>* out) {
  if (!out)
    return false;
  out->clear();
  if (encoded.empty())
    return true;
  if ((encoded.size() % 4u) == 1u)
    return false;

  auto val = [](char c) -> int {
    if (c >= 'A' && c <= 'Z')
      return c - 'A';
    if (c >= 'a' && c <= 'z')
      return c - 'a' + 26;
    if (c >= '0' && c <= '9')
      return c - '0' + 52;
    if (c == '-')
      return 62;
    if (c == '_')
      return 63;
    return -1;
  };

  out->reserve((encoded.size() * 3u) / 4u);
  size_t i = 0;
  while (i + 4u <= encoded.size()) {
    const int a = val(encoded[i]);
    const int b = val(encoded[i + 1]);
    const int c = val(encoded[i + 2]);
    const int d = val(encoded[i + 3]);
    if (a < 0 || b < 0 || c < 0 || d < 0) {
      out->clear();
      return false;
    }
    const uint32_t t = (static_cast<uint32_t>(a) << 18) |
                       (static_cast<uint32_t>(b) << 12) |
                       (static_cast<uint32_t>(c) << 6) |
                       static_cast<uint32_t>(d);
    out->push_back(static_cast<uint8_t>((t >> 16) & 0xFFu));
    out->push_back(static_cast<uint8_t>((t >> 8) & 0xFFu));
    out->push_back(static_cast<uint8_t>(t & 0xFFu));
    i += 4u;
  }

  const size_t rem = encoded.size() - i;
  if (rem == 2u) {
    const int a = val(encoded[i]);
    const int b = val(encoded[i + 1]);
    if (a < 0 || b < 0 || (b & 0x0F) != 0) {
      out->clear();
      return false;
    }
    out->push_back(static_cast<uint8_t>((a << 2) | (b >> 4)));
  } else if (rem == 3u) {
    const int a = val(encoded[i]);
    const int b = val(encoded[i + 1]);
    const int c = val(encoded[i + 2]);
    if (a < 0 || b < 0 || c < 0 || (c & 0x03) != 0) {
      out->clear();
      return false;
    }
    out->push_back(static_cast<uint8_t>((a << 2) | (b >> 4)));
    out->push_back(static_cast<uint8_t>(((b & 0x0F) << 4) | (c >> 2)));
  }
  return true;
}

bool AssembleSettingsPageHtml(const std::string& shell_html,
                              const std::string& skin_css,
                              const std::string& skin_html,
                              const std::string& skin_js,
                              std::string* out_html) {
  if (!out_html)
    return false;
  out_html->clear();

  static constexpr const char* kCssMarker = "/* __SKIN_PANEL_CSS__ */";
  static constexpr const char* kHtmlMarker = "<!-- __SKIN_PANEL_HTML__ -->";
  static constexpr const char* kJsMarker = "/* __SKIN_PANEL_JS__ */";

  std::string result = shell_html;
  auto replace_once = [&](const char* marker,
                          const std::string& replacement) -> bool {
    const size_t pos = result.find(marker);
    if (pos == std::string::npos)
      return false;
    if (result.find(marker, pos + std::strlen(marker)) != std::string::npos)
      return false;
    result.replace(pos, std::strlen(marker), replacement);
    return true;
  };

  if (!replace_once(kCssMarker, skin_css) ||
      !replace_once(kHtmlMarker, skin_html) ||
      !replace_once(kJsMarker, skin_js)) {
    return false;
  }

  *out_html = std::move(result);
  return true;
}

bool BuildPreviewFrameMessages(uint64_t request_id,
                               const std::string& draft_id,
                               uint64_t revision,
                               uint64_t frame_id,
                               const weasel::PreviewResult& result,
                               bool has_image,
                               std::vector<std::wstring>* out_messages) {
  if (!out_messages)
    return false;
  out_messages->clear();

  const size_t raw_bytes = result.png_bytes.size();
  const size_t encoded_est = ((raw_bytes + 2u) / 3u) * 4u;
  if (encoded_est > kSkinFrameMaxEncodedBytes) {
    return false;
  }

  SkinFields frame;
  frame[L"request"] = std::to_wstring(request_id);
  frame[L"draft"] = AsciiToWide(draft_id);
  frame[L"revision"] = std::to_wstring(revision);
  frame[L"frame_id"] = std::to_wstring(frame_id);
  frame[L"has_image"] = has_image ? L"1" : L"0";
  frame[L"skin_applied"] = result.skin_applied ? L"1" : L"0";
  frame[L"fallback"] = (has_image && !result.skin_applied) ? L"1" : L"0";
  frame[L"width"] = std::to_wstring(result.width);
  frame[L"height"] = std::to_wstring(result.height);
  frame[L"dpi"] = std::to_wstring(result.effective_dpi);
  frame[L"body_l"] = std::to_wstring(result.padded_body_rect.left);
  frame[L"body_t"] = std::to_wstring(result.padded_body_rect.top);
  frame[L"body_r"] = std::to_wstring(result.padded_body_rect.right);
  frame[L"body_b"] = std::to_wstring(result.padded_body_rect.bottom);
  frame[L"orig_l"] = std::to_wstring(result.original_body_rect.left);
  frame[L"orig_t"] = std::to_wstring(result.original_body_rect.top);
  frame[L"orig_r"] = std::to_wstring(result.original_body_rect.right);
  frame[L"orig_b"] = std::to_wstring(result.original_body_rect.bottom);
  const bool has_sprite_rect =
      result.sprite_rect.right > result.sprite_rect.left &&
      result.sprite_rect.bottom > result.sprite_rect.top;
  frame[L"has_sprite"] = has_sprite_rect ? L"1" : L"0";
  frame[L"sp_l"] = std::to_wstring(result.sprite_rect.left);
  frame[L"sp_t"] = std::to_wstring(result.sprite_rect.top);
  frame[L"sp_r"] = std::to_wstring(result.sprite_rect.right);
  frame[L"sp_b"] = std::to_wstring(result.sprite_rect.bottom);
  frame[L"tx"] = std::to_wstring(result.translation.x);
  frame[L"ty"] = std::to_wstring(result.translation.y);
  frame[L"byte_length"] = std::to_wstring(raw_bytes);

  if (raw_bytes <= kSkinFrameInlineMaxBytes) {
    frame[L"chunked"] = L"0";
    frame[L"part_count"] = L"0";
    if (raw_bytes > 0) {
      frame[L"png"] = AsciiToWide(
          EncodeBase64Url(result.png_bytes.data(), result.png_bytes.size()));
    }
    out_messages->push_back(EncodeSkinMessage(L"skin.frame", frame));
    return true;
  }

  const size_t part_count =
      (raw_bytes + kSkinFrameChunkRawBytes - 1u) / kSkinFrameChunkRawBytes;
  if (part_count == 0 || part_count > 64u) {
    return false;
  }

  frame[L"chunked"] = L"1";
  frame[L"part_count"] = std::to_wstring(part_count);
  out_messages->push_back(EncodeSkinMessage(L"skin.frame", frame));

  for (size_t idx = 0; idx < part_count; ++idx) {
    const size_t offset = idx * kSkinFrameChunkRawBytes;
    const size_t len =
        (std::min)(kSkinFrameChunkRawBytes, raw_bytes - offset);
    SkinFields part;
    part[L"request"] = std::to_wstring(request_id);
    part[L"draft"] = AsciiToWide(draft_id);
    part[L"revision"] = std::to_wstring(revision);
    part[L"frame_id"] = std::to_wstring(frame_id);
    part[L"index"] = std::to_wstring(idx);
    part[L"count"] = std::to_wstring(part_count);
    part[L"total_bytes"] = std::to_wstring(raw_bytes);
    part[L"data"] =
        AsciiToWide(EncodeBase64Url(result.png_bytes.data() + offset, len));
    out_messages->push_back(EncodeSkinMessage(L"skin.frame_part", part));
  }
  return true;
}

const wchar_t* MapSkinImportErrorCode(const std::string& ec) {
  if (ec == "invalid_archive" || ec == "corrupt_central_directory" ||
      ec == "missing_skin_ini" || ec == "invalid_skin_ini_encoding" ||
      ec == "extract_failed" || ec == "size_mismatch" ||
      ec == "encrypted_entry" || ec == "inconsistent_enclosing_dir") {
    return L"skin_import_invalid_archive";
  }
  if (ec == "unsafe_entry_path" || ec == "path_collision" ||
      ec == "symlink_entry" || ec == "embedded_nul" || ec == "unsafe_file" ||
      ec == "not_regular_file" || ec == "invalid_filename_encoding") {
    return L"skin_import_unsafe_path";
  }
  if (ec == "archive_size_invalid" || ec == "entry_count_invalid" ||
      ec == "entry_name_too_long" || ec == "entry_name_truncated" ||
      ec == "entry_too_large" || ec == "archive_expansion_too_large" ||
      ec == "aggregate_expansion_exceeded" || ec == "skin_ini_too_large" ||
      ec == "too_many_images" || ec == "image_dimensions_exceeded" ||
      ec == "size_out_of_range") {
    return L"skin_import_limit_exceeded";
  }
  if (ec == "no_images") {
    return L"skin_import_no_images";
  }
  if (ec == "unsupported_compression" || ec == "unsupported_image_format" ||
      ec == "animated_image_not_supported" || ec == "invalid_image" ||
      ec == "invalid_image_input") {
    return L"skin_import_unsupported_format";
  }
  return L"skin_import_invalid_archive";
}

const wchar_t* MapSkinDeployStatusCode(weasel::SkinDeployStatus status,
                                       bool is_clear,
                                       const wchar_t** out_level) {
  auto set_level = [&](const wchar_t* lvl) {
    if (out_level)
      *out_level = lvl;
  };
  switch (status) {
    case weasel::SkinDeployStatus::kOk:
      set_level(L"ok");
      return is_clear ? L"skin_cleared" : L"skin_applied";
    case weasel::SkinDeployStatus::kSavedPendingReload:
      set_level(L"warn");
      return L"skin_saved_pending_reload";
    case weasel::SkinDeployStatus::kBusy:
      set_level(L"error");
      return L"skin_busy";
    case weasel::SkinDeployStatus::kConflict:
      set_level(L"error");
      return L"skin_conflict";
    case weasel::SkinDeployStatus::kInvalidInput:
      set_level(L"error");
      return L"skin_invalid_draft";
    case weasel::SkinDeployStatus::kUnsupportedYaml:
      set_level(L"error");
      return L"skin_yaml_unsupported";
    case weasel::SkinDeployStatus::kRecoveryRequired:
      set_level(L"error");
      return L"skin_rollback_required";
    case weasel::SkinDeployStatus::kDeployFailedRolledBack:
    default:
      set_level(L"error");
      return L"skin_deploy_failed";
  }
}

weasel::Context MakeCanonicalSkinPreviewContext() {
  weasel::Context ctx;
  ctx.preedit = weasel::Text(L"\u7D2B\u6BEBpi fu\u2038");  // 紫毫pi fu‸
  weasel::TextAttribute attr(2, 7, weasel::HIGHLIGHTED);
  attr.range.cursor = 7;
  ctx.preedit.attributes.push_back(attr);
  ctx.cinfo.currentPage = 0;
  ctx.cinfo.totalPages = 2;
  ctx.cinfo.is_last_page = false;
  ctx.cinfo.highlighted = 0;
  ctx.cinfo.labels = {weasel::Text(L"1"), weasel::Text(L"2"),
                      weasel::Text(L"3"), weasel::Text(L"4"),
                      weasel::Text(L"5")};
  ctx.cinfo.candies = {
      weasel::Text(L"\u7D2B\u6BEB"),  // 紫毫
      weasel::Text(L"\u8BCD\u5E93"),  // 词库
      weasel::Text(L"\u76AE\u80A4"),  // 皮肤
      weasel::Text(L"\u6708\u5154"),  // 月兔
      weasel::Text(L"\u6E05\u98CE"),  // 清风
  };
  ctx.cinfo.comments = {weasel::Text(L"zi hao"), weasel::Text(L"ci ku"),
                        weasel::Text(L"pi fu"), weasel::Text(L"yue tu"),
                        weasel::Text(L"qing feng")};
  return ctx;
}

weasel::Status MakeCanonicalSkinPreviewStatus() {
  weasel::Status st;
  st.composing = true;
  st.ascii_mode = false;
  st.schema_name = L"\u6719\u6708\u62FC\u97F3";  // 朙月拼音
  st.schema_id = L"luna_pinyin";
  return st;
}

bool DownsamplePngToThumbnail(const std::vector<uint8_t>& src_png,
                              uint32_t max_w,
                              uint32_t max_h,
                              std::vector<uint8_t>* out_png) {
  if (!out_png || src_png.empty() || max_w == 0 || max_h == 0)
    return false;
  out_png->clear();

  ComPtr<IWICImagingFactory> wic;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                              CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(wic.ReleaseAndGetAddressOf()))) ||
      !wic) {
    return false;
  }

  ComPtr<IWICStream> in_stream;
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  UINT w = 0, h = 0;
  if (FAILED(wic->CreateStream(in_stream.ReleaseAndGetAddressOf())) ||
      FAILED(in_stream->InitializeFromMemory(
          const_cast<BYTE*>(src_png.data()),
          static_cast<DWORD>(src_png.size()))) ||
      FAILED(wic->CreateDecoderFromStream(
          in_stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
          decoder.ReleaseAndGetAddressOf())) ||
      FAILED(decoder->GetFrame(0, frame.ReleaseAndGetAddressOf())) ||
      FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0) {
    return false;
  }

  if (w <= max_w && h <= max_h) {
    *out_png = src_png;
    return true;
  }

  const double scale_x = static_cast<double>(max_w) / static_cast<double>(w);
  const double scale_y = static_cast<double>(max_h) / static_cast<double>(h);
  const double scale = (std::min)(scale_x, scale_y);
  const UINT dst_w = (std::max<UINT>)(1u, static_cast<UINT>(std::llround(w * scale)));
  const UINT dst_h = (std::max<UINT>)(1u, static_cast<UINT>(std::llround(h * scale)));

  ComPtr<IWICBitmapScaler> scaler;
  ComPtr<IWICFormatConverter> converter;
  if (FAILED(wic->CreateBitmapScaler(scaler.ReleaseAndGetAddressOf())) ||
      FAILED(scaler->Initialize(frame.Get(), dst_w, dst_h,
                                WICBitmapInterpolationModeFant)) ||
      FAILED(wic->CreateFormatConverter(converter.ReleaseAndGetAddressOf())) ||
      FAILED(converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppBGRA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeMedianCut))) {
    return false;
  }

  const UINT stride = dst_w * 4u;
  std::vector<uint8_t> pixels(static_cast<size_t>(stride) * dst_h);
  if (FAILED(converter->CopyPixels(nullptr, stride,
                                   static_cast<UINT>(pixels.size()),
                                   pixels.data()))) {
    return false;
  }

  ComPtr<IStream> out_stream;
  ComPtr<IWICBitmapEncoder> encoder;
  ComPtr<IWICBitmapFrameEncode> out_frame;
  WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
  if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE,
                                   out_stream.ReleaseAndGetAddressOf())) ||
      FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr,
                                encoder.ReleaseAndGetAddressOf())) ||
      FAILED(encoder->Initialize(out_stream.Get(), WICBitmapEncoderNoCache)) ||
      FAILED(encoder->CreateNewFrame(out_frame.ReleaseAndGetAddressOf(),
                                     nullptr)) ||
      FAILED(out_frame->Initialize(nullptr)) ||
      FAILED(out_frame->SetSize(dst_w, dst_h)) ||
      FAILED(out_frame->SetPixelFormat(&fmt)) ||
      FAILED(out_frame->WritePixels(dst_h, stride,
                                    static_cast<UINT>(pixels.size()),
                                    pixels.data())) ||
      FAILED(out_frame->Commit()) || FAILED(encoder->Commit())) {
    return false;
  }

  STATSTG stat{};
  LARGE_INTEGER zero{};
  if (FAILED(out_stream->Stat(&stat, STATFLAG_NONAME)) ||
      stat.cbSize.QuadPart == 0 ||
      stat.cbSize.QuadPart > kSkinFrameInlineMaxBytes ||
      FAILED(out_stream->Seek(zero, STREAM_SEEK_SET, nullptr))) {
    return false;
  }

  out_png->resize(static_cast<size_t>(stat.cbSize.QuadPart));
  ULONG read = 0;
  if (FAILED(out_stream->Read(out_png->data(),
                              static_cast<ULONG>(out_png->size()), &read)) ||
      read != out_png->size()) {
    out_png->clear();
    return false;
  }
  return true;
}

class SkinPanelController::PersistentDraftAssetProvider final
    : public weasel::ISkinAssetProvider {
 public:
  void Bind(const weasel::SkinDraft* draft, bool bump_epoch) {
    draft_ = draft;
    if (bump_epoch)
      ++epoch_;
  }

  bool LoadAssetBytes(const weasel::SkinAssetRef& asset,
                      std::vector<uint8_t>* out_bytes,
                      std::string* error_detail) override {
    if (!out_bytes || !draft_)
      return false;
    for (const auto& item : draft_->assets) {
      if (item.filename == asset.filename) {
        if (item.png_bytes.empty()) {
          if (error_detail)
            *error_detail = "Draft asset has empty bytes";
          return false;
        }
        *out_bytes = item.png_bytes;
        return true;
      }
    }
    if (error_detail)
      *error_detail = "Draft asset not found";
    return false;
  }

  uint64_t CacheEpoch() const override { return epoch_; }

 private:
  const weasel::SkinDraft* draft_ = nullptr;
  uint64_t epoch_ = 1;
};

SkinPanelController::SkinPanelController(SkinPanelHostCallbacks callbacks)
    : callbacks_(std::move(callbacks)),
      alive_(std::make_shared<std::atomic<bool>>(true)),
      draft_asset_provider_(std::make_unique<PersistentDraftAssetProvider>()) {}

SkinPanelController::~SkinPanelController() { Shutdown(); }

void SkinPanelController::Shutdown() {
  if (alive_)
    alive_->store(false);
  {
    std::lock_guard<std::mutex> lock(pending_ui_fallbacks_mu_);
    pending_ui_fallbacks_.clear();
  }
  InvalidateQueuedRenderTicks();
}

void SkinPanelController::InvalidateQueuedRenderTicks() {
  pending_preview_.reset();
  preview_tick_scheduled_ = false;
  ++catalog_generation_;
  pending_thumb_entries_.clear();
  pending_thumb_index_ = 0;
}

bool SkinPanelController::HasPendingUiCompletions() const {
  std::lock_guard<std::mutex> lock(pending_ui_fallbacks_mu_);
  return !pending_ui_fallbacks_.empty();
}

void SkinPanelController::DrainPendingUiCompletions() {
  std::vector<std::function<void()>> batch;
  {
    std::lock_guard<std::mutex> lock(pending_ui_fallbacks_mu_);
    if (pending_ui_fallbacks_.empty())
      return;
    batch.swap(pending_ui_fallbacks_);
  }
  auto alive = alive_;
  for (auto& fn : batch) {
    if (!alive || !alive->load())
      return;
    if (fn)
      fn();
  }
}

bool SkinPanelController::HandleMessage(
    const std::wstring& raw_message,
    const std::vector<fs::path>& trusted_dropped_files,
    bool drop_api_supported) {
  DrainPendingUiCompletions();
  const size_t sep = raw_message.find(kSkinWireSeparator);
  const std::wstring raw_verb = raw_message.substr(0, sep);
  if (raw_verb.size() < 5u || raw_verb.compare(0, 5, L"skin.") != 0) {
    return false;
  }

  std::wstring verb;
  SkinFields fields;
  std::string err;
  if (!ParseSkinMessageStrict(raw_message, &verb, &fields, &err) ||
      !ValidateSkinVerbFields(verb, fields, &err)) {
    uint64_t req = 0;
    ParseUint64Strict(FieldOrEmpty(fields, L"request"), &req);
    SendResult(req, L"protocol", false, L"skin_protocol_error");
    return true;
  }

  uint64_t request_id = 0;
  ParseUint64Strict(FieldOrEmpty(fields, L"request"), &request_id);

  if (verb == L"skin.list") {
    HandleList(request_id, fields);
  } else if (verb == L"skin.open") {
    HandleOpen(request_id, fields);
  } else if (verb == L"skin.import") {
    HandleImport(request_id, fields, trusted_dropped_files, drop_api_supported);
  } else if (verb == L"skin.preview") {
    HandlePreview(request_id, fields);
  } else if (verb == L"skin.save") {
    HandleSave(request_id, fields);
  } else if (verb == L"skin.apply") {
    HandleApply(request_id, fields);
  } else if (verb == L"skin.clear") {
    HandleClear(request_id, fields);
  } else if (verb == L"skin.discard") {
    HandleDiscard(request_id, fields);
  } else {
    SendResult(request_id, L"protocol", false, L"skin_protocol_error");
  }
  return true;
}

void SkinPanelController::RefreshCustomYamlSnapshot() {
  latest_custom_yaml_snapshot_ =
      weasel::ReadWeaselCustomYamlSnapshot(callbacks_.user_dir);
  has_custom_yaml_snapshot_ = true;
  if (callbacks_.read_active_skin_id) {
    const std::string latest_active = callbacks_.read_active_skin_id();
    if (latest_active != active_skin_id_) {
      active_skin_id_ = latest_active;
      applied_skin_revision_ = 0;
    }
  }
  // Do NOT auto-populate applied_skin_revision_ from disk here: across process
  // restarts the running renderer may still hold an older applied revision
  // after a prior "Save only", so applied_skin_revision_ stays 0 until a
  // confirmed SkinDeployStatus::kOk apply occurs in this session.
}

void SkinPanelController::SendResult(uint64_t request_id,
                                     const wchar_t* op,
                                     bool ok,
                                     const wchar_t* code,
                                     const wchar_t* level_override,
                                     const SkinFields& extra) {
  if (!callbacks_.post_message)
    return;
  SkinFields fields = extra;
  fields[L"request"] = std::to_wstring(request_id);
  fields[L"op"] = op ? op : L"";
  fields[L"ok"] = ok ? L"1" : L"0";
  fields[L"level"] =
      level_override ? level_override : (ok ? L"ok" : L"error");
  fields[L"code"] = code ? code : L"";
  callbacks_.post_message(EncodeSkinMessage(L"skin.result", fields));
}

void SkinPanelController::RunWorker(
    const wchar_t* busy_code,
    uint64_t request_id,
    const wchar_t* op_name,
    const wchar_t* fallback_error_code,
    std::function<std::function<void()>()> worker_fn) {
  auto alive = alive_;
  auto post_ui = callbacks_.post_ui_task;
  auto set_busy = callbacks_.set_host_busy;

  if (callbacks_.synchronous_workers_for_test) {
    if (callbacks_.set_host_busy)
      callbacks_.set_host_busy(true);
    if (callbacks_.post_message && busy_code && *busy_code) {
      SkinFields f;
      f[L"level"] = L"busy";
      f[L"code"] = busy_code;
      callbacks_.post_message(EncodeSkinMessage(L"skin.status", f));
    }

    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool com_ok = SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE;
    std::function<void()> ui_completion;
    bool worker_failed = !com_ok;
    if (com_ok) {
      try {
        ui_completion = worker_fn();
      } catch (...) {
        ui_completion = nullptr;
        worker_failed = true;
      }
      if (SUCCEEDED(hr))
        CoUninitialize();
    }

    if (!alive->load())
      return;

    auto finalize_on_ui = [this, alive, set_busy, request_id, op_name,
                           fallback_error_code, worker_failed,
                           done = std::move(ui_completion)]() mutable {
      if (!alive->load())
        return;
      BusyReleaseGuard release_busy{set_busy};
      if (!worker_failed && done) {
        done();
      } else {
        SendResult(request_id, op_name, false, fallback_error_code);
      }
    };

    if (post_ui) {
      if (!post_ui(std::move(finalize_on_ui))) {
        if (alive->load()) {
          std::lock_guard<std::mutex> lock(pending_ui_fallbacks_mu_);
          pending_ui_fallbacks_.push_back(
              [this, alive, set_busy, request_id, op_name,
               fallback_error_code]() {
                if (!alive->load())
                  return;
                BusyReleaseGuard release_busy{set_busy};
                SendResult(request_id, op_name, false, fallback_error_code);
              });
        }
      }
    } else {
      finalize_on_ui();
    }
    return;
  }

  if (!callbacks_.submit_worker_job) {
    SendResult(request_id, op_name, false, fallback_error_code);
    return;
  }

  auto ui_action = std::make_shared<std::function<void()>>();
  const SkinWorkerSubmitStatus status = callbacks_.submit_worker_job(
      [ui_action, fn = std::move(worker_fn)]() mutable {
        *ui_action = fn();
      },
      [this, alive, set_busy, request_id, op_name, fallback_error_code,
       ui_action](bool work_ok) mutable {
        if (!alive->load())
          return;
        BusyReleaseGuard release_busy{set_busy};
        if (work_ok && ui_action && *ui_action) {
          (*ui_action)();
        } else {
          SendResult(request_id, op_name, false, fallback_error_code);
        }
      });

  if (status == SkinWorkerSubmitStatus::kAccepted) {
    if (callbacks_.set_host_busy)
      callbacks_.set_host_busy(true);
    if (callbacks_.post_message && busy_code && *busy_code) {
      SkinFields f;
      f[L"level"] = L"busy";
      f[L"code"] = busy_code;
      callbacks_.post_message(EncodeSkinMessage(L"skin.status", f));
    }
    return;
  }

  if (status == SkinWorkerSubmitStatus::kBusy) {
    SendResult(request_id, op_name, false, L"skin_busy");
    return;
  }

  SendResult(request_id, op_name, false, fallback_error_code);
}

void SkinPanelController::HandleList(uint64_t request_id,
                                     const SkinFields& fields) {
  int page = 1;
  int page_size = static_cast<int>(kSkinCatalogMaxPageSize);
  if (HasField(fields, L"page") &&
      !ParseIntRangeStrict(FieldOrEmpty(fields, L"page"), 1, 10000, &page)) {
    SendResult(request_id, L"list", false, L"skin_protocol_error");
    return;
  }
  if (HasField(fields, L"page_size") &&
      !ParseIntRangeStrict(FieldOrEmpty(fields, L"page_size"), 1,
                           static_cast<int>(kSkinCatalogMaxPageSize),
                           &page_size)) {
    SendResult(request_id, L"list", false, L"skin_protocol_error");
    return;
  }

  RefreshCustomYamlSnapshot();
  const auto entries = weasel::EnumerateSkinCatalog(
      callbacks_.user_dir, callbacks_.shared_dir, active_skin_id_);
  const size_t total = entries.size();
  const size_t total_pages =
      total == 0 ? 1u : (total + static_cast<size_t>(page_size) - 1u) /
                            static_cast<size_t>(page_size);
  const size_t clamped_page =
      (std::min<size_t>)(static_cast<size_t>(page), total_pages);
  const size_t start = (clamped_page - 1u) * static_cast<size_t>(page_size);
  const size_t end = (std::min)(start + static_cast<size_t>(page_size), total);

  SkinFields out;
  out[L"request"] = std::to_wstring(request_id);
  out[L"total"] = std::to_wstring(total);
  out[L"page"] = std::to_wstring(clamped_page);
  out[L"page_size"] = std::to_wstring(page_size);
  out[L"total_pages"] = std::to_wstring(total_pages);
  out[L"active"] = AsciiToWide(active_skin_id_);
  out[L"count"] = std::to_wstring(end - start);

  std::vector<weasel::SkinCatalogEntry> page_entries;
  page_entries.reserve(end - start);
  for (size_t i = start; i < end; ++i) {
    const auto& e = entries[i];
    const std::wstring idx = std::to_wstring(i - start);
    const bool needs_apply =
        e.valid && e.active &&
        (applied_skin_revision_ == 0 ||
         e.saved_revision != applied_skin_revision_);
    out[L"id." + idx] = AsciiToWide(e.skin_id);
    out[L"name." + idx] = e.display_name;
    out[L"author." + idx] = e.author;
    out[L"root." + idx] =
        e.root == weasel::SkinRootKind::Shared ? L"shared" : L"user";
    out[L"active." + idx] = e.active ? L"1" : L"0";
    out[L"shared." + idx] = e.shared ? L"1" : L"0";
    out[L"editable." + idx] = e.editable ? L"1" : L"0";
    out[L"valid." + idx] = e.valid ? L"1" : L"0";
    out[L"state." + idx] =
        !e.valid ? L"invalid"
                 : (e.active ? L"active" : (e.shared ? L"shared" : L"ready"));
    out[L"rev." + idx] = std::to_wstring(e.saved_revision);
    out[L"applied_rev." + idx] =
        std::to_wstring(e.active ? applied_skin_revision_ : 0ULL);
    out[L"needs_apply." + idx] = needs_apply ? L"1" : L"0";
    if (!e.diagnostic_code.empty()) {
      out[L"diag." + idx] = AsciiToWide(e.diagnostic_code);
    }
    if (e.valid)
      page_entries.push_back(e);
  }

  if (callbacks_.post_message) {
    callbacks_.post_message(EncodeSkinMessage(L"skin.catalog", out));
  }

  ++catalog_generation_;
  QueueCatalogThumbnails(page_entries, catalog_generation_);
}

void SkinPanelController::QueueCatalogThumbnails(
    const std::vector<weasel::SkinCatalogEntry>& page,
    uint64_t generation) {
  pending_thumb_entries_ = page;
  pending_thumb_index_ = 0;
  if (pending_thumb_entries_.empty())
    return;
  if (callbacks_.post_ui_task) {
    auto alive = alive_;
    callbacks_.post_ui_task([this, alive, generation]() {
      if (!alive->load())
        return;
      RenderNextCatalogThumbnail(generation);
    });
  } else {
    while (pending_thumb_index_ < pending_thumb_entries_.size() &&
           catalog_generation_ == generation) {
      RenderNextCatalogThumbnail(generation);
    }
  }
}

void SkinPanelController::RenderNextCatalogThumbnail(uint64_t generation) {
  if (catalog_generation_ != generation ||
      pending_thumb_index_ >= pending_thumb_entries_.size()) {
    return;
  }

  const auto entry = pending_thumb_entries_[pending_thumb_index_++];
  const auto resolved = weasel::ResolveSkinFromDirectories(
      callbacks_.user_dir, callbacks_.shared_dir, entry.skin_id,
      weasel::SkinThemePreference::Light, false);
  if (resolved.status == weasel::SkinResolveStatus::kOk && resolved.skin) {
    weasel::PreviewRequest req;
    if (!callbacks_.load_base_style ||
        !callbacks_.load_base_style(false, &req.style)) {
      req.style = MakeFallbackPreviewStyle(false);
    }
    req.style.client_caps |= weasel::INLINE_PREEDIT_CAPABLE;
    req.skin = resolved.skin;
    DirectorySkinAssetProvider provider(callbacks_.user_dir,
                                        callbacks_.shared_dir);
    req.asset_provider = &provider;
    req.context = MakeCanonicalSkinPreviewContext();
    req.status = MakeCanonicalSkinPreviewStatus();
    if (callbacks_.get_work_area)
      req.work_area = callbacks_.get_work_area();
    req.dpi = 96;
    req.include_png = true;
    req.include_pixels = false;

    const weasel::PreviewResult pr = preview_renderer_.Render(req);
    if (pr.ok && !pr.png_bytes.empty()) {
      std::vector<uint8_t> thumb_png;
      if (DownsamplePngToThumbnail(pr.png_bytes, kSkinThumbnailMaxWidth,
                                   kSkinThumbnailMaxHeight, &thumb_png) &&
          !thumb_png.empty() && callbacks_.post_message) {
        SkinFields tf;
        tf[L"kind"] = L"catalog";
        tf[L"id"] = AsciiToWide(entry.skin_id);
        tf[L"revision"] = std::to_wstring(entry.saved_revision);
        tf[L"png"] =
            AsciiToWide(EncodeBase64Url(thumb_png.data(), thumb_png.size()));
        callbacks_.post_message(EncodeSkinMessage(L"skin.thumbnail", tf));
      }
    }
  }

  if (pending_thumb_index_ < pending_thumb_entries_.size() &&
      catalog_generation_ == generation && callbacks_.post_ui_task) {
    auto alive = alive_;
    callbacks_.post_ui_task([this, alive, generation]() {
      if (!alive->load())
        return;
      RenderNextCatalogThumbnail(generation);
    });
  }
}

void SkinPanelController::HandleOpen(uint64_t request_id,
                                     const SkinFields& fields) {
  ++catalog_generation_;
  pending_thumb_entries_.clear();
  pending_thumb_index_ = 0;

  if (!has_custom_yaml_snapshot_) {
    RefreshCustomYamlSnapshot();
  }

  const bool create_new = FieldOrEmpty(fields, L"new") == L"1";
  const bool copy_shared = FieldOrEmpty(fields, L"copy") == L"1";
  const std::wstring id_w = FieldOrEmpty(fields, L"id");

  if (create_new) {
    weasel::SkinDraft draft;
    draft.draft_id = weasel::GenerateNewSkinId();
    draft.skin_id = weasel::GenerateNewSkinId();
    draft.is_new_skin = true;
    draft.copied_from_shared = false;
    draft.draft_revision = 1;
    draft.expected_saved_revision = 0;
    active_draft_ = std::move(draft);
    draft_asset_provider_->Bind(&(*active_draft_), true);
    active_draft_shared_readonly_ = false;
    active_draft_from_ssf_ = false;
    active_draft_source_skin_id_.clear();
    dark_overrides_ = DarkOverrideMask{};
    last_preview_request_id_ = 0;
    last_preview_revision_ = 0;
    SendDraft(request_id);
    return;
  }

  std::string skin_id;
  if (!WideToAsciiStrict(id_w, &skin_id) || !weasel::IsValidSkinId(skin_id)) {
    SendResult(request_id, L"open", false, L"skin_not_found");
    return;
  }

  // Determine whether skin lives in user or shared root.
  const fs::path user_dir_entry =
      callbacks_.user_dir / L"skins" / AsciiToWide(skin_id);
  const fs::path shared_dir_entry =
      callbacks_.shared_dir / L"skins" / AsciiToWide(skin_id);
  const bool in_user = !callbacks_.user_dir.empty() &&
                       GetFileAttributesW(user_dir_entry.c_str()) !=
                           INVALID_FILE_ATTRIBUTES;
  const bool in_shared = !in_user && !callbacks_.shared_dir.empty() &&
                         GetFileAttributesW(shared_dir_entry.c_str()) !=
                             INVALID_FILE_ATTRIBUTES;

  if (!in_user && !in_shared) {
    SendResult(request_id, L"open", false, L"skin_not_found");
    return;
  }

  weasel::SkinDraft draft;
  std::string err;
  // For shared skins, OpenSkinDraft requires copy_shared_to_user == true to
  // load asset bytes into memory; when viewing read-only (copy_shared == false)
  // we restore the original shared skin_id and enforce shared_readonly_.
  if (!weasel::OpenSkinDraft(callbacks_.user_dir, callbacks_.shared_dir,
                             skin_id, in_shared, &draft, &err)) {
    SendResult(request_id, L"open", false, L"skin_invalid_draft");
    return;
  }

  active_draft_shared_readonly_ = (in_shared && !copy_shared);
  active_draft_from_ssf_ = false;
  active_draft_source_skin_id_ = skin_id;
  if (active_draft_shared_readonly_) {
    draft.skin_id = skin_id;
    draft.is_new_skin = false;
    draft.copied_from_shared = false;
  }

  dark_overrides_ = DarkOverrideMask{};
  if (draft.has_dark_override) {
    dark_overrides_.bg_asset =
        draft.dark.background_image != draft.light.background_image;
    dark_overrides_.bg_mode =
        draft.dark.background_mode != draft.light.background_mode;
    dark_overrides_.bg_slice =
        draft.dark.background_slice != draft.light.background_slice;
    dark_overrides_.bg_pad =
        draft.dark.background_padding != draft.light.background_padding;
    dark_overrides_.sp_asset =
        draft.dark.sprite_image != draft.light.sprite_image;
    dark_overrides_.sp_anchor =
        draft.dark.sprite_anchor != draft.light.sprite_anchor;
    dark_overrides_.sp_pivot =
        draft.dark.sprite_pivot != draft.light.sprite_pivot;
    dark_overrides_.sp_offset =
        draft.dark.sprite_offset_x != draft.light.sprite_offset_x ||
        draft.dark.sprite_offset_y != draft.light.sprite_offset_y;
    dark_overrides_.sp_scale = draft.dark.sprite_scale_thousandths !=
                               draft.light.sprite_scale_thousandths;
    dark_overrides_.sp_z =
        draft.dark.sprite_z_order != draft.light.sprite_z_order;
  }

  active_draft_ = std::move(draft);
  draft_asset_provider_->Bind(&(*active_draft_), true);
  last_preview_request_id_ = 0;
  last_preview_revision_ = 0;

  SendDraft(request_id);
  SendDraftAssetThumbnails(*active_draft_);
  if (in_shared && copy_shared) {
    SendResult(request_id, L"copy", true, L"skin_copied");
  }
}

void SkinPanelController::SendDraft(uint64_t request_id,
                                    const SkinFields& extra) {
  if (!active_draft_ || !callbacks_.post_message)
    return;
  const auto& d = *active_draft_;

  const bool is_active =
      (!d.is_new_skin && !d.skin_id.empty() && d.skin_id == active_skin_id_);
  const bool needs_apply =
      (!is_active || applied_skin_revision_ == 0 ||
       d.expected_saved_revision != applied_skin_revision_);

  SkinFields out = extra;
  out[L"request"] = std::to_wstring(request_id);
  out[L"draft"] = AsciiToWide(d.draft_id);
  out[L"skin_id"] = AsciiToWide(d.skin_id);
  out[L"source_id"] = AsciiToWide(active_draft_source_skin_id_);
  out[L"root"] = active_draft_shared_readonly_ ? L"shared" : L"user";
  out[L"readonly"] = active_draft_shared_readonly_ ? L"1" : L"0";
  out[L"is_new"] = d.is_new_skin ? L"1" : L"0";
  out[L"from_ssf"] = active_draft_from_ssf_ ? L"1" : L"0";
  out[L"copied"] = d.copied_from_shared ? L"1" : L"0";
  out[L"active"] = is_active ? L"1" : L"0";
  out[L"revision"] = std::to_wstring(d.draft_revision);
  out[L"saved_revision"] = std::to_wstring(d.expected_saved_revision);
  out[L"applied_revision"] =
      std::to_wstring(is_active ? applied_skin_revision_ : 0ULL);
  out[L"needs_apply"] = needs_apply ? L"1" : L"0";
  out[L"name"] = d.name;
  out[L"author"] = d.author;

  out[L"l_bg_asset"] = AsciiToWide(AssetIdForFilename(d, d.light.background_image));
  out[L"l_bg_mode"] = BgModeWireName(d.light.background_mode);
  out[L"l_bg_sl"] = std::to_wstring(d.light.background_slice.left);
  out[L"l_bg_st"] = std::to_wstring(d.light.background_slice.top);
  out[L"l_bg_sr"] = std::to_wstring(d.light.background_slice.right);
  out[L"l_bg_sb"] = std::to_wstring(d.light.background_slice.bottom);
  out[L"l_bg_pl"] = std::to_wstring(d.light.background_padding.left);
  out[L"l_bg_pt"] = std::to_wstring(d.light.background_padding.top);
  out[L"l_bg_pr"] = std::to_wstring(d.light.background_padding.right);
  out[L"l_bg_pb"] = std::to_wstring(d.light.background_padding.bottom);

  out[L"l_sp_asset"] = AsciiToWide(AssetIdForFilename(d, d.light.sprite_image));
  out[L"l_sp_anchor"] = AnchorWireName(d.light.sprite_anchor);
  out[L"l_sp_pivot"] = AnchorWireName(d.light.sprite_pivot);
  out[L"l_sp_ox"] = std::to_wstring(d.light.sprite_offset_x);
  out[L"l_sp_oy"] = std::to_wstring(d.light.sprite_offset_y);
  out[L"l_sp_scale"] = FormatScaleDecimal(d.light.sprite_scale_thousandths);
  out[L"l_sp_z"] = ZOrderWireName(d.light.sprite_z_order);

  if (dark_overrides_.bg_asset)
    out[L"d_bg_asset"] = AsciiToWide(AssetIdForFilename(d, d.dark.background_image));
  if (dark_overrides_.bg_mode)
    out[L"d_bg_mode"] = BgModeWireName(d.dark.background_mode);
  if (dark_overrides_.bg_slice) {
    out[L"d_bg_sl"] = std::to_wstring(d.dark.background_slice.left);
    out[L"d_bg_st"] = std::to_wstring(d.dark.background_slice.top);
    out[L"d_bg_sr"] = std::to_wstring(d.dark.background_slice.right);
    out[L"d_bg_sb"] = std::to_wstring(d.dark.background_slice.bottom);
  }
  if (dark_overrides_.bg_pad) {
    out[L"d_bg_pl"] = std::to_wstring(d.dark.background_padding.left);
    out[L"d_bg_pt"] = std::to_wstring(d.dark.background_padding.top);
    out[L"d_bg_pr"] = std::to_wstring(d.dark.background_padding.right);
    out[L"d_bg_pb"] = std::to_wstring(d.dark.background_padding.bottom);
  }
  if (dark_overrides_.sp_asset)
    out[L"d_sp_asset"] = AsciiToWide(AssetIdForFilename(d, d.dark.sprite_image));
  if (dark_overrides_.sp_anchor)
    out[L"d_sp_anchor"] = AnchorWireName(d.dark.sprite_anchor);
  if (dark_overrides_.sp_pivot)
    out[L"d_sp_pivot"] = AnchorWireName(d.dark.sprite_pivot);
  if (dark_overrides_.sp_offset) {
    out[L"d_sp_ox"] = std::to_wstring(d.dark.sprite_offset_x);
    out[L"d_sp_oy"] = std::to_wstring(d.dark.sprite_offset_y);
  }
  if (dark_overrides_.sp_scale)
    out[L"d_sp_scale"] = FormatScaleDecimal(d.dark.sprite_scale_thousandths);
  if (dark_overrides_.sp_z)
    out[L"d_sp_z"] = ZOrderWireName(d.dark.sprite_z_order);

  out[L"asset_count"] = std::to_wstring(d.assets.size());
  for (size_t i = 0; i < d.assets.size(); ++i) {
    const std::wstring idx = std::to_wstring(i);
    out[L"asset_id." + idx] = AsciiToWide(d.assets[i].asset_id);
    out[L"asset_label." + idx] = d.assets[i].source_label;
    out[L"asset_w." + idx] = std::to_wstring(d.assets[i].width);
    out[L"asset_h." + idx] = std::to_wstring(d.assets[i].height);
  }

  callbacks_.post_message(EncodeSkinMessage(L"skin.draft", out));
}

void SkinPanelController::SendDraftAssetThumbnails(
    const weasel::SkinDraft& draft) {
  if (!callbacks_.post_message)
    return;
  for (const auto& asset : draft.assets) {
    if (asset.png_bytes.empty())
      continue;
    std::vector<uint8_t> send_png;
    if (asset.png_bytes.size() <= kSkinFrameInlineMaxBytes) {
      send_png = asset.png_bytes;
    } else {
      DownsamplePngToThumbnail(asset.png_bytes, 640u, 400u, &send_png);
    }
    if (send_png.empty())
      continue;
    SkinFields tf;
    tf[L"kind"] = L"asset";
    tf[L"draft"] = AsciiToWide(draft.draft_id);
    tf[L"id"] = AsciiToWide(asset.asset_id);
    tf[L"revision"] = std::to_wstring(draft.draft_revision);
    tf[L"png"] =
        AsciiToWide(EncodeBase64Url(send_png.data(), send_png.size()));
    callbacks_.post_message(EncodeSkinMessage(L"skin.thumbnail", tf));
  }
}

void SkinPanelController::HandleImport(
    uint64_t request_id,
    const SkinFields& fields,
    const std::vector<fs::path>& trusted_dropped_files,
    bool drop_api_supported) {
  if (callbacks_.is_host_busy && callbacks_.is_host_busy()) {
    SendResult(request_id, L"import", false, L"skin_busy");
    return;
  }

  const std::wstring source = FieldOrEmpty(fields, L"source");
  const std::wstring mode =
      HasField(fields, L"mode") ? FieldOrEmpty(fields, L"mode") : L"new";
  const std::wstring variant =
      HasField(fields, L"variant") ? FieldOrEmpty(fields, L"variant") : L"light";

  if ((source != L"picker" && source != L"drop") ||
      (mode != L"new" && mode != L"add" && mode != L"background" &&
       mode != L"sprite") ||
      (variant != L"light" && variant != L"dark")) {
    SendResult(request_id, L"import", false, L"skin_protocol_error");
    return;
  }

  std::string expected_draft_id;
  uint64_t req_revision = 0;
  if (mode != L"new") {
    if (!active_draft_) {
      SendResult(request_id, L"import", false, L"skin_not_found");
      return;
    }
    if (!WideToAsciiStrict(FieldOrEmpty(fields, L"draft"), &expected_draft_id) ||
        expected_draft_id != active_draft_->draft_id ||
        !ParseUint64Strict(FieldOrEmpty(fields, L"revision"), &req_revision) ||
        req_revision == 0 || req_revision < active_draft_->draft_revision) {
      SendResult(request_id, L"import", false, L"skin_protocol_error");
      return;
    }
    if (active_draft_shared_readonly_) {
      SendResult(request_id, L"import", false, L"skin_readonly_shared");
      return;
    }
  }

  const bool allow_ssf = (mode == L"new" || mode == L"add");
  fs::path target_path;

  if (source == L"drop") {
    if (!drop_api_supported) {
      SendResult(request_id, L"import", false, L"skin_import_drop_unsupported");
      return;
    }
    if (trusted_dropped_files.size() != 1u ||
        trusted_dropped_files[0].empty()) {
      SendResult(request_id, L"import", false, L"skin_import_unsupported_format");
      return;
    }
    target_path = trusted_dropped_files[0];
  } else {
    if (!callbacks_.pick_import_file) {
      SendResult(request_id, L"import", false, L"skin_import_cancelled");
      return;
    }
    if (!callbacks_.pick_import_file(allow_ssf, &target_path) ||
        target_path.empty()) {
      SendResult(request_id, L"import", true, L"skin_import_cancelled");
      return;
    }
  }

  const std::wstring ext = ToLowerExtension(target_path);
  const bool is_ssf = (ext == L".ssf");
  const bool is_img =
      (ext == L".png" || ext == L".jpg" || ext == L".jpeg" || ext == L".bmp");
  if ((!is_ssf && !is_img) || (is_ssf && !allow_ssf)) {
    SendResult(request_id, L"import", false, L"skin_import_unsupported_format");
    return;
  }

  const std::wstring display_stem = target_path.stem().wstring();

  RunWorker(
      L"busy_skin_import", request_id, L"import", L"skin_import_invalid_archive",
      [this, request_id, target_path, is_ssf, mode, variant, display_stem,
       expected_draft_id, req_revision]() -> std::function<void()> {
        weasel::SkinImportResult imp =
            is_ssf ? weasel::ImportSsfFile(target_path)
                   : weasel::ImportStandaloneImageFile(target_path);
        return [this, request_id, mode, variant, display_stem, is_ssf,
                expected_draft_id, req_revision,
                imp = std::move(imp)]() mutable {
          if (!imp.ok || imp.assets.empty()) {
            SendResult(request_id, L"import", false,
                       MapSkinImportErrorCode(imp.error_code));
            return;
          }

          SkinFields draft_extra;
          if (mode == L"new") {
            ++catalog_generation_;
            pending_thumb_entries_.clear();
            weasel::SkinDraft draft =
                weasel::CreateDraftFromImport(imp, display_stem);
            active_draft_ = std::move(draft);
            draft_asset_provider_->Bind(&(*active_draft_), true);
            active_draft_shared_readonly_ = false;
            active_draft_from_ssf_ = is_ssf;
            active_draft_source_skin_id_.clear();
            dark_overrides_ = DarkOverrideMask{};
            last_preview_request_id_ = 0;
            last_preview_revision_ = 0;
          } else {
            if (!active_draft_ || active_draft_shared_readonly_ ||
                active_draft_->draft_id != expected_draft_id) {
              SendResult(request_id, L"import", false, L"skin_not_found");
              return;
            }
            if (is_ssf)
              active_draft_from_ssf_ = true;
            std::wstring first_filename;
            std::string first_asset_id;
            for (auto& imported : imp.assets) {
              weasel::SkinDraftAsset a;
              a.asset_id = MakeUniqueDraftAssetId(*active_draft_);
              a.filename = weasel::GenerateUniqueAssetFilename();
              a.source_label = imported.source_label;
              a.width = imported.width;
              a.height = imported.height;
              a.is_new = true;
              a.png_bytes = std::move(imported.png_bytes);
              a.content_revision =
                  weasel::ComputeAssetContentRevision(a.png_bytes);
              if (first_filename.empty()) {
                first_filename = a.filename;
                first_asset_id = a.asset_id;
              }
              active_draft_->assets.push_back(std::move(a));
            }
            if (!first_filename.empty()) {
              if (mode == L"background") {
                if (variant == L"dark") {
                  active_draft_->dark.background_image = first_filename;
                  active_draft_->has_dark_override = true;
                  dark_overrides_.bg_asset = true;
                } else {
                  active_draft_->light.background_image = first_filename;
                  if (!dark_overrides_.bg_asset)
                    active_draft_->dark.background_image = first_filename;
                }
              } else if (mode == L"sprite") {
                if (variant == L"dark") {
                  active_draft_->dark.sprite_image = first_filename;
                  active_draft_->has_dark_override = true;
                  dark_overrides_.sp_asset = true;
                } else {
                  active_draft_->light.sprite_image = first_filename;
                  if (!dark_overrides_.sp_asset)
                    active_draft_->dark.sprite_image = first_filename;
                }
              }
            }
            active_draft_->draft_revision =
                (std::max)(active_draft_->draft_revision, req_revision) + 1;
            draft_asset_provider_->Bind(&(*active_draft_), true);
            draft_extra[L"imported_mode"] = mode;
            draft_extra[L"imported_variant"] = variant;
            draft_extra[L"imported_asset"] = AsciiToWide(first_asset_id);
            draft_extra[L"dirty"] = L"1";
          }

          SendDraft(request_id, draft_extra);
          SendDraftAssetThumbnails(*active_draft_);
          SendResult(request_id, L"import", true, L"skin_imported");
        };
      });
}

const wchar_t* SkinPanelController::ApplyWireFieldsToDraft(
    const SkinFields& fields,
    weasel::SkinDraft* draft,
    bool require_any_image) {
  if (!draft)
    return L"skin_not_found";

  weasel::SkinDraft updated = *draft;
  DarkOverrideMask next_ov;

  if (HasField(fields, L"name")) {
    const std::wstring name = FieldOrEmpty(fields, L"name");
    if (CountCodePoints(name) > weasel::kSkinMetadataMaxChars)
      return L"skin_invalid_draft";
    updated.name = name;
  }
  if (HasField(fields, L"author")) {
    const std::wstring author = FieldOrEmpty(fields, L"author");
    if (CountCodePoints(author) > weasel::kSkinMetadataMaxChars)
      return L"skin_invalid_draft";
    updated.author = author;
  }

  auto resolve_asset_field = [&](const wchar_t* key,
                                 std::wstring* out_filename) -> bool {
    const std::wstring val = FieldOrEmpty(fields, key);
    if (val.empty()) {
      out_filename->clear();
      return true;
    }
    std::string aid;
    if (!WideToAsciiStrict(val, &aid))
      return false;
    const auto* found = FindDraftAssetById(updated, aid);
    if (!found)
      return false;
    *out_filename = found->filename;
    return true;
  };

  // Light variant fields
  if (HasField(fields, L"l_bg_asset") &&
      !resolve_asset_field(L"l_bg_asset", &updated.light.background_image)) {
    return L"skin_invalid_draft";
  }
  if (HasField(fields, L"l_bg_mode") &&
      !ParseBgMode(FieldOrEmpty(fields, L"l_bg_mode"),
                   &updated.light.background_mode)) {
    return L"skin_invalid_draft";
  }
  auto parse_insets = [&](const wchar_t* kl, const wchar_t* kt,
                          const wchar_t* kr, const wchar_t* kb, int min_v,
                          int max_v, weasel::SkinInsets* dst) -> bool {
    int l = dst->left, t = dst->top, r = dst->right, b = dst->bottom;
    if (HasField(fields, kl) &&
        !ParseIntRangeStrict(FieldOrEmpty(fields, kl), min_v, max_v, &l))
      return false;
    if (HasField(fields, kt) &&
        !ParseIntRangeStrict(FieldOrEmpty(fields, kt), min_v, max_v, &t))
      return false;
    if (HasField(fields, kr) &&
        !ParseIntRangeStrict(FieldOrEmpty(fields, kr), min_v, max_v, &r))
      return false;
    if (HasField(fields, kb) &&
        !ParseIntRangeStrict(FieldOrEmpty(fields, kb), min_v, max_v, &b))
      return false;
    *dst = {l, t, r, b};
    return true;
  };

  if (!parse_insets(L"l_bg_sl", L"l_bg_st", L"l_bg_sr", L"l_bg_sb", 0,
                    static_cast<int>(weasel::kSkinImageMaxDimension),
                    &updated.light.background_slice)) {
    return L"skin_slice_invalid";
  }
  if (!parse_insets(L"l_bg_pl", L"l_bg_pt", L"l_bg_pr", L"l_bg_pb",
                    weasel::kSkinPaddingMin, weasel::kSkinPaddingMax,
                    &updated.light.background_padding)) {
    return L"skin_invalid_draft";
  }
  if (HasField(fields, L"l_sp_asset") &&
      !resolve_asset_field(L"l_sp_asset", &updated.light.sprite_image)) {
    return L"skin_invalid_draft";
  }
  if (HasField(fields, L"l_sp_anchor") &&
      !ParseAnchor(FieldOrEmpty(fields, L"l_sp_anchor"),
                   &updated.light.sprite_anchor)) {
    return L"skin_invalid_draft";
  }
  if (HasField(fields, L"l_sp_pivot") &&
      !ParseAnchor(FieldOrEmpty(fields, L"l_sp_pivot"),
                   &updated.light.sprite_pivot)) {
    return L"skin_invalid_draft";
  }
  if (HasField(fields, L"l_sp_ox") &&
      !ParseIntRangeStrict(FieldOrEmpty(fields, L"l_sp_ox"),
                           weasel::kSkinOffsetMin, weasel::kSkinOffsetMax,
                           &updated.light.sprite_offset_x)) {
    return L"skin_invalid_draft";
  }
  if (HasField(fields, L"l_sp_oy") &&
      !ParseIntRangeStrict(FieldOrEmpty(fields, L"l_sp_oy"),
                           weasel::kSkinOffsetMin, weasel::kSkinOffsetMax,
                           &updated.light.sprite_offset_y)) {
    return L"skin_invalid_draft";
  }
  if (HasField(fields, L"l_sp_scale") &&
      !ParseScaleToThousandthsStrict(FieldOrEmpty(fields, L"l_sp_scale"),
                                     &updated.light.sprite_scale_thousandths)) {
    return L"skin_invalid_draft";
  }
  if (HasField(fields, L"l_sp_z") &&
      !ParseZOrder(FieldOrEmpty(fields, L"l_sp_z"),
                   &updated.light.sprite_z_order)) {
    return L"skin_invalid_draft";
  }

  // Dark variant inherits geometry/assets from light unless explicitly
  // provided in wire fields, while always preserving existing dark.colors
  // (which the editor page does not post).
  const weasel::SkinColorOverrides preserved_dark_colors = draft->dark.colors;
  updated.dark = updated.light;
  updated.dark.colors = preserved_dark_colors;
  if (HasField(fields, L"d_bg_asset")) {
    if (!resolve_asset_field(L"d_bg_asset", &updated.dark.background_image))
      return L"skin_invalid_draft";
    next_ov.bg_asset = true;
  }
  if (HasField(fields, L"d_bg_mode")) {
    if (!ParseBgMode(FieldOrEmpty(fields, L"d_bg_mode"),
                     &updated.dark.background_mode))
      return L"skin_invalid_draft";
    next_ov.bg_mode = true;
  }
  if (HasField(fields, L"d_bg_sl") || HasField(fields, L"d_bg_st") ||
      HasField(fields, L"d_bg_sr") || HasField(fields, L"d_bg_sb")) {
    if (!parse_insets(L"d_bg_sl", L"d_bg_st", L"d_bg_sr", L"d_bg_sb", 0,
                      static_cast<int>(weasel::kSkinImageMaxDimension),
                      &updated.dark.background_slice)) {
      return L"skin_slice_invalid";
    }
    next_ov.bg_slice = true;
  }
  if (HasField(fields, L"d_bg_pl") || HasField(fields, L"d_bg_pt") ||
      HasField(fields, L"d_bg_pr") || HasField(fields, L"d_bg_pb")) {
    if (!parse_insets(L"d_bg_pl", L"d_bg_pt", L"d_bg_pr", L"d_bg_pb",
                      weasel::kSkinPaddingMin, weasel::kSkinPaddingMax,
                      &updated.dark.background_padding)) {
      return L"skin_invalid_draft";
    }
    next_ov.bg_pad = true;
  }
  if (HasField(fields, L"d_sp_asset")) {
    if (!resolve_asset_field(L"d_sp_asset", &updated.dark.sprite_image))
      return L"skin_invalid_draft";
    next_ov.sp_asset = true;
  }
  if (HasField(fields, L"d_sp_anchor")) {
    if (!ParseAnchor(FieldOrEmpty(fields, L"d_sp_anchor"),
                     &updated.dark.sprite_anchor))
      return L"skin_invalid_draft";
    next_ov.sp_anchor = true;
  }
  if (HasField(fields, L"d_sp_pivot")) {
    if (!ParseAnchor(FieldOrEmpty(fields, L"d_sp_pivot"),
                     &updated.dark.sprite_pivot))
      return L"skin_invalid_draft";
    next_ov.sp_pivot = true;
  }
  if (HasField(fields, L"d_sp_ox") || HasField(fields, L"d_sp_oy")) {
    if (HasField(fields, L"d_sp_ox") &&
        !ParseIntRangeStrict(FieldOrEmpty(fields, L"d_sp_ox"),
                             weasel::kSkinOffsetMin, weasel::kSkinOffsetMax,
                             &updated.dark.sprite_offset_x))
      return L"skin_invalid_draft";
    if (HasField(fields, L"d_sp_oy") &&
        !ParseIntRangeStrict(FieldOrEmpty(fields, L"d_sp_oy"),
                             weasel::kSkinOffsetMin, weasel::kSkinOffsetMax,
                             &updated.dark.sprite_offset_y))
      return L"skin_invalid_draft";
    next_ov.sp_offset = true;
  }
  if (HasField(fields, L"d_sp_scale")) {
    if (!ParseScaleToThousandthsStrict(FieldOrEmpty(fields, L"d_sp_scale"),
                                       &updated.dark.sprite_scale_thousandths))
      return L"skin_invalid_draft";
    next_ov.sp_scale = true;
  }
  if (HasField(fields, L"d_sp_z")) {
    if (!ParseZOrder(FieldOrEmpty(fields, L"d_sp_z"),
                     &updated.dark.sprite_z_order))
      return L"skin_invalid_draft";
    next_ov.sp_z = true;
  }

  updated.has_dark_override =
      next_ov.bg_asset || next_ov.bg_mode || next_ov.bg_slice ||
      next_ov.bg_pad || next_ov.sp_asset || next_ov.sp_anchor ||
      next_ov.sp_pivot || next_ov.sp_offset || next_ov.sp_scale ||
      next_ov.sp_z ||
      !SkinColorsEqual(updated.dark.colors, updated.light.colors);

  auto check_variant_slice = [&](const weasel::SkinVariantSpec& v) -> const wchar_t* {
    if (v.has_background() && v.background_mode == weasel::SkinBgMode::NineSlice) {
      const auto* bg = FindDraftAssetByFilename(updated, v.background_image);
      if (!bg || bg->width == 0 || bg->height == 0)
        return L"skin_invalid_draft";
      if (static_cast<int64_t>(v.background_slice.left) +
                  v.background_slice.right >=
              static_cast<int64_t>(bg->width) ||
          static_cast<int64_t>(v.background_slice.top) +
                  v.background_slice.bottom >=
              static_cast<int64_t>(bg->height)) {
        return L"skin_slice_invalid";
      }
    }
    return nullptr;
  };

  if (require_any_image) {
    if (!updated.light.has_any_image() ||
        (updated.has_dark_override && !updated.dark.has_any_image())) {
      return L"skin_missing_asset";
    }
  }

  if (const wchar_t* err = check_variant_slice(updated.light))
    return err;
  if (updated.has_dark_override) {
    if (const wchar_t* err = check_variant_slice(updated.dark))
      return err;
  }

  *draft = std::move(updated);
  dark_overrides_ = next_ov;
  return nullptr;
}

weasel::SkinStylePtr SkinPanelController::BuildDraftSkinStyle(
    const weasel::SkinDraft& draft,
    bool dark_variant,
    bool* out_has_image) const {
  if (out_has_image)
    *out_has_image = false;
  const weasel::SkinVariantSpec& spec =
      (dark_variant && draft.has_dark_override) ? draft.dark : draft.light;
  if (!spec.has_any_image()) {
    return nullptr;
  }
  if (out_has_image)
    *out_has_image = true;

  auto style = std::make_shared<weasel::SkinStyle>();
  style->version = weasel::kSkinFormatVersion;
  style->root = active_draft_shared_readonly_ ? weasel::SkinRootKind::Shared
                                              : weasel::SkinRootKind::User;
  style->skin_id = draft.skin_id;
  style->variant =
      dark_variant ? weasel::SkinVariant::Dark : weasel::SkinVariant::Light;
  style->revision = draft.draft_revision;
  style->color_mask = spec.colors.mask;
  style->colors = spec.colors.colors;

  if (spec.has_background()) {
    const auto* bg = FindDraftAssetByFilename(draft, spec.background_image);
    style->has_background = true;
    style->background.asset.root = style->root;
    style->background.asset.skin_id = style->skin_id;
    style->background.asset.filename = spec.background_image;
    if (bg) {
      style->background.asset.width = bg->width;
      style->background.asset.height = bg->height;
      style->background.asset.file_size = bg->png_bytes.size();
    }
    style->background.asset.revision = EffectiveAssetContentRevision(bg);
    style->background.mode = spec.background_mode;
    style->background.slice = spec.background_slice;
    style->background.padding = spec.background_padding;
  }

  if (spec.has_sprite()) {
    const auto* sp = FindDraftAssetByFilename(draft, spec.sprite_image);
    style->has_sprite = true;
    style->sprite.asset.root = style->root;
    style->sprite.asset.skin_id = style->skin_id;
    style->sprite.asset.filename = spec.sprite_image;
    if (sp) {
      style->sprite.asset.width = sp->width;
      style->sprite.asset.height = sp->height;
      style->sprite.asset.file_size = sp->png_bytes.size();
    }
    style->sprite.asset.revision = EffectiveAssetContentRevision(sp);
    style->sprite.anchor = spec.sprite_anchor;
    style->sprite.pivot = spec.sprite_pivot;
    style->sprite.offset_x = spec.sprite_offset_x;
    style->sprite.offset_y = spec.sprite_offset_y;
    style->sprite.scale_thousandths = spec.sprite_scale_thousandths;
    style->sprite.z_order = spec.sprite_z_order;
  }

  return style;
}

void SkinPanelController::HandlePreview(uint64_t request_id,
                                        const SkinFields& fields) {
  if (!active_draft_) {
    SendResult(request_id, L"preview", false, L"skin_not_found");
    return;
  }

  std::string draft_id;
  uint64_t revision = 0;
  if (!WideToAsciiStrict(FieldOrEmpty(fields, L"draft"), &draft_id) ||
      draft_id != active_draft_->draft_id ||
      !ParseUint64Strict(FieldOrEmpty(fields, L"revision"), &revision) ||
      revision == 0) {
    SendResult(request_id, L"preview", false, L"skin_protocol_error");
    return;
  }

  // Drop stale preview requests silently so old revisions never overwrite new.
  if (revision < last_preview_revision_ ||
      request_id <= last_preview_request_id_) {
    return;
  }

  const std::wstring theme_w =
      HasField(fields, L"preview_theme") ? FieldOrEmpty(fields, L"preview_theme")
                                         : L"light";
  if (theme_w != L"light" && theme_w != L"dark") {
    SendResult(request_id, L"preview", false, L"skin_protocol_error");
    return;
  }
  const bool dark_preview = (theme_w == L"dark");

  int dpi_int = callbacks_.get_window_dpi
                    ? static_cast<int>(callbacks_.get_window_dpi())
                    : 96;
  if (HasField(fields, L"dpi")) {
    if (!ParseIntRangeStrict(FieldOrEmpty(fields, L"dpi"), 48, 960, &dpi_int)) {
      SendResult(request_id, L"preview", false, L"skin_protocol_error");
      return;
    }
  }

  if (!active_draft_shared_readonly_) {
    if (const wchar_t* err =
            ApplyWireFieldsToDraft(fields, &(*active_draft_), false)) {
      SendResult(request_id, L"preview", false, err);
      return;
    }
    active_draft_->draft_revision = revision;
  }

  last_preview_request_id_ = request_id;
  last_preview_revision_ = revision;

  PendingPreviewRequest pending;
  pending.request_id = request_id;
  pending.draft_id = draft_id;
  pending.revision = revision;
  pending.dark_preview = dark_preview;
  pending.dpi = static_cast<UINT>(dpi_int);
  pending_preview_ = pending;
  SchedulePreviewTick();
}

void SkinPanelController::SchedulePreviewTick() {
  if (preview_tick_scheduled_)
    return;
  preview_tick_scheduled_ = true;

  if (callbacks_.post_ui_task) {
    auto alive = alive_;
    if (!callbacks_.post_ui_task([this, alive]() {
          if (!alive->load())
            return;
          RunPendingPreview();
        })) {
      preview_tick_scheduled_ = false;
    }
  } else {
    RunPendingPreview();
  }
}

void SkinPanelController::RunPendingPreview() {
  preview_tick_scheduled_ = false;
  if (!pending_preview_ || !active_draft_)
    return;

  const PendingPreviewRequest req_meta = *pending_preview_;
  pending_preview_.reset();

  if (req_meta.draft_id != active_draft_->draft_id ||
      req_meta.revision < last_preview_revision_ ||
      req_meta.request_id < last_preview_request_id_) {
    return;
  }

  bool has_image = false;
  const weasel::SkinStylePtr skin_style =
      BuildDraftSkinStyle(*active_draft_, req_meta.dark_preview, &has_image);

  weasel::PreviewRequest req;
  if (!callbacks_.load_base_style ||
      !callbacks_.load_base_style(req_meta.dark_preview, &req.style)) {
    req.style = MakeFallbackPreviewStyle(req_meta.dark_preview);
  }
  req.style.client_caps |= weasel::INLINE_PREEDIT_CAPABLE;
  req.skin = skin_style;
  draft_asset_provider_->Bind(&(*active_draft_), false);
  req.asset_provider = draft_asset_provider_.get();
  req.context = MakeCanonicalSkinPreviewContext();
  req.status = MakeCanonicalSkinPreviewStatus();
  if (callbacks_.get_work_area)
    req.work_area = callbacks_.get_work_area();
  req.dpi = req_meta.dpi;
  req.include_png = has_image;
  req.include_pixels = false;
  req.draft_revision = req_meta.revision;
  req.request_id = req_meta.request_id;

  weasel::PreviewResult pr;
  if (has_image) {
    pr = preview_renderer_.Render(req);
    if (!pr.ok) {
      SendResult(req_meta.request_id, L"preview", false,
                 L"skin_preview_failed");
      return;
    }
  } else {
    pr.ok = true;
    pr.effective_dpi = req_meta.dpi;
    pr.draft_revision = req_meta.revision;
    pr.request_id = req_meta.request_id;
  }

  std::vector<std::wstring> messages;
  const uint64_t fid = next_frame_id_++;
  if (!BuildPreviewFrameMessages(req_meta.request_id, req_meta.draft_id,
                                 req_meta.revision, fid, pr, has_image,
                                 &messages)) {
    SendResult(req_meta.request_id, L"preview", false, L"skin_preview_failed");
    return;
  }
  if (callbacks_.post_message) {
    for (const auto& msg : messages) {
      callbacks_.post_message(msg);
    }
  }
}

void SkinPanelController::HandleSave(uint64_t request_id,
                                     const SkinFields& fields) {
  if (callbacks_.is_host_busy && callbacks_.is_host_busy()) {
    SendResult(request_id, L"save", false, L"skin_busy");
    return;
  }
  if (!active_draft_) {
    SendResult(request_id, L"save", false, L"skin_not_found");
    return;
  }
  std::string draft_id;
  uint64_t req_revision = 0;
  if (!WideToAsciiStrict(FieldOrEmpty(fields, L"draft"), &draft_id) ||
      draft_id != active_draft_->draft_id ||
      !ParseUint64Strict(FieldOrEmpty(fields, L"revision"), &req_revision) ||
      req_revision == 0 || req_revision < active_draft_->draft_revision) {
    SendResult(request_id, L"save", false, L"skin_protocol_error");
    return;
  }
  if (active_draft_shared_readonly_) {
    SendResult(request_id, L"save", false, L"skin_readonly_shared");
    return;
  }
  if (const wchar_t* err =
          ApplyWireFieldsToDraft(fields, &(*active_draft_), true)) {
    SendResult(request_id, L"save", false, err);
    return;
  }
  active_draft_->draft_revision = req_revision;

  const weasel::SkinDraft draft_copy = *active_draft_;
  const fs::path user_dir = callbacks_.user_dir;
  const std::string expected_draft_id = draft_copy.draft_id;
  ++catalog_generation_;
  pending_thumb_entries_.clear();
  pending_thumb_index_ = 0;

  RunWorker(
      L"busy_skin_save", request_id, L"save", L"skin_save_failed",
      [this, request_id, user_dir, draft_copy, expected_draft_id,
       req_revision]() -> std::function<void()> {
        const weasel::SkinPublishResult pub =
            weasel::PublishSkin(user_dir, draft_copy);
        return [this, request_id, expected_draft_id, req_revision, pub]() {
          if (pub.status != weasel::SkinStoreStatus::kOk) {
            const wchar_t* code = L"skin_save_failed";
            if (pub.status == weasel::SkinStoreStatus::kConflict)
              code = L"skin_conflict";
            else if (pub.status == weasel::SkinStoreStatus::kInvalidDraft)
              code = L"skin_invalid_draft";
            SendResult(request_id, L"save", false, code);
            return;
          }

          if (active_draft_ && active_draft_->draft_id == expected_draft_id) {
            active_draft_->is_new_skin = false;
            active_draft_->copied_from_shared = false;
            active_draft_->expected_saved_revision = pub.saved_revision;
            active_draft_->skin_id = pub.skin_id;
          }
          const bool is_active =
              (!pub.skin_id.empty() && pub.skin_id == active_skin_id_);
          const bool needs_apply =
              (!is_active || applied_skin_revision_ == 0 ||
               pub.saved_revision != applied_skin_revision_);
          SkinFields extra;
          extra[L"skin_id"] = AsciiToWide(pub.skin_id);
          extra[L"revision"] = std::to_wstring(req_revision);
          extra[L"saved_revision"] = std::to_wstring(pub.saved_revision);
          extra[L"applied_revision"] =
              std::to_wstring(is_active ? applied_skin_revision_ : 0ULL);
          extra[L"needs_apply"] = needs_apply ? L"1" : L"0";
          SendResult(request_id, L"save", true, L"skin_saved", L"ok", extra);
        };
      });
}

void SkinPanelController::HandleApply(uint64_t request_id,
                                      const SkinFields& fields) {
  if (callbacks_.is_host_busy && callbacks_.is_host_busy()) {
    SendResult(request_id, L"apply", false, L"skin_busy");
    return;
  }
  if (!callbacks_.run_deploy_skin) {
    SendResult(request_id, L"apply", false, L"skin_deploy_failed");
    return;
  }
  if (!has_custom_yaml_snapshot_) {
    RefreshCustomYamlSnapshot();
  }
  if (latest_custom_yaml_snapshot_.state == weasel::FileHashState::kReadError) {
    SendResult(request_id, L"apply", false, L"skin_deploy_failed");
    return;
  }

  const bool save_first = FieldOrEmpty(fields, L"save") == L"1";
  const weasel::FileHashSnapshot expected_yaml = latest_custom_yaml_snapshot_;

  if (save_first) {
    if (!active_draft_) {
      SendResult(request_id, L"apply", false, L"skin_not_found");
      return;
    }
    std::string draft_id;
    uint64_t req_revision = 0;
    if (!WideToAsciiStrict(FieldOrEmpty(fields, L"draft"), &draft_id) ||
        draft_id != active_draft_->draft_id ||
        !ParseUint64Strict(FieldOrEmpty(fields, L"revision"), &req_revision) ||
        req_revision == 0 || req_revision < active_draft_->draft_revision) {
      SendResult(request_id, L"apply", false, L"skin_protocol_error");
      return;
    }
    if (active_draft_shared_readonly_) {
      SendResult(request_id, L"apply", false, L"skin_readonly_shared");
      return;
    }
    if (const wchar_t* err =
            ApplyWireFieldsToDraft(fields, &(*active_draft_), true)) {
      SendResult(request_id, L"apply", false, err);
      return;
    }
    active_draft_->draft_revision = req_revision;

    const weasel::SkinDraft draft_copy = *active_draft_;
    const fs::path user_dir = callbacks_.user_dir;
    const std::string expected_draft_id = draft_copy.draft_id;
    auto deploy_fn = callbacks_.run_deploy_skin;
    ++catalog_generation_;
    pending_thumb_entries_.clear();
    pending_thumb_index_ = 0;

    RunWorker(
        L"busy_skin_apply", request_id, L"apply", L"skin_deploy_failed",
        [this, request_id, user_dir, draft_copy, expected_draft_id,
         req_revision, expected_yaml, deploy_fn]() -> std::function<void()> {
          const weasel::SkinPublishResult pub =
              weasel::PublishSkin(user_dir, draft_copy);
          if (pub.status != weasel::SkinStoreStatus::kOk) {
            return [this, request_id, pub]() {
              const wchar_t* code = L"skin_save_failed";
              if (pub.status == weasel::SkinStoreStatus::kConflict)
                code = L"skin_conflict";
              else if (pub.status == weasel::SkinStoreStatus::kInvalidDraft)
                code = L"skin_invalid_draft";
              SendResult(request_id, L"apply", false, code);
            };
          }
          const weasel::SkinDeployResult dep =
              deploy_fn(pub.skin_id, expected_yaml);
          return [this, request_id, expected_draft_id, req_revision, pub,
                  dep]() {
            if (active_draft_ && active_draft_->draft_id == expected_draft_id) {
              active_draft_->is_new_skin = false;
              active_draft_->copied_from_shared = false;
              active_draft_->expected_saved_revision = pub.saved_revision;
              active_draft_->skin_id = pub.skin_id;
            }
            const wchar_t* level = L"error";
            const wchar_t* code =
                MapSkinDeployStatusCode(dep.status, false, &level);
            const bool applied_live =
                (dep.status == weasel::SkinDeployStatus::kOk);
            const bool ok =
                applied_live ||
                (dep.status == weasel::SkinDeployStatus::kSavedPendingReload);
            if (ok) {
              active_skin_id_ = pub.skin_id;
              if (applied_live) {
                applied_skin_revision_ = pub.saved_revision;
              }
              if (dep.new_file_hash != 0) {
                latest_custom_yaml_snapshot_ = {weasel::FileHashState::kPresent,
                                                dep.new_file_hash, ""};
                has_custom_yaml_snapshot_ = true;
              }
            } else if (dep.new_file_hash != 0) {
              latest_custom_yaml_snapshot_ = {weasel::FileHashState::kPresent,
                                              dep.new_file_hash, ""};
              has_custom_yaml_snapshot_ = true;
            }
            const bool needs_apply =
                (!applied_live || applied_skin_revision_ == 0 ||
                 pub.saved_revision != applied_skin_revision_);
            SkinFields extra;
            extra[L"skin_id"] = AsciiToWide(pub.skin_id);
            extra[L"revision"] = std::to_wstring(req_revision);
            extra[L"saved_revision"] = std::to_wstring(pub.saved_revision);
            extra[L"applied_revision"] =
                std::to_wstring(applied_live ? pub.saved_revision
                                             : applied_skin_revision_);
            extra[L"needs_apply"] = needs_apply ? L"1" : L"0";
            if (!dep.backup_path.empty()) {
              extra[L"backup_name"] = dep.backup_path.filename().wstring();
            }
            SendResult(request_id, L"apply", ok, code, level, extra);
          };
        });
    return;
  }

  // If draft or revision is supplied on apply, validate them strictly.
  if (HasField(fields, L"draft") || HasField(fields, L"revision")) {
    std::string draft_id;
    uint64_t req_revision = 0;
    if (!active_draft_ ||
        !WideToAsciiStrict(FieldOrEmpty(fields, L"draft"), &draft_id) ||
        draft_id != active_draft_->draft_id ||
        !ParseUint64Strict(FieldOrEmpty(fields, L"revision"), &req_revision) ||
        req_revision == 0 || req_revision < active_draft_->draft_revision) {
      SendResult(request_id, L"apply", false, L"skin_protocol_error");
      return;
    }
  }

  // Apply existing saved (or shared) skin without modifying skin files.
  std::string target_id;
  if (HasField(fields, L"id")) {
    if (!WideToAsciiStrict(FieldOrEmpty(fields, L"id"), &target_id) ||
        !weasel::IsValidSkinId(target_id)) {
      SendResult(request_id, L"apply", false, L"skin_invalid_draft");
      return;
    }
  } else if (active_draft_) {
    if (active_draft_->is_new_skin) {
      SendResult(request_id, L"apply", false, L"skin_invalid_draft");
      return;
    }
    target_id = active_draft_->skin_id;
  } else {
    SendResult(request_id, L"apply", false, L"skin_not_found");
    return;
  }

  // Validate full runtime decodability, dimensions, and 9-slice before apply!
  weasel::SkinCatalogEntry validated_entry;
  if (!weasel::ValidateSkinInCatalog(callbacks_.user_dir, callbacks_.shared_dir,
                                     target_id, &validated_entry)) {
    const wchar_t* err_code = (validated_entry.diagnostic_code == "not_found")
                                  ? L"skin_not_found"
                                  : L"skin_invalid_draft";
    SendResult(request_id, L"apply", false, err_code);
    return;
  }

  const uint64_t target_saved_rev = validated_entry.saved_revision;
  auto deploy_fn = callbacks_.run_deploy_skin;
  ++catalog_generation_;
  pending_thumb_entries_.clear();
  pending_thumb_index_ = 0;
  RunWorker(
      L"busy_skin_apply", request_id, L"apply", L"skin_deploy_failed",
      [this, request_id, target_id, target_saved_rev, expected_yaml,
       deploy_fn]() -> std::function<void()> {
        const weasel::SkinDeployResult dep =
            deploy_fn(target_id, expected_yaml);
        return [this, request_id, target_id, target_saved_rev, dep]() {
          const wchar_t* level = L"error";
          const wchar_t* code =
              MapSkinDeployStatusCode(dep.status, false, &level);
          const bool applied_live =
              (dep.status == weasel::SkinDeployStatus::kOk);
          const bool ok =
              applied_live ||
              (dep.status == weasel::SkinDeployStatus::kSavedPendingReload);
          if (ok) {
            active_skin_id_ = target_id;
            if (applied_live) {
              applied_skin_revision_ = target_saved_rev;
            }
            if (dep.new_file_hash != 0) {
              latest_custom_yaml_snapshot_ = {weasel::FileHashState::kPresent,
                                              dep.new_file_hash, ""};
              has_custom_yaml_snapshot_ = true;
            }
          } else if (dep.new_file_hash != 0) {
            latest_custom_yaml_snapshot_ = {weasel::FileHashState::kPresent,
                                            dep.new_file_hash, ""};
            has_custom_yaml_snapshot_ = true;
          }
          const bool needs_apply =
              (!applied_live || applied_skin_revision_ == 0 ||
               target_saved_rev != applied_skin_revision_);
          SkinFields extra;
          extra[L"skin_id"] = AsciiToWide(target_id);
          extra[L"saved_revision"] = std::to_wstring(target_saved_rev);
          extra[L"applied_revision"] =
              std::to_wstring(applied_live ? target_saved_rev
                                           : applied_skin_revision_);
          extra[L"needs_apply"] = needs_apply ? L"1" : L"0";
          if (!dep.backup_path.empty()) {
            extra[L"backup_name"] = dep.backup_path.filename().wstring();
          }
          SendResult(request_id, L"apply", ok, code, level, extra);
        };
      });
}

void SkinPanelController::HandleClear(uint64_t request_id,
                                      const SkinFields& /*fields*/) {
  if (callbacks_.is_host_busy && callbacks_.is_host_busy()) {
    SendResult(request_id, L"clear", false, L"skin_busy");
    return;
  }
  if (!callbacks_.run_deploy_skin) {
    SendResult(request_id, L"clear", false, L"skin_deploy_failed");
    return;
  }
  if (!has_custom_yaml_snapshot_) {
    RefreshCustomYamlSnapshot();
  }
  if (latest_custom_yaml_snapshot_.state == weasel::FileHashState::kReadError) {
    SendResult(request_id, L"clear", false, L"skin_deploy_failed");
    return;
  }

  const weasel::FileHashSnapshot expected_yaml = latest_custom_yaml_snapshot_;
  auto deploy_fn = callbacks_.run_deploy_skin;
  ++catalog_generation_;
  pending_thumb_entries_.clear();
  pending_thumb_index_ = 0;

  RunWorker(
      L"busy_skin_clear", request_id, L"clear", L"skin_deploy_failed",
      [this, request_id, expected_yaml, deploy_fn]() -> std::function<void()> {
        const weasel::SkinDeployResult dep =
            deploy_fn(std::string(), expected_yaml);
        return [this, request_id, dep]() {
          const wchar_t* level = L"error";
          const wchar_t* code =
              MapSkinDeployStatusCode(dep.status, true, &level);
          const bool ok =
              (dep.status == weasel::SkinDeployStatus::kOk ||
               dep.status == weasel::SkinDeployStatus::kSavedPendingReload);
          if (ok) {
            active_skin_id_.clear();
            applied_skin_revision_ = 0;
            if (dep.new_file_hash != 0) {
              latest_custom_yaml_snapshot_ = {weasel::FileHashState::kPresent,
                                              dep.new_file_hash, ""};
              has_custom_yaml_snapshot_ = true;
            }
          } else if (dep.new_file_hash != 0) {
            latest_custom_yaml_snapshot_ = {weasel::FileHashState::kPresent,
                                            dep.new_file_hash, ""};
            has_custom_yaml_snapshot_ = true;
          }
          SkinFields extra;
          if (!dep.backup_path.empty()) {
            extra[L"backup_name"] = dep.backup_path.filename().wstring();
          }
          SendResult(request_id, L"clear", ok, code, level, extra);
        };
      });
}

void SkinPanelController::HandleDiscard(uint64_t request_id,
                                        const SkinFields& fields) {
  if (!active_draft_) {
    SendResult(request_id, L"discard", false, L"skin_not_found");
    return;
  }
  std::string draft_id;
  uint64_t req_revision = 0;
  if (!WideToAsciiStrict(FieldOrEmpty(fields, L"draft"), &draft_id) ||
      draft_id != active_draft_->draft_id ||
      !ParseUint64Strict(FieldOrEmpty(fields, L"revision"), &req_revision) ||
      req_revision == 0 || req_revision < active_draft_->draft_revision) {
    SendResult(request_id, L"discard", false, L"skin_protocol_error");
    return;
  }
  active_draft_.reset();
  draft_asset_provider_->Bind(nullptr, true);
  active_draft_shared_readonly_ = false;
  active_draft_from_ssf_ = false;
  active_draft_source_skin_id_.clear();
  dark_overrides_ = DarkOverrideMask{};
  pending_preview_.reset();
  last_preview_request_id_ = 0;
  last_preview_revision_ = 0;
  SendResult(request_id, L"discard", true, L"skin_discarded");
}

}  // namespace hare
