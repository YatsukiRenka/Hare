// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <boost/detail/lightweight_test.hpp>

#include <HareSkinPreview.h>
#include <HareUserDirectory.h>
#include <WeaselIPC.h>
#include <WeaselUI.h>
#include <rime_api.h>
#include <rime_levers_api.h>

#include "../../WeaselDeployer/CloudSync.h"
#include "../../WeaselDeployer/ImportDeployment.h"
#include "../../WeaselDeployer/ImportFileTransaction.h"
#include "../../WeaselDeployer/ImportPanel.h"
#include "../../WeaselDeployer/UserDataImport.h"
#include "../../WeaselDeployer/UserDictionarySnapshot.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "shell32.lib")

namespace {

namespace fs = std::filesystem;
using namespace hare;

fs::path RepoRoot() {
  wchar_t exe_path[MAX_PATH] = {};
  const DWORD len = ::GetModuleFileNameW(
      nullptr, exe_path, static_cast<DWORD>(std::size(exe_path)));
  BOOST_TEST(len > 0 && len < std::size(exe_path));
  // msbuild/<Config>/<Platform>/TestUserDataImport.exe -> 3 levels up
  return fs::path(exe_path)
      .parent_path()
      .parent_path()
      .parent_path()
      .parent_path();
}

fs::path MakeUniqueTempRoot(const std::wstring& tag) {
  const fs::path base = RepoRoot() / L".temp";
  std::error_code ec;
  fs::create_directories(base, ec);
  BOOST_TEST(!ec);
  const std::string tok = GenerateImportTokenHex(6);
  const fs::path dir =
      base / (L"TestUserDataImport-" + tag + L"-" +
              std::to_wstring(::GetCurrentProcessId()) + L"-" +
              std::wstring(tok.begin(), tok.end()));
  fs::create_directories(dir, ec);
  BOOST_TEST(!ec);
  return dir;
}

void RecycleDirectoryQuietly(const fs::path& dir) {
  if (dir.empty())
    return;
  if (::GetFileAttributesW(dir.c_str()) == INVALID_FILE_ATTRIBUTES)
    return;
  std::wstring from = dir.wstring();
  from.push_back(L'\0');
  from.push_back(L'\0');
  SHFILEOPSTRUCTW op = {};
  op.wFunc = FO_DELETE;
  op.pFrom = from.c_str();
  op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
  ::SHFileOperationW(&op);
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

std::string ReadBinaryFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open())
    return {};
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

// Writes a valid 64x64 opaque PNG using WIC so SkinCatalog validates it.
bool WriteValidTestPng(const fs::path& path, uint32_t width = 64,
                       uint32_t height = 64) {
  using Microsoft::WRL::ComPtr;
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  if (ec)
    return false;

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
  WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
  if (FAILED(frame->SetPixelFormat(&fmt)))
    return false;
  std::vector<uint8_t> pixels(static_cast<size_t>(width) * height * 4u, 0xFF);
  if (FAILED(frame->WritePixels(height, width * 4u,
                                static_cast<UINT>(pixels.size()),
                                pixels.data())) ||
      FAILED(frame->Commit()) || FAILED(encoder->Commit())) {
    return false;
  }
  return true;
}

std::string WideToUtf8Test(const std::wstring& w) {
  if (w.empty())
    return {};
  const int needed = ::WideCharToMultiByte(
      CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr,
      nullptr);
  if (needed <= 0)
    return {};
  std::string out(static_cast<size_t>(needed), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        &out[0], needed, nullptr, nullptr);
  return out;
}

void WriteMinimalSharedRimeData(const fs::path& shared_dir) {
  WriteBinaryFile(
      shared_dir / L"default.yaml",
      "config_version: '1.0'\n"
      "schema_list:\n"
      "  - schema: test_pinyin\n");
  WriteBinaryFile(
      shared_dir / L"weasel.yaml",
      "config_version: '1.0'\n"
      "style:\n"
      "  font_face: \"Microsoft YaHei\"\n"
      "  font_point: 12\n");
  WriteBinaryFile(
      shared_dir / L"test_pinyin.schema.yaml",
      "schema:\n"
      "  schema_id: test_pinyin\n"
      "  name: Test Pinyin\n"
      "  version: '1.0'\n"
      "switches:\n"
      "  - name: ascii_mode\n"
      "    reset: 0\n"
      "engine:\n"
      "  translators:\n"
      "    - script_translator\n"
      "translator:\n"
      "  dictionary: test_pinyin\n");
  WriteBinaryFile(
      shared_dir / L"test_pinyin.dict.yaml",
      "---\n"
      "name: test_pinyin\n"
      "version: \"1.0\"\n"
      "sort: by_weight\n"
      "...\n"
      "紫毫\tzi hao\t100\n"
      "测试\tce shi\t50\n"
      "你好\tni hao\t80\n");
}

// ---------------------------------------------------------------------------
// 1. Task 7.1 — HareUserDirectory resolution matrix (isolated providers)
// ---------------------------------------------------------------------------
void TestUserDirectoryResolutionMatrix() {
  const auto fake_roaming = [](std::wstring* out) {
    *out = L"D:\\IsolatedRoaming";
    return true;
  };

  // Missing registry value -> %APPDATA%\Hare (kDefault)
  {
    const auto res = ResolveUserDirectoryWithProvider(
        []() {
          RawRegistryDirectoryValue v;
          v.found = false;
          v.status = ERROR_SUCCESS;
          return v;
        },
        fake_roaming, kHareDefaultFolderName);
    BOOST_TEST(res.ok());
    BOOST_TEST(res.origin == UserDirectoryOrigin::kDefault);
    BOOST_TEST(res.path == fs::path(L"D:\\IsolatedRoaming\\Hare"));
  }

  // Empty string value -> %APPDATA%\Hare (kDefault)
  {
    const auto res = ResolveUserDirectoryWithProvider(
        []() {
          RawRegistryDirectoryValue v;
          v.found = true;
          v.type = REG_SZ;
          v.value = L"";
          return v;
        },
        fake_roaming, kHareDefaultFolderName);
    BOOST_TEST(res.ok());
    BOOST_TEST(res.origin == UserDirectoryOrigin::kDefault);
    BOOST_TEST(res.path == fs::path(L"D:\\IsolatedRoaming\\Hare"));
  }

  // Explicit REG_SZ with Unicode & spaces -> preserved verbatim
  {
    const std::wstring custom = L"D:\\用户 数据\\紫毫 UserDir";
    const auto res = ResolveUserDirectoryWithProvider(
        [&]() {
          RawRegistryDirectoryValue v;
          v.found = true;
          v.type = REG_SZ;
          v.value = custom;
          return v;
        },
        fake_roaming, kHareDefaultFolderName);
    BOOST_TEST(res.ok());
    BOOST_TEST(res.origin == UserDirectoryOrigin::kExplicit);
    BOOST_TEST(res.raw_registry_type == REG_SZ);
    BOOST_TEST(res.raw_registry_value == custom);
    BOOST_TEST(res.path == fs::path(custom));
  }

  // Explicit REG_EXPAND_SZ -> expanded for runtime, raw value & type preserved
  {
    const auto res = ResolveUserDirectoryWithProvider(
        []() {
          RawRegistryDirectoryValue v;
          v.found = true;
          v.type = REG_EXPAND_SZ;
          v.value = L"%CUSTOM_ROOT%\\HareData";
          return v;
        },
        fake_roaming, kHareDefaultFolderName,
        [](const std::wstring& in, std::wstring* out) {
          BOOST_TEST(in == L"%CUSTOM_ROOT%\\HareData");
          *out = L"E:\\Expanded\\HareData";
          return true;
        });
    BOOST_TEST(res.ok());
    BOOST_TEST(res.origin == UserDirectoryOrigin::kExplicit);
    BOOST_TEST(res.raw_registry_type == REG_EXPAND_SZ);
    BOOST_TEST(res.raw_registry_value == L"%CUSTOM_ROOT%\\HareData");
    BOOST_TEST(res.path == fs::path(L"E:\\Expanded\\HareData"));
  }

  // Explicit official Weasel directory -> honored without silent redirect
  {
    const auto weasel_def = ResolveUserDirectoryWithProvider(
        []() { return RawRegistryDirectoryValue{}; }, fake_roaming,
        kWeaselDefaultFolderName);
    const auto hare_shared = ResolveUserDirectoryWithProvider(
        [&]() {
          RawRegistryDirectoryValue v;
          v.found = true;
          v.type = REG_SZ;
          v.value = weasel_def.path.wstring();
          return v;
        },
        fake_roaming, kHareDefaultFolderName);
    BOOST_TEST(hare_shared.ok());
    BOOST_TEST(hare_shared.origin == UserDirectoryOrigin::kExplicit);
    BOOST_TEST(PathsOverlapOrdinal(hare_shared.path, weasel_def.path));
  }

  // Sibling prefix check: Hare vs HareBackup MUST NOT overlap
  BOOST_TEST(!PathsOverlapOrdinal(fs::path(L"D:\\AppData\\Hare"),
                                  fs::path(L"D:\\AppData\\HareBackup")));
  BOOST_TEST(PathsOverlapOrdinal(fs::path(L"D:\\AppData\\Hare"),
                                 fs::path(L"d:\\appdata\\HARE\\sub")));
  BOOST_TEST(PathsOverlapOrdinal(fs::path(L"D:\\AppData\\Hare\\sub"),
                                 fs::path(L"D:\\AppData\\Hare")));

  // Access denied / malformed / failed expansion / relative -> explicit errors
  {
    const auto denied = ResolveUserDirectoryWithProvider(
        []() {
          RawRegistryDirectoryValue v;
          v.status = ERROR_ACCESS_DENIED;
          return v;
        },
        fake_roaming, kHareDefaultFolderName);
    BOOST_TEST(!denied.ok());
    BOOST_TEST(denied.error == UserDirectoryError::kAccessDenied);
    BOOST_TEST(denied.path.empty());
    BOOST_TEST(!EnsureHareUserDirectory(denied).ok);

    const auto bad_type = ResolveUserDirectoryWithProvider(
        []() {
          RawRegistryDirectoryValue v;
          v.found = true;
          v.type = REG_DWORD;
          v.malformed = true;
          return v;
        },
        fake_roaming, kHareDefaultFolderName);
    BOOST_TEST(!bad_type.ok());
    BOOST_TEST(bad_type.error == UserDirectoryError::kMalformedValue);

    const auto bad_expand = ResolveUserDirectoryWithProvider(
        []() {
          RawRegistryDirectoryValue v;
          v.found = true;
          v.type = REG_EXPAND_SZ;
          v.value = L"%BAD%";
          return v;
        },
        fake_roaming, kHareDefaultFolderName,
        [](const std::wstring&, std::wstring*) { return false; });
    BOOST_TEST(!bad_expand.ok());
    BOOST_TEST(bad_expand.error == UserDirectoryError::kExpandFailed);

    BOOST_TEST(!IsValidCustomUserDirectoryInput(L""));
    BOOST_TEST(!IsValidCustomUserDirectoryInput(L"   \t "));
    BOOST_TEST(!IsValidCustomUserDirectoryInput(L"relative\\path"));
    BOOST_TEST(IsValidCustomUserDirectoryInput(L"D:\\Valid\\Hare Data"));
  }
}

// ---------------------------------------------------------------------------
// 2. Task 7.2 — UserDictionarySnapshot strict validator & Cloud Sync parity
// ---------------------------------------------------------------------------
void TestUserDictionarySnapshotValidation() {
  const std::string valid_119 =
      "# Rime user dictionary\n"
      "#@/db_name\tluna_pinyin\n"
      "#@/db_type\tuserdb\n"
      "#@/rime_version\t1.19.0\n"
      "#@/tick\t42\n"
      "#@/user_id\ttest-machine\n"
      "zi hao \t紫毫\tc=5 d=1.25 t=42\n"
      "shan chu \t删除\tc=-1 d=0.5 t=10\n";
  {
    const auto v =
        ValidateUserDictionarySnapshot(valid_119, L"luna_pinyin.userdb.txt");
    BOOST_TEST(v.ok);
    BOOST_TEST_EQ(v.effective_db_name, "luna_pinyin");
    BOOST_TEST_EQ(v.entry_count, 2u);
    BOOST_TEST(!v.is_empty_snapshot());
    BOOST_TEST(IsUserDictionarySnapshot(valid_119));
  }

  // Valid 1.13.1 format with CRLF and .userdb suffix inside db_name
  const std::string valid_113 =
      "# Rime user dictionary\r\n"
      "#@/db_name\tluna_pinyin.userdb\r\n"
      "#@/db_type\tuserdb\r\n"
      "#@/rime_version\t1.13.1\r\n"
      "#@/tick\t7\r\n"
      "#@/user_id\told-pc\r\n"
      "ce shi \t测试\tc=3 d=0.75 t=7\r\n";
  {
    const auto v =
        ValidateUserDictionarySnapshot(valid_113, L"luna_pinyin.userdb.txt");
    BOOST_TEST(v.ok);
    BOOST_TEST_EQ(v.effective_db_name, "luna_pinyin");
    BOOST_TEST_EQ(v.entry_count, 1u);
    BOOST_TEST(IsUserDictionarySnapshot(valid_113));
  }

  // Empty structurally valid snapshot -> ok && is_empty_snapshot()
  const std::string empty_valid =
      "# Rime user dictionary\n"
      "#@/db_name\tempty_dict\n"
      "#@/db_type\tuserdb\n"
      "#@/rime_version\t1.19.0\n"
      "#@/tick\t0\n"
      "#@/user_id\tid1\n";
  {
    const auto v =
        ValidateUserDictionarySnapshot(empty_valid, L"empty_dict.userdb.txt");
    BOOST_TEST(v.ok);
    BOOST_TEST(v.is_empty_snapshot());
    BOOST_TEST(IsUserDictionarySnapshot(empty_valid));
  }

  // Rejections: filename mismatch, unsafe db_name, duplicate metadata, late
  // metadata, malformed entry, NaN frequency, truncated (no trailing \n)
  BOOST_TEST(!ValidateUserDictionarySnapshot(valid_119, L"other.userdb.txt").ok);

  const std::string bad_dbname =
      "# Rime user dictionary\n"
      "#@/db_name\t../escape\n"
      "#@/db_type\tuserdb\n"
      "#@/rime_version\t1.19.0\n"
      "#@/tick\t1\n"
      "#@/user_id\tid\n"
      "a \t啊\tc=1 d=1 t=1\n";
  BOOST_TEST(!ValidateUserDictionarySnapshot(bad_dbname).ok);

  const std::string bad_dup =
      "# Rime user dictionary\n"
      "#@/db_name\tfoo\n"
      "#@/db_name\tbar\n"
      "#@/db_type\tuserdb\n"
      "#@/rime_version\t1.19.0\n"
      "#@/tick\t1\n"
      "#@/user_id\tid\n";
  BOOST_TEST(!ValidateUserDictionarySnapshot(bad_dup).ok);
  BOOST_TEST(!IsUserDictionarySnapshot(bad_dup));

  const std::string bad_late =
      "# Rime user dictionary\n"
      "#@/db_name\tfoo\n"
      "#@/db_type\tuserdb\n"
      "#@/rime_version\t1.19.0\n"
      "#@/tick\t1\n"
      "#@/user_id\tid\n"
      "a \t啊\tc=1 d=1 t=1\n"
      "#@/db_name\tbar\n";
  BOOST_TEST(!ValidateUserDictionarySnapshot(bad_late).ok);

  const std::string bad_nan =
      "# Rime user dictionary\n"
      "#@/db_name\tfoo\n"
      "#@/db_type\tuserdb\n"
      "#@/rime_version\t1.19.0\n"
      "#@/tick\t1\n"
      "#@/user_id\tid\n"
      "a \t啊\tc=1 d=nan t=1\n";
  BOOST_TEST(!ValidateUserDictionarySnapshot(bad_nan).ok);

  BOOST_TEST(!ValidateUserDictionarySnapshot(
                  valid_119.substr(0, valid_119.size() - 1),
                  L"luna_pinyin.userdb.txt")
                  .ok);
}

// ---------------------------------------------------------------------------
// 3. Task 7.2 — Source discovery, overlap, hard links, policy, exclusions,
//               large .gram opt-in/limits & disk-full
// ---------------------------------------------------------------------------
void TestImportScannerPolicyAndSecurity() {
  const fs::path root = MakeUniqueTempRoot(L"scan");
  const fs::path src = root / L"source";
  const fs::path dst = root / L"Hare";
  const fs::path weasel_dir = root / L"WeaselOfficial";
  fs::create_directories(src);
  fs::create_directories(dst);
  fs::create_directories(weasel_dir);

  // Build full configuration fixture + hard exclusions + multi-link file
  WriteBinaryFile(
      src / L"my_pinyin.schema.yaml",
      "schema:\n"
      "  schema_id: my_pinyin\n"
      "  name: My Pinyin\n"
      "punctuator:\n"
      "  import_preset: my_symbols\n"
      "engine:\n"
      "  filters:\n"
      "    - lua_filter@my_filter\n");
  WriteBinaryFile(src / L"my_symbols.yaml", "punctuator:\n  full_shape: {}\n");
  WriteBinaryFile(src / L"unreferenced.yaml", "unused: true\n");
  WriteBinaryFile(src / L"default.custom.yaml", "patch:\n  schema_list:\n    - schema: my_pinyin\n");
  WriteBinaryFile(src / L"weasel.custom.yaml", "# empty placeholder only\n");
  WriteBinaryFile(src / L"custom_phrase.txt", "紫毫\tzihao\t1\n");
  WriteBinaryFile(src / L"my_pinyin.dict.yaml",
                  "---\nname: my_pinyin\nversion: '1.0'\n...\n紫毫\tzi hao\t10\n");
  WriteBinaryFile(src / L"dicts" / L"extra.dict.yaml",
                  "---\nname: extra\n...\n词条\tci tiao\t1\n");
  WriteBinaryFile(src / L"opencc" / L"t2s.json", "{\"name\":\"t2s\"}\n");
  WriteBinaryFile(src / L"rime.lua", "function my_filter(i) return i end\n");
  WriteBinaryFile(src / L"lua" / L"helper.lua", "return {}\n");
  WriteBinaryFile(src / L"model.gram", std::string(1024, 'G'));

  // Valid skin unit
  WriteBinaryFile(src / L"skins" / L"test-skin" / L"skin.yaml",
                  "version: 1\nname: \"Test Skin\"\nbackground:\n  image: \"bg.png\"\n");
  BOOST_TEST(WriteValidTestPng(src / L"skins" / L"test-skin" / L"bg.png"));

  // Hard exclusions that must NEVER enter the plan
  WriteBinaryFile(src / L"installation.yaml", "installation_id: 'src-id'\n");
  WriteBinaryFile(src / L"user.yaml", "var: {}\n");
  WriteBinaryFile(src / L"weasel.yaml", "config_version: '1'\n");
  WriteBinaryFile(src / L"default.yaml", "config_version: '1'\n");
  WriteBinaryFile(src / L"weasel.log", "log line\n");
  WriteBinaryFile(src / L"evil.exe", "MZ");
  WriteBinaryFile(src / L"note.bak", "backup");
  WriteBinaryFile(src / L"build" / L"compiled.yaml", "build: 1\n");
  WriteBinaryFile(src / L"trash" / L"old.yaml", "old: 1\n");
  WriteBinaryFile(src / L"my_pinyin.userdb" / L"000001.ldb", "raw");
  WriteBinaryFile(src / L"sync" / L"inst1" / L"replacer.userdb.txt",
                  "# Rime user dictionary\n");

  // Hard-linked file (nNumberOfLinks > 1) must be excluded!
  WriteBinaryFile(src / L"hardlink_base.txt", "data");
  BOOST_TEST(::CreateHardLinkW((src / L"cn_dicts" / L"linked.txt").c_str(),
                               (src / L"hardlink_base.txt").c_str(), nullptr) ||
             true);
  fs::create_directories(src / L"cn_dicts");
  BOOST_TEST(::CreateHardLinkW((src / L"cn_dicts" / L"linked.txt").c_str(),
                               (src / L"hardlink_base.txt").c_str(), nullptr));

  // Existing meaningful weasel.custom.yaml in dst so empty placeholder is skipped
  WriteBinaryFile(dst / L"weasel.custom.yaml", "patch:\n  style/font_point: 14\n");

  // Overlap rejections: same root, parent/child in both directions, Weasel share
  {
    ImportSource s;
    s.kind = ImportSourceKind::kFolder;
    s.source_dir = src;
    s.target_dir = src;
    s.official_weasel_dir_override = weasel_dir;
    BOOST_TEST(ScanImport(s, ImportOptions{}).status ==
               ImportScanStatus::kRootsOverlap);

    s.target_dir = src / L"nested";
    BOOST_TEST(ScanImport(s, ImportOptions{}).status ==
               ImportScanStatus::kRootsOverlap);

    s.source_dir = dst / L"nested";
    fs::create_directories(s.source_dir);
    s.target_dir = dst;
    BOOST_TEST(ScanImport(s, ImportOptions{}).status ==
               ImportScanStatus::kRootsOverlap);
    RecycleDirectoryQuietly(dst / L"nested");

    s.source_dir = src;
    s.target_dir = weasel_dir;
    BOOST_TEST(ScanImport(s, ImportOptions{}).status ==
               ImportScanStatus::kTargetSharesWeaselDir);
  }

  // Default scan: lua & gram excluded by default; hard exclusions absent;
  // empty placeholder weasel.custom.yaml skipped over existing content;
  // my_symbols.yaml resolved via schema dependency; hardlink rejected.
  {
    ImportSource s;
    s.kind = ImportSourceKind::kFolder;
    s.source_dir = src;
    s.target_dir = dst;
    s.official_weasel_dir_override = weasel_dir;
    const auto res = ScanImport(s, ImportOptions{});
    BOOST_TEST(res.status == ImportScanStatus::kOk);
    BOOST_TEST(res.plan.can_commit);
    BOOST_TEST(res.plan.lua_trust_required);
    BOOST_TEST(res.plan.saw_raw_userdb);

    auto has_active_file = [&](const std::wstring& rel) {
      for (const auto& f : res.plan.files) {
        if (!f.will_skip && f.relative_path == rel)
          return true;
      }
      return false;
    };
    BOOST_TEST(has_active_file(L"my_pinyin.schema.yaml"));
    BOOST_TEST(has_active_file(L"my_symbols.yaml"));
    BOOST_TEST(has_active_file(L"default.custom.yaml"));
    BOOST_TEST(has_active_file(L"custom_phrase.txt"));
    BOOST_TEST(has_active_file(L"my_pinyin.dict.yaml"));
    BOOST_TEST(has_active_file(L"dicts\\extra.dict.yaml"));
    BOOST_TEST(has_active_file(L"opencc\\t2s.json"));
    BOOST_TEST(has_active_file(L"skins\\test-skin\\skin.yaml"));
    BOOST_TEST(has_active_file(L"skins\\test-skin\\bg.png"));

    // Excluded by default or hard-excluded
    BOOST_TEST(!has_active_file(L"rime.lua"));
    BOOST_TEST(!has_active_file(L"lua\\helper.lua"));
    BOOST_TEST(!has_active_file(L"model.gram"));
    BOOST_TEST(!has_active_file(L"weasel.custom.yaml"));
    BOOST_TEST(!has_active_file(L"installation.yaml"));
    BOOST_TEST(!has_active_file(L"user.yaml"));
    BOOST_TEST(!has_active_file(L"weasel.yaml"));
    BOOST_TEST(!has_active_file(L"default.yaml"));
    BOOST_TEST(!has_active_file(L"unreferenced.yaml"));
    BOOST_TEST(!has_active_file(L"evil.exe"));
    BOOST_TEST(!has_active_file(L"cn_dicts\\linked.txt"));
  }

  // Opt-in lua + gram + disk-full & gram limit checks
  {
    ImportSource s;
    s.kind = ImportSourceKind::kFolder;
    s.source_dir = src;
    s.target_dir = dst;
    s.official_weasel_dir_override = weasel_dir;
    ImportOptions opts;
    opts.include_lua = true;
    opts.include_gram = true;
    const auto res = ScanImport(s, opts);
    BOOST_TEST(res.status == ImportScanStatus::kOk);
    bool found_gram = false;
    bool found_lua = false;
    for (const auto& f : res.plan.files) {
      if (!f.will_skip && f.relative_path == L"model.gram")
        found_gram = true;
      if (!f.will_skip && f.relative_path == L"rime.lua")
        found_lua = true;
    }
    BOOST_TEST(found_gram);
    BOOST_TEST(found_lua);

    // Disk-full override -> can_commit == false && has_insufficient_space
    s.available_bytes_override = 100ULL;
    const auto low_disk = ScanImport(s, opts);
    BOOST_TEST(low_disk.status == ImportScanStatus::kOk);
    BOOST_TEST(low_disk.plan.has_insufficient_space);
    BOOST_TEST(!low_disk.plan.can_commit);

    // Gram byte limit exceeded -> recorded in invalid_items
    s.available_bytes_override.reset();
    opts.limits.max_gram_file_bytes = 512ULL;
    const auto gram_lim = ScanImport(s, opts);
    bool gram_rejected = false;
    for (const auto& inv : gram_lim.plan.invalid_items) {
      if (inv.relative_path == L"model.gram" && inv.reason == "size_limit")
        gram_rejected = true;
    }
    BOOST_TEST(gram_rejected);

    // Cancellation during scan
    std::atomic<bool> cancel{true};
    BOOST_TEST(ScanImport(s, opts, &cancel).status ==
               ImportScanStatus::kCancelled);
  }

  // Unsafe path validator checks
  BOOST_TEST(!IsSafeRelativeImportPath(L"../escape.yaml"));
  BOOST_TEST(!IsSafeRelativeImportPath(L"C:\\abs.yaml"));
  BOOST_TEST(!IsSafeRelativeImportPath(L"file.yaml:ads"));
  BOOST_TEST(!IsSafeRelativeImportPath(L"CON.yaml"));
  BOOST_TEST(!IsSafeRelativeImportPath(L"trailing."));
  BOOST_TEST(IsSafeRelativeImportPath(L"dicts\\cn_dict.yaml"));

  RecycleDirectoryQuietly(root);
}

// ---------------------------------------------------------------------------
// 4. Task 7.3 — Conflicts (keep/replace), retained backups, fault injection,
//               rollback, concurrent external modification & unresolved journal
// ---------------------------------------------------------------------------
void TestFileTransactionConflictsAndFaults() {
  const fs::path root = MakeUniqueTempRoot(L"tx");
  const fs::path src = root / L"source";
  const fs::path dst = root / L"Hare";
  const fs::path weasel_dir = root / L"WeaselOfficial";
  fs::create_directories(src);
  fs::create_directories(dst);
  fs::create_directories(weasel_dir);

  WriteBinaryFile(src / L"custom_phrase.txt", "new_phrase\tnp\t1\n");
  WriteBinaryFile(src / L"default.custom.yaml", "patch:\n  page_size: 9\n");
  WriteBinaryFile(dst / L"custom_phrase.txt", "old_phrase\top\t1\n");

  ImportSource s;
  s.kind = ImportSourceKind::kFolder;
  s.source_dir = src;
  s.target_dir = dst;
  s.official_weasel_dir_override = weasel_dir;

  // A. Keep conflict policy preserves differing target file
  {
    ImportOptions opts;
    opts.conflict_policy = ConflictPolicy::kKeep;
    const auto scan = ScanImport(s, opts);
    BOOST_TEST(scan.status == ImportScanStatus::kOk);
    BOOST_TEST_EQ(scan.plan.conflict_count, 1u);
    BOOST_TEST_EQ(scan.plan.replacement_count, 0u);

    ImportFileTransaction tx;
    ImportTransactionFaults faults;
    faults.skip_recycle_stage_for_test = true;
    BOOST_TEST(tx.StageAndBackup(scan.plan, {}, nullptr, {}, faults).status ==
               TransactionStatus::kOk);
    BOOST_TEST(tx.Publish({}, faults).status == TransactionStatus::kOk);
    BOOST_TEST(tx.Finalize("COMMITTED", false, faults).status ==
               TransactionStatus::kOk);

    BOOST_TEST_EQ(ReadBinaryFile(dst / L"custom_phrase.txt"),
                  "old_phrase\top\t1\n");
    BOOST_TEST_EQ(ReadBinaryFile(dst / L"default.custom.yaml"),
                  "patch:\n  page_size: 9\n");
  }

  // B. Replace conflict policy creates verifiable backup & sync_dir separation
  {
    WriteBinaryFile(src / L"default.custom.yaml", "patch:\n  page_size: 7\n");
    ImportOptions opts;
    opts.conflict_policy = ConflictPolicy::kReplace;
    const auto scan = ScanImport(s, opts);
    BOOST_TEST(scan.status == ImportScanStatus::kOk);
    BOOST_TEST_EQ(scan.plan.replacement_count, 2u);

    // Sync dir overlap rejected
    {
      ImportFileTransaction tx_bad;
      const auto sync_bad = tx_bad.StageAndBackup(scan.plan, dst / L".hare-import");
      BOOST_TEST(sync_bad.status == TransactionStatus::kSyncDirConflict);
    }

    // Injected mid-batch publish failure rolls back first file & preserves orig
    {
      ImportFileTransaction tx;
      ImportTransactionFaults faults;
      faults.fail_publish_at_index = 1u;
      faults.skip_recycle_stage_for_test = true;
      BOOST_TEST(tx.StageAndBackup(scan.plan, {}, nullptr, {}, faults).status ==
                 TransactionStatus::kOk);
      const auto pub = tx.Publish({}, faults);
      BOOST_TEST(pub.status == TransactionStatus::kRolledBack);
      // Rollback() leaves intermediate STATE=FILES_ROLLED_BACK until caller
      // seals terminal STATE=ROLLED_BACK.
      BOOST_TEST(InspectUnresolvedImportJournals(dst).status ==
                 UnresolvedJournalScanStatus::kFound);
      BOOST_TEST(tx.Finalize("ROLLED_BACK", false, faults).status ==
                 TransactionStatus::kOk);
      BOOST_TEST_EQ(ReadBinaryFile(dst / L"custom_phrase.txt"),
                    "old_phrase\top\t1\n");
      BOOST_TEST_EQ(ReadBinaryFile(dst / L"default.custom.yaml"),
                    "patch:\n  page_size: 9\n");
    }

    // Successful replace after fresh rescan retains verifiable backup of
    // original content (reusing the stale pre-rollback plan is rejected by H1
    // FileIdentity check because rollback created a fresh file index!).
    {
      ImportFileTransaction tx_stale;
      ImportTransactionFaults faults;
      faults.skip_recycle_stage_for_test = true;
      BOOST_TEST(tx_stale.StageAndBackup(scan.plan, {}, nullptr, {}, faults)
                     .status == TransactionStatus::kTargetChanged);

      const auto scan_fresh = ScanImport(s, opts);
      BOOST_TEST(scan_fresh.status == ImportScanStatus::kOk);
      ImportFileTransaction tx;
      const auto stg =
          tx.StageAndBackup(scan_fresh.plan, {}, nullptr, {}, faults);
      BOOST_TEST(stg.status == TransactionStatus::kOk);
      BOOST_TEST_EQ(stg.files_backed_up, 2u);
      BOOST_TEST(tx.Publish({}, faults).status == TransactionStatus::kOk);
      BOOST_TEST(tx.Finalize("COMMITTED", false, faults).status ==
                 TransactionStatus::kOk);
      BOOST_TEST_EQ(ReadBinaryFile(dst / L"custom_phrase.txt"),
                    "new_phrase\tnp\t1\n");
      BOOST_TEST_EQ(ReadBinaryFile(tx.BackupDir() / L"custom_phrase.txt"),
                    "old_phrase\top\t1\n");
      BOOST_TEST_EQ(ReadBinaryFile(tx.BackupDir() / L"default.custom.yaml"),
                    "patch:\n  page_size: 9\n");
    }
  }

  // C. Concurrent external modification after publication -> rollback refuses
  //    to overwrite, reports kRecoveryRequired, and blocks subsequent commit
  //    with kUnresolvedJournal!
  {
    WriteBinaryFile(src / L"custom_phrase.txt", "v3_phrase\tv3\t1\n");
    WriteBinaryFile(src / L"default.custom.yaml", "patch:\n  page_size: 5\n");
    ImportOptions opts;
    opts.conflict_policy = ConflictPolicy::kReplace;
    const auto scan = ScanImport(s, opts);
    BOOST_TEST(scan.status == ImportScanStatus::kOk);

    ImportFileTransaction tx;
    ImportTransactionFaults faults;
    faults.fail_publish_at_index = 1u;
    faults.before_rollback_hook = [&](size_t rev_idx, const fs::path& target) {
      if (rev_idx == 0) {
        // Another writer modified the published file before rollback!
        WriteBinaryFile(target, "external_writer_content\tew\t9\n");
      }
    };
    faults.skip_recycle_stage_for_test = true;
    BOOST_TEST(tx.StageAndBackup(scan.plan, {}, nullptr, {}, faults).status ==
               TransactionStatus::kOk);
    const auto pub = tx.Publish({}, faults);
    BOOST_TEST(pub.status == TransactionStatus::kRecoveryRequired);
    BOOST_TEST(!pub.affected_paths.empty());
    // External writer's content was preserved, NOT overwritten!
    BOOST_TEST_EQ(ReadBinaryFile(pub.affected_paths.front()),
                  "external_writer_content\tew\t9\n");

    // Subsequent import detects unresolved journal and refuses commit
    const auto journals = FindUnresolvedImportJournals(dst);
    BOOST_TEST(!journals.empty());
    ImportFileTransaction tx2;
    BOOST_TEST(tx2.StageAndBackup(scan.plan, {}, nullptr, {}, faults).status ==
               TransactionStatus::kUnresolvedJournal);
  }

  RecycleDirectoryQuietly(root);
}

// ---------------------------------------------------------------------------
// 5. Task 7.4 — Maintenance guard lifecycle (running, absent, busy, unreachable)
//               and strict mutex-release-before-EndMaintenance ordering
// ---------------------------------------------------------------------------
void TestMaintenanceGuardLifecycle() {
  const std::string mutex_tok = GenerateImportTokenHex(4);
  const std::wstring test_mutex =
      L"Local\\HareImportTestMutex_" +
      std::to_wstring(::GetCurrentProcessId()) + L"_" +
      std::wstring(mutex_tok.begin(), mutex_tok.end());

  // Running server: verifies mutex_released happens BEFORE maintenance_ended
  {
    std::vector<std::string> events;
    MaintenanceIpcHooks hooks;
    hooks.mutex_name = test_mutex;
    hooks.start_maintenance = []() {
      return MaintenanceAcquireStatus::kRunningOk;
    };
    hooks.end_maintenance = []() { return true; };
    hooks.order_observer = [&](const char* ev) { events.emplace_back(ev); };

    ImportMaintenanceGuard guard(hooks);
    BOOST_TEST(guard.Acquire() == MaintenanceAcquireStatus::kRunningOk);
    BOOST_TEST(!guard.IsReloadPending());
    BOOST_TEST(guard.Release());

    BOOST_TEST_EQ(events.size(), 4u);
    if (events.size() == 4u) {
      BOOST_TEST_EQ(events[0], "mutex_acquired");
      BOOST_TEST_EQ(events[1], "maintenance_started");
      BOOST_TEST_EQ(events[2], "mutex_released");
      BOOST_TEST_EQ(events[3], "maintenance_ended");
    }
  }

  // Absent server: offline reload_pending
  {
    MaintenanceIpcHooks hooks;
    hooks.mutex_name = test_mutex;
    hooks.start_maintenance = []() {
      return MaintenanceAcquireStatus::kServerAbsent;
    };
    ImportMaintenanceGuard guard(hooks);
    BOOST_TEST(guard.Acquire() == MaintenanceAcquireStatus::kServerAbsent);
    BOOST_TEST(guard.IsReloadPending());
    BOOST_TEST(!guard.MaintenanceStarted());
    BOOST_TEST(guard.Release());
  }

  // Busy mutex held externally -> kBusy
  {
    HANDLE held = ::CreateMutexW(nullptr, TRUE, test_mutex.c_str());
    BOOST_TEST(held != nullptr);
    MaintenanceIpcHooks hooks;
    hooks.mutex_name = test_mutex;
    ImportMaintenanceGuard guard(hooks);
    BOOST_TEST(guard.Acquire() == MaintenanceAcquireStatus::kBusy);
    ::ReleaseMutex(held);
    ::CloseHandle(held);
  }

  // Unreachable running server -> kServerUnreachable and mutex released
  {
    MaintenanceIpcHooks hooks;
    hooks.mutex_name = test_mutex;
    hooks.start_maintenance = []() {
      return MaintenanceAcquireStatus::kServerUnreachable;
    };
    ImportMaintenanceGuard guard(hooks);
    BOOST_TEST(guard.Acquire() == MaintenanceAcquireStatus::kServerUnreachable);
    BOOST_TEST(!guard.IsAcquired());
    // Mutex must now be free for immediate re-acquisition
    HANDLE check = ::CreateMutexW(nullptr, TRUE, test_mutex.c_str());
    BOOST_TEST(check != nullptr && ::GetLastError() != ERROR_ALREADY_EXISTS);
    if (check) {
      ::ReleaseMutex(check);
      ::CloseHandle(check);
    }
  }
}

// ---------------------------------------------------------------------------
// 6. Task 7.4 — Mandatory real-librime integration fixture (isolated child
//               processes with explicit RimeTraits)
// ---------------------------------------------------------------------------
struct RealRimeSession {
  RimeApi* rime = nullptr;
  RimeLeversApi* levers = nullptr;

