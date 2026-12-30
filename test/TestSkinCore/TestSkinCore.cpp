// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include <windows.h>
#include <bcrypt.h>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <boost/archive/text_woarchive.hpp>
#include <boost/detail/lightweight_test.hpp>

#include <HareSkinStyle.h>
#include <HareSkinWire.h>
#include <ResponseParser.h>
#include <WeaselIPCData.h>
#include <WeaselStyleColor.h>
#include <WeaselUI.h>

#include "../../RimeWithWeasel/SkinConfig.h"
#include "../../RimeWithWeasel/SkinYaml.h"
#include "../../WeaselDeployer/SkinCatalog.h"
#include "../../WeaselDeployer/SkinImporter.h"
#include "../../WeaselDeployer/SkinPanel.h"
#include "../../WeaselDeployer/SkinStore.h"
#include "../../WeaselDeployer/SsfArchive.h"
#include "../../WeaselDeployer/SsfSkinConfig.h"
#include "../../WeaselUI/SkinGeometry.h"
#include "../../WeaselUI/SkinPng.h"
#include "../../WeaselUI/SkinSource.h"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace weasel;

fs::path FixtureRoot() {
  wchar_t module_path[MAX_PATH] = {};
  const DWORD len = GetModuleFileNameW(
      nullptr, module_path, static_cast<DWORD>(std::size(module_path)));
  BOOST_TEST(len != 0 && len < std::size(module_path));
  const fs::path base =
      (len == 0 || len >= std::size(module_path))
          ? fs::current_path()
          : fs::path(module_path).parent_path();
  const fs::path dir = base / L"TestSkinCore.fixtures";
  std::error_code ec;
  fs::create_directories(dir, ec);
  BOOST_TEST(!ec);
  return dir;
}

void WriteBinaryFile(const fs::path& path, const std::string& content) {
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  BOOST_TEST(!ec);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  BOOST_TEST(out.is_open());
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  out.close();
  BOOST_TEST(out.good());
}

int ColorKeyIndex(const char* key) {
  const auto& keys = GetColorKeys();
  for (size_t i = 0; i < keys.size(); ++i) {
    if (std::strcmp(keys[i], key) == 0)
      return static_cast<int>(i);
  }
  return -1;
}

std::wstring SerializeUIStyle(const UIStyle& style) {
  std::wstringstream ss;
  boost::archive::text_woarchive oa(ss);
  oa << style;
  return ss.str();
}

SkinStyle MakeSampleFullSkin() {
  SkinStyle s;
  s.version = kSkinFormatVersion;
  s.root = SkinRootKind::User;
  s.skin_id = "moon-rabbit_01";
  s.variant = SkinVariant::Dark;
  s.revision = 0x123456789abcdef0ULL;

  s.has_background = true;
  s.background.asset.root = s.root;
  s.background.asset.skin_id = s.skin_id;
  s.background.asset.filename = L"bg-dark-月兔.png";
  s.background.asset.width = 400;
  s.background.asset.height = 200;
  s.background.asset.file_size = 123456;
  s.background.asset.revision = 0xfeedface01020304ULL;
  s.background.mode = SkinBgMode::NineSlice;
  s.background.slice = {24, 20, 24, 20};
  s.background.padding = {10, 6, 12, 8};

  SkinSprite sp;
  sp.asset.root = s.root;
  sp.asset.skin_id = s.skin_id;
  sp.asset.filename = L"立绘 01.png";
  sp.asset.width = 256;
  sp.asset.height = 384;
  sp.asset.file_size = 654321;
  sp.asset.revision = 0x0a0b0c0d0e0f1011ULL;
  sp.anchor = SkinAnchor::TopRight;
  sp.pivot = SkinAnchor::BottomLeft;
  sp.offset_x = -12;
  sp.offset_y = 18;
  sp.scale_thousandths = 750;
  sp.z_order = SkinSpriteZOrder::Foreground;
  s.sprites.push_back(std::move(sp));

  const int idx_back = ColorKeyIndex("back_color");
  const int idx_cand = ColorKeyIndex("candidate_text_color");
  const int idx_hilite = ColorKeyIndex("hilited_candidate_back_color");
  BOOST_TEST(idx_back >= 0 && idx_cand >= 0 && idx_hilite >= 0);
  s.color_mask = (1u << idx_back) | (1u << idx_cand) | (1u << idx_hilite);
  s.colors[idx_back] = 0xFF322329u;
  s.colors[idx_cand] = 0xFFFCF4F8u;
  s.colors[idx_hilite] = 0xFFF4C9DCu;
  return s;
}

// ---------------------------------------------------------------------------
// 1. skin.yaml v1 parsing, limits, inheritance, color normalization & Rime
//    override precedence
// ---------------------------------------------------------------------------
void TestManifestValidFullAndMinimal() {
  const std::string full_yaml =
      "\xEF\xBB\xBF"  // UTF-8 BOM
      "# 中文注释测试\r\n"
      "version: 1\r\n"
      "name: \"月兔\"\r\n"
      "author: \"Example\"\r\n"
      "background:\r\n"
      "  image: \"background.png\"\r\n"
      "  mode: nine_slice\r\n"
      "  slice: [24, 20, 24, 20]\r\n"
      "  padding: [10, 6, 10, 6]\r\n"
      "sprite:\r\n"
      "  image: \"character.png\"\r\n"
      "  anchor: top_right\r\n"
      "  pivot: bottom_left\r\n"
      "  offset: [-12, 18]\r\n"
      "  scale: 0.75\r\n"
      "  z_order: foreground\r\n"
      "colors:\r\n"
      "  color_format: argb\r\n"
      "  back_color: \"0xFFF8F4FC\"\r\n"
      "  text_color: \"0xFF292332\"\r\n"
      "  candidate_text_color: \"0xFF292332\"\r\n"
      "  hilited_candidate_back_color: \"0xFFDCC9F4\"\r\n"
      "  hilited_candidate_text_color: \"0xFF21172D\"\r\n"
      "dark:\r\n"
      "  background:\r\n"
      "    image: \"background-dark.png\"\r\n"
      "  sprite:\r\n"
      "    image: \"character-dark.png\"\r\n"
      "  colors:\r\n"
      "    back_color: \"0xFF292332\"\r\n"
      "    candidate_text_color: \"0xFFF8F4FC\"\r\n";

  SkinManifest m;
  std::string err;
  BOOST_TEST(ParseSkinManifestYaml(full_yaml, "moon-rabbit", &m, &err));
  BOOST_TEST_EQ(m.version, 1u);
  BOOST_TEST(m.name == L"月兔");
  BOOST_TEST(m.author == L"Example");

  // Light checks
  BOOST_TEST(m.light.background_image == L"background.png");
  BOOST_TEST(m.light.background_mode == SkinBgMode::NineSlice);
  BOOST_TEST(m.light.background_slice == (SkinInsets{24, 20, 24, 20}));
  BOOST_TEST(m.light.background_padding == (SkinInsets{10, 6, 10, 6}));
  BOOST_TEST(m.light.sprites.size() == 1u);
  BOOST_TEST(m.light.sprites[0].image == L"character.png");
  BOOST_TEST(m.light.sprites[0].anchor == SkinAnchor::TopRight);
  BOOST_TEST(m.light.sprites[0].pivot == SkinAnchor::BottomLeft);
  BOOST_TEST_EQ(m.light.sprites[0].offset_x, -12);
  BOOST_TEST_EQ(m.light.sprites[0].offset_y, 18);
  BOOST_TEST_EQ(m.light.sprites[0].scale_thousandths, 750);
  BOOST_TEST(m.light.sprites[0].z_order == SkinSpriteZOrder::Foreground);

  // ARGB 0xFFF8F4FC -> ABGR 0xFFFCF4F8
  const int idx_back = ColorKeyIndex("back_color");
  const int idx_text = ColorKeyIndex("text_color");
  const int idx_cand = ColorKeyIndex("candidate_text_color");
  BOOST_TEST((m.light.colors.mask & (1u << idx_back)) != 0);
  BOOST_TEST_EQ(m.light.colors.colors[idx_back], 0xFFFCF4F8u);
  BOOST_TEST_EQ(m.light.colors.colors[idx_text], 0xFF322329u);
  BOOST_TEST_EQ(m.light.colors.colors[idx_cand], 0xFF322329u);

  // Dark partial inheritance: keeps nine_slice/slice/padding/anchor/pivot/offset/scale/z_order/text_color/color_format
  BOOST_TEST(m.dark.background_image == L"background-dark.png");
  BOOST_TEST(m.dark.background_mode == SkinBgMode::NineSlice);
  BOOST_TEST(m.dark.background_slice == (SkinInsets{24, 20, 24, 20}));
  BOOST_TEST(m.dark.background_padding == (SkinInsets{10, 6, 10, 6}));
  BOOST_TEST(m.dark.sprites.size() == 1u);
  BOOST_TEST(m.dark.sprites[0].image == L"character-dark.png");
  BOOST_TEST(m.dark.sprites[0].anchor == SkinAnchor::TopRight);
  BOOST_TEST(m.dark.sprites[0].pivot == SkinAnchor::BottomLeft);
  BOOST_TEST_EQ(m.dark.sprites[0].offset_x, -12);
  BOOST_TEST_EQ(m.dark.sprites[0].offset_y, 18);
  BOOST_TEST_EQ(m.dark.sprites[0].scale_thousandths, 750);
  BOOST_TEST(m.dark.sprites[0].z_order == SkinSpriteZOrder::Foreground);
  BOOST_TEST_EQ(m.dark.colors.colors[idx_back], 0xFF322329u);
  BOOST_TEST_EQ(m.dark.colors.colors[idx_cand], 0xFFFCF4F8u);
  BOOST_TEST_EQ(m.dark.colors.colors[idx_text], 0xFF322329u);

  // Minimal manifest (sprite only, defaults applied, name defaults to ID)
  const std::string min_yaml =
      "version: 1\n"
      "sprite:\n"
      "  image: \"ch.png\"\n";
  SkinManifest min_m;
  BOOST_TEST(ParseSkinManifestYaml(min_yaml, "minimal-1", &min_m, &err));
  BOOST_TEST(min_m.name == L"minimal-1");
  BOOST_TEST(!min_m.light.has_background());
  BOOST_TEST(min_m.light.has_sprites());
  BOOST_TEST(min_m.light.background_mode == SkinBgMode::Stretch);
  BOOST_TEST(min_m.light.sprites[0].anchor == SkinAnchor::TopRight);
  BOOST_TEST(min_m.light.sprites[0].pivot == SkinAnchor::BottomLeft);
  BOOST_TEST_EQ(min_m.light.sprites[0].scale_thousandths, 1000);
  BOOST_TEST(min_m.light.sprites[0].z_order == SkinSpriteZOrder::BehindText);
  BOOST_TEST(min_m.dark.sprites.size() == 1u &&
             min_m.dark.sprites[0].image == L"ch.png");
}

void TestManifestColorFormats() {
  const int idx = ColorKeyIndex("back_color");
  SkinManifest m;
  // RGBA 0x112233FF -> R=11, G=22, B=33, A=FF -> ABGR 0xFF332211
  BOOST_TEST(ParseSkinManifestYaml(
      "version: 1\nbackground:\n  image: \"b.png\"\ncolors:\n  color_format: rgba\n  back_color: \"0x112233FF\"\n",
      "c-rgba", &m));
  BOOST_TEST_EQ(m.light.colors.colors[idx], 0xFF332211u);

  // ABGR default: 0xAA332211 -> unchanged
  BOOST_TEST(ParseSkinManifestYaml(
      "version: 1\nbackground:\n  image: \"b.png\"\ncolors:\n  back_color: \"0xAA332211\"\n",
      "c-abgr", &m));
  BOOST_TEST_EQ(m.light.colors.colors[idx], 0xAA332211u);

  // ARGB 0xAA112233 -> ABGR 0xAA332211
  BOOST_TEST(ParseSkinManifestYaml(
      "version: 1\nbackground:\n  image: \"b.png\"\ncolors:\n  color_format: argb\n  back_color: \"0xAA112233\"\n",
      "c-argb", &m));
  BOOST_TEST_EQ(m.light.colors.colors[idx], 0xAA332211u);
}

void TestManifestRejectionsAndLimits() {
  SkinManifest m;
  std::string err;

  // Missing / unsupported / non-integer version
  BOOST_TEST(!ParseSkinManifestYaml("background:\n  image: \"a.png\"\n", "id1", &m));
  BOOST_TEST(!ParseSkinManifestYaml("version: 2\nbackground:\n  image: \"a.png\"\n", "id1", &m));
  BOOST_TEST(!ParseSkinManifestYaml("version: 0\nbackground:\n  image: \"a.png\"\n", "id1", &m));
  BOOST_TEST(!ParseSkinManifestYaml("version: \"1\"\nbackground:\n  image: \"a.png\"\n", "id1", &m));

  // No image at all
  BOOST_TEST(!ParseSkinManifestYaml("version: 1\nname: \"empty\"\n", "id1", &m));

  // Dark clears the only image
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nbackground:\n  image: \"a.png\"\ndark:\n  background:\n    image: \"\"\n",
      "id1", &m));

  // > 64 KiB manifest
  {
    std::string huge = "version: 1\nbackground:\n  image: \"a.png\"\n# ";
    huge.append(kSkinManifestMaxBytes + 16, 'x');
    SkinYamlNode root;
    SkinYamlError yerr = SkinYamlError::kOk;
    BOOST_TEST(!ParseSkinYamlDocument(huge, SkinYamlLimits{}, &root, &yerr));
    BOOST_TEST(yerr == SkinYamlError::kTooLarge);
    BOOST_TEST(!ParseSkinManifestYaml(huge, "id1", &m));
  }

  // Nesting depth > 8 vs == 8
  {
    std::string depth8 = "a: {b: {c: {d: {e: {f: {g: {h: 1}}}}}}}\n";
    SkinYamlNode root;
    SkinYamlError yerr = SkinYamlError::kOk;
    BOOST_TEST(ParseSkinYamlDocument(depth8, SkinYamlLimits{}, &root, &yerr));

    std::string depth9 = "a: {b: {c: {d: {e: {f: {g: {h: {i: 1}}}}}}}}\n";
    BOOST_TEST(!ParseSkinYamlDocument(depth9, SkinYamlLimits{}, &root, &yerr));
    BOOST_TEST(yerr == SkinYamlError::kMaxDepthExceeded);
  }

  // > 256 scalar values
  {
    std::string seq257 = "items: [";
    for (int i = 0; i < 257; ++i) {
      if (i > 0)
        seq257 += ",";
      seq257 += std::to_string(i);
    }
    seq257 += "]\n";
    SkinYamlNode root;
    SkinYamlError yerr = SkinYamlError::kOk;
    BOOST_TEST(!ParseSkinYamlDocument(seq257, SkinYamlLimits{}, &root, &yerr));
    BOOST_TEST(yerr == SkinYamlError::kMaxScalarsExceeded);
  }

  // Duplicate keys
  {
    const std::string dup =
        "version: 1\nbackground:\n  image: \"a.png\"\n  image: \"b.png\"\n";
    SkinYamlNode root;
    SkinYamlError yerr = SkinYamlError::kOk;
    BOOST_TEST(!ParseSkinYamlDocument(dup, SkinYamlLimits{}, &root, &yerr));
    BOOST_TEST(yerr == SkinYamlError::kDuplicateKey);
    BOOST_TEST(!ParseSkinManifestYaml(dup, "id1", &m));
  }

  // YAML aliases
  {
    const std::string alias_yaml =
        "version: 1\nbackground: &bg\n  image: \"a.png\"\ndark:\n  background: *bg\n";
    SkinYamlNode root;
    SkinYamlError yerr = SkinYamlError::kOk;
    BOOST_TEST(!ParseSkinYamlDocument(alias_yaml, SkinYamlLimits{}, &root, &yerr));
    BOOST_TEST(yerr == SkinYamlError::kAliasNotAllowed);
  }

  // Custom tags
  {
    const std::string tag_yaml =
        "version: 1\nbackground:\n  image: !custom \"a.png\"\n";
    SkinYamlNode root;
    SkinYamlError yerr = SkinYamlError::kOk;
    BOOST_TEST(!ParseSkinYamlDocument(tag_yaml, SkinYamlLimits{}, &root, &yerr));
    BOOST_TEST(yerr == SkinYamlError::kTagNotAllowed);
  }

  // Merge keys
  {
    const std::string merge_yaml =
        "version: 1\nbackground:\n  <<: {image: \"a.png\"}\n";
    SkinYamlNode root;
    SkinYamlError yerr = SkinYamlError::kOk;
    BOOST_TEST(!ParseSkinYamlDocument(merge_yaml, SkinYamlLimits{}, &root, &yerr));
    BOOST_TEST(yerr == SkinYamlError::kMergeKeyNotAllowed);
  }

  // Multiple documents
  {
    const std::string multi_doc =
        "---\nversion: 1\nbackground:\n  image: \"a.png\"\n---\nversion: 1\n";
    SkinYamlNode root;
    SkinYamlError yerr = SkinYamlError::kOk;
    BOOST_TEST(!ParseSkinYamlDocument(multi_doc, SkinYamlLimits{}, &root, &yerr));
    BOOST_TEST(yerr == SkinYamlError::kMultipleDocuments);
  }

  // Out-of-range slice, padding, offset, scale, enum values
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nbackground:\n  image: \"a.png\"\n  slice: [-1, 0, 0, 0]\n", "id1", &m));
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nbackground:\n  image: \"a.png\"\n  slice: [1, 2, 3]\n", "id1", &m));
  BOOST_TEST(ParseSkinManifestYaml(
      "version: 1\nbackground:\n  image: \"a.png\"\n  padding: [0, 0, 270, 0]\n", "id1", &m));
  BOOST_TEST(ParseSkinManifestYaml(
      "version: 1\nbackground:\n  image: \"a.png\"\n  padding: [512, 512, 512, 512]\n", "id1", &m));
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nbackground:\n  image: \"a.png\"\n  padding: [0, 0, 513, 0]\n", "id1", &m));
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nbackground:\n  image: \"a.png\"\n  mode: tiled\n", "id1", &m));
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nsprite:\n  image: \"a.png\"\n  offset: [-4097, 0]\n", "id1", &m));
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nsprite:\n  image: \"a.png\"\n  offset: [0, 4097]\n", "id1", &m));
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nsprite:\n  image: \"a.png\"\n  scale: 0.04\n", "id1", &m));
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nsprite:\n  image: \"a.png\"\n  scale: 4.01\n", "id1", &m));
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nsprite:\n  image: \"a.png\"\n  scale: .inf\n", "id1", &m));
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nsprite:\n  image: \"a.png\"\n  anchor: middle_left\n", "id1", &m));
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nsprite:\n  image: \"a.png\"\n  pivot: invalid\n", "id1", &m));
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nsprite:\n  image: \"a.png\"\n  z_order: overlay\n", "id1", &m));
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nbackground:\n  image: \"a.png\"\ncolors:\n  color_format: hsv\n", "id1", &m));
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nbackground:\n  image: \"a.png\"\ncolors:\n  back_color: \"not-a-color\"\n", "id1", &m));

  // Positive 9-slice center validation once dimensions are known
  SkinBackground bg;
  bg.asset.root = SkinRootKind::User;
  bg.asset.skin_id = "id1";
  bg.asset.filename = L"bg.png";
  bg.asset.width = 100;
  bg.asset.height = 80;
  bg.mode = SkinBgMode::NineSlice;
  bg.slice = {49, 39, 50, 40};  // 99 < 100, 79 < 80 -> positive center!
  BOOST_TEST(IsValidSkinBackground(bg));
  bg.slice = {50, 20, 50, 20};  // 100 >= 100 -> zero center width -> invalid!
  BOOST_TEST(!IsValidSkinBackground(bg));
  bg.slice = {20, 41, 20, 40};  // 81 >= 80 -> negative center height -> invalid!
  BOOST_TEST(!IsValidSkinBackground(bg));
}

void TestYamlByteSpansWithBomChineseCrlf() {
  const std::string doc =
      "\xEF\xBB\xBF"
      "# 中文注释\r\n"
      "patch:\r\n"
      "  \"style/skin\": \"moon-rabbit\"\r\n";
  std::vector<SkinYamlEvent> events;
  SkinYamlError err = SkinYamlError::kOk;
  BOOST_TEST(InspectYamlEvents(doc, SkinYamlLimits{}, &events, &err));
  bool found_val = false;
  for (const auto& ev : events) {
    if (ev.kind == SkinYamlEventKind::kScalar && ev.value == "moon-rabbit") {
      const std::string slice =
          doc.substr(ev.span.start_byte, ev.span.end_byte - ev.span.start_byte);
      BOOST_TEST(slice == "\"moon-rabbit\"");
      found_val = true;
    }
  }
  BOOST_TEST(found_val);
}

// ---------------------------------------------------------------------------
// 2. Discovery, security validation, color precedence & mock RimeConfig
// ---------------------------------------------------------------------------
void TestSecurityPathAndIdValidation() {
  // Skin IDs
  BOOST_TEST(IsValidSkinId("a"));
  BOOST_TEST(IsValidSkinId("moon-rabbit_01"));
  BOOST_TEST(IsValidSkinId(std::string(64, 'a')));
  BOOST_TEST(!IsValidSkinId(""));
  BOOST_TEST(!IsValidSkinId(std::string(65, 'a')));
  BOOST_TEST(!IsValidSkinId("Moon"));
  BOOST_TEST(!IsValidSkinId("-leading"));
  BOOST_TEST(!IsValidSkinId("_leading"));
  BOOST_TEST(!IsValidSkinId("a/b"));
  BOOST_TEST(!IsValidSkinId("a..b"));
  BOOST_TEST(!IsValidSkinId("con"));
  BOOST_TEST(!IsValidSkinId("nul"));
  BOOST_TEST(!IsValidSkinId("com1"));
  BOOST_TEST(!IsValidSkinId("lpt9"));

  // Asset filenames
  BOOST_TEST(IsValidSkinAssetFilename(L"background.png"));
  BOOST_TEST(IsValidSkinAssetFilename(L"立绘-01.png"));
  BOOST_TEST(IsValidSkinAssetFilename(std::wstring(128, L'a')));
  BOOST_TEST(!IsValidSkinAssetFilename(L""));
  BOOST_TEST(!IsValidSkinAssetFilename(std::wstring(129, L'a')));
  BOOST_TEST(!IsValidSkinAssetFilename(L"."));
  BOOST_TEST(!IsValidSkinAssetFilename(L".."));
  BOOST_TEST(!IsValidSkinAssetFilename(L"../a.png"));
  BOOST_TEST(!IsValidSkinAssetFilename(L"sub/a.png"));
  BOOST_TEST(!IsValidSkinAssetFilename(L"sub\\a.png"));
  BOOST_TEST(!IsValidSkinAssetFilename(L"a.png:stream"));
  BOOST_TEST(!IsValidSkinAssetFilename(L"C:a.png"));
  BOOST_TEST(!IsValidSkinAssetFilename(L"CON"));
  BOOST_TEST(!IsValidSkinAssetFilename(L"con.png"));
  BOOST_TEST(!IsValidSkinAssetFilename(L"NUL.png"));
  BOOST_TEST(!IsValidSkinAssetFilename(L"aux.tar.gz"));
  BOOST_TEST(!IsValidSkinAssetFilename(L"PrN.jpg"));
  BOOST_TEST(!IsValidSkinAssetFilename(L"COM1.png"));
  BOOST_TEST(!IsValidSkinAssetFilename(L"lpt9.bmp"));
  BOOST_TEST(!IsValidSkinAssetFilename(L"bg.png."));
  BOOST_TEST(!IsValidSkinAssetFilename(L"bg.png "));
  BOOST_TEST(!IsValidSkinAssetFilename(L"bg\t.png"));
  BOOST_TEST(!IsValidSkinAssetFilename(L"bg\n.png"));
  BOOST_TEST(!IsValidSkinAssetFilename(std::wstring(L"bg") + wchar_t(0x7F) + L".png"));
  BOOST_TEST(!IsValidSkinAssetFilename(L"bg*.png"));
  BOOST_TEST(!IsValidSkinAssetFilename(L"bg?.png"));
  BOOST_TEST(!IsValidSkinAssetFilename(L"bg|x.png"));
  // Unpaired high surrogate
  std::wstring bad_surr = L"a";
  bad_surr.push_back(static_cast<wchar_t>(0xD800));
  bad_surr += L".png";
  BOOST_TEST(!IsValidSkinAssetFilename(bad_surr));
}

struct MockRimeConfigData {
  std::map<std::string, std::string> strings;
};

Bool MockConfigGetString(RimeConfig* config,
                         const char* key,
                         char* value,
                         size_t buffer_size) {
  if (!config || !config->ptr || !key || !value || buffer_size == 0)
    return False;
  const auto* data = static_cast<const MockRimeConfigData*>(config->ptr);
  const auto it = data->strings.find(key);
  if (it == data->strings.end())
    return False;
  if (it->second.size() >= buffer_size)
    return False;
  std::memcpy(value, it->second.c_str(), it->second.size() + 1);
  return True;
}

void TestDiscoveryShadowingColorPrecedenceAndReparse() {
  const fs::path base = FixtureRoot() / L"discovery";
  const fs::path user_dir = base / L"user";
  const fs::path shared_dir = base / L"shared";

  // 1) Shared-only skin
  WriteBinaryFile(
      shared_dir / L"skins" / L"shared-only" / L"skin.yaml",
      "version: 1\nbackground:\n  image: \"bg.png\"\ncolors:\n  color_format: argb\n  back_color: \"0xFF102030\"\n  text_color: \"0xFF405060\"\ndark:\n  colors:\n    back_color: \"0xFF010203\"\n");
  WriteBinaryFile(shared_dir / L"skins" / L"shared-only" / L"bg.png", "PNG1");

  auto res_shared = ResolveSkinFromDirectories(
      user_dir, shared_dir, "shared-only", SkinThemePreference::Auto, false);
  BOOST_TEST(res_shared.status == SkinResolveStatus::kOk);
  BOOST_TEST(res_shared.skin != nullptr);
  BOOST_TEST(res_shared.skin->root == SkinRootKind::Shared);
  BOOST_TEST(res_shared.skin->variant == SkinVariant::Light);
  BOOST_TEST_EQ(res_shared.skin->background.asset.file_size, 4u);

  // 2) User shadows shared completely (valid user wins)
  WriteBinaryFile(
      shared_dir / L"skins" / L"shadow-valid" / L"skin.yaml",
      "version: 1\nbackground:\n  image: \"shared.png\"\n");
  WriteBinaryFile(shared_dir / L"skins" / L"shadow-valid" / L"shared.png", "SH");
  WriteBinaryFile(
      user_dir / L"skins" / L"shadow-valid" / L"skin.yaml",
      "version: 1\nbackground:\n  image: \"user.png\"\n");
  WriteBinaryFile(user_dir / L"skins" / L"shadow-valid" / L"user.png", "USR");

  auto res_user = ResolveSkinFromDirectories(
      user_dir, shared_dir, "shadow-valid", SkinThemePreference::Auto, false);
  BOOST_TEST(res_user.status == SkinResolveStatus::kOk);
  BOOST_TEST(res_user.skin->root == SkinRootKind::User);
  BOOST_TEST(res_user.skin->background.asset.filename == L"user.png");

  // 3) Invalid user skin does NOT fall back to valid shared skin!
  WriteBinaryFile(
      shared_dir / L"skins" / L"shadow-broken" / L"skin.yaml",
      "version: 1\nbackground:\n  image: \"good.png\"\n");
  WriteBinaryFile(shared_dir / L"skins" / L"shadow-broken" / L"good.png", "OK");
  WriteBinaryFile(
      user_dir / L"skins" / L"shadow-broken" / L"skin.yaml",
      "version: 99\nbackground:\n  image: \"bad.png\"\n");

  auto res_broken = ResolveSkinFromDirectories(
      user_dir, shared_dir, "shadow-broken", SkinThemePreference::Auto, false);
  BOOST_TEST(res_broken.status == SkinResolveStatus::kInvalidManifest);
  BOOST_TEST(res_broken.skin == nullptr);

  // 4) Color override precedence & forced theme via ResolveSkinFromRimeConfig
  RimeApi mock_api{};
  mock_api.config_get_string = &MockConfigGetString;

  MockRimeConfigData cfg_data;
  cfg_data.strings["style/skin"] = "shared-only";
  cfg_data.strings["style/skin_theme"] = "auto";
  cfg_data.strings["style/skin_colors/color_format"] = "argb";
  cfg_data.strings["style/skin_colors/candidate_text_color"] = "0xFF112233";
  cfg_data.strings["style/skin_colors/text_color"] = "0xFF778899";
  cfg_data.strings["style/skin_colors_dark/candidate_text_color"] = "0xFFAABBCC";
  RimeConfig mock_cfg{&cfg_data};

  const int idx_back = ColorKeyIndex("back_color");
  const int idx_text = ColorKeyIndex("text_color");
  const int idx_cand = ColorKeyIndex("candidate_text_color");

  // Light mode: skin light colors + skin_colors (NOT skin_colors_dark)
  SkinStylePtr light_skin = ResolveSkinFromRimeConfig(
      &mock_api, &mock_cfg, false, user_dir, shared_dir);
  BOOST_TEST(light_skin != nullptr);
  BOOST_TEST(light_skin->variant == SkinVariant::Light);
  BOOST_TEST_EQ(light_skin->colors[idx_back], 0xFF302010u);  // from manifest light
  BOOST_TEST_EQ(light_skin->colors[idx_text], 0xFF998877u);  // overridden by skin_colors
  BOOST_TEST_EQ(light_skin->colors[idx_cand], 0xFF332211u);  // from skin_colors

  // Dark mode: skin dark colors + skin_colors + skin_colors_dark
  SkinStylePtr dark_skin = ResolveSkinFromRimeConfig(
      &mock_api, &mock_cfg, true, user_dir, shared_dir);
  BOOST_TEST(dark_skin != nullptr);
  BOOST_TEST(dark_skin->variant == SkinVariant::Dark);
  BOOST_TEST_EQ(dark_skin->colors[idx_back], 0xFF030201u);  // from manifest dark
  BOOST_TEST_EQ(dark_skin->colors[idx_text], 0xFF998877u);  // from skin_colors
  BOOST_TEST_EQ(dark_skin->colors[idx_cand], 0xFFCCBBAAu);  // overridden by skin_colors_dark
  BOOST_TEST(light_skin->revision != dark_skin->revision);

  // Forced light overrides system dark mode
  cfg_data.strings["style/skin_theme"] = "light";
  SkinStylePtr forced_light = ResolveSkinFromRimeConfig(
      &mock_api, &mock_cfg, true, user_dir, shared_dir);
  BOOST_TEST(forced_light != nullptr);
  BOOST_TEST(forced_light->variant == SkinVariant::Light);

  // Forced dark overrides system light mode
  cfg_data.strings["style/skin_theme"] = "dark";
  SkinStylePtr forced_dark = ResolveSkinFromRimeConfig(
      &mock_api, &mock_cfg, false, user_dir, shared_dir);
  BOOST_TEST(forced_dark != nullptr);
  BOOST_TEST(forced_dark->variant == SkinVariant::Dark);

  // Revision changes when color overrides change
  cfg_data.strings["style/skin_colors_dark/candidate_text_color"] = "0xFFCCDDEE";
  SkinStylePtr dark_skin_2 = ResolveSkinFromRimeConfig(
      &mock_api, &mock_cfg, false, user_dir, shared_dir);
  BOOST_TEST(dark_skin_2 != nullptr);
  BOOST_TEST(dark_skin_2->revision != forced_dark->revision);

  // 5) Reparse-point rejection via NTFS directory junction (no admin needed)
  const fs::path outside_target = base / L"outside-target";
  WriteBinaryFile(outside_target / L"skin.yaml",
                  "version: 1\nbackground:\n  image: \"bg.png\"\n");
  WriteBinaryFile(outside_target / L"bg.png", "OUTSIDE");

  const fs::path junction_path = user_dir / L"skins" / L"junc-skin";
  const DWORD existing_attrs = GetFileAttributesW(junction_path.c_str());
  if (existing_attrs == INVALID_FILE_ATTRIBUTES) {
    std::wstring cmd = L"cmd.exe /c mklink /J \"" + junction_path.wstring() +
                       L"\" \"" + outside_target.wstring() + L"\" >nul 2>&1";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cmd_buf(cmd.begin(), cmd.end());
    cmd_buf.push_back(L'\0');
    if (CreateProcessW(nullptr, cmd_buf.data(), nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
      WaitForSingleObject(pi.hProcess, 5000);
      CloseHandle(pi.hThread);
      CloseHandle(pi.hProcess);
    }
  }
  const DWORD junc_attrs = GetFileAttributesW(junction_path.c_str());
  if (junc_attrs != INVALID_FILE_ATTRIBUTES &&
      (junc_attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    auto junc_res = ResolveSkinFromDirectories(
        user_dir, shared_dir, "junc-skin", SkinThemePreference::Auto, false);
    BOOST_TEST(junc_res.skin == nullptr);
    BOOST_TEST(junc_res.status != SkinResolveStatus::kOk);
  }
}

// ---------------------------------------------------------------------------
// 3. Wire codec, ResponseParser / Styler / SkinDeserializer, pipe capacity
//    and Boost UIStyle archive byte-for-byte identity
// ---------------------------------------------------------------------------
void TestWireCodecAndResponseParser() {
  // Full round trip
  const SkinStyle full = MakeSampleFullSkin();
  const SkinStylePtr full_ptr = std::make_shared<const SkinStyle>(full);
  std::wstring encoded;
  BOOST_TEST(EncodeSkinWireRecord(full_ptr, &encoded));
  BOOST_TEST(!encoded.empty());
  BOOST_TEST(encoded.size() <= kSkinWireMaxLength);
  for (wchar_t c : encoded) {
    BOOST_TEST(c >= 0x21 && c <= 0x7E);
  }

  SkinStylePtr decoded;
  BOOST_TEST(DecodeSkinWireRecord(encoded, &decoded) ==
             SkinWireDecodeStatus::kSkin);
  BOOST_TEST(decoded != nullptr);
  BOOST_TEST(*decoded == full);

  // Minimal round trip (background only, no colors)
  SkinStyle minimal;
  minimal.version = 1;
  minimal.root = SkinRootKind::Shared;
  minimal.skin_id = "simple";
  minimal.variant = SkinVariant::Light;
  minimal.revision = 42;
  minimal.has_background = true;
  minimal.background.asset.root = SkinRootKind::Shared;
  minimal.background.asset.skin_id = "simple";
  minimal.background.asset.filename = L"bg.png";
  minimal.background.asset.file_size = 100;
  minimal.background.asset.revision = 99;
  std::wstring min_enc;
  BOOST_TEST(EncodeSkinWireRecord(std::make_shared<const SkinStyle>(minimal),
                                  &min_enc));
  SkinStylePtr min_dec;
  BOOST_TEST(DecodeSkinWireRecord(min_enc, &min_dec) ==
             SkinWireDecodeStatus::kSkin);
  BOOST_TEST(min_dec != nullptr);
  BOOST_TEST(*min_dec == minimal);

  // Explicit clear "0"
  std::wstring clear_enc;
  BOOST_TEST(EncodeSkinWireRecord(nullptr, &clear_enc));
  BOOST_TEST(clear_enc == L"0");
  SkinStylePtr clear_dec = full_ptr;
  BOOST_TEST(DecodeSkinWireRecord(clear_enc, &clear_dec) ==
             SkinWireDecodeStatus::kCleared);
  BOOST_TEST(clear_dec == nullptr);

  // Reject malformed / unknown-version / oversized records
  SkinStylePtr bad_out = full_ptr;
  BOOST_TEST(DecodeSkinWireRecord(L"", &bad_out) == SkinWireDecodeStatus::kInvalid);
  BOOST_TEST(bad_out == nullptr);
  BOOST_TEST(DecodeSkinWireRecord(L"2|0|simple|0|1|0|0|0", &bad_out) ==
             SkinWireDecodeStatus::kInvalid);
  BOOST_TEST(DecodeSkinWireRecord(L"0|extra", &bad_out) ==
             SkinWireDecodeStatus::kInvalid);
  BOOST_TEST(DecodeSkinWireRecord(encoded + L"|extra", &bad_out) ==
             SkinWireDecodeStatus::kInvalid);
  BOOST_TEST(DecodeSkinWireRecord(L"1|0|simple|0|1|0|0|0", &bad_out) ==
             SkinWireDecodeStatus::kInvalid);  // no image!
  BOOST_TEST(DecodeSkinWireRecord(L"1|0|../evil|0|1|1|bg.png|0|0|10|1|0|0|0|0|0|0|0|0|0|0|0",
                                  &bad_out) == SkinWireDecodeStatus::kInvalid);
  BOOST_TEST(DecodeSkinWireRecord(L"1|0|simple|0|1|1|..%2Fevil.png|0|0|10|1|0|0|0|0|0|0|0|0|0|0|0",
                                  &bad_out) == SkinWireDecodeStatus::kInvalid);
  BOOST_TEST(DecodeSkinWireRecord(L"1|0|simple|0|1|1|bad%ZZ.png|0|0|10|1|0|0|0|0|0|0|0|0|0|0|0",
                                  &bad_out) == SkinWireDecodeStatus::kInvalid);
  BOOST_TEST(DecodeSkinWireRecord(L"1|0|simple|0|1|1|bad%00.png|0|0|10|1|0|0|0|0|0|0|0|0|0|0|0",
                                  &bad_out) == SkinWireDecodeStatus::kInvalid);
  BOOST_TEST(DecodeSkinWireRecord(std::wstring(kSkinWireMaxLength + 1, L'1'),
                                  &bad_out) == SkinWireDecodeStatus::kInvalid);

  // Boost UIStyle archive MUST be 100% byte-for-byte identical with vs without skin
  UIStyle plain_style;
  plain_style.font_face = L"Microsoft YaHei";
  plain_style.font_point = 14;
  plain_style.back_color = static_cast<int>(0xFF112233u);
  plain_style.text_color = static_cast<int>(0xFF445566u);
  plain_style.margin_x = 12;
  plain_style.margin_y = 8;

  UIStyle skinned_style = plain_style;
  skinned_style.skin = full_ptr;
  const std::wstring plain_archive = SerializeUIStyle(plain_style);
  const std::wstring skinned_archive = SerializeUIStyle(skinned_style);
  BOOST_TEST(plain_archive == skinned_archive);

  // End-to-end ResponseParser: style + skin
  std::wstring commit;
  Context ctx;
  Status status;
  Config cfg;
  UIStyle client_style;
  {
    std::wstring resp =
        L"action=ctx,style,skin\n"
        L"ctx.preedit=nihao\n"
        L"style=" + plain_archive + L"\n"
        L"skin=" + encoded + L"\n"
        L".\n";
    ResponseParser parser(&commit, &ctx, &status, &cfg, &client_style);
    BOOST_TEST(parser(&resp[0], static_cast<UINT>(resp.size())));
    BOOST_TEST(ctx.preedit.str == L"nihao");
    BOOST_TEST_EQ(client_style.font_point, 14);
    BOOST_TEST(client_style.skin != nullptr);
    BOOST_TEST(*client_style.skin == full);
  }

  // Response without style or skin preserves current style & skin
  {
    std::wstring resp =
        L"action=ctx\n"
        L"ctx.preedit=shijie\n"
        L".\n";
    ResponseParser parser(&commit, &ctx, &status, &cfg, &client_style);
    BOOST_TEST(parser(&resp[0], static_cast<UINT>(resp.size())));
    BOOST_TEST(ctx.preedit.str == L"shijie");
    BOOST_TEST(client_style.skin != nullptr);
    BOOST_TEST(*client_style.skin == full);
  }

  // Baseline server response (action=style without skin) clears stale skin!
  {
    std::wstring resp =
        L"action=style\n"
        L"style=" + plain_archive + L"\n"
        L".\n";
    ResponseParser parser(&commit, &ctx, &status, &cfg, &client_style);
    BOOST_TEST(parser(&resp[0], static_cast<UINT>(resp.size())));
    BOOST_TEST(client_style.skin == nullptr);
  }

  // Re-attach skin, then verify malformed & unknown-version skin disables skin
  // WITHOUT breaking commit/ctx in the same response
  client_style.skin = full_ptr;
  {
    std::wstring resp =
        L"action=commit,ctx,style,skin\n"
        L"commit=你好\n"
        L"ctx.preedit=abc\n"
        L"style=" + plain_archive + L"\n"
        L"skin=99|corrupt|payload\n"
        L".\n";
    ResponseParser parser(&commit, &ctx, &status, &cfg, &client_style);
    BOOST_TEST(parser(&resp[0], static_cast<UINT>(resp.size())));
    BOOST_TEST(commit == L"你好");
    BOOST_TEST(ctx.preedit.str == L"abc");
    BOOST_TEST(client_style.skin == nullptr);
  }

  // Re-attach skin, then verify standalone skin=0 explicit clear
  client_style.skin = full_ptr;
  {
    std::wstring resp =
        L"action=skin\n"
        L"skin=0\n"
        L".\n";
    ResponseParser parser(&commit, &ctx, &status, &cfg, &client_style);
    BOOST_TEST(parser(&resp[0], static_cast<UINT>(resp.size())));
    BOOST_TEST(client_style.skin == nullptr);
  }
}

void TestPipeResponseCapacityBoundaries() {
  const SkinStyle full = MakeSampleFullSkin();
  const SkinStylePtr full_ptr = std::make_shared<const SkinStyle>(full);
  std::wstring encoded;
  BOOST_TEST(EncodeSkinWireRecord(full_ptr, &encoded));

  // Case 1: Fits comfortably in 64 KiB pipe capacity
  {
    std::vector<const char*> actions = {"ctx", "style"};
    std::wstring body = L"ctx.preedit=test\nstyle=abc\n";
    const auto res = TryAppendSkinResponseAction(
        actions, body, full_ptr, kSkinPipeResponseCapacityWchars);
    BOOST_TEST(res == SkinResponseAppendResult::kAppendedSkin);
    BOOST_TEST(actions.back() == std::string("skin"));
    BOOST_TEST(body.find(L"skin=" + encoded + L"\n") != std::wstring::npos);
    BOOST_TEST(ComputeResponseLengthWchars(actions, body) <=
               kSkinPipeResponseCapacityWchars);
  }

  // Case 2: Large candidate payload leaves room for skin=0 but NOT full skin ->
  // falls back to skin=0 without truncating candidates!
  {
    std::vector<const char*> actions = {"ctx", "style"};
    std::wstring body = L"ctx.preedit=";
    // Fill body so only ~30 wchars remain in 32,766-wchar pipe capacity.
    const size_t base_overhead =
        ComputeResponseLengthWchars(actions, body);
    const size_t pad = kSkinPipeResponseCapacityWchars - base_overhead - 30;
    body.append(pad, L'X');
    body.push_back(L'\n');
    const std::wstring original_body = body;

    const auto res = TryAppendSkinResponseAction(
        actions, body, full_ptr, kSkinPipeResponseCapacityWchars);
    BOOST_TEST(res == SkinResponseAppendResult::kAppendedClear);
    BOOST_TEST(body.compare(0, original_body.size(), original_body) == 0);
    BOOST_TEST(body.substr(original_body.size()) == L"skin=0\n");
    BOOST_TEST(ComputeResponseLengthWchars(actions, body) <=
               kSkinPipeResponseCapacityWchars);
  }

  // Case 3: Even skin=0 would overflow -> omits skin action completely without
  // touching candidate body
  {
    std::vector<const char*> actions = {"ctx", "style"};
    std::wstring body = L"ctx.preedit=";
    const size_t base_overhead = ComputeResponseLengthWchars(actions, body);
    const size_t pad = kSkinPipeResponseCapacityWchars - base_overhead - 2;
    body.append(pad, L'Y');
    body.push_back(L'\n');
    const std::wstring original_body = body;

    const auto res = TryAppendSkinResponseAction(
        actions, body, full_ptr, kSkinPipeResponseCapacityWchars);
    BOOST_TEST(res == SkinResponseAppendResult::kOmittedNoSpace);
    BOOST_TEST(body == original_body);
    BOOST_TEST_EQ(actions.size(), 2u);
  }
}

// ---------------------------------------------------------------------------
// 4. UIStyle equality & UI::Update() style/skin propagation contract
// ---------------------------------------------------------------------------
void TestStyleEqualityAndUIUpdatePropagation() {
  UIStyle s1;
  UIStyle s2;
  BOOST_TEST(s1 == s2);
  BOOST_TEST(!(s1 != s2));

  SkinStyle sk1 = MakeSampleFullSkin();
  SkinStyle sk2 = sk1;
  s1.skin = std::make_shared<const SkinStyle>(sk1);
  BOOST_TEST(s1 != s2);
  BOOST_TEST(!(s1 == s2));

  // Distinct shared_ptr with identical logical content compares equal
  s2.skin = std::make_shared<const SkinStyle>(sk2);
  BOOST_TEST(s1 == s2);

  // Changing revision or any skin property breaks equality
  sk2.revision += 1;
  s2.skin = std::make_shared<const SkinStyle>(sk2);
  BOOST_TEST(s1 != s2);

  // UI::Update() early-return vs style/skin change detection
  UI ui;
  UIStyle base_style;
  base_style.candidate_abbreviate_length = 3;
  base_style.skin = s1.skin;
  ui.style() = base_style;
  ui.ostyle() = base_style;

  Context ctx;
  ctx.cinfo.candies.push_back(Text(L"abcdef"));
  Status status;
  status.composing = true;
  ui.ctx() = ctx;
  ui.status() = status;

  // Identical ctx, status, and style (style_ == ostyle_) -> early-returns, so
  // candidate is NOT abbreviated.
  ui.Update(ctx, status);
  BOOST_TEST(ui.ctx().cinfo.candies[0].str == L"abcdef");

  // Mutate skin revision while keeping ctx and status identical -> style_ !=
  // ostyle_, so UI::Update() must NOT early-return!
  ui.style().skin = s2.skin;
  ui.Update(ctx, status);
  BOOST_TEST(ui.ctx().cinfo.candies[0].str == L"ab...f");
}

// ---------------------------------------------------------------------------
// 5. Pure-math SkinGeometry: 9-slice, 81 anchor x pivot, overflow, caret
//    placement, edge clipping, multi-monitor & hit-test coordinate transforms
// ---------------------------------------------------------------------------
void TestNineSlicePartitioningAndShrink() {
  // Exact corner scaling at 100%, 125%, 150%, 200% DPI with zero seams.
  const double dpis[4] = {1.0, 1.25, 1.5, 2.0};
  const int expected_corner[4] = {16, 20, 24, 32};
  for (int d = 0; d < 4; ++d) {
    const SkinRect dst{10, 20, 310, 180};
    const auto patches = ComputeNineSlicePatches(
        60, 60, SkinInsets{16, 16, 16, 16}, dst, dpis[d]);
    BOOST_TEST_EQ(patches.size(), 9u);
    // Top-left corner patch
    BOOST_TEST_EQ(patches[0].src.left, 0.0f);
    BOOST_TEST_EQ(patches[0].src.top, 0.0f);
    BOOST_TEST_EQ(patches[0].src.right, 16.0f);
    BOOST_TEST_EQ(patches[0].src.bottom, 16.0f);
    BOOST_TEST_EQ(patches[0].dst.left, 10.0f);
    BOOST_TEST_EQ(patches[0].dst.top, 20.0f);
    BOOST_TEST_EQ(patches[0].dst.right, 10.0f + expected_corner[d]);
    BOOST_TEST_EQ(patches[0].dst.bottom, 20.0f + expected_corner[d]);
    // Shared horizontal seam: TL.right == T.left, T.right == TR.left
    BOOST_TEST_EQ(patches[0].dst.right, patches[1].dst.left);
    BOOST_TEST_EQ(patches[1].dst.right, patches[2].dst.left);
    BOOST_TEST_EQ(patches[2].dst.right, static_cast<float>(dst.right));
    // Shared vertical seam: TL.bottom == L.top, L.bottom == BL.top
    BOOST_TEST_EQ(patches[0].dst.bottom, patches[3].dst.top);
    BOOST_TEST_EQ(patches[3].dst.bottom, patches[6].dst.top);
    BOOST_TEST_EQ(patches[6].dst.bottom, static_cast<float>(dst.bottom));
    // All patches strictly positive area
    for (const auto& p : patches) {
      BOOST_TEST(p.src.right > p.src.left);
      BOOST_TEST(p.src.bottom > p.src.top);
      BOOST_TEST(p.dst.right > p.dst.left);
      BOOST_TEST(p.dst.bottom > p.dst.top);
    }
  }

  // Proportional shrink when borders exceed destination size:
  // left=30, right=60 (total 90) into dst_w=45 -> 15 and 30, center omitted!
  {
    const SkinRect dst{0, 0, 45, 30};
    const auto patches = ComputeNineSlicePatches(
        100, 100, SkinInsets{30, 20, 60, 40}, dst, 1.0);
    BOOST_TEST_EQ(patches.size(), 4u);  // 2x2 corners only, zero-area center/edges skipped
    BOOST_TEST_EQ(patches[0].dst.left, 0.0f);
    BOOST_TEST_EQ(patches[0].dst.right, 15.0f);
    BOOST_TEST_EQ(patches[1].dst.left, 15.0f);
    BOOST_TEST_EQ(patches[1].dst.right, 45.0f);
    BOOST_TEST_EQ(patches[0].dst.top, 0.0f);
    BOOST_TEST_EQ(patches[0].dst.bottom, 10.0f);
    BOOST_TEST_EQ(patches[2].dst.top, 10.0f);
    BOOST_TEST_EQ(patches[2].dst.bottom, 30.0f);
  }

  // Zero-inset 9-slice produces 1 center patch only.
  {
    const auto patches = ComputeNineSlicePatches(
        64, 64, SkinInsets{0, 0, 0, 0}, SkinRect{0, 0, 100, 50}, 1.0);
    BOOST_TEST_EQ(patches.size(), 1u);
    BOOST_TEST_EQ(patches[0].dst.right, 100.0f);
    BOOST_TEST_EQ(patches[0].dst.bottom, 50.0f);
  }

  // Invalid insets (non-positive center) produce 0 patches.
  BOOST_TEST(ComputeNineSlicePatches(
                 60, 60, SkinInsets{30, 10, 30, 10}, SkinRect{0, 0, 100, 100}, 1.0)
                 .empty());
}

void TestAll81AnchorPivotAndSurfaceLimits() {
  SkinLayoutMetrics lm;
  lm.original_surface = {0, 0, 240, 120};
  lm.original_body = {20, 10, 220, 110};  // 200x100 body

  for (int a = 0; a <= 8; ++a) {
    for (int p = 0; p <= 8; ++p) {
      SkinFrameGeometryInput fin;
      fin.has_background = true;
      fin.padding_dip = {10, 5, 10, 5};
      fin.has_sprite = true;
      fin.sprite_src_width = 40;
      fin.sprite_src_height = 20;
      fin.sprite_anchor = static_cast<SkinAnchor>(a);
      fin.sprite_pivot = static_cast<SkinAnchor>(p);
      fin.sprite_offset_x_dip = -4;
      fin.sprite_offset_y_dip = 6;
      fin.sprite_scale_thousandths = 1500;  // 1.5x -> 60x30 at 100% DPI

      const SkinGeometry g = ComputeSkinGeometry(lm, fin, 1.0);
      BOOST_TEST(g.valid);
      BOOST_TEST(g.skin_active);
      BOOST_TEST(g.padded_body == (SkinRect{10, 5, 230, 115}));  // 220x110
      double ax = 0, ay = 0, px = 0, py = 0;
      AnchorToNormalized(fin.sprite_anchor, &ax, &ay);
      AnchorToNormalized(fin.sprite_pivot, &px, &py);
      const int exp_x =
          static_cast<int>(std::llround(10.0 + ax * 220.0 - 4.0 - px * 60.0));
      const int exp_y =
          static_cast<int>(std::llround(5.0 + ay * 110.0 + 6.0 - py * 30.0));
      BOOST_TEST_EQ(g.sprite_rect.left, exp_x);
      BOOST_TEST_EQ(g.sprite_rect.top, exp_y);
      BOOST_TEST_EQ(g.sprite_rect.Width(), 60);
      BOOST_TEST_EQ(g.sprite_rect.Height(), 30);
      // Expanded surface contains both O' and S, and translation maps E.origin to (0,0).
      BOOST_TEST(g.expanded_surface.left <= g.padded_surface.left);
      BOOST_TEST(g.expanded_surface.left <= g.sprite_rect.left);
      BOOST_TEST(g.expanded_surface.right >= g.padded_surface.right);
      BOOST_TEST(g.expanded_surface.right >= g.sprite_rect.right);
      BOOST_TEST_EQ(g.translation.x, -g.expanded_surface.left);
      BOOST_TEST_EQ(g.translation.y, -g.expanded_surface.top);
    }
  }

  // Exceeding 8,192 px/axis fails safely (valid == false).
  {
    SkinFrameGeometryInput huge;
    huge.has_sprite = true;
    huge.sprite_src_width = 4000;
    huge.sprite_src_height = 200;
    huge.sprite_scale_thousandths = 4000;  // 16000 px wide > 8192
    const SkinGeometry g = ComputeSkinGeometry(lm, huge, 1.0);
    BOOST_TEST(!g.valid);
  }
}

void TestCaretPlacementClippingAndHitTesting() {
  SkinLayoutMetrics lm;
  lm.original_surface = {0, 0, 200, 100};
  lm.original_body = {0, 0, 200, 100};

  // Large sprite overflowing all 4 sides around the body:
  // body=[0,0,200,100], sprite centered at center with size 300x200 -> [-50,-50,250,150]
  SkinFrameGeometryInput fin;
  fin.has_sprite = true;
  fin.sprite_src_width = 300;
  fin.sprite_src_height = 200;
  fin.sprite_anchor = SkinAnchor::Center;
  fin.sprite_pivot = SkinAnchor::Center;
  fin.sprite_scale_thousandths = 1000;
  const SkinGeometry g = ComputeSkinGeometry(lm, fin, 1.0);
  BOOST_TEST(g.valid);
  BOOST_TEST(g.sprite_rect == (SkinRect{-50, -50, 250, 150}));
  BOOST_TEST(g.expanded_surface == (SkinRect{-50, -50, 250, 150}));

  // 1) Invariant: Sprite overflowing bottom does NOT flip body above caret!
  // Caret bottom=950 -> body_y=956, body bottom=1056 <= work_area.bottom(1080),
  // even though sprite bottom would be 1106 > 1080!
  {
    CaretPlacementInput in;
    in.raw_caret = {400, 930, 402, 950};
    in.work_area = {0, 0, 1920, 1080};
    in.geometry = g;
    in.is_vertical_layout = true;
    in.vertical_auto_reverse = true;
    const CaretPlacementResult r = ComputeCaretPlacement(in);
    BOOST_TEST(!r.sticky_above);
    BOOST_TEST(!r.vertical_reversed);
    BOOST_TEST_EQ(r.body_origin_screen.x, 400);
    BOOST_TEST_EQ(r.body_origin_screen.y, 956);
    BOOST_TEST(r.clipped);
    BOOST_TEST_EQ(r.window_rect.bottom, 1080);
    // Body stays at exact same screen position via client_translation!
    BOOST_TEST_EQ(r.window_rect.left + r.client_translation.x,
                  r.layout_origin_screen.x);
    BOOST_TEST_EQ(r.window_rect.top + r.client_translation.y,
                  r.layout_origin_screen.y);
  }

  // 2) Left & top edge clipping preserves body position
  {
    CaretPlacementInput in;
    in.raw_caret = {10, 0, 12, 10};
    in.work_area = {0, 0, 1920, 1080};
    in.geometry = g;
    const CaretPlacementResult r = ComputeCaretPlacement(in);
    BOOST_TEST_EQ(r.body_origin_screen.x, 10);
    BOOST_TEST_EQ(r.body_origin_screen.y, 16);
    BOOST_TEST(r.clipped);
    BOOST_TEST_EQ(r.window_rect.left, 0);
    BOOST_TEST_EQ(r.window_rect.top, 0);
    BOOST_TEST_EQ(r.client_translation.x, 10);
    BOOST_TEST_EQ(r.client_translation.y, 16);
  }

  // 3) Right edge clipping preserves body position
  {
    CaretPlacementInput in;
    in.raw_caret = {1710, 200, 1712, 220};
    in.work_area = {0, 0, 1920, 1080};
    in.geometry = g;
    const CaretPlacementResult r = ComputeCaretPlacement(in);
    BOOST_TEST_EQ(r.body_origin_screen.x, 1710);
    BOOST_TEST(r.clipped);
    BOOST_TEST_EQ(r.window_rect.right, 1920);
    BOOST_TEST_EQ(r.window_rect.left + r.client_translation.x, 1710);
  }

  // 4) Negative multi-monitor coordinates (monitor to the left of primary)
  {
    CaretPlacementInput in;
    in.raw_caret = {-1910, -500, -1908, -480};
    in.work_area = {-1920, -1080, 0, 0};
    in.geometry = g;
    const CaretPlacementResult r = ComputeCaretPlacement(in);
    BOOST_TEST_EQ(r.body_origin_screen.x, -1910);
    BOOST_TEST_EQ(r.body_origin_screen.y, -474);
    BOOST_TEST_EQ(r.window_rect.left, -1920);
    BOOST_TEST_EQ(r.window_rect.left + r.client_translation.x, -1910);
  }

  // 5) Body larger than work_area: clamps to upper-left with positive dims
  {
    CaretPlacementInput in;
    in.raw_caret = {50, 50, 52, 70};
    in.work_area = {0, 0, 120, 60};
    in.geometry = g;
    const CaretPlacementResult r = ComputeCaretPlacement(in);
    BOOST_TEST(!r.window_rect.Empty());
    BOOST_TEST_EQ(r.body_origin_screen.x, 0);
    BOOST_TEST_EQ(r.body_origin_screen.y, 0);
  }

  // 6) Reversible client <-> layout hit-testing & overflow suppression
  {
    const SkinPoint trans{50, 50};
    // Client point (10, 10) maps to layout (-40, -40) -> decorative overflow!
    const SkinPoint overflow_lp = ClientToLayoutPoint({10, 10}, trans);
    BOOST_TEST(overflow_lp == (SkinPoint{-40, -40}));
    BOOST_TEST(!IsPointInCandidateInteractionArea(overflow_lp, g));
    // Client point (100, 80) maps to layout (50, 30) -> inside padded_body!
    const SkinPoint inside_lp = ClientToLayoutPoint({100, 80}, trans);
    BOOST_TEST(inside_lp == (SkinPoint{50, 30}));
    BOOST_TEST(IsPointInCandidateInteractionArea(inside_lp, g));
    BOOST_TEST(LayoutToClientPoint(inside_lp, trans) == (SkinPoint{100, 80}));
  }
}

// ---------------------------------------------------------------------------
// 6. Phase 4: .ssf Importer, SkinCatalog, Atomic SkinStore, Source-Preserving
//    weasel.custom.yaml Patcher & Checked In-Process Deploy Transaction
// ---------------------------------------------------------------------------
uint32_t ComputeCrc32Ieee(const uint8_t* data, size_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (int b = 0; b < 8; ++b) {
      crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
    }
  }
  return ~crc;
}

void AppendU16(std::vector<uint8_t>* buf, uint16_t v) {
  buf->push_back(static_cast<uint8_t>(v & 0xFFu));
  buf->push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

void AppendU32(std::vector<uint8_t>* buf, uint32_t v) {
  buf->push_back(static_cast<uint8_t>(v & 0xFFu));
  buf->push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
  buf->push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
  buf->push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

struct TestZipEntrySpec {
  std::string raw_name;
  std::vector<uint8_t> payload;
  uint16_t flags = 0x0800u;  // UTF-8 by default
  uint16_t method = 0u;      // Stored
  uint32_t external_attr = 0u;
  bool override_crc = false;
  uint32_t crc_value = 0u;
  bool override_uncomp_size = false;
  uint32_t uncomp_size_value = 0u;
};

std::vector<uint8_t> BuildTestZip(const std::vector<TestZipEntrySpec>& entries) {
  std::vector<uint8_t> out;
  struct CentralMeta {
    uint32_t local_ofs = 0;
    uint32_t crc = 0;
    uint32_t comp_size = 0;
    uint32_t uncomp_size = 0;
  };
  std::vector<CentralMeta> metas;
  metas.reserve(entries.size());

  for (const auto& e : entries) {
    CentralMeta m;
    m.local_ofs = static_cast<uint32_t>(out.size());
    m.crc = e.override_crc
                ? e.crc_value
                : ComputeCrc32Ieee(e.payload.data(), e.payload.size());
    m.comp_size = static_cast<uint32_t>(e.payload.size());
    m.uncomp_size = e.override_uncomp_size ? e.uncomp_size_value : m.comp_size;
    metas.push_back(m);

    AppendU32(&out, 0x04034B50u);  // Local file header signature
    AppendU16(&out, 20u);          // version needed
    AppendU16(&out, e.flags);
    AppendU16(&out, e.method);
    AppendU16(&out, 0u);  // mod time
    AppendU16(&out, 0u);  // mod date
    AppendU32(&out, m.crc);
    AppendU32(&out, m.comp_size);
    AppendU32(&out, m.uncomp_size);
    AppendU16(&out, static_cast<uint16_t>(e.raw_name.size()));
    AppendU16(&out, 0u);  // extra len
    out.insert(out.end(), e.raw_name.begin(), e.raw_name.end());
    out.insert(out.end(), e.payload.begin(), e.payload.end());
  }

  const uint32_t cd_offset = static_cast<uint32_t>(out.size());
  for (size_t i = 0; i < entries.size(); ++i) {
    const auto& e = entries[i];
    const auto& m = metas[i];
    AppendU32(&out, 0x02014B50u);  // Central directory signature
    AppendU16(&out, (3u << 8) | 20u);  // UNIX made-by so external_attr works
    AppendU16(&out, 20u);
    AppendU16(&out, e.flags);
    AppendU16(&out, e.method);
    AppendU16(&out, 0u);
    AppendU16(&out, 0u);
    AppendU32(&out, m.crc);
    AppendU32(&out, m.comp_size);
    AppendU32(&out, m.uncomp_size);
    AppendU16(&out, static_cast<uint16_t>(e.raw_name.size()));
    AppendU16(&out, 0u);
    AppendU16(&out, 0u);
    AppendU16(&out, 0u);
    AppendU16(&out, 0u);
    AppendU32(&out, e.external_attr);
    AppendU32(&out, m.local_ofs);
    out.insert(out.end(), e.raw_name.begin(), e.raw_name.end());
  }
  const uint32_t cd_size = static_cast<uint32_t>(out.size()) - cd_offset;

  AppendU32(&out, 0x06054B50u);  // EOCD signature
  AppendU16(&out, 0u);
  AppendU16(&out, 0u);
  AppendU16(&out, static_cast<uint16_t>(entries.size()));
  AppendU16(&out, static_cast<uint16_t>(entries.size()));
  AppendU32(&out, cd_size);
  AppendU32(&out, cd_offset);
  AppendU16(&out, 0u);
  return out;
}

std::vector<uint8_t> MakeUtf16LeSkinIni(const std::wstring& text) {
  std::vector<uint8_t> out;
  out.reserve(2 + text.size() * 2);
  out.push_back(0xFFu);
  out.push_back(0xFEu);
  for (wchar_t ch : text) {
    out.push_back(static_cast<uint8_t>(ch & 0xFFu));
    out.push_back(static_cast<uint8_t>((ch >> 8) & 0xFFu));
  }
  return out;
}

std::vector<uint8_t> MakeTestPngBytes(uint32_t w,
                                      uint32_t h,
                                      uint8_t r,
                                      uint8_t g,
                                      uint8_t b,
                                      uint8_t a) {
  using Microsoft::WRL::ComPtr;
  ComPtr<IWICImagingFactory> wic;
  BOOST_TEST(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                        CLSCTX_INPROC_SERVER,
                                        IID_PPV_ARGS(&wic))));
  ComPtr<IStream> mem;
  BOOST_TEST(SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &mem)));
  ComPtr<IWICBitmapEncoder> enc;
  BOOST_TEST(SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)));
  BOOST_TEST(SUCCEEDED(enc->Initialize(mem.Get(), WICBitmapEncoderNoCache)));
  ComPtr<IWICBitmapFrameEncode> frame;
  BOOST_TEST(SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)));
  BOOST_TEST(SUCCEEDED(frame->Initialize(nullptr)));
  BOOST_TEST(SUCCEEDED(frame->SetSize(w, h)));
  WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
  BOOST_TEST(SUCCEEDED(frame->SetPixelFormat(&pf)));
  std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4, 0);
  for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
    pixels[i * 4 + 0] = b;
    pixels[i * 4 + 1] = g;
    pixels[i * 4 + 2] = r;
    pixels[i * 4 + 3] = a;
  }
  BOOST_TEST(SUCCEEDED(
      frame->WritePixels(h, w * 4, static_cast<UINT>(pixels.size()), pixels.data())));
  BOOST_TEST(SUCCEEDED(frame->Commit()));
  BOOST_TEST(SUCCEEDED(enc->Commit()));

  STATSTG st{};
  BOOST_TEST(SUCCEEDED(mem->Stat(&st, STATFLAG_NONAME)));
  const size_t sz = static_cast<size_t>(st.cbSize.QuadPart);
  LARGE_INTEGER zero{};
  BOOST_TEST(SUCCEEDED(mem->Seek(zero, STREAM_SEEK_SET, nullptr)));
  std::vector<uint8_t> png(sz, 0);
  ULONG got = 0;
  BOOST_TEST(SUCCEEDED(mem->Read(png.data(), static_cast<ULONG>(sz), &got)));
  BOOST_TEST_EQ(got, sz);
  return png;
}

std::vector<uint8_t> MakeTestBmpBytes(uint32_t w, uint32_t h) {
  const uint32_t row_bytes = w * 4;
  const uint32_t img_bytes = row_bytes * h;
  const uint32_t total = 54u + img_bytes;
  std::vector<uint8_t> out;
  out.reserve(total);
  out.push_back('B');
  out.push_back('M');
  AppendU32(&out, total);
  AppendU32(&out, 0u);
  AppendU32(&out, 54u);
  AppendU32(&out, 40u);  // BITMAPINFOHEADER
  AppendU32(&out, w);
  AppendU32(&out, h);
  AppendU16(&out, 1u);
  AppendU16(&out, 32u);
  AppendU32(&out, 0u);  // BI_RGB
  AppendU32(&out, img_bytes);
  AppendU32(&out, 2835u);
  AppendU32(&out, 2835u);
  AppendU32(&out, 0u);
  AppendU32(&out, 0u);
  for (uint32_t i = 0; i < w * h; ++i) {
    out.push_back(0x20u);
    out.push_back(0x80u);
    out.push_back(0xE0u);
    out.push_back(0xFFu);
  }
  return out;
}

std::vector<uint8_t> MakeTwoFrameTiffBytes() {
  using Microsoft::WRL::ComPtr;
  ComPtr<IWICImagingFactory> wic;
  BOOST_TEST(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                        CLSCTX_INPROC_SERVER,
                                        IID_PPV_ARGS(&wic))));
  ComPtr<IStream> mem;
  BOOST_TEST(SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &mem)));
  ComPtr<IWICBitmapEncoder> enc;
  BOOST_TEST(SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatTiff, nullptr, &enc)));
  BOOST_TEST(SUCCEEDED(enc->Initialize(mem.Get(), WICBitmapEncoderNoCache)));
  std::vector<uint8_t> px(4 * 4 * 4, 0xFFu);
  for (int f = 0; f < 2; ++f) {
    ComPtr<IWICBitmapFrameEncode> frame;
    BOOST_TEST(SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)));
    BOOST_TEST(SUCCEEDED(frame->Initialize(nullptr)));
    BOOST_TEST(SUCCEEDED(frame->SetSize(4, 4)));
    WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
    BOOST_TEST(SUCCEEDED(frame->SetPixelFormat(&pf)));
    BOOST_TEST(SUCCEEDED(
        frame->WritePixels(4, 16, static_cast<UINT>(px.size()), px.data())));
    BOOST_TEST(SUCCEEDED(frame->Commit()));
  }
  BOOST_TEST(SUCCEEDED(enc->Commit()));
  STATSTG st{};
  BOOST_TEST(SUCCEEDED(mem->Stat(&st, STATFLAG_NONAME)));
  const size_t sz = static_cast<size_t>(st.cbSize.QuadPart);
  LARGE_INTEGER zero{};
  BOOST_TEST(SUCCEEDED(mem->Seek(zero, STREAM_SEEK_SET, nullptr)));
  std::vector<uint8_t> tiff(sz, 0);
  ULONG got = 0;
  BOOST_TEST(SUCCEEDED(mem->Read(tiff.data(), static_cast<ULONG>(sz), &got)));
  return tiff;
}

void TestSsfImporterAndSecurityLimits() {
  const auto valid_ini = MakeUtf16LeSkinIni(
      L"[General]\r\n"
      L"skin_name=Test Theme\r\n"
      L"custom0_align=1,2,3,4\r\n"  // Unrecognized under [General] -> ignored
      L"pinyin_color=0x112233\r\n");
  const auto bg_png = MakeTestPngBytes(320, 100, 0x40, 0x60, 0xA0, 0xFF);
  const auto sp_bmp = MakeTestBmpBytes(64, 64);

  // 1) Valid .ssf with PNG + BMP + ignored .txt/.ttf
  {
    const auto zip = BuildTestZip({
        {"skin.ini", valid_ini},
        {"Background Original Name.png", bg_png},
        {"mascot.bmp", sp_bmp},
        {"readme.txt", {'h', 'i'}},
        {"font.ttf", {0, 1, 2, 3}},
    });
    const SsfInspectionResult insp = InspectSsfBytes(zip.data(), zip.size());
    BOOST_TEST(insp.ok);
    BOOST_TEST_EQ(insp.entries.size(), 5u);
    BOOST_TEST_EQ(insp.image_candidate_count, 2u);
    const SkinImportResult res = ImportSsfBytes(zip.data(), zip.size());
    BOOST_TEST(res.ok);
    BOOST_TEST_EQ(res.assets.size(), 2u);
    BOOST_TEST(res.assets[0].canonical_filename == L"asset-001.png");
    BOOST_TEST(res.assets[1].canonical_filename == L"asset-002.png");
    // Canonical PNG signature on both imported assets (even BMP re-encoded!)
    for (const auto& a : res.assets) {
      BOOST_TEST(a.png_bytes.size() > 8);
      BOOST_TEST_EQ(a.png_bytes[0], 0x89u);
      BOOST_TEST_EQ(a.png_bytes[1], 0x50u);
      BOOST_TEST_EQ(a.png_bytes[2], 0x4Eu);
      BOOST_TEST_EQ(a.png_bytes[3], 0x47u);
    }
    // Heuristic suggests the wider 320x100 background image
    BOOST_TEST_EQ(res.suggested_background_index, 0);
  }

  // 2) Valid .ssf with single enclosing directory + valid CP936 Chinese filename
  {
    // CP936 bytes for "背景" = 0xB1 0xB3 0xBE 0xB0
    TestZipEntrySpec cp936_img;
    cp936_img.raw_name = std::string("mytheme/\xB1\xB3\xBE\xB0.png");
    cp936_img.payload = bg_png;
    cp936_img.flags = 0u;  // UTF-8 bit 11 CLEAR -> CP936!
    const auto zip = BuildTestZip({
        {"mytheme/skin.ini", valid_ini},
        cp936_img,
    });
    const SkinImportResult res = ImportSsfBytes(zip.data(), zip.size());
    BOOST_TEST(res.ok);
    BOOST_TEST_EQ(res.assets.size(), 1u);
    BOOST_TEST(res.assets[0].source_label == L"mytheme/\x80CC\x666F.png");
  }

  // 3) Missing skin.ini
  {
    const auto zip = BuildTestZip({{"bg.png", bg_png}});
    const SsfInspectionResult r = InspectSsfBytes(zip.data(), zip.size());
    BOOST_TEST(!r.ok);
  }

  // 4) UTF-8 skin.ini accepted (SPEC §3.4), UTF-16BE & invalid bytes rejected
  {
    const std::vector<uint8_t> utf8_ini = {'[', 'G', ']', '\n'};
    const auto zip1 = BuildTestZip({{"skin.ini", utf8_ini}, {"bg.png", bg_png}});
    BOOST_TEST(ImportSsfBytes(zip1.data(), zip1.size()).ok);

    const std::vector<uint8_t> utf16be_ini = {0xFEu, 0xFFu, 0x00u, '['};
    const auto zip2 =
        BuildTestZip({{"skin.ini", utf16be_ini}, {"bg.png", bg_png}});
    BOOST_TEST(!ImportSsfBytes(zip2.data(), zip2.size()).ok);

    const std::vector<uint8_t> bad_bytes = {0x81u, 0x01u, 0xFFu, 0xFEu};
    const auto zip3 =
        BuildTestZip({{"skin.ini", bad_bytes}, {"bg.png", bg_png}});
    BOOST_TEST(!ImportSsfBytes(zip3.data(), zip3.size()).ok);
  }

  // 5) Oversized skin.ini (> 256 KiB)
  {
    std::vector<uint8_t> big_ini(256u * 1024u + 4u, 0x20u);
    big_ini[0] = 0xFFu;
    big_ini[1] = 0xFEu;
    const auto zip = BuildTestZip({{"skin.ini", big_ini}, {"bg.png", bg_png}});
    BOOST_TEST(!InspectSsfBytes(zip.data(), zip.size()).ok);
  }

  // 6) Path security rejections: zip-slip, absolute, drive, UNC, ADS, reserved
  const char* bad_names[] = {
      "../evil.png",       "/etc/a.png",      "C:a.png",
      "\\\\srv\\sh\\a.png", "bg.png:stream",  "CON.png",
      "NUL.png",           "a/PRN.png",
  };
  for (const char* bad : bad_names) {
    const auto zip = BuildTestZip({{"skin.ini", valid_ini}, {bad, bg_png}});
    const SsfInspectionResult r = InspectSsfBytes(zip.data(), zip.size());
    BOOST_TEST(!r.ok);
  }

  // 7) UNIX symlink external attribute
  {
    TestZipEntrySpec sym;
    sym.raw_name = "bg.png";
    sym.payload = bg_png;
    sym.external_attr = 0xA000u << 16;
    const auto zip = BuildTestZip({{"skin.ini", valid_ini}, sym});
    BOOST_TEST(!InspectSsfBytes(zip.data(), zip.size()).ok);
  }

  // 8) Encrypted entry flag
  {
    TestZipEntrySpec enc;
    enc.raw_name = "bg.png";
    enc.payload = bg_png;
    enc.flags = 0x0801u;
    const auto zip = BuildTestZip({{"skin.ini", valid_ini}, enc});
    BOOST_TEST(!InspectSsfBytes(zip.data(), zip.size()).ok);
  }

  // 9) Unsupported compression method (9 = Deflate64)
  {
    TestZipEntrySpec bad_m;
    bad_m.raw_name = "bg.png";
    bad_m.payload = bg_png;
    bad_m.method = 9u;
    const auto zip = BuildTestZip({{"skin.ini", valid_ini}, bad_m});
    BOOST_TEST(!InspectSsfBytes(zip.data(), zip.size()).ok);
  }

  // 10) Bad CRC-32 rejected during extraction
  {
    TestZipEntrySpec bad_crc;
    bad_crc.raw_name = "bg.png";
    bad_crc.payload = bg_png;
    bad_crc.override_crc = true;
    bad_crc.crc_value = 0xDEADBEEFu;
    const auto zip = BuildTestZip({{"skin.ini", valid_ini}, bad_crc});
    BOOST_TEST(!ImportSsfBytes(zip.data(), zip.size()).ok);
  }

  // 11) > 256 total entries (including ignored .txt files)
  {
    std::vector<TestZipEntrySpec> many;
    many.push_back({"skin.ini", valid_ini});
    for (int i = 0; i < 256; ++i) {
      many.push_back({"note-" + std::to_string(i) + ".txt", {'x'}});
    }
    const auto zip = BuildTestZip(many);
    BOOST_TEST(!InspectSsfBytes(zip.data(), zip.size()).ok);
  }

  // 12) > 64 image entries
  {
    std::vector<TestZipEntrySpec> many_imgs;
    many_imgs.push_back({"skin.ini", valid_ini});
    for (int i = 0; i < 65; ++i) {
      many_imgs.push_back({"img-" + std::to_string(i) + ".png", bg_png});
    }
    const auto zip = BuildTestZip(many_imgs);
    BOOST_TEST(!InspectSsfBytes(zip.data(), zip.size()).ok);
  }

  // 13) Declared > 16 MiB single file AND > 64 MiB aggregate uncompressed
  {
    TestZipEntrySpec huge_one;
    huge_one.raw_name = "bg.png";
    huge_one.payload = bg_png;
    huge_one.override_uncomp_size = true;
    huge_one.uncomp_size_value = 16u * 1024u * 1024u + 1u;
    const auto zip1 = BuildTestZip({{"skin.ini", valid_ini}, huge_one});
    BOOST_TEST(!InspectSsfBytes(zip1.data(), zip1.size()).ok);

    std::vector<TestZipEntrySpec> huge_agg;
    huge_agg.push_back({"skin.ini", valid_ini});
    for (int i = 0; i < 5; ++i) {
      TestZipEntrySpec e;
      e.raw_name = "p" + std::to_string(i) + ".png";
      e.payload = bg_png;
      e.override_uncomp_size = true;
      e.uncomp_size_value = 15u * 1024u * 1024u;  // 5 * 15 = 75 MiB > 64 MiB
      huge_agg.push_back(e);
    }
    const auto zip2 = BuildTestZip(huge_agg);
    BOOST_TEST(!InspectSsfBytes(zip2.data(), zip2.size()).ok);
  }

  // 14) Invalid CP936 and invalid UTF-8 entry names
  {
    TestZipEntrySpec bad_cp936;
    bad_cp936.raw_name = std::string("\x81\x01.png");
    bad_cp936.payload = bg_png;
    bad_cp936.flags = 0u;
    const auto zip1 = BuildTestZip({{"skin.ini", valid_ini}, bad_cp936});
    BOOST_TEST(!InspectSsfBytes(zip1.data(), zip1.size()).ok);

    TestZipEntrySpec bad_utf8;
    bad_utf8.raw_name = std::string("\xFF\xFE.png");
    bad_utf8.payload = bg_png;
    bad_utf8.flags = 0x0800u;
    const auto zip2 = BuildTestZip({{"skin.ini", valid_ini}, bad_utf8});
    BOOST_TEST(!InspectSsfBytes(zip2.data(), zip2.size()).ok);
  }

  // 15) Case-insensitive filename collision
  {
    const auto zip = BuildTestZip({
        {"skin.ini", valid_ini},
        {"BG.png", bg_png},
        {"bg.png", bg_png},
    });
    BOOST_TEST(!InspectSsfBytes(zip.data(), zip.size()).ok);
  }

  // 16) Corrupt image & multi-frame TIFF disguised as .png rejected
  {
    const auto zip1 = BuildTestZip({
        {"skin.ini", valid_ini},
        {"bad.png", {1, 2, 3, 4, 5, 6, 7, 8}},
    });
    BOOST_TEST(!ImportSsfBytes(zip1.data(), zip1.size()).ok);

    const auto tiff2 = MakeTwoFrameTiffBytes();
    const auto zip2 = BuildTestZip({
        {"skin.ini", valid_ini},
        {"anim.png", tiff2},
    });
    BOOST_TEST(!ImportSsfBytes(zip2.data(), zip2.size()).ok);
  }

  // 17) Standalone image import (valid PNG/BMP & invalid/oversized)
  {
    const SkinImportResult r_png =
        ImportStandaloneImageBytes(bg_png.data(), bg_png.size(), L"bg.png");
    BOOST_TEST(r_png.ok);
    BOOST_TEST_EQ(r_png.assets.size(), 1u);
    BOOST_TEST_EQ(r_png.assets[0].width, 320u);
    BOOST_TEST_EQ(r_png.assets[0].height, 100u);

    const SkinImportResult r_bmp =
        ImportStandaloneImageBytes(sp_bmp.data(), sp_bmp.size(), L"sp.bmp");
    BOOST_TEST(r_bmp.ok);
    BOOST_TEST_EQ(r_bmp.assets.size(), 1u);
    BOOST_TEST_EQ(r_bmp.assets[0].width, 64u);
    BOOST_TEST_EQ(r_bmp.assets[0].height, 64u);

    const uint8_t junk[] = {0x12, 0x34, 0x56, 0x78};
    BOOST_TEST(!ImportStandaloneImageBytes(junk, sizeof(junk), L"junk.png").ok);

    // Oversized BMP header (4097x2 -> exceeds 4096 px max side)
    const auto big_bmp = MakeTestBmpBytes(4097, 2);
    BOOST_TEST(
        !ImportStandaloneImageBytes(big_bmp.data(), big_bmp.size(), L"big.bmp")
             .ok);
  }
}

void TestCatalogAndAtomicSkinStore() {
  const fs::path base =
      FixtureRoot() / (L"phase4-store-" + std::to_wstring(GetTickCount64()));
  const fs::path user_dir = base / L"user";
  const fs::path shared_dir = base / L"shared";
  const auto png_bytes = MakeTestPngBytes(80, 60, 0x33, 0x66, 0x99, 0xFF);
  const std::string png_str(reinterpret_cast<const char*>(png_bytes.data()),
                            png_bytes.size());

  // Seed shared skins: "shared-only", "shadowed", and "broken-in-user"
  auto write_skin = [&](const fs::path& root, const std::string& id,
                        const std::string& yaml) {
    const fs::path dir = root / L"skins" / std::wstring(id.begin(), id.end());
    WriteBinaryFile(dir / L"skin.yaml", yaml);
    WriteBinaryFile(dir / L"bg.png", png_str);
  };

  write_skin(shared_dir, "shared-only",
             "version: 1\nname: Beta Shared\nbackground:\n  image: bg.png\n");
  write_skin(shared_dir, "shadowed",
             "version: 1\nname: Shared Copy\nbackground:\n  image: bg.png\n");
  write_skin(shared_dir, "broken-in-user",
             "version: 1\nname: Valid Shared\nbackground:\n  image: bg.png\n");

  write_skin(user_dir, "shadowed",
             "version: 1\nname: Alpha User\nbackground:\n  image: bg.png\n");
  // Invalid user skin shadowing valid shared skin: MUST stay invalid!
  WriteBinaryFile(user_dir / L"skins" / L"broken-in-user" / L"skin.yaml",
                  "version: 99\nbackground:\n  image: bg.png\n");
  // Temp staging dir that MUST be ignored by catalog enumeration
  WriteBinaryFile(user_dir / L"skins" / L".hare-skin-tmp-999" / L"skin.yaml",
                  "version: 1\nname: Temp\nbackground:\n  image: bg.png\n");

  const auto catalog = EnumerateSkinCatalog(user_dir, shared_dir, "shadowed");
  BOOST_TEST_EQ(catalog.size(), 3u);
  // Deterministic sort: "Alpha User" (shadowed), "Beta Shared" (shared-only),
  // then "broken-in-user" (display_name falls back to id)
  BOOST_TEST_EQ(catalog[0].skin_id, "shadowed");
  BOOST_TEST(catalog[0].root == SkinRootKind::User);
  BOOST_TEST(catalog[0].active);
  BOOST_TEST(catalog[0].editable);
  BOOST_TEST(!catalog[0].shared);
  BOOST_TEST(catalog[0].valid);

  BOOST_TEST_EQ(catalog[1].skin_id, "shared-only");
  BOOST_TEST(catalog[1].root == SkinRootKind::Shared);
  BOOST_TEST(!catalog[1].active);
  BOOST_TEST(!catalog[1].editable);
  BOOST_TEST(catalog[1].shared);
  BOOST_TEST(catalog[1].valid);

  BOOST_TEST_EQ(catalog[2].skin_id, "broken-in-user");
  BOOST_TEST(catalog[2].root == SkinRootKind::User);
  BOOST_TEST(!catalog[2].valid);
  BOOST_TEST(!catalog[2].diagnostic_code.empty());

  // OpenSkinDraft on shared skin creates copy-on-edit draft with new ID
  {
    SkinDraft shared_draft;
    std::string err;
    BOOST_TEST(OpenSkinDraft(user_dir, shared_dir, "shared-only", true,
                             &shared_draft, &err));
    BOOST_TEST(shared_draft.skin_id != "shared-only");
    BOOST_TEST(IsValidSkinId(shared_draft.skin_id));
    BOOST_TEST(shared_draft.copied_from_shared);
    BOOST_TEST(shared_draft.is_new_skin);
    BOOST_TEST_EQ(shared_draft.expected_saved_revision, 0u);
    BOOST_TEST_EQ(shared_draft.assets.size(), 1u);
  }

  // PublishSkin: atomic create, update, conflict, fault injection, invalid 9-slice
  {
    SkinImportResult imp;
    imp.ok = true;
    ImportedSkinAsset a;
    a.canonical_filename = L"asset-001.png";
    a.source_label = L"bg.png";
    a.width = 80;
    a.height = 60;
    a.png_bytes = png_bytes;
    imp.assets.push_back(a);
    imp.suggested_background_index = 0;

    SkinDraft draft = CreateDraftFromImport(imp, L"Published Skin");
    draft.author = L"Tester";
    draft.light.background_mode = SkinBgMode::NineSlice;
    draft.light.background_slice = {10, 8, 10, 8};
    draft.light.background_padding = {6, 4, 6, 4};

    // Invalid 9-slice (left+right == width) rejected cleanly
    SkinDraft bad_slice = draft;
    bad_slice.light.background_slice = {40, 8, 40, 8};
    const SkinPublishResult bad_pub = PublishSkin(user_dir, bad_slice);
    BOOST_TEST(bad_pub.status == SkinStoreStatus::kInvalidDraft);

    // Valid brand-new publish
    const SkinPublishResult pub1 = PublishSkin(user_dir, draft);
    BOOST_TEST(pub1.status == SkinStoreStatus::kOk);
    BOOST_TEST_EQ(pub1.skin_id, draft.skin_id);
    BOOST_TEST(pub1.saved_revision != 0u);

    // Verify published skin resolves via Phase 1 SkinConfig resolver!
    const SkinResolveResult resolved = ResolveSkinFromDirectories(
        user_dir, shared_dir, draft.skin_id, SkinThemePreference::Auto, false);
    BOOST_TEST(resolved.status == SkinResolveStatus::kOk);
    BOOST_TEST(resolved.skin != nullptr);
    BOOST_TEST(resolved.skin->has_background);

    // Stale expected_saved_revision -> kConflict without touching disk
    draft.is_new_skin = false;
    draft.expected_saved_revision = pub1.saved_revision ^ 0x1ULL;
    draft.name = L"Conflicting Edit";
    const SkinPublishResult conflict = PublishSkin(user_dir, draft);
    BOOST_TEST(conflict.status == SkinStoreStatus::kConflict);

    // Injected replace failure leaves previous manifest intact
    draft.expected_saved_revision = pub1.saved_revision;
    draft.name = L"Updated Skin";
    SkinStoreFaultInjector fail_rep;
    fail_rep.fail_manifest_replace = true;
    const SkinPublishResult failed = PublishSkin(user_dir, draft, &fail_rep);
    BOOST_TEST(failed.status == SkinStoreStatus::kIoError);
    BOOST_TEST(ResolveSkinFromDirectories(user_dir, shared_dir, draft.skin_id,
                                          SkinThemePreference::Auto, false)
                   .status == SkinResolveStatus::kOk);

    // Clean update succeeds with matching expected_saved_revision
    const SkinPublishResult pub2 = PublishSkin(user_dir, draft);
    BOOST_TEST(pub2.status == SkinStoreStatus::kOk);
    BOOST_TEST(pub2.saved_revision != pub1.saved_revision);
  }
}

void TestWeaselCustomYamlPatcherAndRollback() {
  // 1) Absent / empty file
  {
    const YamlPatchResult r = PatchWeaselCustomYamlText("", "moon-skin");
    BOOST_TEST(r.status == SkinStoreStatus::kOk);
    BOOST_TEST(r.patched_yaml.find("patch:") != std::string::npos);
    BOOST_TEST(r.patched_yaml.find("moon-skin") != std::string::npos);
  }

  // 2) UTF-8 BOM + CRLF + Chinese comments preserved BYTE-FOR-BYTE outside scalar
  {
    const std::string bom = "\xEF\xBB\xBF";
    const std::string prefix =
        bom +
        "# \xE7\xB4\xAB\xE6\xAF\xAB\xE9\x85\x8D\xE7\xBD\xAE\xE6\xB3\xA8\xE9\x87\x8A\r\n"
        "patch:\r\n"
        "  \"style/font_point\": 14 # \xE5\xAD\x97\xE5\x8F\xB7\r\n"
        "  \"style/skin\": ";
    const std::string suffix =
        " # \xE7\x9A\xAE\xE8\x82\xA4\xE6\xB3\xA8\xE9\x87\x8A\r\n"
        "  \"style/horizontal\": true\r\n";
    const std::string orig = prefix + "\"old-skin\"" + suffix;
    const YamlPatchResult r = PatchWeaselCustomYamlText(orig, "new-skin");
    BOOST_TEST(r.status == SkinStoreStatus::kOk);
    BOOST_TEST_EQ(r.patched_yaml, prefix + "\"new-skin\"" + suffix);
  }

  // 3) Unquoted slash key updated cleanly & clear active skin
  {
    const std::string orig = "patch:\n  style/skin: old-skin\n";
    const YamlPatchResult r1 = PatchWeaselCustomYamlText(orig, "fresh_skin");
    BOOST_TEST(r1.status == SkinStoreStatus::kOk);
    BOOST_TEST(r1.patched_yaml.find("style/skin: \"fresh_skin\"") !=
               std::string::npos);

    const YamlPatchResult r2 = PatchWeaselCustomYamlText(r1.patched_yaml, "");
    BOOST_TEST(r2.status == SkinStoreStatus::kOk);
    BOOST_TEST(r2.patched_yaml.find("\"\"") != std::string::npos);
  }

  // 4) Existing nested style: mapping updated in place (NO duplicate slash key!)
  {
    const std::string orig =
        "patch:\n"
        "  style:\n"
        "    font_point: 14\n"
        "    skin: old-nested\n";
    const YamlPatchResult r = PatchWeaselCustomYamlText(orig, "new-nested");
    BOOST_TEST(r.status == SkinStoreStatus::kOk);
    BOOST_TEST(r.patched_yaml.find("style/skin") == std::string::npos);
    BOOST_TEST(r.patched_yaml.find("skin: \"new-nested\"") != std::string::npos);
  }
  {
    const std::string orig =
        "patch:\n"
        "  style:\n"
        "    font_point: 14\n";
    const YamlPatchResult r = PatchWeaselCustomYamlText(orig, "added-nested");
    BOOST_TEST(r.status == SkinStoreStatus::kOk);
    BOOST_TEST(r.patched_yaml.find("style/skin") == std::string::npos);
    BOOST_TEST(r.patched_yaml.find("skin: \"added-nested\"") !=
               std::string::npos);
  }

  // 5) Flow mappings (patch: {a: 1} and patch: {style: {font_point: 14}})
  {
    const YamlPatchResult r1 =
        PatchWeaselCustomYamlText("patch: {a: 1}\n", "flow-skin");
    BOOST_TEST(r1.status == SkinStoreStatus::kOk);
    BOOST_TEST(r1.patched_yaml.find("flow-skin") != std::string::npos);

    const YamlPatchResult r2 = PatchWeaselCustomYamlText(
        "patch: {style: {font_point: 14}}\n", "flow-nested");
    BOOST_TEST(r2.status == SkinStoreStatus::kOk);
    BOOST_TEST(r2.patched_yaml.find("style/skin") == std::string::npos);
    BOOST_TEST(r2.patched_yaml.find("flow-nested") != std::string::npos);
  }

  // 6) Rejections: duplicate keys, conflicting slash+nested, alias, malformed YAML
  BOOST_TEST(PatchWeaselCustomYamlText(
                 "patch:\n  style/skin: a\n  style/skin: b\n", "c")
                 .status == SkinStoreStatus::kUnsupportedYaml);
  BOOST_TEST(PatchWeaselCustomYamlText(
                 "patch:\n  style/skin: a\n  style:\n    skin: b\n", "c")
                 .status == SkinStoreStatus::kUnsupportedYaml);
  BOOST_TEST(PatchWeaselCustomYamlText(
                 "base: &s {font_point: 14}\npatch:\n  style: *s\n", "c")
                 .status == SkinStoreStatus::kUnsupportedYaml);
  BOOST_TEST(PatchWeaselCustomYamlText("patch: [unclosed\n", "c").status ==
             SkinStoreStatus::kUnsupportedYaml);

  // 7) Disk commit, conflict check, backup, fault injection, rollback & recovery
  {
    const fs::path user_dir =
        FixtureRoot() / (L"phase4-yaml-" + std::to_wstring(GetTickCount64()));
    const fs::path custom_path = user_dir / L"weasel.custom.yaml";
    const std::string orig = "patch:\n  \"style/skin\": \"before\"\n";
    WriteBinaryFile(custom_path, orig);
    const FileHashSnapshot orig_snap = ReadWeaselCustomYamlSnapshot(user_dir);
    BOOST_TEST(orig_snap.state == FileHashState::kPresent);
    BOOST_TEST_EQ(orig_snap.hash, ComputeContentHash64(orig));

    // External modification conflict
    FileHashSnapshot stale_snap = orig_snap;
    stale_snap.hash ^= 0xFFULL;
    const CustomYamlCommitResult conflict =
        CommitWeaselCustomYamlSkin(user_dir, "after", stale_snap);
    BOOST_TEST(conflict.status == SkinStoreStatus::kConflict);

    // Backup failure leaves original untouched
    SkinStoreFaultInjector fail_bak;
    fail_bak.fail_backup_create = true;
    BOOST_TEST(CommitWeaselCustomYamlSkin(user_dir, "after", orig_snap, nullptr,
                                          &fail_bak)
                   .status == SkinStoreStatus::kIoError);

    // Successful commit + backup + rollback
    const CustomYamlCommitResult committed =
        CommitWeaselCustomYamlSkin(user_dir, "after", orig_snap);
    BOOST_TEST(committed.status == SkinStoreStatus::kOk);
    BOOST_TEST(!committed.backup_path.empty());
    BOOST_TEST(fs::exists(committed.backup_path));

    // Injected rollback failure -> kRecoveryRequired with readable backup
    SkinStoreFaultInjector fail_rb;
    fail_rb.fail_rollback = true;
    const CustomYamlCommitResult rb_fail =
        RollbackWeaselCustomYaml(committed, &fail_rb);
    BOOST_TEST(rb_fail.status == SkinStoreStatus::kRecoveryRequired);
    BOOST_TEST(fs::exists(rb_fail.backup_path));

    // Real rollback restores exact original bytes
    const CustomYamlCommitResult rb_ok = RollbackWeaselCustomYaml(committed);
    BOOST_TEST(rb_ok.status == SkinStoreStatus::kOk);
    std::ifstream in(custom_path, std::ios::binary);
    const std::string restored((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());
    BOOST_TEST_EQ(restored, orig);
  }
}

struct FakeRimeState {
  bool deploy_succeeds = true;
  bool redeploy_succeeds = true;
  int deploy_calls = 0;
  bool override_deployed_skin = false;
  std::string deployed_skin_override;
  fs::path user_dir;
};

FakeRimeState* g_fake_rime = nullptr;

Bool FakeConfigInit(RimeConfig* cfg) {
  if (!cfg)
    return False;
  cfg->ptr = new std::string();
  return True;
}

Bool FakeConfigLoadString(RimeConfig* cfg, const char* yaml) {
  if (!cfg || !cfg->ptr || !yaml)
    return False;
  *static_cast<std::string*>(cfg->ptr) = yaml;
  return True;
}

Bool FakeConfigOpen(const char* config_id, RimeConfig* cfg) {
  if (!cfg || !g_fake_rime || std::strcmp(config_id, "weasel") != 0)
    return False;
  auto* val = new std::string();
  if (g_fake_rime->override_deployed_skin) {
    *val = g_fake_rime->deployed_skin_override;
  } else {
    // Parse style/skin from user_dir/weasel.custom.yaml
    std::ifstream in(g_fake_rime->user_dir / L"weasel.custom.yaml",
                     std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
    SkinYamlNode root;
    SkinYamlError yerr = SkinYamlError::kOk;
    SkinYamlLimits lim;
    lim.max_bytes = 256 * 1024;
    if (ParseSkinYamlDocument(bytes, lim, &root, &yerr) &&
        root.kind == SkinYamlNode::Kind::kMapping) {
      const SkinYamlNode* patch = root.Find("patch");
      if (patch && patch->kind == SkinYamlNode::Kind::kMapping) {
        const SkinYamlNode* slash = patch->Find("style/skin");
        const SkinYamlNode* style_m = patch->Find("style");
        const SkinYamlNode* nested =
            (style_m && style_m->kind == SkinYamlNode::Kind::kMapping)
                ? style_m->Find("skin")
                : nullptr;
        const SkinYamlNode* eff = slash ? slash : nested;
        if (eff && eff->kind == SkinYamlNode::Kind::kScalar)
          *val = eff->scalar;
      }
    }
  }
  cfg->ptr = val;
  return True;
}

Bool FakeConfigClose(RimeConfig* cfg) {
  if (cfg && cfg->ptr) {
    delete static_cast<std::string*>(cfg->ptr);
    cfg->ptr = nullptr;
  }
  return True;
}

Bool FakeConfigGetString(RimeConfig* cfg,
                         const char* key,
                         char* buf,
                         size_t buf_size) {
  if (!cfg || !cfg->ptr || !key || !buf || buf_size == 0)
    return False;
  const auto& s = *static_cast<std::string*>(cfg->ptr);
  if (std::strcmp(key, "style/skin") == 0) {
    if (s.empty())
      return False;
    if (s.size() >= buf_size)
      return False;
    std::memcpy(buf, s.c_str(), s.size() + 1);
    return True;
  }
  return False;
}

Bool FakeDeployConfigFile(const char* file_name, const char* version_key) {
  if (!g_fake_rime || std::strcmp(file_name, "weasel.yaml") != 0 ||
      std::strcmp(version_key, "config_version") != 0) {
    return False;
  }
  ++g_fake_rime->deploy_calls;
  if (g_fake_rime->deploy_calls == 1)
    return g_fake_rime->deploy_succeeds ? True : False;
  return g_fake_rime->redeploy_succeeds ? True : False;
}

void TestCheckedDeployTransaction() {
  const fs::path user_dir =
      FixtureRoot() / (L"phase4-deploy-" + std::to_wstring(GetTickCount64()));
  const fs::path custom_path = user_dir / L"weasel.custom.yaml";
  const std::string initial_yaml = "patch:\n  \"style/skin\": \"orig-skin\"\n";
  WriteBinaryFile(custom_path, initial_yaml);

  RimeApi api{};
  api.data_size = sizeof(RimeApi);
  api.config_init = &FakeConfigInit;
  api.config_load_string = &FakeConfigLoadString;
  api.config_open = &FakeConfigOpen;
  api.config_close = &FakeConfigClose;
  api.config_get_string = &FakeConfigGetString;
  api.deploy_config_file = &FakeDeployConfigFile;

  const std::wstring test_mutex =
      L"HareSkinCoreTestMutex_" + std::to_wstring(GetCurrentProcessId());

  // 1) Busy mutex returns kBusy BEFORE touching file
  {
    FakeRimeState st;
    st.user_dir = user_dir;
    g_fake_rime = &st;
    HANDLE held = CreateMutexW(nullptr, TRUE, test_mutex.c_str());
    BOOST_TEST(held != nullptr);
    SkinDeployHooks hooks;
    hooks.mutex_name = test_mutex;
    const SkinDeployResult r = ExecuteSkinDeployTransaction(
        user_dir, "new-skin", ReadWeaselCustomYamlSnapshot(user_dir), &api,
        hooks);
    CloseHandle(held);
    BOOST_TEST(r.status == SkinDeployStatus::kBusy);
    BOOST_TEST_EQ(st.deploy_calls, 0);
  }

  // 2) Happy path: verifies mutex released BEFORE end_maintenance!
  {
    FakeRimeState st;
    st.user_dir = user_dir;
    g_fake_rime = &st;
    bool end_called = false;
    bool mutex_was_free_during_end = false;
    SkinDeployHooks hooks;
    hooks.mutex_name = test_mutex;
    hooks.start_maintenance = []() { return true; };
    hooks.end_maintenance = [&]() {
      end_called = true;
      HANDLE probe = CreateMutexW(nullptr, TRUE, test_mutex.c_str());
      if (probe) {
        mutex_was_free_during_end = (GetLastError() != ERROR_ALREADY_EXISTS);
        CloseHandle(probe);
      }
    };
    const SkinDeployResult r = ExecuteSkinDeployTransaction(
        user_dir, "active-skin", ReadWeaselCustomYamlSnapshot(user_dir), &api,
        hooks);
    BOOST_TEST(r.status == SkinDeployStatus::kOk);
    BOOST_TEST(end_called);
    BOOST_TEST(mutex_was_free_during_end);
    BOOST_TEST_EQ(st.deploy_calls, 1);
  }

  // 3) Server unavailable -> kSavedPendingReload and end_maintenance not called
  {
    FakeRimeState st;
    st.user_dir = user_dir;
    g_fake_rime = &st;
    bool end_called = false;
    SkinDeployHooks hooks;
    hooks.mutex_name = test_mutex;
    hooks.start_maintenance = []() { return false; };
    hooks.end_maintenance = [&]() { end_called = true; };
    const SkinDeployResult r = ExecuteSkinDeployTransaction(
        user_dir, "pending-skin", ReadWeaselCustomYamlSnapshot(user_dir), &api,
        hooks);
    BOOST_TEST(r.status == SkinDeployStatus::kSavedPendingReload);
    BOOST_TEST(!end_called);
  }

  // 4) deploy_config_file returns False -> rolls back file + redeploys + ends maintenance
  {
    WriteBinaryFile(custom_path, initial_yaml);
    FakeRimeState st;
    st.user_dir = user_dir;
    st.deploy_succeeds = false;
    st.redeploy_succeeds = true;
    g_fake_rime = &st;
    bool end_called = false;
    SkinDeployHooks hooks;
    hooks.mutex_name = test_mutex;
    hooks.start_maintenance = []() { return true; };
    hooks.end_maintenance = [&]() { end_called = true; };
    const SkinDeployResult r = ExecuteSkinDeployTransaction(
        user_dir, "broken-skin", ReadWeaselCustomYamlSnapshot(user_dir), &api,
        hooks);
    BOOST_TEST(r.status == SkinDeployStatus::kDeployFailedRolledBack);
    BOOST_TEST(end_called);
    BOOST_TEST_EQ(st.deploy_calls, 2);
    std::ifstream in(custom_path, std::ios::binary);
    const std::string after((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
    BOOST_TEST_EQ(after, initial_yaml);
  }

  // 5) Deployed verification mismatch -> rolls back
  {
    WriteBinaryFile(custom_path, initial_yaml);
    FakeRimeState st;
    st.user_dir = user_dir;
    st.deploy_succeeds = true;
    st.override_deployed_skin = true;
    st.deployed_skin_override = "wrong-skin";
    g_fake_rime = &st;
    SkinDeployHooks hooks;
    hooks.mutex_name = test_mutex;
    hooks.start_maintenance = []() { return true; };
    hooks.end_maintenance = []() {};
    const SkinDeployResult r = ExecuteSkinDeployTransaction(
        user_dir, "wanted-skin", ReadWeaselCustomYamlSnapshot(user_dir), &api,
        hooks);
    BOOST_TEST(r.status == SkinDeployStatus::kDeployFailedRolledBack);
    std::ifstream in(custom_path, std::ios::binary);
    const std::string after((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
    BOOST_TEST_EQ(after, initial_yaml);
  }

  // 6) Deploy fails AND rollback fails -> kRecoveryRequired with backup_path
  {
    WriteBinaryFile(custom_path, initial_yaml);
    FakeRimeState st;
    st.user_dir = user_dir;
    st.deploy_succeeds = false;
    g_fake_rime = &st;
    bool end_called = false;
    SkinDeployHooks hooks;
    hooks.mutex_name = test_mutex;
    hooks.start_maintenance = []() { return true; };
    hooks.end_maintenance = [&]() { end_called = true; };
    SkinStoreFaultInjector faults;
    faults.fail_rollback = true;
    const SkinDeployResult r = ExecuteSkinDeployTransaction(
        user_dir, "broken-skin", ReadWeaselCustomYamlSnapshot(user_dir), &api,
        hooks, &faults);
    BOOST_TEST(r.status == SkinDeployStatus::kRecoveryRequired);
    BOOST_TEST(end_called);
    BOOST_TEST(!r.backup_path.empty());
    BOOST_TEST(fs::exists(r.backup_path));
  }

  g_fake_rime = nullptr;
}

void TestSkinPanelBridgeAndSecurity() {
  // 1) Strict wire parsing: valid UTF-8 percent-encoding round-trip
  {
    hare::SkinFields in;
    in[L"request"] = L"42";
    in[L"name"] = L"\u6708\u5154 / Moon Rabbit 100%";
    const std::wstring wire = hare::EncodeSkinMessage(L"skin.save", in);
    std::wstring verb;
    hare::SkinFields out;
    std::string err;
    BOOST_TEST(hare::ParseSkinMessageStrict(wire, &verb, &out, &err));
    BOOST_TEST(verb == L"skin.save");
    BOOST_TEST(out[L"request"] == L"42");
    BOOST_TEST(out[L"name"] == in[L"name"]);
  }

  // 2) Duplicate key rejection
  {
    std::wstring dup = L"skin.list";
    dup.push_back(hare::kSkinWireSeparator);
    dup += L"request=1";
    dup.push_back(hare::kSkinWireSeparator);
    dup += L"page=1";
    dup.push_back(hare::kSkinWireSeparator);
    dup += L"page=2";
    std::wstring verb;
    hare::SkinFields out;
    BOOST_TEST(!hare::ParseSkinMessageStrict(dup, &verb, &out));
  }

  // 3) Malformed percent-encoding, embedded NUL, invalid UTF-8, non-ASCII wire
  {
    const std::wstring bad_msgs[] = {
        std::wstring(L"skin.list") + hare::kSkinWireSeparator + L"request=1" +
            hare::kSkinWireSeparator + L"page=%",
        std::wstring(L"skin.list") + hare::kSkinWireSeparator + L"request=1" +
            hare::kSkinWireSeparator + L"page=%2",
        std::wstring(L"skin.list") + hare::kSkinWireSeparator + L"request=1" +
            hare::kSkinWireSeparator + L"page=%ZZ",
        std::wstring(L"skin.list") + hare::kSkinWireSeparator + L"request=1" +
            hare::kSkinWireSeparator + L"page=%00",
        std::wstring(L"skin.list") + hare::kSkinWireSeparator + L"request=1" +
            hare::kSkinWireSeparator + L"page=%FF%FE",
        std::wstring(L"skin.list") + hare::kSkinWireSeparator + L"request=1" +
            hare::kSkinWireSeparator + L"page=\u4E2D",
    };
    for (const auto& m : bad_msgs) {
      std::wstring verb;
      hare::SkinFields out;
      BOOST_TEST(!hare::ParseSkinMessageStrict(m, &verb, &out));
    }
  }

  // 4) Per-verb allowlists & arbitrary filesystem path rejection
  {
    hare::SkinFields bad_import;
    bad_import[L"request"] = L"1";
    bad_import[L"source"] = L"drop";
    bad_import[L"path"] = L"C:\\Windows\\System32\\cmd.exe";
    BOOST_TEST(!hare::ValidateSkinVerbFields(L"skin.import", bad_import));

    hare::SkinFields bad_import2;
    bad_import2[L"request"] = L"2";
    bad_import2[L"source"] = L"drop";
    bad_import2[L"filePath"] = L"D:\\secret.ssf";
    BOOST_TEST(!hare::ValidateSkinVerbFields(L"skin.import", bad_import2));

    hare::SkinFields missing_req;
    missing_req[L"page"] = L"1";
    BOOST_TEST(!hare::ValidateSkinVerbFields(L"skin.list", missing_req));

    hare::SkinFields valid_import;
    valid_import[L"request"] = L"3";
    valid_import[L"source"] = L"drop";
    valid_import[L"mode"] = L"new";
    BOOST_TEST(hare::ValidateSkinVerbFields(L"skin.import", valid_import));
  }

  // 5) Base64URL (unpadded) round-trip across sizes + invalid rejection
  {
    for (size_t len : {size_t(0), size_t(1), size_t(2), size_t(3), size_t(4),
                       size_t(17), size_t(1024)}) {
      std::vector<uint8_t> raw(len);
      for (size_t i = 0; i < len; ++i)
        raw[i] = static_cast<uint8_t>((i * 37u + 13u) & 0xFFu);
      const std::string enc = hare::EncodeBase64Url(raw.data(), raw.size());
      BOOST_TEST(enc.find('=') == std::string::npos);
      BOOST_TEST(enc.find('+') == std::string::npos);
      BOOST_TEST(enc.find('/') == std::string::npos);
      std::vector<uint8_t> dec;
      BOOST_TEST(hare::DecodeBase64Url(enc, &dec));
      BOOST_TEST(dec == raw);
    }
    std::vector<uint8_t> junk;
    BOOST_TEST(!hare::DecodeBase64Url("abc=", &junk));
    BOOST_TEST(!hare::DecodeBase64Url("a", &junk));
  }

  // 6) Preview frame > 256 KiB chunking + reassembly + > 8 MiB cap
  {
    PreviewResult pr;
    pr.ok = true;
    pr.skin_applied = true;
    pr.width = 400;
    pr.height = 200;
    pr.effective_dpi = 144;
    pr.png_bytes.resize(300u * 1024u);
    for (size_t i = 0; i < pr.png_bytes.size(); ++i)
      pr.png_bytes[i] = static_cast<uint8_t>(i & 0xFFu);

    std::vector<std::wstring> msgs;
    BOOST_TEST(hare::BuildPreviewFrameMessages(7, "draft-1", 3, 99, pr, true,
                                               &msgs));
    BOOST_TEST_EQ(msgs.size(), 3u);  // 1 skin.frame + 2 skin.frame_part

    std::wstring verb;
    hare::SkinFields header;
    BOOST_TEST(hare::ParseSkinMessageStrict(msgs[0], &verb, &header));
    BOOST_TEST(verb == L"skin.frame");
    BOOST_TEST(header[L"chunked"] == L"1");
    BOOST_TEST(header[L"part_count"] == L"2");

    std::vector<uint8_t> reassembled;
    constexpr size_t kHostMsgLimit = 1024u * 1024u;
    for (size_t p = 1; p < msgs.size(); ++p) {
      hare::SkinFields pf;
      BOOST_TEST(hare::ParseSkinMessageStrict(msgs[p], &verb, &pf, nullptr,
                                              kHostMsgLimit, kHostMsgLimit));
      BOOST_TEST(verb == L"skin.frame_part");
      BOOST_TEST(pf[L"frame_id"] == L"99");
      const std::wstring& d = pf[L"data"];
      std::string ascii;
      ascii.reserve(d.size());
      for (wchar_t ch : d)
        ascii.push_back(static_cast<char>(ch));
      std::vector<uint8_t> chunk;
      BOOST_TEST(hare::DecodeBase64Url(ascii, &chunk));
      reassembled.insert(reassembled.end(), chunk.begin(), chunk.end());
    }
    BOOST_TEST(reassembled == pr.png_bytes);

    // > 8 MiB encoded PNG rejected
    PreviewResult huge = pr;
    huge.png_bytes.assign(7u * 1024u * 1024u, 0xABu);  // > 9.3 MiB Base64URL
    BOOST_TEST(!hare::BuildPreviewFrameMessages(8, "draft-1", 4, 100, huge,
                                                true, &msgs));
  }

  // 7) Resource assembly placeholder substitution
  {
    const std::string shell =
        "<style>/* __SKIN_PANEL_CSS__ */</style>"
        "<div><!-- __SKIN_PANEL_HTML__ --></div>"
        "<script>/* __SKIN_PANEL_JS__ */</script>";
    std::string out;
    BOOST_TEST(hare::AssembleSettingsPageHtml(shell, "body{}", "<p>ok</p>",
                                              "void 0;", &out));
    BOOST_TEST(out.find("body{}") != std::string::npos);
    BOOST_TEST(out.find("<p>ok</p>") != std::string::npos);
    BOOST_TEST(out.find("void 0;") != std::string::npos);
    BOOST_TEST(out.find("__SKIN_PANEL_") == std::string::npos);

    // Missing placeholder fails loudly
    BOOST_TEST(!hare::AssembleSettingsPageHtml("<style></style>", "a", "b", "c",
                                               &out));
  }
}

void TestSkinPanelControllerLifecycle() {
  const fs::path base =
      FixtureRoot() / (L"phase5-panel-" + std::to_wstring(GetTickCount64()));
  const fs::path user_dir = base / L"user";
  const fs::path shared_dir = base / L"shared";
  const auto bg_png = MakeTestPngBytes(120, 80, 0x50, 0x40, 0xA0, 0xFF);
  const auto sp_png = MakeTestPngBytes(48, 48, 0x20, 0xC0, 0x90, 0xFF);
  const std::string bg_str(reinterpret_cast<const char*>(bg_png.data()),
                           bg_png.size());
  const std::string sp_str(reinterpret_cast<const char*>(sp_png.data()),
                           sp_png.size());

  // Seed one shared skin and one external PNG file for trusted drop import.
  const fs::path shared_skin = shared_dir / L"skins" / L"builtin-ink";
  WriteBinaryFile(
      shared_skin / L"skin.yaml",
      "version: 1\nname: Builtin Ink\nauthor: Hare\n"
      "background:\n  image: bg.png\n  mode: nine_slice\n  slice: [12, 12, 12, 12]\n"
      "sprite:\n  image: sp.png\n  anchor: top_right\n  pivot: bottom_left\n");
  WriteBinaryFile(shared_skin / L"bg.png", bg_str);
  WriteBinaryFile(shared_skin / L"sp.png", sp_str);
  const fs::path drop_png = base / L"dropped-bg.png";
  WriteBinaryFile(drop_png, bg_str);

  std::vector<std::pair<std::wstring, hare::SkinFields>> sent;
  std::vector<std::function<void()>> ui_queue;
  bool host_busy = false;
  std::string current_active;
  SkinDeployStatus next_deploy_status = SkinDeployStatus::kOk;
  int deploy_calls = 0;

  auto flush_ui = [&]() {
    while (!ui_queue.empty()) {
      auto batch = std::move(ui_queue);
      ui_queue.clear();
      for (auto& fn : batch)
        fn();
    }
  };
  auto find_last = [&](const wchar_t* verb) -> const hare::SkinFields* {
    for (auto it = sent.rbegin(); it != sent.rend(); ++it) {
      if (it->first == verb)
        return &it->second;
    }
    return nullptr;
  };

  hare::SkinPanelHostCallbacks cb;
  cb.user_dir = user_dir;
  cb.shared_dir = shared_dir;
  cb.synchronous_workers_for_test = true;
  cb.post_message = [&](const std::wstring& raw) {
    std::wstring v;
    hare::SkinFields f;
    constexpr size_t kHostMsgLimit = 1024u * 1024u;
    BOOST_TEST(hare::ParseSkinMessageStrict(raw, &v, &f, nullptr, kHostMsgLimit,
                                            kHostMsgLimit));
    sent.emplace_back(std::move(v), std::move(f));
  };
  cb.post_ui_task = [&](std::function<void()> fn) -> bool {
    ui_queue.push_back(std::move(fn));
    return true;
  };
  cb.is_host_busy = [&]() { return host_busy; };
  cb.set_host_busy = [&](bool on) { host_busy = on; };
  cb.read_active_skin_id = [&]() { return current_active; };
  cb.run_deploy_skin = [&](const std::string& target,
                           const FileHashSnapshot& /*snap*/) {
    ++deploy_calls;
    SkinDeployResult r;
    r.status = next_deploy_status;
    if (r.status == SkinDeployStatus::kOk ||
        r.status == SkinDeployStatus::kSavedPendingReload) {
      current_active = target;
      r.new_file_hash = 0x12345678ULL;
    }
    return r;
  };
  cb.get_window_dpi = []() { return 96u; };

  hare::SkinPanelController ctrl(std::move(cb));

  // 1) Non-skin verb returns false (leaves cloud sync untouched)
  BOOST_TEST(!ctrl.HandleMessage(L"load"));

  // 2) skin.list emits catalog + real PreviewRenderer thumbnail
  sent.clear();
  BOOST_TEST(ctrl.HandleMessage(
      hare::EncodeSkinMessage(L"skin.list", {{L"request", L"1"}, {L"page", L"1"}})));
  const auto* cat = find_last(L"skin.catalog");
  BOOST_TEST(cat != nullptr);
  BOOST_TEST(cat->at(L"count") == L"1");
  BOOST_TEST(cat->at(L"id.0") == L"builtin-ink");
  BOOST_TEST(cat->at(L"shared.0") == L"1");
  flush_ui();
  const auto* thumb = find_last(L"skin.thumbnail");
  BOOST_TEST(thumb != nullptr);
  if (thumb) {
    BOOST_TEST(thumb->at(L"kind") == L"catalog");
    BOOST_TEST(thumb->at(L"id") == L"builtin-ink");
    BOOST_TEST(!thumb->at(L"png").empty());
  }

  // 3) Open shared skin read-only -> save blocked, apply allowed!
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.open", {{L"request", L"2"}, {L"id", L"builtin-ink"}, {L"copy", L"0"}}));
  BOOST_TEST(ctrl.HasActiveDraft());
  BOOST_TEST(ctrl.IsActiveDraftSharedReadonly());
  const auto* ro_draft = find_last(L"skin.draft");
  BOOST_TEST(ro_draft != nullptr);
  BOOST_TEST(ro_draft->at(L"readonly") == L"1");
  const std::wstring ro_draft_id = ro_draft->at(L"draft");

  // Attempt save on read-only shared skin -> skin_readonly_shared
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.save",
      {{L"request", L"3"}, {L"draft", ro_draft_id}, {L"revision", L"1"}}));
  const auto* save_ro = find_last(L"skin.result");
  BOOST_TEST(save_ro != nullptr);
  BOOST_TEST(save_ro->at(L"code") == L"skin_readonly_shared");

  // Apply read-only shared skin directly -> succeeds
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.apply",
      {{L"request", L"4"}, {L"id", L"builtin-ink"}, {L"save", L"0"}}));
  flush_ui();
  const auto* app_ro = find_last(L"skin.result");
  BOOST_TEST(app_ro != nullptr);
  BOOST_TEST(app_ro->at(L"ok") == L"1");
  BOOST_TEST(app_ro->at(L"code") == L"skin_applied");
  BOOST_TEST_EQ(current_active, "builtin-ink");

  // 4) Copy shared skin on explicit confirmation (copy=1) -> editable user draft
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.open", {{L"request", L"5"}, {L"id", L"builtin-ink"}, {L"copy", L"1"}}));
  BOOST_TEST(!ctrl.IsActiveDraftSharedReadonly());
  const auto* copy_res = find_last(L"skin.result");
  BOOST_TEST(copy_res != nullptr && copy_res->at(L"code") == L"skin_copied");
  const auto* edit_draft = find_last(L"skin.draft");
  BOOST_TEST(edit_draft != nullptr && edit_draft->at(L"readonly") == L"0");
  const std::wstring edit_draft_id = edit_draft->at(L"draft");
  const std::wstring bg_aid = edit_draft->at(L"l_bg_asset");

  // 5) Preview coalescing & stale revision dropping + invalid 9-slice rejection
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.preview", {{L"request", L"6"},
                        {L"draft", edit_draft_id},
                        {L"revision", L"2"},
                        {L"l_bg_asset", bg_aid},
                        {L"l_bg_mode", L"nine_slice"},
                        {L"l_bg_sl", L"10"},
                        {L"l_bg_sr", L"10"}}));
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.preview", {{L"request", L"7"},
                        {L"draft", edit_draft_id},
                        {L"revision", L"3"},
                        {L"l_bg_asset", bg_aid},
                        {L"l_bg_mode", L"nine_slice"},
                        {L"l_bg_sl", L"14"},
                        {L"l_bg_sr", L"14"}}));
  flush_ui();
  // Coalesced into ONE rendered skin.frame for revision 3!
  int frame_count = 0;
  for (const auto& m : sent) {
    if (m.first == L"skin.frame")
      ++frame_count;
  }
  BOOST_TEST_EQ(frame_count, 1);
  const auto* frame3 = find_last(L"skin.frame");
  BOOST_TEST(frame3 != nullptr);
  BOOST_TEST(frame3->at(L"revision") == L"3");
  BOOST_TEST(frame3->at(L"skin_applied") == L"1");

  // Stale revision 2 dropped silently (produces no frame)
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.preview", {{L"request", L"8"},
                        {L"draft", edit_draft_id},
                        {L"revision", L"2"}}));
  flush_ui();
  BOOST_TEST(sent.empty());

  // Invalid 9-slice (60 + 60 >= 120 width) rejected with skin_slice_invalid
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.preview", {{L"request", L"9"},
                        {L"draft", edit_draft_id},
                        {L"revision", L"4"},
                        {L"l_bg_asset", bg_aid},
                        {L"l_bg_mode", L"nine_slice"},
                        {L"l_bg_sl", L"60"},
                        {L"l_bg_sr", L"60"}}));
  const auto* bad_slice = find_last(L"skin.result");
  BOOST_TEST(bad_slice != nullptr && bad_slice->at(L"code") == L"skin_slice_invalid");

  // Out-of-range numeric bound (padding 513 > 512) rejected
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.preview", {{L"request", L"10"},
                        {L"draft", edit_draft_id},
                        {L"revision", L"5"},
                        {L"l_bg_pl", L"513"}}));
  const auto* bad_pad = find_last(L"skin.result");
  BOOST_TEST(bad_pad != nullptr && bad_pad->at(L"code") == L"skin_invalid_draft");

  // 6) Busy serialization blocks write ops when cloud sync holds host_busy
  host_busy = true;
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.save",
      {{L"request", L"11"}, {L"draft", edit_draft_id}, {L"revision", L"6"}}));
  const auto* busy_res = find_last(L"skin.result");
  BOOST_TEST(busy_res != nullptr && busy_res->at(L"code") == L"skin_busy");
  host_busy = false;

  // 7) Trusted drop enforcement: unsupported runtime vs valid native file
  sent.clear();
  ctrl.HandleMessage(
      hare::EncodeSkinMessage(
          L"skin.import",
          {{L"request", L"12"}, {L"source", L"drop"}, {L"mode", L"new"}}),
      {}, false);
  const auto* drop_unsup = find_last(L"skin.result");
  BOOST_TEST(drop_unsup != nullptr &&
             drop_unsup->at(L"code") == L"skin_import_drop_unsupported");

  sent.clear();
  ctrl.HandleMessage(
      hare::EncodeSkinMessage(
          L"skin.import",
          {{L"request", L"13"}, {L"source", L"drop"}, {L"mode", L"new"}}),
      {drop_png}, true);
  flush_ui();
  const auto* drop_ok = find_last(L"skin.result");
  BOOST_TEST(drop_ok != nullptr && drop_ok->at(L"ok") == L"1" &&
             drop_ok->at(L"code") == L"skin_imported");

  // 8) Save & apply pending reload + clear
  const auto* imported_draft = find_last(L"skin.draft");
  BOOST_TEST(imported_draft != nullptr);
  const std::wstring imp_draft_id = imported_draft->at(L"draft");
  next_deploy_status = SkinDeployStatus::kSavedPendingReload;
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.apply", {{L"request", L"14"},
                      {L"save", L"1"},
                      {L"draft", imp_draft_id},
                      {L"revision", L"2"},
                      {L"name", L"Dropped Skin"}}));
  flush_ui();
  const auto* pending_res = find_last(L"skin.result");
  BOOST_TEST(pending_res != nullptr && pending_res->at(L"ok") == L"1" &&
             pending_res->at(L"level") == L"warn" &&
             pending_res->at(L"code") == L"skin_saved_pending_reload");

  next_deploy_status = SkinDeployStatus::kOk;
  sent.clear();
  ctrl.HandleMessage(
      hare::EncodeSkinMessage(L"skin.clear", {{L"request", L"15"}}));
  flush_ui();
  const auto* clear_res = find_last(L"skin.result");
  BOOST_TEST(clear_res != nullptr && clear_res->at(L"ok") == L"1" &&
             clear_res->at(L"code") == L"skin_cleared");
  BOOST_TEST(current_active.empty());

  // 9) Discard releases active draft
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.discard",
      {{L"request", L"16"}, {L"draft", imp_draft_id}, {L"revision", L"2"}}));
  BOOST_TEST(!ctrl.HasActiveDraft());
  const auto* disc_res = find_last(L"skin.result");
  BOOST_TEST(disc_res != nullptr && disc_res->at(L"code") == L"skin_discarded");
}

// ---------------------------------------------------------------------------
// Stage 6 Review Regressions (P0-1, P1-1..P1-5, P2-10, P2-12, P2-13, P2-14)
// ---------------------------------------------------------------------------

void TestP01DelayedCloseDestroysControllerInSetBusy() {
  const fs::path base =
      FixtureRoot() / (L"reg-p01-" + std::to_wstring(GetTickCount64()));
  const fs::path user_dir = base / L"user";
  const fs::path shared_dir = base / L"shared";
  const auto png_bytes = MakeTestPngBytes(96, 64, 0x20, 0x70, 0xC0, 0xFF);
  const std::string png_str(reinterpret_cast<const char*>(png_bytes.data()),
                            png_bytes.size());
  const fs::path drop_png = base / L"img.png";
  WriteBinaryFile(drop_png, png_str);

  // Seed one valid user skin for save / apply / clear tests.
  const fs::path seeded = user_dir / L"skins" / L"seed-skin";
  WriteBinaryFile(seeded / L"skin.yaml",
                  "version: 1\nname: Seed\nbackground:\n  image: bg.png\n");
  WriteBinaryFile(seeded / L"bg.png", png_str);

  auto run_scenario = [&](const std::string& scenario) {
    std::unique_ptr<hare::SkinPanelController> ctrl;
    std::vector<std::pair<std::wstring, hare::SkinFields>> sent;
    std::vector<std::function<void()>> ui_queue;
    bool busy = false;
    bool destroy_on_unbusy = false;
    bool destroyed = false;
    int messages_before_destroy = 0;

    hare::SkinPanelHostCallbacks cb;
    cb.user_dir = user_dir;
    cb.shared_dir = shared_dir;
    cb.synchronous_workers_for_test = true;
    cb.post_message = [&](const std::wstring& raw) {
      BOOST_TEST(!destroyed);
      std::wstring v;
      hare::SkinFields f;
      constexpr size_t kLimit = 1024u * 1024u;
      BOOST_TEST(hare::ParseSkinMessageStrict(raw, &v, &f, nullptr, kLimit, kLimit));
      sent.emplace_back(std::move(v), std::move(f));
      ++messages_before_destroy;
    };
    cb.post_ui_task = [&](std::function<void()> fn) -> bool {
      ui_queue.push_back(std::move(fn));
      return true;
    };
    cb.is_host_busy = [&]() { return busy; };
    cb.set_host_busy = [&](bool on) {
      busy = on;
      if (!on && destroy_on_unbusy) {
        destroyed = true;
        ctrl.reset();
      }
    };
    cb.read_active_skin_id = []() { return std::string("seed-skin"); };
    cb.run_deploy_skin = [](const std::string&, const FileHashSnapshot&) {
      SkinDeployResult r;
      r.status = SkinDeployStatus::kOk;
      r.new_file_hash = 0xABCDEULL;
      return r;
    };
    cb.get_window_dpi = []() { return 96u; };

    ctrl = std::make_unique<hare::SkinPanelController>(std::move(cb));

    auto flush = [&]() {
      while (!ui_queue.empty()) {
        auto batch = std::move(ui_queue);
        ui_queue.clear();
        for (auto& fn : batch)
          fn();
      }
    };

    if (scenario == "import") {
      destroy_on_unbusy = true;
      ctrl->HandleMessage(
          hare::EncodeSkinMessage(
              L"skin.import",
              {{L"request", L"1"}, {L"source", L"drop"}, {L"mode", L"new"}}),
          {drop_png}, true);
      flush();
    } else if (scenario == "save") {
      ctrl->HandleMessage(hare::EncodeSkinMessage(
          L"skin.open", {{L"request", L"1"}, {L"id", L"seed-skin"}}));
      std::wstring did;
      for (const auto& m : sent) {
        if (m.first == L"skin.draft")
          did = m.second.at(L"draft");
      }
      sent.clear();
      destroy_on_unbusy = true;
      ctrl->HandleMessage(hare::EncodeSkinMessage(
          L"skin.save",
          {{L"request", L"2"}, {L"draft", did}, {L"revision", L"2"}, {L"name", L"Edited"}}));
      flush();
    } else if (scenario == "apply_save") {
      ctrl->HandleMessage(hare::EncodeSkinMessage(
          L"skin.open", {{L"request", L"1"}, {L"id", L"seed-skin"}}));
      std::wstring did;
      for (const auto& m : sent) {
        if (m.first == L"skin.draft")
          did = m.second.at(L"draft");
      }
      sent.clear();
      destroy_on_unbusy = true;
      ctrl->HandleMessage(hare::EncodeSkinMessage(
          L"skin.apply",
          {{L"request", L"2"}, {L"save", L"1"}, {L"draft", did}, {L"revision", L"2"}}));
      flush();
    } else if (scenario == "apply_only") {
      destroy_on_unbusy = true;
      ctrl->HandleMessage(hare::EncodeSkinMessage(
          L"skin.apply", {{L"request", L"1"}, {L"id", L"seed-skin"}, {L"save", L"0"}}));
      flush();
    } else if (scenario == "clear") {
      destroy_on_unbusy = true;
      ctrl->HandleMessage(
          hare::EncodeSkinMessage(L"skin.clear", {{L"request", L"1"}}));
      flush();
    }

    BOOST_TEST(destroyed);
    BOOST_TEST(ctrl == nullptr);
    BOOST_TEST(!busy);
    bool saw_result = false;
    for (const auto& m : sent) {
      if (m.first == L"skin.result")
        saw_result = true;
    }
    BOOST_TEST(saw_result);
  };

  run_scenario("import");
  run_scenario("save");
  run_scenario("apply_save");
  run_scenario("apply_only");
  run_scenario("clear");
}

void TestP11RepeatedAssetReplacementNoReversion() {
  const fs::path base =
      FixtureRoot() / (L"reg-p11-" + std::to_wstring(GetTickCount64()));
  const fs::path user_dir = base / L"user";
  const fs::path shared_dir = base / L"shared";

  const auto png_a = MakeTestPngBytes(64, 48, 0xE0, 0x10, 0x10, 0xFF);  // Red A
  const auto png_b = MakeTestPngBytes(64, 48, 0x10, 0xE0, 0x10, 0xFF);  // Green B
  const auto png_c = MakeTestPngBytes(64, 48, 0x10, 0x10, 0xE0, 0xFF);  // Blue C
  const fs::path path_a = base / L"a.png";
  const fs::path path_b = base / L"b.png";
  const fs::path path_c = base / L"c.png";
  WriteBinaryFile(path_a, std::string(reinterpret_cast<const char*>(png_a.data()), png_a.size()));
  WriteBinaryFile(path_b, std::string(reinterpret_cast<const char*>(png_b.data()), png_b.size()));
  WriteBinaryFile(path_c, std::string(reinterpret_cast<const char*>(png_c.data()), png_c.size()));

  std::vector<std::pair<std::wstring, hare::SkinFields>> sent;
  std::vector<std::function<void()>> ui_queue;
  bool busy = false;
  int deploy_calls = 0;
  auto flush = [&]() {
    while (!ui_queue.empty()) {
      auto batch = std::move(ui_queue);
      ui_queue.clear();
      for (auto& fn : batch)
        fn();
    }
  };
  auto find_last = [&](const wchar_t* verb) -> const hare::SkinFields* {
    for (auto it = sent.rbegin(); it != sent.rend(); ++it) {
      if (it->first == verb)
        return &it->second;
    }
    return nullptr;
  };

  hare::SkinPanelHostCallbacks cb;
  cb.user_dir = user_dir;
  cb.shared_dir = shared_dir;
  cb.synchronous_workers_for_test = true;
  cb.post_message = [&](const std::wstring& raw) {
    std::wstring v;
    hare::SkinFields f;
    constexpr size_t kLimit = 1024u * 1024u;
    BOOST_TEST(hare::ParseSkinMessageStrict(raw, &v, &f, nullptr, kLimit, kLimit));
    sent.emplace_back(std::move(v), std::move(f));
  };
  cb.post_ui_task = [&](std::function<void()> fn) -> bool {
    ui_queue.push_back(std::move(fn));
    return true;
  };
  cb.is_host_busy = [&]() { return busy; };
  cb.set_host_busy = [&](bool on) { busy = on; };
  cb.run_deploy_skin = [&](const std::string&, const FileHashSnapshot&) {
    ++deploy_calls;
    SkinDeployResult r;
    r.status = SkinDeployStatus::kOk;
    r.new_file_hash = 0x7777ULL;
    return r;
  };
  cb.get_window_dpi = []() { return 96u; };

  hare::SkinPanelController ctrl(std::move(cb));

  auto read_disk_bg_bytes = [&](const std::string& skin_id,
                                std::wstring* out_fname) -> std::vector<uint8_t> {
    const fs::path skin_dir =
        user_dir / L"skins" / std::wstring(skin_id.begin(), skin_id.end());
    std::ifstream ym(skin_dir / L"skin.yaml", std::ios::binary);
    const std::string yml((std::istreambuf_iterator<char>(ym)),
                          std::istreambuf_iterator<char>());
    SkinManifest m;
    BOOST_TEST(ParseSkinManifestYaml(yml, skin_id, &m));
    BOOST_TEST(m.light.has_background());
    if (out_fname)
      *out_fname = m.light.background_image;
    std::ifstream img(skin_dir / m.light.background_image, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(img)),
                                std::istreambuf_iterator<char>());
  };

  // Step 1: Import A and save
  sent.clear();
  ctrl.HandleMessage(
      hare::EncodeSkinMessage(
          L"skin.import",
          {{L"request", L"1"}, {L"source", L"drop"}, {L"mode", L"new"}}),
      {path_a}, true);
  flush();
  const auto* d1 = find_last(L"skin.draft");
  BOOST_TEST(d1 != nullptr);
  const std::wstring draft1 = d1->at(L"draft");
  const std::wstring skin_id_w = d1->at(L"skin_id");
  const std::string skin_id(skin_id_w.begin(), skin_id_w.end());

  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.save", {{L"request", L"2"}, {L"draft", draft1}, {L"revision", L"2"}}));
  flush();
  BOOST_TEST(find_last(L"skin.result") != nullptr &&
             find_last(L"skin.result")->at(L"ok") == L"1");
  std::wstring fname_a;
  const auto disk_a = read_disk_bg_bytes(skin_id, &fname_a);
  BOOST_TEST(disk_a == png_a);

  // Step 2: Reopen, replace bg with B, save
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.open", {{L"request", L"3"}, {L"id", skin_id_w}}));
  const std::wstring draft2 = find_last(L"skin.draft")->at(L"draft");
  sent.clear();
  ctrl.HandleMessage(
      hare::EncodeSkinMessage(L"skin.import",
                              {{L"request", L"4"},
                               {L"source", L"drop"},
                               {L"mode", L"background"},
                               {L"variant", L"light"},
                               {L"draft", draft2},
                               {L"revision", L"1"}}),
      {path_b}, true);
  flush();
  const auto* d2_after = find_last(L"skin.draft");
  BOOST_TEST(d2_after != nullptr);
  const std::wstring rev2 = d2_after->at(L"revision");
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.save", {{L"request", L"5"}, {L"draft", draft2}, {L"revision", rev2}}));
  flush();
  BOOST_TEST(find_last(L"skin.result")->at(L"ok") == L"1");
  std::wstring fname_b;
  const auto disk_b = read_disk_bg_bytes(skin_id, &fname_b);
  BOOST_TEST(fname_b != fname_a);
  BOOST_TEST(disk_b == png_b);

  // Step 3: Reopen, replace bg with C, save -> MUST point to C (NOT A!)
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.open", {{L"request", L"6"}, {L"id", skin_id_w}}));
  const std::wstring draft3 = find_last(L"skin.draft")->at(L"draft");
  sent.clear();
  ctrl.HandleMessage(
      hare::EncodeSkinMessage(L"skin.import",
                              {{L"request", L"7"},
                               {L"source", L"drop"},
                               {L"mode", L"background"},
                               {L"variant", L"light"},
                               {L"draft", draft3},
                               {L"revision", L"1"}}),
      {path_c}, true);
  flush();
  const auto* d3_after = find_last(L"skin.draft");
  BOOST_TEST(d3_after != nullptr);
  const std::wstring rev3 = d3_after->at(L"revision");
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.save", {{L"request", L"8"}, {L"draft", draft3}, {L"revision", rev3}}));
  flush();
  BOOST_TEST(find_last(L"skin.result")->at(L"ok") == L"1");
  std::wstring fname_c;
  const auto disk_c = read_disk_bg_bytes(skin_id, &fname_c);
  BOOST_TEST(fname_c != fname_a);
  BOOST_TEST(fname_c != fname_b);
  BOOST_TEST(disk_c == png_c);
  BOOST_TEST(disk_c != png_a);

  // Direct PublishSkin collision check: differing bytes under existing filename
  // MUST fail loudly with kConflict rather than silently skipping!
  SkinDraft collide_draft;
  BOOST_TEST(OpenSkinDraft(user_dir, shared_dir, skin_id, false, &collide_draft));
  for (auto& a : collide_draft.assets) {
    if (a.filename == fname_c) {
      a.png_bytes = png_a;  // Conflicting bytes under existing filename!
    }
  }
  const SkinPublishResult col = PublishSkin(user_dir, collide_draft);
  BOOST_TEST(col.status == SkinStoreStatus::kConflict);
}

void TestP12ConcurrentCustomYamlAndThreeStateHash() {
  const fs::path base =
      FixtureRoot() / (L"reg-p12-" + std::to_wstring(GetTickCount64()));

  // 1) Explicit 3-state FileHashState: kAbsent vs kPresent vs kReadError
  {
    const fs::path absent_dir = base / L"absent";
    fs::create_directories(absent_dir);
    const FileHashSnapshot s_absent = ReadWeaselCustomYamlSnapshot(absent_dir);
    BOOST_TEST(s_absent.state == FileHashState::kAbsent);
    BOOST_TEST_EQ(s_absent.hash, 0u);

    // Concurrent external creation right before commit when expected kAbsent -> kConflict!
    const std::string ext_content = "patch:\n  \"style/font_point\": 18\n";
    SkinStoreFaultInjector race_create;
    race_create.before_custom_yaml_replace = [&]() {
      WriteBinaryFile(absent_dir / L"weasel.custom.yaml", ext_content);
    };
    const CustomYamlCommitResult r_create = CommitWeaselCustomYamlSkin(
        absent_dir, "skin-x", s_absent, nullptr, &race_create);
    BOOST_TEST(r_create.status == SkinStoreStatus::kConflict);
    std::ifstream in(absent_dir / L"weasel.custom.yaml", std::ios::binary);
    const std::string actual((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
    BOOST_TEST_EQ(actual, ext_content);

    // Atomic no-replace race: external file created AFTER pre-replace check and
    // RIGHT BEFORE MoveFileExW (expected kAbsent omits MOVEFILE_REPLACE_EXISTING)
    // -> OS fails atomically and returns kConflict without overwriting!
    const fs::path atomic_dir = base / L"absent-atomic-race";
    fs::create_directories(atomic_dir);
    const FileHashSnapshot s_atomic_absent =
        ReadWeaselCustomYamlSnapshot(atomic_dir);
    BOOST_TEST(s_atomic_absent.state == FileHashState::kAbsent);
    const std::string raced_content = "patch:\n  \"style/font_point\": 24\n";
    SkinStoreFaultInjector race_move;
    race_move.before_custom_yaml_move = [&]() {
      WriteBinaryFile(atomic_dir / L"weasel.custom.yaml", raced_content);
    };
    const CustomYamlCommitResult r_atomic = CommitWeaselCustomYamlSkin(
        atomic_dir, "skin-x", s_atomic_absent, nullptr, &race_move);
    BOOST_TEST(r_atomic.status == SkinStoreStatus::kConflict);
    {
      std::ifstream in2(atomic_dir / L"weasel.custom.yaml", std::ios::binary);
      const std::string actual2((std::istreambuf_iterator<char>(in2)),
                                std::istreambuf_iterator<char>());
      BOOST_TEST_EQ(actual2, raced_content);
    }

    // Unreadable target (directory named weasel.custom.yaml) -> kReadError, rejected!
    const fs::path err_dir = base / L"readerr";
    fs::create_directories(err_dir / L"weasel.custom.yaml");
    const FileHashSnapshot s_err = ReadWeaselCustomYamlSnapshot(err_dir);
    BOOST_TEST(s_err.state == FileHashState::kReadError);
    const CustomYamlCommitResult r_err =
        CommitWeaselCustomYamlSkin(err_dir, "skin-x", s_err);
    BOOST_TEST(r_err.status == SkinStoreStatus::kIoError);
  }

  // 2) Concurrent external edit right before atomic replace -> kConflict, external edit preserved!
  {
    const fs::path dir = base / L"race-edit";
    const fs::path custom_path = dir / L"weasel.custom.yaml";
    const std::string orig = "patch:\n  \"style/skin\": \"old\"\n";
    const std::string concurrent = "patch:\n  \"style/skin\": \"user-edit\"\n";
    WriteBinaryFile(custom_path, orig);
    const FileHashSnapshot snap = ReadWeaselCustomYamlSnapshot(dir);
    BOOST_TEST(snap.state == FileHashState::kPresent);

    SkinStoreFaultInjector race_edit;
    race_edit.before_custom_yaml_replace = [&]() {
      WriteBinaryFile(custom_path, concurrent);
    };
    const CustomYamlCommitResult r = CommitWeaselCustomYamlSkin(
        dir, "new-skin", snap, nullptr, &race_edit);
    BOOST_TEST(r.status == SkinStoreStatus::kConflict);
    std::ifstream in(custom_path, std::ios::binary);
    const std::string actual((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
    BOOST_TEST_EQ(actual, concurrent);
  }

  // 3) Concurrent external edit before rollback -> kRecoveryRequired, edit preserved & backup retained!
  {
    const fs::path dir = base / L"race-rollback";
    const fs::path custom_path = dir / L"weasel.custom.yaml";
    const std::string orig = "patch:\n  \"style/skin\": \"before\"\n";
    WriteBinaryFile(custom_path, orig);
    const FileHashSnapshot snap = ReadWeaselCustomYamlSnapshot(dir);
    const CustomYamlCommitResult committed =
        CommitWeaselCustomYamlSkin(dir, "after", snap);
    BOOST_TEST(committed.status == SkinStoreStatus::kOk);
    BOOST_TEST(fs::exists(committed.backup_path));

    // External process edits weasel.custom.yaml after commit
    const std::string external_after =
        "patch:\n  \"style/skin\": \"after\"\n  \"style/font_point\": 22\n";
    WriteBinaryFile(custom_path, external_after);

    const CustomYamlCommitResult rb = RollbackWeaselCustomYaml(committed);
    BOOST_TEST(rb.status == SkinStoreStatus::kRecoveryRequired);
    BOOST_TEST(fs::exists(committed.backup_path));
    std::ifstream in(custom_path, std::ios::binary);
    const std::string actual((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
    BOOST_TEST_EQ(actual, external_after);
  }

  // 4) Target modified externally AFTER staging restore_tmp and RIGHT BEFORE
  //    rollback replace -> kRecoveryRequired, edit & backup preserved, tmp cleaned!
  {
    const fs::path dir = base / L"race-rollback-late";
    const fs::path custom_path = dir / L"weasel.custom.yaml";
    const std::string orig = "patch:\n  \"style/skin\": \"before-late\"\n";
    WriteBinaryFile(custom_path, orig);
    const FileHashSnapshot snap = ReadWeaselCustomYamlSnapshot(dir);
    const CustomYamlCommitResult committed =
        CommitWeaselCustomYamlSkin(dir, "after-late", snap);
    BOOST_TEST(committed.status == SkinStoreStatus::kOk);
    BOOST_TEST(fs::exists(committed.backup_path));

    const std::string late_external =
        "patch:\n  \"style/skin\": \"after-late\"\n  \"style/font_point\": 30\n";
    SkinStoreFaultInjector late_rb_race;
    late_rb_race.before_rollback_replace = [&]() {
      WriteBinaryFile(custom_path, late_external);
    };
    const CustomYamlCommitResult rb_late =
        RollbackWeaselCustomYaml(committed, &late_rb_race);
    BOOST_TEST(rb_late.status == SkinStoreStatus::kRecoveryRequired);
    BOOST_TEST(fs::exists(committed.backup_path));
    std::ifstream in(custom_path, std::ios::binary);
    const std::string actual((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
    BOOST_TEST_EQ(actual, late_external);
    // Verify no leftover .hare.weasel.custom.yaml.restore.* file remains
    bool has_restore_tmp = false;
    for (const auto& entry : fs::directory_iterator(dir)) {
      if (entry.path().filename().wstring().find(
              L".hare.weasel.custom.yaml.restore.") == 0) {
        has_restore_tmp = true;
      }
    }
    BOOST_TEST(!has_restore_tmp);
  }
}

void TestP13PreserveDarkColorsAcrossEditorSave() {
  const fs::path base =
      FixtureRoot() / (L"reg-p13-" + std::to_wstring(GetTickCount64()));
  const fs::path user_dir = base / L"user";
  const fs::path shared_dir = base / L"shared";
  const auto bg_png = MakeTestPngBytes(80, 60, 0x30, 0x40, 0x50, 0xFF);
  const auto sp_png = MakeTestPngBytes(32, 32, 0xA0, 0x80, 0x40, 0xFF);
  const std::string bg_str(reinterpret_cast<const char*>(bg_png.data()), bg_png.size());
  const std::string sp_str(reinterpret_cast<const char*>(sp_png.data()), sp_png.size());

  // Skin 1: differing color mask (light has back_color; dark adds candidate_text_color)
  const fs::path dir1 = user_dir / L"skins" / L"dark-diff-mask";
  WriteBinaryFile(dir1 / L"bg.png", bg_str);
  WriteBinaryFile(dir1 / L"sp.png", sp_str);
  WriteBinaryFile(dir1 / L"skin.yaml",
                  "version: 1\nname: MaskSkin\n"
                  "background:\n  image: bg.png\n"
                  "sprite:\n  image: sp.png\n  offset: [0, 0]\n"
                  "colors:\n  color_format: abgr\n  back_color: \"0xFF112233\"\n"
                  "dark:\n  colors:\n    color_format: abgr\n"
                  "    back_color: \"0xFF445566\"\n"
                  "    candidate_text_color: \"0xFF778899\"\n");

  // Skin 2: IDENTICAL color mask with DIFFERENT color values!
  const fs::path dir2 = user_dir / L"skins" / L"dark-same-mask";
  WriteBinaryFile(dir2 / L"bg.png", bg_str);
  WriteBinaryFile(dir2 / L"sp.png", sp_str);
  WriteBinaryFile(dir2 / L"skin.yaml",
                  "version: 1\nname: SameMaskSkin\n"
                  "background:\n  image: bg.png\n"
                  "sprite:\n  image: sp.png\n  offset: [0, 0]\n"
                  "colors:\n  color_format: abgr\n"
                  "  back_color: \"0xFFAAAAAA\"\n"
                  "  candidate_text_color: \"0xFFBBBBBB\"\n"
                  "dark:\n  colors:\n    color_format: abgr\n"
                  "    back_color: \"0xFF123456\"\n"
                  "    candidate_text_color: \"0xFF654321\"\n");

  std::vector<std::pair<std::wstring, hare::SkinFields>> sent;
  std::vector<std::function<void()>> ui_queue;
  bool busy = false;
  int deploy_calls = 0;
  auto flush = [&]() {
    while (!ui_queue.empty()) {
      auto batch = std::move(ui_queue);
      ui_queue.clear();
      for (auto& fn : batch)
        fn();
    }
  };
  auto find_last = [&](const wchar_t* verb) -> const hare::SkinFields* {
    for (auto it = sent.rbegin(); it != sent.rend(); ++it) {
      if (it->first == verb)
        return &it->second;
    }
    return nullptr;
  };

  hare::SkinPanelHostCallbacks cb;
  cb.user_dir = user_dir;
  cb.shared_dir = shared_dir;
  cb.synchronous_workers_for_test = true;
  cb.post_message = [&](const std::wstring& raw) {
    std::wstring v;
    hare::SkinFields f;
    constexpr size_t kLimit = 1024u * 1024u;
    BOOST_TEST(hare::ParseSkinMessageStrict(raw, &v, &f, nullptr, kLimit, kLimit));
    sent.emplace_back(std::move(v), std::move(f));
  };
  cb.post_ui_task = [&](std::function<void()> fn) -> bool {
    ui_queue.push_back(std::move(fn));
    return true;
  };
  cb.is_host_busy = [&]() { return busy; };
  cb.set_host_busy = [&](bool on) { busy = on; };
  cb.run_deploy_skin = [&](const std::string&, const FileHashSnapshot&) {
    ++deploy_calls;
    SkinDeployResult r;
    r.status = SkinDeployStatus::kOk;
    r.new_file_hash = 0x7777ULL;
    return r;
  };
  cb.get_window_dpi = []() { return 96u; };

  hare::SkinPanelController ctrl(std::move(cb));

  auto edit_and_save = [&](const std::string& sid) -> SkinManifest {
    sent.clear();
    const std::wstring sid_w(sid.begin(), sid.end());
    ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"skin.open", {{L"request", L"1"}, {L"id", sid_w}}));
    const std::wstring did = find_last(L"skin.draft")->at(L"draft");
    sent.clear();
    ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"skin.save", {{L"request", L"2"},
                       {L"draft", did},
                       {L"revision", L"2"},
                       {L"name", L"Renamed"},
                       {L"l_sp_ox", L"15"},
                       {L"l_sp_oy", L"-8"}}));
    flush();
    BOOST_TEST(find_last(L"skin.result") != nullptr &&
               find_last(L"skin.result")->at(L"ok") == L"1");

    std::ifstream in(user_dir / L"skins" / sid_w / L"skin.yaml", std::ios::binary);
    const std::string saved_yaml((std::istreambuf_iterator<char>(in)),
                                 std::istreambuf_iterator<char>());
    SkinManifest m;
    BOOST_TEST(ParseSkinManifestYaml(saved_yaml, sid, &m));
    return m;
  };

  // Find color indices for back_color and candidate_text_color
  const auto& keys = GetColorKeys();
  int idx_back = -1;
  int idx_cand = -1;
  for (size_t i = 0; i < keys.size(); ++i) {
    if (keys[i] == "back_color")
      idx_back = static_cast<int>(i);
    if (keys[i] == "candidate_text_color")
      idx_cand = static_cast<int>(i);
  }
  BOOST_TEST(idx_back >= 0 && idx_cand >= 0);

  const SkinManifest m1 = edit_and_save("dark-diff-mask");
  BOOST_TEST(m1.name == L"Renamed");
  BOOST_TEST_EQ(m1.light.sprites.size(), 1u);
  BOOST_TEST_EQ(m1.light.sprites[0].offset_x, 15);
  BOOST_TEST_EQ(m1.light.sprites[0].offset_y, -8);
  BOOST_TEST_EQ(m1.light.colors.colors[idx_back], 0xFF112233u);
  BOOST_TEST_EQ(m1.dark.colors.colors[idx_back], 0xFF445566u);
  BOOST_TEST((m1.dark.colors.mask & (1u << idx_cand)) != 0u);
  BOOST_TEST_EQ(m1.dark.colors.colors[idx_cand], 0xFF778899u);

  const SkinManifest m2 = edit_and_save("dark-same-mask");
  BOOST_TEST(m2.name == L"Renamed");
  BOOST_TEST_EQ(m2.light.colors.colors[idx_back], 0xFFAAAAAAu);
  BOOST_TEST_EQ(m2.light.colors.colors[idx_cand], 0xFFBBBBBBu);
  BOOST_TEST_EQ(m2.dark.colors.colors[idx_back], 0xFF123456u);
  BOOST_TEST_EQ(m2.dark.colors.colors[idx_cand], 0xFF654321u);
}

void TestP14NestedStyleFollowedBySiblingKey() {
  auto verify_patch = [](const std::string& input, const std::string& target) {
    const YamlPatchResult r = PatchWeaselCustomYamlText(input, target);
    BOOST_TEST(r.status == SkinStoreStatus::kOk);
    const size_t skin_pos = r.patched_yaml.find("skin:");
    const size_t other_pos = r.patched_yaml.find("other:");
    BOOST_TEST(skin_pos != std::string::npos);
    BOOST_TEST(other_pos != std::string::npos);
    BOOST_TEST(skin_pos < other_pos);

    SkinYamlLimits lim;
    lim.max_bytes = 256 * 1024;
    SkinYamlNode root;
    SkinYamlError yerr = SkinYamlError::kOk;
    BOOST_TEST(ParseSkinYamlDocument(r.patched_yaml, lim, &root, &yerr));
    const SkinYamlNode* patch = root.Find("patch");
    BOOST_TEST(patch != nullptr);
    const SkinYamlNode* style = patch->Find("style");
    BOOST_TEST(style != nullptr);
    const SkinYamlNode* skin = style->Find("skin");
    BOOST_TEST(skin != nullptr);
    BOOST_TEST_EQ(skin->scalar, target);
    const SkinYamlNode* other = patch->Find("other");
    BOOST_TEST(other != nullptr);
    BOOST_TEST_EQ(other->scalar, "1");
  };

  // 1) Exact repro from review
  verify_patch("patch:\n  style:\n    font_point: 14\n  other: 1\n",
               "moon-rabbit");
  // 2) Clearing skin on same structure
  verify_patch("patch:\n  style:\n    font_point: 14\n  other: 1\n", "");
  // 3) Inline comment + CRLF + UTF-8 BOM
  verify_patch(
      "\xEF\xBB\xBFpatch:\r\n  style:\r\n    font_point: 14 # \xE5\xAD\x97\xE5\x8F\xB7\r\n  other: 1\r\n",
      "moon-rabbit");
  // 4) Empty nested style: followed by sibling other: 1
  verify_patch("patch:\n  style:\n  other: 1\n", "moon-rabbit");
}

void TestP15WorkerExceptionAndPostUiFailureReleasesBusy() {
  const fs::path base =
      FixtureRoot() / (L"reg-p15-" + std::to_wstring(GetTickCount64()));
  const fs::path user_dir = base / L"user";
  const fs::path shared_dir = base / L"shared";
  fs::create_directories(user_dir);
  fs::create_directories(shared_dir);

  // Case 1: Worker lambda throws std::runtime_error -> busy_ MUST be released & error posted!
  {
    std::vector<std::pair<std::wstring, hare::SkinFields>> sent;
    std::vector<std::function<void()>> ui_queue;
    bool busy = false;
    hare::SkinPanelHostCallbacks cb;
    cb.user_dir = user_dir;
    cb.shared_dir = shared_dir;
    cb.synchronous_workers_for_test = true;
    cb.post_message = [&](const std::wstring& raw) {
      std::wstring v;
      hare::SkinFields f;
      constexpr size_t kLimit = 1024u * 1024u;
      BOOST_TEST(hare::ParseSkinMessageStrict(raw, &v, &f, nullptr, kLimit, kLimit));
      sent.emplace_back(std::move(v), std::move(f));
    };
    cb.post_ui_task = [&](std::function<void()> fn) -> bool {
      ui_queue.push_back(std::move(fn));
      return true;
    };
    cb.is_host_busy = [&]() { return busy; };
    cb.set_host_busy = [&](bool on) { busy = on; };
    cb.run_deploy_skin = [](const std::string&, const FileHashSnapshot&) -> SkinDeployResult {
      throw std::runtime_error("simulated worker crash");
    };

    hare::SkinPanelController ctrl(std::move(cb));
    ctrl.HandleMessage(hare::EncodeSkinMessage(L"skin.clear", {{L"request", L"1"}}));
    for (auto& fn : ui_queue)
      fn();
    BOOST_TEST(!busy);
    bool saw_err = false;
    for (const auto& m : sent) {
      if (m.first == L"skin.result" && m.second.at(L"ok") == L"0")
        saw_err = true;
    }
    BOOST_TEST(saw_err);
  }

  // Case 2: post_ui_task returns false (PostMessageW failure) -> native busy_
  // MUST be released immediately AND draining pending fallbacks delivers a
  // failure skin.result message so the WebView2 page unlocks its buttons!
  {
    std::vector<std::pair<std::wstring, hare::SkinFields>> sent;
    bool busy = false;
    hare::SkinPanelHostCallbacks cb;
    cb.user_dir = user_dir;
    cb.shared_dir = shared_dir;
    cb.synchronous_workers_for_test = true;
    cb.post_message = [&](const std::wstring& raw) {
      std::wstring v;
      hare::SkinFields f;
      constexpr size_t kLimit = 1024u * 1024u;
      BOOST_TEST(hare::ParseSkinMessageStrict(raw, &v, &f, nullptr, kLimit, kLimit));
      sent.emplace_back(std::move(v), std::move(f));
    };
    cb.post_ui_task = [](std::function<void()>) -> bool { return false; };
    cb.is_host_busy = [&]() { return busy; };
    cb.set_host_busy = [&](bool on) { busy = on; };
    cb.run_deploy_skin = [](const std::string&, const FileHashSnapshot&) {
      SkinDeployResult r;
      r.status = SkinDeployStatus::kOk;
      return r;
    };

    hare::SkinPanelController ctrl(std::move(cb));
    ctrl.HandleMessage(hare::EncodeSkinMessage(L"skin.clear", {{L"request", L"2"}}));
    // Fallback closure queued in pending_ui_fallbacks_; busy stays true until
    // UI thread drains it so the fallback timer cannot stop prematurely!
    BOOST_TEST(ctrl.HasPendingUiCompletions());
    BOOST_TEST(busy);

    // Drain fallback UI completion on UI thread: delivers failure skin.result,
    // releases busy, and empties pending queue.
    ctrl.DrainPendingUiCompletions();
    BOOST_TEST(!busy);
    BOOST_TEST(!ctrl.HasPendingUiCompletions());
    bool saw_fallback_result = false;
    for (const auto& m : sent) {
      if (m.first == L"skin.result" && m.second.at(L"request") == L"2" &&
          m.second.at(L"op") == L"clear" && m.second.at(L"ok") == L"0") {
        saw_fallback_result = true;
      }
    }
    BOOST_TEST(saw_fallback_result);
  }
}

void TestP210SkinBodyCaptureRectTrimming() {
  SkinLayoutMetrics metrics;
  metrics.original_surface = {0, 0, 220, 120};
  metrics.original_body = {10, 10, 210, 110};
  SkinFrameGeometryInput fin;
  fin.has_background = true;
  fin.has_sprite = true;
  fin.sprite_src_width = 40;
  fin.sprite_src_height = 40;
  fin.sprite_anchor = SkinAnchor::TopRight;
  fin.sprite_pivot = SkinAnchor::BottomLeft;
  fin.sprite_offset_x_dip = 0;
  fin.sprite_offset_y_dip = 0;
  fin.sprite_scale_thousandths = 1000;

  const SkinGeometry g = ComputeSkinGeometry(metrics, fin, 1.0);
  BOOST_TEST(g.valid && g.skin_active && g.has_sprite);
  // Client bounds cover full expanded window
  const SkinRect client{0, 0, g.window_width, g.window_height};
  const SkinRect cap =
      ComputeSkinBodyCaptureRect(g, g.translation, client, 10, 10);
  // Left & bottom transparent shadow margins (10px) are trimmed while sprite
  // top-right overflow is retained!
  const SkinRect body_c = LayoutToClientRect(g.padded_surface, g.translation);
  const SkinRect sprite_c = LayoutToClientRect(g.sprite_rect, g.translation);
  BOOST_TEST_EQ(cap.left, body_c.left + 10);
  BOOST_TEST_EQ(cap.bottom, body_c.bottom - 10);
  BOOST_TEST_EQ(cap.top, sprite_c.top);
  BOOST_TEST_EQ(cap.right, sprite_c.right);
}

void TestP212CatalogValidityAndManifestlessUserShadowing() {
  const fs::path base =
      FixtureRoot() / (L"reg-p212-" + std::to_wstring(GetTickCount64()));
  const fs::path user_dir = base / L"user";
  const fs::path shared_dir = base / L"shared";
  const auto valid_png = MakeTestPngBytes(64, 48, 0x40, 0x80, 0xC0, 0xFF);
  const std::string valid_str(reinterpret_cast<const char*>(valid_png.data()),
                              valid_png.size());

  // 1) Corrupt PNG in user skin
  const fs::path corrupt_dir = user_dir / L"skins" / L"corrupt-img";
  WriteBinaryFile(corrupt_dir / L"skin.yaml",
                  "version: 1\nname: Corrupt\nbackground:\n  image: bad.png\n");
  WriteBinaryFile(corrupt_dir / L"bad.png", "not-a-real-png-at-all");

  // 2) Bad 9-slice (left+right >= width) in user skin
  const fs::path badslice_dir = user_dir / L"skins" / L"bad-slice";
  WriteBinaryFile(badslice_dir / L"skin.yaml",
                  "version: 1\nname: BadSlice\nbackground:\n  image: bg.png\n"
                  "  mode: nine_slice\n  slice: [40, 4, 40, 4]\n");
  WriteBinaryFile(badslice_dir / L"bg.png", valid_str);

  // 3) Manifest-less user dir shadowing valid shared skin
  const fs::path shared_shadowed = shared_dir / L"skins" / L"shadow-me";
  WriteBinaryFile(shared_shadowed / L"skin.yaml",
                  "version: 1\nname: Shared Valid\nbackground:\n  image: bg.png\n");
  WriteBinaryFile(shared_shadowed / L"bg.png", valid_str);
  fs::create_directories(user_dir / L"skins" / L"shadow-me");  // NO skin.yaml!

  const auto catalog = EnumerateSkinCatalog(user_dir, shared_dir, "");
  BOOST_TEST_EQ(catalog.size(), 3u);
  auto find_cat = [&](const std::string& id) -> const SkinCatalogEntry* {
    for (const auto& e : catalog) {
      if (e.skin_id == id)
        return &e;
    }
    return nullptr;
  };

  const auto* e_corrupt = find_cat("corrupt-img");
  BOOST_TEST(e_corrupt != nullptr && !e_corrupt->valid);
  BOOST_TEST_EQ(e_corrupt->diagnostic_code, "missing_image");

  const auto* e_slice = find_cat("bad-slice");
  BOOST_TEST(e_slice != nullptr && !e_slice->valid);
  BOOST_TEST_EQ(e_slice->diagnostic_code, "invalid_manifest");

  const auto* e_shadow = find_cat("shadow-me");
  BOOST_TEST(e_shadow != nullptr);
  BOOST_TEST(e_shadow->root == SkinRootKind::User);
  BOOST_TEST(!e_shadow->shared);
  BOOST_TEST(!e_shadow->valid);
  BOOST_TEST_EQ(e_shadow->diagnostic_code, "invalid_manifest");

  // skin.apply MUST reject all three without invoking deploy callback!
  int deploy_calls = 0;
  std::vector<std::pair<std::wstring, hare::SkinFields>> sent;
  hare::SkinPanelHostCallbacks cb;
  cb.user_dir = user_dir;
  cb.shared_dir = shared_dir;
  cb.synchronous_workers_for_test = true;
  cb.post_message = [&](const std::wstring& raw) {
    std::wstring v;
    hare::SkinFields f;
    constexpr size_t kLimit = 1024u * 1024u;
    BOOST_TEST(hare::ParseSkinMessageStrict(raw, &v, &f, nullptr, kLimit, kLimit));
    sent.emplace_back(std::move(v), std::move(f));
  };
  cb.run_deploy_skin = [&](const std::string&, const FileHashSnapshot&) {
    ++deploy_calls;
    SkinDeployResult r;
    r.status = SkinDeployStatus::kOk;
    return r;
  };
  hare::SkinPanelController ctrl(std::move(cb));

  for (const wchar_t* bad_id : {L"corrupt-img", L"bad-slice", L"shadow-me"}) {
    sent.clear();
    ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"skin.apply", {{L"request", L"1"}, {L"id", bad_id}, {L"save", L"0"}}));
    BOOST_TEST(!sent.empty());
    BOOST_TEST(sent.back().first == L"skin.result");
    BOOST_TEST(sent.back().second.at(L"ok") == L"0");
    BOOST_TEST(sent.back().second.at(L"code") == L"skin_invalid_draft");
  }
  BOOST_TEST_EQ(deploy_calls, 0);
}

void TestP213StaleRevisionRejectionAndImportPreservesEdits() {
  const fs::path base =
      FixtureRoot() / (L"reg-p213-" + std::to_wstring(GetTickCount64()));
  const fs::path user_dir = base / L"user";
  const fs::path shared_dir = base / L"shared";
  const auto bg1 = MakeTestPngBytes(80, 60, 0x30, 0x40, 0x50, 0xFF);
  const auto bg2 = MakeTestPngBytes(80, 60, 0x80, 0x20, 0x60, 0xFF);
  const fs::path skin_dir = user_dir / L"skins" / L"rev-test";
  WriteBinaryFile(skin_dir / L"skin.yaml",
                  "version: 1\nname: OrigName\nbackground:\n  image: bg.png\n");
  WriteBinaryFile(skin_dir / L"bg.png",
                  std::string(reinterpret_cast<const char*>(bg1.data()), bg1.size()));
  const fs::path new_bg_path = base / L"replacement.png";
  WriteBinaryFile(new_bg_path,
                  std::string(reinterpret_cast<const char*>(bg2.data()), bg2.size()));

  std::vector<std::pair<std::wstring, hare::SkinFields>> sent;
  std::vector<std::function<void()>> ui_queue;
  bool busy = false;
  int deploy_calls = 0;
  auto flush = [&]() {
    while (!ui_queue.empty()) {
      auto batch = std::move(ui_queue);
      ui_queue.clear();
      for (auto& fn : batch)
        fn();
    }
  };
  auto find_last = [&](const wchar_t* verb) -> const hare::SkinFields* {
    for (auto it = sent.rbegin(); it != sent.rend(); ++it) {
      if (it->first == verb)
        return &it->second;
    }
    return nullptr;
  };

  hare::SkinPanelHostCallbacks cb;
  cb.user_dir = user_dir;
  cb.shared_dir = shared_dir;
  cb.synchronous_workers_for_test = true;
  cb.post_message = [&](const std::wstring& raw) {
    std::wstring v;
    hare::SkinFields f;
    constexpr size_t kLimit = 1024u * 1024u;
    BOOST_TEST(hare::ParseSkinMessageStrict(raw, &v, &f, nullptr, kLimit, kLimit));
    sent.emplace_back(std::move(v), std::move(f));
  };
  cb.post_ui_task = [&](std::function<void()> fn) -> bool {
    ui_queue.push_back(std::move(fn));
    return true;
  };
  cb.is_host_busy = [&]() { return busy; };
  cb.set_host_busy = [&](bool on) { busy = on; };
  cb.run_deploy_skin = [&](const std::string&, const FileHashSnapshot&) {
    ++deploy_calls;
    SkinDeployResult r;
    r.status = SkinDeployStatus::kOk;
    r.new_file_hash = 0x7777ULL;
    return r;
  };
  cb.get_window_dpi = []() { return 96u; };

  hare::SkinPanelController ctrl(std::move(cb));
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.open", {{L"request", L"1"}, {L"id", L"rev-test"}}));
  const std::wstring did = find_last(L"skin.draft")->at(L"draft");

  // Advance revision to 3 with edited name via preview
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.preview",
      {{L"request", L"2"}, {L"draft", did}, {L"revision", L"3"}, {L"name", L"Edited Name"}}));
  flush();

  // Stale revision 2 MUST be rejected on save, discard, and replace-mode import!
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.save", {{L"request", L"3"}, {L"draft", did}, {L"revision", L"2"}}));
  BOOST_TEST(find_last(L"skin.result")->at(L"code") == L"skin_protocol_error");

  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.discard", {{L"request", L"4"}, {L"draft", did}, {L"revision", L"2"}}));
  BOOST_TEST(find_last(L"skin.result")->at(L"code") == L"skin_protocol_error");
  BOOST_TEST(ctrl.HasActiveDraft());

  sent.clear();
  ctrl.HandleMessage(
      hare::EncodeSkinMessage(L"skin.import",
                              {{L"request", L"5"},
                               {L"source", L"drop"},
                               {L"mode", L"background"},
                               {L"variant", L"light"},
                               {L"draft", did},
                               {L"revision", L"2"}}),
      {new_bg_path}, true);
  BOOST_TEST(find_last(L"skin.result")->at(L"code") == L"skin_protocol_error");

  // Editor standalone skin.apply (save=0) rejects stale revision 2 and accepts matching revision 3!
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.apply",
      {{L"request", L"55"},
       {L"id", L"rev-test"},
       {L"save", L"0"},
       {L"draft", did},
       {L"revision", L"2"}}));
  BOOST_TEST(find_last(L"skin.result")->at(L"code") == L"skin_protocol_error");
  BOOST_TEST_EQ(deploy_calls, 0);

  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.apply",
      {{L"request", L"56"},
       {L"id", L"rev-test"},
       {L"save", L"0"},
       {L"draft", did},
       {L"revision", L"3"}}));
  flush();
  BOOST_TEST(find_last(L"skin.result")->at(L"ok") == L"1");
  BOOST_TEST_EQ(deploy_calls, 1);

  // Current revision 3 replace-mode import succeeds & preserves edited name + dirty=1!
  sent.clear();
  ctrl.HandleMessage(
      hare::EncodeSkinMessage(L"skin.import",
                              {{L"request", L"6"},
                               {L"source", L"drop"},
                               {L"mode", L"background"},
                               {L"variant", L"light"},
                               {L"draft", did},
                               {L"revision", L"3"}}),
      {new_bg_path}, true);
  flush();
  const auto* imp_draft = find_last(L"skin.draft");
  BOOST_TEST(imp_draft != nullptr);
  BOOST_TEST(imp_draft->at(L"name") == L"Edited Name");
  BOOST_TEST(imp_draft->at(L"dirty") == L"1");
  BOOST_TEST(imp_draft->at(L"imported_mode") == L"background");
  BOOST_TEST(!imp_draft->at(L"imported_asset").empty());

  // Save echoes matching revision so page only clears dirty when revision matches!
  const std::wstring rev_after_imp = imp_draft->at(L"revision");
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.save",
      {{L"request", L"7"}, {L"draft", did}, {L"revision", rev_after_imp}}));
  flush();
  const auto* save_res = find_last(L"skin.result");
  BOOST_TEST(save_res != nullptr && save_res->at(L"ok") == L"1");
  BOOST_TEST(save_res->at(L"revision") == rev_after_imp);
}

void TestP214NeedsApplyAndZeroExtraWicDecodes() {
  const fs::path base =
      FixtureRoot() / (L"reg-p214-" + std::to_wstring(GetTickCount64()));
  const fs::path user_dir = base / L"user";
  const fs::path shared_dir = base / L"shared";
  const auto bg_png = MakeTestPngBytes(120, 80, 0x40, 0x60, 0x80, 0xFF);
  const auto sp_png = MakeTestPngBytes(48, 48, 0xC0, 0x40, 0x80, 0xFF);
  const fs::path skin_dir = user_dir / L"skins" / L"active-edit";
  WriteBinaryFile(skin_dir / L"skin.yaml",
                  "version: 1\nname: ActiveEdit\n"
                  "background:\n  image: bg.png\n  mode: nine_slice\n  slice: [10, 10, 10, 10]\n"
                  "sprite:\n  image: sp.png\n  offset: [0, 0]\n");
  WriteBinaryFile(skin_dir / L"bg.png",
                  std::string(reinterpret_cast<const char*>(bg_png.data()), bg_png.size()));
  WriteBinaryFile(skin_dir / L"sp.png",
                  std::string(reinterpret_cast<const char*>(sp_png.data()), sp_png.size()));

  std::vector<std::pair<std::wstring, hare::SkinFields>> sent;
  std::vector<std::function<void()>> ui_queue;
  bool busy = false;
  std::string active_id = "active-edit";
  SkinDeployStatus next_deploy_status = SkinDeployStatus::kOk;
  auto flush = [&]() {
    while (!ui_queue.empty()) {
      auto batch = std::move(ui_queue);
      ui_queue.clear();
      for (auto& fn : batch)
        fn();
    }
  };
  auto find_last = [&](const wchar_t* verb) -> const hare::SkinFields* {
    for (auto it = sent.rbegin(); it != sent.rend(); ++it) {
      if (it->first == verb)
        return &it->second;
    }
    return nullptr;
  };

  hare::SkinPanelHostCallbacks cb;
  cb.user_dir = user_dir;
  cb.shared_dir = shared_dir;
  cb.synchronous_workers_for_test = true;
  cb.post_message = [&](const std::wstring& raw) {
    std::wstring v;
    hare::SkinFields f;
    constexpr size_t kLimit = 1024u * 1024u;
    BOOST_TEST(hare::ParseSkinMessageStrict(raw, &v, &f, nullptr, kLimit, kLimit));
    sent.emplace_back(std::move(v), std::move(f));
  };
  cb.post_ui_task = [&](std::function<void()> fn) -> bool {
    ui_queue.push_back(std::move(fn));
    return true;
  };
  cb.is_host_busy = [&]() { return busy; };
  cb.set_host_busy = [&](bool on) { busy = on; };
  cb.read_active_skin_id = [&]() { return active_id; };
  cb.run_deploy_skin = [&](const std::string& target, const FileHashSnapshot&) {
    active_id = target;
    SkinDeployResult r;
    r.status = next_deploy_status;
    r.new_file_hash = 0x55AAULL;
    return r;
  };
  cb.get_window_dpi = []() { return 96u; };

  hare::SkinPanelController ctrl(std::move(cb));

  // (a) Fresh controller opening an already-active skin MUST report
  // needs_apply=1 (applied_revision=0 across restarts so a prior Save-only can
  // still be applied!).
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.open", {{L"request", L"1"}, {L"id", L"active-edit"}}));
  const auto* open_d = find_last(L"skin.draft");
  BOOST_TEST(open_d != nullptr);
  BOOST_TEST(open_d->at(L"active") == L"1");
  BOOST_TEST(open_d->at(L"applied_revision") == L"0");
  BOOST_TEST(open_d->at(L"needs_apply") == L"1");
  const std::wstring did = open_d->at(L"draft");

  // (b) kSavedPendingReload MUST keep needs_apply=1 and NOT update applied_revision!
  next_deploy_status = SkinDeployStatus::kSavedPendingReload;
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.apply",
      {{L"request", L"20"},
       {L"id", L"active-edit"},
       {L"save", L"0"},
       {L"draft", did},
       {L"revision", L"1"}}));
  flush();
  const auto* pending_app = find_last(L"skin.result");
  BOOST_TEST(pending_app != nullptr && pending_app->at(L"ok") == L"1");
  BOOST_TEST(pending_app->at(L"needs_apply") == L"1");
  BOOST_TEST_EQ(ctrl.AppliedSkinRevision(), 0u);

  // (c) Confirmed kOk apply sets needs_apply=0 until a subsequent save!
  next_deploy_status = SkinDeployStatus::kOk;
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.apply",
      {{L"request", L"21"},
       {L"id", L"active-edit"},
       {L"save", L"0"},
       {L"draft", did},
       {L"revision", L"1"}}));
  flush();
  const auto* ok_app = find_last(L"skin.result");
  BOOST_TEST(ok_app != nullptr && ok_app->at(L"ok") == L"1");
  BOOST_TEST(ok_app->at(L"needs_apply") == L"0");
  BOOST_TEST(ok_app->at(L"saved_revision") == ok_app->at(L"applied_revision"));
  BOOST_TEST(ctrl.AppliedSkinRevision() != 0u);

  // (d) Preview drag frames changing offset and 9-slice trigger ZERO extra WIC decodes!
  ctrl.ResetPreviewCounters();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.preview",
      {{L"request", L"2"}, {L"draft", did}, {L"revision", L"2"}, {L"l_sp_ox", L"5"}}));
  flush();
  const uint64_t decodes_after_first = ctrl.PreviewSourceCounters().wic_decodes;
  BOOST_TEST_EQ(decodes_after_first, 2u);

  for (int step = 1; step <= 4; ++step) {
    ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"skin.preview",
        {{L"request", std::to_wstring(2 + step)},
         {L"draft", did},
         {L"revision", std::to_wstring(2 + step)},
         {L"l_sp_ox", std::to_wstring(5 + step * 4)},
         {L"l_bg_sl", std::to_wstring(10 + step)}}));
    flush();
  }
  BOOST_TEST_EQ(ctrl.PreviewSourceCounters().wic_decodes, decodes_after_first);

  // Save geometry changes to active skin without applying -> needs_apply=1 again!
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.save",
      {{L"request", L"10"}, {L"draft", did}, {L"revision", L"7"}, {L"l_sp_ox", L"40"}}));
  flush();
  const auto* save_r = find_last(L"skin.result");
  BOOST_TEST(save_r != nullptr && save_r->at(L"ok") == L"1");
  BOOST_TEST(save_r->at(L"needs_apply") == L"1");
  BOOST_TEST(save_r->at(L"saved_revision") != save_r->at(L"applied_revision"));

  // Re-applying with kOk clears needs_apply back to 0!
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.apply",
      {{L"request", L"11"},
       {L"id", L"active-edit"},
       {L"save", L"0"},
       {L"draft", did},
       {L"revision", L"7"}}));
  flush();
  const auto* app_r = find_last(L"skin.result");
  BOOST_TEST(app_r != nullptr && app_r->at(L"ok") == L"1");
  BOOST_TEST(app_r->at(L"needs_apply") == L"0");
  BOOST_TEST(app_r->at(L"saved_revision") == app_r->at(L"applied_revision"));
}

// ---------------------------------------------------------------------------
// Wave A tests: extended manifest, IPC wire v2, pure-WIC APNG core & cache
// ---------------------------------------------------------------------------
void TestWaveAExtendedManifestAndLimits() {
  // 1) Full extended manifest: repeat_x/y, preedit_background, 4 sprites,
  //    all 21 layout fields + layout.rows, dark clearing sprites via []
  const std::string ext_yaml =
      "version: 1\n"
      "name: \"WaveA Full\"\n"
      "author: \"Tester\"\n"
      "background:\n"
      "  image: \"bg.png\"\n"
      "  mode: nine_slice\n"
      "  repeat_x: tile\n"
      "  repeat_y: stretch\n"
      "  slice: [65, 136, 280, 22]\n"
      "  padding: [46, 94, 270, 512]\n"
      "preedit_background:\n"
      "  image: \"pbg.png\"\n"
      "  mode: nine_slice\n"
      "  repeat_x: stretch\n"
      "  repeat_y: tile\n"
      "  slice: [8, 8, 8, 8]\n"
      "  padding: [4, 4, 4, 4]\n"
      "sprites:\n"
      "  - image: \"s1.png\"\n"
      "    anchor: top_right\n"
      "    pivot: top_right\n"
      "    offset: [0, 0]\n"
      "    scale: 1.0\n"
      "    z_order: foreground\n"
      "  - image: \"s2.png\"\n"
      "    anchor: bottom_left\n"
      "    pivot: center\n"
      "    offset: [-10, 20]\n"
      "    scale: 0.5\n"
      "    z_order: behind_text\n"
      "  - image: \"s3.png\"\n"
      "  - image: \"s4.png\"\n"
      "colors:\n"
      "  color_format: abgr\n"
      "  text_color: \"0xFF5C2E2E\"\n"
      "layout:\n"
      "  inline_preedit: false\n"
      "  horizontal: true\n"
      "  spacing: 22\n"
      "  candidate_spacing: 25\n"
      "  hilite_spacing: 0\n"
      "  margin_x: 12\n"
      "  margin_y: 8\n"
      "  hilite_padding_x: 4\n"
      "  hilite_padding_y: 2\n"
      "  min_width: 352\n"
      "  min_height: 164\n"
      "  border: 0\n"
      "  round_corner: 0\n"
      "  round_corner_ex: 0\n"
      "  shadow_radius: 0\n"
      "  font_face: \"Arial:0000:007f,幼圆\"\n"
      "  font_point: 12\n"
      "  label_format: \"%s.\"\n"
      "  separator_color: \"0xFF112233\"\n"
      "  separator_left: 16\n"
      "  separator_right: 24\n"
      "  rows:\n"
      "    preedit_margins: [94, 0, 48, 39]\n"
      "    candidate_margins: [22, 14, 46, 0]\n"
      "    font_size_px: 16\n"
      "dark:\n"
      "  background:\n"
      "    repeat_y: tile\n"
      "  sprites: []\n"
      "  layout:\n"
      "    font_point: 14\n";

  SkinManifest m;
  std::string err;
  BOOST_TEST(ParseSkinManifestYaml(ext_yaml, "wave-a-full", &m, &err));
  BOOST_TEST(m.light.background_repeat_x == SkinBgRepeat::Tile);
  BOOST_TEST(m.light.background_repeat_y == SkinBgRepeat::Stretch);
  BOOST_TEST(m.light.background_padding == (SkinInsets{46, 94, 270, 512}));
  BOOST_TEST(m.light.has_preedit_background());
  BOOST_TEST(m.light.preedit_background.image == L"pbg.png");
  BOOST_TEST(m.light.preedit_background.repeat_y == SkinBgRepeat::Tile);
  BOOST_TEST_EQ(m.light.sprites.size(), 4u);
  BOOST_TEST(m.light.sprites[0].image == L"s1.png");
  BOOST_TEST(m.light.sprites[3].image == L"s4.png");
  BOOST_TEST_EQ(m.light.layout.mask, kSkinLayoutAllMask);
  BOOST_TEST(!m.light.layout.inline_preedit);
  BOOST_TEST(m.light.layout.horizontal);
  BOOST_TEST_EQ(m.light.layout.spacing, 22);
  BOOST_TEST_EQ(m.light.layout.candidate_spacing, 25);
  BOOST_TEST(m.light.layout.font_face == L"Arial:0000:007f,幼圆");
  BOOST_TEST_EQ(m.light.layout.font_point, 12);
  BOOST_TEST(m.light.layout.label_format == L"%s.");
  BOOST_TEST_EQ(m.light.layout.separator_color, 0xFF112233u);
  BOOST_TEST_EQ(m.light.layout.separator_left, 16);
  BOOST_TEST_EQ(m.light.layout.separator_right, 24);
  BOOST_TEST(m.light.layout.rows.present);
  // Sogou [top, bottom, left, right] -> SkinInsets{left, top, right, bottom}
  BOOST_TEST(m.light.layout.rows.preedit_margins ==
             (SkinInsets{48, 94, 39, 0}));
  BOOST_TEST(m.light.layout.rows.candidate_margins ==
             (SkinInsets{46, 22, 0, 14}));
  BOOST_TEST_EQ(m.light.layout.rows.font_size_px, 16);

  // Dark inherited everything except overrides; explicit sprites: [] cleared light sprites!
  BOOST_TEST(m.dark.background_repeat_x == SkinBgRepeat::Tile);
  BOOST_TEST(m.dark.background_repeat_y == SkinBgRepeat::Tile);
  BOOST_TEST(m.dark.sprites.empty());
  BOOST_TEST(m.dark.has_preedit_background());
  BOOST_TEST_EQ(m.dark.layout.font_point, 14);
  BOOST_TEST(m.dark.layout.rows == m.light.layout.rows);

  // Round-trip through SerializeSkinDraftYaml -> ParseSkinManifestYaml
  SkinDraft draft;
  draft.skin_id = "wave-a-full";
  draft.name = m.name;
  draft.author = m.author;
  draft.light = m.light;
  draft.dark = m.dark;
  draft.has_dark_override = true;
  auto add_dummy_asset = [&](const std::wstring& fname, uint32_t w, uint32_t h) {
    SkinDraftAsset a;
    a.asset_id = "a-" + std::to_string(draft.assets.size() + 1);
    a.filename = fname;
    a.width = w;
    a.height = h;
    draft.assets.push_back(std::move(a));
  };
  add_dummy_asset(L"bg.png", 352, 164);
  add_dummy_asset(L"pbg.png", 100, 40);
  add_dummy_asset(L"s1.png", 64, 64);
  add_dummy_asset(L"s2.png", 64, 64);
  add_dummy_asset(L"s3.png", 64, 64);
  add_dummy_asset(L"s4.png", 64, 64);

  std::string serialized;
  BOOST_TEST(SerializeSkinDraftYaml(draft, &serialized, &err));
  SkinManifest reparsed;
  BOOST_TEST(ParseSkinManifestYaml(serialized, "wave-a-full", &reparsed, &err));
  BOOST_TEST(reparsed.light == m.light);
  BOOST_TEST(reparsed.dark == m.dark);

  // 2) Rejections: sprite + sprites conflict, 5 sprites, empty light sprites,
  //    label_format injection, bad font_face, padding 513, bad repeat, bad rows
  SkinManifest bad;
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nsprite:\n  image: \"a.png\"\nsprites:\n  - image: \"b.png\"\n",
      "bad-both", &bad));
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nbackground:\n  image: \"bg.png\"\nsprites: []\n",
      "bad-empty-light", &bad));
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nsprites:\n"
      "  - image: \"a.png\"\n  - image: \"b.png\"\n  - image: \"c.png\"\n"
      "  - image: \"d.png\"\n  - image: \"e.png\"\n",
      "bad-5-sprites", &bad));
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nbackground:\n  image: \"bg.png\"\n  repeat_x: mirror\n",
      "bad-rep", &bad));
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nbackground:\n  image: \"bg.png\"\n  padding: [0, 0, 513, 0]\n",
      "bad-pad513", &bad));

  // Strict label_format checks
  BOOST_TEST(IsValidSkinLabelFormat(L"%s."));
  BOOST_TEST(IsValidSkinLabelFormat(L"[%s]"));
  BOOST_TEST(IsValidSkinLabelFormat(L"%% %s %%"));
  BOOST_TEST(!IsValidSkinLabelFormat(L""));
  BOOST_TEST(!IsValidSkinLabelFormat(L"abc"));
  BOOST_TEST(!IsValidSkinLabelFormat(L"%n"));
  BOOST_TEST(!IsValidSkinLabelFormat(L"%d"));
  BOOST_TEST(!IsValidSkinLabelFormat(L"%ls"));
  BOOST_TEST(!IsValidSkinLabelFormat(L"%1$s"));
  BOOST_TEST(!IsValidSkinLabelFormat(L"%s%s"));
  BOOST_TEST(!IsValidSkinLabelFormat(L"%s%"));
  BOOST_TEST(!IsValidSkinLabelFormat(std::wstring(31, L'a') + L"%s"));  // 33 > 32
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nbackground:\n  image: \"bg.png\"\nlayout:\n  label_format: \"%n\"\n",
      "bad-fmt-n", &bad));
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nbackground:\n  image: \"bg.png\"\nlayout:\n  label_format: \"%s%s\"\n",
      "bad-fmt-2s", &bad));

  // Strict font_face & font_point checks
  BOOST_TEST(IsValidSkinFontFace(L"Arial:0000:007f,幼圆"));
  BOOST_TEST(!IsValidSkinFontFace(L""));
  BOOST_TEST(!IsValidSkinFontFace(L",Arial"));
  BOOST_TEST(!IsValidSkinFontFace(L"Arial,"));
  BOOST_TEST(!IsValidSkinFontFace(L"Arial\nSimHei"));
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nbackground:\n  image: \"bg.png\"\nlayout:\n  font_point: 0\n",
      "bad-fp0", &bad));
  BOOST_TEST(!ParseSkinManifestYaml(
      "version: 1\nbackground:\n  image: \"bg.png\"\nlayout:\n  font_point: 97\n",
      "bad-fp97", &bad));

  // 3) Manifest 512-scalar ceiling vs general 256-scalar ceiling!
  // Build a valid manifest with ~300 scalars (> 256, <= 512) using two full
  // variants + 4 sprites + all colors + full layout.
  std::ostringstream big_manifest;
  big_manifest << "version: 1\nname: \"Big\"\nauthor: \"A\"\n";
  auto emit_full_variant = [&](const char* ind) {
    big_manifest << ind << "background:\n"
                 << ind << "  image: \"bg.png\"\n"
                 << ind << "  mode: nine_slice\n"
                 << ind << "  repeat_x: tile\n"
                 << ind << "  repeat_y: tile\n"
                 << ind << "  slice: [1, 2, 3, 4]\n"
                 << ind << "  padding: [5, 6, 7, 8]\n"
                 << ind << "preedit_background:\n"
                 << ind << "  image: \"pbg.png\"\n"
                 << ind << "  mode: nine_slice\n"
                 << ind << "  slice: [1, 1, 1, 1]\n"
                 << ind << "  padding: [2, 2, 2, 2]\n"
                 << ind << "sprites:\n";
    for (int i = 0; i < 4; ++i) {
      big_manifest << ind << "  - image: \"s" << i << ".png\"\n"
                   << ind << "    anchor: top_right\n"
                   << ind << "    pivot: bottom_left\n"
                   << ind << "    offset: [1, 2]\n"
                   << ind << "    scale: 1.0\n"
                   << ind << "    z_order: foreground\n";
    }
    big_manifest << ind << "colors:\n"
                 << ind << "  color_format: abgr\n";
    for (const auto& ck : GetColorKeys()) {
      big_manifest << ind << "  " << ck << ": \"0xFF112233\"\n";
    }
    big_manifest << ind << "layout:\n"
                 << ind << "  inline_preedit: false\n"
                 << ind << "  horizontal: true\n"
                 << ind << "  spacing: 10\n"
                 << ind << "  candidate_spacing: 20\n"
                 << ind << "  hilite_spacing: 0\n"
                 << ind << "  margin_x: 1\n"
                 << ind << "  margin_y: 2\n"
                 << ind << "  hilite_padding_x: 3\n"
                 << ind << "  hilite_padding_y: 4\n"
                 << ind << "  min_width: 100\n"
                 << ind << "  min_height: 50\n"
                 << ind << "  border: 0\n"
                 << ind << "  round_corner: 0\n"
                 << ind << "  round_corner_ex: 0\n"
                 << ind << "  shadow_radius: 0\n"
                 << ind << "  font_face: \"Arial\"\n"
                 << ind << "  font_point: 12\n"
                 << ind << "  label_format: \"%s.\"\n"
                 << ind << "  separator_color: \"0xFF000000\"\n"
                 << ind << "  separator_left: 5\n"
                 << ind << "  separator_right: 5\n"
                 << ind << "  rows:\n"
                 << ind << "    preedit_margins: [1, 2, 3, 4]\n"
                 << ind << "    candidate_margins: [5, 6, 7, 8]\n"
                 << ind << "    font_size_px: 16\n";
  };
  emit_full_variant("");
  big_manifest << "dark:\n";
  emit_full_variant("  ");
  // Add an ignored forward-compatible v1 sequence so total scalar count sits
  // strictly between 256 (general YAML limit) and 512 (manifest limit).
  big_manifest << "extra_meta: [";
  for (int i = 0; i < 80; ++i) {
    if (i > 0)
      big_manifest << ",";
    big_manifest << i;
  }
  big_manifest << "]\n";

  const std::string big_str = big_manifest.str();
  // General YAML limit (256 scalars) MUST reject this large document,
  // while ParseSkinManifestYaml (512 scalars) MUST accept it!
  {
    SkinYamlNode root;
    SkinYamlError yerr = SkinYamlError::kOk;
    BOOST_TEST(!ParseSkinYamlDocument(big_str, SkinYamlLimits{}, &root, &yerr));
    BOOST_TEST(yerr == SkinYamlError::kMaxScalarsExceeded);
  }
  {
    SkinManifest big_m;
    BOOST_TEST(ParseSkinManifestYaml(big_str, "big-manifest", &big_m, &err));
    BOOST_TEST_EQ(big_m.light.sprites.size(), 4u);
    BOOST_TEST_EQ(big_m.dark.sprites.size(), 4u);
  }
}

void TestWaveAExtendedWireProtocolV2() {
  // 1) Ordinary v1 skin MUST still emit "1|..."
  {
    const SkinStyle v1 = MakeSampleFullSkin();
    std::wstring wire;
    BOOST_TEST(EncodeSkinWireRecord(std::make_shared<const SkinStyle>(v1), &wire));
    BOOST_TEST(wire.size() >= 2 && wire[0] == L'1' && wire[1] == L'|');
    SkinStylePtr decoded;
    BOOST_TEST(DecodeSkinWireRecord(wire, &decoded) ==
               SkinWireDecodeStatus::kSkin);
    BOOST_TEST(decoded && *decoded == v1);
  }

  // 2) Worst-case extended skin: 64-char skin_id, 2 backgrounds with 128-unit
  //    CJK filenames + Tile repeat, 4 sprites with 128-unit CJK filenames, all
  //    22 colors, ALL 21 layout fields with 128-unit font_face & 32-unit
  //    label_format + rows. Must fit <= 3070 decoded bytes & <= 4096 wchars!
  SkinStyle worst;
  worst.version = kSkinFormatVersion;
  worst.root = SkinRootKind::Shared;
  worst.skin_id = std::string(kSkinIdMaxLength, 'a');
  worst.variant = SkinVariant::Dark;
  worst.revision = 0x123456789ABCDEF0ULL;

  auto make_max_cjk_name = [](wchar_t tag) {
    std::wstring n(kSkinAssetFilenameMaxUnits - 5, L'初');
    n.push_back(tag);
    n.append(L".png");
    return n;
  };

  worst.has_background = true;
  worst.background.asset = {worst.root, worst.skin_id, make_max_cjk_name(L'0'),
                            400, 200, 100000, 0x1111ULL};
  worst.background.mode = SkinBgMode::NineSlice;
  worst.background.repeat_x = SkinBgRepeat::Tile;
  worst.background.repeat_y = SkinBgRepeat::Tile;
  worst.background.slice = {65, 136, 280, 22};
  worst.background.padding = {46, 94, 512, 14};

  worst.has_preedit_background = true;
  worst.preedit_background.asset = {worst.root, worst.skin_id,
                                    make_max_cjk_name(L'1'), 300, 80, 50000,
                                    0x2222ULL};
  worst.preedit_background.mode = SkinBgMode::NineSlice;
  worst.preedit_background.repeat_x = SkinBgRepeat::Tile;
  worst.preedit_background.repeat_y = SkinBgRepeat::Stretch;
  worst.preedit_background.slice = {10, 10, 10, 10};
  worst.preedit_background.padding = {12, 8, 12, 8};

  for (int i = 0; i < 4; ++i) {
    SkinSprite sp;
    sp.asset = {worst.root, worst.skin_id,
                make_max_cjk_name(static_cast<wchar_t>(L'2' + i)), 181, 154,
                786852, 0x3333ULL + i};
    sp.anchor = static_cast<SkinAnchor>(i);
    sp.pivot = static_cast<SkinAnchor>(8 - i);
    sp.offset_x = -4096 + i * 1000;
    sp.offset_y = 4096 - i * 1000;
    sp.scale_thousandths = 50 + i * 1000;
    sp.z_order = (i % 2 == 0) ? SkinSpriteZOrder::Foreground
                              : SkinSpriteZOrder::BehindText;
    worst.sprites.push_back(std::move(sp));
  }

  worst.color_mask = kSkinColorAllMask;
  for (size_t i = 0; i < kSkinColorCount; ++i) {
    worst.colors[i] = 0xFF000000u | static_cast<uint32_t>(i * 0x010203u);
  }

  auto& l = worst.layout;
  l.mask = kSkinLayoutAllMask;
  l.inline_preedit = false;
  l.horizontal = true;
  l.spacing = 512;
  l.candidate_spacing = 25;
  l.hilite_spacing = 12;
  l.margin_x = 512;
  l.margin_y = 512;
  l.hilite_padding_x = 64;
  l.hilite_padding_y = 32;
  l.min_width = 4096;
  l.min_height = 4096;
  l.border = 256;
  l.round_corner = 256;
  l.round_corner_ex = 256;
  l.shadow_radius = 256;
  l.font_face = std::wstring(kSkinLayoutFontFaceMaxUnits, L'幼');
  l.font_point = 96;
  l.label_format = std::wstring(kSkinLayoutLabelFormatMaxUnits - 2, L'x') + L"%s";
  l.separator_color = 0x80ABCDEFu;
  l.separator_left = 512;
  l.separator_right = 512;
  l.rows.present = true;
  l.rows.preedit_margins = {48, 94, 39, 0};
  l.rows.candidate_margins = {46, 22, 0, 14};
  l.rows.font_size_px = 128;

  BOOST_TEST(IsValidSkinStyle(worst));

  const SkinStylePtr worst_ptr = std::make_shared<const SkinStyle>(worst);
  std::wstring wire_v2;
  BOOST_TEST(EncodeSkinWireRecord(worst_ptr, &wire_v2));
  BOOST_TEST(wire_v2.size() >= 2 && wire_v2[0] == L'2' && wire_v2[1] == L'|');
  BOOST_TEST(wire_v2.size() <= kSkinWireMaxLength);

  // Check decoded byte count <= 3070
  std::vector<uint8_t> raw_v2;
  std::string b64_ascii;
  b64_ascii.reserve(wire_v2.size() - 2);
  for (size_t i = 2; i < wire_v2.size(); ++i)
    b64_ascii.push_back(static_cast<char>(wire_v2[i]));
  BOOST_TEST(hare::DecodeBase64Url(b64_ascii, &raw_v2));
  BOOST_TEST(raw_v2.size() <= kSkinWireV2MaxDecodedBytes);

  SkinStylePtr decoded_worst;
  BOOST_TEST(DecodeSkinWireRecord(wire_v2, &decoded_worst) ==
             SkinWireDecodeStatus::kSkin);
  BOOST_TEST(decoded_worst && *decoded_worst == worst);

  // 3) Corrupt v2 rejections
  SkinStylePtr bad_out;
  BOOST_TEST(DecodeSkinWireRecord(L"2|", &bad_out) ==
             SkinWireDecodeStatus::kInvalid);
  BOOST_TEST(DecodeSkinWireRecord(L"2|A", &bad_out) ==
             SkinWireDecodeStatus::kInvalid);  // len % 4 == 1
  BOOST_TEST(DecodeSkinWireRecord(L"2|AAAA=", &bad_out) ==
             SkinWireDecodeStatus::kInvalid);  // padding forbidden
  BOOST_TEST(DecodeSkinWireRecord(L"2|AB+/", &bad_out) ==
             SkinWireDecodeStatus::kInvalid);  // non-base64url chars
  // Non-canonical trailing bits (2-char Base64URL with low 4 bits non-zero)
  BOOST_TEST(DecodeSkinWireRecord(L"2|AB", &bad_out) ==
             SkinWireDecodeStatus::kInvalid);
  // Trailing extra byte appended to valid v2 payload
  {
    std::vector<uint8_t> trailing = raw_v2;
    trailing.push_back(0x00);
    std::string enc = hare::EncodeBase64Url(trailing.data(), trailing.size());
    std::wstring w = L"2|" + std::wstring(enc.begin(), enc.end());
    BOOST_TEST(DecodeSkinWireRecord(w, &bad_out) ==
               SkinWireDecodeStatus::kInvalid);
  }
  // Unknown bg_flags bit (offset: 1 root + 1 variant + 8 rev + 1 id_len + 64 id = 75)
  {
    std::vector<uint8_t> bad_flags = raw_v2;
    bad_flags[75] |= 0x80u;
    std::string enc = hare::EncodeBase64Url(bad_flags.data(), bad_flags.size());
    std::wstring w = L"2|" + std::wstring(enc.begin(), enc.end());
    BOOST_TEST(DecodeSkinWireRecord(w, &bad_out) ==
               SkinWireDecodeStatus::kInvalid);
  }
  // Oversized decoded payload (3071 bytes -> > 3070 cap)
  {
    std::vector<uint8_t> huge(kSkinWireV2MaxDecodedBytes + 1, 0);
    std::string enc = hare::EncodeBase64Url(huge.data(), huge.size());
    std::wstring w = L"2|" + std::wstring(enc.begin(), enc.end());
    BOOST_TEST(DecodeSkinWireRecord(w, &bad_out) ==
               SkinWireDecodeStatus::kInvalid);
  }

  // 4) Overflow fallback with v2 never truncates candidates
  {
    std::vector<const char*> actions = {"ctx", "style"};
    std::wstring body = L"ctx.preedit=";
    const size_t base_overhead = ComputeResponseLengthWchars(actions, body);
    const size_t pad = kSkinPipeResponseCapacityWchars - base_overhead - 100;
    body.append(pad, L'Z');
    body.push_back(L'\n');
    const std::wstring orig_body = body;

    const auto res = TryAppendSkinResponseAction(
        actions, body, worst_ptr, kSkinPipeResponseCapacityWchars);
    BOOST_TEST(res == SkinResponseAppendResult::kAppendedClear);
    BOOST_TEST(body.compare(0, orig_body.size(), orig_body) == 0);
    BOOST_TEST(body.substr(orig_body.size()) == L"skin=0\n");
  }

  // 5) Boost UIStyle archive MUST remain byte-identical with extended v2 skin!
  {
    UIStyle plain;
    plain.font_face = L"Microsoft YaHei";
    plain.font_point = 14;
    UIStyle with_ext = plain;
    with_ext.skin = worst_ptr;

    std::wostringstream s1;
    {
      boost::archive::text_woarchive oa(s1);
      oa << plain;
    }
    std::wostringstream s2;
    {
      boost::archive::text_woarchive oa(s2);
      oa << with_ext;
    }
    BOOST_TEST(s1.str() == s2.str());

    // ResponseParser end-to-end with v2 record and invalid v2 degradation
    std::wstring commit;
    Context ctx;
    Status status;
    Config cfg;
    UIStyle client_style;
    std::wstring resp = L"action=style,skin\nstyle=" + s1.str() + L"\nskin=" +
                        wire_v2 + L"\n.\n";
    ResponseParser parser(&commit, &ctx, &status, &cfg, &client_style);
    BOOST_TEST(parser(&resp[0], static_cast<UINT>(resp.size())));
    BOOST_TEST(client_style.skin != nullptr);
    BOOST_TEST(*client_style.skin == worst);

    std::wstring bad_resp =
        L"action=commit,skin\ncommit=测试\nskin=2|INVALID!!!\n.\n";
    ResponseParser parser2(&commit, &ctx, &status, &cfg, &client_style);
    BOOST_TEST(parser2(&bad_resp[0], static_cast<UINT>(bad_resp.size())));
    BOOST_TEST(commit == L"测试");
    BOOST_TEST(client_style.skin == nullptr);
  }
}

namespace {

uint32_t TestCrc32(const char type[4], const uint8_t* data, size_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  auto step = [&](uint8_t b) {
    crc ^= b;
    for (int i = 0; i < 8; ++i)
      crc = (crc & 1u) ? (0xEDB88320u ^ (crc >> 1)) : (crc >> 1);
  };
  for (int i = 0; i < 4; ++i)
    step(static_cast<uint8_t>(type[i]));
  for (size_t i = 0; i < len; ++i)
    step(data[i]);
  return crc ^ 0xFFFFFFFFu;
}

void AppendBE32Test(std::vector<uint8_t>* out, uint32_t v) {
  out->push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
  out->push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
  out->push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
  out->push_back(static_cast<uint8_t>(v & 0xFFu));
}

void AppendBE16Test(std::vector<uint8_t>* out, uint16_t v) {
  out->push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
  out->push_back(static_cast<uint8_t>(v & 0xFFu));
}

void AppendPngChunkTest(std::vector<uint8_t>* out,
                        const char type[4],
                        const uint8_t* data,
                        size_t len) {
  AppendBE32Test(out, static_cast<uint32_t>(len));
  out->insert(out->end(), reinterpret_cast<const uint8_t*>(type),
              reinterpret_cast<const uint8_t*>(type) + 4);
  if (len > 0 && data)
    out->insert(out->end(), data, data + len);
  AppendBE32Test(out, TestCrc32(type, data, len));
}

std::vector<uint8_t> EncodeSolidRgbaPngWic(IWICImagingFactory* wic,
                                           uint32_t w,
                                           uint32_t h,
                                           uint8_t r,
                                           uint8_t g,
                                           uint8_t b,
                                           uint8_t a) {
  std::vector<uint8_t> bgra(static_cast<size_t>(w) * h * 4u);
  for (size_t i = 0; i < bgra.size(); i += 4) {
    bgra[i + 0] = b;
    bgra[i + 1] = g;
    bgra[i + 2] = r;
    bgra[i + 3] = a;
  }
  Microsoft::WRL::ComPtr<IStream> stream;
  BOOST_TEST(SUCCEEDED(
      CreateStreamOnHGlobal(nullptr, TRUE, stream.ReleaseAndGetAddressOf())));
  Microsoft::WRL::ComPtr<IWICBitmapEncoder> enc;
  BOOST_TEST(SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr,
                                          enc.ReleaseAndGetAddressOf())));
  BOOST_TEST(SUCCEEDED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)));
  Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> frame;
  BOOST_TEST(
      SUCCEEDED(enc->CreateNewFrame(frame.ReleaseAndGetAddressOf(), nullptr)));
  BOOST_TEST(SUCCEEDED(frame->Initialize(nullptr)));
  BOOST_TEST(SUCCEEDED(frame->SetSize(w, h)));
  WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
  BOOST_TEST(SUCCEEDED(frame->SetPixelFormat(&fmt)));
  BOOST_TEST(SUCCEEDED(frame->WritePixels(h, w * 4u,
                                          static_cast<UINT>(bgra.size()),
                                          bgra.data())));
  BOOST_TEST(SUCCEEDED(frame->Commit()));
  BOOST_TEST(SUCCEEDED(enc->Commit()));
  STATSTG st{};
  BOOST_TEST(SUCCEEDED(stream->Stat(&st, STATFLAG_NONAME)));
  LARGE_INTEGER zero{};
  BOOST_TEST(SUCCEEDED(stream->Seek(zero, STREAM_SEEK_SET, nullptr)));
  std::vector<uint8_t> png(static_cast<size_t>(st.cbSize.QuadPart));
  ULONG got = 0;
  BOOST_TEST(SUCCEEDED(
      stream->Read(png.data(), static_cast<ULONG>(png.size()), &got)));
  return png;
}

std::vector<uint8_t> ExtractIdatPayload(const std::vector<uint8_t>& png) {
  std::vector<uint8_t> out;
  size_t off = 8;
  while (off + 12 <= png.size()) {
    const uint32_t len = (static_cast<uint32_t>(png[off]) << 24) |
                         (static_cast<uint32_t>(png[off + 1]) << 16) |
                         (static_cast<uint32_t>(png[off + 2]) << 8) |
                         png[off + 3];
    const char* type = reinterpret_cast<const char*>(png.data() + off + 4);
    if (std::memcmp(type, "IDAT", 4) == 0) {
      out.insert(out.end(), png.data() + off + 8, png.data() + off + 8 + len);
    }
    off += 12 + len;
  }
  return out;
}

struct SyntheticFrameSpec {
  uint32_t w = 4;
  uint32_t h = 4;
  uint32_t x = 0;
  uint32_t y = 0;
  uint16_t delay_num = 50;
  uint16_t delay_den = 1000;
  uint8_t dispose_op = 0;
  uint8_t blend_op = 0;
  uint8_t r = 0, g = 0, b = 0, a = 255;
};

std::vector<uint8_t> BuildSyntheticApng(
    IWICImagingFactory* wic,
    uint32_t canvas_w,
    uint32_t canvas_h,
    uint32_t num_plays,
    const std::vector<SyntheticFrameSpec>& frames,
    bool separate_poster = false,
    bool inject_text_chunk = false) {
  static constexpr uint8_t kSig[8] = {0x89, 'P', 'N', 'G',
                                      0x0D, 0x0A, 0x1A, 0x0A};
  std::vector<uint8_t> out(kSig, kSig + 8);

  // IHDR: 8-bit RGBA (color_type = 6)
  std::vector<uint8_t> ihdr;
  AppendBE32Test(&ihdr, canvas_w);
  AppendBE32Test(&ihdr, canvas_h);
  ihdr.push_back(8);  // bit depth
  ihdr.push_back(6);  // RGBA
  ihdr.push_back(0);
  ihdr.push_back(0);
  ihdr.push_back(0);
  AppendPngChunkTest(&out, "IHDR", ihdr.data(), ihdr.size());

  if (inject_text_chunk) {
    const char txt[] = "Comment\0Hello";
    AppendPngChunkTest(&out, "tEXt", reinterpret_cast<const uint8_t*>(txt),
                       sizeof(txt) - 1);
  }

  std::vector<uint8_t> actl;
  AppendBE32Test(&actl, static_cast<uint32_t>(frames.size()));
  AppendBE32Test(&actl, num_plays);
  AppendPngChunkTest(&out, "acTL", actl.data(), actl.size());

  uint32_t seq = 0;
  auto emit_fctl = [&](const SyntheticFrameSpec& f) {
    std::vector<uint8_t> fctl;
    AppendBE32Test(&fctl, seq++);
    AppendBE32Test(&fctl, f.w);
    AppendBE32Test(&fctl, f.h);
    AppendBE32Test(&fctl, f.x);
    AppendBE32Test(&fctl, f.y);
    AppendBE16Test(&fctl, f.delay_num);
    AppendBE16Test(&fctl, f.delay_den);
    fctl.push_back(f.dispose_op);
    fctl.push_back(f.blend_op);
    AppendPngChunkTest(&out, "fcTL", fctl.data(), fctl.size());
  };

  if (separate_poster) {
    auto poster_png =
        EncodeSolidRgbaPngWic(wic, canvas_w, canvas_h, 99, 88, 77, 255);
    auto poster_idat = ExtractIdatPayload(poster_png);
    AppendPngChunkTest(&out, "IDAT", poster_idat.data(), poster_idat.size());
    for (const auto& f : frames) {
      emit_fctl(f);
      auto fpng = EncodeSolidRgbaPngWic(wic, f.w, f.h, f.r, f.g, f.b, f.a);
      auto fdata = ExtractIdatPayload(fpng);
      std::vector<uint8_t> fdat;
      AppendBE32Test(&fdat, seq++);
      fdat.insert(fdat.end(), fdata.begin(), fdata.end());
      AppendPngChunkTest(&out, "fdAT", fdat.data(), fdat.size());
    }
  } else {
    emit_fctl(frames[0]);
    auto f0_png = EncodeSolidRgbaPngWic(wic, frames[0].w, frames[0].h,
                                        frames[0].r, frames[0].g, frames[0].b,
                                        frames[0].a);
    auto f0_idat = ExtractIdatPayload(f0_png);
    AppendPngChunkTest(&out, "IDAT", f0_idat.data(), f0_idat.size());
    for (size_t i = 1; i < frames.size(); ++i) {
      const auto& f = frames[i];
      emit_fctl(f);
      auto fpng = EncodeSolidRgbaPngWic(wic, f.w, f.h, f.r, f.g, f.b, f.a);
      auto fdata = ExtractIdatPayload(fpng);
      std::vector<uint8_t> fdat;
      AppendBE32Test(&fdat, seq++);
      fdat.insert(fdat.end(), fdata.begin(), fdata.end());
      AppendPngChunkTest(&out, "fdAT", fdat.data(), fdat.size());
    }
  }

  AppendPngChunkTest(&out, "IEND", nullptr, 0);
  return out;
}

}  // namespace

void TestWaveAApngCoreAndAnimationCache() {
  Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
  BOOST_TEST(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                        CLSCTX_INPROC_SERVER,
                                        IID_PPV_ARGS(wic.ReleaseAndGetAddressOf()))));

  // 1) Real Miku APNG fixture (when present in .temp\miku-inspect\ov_custom01.png)
  const fs::path miku_apng_path =
      L"D:\\Work\\Test\\Indie\\Hare\\.temp\\miku-inspect\\ov_custom01.png";
  if (fs::exists(miku_apng_path)) {
    std::ifstream ifs(miku_apng_path, std::ios::binary);
    std::vector<uint8_t> miku_bytes((std::istreambuf_iterator<char>(ifs)),
                                    std::istreambuf_iterator<char>());
    BOOST_TEST(!miku_bytes.empty());

    SkinPngLimits limits;
    SkinPngInfo info;
    std::string err;
    BOOST_TEST(InspectSkinPng(miku_bytes, limits, &info, &err));
    BOOST_TEST(info.has_actl);
    BOOST_TEST(info.is_animated);
    BOOST_TEST_EQ(info.width, 181u);
    BOOST_TEST_EQ(info.height, 154u);
    BOOST_TEST_EQ(info.num_frames, 15u);
    BOOST_TEST_EQ(info.num_plays, 0u);
    BOOST_TEST_EQ(info.total_frame_memory_bytes, 1672440ULL);
    BOOST_TEST_EQ(info.cycle_duration_ms, 1350ULL);

    SkinAnimation anim;
    uint64_t uid = 100;
    BOOST_TEST(DecodeSkinPng(miku_bytes, limits, wic.Get(), 42, &uid, &anim,
                             &err));
    BOOST_TEST_EQ(anim.frames.size(), 15u);
    BOOST_TEST_EQ(anim.width, 181u);
    BOOST_TEST_EQ(anim.height, 154u);
    BOOST_TEST_EQ(anim.retained_memory_bytes, 1672440ULL);
    BOOST_TEST_EQ(anim.num_plays, 0u);
    BOOST_TEST_EQ(anim.cycle_duration_ms, 1350ULL);
    for (size_t i = 0; i < anim.frames.size(); ++i) {
      BOOST_TEST_EQ(anim.frames[i]->width, 181u);
      BOOST_TEST_EQ(anim.frames[i]->height, 154u);
      BOOST_TEST_EQ(anim.frames[i]->pbgra.size(), 181u * 154u * 4u);
      BOOST_TEST_EQ(anim.frames[i]->unique_id, 100ULL + i);
    }

    auto s0 = anim.FrameAt(0);
    auto s89 = anim.FrameAt(89);
    auto s90 = anim.FrameAt(90);
    auto s1260 = anim.FrameAt(1260);
    auto s1349 = anim.FrameAt(1349);
    auto s1350 = anim.FrameAt(1350);
    BOOST_TEST_EQ(s0.frame_index, 0u);
    BOOST_TEST(s0.has_next_deadline && s0.next_deadline_ms == 90u);
    BOOST_TEST_EQ(s89.frame_index, 0u);
    BOOST_TEST(s89.has_next_deadline && s89.next_deadline_ms == 90u);
    BOOST_TEST_EQ(s90.frame_index, 1u);
    BOOST_TEST(s90.has_next_deadline && s90.next_deadline_ms == 180u);
    BOOST_TEST_EQ(s1260.frame_index, 14u);
    BOOST_TEST(s1260.has_next_deadline && s1260.next_deadline_ms == 1350u);
    BOOST_TEST_EQ(s1349.frame_index, 14u);
    BOOST_TEST(s1349.has_next_deadline && s1349.next_deadline_ms == 1350u);
    BOOST_TEST_EQ(s1350.frame_index, 0u);
    BOOST_TEST(!s1350.completed && s1350.has_next_deadline &&
               s1350.next_deadline_ms == 1440u);

    // Sanitize and verify re-decoded frames are pixel-identical!
    std::vector<uint8_t> sanitized;
    SkinPngInfo san_info;
    BOOST_TEST(SanitizeSkinPng(miku_bytes, limits, wic.Get(), &sanitized,
                               &san_info, &err));
    BOOST_TEST_EQ(san_info.num_frames, 15u);
    SkinAnimation anim2;
    BOOST_TEST(DecodeSkinPng(sanitized, limits, wic.Get(), 42, nullptr, &anim2,
                             &err));
    BOOST_TEST_EQ(anim2.frames.size(), 15u);
    for (size_t i = 0; i < 15; ++i) {
      BOOST_TEST(anim2.frames[i]->pbgra == anim.frames[i]->pbgra);
    }
  }

  // 2) Synthetic APNG: SOURCE vs OVER, NONE / BACKGROUND / PREVIOUS (including
  //    frame-0 PREVIOUS == BACKGROUND), finite num_plays = 2, delay clamp
  {
    // Frame 0: 4x4 opaque blue (0, 0, 200, 255), dispose = PREVIOUS (on frame 0
    //          acts as BACKGROUND!), delay = 0/100 -> clamped to 20ms.
    // Frame 1: 4x4 opaque green (0, 200, 0, 255), dispose = NONE, delay = 10/0
    //          (den=0 -> 100 -> 100ms).
    // Frame 2: 2x2 rect at (1,1) semi-transparent red (200, 0, 0, 128),
    //          blend = OVER, dispose = PREVIOUS, delay = 100/1 -> clamped 60000ms.
    // Frame 3: 2x2 rect at (1,1) transparent (0, 0, 0, 0),
    //          blend = SOURCE, dispose = BACKGROUND, delay = 50/1000 -> 50ms.
    // Frame 4: 1x1 pixel at (0,0) opaque white, blend = SOURCE, dispose = NONE.
    std::vector<SyntheticFrameSpec> specs = {
        {4, 4, 0, 0, 0, 100, 2, 0, 0, 0, 200, 255},
        {4, 4, 0, 0, 10, 0, 0, 0, 0, 200, 0, 255},
        {2, 2, 1, 1, 100, 1, 2, 1, 200, 0, 0, 128},
        {2, 2, 1, 1, 50, 1000, 1, 0, 0, 0, 0, 0},
        {1, 1, 0, 0, 50, 1000, 0, 0, 255, 255, 255, 255},
    };
    auto apng = BuildSyntheticApng(wic.Get(), 4, 4, 2, specs, false, true);

    SkinPngLimits limits;
    SkinAnimation anim;
    std::string err;
    BOOST_TEST(DecodeSkinPng(apng, limits, wic.Get(), 1, nullptr, &anim, &err));
    BOOST_TEST_EQ(anim.frames.size(), 5u);
    BOOST_TEST_EQ(anim.frame_delays_ms[0], 20u);     // 0/100 -> 20ms clamp
    BOOST_TEST_EQ(anim.frame_delays_ms[1], 100u);    // 10/0 -> 10/100 -> 100ms
    BOOST_TEST_EQ(anim.frame_delays_ms[2], 60000u);  // 100s -> 60000ms clamp
    BOOST_TEST_EQ(anim.frame_delays_ms[3], 50u);

    auto px = [&](size_t frame_i, uint32_t x, uint32_t y) {
      const auto& buf = anim.frames[frame_i]->pbgra;
      const size_t i = (static_cast<size_t>(y) * 4u + x) * 4u;
      return std::array<uint8_t, 4>{buf[i], buf[i + 1], buf[i + 2], buf[i + 3]};
    };

    // Frame 0: solid blue (B=200, G=0, R=0, A=255)
    BOOST_TEST((px(0, 1, 1) == std::array<uint8_t, 4>{200, 0, 0, 255}));
    // Frame 1: solid green (frame 0 disposed to BACKGROUND, then frame 1 filled green)
    BOOST_TEST((px(1, 1, 1) == std::array<uint8_t, 4>{0, 200, 0, 255}));
    // Frame 2: (1,1) has 128-alpha red OVER opaque green; (0,0) stays green!
    const auto p2_blend = px(2, 1, 1);
    BOOST_TEST_EQ(p2_blend[3], 255u);  // opaque result
    BOOST_TEST(p2_blend[1] >= 95u && p2_blend[1] <= 105u);  // ~100 green
    BOOST_TEST(p2_blend[2] >= 95u && p2_blend[2] <= 105u);  // ~100 premul red
    BOOST_TEST((px(2, 0, 0) == std::array<uint8_t, 4>{0, 200, 0, 255}));
    // Frame 3: frame 2 disposed to PREVIOUS (restored green at 1,1), then frame 3
    //          wrote transparent with SOURCE -> (1,1) MUST be (0,0,0,0), (0,0) still green!
    BOOST_TEST((px(3, 1, 1) == std::array<uint8_t, 4>{0, 0, 0, 0}));
    BOOST_TEST((px(3, 0, 0) == std::array<uint8_t, 4>{0, 200, 0, 255}));
    // Frame 4: (0,0) white, (1,1) still transparent (from frame 3 BACKGROUND)
    BOOST_TEST((px(4, 0, 0) == std::array<uint8_t, 4>{255, 255, 255, 255}));
    BOOST_TEST((px(4, 1, 1) == std::array<uint8_t, 4>{0, 0, 0, 0}));

    // Finite num_plays = 2 holds final frame with has_next_deadline == false
    const uint64_t total = anim.cycle_duration_ms * 2ULL;
    const auto done_sample = anim.FrameAt(total);
    BOOST_TEST_EQ(done_sample.frame_index, 4u);
    BOOST_TEST(done_sample.completed);
    BOOST_TEST(!done_sample.has_next_deadline);

    // Sanitizer strips injected tEXt chunk and re-decodes identically
    std::vector<uint8_t> san;
    BOOST_TEST(SanitizeSkinPng(apng, limits, wic.Get(), &san, nullptr, &err));
    BOOST_TEST(san.size() < apng.size());
    SkinAnimation san_anim;
    BOOST_TEST(DecodeSkinPng(san, limits, wic.Get(), 1, nullptr, &san_anim, &err));
    BOOST_TEST_EQ(san_anim.frames.size(), 5u);
    for (size_t i = 0; i < 5; ++i)
      BOOST_TEST(san_anim.frames[i]->pbgra == anim.frames[i]->pbgra);
  }

  // 3) Separate default poster IDAT (valid poster passes; corrupt poster fails)
  {
    std::vector<SyntheticFrameSpec> specs = {
        {4, 4, 0, 0, 40, 1000, 0, 0, 10, 20, 30, 255},
        {4, 4, 0, 0, 40, 1000, 0, 0, 40, 50, 60, 255},
    };
    auto poster_apng = BuildSyntheticApng(wic.Get(), 4, 4, 0, specs, true);
    SkinPngLimits limits;
    SkinPngInfo info;
    SkinAnimation anim;
    std::string err;
    BOOST_TEST(InspectSkinPng(poster_apng, limits, &info, &err));
    BOOST_TEST(info.has_separate_poster);
    BOOST_TEST_EQ(info.num_frames, 2u);
    BOOST_TEST(
        DecodeSkinPng(poster_apng, limits, wic.Get(), 1, nullptr, &anim, &err));
    BOOST_TEST_EQ(anim.frames.size(), 2u);
    // Frame 0 is (B=30, G=20, R=10), NOT poster (B=77, G=88, R=99)!
    BOOST_TEST_EQ(anim.frames[0]->pbgra[0], 30u);
    BOOST_TEST_EQ(anim.frames[0]->pbgra[2], 10u);
  }

  // 4) Malformed APNG rejections (MUST fail explicitly, never fall back to frame 0!)
  {
    std::vector<SyntheticFrameSpec> two = {
        {4, 4, 0, 0, 50, 1000, 0, 0, 10, 20, 30, 255},
        {4, 4, 0, 0, 50, 1000, 0, 0, 40, 50, 60, 255},
    };
    auto good = BuildSyntheticApng(wic.Get(), 4, 4, 0, two);
    SkinPngLimits limits;
    SkinAnimation anim;
    std::string err;

    // 4a) Trailing garbage after IEND
    {
      auto trailing = good;
      trailing.push_back(0x42);
      BOOST_TEST(!InspectSkinPng(trailing, limits, nullptr, &err));
      BOOST_TEST(!DecodeSkinPng(trailing, limits, wic.Get(), 1, nullptr, &anim,
                                &err));
    }
    // 4b) Bad CRC (flip a byte inside acTL chunk data without updating CRC)
    {
      auto bad_crc = good;
      // 8 sig + 25 IHDR + 8 acTL header = offset 41
      bad_crc[41] ^= 0x01;
      BOOST_TEST(!InspectSkinPng(bad_crc, limits, nullptr, &err));
    }
    // 4c) Sequence gap (replace second fcTL seq=1 with seq=2 + valid CRC)
    {
      auto seq_gap = good;
      // Find second fcTL
      size_t found = 0;
      size_t off = 8;
      while (off + 12 <= seq_gap.size()) {
        const uint32_t len = (static_cast<uint32_t>(seq_gap[off]) << 24) |
                             (static_cast<uint32_t>(seq_gap[off + 1]) << 16) |
                             (static_cast<uint32_t>(seq_gap[off + 2]) << 8) |
                             seq_gap[off + 3];
        const char* type = reinterpret_cast<const char*>(seq_gap.data() + off + 4);
        if (std::memcmp(type, "fcTL", 4) == 0 && ++found == 2) {
          seq_gap[off + 11] = 2;  // seq 1 -> 2
          const uint32_t crc = TestCrc32("fcTL", seq_gap.data() + off + 8, len);
          seq_gap[off + 8 + len + 0] = static_cast<uint8_t>((crc >> 24) & 0xFF);
          seq_gap[off + 8 + len + 1] = static_cast<uint8_t>((crc >> 16) & 0xFF);
          seq_gap[off + 8 + len + 2] = static_cast<uint8_t>((crc >> 8) & 0xFF);
          seq_gap[off + 8 + len + 3] = static_cast<uint8_t>(crc & 0xFF);
          break;
        }
        off += 12 + len;
      }
      BOOST_TEST(!InspectSkinPng(seq_gap, limits, nullptr, &err));
    }
    // 4d) Duplicate acTL
    {
      auto dup_actl = good;
      std::vector<uint8_t> extra_actl;
      uint8_t actl_data[8] = {0, 0, 0, 2, 0, 0, 0, 0};
      AppendPngChunkTest(&extra_actl, "acTL", actl_data, 8);
      dup_actl.insert(dup_actl.begin() + 33, extra_actl.begin(),
                      extra_actl.end());
      BOOST_TEST(!InspectSkinPng(dup_actl, limits, nullptr, &err));
    }
    // 4e) fcTL out-of-canvas
    {
      std::vector<SyntheticFrameSpec> oob = {
          {4, 4, 0, 0, 50, 1000, 0, 0, 10, 20, 30, 255},
          {3, 2, 2, 0, 50, 1000, 0, 0, 40, 50, 60, 255},  // 2 + 3 = 5 > 4!
      };
      auto bad_oob = BuildSyntheticApng(wic.Get(), 4, 4, 0, oob);
      BOOST_TEST(!InspectSkinPng(bad_oob, limits, nullptr, &err));
    }
    // 4f) > 64 frames (65 frames rejected)
    {
      std::vector<SyntheticFrameSpec> frames65(
          65, SyntheticFrameSpec{2, 2, 0, 0, 50, 1000, 0, 0, 1, 2, 3, 255});
      auto too_many = BuildSyntheticApng(wic.Get(), 2, 2, 0, frames65);
      BOOST_TEST(!InspectSkinPng(too_many, limits, nullptr, &err));
    }
    // 4g) Invalid dispose_op / blend_op
    {
      std::vector<SyntheticFrameSpec> bad_op = {
          {4, 4, 0, 0, 50, 1000, 3, 0, 10, 20, 30, 255},
          {4, 4, 0, 0, 50, 1000, 0, 0, 40, 50, 60, 255},
      };
      auto b = BuildSyntheticApng(wic.Get(), 4, 4, 0, bad_op);
      BOOST_TEST(!InspectSkinPng(b, limits, nullptr, &err));
    }

    // 4h) SkinSource::Prepare MUST reject malformed APNG (zero fallback to frame 0!)
    {
      auto trailing = good;
      trailing.push_back(0xFF);
      MemorySkinAssetProvider provider;
      provider.PutAsset(SkinRootKind::User, "bad-apng", L"sp.png", trailing);
      SkinStyle sk;
      sk.root = SkinRootKind::User;
      sk.skin_id = "bad-apng";
      sk.revision = 1;
      SkinSprite sp;
      sp.asset = {SkinRootKind::User, "bad-apng", L"sp.png", 0, 0, 0, 1};
      sk.sprites.push_back(sp);
      SkinSource src;
      auto prep = src.Prepare(sk, provider);
      BOOST_TEST(!prep.ok);
      BOOST_TEST(prep.frame == nullptr);
    }
  }

  // 5) SkinSource multi-asset animation cache: independent deadlines, epoch
  //    preservation on unchanged Prepare, unique bitmap IDs per frame, and
  //    aggregate 32 MiB animated memory budget across distinct animated assets
  {
    auto bg_static = EncodeSolidRgbaPngWic(wic.Get(), 16, 16, 50, 60, 70, 255);
    auto pbg_static = EncodeSolidRgbaPngWic(wic.Get(), 16, 8, 80, 90, 100, 255);
    std::vector<SyntheticFrameSpec> sp1_specs = {
        {8, 8, 0, 0, 60, 1000, 0, 0, 255, 0, 0, 255},
        {8, 8, 0, 0, 60, 1000, 0, 0, 0, 255, 0, 255},
    };
    std::vector<SyntheticFrameSpec> sp2_specs = {
        {8, 8, 0, 0, 100, 1000, 0, 0, 0, 0, 255, 255},
        {8, 8, 0, 0, 100, 1000, 0, 0, 255, 255, 0, 255},
    };
    auto sp1_apng = BuildSyntheticApng(wic.Get(), 8, 8, 0, sp1_specs);
    auto sp2_apng = BuildSyntheticApng(wic.Get(), 8, 8, 0, sp2_specs);

    MemorySkinAssetProvider provider;
    provider.PutAsset(SkinRootKind::User, "anim-multi", L"bg.png", bg_static);
    provider.PutAsset(SkinRootKind::User, "anim-multi", L"pbg.png", pbg_static);
    provider.PutAsset(SkinRootKind::User, "anim-multi", L"s1.png", sp1_apng);
    provider.PutAsset(SkinRootKind::User, "anim-multi", L"s2.png", sp2_apng);

    SkinStyle sk;
    sk.root = SkinRootKind::User;
    sk.skin_id = "anim-multi";
    sk.revision = 500;
    sk.has_background = true;
    sk.background.asset = {SkinRootKind::User, "anim-multi", L"bg.png", 0, 0, 0, 1};
    sk.has_preedit_background = true;
    sk.preedit_background.asset = {SkinRootKind::User, "anim-multi", L"pbg.png", 0, 0, 0, 2};
    SkinSprite s1;
    s1.asset = {SkinRootKind::User, "anim-multi", L"s1.png", 0, 0, 0, 3};
    SkinSprite s2;
    s2.asset = {SkinRootKind::User, "anim-multi", L"s2.png", 0, 0, 0, 4};
    sk.sprites.push_back(s1);
    sk.sprites.push_back(s2);

    SkinSource src;
    auto prep1 = src.Prepare(sk, provider);
    BOOST_TEST(prep1.ok && prep1.frame != nullptr);
    BOOST_TEST(prep1.frame->background != nullptr);
    BOOST_TEST(prep1.frame->preedit_background != nullptr);
    BOOST_TEST_EQ(prep1.frame->sprites.size(), 2u);
    BOOST_TEST(prep1.frame->is_animated);
    BOOST_TEST(prep1.frame->has_next_deadline);
    BOOST_TEST_EQ(prep1.frame->next_deadline_ms, 60u);
    const auto epoch1 = src.AnimationEpoch();
    const uint64_t decodes1 = src.Counters().wic_decodes;

    // Repeated Prepare for unchanged style preserves animation epoch & hits cache
    auto prep2 = src.Prepare(sk, provider);
    BOOST_TEST(prep2.ok);
    BOOST_TEST(src.AnimationEpoch() == epoch1);
    BOOST_TEST_EQ(src.Counters().wic_decodes, decodes1);
    BOOST_TEST_EQ(src.Counters().cache_hits, 1u);

    // AdvanceAnimation: independent deadlines across sp1 (60ms) & sp2 (100ms)
    auto f0 = src.AdvanceAnimation(0);
    auto f60 = src.AdvanceAnimation(60);
    auto f100 = src.AdvanceAnimation(100);
    BOOST_TEST(f0->sprites[0]->unique_id != f60->sprites[0]->unique_id);
    BOOST_TEST_EQ(f0->sprites[1]->unique_id, f60->sprites[1]->unique_id);
    BOOST_TEST_EQ(f60->next_deadline_ms, 100u);
    BOOST_TEST(f60->sprites[1]->unique_id != f100->sprites[1]->unique_id);
    BOOST_TEST_EQ(f100->sprites[0]->unique_id, f60->sprites[0]->unique_id);
    BOOST_TEST_EQ(f100->next_deadline_ms, 120u);

    // Aggregate 32 MiB animated memory cap across 2 distinct animated assets:
    // Each 1024x512x4 = 2 MiB per frame * 10 frames = 20 MiB (< 32 MiB individually,
    // 40 MiB combined > 32 MiB -> MUST fail Prepare!)
    std::vector<SyntheticFrameSpec> ten_big(
        10, SyntheticFrameSpec{1024, 512, 0, 0, 50, 1000, 0, 0, 10, 20, 30, 255});
    auto big_apng = BuildSyntheticApng(wic.Get(), 1024, 512, 0, ten_big);
    provider.PutAsset(SkinRootKind::User, "anim-cap", L"a1.png", big_apng);
    provider.PutAsset(SkinRootKind::User, "anim-cap", L"a2.png", big_apng);
    SkinStyle cap_sk;
    cap_sk.root = SkinRootKind::User;
    cap_sk.skin_id = "anim-cap";
    cap_sk.revision = 600;
    SkinSprite ca1;
    ca1.asset = {SkinRootKind::User, "anim-cap", L"a1.png", 0, 0, 0, 10};
    SkinSprite ca2;
    ca2.asset = {SkinRootKind::User, "anim-cap", L"a2.png", 0, 0, 0, 11};
    cap_sk.sprites.push_back(ca1);
    cap_sk.sprites.push_back(ca2);
    auto cap_prep = src.Prepare(cap_sk, provider);
    BOOST_TEST(!cap_prep.ok);
    BOOST_TEST(cap_prep.error_detail.find("32 MiB") != std::string::npos);
  }
}

struct SyntheticSkinEntry {
  std::wstring name;
  std::vector<uint8_t> content;
};

std::vector<uint8_t> BuildSkinV1InnerBuffer(
    const std::vector<SyntheticSkinEntry>& entries) {
  const uint32_t offset_table_size = static_cast<uint32_t>(entries.size() * 4);
  std::vector<uint32_t> offsets;
  offsets.reserve(entries.size());

  std::vector<uint8_t> body;
  const uint32_t data_start = 8u + offset_table_size;
  for (const auto& e : entries) {
    offsets.push_back(data_start + static_cast<uint32_t>(body.size()));
    const uint32_t name_bytes = static_cast<uint32_t>(e.name.size() * 2);
    AppendU32(&body, name_bytes);
    for (wchar_t c : e.name) {
      AppendU16(&body, static_cast<uint16_t>(c));
    }
    AppendU32(&body, static_cast<uint32_t>(e.content.size()));
    body.insert(body.end(), e.content.begin(), e.content.end());
  }

  const uint32_t total_size = data_start + static_cast<uint32_t>(body.size());
  std::vector<uint8_t> inner;
  inner.reserve(total_size);
  AppendU32(&inner, total_size);
  AppendU32(&inner, offset_table_size);
  for (uint32_t ofs : offsets) {
    AppendU32(&inner, ofs);
  }
  inner.insert(inner.end(), body.begin(), body.end());
  return inner;
}

std::vector<uint8_t> BuildTestSkinV1(
    const std::vector<SyntheticSkinEntry>& entries) {
  const auto inner = BuildSkinV1InnerBuffer(entries);
  std::vector<uint8_t> out;
  out.reserve(8 + inner.size());
  out.push_back('S');
  out.push_back('k');
  out.push_back('i');
  out.push_back('n');
  AppendU32(&out, 1u);
  out.insert(out.end(), inner.begin(), inner.end());
  return out;
}

std::vector<uint8_t> BuildStoredZlibStream(const std::vector<uint8_t>& raw) {
  std::vector<uint8_t> z;
  // Standard zlib header: CMF=0x78 (deflate, 32K window), FLG=0x01 (check bits)
  z.push_back(0x78u);
  z.push_back(0x01u);

  size_t pos = 0;
  do {
    const size_t chunk = (std::min<size_t>)(raw.size() - pos, 65535u);
    const bool is_final = (pos + chunk >= raw.size());
    z.push_back(is_final ? 0x01u : 0x00u);  // BFINAL | BTYPE=00 (stored)
    const uint16_t len16 = static_cast<uint16_t>(chunk);
    const uint16_t nlen16 = static_cast<uint16_t>(~len16);
    AppendU16(&z, len16);
    AppendU16(&z, nlen16);
    z.insert(z.end(), raw.begin() + static_cast<ptrdiff_t>(pos),
             raw.begin() + static_cast<ptrdiff_t>(pos + chunk));
    pos += chunk;
  } while (pos < raw.size());

  // Adler-32 big-endian trailer
  uint32_t s1 = 1u;
  uint32_t s2 = 0u;
  for (uint8_t b : raw) {
    s1 = (s1 + b) % 65521u;
    s2 = (s2 + s1) % 65521u;
  }
  const uint32_t adler = (s2 << 16) | s1;
  z.push_back(static_cast<uint8_t>((adler >> 24) & 0xFFu));
  z.push_back(static_cast<uint8_t>((adler >> 16) & 0xFFu));
  z.push_back(static_cast<uint8_t>((adler >> 8) & 0xFFu));
  z.push_back(static_cast<uint8_t>(adler & 0xFFu));
  return z;
}

std::vector<uint8_t> EncryptTestSkinV3Plaintext(
    const std::vector<uint8_t>& plain_padded) {
  static constexpr uint8_t kKey[32] = {
      0x52, 0x36, 0x46, 0x1A, 0xD3, 0x85, 0x03, 0x66,
      0x90, 0x45, 0x16, 0x28, 0x79, 0x03, 0x36, 0x23,
      0xDD, 0xBE, 0x6F, 0x03, 0xFF, 0x04, 0xE3, 0xCA,
      0xD5, 0x7F, 0xFC, 0xA3, 0x50, 0xE4, 0x9E, 0xD9,
  };
  static constexpr uint8_t kIv[16] = {
      0xE0, 0x7A, 0xAD, 0x35, 0xE0, 0x90, 0xAA, 0x03,
      0x8A, 0x51, 0xFD, 0x05, 0xDF, 0x8C, 0x5D, 0x0F,
  };

  BOOST_TEST_EQ(plain_padded.size() % 16u, 0u);
  BCRYPT_ALG_HANDLE alg = nullptr;
  BOOST_TEST(BCRYPT_SUCCESS(
      BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0)));
  BOOST_TEST(BCRYPT_SUCCESS(BCryptSetProperty(
      alg, BCRYPT_CHAINING_MODE,
      reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_CBC)),
      sizeof(BCRYPT_CHAIN_MODE_CBC), 0)));
  DWORD obj_len = 0;
  DWORD got = 0;
  BOOST_TEST(BCRYPT_SUCCESS(BCryptGetProperty(
      alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_len),
      sizeof(obj_len), &got, 0)));
  std::vector<uint8_t> key_obj(obj_len, 0);
  BCRYPT_KEY_HANDLE key = nullptr;
  BOOST_TEST(BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(
      alg, &key, key_obj.data(), obj_len, const_cast<PUCHAR>(kKey),
      sizeof(kKey), 0)));

  uint8_t iv[16];
  std::memcpy(iv, kIv, sizeof(iv));
  std::vector<uint8_t> cipher(plain_padded.size(), 0);
  ULONG out_len = 0;
  BOOST_TEST(BCRYPT_SUCCESS(BCryptEncrypt(
      key, const_cast<PUCHAR>(plain_padded.data()),
      static_cast<ULONG>(plain_padded.size()), nullptr, iv, sizeof(iv),
      cipher.data(), static_cast<ULONG>(cipher.size()), &out_len, 0)));
  BOOST_TEST_EQ(out_len, cipher.size());

  BCryptDestroyKey(key);
  BCryptCloseAlgorithmProvider(alg, 0);

  std::vector<uint8_t> out;
  out.reserve(8 + cipher.size());
  out.push_back('S');
  out.push_back('k');
  out.push_back('i');
  out.push_back('n');
  AppendU32(&out, 3u);
  out.insert(out.end(), cipher.begin(), cipher.end());
  return out;
}

std::vector<uint8_t> BuildTestSkinV3(
    const std::vector<SyntheticSkinEntry>& entries,
    bool use_zero_padding = false) {
  const auto inner = BuildSkinV1InnerBuffer(entries);
  const auto zstream = BuildStoredZlibStream(inner);
  std::vector<uint8_t> plain;
  AppendU32(&plain, static_cast<uint32_t>(inner.size()));
  plain.insert(plain.end(), zstream.begin(), zstream.end());
  if (use_zero_padding) {
    const size_t rem = plain.size() % 16u;
    if (rem != 0) {
      plain.resize(plain.size() + (16u - rem), 0x00u);
    }
  } else {
    const size_t pad = 16u - (plain.size() % 16u);
    plain.resize(plain.size() + pad, static_cast<uint8_t>(pad));
  }
  return EncryptTestSkinV3Plaintext(plain);
}

std::vector<uint8_t> MakeTwoColorBmpBytes(uint32_t w,
                                          uint32_t h,
                                          uint8_t b0,
                                          uint8_t g0,
                                          uint8_t r0,
                                          uint8_t b1,
                                          uint8_t g1,
                                          uint8_t r1) {
  const uint32_t img_bytes = w * h * 4;
  const uint32_t file_size = 54 + img_bytes;
  std::vector<uint8_t> out;
  out.reserve(file_size);
  out.push_back('B');
  out.push_back('M');
  AppendU32(&out, file_size);
  AppendU32(&out, 0u);
  AppendU32(&out, 54u);
  AppendU32(&out, 40u);
  AppendU32(&out, w);
  AppendU32(&out, h);
  AppendU16(&out, 1u);
  AppendU16(&out, 32u);
  AppendU32(&out, 0u);
  AppendU32(&out, img_bytes);
  AppendU32(&out, 2835u);
  AppendU32(&out, 2835u);
  AppendU32(&out, 0u);
  AppendU32(&out, 0u);
  for (uint32_t i = 0; i < w * h; ++i) {
    if ((i % 2) == 0) {
      out.push_back(b0);
      out.push_back(g0);
      out.push_back(r0);
      out.push_back(0xFFu);
    } else {
      out.push_back(b1);
      out.push_back(g1);
      out.push_back(r1);
      out.push_back(0xFFu);
    }
  }
  return out;
}

int ColorIndexByName(const char* name) {
  const auto& keys = GetColorKeys();
  for (size_t i = 0; i < keys.size(); ++i) {
    if (std::strcmp(keys[i], name) == 0)
      return static_cast<int>(i);
  }
  return -1;
}

void TestWaveBSsfImportAndMultiContainer() {
  using Microsoft::WRL::ComPtr;
  ComPtr<IWICImagingFactory> wic;
  BOOST_TEST(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                        CLSCTX_INPROC_SERVER,
                                        IID_PPV_ARGS(&wic))));

  // 1) Real Miku .ssf fixture acceptance test (when local fixture exists)
  {
    const fs::path miku_ssf =
        L"D:\\Users\\Admin\\Downloads\\\u3010\u679C\u6D46\u3011\u521D\u97F3\u672A\u6765\uFF08mikut\uFF09.ssf";
    std::error_code fec;
    if (fs::exists(miku_ssf, fec)) {
      const SkinImportResult imp = ImportSsfFile(miku_ssf);
      BOOST_TEST(imp.ok);
      BOOST_TEST(imp.container_kind == SsfContainerKind::kZip);
      BOOST_TEST(imp.ssf_plan.has_value());
      if (imp.ok && imp.ssf_plan.has_value()) {
        const SsfImportPlan& plan = *imp.ssf_plan;
        BOOST_TEST(plan.scheme_kind == SsfSchemeKind::kSchemeH1);
        BOOST_TEST(plan.name ==
                   L"\u3010\u679C\u6D46\u3011\u521D\u97F3\u672A\u6765\uFF08mikut\uFF09");
        BOOST_TEST(plan.author == L"biblion");
        BOOST_TEST(plan.background_asset_index >= 0);
        const auto& bg_asset =
            imp.assets[static_cast<size_t>(plan.background_asset_index)];
        BOOST_TEST(bg_asset.source_label == L"skin2.png");
        BOOST_TEST_EQ(bg_asset.width, 352u);
        BOOST_TEST_EQ(bg_asset.height, 164u);
        BOOST_TEST(!bg_asset.is_gallery_only);
        BOOST_TEST(plan.background_mode == SkinBgMode::NineSlice);
        BOOST_TEST(plan.background_repeat_x == SkinBgRepeat::Stretch);
        BOOST_TEST(plan.background_repeat_y == SkinBgRepeat::Stretch);
        BOOST_TEST(plan.background_slice == (SkinInsets{65, 136, 280, 22}));
        BOOST_TEST(plan.background_padding == (SkinInsets{46, 94, 181, 14}));

        BOOST_TEST_EQ(plan.sprites.size(), 1u);
        const auto& sp = plan.sprites[0];
        const auto& sp_asset = imp.assets[static_cast<size_t>(sp.asset_index)];
        BOOST_TEST(sp_asset.source_label == L"ov_custom01.png");
        BOOST_TEST_EQ(sp_asset.width, 181u);
        BOOST_TEST_EQ(sp_asset.height, 154u);
        BOOST_TEST(!sp_asset.is_gallery_only);
        BOOST_TEST(sp_asset.is_animated);
        BOOST_TEST_EQ(sp_asset.frame_count, 15u);
        BOOST_TEST_EQ(sp_asset.first_delay_ms, 90u);
        BOOST_TEST(sp.anchor == SkinAnchor::TopRight);
        BOOST_TEST(sp.pivot == SkinAnchor::TopRight);
        BOOST_TEST_EQ(sp.offset_x, 0);
        BOOST_TEST_EQ(sp.offset_y, 0);
        BOOST_TEST_EQ(sp.scale_thousandths, 1000);
        BOOST_TEST(sp.z_order == SkinSpriteZOrder::Foreground);

        // Preview & statusbar-only assets remain gallery-only
        bool saw_comp_preview = false;
        bool saw_former_preview = false;
        bool saw_statusbar_icon = false;
        for (const auto& a : imp.assets) {
          if (a.source_label == L"comp_462086.png") {
            saw_comp_preview = true;
            BOOST_TEST(a.is_gallery_only);
          } else if (a.source_label == L"13777349976167_former.jpg") {
            saw_former_preview = true;
            BOOST_TEST(a.is_gallery_only);
          } else if (a.source_label == L"menu1.png") {
            saw_statusbar_icon = true;
            BOOST_TEST(a.is_gallery_only);
          }
        }
        BOOST_TEST(saw_comp_preview);
        BOOST_TEST(saw_former_preview);
        BOOST_TEST(saw_statusbar_icon);

        // Exact 4 BGR->ABGR text colors + transparent chrome colors
        auto check_color = [&](const char* key, uint32_t expected) {
          const int idx = ColorIndexByName(key);
          BOOST_TEST(idx >= 0);
          BOOST_TEST((plan.colors.mask & (1u << idx)) != 0u);
          BOOST_TEST_EQ(plan.colors.colors[static_cast<size_t>(idx)], expected);
        };
        check_color("text_color", 0xFF5C2E2Eu);
        check_color("hilited_text_color", 0xFF5C2E2Eu);
        check_color("hilited_candidate_text_color", 0xFF793E3Eu);
        check_color("hilited_label_color", 0xFF793E3Eu);
        check_color("candidate_text_color", 0xFF6F4000u);
        check_color("label_color", 0xFF6F4000u);
        check_color("prevpage_color", 0xFF6F4000u);
        check_color("nextpage_color", 0xFF6F4000u);
        check_color("comment_text_color", 0xFF800040u);
        check_color("hilited_comment_text_color", 0xFF800040u);
        const char* chrome_keys[] = {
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
        for (const char* ck : chrome_keys) {
          check_color(ck, 0x00000000u);
        }

        // Exact layout & row metrics
        const auto& lo = plan.layout;
        BOOST_TEST(lo.has(kSkinLayoutInlinePreedit) && !lo.inline_preedit);
        BOOST_TEST(lo.has(kSkinLayoutHorizontal) && lo.horizontal);
        BOOST_TEST(lo.has(kSkinLayoutMarginX) && lo.margin_x == 0);
        BOOST_TEST(lo.has(kSkinLayoutMarginY) && lo.margin_y == 0);
        BOOST_TEST(lo.has(kSkinLayoutHilitePaddingX) && lo.hilite_padding_x == 0);
        BOOST_TEST(lo.has(kSkinLayoutHilitePaddingY) && lo.hilite_padding_y == 0);
        BOOST_TEST(lo.has(kSkinLayoutHiliteSpacing) && lo.hilite_spacing == 0);
        BOOST_TEST(lo.has(kSkinLayoutSpacing) && lo.spacing == 22);
        BOOST_TEST(lo.has(kSkinLayoutCandidateSpacing) &&
                   lo.candidate_spacing == 25);
        BOOST_TEST(lo.has(kSkinLayoutMinWidth) && lo.min_width == 0);
        BOOST_TEST(lo.has(kSkinLayoutMinHeight) && lo.min_height == 0);
        BOOST_TEST(lo.has(kSkinLayoutBorder) && lo.border == 0);
        BOOST_TEST(lo.has(kSkinLayoutRoundCorner) && lo.round_corner == 0);
        BOOST_TEST(lo.has(kSkinLayoutRoundCornerEx) && lo.round_corner_ex == 0);
        BOOST_TEST(lo.has(kSkinLayoutShadowRadius) && lo.shadow_radius == 0);
        BOOST_TEST(lo.has(kSkinLayoutFontFace) &&
                   lo.font_face == L"Arial:0000:007f,\u5E7C\u5706");
        BOOST_TEST(lo.has(kSkinLayoutFontPoint) && lo.font_point == 12);
        BOOST_TEST(lo.has(kSkinLayoutLabelFormat) && lo.label_format == L"%s.");
        BOOST_TEST(lo.rows.present);
        BOOST_TEST(lo.rows.preedit_margins == (SkinInsets{48, 94, 39, 0}));
        BOOST_TEST(lo.rows.candidate_margins == (SkinInsets{46, 22, 0, 14}));
        BOOST_TEST_EQ(lo.rows.font_size_px, 16);

        // Full round-trip: CreateDraftFromImport -> PublishSkin ->
        // ResolveSkinFromDirectories + OpenSkinDraft
        const fs::path rt_base =
            FixtureRoot() /
            (L"waveb-miku-rt-" + std::to_wstring(GetTickCount64()));
        const fs::path user_dir = rt_base / L"user";
        const fs::path shared_dir = rt_base / L"shared";

        SkinDraft draft = CreateDraftFromImport(imp, L"fallback");
        BOOST_TEST(draft.name == plan.name);
        BOOST_TEST(draft.author == plan.author);
        BOOST_TEST(draft.light.background_slice == plan.background_slice);
        BOOST_TEST(draft.light.background_padding == plan.background_padding);
        BOOST_TEST_EQ(draft.light.sprites.size(), 1u);

        std::string serialized_yaml;
        std::string ser_err;
        BOOST_TEST(SerializeSkinDraftYaml(draft, &serialized_yaml, &ser_err));

        // Write normalized Miku manifest evidence for inspection
        const fs::path acceptance_yaml =
            L"D:\\Work\\Test\\Indie\\Hare\\.temp\\ssf-acceptance\\miku-imported.yaml";
        WriteBinaryFile(acceptance_yaml, serialized_yaml);

        const SkinPublishResult pub = PublishSkin(user_dir, draft);
        BOOST_TEST(pub.status == SkinStoreStatus::kOk);
        BOOST_TEST(pub.saved_revision != 0u);

        const SkinResolveResult resolved = ResolveSkinFromDirectories(
            user_dir, shared_dir, draft.skin_id, SkinThemePreference::Light,
            false);
        BOOST_TEST(resolved.status == SkinResolveStatus::kOk);
        BOOST_TEST(resolved.skin != nullptr);
        if (resolved.skin) {
          const SkinStyle& st = *resolved.skin;
          BOOST_TEST(st.has_background);
          BOOST_TEST(st.background.mode == SkinBgMode::NineSlice);
          BOOST_TEST(st.background.slice == (SkinInsets{65, 136, 280, 22}));
          BOOST_TEST(st.background.padding == (SkinInsets{46, 94, 181, 14}));
          BOOST_TEST_EQ(st.sprites.size(), 1u);
          BOOST_TEST(st.sprites[0].anchor == SkinAnchor::TopRight);
          BOOST_TEST(st.sprites[0].pivot == SkinAnchor::TopRight);
          BOOST_TEST(st.sprites[0].z_order == SkinSpriteZOrder::Foreground);
          BOOST_TEST_EQ(st.color_mask, plan.colors.mask);
          BOOST_TEST(st.colors == plan.colors.colors);
          BOOST_TEST(st.layout == plan.layout);
        }

        // Reopen draft and verify 15-frame APNG bytes survived verbatim!
        SkinDraft reopened;
        std::string open_err;
        BOOST_TEST(OpenSkinDraft(user_dir, shared_dir, draft.skin_id, false,
                                 &reopened, &open_err));
        BOOST_TEST(reopened.name == draft.name);
        BOOST_TEST(reopened.author == draft.author);
        BOOST_TEST(reopened.light == draft.light);
        bool found_apng = false;
        for (const auto& a : reopened.assets) {
          if (a.filename == draft.light.sprites[0].image) {
            found_apng = true;
            BOOST_TEST(a.is_animated);
            BOOST_TEST_EQ(a.frame_count, 15u);
            BOOST_TEST_EQ(a.first_delay_ms, 90u);
            BOOST_TEST(a.png_bytes == sp_asset.png_bytes);
          }
        }
        BOOST_TEST(found_apng);
      }
    }
  }

  // 2) Independent synthetic ZIP, Skin v1, and Encrypted Skin v3 (PKCS#7 +
  //    zero padding) byte-identical round-trip equivalence
  {
    const auto bg_png = MakeTestPngBytes(300, 140, 0xCC, 0xDD, 0xEE, 0xFF);
    std::vector<SyntheticFrameSpec> anim_frames = {
        {60, 80, 0, 0, 80, 1000, 0, 0, 255, 100, 50, 255},
        {60, 80, 0, 0, 80, 1000, 0, 0, 50, 200, 255, 255},
    };
    const auto sp_apng = BuildSyntheticApng(wic.Get(), 60, 80, 0, anim_frames);
    const auto ini_bytes = MakeUtf16LeSkinIni(
        L"[General]\r\n"
        L"skin_name=Synthetic Trio\r\n"
        L"skin_author=Hare QA\r\n"
        L"[Display]\r\n"
        L"font_size=16\r\n"
        L"font_en=Arial\r\n"
        L"font_ch=Microsoft YaHei\r\n"
        L"pinyin_color=0x332211\r\n"
        L"zhongwen_first_color=0x665544\r\n"
        L"zhongwen_color=0x998877\r\n"
        L"comphint_color=0xAA0055\r\n"
        L"[Scheme_H1]\r\n"
        L"pic=bg.png\r\n"
        L"layout_horizontal=1,20,30\r\n"
        L"layout_vertical=0,40,20\r\n"
        L"pinyin_marge=30,4,18,12\r\n"
        L"zhongwen_marge=10,16,20,8\r\n"
        L"separator=0x445566,12,14\r\n"
        L"custom_cnt=1\r\n"
        L"custom0=mascot.png\r\n"
        L"custom0_display=1\r\n"
        L"custom0_align=4,0,0,6,1,0,0,2,6,0\r\n");

    const auto zip_buf = BuildTestZip({
        {"skin.ini", ini_bytes},
        {"bg.png", bg_png},
        {"mascot.png", sp_apng},
    });
    const std::vector<SyntheticSkinEntry> v1_entries = {
        {L"skin.ini", ini_bytes},
        {L"bg.png", bg_png},
        {L"mascot.png", sp_apng},
    };
    const auto v1_buf = BuildTestSkinV1(v1_entries);
    const auto v3_pkcs7 = BuildTestSkinV3(v1_entries, false);
    const auto v3_zero = BuildTestSkinV3(v1_entries, true);

    const SkinImportResult r_zip = ImportSsfBytes(zip_buf.data(), zip_buf.size());
    const SkinImportResult r_v1 = ImportSsfBytes(v1_buf.data(), v1_buf.size());
    const SkinImportResult r_v3p =
        ImportSsfBytes(v3_pkcs7.data(), v3_pkcs7.size());
    const SkinImportResult r_v3z =
        ImportSsfBytes(v3_zero.data(), v3_zero.size());

    BOOST_TEST(r_zip.ok && r_v1.ok && r_v3p.ok && r_v3z.ok);
    BOOST_TEST(r_zip.container_kind == SsfContainerKind::kZip);
    BOOST_TEST(r_v1.container_kind == SsfContainerKind::kSkinV1);
    BOOST_TEST(r_v3p.container_kind == SsfContainerKind::kSkinV3);
    BOOST_TEST(r_v3z.container_kind == SsfContainerKind::kSkinV3);

    auto assert_same_import = [](const SkinImportResult& a,
                                 const SkinImportResult& b) {
      BOOST_TEST(a.ssf_plan.has_value() && b.ssf_plan.has_value());
      BOOST_TEST_EQ(a.assets.size(), b.assets.size());
      for (size_t i = 0; i < a.assets.size(); ++i) {
        BOOST_TEST(a.assets[i].source_label == b.assets[i].source_label);
        BOOST_TEST_EQ(a.assets[i].width, b.assets[i].width);
        BOOST_TEST_EQ(a.assets[i].height, b.assets[i].height);
        BOOST_TEST_EQ(a.assets[i].is_animated, b.assets[i].is_animated);
        BOOST_TEST_EQ(a.assets[i].frame_count, b.assets[i].frame_count);
        BOOST_TEST(a.assets[i].png_bytes == b.assets[i].png_bytes);
      }
      const auto& pa = *a.ssf_plan;
      const auto& pb = *b.ssf_plan;
      BOOST_TEST(pa.name == pb.name);
      BOOST_TEST(pa.author == pb.author);
      BOOST_TEST(pa.background_mode == pb.background_mode);
      BOOST_TEST(pa.background_repeat_x == pb.background_repeat_x);
      BOOST_TEST(pa.background_repeat_y == pb.background_repeat_y);
      BOOST_TEST(pa.background_slice == pb.background_slice);
      BOOST_TEST(pa.background_padding == pb.background_padding);
      BOOST_TEST(pa.colors == pb.colors);
      BOOST_TEST(pa.layout == pb.layout);
      BOOST_TEST_EQ(pa.sprites.size(), pb.sprites.size());
    };
    assert_same_import(r_zip, r_v1);
    assert_same_import(r_zip, r_v3p);
    assert_same_import(r_zip, r_v3z);

    // Verify tiling, separator, inward reservation with trailing offset
    // mascot width=60, right offset=6 -> offset_x = -6 -> inward = 60 - (-6) = 66
    BOOST_TEST(r_v3p.ssf_plan->background_repeat_x == SkinBgRepeat::Tile);
    BOOST_TEST(r_v3p.ssf_plan->background_repeat_y == SkinBgRepeat::Stretch);
    BOOST_TEST(r_v3p.ssf_plan->background_padding ==
               (SkinInsets{18, 30, 66, 16}));
    BOOST_TEST(r_v3p.ssf_plan->layout.has(kSkinLayoutSeparatorColor));
    BOOST_TEST_EQ(r_v3p.ssf_plan->layout.separator_color, 0xFF445566u);
    BOOST_TEST_EQ(r_v3p.ssf_plan->layout.separator_left, 12);
    BOOST_TEST_EQ(r_v3p.ssf_plan->layout.separator_right, 14);
    BOOST_TEST_EQ(r_v3p.ssf_plan->sprites[0].offset_x, -6);
    BOOST_TEST_EQ(r_v3p.ssf_plan->sprites[0].offset_y, 4);
  }

  // 3) All 5 INI encodings: UTF-16LE BOM, UTF-16LE no-BOM, UTF-8 BOM, UTF-8,
  //    and CP936 GBK Chinese names
  {
    const auto bg_png = MakeTestPngBytes(120, 80, 0x10, 0x20, 0x30, 0xFF);
    // UTF-16LE without BOM
    {
      const std::wstring w =
          L"[General]\r\nskin_name=NoBom16\r\n[Scheme_H1]\r\npic=bg.png\r\n";
      std::vector<uint8_t> bytes;
      for (wchar_t c : w) {
        bytes.push_back(static_cast<uint8_t>(c & 0xFFu));
        bytes.push_back(static_cast<uint8_t>((c >> 8) & 0xFFu));
      }
      SsfSkinDocument doc;
      BOOST_TEST(ParseSsfIni(bytes.data(), bytes.size(), SsfIniLimits{}, &doc));
      BOOST_TEST(doc.encoding == SsfIniEncoding::kUtf16LeNoBom);
      BOOST_TEST(doc.skin_name == L"NoBom16");
    }
    // UTF-8 with BOM
    {
      const std::string s =
          "\xEF\xBB\xBF[General]\nskin_name=\xE5\x88\x9D\xE9\x9F\xB3\n"
          "[Scheme_H1]\npic=bg.png\n";
      SsfSkinDocument doc;
      BOOST_TEST(ParseSsfIni(reinterpret_cast<const uint8_t*>(s.data()),
                             s.size(), SsfIniLimits{}, &doc));
      BOOST_TEST(doc.encoding == SsfIniEncoding::kUtf8Bom);
      BOOST_TEST(doc.skin_name == L"\u521D\u97F3");
    }
    // Strict CP936 GBK Chinese name ("背景" = B1 B3 BE B0)
    {
      const std::string s =
          "[General]\r\nskin_name=\xB1\xB3\xBE\xB0\r\n"
          "[Scheme_H1]\r\npic=bg.png\r\n";
      const std::vector<uint8_t> gbk_bytes(s.begin(), s.end());
      SsfSkinDocument doc;
      BOOST_TEST(ParseSsfIni(gbk_bytes.data(), gbk_bytes.size(),
                             SsfIniLimits{}, &doc));
      BOOST_TEST(doc.encoding == SsfIniEncoding::kCp936);
      BOOST_TEST(doc.skin_name == L"\u80CC\u666F");
      const auto zip = BuildTestZip({{"skin.ini", gbk_bytes}, {"bg.png", bg_png}});
      const SkinImportResult r = ImportSsfBytes(zip.data(), zip.size());
      BOOST_TEST(r.ok && r.ssf_plan.has_value());
      BOOST_TEST(r.ssf_plan->name == L"\u80CC\u666F");
    }
  }

  // 4) Scheme V1 (vertical + BottomRight V1 custom align) & Split H2
  {
    const auto bg_png = MakeTestPngBytes(240, 200, 0x20, 0x30, 0x40, 0xFF);
    const auto pbg_png = MakeTestPngBytes(200, 60, 0x40, 0x50, 0x60, 0xFF);
    const auto sp_png = MakeTestPngBytes(40, 40, 0xAA, 0xBB, 0xCC, 0xFF);

    // V1 only
    {
      const auto ini = MakeUtf16LeSkinIni(
          L"[General]\r\nskin_name=VertSkin\r\n"
          L"[Scheme_V1]\r\n"
          L"pic=bg.png\r\n"
          L"layout_horizontal=0,20,20\r\n"
          L"layout_vertical=0,30,30\r\n"
          L"pinyin_marge=20,4,16,12\r\n"
          L"zhongwen_marge=8,14,18,10\r\n"
          L"custom_cnt=1\r\n"
          L"custom0=sp.png\r\n"
          L"custom0_display=1\r\n"
          L"custom0_align=0,0,0,0,0,2,0,2,6,0\r\n");
      const auto zip = BuildTestZip({
          {"skin.ini", ini},
          {"bg.png", bg_png},
          {"sp.png", sp_png},
      });
      const SkinImportResult r = ImportSsfBytes(zip.data(), zip.size());
      BOOST_TEST(r.ok && r.ssf_plan.has_value());
      BOOST_TEST(r.ssf_plan->scheme_kind == SsfSchemeKind::kSchemeV1);
      BOOST_TEST(!r.ssf_plan->layout.horizontal);
      BOOST_TEST_EQ(r.ssf_plan->sprites.size(), 1u);
      BOOST_TEST(r.ssf_plan->sprites[0].anchor == SkinAnchor::BottomRight);
      BOOST_TEST(r.ssf_plan->sprites[0].pivot == SkinAnchor::BottomRight);
    }

    // H2 only (split preedit_background + candidate background)
    {
      const auto ini = MakeUtf16LeSkinIni(
          L"[General]\r\nskin_name=SplitH2\r\n"
          L"[Scheme_H2]\r\n"
          L"pinyin_pic=pbg.png\r\n"
          L"pinyin_layout_horizontal=0,10,10\r\n"
          L"pinyin_layout_vertical=0,8,8\r\n"
          L"pinyin_marge=10,4,12,12\r\n"
          L"zhongwen_pic=bg.png\r\n"
          L"zhongwen_layout_horizontal=1,15,15\r\n"
          L"zhongwen_layout_vertical=1,12,12\r\n"
          L"zhongwen_marge=12,10,14,14\r\n"
          L"cand_custom0=sp.png\r\n"
          L"cand_custom0_display=1\r\n"
          L"cand_custom0_align=0,0,0,0,1,0,0,2,3,0\r\n");
      const auto zip = BuildTestZip({
          {"skin.ini", ini},
          {"pbg.png", pbg_png},
          {"bg.png", bg_png},
          {"sp.png", sp_png},
      });
      const SkinImportResult r = ImportSsfBytes(zip.data(), zip.size());
      BOOST_TEST(r.ok && r.ssf_plan.has_value());
      BOOST_TEST(r.ssf_plan->scheme_kind == SsfSchemeKind::kSchemeH2);
      BOOST_TEST(r.ssf_plan->layout.horizontal);
      BOOST_TEST(r.ssf_plan->preedit_background_asset_index >= 0);
      BOOST_TEST(r.ssf_plan->background_asset_index >= 0);
      BOOST_TEST(r.ssf_plan->preedit_background_slice ==
                 (SkinInsets{10, 8, 10, 8}));
      BOOST_TEST(r.ssf_plan->background_repeat_x == SkinBgRepeat::Tile);
      BOOST_TEST(r.ssf_plan->background_repeat_y == SkinBgRepeat::Tile);
      BOOST_TEST_EQ(r.ssf_plan->sprites.size(), 1u);

      // Verify H2 draft publishes cleanly
      SkinDraft draft = CreateDraftFromImport(r, L"SplitH2");
      const fs::path h2_dir =
          FixtureRoot() / (L"waveb-h2-" + std::to_wstring(GetTickCount64()));
      BOOST_TEST(PublishSkin(h2_dir, draft).status == SkinStoreStatus::kOk);
    }
  }

  // 5) BMP color-key transparency pixel verification
  {
    // Pixel 0: B=0xFF, G=0x00, R=0xFF (magenta = Sogou BGR 0xFF00FF -> key!)
    // Pixel 1: B=0x10, G=0x80, R=0xE0 (non-matching -> preserved opaque!)
    const auto bmp = MakeTwoColorBmpBytes(20, 20, 0xFF, 0x00, 0xFF,
                                          0x10, 0x80, 0xE0);
    const auto ini = MakeUtf16LeSkinIni(
        L"[General]\r\nskin_name=ColorKey\r\n"
        L"[Scheme_H1]\r\n"
        L"pic=bg.bmp\r\n"
        L"transparent_color_enable=1\r\n"
        L"transparent_color=0xFF00FF\r\n");
    const auto zip = BuildTestZip({{"skin.ini", ini}, {"bg.bmp", bmp}});
    const SkinImportResult r = ImportSsfBytes(zip.data(), zip.size());
    BOOST_TEST(r.ok && r.assets.size() == 1u);
    SkinAnimation decoded;
    SkinPngLimits png_limits;
    BOOST_TEST(DecodeSkinPng(r.assets[0].png_bytes, png_limits, wic.Get(), 1,
                             nullptr, &decoded));
    BOOST_TEST_EQ(decoded.frames.size(), 1u);
    const auto& px = decoded.frames[0]->pbgra;
    // Pixel 0 (keyed magenta) -> transparent black (0, 0, 0, 0)
    BOOST_TEST_EQ(px[0], 0u);
    BOOST_TEST_EQ(px[1], 0u);
    BOOST_TEST_EQ(px[2], 0u);
    BOOST_TEST_EQ(px[3], 0u);
    // Pixel 1 (non-matching) -> opaque (B=0x10, G=0x80, R=0xE0, A=0xFF)
    BOOST_TEST_EQ(px[4], 0x10u);
    BOOST_TEST_EQ(px[5], 0x80u);
    BOOST_TEST_EQ(px[6], 0xE0u);
    BOOST_TEST_EQ(px[7], 0xFFu);
  }

  // 6) 5-sprite truncation to 4 + unverified align -> gallery-only with warnings
  {
    const auto bg = MakeTestPngBytes(300, 120, 0x30, 0x30, 0x30, 0xFF);
    const auto sp = MakeTestPngBytes(20, 20, 0xEE, 0xCC, 0xAA, 0xFF);
    const auto ini = MakeUtf16LeSkinIni(
        L"[General]\r\nskin_name=ManySprites\r\n"
        L"[Scheme_H1]\r\n"
        L"pic=bg.png\r\n"
        L"custom_cnt=6\r\n"
        L"custom0=s0.png\r\ncustom0_display=1\r\ncustom0_align=0,0,0,0,1,0,0,2,3,0\r\n"
        L"custom1=s1.png\r\ncustom1_display=1\r\ncustom1_align=0,0,0,0,1,0,1,0,1,0\r\n"
        L"custom2=s2.png\r\ncustom2_display=1\r\ncustom2_align=0,0,0,0,0,2,0,2,9,0\r\n"
        L"custom3=s3.png\r\ncustom3_display=1\r\ncustom3_align=0,0,0,0,0,2,1,0,7,0\r\n"
        L"custom4=s4.png\r\ncustom4_display=1\r\ncustom4_align=0,0,0,0,1,0,0,2,3,0\r\n"
        L"custom5=s5.png\r\ncustom5_display=1\r\ncustom5_align=0,0,0,0,2,1,0,2,6,1\r\n");
    const auto zip = BuildTestZip({
        {"skin.ini", ini},
        {"bg.png", bg},
        {"s0.png", sp},
        {"s1.png", sp},
        {"s2.png", sp},
        {"s3.png", sp},
        {"s4.png", sp},
        {"s5.png", sp},
    });
    const SkinImportResult r = ImportSsfBytes(zip.data(), zip.size());
    BOOST_TEST(r.ok && r.ssf_plan.has_value());
    BOOST_TEST_EQ(r.ssf_plan->sprites.size(), 4u);
    BOOST_TEST(r.warnings.size() >= 2u);
    bool s4_gallery = false;
    bool s5_gallery = false;
    for (const auto& a : r.assets) {
      if (a.source_label == L"s4.png")
        s4_gallery = a.is_gallery_only;
      if (a.source_label == L"s5.png")
        s5_gallery = a.is_gallery_only;
    }
    BOOST_TEST(s4_gallery);
    BOOST_TEST(s5_gallery);
  }

  // 7) Legacy scheme-less fallback warning + exclusion of comp_* / *_former.*
  {
    const auto big_preview = MakeTestPngBytes(510, 165, 0xFF, 0x00, 0x00, 0xFF);
    const auto real_bg = MakeTestPngBytes(200, 100, 0x00, 0xFF, 0x00, 0xFF);
    const auto ini = MakeUtf16LeSkinIni(L"[General]\r\nskin_name=Legacy\r\n");
    const auto zip = BuildTestZip({
        {"skin.ini", ini},
        {"comp_999.png", big_preview},
        {"12345_former.png", big_preview},
        {"real_bg.png", real_bg},
    });
    const SkinImportResult r = ImportSsfBytes(zip.data(), zip.size());
    BOOST_TEST(r.ok);
    BOOST_TEST(!r.ssf_plan.has_value());
    BOOST_TEST(!r.warnings.empty());
    BOOST_TEST(r.suggested_background_index >= 0);
    BOOST_TEST(r.assets[static_cast<size_t>(r.suggested_background_index)]
                   .source_label == L"real_bg.png");
  }

  // 8) Malformed Skin v1 / Skin v3 / INI / security rejections
  {
    const auto bg = MakeTestPngBytes(64, 64, 0x11, 0x22, 0x33, 0xFF);
    const auto good_ini = MakeUtf16LeSkinIni(
        L"[General]\r\nskin_name=X\r\n[Scheme_H1]\r\npic=bg.png\r\n");

    // 8a) Unsupported Skin version (2)
    {
      auto bad_ver = BuildTestSkinV1({{L"skin.ini", good_ini}, {L"bg.png", bg}});
      bad_ver[4] = 2u;
      BOOST_TEST(!InspectSsfBytes(bad_ver.data(), bad_ver.size()).ok);
    }
    // 8b) Skin v1 totalSize mismatch
    {
      auto bad_sz = BuildTestSkinV1({{L"skin.ini", good_ini}, {L"bg.png", bg}});
      bad_sz[8] ^= 0x01u;
      BOOST_TEST(!InspectSsfBytes(bad_sz.data(), bad_sz.size()).ok);
    }
    // 8c) Skin v1 offsetTableSize not divisible by 4
    {
      auto bad_ots = BuildTestSkinV1({{L"skin.ini", good_ini}, {L"bg.png", bg}});
      bad_ots[12] = 6u;
      BOOST_TEST(!InspectSsfBytes(bad_ots.data(), bad_ots.size()).ok);
    }
    // 8d) Skin v1 overlapping entry offsets
    {
      auto overlap = BuildTestSkinV1({{L"skin.ini", good_ini}, {L"bg.png", bg}});
      // Copy entry 0 offset into entry 1 offset -> overlap + duplicate path
      std::memcpy(overlap.data() + 20, overlap.data() + 16, 4);
      BOOST_TEST(!InspectSsfBytes(overlap.data(), overlap.size()).ok);
    }
    // 8e) File occupying parent path of another entry
    {
      const auto zip = BuildTestZip({
          {"skin.ini", good_ini},
          {"dir", {'x'}},
          {"dir/bg.png", bg},
      });
      BOOST_TEST(!InspectSsfBytes(zip.data(), zip.size()).ok);
    }
    // 8f) Skin v3 non-16-byte ciphertext, corrupt padding, bad Adler-32, and
    //     zero key leakage in error messages
    {
      auto v3_unaligned =
          BuildTestSkinV3({{L"skin.ini", good_ini}, {L"bg.png", bg}});
      v3_unaligned.pop_back();
      const auto r1 = InspectSsfBytes(v3_unaligned.data(), v3_unaligned.size());
      BOOST_TEST(!r1.ok);
      BOOST_TEST(r1.diagnostic.find("5236461A") == std::string::npos);

      // Corrupt trailing padding byte after zlib stream
      const auto inner =
          BuildSkinV1InnerBuffer({{L"skin.ini", good_ini}, {L"bg.png", bg}});
      const auto zstream = BuildStoredZlibStream(inner);
      std::vector<uint8_t> plain_bad_pad;
      AppendU32(&plain_bad_pad, static_cast<uint32_t>(inner.size()));
      plain_bad_pad.insert(plain_bad_pad.end(), zstream.begin(), zstream.end());
      const size_t pad = 16u - (plain_bad_pad.size() % 16u);
      plain_bad_pad.resize(plain_bad_pad.size() + pad, 0x5Au);  // invalid pad!
      const auto v3_bad_pad = EncryptTestSkinV3Plaintext(plain_bad_pad);
      const auto r2 = InspectSsfBytes(v3_bad_pad.data(), v3_bad_pad.size());
      BOOST_TEST(!r2.ok);
      BOOST_TEST_EQ(r2.error_code, "v3_invalid_padding");

      // Corrupt Adler-32 checksum in zlib trailer
      auto z_bad_adler = zstream;
      z_bad_adler.back() ^= 0xFFu;
      std::vector<uint8_t> plain_bad_adler;
      AppendU32(&plain_bad_adler, static_cast<uint32_t>(inner.size()));
      plain_bad_adler.insert(plain_bad_adler.end(), z_bad_adler.begin(),
                             z_bad_adler.end());
      const size_t pad2 = 16u - (plain_bad_adler.size() % 16u);
      plain_bad_adler.resize(plain_bad_adler.size() + pad2,
                             static_cast<uint8_t>(pad2));
      const auto v3_bad_adler = EncryptTestSkinV3Plaintext(plain_bad_adler);
      BOOST_TEST(!InspectSsfBytes(v3_bad_adler.data(), v3_bad_adler.size()).ok);
    }
    // 8g) Duplicate recognized key, invalid layout mode (2), non-positive
    //     nine-slice center, injected font delimiter, unsafe pic reference
    {
      const auto dup_ini = MakeUtf16LeSkinIni(
          L"[General]\r\nskin_name=A\r\nskin_name=B\r\n");
      const auto z1 = BuildTestZip({{"skin.ini", dup_ini}, {"bg.png", bg}});
      BOOST_TEST(!ImportSsfBytes(z1.data(), z1.size()).ok);

      const auto bad_mode = MakeUtf16LeSkinIni(
          L"[Scheme_H1]\r\npic=bg.png\r\n"
          L"layout_horizontal=2,10,10\r\nlayout_vertical=0,10,10\r\n");
      const auto z2 = BuildTestZip({{"skin.ini", bad_mode}, {"bg.png", bg}});
      BOOST_TEST(!ImportSsfBytes(z2.data(), z2.size()).ok);

      const auto bad_slice = MakeUtf16LeSkinIni(
          L"[Scheme_H1]\r\npic=bg.png\r\n"
          L"layout_horizontal=0,32,32\r\nlayout_vertical=0,10,10\r\n");
      const auto z3 = BuildTestZip({{"skin.ini", bad_slice}, {"bg.png", bg}});
      BOOST_TEST(!ImportSsfBytes(z3.data(), z3.size()).ok);

      const auto bad_font = MakeUtf16LeSkinIni(
          L"[Display]\r\nfont_en=Arial,Evil\r\n"
          L"[Scheme_H1]\r\npic=bg.png\r\n");
      const auto z4 = BuildTestZip({{"skin.ini", bad_font}, {"bg.png", bg}});
      BOOST_TEST(!ImportSsfBytes(z4.data(), z4.size()).ok);

      const auto unsafe_pic = MakeUtf16LeSkinIni(
          L"[Scheme_H1]\r\npic=../evil.png\r\n");
      const auto z5 = BuildTestZip({{"skin.ini", unsafe_pic}, {"bg.png", bg}});
      BOOST_TEST(!ImportSsfBytes(z5.data(), z5.size()).ok);

      const auto missing_pic = MakeUtf16LeSkinIni(
          L"[Scheme_H1]\r\npic=missing.png\r\n");
      const auto z6 = BuildTestZip({{"skin.ini", missing_pic}, {"bg.png", bg}});
      BOOST_TEST(!ImportSsfBytes(z6.data(), z6.size()).ok);
    }
  }
}

void TestWaveDEditorBridgeAndSsfRoundTrip() {
  Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
  BOOST_TEST(SUCCEEDED(CoCreateInstance(
      CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
      IID_PPV_ARGS(wic.ReleaseAndGetAddressOf()))));

  const fs::path base =
      FixtureRoot() / (L"waved-bridge-" + std::to_wstring(GetTickCount64()));
  const fs::path user_dir = base / L"user";
  const fs::path shared_dir = base / L"shared";

  const auto bg_png = MakeTestPngBytes(352, 164, 0xF5, 0xF0, 0xE8, 0xFF);
  const auto extra_sp_png = MakeTestPngBytes(64, 64, 0x20, 0x80, 0xE0, 0xFF);
  const auto preview_png = MakeTestPngBytes(510, 165, 0xCC, 0xCC, 0xCC, 0xFF);
  const auto anim_apng = BuildSyntheticApng(
      wic.Get(), 181, 154, 0,
      {
          {181, 154, 0, 0, 90, 1000, 0, 0, 0x20, 0xC0, 0xB0, 0xFF},
          {181, 154, 0, 0, 90, 1000, 0, 0, 0xE0, 0x40, 0x90, 0xFF},
      });
  const auto ini = MakeUtf16LeSkinIni(
      L"[General]\r\n"
      L"skin_name=MikuWaveD\r\n"
      L"skin_author=biblion\r\n"
      L"preview_comp=comp_462086.png\r\n"
      L"[Display]\r\n"
      L"font_size=16\r\n"
      L"font_ch=幼圆\r\n"
      L"font_en=Arial\r\n"
      L"pinyin_color=0x5C2E2E\r\n"
      L"zhongwen_first_color=0x793E3E\r\n"
      L"zhongwen_color=0x6F4000\r\n"
      L"comphint_color=0x800040\r\n"
      L"[Scheme_H1]\r\n"
      L"pic=skin2.png\r\n"
      L"layout_horizontal=0,65,280\r\n"
      L"layout_vertical=0,136,22\r\n"
      L"pinyin_marge=94,0,48,39\r\n"
      L"zhongwen_marge=22,14,46,0\r\n"
      L"custom_cnt=1\r\n"
      L"custom0=ov_custom01.png\r\n"
      L"custom0_display=1\r\n"
      L"custom0_align=0,0,0,0,1,0,0,2,6,0\r\n");

  const auto ssf_bytes = BuildTestZip({
      {"skin.ini", ini},
      {"skin2.png", bg_png},
      {"ov_custom01.png", anim_apng},
      {"comp_462086.png", preview_png},
      {"extra_deco.png", extra_sp_png},
  });
  const fs::path ssf_path = base / L"miku-synth.ssf";
  WriteBinaryFile(
      ssf_path,
      std::string(reinterpret_cast<const char*>(ssf_bytes.data()),
                  ssf_bytes.size()));
  const fs::path apng_path = base / L"extra-anim.apng";
  WriteBinaryFile(
      apng_path,
      std::string(reinterpret_cast<const char*>(anim_apng.data()),
                  anim_apng.size()));

  std::vector<std::pair<std::wstring, hare::SkinFields>> sent;
  std::vector<std::function<void()>> ui_queue;
  bool host_busy = false;
  std::string current_active;
  auto flush = [&]() {
    while (!ui_queue.empty()) {
      auto batch = std::move(ui_queue);
      ui_queue.clear();
      for (auto& fn : batch)
        fn();
    }
  };
  auto find_last = [&](const wchar_t* verb) -> const hare::SkinFields* {
    for (auto it = sent.rbegin(); it != sent.rend(); ++it) {
      if (it->first == verb)
        return &it->second;
    }
    return nullptr;
  };

  hare::SkinPanelHostCallbacks cb;
  cb.user_dir = user_dir;
  cb.shared_dir = shared_dir;
  cb.synchronous_workers_for_test = true;
  cb.post_message = [&](const std::wstring& raw) {
    std::wstring v;
    hare::SkinFields f;
    constexpr size_t kHostMsgLimit = 1024u * 1024u;
    BOOST_TEST(hare::ParseSkinMessageStrict(raw, &v, &f, nullptr, kHostMsgLimit,
                                            kHostMsgLimit));
    sent.emplace_back(std::move(v), std::move(f));
  };
  cb.post_ui_task = [&](std::function<void()> fn) -> bool {
    ui_queue.push_back(std::move(fn));
    return true;
  };
  cb.is_host_busy = [&]() { return host_busy; };
  cb.set_host_busy = [&](bool on) { host_busy = on; };
  cb.read_active_skin_id = [&]() { return current_active; };
  cb.run_deploy_skin = [&](const std::string& target,
                           const FileHashSnapshot&) {
    SkinDeployResult r;
    r.status = SkinDeployStatus::kOk;
    current_active = target;
    r.new_file_hash = 0xAABBCCDDULL;
    return r;
  };
  cb.get_window_dpi = []() { return 96u; };

  hare::SkinPanelController ctrl(std::move(cb));

  // 1) Import .ssf -> immediately reflects background, 9-slice, padding,
  //    animated sprite, layout, rows, all 22 colors, scheme H1, gallery_only!
  sent.clear();
  BOOST_TEST(ctrl.HandleMessage(
      hare::EncodeSkinMessage(
          L"skin.import",
          {{L"request", L"1"}, {L"source", L"drop"}, {L"mode", L"new"}}),
      {ssf_path}, true));
  flush();
  const auto* imp_res = find_last(L"skin.result");
  BOOST_TEST(imp_res != nullptr && imp_res->at(L"ok") == L"1");
  const auto* d0 = find_last(L"skin.draft");
  BOOST_TEST(d0 != nullptr);
  BOOST_TEST(d0->at(L"from_ssf") == L"1");
  BOOST_TEST(d0->at(L"ssf_scheme") == L"H1");
  BOOST_TEST(d0->at(L"name") == L"MikuWaveD");
  BOOST_TEST(d0->at(L"author") == L"biblion");
  BOOST_TEST(d0->at(L"l_bg_mode") == L"nine_slice");
  BOOST_TEST(d0->at(L"l_bg_sl") == L"65");
  BOOST_TEST(d0->at(L"l_bg_st") == L"136");
  BOOST_TEST(d0->at(L"l_bg_sr") == L"280");
  BOOST_TEST(d0->at(L"l_bg_sb") == L"22");
  BOOST_TEST(d0->at(L"l_bg_pl") == L"46");
  BOOST_TEST(d0->at(L"l_bg_pt") == L"94");
  BOOST_TEST(d0->at(L"l_bg_pr") == L"181");
  BOOST_TEST(d0->at(L"l_bg_pb") == L"14");
  BOOST_TEST(d0->at(L"l_rows") == L"v1:94,0,48,39,22,14,46,0,16");
  BOOST_TEST(d0->at(L"l_layout").find(L"inline_preedit=0") != std::wstring::npos);
  BOOST_TEST(d0->at(L"l_layout").find(L"horizontal=1") != std::wstring::npos);
  BOOST_TEST(d0->at(L"l_layout").find(L"font_point=12") != std::wstring::npos);
  BOOST_TEST(d0->at(L"l_colors").find(L"FF5C2E2E") != std::wstring::npos);
  BOOST_TEST(d0->at(L"l_colors").find(L"FF6F4000") != std::wstring::npos);
  BOOST_TEST(d0->at(L"assets").find(L"comp_462086.png,510,165,1,0,1,0") !=
             std::wstring::npos);
  BOOST_TEST(d0->at(L"assets").find(L"ov_custom01.png,181,154,0,1,2,90") !=
             std::wstring::npos);

  const std::wstring draft_id = d0->at(L"draft");
  const std::wstring skin_id_w = d0->at(L"skin_id");
  const std::wstring bg_aid = d0->at(L"l_bg_asset");
  const std::wstring sp_aid = d0->at(L"l_sp_asset");
  const std::wstring l_colors_orig = d0->at(L"l_colors");

  // Locate extra_deco.png asset ID from assets wire string
  std::wstring extra_aid;
  {
    const std::wstring& assets_wire = d0->at(L"assets");
    const size_t pos = assets_wire.find(L",extra_deco.png,");
    BOOST_TEST(pos != std::wstring::npos);
    if (pos != std::wstring::npos) {
      const size_t start = assets_wire.rfind(L';', pos);
      const size_t id_start =
          (start == std::wstring::npos) ? 3u : (start + 1u);
      extra_aid = assets_wire.substr(id_start, pos - id_start);
    }
  }
  BOOST_TEST(!extra_aid.empty());

  // 2) Import standalone .apng file into the active draft (mode=add)
  sent.clear();
  BOOST_TEST(ctrl.HandleMessage(
      hare::EncodeSkinMessage(L"skin.import",
                              {{L"request", L"2"},
                               {L"source", L"drop"},
                               {L"mode", L"add"},
                               {L"draft", draft_id},
                               {L"revision", L"1"}}),
      {apng_path}, true));
  flush();
  const auto* apng_res = find_last(L"skin.result");
  BOOST_TEST(apng_res != nullptr && apng_res->at(L"ok") == L"1");
  const auto* d_after_apng = find_last(L"skin.draft");
  BOOST_TEST(d_after_apng != nullptr);
  BOOST_TEST(d_after_apng->at(L"assets").find(L"extra-anim.apng,181,154,0,1,2,90") !=
             std::wstring::npos);
  const uint64_t rev_after_apng =
      std::stoull(std::string(d_after_apng->at(L"revision").begin(),
                              d_after_apng->at(L"revision").end()));

  // 3) Edit with grouped l_sprites (2 sprites), l_layout, l_rows, l_repeat,
  //    l_colors, padding=270,512 and preview at animMs=0 and animMs=90!
  const std::wstring two_sprites =
      L"v1:" + sp_aid + L",top_right,top_right,0,0,1,foreground;" + extra_aid +
      L",bottom_left,bottom_left,4,-4,0.75,behind_text";
  const std::wstring edited_layout =
      L"v1:inline_preedit=0;horizontal=1;spacing=22;candidate_spacing=28;"
      L"font_face=Arial%3A0000%3A007f%2C%E5%B9%BC%E5%9C%86;font_point=12;"
      L"label_format=%25s.";
  const std::wstring edited_rows = L"v1:94,0,48,39,22,14,46,0,16";
  const std::wstring edited_repeat = L"v1:tile,stretch";

  auto send_preview = [&](uint64_t req, uint64_t rev, uint64_t anim_ms) {
    sent.clear();
    ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"skin.preview",
        {{L"request", std::to_wstring(req)},
         {L"draft", draft_id},
         {L"revision", std::to_wstring(rev)},
         {L"preview_theme", L"light"},
         {L"dpi", L"96"},
         {L"animMs", std::to_wstring(anim_ms)},
         {L"l_bg_asset", bg_aid},
         {L"l_bg_mode", L"nine_slice"},
         {L"l_repeat", edited_repeat},
         {L"l_bg_sl", L"65"},
         {L"l_bg_st", L"136"},
         {L"l_bg_sr", L"280"},
         {L"l_bg_sb", L"22"},
         {L"l_bg_pl", L"46"},
         {L"l_bg_pt", L"94"},
         {L"l_bg_pr", L"270"},
         {L"l_bg_pb", L"512"},
         {L"l_sprites", two_sprites},
         {L"l_layout", edited_layout},
         {L"l_rows", edited_rows},
         {L"l_colors", l_colors_orig}}));
    flush();
  };

  send_preview(10, rev_after_apng + 1, 0);
  const auto* f0 = find_last(L"skin.frame");
  BOOST_TEST(f0 != nullptr);
  BOOST_TEST(f0->at(L"skin_applied") == L"1");
  BOOST_TEST(f0->at(L"is_animated") == L"1");
  BOOST_TEST(f0->at(L"frame_count") == L"2");
  BOOST_TEST(f0->at(L"first_delay_ms") == L"90");
  BOOST_TEST(f0->at(L"anim_ms") == L"0");
  BOOST_TEST(f0->at(L"has_sprite") == L"1");
  BOOST_TEST(f0->at(L"sprite_rects").find(L';') != std::wstring::npos);
  const std::wstring f0_png = f0->at(L"png");

  send_preview(11, rev_after_apng + 2, 90);
  const auto* f1 = find_last(L"skin.frame");
  BOOST_TEST(f1 != nullptr);
  BOOST_TEST(f1->at(L"skin_applied") == L"1");
  BOOST_TEST(f1->at(L"anim_ms") == L"90");
  BOOST_TEST(f1->at(L"png") != f0_png);

  // 4) Strict atomic rejections (must fail with field-specific errors and
  //    leave draft valid & untouched!)
  const uint64_t next_rev = rev_after_apng + 3;
  // 4a) Simultaneous legacy l_sp_ox + grouped l_sprites -> skin_protocol_error
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.preview",
      {{L"request", L"20"},
       {L"draft", draft_id},
       {L"revision", std::to_wstring(next_rev)},
       {L"l_sprites", two_sprites},
       {L"l_sp_ox", L"5"}}));
  const auto* r_both = find_last(L"skin.result");
  BOOST_TEST(r_both != nullptr && r_both->at(L"ok") == L"0" &&
             r_both->at(L"code") == L"skin_protocol_error" &&
             r_both->at(L"field") == L"l_sprites");

  // 4b) Bogus draft asset ID in l_sprites
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.preview",
      {{L"request", L"21"},
       {L"draft", draft_id},
       {L"revision", std::to_wstring(next_rev)},
       {L"l_sprites", L"v1:asset-bogus,top_right,top_right,0,0,1,foreground"}}));
  const auto* r_bogus = find_last(L"skin.result");
  BOOST_TEST(r_bogus != nullptr && r_bogus->at(L"ok") == L"0" &&
             r_bogus->at(L"code") == L"skin_invalid_draft" &&
             r_bogus->at(L"field") == L"l_sprites");

  // 4c) Padding 513 rejected
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.preview",
      {{L"request", L"22"},
       {L"draft", draft_id},
       {L"revision", std::to_wstring(next_rev)},
       {L"l_bg_pr", L"513"}}));
  const auto* r_pad513 = find_last(L"skin.result");
  BOOST_TEST(r_pad513 != nullptr && r_pad513->at(L"ok") == L"0" &&
             r_pad513->at(L"code") == L"skin_invalid_draft" &&
             r_pad513->at(L"field") == L"l_bg_padding");

  // 4d) Malformed l_layout (label_format=%n, unknown key, font_point=97)
  for (const wchar_t* bad_lo :
       {L"v1:label_format=%25n", L"v1:label_format=%25s%25s",
        L"v1:font_face=%2CArial", L"v1:font_point=97", L"v1:unknown=1"}) {
    sent.clear();
    ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"skin.preview",
        {{L"request", L"23"},
         {L"draft", draft_id},
         {L"revision", std::to_wstring(next_rev)},
         {L"l_layout", bad_lo}}));
    const auto* r_lo = find_last(L"skin.result");
    BOOST_TEST(r_lo != nullptr && r_lo->at(L"ok") == L"0" &&
               r_lo->at(L"code") == L"skin_invalid_draft" &&
               r_lo->at(L"field") == L"l_layout");
  }

  // 4e) Malformed l_repeat & l_rows & l_colors
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.preview", {{L"request", L"24"},
                        {L"draft", draft_id},
                        {L"revision", std::to_wstring(next_rev)},
                        {L"l_repeat", L"v1:mirror,stretch"}}));
  BOOST_TEST(find_last(L"skin.result")->at(L"field") == L"l_repeat");

  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.preview", {{L"request", L"25"},
                        {L"draft", draft_id},
                        {L"revision", std::to_wstring(next_rev)},
                        {L"l_rows", L"v1:1,2,3,4,5,6,7,8,129"}}));
  BOOST_TEST(find_last(L"skin.result")->at(L"field") == L"l_rows");

  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.preview", {{L"request", L"26"},
                        {L"draft", draft_id},
                        {L"revision", std::to_wstring(next_rev)},
                        {L"l_colors", L"v1:99=FF000000"}}));
  BOOST_TEST(find_last(L"skin.result")->at(L"field") == L"l_colors");

  // 4f) Stale revision rejected on skin.save
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.save",
      {{L"request", L"27"}, {L"draft", draft_id}, {L"revision", L"1"}}));
  const auto* r_stale = find_last(L"skin.result");
  BOOST_TEST(r_stale != nullptr && r_stale->at(L"ok") == L"0" &&
             r_stale->at(L"code") == L"skin_protocol_error");

  // 5) Save -> Apply -> Reopen -> Verify full round-trip -> Clear!
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.apply",
      {{L"request", L"30"},
       {L"save", L"1"},
       {L"draft", draft_id},
       {L"revision", std::to_wstring(next_rev)},
       {L"l_bg_asset", bg_aid},
       {L"l_bg_mode", L"nine_slice"},
       {L"l_repeat", edited_repeat},
       {L"l_bg_sl", L"65"},
       {L"l_bg_st", L"136"},
       {L"l_bg_sr", L"280"},
       {L"l_bg_sb", L"22"},
       {L"l_bg_pl", L"46"},
       {L"l_bg_pt", L"94"},
       {L"l_bg_pr", L"270"},
       {L"l_bg_pb", L"512"},
       {L"l_sprites", two_sprites},
       {L"l_layout", edited_layout},
       {L"l_rows", edited_rows},
       {L"l_colors", l_colors_orig}}));
  flush();
  const auto* save_app = find_last(L"skin.result");
  BOOST_TEST(save_app != nullptr && save_app->at(L"ok") == L"1" &&
             save_app->at(L"code") == L"skin_applied");
  BOOST_TEST_EQ(current_active,
                std::string(skin_id_w.begin(), skin_id_w.end()));

  // Reopen saved skin and verify every extended field survived disk round-trip
  sent.clear();
  ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.open", {{L"request", L"31"}, {L"id", skin_id_w}, {L"copy", L"0"}}));
  const auto* reopened = find_last(L"skin.draft");
  BOOST_TEST(reopened != nullptr);
  BOOST_TEST(reopened->at(L"l_repeat") == L"v1:tile,stretch");
  BOOST_TEST(reopened->at(L"l_bg_pr") == L"270");
  BOOST_TEST(reopened->at(L"l_bg_pb") == L"512");
  BOOST_TEST(reopened->at(L"l_rows") == L"v1:94,0,48,39,22,14,46,0,16");
  BOOST_TEST(reopened->at(L"l_layout").find(L"candidate_spacing=28") !=
             std::wstring::npos);
  BOOST_TEST(reopened->at(L"l_sprites").find(L';') != std::wstring::npos);
  BOOST_TEST(reopened->at(L"l_colors") == l_colors_orig);
  BOOST_TEST(reopened->at(L"assets").find(L",0,1,2,90") != std::wstring::npos);

  // Clear active skin
  sent.clear();
  ctrl.HandleMessage(
      hare::EncodeSkinMessage(L"skin.clear", {{L"request", L"32"}}));
  flush();
  const auto* clr = find_last(L"skin.result");
  BOOST_TEST(clr != nullptr && clr->at(L"ok") == L"1" &&
             clr->at(L"code") == L"skin_cleared");
  BOOST_TEST(current_active.empty());
}

void TestSkinWireOverflowInlinePreeditConsistency() {
  UIStyle ord_style;
  ord_style.font_point = 14;
  ord_style.inline_preedit = true;

  SkinStyle skin = MakeSampleFullSkin();
  skin.layout.mask = kSkinLayoutInlinePreedit;
  skin.layout.inline_preedit = false;
  SkinStylePtr valid_skin = std::make_shared<const SkinStyle>(skin);
  ord_style.skin = valid_skin;
  const std::wstring plain_archive = SerializeUIStyle(ord_style);
  std::wstring encoded_valid;
  BOOST_TEST(EncodeSkinWireRecord(valid_skin, &encoded_valid));
  BOOST_TEST(CanEncodeSkinWireRecord(valid_skin));

  auto parse_response = [](const std::vector<const char*>& actions,
                           const std::wstring& body,
                           Config* out_cfg,
                           UIStyle* out_style) {
    std::wstring resp = L"action=";
    for (size_t i = 0; i < actions.size(); ++i) {
      if (i > 0)
        resp.push_back(L',');
      resp.append(actions[i], actions[i] + std::strlen(actions[i]));
    }
    resp.push_back(L'\n');
    resp.append(body);
    resp.append(L".\n");
    std::wstring commit;
    Context ctx;
    Status status;
    ResponseParser parser(&commit, &ctx, &status, out_cfg, out_style);
    BOOST_TEST(parser(&resp[0], static_cast<UINT>(resp.size())));
  };

  // (a) Normal response fits -> config.inline_preedit=0 + encoded skin
  {
    std::vector<const char*> actions = {"ctx"};
    std::wstring body = L"ctx.preedit=abc\n";
    const SkinSyncPlan plan = AppendConfigAndStyleResponseActions(
        actions, body, ord_style, plain_archive, true, false,
        kSkinPipeResponseCapacityWchars);
    BOOST_TEST(plan.skin_transmitted);
    BOOST_TEST(!plan.skin_overflowed);
    BOOST_TEST(!plan.effective_inline_preedit);
    BOOST_TEST(plan.append_result == SkinResponseAppendResult::kAppendedSkin);
    BOOST_TEST(body.find(L"config.inline_preedit=0\n") != std::wstring::npos);
    BOOST_TEST(body.find(L"skin=" + encoded_valid + L"\n") != std::wstring::npos);
    Config cfg;
    UIStyle client_style;
    parse_response(actions, body, &cfg, &client_style);
    BOOST_TEST(!cfg.inline_preedit);
    BOOST_TEST(client_style.skin != nullptr);
  }

  // (b) Pipe overflow leaving room for skin=0 -> config.inline_preedit=1 + skin=0
  {
    std::vector<const char*> actions = {"ctx"};
    std::wstring body = L"ctx.preedit=overflow\n";
    const size_t min_len = ComputeResponseLengthWchars(
        actions, body, "config", 24 + 6 + plain_archive.size() + 1);
    const size_t cap = min_len + 6 + 32;  // fits "style=" + "skin=0\n", not full skin
    const SkinSyncPlan plan = AppendConfigAndStyleResponseActions(
        actions, body, ord_style, plain_archive, true, true, cap);
    BOOST_TEST(!plan.skin_transmitted);
    BOOST_TEST(plan.skin_overflowed);
    BOOST_TEST(plan.effective_inline_preedit);
    BOOST_TEST(plan.append_result == SkinResponseAppendResult::kAppendedClear);
    BOOST_TEST(body.find(L"config.inline_preedit=1\n") != std::wstring::npos);
    BOOST_TEST(body.find(L"skin=0\n") != std::wstring::npos);
    Config cfg;
    UIStyle client_style;
    client_style.skin = valid_skin;
    parse_response(actions, body, &cfg, &client_style);
    BOOST_TEST(cfg.inline_preedit);
    BOOST_TEST(client_style.skin == nullptr);
  }

  // (c) Extreme pipe overflow omitting skin=0 -> config.inline_preedit=1, no skin
  {
    std::vector<const char*> actions = {"ctx"};
    std::wstring body = L"ctx.preedit=z\n";
    const size_t tight_cap = ComputeResponseLengthWchars(
        actions, body, "config", 24 + 6 + plain_archive.size() + 1) + 6;
    const SkinSyncPlan plan = AppendConfigAndStyleResponseActions(
        actions, body, ord_style, plain_archive, true, true, tight_cap);
    BOOST_TEST(!plan.skin_transmitted);
    BOOST_TEST(plan.skin_overflowed);
    BOOST_TEST(plan.effective_inline_preedit);
    BOOST_TEST(plan.append_result == SkinResponseAppendResult::kOmittedNoSpace);
    BOOST_TEST(body.find(L"config.inline_preedit=1\n") != std::wstring::npos);
    BOOST_TEST(body.find(L"skin=") == std::wstring::npos);
    Config cfg;
    UIStyle client_style;
    client_style.skin = valid_skin;
    parse_response(actions, body, &cfg, &client_style);
    BOOST_TEST(cfg.inline_preedit);
    BOOST_TEST(client_style.skin == nullptr);
  }

  // (d) Follow-up non-syncing response with last_synced_skin_active=false keeps ordinary inline_preedit
  {
    std::vector<const char*> actions = {"ctx"};
    std::wstring body = L"ctx.preedit=next\n";
    const SkinSyncPlan plan = AppendConfigAndStyleResponseActions(
        actions, body, ord_style, L"", false, false,
        kSkinPipeResponseCapacityWchars);
    BOOST_TEST(!plan.skin_transmitted);
    BOOST_TEST(plan.skin_overflowed);
    BOOST_TEST(plan.effective_inline_preedit);
    BOOST_TEST(body.find(L"config.inline_preedit=1\n") != std::wstring::npos);
  }

  // (e) Intrinsically unencodable skin -> CanEncodeSkinWireRecord=false, ordinary inline_preedit + skin=0
  {
    SkinStyle bad_skin = skin;
    bad_skin.background.asset.filename = std::wstring(kSkinAssetFilenameMaxUnits + 20, L'a') + L".png";
    UIStyle bad_style = ord_style;
    bad_style.skin = std::make_shared<const SkinStyle>(bad_skin);
    BOOST_TEST(!CanEncodeSkinWireRecord(bad_style.skin));
    std::vector<const char*> actions = {"ctx"};
    std::wstring body = L"ctx.preedit=bad\n";
    const SkinSyncPlan plan = AppendConfigAndStyleResponseActions(
        actions, body, bad_style, plain_archive, true, true,
        kSkinPipeResponseCapacityWchars);
    BOOST_TEST(!plan.skin_transmitted);
    BOOST_TEST(plan.skin_overflowed);
    BOOST_TEST(plan.effective_inline_preedit);
    BOOST_TEST(plan.append_result == SkinResponseAppendResult::kAppendedClear);
    BOOST_TEST(body.find(L"config.inline_preedit=1\n") != std::wstring::npos);
    BOOST_TEST(body.find(L"skin=0\n") != std::wstring::npos);
  }

  // (f) Recovery back to valid skin restores config.inline_preedit=0 + skin
  {
    std::vector<const char*> actions = {"ctx"};
    std::wstring body = L"ctx.preedit=ok\n";
    const SkinSyncPlan plan = AppendConfigAndStyleResponseActions(
        actions, body, ord_style, plain_archive, true, false,
        kSkinPipeResponseCapacityWchars);
    BOOST_TEST(plan.skin_transmitted);
    BOOST_TEST(!plan.skin_overflowed);
    BOOST_TEST(!plan.effective_inline_preedit);
    Config cfg;
    UIStyle client_style;
    parse_response(actions, body, &cfg, &client_style);
    BOOST_TEST(!cfg.inline_preedit);
    BOOST_TEST(client_style.skin != nullptr);
  }
}

void TestVariableDelayApngScrubbing() {
  Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
  BOOST_TEST(SUCCEEDED(CoCreateInstance(
      CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
      IID_PPV_ARGS(wic.ReleaseAndGetAddressOf()))));

  const auto var_apng = BuildSyntheticApng(
      wic.Get(), 48, 48, 0,
      {
          {48, 48, 0, 0, 9, 100, 0, 0, 0x20, 0x20, 0xEE, 0xFF},   // frame 0: 90 ms (red)
          {48, 48, 0, 0, 30, 100, 0, 0, 0x20, 0xEE, 0x20, 0xFF},  // frame 1: 300 ms (green)
          {48, 48, 0, 0, 9, 100, 0, 0, 0xEE, 0x20, 0x20, 0xFF},   // frame 2: 90 ms (blue)
      });

  SkinPngInfo info;
  std::string err;
  BOOST_TEST(InspectSkinPng(var_apng, SkinPngLimits{}, &info, &err));
  BOOST_TEST(info.is_animated);
  BOOST_TEST_EQ(info.num_frames, 3u);
  BOOST_TEST_EQ(info.frame_delays_ms.size(), 3u);
  BOOST_TEST_EQ(info.frame_delays_ms[0], 90u);
  BOOST_TEST_EQ(info.frame_delays_ms[1], 300u);
  BOOST_TEST_EQ(info.frame_delays_ms[2], 90u);

  uint64_t next_id = 1;
  SkinAnimation anim;
  BOOST_TEST(DecodeSkinPng(var_apng, SkinPngLimits{}, wic.Get(), 1, &next_id,
                           &anim, &err));
  BOOST_TEST_EQ(anim.cumulative_end_ms.size(), 3u);
  BOOST_TEST_EQ(anim.cumulative_end_ms[0], 90u);
  BOOST_TEST_EQ(anim.cumulative_end_ms[1], 390u);
  BOOST_TEST_EQ(anim.cumulative_end_ms[2], 480u);
  BOOST_TEST_EQ(anim.FrameAt(0).frame_index, 0u);
  BOOST_TEST_EQ(anim.FrameAt(90).frame_index, 1u);
  BOOST_TEST_EQ(anim.FrameAt(180).frame_index, 1u);
  BOOST_TEST_EQ(anim.FrameAt(390).frame_index, 2u);

  const fs::path base =
      FixtureRoot() / (L"var-delay-apng-" + std::to_wstring(GetTickCount64()));
  const fs::path apng_path = base / L"var-delays.apng";
  WriteBinaryFile(
      apng_path,
      std::string(reinterpret_cast<const char*>(var_apng.data()),
                  var_apng.size()));

  std::vector<std::pair<std::wstring, hare::SkinFields>> sent;
  std::vector<std::function<void()>> ui_queue;
  bool host_busy = false;
  auto flush = [&]() {
    while (!ui_queue.empty()) {
      auto batch = std::move(ui_queue);
      ui_queue.clear();
      for (auto& fn : batch)
        fn();
    }
  };
  auto find_last = [&](const wchar_t* verb) -> const hare::SkinFields* {
    for (auto it = sent.rbegin(); it != sent.rend(); ++it) {
      if (it->first == verb)
        return &it->second;
    }
    return nullptr;
  };

  hare::SkinPanelHostCallbacks cb;
  cb.user_dir = base / L"user";
  cb.shared_dir = base / L"shared";
  cb.synchronous_workers_for_test = true;
  cb.post_message = [&](const std::wstring& raw) {
    std::wstring v;
    hare::SkinFields f;
    constexpr size_t kHostMsgLimit = 1024u * 1024u;
    BOOST_TEST(hare::ParseSkinMessageStrict(raw, &v, &f, nullptr, kHostMsgLimit,
                                            kHostMsgLimit));
    sent.emplace_back(std::move(v), std::move(f));
  };
  cb.post_ui_task = [&](std::function<void()> fn) -> bool {
    ui_queue.push_back(std::move(fn));
    return true;
  };
  cb.is_host_busy = [&]() { return host_busy; };
  cb.set_host_busy = [&](bool on) { host_busy = on; };
  cb.get_window_dpi = []() { return 96u; };

  hare::SkinPanelController ctrl(std::move(cb));

  // Import variable-delay APNG -> draft assets expose "90-300-90".
  sent.clear();
  BOOST_TEST(ctrl.HandleMessage(
      hare::EncodeSkinMessage(
          L"skin.import",
          {{L"request", L"1"}, {L"source", L"drop"}, {L"mode", L"new"}}),
      {apng_path}, true));
  flush();
  const auto* draft = find_last(L"skin.draft");
  BOOST_TEST(draft != nullptr);
  BOOST_TEST(draft->at(L"assets").find(L"var-delays.apng,48,48,0,1,3,90,90-300-90") !=
             std::wstring::npos);

  const std::wstring draft_id = draft->at(L"draft");
  auto request_preview = [&](uint64_t req, uint64_t rev,
                             const wchar_t* time_key,
                             const wchar_t* time_val) -> hare::SkinFields {
    sent.clear();
    BOOST_TEST(ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"skin.preview",
        {{L"request", std::to_wstring(req)},
         {L"draft", draft_id},
         {L"revision", std::to_wstring(rev)},
         {L"preview_theme", L"light"},
         {L"dpi", L"96"},
         {time_key, time_val}})));
    flush();
    const auto* fr = find_last(L"skin.frame");
    BOOST_TEST(fr != nullptr);
    return fr ? *fr : hare::SkinFields{};
  };

  // Native animFrame resolution maps 0 -> 0 ms, 1 -> 90 ms, 2 -> 390 ms.
  const auto fr0 = request_preview(10, 2, L"animFrame", L"0");
  const auto fr1 = request_preview(11, 3, L"animFrame", L"1");
  const auto fr2 = request_preview(12, 4, L"animFrame", L"2");
  BOOST_TEST(fr0.at(L"anim_ms") == L"0");
  BOOST_TEST(fr1.at(L"anim_ms") == L"90");
  BOOST_TEST(fr2.at(L"anim_ms") == L"390");
  BOOST_TEST(fr0.at(L"frame_delays_ms") == L"90-300-90");
  BOOST_TEST(fr1.at(L"frame_delays_ms") == L"90-300-90");
  BOOST_TEST(fr2.at(L"frame_delays_ms") == L"90-300-90");
  BOOST_TEST(fr0.at(L"png") != fr1.at(L"png"));
  BOOST_TEST(fr1.at(L"png") != fr2.at(L"png"));
  BOOST_TEST(fr0.at(L"png") != fr2.at(L"png"));

  // Explicit animMs=390 matches frame 2; stale 2*90=180 ms matches frame 1!
  const auto fr_390 = request_preview(13, 5, L"animMs", L"390");
  const auto fr_180 = request_preview(14, 6, L"animMs", L"180");
  BOOST_TEST(fr_390.at(L"png") == fr2.at(L"png"));
  BOOST_TEST(fr_180.at(L"png") == fr1.at(L"png"));
}

void TestSkinPanelUnsavedDraftDirtyTracking() {
  const fs::path base =
      FixtureRoot() / (L"skin-dirty-track-" + std::to_wstring(GetTickCount64()));
  const fs::path user_dir = base / L"user";
  const fs::path shared_dir = base / L"shared";
  const auto bg_png = MakeTestPngBytes(120, 80, 0x50, 0x40, 0xA0, 0xFF);
  const std::string bg_str(reinterpret_cast<const char*>(bg_png.data()),
                           bg_png.size());

  const fs::path user_skin = user_dir / L"skins" / L"user-ink";
  WriteBinaryFile(
      user_skin / L"skin.yaml",
      "version: 1\nname: User Ink\nauthor: Hare\n"
      "background:\n  image: bg.png\n  mode: nine_slice\n  slice: [12, 12, 12, 12]\n");
  WriteBinaryFile(user_skin / L"bg.png", bg_str);

  const fs::path shared_skin = shared_dir / L"skins" / L"builtin-ink";
  WriteBinaryFile(
      shared_skin / L"skin.yaml",
      "version: 1\nname: Builtin Ink\nauthor: Hare\n"
      "background:\n  image: bg.png\n  mode: nine_slice\n  slice: [12, 12, 12, 12]\n");
  WriteBinaryFile(shared_skin / L"bg.png", bg_str);

  const fs::path drop_png = base / L"drop-bg.png";
  WriteBinaryFile(drop_png, bg_str);

  std::vector<std::pair<std::wstring, hare::SkinFields>> sent;
  std::vector<std::function<void()>> ui_queue;
  std::vector<bool> dirty_events;
  bool host_busy = false;
  std::string current_active;

  auto flush = [&]() {
    while (!ui_queue.empty()) {
      auto batch = std::move(ui_queue);
      ui_queue.clear();
      for (auto& fn : batch)
        fn();
    }
  };
  auto find_last = [&](const wchar_t* verb) -> const hare::SkinFields* {
    for (auto it = sent.rbegin(); it != sent.rend(); ++it) {
      if (it->first == verb)
        return &it->second;
    }
    return nullptr;
  };

  hare::SkinPanelHostCallbacks cb;
  cb.user_dir = user_dir;
  cb.shared_dir = shared_dir;
  cb.synchronous_workers_for_test = true;
  cb.post_message = [&](const std::wstring& raw) {
    std::wstring v;
    hare::SkinFields f;
    constexpr size_t kHostMsgLimit = 1024u * 1024u;
    BOOST_TEST(hare::ParseSkinMessageStrict(raw, &v, &f, nullptr, kHostMsgLimit,
                                            kHostMsgLimit));
    sent.emplace_back(std::move(v), std::move(f));
  };
  cb.post_ui_task = [&](std::function<void()> fn) -> bool {
    ui_queue.push_back(std::move(fn));
    return true;
  };
  cb.is_host_busy = [&]() { return host_busy; };
  cb.set_host_busy = [&](bool on) { host_busy = on; };
  cb.read_active_skin_id = [&]() { return current_active; };
  cb.run_deploy_skin = [&](const std::string& target,
                           const FileHashSnapshot& /*snap*/) {
    SkinDeployResult r;
    r.status = SkinDeployStatus::kOk;
    current_active = target;
    r.new_file_hash = 0x11223344ULL;
    return r;
  };
  cb.on_dirty_changed = [&](bool dirty) { dirty_events.push_back(dirty); };
  cb.get_window_dpi = []() { return 96u; };

  hare::SkinPanelController ctrl(std::move(cb));

  // (a) Open existing user skin -> active draft, NOT unsaved, callback(false).
  sent.clear();
  dirty_events.clear();
  BOOST_TEST(ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.open",
      {{L"request", L"1"}, {L"id", L"user-ink"}, {L"copy", L"0"}})));
  BOOST_TEST(ctrl.HasActiveDraft());
  BOOST_TEST(!ctrl.IsActiveDraftSharedReadonly());
  BOOST_TEST(!ctrl.HasUnsavedDraft());
  BOOST_TEST_EQ(dirty_events.size(), 1u);
  if (!dirty_events.empty())
    BOOST_TEST(!dirty_events[0]);
  const auto* user_draft = find_last(L"skin.draft");
  BOOST_TEST(user_draft != nullptr);
  const std::wstring user_draft_id = user_draft->at(L"draft");
  BOOST_TEST(user_draft->at(L"revision") == L"1");

  // (b) Preview at unchanged revision=1 (dark toggle / APNG scrub) stays clean.
  dirty_events.clear();
  sent.clear();
  BOOST_TEST(ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.preview",
      {{L"request", L"2"},
       {L"draft", user_draft_id},
       {L"revision", L"1"},
       {L"preview_theme", L"dark"},
       {L"animFrame", L"0"}})));
  flush();
  BOOST_TEST(!ctrl.HasUnsavedDraft());
  BOOST_TEST(dirty_events.empty());

  // (c) Preview with incremented revision=2 marks dirty and notifies once;
  //     subsequent edit at revision=3 stays dirty without duplicate true.
  dirty_events.clear();
  sent.clear();
  BOOST_TEST(ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.preview",
      {{L"request", L"3"},
       {L"draft", user_draft_id},
       {L"revision", L"2"},
       {L"preview_theme", L"light"},
       {L"name", L"User Ink Edited"}})));
  flush();
  BOOST_TEST(ctrl.HasUnsavedDraft());
  BOOST_TEST_EQ(dirty_events.size(), 1u);
  if (!dirty_events.empty())
    BOOST_TEST(dirty_events[0]);

  sent.clear();
  BOOST_TEST(ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.preview",
      {{L"request", L"4"},
       {L"draft", user_draft_id},
       {L"revision", L"3"},
       {L"preview_theme", L"light"},
       {L"name", L"User Ink Edited 2"}})));
  flush();
  BOOST_TEST(ctrl.HasUnsavedDraft());
  BOOST_TEST_EQ(dirty_events.size(), 1u);

  // (d) skin.save at revision=3 clears dirty while keeping draft open;
  //     subsequent preview at unchanged revision=3 stays clean.
  dirty_events.clear();
  sent.clear();
  BOOST_TEST(ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.save",
      {{L"request", L"5"},
       {L"draft", user_draft_id},
       {L"revision", L"3"},
       {L"name", L"User Ink Edited 2"}})));
  flush();
  const auto* save_res = find_last(L"skin.result");
  BOOST_TEST(save_res != nullptr && save_res->at(L"ok") == L"1" &&
             save_res->at(L"code") == L"skin_saved");
  BOOST_TEST(ctrl.HasActiveDraft());
  BOOST_TEST(!ctrl.HasUnsavedDraft());
  BOOST_TEST_EQ(dirty_events.size(), 1u);
  if (!dirty_events.empty())
    BOOST_TEST(!dirty_events[0]);

  dirty_events.clear();
  sent.clear();
  BOOST_TEST(ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.preview",
      {{L"request", L"6"},
       {L"draft", user_draft_id},
       {L"revision", L"3"},
       {L"preview_theme", L"dark"}})));
  flush();
  BOOST_TEST(!ctrl.HasUnsavedDraft());
  BOOST_TEST(dirty_events.empty());

  // (e) Create new skin -> dirty; import image -> still dirty;
  //     skin.apply(save=1) -> draft stays open and becomes clean.
  dirty_events.clear();
  sent.clear();
  BOOST_TEST(ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.open", {{L"request", L"7"}, {L"new", L"1"}})));
  BOOST_TEST(ctrl.HasActiveDraft());
  BOOST_TEST(ctrl.HasUnsavedDraft());
  BOOST_TEST_EQ(dirty_events.size(), 1u);
  if (!dirty_events.empty())
    BOOST_TEST(dirty_events[0]);
  const auto* new_draft = find_last(L"skin.draft");
  BOOST_TEST(new_draft != nullptr);
  const std::wstring new_draft_id = new_draft->at(L"draft");
  const std::wstring new_draft_rev = new_draft->at(L"revision");

  sent.clear();
  BOOST_TEST(ctrl.HandleMessage(
      hare::EncodeSkinMessage(
          L"skin.import",
          {{L"request", L"8"},
           {L"source", L"drop"},
           {L"mode", L"background"},
           {L"variant", L"light"},
           {L"draft", new_draft_id},
           {L"revision", new_draft_rev}}),
      {drop_png}, true));
  flush();
  const auto* imported_draft = find_last(L"skin.draft");
  BOOST_TEST(imported_draft != nullptr);
  BOOST_TEST(ctrl.HasUnsavedDraft());
  const std::wstring apply_rev = imported_draft->at(L"revision");

  dirty_events.clear();
  sent.clear();
  BOOST_TEST(ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.apply",
      {{L"request", L"9"},
       {L"save", L"1"},
       {L"draft", new_draft_id},
       {L"revision", apply_rev},
       {L"name", L"New Applied Skin"}})));
  flush();
  const auto* apply_res = find_last(L"skin.result");
  BOOST_TEST(apply_res != nullptr && apply_res->at(L"ok") == L"1" &&
             apply_res->at(L"code") == L"skin_applied");
  BOOST_TEST(ctrl.HasActiveDraft());
  BOOST_TEST(!ctrl.HasUnsavedDraft());
  BOOST_TEST_EQ(dirty_events.size(), 1u);
  if (!dirty_events.empty())
    BOOST_TEST(!dirty_events[0]);

  // (f) Shared read-only open (clean), copy shared (dirty), discard (clean).
  dirty_events.clear();
  sent.clear();
  BOOST_TEST(ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.open",
      {{L"request", L"10"}, {L"id", L"builtin-ink"}, {L"copy", L"0"}})));
  BOOST_TEST(ctrl.HasActiveDraft());
  BOOST_TEST(ctrl.IsActiveDraftSharedReadonly());
  BOOST_TEST(!ctrl.HasUnsavedDraft());
  BOOST_TEST_EQ(dirty_events.size(), 1u);
  if (!dirty_events.empty())
    BOOST_TEST(!dirty_events[0]);

  dirty_events.clear();
  sent.clear();
  BOOST_TEST(ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.open",
      {{L"request", L"11"}, {L"id", L"builtin-ink"}, {L"copy", L"1"}})));
  BOOST_TEST(ctrl.HasActiveDraft());
  BOOST_TEST(!ctrl.IsActiveDraftSharedReadonly());
  BOOST_TEST(ctrl.HasUnsavedDraft());
  BOOST_TEST_EQ(dirty_events.size(), 1u);
  if (!dirty_events.empty())
    BOOST_TEST(dirty_events[0]);
  const auto* copied_draft = find_last(L"skin.draft");
  BOOST_TEST(copied_draft != nullptr);
  const std::wstring copied_draft_id = copied_draft->at(L"draft");
  const std::wstring copied_draft_rev = copied_draft->at(L"revision");

  dirty_events.clear();
  sent.clear();
  BOOST_TEST(ctrl.HandleMessage(hare::EncodeSkinMessage(
      L"skin.discard",
      {{L"request", L"12"},
       {L"draft", copied_draft_id},
       {L"revision", copied_draft_rev}})));
  BOOST_TEST(!ctrl.HasActiveDraft());
  BOOST_TEST(!ctrl.HasUnsavedDraft());
  BOOST_TEST_EQ(dirty_events.size(), 1u);
  if (!dirty_events.empty())
    BOOST_TEST(!dirty_events[0]);
}

}  // namespace

int main() {
  const HRESULT hr_com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  const bool com_init = SUCCEEDED(hr_com);

  TestManifestValidFullAndMinimal();
  TestManifestColorFormats();
  TestManifestRejectionsAndLimits();
  TestYamlByteSpansWithBomChineseCrlf();
  TestSecurityPathAndIdValidation();
  TestDiscoveryShadowingColorPrecedenceAndReparse();
  TestWireCodecAndResponseParser();
  TestPipeResponseCapacityBoundaries();
  TestStyleEqualityAndUIUpdatePropagation();
  TestNineSlicePartitioningAndShrink();
  TestAll81AnchorPivotAndSurfaceLimits();
  TestCaretPlacementClippingAndHitTesting();
  TestSsfImporterAndSecurityLimits();
  TestCatalogAndAtomicSkinStore();
  TestWeaselCustomYamlPatcherAndRollback();
  TestCheckedDeployTransaction();
  TestSkinPanelBridgeAndSecurity();
  TestSkinPanelControllerLifecycle();
  TestP01DelayedCloseDestroysControllerInSetBusy();
  TestP11RepeatedAssetReplacementNoReversion();
  TestP12ConcurrentCustomYamlAndThreeStateHash();
  TestP13PreserveDarkColorsAcrossEditorSave();
  TestP14NestedStyleFollowedBySiblingKey();
  TestP15WorkerExceptionAndPostUiFailureReleasesBusy();
  TestP210SkinBodyCaptureRectTrimming();
  TestP212CatalogValidityAndManifestlessUserShadowing();
  TestP213StaleRevisionRejectionAndImportPreservesEdits();
  TestP214NeedsApplyAndZeroExtraWicDecodes();
  TestWaveAExtendedManifestAndLimits();
  TestWaveAExtendedWireProtocolV2();
  TestWaveAApngCoreAndAnimationCache();
  TestWaveBSsfImportAndMultiContainer();
  TestWaveDEditorBridgeAndSsfRoundTrip();
  TestSkinWireOverflowInlinePreeditConsistency();
  TestVariableDelayApngScrubbing();
  TestSkinPanelUnsavedDraftDirtyTracking();

  weasel::ResetPreviewGraphicsResources();
  if (com_init) {
    CoUninitialize();
  }

  const int errors = boost::report_errors();
  if (errors == 0) {
    std::cout << "TestSkinCore: all tests passed.\n";
  }
  return errors;
}