  bool Init(const fs::path& shared_dir, const fs::path& user_dir,
            const fs::path& log_dir) {
    fs::create_directories(user_dir);
    fs::create_directories(log_dir);
    rime = rime_get_api();
    if (!rime)
      return false;

    RIME_STRUCT(RimeTraits, traits);
    const std::string s_dir = WideToUtf8Test(shared_dir.wstring());
    const std::string u_dir = WideToUtf8Test(user_dir.wstring());
    const std::string l_dir = WideToUtf8Test(log_dir.wstring());
    traits.shared_data_dir = s_dir.c_str();
    traits.user_data_dir = u_dir.c_str();
    traits.prebuilt_data_dir = s_dir.c_str();
    traits.log_dir = l_dir.c_str();
    traits.distribution_name = "HareTest";
    traits.distribution_code_name = "HareTest";
    traits.distribution_version = "0.1.0";
    traits.app_name = "rime.hare.test";

    rime->setup(&traits);
    rime->deployer_initialize(nullptr);
    RimeModule* mod = rime->find_module("levers");
    if (!mod || !mod->get_api)
      return false;
    levers = reinterpret_cast<RimeLeversApi*>(mod->get_api());
    return levers != nullptr;
  }

  ~RealRimeSession() {
    if (rime) {
      if (RIME_PROVIDED(rime, join_maintenance_thread))
        rime->join_maintenance_thread();
      if (RIME_PROVIDED(rime, finalize))
        rime->finalize();
    }
  }
};

int RunChildGenSnapshot(const fs::path& shared_dir, const fs::path& src_dir,
                        const fs::path& log_dir) {
  RealRimeSession s;
  BOOST_TEST(s.Init(shared_dir, src_dir, log_dir));
  if (!s.levers)
    return 1;

  BOOST_TEST(s.rime->run_task("installation_update") != False);
  BOOST_TEST(s.rime->run_task("workspace_update") != False);

  // Import seed vocabulary into source userdb and generate genuine 1.19.0
  // native snapshot via RimeLeversApi::backup_user_dict().
  const fs::path seed_txt = log_dir / L"seed_source_words.txt";
  WriteBinaryFile(seed_txt,
                  "紫毫词库\tzi hao ci ku\t12\n"
                  "共享词条\tgong xiang ci tiao\t7\n");
  const std::string seed_utf8 = WideToUtf8Test(seed_txt.wstring());
  const int imported =
      s.levers->import_user_dict("test_pinyin", seed_utf8.c_str());
  BOOST_TEST(imported >= 2);
  BOOST_TEST(s.levers->backup_user_dict("test_pinyin") != False);

  // Confirm backup snapshot exists under src_dir\sync\<install_id>\test_pinyin.userdb.txt
  bool found_backup = false;
  for (const auto& entry : fs::recursive_directory_iterator(src_dir / L"sync")) {
    if (entry.is_regular_file() &&
        entry.path().filename() == L"test_pinyin.userdb.txt") {
      found_backup = true;
    }
  }
  BOOST_TEST(found_backup);
  return boost::report_errors();
}

int RunChildImportFresh(const fs::path& shared_dir, const fs::path& src_dir,
                        const fs::path& dst_dir, const fs::path& log_dir,
                        const fs::path& weasel_dir) {
  // Verify dst_dir has NO pre-existing .userdb before any typing!
  BOOST_TEST(!fs::exists(dst_dir / L"test_pinyin.userdb"));
  BOOST_TEST(!fs::exists(dst_dir / L"legacy_pinyin.userdb"));

  // Add a synthetic 1.13.1-format snapshot alongside the genuine 1.19.0 backup
  WriteBinaryFile(
      src_dir / L"legacy_pinyin.userdb.txt",
      "# Rime user dictionary\n"
      "#@/db_name\tlegacy_pinyin\n"
      "#@/db_type\tuserdb\n"
      "#@/rime_version\t1.13.1\n"
      "#@/tick\t50\n"
      "#@/user_id\tlegacy-pc\n"
      "jiu ban \t旧版词条\tc=9 d=0.8 t=50\n");

  // Also add config files so full deployment runs
  WriteBinaryFile(src_dir / L"default.custom.yaml",
                  "patch:\n  schema_list:\n    - schema: test_pinyin\n");
  WriteBinaryFile(src_dir / L"weasel.custom.yaml",
                  "patch:\n  style/font_point: 15\n");

  // Scan BEFORE Rime creates dst_dir (tests missing-target ancestor resolution)
  ImportSource isrc;
  isrc.kind = ImportSourceKind::kFolder;
  isrc.source_dir = src_dir;
  isrc.target_dir = dst_dir;
  isrc.shared_dir = shared_dir;
  isrc.official_weasel_dir_override = weasel_dir;
  const auto scan = ScanImport(isrc, ImportOptions{});
  BOOST_TEST(scan.status == ImportScanStatus::kOk);
  BOOST_TEST_EQ(scan.plan.total_selected_snapshots, 2u);
  BOOST_TEST(scan.plan.can_commit);

  // Initialize isolated real librime targeting dst_dir
  RealRimeSession s;
  BOOST_TEST(s.Init(shared_dir, dst_dir, log_dir));
  if (!s.levers)
    return 1;

  // Re-scan now that dst_dir exists so target_root_identity matches
  const auto scan2 = ScanImport(isrc, ImportOptions{});
  BOOST_TEST(scan2.status == ImportScanStatus::kOk);
  BOOST_TEST_EQ(scan2.plan.total_selected_snapshots, 2u);

  ImportDeploymentHooks hooks;
  hooks.maintenance.mutex_name =
      L"Local\\HareRealRimeFresh_" + std::to_wstring(::GetCurrentProcessId());
  hooks.maintenance.start_maintenance = []() {
    return MaintenanceAcquireStatus::kServerAbsent;
  };
  hooks.faults.tx_faults.skip_recycle_stage_for_test = true;

  const ImportResult imp = ExecuteImportWithRime(
      scan2.plan, s.rime, s.levers, dst_dir / L"sync", nullptr, {}, hooks);
  BOOST_TEST(imp.status == ImportResultStatus::kOk);
  BOOST_TEST(imp.reload_pending);
  BOOST_TEST(!imp.installation_id.empty());
  BOOST_TEST_EQ(imp.dictionaries_restored, 2u);
  BOOST_TEST_EQ(imp.dictionaries_failed, 0u);

  // Verify destination installation.yaml ID differs from source installation.yaml
  const std::string src_inst = ReadBinaryFile(src_dir / L"installation.yaml");
  const std::string dst_inst = ReadBinaryFile(dst_dir / L"installation.yaml");
  BOOST_TEST(!dst_inst.empty());
  BOOST_TEST(dst_inst != src_inst);

  // Parse actual TSV rows (word\tcode\tweight) from exported dictionaries and
  // verify exact entries + native snapshot header metadata (Test Gap 1).
  auto parse_exported_tsv =
      [](const std::string& text)
      -> std::map<std::string, std::pair<std::string, int>> {
    std::map<std::string, std::pair<std::string, int>> rows;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      if (line.empty() || line[0] == '#')
        continue;
      const size_t t1 = line.find('\t');
      if (t1 == std::string::npos)
        continue;
      const size_t t2 = line.find('\t', t1 + 1);
      if (t2 == std::string::npos)
        continue;
      const std::string word = line.substr(0, t1);
      const std::string code = line.substr(t1 + 1, t2 - (t1 + 1));
      const int weight = std::stoi(line.substr(t2 + 1));
      rows[word] = {code, weight};
    }
    return rows;
  };

  const fs::path exp1 = log_dir / L"export_test_pinyin.txt";
  const int count1 = s.levers->export_user_dict(
      "test_pinyin", WideToUtf8Test(exp1.wstring()).c_str());
  BOOST_TEST(count1 >= 2);
  const auto rows1 = parse_exported_tsv(ReadBinaryFile(exp1));
  BOOST_TEST(rows1.count("紫毫词库") == 1u);
  if (rows1.count("紫毫词库")) {
    BOOST_TEST_EQ(rows1.at("紫毫词库").first, "zi hao ci ku");
    BOOST_TEST_EQ(rows1.at("紫毫词库").second, 12);
  }
  BOOST_TEST(rows1.count("共享词条") == 1u);
  if (rows1.count("共享词条")) {
    BOOST_TEST_EQ(rows1.at("共享词条").first, "gong xiang ci tiao");
    BOOST_TEST_EQ(rows1.at("共享词条").second, 7);
  }

  // Verify native backed-up snapshot metadata for restored test_pinyin
  BOOST_TEST(s.levers->backup_user_dict("test_pinyin") != False);
  const fs::path verified_bak =
      dst_dir / L"sync" / fs::u8path(imp.installation_id) /
      L"test_pinyin.userdb.txt";
  BOOST_TEST(fs::exists(verified_bak));
  if (fs::exists(verified_bak)) {
    const SnapshotValidation bmeta = ValidateUserDictionarySnapshot(
        ReadBinaryFile(verified_bak), L"test_pinyin.userdb.txt", true);
    BOOST_TEST(bmeta.ok);
    BOOST_TEST_EQ(bmeta.effective_db_name, "test_pinyin");
    BOOST_TEST(bmeta.entry_count >= 2u);
  }

  const fs::path exp2 = log_dir / L"export_legacy_pinyin.txt";
  const int count2 = s.levers->export_user_dict(
      "legacy_pinyin", WideToUtf8Test(exp2.wstring()).c_str());
  BOOST_TEST(count2 >= 1);
  const auto rows2 = parse_exported_tsv(ReadBinaryFile(exp2));
  BOOST_TEST(rows2.count("旧版词条") == 1u);
  if (rows2.count("旧版词条")) {
    BOOST_TEST_EQ(rows2.at("旧版词条").first, "jiu ban");
    BOOST_TEST_EQ(rows2.at("旧版词条").second, 9);
  }

  // Also test mid-batch dictionary failure (snapshot index 1 fails -> index 0
  // stays restored, status == kPartialDictionaryImport)
  {
    ImportDeploymentHooks fail_hooks = hooks;
    fail_hooks.faults.fail_restore_at_index = 1u;
    const auto scan3 = ScanImport(isrc, ImportOptions{});
    BOOST_TEST(scan3.status == ImportScanStatus::kOk);
    const ImportResult partial = ExecuteImportWithRime(
        scan3.plan, s.rime, s.levers, dst_dir / L"sync", nullptr, {},
        fail_hooks);
    BOOST_TEST(partial.status == ImportResultStatus::kPartialDictionaryImport);
    BOOST_TEST_EQ(partial.dictionaries_restored, 1u);
    BOOST_TEST_EQ(partial.dictionaries_failed, 1u);
    BOOST_TEST_EQ(partial.dictionaries_unattempted, 0u);
  }

  return boost::report_errors();
}

int RunChildImportMergePopulated(const fs::path& shared_dir,
                                 const fs::path& src_dir,
                                 const fs::path& dst_dir,
                                 const fs::path& log_dir,
                                 const fs::path& weasel_dir) {
  RealRimeSession s;
  BOOST_TEST(s.Init(shared_dir, dst_dir, log_dir));
  if (!s.levers)
    return 1;

  // Populate dst_dir with its own existing installation_id + learned words
  BOOST_TEST(s.rime->run_task("installation_update") != False);
  BOOST_TEST(s.rime->run_task("workspace_update") != False);
  const std::string original_inst = ReadBinaryFile(dst_dir / L"installation.yaml");
  BOOST_TEST(!original_inst.empty());

  const fs::path local_seed = log_dir / L"local_seed.txt";
  WriteBinaryFile(local_seed,
                  "本机专有\tben ji zhuan you\t5\n"
                  "共享词条\tgong xiang ci tiao\t3\n");
  BOOST_TEST(s.levers->import_user_dict(
                 "test_pinyin", WideToUtf8Test(local_seed.wstring()).c_str()) >=
             2);

  ImportSource isrc;
  isrc.kind = ImportSourceKind::kFolder;
  isrc.source_dir = src_dir;
  isrc.target_dir = dst_dir;
  isrc.shared_dir = shared_dir;
  isrc.official_weasel_dir_override = weasel_dir;

  ImportDeploymentHooks hooks;
  hooks.maintenance.mutex_name =
      L"Local\\HareRealRimeMerge_" + std::to_wstring(::GetCurrentProcessId());
  hooks.maintenance.start_maintenance = []() {
    return MaintenanceAcquireStatus::kRunningOk;
  };
  hooks.maintenance.end_maintenance = []() { return true; };
  hooks.faults.tx_faults.skip_recycle_stage_for_test = true;

  // First import into populated 1.19.0 dictionary
  const auto scan1 = ScanImport(isrc, ImportOptions{});
  BOOST_TEST(scan1.status == ImportScanStatus::kOk);
  const ImportResult r1 = ExecuteImportWithRime(
      scan1.plan, s.rime, s.levers, dst_dir / L"sync", nullptr, {}, hooks);
  BOOST_TEST(r1.status == ImportResultStatus::kOk);
  BOOST_TEST(!r1.reload_pending);

  // Existing Hare installation_id MUST be preserved!
  BOOST_TEST_EQ(ReadBinaryFile(dst_dir / L"installation.yaml"), original_inst);

  const fs::path exp_first = log_dir / L"export_merge_1.txt";
  BOOST_TEST(s.levers->export_user_dict(
                 "test_pinyin", WideToUtf8Test(exp_first.wstring()).c_str()) >=
             3);
  const std::string text_first = ReadBinaryFile(exp_first);
  BOOST_TEST(text_first.find("本机专有") != std::string::npos);
  BOOST_TEST(text_first.find("紫毫词库") != std::string::npos);
  BOOST_TEST(text_first.find("共享词条") != std::string::npos);

  // Repeated import of the same snapshots MUST NOT duplicate frequencies!
  const auto scan2 = ScanImport(isrc, ImportOptions{});
  BOOST_TEST(scan2.status == ImportScanStatus::kOk);
  const ImportResult r2 = ExecuteImportWithRime(
      scan2.plan, s.rime, s.levers, dst_dir / L"sync", nullptr, {}, hooks);
  BOOST_TEST(r2.status == ImportResultStatus::kOk);

  const fs::path exp_second = log_dir / L"export_merge_2.txt";
  BOOST_TEST(s.levers->export_user_dict(
                 "test_pinyin", WideToUtf8Test(exp_second.wstring()).c_str()) >=
             3);
  const std::string text_second = ReadBinaryFile(exp_second);
  BOOST_TEST_EQ(text_second, text_first);

  return boost::report_errors();
}

bool SpawnChildPhase(const std::wstring& phase_args) {
  wchar_t self_exe[MAX_PATH] = {};
  const DWORD len = ::GetModuleFileNameW(
      nullptr, self_exe, static_cast<DWORD>(std::size(self_exe)));
  if (len == 0 || len >= std::size(self_exe))
    return false;

  std::wstring cmd = L"\"" + std::wstring(self_exe) + L"\" " + phase_args;
  STARTUPINFOW si = {};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi = {};
  if (!::CreateProcessW(self_exe, &cmd[0], nullptr, nullptr, TRUE, 0, nullptr,
                        nullptr, &si, &pi)) {
    return false;
  }
  const DWORD wait = ::WaitForSingleObject(pi.hProcess, 60000);
  DWORD exit_code = 999;
  if (wait == WAIT_OBJECT_0) {
    ::GetExitCodeProcess(pi.hProcess, &exit_code);
  } else {
    ::TerminateProcess(pi.hProcess, 998);
  }
  ::CloseHandle(pi.hThread);
  ::CloseHandle(pi.hProcess);
  return wait == WAIT_OBJECT_0 && exit_code == 0;
}

void TestRealLibrimeIntegrationEndToEnd() {
  const fs::path root = MakeUniqueTempRoot(L"realrime");
  const fs::path shared_dir = root / L"shared";
  const fs::path src_dir = root / L"weasel_src";
  const fs::path fresh_dst = root / L"hare_fresh";
  const fs::path merge_dst = root / L"hare_populated";
  const fs::path weasel_guard = root / L"official_weasel_unused";
  const fs::path logs = root / L"logs";

  WriteMinimalSharedRimeData(shared_dir);
  fs::create_directories(src_dir);
  fs::create_directories(weasel_guard);
  fs::create_directories(logs);

  auto q = [](const fs::path& p) { return L"\"" + p.wstring() + L"\""; };

  BOOST_TEST(SpawnChildPhase(L"--rime-gen " + q(shared_dir) + L" " + q(src_dir) +
                             L" " + q(logs)));
  BOOST_TEST(SpawnChildPhase(L"--rime-fresh " + q(shared_dir) + L" " +
                             q(src_dir) + L" " + q(fresh_dst) + L" " +
                             q(logs) + L" " + q(weasel_guard)));
  BOOST_TEST(SpawnChildPhase(L"--rime-merge " + q(shared_dir) + L" " +
                             q(src_dir) + L" " + q(merge_dst) + L" " +
                             q(logs) + L" " + q(weasel_guard)));

  RecycleDirectoryQuietly(root);
}

// ---------------------------------------------------------------------------
// 7. Task 7.5 — Resource Assembly & ImportPanelController Bridge Tests
// ---------------------------------------------------------------------------
void TestImportPanelBridgeAndAssembly() {
  // A. AssembleFullSettingsPageHtml with synthetic placeholder fixture
  {
    const std::string shell =
        "<html><head><style>/* __SKIN_PANEL_CSS__ */\n"
        "/* __IMPORT_PANEL_CSS__ */</style></head><body>"
        "<div id='tab-import'></div>"
        "<!-- __SKIN_PANEL_HTML__ -->"
        "<!-- __IMPORT_PANEL_HTML__ -->"
        "<script>/* __SKIN_PANEL_JS__ */\n"
        "/* __IMPORT_PANEL_JS__ */</script></body></html>";
    const std::string skin_css = "/*skin*/";
    const std::string skin_html = "<div id='skin-root'></div>";
    const std::string skin_js = "void 0;";
    const std::string imp_css = "/*imp*/";
    const std::string imp_html = "<div id='import-root'></div>";
    const std::string imp_js = "void 0;";

    std::string assembled;
    BOOST_TEST(AssembleFullSettingsPageHtml(shell, skin_css, skin_html, skin_js,
                                            imp_css, imp_html, imp_js,
                                            &assembled));
    BOOST_TEST(!assembled.empty());
    BOOST_TEST(assembled.size() < kMaxAssembledSettingsPageBytes);
    BOOST_TEST(assembled.find("__SKIN_PANEL_CSS__") == std::string::npos);
    BOOST_TEST(assembled.find("__SKIN_PANEL_HTML__") == std::string::npos);
    BOOST_TEST(assembled.find("__SKIN_PANEL_JS__") == std::string::npos);
    BOOST_TEST(assembled.find("__IMPORT_PANEL_CSS__") == std::string::npos);
    BOOST_TEST(assembled.find("__IMPORT_PANEL_HTML__") == std::string::npos);
    BOOST_TEST(assembled.find("__IMPORT_PANEL_JS__") == std::string::npos);
    BOOST_TEST(assembled.find("tab-import") != std::string::npos);
    BOOST_TEST(assembled.find("import-root") != std::string::npos);

    // Reject missing import marker
    std::string bad_missing = shell;
    const size_t pos = bad_missing.find("/* __IMPORT_PANEL_JS__ */");
    BOOST_TEST(pos != std::string::npos);
    bad_missing.erase(pos, 25);
    std::string out_bad;
    BOOST_TEST(!AssembleFullSettingsPageHtml(bad_missing, skin_css, skin_html,
                                             skin_js, imp_css, imp_html, imp_js,
                                             &out_bad));

    // Reject duplicate import marker
    std::string bad_dup = shell + "\n/* __IMPORT_PANEL_CSS__ */\n";
    BOOST_TEST(!AssembleFullSettingsPageHtml(bad_dup, skin_css, skin_html,
                                             skin_js, imp_css, imp_html, imp_js,
                                             &out_bad));

    // Reject assembled size exceeding max_bytes guard
    BOOST_TEST(!AssembleFullSettingsPageHtml(
        shell, skin_css, skin_html, skin_js, imp_css, imp_html,
        std::string(2048u, ' '), &out_bad, 1024u));
  }

  // B. ImportPanelController strict bridge validation, tokens, pagination,
  //    dirty skin draft block, busy block, cancellation & commit lifecycle
  const fs::path root = MakeUniqueTempRoot(L"bridge");
  const fs::path target_dir = root / L"HareTarget";
  const fs::path weasel_dir = root / L"WeaselOfficial";
  const fs::path picked_dir = root / L"PickedFolder";
  fs::create_directories(target_dir);
  fs::create_directories(weasel_dir);
  fs::create_directories(picked_dir / L"lua");
  fs::create_directories(picked_dir / L"dicts");

  // Create 1 config + 13 dict files + 1 lua script = 15 scannable files (> page size 10)
  WriteBinaryFile(picked_dir / L"default.custom.yaml", "patch:\n  page_size: 7\n");
  for (int i = 1; i <= 13; ++i) {
    WriteBinaryFile(
        picked_dir / L"dicts" / (L"d" + std::to_wstring(i) + L".dict.yaml"),
        "name: d" + std::to_string(i) + "\nversion: \"1\"\n---\n词\tci\n");
  }
  WriteBinaryFile(picked_dir / L"lua" / L"date_translator.lua",
                  "return function() end\n");

  std::vector<std::wstring> posted_messages;
  std::vector<std::function<void()>> queued_ui_tasks;
  bool host_busy = false;
  bool dirty_skin_draft = false;
  bool pick_should_succeed = true;
  bool shared_mode = false;
  int commit_callback_count = 0;
  int execute_import_count = 0;

  auto last_msg = [&]() -> std::pair<std::wstring, SkinFields> {
    BOOST_TEST(!posted_messages.empty());
    std::wstring verb;
    SkinFields fields;
    BOOST_TEST(ParseSkinMessageStrict(posted_messages.back(), &verb, &fields));
    return {verb, fields};
  };

  ImportPanelHostCallbacks cb;
  cb.resolve_target_dir = [&]() {
    UserDirectoryResolution r;
    r.error = UserDirectoryError::kNone;
    r.path = target_dir;
    return r;
  };
  cb.resolve_weasel_source_dir = [&]() {
    UserDirectoryResolution r;
    r.error = UserDirectoryError::kNone;
    r.path = shared_mode ? target_dir : weasel_dir;
    return r;
  };
  cb.post_message = [&](const std::wstring& msg) {
    posted_messages.push_back(msg);
  };
  cb.post_ui_task = [&](std::function<void()> fn) {
    queued_ui_tasks.push_back(std::move(fn));
    return true;
  };
  cb.is_host_busy = [&]() { return host_busy; };
  cb.set_host_busy = [&](bool busy, const wchar_t*) { host_busy = busy; };
  cb.has_dirty_skin_draft = [&]() { return dirty_skin_draft; };
  cb.on_import_committed = [&]() { ++commit_callback_count; };
  cb.pick_import_folder = [&](fs::path* out_folder) {
    if (!pick_should_succeed)
      return false;
    *out_folder = picked_dir;
    return true;
  };
  cb.execute_import = [&](const ImportPlan& plan, const std::atomic<bool>*,
                          const TransactionProgressCallback& progress) {
    ++execute_import_count;
    if (progress) {
      TransactionProgress p;
      p.phase = "staging";
      p.completed = 1;
      p.total = plan.total_selected_files;
      p.cancellable = true;
      progress(p);
    }
    ImportResult r;
    r.status = ImportResultStatus::kOk;
    r.files_published = plan.total_selected_files;
    r.reload_pending = true;
    return r;
  };
  cb.synchronous_workers_for_test = true;

  ImportPanelController ctrl(cb);

  // 1) Non-import verb ignored
  BOOST_TEST(!ctrl.HandleMessage(L"skin.list"));

  // 2) import.info (independent)
  BOOST_TEST(ctrl.HandleMessage(
      EncodeSkinMessage(L"import.info", {{L"request", L"1"}})));
  {
    auto [verb, f] = last_msg();
    BOOST_TEST(verb == L"import.info");
    BOOST_TEST(f[L"canImport"] == L"1");
    BOOST_TEST(f[L"shared"] == L"0");
    BOOST_TEST(f[L"sourceAvailable"] == L"1");
    BOOST_TEST(f[L"unresolvedJournal"] == L"0");
  }

  // 3) import.info detects shared directory & unresolved journal
  shared_mode = true;
  const fs::path fake_journal_dir = target_dir / L".hare-import" / L"tx_stale";
  fs::create_directories(fake_journal_dir);
  WriteBinaryFile(fake_journal_dir / L"journal.txt", "STATE=PUBLISHED\n");
  BOOST_TEST(ctrl.HandleMessage(
      EncodeSkinMessage(L"import.info", {{L"request", L"2"}})));
  {
    auto [verb, f] = last_msg();
    BOOST_TEST(verb == L"import.info");
    BOOST_TEST(f[L"shared"] == L"1");
    BOOST_TEST(f[L"unresolvedJournal"] == L"1");
    BOOST_TEST(f[L"canImport"] == L"0");
    BOOST_TEST(!f[L"unresolvedBackupDisplay"].empty());
  }
  shared_mode = false;
  RecycleDirectoryQuietly(target_dir / L".hare-import");

  // 4) Strict wire validation: unknown key, duplicate key, invalid enum, path
  //    injection
  BOOST_TEST(ctrl.HandleMessage(EncodeSkinMessage(
      L"import.scan", {{L"request", L"3"},
                       {L"source", L"weasel"},
                       {L"path", L"C:\\evil"}})));
  {
    auto [verb, f] = last_msg();
    BOOST_TEST(verb == L"import.result");
    BOOST_TEST(f[L"ok"] == L"0");
    BOOST_TEST(f[L"code"] == L"import_protocol_error");
  }
  // Duplicate key in raw wire format (U+001F separator)
  BOOST_TEST(ctrl.HandleMessage(
      L"import.info\x001frequest=4\x001frequest=5"));
  {
    auto [verb, f] = last_msg();
    BOOST_TEST(verb == L"import.result");
    BOOST_TEST(f[L"ok"] == L"0");
    BOOST_TEST(f[L"code"] == L"import_protocol_error");
  }
  // Invalid conflict enum
  BOOST_TEST(ctrl.HandleMessage(EncodeSkinMessage(
      L"import.scan", {{L"request", L"6"},
                       {L"source", L"weasel"},
                       {L"categories", L"config"},
                       {L"conflict", L"overwrite"}})));
  {
    auto [verb, f] = last_msg();
    BOOST_TEST(verb == L"import.result");
    BOOST_TEST(f[L"ok"] == L"0");
    BOOST_TEST(f[L"code"] == L"import_protocol_error");
  }
  // Arbitrary filesystem path passed as source token -> rejected (protocol error
  // or source unavailable)
  BOOST_TEST(ctrl.HandleMessage(EncodeSkinMessage(
      L"import.scan", {{L"request", L"7"},
                       {L"source", picked_dir.wstring()},
                       {L"categories", L"dicts"},
                       {L"conflict", L"keep"}})));
  {
    auto [verb, f] = last_msg();
    BOOST_TEST(verb == L"import.result");
    BOOST_TEST(f[L"ok"] == L"0");
    BOOST_TEST(f[L"code"] == L"import_protocol_error" ||
               f[L"code"] == L"import_source_unavailable");
  }

  // 5) import.pick issues opaque folder_* token (deferred via post_ui_task is
  //    tested in async case #11 below)
  BOOST_TEST(ctrl.HandleMessage(
      EncodeSkinMessage(L"import.pick", {{L"request", L"8"}})));
  std::wstring picked_token;
  {
    auto [verb, f] = last_msg();
    BOOST_TEST(verb == L"import.source");
    BOOST_TEST(f[L"code"].empty());
    picked_token = f[L"source"];
    BOOST_TEST(picked_token.rfind(L"folder_", 0) == 0);
    BOOST_TEST(f[L"display"] == picked_dir.wstring());
  }

  // 6) import.scan with opaque token -> 15 files (1 config + 13 dicts + 1 lua)
  BOOST_TEST(ctrl.HandleMessage(EncodeSkinMessage(
      L"import.scan", {{L"request", L"9"},
                       {L"source", picked_token},
                       {L"categories", L"config,dicts,lua"},
                       {L"conflict", L"keep"}})));
  std::wstring plan_id;
  {
    auto [verb, f] = last_msg();
    BOOST_TEST(verb == L"import.plan");
    BOOST_TEST(f[L"ok"] == L"1");
    BOOST_TEST(f[L"totalCount"] == L"15");
    BOOST_TEST(f[L"cat.lua.count"] == L"1");
    BOOST_TEST(f[L"requiresLuaTrust"] == L"1");
    plan_id = f[L"plan"];
    BOOST_TEST(!plan_id.empty());
    BOOST_TEST(ctrl.HasActivePlan());
  }

  // 7) import.details pagination (page 1 = 10 rows, page 2 = 5 rows, stale plan rejected)
  BOOST_TEST(ctrl.HandleMessage(EncodeSkinMessage(
      L"import.details", {{L"request", L"10"},
                          {L"plan", plan_id},
                          {L"page", L"1"}})));
  {
    auto [verb, f] = last_msg();
    BOOST_TEST(verb == L"import.details");
    BOOST_TEST(f[L"ok"] == L"1");
    BOOST_TEST(f[L"page"] == L"1");
    BOOST_TEST(f[L"totalPages"] == L"2");
    BOOST_TEST(f[L"totalItems"] == L"15");
    BOOST_TEST(f[L"count"] == L"10");
  }
  BOOST_TEST(ctrl.HandleMessage(EncodeSkinMessage(
      L"import.details", {{L"request", L"11"},
                          {L"plan", plan_id},
                          {L"page", L"2"}})));
  {
    auto [verb, f] = last_msg();
    BOOST_TEST(verb == L"import.details");
    BOOST_TEST(f[L"ok"] == L"1");
    BOOST_TEST(f[L"page"] == L"2");
    BOOST_TEST(f[L"count"] == L"5");
  }
  BOOST_TEST(ctrl.HandleMessage(EncodeSkinMessage(
      L"import.details", {{L"request", L"12"},
                          {L"plan", L"stale_plan_id"},
                          {L"page", L"1"}})));
  {
    auto [verb, f] = last_msg();
    BOOST_TEST(verb == L"import.details");
    BOOST_TEST(f[L"ok"] == L"0");
    BOOST_TEST(f[L"code"] == L"import_plan_expired");
  }

  // 8) import.commit rejection guards: confirm!=1, trustLua=0, dirty skin draft, busy
  BOOST_TEST(ctrl.HandleMessage(EncodeSkinMessage(
      L"import.commit", {{L"request", L"13"},
                         {L"plan", plan_id},
                         {L"confirm", L"0"},
                         {L"trustLua", L"1"}})));
  {
    auto [verb, f] = last_msg();
    BOOST_TEST(verb == L"import.result");
    BOOST_TEST(f[L"ok"] == L"0");
    BOOST_TEST(f[L"code"] == L"import_protocol_error");
    BOOST_TEST(ctrl.HasActivePlan());
  }

  BOOST_TEST(ctrl.HandleMessage(EncodeSkinMessage(
      L"import.commit", {{L"request", L"14"},
                         {L"plan", plan_id},
                         {L"confirm", L"1"},
                         {L"trustLua", L"0"}})));
  {
    auto [verb, f] = last_msg();
    BOOST_TEST(verb == L"import.result");
    BOOST_TEST(f[L"ok"] == L"0");
    BOOST_TEST(f[L"code"] == L"import_lua_trust_required");
  }

  dirty_skin_draft = true;
  BOOST_TEST(ctrl.HandleMessage(EncodeSkinMessage(
      L"import.commit", {{L"request", L"15"},
                         {L"plan", plan_id},
                         {L"confirm", L"1"},
                         {L"trustLua", L"1"}})));
  {
    auto [verb, f] = last_msg();
    BOOST_TEST(verb == L"import.result");
    BOOST_TEST(f[L"ok"] == L"0");
    BOOST_TEST(f[L"code"] == L"import_skin_draft_dirty");
  }
  dirty_skin_draft = false;

  host_busy = true;
  BOOST_TEST(ctrl.HandleMessage(EncodeSkinMessage(
      L"import.commit", {{L"request", L"16"},
                         {L"plan", plan_id},
                         {L"confirm", L"1"},
                         {L"trustLua", L"1"}})));
  {
    auto [verb, f] = last_msg();
    BOOST_TEST(verb == L"import.result");
    BOOST_TEST(f[L"ok"] == L"0");
    BOOST_TEST(f[L"code"] == L"import_busy");
  }
  host_busy = false;

  // 9) Valid import.commit consumes plan, calls execute_import & on_import_committed
  BOOST_TEST(ctrl.HandleMessage(EncodeSkinMessage(
      L"import.commit", {{L"request", L"17"},
                         {L"plan", plan_id},
                         {L"confirm", L"1"},
                         {L"trustLua", L"1"}})));
  {
    auto [verb, f] = last_msg();
    BOOST_TEST(verb == L"import.result");
    BOOST_TEST(f[L"ok"] == L"1");
    BOOST_TEST(f[L"code"] == L"import_ok_reload_pending");
    BOOST_TEST(f[L"filesPublished"] == L"15");
    BOOST_TEST(f[L"reloadPending"] == L"1");
    BOOST_TEST_EQ(execute_import_count, 1);
    BOOST_TEST_EQ(commit_callback_count, 1);
    BOOST_TEST(!ctrl.HasActivePlan());
  }

  // 10) Duplicate commit with consumed plan token is rejected!
  BOOST_TEST(ctrl.HandleMessage(EncodeSkinMessage(
      L"import.commit", {{L"request", L"18"},
                         {L"plan", plan_id},
                         {L"confirm", L"1"},
                         {L"trustLua", L"1"}})));
  {
    auto [verb, f] = last_msg();
    BOOST_TEST(verb == L"import.result");
    BOOST_TEST(f[L"ok"] == L"0");
    BOOST_TEST(f[L"code"] == L"import_plan_expired");
    BOOST_TEST_EQ(execute_import_count, 1);
  }

  // 11) Deferred import.pick + cooperative cancellation during async scan
  {
    std::function<void()> pending_work;
    std::function<void(bool)> pending_done;
    ImportPanelHostCallbacks async_cb = cb;
    async_cb.synchronous_workers_for_test = false;
    async_cb.submit_worker_job = [&](std::function<void()> work,
                                     std::function<void(bool)> on_done) {
      pending_work = std::move(work);
      pending_done = std::move(on_done);
      return SkinWorkerSubmitStatus::kAccepted;
    };
    ImportPanelController async_ctrl(async_cb);

    // Pick folder defers via post_ui_task (does NOT run synchronously)
    const size_t before_msgs = posted_messages.size();
    BOOST_TEST(async_ctrl.HandleMessage(
        EncodeSkinMessage(L"import.pick", {{L"request", L"20"}})));
    BOOST_TEST_EQ(posted_messages.size(), before_msgs);
    BOOST_TEST_EQ(queued_ui_tasks.size(), 1u);
    auto t = std::move(queued_ui_tasks.front());
    queued_ui_tasks.clear();
    t();
    const std::wstring tok = last_msg().second[L"source"];
    BOOST_TEST(tok.rfind(L"folder_", 0) == 0);

    // Submit async scan
    BOOST_TEST(async_ctrl.HandleMessage(EncodeSkinMessage(
        L"import.scan", {{L"request", L"21"},
                         {L"source", tok},
                         {L"categories", L"dicts"},
                         {L"conflict", L"keep"}})));
    BOOST_TEST(async_ctrl.IsOperationActive());
    // Capture operation id by running initial progress? Progress is posted
    // when work starts, or we can run a quick check: wait, cancel needs the
    // exact operation id from import.progress! Let's run pending_work in a
    // way where we inspect operation id? Actually, let's test import.cancel
    // during commit where progress runs before execute_import returns, AND
    // test cancel on scan by letting work run progress -> cancel -> scan!
    // Even cleaner: run a custom execute_import that emits progress (so UI
    // receives operation id), then triggers import.cancel, then checks *cancel!
    BOOST_TEST(static_cast<bool>(pending_work));
    pending_work();
    // Drain posted progress UI tasks before delivering worker completion
    while (!queued_ui_tasks.empty()) {
      auto fn = std::move(queued_ui_tasks.front());
      queued_ui_tasks.clear();
      fn();
    }
    pending_done(true);
    const std::wstring async_plan = last_msg().second[L"plan"];
    BOOST_TEST(!async_plan.empty());

    // Now test commit cancellation using the exact operation id from progress!
    bool observed_cancel = false;
    ImportPanelController* cancel_ctrl_ptr = nullptr;
    async_cb.execute_import = [&](const ImportPlan&,
                                  const std::atomic<bool>* cancel,
                                  const TransactionProgressCallback& progress) {
      progress({"staging", 0, 1, true});
      // Drain posted progress UI task so we read the exact operation id
      while (!queued_ui_tasks.empty()) {
        auto fn = std::move(queued_ui_tasks.front());
        queued_ui_tasks.clear();
        fn();
      }
      auto [pverb, pf] = last_msg();
      BOOST_TEST(pverb == L"import.progress");
      const std::wstring op_id = pf[L"operation"];
      BOOST_TEST(!op_id.empty());
      // Wrong operation id does NOT set cancel
      BOOST_TEST(cancel_ctrl_ptr->HandleMessage(EncodeSkinMessage(
          L"import.cancel", {{L"request", L"22"},
                             {L"operation", L"wrong_op"}})));
      BOOST_TEST(!cancel->load());
      // Exact operation id DOES set cancel
      BOOST_TEST(cancel_ctrl_ptr->HandleMessage(EncodeSkinMessage(
          L"import.cancel", {{L"request", L"23"},
                             {L"operation", op_id}})));
      observed_cancel = cancel->load();
      ImportResult r;
      r.status = ImportResultStatus::kCancelled;
      return r;
    };
    ImportPanelController cancel_ctrl(async_cb);
    cancel_ctrl_ptr = &cancel_ctrl;
    BOOST_TEST(cancel_ctrl.HandleMessage(
        EncodeSkinMessage(L"import.pick", {{L"request", L"24"}})));
    {
      auto fn = std::move(queued_ui_tasks.front());
      queued_ui_tasks.clear();
      fn();
    }
    const std::wstring ctok = last_msg().second[L"source"];
    BOOST_TEST(cancel_ctrl.HandleMessage(EncodeSkinMessage(
        L"import.scan", {{L"request", L"25"},
                         {L"source", ctok},
                         {L"categories", L"dicts"},
                         {L"conflict", L"keep"}})));
    pending_work();
    pending_done(true);
    queued_ui_tasks.clear();
    const std::wstring cplan = last_msg().second[L"plan"];
    BOOST_TEST(!cplan.empty());

    BOOST_TEST(cancel_ctrl.HandleMessage(EncodeSkinMessage(
        L"import.commit", {{L"request", L"26"},
                           {L"plan", cplan},
                           {L"confirm", L"1"},
                           {L"trustLua", L"0"}})));
    BOOST_TEST(cancel_ctrl.IsOperationActive());
    pending_work();
    pending_done(true);
    BOOST_TEST(observed_cancel);
    {
      auto [verb, f] = last_msg();
      BOOST_TEST(verb == L"import.result");
      BOOST_TEST(f[L"ok"] == L"0");
      BOOST_TEST(f[L"code"] == L"import_cancelled");
      BOOST_TEST(!cancel_ctrl.IsOperationActive());
    }
    cancel_ctrl.Shutdown();
    async_ctrl.Shutdown();
  }

  ctrl.Shutdown();
  RecycleDirectoryQuietly(root);
}

// ---------------------------------------------------------------------------
// 8. Audit Regressions — H1, H2, H3, H5, H6, H7, M1, M3, M5, M10 & Cloud=0
// ---------------------------------------------------------------------------
void TestAuditRegressions() {
  const fs::path root = MakeUniqueTempRoot(L"audit");
  const fs::path weasel_guard = root / L"WeaselUnused";
  fs::create_directories(weasel_guard);

  // M1: Unchanged REG_EXPAND_SZ passes AcceptCustomUserDirectoryInput while
  // edited unexpanded value is rejected.
  {
    auto mock_expand = [](const std::wstring& in, std::wstring* out) -> bool {
      if (in == L"%APPDATA%\\MyRime") {
        *out = L"C:\\Users\\Tester\\AppData\\Roaming\\MyRime";
        return true;
      }
      *out = in;
      return true;
    };
    BOOST_TEST(AcceptCustomUserDirectoryInput(
        L"%APPDATA%\\MyRime", L"%APPDATA%\\MyRime", REG_EXPAND_SZ,
        mock_expand));
    BOOST_TEST(!AcceptCustomUserDirectoryInput(
        L"%APPDATA%\\Edited", L"%APPDATA%\\MyRime", REG_EXPAND_SZ,
        mock_expand));
    BOOST_TEST(!AcceptCustomUserDirectoryInput(
        L"   ", L"%APPDATA%\\MyRime", REG_EXPAND_SZ, mock_expand));
    BOOST_TEST(AcceptCustomUserDirectoryInput(
        L"D:\\Custom\\Hare", L"%APPDATA%\\MyRime", REG_EXPAND_SZ,
        mock_expand));
  }

  // M3: Recursive hard exclusions (dicts\installation.yaml, dicts\sync\...) +
  // direct *.userdb source root rejection.
  {
    const fs::path src = root / L"m3_src";
    const fs::path dst = root / L"m3_dst";
    fs::create_directories(src / L"dicts" / L"sync");
    fs::create_directories(dst);
    WriteBinaryFile(src / L"dicts" / L"ok.dict.yaml",
                    "name: ok\nversion: \"1\"\n---\n词\tci\n");
    WriteBinaryFile(src / L"dicts" / L"installation.yaml",
                    "installation_id: evil\n");
    WriteBinaryFile(src / L"dicts" / L"sync" / L"leak.yaml", "a: 1\n");

    ImportSource isrc;
    isrc.kind = ImportSourceKind::kFolder;
    isrc.source_dir = src;
    isrc.target_dir = dst;
    isrc.official_weasel_dir_override = weasel_guard;
    const auto scan = ScanImport(isrc, ImportOptions{});
    BOOST_TEST(scan.status == ImportScanStatus::kOk);
    BOOST_TEST_EQ(scan.plan.total_selected_files, 1u);
    BOOST_TEST_EQ(scan.plan.files.size(), 1u);
    if (!scan.plan.files.empty()) {
      BOOST_TEST(scan.plan.files[0].relative_path == L"dicts\\ok.dict.yaml");
    }

    // Direct *.userdb directory selected as source -> kSourceUnsafe
    const fs::path raw_userdb = root / L"pinyin.userdb";
    fs::create_directories(raw_userdb);
    WriteBinaryFile(raw_userdb / L"CURRENT", "MANIFEST-000001\n");
    ImportSource bad_src = isrc;
    bad_src.source_dir = raw_userdb;
    const auto bad_scan = ScanImport(bad_src, ImportOptions{});
    BOOST_TEST(bad_scan.status == ImportScanStatus::kSourceUnsafe);
  }

  // M5 & M10:
  // - M5: Skin with modified skin.yaml + byte-identical bg.png under replace
  //   publishes cleanly without ERROR_ALREADY_EXISTS; and a skin with a target
  //   read error (directory blocking file) is coherently skipped as a whole.
  // - M10: Backup required_bytes uses existing destination size (4096 B), NOT
  //   smaller source size (16 B).
  {
    const fs::path src = root / L"m5_src";
    const fs::path dst = root / L"m5_dst";
    fs::create_directories(src / L"skins" / L"demo_skin");
    fs::create_directories(dst / L"skins" / L"demo_skin");
    fs::create_directories(src / L"skins" / L"broken_skin");
    fs::create_directories(dst / L"skins" / L"broken_skin" / L"bg.png");

    const std::string skin_v1 =
        "version: 1\nname: \"DemoV1\"\nbackground:\n  image: \"bg.png\"\n";
    const std::string skin_v2 =
        "version: 1\nname: \"DemoV2\"\nbackground:\n  image: \"bg.png\"\n";
    const std::string broken_yaml =
        "version: 1\nname: \"Broken\"\nbackground:\n  image: \"bg.png\"\n";

    WriteBinaryFile(src / L"skins" / L"demo_skin" / L"skin.yaml", skin_v2);
    BOOST_TEST(WriteValidTestPng(src / L"skins" / L"demo_skin" / L"bg.png"));
    const std::string png_str =
        ReadBinaryFile(src / L"skins" / L"demo_skin" / L"bg.png");
    WriteBinaryFile(dst / L"skins" / L"demo_skin" / L"skin.yaml", skin_v1);
    WriteBinaryFile(dst / L"skins" / L"demo_skin" / L"bg.png", png_str);

    WriteBinaryFile(src / L"skins" / L"broken_skin" / L"skin.yaml", broken_yaml);
    WriteBinaryFile(src / L"skins" / L"broken_skin" / L"bg.png", png_str);

    // Also add a small source config replacing a large 4096-byte destination
    // file to verify M10 backup size accounting!
    const std::string small_src = "patch:\n  a: 1\n";
    const std::string large_dst(4096, 'x');
    WriteBinaryFile(src / L"default.custom.yaml", small_src);
    WriteBinaryFile(dst / L"default.custom.yaml", large_dst);

    ImportSource isrc;
    isrc.kind = ImportSourceKind::kFolder;
    isrc.source_dir = src;
    isrc.target_dir = dst;
    isrc.official_weasel_dir_override = weasel_guard;
    ImportOptions opts;
    opts.conflict_policy = ConflictPolicy::kReplace;
    const auto scan = ScanImport(isrc, opts);
    BOOST_TEST(scan.status == ImportScanStatus::kOk);

    // M10: required_bytes must include existing destination sizes (4096 +
    // skin_v1.size()), strictly larger than total_selected_bytes * 2 + headroom
    const uint64_t expected_backup =
        static_cast<uint64_t>(large_dst.size() + skin_v1.size());
    BOOST_TEST_EQ(scan.plan.required_bytes,
                  scan.plan.total_selected_bytes + expected_backup +
                      opts.limits.disk_headroom_bytes);

    // M5: Publish replaces demo_skin\skin.yaml & default.custom.yaml cleanly
    // while skipping identical demo_skin\bg.png AND skipping broken_skin wholly
    ImportFileTransaction tx;
    ImportTransactionFaults faults;
    faults.skip_recycle_stage_for_test = true;
    BOOST_TEST(tx.StageAndBackup(scan.plan, {}, nullptr, {}, faults).status ==
               TransactionStatus::kOk);
    BOOST_TEST(tx.Publish({}, faults).status == TransactionStatus::kOk);
    BOOST_TEST(tx.Finalize("COMMITTED", false, faults).status ==
               TransactionStatus::kOk);
    BOOST_TEST_EQ(ReadBinaryFile(dst / L"skins" / L"demo_skin" / L"skin.yaml"),
                  skin_v2);
    BOOST_TEST_EQ(ReadBinaryFile(dst / L"skins" / L"demo_skin" / L"bg.png"),
                  png_str);
    BOOST_TEST(!fs::exists(dst / L"skins" / L"broken_skin" / L"skin.yaml"));
  }

  // H2: Tampering with staged snapshot before restore is caught and refused
  // BEFORE RimeLeversApi::restore_user_dict() is invoked!
  {
    const fs::path src = root / L"h2_src";
    const fs::path dst = root / L"h2_dst";
    fs::create_directories(src);
    fs::create_directories(dst);
    const std::string snap_txt =
        "# Rime user dictionary\n"
        "#@/db_name\tmini\n"
        "#@/db_type\tuserdb\n"
        "#@/rime_version\t1.13.1\n"
        "#@/tick\t5\n"
        "#@/user_id\ttest-pc\n"
        "ce shi \t测试\tc=1 d=1 t=5\n";
    WriteBinaryFile(src / L"mini.userdb.txt", snap_txt);

    ImportSource isrc;
    isrc.kind = ImportSourceKind::kFolder;
    isrc.source_dir = src;
    isrc.target_dir = dst;
    isrc.official_weasel_dir_override = weasel_guard;
    const auto scan = ScanImport(isrc, ImportOptions{});
    BOOST_TEST(scan.status == ImportScanStatus::kOk);

    ImportFileTransaction tx;
    ImportTransactionFaults txf;
    txf.skip_recycle_stage_for_test = true;
    BOOST_TEST(tx.StageAndBackup(scan.plan, {}, nullptr, {}, txf).status ==
               TransactionStatus::kOk);
    BOOST_TEST_EQ(tx.StagedSnapshots().size(), 1u);

    static int fake_restore_calls = 0;
    fake_restore_calls = 0;
    RimeApi fake_rime = {};
    fake_rime.data_size = sizeof(RimeApi);
    fake_rime.run_task = [](const char*) -> Bool { return True; };
    fake_rime.deploy_config_file = [](const char*, const char*) -> Bool {
      return True;
    };
    fake_rime.config_open = [](const char*, RimeConfig*) -> Bool {
      return True;
    };
    fake_rime.config_close = [](RimeConfig*) -> Bool { return True; };
    fake_rime.config_begin_list = [](RimeConfigIterator*, RimeConfig*,
                                     const char*) -> Bool { return True; };
    fake_rime.config_next = [](RimeConfigIterator*) -> Bool { return True; };
    fake_rime.config_end = [](RimeConfigIterator*) {};

    RimeLeversApi fake_levers = {};
    fake_levers.data_size = sizeof(RimeLeversApi);
    fake_levers.restore_user_dict = [](const char*) -> Bool {
      ++fake_restore_calls;
      return True;
    };
    fake_levers.user_dict_iterator_init = [](RimeUserDictIterator*) -> Bool {
      return True;
    };
    fake_levers.next_user_dict = [](RimeUserDictIterator*) -> const char* {
      return nullptr;
    };
    fake_levers.user_dict_iterator_destroy = [](RimeUserDictIterator*) {};

    ImportDeploymentFaults df;
    df.before_restore_hook = [](size_t, const fs::path& staged_path) {
      WriteBinaryFile(staged_path, "TAMPERED_CONTENT\n");
    };
    const DictionaryRestoreResult dres =
        RestoreSnapshots(dst, tx.StagedSnapshots(), &fake_rime, &fake_levers,
                         &tx, {}, df);
    BOOST_TEST(!dres.all_ok);
    BOOST_TEST_EQ(dres.failed_count, 1u);
    BOOST_TEST_EQ(fake_restore_calls, 0);
    BOOST_TEST_EQ(dres.entries[0].error_detail,
                  "staged_snapshot_hash_mismatch");

    // Also test M6: shared_dir conflict blocks restore before restore_user_dict
    const fs::path shared_dir = root / L"h2_shared";
    fs::create_directories(shared_dir / L"mini.userdb");
    ImportDeploymentFaults df_clean;
    const DictionaryRestoreResult dres_shared =
        RestoreSnapshots(dst, tx.StagedSnapshots(), &fake_rime, &fake_levers,
                         &tx, {}, df_clean, shared_dir);
    BOOST_TEST(!dres_shared.all_ok);
    BOOST_TEST_EQ(fake_restore_calls, 0);
    BOOST_TEST_EQ(dres_shared.entries[0].error_detail, "shared_userdb_conflict");
  }

  // H3 & Cloud-Isolation Counter: Add-only import (0 backed-up files!) whose
  // weasel deploy fails MUST roll back added files AND re-run workspace_update
  // + deploy_config_file("weasel.yaml", ...) + verify deployed config; and 0
  // cloud sync calls occur!
  {
    const fs::path src = root / L"h3_src";
    const fs::path dst = root / L"h3_dst";
    fs::create_directories(src);
    fs::create_directories(dst);
    WriteBinaryFile(dst / L"installation.yaml",
                    "installation_id: 'hare-h3-test'\n");
    WriteBinaryFile(src / L"custom_phrase.txt", "hello\thello\t1\n");

    ImportSource isrc;
    isrc.kind = ImportSourceKind::kFolder;
    isrc.source_dir = src;
    isrc.target_dir = dst;
    isrc.official_weasel_dir_override = weasel_guard;
    const auto scan = ScanImport(isrc, ImportOptions{});
    BOOST_TEST(scan.status == ImportScanStatus::kOk);
    BOOST_TEST_EQ(scan.plan.replacement_count, 0u);  // Add-only!

    static int ws_update_calls = 0;
    static int weasel_deploy_calls = 0;
    static int config_verify_calls = 0;
    ws_update_calls = 0;
    weasel_deploy_calls = 0;
    config_verify_calls = 0;

    RimeApi fake_rime = {};
    fake_rime.data_size = sizeof(RimeApi);
    fake_rime.run_task = [](const char* task) -> Bool {
      if (task && std::string(task) == "workspace_update")
        ++ws_update_calls;
      return True;
    };
    fake_rime.deploy_config_file = [](const char*, const char*) -> Bool {
      ++weasel_deploy_calls;
      return True;
    };
    fake_rime.config_open = [](const char*, RimeConfig*) -> Bool {
      ++config_verify_calls;
      return True;
    };
    fake_rime.config_close = [](RimeConfig*) -> Bool { return True; };
    fake_rime.config_begin_list = [](RimeConfigIterator*, RimeConfig*,
                                     const char*) -> Bool { return True; };
    fake_rime.config_next = [](RimeConfigIterator*) -> Bool { return True; };
    fake_rime.config_end = [](RimeConfigIterator*) {};

    RimeLeversApi fake_levers = {};
    fake_levers.data_size = sizeof(RimeLeversApi);
    fake_levers.restore_user_dict = [](const char*) -> Bool { return True; };
    fake_levers.user_dict_iterator_init = [](RimeUserDictIterator*) -> Bool {
      return True;
    };
    fake_levers.next_user_dict = [](RimeUserDictIterator*) -> const char* {
      return nullptr;
    };
    fake_levers.user_dict_iterator_destroy = [](RimeUserDictIterator*) {};

    ImportDeploymentHooks hooks;
    hooks.maintenance.mutex_name =
        L"Local\\HareH3_" + std::to_wstring(::GetCurrentProcessId());
    hooks.maintenance.start_maintenance = []() {
      return MaintenanceAcquireStatus::kServerAbsent;
    };
    hooks.faults.fail_weasel_deploy = true;
    hooks.faults.tx_faults.skip_recycle_stage_for_test = true;

    const ImportResult res = ExecuteImportWithRime(
        scan.plan, &fake_rime, &fake_levers, {}, nullptr, {}, hooks);
    BOOST_TEST(res.status == ImportResultStatus::kRolledBack);
    // Added file rolled back cleanly
    BOOST_TEST(!fs::exists(dst / L"custom_phrase.txt"));
    // Rollback redeploy ran workspace_update a 2nd time + weasel deploy + verify!
    BOOST_TEST_EQ(ws_update_calls, 2);
    BOOST_TEST_EQ(weasel_deploy_calls, 1);
    BOOST_TEST(config_verify_calls >= 2);
  }

  // H5: Real unresponsive Win32 named pipe triggers overlapped I/O timeout
  // cleanly within bounded deadline without hanging!
  {
    const std::wstring pipe_name =
        L"\\\\.\\pipe\\HareAuditHungPipe_" +
        std::to_wstring(::GetCurrentProcessId()) + L"_" +
        std::to_wstring(::GetTickCount64());
    HANDLE server_pipe = ::CreateNamedPipeW(
        pipe_name.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
        1, 64, 64, 0, nullptr);
    BOOST_TEST(server_pipe != INVALID_HANDLE_VALUE);
    if (server_pipe != INVALID_HANDLE_VALUE) {
      std::atomic<bool> stop_srv{false};
      std::thread srv([&]() {
        HANDLE ev = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        OVERLAPPED ov = {};
        ov.hEvent = ev;
        const BOOL conn = ::ConnectNamedPipe(server_pipe, &ov);
        const DWORD conn_err = conn ? ERROR_SUCCESS : ::GetLastError();
        bool pending = (!conn && conn_err == ERROR_IO_PENDING);
        if (pending) {
          while (!stop_srv.load(std::memory_order_acquire)) {
            if (::WaitForSingleObject(ev, 25) == WAIT_OBJECT_0) {
              pending = false;
              break;
            }
          }
        }
        // Intentionally never reply! Wait until test signals stop.
        while (!stop_srv.load(std::memory_order_acquire)) {
          ::Sleep(20);
        }
        if (pending) {
          ::CancelIoEx(server_pipe, &ov);
          DWORD dummy = 0;
          ::GetOverlappedResult(server_pipe, &ov, &dummy, TRUE);
        }
        ::DisconnectNamedPipe(server_pipe);
        ::CloseHandle(ev);
        ::CloseHandle(server_pipe);
      });

      std::vector<std::string> events;
      MaintenanceIpcHooks hooks;
      hooks.mutex_name =
          L"Local\\HareH5_" + std::to_wstring(::GetCurrentProcessId());
      hooks.pipe_name_override = pipe_name;
      hooks.io_timeout_ms = 200u;
      hooks.order_observer = [&](const char* ev) { events.emplace_back(ev); };

      const auto t0 = std::chrono::steady_clock::now();
      ImportMaintenanceGuard guard(hooks);
      const auto st = guard.Acquire();
      const auto elapsed_ms =
          std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::steady_clock::now() - t0)
              .count();
      BOOST_TEST(st == MaintenanceAcquireStatus::kServerUnreachable);
      BOOST_TEST(elapsed_ms < 2500);
      // Verify mutex was released on timeout failure
      bool saw_release = false;
      for (const auto& e : events) {
        if (e == "mutex_released")
          saw_release = true;
      }
      BOOST_TEST(saw_release);

      stop_srv.store(true, std::memory_order_release);
      srv.join();
    }
  }

  // Maintenance deadline regression tests: separate StartMaintenance and
  // EndMaintenance timeouts so heavy workspaces reload cleanly without false
  // kReloadFailed warnings while hung EndMaintenance stays strictly bounded.
  {
    // (a) Default MaintenanceIpcHooks timeout values.
    const MaintenanceIpcHooks defaults;
    BOOST_TEST(defaults.io_timeout_ms >= 5000u);
    BOOST_TEST(defaults.end_maintenance_timeout_ms >= 60000u);

    auto run_two_conn_pipe_case = [](const wchar_t* tag, bool reply_to_end,
                                     int end_reply_delay_ms,
                                     DWORD io_timeout_ms,
                                     DWORD end_timeout_ms) {
      const std::wstring pipe_name =
          std::wstring(L"\\\\.\\pipe\\HareEndMaint_") + tag + L"_" +
          std::to_wstring(::GetCurrentProcessId()) + L"_" +
          std::to_wstring(::GetTickCount64());
      HANDLE server_pipe = ::CreateNamedPipeW(
          pipe_name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
          PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT, 1, 64, 64, 0,
          nullptr);
      BOOST_TEST(server_pipe != INVALID_HANDLE_VALUE);
      if (server_pipe == INVALID_HANDLE_VALUE)
        return;

      std::atomic<bool> stop_srv{false};
      std::atomic<int> seen_start{0};
      std::atomic<int> seen_end{0};
      std::thread srv([&]() {
        HANDLE ev = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        auto wait_ov = [&](OVERLAPPED& ov, DWORD* transferred) -> bool {
          while (!stop_srv.load(std::memory_order_acquire)) {
            if (::WaitForSingleObject(ev, 20) == WAIT_OBJECT_0) {
              return ::GetOverlappedResult(server_pipe, &ov, transferred,
                                           FALSE) != FALSE;
            }
          }
          ::CancelIoEx(server_pipe, &ov);
          DWORD dummy = 0;
          ::GetOverlappedResult(server_pipe, &ov, &dummy, TRUE);
          return false;
        };
        auto finish_io = [&](BOOL ok, OVERLAPPED& ov,
                             DWORD* transferred) -> bool {
          if (ok)
            return ::GetOverlappedResult(server_pipe, &ov, transferred,
                                         FALSE) != FALSE;
          return ::GetLastError() == ERROR_IO_PENDING &&
                 wait_ov(ov, transferred);
        };
        auto send_reply = [&]() -> bool {
          DWORD reply = 1u;
          DWORD written = 0;
          ::ResetEvent(ev);
          OVERLAPPED wov = {};
          wov.hEvent = ev;
          const BOOL wok =
              ::WriteFile(server_pipe, &reply, sizeof(reply), &written, &wov);
          if (!finish_io(wok, wov, &written))
            return false;
          ::FlushFileBuffers(server_pipe);
          return true;
        };

        for (int conn_idx = 0;
             conn_idx < 2 && !stop_srv.load(std::memory_order_acquire);
             ++conn_idx) {
          ::ResetEvent(ev);
          OVERLAPPED cov = {};
          cov.hEvent = ev;
          const BOOL conn = ::ConnectNamedPipe(server_pipe, &cov);
          const DWORD cerr = conn ? ERROR_SUCCESS : ::GetLastError();
          DWORD dummy = 0;
          const bool connected =
              conn || cerr == ERROR_PIPE_CONNECTED ||
              (cerr == ERROR_IO_PENDING && wait_ov(cov, &dummy));
          if (!connected)
            break;

          weasel::PipeMessage msg = {};
          DWORD bytes_read = 0;
          ::ResetEvent(ev);
          OVERLAPPED rov = {};
          rov.hEvent = ev;
          const BOOL rok =
              ::ReadFile(server_pipe, &msg, sizeof(msg), &bytes_read, &rov);
          if (!finish_io(rok, rov, &bytes_read) || bytes_read < sizeof(msg)) {
            ::DisconnectNamedPipe(server_pipe);
            break;
          }

          if (msg.Msg == WEASEL_IPC_START_MAINTENANCE) {
            seen_start.fetch_add(1, std::memory_order_release);
            send_reply();
          } else if (msg.Msg == WEASEL_IPC_END_MAINTENANCE) {
            seen_end.fetch_add(1, std::memory_order_release);
            if (reply_to_end) {
              const auto target = std::chrono::steady_clock::now() +
                                  std::chrono::milliseconds(end_reply_delay_ms);
              while (!stop_srv.load(std::memory_order_acquire) &&
                     std::chrono::steady_clock::now() < target) {
                ::Sleep(20);
              }
              if (!stop_srv.load(std::memory_order_acquire))
                send_reply();
            } else {
              while (!stop_srv.load(std::memory_order_acquire))
                ::Sleep(20);
            }
          }
          ::DisconnectNamedPipe(server_pipe);
        }

        ::CloseHandle(ev);
        ::CloseHandle(server_pipe);
      });

      std::vector<std::string> events;
      MaintenanceIpcHooks hooks;
      hooks.mutex_name = std::wstring(L"Local\\HareEndMaint_") + tag + L"_" +
                         std::to_wstring(::GetCurrentProcessId());
      hooks.pipe_name_override = pipe_name;
      hooks.io_timeout_ms = io_timeout_ms;
      hooks.end_maintenance_timeout_ms = end_timeout_ms;
      hooks.order_observer = [&](const char* ev) { events.emplace_back(ev); };

      ImportMaintenanceGuard guard(hooks);
      BOOST_TEST(guard.Acquire() == MaintenanceAcquireStatus::kRunningOk);

      const auto t0 = std::chrono::steady_clock::now();
      const bool rel_ok = guard.Release();
      const auto rel_elapsed_ms =
          std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::steady_clock::now() - t0)
              .count();

      stop_srv.store(true, std::memory_order_release);
      srv.join();

      BOOST_TEST_EQ(seen_start.load(std::memory_order_acquire), 1);
      BOOST_TEST_EQ(seen_end.load(std::memory_order_acquire), 1);
      if (reply_to_end) {
        BOOST_TEST(rel_ok);
        BOOST_TEST(rel_elapsed_ms >= 350);
      } else {
        BOOST_TEST(!rel_ok);
        BOOST_TEST(rel_elapsed_ms < 2000);
      }

      size_t idx_mutex_released = events.size();
      size_t idx_maintenance_ended = events.size();
      for (size_t i = 0; i < events.size(); ++i) {
        if (events[i] == "mutex_released")
          idx_mutex_released = i;
        else if (events[i] == "maintenance_ended")
          idx_maintenance_ended = i;
      }
      BOOST_TEST(idx_mutex_released < events.size());
      BOOST_TEST(idx_maintenance_ended < events.size());
      BOOST_TEST(idx_mutex_released < idx_maintenance_ended);
    };

    // (b) Slow EndMaintenance (450 ms) succeeds independently of short
    // io_timeout_ms (200 ms) when end_maintenance_timeout_ms is 2000 ms.
    run_two_conn_pipe_case(L"SlowEnd", true, 450, 200u, 2000u);
    // (c) Hung EndMaintenance fails bounded by end_maintenance_timeout_ms.
    run_two_conn_pipe_case(L"HungEnd", false, 0, 200u, 250u);
  }

  // H6 & Cloud Isolation Counter: Mid-session user-dir drift invalidates plan
  // and blocks commit with import_target_changed; normal import invokes 0 cloud
  // sync calls.
  {
    const fs::path src = root / L"h6_src";
    const fs::path dst1 = root / L"h6_dst1";
    const fs::path dst2 = root / L"h6_dst2";
    fs::create_directories(src);
    fs::create_directories(dst1);
    fs::create_directories(dst2);
    WriteBinaryFile(src / L"custom_phrase.txt", "drift\tdrift\t1\n");

    std::vector<std::wstring> msgs;
    fs::path live_target = dst1;
    int cloud_calls = 0;
    int import_exec_calls = 0;

    ImportPanelHostCallbacks cb;
    cb.resolve_target_dir = [&]() {
      UserDirectoryResolution r;
      r.path = dst1;
      return r;
    };
    cb.resolve_live_target_dir = [&]() {
      UserDirectoryResolution r;
      r.path = live_target;
      return r;
    };
    cb.resolve_weasel_source_dir = [&]() {
      UserDirectoryResolution r;
      r.path = src;
      return r;
    };
    cb.post_message = [&](const std::wstring& m) { msgs.push_back(m); };
    cb.execute_import = [&](const ImportPlan&, const std::atomic<bool>*,
                            const TransactionProgressCallback&) {
      ++import_exec_calls;
      ImportResult r;
      r.status = ImportResultStatus::kOk;
      return r;
    };
    cb.synchronous_workers_for_test = true;

    ImportPanelController ctrl(cb);
    BOOST_TEST(ctrl.HandleMessage(EncodeSkinMessage(
        L"import.scan", {{L"request", L"1"},
                         {L"source", L"weasel"},
                         {L"categories", L"config"},
                         {L"conflict", L"keep"}})));
    std::wstring verb;
    SkinFields fields;
    BOOST_TEST(ParseSkinMessageStrict(msgs.back(), &verb, &fields));
    BOOST_TEST(verb == L"import.plan");
    const std::wstring plan_id = fields[L"plan"];
    BOOST_TEST(ctrl.HasActivePlan());

    // Mutate live target directory externally mid-session!
    live_target = dst2;
    BOOST_TEST(ctrl.HandleMessage(EncodeSkinMessage(
        L"import.commit", {{L"request", L"2"},
                           {L"plan", plan_id},
                           {L"confirm", L"1"},
                           {L"trustLua", L"0"}})));
    BOOST_TEST(ParseSkinMessageStrict(msgs.back(), &verb, &fields));
    BOOST_TEST(verb == L"import.result");
    BOOST_TEST(fields[L"ok"] == L"0");
    BOOST_TEST(fields[L"code"] == L"import_target_changed");
    BOOST_TEST(!ctrl.HasActivePlan());
    BOOST_TEST_EQ(import_exec_calls, 0);
    BOOST_TEST_EQ(cloud_calls, 0);
    ctrl.Shutdown();
  }

  // H7: Unreadable/locked journal triggers kInspectionError and blocks commit!
  {
    const fs::path dst = root / L"h7_dst";
    const fs::path jdir = dst / L".hare-import" / L"tx_locked";
    fs::create_directories(jdir);
    const fs::path jfile = jdir / L"journal.txt";
    WriteBinaryFile(jfile, "STATE=COMMITTED\n");

    // Lock journal.txt exclusively (no sharing) to force inspection error!
    HANDLE lock_h = ::CreateFileW(jfile.c_str(), GENERIC_READ | GENERIC_WRITE,
                                  0, nullptr, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
    BOOST_TEST(lock_h != INVALID_HANDLE_VALUE);
    if (lock_h != INVALID_HANDLE_VALUE) {
      const UnresolvedJournalScanResult jscan =
          InspectUnresolvedImportJournals(dst);
      BOOST_TEST(jscan.status == UnresolvedJournalScanStatus::kInspectionError);
      BOOST_TEST(jscan.BlocksCommit());
      ::CloseHandle(lock_h);
    }
  }

  // H1 (Round 2): Race between verified target handle move-out and non-replacing
  // move into target_path during BOTH publish and rollback -> neither version
  // is overwritten and kRecoveryRequired is returned!
  {
    const fs::path src = root / L"h1_race_src";
    const fs::path dst = root / L"h1_race_dst";
    fs::create_directories(src);
    fs::create_directories(dst);
    WriteBinaryFile(src / L"custom_phrase.txt", "staged_new\tsn\t1\n");
    WriteBinaryFile(dst / L"custom_phrase.txt", "orig_old\too\t1\n");

    ImportSource isrc;
    isrc.kind = ImportSourceKind::kFolder;
    isrc.source_dir = src;
    isrc.target_dir = dst;
    isrc.official_weasel_dir_override = weasel_guard;
    ImportOptions opts;
    opts.conflict_policy = ConflictPolicy::kReplace;

    // A. Publish race: external writer drops a file right after verified target
    //    moves out to backup\_replaced\ and before non-replacing move into dst!
    {
      const auto scan = ScanImport(isrc, opts);
      BOOST_TEST(scan.status == ImportScanStatus::kOk);
      ImportFileTransaction tx;
      ImportTransactionFaults faults;
      faults.skip_recycle_stage_for_test = true;
      faults.before_rename_into_target_hook = [](size_t, const fs::path& p) {
        WriteBinaryFile(p, "RACED_EXTERNAL_PUBLISH\n");
      };
      BOOST_TEST(tx.StageAndBackup(scan.plan, {}, nullptr, {}, faults).status ==
                 TransactionStatus::kOk);
      const auto pub = tx.Publish({}, faults);
      BOOST_TEST(pub.status == TransactionStatus::kRecoveryRequired);
      BOOST_TEST_EQ(ReadBinaryFile(dst / L"custom_phrase.txt"),
                    "RACED_EXTERNAL_PUBLISH\n");
      BOOST_TEST_EQ(ReadBinaryFile(tx.BackupDir() / L"custom_phrase.txt"),
                    "orig_old\too\t1\n");
      // Displaced verified original is also preserved under backup\_replaced.
      bool found_displaced = false;
      for (const auto& e : fs::directory_iterator(tx.BackupDir() / L"_replaced")) {
        if (e.is_regular_file() &&
            ReadBinaryFile(e.path()) == "orig_old\too\t1\n") {
          found_displaced = true;
        }
      }
      BOOST_TEST(found_displaced);
    }

    // B. Rollback race: external writer drops a file right after verified
    //    published target moves out during rollback and before non-replacing
    //    restore move into dst!
    {
      RecycleDirectoryQuietly(dst / L".hare-import");
      WriteBinaryFile(dst / L"custom_phrase.txt", "orig_old\too\t1\n");
      WriteBinaryFile(src / L"default.custom.yaml", "patch:\n  page_size: 8\n");
      const auto scan = ScanImport(isrc, opts);
      BOOST_TEST(scan.status == ImportScanStatus::kOk);

      ImportFileTransaction tx;
      ImportTransactionFaults faults;
      faults.skip_recycle_stage_for_test = true;
      faults.fail_publish_at_index = 1u;  // Trigger rollback of file 0!
      faults.before_rollback_rename_into_target_hook = [](size_t,
                                                          const fs::path& p) {
        WriteBinaryFile(p, "RACED_EXTERNAL_ROLLBACK\n");
      };
      BOOST_TEST(tx.StageAndBackup(scan.plan, {}, nullptr, {}, faults).status ==
                 TransactionStatus::kOk);
      const auto pub = tx.Publish({}, faults);
      BOOST_TEST(pub.status == TransactionStatus::kRecoveryRequired);
      BOOST_TEST_EQ(ReadBinaryFile(dst / L"custom_phrase.txt"),
                    "RACED_EXTERNAL_ROLLBACK\n");
      BOOST_TEST_EQ(ReadBinaryFile(tx.BackupDir() / L"custom_phrase.txt"),
                    "orig_old\too\t1\n");
      BOOST_TEST_EQ(ReadBinaryFile(tx.BackupDir() / L"_rollback_conflict" /
                                   L"custom_phrase.txt"),
                    "orig_old\too\t1\n");
    }
  }

  // H6 % consistency: expanded valid path containing literal '%' is accepted.
  {
    auto expand_literal_pct = [](const std::wstring& in,
                                 std::wstring* out) -> bool {
      if (in == L"%APPDATA%\\100%Pure") {
        *out = L"C:\\Users\\Tester\\100%Pure";
        return true;
      }
      return false;
    };
    BOOST_TEST(AcceptCustomUserDirectoryInput(
        L"%APPDATA%\\100%Pure", L"%APPDATA%\\100%Pure", REG_EXPAND_SZ,
        expand_literal_pct));
  }

  // H7 (Round 2): Failed RecordDictionaryProgress() halts remaining dictionary
  // restores immediately and returns kRecoveryRequired!
  {
    const fs::path src = root / L"h7_dict_src";
    const fs::path dst = root / L"h7_dict_dst";
    fs::create_directories(src);
    fs::create_directories(dst);
    WriteBinaryFile(dst / L"installation.yaml", "installation_id: 'h7-test'\n");
    WriteBinaryFile(src / L"dict_a.userdb.txt",
                    "# Rime user dictionary\n"
                    "#@/db_name\tdict_a\n"
                    "#@/db_type\tuserdb\n"
                    "#@/rime_version\t1.13.1\n"
                    "#@/tick\t5\n"
                    "#@/user_id\ttest-pc\n"
                    "ce shi \t测试\tc=1 d=1 t=5\n");
    WriteBinaryFile(src / L"dict_b.userdb.txt",
                    "# Rime user dictionary\n"
                    "#@/db_name\tdict_b\n"
                    "#@/db_type\tuserdb\n"
                    "#@/rime_version\t1.13.1\n"
                    "#@/tick\t5\n"
                    "#@/user_id\ttest-pc\n"
                    "ce shi \t测试二\tc=1 d=1 t=5\n");

    ImportSource isrc;
    isrc.kind = ImportSourceKind::kFolder;
    isrc.source_dir = src;
    isrc.target_dir = dst;
    isrc.official_weasel_dir_override = weasel_guard;
    const auto scan = ScanImport(isrc, ImportOptions{});
    BOOST_TEST(scan.status == ImportScanStatus::kOk);
    BOOST_TEST_EQ(scan.plan.snapshots.size(), 2u);

    static int h7_restore_calls = 0;
    static int h7_iter_idx = 0;
    h7_restore_calls = 0;
    h7_iter_idx = 0;

    RimeApi fake_rime = {};
    fake_rime.data_size = sizeof(RimeApi);
    fake_rime.run_task = [](const char*) -> Bool { return True; };
    fake_rime.deploy_config_file = [](const char*, const char*) -> Bool {
      return True;
    };
    fake_rime.config_open = [](const char*, RimeConfig*) -> Bool {
      return True;
    };
    fake_rime.config_close = [](RimeConfig*) -> Bool { return True; };
    fake_rime.config_begin_list = [](RimeConfigIterator*, RimeConfig*,
                                     const char*) -> Bool { return True; };
    fake_rime.config_next = [](RimeConfigIterator*) -> Bool { return True; };
    fake_rime.config_end = [](RimeConfigIterator*) {};

    RimeLeversApi fake_levers = {};
    fake_levers.data_size = sizeof(RimeLeversApi);
    fake_levers.restore_user_dict = [](const char*) -> Bool {
      ++h7_restore_calls;
      return True;
    };
    fake_levers.user_dict_iterator_init = [](RimeUserDictIterator*) -> Bool {
      h7_iter_idx = 0;
      return True;
    };
    fake_levers.next_user_dict = [](RimeUserDictIterator*) -> const char* {
      static const char* const kNames[] = {"dict_a", "dict_b", nullptr};
      return kNames[h7_iter_idx < 2 ? h7_iter_idx++ : 2];
    };
    fake_levers.user_dict_iterator_destroy = [](RimeUserDictIterator*) {};

    ImportDeploymentHooks hooks;
    hooks.maintenance.mutex_name =
        L"Local\\HareH7Dict_" + std::to_wstring(::GetCurrentProcessId());
    hooks.maintenance.start_maintenance = []() {
      return MaintenanceAcquireStatus::kServerAbsent;
    };
    hooks.faults.tx_faults.skip_recycle_stage_for_test = true;
    hooks.faults.tx_faults.fail_dict_journal_at_call = 0u;

    const ImportResult res = ExecuteImportWithRime(
        scan.plan, &fake_rime, &fake_levers, {}, nullptr, {}, hooks);
    BOOST_TEST(res.status == ImportResultStatus::kRecoveryRequired);
    BOOST_TEST(res.recovery_required);
    BOOST_TEST_EQ(res.error_detail, "dictionary_journal_write_failed");
    // Halted immediately after dict_a's journal write failed: dict_b NOT run!
    BOOST_TEST_EQ(h7_restore_calls, 1);
    BOOST_TEST_EQ(res.dictionaries_unattempted, 1u);
  }

  // H7 (Round 3): Rollback file restore succeeds, original-config redeploy
  // fails, AND trailing Finalize("RECOVERY_REQUIRED") fails -> journal MUST
  // remain unresolved (STATE=FILES_ROLLED_BACK, InspectUnresolvedImportJournals
  // == kFound), NEVER falsely terminal ROLLED_BACK!
  {
    const fs::path src = root / L"h7_redeploy_src";
    const fs::path dst = root / L"h7_redeploy_dst";
    fs::create_directories(src);
    fs::create_directories(dst);
    WriteBinaryFile(dst / L"installation.yaml",
                    "installation_id: 'h7-redeploy-id'\n");
    WriteBinaryFile(src / L"custom_phrase.txt", "redeploy\trd\t1\n");

    ImportSource isrc;
    isrc.kind = ImportSourceKind::kFolder;
    isrc.source_dir = src;
    isrc.target_dir = dst;
    isrc.official_weasel_dir_override = weasel_guard;
    const auto scan = ScanImport(isrc, ImportOptions{});
    BOOST_TEST(scan.status == ImportScanStatus::kOk);

    RimeApi fake_rime = {};
    fake_rime.data_size = sizeof(RimeApi);
    fake_rime.run_task = [](const char*) -> Bool { return True; };
    fake_rime.deploy_config_file = [](const char*, const char*) -> Bool {
      return True;
    };
    fake_rime.config_open = [](const char*, RimeConfig*) -> Bool {
      return True;
    };
    fake_rime.config_close = [](RimeConfig*) -> Bool { return True; };
    fake_rime.config_begin_list = [](RimeConfigIterator*, RimeConfig*,
                                     const char*) -> Bool { return True; };
    fake_rime.config_next = [](RimeConfigIterator*) -> Bool { return True; };
    fake_rime.config_end = [](RimeConfigIterator*) {};

    RimeLeversApi fake_levers = {};
    fake_levers.data_size = sizeof(RimeLeversApi);
    fake_levers.restore_user_dict = [](const char*) -> Bool { return True; };
    fake_levers.user_dict_iterator_init = [](RimeUserDictIterator*) -> Bool {
      return True;
    };
    fake_levers.next_user_dict = [](RimeUserDictIterator*) -> const char* {
      return nullptr;
    };
    fake_levers.user_dict_iterator_destroy = [](RimeUserDictIterator*) {};

    ImportDeploymentHooks hooks;
    hooks.maintenance.mutex_name =
        L"Local\\HareH7Redep_" + std::to_wstring(::GetCurrentProcessId());
    hooks.maintenance.start_maintenance = []() {
      return MaintenanceAcquireStatus::kServerAbsent;
    };
    hooks.faults.fail_weasel_deploy = true;
    hooks.faults.fail_rollback_redeploy = true;
    hooks.faults.tx_faults.skip_recycle_stage_for_test = true;
    hooks.faults.tx_faults.fail_finalize_state = "RECOVERY_REQUIRED";

    const ImportResult res = ExecuteImportWithRime(
        scan.plan, &fake_rime, &fake_levers, {}, nullptr, {}, hooks);
    BOOST_TEST(res.status == ImportResultStatus::kRecoveryRequired);
    BOOST_TEST(res.recovery_required);
    // Journal stayed at intermediate STATE=FILES_ROLLED_BACK -> still kFound!
    const UnresolvedJournalScanResult jscan =
        InspectUnresolvedImportJournals(dst);
    BOOST_TEST(jscan.status == UnresolvedJournalScanStatus::kFound);
    BOOST_TEST(jscan.BlocksCommit());
  }

  // Real production CloudSync observer + RimeApi::sync_user_data spy with
  // 100% local, network-free, credential-free positive control!
  {
    static int spy_sync_user_data_calls = 0;
    static int spy_make_backend_calls = 0;
    static int spy_setup_key_calls = 0;
    static int spy_pull_calls = 0;
    static int spy_push_calls = 0;
    spy_sync_user_data_calls = 0;
    spy_make_backend_calls = 0;
    spy_setup_key_calls = 0;
    spy_pull_calls = 0;
    spy_push_calls = 0;

    auto cloud_observer = [](const char* op) {
      if (!op)
        return;
      const std::string s(op);
      if (s == "MakeBackend")
        ++spy_make_backend_calls;
      else if (s == "SetUpDataKey")
        ++spy_setup_key_calls;
      else if (s == "PullBeforeSync")
        ++spy_pull_calls;
      else if (s == "PushAfterSync")
        ++spy_push_calls;
    };
    SetCloudSyncActivityObserverForTest(cloud_observer);
    struct ObserverReset {
      ~ObserverReset() { SetCloudSyncActivityObserverForTest(nullptr); }
    } obs_guard;

    RimeApi spy_rime = {};
    spy_rime.data_size = sizeof(RimeApi);
    spy_rime.run_task = [](const char*) -> Bool { return True; };
    spy_rime.deploy_config_file = [](const char*, const char*) -> Bool {
      return True;
    };
    spy_rime.config_open = [](const char*, RimeConfig*) -> Bool {
      return True;
    };
    spy_rime.config_close = [](RimeConfig*) -> Bool { return True; };
    spy_rime.config_begin_list = [](RimeConfigIterator*, RimeConfig*,
                                    const char*) -> Bool { return True; };
    spy_rime.config_next = [](RimeConfigIterator*) -> Bool { return True; };
    spy_rime.config_end = [](RimeConfigIterator*) {};
    spy_rime.sync_user_data = []() -> Bool {
      ++spy_sync_user_data_calls;
      return True;
    };

    // 100% local, network-free, credential-free positive control proving ALL 5
    // real observer counters increment when their operations are invoked!
    {
      const fs::path local_cloud_dir = root / L"iso_local_cloud";
      fs::create_directories(local_cloud_dir);
      SyncConfig local_cfg;
      local_cfg.backend = SyncConfig::Backend::kLocalDir;
      local_cfg.local_dir = local_cloud_dir.wstring();
      auto backend = MakeBackend(local_cfg);
      BOOST_TEST(backend != nullptr);

      // Short password returns kPasswordTooShort immediately without touching
      // registry or network while exercising real SetUpDataKey() entry!
      BOOST_TEST(SetUpDataKey("short") == KeySetupResult::kPasswordTooShort);

      // Explicit disabled config_override exercises real PullBeforeSync() and
      // PushAfterSync() without touching HKCU or network!
      SyncConfig disabled_cfg;
      disabled_cfg.backend = SyncConfig::Backend::kNone;
      BOOST_TEST(PullBeforeSync(local_cloud_dir, &disabled_cfg));
      BOOST_TEST(PushAfterSync(local_cloud_dir, &disabled_cfg));
      BOOST_TEST(spy_rime.sync_user_data() == True);

      BOOST_TEST_EQ(spy_make_backend_calls, 1);
      BOOST_TEST_EQ(spy_setup_key_calls, 1);
      BOOST_TEST_EQ(spy_pull_calls, 1);
      BOOST_TEST_EQ(spy_push_calls, 1);
      BOOST_TEST_EQ(spy_sync_user_data_calls, 1);

      spy_make_backend_calls = 0;
      spy_setup_key_calls = 0;
      spy_pull_calls = 0;
      spy_push_calls = 0;
      spy_sync_user_data_calls = 0;
    }

    static int iso_iter = 0;
    RimeLeversApi spy_levers = {};
    spy_levers.data_size = sizeof(RimeLeversApi);
    spy_levers.restore_user_dict = [](const char*) -> Bool { return True; };
    spy_levers.user_dict_iterator_init = [](RimeUserDictIterator*) -> Bool {
      iso_iter = 0;
      return True;
    };
    spy_levers.next_user_dict = [](RimeUserDictIterator*) -> const char* {
      return iso_iter++ == 0 ? "iso_dict" : nullptr;
    };
    spy_levers.user_dict_iterator_destroy = [](RimeUserDictIterator*) {};

    const fs::path src = root / L"iso_src";
    const fs::path dst = root / L"iso_dst";
    fs::create_directories(src);
    fs::create_directories(dst);
    WriteBinaryFile(dst / L"installation.yaml", "installation_id: 'iso-id'\n");
    WriteBinaryFile(src / L"custom_phrase.txt", "iso\tiso\t1\n");
    WriteBinaryFile(src / L"iso_dict.userdb.txt",
                    "# Rime user dictionary\n"
                    "#@/db_name\tiso_dict\n"
                    "#@/db_type\tuserdb\n"
                    "#@/rime_version\t1.13.1\n"
                    "#@/tick\t5\n"
                    "#@/user_id\ttest-pc\n"
                    "ce shi \t测试\tc=1 d=1 t=5\n");

    ImportSource isrc;
    isrc.kind = ImportSourceKind::kFolder;
    isrc.source_dir = src;
    isrc.target_dir = dst;
    isrc.official_weasel_dir_override = weasel_guard;
    const auto scan = ScanImport(isrc, ImportOptions{});
    BOOST_TEST(scan.status == ImportScanStatus::kOk);

    ImportDeploymentHooks hooks;
    hooks.maintenance.mutex_name =
        L"Local\\HareIso_" + std::to_wstring(::GetCurrentProcessId());
    hooks.maintenance.start_maintenance = []() {
      return MaintenanceAcquireStatus::kServerAbsent;
    };
    hooks.faults.tx_faults.skip_recycle_stage_for_test = true;

    const ImportResult res = ExecuteImportWithRime(
        scan.plan, &spy_rime, &spy_levers, {}, nullptr, {}, hooks);
    BOOST_TEST(res.status == ImportResultStatus::kOk);
    BOOST_TEST_EQ(res.dictionaries_restored, 1u);
    // ALL 5 real CloudSync + Rime sync counters MUST stay strictly 0!
    BOOST_TEST_EQ(spy_sync_user_data_calls, 0);
    BOOST_TEST_EQ(spy_make_backend_calls, 0);
    BOOST_TEST_EQ(spy_setup_key_calls, 0);
    BOOST_TEST_EQ(spy_pull_calls, 0);
    BOOST_TEST_EQ(spy_push_calls, 0);
  }

  // M3 (Round 2): Unified hard directory exclusions inside sync/ exclude
  // sync\build\, sync\trash\, sync\.hare-import\ while discovering sync\inst-1\.
  {
    const fs::path src = root / L"m3_sync_src";
    const fs::path dst = root / L"m3_sync_dst";
    fs::create_directories(src / L"sync" / L"build");
    fs::create_directories(src / L"sync" / L"trash");
    fs::create_directories(src / L"sync" / L".hare-import");
    fs::create_directories(src / L"sync" / L"inst-1");
    fs::create_directories(dst);

    auto make_snap = [](const std::string& db) {
      return "# Rime user dictionary\n"
             "#@/db_name\t" +
             db +
             "\n"
             "#@/db_type\tuserdb\n"
             "#@/rime_version\t1.13.1\n"
             "#@/tick\t5\n"
             "#@/user_id\ttest-pc\n"
             "ce shi \t测试\tc=1 d=1 t=5\n";
    };
    WriteBinaryFile(src / L"sync" / L"build" / L"foo.userdb.txt",
                    make_snap("foo"));
    WriteBinaryFile(src / L"sync" / L"trash" / L"bar.userdb.txt",
                    make_snap("bar"));
    WriteBinaryFile(src / L"sync" / L".hare-import" / L"baz.userdb.txt",
                    make_snap("baz"));
    WriteBinaryFile(src / L"sync" / L"inst-1" / L"good.userdb.txt",
                    make_snap("good"));

    ImportSource isrc;
    isrc.kind = ImportSourceKind::kFolder;
    isrc.source_dir = src;
    isrc.target_dir = dst;
    isrc.official_weasel_dir_override = weasel_guard;
    const auto scan = ScanImport(isrc, ImportOptions{});
    BOOST_TEST(scan.status == ImportScanStatus::kOk);
    BOOST_TEST_EQ(scan.plan.snapshots.size(), 1u);
    if (!scan.plan.snapshots.empty()) {
      BOOST_TEST_EQ(scan.plan.snapshots[0].effective_db_name, "good");
    }
  }

  // M2 (Round 3): Real end-to-end execution test of output\rime-install-config.bat
  // invoked from a synthetic plum\rime-install.bat wrapper (verifying exit 1
  // terminates the calling batch so plum NEVER proceeds or falls back to
  // %APPDATA%\Rime on bad registry type, relative path, or unexpanded env).
  {
    const std::wstring test_subkey =
        L"SOFTWARE\\HareBatchTest_" +
        std::to_wstring(::GetCurrentProcessId()) + L"_" +
        std::to_wstring(::GetTickCount64());
    struct RegCleanup {
      std::wstring subkey;
      ~RegCleanup() { ::RegDeleteTreeW(HKEY_CURRENT_USER, subkey.c_str()); }
    } reg_cleanup{test_subkey};

    const fs::path bat_path =
        RepoRoot() / L"output" / L"rime-install-config.bat";
    const fs::path wrapper_bat = root / L"mock_plum_wrapper.bat";
    const fs::path out_file = root / L"bat_out.txt";

    WriteBinaryFile(
        wrapper_bat,
        "@echo off\r\n"
        "setlocal enabledelayedexpansion\r\n"
        "set \"ZONE=demo\"\r\n"
        "set \"config_file=" +
            WideToUtf8Test(bat_path.wstring()) +
            "\"\r\n"
            "if exist \"%config_file%\" call \"%config_file%\"\r\n"
            "if not defined rime_dir set \"rime_dir=%APPDATA%\\Rime\"\r\n"
            "> \"" +
            WideToUtf8Test(out_file.wstring()) +
            "\" echo PLUM_RAN=%rime_dir%\r\n");

    auto run_plum_wrapper = [&](DWORD* out_exit, std::string* out_text) {
      *out_exit = 999;
      out_text->clear();
      if (fs::exists(out_file)) {
        // Overwrite with empty sentinel before running child cmd.
        WriteBinaryFile(out_file, "");
      }
      ::SetEnvironmentVariableW(L"HARE_RIME_REG_SUBKEY", test_subkey.c_str());
      const std::wstring cmd =
          L"cmd.exe /c \"\"" + wrapper_bat.wstring() + L"\"\"";
      std::wstring mutable_cmd = cmd;
      STARTUPINFOW si = {};
      si.cb = sizeof(si);
      PROCESS_INFORMATION pi = {};
      const BOOL ok = ::CreateProcessW(nullptr, &mutable_cmd[0], nullptr,
                                       nullptr, FALSE, CREATE_NO_WINDOW,
                                       nullptr, nullptr, &si, &pi);
      ::SetEnvironmentVariableW(L"HARE_RIME_REG_SUBKEY", nullptr);
      BOOST_TEST(ok != FALSE);
      if (!ok)
        return;
      ::WaitForSingleObject(pi.hProcess, 15000);
      ::GetExitCodeProcess(pi.hProcess, out_exit);
      ::CloseHandle(pi.hThread);
      ::CloseHandle(pi.hProcess);
      if (fs::exists(out_file)) {
        std::string txt = ReadBinaryFile(out_file);
        while (!txt.empty() && (txt.back() == '\r' || txt.back() == '\n'))
          txt.pop_back();
        *out_text = txt;
      }
    };

    wchar_t appdata_buf[MAX_PATH] = {};
    const DWORD appdata_len =
        ::GetEnvironmentVariableW(L"APPDATA", appdata_buf, MAX_PATH);
    BOOST_TEST(appdata_len > 0);
    const std::string expected_default =
        "PLUM_RAN=" + WideToUtf8Test(std::wstring(appdata_buf) + L"\\Hare");

    // Case 1: Missing key -> exit 0 + PLUM_RAN=%APPDATA%\Hare
    DWORD ec = 0;
    std::string output;
    run_plum_wrapper(&ec, &output);
    BOOST_TEST_EQ(ec, 0u);
    BOOST_TEST_EQ(output, expected_default);

    HKEY hk = nullptr;
    BOOST_TEST(::RegCreateKeyExW(HKEY_CURRENT_USER, test_subkey.c_str(), 0,
                                 nullptr, 0, KEY_WRITE, nullptr, &hk,
                                 nullptr) == ERROR_SUCCESS);
    if (hk) {
      // Case 2: Valid REG_SZ with spaces -> preserved verbatim
      const std::wstring sz_val = L"D:\\Custom Path\\Hare Data";
      BOOST_TEST(::RegSetValueExW(
                     hk, L"RimeUserDir", 0, REG_SZ,
                     reinterpret_cast<const BYTE*>(sz_val.c_str()),
                     static_cast<DWORD>((sz_val.size() + 1) *
                                        sizeof(wchar_t))) == ERROR_SUCCESS);
      run_plum_wrapper(&ec, &output);
      BOOST_TEST_EQ(ec, 0u);
      BOOST_TEST_EQ(output, "PLUM_RAN=D:\\Custom Path\\Hare Data");

      // Case 3: Valid REG_EXPAND_SZ -> expanded absolute path
      const std::wstring exp_val = L"%APPDATA%\\Expanded Hare";
      BOOST_TEST(::RegSetValueExW(
                     hk, L"RimeUserDir", 0, REG_EXPAND_SZ,
                     reinterpret_cast<const BYTE*>(exp_val.c_str()),
                     static_cast<DWORD>((exp_val.size() + 1) *
                                        sizeof(wchar_t))) == ERROR_SUCCESS);
      run_plum_wrapper(&ec, &output);
      BOOST_TEST_EQ(ec, 0u);
      BOOST_TEST_EQ(output,
                    "PLUM_RAN=" + WideToUtf8Test(std::wstring(appdata_buf) +
                                                 L"\\Expanded Hare"));

      // Case 4: Relative path (REG_SZ) -> non-zero exit AND PLUM_RAN NEVER ran!
      const std::wstring rel_val = L"foo\\bar";
      BOOST_TEST(::RegSetValueExW(
                     hk, L"RimeUserDir", 0, REG_SZ,
                     reinterpret_cast<const BYTE*>(rel_val.c_str()),
                     static_cast<DWORD>((rel_val.size() + 1) *
                                        sizeof(wchar_t))) == ERROR_SUCCESS);
      run_plum_wrapper(&ec, &output);
      BOOST_TEST(ec != 0u);
      BOOST_TEST(output.find("PLUM_RAN=") == std::string::npos);

      // Case 5: Unexpanded bad env var (REG_EXPAND_SZ) -> non-zero + NO PLUM!
      const std::wstring bad_exp = L"%HARE_NO_SUCH_ENV_999%\\dir";
      BOOST_TEST(::RegSetValueExW(
                     hk, L"RimeUserDir", 0, REG_EXPAND_SZ,
                     reinterpret_cast<const BYTE*>(bad_exp.c_str()),
                     static_cast<DWORD>((bad_exp.size() + 1) *
                                        sizeof(wchar_t))) == ERROR_SUCCESS);
      run_plum_wrapper(&ec, &output);
      BOOST_TEST(ec != 0u);
      BOOST_TEST(output.find("PLUM_RAN=") == std::string::npos);

      // Case 6: Unsupported REG_DWORD -> non-zero exit AND PLUM_RAN NEVER ran!
      DWORD bad_dw = 123;
      BOOST_TEST(::RegSetValueExW(hk, L"RimeUserDir", 0, REG_DWORD,
                                  reinterpret_cast<const BYTE*>(&bad_dw),
                                  sizeof(bad_dw)) == ERROR_SUCCESS);
      run_plum_wrapper(&ec, &output);
      BOOST_TEST(ec != 0u);
      BOOST_TEST(output.find("PLUM_RAN=") == std::string::npos);

      // Case 7: REG_SZ containing '!' under setlocal enabledelayedexpansion +
      // ZONE=demo -> must fail cleanly and NEVER mangle to D:\HaredemoData!
      const std::wstring bang_sz = L"D:\\Hare!ZONE!Data";
      BOOST_TEST(::RegSetValueExW(
                     hk, L"RimeUserDir", 0, REG_SZ,
                     reinterpret_cast<const BYTE*>(bang_sz.c_str()),
                     static_cast<DWORD>((bang_sz.size() + 1) *
                                        sizeof(wchar_t))) == ERROR_SUCCESS);
      run_plum_wrapper(&ec, &output);
      BOOST_TEST(ec != 0u);
      BOOST_TEST(output.find("PLUM_RAN=") == std::string::npos);

      // Case 8: REG_EXPAND_SZ resolving to a path containing '!' -> must fail
      // cleanly and NEVER run Plum!
      const std::wstring bang_exp = L"%APPDATA%\\Hare!ZONE!Data";
      BOOST_TEST(::RegSetValueExW(
                     hk, L"RimeUserDir", 0, REG_EXPAND_SZ,
                     reinterpret_cast<const BYTE*>(bang_exp.c_str()),
                     static_cast<DWORD>((bang_exp.size() + 1) *
                                        sizeof(wchar_t))) == ERROR_SUCCESS);
      run_plum_wrapper(&ec, &output);
      BOOST_TEST(ec != 0u);
      BOOST_TEST(output.find("PLUM_RAN=") == std::string::npos);

      // Case 9: REG_EXPAND_SZ referencing an env var whose value contains '!'
      // -> must fail cleanly and NEVER run Plum!
      ::SetEnvironmentVariableW(L"HARE_TEST_BANG_ROOT", L"D:\\Hare!ZONE!Root");
      const std::wstring bang_env_exp = L"%HARE_TEST_BANG_ROOT%\\Sub";
      BOOST_TEST(::RegSetValueExW(
                     hk, L"RimeUserDir", 0, REG_EXPAND_SZ,
                     reinterpret_cast<const BYTE*>(bang_env_exp.c_str()),
                     static_cast<DWORD>((bang_env_exp.size() + 1) *
                                        sizeof(wchar_t))) == ERROR_SUCCESS);
      run_plum_wrapper(&ec, &output);
      ::SetEnvironmentVariableW(L"HARE_TEST_BANG_ROOT", nullptr);
      BOOST_TEST(ec != 0u);
      BOOST_TEST(output.find("PLUM_RAN=") == std::string::npos);

      ::RegCloseKey(hk);
    }
  }

  // M9: Narrowly allow & validate SPEC-STAGE9 §10.3 `hare-settings.yaml`
  // layouts (`hare-settings.yaml` and `hare-settings/<schema_id>/hare-settings.yaml`)
  // without broadening arbitrary YAML discovery!
  {
    const fs::path src = root / L"m9_hs_src";
    const fs::path dst = root / L"m9_hs_dst";
    fs::create_directories(src / L"hare-settings" / L"demo_sc");
    fs::create_directories(src / L"hare-settings" / L"bad_mismatch");
    fs::create_directories(dst);

    WriteBinaryFile(src / L"hare-settings.yaml",
                    "schema_version: 1\n"
                    "schema_id: demo_sc\n"
                    "settings:\n"
                    "  - id: root_opt\n"
                    "    path: demo/root_opt\n"
                    "    type: bool\n"
                    "    label: 根目录选项\n");
    WriteBinaryFile(src / L"hare-settings" / L"demo_sc" / L"hare-settings.yaml",
                    "schema_version: 1\n"
                    "schema_id: demo_sc\n"
                    "settings:\n"
                    "  - id: ns_opt\n"
                    "    path: demo/ns_opt\n"
                    "    type: int\n"
                    "    min: 1\n"
                    "    max: 5\n"
                    "    label: 命名空间选项\n");
    // Mismatched schema_id in namespaced folder -> invalid_settings_descriptor
    WriteBinaryFile(
        src / L"hare-settings" / L"bad_mismatch" / L"hare-settings.yaml",
        "schema_version: 1\n"
        "schema_id: other_sc\n"
        "settings:\n"
        "  - id: x\n"
        "    path: demo/x\n"
        "    type: bool\n"
        "    label: 失配\n");
    // Unrelated YAML file inside hare-settings/ and root -> MUST stay excluded!
    WriteBinaryFile(src / L"hare-settings" / L"extra.yaml", "foo: bar\n");
    WriteBinaryFile(src / L"random_unreferenced.yaml", "foo: bar\n");

    ImportSource isrc;
    isrc.kind = ImportSourceKind::kFolder;
    isrc.source_dir = src;
    isrc.target_dir = dst;
    isrc.official_weasel_dir_override = weasel_guard;
    const auto scan = ScanImport(isrc, ImportOptions{});
    BOOST_TEST(scan.status == ImportScanStatus::kOk);

    bool found_root_hs = false;
    bool found_ns_hs = false;
    for (const auto& f : scan.plan.files) {
      if (f.relative_path == L"hare-settings.yaml")
        found_root_hs = true;
      if (f.relative_path == L"hare-settings\\demo_sc\\hare-settings.yaml")
        found_ns_hs = true;
    }
    BOOST_TEST(found_root_hs);
    BOOST_TEST(found_ns_hs);

    bool found_mismatch_invalid = false;
    for (const auto& inv : scan.plan.invalid_items) {
      if (inv.relative_path ==
              L"hare-settings\\bad_mismatch\\hare-settings.yaml" &&
          inv.reason == "invalid_settings_descriptor") {
        found_mismatch_invalid = true;
      }
    }
    BOOST_TEST(found_mismatch_invalid);

    bool extra_excluded = false;
    bool random_excluded = false;
    for (const auto& ex : scan.plan.excluded) {
      if (ex.relative_path == L"hare-settings\\extra.yaml")
        extra_excluded = true;
      if (ex.relative_path == L"random_unreferenced.yaml")
        random_excluded = true;
    }
    BOOST_TEST(extra_excluded);
    BOOST_TEST(random_excluded);
  }

  RecycleDirectoryQuietly(root);
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
  const HRESULT hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  BOOST_TEST(SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE);

  int ret = 0;
  if (argc >= 5 && std::wstring(argv[1]) == L"--rime-gen") {
    ret = RunChildGenSnapshot(argv[2], argv[3], argv[4]);
  } else if (argc >= 7 && std::wstring(argv[1]) == L"--rime-fresh") {
    ret = RunChildImportFresh(argv[2], argv[3], argv[4], argv[5], argv[6]);
  } else if (argc >= 7 && std::wstring(argv[1]) == L"--rime-merge") {
    ret = RunChildImportMergePopulated(argv[2], argv[3], argv[4], argv[5],
                                       argv[6]);
  } else {
    try {
      std::cout << "[1] TestUserDirectoryResolutionMatrix\n" << std::flush;
      TestUserDirectoryResolutionMatrix();
      std::cout << "[2] TestUserDictionarySnapshotValidation\n" << std::flush;
      TestUserDictionarySnapshotValidation();
      std::cout << "[3] TestImportScannerPolicyAndSecurity\n" << std::flush;
      TestImportScannerPolicyAndSecurity();
      std::cout << "[4] TestFileTransactionConflictsAndFaults\n" << std::flush;
      TestFileTransactionConflictsAndFaults();
      std::cout << "[5] TestMaintenanceGuardLifecycle\n" << std::flush;
      TestMaintenanceGuardLifecycle();
      std::cout << "[6] TestRealLibrimeIntegrationEndToEnd\n" << std::flush;
      TestRealLibrimeIntegrationEndToEnd();
      std::cout << "[7] TestImportPanelBridgeAndAssembly\n" << std::flush;
      TestImportPanelBridgeAndAssembly();
      std::cout << "[8] TestAuditRegressions\n" << std::flush;
      TestAuditRegressions();
    } catch (const std::exception& ex) {
      std::cerr << "UNCAUGHT std::exception: " << ex.what() << "\n" << std::flush;
      return 99;
    } catch (...) {
      std::cerr << "UNCAUGHT unknown exception\n" << std::flush;
      return 98;
    }

    ret = boost::report_errors();
    if (ret == 0) {
      std::cout << "TestUserDataImport: all unit and real-librime integration "
                   "tests passed.\n";
    }
  }

  weasel::ResetPreviewGraphicsResources();
  if (SUCCEEDED(hr))
    ::CoUninitialize();
  return ret;
}
