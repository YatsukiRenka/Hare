// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka
//
// Real-librime automated acceptance suite for Stage 9 Phase 9.1:
// - Shared Stage 9 infrastructure (CustomYamlPatch,
//   SettingsDeployment, SettingsConfiguration, ConfigurationCoordinator)
// - Plugins & Switches engine + bridge (PluginSettings, PluginPanel)
// - Real librime 1.19.0 & librime-lua runtime session verification
// - Mixed Stage 8 (hare.symbols) + Stage 9.1 coexistence & reversibility
// - Worker/Rime single-thread & zero-init Cloud Sync startup gates

#include "AdvancedSettings.h"
#include "AppearancePanel.h"
#include "AppearancePreview.h"
#include "AppearanceSettings.h"
#include "ConfigurationPanel.h"
#include "CustomYamlPatch.h"
#include "DictionaryController.h"
#include "ExternalRimeTools.h"
#include "FontCatalog.h"
#include "GeneralPanel.h"
#include "PluginPanel.h"
#include "PluginSettings.h"
#include "SchemasPanel.h"
#include "SettingsConfiguration.h"
#include "SettingsDeployment.h"
#include "SettingsDescriptors.h"
#include "SettingsRime.h"
#include "SettingsSession.h"
#include "SettingsWorker.h"
#include "SkinPanel.h"
#include "SkinStore.h"
#include "SwitcherSettings.h"
#include "SymbolPanel.h"
#include "SymbolSettings.h"
#include "UserDictionaryService.h"
#include "WorkspaceDeployment.h"

#include <HareSkinPreview.h>
#include <rime_api.h>
#include <rime_levers_api.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void FailImpl(const char* expr,
              const char* file,
              int line,
              const std::string& detail = {}) {
  ++g_failures;
  std::cerr << "[FAIL] " << file << ":" << line << ": " << expr;
  if (!detail.empty())
    std::cerr << " (" << detail << ")";
  std::cerr << "\n";
}

#define CHECK(expr)                                \
  do {                                             \
    if (!(expr)) {                                 \
      FailImpl(#expr, __FILE__, __LINE__);         \
      return false;                                \
    }                                              \
  } while (0)

#define CHECK_MSG(expr, msg)                       \
  do {                                             \
    if (!(expr)) {                                 \
      FailImpl(#expr, __FILE__, __LINE__, (msg));  \
      return false;                                \
    }                                              \
  } while (0)

std::string WideToUtf8(const std::wstring& w) {
  if (w.empty())
    return {};
  const int n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(),
                                      static_cast<int>(w.size()), nullptr, 0,
                                      nullptr, nullptr);
  if (n <= 0)
    return {};
  std::string out(static_cast<size_t>(n), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        &out[0], n, nullptr, nullptr);
  return out;
}

fs::path GetExePath() {
  wchar_t buf[MAX_PATH] = {};
  const DWORD len = ::GetModuleFileNameW(nullptr, buf, MAX_PATH);
  return fs::path(std::wstring(buf, len));
}

fs::path GetRepoRoot() {
  return GetExePath().parent_path().parent_path().parent_path().parent_path();
}

const char* ArchName() {
#if defined(_WIN64)
  return "x64";
#else
  return "Win32";
#endif
}

fs::path ExpectedRimeDllPath(const fs::path& repo_root) {
#if defined(_WIN64)
  return repo_root / L"output" / L"rime.dll";
#else
  return repo_root / L"output" / L"Win32" / L"rime.dll";
#endif
}

bool WriteTextFile(const fs::path& p, const std::string& content) {
  std::error_code ec;
  fs::create_directories(p.parent_path(), ec);
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  if (!out.is_open())
    return false;
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  return out.good();
}

std::string ReadTextFile(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  if (!in.is_open())
    return {};
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

struct LoadedRime {
  HMODULE mod = nullptr;
  RimeApi* api = nullptr;
  RimeLeversApi* levers = nullptr;

  ~LoadedRime() {
    if (mod) {
      ::FreeLibrary(mod);
      mod = nullptr;
    }
  }
};

bool LoadShippedRimeDll(const fs::path& repo_root, LoadedRime* out) {
  const fs::path expected = fs::weakly_canonical(ExpectedRimeDllPath(repo_root));
  CHECK_MSG(fs::exists(expected),
            "missing shipped rime.dll: " + expected.string());

  HMODULE h = ::LoadLibraryW(expected.c_str());
  CHECK_MSG(h != nullptr, "LoadLibraryW failed for " + expected.string());
  out->mod = h;

  wchar_t actual_buf[MAX_PATH] = {};
  const DWORD actual_len = ::GetModuleFileNameW(h, actual_buf, MAX_PATH);
  const fs::path actual =
      fs::weakly_canonical(std::wstring(actual_buf, actual_len));
  CHECK_MSG(_wcsicmp(actual.c_str(), expected.c_str()) == 0,
            "loaded wrong rime.dll: " + actual.string());

  using GetApiFn = RimeApi* (*)();
  auto fn = reinterpret_cast<GetApiFn>(::GetProcAddress(h, "rime_get_api"));
  CHECK(fn != nullptr);
  out->api = fn();
  CHECK(out->api != nullptr);
  CHECK(RIME_PROVIDED(out->api, get_version));
  const char* ver = out->api->get_version();
  CHECK_MSG(ver != nullptr && std::string(ver) == "1.19.0",
            std::string("unexpected librime version: ") +
                (ver ? ver : "null"));
  return true;
}

struct IsolatedEnv {
  fs::path root;
  fs::path shared_dir;
  fs::path user_dir;
  fs::path prebuilt_dir;
  fs::path staging_dir;
  fs::path log_dir;
  fs::path temp_dir;
  std::string shared_utf8;
  std::string user_utf8;
  std::string prebuilt_utf8;
  std::string staging_utf8;
  std::string log_utf8;

  bool Init(const fs::path& repo_root,
            const std::string& run_id,
            const std::string& case_name) {
    root = repo_root / L".temp" / L"stage9-tests" /
           std::wstring(run_id.begin(), run_id.end()) /
           std::wstring(ArchName(), ArchName() + std::strlen(ArchName())) /
           std::wstring(case_name.begin(), case_name.end());
    shared_dir = root / L"shared";
    user_dir = root / L"user";
    prebuilt_dir = root / L"prebuilt";
    staging_dir = user_dir / L"build";
    log_dir = root / L"logs";
    temp_dir = root / L"tmp";
    std::error_code ec;
    fs::create_directories(shared_dir / L"lua" / L"hare", ec);
    fs::create_directories(user_dir, ec);
    fs::create_directories(prebuilt_dir, ec);
    fs::create_directories(staging_dir, ec);
    fs::create_directories(log_dir, ec);
    fs::create_directories(temp_dir, ec);

    ::SetEnvironmentVariableW(L"TEMP", temp_dir.c_str());
    ::SetEnvironmentVariableW(L"TMP", temp_dir.c_str());

    const fs::path staged = repo_root / L"output" / L"data" / L"lua" / L"hare";
    CHECK_MSG(fs::exists(staged / L"symbols.lua"), "staged symbols.lua missing");
    CHECK_MSG(fs::exists(staged / L"symbols_data.lua"),
              "staged symbols_data.lua missing");
    fs::copy_file(staged / L"symbols.lua",
                  shared_dir / L"lua" / L"hare" / L"symbols.lua",
                  fs::copy_options::overwrite_existing, ec);
    CHECK(!ec);
    fs::copy_file(staged / L"symbols_data.lua",
                  shared_dir / L"lua" / L"hare" / L"symbols_data.lua",
                  fs::copy_options::overwrite_existing, ec);
    CHECK(!ec);

    shared_utf8 = WideToUtf8(shared_dir.wstring());
    user_utf8 = WideToUtf8(user_dir.wstring());
    prebuilt_utf8 = WideToUtf8(prebuilt_dir.wstring());
    staging_utf8 = WideToUtf8(staging_dir.wstring());
    log_utf8 = WideToUtf8(log_dir.wstring());
    return true;
  }

  RimeTraits MakeTraits() const {
    RimeTraits t = {};
    RIME_STRUCT_INIT(RimeTraits, t);
    t.shared_data_dir = shared_utf8.c_str();
    t.user_data_dir = user_utf8.c_str();
    t.prebuilt_data_dir = prebuilt_utf8.c_str();
    t.staging_dir = staging_utf8.c_str();
    t.log_dir = log_utf8.c_str();
    t.distribution_name = "HareStage9Test";
    t.distribution_code_name = "HareStage9Test";
    t.distribution_version = "0.1.0";
    t.app_name = "rime.hare_stage9_test";
    t.min_log_level = 2;
    return t;
  }
};

std::map<std::wstring, std::string> SnapshotDirSha256(const fs::path& dir) {
  std::map<std::wstring, std::string> out;
  std::error_code ec;
  if (!fs::exists(dir, ec))
    return out;
  for (const auto& entry : fs::recursive_directory_iterator(dir, ec)) {
    if (entry.is_regular_file(ec)) {
      std::string sha;
      const auto bytes = ReadTextFile(entry.path());
      hare::ComputeSha256HexString(bytes, &sha);
      out[fs::relative(entry.path(), dir, ec).wstring()] = sha;
    }
  }
  return out;
}

hare::MaintenanceIpcHooks MakeOfflineMaintenanceHooks(
    const std::string& run_id,
    const std::string& tag,
    std::vector<std::string>* order_log = nullptr) {
  hare::MaintenanceIpcHooks h;
  h.mutex_name = L"Local\\HareStage9TestMutex_" +
                 std::wstring(run_id.begin(), run_id.end()) + L"_" +
                 std::wstring(tag.begin(), tag.end());
  h.start_maintenance = []() {
    return hare::MaintenanceAcquireStatus::kServerAbsent;
  };
  h.end_maintenance = []() { return true; };
  if (order_log) {
    h.order_observer = [order_log](const char* ev) {
      order_log->emplace_back(ev ? ev : "");
    };
  }
  return h;
}

hare::MaintenanceIpcHooks MakeRunningMaintenanceHooks(
    const std::string& run_id,
    const std::string& tag,
    bool end_ok = true,
    std::vector<std::string>* order_log = nullptr) {
  hare::MaintenanceIpcHooks h;
  h.mutex_name = L"Local\\HareStage9TestMutex_" +
                 std::wstring(run_id.begin(), run_id.end()) + L"_" +
                 std::wstring(tag.begin(), tag.end());
  h.start_maintenance = []() {
    return hare::MaintenanceAcquireStatus::kRunningOk;
  };
  h.end_maintenance = [end_ok]() { return end_ok; };
  if (order_log) {
    h.order_observer = [order_log](const char* ev) {
      order_log->emplace_back(ev ? ev : "");
    };
  }
  return h;
}

// ============================================================================
// Case 1: Document Resources Budget + Worker/Rime Gates + Bridge Security
// ============================================================================
bool RunResourcesAndWorkerCase(const fs::path& repo_root,
                               const std::string& /*run_id*/) {
  std::cout << "[CASE] resources_and_worker (" << ArchName() << ")\n";

  // 1A. Verify native Slint UI modules and exact 6-section + Dictionary order.
  const fs::path slint_dir = repo_root / L"WeaselDeployer" / L"slint";
  const char* const kSlintModules[] = {
      "Tokens.slint",
      "L10n.slint",
      "Components.slint",
      "CloudSyncView.slint",
      "AppearanceStyleView.slint",
      "SkinsCatalogView.slint",
      "SkinEditorView.slint",
      "SchemasView.slint",
      "DictionaryView.slint",
      "PluginsView.slint",
      "GeneralSettingsView.slint",
      "AdvancedEditorView.slint",
      "ImportView.slint",
      "SettingsApp.slint",
  };
  for (const char* mod : kSlintModules) {
    const fs::path p =
        slint_dir / std::wstring(mod, mod + std::strlen(mod));
    CHECK_MSG(fs::exists(p), std::string("missing Slint module: ") + mod);
    const std::string text = ReadTextFile(p);
    CHECK_MSG(!text.empty(), std::string("empty Slint module: ") + mod);
    const int wlen = ::MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
        static_cast<int>(text.size()), nullptr, 0);
    CHECK_MSG(wlen > 0, std::string("invalid UTF-8 in Slint module: ") + mod);
  }
  const std::string app_slint = ReadTextFile(slint_dir / L"SettingsApp.slint");
  CHECK(app_slint.find("DictionaryView") != std::string::npos);
  {
    const size_t p_cloud = app_slint.find("L10n.nav-cloud");
    const size_t p_app = app_slint.find("L10n.nav-appearance");
    const size_t p_sch = app_slint.find("L10n.nav-schemas");
    const size_t p_plg = app_slint.find("L10n.nav-plugins");
    const size_t p_gen = app_slint.find("L10n.nav-general");
    const size_t p_imp = app_slint.find("L10n.nav-import");
    CHECK(p_cloud != std::string::npos && p_cloud < p_app && p_app < p_sch &&
          p_sch < p_plg && p_plg < p_gen && p_gen < p_imp);
  }
  CHECK(!fs::exists(repo_root / L"WeaselDeployer" / L"settings.html"));

  // Validate Phase 9.4 bridge verb allowlist negative checks.
  {
    std::string verr;
    CHECK(!hare::ValidateGeneralVerbFields(
        L"general.list", {{L"request", L"1"}, {L"path", L"C:\\evil"}}, &verr));
    CHECK(!hare::ValidateGeneralVerbFields(
        L"text.open", {{L"request", L"1"}, {L"target", L"shared"}}, &verr));
    CHECK(!hare::ValidateGeneralVerbFields(
        L"text.open",
        {{L"request", L"1"}, {L"target", L"schema"}, {L"schema", L"../evil"}},
        &verr));
    CHECK(!hare::ValidateGeneralVerbFields(
        L"text.apply",
        {{L"request", L"1"},
         {L"upload", L"up_0123456789abcdef"},
         {L"revision", L"rev_0123456789abcdef"},
         {L"validation", L"val_0123456789abcdef"},
         {L"confirm", L"0"}},
        &verr));
    CHECK(hare::ValidateGeneralVerbFields(
        L"general.search",
        {{L"request", L"2"}, {L"query", L"繁"}, {L"page", L"1"}}, &verr));
  }

  // Validate Phase 9.3 bridge verb allowlist & FontCatalog.
  {
    std::string verr;
    CHECK(!hare::ValidateAppearanceVerbFields(
        L"appearance.read", {{L"request", L"1"}, {L"path", L"C:\\evil"}},
        &verr));
    CHECK(!hare::ValidateAppearanceVerbFields(
        L"appearance.preview",
        {{L"request", L"1"},
         {L"sequence", L"1"},
         {L"theme", L"purple"},
         {L"mode", L"plain"}},
        &verr));
    CHECK(!hare::ValidateAppearanceVerbFields(
        L"appearance.set",
        {{L"request", L"1"},
         {L"draft", L"draft_0123456789abcdef"},
         {L"item", L"../evil"},
         {L"value", L"1"}},
        &verr));
    CHECK(hare::ValidateAppearanceVerbFields(
        L"appearance.preview",
        {{L"request", L"2"},
         {L"sequence", L"3"},
         {L"theme", L"dark"},
         {L"mode", L"activeSkin"},
         {L"scope", L"schema"}},
        &verr));

    // DirectWrite real system font enumeration + injectable dedup/search
    std::vector<hare::FontFamilyEntry> sys_fonts;
    std::string ferr;
    CHECK_MSG(hare::EnumerateSystemFontsDirectWrite(&sys_fonts, false, &ferr),
              ferr);
    CHECK(!sys_fonts.empty());

    hare::FontCatalog cat([](bool, std::vector<hare::FontFamilyEntry>* out,
                             std::string*) {
      out->push_back({"", L"Microsoft YaHei", L"Microsoft YaHei"});
      out->push_back({"", L"microsoft yahei", L"Microsoft YaHei"});
      out->push_back({"", L"微软雅黑", L"Microsoft YaHei UI"});
      out->push_back({"", L"Consolas", L"Consolas"});
      return true;
    });
    CHECK(cat.EnsureLoaded());
    CHECK(cat.Count() == 3u);
    const auto q_zh = cat.QueryPage(L"微软", 1);
    CHECK(q_zh.ok && q_zh.total_items == 1u &&
          q_zh.items[0].localized_name == L"微软雅黑");
    const auto q_en = cat.QueryPage(L"yahei ui", 1);
    CHECK(q_en.ok && q_en.total_items == 1u &&
          q_en.items[0].localized_name == L"微软雅黑");

    // Compound font preservation
    const std::string preserved =
        hare::ReplacePrimaryFontFamilyPreservingCompound(
            "Microsoft YaHei:bold:0:ffff, Segoe UI Emoji, Arial", "SimSun");
    CHECK_MSG(preserved == "SimSun:bold:0:ffff, Segoe UI Emoji, Arial",
              preserved);
    CHECK(hare::ExtractPrimaryFontFamily(preserved) == "SimSun");
  }

  // Validate Phase 9.2 bridge verb allowlist negative checks.
  {
    hare::SkinFields f;
    f[L"request"] = L"1";
    f[L"extra"] = L"bad";
    CHECK(!hare::ValidateSchemasVerbFields(L"schemas.list", f));

    hare::SkinFields ps_bad;
    ps_bad[L"request"] = L"2";
    ps_bad[L"draft"] = L"0123456789abcdef0123456789abcdef";
    ps_bad[L"pageSize"] = L"11";
    CHECK(!hare::ValidateSchemasVerbFields(L"schemas.options", ps_bad));

    hare::SkinFields apply_unconfirmed;
    apply_unconfirmed[L"request"] = L"3";
    apply_unconfirmed[L"draft"] = L"0123456789abcdef0123456789abcdef";
    apply_unconfirmed[L"revision"] = L"fedcba9876543210fedcba9876543210";
    apply_unconfirmed[L"confirm"] = L"0";
    CHECK(!hare::ValidateSchemasVerbFields(L"schemas.apply", apply_unconfirmed));
  }

  std::cout << "[BUDGET] Native Slint UI Modules (" << ArchName() << "):\n";
  size_t total_slint_bytes = 0;
  for (const char* mod : kSlintModules) {
    const fs::path p =
        slint_dir / std::wstring(mod, mod + std::strlen(mod));
    const size_t sz = static_cast<size_t>(fs::file_size(p));
    total_slint_bytes += sz;
    std::cout << "  - " << mod << ": " << sz << " bytes\n";
  }
  std::cout << "  => Total .slint source: " << total_slint_bytes << " bytes\n";

  // 1C. SettingsWorker + SettingsRime zero-init on Cloud Sync startup &
  // single-thread / concurrency=1 gates (§14.8).
  {
    hare::SettingsRimeOps ops;
    ops.ensure_user_dir = [](std::string*) { return true; };
    ops.initialize_rime = [](std::string*) { return true; };
    ops.read_schema_catalog = []() {
      hare::SchemaCatalogResult r;
      r.ok = true;
      return r;
    };
    ops.read_plugins = [](const std::string& sid) {
      hare::PluginSnapshot s;
      s.ok = true;
      s.schema_id = sid;
      return s;
    };
    ops.apply_plugins = [](const hare::PluginApplyRequest&) {
      hare::PluginApplyResult r;
      r.code = hare::ConfigTransactionCode::kUnchanged;
      return r;
    };
    ops.finalize_rime = []() {};

    hare::SettingsRime sr(ops);
    // Cloud Sync startup performs ZERO librime init!
    CHECK(sr.Diagnostics().init_attempts == 0u);
    CHECK(sr.State() == hare::SettingsRimeState::kUninitialized);

    hare::SettingsWorker worker;
    std::atomic<int> wakeups{0};
    CHECK(worker.Start(
        [&]() {
          ++wakeups;
          return true;
        },
        [&]() { sr.ShutdownOnWorker(); }));

    // Cloud mutation does NOT initialize librime.
    std::atomic<bool> cloud_done{false};
    CHECK(worker.Submit(
              hare::SettingsJobKind::kCloudMutation,
              []() { ::Sleep(10); },
              [&](bool ok) { cloud_done = ok; },
              /*exclusive=*/true) == hare::SettingsSubmitResult::kAccepted);
    while (!cloud_done.load()) {
      worker.DrainCompletions();
      ::Sleep(5);
    }
    CHECK(sr.Diagnostics().init_attempts == 0u);

    // Overlapping exclusive mutation rejected with kBusy.
    std::atomic<bool> gate{false};
    std::atomic<bool> job1_done{false};
    CHECK(worker.Submit(
              hare::SettingsJobKind::kSettingsDeploy,
              [&]() {
                sr.ReadSchemaCatalog();
                while (!gate.load())
                  ::Sleep(5);
                hare::PluginApplyRequest req;
                sr.ApplyPlugins(req);
              },
              [&](bool) { job1_done = true; },
              /*exclusive=*/true) == hare::SettingsSubmitResult::kAccepted);
    CHECK(worker.Submit(
              hare::SettingsJobKind::kSettingsDeploy, []() {}, [](bool) {},
              /*exclusive=*/true) == hare::SettingsSubmitResult::kBusy);
    gate = true;
    while (!job1_done.load()) {
      worker.DrainCompletions();
      ::Sleep(5);
    }

    worker.Join();
    const auto diag = sr.Diagnostics();
    CHECK(diag.init_attempts == 1u);
    CHECK(diag.distinct_thread_count == 1u);
    CHECK(diag.max_concurrent_calls == 1);
    CHECK(!diag.cross_thread_violation);
  }

  // 1D. ConfigurationCoordinator: CSPRNG-only tokens & single writable draft
  // per target file.
  {
    hare::ConfigurationCoordinator coord;
    const hare::ConfigTarget t_a{hare::ConfigTargetKind::kSchema, "wanxiang"};
    const hare::ConfigTarget t_b{hare::ConfigTargetKind::kSchema, "luna_pinyin"};
    weasel::FileHashSnapshot snap;
    snap.state = weasel::FileHashState::kAbsent;

    hare::DocumentRevision rev_a;
    CHECK(coord.IssueRevision(t_a, snap, "", 111u, &rev_a));
    CHECK(hare::IsValidOpaqueSessionToken(rev_a.token));

    std::string draft_a;
    std::string conflict_ws;
    CHECK(coord.BeginDraft("plugins", t_a, rev_a.token, &draft_a, &conflict_ws));
    CHECK(coord.MarkDraftDirty(draft_a, true));

    // Second workspace targeting SAME file must be blocked!
    std::string draft_a2;
    CHECK(!coord.BeginDraft("symbols", t_a, rev_a.token, &draft_a2, &conflict_ws));
    CHECK(conflict_ws == "plugins");

    // Different target file is allowed!
    hare::DocumentRevision rev_b;
    CHECK(coord.IssueRevision(t_b, snap, "", 222u, &rev_b));
    std::string draft_b;
    CHECK(coord.BeginDraft("symbols", t_b, rev_b.token, &draft_b, &conflict_ws));

    // Discard unlocks target A.
    CHECK(coord.DiscardDraft(draft_a));
    CHECK(coord.BeginDraft("symbols", t_a, rev_a.token, &draft_a2, &conflict_ws));

    // RNG failure refuses token issuance (no weak fallback!).
    coord.SetFailRngForTest(true);
    hare::DocumentRevision rev_fail;
    CHECK(!coord.IssueRevision(t_a, snap, "", 111u, &rev_fail));
  }

  // 1E. Strict U+001F bridge allowlist validation.
  {
    hare::SkinFields f;
    f[L"request"] = L"1";
    f[L"schema"] = L"wanxiang";
    CHECK(hare::ValidatePluginVerbFields(L"plugins.read", f));

    // Reject arbitrary path / traversal / unknown field
    hare::SkinFields bad_path = f;
    bad_path[L"schema"] = L"..\\default";
    CHECK(!hare::ValidatePluginVerbFields(L"plugins.read", bad_path));

    hare::SkinFields extra = f;
    extra[L"path"] = L"C:\\evil.yaml";
    CHECK(!hare::ValidatePluginVerbFields(L"plugins.read", extra));

    // Reject query > 128 chars
    hare::SkinFields long_q = f;
    long_q[L"kind"] = L"all";
    long_q[L"query"] = std::wstring(129u, L'x');
    CHECK(!hare::ValidatePluginVerbFields(L"plugins.list", long_q));

    // Require confirm=1 on plugins.apply
    hare::SkinFields apply_f;
    apply_f[L"request"] = L"2";
    apply_f[L"draft"] = L"dft_0123456789abcdef0123456789abcdef";
    apply_f[L"revision"] = L"rev_0123456789abcdef0123456789abcdef";
    apply_f[L"confirm"] = L"0";
    CHECK(!hare::ValidatePluginVerbFields(L"plugins.apply", apply_f));
    apply_f[L"confirm"] = L"1";
    CHECK(hare::ValidatePluginVerbFields(L"plugins.apply", apply_f));
  }

  std::cout << "[PASS] resources_and_worker\n";
  return true;
}

// ============================================================================
// Case 2: Shared CustomYamlPatch Tests (with real librime config_load_string)
// ============================================================================
bool RunYamlPatcherCase(const fs::path& repo_root, const std::string& run_id) {
  std::cout << "[CASE] yaml_patcher (" << ArchName() << ")\n";
  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;
  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "yaml_patcher"))
    return false;
  RimeTraits traits = env.MakeTraits();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);

  // Target allowlist checks
  CHECK(hare::IsAllowedConfigTarget({hare::ConfigTargetKind::kDefault, ""}));
  CHECK(hare::IsAllowedConfigTarget({hare::ConfigTargetKind::kWeasel, ""}));
  CHECK(hare::IsAllowedConfigTarget({hare::ConfigTargetKind::kSchema, "wanxiang"}));
  CHECK(!hare::IsAllowedConfigTarget({hare::ConfigTargetKind::kSchema, "../evil"}));
  CHECK(!hare::IsAllowedConfigTarget({hare::ConfigTargetKind::kSchema, "CON"}));
  CHECK(!hare::IsAllowedConfigTarget({hare::ConfigTargetKind::kDefault, "extra"}));

  // 2A. Absent / empty / BOM / comments-only / patch: / patch: {}
  {
    const std::string bom("\xEF\xBB\xBF", 3);
    const std::vector<std::string> inputs = {
        "",
        bom,
        bom + "# header comment\r\n# second comment\r\n",
        "# LF comments only\npatch:\n",
        "patch: {}\r\n",
        "patch: null\n",
    };
    for (const auto& orig : inputs) {
      hare::PatchPlan plan;
      plan.target_kind = hare::ConfigTargetKind::kSchema;
      plan.ops.push_back(hare::PatchOp::SetPatchInt("switches/@0/reset", 1));
      const auto pr = hare::PatchCustomYaml(orig, plan, rime.api);
      CHECK_MSG(pr.status == hare::PatchStatus::kOk && pr.changed, pr.diagnostic);
      if (orig.rfind(bom, 0) == 0) {
        CHECK(pr.patched_yaml.rfind(bom, 0) == 0);
      }
      if (orig.find("# header comment") != std::string::npos) {
        CHECK(pr.patched_yaml.find("# header comment") != std::string::npos);
        CHECK(pr.patched_yaml.find("\r\n") != std::string::npos);
      }
      if (orig.find("# LF comments only") != std::string::npos) {
        CHECK(pr.patched_yaml.find("\r\n") == std::string::npos);
      }
      // Reapplying identical value is a true no-op!
      const auto noop = hare::PatchCustomYaml(pr.patched_yaml, plan, rime.api);
      CHECK(noop.status == hare::PatchStatus::kUnchanged && !noop.changed);
    }
  }

  // 2B. Preserve untouched slices, comments, Unicode, block & flow mappings.
  {
    const std::string doc =
        "# 用户自定义配置\r\n"
        "patch:\r\n"
        "  \"menu/page_size\": 6  # 保留行内注释\r\n"
        "  \"switches/@0/reset\": 0  # 开关注释\r\n"
        "  \"speller/algebra/@next\": \"derive/^zh/z/\"\r\n";
    hare::PatchPlan plan;
    plan.ops.push_back(hare::PatchOp::SetPatchInt("switches/@0/reset", 1));
    plan.ops.push_back(hare::PatchOp::SetPatchNull("engine/filters/@2"));
    const auto pr = hare::PatchCustomYaml(doc, plan, rime.api);
    CHECK_MSG(pr.status == hare::PatchStatus::kOk, pr.diagnostic);
    CHECK(pr.patched_yaml.find("# 用户自定义配置\r\n") != std::string::npos);
    CHECK(pr.patched_yaml.find("\"menu/page_size\": 6  # 保留行内注释\r\n") !=
          std::string::npos);
    CHECK(pr.patched_yaml.find("# 开关注释") != std::string::npos);
    CHECK(pr.patched_yaml.find("\"speller/algebra/@next\": \"derive/^zh/z/\"") !=
          std::string::npos);

    // Now remove the added key and verify original keys/comments survive!
    hare::PatchPlan rm;
    rm.ops.push_back(hare::PatchOp::RemovePatchKey("engine/filters/@2"));
    const auto pr2 = hare::PatchCustomYaml(pr.patched_yaml, rm, rime.api);
    CHECK_MSG(pr2.status == hare::PatchStatus::kOk, pr2.diagnostic);
    CHECK(pr2.patched_yaml.find("engine/filters/@2") == std::string::npos);
    CHECK(pr2.patched_yaml.find("# 保留行内注释") != std::string::npos);
  }

  // Flow mapping preservation
  {
    const std::string flow = "patch: {\"menu/page_size\": 7}\n";
    hare::PatchPlan plan;
    plan.ops.push_back(hare::PatchOp::SetPatchInt("switches/@0/reset", 1));
    const auto pr = hare::PatchCustomYaml(flow, plan, rime.api);
    CHECK_MSG(pr.status == hare::PatchStatus::kOk, pr.diagnostic);
    CHECK(pr.patched_yaml.find("\"menu/page_size\": 7") != std::string::npos);
    hare::PatchPlan rm;
    rm.ops.push_back(hare::PatchOp::RemovePatchKey("switches/@0/reset"));
    const auto pr2 = hare::PatchCustomYaml(pr.patched_yaml, rm, rime.api);
    CHECK_MSG(pr2.status == hare::PatchStatus::kOk, pr2.diagnostic);
    CHECK(pr2.patched_yaml.find("\"menu/page_size\": 7") != std::string::npos);
  }

  // 2C. Reject duplicate keys, aliases, explicit tags, merge keys, invalid
  // UTF-8, oversized > 256 KiB, depth > 16, scalars > 4096, and overlaps.
  {
    CHECK(!hare::ValidateCustomYaml("patch:\n  a: 1\n  a: 2\n",
                                    hare::ConfigTargetKind::kSchema, rime.api)
               .ok);
    CHECK(!hare::ValidateCustomYaml("base: &b\n  x: 1\npatch: *b\n",
                                    hare::ConfigTargetKind::kSchema, rime.api)
               .ok);
    CHECK(!hare::ValidateCustomYaml("patch:\n  a: !!str 123\n",
                                    hare::ConfigTargetKind::kSchema, rime.api)
               .ok);
    CHECK(!hare::ValidateCustomYaml("patch:\n  <<: {a: 1}\n",
                                    hare::ConfigTargetKind::kSchema, rime.api)
               .ok);
    CHECK(!hare::ValidateCustomYaml(std::string("patch:\n  a: ") + '\xFF',
                                    hare::ConfigTargetKind::kSchema, rime.api)
               .ok);
    std::string big(257u * 1024u, ' ');
    CHECK(!hare::ValidateCustomYaml(big, hare::ConfigTargetKind::kSchema,
                                    rime.api)
               .ok);
    std::string deep;
    for (int i = 0; i < 20; ++i)
      deep += "[";
    deep += "1";
    for (int i = 0; i < 20; ++i)
      deep += "]";
    CHECK(!hare::ValidateCustomYaml("patch:\n  a: " + deep + "\n",
                                    hare::ConfigTargetKind::kSchema, rime.api)
               .ok);
    std::string many = "patch:\n";
    for (int i = 0; i < 2100; ++i) {
      many += "  k" + std::to_string(i) + ": v" + std::to_string(i) + "\n";
    }
    CHECK(!hare::ValidateCustomYaml(many, hare::ConfigTargetKind::kSchema,
                                    rime.api)
               .ok);
    // Syntax error reports 1-based line & column!
    const auto bad = hare::ValidateCustomYaml("patch:\n  a: [1, 2\n",
                                              hare::ConfigTargetKind::kSchema);
    CHECK(!bad.ok && bad.line >= 2u);

    // Overlapping slash/nested path rejected!
    hare::PatchPlan ov;
    ov.ops.push_back(hare::PatchOp::SetPatchInt("switches/@0/reset", 1));
    const auto ov_res = hare::PatchCustomYaml(
        "patch:\n  switches:\n    - name: foo\n", ov, rime.api);
    CHECK(ov_res.status == hare::PatchStatus::kUnsupportedYaml);
  }

  rime.api->finalize();
  std::cout << "[PASS] yaml_patcher\n";
  return true;
}

// ============================================================================
// Case 3: Shared SettingsDeployment Transactions, Races, Rollback & Recovery
// ============================================================================
bool RunDeploymentTransactionsCase(const fs::path& repo_root,
                                   const std::string& run_id) {
  std::cout << "[CASE] deployment_transactions (" << ArchName() << ")\n";
  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;
  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "deployment_transactions"))
    return false;

  WriteTextFile(env.shared_dir / L"default.yaml",
                "config_version: '0.40'\n"
                "schema_list:\n"
                "  - schema: parent_sc\n"
                "  - schema: child_sc\n"
                "menu:\n"
                "  page_size: 5\n");
  WriteTextFile(env.shared_dir / L"weasel.yaml",
                "config_version: '0.23'\n"
                "style:\n"
                "  font_point: 14\n");
  WriteTextFile(env.shared_dir / L"parent_sc.schema.yaml",
                "schema:\n"
                "  schema_id: parent_sc\n"
                "  name: ParentSchema\n"
                "switches:\n"
                "  - name: ascii_mode\n"
                "    reset: 0\n"
                "    states: [ZH, EN]\n"
                "engine:\n"
                "  processors:\n"
                "    - ascii_composer\n"
                "    - speller\n"
                "  segmentors:\n"
                "    - abc_segmentor\n"
                "  translators:\n"
                "    - echo_translator\n"
                "  filters:\n"
                "    - uniquifier\n");
  WriteTextFile(env.shared_dir / L"child_sc.schema.yaml",
                "schema:\n"
                "  schema_id: child_sc\n"
                "  name: ChildSchema\n"
                "  dependencies:\n"
                "    - parent_sc\n"
                "switches:\n"
                "  - name: ascii_mode\n"
                "    reset: 0\n"
                "    states: [ZH, EN]\n"
                "engine:\n"
                "  processors:\n"
                "    - ascii_composer\n"
                "    - speller\n"
                "  segmentors:\n"
                "    - abc_segmentor\n"
                "  translators:\n"
                "    - echo_translator\n"
                "  filters:\n"
                "    - uniquifier\n");

  const auto shared_before = SnapshotDirSha256(env.shared_dir);

  RimeTraits traits = env.MakeTraits();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  CHECK(rime.api->deploy_config_file("default.yaml", "config_version"));
  CHECK(rime.api->run_task("workspace_update"));

  const fs::path custom_path = env.user_dir / L"parent_sc.custom.yaml";
  const hare::ConfigTarget target{hare::ConfigTargetKind::kSchema, "parent_sc"};

  // 3A. Rollback of originally ABSENT target restores exact kAbsent!
  {
    std::string sha;
    const auto snap = hare::ReadTargetFileSnapshot(custom_path, nullptr, &sha);
    CHECK(snap.state == weasel::FileHashState::kAbsent);

    hare::SettingsTransactionRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.target = target;
    req.expected_snapshot = snap;
    req.proposed_bytes = "patch:\n  \"switches/@0/reset\": 1\n";

    hare::SettingsDeploymentHooks hooks;
    hooks.maintenance = MakeOfflineMaintenanceHooks(run_id, "absent_rb");
    hooks.faults.fail_deploy = true;

    const auto res = hare::ExecuteSettingsTransaction(req, rime.api, hooks);
    CHECK(res.code == hare::ConfigTransactionCode::kDeployFailedRolledBack);
    CHECK(res.rolled_back && !res.recovery_required);
    CHECK(hare::ReadTargetFileSnapshot(custom_path).state ==
          weasel::FileHashState::kAbsent);
    CHECK(!res.backup_dir.empty() && fs::exists(res.backup_dir));
  }

  // 3B. Clean publish with running server -> mutex released BEFORE EndMaintenance!
  {
    std::vector<std::string> order;
    const auto snap = hare::ReadTargetFileSnapshot(custom_path);
    hare::SettingsTransactionRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.target = target;
    req.expected_snapshot = snap;
    req.proposed_bytes = "patch:\n  \"switches/@0/reset\": 1\n";
    req.verify_deployed = [](RimeApi* r, std::string* err) {
      RimeConfig cfg = {nullptr};
      if (!r->schema_open("parent_sc", &cfg)) {
        *err = "schema_open failed";
        return false;
      }
      int v = -1;
      const Bool ok = r->config_get_int(&cfg, "switches/@0/reset", &v);
      r->config_close(&cfg);
      return ok && v == 1;
    };
    hare::SettingsDeploymentHooks hooks;
    hooks.maintenance = MakeRunningMaintenanceHooks(run_id, "ok1", true, &order);
    const auto res = hare::ExecuteSettingsTransaction(req, rime.api, hooks);
    CHECK_MSG(res.code == hare::ConfigTransactionCode::kOk, res.diagnostic);
    CHECK(!res.reload_pending);
    // Verify mutex_released precedes maintenance_ended in call order!
    auto it_mut = std::find(order.begin(), order.end(), "mutex_released");
    auto it_end = std::find(order.begin(), order.end(), "maintenance_ended");
    CHECK(it_mut != order.end() && it_end != order.end() && it_mut < it_end);
  }

  // 3C. Rapid toggle within 1 second (1 -> 0) + EndMaintenance failure -> kReloadFailed!
  {
    std::string sha;
    const auto snap = hare::ReadTargetFileSnapshot(custom_path, nullptr, &sha);
    hare::SettingsTransactionRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.target = target;
    req.expected_snapshot = snap;
    req.expected_sha256 = sha;
    req.proposed_bytes = "patch:\n  \"switches/@0/reset\": 0\n";
    req.verify_deployed = [](RimeApi* r, std::string* err) {
      RimeConfig cfg = {nullptr};
      if (!r->schema_open("parent_sc", &cfg)) {
        *err = "schema_open failed";
        return false;
      }
      int v = -1;
      const Bool ok = r->config_get_int(&cfg, "switches/@0/reset", &v);
      r->config_close(&cfg);
      return ok && v == 0;
    };
    hare::SettingsDeploymentHooks hooks;
    hooks.maintenance =
        MakeRunningMaintenanceHooks(run_id, "reload_fail", /*end_ok=*/false);
    const auto res = hare::ExecuteSettingsTransaction(req, rime.api, hooks);
    CHECK_MSG(res.code == hare::ConfigTransactionCode::kReloadFailed,
              res.diagnostic);
    CHECK(res.Succeeded());
  }

  // 3D. Reapplying identical bytes -> kUnchanged (zero backup/write).
  {
    std::string sha;
    const auto snap = hare::ReadTargetFileSnapshot(custom_path, nullptr, &sha);
    hare::SettingsTransactionRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.target = target;
    req.expected_snapshot = snap;
    req.expected_sha256 = sha;
    req.proposed_bytes = "patch:\n  \"switches/@0/reset\": 0\n";
    hare::SettingsDeploymentHooks hooks;
    hooks.maintenance = MakeOfflineMaintenanceHooks(run_id, "noop");
    const auto res = hare::ExecuteSettingsTransaction(req, rime.api, hooks);
    CHECK(res.code == hare::ConfigTransactionCode::kUnchanged);
    CHECK(res.backup_dir.empty());
  }

  // 3E. Locked rename-out race preservation: external writer races into
  // vacated target slot after rename-out -> kRecoveryRequired, BOTH preserved!
  {
    std::string sha;
    const auto snap = hare::ReadTargetFileSnapshot(custom_path, nullptr, &sha);
    hare::SettingsTransactionRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.target = target;
    req.expected_snapshot = snap;
    req.expected_sha256 = sha;
    req.proposed_bytes = "patch:\n  \"switches/@0/reset\": 1\n";
    hare::SettingsDeploymentHooks hooks;
    hooks.maintenance = MakeOfflineMaintenanceHooks(run_id, "race");
    const std::string racer_bytes = "# external racer\npatch:\n  \"menu/page_size\": 9\n";
    hooks.faults.after_publish_rename_out = [&]() {
      WriteTextFile(custom_path, racer_bytes);
    };
    const auto res = hare::ExecuteSettingsTransaction(req, rime.api, hooks);
    CHECK(res.code == hare::ConfigTransactionCode::kRecoveryRequired);
    CHECK(res.recovery_required);
    // Racer's file MUST NOT be clobbered AND original backup MUST exist!
    CHECK(ReadTextFile(custom_path) == racer_bytes);
    CHECK(!res.backup_file.empty() && fs::exists(res.backup_file));
  }

  // 3F. Concurrent external edit during publish mtime wait -> kConflict!
  {
    std::string sha;
    const auto snap = hare::ReadTargetFileSnapshot(custom_path, nullptr, &sha);
    hare::SettingsTransactionRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.target = target;
    req.expected_snapshot = snap;
    req.expected_sha256 = sha;
    req.proposed_bytes = "patch:\n  \"switches/@0/reset\": 1\n";
    hare::SettingsDeploymentHooks hooks;
    hooks.maintenance = MakeOfflineMaintenanceHooks(run_id, "mtime_race");
    const std::string ext_bytes = "# edited during wait\npatch:\n  \"menu/page_size\": 8\n";
    hooks.faults.during_publish_mtime_wait = [&]() {
      WriteTextFile(custom_path, ext_bytes);
    };
    const auto res = hare::ExecuteSettingsTransaction(req, rime.api, hooks);
    CHECK(res.code == hare::ConfigTransactionCode::kConflict);
    CHECK(ReadTextFile(custom_path) == ext_bytes);
  }

  // 3G. External edit during rollback -> preserves intervening data & reports kRecoveryRequired!
  {
    std::string sha;
    const auto snap = hare::ReadTargetFileSnapshot(custom_path, nullptr, &sha);
    hare::SettingsTransactionRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.target = target;
    req.expected_snapshot = snap;
    req.expected_sha256 = sha;
    req.proposed_bytes = "patch:\n  \"switches/@0/reset\": 1\n";
    hare::SettingsDeploymentHooks hooks;
    hooks.maintenance = MakeOfflineMaintenanceHooks(run_id, "rb_ext");
    hooks.faults.fail_deploy = true;
    const std::string ext_rb = "# edited during rollback\npatch:\n  \"menu/page_size\": 4\n";
    hooks.faults.before_rollback_lock = [&]() {
      WriteTextFile(custom_path, ext_rb);
    };
    const auto res = hare::ExecuteSettingsTransaction(req, rime.api, hooks);
    CHECK(res.code == hare::ConfigTransactionCode::kRecoveryRequired);
    CHECK(ReadTextFile(custom_path) == ext_rb);
  }

  // 3H. Protected user/shared base-file collision -> kBaseFileConflict, untouched!
  {
    const fs::path user_def = env.user_dir / L"default.yaml";
    const std::string user_def_bytes = "config_version: '0.35'\n# user custom copy\n";
    WriteTextFile(user_def, user_def_bytes);

    const hare::ConfigTarget def_target{hare::ConfigTargetKind::kDefault, ""};
    const fs::path def_custom = env.user_dir / L"default.custom.yaml";
    const auto snap = hare::ReadTargetFileSnapshot(def_custom);
    hare::SettingsTransactionRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.target = def_target;
    req.expected_snapshot = snap;
    req.proposed_bytes = "patch:\n  \"menu/page_size\": 7\n";
    hare::SettingsDeploymentHooks hooks;
    hooks.maintenance = MakeOfflineMaintenanceHooks(run_id, "base_col");
    const auto res = hare::ExecuteSettingsTransaction(req, rime.api, hooks);
    CHECK(res.code == hare::ConfigTransactionCode::kBaseFileConflict);
    CHECK(ReadTextFile(user_def) == user_def_bytes);
  }

  // 3H-2. Real Wanxiang 'LTS' default.yaml + large >800-line / >500-scalar
  // weasel.yaml with YAML anchors/comments against real librime 1.19.0!
  std::string wanxiang_def_bytes;
  {
    const fs::path user_def = env.user_dir / L"default.yaml";
    const fs::path user_weasel = env.user_dir / L"weasel.yaml";
    wanxiang_def_bytes =
        "# Wanxiang base default.yaml\n"
        "config_version: 'LTS'\n"
        "schema_list:\n"
        "  - schema: parent_sc\n"
        "  - schema: child_sc\n"
        "menu:\n"
        "  page_size: 5\n";
    WriteTextFile(user_def, wanxiang_def_bytes);

    std::ostringstream woss;
    woss << "# Wanxiang large weasel.yaml with anchors and >500 scalars\n"
         << "config_version: \"LTS\"\n"
         << "style:\n"
         << "  font_face: Microsoft YaHei\n"
         << "  font_point: 14\n"
         << "  color_scheme: wanxiang_theme_0\n"
         << "preset_color_schemes:\n"
         << "  wanxiang_base: &wanxiang_base\n"
         << "    name: Wanxiang Base\n"
         << "    author: Wanxiang\n"
         << "    back_color: 0xffffff\n"
         << "    border_color: 0xe0e0e0\n"
         << "    text_color: 0x222222\n"
         << "    hilited_text_color: 0x000000\n";
    for (int i = 0; i < 120; ++i) {
      woss << "  # Theme entry " << i << "\n"
           << "  wanxiang_theme_" << i << ":\n"
           << "    <<: *wanxiang_base\n"
           << "    name: Wanxiang Theme " << i << "\n"
           << "    candidate_text_color: 0x333333\n"
           << "    comment_text_color: 0x666666\n"
           << "    label_color: 0x888888\n";
    }
    const std::string wanxiang_weasel_bytes = woss.str();
    CHECK(std::count(wanxiang_weasel_bytes.begin(), wanxiang_weasel_bytes.end(),
                     '\n') > 800);
    WriteTextFile(user_weasel, wanxiang_weasel_bytes);

    // Execute real transaction on default.custom.yaml
    {
      const hare::ConfigTarget def_target{hare::ConfigTargetKind::kDefault, ""};
      const fs::path def_custom = env.user_dir / L"default.custom.yaml";
      const auto snap = hare::ReadTargetFileSnapshot(def_custom);
      hare::SettingsTransactionRequest req;
      req.user_dir = env.user_dir;
      req.shared_dir = env.shared_dir;
      req.target = def_target;
      req.expected_snapshot = snap;
      req.proposed_bytes = "patch:\n  \"menu/page_size\": 7\n";
      hare::SettingsDeploymentHooks hooks;
      hooks.maintenance = MakeRunningMaintenanceHooks(run_id, "lts_def");
      const auto res = hare::ExecuteSettingsTransaction(req, rime.api, hooks);
      CHECK_MSG(res.code == hare::ConfigTransactionCode::kOk, res.diagnostic);
    }

    // Execute real transaction on weasel.custom.yaml
    {
      const hare::ConfigTarget w_target{hare::ConfigTargetKind::kWeasel, ""};
      const fs::path w_custom = env.user_dir / L"weasel.custom.yaml";
      const auto snap = hare::ReadTargetFileSnapshot(w_custom);
      hare::SettingsTransactionRequest req;
      req.user_dir = env.user_dir;
      req.shared_dir = env.shared_dir;
      req.target = w_target;
      req.expected_snapshot = snap;
      req.proposed_bytes = "patch:\n  \"style/font_point\": 16\n";
      hare::SettingsDeploymentHooks hooks;
      hooks.maintenance = MakeRunningMaintenanceHooks(run_id, "lts_weasel");
      const auto res = hare::ExecuteSettingsTransaction(req, rime.api, hooks);
      CHECK_MSG(res.code == hare::ConfigTransactionCode::kOk, res.diagnostic);
    }

    // Execute real workspace redeploy
    {
      hare::SettingsDeploymentHooks hooks;
      hooks.maintenance = MakeRunningMaintenanceHooks(run_id, "lts_redeploy");
      const auto rr = hare::ExecuteWorkspaceRedeploy(env.user_dir,
                                                     env.shared_dir, rime.api,
                                                     hooks);
      CHECK_MSG(rr.code == hare::ConfigTransactionCode::kOk, rr.diagnostic);
    }

    CHECK(ReadTextFile(user_def) == wanxiang_def_bytes);
    CHECK(ReadTextFile(user_weasel) == wanxiang_weasel_bytes);
    CHECK(!fs::exists(env.user_dir / L"trash" / L"default.yaml"));
    CHECK(!fs::exists(env.user_dir / L"trash" / L"weasel.yaml"));
  }

  // 3H-3. Customized user copy '0.40.custom.1234' vs shared '0.40' -> kBaseFileConflict!
  {
    const fs::path user_def = env.user_dir / L"default.yaml";
    const std::string custom_copy_bytes =
        "config_version: '0.40.custom.1234'\n"
        "schema_list:\n"
        "  - schema: parent_sc\n";
    WriteTextFile(user_def, custom_copy_bytes);

    const hare::ConfigTarget def_target{hare::ConfigTargetKind::kDefault, ""};
    const fs::path def_custom = env.user_dir / L"default.custom.yaml";
    std::string sha;
    const auto snap = hare::ReadTargetFileSnapshot(def_custom, nullptr, &sha);
    hare::SettingsTransactionRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.target = def_target;
    req.expected_snapshot = snap;
    req.expected_sha256 = sha;
    req.proposed_bytes = "patch:\n  \"menu/page_size\": 8\n";
    hare::SettingsDeploymentHooks hooks;
    hooks.maintenance = MakeRunningMaintenanceHooks(run_id, "custom_ver_col");
    const auto res = hare::ExecuteSettingsTransaction(req, rime.api, hooks);
    CHECK_MSG(res.code == hare::ConfigTransactionCode::kBaseFileConflict,
              res.diagnostic);
    CHECK(ReadTextFile(user_def) == custom_copy_bytes);
  }

  // 3H-4. User '0.40' vs shared '0.40.minimal' -> allowed (not conflict)!
  {
    const fs::path user_def = env.user_dir / L"default.yaml";
    WriteTextFile(user_def,
                  "config_version: '0.40'\n"
                  "schema_list:\n"
                  "  - schema: parent_sc\n");
    const fs::path shared_minimal = env.root / L"shared_minimal";
    WriteTextFile(shared_minimal / L"default.yaml",
                  "config_version: '0.40.minimal'\n"
                  "schema_list:\n"
                  "  - schema: parent_sc\n");
    std::string detail;
    CHECK_MSG(!hare::HasProtectedBaseFileCollision(
                  env.user_dir, shared_minimal, hare::ConfigTargetKind::kDefault,
                  false, &detail),
              detail);
    CHECK_MSG(!hare::HasProtectedBaseFileCollision(
                  env.user_dir, shared_minimal, hare::ConfigTargetKind::kSchema,
                  true, &detail),
              detail);
  }

  // 3H-5. Rime Ice '2024-05-21' vs shared '0.40' -> allowed & kept intact!
  {
    const fs::path user_def = env.user_dir / L"default.yaml";
    const std::string ice_bytes =
        "config_version: '2024-05-21'\n"
        "schema_list:\n"
        "  - schema: parent_sc\n"
        "  - schema: child_sc\n"
        "menu:\n"
        "  page_size: 5\n";
    WriteTextFile(user_def, ice_bytes);

    const hare::ConfigTarget def_target{hare::ConfigTargetKind::kDefault, ""};
    const fs::path def_custom = env.user_dir / L"default.custom.yaml";
    std::string sha;
    const auto snap = hare::ReadTargetFileSnapshot(def_custom, nullptr, &sha);
    hare::SettingsTransactionRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.target = def_target;
    req.expected_snapshot = snap;
    req.expected_sha256 = sha;
    req.proposed_bytes = "patch:\n  \"menu/page_size\": 8\n";
    hare::SettingsDeploymentHooks hooks;
    hooks.maintenance = MakeRunningMaintenanceHooks(run_id, "rime_ice_ok");
    const auto res = hare::ExecuteSettingsTransaction(req, rime.api, hooks);
    CHECK_MSG(res.code == hare::ConfigTransactionCode::kOk, res.diagnostic);
    CHECK(ReadTextFile(user_def) == ice_bytes);
    CHECK(!fs::exists(env.user_dir / L"trash" / L"default.yaml"));
  }

  // 3H-6. Malformed user default.yaml -> fails safe kBaseFileConflict!
  {
    const fs::path user_def = env.user_dir / L"default.yaml";
    const std::string malformed_bytes =
        "config_version: 'LTS'\n"
        "broken: [unclosed\n"
        "  nested: :\n";
    WriteTextFile(user_def, malformed_bytes);

    const hare::ConfigTarget def_target{hare::ConfigTargetKind::kDefault, ""};
    const fs::path def_custom = env.user_dir / L"default.custom.yaml";
    std::string sha;
    const auto snap = hare::ReadTargetFileSnapshot(def_custom, nullptr, &sha);
    hare::SettingsTransactionRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.target = def_target;
    req.expected_snapshot = snap;
    req.expected_sha256 = sha;
    req.proposed_bytes = "patch:\n  \"menu/page_size\": 9\n";
    hare::SettingsDeploymentHooks hooks;
    hooks.maintenance = MakeRunningMaintenanceHooks(run_id, "malformed_col");
    const auto res = hare::ExecuteSettingsTransaction(req, rime.api, hooks);
    CHECK_MSG(res.code == hare::ConfigTransactionCode::kBaseFileConflict,
              res.diagnostic);
    CHECK(ReadTextFile(user_def) == malformed_bytes);

    // Restore valid LTS default.yaml for subsequent subcases.
    WriteTextFile(user_def, wanxiang_def_bytes);
  }

  // 3I. Server absent -> kSavedPendingReload; unreachable -> kMaintenanceFailed;
  // backup fail -> kBackupFailed; user dir drift -> kConflict!
  {
    std::string sha;
    const auto snap = hare::ReadTargetFileSnapshot(custom_path, nullptr, &sha);
    hare::SettingsTransactionRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.target = target;
    req.expected_snapshot = snap;
    req.expected_sha256 = sha;
    req.proposed_bytes = "patch:\n  \"switches/@0/reset\": 1\n";

    hare::SettingsDeploymentHooks h_unreach;
    h_unreach.maintenance = MakeOfflineMaintenanceHooks(run_id, "unreach");
    h_unreach.maintenance.start_maintenance = []() {
      return hare::MaintenanceAcquireStatus::kServerUnreachable;
    };
    CHECK(hare::ExecuteSettingsTransaction(req, rime.api, h_unreach).code ==
          hare::ConfigTransactionCode::kMaintenanceFailed);

    hare::SettingsDeploymentHooks h_bak;
    h_bak.maintenance = MakeOfflineMaintenanceHooks(run_id, "bakfail");
    h_bak.faults.fail_backup_create = true;
    CHECK(hare::ExecuteSettingsTransaction(req, rime.api, h_bak).code ==
          hare::ConfigTransactionCode::kBackupFailed);

    hare::SettingsDeploymentHooks h_drift;
    h_drift.maintenance = MakeOfflineMaintenanceHooks(run_id, "drift");
    h_drift.check_user_dir_unchanged = []() { return false; };
    CHECK(hare::ExecuteSettingsTransaction(req, rime.api, h_drift).code ==
          hare::ConfigTransactionCode::kConflict);

    hare::SettingsDeploymentHooks h_off;
    h_off.maintenance = MakeOfflineMaintenanceHooks(run_id, "offline_ok");
    const auto r_off = hare::ExecuteSettingsTransaction(req, rime.api, h_off);
    CHECK(r_off.code == hare::ConfigTransactionCode::kSavedPendingReload);
    CHECK(r_off.reload_pending);
  }

  // Verify distribution/shared files are byte-identical after ALL tests!
  CHECK(SnapshotDirSha256(env.shared_dir) == shared_before);

  rime.api->finalize();
  std::cout << "[PASS] deployment_transactions\n";
  return true;
}

// ============================================================================
// Case 4: Real Lua Runtime Session + Multi-Disable/Re-enable + Switch + Upgrade
// ============================================================================
bool RunRealLuaAndSwitchesCase(const fs::path& repo_root,
                               const std::string& run_id) {
  std::cout << "[CASE] plugins_switches_real_lua (" << ArchName() << ")\n";
  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;
  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "plugins_switches_real_lua"))
    return false;

  // Write deterministic Lua module:
  // - *hare_test_mod*T translator emits "LUA_TR_HIT" for input "zz"
  // - *hare_test_mod*F filter appends " [TAG]" to candidate comment
  // - *hare_test_mod*P processor is a no-op processor (kNoop = 2)
  WriteTextFile(
      env.shared_dir / L"lua" / L"hare_test_mod.lua",
      "local M = {}\n"
      "M.P = function(key, env) return 2 end\n"
      "M.T = function(input, seg, env)\n"
      "  if input == 'zz' then\n"
      "    yield(Candidate('test', seg.start, seg._end, 'LUA_TR_HIT', 'tr'))\n"
      "  end\n"
      "end\n"
      "M.F = function(input, env)\n"
      "  for cand in input:iter() do\n"
      "    local c = Candidate(cand.type, cand.start, cand._end, cand.text, "
      "(cand.comment or '') .. '[TAG]')\n"
      "    yield(c)\n"
      "  end\n"
      "end\n"
      "return M\n");

  WriteTextFile(
      env.shared_dir / L"default.yaml",
      "config_version: '0.40'\n"
      "schema_list:\n"
      "  - schema: lua_demo\n"
      "switcher:\n"
      "  save_options:\n"
      "    - simplification\n"
      "menu:\n"
      "  page_size: 5\n");

  const fs::path schema_src = env.shared_dir / L"lua_demo.schema.yaml";
  WriteTextFile(
      schema_src,
      "schema:\n"
      "  schema_id: lua_demo\n"
      "  name: LuaDemo\n"
      "switches:\n"
      "  - name: ascii_mode\n"
      "    reset: 0\n"
      "    states: [中文, 英文]\n"
      "  - name: simplification\n"
      "    states: [汉字, 漢字]\n"
      "  - options: [utf8, gbk, big5]\n"
      "    states: [UTF-8, GBK, Big5]\n"
      "speller:\n"
      "  alphabet: zyxwvutsrqponmlkjihgfedcba\n"
      "engine:\n"
      "  processors:\n"
      "    - ascii_composer\n"
      "    - lua_processor@*hare_test_mod*P\n"
      "    - lua_processor@*wanxiang.super_sequence*P\n"
      "    - speller\n"
      "  segmentors:\n"
      "    - abc_segmentor\n"
      "  translators:\n"
      "    - echo_translator\n"
      "    - lua_translator@*hare_test_mod*T\n"
      "  filters:\n"
      "    - lua_filter@classic_f\n"
      "    - lua_filter@*hare_test_mod*F\n"
      "    - lua_filter@*wanxiang.super_sequence*F\n"
      "    - name: lua_filter@*cond_mod\n"
      "      when: ascii_mode\n"
      "    - uniquifier\n");

  RimeTraits traits = env.MakeTraits();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  CHECK(rime.api->deploy_config_file("default.yaml", "config_version"));
  CHECK(rime.api->run_task("workspace_update"));
  rime.api->initialize(&traits);

  // 4A. Discovery checks
  auto snap0 =
      hare::ReadPluginSettings(rime.api, env.user_dir, env.shared_dir, "lua_demo");
  CHECK_MSG(snap0.ok, snap0.diagnostic);
  CHECK(snap0.lua_components.size() == 7u);  // 2P + 1T + 4F
  CHECK(snap0.switches.size() == 3u);

  // Check switch types, missing reset, runtime persistence hint
  CHECK(snap0.switches[0].kind == hare::SwitchKind::kBinary &&
        snap0.switches[0].has_reset && snap0.switches[0].reset == 0);
  CHECK(snap0.switches[1].kind == hare::SwitchKind::kBinary &&
        !snap0.switches[1].has_reset && snap0.switches[1].runtime_persisted);
  CHECK(snap0.switches[2].kind == hare::SwitchKind::kRadioOptions &&
        snap0.switches[2].options.size() == 3u && !snap0.switches[2].has_reset);

  // Check conditional entry is read-only & paired super_sequence is linked
  std::string id_mod_f, id_mod_t, id_seq_p, id_seq_f, id_cond;
  for (const auto& c : snap0.lua_components) {
    if (c.prescription == "lua_filter@*hare_test_mod*F")
      id_mod_f = c.item_id;
    else if (c.prescription == "lua_translator@*hare_test_mod*T")
      id_mod_t = c.item_id;
    else if (c.prescription == "lua_processor@*wanxiang.super_sequence*P") {
      id_seq_p = c.item_id;
      CHECK(c.has_paired_component);
      CHECK(c.module_name == "wanxiang.super_sequence" && c.subcomponent == "P");
    } else if (c.prescription == "lua_filter@*wanxiang.super_sequence*F") {
      id_seq_f = c.item_id;
      CHECK(c.has_paired_component);
    } else if (c.prescription == "lua_filter@*cond_mod") {
      id_cond = c.item_id;
      CHECK(c.is_conditional && !c.writable && c.condition_when == "ascii_mode");
    }
  }
  CHECK(!id_mod_f.empty() && !id_mod_t.empty() && !id_seq_p.empty() &&
        !id_seq_f.empty() && !id_cond.empty());

  const auto orig_filters = snap0.base_filters;
  const auto orig_translators = snap0.base_translators;

  // Helper to probe real librime-lua candidate behavior for typing "zz"
  auto probe_zz = [&](bool* out_has_tr_hit, bool* out_has_tag) -> bool {
    *out_has_tr_hit = false;
    *out_has_tag = false;
    RimeSessionId sid = rime.api->create_session();
    if (!sid)
      return false;
    rime.api->select_schema(sid, "lua_demo");
    rime.api->process_key(sid, 'z', 0);
    rime.api->process_key(sid, 'z', 0);
    RimeContext ctx = {};
    RIME_STRUCT_INIT(RimeContext, ctx);
    if (rime.api->get_context(sid, &ctx)) {
      for (int i = 0; i < ctx.menu.num_candidates; ++i) {
        const std::string t =
            ctx.menu.candidates[i].text ? ctx.menu.candidates[i].text : "";
        const std::string cm =
            ctx.menu.candidates[i].comment ? ctx.menu.candidates[i].comment : "";
        if (t == "LUA_TR_HIT")
          *out_has_tr_hit = true;
        if (cm.find("[TAG]") != std::string::npos)
          *out_has_tag = true;
      }
      rime.api->free_context(&ctx);
    }
    rime.api->destroy_session(sid);
    return true;
  };

  // Before disabling: real librime-lua translator & filter are BOTH active!
  bool has_tr = false, has_tag = false;
  CHECK(probe_zz(&has_tr, &has_tag));
  CHECK_MSG(has_tr && has_tag,
            "Deterministic Lua fixture must be active before disabling");

  // 4B. Disable TWO Lua components (filter + translator) AND edit binary + radio switches!
  hare::SettingsDeploymentHooks hooks;
  hooks.maintenance = MakeOfflineMaintenanceHooks(run_id, "lua_dis");
  {
    hare::PluginApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.schema_id = "lua_demo";
    req.expected_source_snapshot = snap0.source_snapshot;
    req.expected_source_sha256 = snap0.source_sha256;
    req.expected_dependency_fingerprint = snap0.combined_dependency_fingerprint;
    req.changes.lua_changes.push_back({id_mod_f, false});
    req.changes.lua_changes.push_back({id_mod_t, false});
    req.changes.switch_changes.push_back({snap0.switches[1].item_id, 1});
    req.changes.switch_changes.push_back({snap0.switches[2].item_id, 2});

    const auto res = hare::ExecutePluginApplyTransaction(req, rime.api, hooks);
    CHECK_MSG(res.Succeeded(), res.diagnostic);
    CHECK(res.refreshed_snapshot.ok);
    CHECK(res.refreshed_snapshot.disabled_entries.size() == 2u);
    CHECK(res.refreshed_snapshot.switches[1].has_reset &&
          res.refreshed_snapshot.switches[1].reset == 1);
    CHECK(res.refreshed_snapshot.switches[2].has_reset &&
          res.refreshed_snapshot.switches[2].reset == 2);
  }

  // Verify REAL runtime session behavior changed after disabling!
  rime.api->finalize();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  rime.api->initialize(&traits);
  CHECK(probe_zz(&has_tr, &has_tag));
  CHECK_MSG(!has_tr && !has_tag,
            "Disabled Lua translator and filter must NOT run in session");

  // 4C. Simulate restart: ReadPluginSettings reconstructs BOTH disabled rows!
  auto snap1 =
      hare::ReadPluginSettings(rime.api, env.user_dir, env.shared_dir, "lua_demo");
  CHECK(snap1.ok && !snap1.stale_managed_ownership);
  CHECK(snap1.disabled_entries.size() == 2u);
  CHECK(snap1.base_filters == orig_filters);
  CHECK(snap1.base_translators == orig_translators);

  // Invalid radio index rejected!
  {
    hare::PluginDraftChanges bad_sw;
    bad_sw.switch_changes.push_back({snap1.switches[2].item_id, 3});
    const auto plan_bad = hare::PlanPluginChanges(
        snap1, ReadTextFile(env.user_dir / L"lua_demo.custom.yaml"), bad_sw,
        rime.api);
    CHECK(!plan_bad.ok &&
          plan_bad.error_code == hare::ConfigTransactionCode::kValidationFailed);
  }

  // Re-enable ONE (translator) first, then re-enable filter + restore switch inherit!
  {
    hare::PluginApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.schema_id = "lua_demo";
    req.expected_source_snapshot = snap1.source_snapshot;
    req.expected_source_sha256 = snap1.source_sha256;
    req.expected_dependency_fingerprint = snap1.combined_dependency_fingerprint;
    req.changes.lua_changes.push_back({id_mod_t, true});
    const auto res = hare::ExecutePluginApplyTransaction(req, rime.api, hooks);
    CHECK_MSG(res.Succeeded(), res.diagnostic);
    CHECK(res.refreshed_snapshot.disabled_entries.size() == 1u);

    hare::PluginApplyRequest req2;
    req2.user_dir = env.user_dir;
    req2.shared_dir = env.shared_dir;
    req2.schema_id = "lua_demo";
    req2.expected_source_snapshot = res.refreshed_snapshot.source_snapshot;
    req2.expected_source_sha256 = res.refreshed_snapshot.source_sha256;
    req2.expected_dependency_fingerprint =
        res.refreshed_snapshot.combined_dependency_fingerprint;
    req2.changes.lua_changes.push_back({id_mod_f, true});
    req2.changes.switch_changes.push_back(
        {res.refreshed_snapshot.switches[2].item_id, std::nullopt});
    const auto res2 = hare::ExecutePluginApplyTransaction(req2, rime.api, hooks);
    CHECK_MSG(res2.Succeeded(), res2.diagnostic);
    CHECK(res2.refreshed_snapshot.disabled_entries.empty());
    CHECK(!res2.refreshed_snapshot.switches[2].has_reset);
    CHECK(res2.refreshed_snapshot.base_filters == orig_filters);
    CHECK(res2.refreshed_snapshot.base_translators == orig_translators);
    // `hare_stage9` metadata cleanly removed when no disabled items remain!
    const std::string final_custom =
        ReadTextFile(env.user_dir / L"lua_demo.custom.yaml");
    CHECK(final_custom.find("hare_stage9") == std::string::npos);
  }

  // Verify REAL runtime session behavior is RESTORED!
  rime.api->finalize();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  rime.api->initialize(&traits);
  CHECK(probe_zz(&has_tr, &has_tag));
  CHECK_MSG(has_tr && has_tag,
            "Re-enabled Lua translator and filter must run again in session");

  // 4D. Final usable translator guard!
  {
    auto cur = hare::ReadPluginSettings(rime.api, env.user_dir, env.shared_dir,
                                        "lua_demo");
    CHECK(cur.ok);
    // Simulate schema with only ONE translator (a Lua translator)
    cur.base_translators = {"lua_translator@*hare_test_mod*T"};
    for (auto& c : cur.lua_components) {
      if (c.item_id == id_mod_t)
        c.base_index = 0;
    }
    hare::PluginDraftChanges drop_last;
    drop_last.lua_changes.push_back({id_mod_t, false});
    const auto plan_last = hare::PlanPluginChanges(
        cur, ReadTextFile(env.user_dir / L"lua_demo.custom.yaml"), drop_last,
        rime.api);
    CHECK(!plan_last.ok &&
          plan_last.error_code == hare::ConfigTransactionCode::kValidationFailed);
  }

  // 4E. Schema source upgrade stale-ownership detection!
  {
    auto cur = hare::ReadPluginSettings(rime.api, env.user_dir, env.shared_dir,
                                        "lua_demo");
    CHECK(cur.ok);
    hare::PluginApplyRequest dis_req;
    dis_req.user_dir = env.user_dir;
    dis_req.shared_dir = env.shared_dir;
    dis_req.schema_id = "lua_demo";
    dis_req.expected_source_snapshot = cur.source_snapshot;
    dis_req.expected_source_sha256 = cur.source_sha256;
    dis_req.expected_dependency_fingerprint = cur.combined_dependency_fingerprint;
    dis_req.changes.lua_changes.push_back({id_mod_f, false});
    const auto dis_res =
        hare::ExecutePluginApplyTransaction(dis_req, rime.api, hooks);
    CHECK(dis_res.Succeeded());

    // Simulate schema source upgrade by modifying lua_demo.schema.yaml!
    const std::string upgraded = ReadTextFile(schema_src) + "\n# upgraded v2\n";
    WriteTextFile(schema_src, upgraded);

    auto stale = hare::ReadPluginSettings(rime.api, env.user_dir,
                                          env.shared_dir, "lua_demo");
    CHECK(stale.ok);
    CHECK(stale.stale_managed_ownership);
    hare::PluginDraftChanges retry;
    retry.lua_changes.push_back({id_mod_f, true});
    const auto stale_plan = hare::PlanPluginChanges(
        stale, ReadTextFile(env.user_dir / L"lua_demo.custom.yaml"), retry,
        rime.api);
    CHECK(!stale_plan.ok &&
          stale_plan.error_code == hare::ConfigTransactionCode::kConflict);
  }

  rime.api->finalize();
  std::cout << "[PASS] plugins_switches_real_lua\n";
  return true;
}

// ============================================================================
// Case 5: Mixed Stage 8 + Stage 9.1 (Both Orders) + Wanxiang 20+ + luna_pinyin
// ============================================================================
bool RunStage8MixedAndWanxiangCase(const fs::path& repo_root,
                                   const std::string& run_id) {
  std::cout << "[CASE] stage8_mixed_and_wanxiang (" << ArchName() << ")\n";
  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;
  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "stage8_mixed_and_wanxiang"))
    return false;

  // Copy real bundled default.yaml + luna_pinyin + dependencies into isolated shared_dir.
  const fs::path data_dir = repo_root / L"output" / L"data";
  std::error_code ec;
  for (const wchar_t* f : {L"default.yaml", L"luna_pinyin.schema.yaml",
                           L"luna_pinyin.dict.yaml", L"pinyin.yaml",
                           L"punctuation.yaml", L"symbols.yaml",
                           L"key_bindings.yaml", L"essay.txt"}) {
    if (fs::exists(data_dir / f, ec)) {
      fs::copy_file(data_dir / f, env.shared_dir / f,
                    fs::copy_options::overwrite_existing, ec);
    }
  }

  // Create Wanxiang-like 22-module schema (including super_symbols, super_tips,
  // super_sequence*P/*F, plus 18 representative modules).
  WriteTextFile(
      env.shared_dir / L"wanxiang_fx.schema.yaml",
      "schema:\n"
      "  schema_id: wanxiang_fx\n"
      "  name: 万象拼音\n"
      "switches:\n"
      "  - name: ascii_mode\n"
      "    reset: 0\n"
      "    states: [中文, 英文]\n"
      "  - name: full_shape\n"
      "    reset: 0\n"
      "    states: [半角, 全角]\n"
      "  - name: simplification\n"
      "    states: [简体, 繁体]\n"
      "  - options: [tone_off, tone_hint, tone_all]\n"
      "    states: [无声调, 辅助声调, 全声调]\n"
      "engine:\n"
      "  processors:\n"
      "    - ascii_composer\n"
      "    - lua_processor@*wanxiang.super_tips\n"
      "    - lua_processor@*wanxiang.super_sequence*P\n"
      "    - lua_processor@*wanxiang.super_english*P\n"
      "    - lua_processor@*wanxiang.key_binder_ext\n"
      "    - lua_processor@*wanxiang.quick_symbol_text\n"
      "    - lua_processor@*wanxiang.select_character\n"
      "    - speller\n"
      "  segmentors:\n"
      "    - abc_segmentor\n"
      "  translators:\n"
      "    - echo_translator\n"
      "    - lua_translator@*wanxiang.super_symbols\n"
      "    - lua_translator@*wanxiang.super_calculator\n"
      "    - lua_translator@*wanxiang.date_translator\n"
      "    - lua_translator@*wanxiang.unicode_input\n"
      "    - lua_translator@*wanxiang.number_translator\n"
      "  filters:\n"
      "    - lua_filter@*wanxiang.super_sequence*F\n"
      "    - lua_filter@*wanxiang.super_english*F\n"
      "    - lua_filter@*wanxiang.super_comment\n"
      "    - lua_filter@*wanxiang.charset_filter\n"
      "    - lua_filter@*wanxiang.emoji_filter\n"
      "    - lua_filter@*wanxiang.autocap_filter\n"
      "    - lua_filter@*wanxiang.long_word_filter\n"
      "    - lua_filter@*wanxiang.reduce_english_filter\n"
      "    - lua_filter@*wanxiang.corrector_filter\n"
      "    - lua_filter@*wanxiang.preedit_preview\n"
      "    - lua_filter@*wanxiang.single_char_first\n"
      "    - uniquifier\n");

  WriteTextFile(
      env.user_dir / L"default.custom.yaml",
      "patch:\n"
      "  schema_list:\n"
      "    - schema: wanxiang_fx\n"
      "    - schema: luna_pinyin\n");

  RimeTraits traits = env.MakeTraits();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  CHECK(rime.api->deploy_config_file("default.yaml", "config_version"));
  CHECK(rime.api->run_task("workspace_update"));

  // 5A. Wanxiang-like 22-module discovery + bundled luna_pinyin discovery!
  auto wx = hare::ReadPluginSettings(rime.api, env.user_dir, env.shared_dir,
                                     "wanxiang_fx");
  CHECK_MSG(wx.ok, wx.diagnostic);
  std::cout << "[INFO] Wanxiang fixture discovered Lua components="
            << wx.lua_components.size()
            << ", switches=" << wx.switches.size() << "\n";
  CHECK(wx.lua_components.size() == 22u);
  CHECK(wx.switches.size() == 4u);

  bool saw_super_symbols = false, saw_super_tips = false;
  std::string id_emoji_filter;
  for (const auto& c : wx.lua_components) {
    if (c.prescription == "lua_translator@*wanxiang.super_symbols" &&
        c.pipeline == hare::LuaPipelineKind::kTranslator) {
      saw_super_symbols = true;
    }
    if (c.prescription == "lua_processor@*wanxiang.super_tips" &&
        c.pipeline == hare::LuaPipelineKind::kProcessor) {
      saw_super_tips = true;
    }
    if (c.prescription == "lua_filter@*wanxiang.emoji_filter") {
      id_emoji_filter = c.item_id;
    }
  }
  CHECK(saw_super_symbols && saw_super_tips && !id_emoji_filter.empty());

  // Bundled luna_pinyin discovery
  auto luna = hare::ReadPluginSettings(rime.api, env.user_dir, env.shared_dir,
                                       "luna_pinyin");
  CHECK_MSG(luna.ok, luna.diagnostic);
  std::cout << "[INFO] Bundled luna_pinyin discovered Lua components="
            << luna.lua_components.size()
            << ", switches=" << luna.switches.size() << "\n";
  CHECK(luna.switches.size() >= 2u);

  // 5B. Mixed Stage 8 + Stage 9.1 Order A:
  // Enable Stage 8 -> verify NO duplication in Stage 9.1 -> disable Stage 9.1
  // Lua + edit switch -> disable Stage 8 -> re-enable Stage 9.1!
  hare::SymbolDeployHooks s8_hooks;
  s8_hooks.maintenance = MakeOfflineMaintenanceHooks(run_id, "s8_mix");
  hare::SettingsDeploymentHooks s9_hooks;
  s9_hooks.maintenance = MakeOfflineMaintenanceHooks(run_id, "s9_mix");

  {
    auto sym0 = hare::ReadSymbolSettings(
        rime.api, {env.user_dir, env.shared_dir, "wanxiang_fx"});
    CHECK(sym0.ok && !sym0.enabled);

    hare::SymbolApplyRequest s8_on;
    s8_on.user_dir = env.user_dir;
    s8_on.shared_dir = env.shared_dir;
    s8_on.schema_id = "wanxiang_fx";
    s8_on.enable = true;
    s8_on.expand_key = "F8";
    s8_on.expected_source_snapshot = sym0.source_snapshot;
    s8_on.expected_pipeline_fingerprint = sym0.pipeline_fingerprint;
    const auto r_s8_on =
        hare::ExecuteSymbolDeployTransaction(s8_on, rime.api, s8_hooks);
    CHECK_MSG(r_s8_on.status == hare::SymbolDeployStatus::kSavedPendingReload,
              r_s8_on.diagnostic);

    // Stage 9.1 reads schema: MUST NOT duplicate hare.symbols in generic lists!
    auto wx_after_s8 = hare::ReadPluginSettings(rime.api, env.user_dir,
                                                env.shared_dir, "wanxiang_fx");
    CHECK(wx_after_s8.ok);
    CHECK(wx_after_s8.has_stage8_processor && wx_after_s8.has_stage8_filter &&
          wx_after_s8.has_stage8_switch);
    CHECK(wx_after_s8.lua_components.size() == 22u);
    CHECK(wx_after_s8.switches.size() == 4u);
    for (const auto& c : wx_after_s8.lua_components) {
      CHECK(c.prescription.find("hare.symbols") == std::string::npos);
    }
    for (const auto& sw : wx_after_s8.switches) {
      CHECK(sw.name != "hare_symbols");
    }

    // Now disable emoji_filter + set simplification=1 via Stage 9.1!
    hare::PluginApplyRequest s9_dis;
    s9_dis.user_dir = env.user_dir;
    s9_dis.shared_dir = env.shared_dir;
    s9_dis.schema_id = "wanxiang_fx";
    s9_dis.expected_source_snapshot = wx_after_s8.source_snapshot;
    s9_dis.expected_source_sha256 = wx_after_s8.source_sha256;
    s9_dis.expected_dependency_fingerprint =
        wx_after_s8.combined_dependency_fingerprint;
    s9_dis.changes.lua_changes.push_back({id_emoji_filter, false});
    s9_dis.changes.switch_changes.push_back({wx_after_s8.switches[2].item_id, 1});
    const auto r_s9_dis =
        hare::ExecutePluginApplyTransaction(s9_dis, rime.api, s9_hooks);
    CHECK_MSG(r_s9_dis.Succeeded(), r_s9_dis.diagnostic);

    // Verify Stage 8 is STILL intact and enabled!
    auto sym_mid = hare::ReadSymbolSettings(
        rime.api, {env.user_dir, env.shared_dir, "wanxiang_fx"});
    CHECK_MSG(sym_mid.ok && sym_mid.enabled &&
                  sym_mid.ownership == hare::SymbolOwnershipStatus::kManaged,
              sym_mid.diagnostic);

    // Disable Stage 8 FIRST while Stage 9.1 edit stays active!
    hare::SymbolApplyRequest s8_off;
    s8_off.user_dir = env.user_dir;
    s8_off.shared_dir = env.shared_dir;
    s8_off.schema_id = "wanxiang_fx";
    s8_off.enable = false;
    s8_off.expand_key = "F8";
    s8_off.expected_source_snapshot = sym_mid.source_snapshot;
    s8_off.expected_pipeline_fingerprint = sym_mid.pipeline_fingerprint;
    const auto r_s8_off =
        hare::ExecuteSymbolDeployTransaction(s8_off, rime.api, s8_hooks);
    CHECK_MSG(r_s8_off.status == hare::SymbolDeployStatus::kSavedPendingReload,
              r_s8_off.diagnostic);

    // Stage 9.1's disabled emoji_filter & switch reset STILL intact!
    auto wx_mid = hare::ReadPluginSettings(rime.api, env.user_dir,
                                           env.shared_dir, "wanxiang_fx");
    CHECK(wx_mid.ok && wx_mid.disabled_entries.size() == 1u &&
          !wx_mid.has_stage8_processor && !wx_mid.has_stage8_filter);

    // Re-enable emoji_filter via Stage 9.1!
    hare::PluginApplyRequest s9_en;
    s9_en.user_dir = env.user_dir;
    s9_en.shared_dir = env.shared_dir;
    s9_en.schema_id = "wanxiang_fx";
    s9_en.expected_source_snapshot = wx_mid.source_snapshot;
    s9_en.expected_source_sha256 = wx_mid.source_sha256;
    s9_en.expected_dependency_fingerprint =
        wx_mid.combined_dependency_fingerprint;
    s9_en.changes.lua_changes.push_back({id_emoji_filter, true});
    const auto r_s9_en =
        hare::ExecutePluginApplyTransaction(s9_en, rime.api, s9_hooks);
    CHECK_MSG(r_s9_en.Succeeded(), r_s9_en.diagnostic);
    CHECK(r_s9_en.refreshed_snapshot.disabled_entries.empty());
  }

  // 5C. Mixed Stage 8 + Stage 9.1 Order B (reverse):
  // Disable Stage 9.1 FIRST -> enable Stage 8 -> re-enable Stage 9.1 FIRST -> disable Stage 8!
  {
    auto wx0 = hare::ReadPluginSettings(rime.api, env.user_dir, env.shared_dir,
                                        "wanxiang_fx");
    CHECK(wx0.ok);
    hare::PluginApplyRequest s9_dis;
    s9_dis.user_dir = env.user_dir;
    s9_dis.shared_dir = env.shared_dir;
    s9_dis.schema_id = "wanxiang_fx";
    s9_dis.expected_source_snapshot = wx0.source_snapshot;
    s9_dis.expected_source_sha256 = wx0.source_sha256;
    s9_dis.expected_dependency_fingerprint = wx0.combined_dependency_fingerprint;
    s9_dis.changes.lua_changes.push_back({id_emoji_filter, false});
    CHECK(hare::ExecutePluginApplyTransaction(s9_dis, rime.api, s9_hooks)
              .Succeeded());

    auto sym0 = hare::ReadSymbolSettings(
        rime.api, {env.user_dir, env.shared_dir, "wanxiang_fx"});
    CHECK_MSG(sym0.ok && !sym0.enabled &&
                  sym0.ownership == hare::SymbolOwnershipStatus::kAbsent,
              sym0.diagnostic);
    hare::SymbolApplyRequest s8_on;
    s8_on.user_dir = env.user_dir;
    s8_on.shared_dir = env.shared_dir;
    s8_on.schema_id = "wanxiang_fx";
    s8_on.enable = true;
    s8_on.expand_key = "F7";
    s8_on.expected_source_snapshot = sym0.source_snapshot;
    s8_on.expected_pipeline_fingerprint = sym0.pipeline_fingerprint;
    CHECK(hare::ExecuteSymbolDeployTransaction(s8_on, rime.api, s8_hooks)
              .status == hare::SymbolDeployStatus::kSavedPendingReload);

    // Re-enable Stage 9.1 FIRST!
    auto wx1 = hare::ReadPluginSettings(rime.api, env.user_dir, env.shared_dir,
                                        "wanxiang_fx");
    CHECK(wx1.ok && wx1.disabled_entries.size() == 1u && wx1.has_stage8_filter);
    hare::PluginApplyRequest s9_en;
    s9_en.user_dir = env.user_dir;
    s9_en.shared_dir = env.shared_dir;
    s9_en.schema_id = "wanxiang_fx";
    s9_en.expected_source_snapshot = wx1.source_snapshot;
    s9_en.expected_source_sha256 = wx1.source_sha256;
    s9_en.expected_dependency_fingerprint = wx1.combined_dependency_fingerprint;
    s9_en.changes.lua_changes.push_back({id_emoji_filter, true});
    CHECK(hare::ExecutePluginApplyTransaction(s9_en, rime.api, s9_hooks)
              .Succeeded());

    // Stage 8 STILL intact with F7 -> now disable Stage 8 cleanly!
    auto sym1 = hare::ReadSymbolSettings(
        rime.api, {env.user_dir, env.shared_dir, "wanxiang_fx"});
    CHECK(sym1.ok && sym1.enabled && sym1.expand_key == "F7");
    hare::SymbolApplyRequest s8_off;
    s8_off.user_dir = env.user_dir;
    s8_off.shared_dir = env.shared_dir;
    s8_off.schema_id = "wanxiang_fx";
    s8_off.enable = false;
    s8_off.expand_key = "F7";
    s8_off.expected_source_snapshot = sym1.source_snapshot;
    s8_off.expected_pipeline_fingerprint = sym1.pipeline_fingerprint;
    CHECK(hare::ExecuteSymbolDeployTransaction(s8_off, rime.api, s8_hooks)
              .status == hare::SymbolDeployStatus::kSavedPendingReload);
  }

  // 5D. End-to-end PluginPanelController bridge pagination & apply test!
  {
    std::vector<std::wstring> sent;
    hare::PluginPanelHostCallbacks cb;
    cb.resolve_target_dir = [&]() {
      hare::UserDirectoryResolution u;
      u.path = env.user_dir;
      return u;
    };
    cb.resolve_live_target_dir = cb.resolve_target_dir;
    cb.shared_dir = env.shared_dir;
    cb.post_message = [&](const std::wstring& m) { sent.push_back(m); };
    cb.read_schema_catalog = [&]() {
      return hare::ReadSchemaCatalog(rime.api, env.user_dir, env.shared_dir);
    };
    cb.read_plugins = [&](const std::string& sid) {
      return hare::ReadPluginSettings(rime.api, env.user_dir, env.shared_dir,
                                      sid);
    };
    cb.apply_plugins = [&](const hare::PluginApplyRequest& req) {
      return hare::ExecutePluginApplyTransaction(req, rime.api, s9_hooks);
    };
    cb.synchronous_workers_for_test = true;

    hare::PluginPanelController ctrl(std::move(cb));
    const std::wstring us(1, L'\x1f');
    CHECK(ctrl.HandleMessage(L"config.schemas" + us + L"request=1" + us +
                             L"page=1"));
    CHECK(!sent.empty());

    sent.clear();
    CHECK(ctrl.HandleMessage(L"plugins.read" + us + L"request=2" + us +
                             L"schema=wanxiang_fx"));
    const std::string rev = ctrl.LatestRevisionForSchema("wanxiang_fx");
    CHECK(hare::IsValidOpaqueSessionToken(rev));

    // Paginated Lua list: 22 items / 6 per page = 4 pages!
    sent.clear();
    CHECK(ctrl.HandleMessage(L"plugins.list" + us + L"request=3" + us +
                             L"schema=wanxiang_fx" + us + L"kind=all" + us +
                             L"page=4"));
    CHECK(!sent.empty());
    std::wstring verb;
    hare::SkinFields out_f;
    CHECK(hare::ParseSkinMessageStrict(sent.back(), &verb, &out_f));
    CHECK(verb == L"plugins.list");
    CHECK(out_f[L"totalItems"] == L"22");
    CHECK(out_f[L"totalPages"] == L"4");
    CHECK(out_f[L"count"] == L"4");

    // Begin -> Set -> Apply through the bridge!
    sent.clear();
    const std::wstring rev_w = hare::ConfigurationCoordinator::AsciiToWide(rev);
    CHECK(ctrl.HandleMessage(L"plugins.begin" + us + L"request=4" + us +
                             L"schema=wanxiang_fx" + us + L"revision=" + rev_w));
    const std::string draft = ctrl.ActiveDraftToken();
    CHECK(hare::IsValidOpaqueSessionToken(draft));
    const std::wstring draft_w =
        hare::ConfigurationCoordinator::AsciiToWide(draft);
    const std::wstring item_w =
        hare::ConfigurationCoordinator::AsciiToWide(id_emoji_filter);

    sent.clear();
    CHECK(ctrl.HandleMessage(L"plugins.set" + us + L"request=5" + us +
                             L"draft=" + draft_w + us + L"item=" + item_w + us +
                             L"value=0"));
    CHECK(ctrl.HasDirtyDraft());

    sent.clear();
    CHECK(ctrl.HandleMessage(L"plugins.apply" + us + L"request=6" + us +
                             L"draft=" + draft_w + us + L"revision=" + rev_w +
                             us + L"confirm=1"));
    CHECK(!sent.empty());
    CHECK(hare::ParseSkinMessageStrict(sent.back(), &verb, &out_f));
    CHECK(verb == L"config.result" && out_f[L"ok"] == L"1");
    CHECK(!ctrl.HasDirtyDraft());
  }

  rime.api->finalize();
  std::cout << "[PASS] stage8_mixed_and_wanxiang\n";
  return true;
}

// ============================================================================
// Case 6 (Phase 9.2): Real-librime Switcher Schemas, Hotkeys, PageSize & Redeploy
// ============================================================================
bool RunSwitcherSchemasAndRedeployCase(const fs::path& repo_root,
                                       const std::string& run_id) {
  std::cout << "[CASE] switcher_schemas_and_redeploy (" << ArchName() << ")\n";
  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;
  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "switcher_schemas_and_redeploy"))
    return false;

  WriteTextFile(
      env.shared_dir / L"default.yaml",
      "config_version: \"1.0\"\n"
      "schema_list:\n"
      "  - schema: alpha_sch\n"
      "switcher:\n"
      "  hotkeys:\n"
      "    - Control+grave\n"
      "    - Control+Shift+grave\n"
      "    - F4\n"
      "menu:\n"
      "  page_size: 5\n");

  WriteTextFile(
      env.shared_dir / L"weasel.yaml",
      "config_version: \"1.0\"\n"
      "style:\n"
      "  color_scheme: aqua\n");

  // Full metadata + schema-specific menu/page_size override = 9
  WriteTextFile(
      env.shared_dir / L"alpha_sch.schema.yaml",
      "schema:\n"
      "  schema_id: alpha_sch\n"
      "  name: Alpha Pinyin\n"
      "  version: \"2.1\"\n"
      "  author:\n"
      "    - Alice\n"
      "  description: |\n"
      "    Primary test schema with custom page size.\n"
      "menu:\n"
      "  page_size: 9\n"
      "switches:\n"
      "  - name: ascii_mode\n"
      "    reset: 0\n"
      "    states: [ZH, EN]\n"
      "engine:\n"
      "  processors:\n"
      "    - ascii_composer\n"
      "    - speller\n"
      "  segmentors:\n"
      "    - abc_segmentor\n"
      "  translators:\n"
      "    - echo_translator\n"
      "  filters:\n"
      "    - uniquifier\n");

  // Minimal metadata (no version, no author, no description -> null-safe test)
  WriteTextFile(
      env.shared_dir / L"beta_sch.schema.yaml",
      "schema:\n"
      "  schema_id: beta_sch\n"
      "  name: Beta Minimal\n"
      "engine:\n"
      "  processors:\n"
      "    - speller\n"
      "  segmentors:\n"
      "    - abc_segmentor\n"
      "  translators:\n"
      "    - echo_translator\n");

  // Available but not initially selected
  WriteTextFile(
      env.shared_dir / L"gamma_sch.schema.yaml",
      "schema:\n"
      "  schema_id: gamma_sch\n"
      "  name: Gamma Extra\n"
      "  version: \"1.0\"\n"
      "  description: Extra schema for append test.\n"
      "engine:\n"
      "  processors:\n"
      "    - speller\n"
      "  segmentors:\n"
      "    - abc_segmentor\n"
      "  translators:\n"
      "    - echo_translator\n");

  // default.custom.yaml with UTF-8 BOM + CRLF + comment + missing-but-selected entry
  const std::string initial_custom =
      "\xEF\xBB\xBF# preserve-me\r\n"
      "patch:\r\n"
      "  schema_list:\r\n"
      "    - schema: alpha_sch\r\n"
      "    - schema: ghost_missing\r\n"
      "    - schema: beta_sch\r\n";
  WriteTextFile(env.user_dir / L"default.custom.yaml", initial_custom);

  RimeTraits traits = env.MakeTraits();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  rime.api->initialize(&traits);
  CHECK(rime.api->deploy_config_file("default.yaml", "config_version"));
  CHECK(rime.api->deploy_config_file("weasel.yaml", "config_version"));
  // ghost_missing is intentionally missing so workspace_update returns False;
  // deploy the 3 present schemas so build/*.schema.yaml exist for readback.
  for (const wchar_t* sf :
       {L"alpha_sch.schema.yaml", L"beta_sch.schema.yaml",
        L"gamma_sch.schema.yaml"}) {
    const std::string p = WideToUtf8((env.shared_dir / sf).wstring());
    CHECK(rime.api->deploy_schema(p.c_str()));
  }

  RimeModule* levers_mod = rime.api->find_module("levers");
  CHECK(levers_mod && levers_mod->get_api);
  auto* levers = reinterpret_cast<RimeLeversApi*>(levers_mod->get_api());
  CHECK(levers != nullptr);

  // 6A. Discovery, null-metadata safety, deterministic ordering, missing-selected preservation,
  // and schema-specific menu/page_size override detection.
  auto snap0 =
      hare::ReadSwitcherSettings(rime.api, levers, env.user_dir, env.shared_dir);
  CHECK_MSG(snap0.ok, snap0.diagnostic);
  CHECK(snap0.enabled_schema_ids ==
        (std::vector<std::string>{"alpha_sch", "ghost_missing", "beta_sch"}));
  CHECK(snap0.global_page_size == 5);
  CHECK(snap0.hotkeys.size() == 3u);
  CHECK(snap0.schemas.size() == 4u);
  CHECK(snap0.schemas[0].schema_id == "alpha_sch" &&
        snap0.schemas[0].source_available && snap0.schemas[0].selected &&
        snap0.schemas[0].configured_order == 0 &&
        snap0.schemas[0].effective_page_size.has_value() &&
        *snap0.schemas[0].effective_page_size == 9);
  CHECK(snap0.schemas[1].schema_id == "ghost_missing" &&
        !snap0.schemas[1].source_available && snap0.schemas[1].selected &&
        snap0.schemas[1].configured_order == 1);
  CHECK(snap0.schemas[2].schema_id == "beta_sch" &&
        snap0.schemas[2].source_available && snap0.schemas[2].selected &&
        snap0.schemas[2].version.empty() && snap0.schemas[2].author.empty() &&
        snap0.schemas[2].description.empty());
  CHECK(snap0.schemas[3].schema_id == "gamma_sch" &&
        snap0.schemas[3].source_available && !snap0.schemas[3].selected &&
        snap0.schemas[3].configured_order == -1);

  // 6B. Negative validation tests: empty list, duplicates, unknown ID, invalid page size,
  // invalid hotkeys, and Stage 8 expand_key conflict!
  {
    hare::SwitcherDraftChanges empty_ch;
    empty_ch.update_schema_list = true;
    auto p = hare::PlanSwitcherChanges(snap0, initial_custom, empty_ch,
                                       rime.api, levers);
    CHECK(!p.ok && p.error_code == hare::ConfigTransactionCode::kValidationFailed);

    hare::SwitcherDraftChanges dup_ch;
    dup_ch.update_schema_list = true;
    dup_ch.enabled_schema_ids = {"alpha_sch", "alpha_sch"};
    p = hare::PlanSwitcherChanges(snap0, initial_custom, dup_ch, rime.api,
                                  levers);
    CHECK(!p.ok && p.error_code == hare::ConfigTransactionCode::kValidationFailed);

    hare::SwitcherDraftChanges unk_ch;
    unk_ch.update_schema_list = true;
    unk_ch.enabled_schema_ids = {"alpha_sch", "never_existed_id"};
    p = hare::PlanSwitcherChanges(snap0, initial_custom, unk_ch, rime.api,
                                  levers);
    CHECK(!p.ok && p.error_code == hare::ConfigTransactionCode::kValidationFailed);

    hare::SwitcherDraftChanges bad_ps0;
    bad_ps0.update_page_size = true;
    bad_ps0.page_size = 0;
    p = hare::PlanSwitcherChanges(snap0, initial_custom, bad_ps0, rime.api,
                                  levers);
    CHECK(!p.ok && p.error_code == hare::ConfigTransactionCode::kValidationFailed);

    hare::SwitcherDraftChanges bad_ps11;
    bad_ps11.update_page_size = true;
    bad_ps11.page_size = 11;
    p = hare::PlanSwitcherChanges(snap0, initial_custom, bad_ps11, rime.api,
                                  levers);
    CHECK(!p.ok && p.error_code == hare::ConfigTransactionCode::kValidationFailed);

    hare::SwitcherDraftChanges bad_hk;
    bad_hk.update_hotkeys = true;
    bad_hk.hotkeys = {"NotAValidKey"};
    p = hare::PlanSwitcherChanges(snap0, initial_custom, bad_hk, rime.api,
                                  levers);
    CHECK(!p.ok && p.error_code == hare::ConfigTransactionCode::kValidationFailed);
  }

  // 6C. Apply transaction #1: append gamma_sch, reorder while preserving ghost_missing,
  // update hotkeys (Control+grave, Control+Shift+grave, F4, Alt+space), set page_size=6.
  hare::SettingsDeploymentHooks hooks;
  hooks.maintenance = MakeOfflineMaintenanceHooks(run_id, "p92_sw1");
  {
    auto cur = hare::ReadSwitcherSettings(rime.api, levers, env.user_dir,
                                          env.shared_dir);
    CHECK(cur.ok);
    hare::SwitcherApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.expected_default_snapshot = cur.default_custom_snapshot;
    req.expected_default_sha256 = cur.default_custom_sha256;
    req.expected_dependency_fingerprint = cur.dependency_fingerprint;
    req.changes.update_schema_list = true;
    req.changes.enabled_schema_ids = {"beta_sch", "alpha_sch", "ghost_missing",
                                      "gamma_sch"};
    req.changes.update_hotkeys = true;
    req.changes.hotkeys = {"Control+grave", "Control+Shift+grave", "F4",
                           "Alt+space"};
    req.changes.update_page_size = true;
    req.changes.page_size = 6;

    const auto res =
        hare::ExecuteSwitcherApplyTransaction(req, rime.api, levers, hooks);
    CHECK_MSG(res.Succeeded(), res.diagnostic);
    CHECK(res.refreshed_snapshot.ok);
    CHECK(res.refreshed_snapshot.enabled_schema_ids ==
          req.changes.enabled_schema_ids);
    CHECK(res.refreshed_snapshot.hotkeys == req.changes.hotkeys);
    CHECK(res.refreshed_snapshot.global_page_size == 6);

    // Verify source preservation: BOM + CRLF + comment intact!
    const std::string saved = ReadTextFile(env.user_dir / L"default.custom.yaml");
    CHECK(saved.size() >= 3u && saved.substr(0, 3) == "\xEF\xBB\xBF");
    CHECK(saved.find("# preserve-me\r\n") != std::string::npos);

    // Verify deployed schema_list order & active schema in real librime!
    rime.api->finalize();
    rime.api->setup(&traits);
    rime.api->deployer_initialize(&traits);
    rime.api->initialize(&traits);
    RimeSessionId sid = rime.api->create_session();
    CHECK(sid != 0);
    char active_buf[128] = {};
    CHECK(rime.api->get_current_schema(sid, active_buf, sizeof(active_buf)));
    CHECK_MSG(std::string(active_buf) == "beta_sch",
              std::string("Expected first schema beta_sch, got ") + active_buf);
    rime.api->destroy_session(sid);
  }

  // 6D. Explicitly remove ghost_missing + verify boundary page sizes 1 and 10!
  for (int target_ps : {1, 10}) {
    auto cur = hare::ReadSwitcherSettings(rime.api, levers, env.user_dir,
                                          env.shared_dir);
    CHECK(cur.ok);
    hare::SwitcherApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.expected_default_snapshot = cur.default_custom_snapshot;
    req.expected_default_sha256 = cur.default_custom_sha256;
    req.expected_dependency_fingerprint = cur.dependency_fingerprint;
    if (target_ps == 1) {
      req.changes.update_schema_list = true;
      req.changes.enabled_schema_ids = {"alpha_sch", "beta_sch", "gamma_sch"};
    }
    req.changes.update_page_size = true;
    req.changes.page_size = target_ps;
    const auto res =
        hare::ExecuteSwitcherApplyTransaction(req, rime.api, levers, hooks);
    CHECK_MSG(res.Succeeded(), res.diagnostic);
    CHECK(res.refreshed_snapshot.global_page_size == target_ps);
    if (target_ps == 1) {
      CHECK(res.refreshed_snapshot.enabled_schema_ids ==
            (std::vector<std::string>{"alpha_sch", "beta_sch", "gamma_sch"}));
    }
  }

  // 6D2. Enable Stage 8 hare.symbols on alpha_sch with expand_key=F8 and verify
  // hotkey conflict detection against Stage 8 expansion keys!
  {
    hare::SymbolDeployHooks s8_hooks;
    s8_hooks.maintenance = MakeOfflineMaintenanceHooks(run_id, "p92_s8");
    auto sym0 = hare::ReadSymbolSettings(
        rime.api, {env.user_dir, env.shared_dir, "alpha_sch"});
    CHECK(sym0.ok);
    hare::SymbolApplyRequest s8_on;
    s8_on.user_dir = env.user_dir;
    s8_on.shared_dir = env.shared_dir;
    s8_on.schema_id = "alpha_sch";
    s8_on.enable = true;
    s8_on.expand_key = "F8";
    s8_on.expected_source_snapshot = sym0.source_snapshot;
    s8_on.expected_pipeline_fingerprint = sym0.pipeline_fingerprint;
    const auto s8_res =
        hare::ExecuteSymbolDeployTransaction(s8_on, rime.api, s8_hooks);
    CHECK_MSG(s8_res.status == hare::SymbolDeployStatus::kSavedPendingReload,
              s8_res.diagnostic);

    auto snap_s8 = hare::ReadSwitcherSettings(rime.api, levers, env.user_dir,
                                              env.shared_dir);
    CHECK(snap_s8.ok);
    CHECK(snap_s8.stage8_expand_keys.count("F8") == 1u);

    hare::SwitcherDraftChanges conflict_hk;
    conflict_hk.update_hotkeys = true;
    conflict_hk.hotkeys = {"Control+grave", "F8"};
    const std::string cur_custom =
        ReadTextFile(env.user_dir / L"default.custom.yaml");
    auto p_conf = hare::PlanSwitcherChanges(snap_s8, cur_custom, conflict_hk,
                                            rime.api, levers);
    CHECK(!p_conf.ok &&
          p_conf.error_code == hare::ConfigTransactionCode::kValidationFailed);
    CHECK(p_conf.diagnostic.find("F8") != std::string::npos);
  }

  // 6E. Explicit checked workspace redeployment performs ZERO Stage 9 source writes!
  {
    auto snapshot_sources = [&]() {
      std::map<std::wstring, std::string> m;
      for (const auto& [rel, sha] : SnapshotDirSha256(env.user_dir)) {
        if (rel.rfind(L"build\\", 0) == 0 || rel == L"build")
          continue;
        // librime's own workspace_update updates runtime metadata in user.yaml
        // (var/last_build_time) and installation.yaml; verify ZERO *.custom.yaml
        // / *.schema.yaml / .hare-settings writes occurred!
        if (rel == L"user.yaml" || rel == L"installation.yaml")
          continue;
        m[rel] = sha;
      }
      return m;
    };
    const auto before_src = snapshot_sources();
    hare::SettingsDeploymentHooks run_ok_hooks;
    run_ok_hooks.maintenance =
        MakeRunningMaintenanceHooks(run_id, "p92_redep_ok", true);
    const auto dep_ok = hare::ExecuteWorkspaceRedeploy(
        env.user_dir, env.shared_dir, rime.api, run_ok_hooks);
    CHECK_MSG(dep_ok.code == hare::ConfigTransactionCode::kOk,
              dep_ok.diagnostic);
    CHECK(dep_ok.enabled_schema_count == 3u);
    const auto after_src = snapshot_sources();
    CHECK_MSG(before_src == after_src,
              "Explicit workspace redeploy must NOT create or modify any source YAML");

    // EndMaintenance failure -> kReloadFailed!
    hare::SettingsDeploymentHooks run_fail_hooks;
    run_fail_hooks.maintenance =
        MakeRunningMaintenanceHooks(run_id, "p92_redep_fail", false);
    const auto dep_rf = hare::ExecuteWorkspaceRedeploy(
        env.user_dir, env.shared_dir, rime.api, run_fail_hooks);
    CHECK(dep_rf.code == hare::ConfigTransactionCode::kReloadFailed);
  }

  // 6F. End-to-end SchemasPanelController bridge test!
  {
    std::vector<std::wstring> sent;
    bool committed_cb = false;
    bool redeployed_cb = false;
    hare::SchemasPanelHostCallbacks cb;
    cb.resolve_target_dir = [&]() {
      hare::UserDirectoryResolution u;
      u.path = env.user_dir;
      return u;
    };
    cb.resolve_live_target_dir = cb.resolve_target_dir;
    cb.shared_dir = env.shared_dir;
    cb.post_message = [&](const std::wstring& m) { sent.push_back(m); };
    cb.read_switcher = [&]() {
      return hare::ReadSwitcherSettings(rime.api, levers, env.user_dir,
                                        env.shared_dir);
    };
    cb.apply_switcher = [&](const hare::SwitcherApplyRequest& req) {
      return hare::ExecuteSwitcherApplyTransaction(req, rime.api, levers, hooks);
    };
    cb.redeploy_workspace = [&]() {
      return hare::ExecuteWorkspaceRedeploy(env.user_dir, env.shared_dir,
                                            rime.api, hooks);
    };
    cb.on_switcher_committed = [&]() { committed_cb = true; };
    cb.on_workspace_redeployed = [&]() { redeployed_cb = true; };
    cb.synchronous_workers_for_test = true;

    hare::SchemasPanelController ctrl(std::move(cb));
    const std::wstring us(1, L'\x1f');

    CHECK(ctrl.HandleMessage(L"schemas.list" + us + L"request=1" + us +
                             L"page=1" + us + L"refresh=1"));
    const std::string rev = ctrl.LatestRevision();
    CHECK(hare::IsValidOpaqueSessionToken(rev));
    const std::wstring rev_w = hare::ConfigurationCoordinator::AsciiToWide(rev);

    // Detail request for alpha_sch
    sent.clear();
    CHECK(ctrl.HandleMessage(L"schemas.detail" + us + L"request=2" + us +
                             L"revision=" + rev_w + us + L"item=alpha_sch"));
    std::wstring verb;
    hare::SkinFields out_f;
    CHECK(!sent.empty() &&
          hare::ParseSkinMessageStrict(sent.back(), &verb, &out_f));
    CHECK(verb == L"schemas.detail" && out_f[L"ok"] == L"1" &&
          out_f[L"effectivePageSize"] == L"9");

    // Begin -> Move -> Options (reject Stage 8 F8, accept pageSize=7) -> Apply
    sent.clear();
    CHECK(ctrl.HandleMessage(L"schemas.begin" + us + L"request=3" + us +
                             L"revision=" + rev_w));
    const std::string draft = ctrl.ActiveDraftToken();
    CHECK(hare::IsValidOpaqueSessionToken(draft));
    const std::wstring draft_w =
        hare::ConfigurationCoordinator::AsciiToWide(draft);

    sent.clear();
    CHECK(ctrl.HandleMessage(L"schemas.move" + us + L"request=4" + us +
                             L"draft=" + draft_w + us + L"item=gamma_sch" + us +
                             L"position=0"));
    CHECK(ctrl.HasDirtyDraft());

    // Reject Stage 8 F8 conflict via bridge
    sent.clear();
    CHECK(ctrl.HandleMessage(L"schemas.options" + us + L"request=5" + us +
                             L"draft=" + draft_w + us + L"hotkeyCount=1" + us +
                             L"hotkey0=F8"));
    CHECK(!sent.empty() &&
          hare::ParseSkinMessageStrict(sent.back(), &verb, &out_f));
    CHECK(verb == L"config.updated" && out_f[L"ok"] == L"0" &&
          out_f[L"code"] == L"key_conflict");

    // Set valid pageSize=7 and apply
    sent.clear();
    CHECK(ctrl.HandleMessage(L"schemas.options" + us + L"request=6" + us +
                             L"draft=" + draft_w + us + L"pageSize=7"));
    CHECK(ctrl.HandleMessage(L"schemas.apply" + us + L"request=7" + us +
                             L"draft=" + draft_w + us + L"revision=" + rev_w +
                             us + L"confirm=1"));
    CHECK_MSG(committed_cb && !ctrl.HasDirtyDraft(),
              sent.empty() ? "empty" : WideToUtf8(sent.back()));

    // Explicit redeploy via bridge
    sent.clear();
    CHECK(ctrl.HandleMessage(L"schemas.deploy" + us + L"request=8" + us +
                             L"confirm=1"));
    CHECK(redeployed_cb);

    // Begin + TryDiscardDraft
    const std::wstring rev2_w =
        hare::ConfigurationCoordinator::AsciiToWide(ctrl.LatestRevision());
    CHECK(ctrl.HandleMessage(L"schemas.begin" + us + L"request=9" + us +
                             L"revision=" + rev2_w));
    const std::string d2 = ctrl.ActiveDraftToken();
    CHECK(!d2.empty());
    CHECK(ctrl.TryDiscardDraft(10, d2));
    CHECK(ctrl.ActiveDraftToken().empty());
  }

  rime.api->finalize();
  std::cout << "[PASS] switcher_schemas_and_redeploy\n";
  return true;
}

// ============================================================================
// Case 7 (Phase 9.2): External Rime Tools Discovery/Launch & /dict Handoff
// ============================================================================
bool RunToolsAndDictHandoffCase(const fs::path& repo_root,
                                const std::string& run_id) {
  std::cout << "[CASE] tools_and_dict_handoff (" << ArchName() << ")\n";
  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "tools_and_dict_handoff"))
    return false;

  const fs::path tools_root = env.root / L"ext_tools";
  const fs::path weasel_dir = tools_root / L"weasel";
  const fs::path tune_dir = tools_root / L"tune";
  const fs::path gpui_dir = tools_root / L"gpui";
  const fs::path appdata_dir = env.root / L"appdata";
  const fs::path other_rime_dir = env.root / L"other_weasel_user";
  std::error_code ec;
  fs::create_directories(weasel_dir, ec);
  fs::create_directories(tune_dir, ec);
  fs::create_directories(gpui_dir, ec);
  fs::create_directories(appdata_dir / L"Rime", ec);
  fs::create_directories(other_rime_dir, ec);

  const fs::path weasel_exe = weasel_dir / L"WeaselDeployer.exe";
  const fs::path tune_exe = tune_dir / L"WeaselTune.exe";
  const fs::path gpui_exe = gpui_dir / L"weasel-gpui.exe";
  WriteTextFile(weasel_exe, "FAKE_WEASEL_DEPLOYER_V1");
  WriteTextFile(tune_exe, "FAKE_WEASEL_TUNE_V1");
  WriteTextFile(gpui_exe, "FAKE_WEASEL_GPUI_V1");

  hare::UserDirectoryResolution hare_dir;
  hare_dir.path = env.user_dir;

  // 7A. Empty provider -> missing tools safely return empty catalog.
  {
    hare::ExternalToolDiscoveryProvider empty_prov;
    empty_prov.resolve_weasel_user_dir = []() {
      return hare::UserDirectoryResolution{};
    };
    empty_prov.read_roaming_appdata = [&](std::wstring* out) {
      *out = appdata_dir.wstring();
      return true;
    };
    empty_prov.find_candidate_executables = [](const std::string&) {
      return std::vector<fs::path>{};
    };
    const auto cat = hare::DiscoverExternalTools(hare_dir, empty_prov);
    CHECK(cat.tools.empty());
  }

  // 7B. Verified/documented-default different-dir vs unknown-dir + malformed skip.
  {
    hare::ExternalToolDiscoveryProvider prov;
    prov.resolve_weasel_user_dir = [&]() {
      hare::UserDirectoryResolution u;
      u.path = appdata_dir / L"Rime";
      u.origin = hare::UserDirectoryOrigin::kDefault;
      return u;
    };
    prov.read_roaming_appdata = [&](std::wstring* out) {
      *out = appdata_dir.wstring();
      return true;
    };
    prov.find_candidate_executables = [&](const std::string& tool_id) {
      if (tool_id == "official_weasel")
        return std::vector<fs::path>{weasel_exe};
      if (tool_id == "weasel_tune")
        return std::vector<fs::path>{
            tools_root / L"malformed_missing" / L"WeaselTune.exe", tune_exe};
      if (tool_id == "weasel_vision")
        return std::vector<fs::path>{gpui_exe};
      return std::vector<fs::path>{};
    };

    const auto cat = hare::DiscoverExternalTools(hare_dir, prov);
    CHECK(cat.tools.size() == 3u);

    const hare::ExternalToolInfo* t_weasel = nullptr;
    const hare::ExternalToolInfo* t_tune = nullptr;
    const hare::ExternalToolInfo* t_gpui = nullptr;
    for (const auto& t : cat.tools) {
      CHECK(hare::IsValidOpaqueSessionToken(t.launch_token));
      if (t.tool_id == "official_weasel")
        t_weasel = &t;
      else if (t.tool_id == "weasel_tune")
        t_tune = &t;
      else if (t.tool_id == "weasel_vision")
        t_gpui = &t;
    }
    CHECK(t_weasel && t_tune && t_gpui);
    CHECK(t_weasel->evidence ==
              hare::ExternalToolDirectoryEvidence::kDocumentedDefault &&
          t_weasel->relation ==
              hare::ExternalToolDirectoryRelation::kDifferentFromHare &&
          t_weasel->requires_confirmation);
    CHECK(t_gpui->evidence == hare::ExternalToolDirectoryEvidence::kUnknown &&
          t_gpui->relation == hare::ExternalToolDirectoryRelation::kUnknown &&
          t_gpui->requires_confirmation);

    // Reject unacknowledged confirmation when warn=true!
    bool launched = false;
    hare::ExternalToolLaunchHooks lhooks;
    lhooks.launch_process = [&](const fs::path&, const std::wstring&, DWORD*) {
      launched = true;
      return true;
    };
    auto r_unack = hare::LaunchExternalTool(cat, t_weasel->launch_token,
                                            /*confirmed=*/false, lhooks);
    CHECK(!r_unack.ok && r_unack.code == "validation_failed" && !launched);

    // Reject stale/unknown token!
    auto r_stale = hare::LaunchExternalTool(
        cat, "tool_00000000000000000000000000000000", /*confirmed=*/true,
        lhooks);
    CHECK(!r_stale.ok && r_stale.code == "conflict" && !launched);

    // Substitute executable bytes AFTER discovery -> identity check MUST reject!
    WriteTextFile(tune_exe, "TAMPERED_EXECUTABLE_BYTES");
    auto r_sub = hare::LaunchExternalTool(cat, t_tune->launch_token,
                                          /*confirmed=*/true, lhooks);
    CHECK(!r_sub.ok && r_sub.code == "conflict" && !launched);

    // Valid confirmed launch of untouched weasel_exe succeeds!
    fs::path launched_exe;
    lhooks.launch_process = [&](const fs::path& p, const std::wstring&,
                                DWORD*) {
      launched = true;
      launched_exe = p;
      return true;
    };
    auto r_ok = hare::LaunchExternalTool(cat, t_weasel->launch_token,
                                         /*confirmed=*/true, lhooks);
    CHECK(r_ok.ok && launched && launched_exe == weasel_exe);
  }

  // 7C. Verified shared directory (Weasel explicit RimeUserDir == Hare user_dir) -> kSameAsHare, no warning!
  {
    hare::ExternalToolDiscoveryProvider prov;
    prov.resolve_weasel_user_dir = [&]() {
      hare::UserDirectoryResolution u;
      u.path = env.user_dir;
      u.origin = hare::UserDirectoryOrigin::kExplicit;
      return u;
    };
    prov.read_roaming_appdata = [&](std::wstring* out) {
      *out = appdata_dir.wstring();
      return true;
    };
    prov.find_candidate_executables = [&](const std::string& tool_id) {
      if (tool_id == "official_weasel")
        return std::vector<fs::path>{weasel_exe};
      return std::vector<fs::path>{};
    };
    const auto cat = hare::DiscoverExternalTools(hare_dir, prov);
    CHECK(cat.tools.size() == 1u);
    CHECK(cat.tools[0].evidence ==
              hare::ExternalToolDirectoryEvidence::kVerified &&
          cat.tools[0].relation ==
              hare::ExternalToolDirectoryRelation::kSameAsHare &&
          !cat.tools[0].requires_confirmation);
  }

  // 7D. In-window native dictionary navigation retains the session mutex
  //     (no /dict child process) and preserves existing dirty drafts.
  {
    const std::wstring mutex_name =
        L"Local\\HareStage9NativeDictMutex_" +
        std::wstring(run_id.begin(), run_id.end());
    HANDLE hMutex = ::CreateMutexW(nullptr, TRUE, mutex_name.c_str());
    CHECK(hMutex != nullptr);

    auto probe_mutex_held_from_other_thread = [&]() -> bool {
      bool held = false;
      std::thread t([&]() {
        HANDLE hProbe = ::OpenMutexW(SYNCHRONIZE, FALSE, mutex_name.c_str());
        if (!hProbe) {
          held = false;
          return;
        }
        const DWORD w = ::WaitForSingleObject(hProbe, 0);
        if (w == WAIT_TIMEOUT) {
          held = true;
        } else if (w == WAIT_OBJECT_0) {
          ::ReleaseMutex(hProbe);
          held = false;
        }
        ::CloseHandle(hProbe);
      });
      t.join();
      return held;
    };

    hare::SettingsRimeOps ops;
    ops.ensure_user_dir = [](std::string*) { return true; };
    ops.initialize_rime = [](std::string*) { return true; };
    ops.read_switcher = []() {
      hare::SwitcherSnapshot sw;
      sw.ok = true;
      sw.default_custom_sha256 = "sha_7d";
      sw.global_page_size = 5;
      sw.hotkeys = {"F4"};
      hare::SwitcherSchemaItem item;
      item.schema_id = "luna_pinyin";
      item.name = "Luna";
      item.selected = true;
      item.configured_order = 0;
      sw.schemas = {item};
      sw.enabled_schema_ids = {"luna_pinyin"};
      return sw;
    };
    ops.run_dictionary_operation = [](const hare::DictionaryRequest&) {
      hare::DictionaryResult r;
      r.ok = true;
      r.has_dictionaries = true;
      r.dictionaries = {"luna_pinyin"};
      return r;
    };
    ops.finalize_rime = []() {};

    hare::SettingsSessionCallbacks scbs;
    scbs.shared_dir = env.shared_dir;
    scbs.resolve_live_user_dir = [&]() { return hare_dir; };
    scbs.disable_preview_renderers_for_test = true;
    hare::SettingsSession session(
        hare_dir, std::move(ops),
        [](hare::SettingsRime*) { return hare::CloudSettingsOps{}; },
        std::move(scbs));
    CHECK(session.Start([]() { return true; }, false));
    auto wait_idle = [&]() {
      const auto dl =
          std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (std::chrono::steady_clock::now() < dl) {
        session.DrainCompletions();
        if (!session.IsBusy() && !session.HasPendingWork())
          return true;
        ::Sleep(5);
      }
      return false;
    };

    session.Navigate({hare::SettingsSection::kSchemas,
                      hare::SettingsSubview::kNone});
    CHECK(wait_idle());
    session.Schemas().SetPageSize(6);
    CHECK(session.Schemas().State().page_size == 6);
    CHECK(session.Schemas().HasDirtyDraft());

    session.Navigate({hare::SettingsSection::kSchemas,
                      hare::SettingsSubview::kSchemasDictManagement});
    CHECK(wait_idle());
    CHECK(session.Dictionary().Snapshot().loaded);
    CHECK(session.Dictionary().Snapshot().dictionaries.size() == 1u);
    CHECK(probe_mutex_held_from_other_thread());
    CHECK(session.Schemas().HasDirtyDraft());

    session.Shutdown();
    ::ReleaseMutex(hMutex);
    ::CloseHandle(hMutex);
  }

  // 7E. Unified 10-entry primary settings menu parity across WeaselServer.rc
  // and WeaselTSF.rc (UTF-16LE BOM, CRLF, unified labels, explicit LANGIDs,
  // zero removed items, and resource-only dynamic TSF menu loading).
  {
    auto verify_rc_menu = [](const fs::path& rc_path,
                             bool is_tsf_rc) -> bool {
      const std::string raw = ReadTextFile(rc_path);
      CHECK_MSG(raw.size() >= 4u && (raw.size() % 2u) == 0u,
                "invalid rc file size: " + rc_path.string());
      CHECK_MSG(static_cast<unsigned char>(raw[0]) == 0xFFu &&
                    static_cast<unsigned char>(raw[1]) == 0xFEu,
                "missing UTF-16LE BOM: " + rc_path.string());

      const size_t wchar_count = (raw.size() - 2u) / 2u;
      std::wstring text(wchar_count, L'\0');
      std::memcpy(&text[0], raw.data() + 2u, wchar_count * 2u);

      CHECK_MSG(text.find(L"\r\n") != std::wstring::npos,
                "missing CRLF in " + rc_path.string());
      for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'\n') {
          CHECK_MSG(i > 0 && text[i - 1] == L'\r',
                    "non-CRLF line ending in " + rc_path.string());
        }
      }

      const wchar_t* kRemovedIds[] = {
          L"ID_WEASELTRAY_DICT_MANAGEMENT",
          L"ID_WEASELTRAY_SYNC",
          L"ID_WEASELTRAY_USERCONFIG",
          L"ID_WEASELTRAY_INSTALLDIR",
          L"ID_WEASELTRAY_LOGDIR",
          L"ID_WEASELTRAY_CLOUD_SETTINGS",
      };
      for (const wchar_t* removed : kRemovedIds) {
        CHECK_MSG(text.find(removed) == std::wstring::npos,
                  "removed menu ID found in " + rc_path.string());
      }

      if (is_tsf_rc) {
        CHECK_MSG(text.find(L"LANGUAGE LANG_ENGLISH, SUBLANG_ENGLISH_US\r\n"
                            L"IDR_MENU_POPUP MENU") != std::wstring::npos,
                  "missing explicit EN-US LANGUAGE before IDR_MENU_POPUP");
        CHECK_MSG(
            text.find(L"LANGUAGE LANG_CHINESE, SUBLANG_CHINESE_TRADITIONAL\r\n"
                      L"IDR_MENU_POPUP_HANT MENU") != std::wstring::npos,
            "missing explicit zh-TW LANGUAGE before IDR_MENU_POPUP_HANT");
        CHECK_MSG(
            text.find(L"LANGUAGE LANG_CHINESE, SUBLANG_CHINESE_SIMPLIFIED\r\n"
                      L"IDR_MENU_POPUP_HANS MENU") != std::wstring::npos,
            "missing explicit zh-CN LANGUAGE before IDR_MENU_POPUP_HANS");
      } else {
        CHECK_MSG(text.find(L"BLOCK \"040904b0\"") != std::wstring::npos,
                  "WeaselServer.rc missing EN-US BLOCK \"040904b0\"");
        CHECK_MSG(text.find(L"VALUE \"Translation\", 0x409, 1200") !=
                      std::wstring::npos,
                  "WeaselServer.rc missing EN-US Translation 0x409");
      }

      std::vector<std::wstring> lines;
      size_t start = 0;
      while (start <= text.size()) {
        const size_t eol = text.find(L"\r\n", start);
        if (eol == std::wstring::npos) {
          lines.push_back(text.substr(start));
          break;
        }
        lines.push_back(text.substr(start, eol - start));
        start = eol + 2u;
      }

      const wchar_t* kExpectedPairs[][2] = {
          {L"\"Hare Settings (&S)\"", L"ID_WEASELTRAY_SETTINGS"},
          {L"\"紫毫設定 (&S)\"", L"ID_WEASELTRAY_SETTINGS"},
          {L"\"紫毫设置 (&S)\"", L"ID_WEASELTRAY_SETTINGS"},
          {L"\"Help (&H)\"", L"ID_WEASELTRAY_WIKI"},
          {L"\"幫助文檔 (&H)\"", L"ID_WEASELTRAY_WIKI"},
          {L"\"帮助文档 (&H)\"", L"ID_WEASELTRAY_WIKI"},
          {L"\"Forum (&J)\"", L"ID_WEASELTRAY_FORUM"},
          {L"\"參加討論 (&J)\"", L"ID_WEASELTRAY_FORUM"},
          {L"\"参加讨论 (&J)\"", L"ID_WEASELTRAY_FORUM"},
          {L"\"Check for updates (&U)\"", L"ID_WEASELTRAY_CHECKUPDATE"},
          {L"\"檢查新版本 (&U)\"", L"ID_WEASELTRAY_CHECKUPDATE"},
          {L"\"检查新版本 (&U)\"", L"ID_WEASELTRAY_CHECKUPDATE"},
          {L"\"Deploy (&R)\"", L"ID_WEASELTRAY_DEPLOY"},
          {L"\"重新部署 (&R)\"", L"ID_WEASELTRAY_DEPLOY"},
          {L"\"Restart (&E)\"", L"ID_WEASELTRAY_RERUN_SERVICE"},
          {L"\"重啓算法服務 (&E)\"", L"ID_WEASELTRAY_RERUN_SERVICE"},
          {L"\"重启算法服务 (&E)\"", L"ID_WEASELTRAY_RERUN_SERVICE"},
          {L"\"Exit (&Q)\"", L"ID_WEASELTRAY_QUIT"},
          {L"\"退出算法服務 (&Q)\"", L"ID_WEASELTRAY_QUIT"},
          {L"\"退出算法服务 (&Q)\"", L"ID_WEASELTRAY_QUIT"},
      };
      for (const auto& pair : kExpectedPairs) {
        bool matched = false;
        for (const auto& line : lines) {
          if (line.find(L"MENUITEM") != std::wstring::npos &&
              line.find(pair[0]) != std::wstring::npos &&
              line.find(pair[1]) != std::wstring::npos) {
            matched = true;
            break;
          }
        }
        CHECK_MSG(matched,
                  "missing unified MENUITEM in " + rc_path.string());
      }
      int popup_count = 0;
      for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].find(L"POPUP \"WeaselTray\"") != std::wstring::npos) {
          ++popup_count;
          int item_count = 0;
          bool in_block = false;
          for (size_t j = i + 1; j < lines.size(); ++j) {
            if (lines[j].find(L"BEGIN") != std::wstring::npos) {
              in_block = true;
              continue;
            }
            if (lines[j].find(L"END") != std::wstring::npos) {
              break;
            }
            if (in_block &&
                lines[j].find(L"MENUITEM") != std::wstring::npos) {
              ++item_count;
            }
          }
          CHECK_MSG(item_count == 10,
                    "expected 10 menu entries in " + rc_path.string() +
                        ", got " + std::to_string(item_count));
        }
      }
      CHECK_MSG(popup_count == 3,
                "expected 3 POPUP WeaselTray menus in " + rc_path.string());
      return true;
    };

    CHECK(verify_rc_menu(repo_root / L"WeaselServer" / L"WeaselServer.rc",
                         false));
    CHECK(verify_rc_menu(repo_root / L"WeaselTSF" / L"WeaselTSF.rc", true));

    const std::string lang_bar =
        ReadTextFile(repo_root / L"WeaselTSF" / L"LanguageBar.cpp");
    CHECK_MSG(lang_bar.find("LoadLocalizedPopupMenu()") != std::string::npos,
              "WeaselTSF/LanguageBar.cpp missing LoadLocalizedPopupMenu()");
    CHECK_MSG(lang_bar.find("LoadLibraryExW") != std::string::npos,
              "LanguageBar.cpp must load HareServer.exe via LoadLibraryExW");
    CHECK_MSG(lang_bar.find("FreeLibrary") != std::string::npos,
              "LanguageBar.cpp must call FreeLibrary immediately");
    CHECK_MSG(lang_bar.find("KEY_WOW64_32KEY") != std::string::npos,
              "LanguageBar.cpp must resolve WeaselRoot via KEY_WOW64_32KEY");
    CHECK_MSG(lang_bar.find("RegGetValueW") != std::string::npos,
              "LanguageBar.cpp must read WeaselRoot via RegGetValueW");
    const size_t init_menu_pos =
        lang_bar.find("CLangBarItemButton::InitMenu(");
    CHECK(init_menu_pos != std::string::npos);
    const size_t init_menu_end = lang_bar.find("\n}", init_menu_pos);
    const std::string init_menu_body =
        lang_bar.substr(init_menu_pos, init_menu_end - init_menu_pos);
    CHECK_MSG(init_menu_body.find("LoadLocalizedPopupMenu()") !=
                  std::string::npos,
              "InitMenu must use LoadLocalizedPopupMenu()");
    CHECK_MSG(init_menu_body.find("IDR_MENU_POPUP") == std::string::npos,
              "InitMenu must not hardcode IDR_MENU_POPUP");

    const std::string srv_app =
        ReadTextFile(repo_root / L"WeaselServer" / L"WeaselServerApp.cpp");
    CHECK_MSG(srv_app.find("ID_WEASELTRAY_RERUN_SERVICE") != std::string::npos,
              "WeaselServerApp.cpp must handle ID_WEASELTRAY_RERUN_SERVICE");
  }

  std::cout << "[PASS] tools_and_dict_handoff\n";
  return true;
}

// Helper: encodes a solid RGBA image into valid PNG bytes via WIC.
bool EncodeSyntheticPng(uint32_t w,
                        uint32_t h,
                        uint8_t r,
                        uint8_t g,
                        uint8_t b,
                        uint8_t a,
                        std::vector<uint8_t>* out_png) {
  if (!out_png || w == 0 || h == 0)
    return false;
  out_png->clear();
  Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
  if (FAILED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(wic.ReleaseAndGetAddressOf()))) ||
      !wic) {
    return false;
  }
  Microsoft::WRL::ComPtr<IStream> stream;
  if (FAILED(::CreateStreamOnHGlobal(nullptr, TRUE,
                                     stream.ReleaseAndGetAddressOf())) ||
      !stream) {
    return false;
  }
  Microsoft::WRL::ComPtr<IWICBitmapEncoder> enc;
  if (FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr,
                                enc.ReleaseAndGetAddressOf())) ||
      FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache))) {
    return false;
  }
  Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> frame;
  if (FAILED(enc->CreateNewFrame(frame.ReleaseAndGetAddressOf(), nullptr)) ||
      FAILED(frame->Initialize(nullptr)) || FAILED(frame->SetSize(w, h))) {
    return false;
  }
  WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
  if (FAILED(frame->SetPixelFormat(&fmt)))
    return false;

  std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4u);
  for (uint32_t y = 0; y < h; ++y) {
    for (uint32_t x = 0; x < w; ++x) {
      const size_t off = (static_cast<size_t>(y) * w + x) * 4u;
      const bool border = (x < 4 || x + 4 >= w || y < 4 || y + 4 >= h);
      pixels[off + 0] = border ? 0x90 : b;
      pixels[off + 1] = border ? 0x60 : g;
      pixels[off + 2] = border ? 0xD0 : r;
      pixels[off + 3] = a;
    }
  }
  if (FAILED(frame->WritePixels(h, w * 4u, static_cast<UINT>(pixels.size()),
                                pixels.data())) ||
      FAILED(frame->Commit()) || FAILED(enc->Commit())) {
    return false;
  }
  STATSTG stat{};
  if (FAILED(stream->Stat(&stat, STATFLAG_NONAME)) || stat.cbSize.QuadPart == 0)
    return false;
  LARGE_INTEGER zero{};
  if (FAILED(stream->Seek(zero, STREAM_SEEK_SET, nullptr)))
    return false;
  out_png->resize(static_cast<size_t>(stat.cbSize.QuadPart));
  ULONG got = 0;
  return SUCCEEDED(stream->Read(out_png->data(),
                                static_cast<ULONG>(out_png->size()), &got)) &&
         got == out_png->size();
}

bool HasPngSignature(const std::vector<uint8_t>& png) {
  static constexpr uint8_t kSig[8] = {0x89, 0x50, 0x4E, 0x47,
                                      0x0D, 0x0A, 0x1A, 0x0A};
  return png.size() > 32u && std::memcmp(png.data(), kSig, 8u) == 0;
}

uint64_t CountMismatchedPixels(const weasel::PreviewResult& a,
                               const weasel::PreviewResult& b) {
  if (a.width != b.width || a.height != b.height || a.stride != b.stride ||
      a.pbgra_pixels.size() != b.pbgra_pixels.size()) {
    return (std::max)(static_cast<uint64_t>(a.width) * a.height,
                      static_cast<uint64_t>(b.width) * b.height) +
           1u;
  }
  uint64_t mismatched = 0;
  for (uint32_t y = 0; y < a.height; ++y) {
    const uint8_t* ra = a.pbgra_pixels.data() + static_cast<size_t>(y) * a.stride;
    const uint8_t* rb = b.pbgra_pixels.data() + static_cast<size_t>(y) * b.stride;
    for (uint32_t x = 0; x < a.width; ++x) {
      if (std::memcmp(ra + x * 4u, rb + x * 4u, 4u) != 0) {
        ++mismatched;
      }
    }
  }
  return mismatched;
}

bool WriteBinaryFile(const fs::path& p, const std::vector<uint8_t>& bytes) {
  std::error_code ec;
  fs::create_directories(p.parent_path(), ec);
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  if (!out.is_open())
    return false;
  out.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  return out.good();
}

// ============================================================================
// Case 8: Phase 9.3 Appearance + DirectWrite + Real WARP Pixel Parity
// ============================================================================
bool RunAppearanceRenderAndWarpParityCase(const fs::path& repo_root,
                                          const std::string& run_id,
                                          const fs::path& export_preview_dir) {
  std::cout << "[CASE] appearance_render_and_warp_parity (" << ArchName()
            << ")\n";
  const HRESULT hr_co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  CHECK(SUCCEEDED(hr_co));
  struct ComGuard {
    ~ComGuard() {
      weasel::ResetPreviewGraphicsResources();
      ::CoUninitialize();
    }
  } com_guard;

  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;
  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "appearance_render_and_warp_parity"))
    return false;

  // Stage real weasel.yaml + default.yaml + dependencies + styled_schema into
  // isolated env.
  const fs::path data_dir = repo_root / L"output" / L"data";
  std::error_code ec;
  for (const wchar_t* f :
       {L"weasel.yaml", L"default.yaml", L"punctuation.yaml",
        L"key_bindings.yaml", L"symbols.yaml"}) {
    if (fs::exists(data_dir / f, ec)) {
      CHECK(fs::copy_file(data_dir / f, env.shared_dir / f,
                          fs::copy_options::overwrite_existing, ec));
    }
  }

  WriteTextFile(
      env.shared_dir / L"styled_schema.schema.yaml",
      "schema:\n"
      "  schema_id: styled_schema\n"
      "  name: 样式覆盖方案\n"
      "engine:\n"
      "  processors:\n"
      "    - ascii_composer\n"
      "    - speller\n"
      "  segmentors:\n"
      "    - abc_segmentor\n"
      "  translators:\n"
      "    - echo_translator\n"
      "style:\n"
      "  color_scheme: ink\n"
      "  horizontal: true\n");
  WriteTextFile(
      env.user_dir / L"default.custom.yaml",
      "patch:\n"
      "  schema_list:\n"
      "    - schema: styled_schema\n");

  // Create synthetic user image skin `test-skin` with real WIC PNG.
  std::vector<uint8_t> skin_bg_png;
  CHECK(EncodeSyntheticPng(120, 80, 245, 236, 250, 255, &skin_bg_png));
  const fs::path skin_dir = env.user_dir / L"skins" / L"test-skin";
  CHECK(WriteBinaryFile(skin_dir / L"bg.png", skin_bg_png));
  WriteTextFile(
      skin_dir / L"skin.yaml",
      "version: 1\n"
      "name: 测试樱花皮肤\n"
      "author: Stage9Test\n"
      "background:\n"
      "  image: bg.png\n"
      "  mode: nine_slice\n"
      "  slice: [12, 12, 12, 12]\n"
      "  padding: [16, 12, 16, 12]\n"
      "colors:\n"
      "  text_color: 0x201040\n");

  const auto shared_before = SnapshotDirSha256(env.shared_dir);

  RimeTraits traits = env.MakeTraits();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  CHECK(rime.api->deploy_config_file("default.yaml", "config_version"));
  CHECK(rime.api->deploy_config_file("weasel.yaml", "config_version"));
  CHECK(rime.api->run_task("workspace_update"));

  {
    weasel::PreviewRenderer renderer;
    const RECT work_area{0, 0, 1920, 1080};

    // 8A. Initial ReadAppearanceSettings + schema override detection +
    // light/dark fallback + pure-color PNG without image asset.
    const auto snap0 = hare::ReadAppearanceSettings(
        rime.api, env.user_dir, env.shared_dir, "styled_schema");
    CHECK_MSG(snap0.ok, snap0.diagnostic);
    CHECK(snap0.schemes.size() >= 6u);
    CHECK(snap0.values.color_scheme == "aqua");
    CHECK(snap0.values.color_scheme_dark.empty());
    CHECK(!snap0.has_active_skin);
    CHECK(snap0.schema_override.has_override);
    CHECK(snap0.schema_override.schema_id == "styled_schema");

    hare::AppearancePreviewRequest req_light;
    req_light.request_id = 1;
    req_light.sequence = 1;
    req_light.theme = hare::AppearancePreviewTheme::kLight;
    req_light.mode = hare::AppearancePreviewMode::kPlain;
    req_light.base_values = snap0.values;
    const auto pv_light = hare::ResolveAppearancePreviewStyle(
        rime.api, env.user_dir, env.shared_dir, req_light);
    CHECK(pv_light.ok && pv_light.resolved_scheme_id == "aqua");
    const auto r_light = hare::RenderAppearancePreview(
        renderer, pv_light, 96, work_area, /*include_pixels=*/true);
    CHECK_MSG(r_light.ok && !r_light.skin_applied, r_light.diagnostic);
    CHECK(HasPngSignature(r_light.png_bytes));

    // Dark fallback to light scheme when color_scheme_dark is empty!
    hare::AppearancePreviewRequest req_dark_fb = req_light;
    req_dark_fb.sequence = 2;
    req_dark_fb.theme = hare::AppearancePreviewTheme::kDark;
    const auto pv_dark_fb = hare::ResolveAppearancePreviewStyle(
        rime.api, env.user_dir, env.shared_dir, req_dark_fb);
    CHECK(pv_dark_fb.ok && pv_dark_fb.dark_fallback_to_light &&
          pv_dark_fb.resolved_scheme_id == "aqua");
    const auto r_dark_fb = hare::RenderAppearancePreview(
        renderer, pv_dark_fb, 96, work_area, /*include_pixels=*/true);
    CHECK(r_dark_fb.ok && CountMismatchedPixels(r_light, r_dark_fb) == 0u);

    // Explicit dark scheme updates rendered pixels!
    hare::AppearancePreviewRequest req_dark = req_dark_fb;
    req_dark.sequence = 3;
    req_dark.overrides["color_scheme_dark"] = "dark_temple";
    const auto pv_dark = hare::ResolveAppearancePreviewStyle(
        rime.api, env.user_dir, env.shared_dir, req_dark);
    CHECK(pv_dark.ok && !pv_dark.dark_fallback_to_light &&
          pv_dark.resolved_scheme_id == "dark_temple");
    const auto r_dark = hare::RenderAppearancePreview(
        renderer, pv_dark, 96, work_area, /*include_pixels=*/true);
    CHECK(r_dark.ok && HasPngSignature(r_dark.png_bytes));
    CHECK(CountMismatchedPixels(r_light, r_dark) > 0u);

    if (!export_preview_dir.empty()) {
      WriteBinaryFile(export_preview_dir / L"preview-light-aqua.png",
                      r_light.png_bytes);
      WriteBinaryFile(export_preview_dir / L"preview-dark-temple.png",
                      r_dark.png_bytes);
    }

    // 8B. Font point size changes + label_font_point=0 / comment_font_point=0
    // hide label/comment text!
    hare::AppearancePreviewRequest req_big_font = req_light;
    req_big_font.overrides["font_point"] = "22";
    const auto pv_big = hare::ResolveAppearancePreviewStyle(
        rime.api, env.user_dir, env.shared_dir, req_big_font);
    const auto r_big = hare::RenderAppearancePreview(
        renderer, pv_big, 96, work_area, /*include_pixels=*/true);
    CHECK(r_big.ok && CountMismatchedPixels(r_light, r_big) > 0u);

    hare::AppearancePreviewRequest req_hide_lc = req_light;
    req_hide_lc.overrides["label_font_point"] = "0";
    req_hide_lc.overrides["comment_font_point"] = "0";
    const auto pv_hide = hare::ResolveAppearancePreviewStyle(
        rime.api, env.user_dir, env.shared_dir, req_hide_lc);
    CHECK(pv_hide.ok && pv_hide.style.label_font_point == 0 &&
          pv_hide.style.comment_font_point == 0);
    const auto r_hide = hare::RenderAppearancePreview(
        renderer, pv_hide, 96, work_area, /*include_pixels=*/true);
    CHECK(r_hide.ok && CountMismatchedPixels(r_light, r_hide) > 0u);

    // 8C. All 6 layout orientations & fullscreen variants render safely within
    // bounds!
    const char* kLayouts[] = {"vertical",
                              "horizontal",
                              "vertical_text",
                              "vertical+fullscreen",
                              "horizontal+fullscreen",
                              "vertical_text+fullscreen"};
    for (const char* lt : kLayouts) {
      hare::AppearancePreviewRequest req_lt = req_light;
      req_lt.overrides["layout_type"] = lt;
      const auto pv_lt = hare::ResolveAppearancePreviewStyle(
          rime.api, env.user_dir, env.shared_dir, req_lt);
      CHECK_MSG(pv_lt.ok, lt);
      const auto r_lt = hare::RenderAppearancePreview(
          renderer, pv_lt, 96, work_area, /*include_pixels=*/false);
      CHECK_MSG(r_lt.ok && HasPngSignature(r_lt.png_bytes) && r_lt.width > 0 &&
                    r_lt.height > 0 &&
                    r_lt.width <= weasel::kSkinSurfaceMaxDimension &&
                    r_lt.height <= weasel::kSkinSurfaceMaxDimension,
                lt);
    }

    // 8D. MANDATORY DETERMINISTIC WARP PIXEL PARITY TEST (mismatched_pixels == 0)
    // Pure-color multi-field draft (including compound font, label_font_point=0,
    // layout_type=horizontal, native spacing clamping, dark scheme):
    hare::AppearanceOverrideMap parity_draft;
    parity_draft["color_scheme"] = "azure";
    parity_draft["color_scheme_dark"] = "dark_temple";
    parity_draft["font_face"] =
        "Microsoft YaHei:bold:0:ffff, Segoe UI Emoji, Arial";
    parity_draft["font_point"] = "18";
    parity_draft["label_font_point"] = "0";
    parity_draft["layout_type"] = "horizontal";
    parity_draft["align_type"] = "center";
    parity_draft["corner_radius"] = "10";
    parity_draft["hilited_corner_radius"] = "8";
    parity_draft["border"] = "2";
    parity_draft["margin_x"] = "14";
    parity_draft["margin_y"] = "10";
    parity_draft["hilite_padding_x"] = "8";
    parity_draft["hilite_padding_y"] = "6";
    parity_draft["spacing"] = "4";  // Native loader clamps to >= hilite_padding_y*2 = 12
    parity_draft["shadow_radius"] = "4";

    hare::AppearancePreviewRequest pre_light_req;
    pre_light_req.request_id = 10;
    pre_light_req.sequence = 10;
    pre_light_req.theme = hare::AppearancePreviewTheme::kLight;
    pre_light_req.mode = hare::AppearancePreviewMode::kPlain;
    pre_light_req.base_values = snap0.values;
    pre_light_req.overrides = parity_draft;
    const auto pre_light_snap = hare::ResolveAppearancePreviewStyle(
        rime.api, env.user_dir, env.shared_dir, pre_light_req);
    CHECK(pre_light_snap.ok && pre_light_snap.style.spacing == 12);
    const auto pre_light_render = hare::RenderAppearancePreview(
        renderer, pre_light_snap, 96, work_area, /*include_pixels=*/true);
    CHECK(pre_light_render.ok && HasPngSignature(pre_light_render.png_bytes));

    hare::AppearancePreviewRequest pre_dark_req = pre_light_req;
    pre_dark_req.sequence = 11;
    pre_dark_req.theme = hare::AppearancePreviewTheme::kDark;
    const auto pre_dark_snap = hare::ResolveAppearancePreviewStyle(
        rime.api, env.user_dir, env.shared_dir, pre_dark_req);
    CHECK(pre_dark_snap.ok);
    const auto pre_dark_render = hare::RenderAppearancePreview(
        renderer, pre_dark_snap, 96, work_area, /*include_pixels=*/true);
    CHECK(pre_dark_render.ok && HasPngSignature(pre_dark_render.png_bytes));

    if (!export_preview_dir.empty()) {
      WriteBinaryFile(export_preview_dir / L"preview-wide-horizontal-azure.png",
                      pre_light_render.png_bytes);
    }

    // Deploy the draft via real librime + ExecuteAppearanceApplyTransaction!
    hare::SettingsDeploymentHooks hooks;
    hooks.maintenance = MakeOfflineMaintenanceHooks(run_id, "ap_parity");
    hare::AppearanceApplyRequest apply_req;
    apply_req.user_dir = env.user_dir;
    apply_req.shared_dir = env.shared_dir;
    apply_req.expected_custom_snapshot = snap0.weasel_custom_snapshot;
    apply_req.expected_custom_sha256 = snap0.weasel_custom_sha256;
    apply_req.overrides = parity_draft;
    const auto apply_res =
        hare::ExecuteAppearanceApplyTransaction(apply_req, rime.api, hooks);
    CHECK_MSG(apply_res.code == hare::ConfigTransactionCode::kSavedPendingReload,
              apply_res.diagnostic);

    // Reload deployed config with ZERO draft overrides & re-render!
    const auto snap1 =
        hare::ReadAppearanceSettings(rime.api, env.user_dir, env.shared_dir);
    CHECK(snap1.ok && snap1.resolved.spacing_adjusted &&
          snap1.resolved.spacing == 12);

    hare::AppearancePreviewRequest post_light_req;
    post_light_req.request_id = 12;
    post_light_req.sequence = 12;
    post_light_req.theme = hare::AppearancePreviewTheme::kLight;
    post_light_req.mode = hare::AppearancePreviewMode::kPlain;
    post_light_req.base_values = snap1.values;
    const auto post_light_snap = hare::ResolveAppearancePreviewStyle(
        rime.api, env.user_dir, env.shared_dir, post_light_req);
    const auto post_light_render = hare::RenderAppearancePreview(
        renderer, post_light_snap, 96, work_area, /*include_pixels=*/true);
    CHECK(post_light_render.ok);

    const uint64_t light_mismatch =
        CountMismatchedPixels(pre_light_render, post_light_render);
    std::cout << "[INFO] WARP parity (light pure-color) mismatched_pixels="
              << light_mismatch << " (" << post_light_render.width << "x"
              << post_light_render.height << ")\n";
    CHECK_MSG(light_mismatch == 0u,
              "light mismatched_pixels=" + std::to_string(light_mismatch));

    hare::AppearancePreviewRequest post_dark_req = post_light_req;
    post_dark_req.sequence = 13;
    post_dark_req.theme = hare::AppearancePreviewTheme::kDark;
    const auto post_dark_snap = hare::ResolveAppearancePreviewStyle(
        rime.api, env.user_dir, env.shared_dir, post_dark_req);
    const auto post_dark_render = hare::RenderAppearancePreview(
        renderer, post_dark_snap, 96, work_area, /*include_pixels=*/true);
    CHECK(post_dark_render.ok);

    const uint64_t dark_mismatch =
        CountMismatchedPixels(pre_dark_render, post_dark_render);
    std::cout << "[INFO] WARP parity (dark pure-color) mismatched_pixels="
              << dark_mismatch << " (" << post_dark_render.width << "x"
              << post_dark_render.height << ")\n";
    CHECK_MSG(dark_mismatch == 0u,
              "dark mismatched_pixels=" + std::to_string(dark_mismatch));

    // Compound font expression survives an unrelated edit!
    {
      hare::AppearanceApplyRequest unrelated_req;
      unrelated_req.user_dir = env.user_dir;
      unrelated_req.shared_dir = env.shared_dir;
      unrelated_req.expected_custom_snapshot = snap1.weasel_custom_snapshot;
      unrelated_req.expected_custom_sha256 = snap1.weasel_custom_sha256;
      unrelated_req.overrides["border"] = "3";
      const auto unrel_res = hare::ExecuteAppearanceApplyTransaction(
          unrelated_req, rime.api, hooks);
      CHECK_MSG(unrel_res.Succeeded(), unrel_res.diagnostic);

      const auto snap2 =
          hare::ReadAppearanceSettings(rime.api, env.user_dir, env.shared_dir);
      CHECK_MSG(snap2.values.font_face ==
                    "Microsoft YaHei:bold:0:ffff, Segoe UI Emoji, Arial",
                snap2.values.font_face);
      CHECK(snap2.values.border == 3);
    }

    // 8E. Legacy aliases (style/fullscreen + style/vertical_text +
    // style/text_orientation + border_width + round_corner + hilite_padding)
    // resolve & deploy cleanly!
    {
      const fs::path wc_path = env.user_dir / L"weasel.custom.yaml";
      WriteTextFile(
          wc_path,
          "patch:\n"
          "  \"style/color_scheme\": aqua\n"
          "  \"style/fullscreen\": true\n"
          "  \"style/vertical_text\": true\n"
          "  \"style/text_orientation\": vertical\n"
          "  \"style/layout/border_width\": 5\n"
          "  \"style/layout/round_corner\": 7\n"
          "  \"style/layout/hilite_padding\": 6\n"
          "  \"style/skin\": test-skin\n"
          "  \"style/skin_colors/border_color\": \"0x112233\"\n");
      // Advance mtime beyond librime's 1-second timestamp granularity.
      std::error_code tec;
      const auto cur_t = fs::last_write_time(wc_path, tec);
      if (!tec) {
        fs::last_write_time(wc_path, cur_t + std::chrono::seconds(3), tec);
      }
      CHECK(rime.api->deploy_config_file("weasel.yaml", "config_version"));

      const auto snap_leg =
          hare::ReadAppearanceSettings(rime.api, env.user_dir, env.shared_dir);
      CHECK(snap_leg.ok);
      CHECK(snap_leg.values.layout_type == "vertical_text+fullscreen");
      CHECK(snap_leg.values.border == 5);
      // Base weasel.yaml explicitly sets style/layout/corner_radius: 4, which
      // takes precedence over alias round_corner, while hilited_corner_radius
      // is unset in base weasel.yaml and resolves from alias round_corner: 7.
      CHECK(snap_leg.values.corner_radius == 4);
      CHECK(snap_leg.values.hilited_corner_radius == 7);
      CHECK(snap_leg.values.hilite_padding_x == 6);
      CHECK(snap_leg.values.hilite_padding_y == 6);
      CHECK(snap_leg.has_active_skin && snap_leg.active_skin_id == "test-skin");

      // Active skin + changed base scheme + pure-color comparison mode + WARP
      // parity with active skin!
      hare::AppearanceOverrideMap skin_draft;
      skin_draft["layout_type"] = "horizontal";
      skin_draft["color_scheme"] = "azure";

      hare::AppearancePreviewRequest pre_skin_req;
      pre_skin_req.request_id = 20;
      pre_skin_req.sequence = 20;
      pre_skin_req.theme = hare::AppearancePreviewTheme::kLight;
      pre_skin_req.mode = hare::AppearancePreviewMode::kActiveSkin;
      pre_skin_req.base_values = snap_leg.values;
      pre_skin_req.overrides = skin_draft;
      const auto pre_skin_snap = hare::ResolveAppearancePreviewStyle(
          rime.api, env.user_dir, env.shared_dir, pre_skin_req);
      CHECK(pre_skin_snap.ok && pre_skin_snap.active_skin_resolved &&
            pre_skin_snap.skin != nullptr);
      const auto pre_skin_render = hare::RenderAppearancePreview(
          renderer, pre_skin_snap, 96, work_area, /*include_pixels=*/true);
      CHECK(pre_skin_render.ok && pre_skin_render.skin_applied &&
            HasPngSignature(pre_skin_render.png_bytes));

      // Pure-color comparison mode previews plain color WITHOUT touching skin!
      hare::AppearancePreviewRequest cmp_plain_req = pre_skin_req;
      cmp_plain_req.sequence = 21;
      cmp_plain_req.mode = hare::AppearancePreviewMode::kPlain;
      const auto cmp_plain_snap = hare::ResolveAppearancePreviewStyle(
          rime.api, env.user_dir, env.shared_dir, cmp_plain_req);
      CHECK(cmp_plain_snap.ok && cmp_plain_snap.skin == nullptr &&
            cmp_plain_snap.style.skin == nullptr);
      const auto cmp_plain_render = hare::RenderAppearancePreview(
          renderer, cmp_plain_snap, 96, work_area, /*include_pixels=*/true);
      CHECK(cmp_plain_render.ok && !cmp_plain_render.skin_applied &&
            HasPngSignature(cmp_plain_render.png_bytes));
      CHECK(CountMismatchedPixels(pre_skin_render, cmp_plain_render) > 0u);

      if (!export_preview_dir.empty()) {
        WriteBinaryFile(export_preview_dir / L"preview-active-skin.png",
                        pre_skin_render.png_bytes);
      }

      // Deploy layout_type=horizontal + color_scheme=azure while skin is active
      hare::AppearanceApplyRequest skin_apply;
      skin_apply.user_dir = env.user_dir;
      skin_apply.shared_dir = env.shared_dir;
      skin_apply.expected_custom_snapshot = snap_leg.weasel_custom_snapshot;
      skin_apply.expected_custom_sha256 = snap_leg.weasel_custom_sha256;
      skin_apply.overrides = skin_draft;
      const auto skin_apply_res =
          hare::ExecuteAppearanceApplyTransaction(skin_apply, rime.api, hooks);
      CHECK_MSG(skin_apply_res.Succeeded(), skin_apply_res.diagnostic);

      // Verify deployed skin is STILL untouched AND WARP parity == 0!
      const auto snap_after_skin =
          hare::ReadAppearanceSettings(rime.api, env.user_dir, env.shared_dir);
      CHECK(snap_after_skin.ok && snap_after_skin.has_active_skin &&
            snap_after_skin.active_skin_id == "test-skin");
      CHECK(snap_after_skin.values.layout_type == "horizontal");
      CHECK(snap_after_skin.values.color_scheme == "azure");

      hare::AppearancePreviewRequest post_skin_req;
      post_skin_req.request_id = 22;
      post_skin_req.sequence = 22;
      post_skin_req.theme = hare::AppearancePreviewTheme::kLight;
      post_skin_req.mode = hare::AppearancePreviewMode::kActiveSkin;
      post_skin_req.base_values = snap_after_skin.values;
      const auto post_skin_snap = hare::ResolveAppearancePreviewStyle(
          rime.api, env.user_dir, env.shared_dir, post_skin_req);
      const auto post_skin_render = hare::RenderAppearancePreview(
          renderer, post_skin_snap, 96, work_area, /*include_pixels=*/true);
      CHECK(post_skin_render.ok && post_skin_render.skin_applied);

      const uint64_t skin_mismatch =
          CountMismatchedPixels(pre_skin_render, post_skin_render);
      std::cout << "[INFO] WARP parity (active skin + base scheme) "
                   "mismatched_pixels="
                << skin_mismatch << " (" << post_skin_render.width << "x"
                << post_skin_render.height << ")\n";
      CHECK_MSG(skin_mismatch == 0u,
                "skin mismatched_pixels=" + std::to_string(skin_mismatch));
    }

    // 8F. Schema-level effective preview
    {
      hare::AppearancePreviewRequest req_sc;
      req_sc.request_id = 30;
      req_sc.sequence = 30;
      req_sc.theme = hare::AppearancePreviewTheme::kLight;
      req_sc.mode = hare::AppearancePreviewMode::kPlain;
      req_sc.scope = hare::AppearancePreviewScope::kEffectiveSchema;
      req_sc.schema_id = "styled_schema";
      const auto pv_sc = hare::ResolveAppearancePreviewStyle(
          rime.api, env.user_dir, env.shared_dir, req_sc);
      CHECK(pv_sc.ok && pv_sc.schema_override_applied &&
            pv_sc.resolved_scheme_id == "ink");
      const auto r_sc = hare::RenderAppearancePreview(
          renderer, pv_sc, 96, work_area, /*include_pixels=*/false);
      CHECK(r_sc.ok && HasPngSignature(r_sc.png_bytes));
    }

    // 8G. Chunked appearance.frame + appearance.frame_part (> 256 KiB PNG)
    {
      hare::StylePreviewSnapshot dummy_snap;
      dummy_snap.request_id = 99;
      dummy_snap.draft_token = "draft_0123456789abcdef";
      dummy_snap.sequence = 7;
      weasel::PreviewResult big_pr;
      big_pr.ok = true;
      big_pr.width = 400;
      big_pr.height = 200;
      big_pr.effective_dpi = 96;
      big_pr.png_bytes.resize(300u * 1024u);
      for (size_t i = 0; i < big_pr.png_bytes.size(); ++i)
        big_pr.png_bytes[i] = static_cast<uint8_t>((i * 37u) & 0xFFu);

      std::vector<std::wstring> msgs;
      CHECK(hare::BuildAppearancePreviewFrameMessages(dummy_snap, 42, big_pr,
                                                      &msgs));
      CHECK(msgs.size() == 3u);
      std::wstring verb;
      hare::SkinFields hdr;
      CHECK(hare::ParseSkinMessageStrict(msgs[0], &verb, &hdr));
      CHECK(verb == L"appearance.frame" && hdr[L"chunked"] == L"1" &&
            hdr[L"part_count"] == L"2");

      std::vector<uint8_t> reassembled;
      constexpr size_t kBigLimit = 1024u * 1024u;
      for (size_t p = 1; p < msgs.size(); ++p) {
        hare::SkinFields pf;
        CHECK(hare::ParseSkinMessageStrict(msgs[p], &verb, &pf, nullptr,
                                           kBigLimit, kBigLimit));
        CHECK(verb == L"appearance.frame_part" && pf[L"frame_id"] == L"42");
        std::string ascii;
        CHECK(hare::ConfigurationCoordinator::WideToAsciiStrict(
            pf[L"data"], &ascii, kBigLimit));
        std::vector<uint8_t> chunk;
        CHECK(hare::DecodeBase64Url(ascii, &chunk));
        reassembled.insert(reassembled.end(), chunk.begin(), chunk.end());
      }
      CHECK(reassembled == big_pr.png_bytes);
    }

    // 8H. AppearancePanelController: cross-workspace dirty draft guard
    // (`样式与字体` vs `图片皮肤` targeting weasel.custom.yaml) + revision
    // coalescing!
    {
      hare::ConfigurationCoordinator coord;
      bool skin_dirty = true;
      coord.RegisterExternalDirtyChecker(
          "skin", [&](const hare::ConfigTarget& t) {
            return skin_dirty && t.kind == hare::ConfigTargetKind::kWeasel;
          });

      std::vector<std::pair<std::wstring, hare::SkinFields>> sent;
      struct QueuedJob {
        std::function<void()> work;
        std::function<void(bool)> done;
      };
      std::vector<QueuedJob> pending_jobs;
      bool manual_queue = false;

      hare::AppearancePanelHostCallbacks cb;
      cb.shared_dir = env.shared_dir;
      cb.post_message = [&](const std::wstring& msg) {
        std::wstring v;
        hare::SkinFields f;
        hare::ParseSkinMessageStrict(msg, &v, &f, nullptr, 1024u * 1024u,
                                     1024u * 1024u);
        sent.emplace_back(v, f);
      };
      cb.submit_worker_job = [&](int, std::function<void()> work,
                                 std::function<void(bool)> done) {
        if (manual_queue) {
          pending_jobs.push_back({std::move(work), std::move(done)});
          return hare::SkinWorkerSubmitStatus::kAccepted;
        }
        if (work)
          work();
        if (done)
          done(true);
        return hare::SkinWorkerSubmitStatus::kAccepted;
      };
      cb.read_appearance_settings = [&]() {
        return hare::ReadAppearanceSettings(rime.api, env.user_dir,
                                            env.shared_dir);
      };
      cb.resolve_preview = [&](const hare::AppearancePreviewRequest& r) {
        return hare::ResolveAppearancePreviewStyle(rime.api, env.user_dir,
                                                   env.shared_dir, r);
      };

      hare::AppearancePanelController ctrl(std::move(cb), &coord);
      CHECK(ctrl.HandleMessage(
          hare::EncodeSkinMessage(L"appearance.read", {{L"request", L"1"}})));
      const std::string rev = ctrl.LatestRevision();
      CHECK(!rev.empty());

      // While Skin has a dirty draft, appearance.begin MUST be rejected!
      sent.clear();
      CHECK(ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"appearance.begin",
          {{L"request", L"2"},
           {L"revision", hare::ConfigurationCoordinator::AsciiToWide(rev)}})));
      CHECK(!sent.empty() && sent.back().first == L"config.draft" &&
            sent.back().second[L"ok"] == L"0" &&
            sent.back().second[L"code"] == L"draft_conflict" &&
            sent.back().second[L"conflictOwner"] == L"skin");

      // Clear skin dirty -> appearance.begin succeeds and locks weasel target!
      skin_dirty = false;
      sent.clear();
      CHECK(ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"appearance.begin",
          {{L"request", L"3"},
           {L"revision", hare::ConfigurationCoordinator::AsciiToWide(rev)}})));
      const std::string draft_tok = ctrl.ActiveDraftToken();
      CHECK(!draft_tok.empty());

      // Set primary font via font_face_primary and verify compound preservation
      CHECK(ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"appearance.set",
          {{L"request", L"4"},
           {L"draft", hare::ConfigurationCoordinator::AsciiToWide(draft_tok)},
           {L"item", L"border"},
           {L"value", L"4"}})));
      CHECK(ctrl.HasDirtyDraft());
      std::string owner;
      CHECK(coord.IsTargetLockedByOtherWorkspace(
          hare::ConfigTarget{hare::ConfigTargetKind::kWeasel, ""}, "skin",
          &owner));
      CHECK(owner == "appearance");

      // Revision coalescing test: queue seq=1, then send rapid seq=2, 3, 4
      // while job 1 is in-flight! Only seq=4 should render!
      manual_queue = true;
      sent.clear();
      for (int seq = 1; seq <= 4; ++seq) {
        CHECK(ctrl.HandleMessage(hare::EncodeSkinMessage(
            L"appearance.preview",
            {{L"request", std::to_wstring(100 + seq)},
             {L"draft", hare::ConfigurationCoordinator::AsciiToWide(draft_tok)},
             {L"sequence", std::to_wstring(seq)},
             {L"theme", L"light"},
             {L"mode", L"plain"}})));
      }
      // Only 1 job was submitted while in-flight; seq 2 & 3 were overwritten by 4!
      CHECK(pending_jobs.size() == 1u);
      while (!pending_jobs.empty()) {
        auto job = std::move(pending_jobs.front());
        pending_jobs.erase(pending_jobs.begin());
        if (job.work)
          job.work();
        if (job.done)
          job.done(true);
      }
      // Exactly ONE frame rendered, and it MUST be sequence 4!
      CHECK_MSG(ctrl.RenderedFrameCountForTest() == 1u,
                "rendered_count=" +
                    std::to_string(ctrl.RenderedFrameCountForTest()));
      int frame_msgs = 0;
      std::wstring last_seq;
      for (const auto& [v, f] : sent) {
        if (v == L"appearance.frame") {
          ++frame_msgs;
          last_seq = f.at(L"sequence");
        }
      }
      CHECK(frame_msgs == 1 && last_seq == L"4");

      // Stale seq=2 after seq=4 is dropped immediately!
      manual_queue = false;
      sent.clear();
      CHECK(ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"appearance.preview",
          {{L"request", L"110"},
           {L"draft", hare::ConfigurationCoordinator::AsciiToWide(draft_tok)},
           {L"sequence", L"2"},
           {L"theme", L"light"},
           {L"mode", L"plain"}})));
      CHECK(sent.empty());

      // Discard via config.discard clears dirty state!
      CHECK(ctrl.TryDiscardDraft(120, draft_tok));
      CHECK(!ctrl.HasDirtyDraft());
      ctrl.Shutdown();
    }
  }

  // Protected shared source files MUST be byte-identical after all tests!
  const auto shared_after = SnapshotDirSha256(env.shared_dir);
  CHECK(shared_before == shared_after);

  rime.api->finalize();
  std::cout << "[PASS] appearance_render_and_warp_parity\n";
  return true;
}

// ============================================================================
// Case 9: Phase 9.4 General Descriptors, hare-settings.yaml v1, Unified Search,
//         Allowlisted Chunked Advanced YAML Editor & Cross-Tab Guards
// ============================================================================
bool RunDescriptorsSearchAndAdvancedTextCase(const fs::path& repo_root,
                                             const std::string& run_id) {
  std::cout << "[CASE] descriptors_search_and_advanced_text (" << ArchName()
            << ")\n";
  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;
  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "descriptors_search_and_advanced_text"))
    return false;

  const fs::path data_dir = repo_root / L"output" / L"data";
  std::error_code ec;
  for (const wchar_t* f :
       {L"weasel.yaml", L"default.yaml", L"punctuation.yaml",
        L"key_bindings.yaml", L"symbols.yaml"}) {
    if (fs::exists(data_dir / f, ec)) {
      CHECK(fs::copy_file(data_dir / f, env.shared_dir / f,
                          fs::copy_options::overwrite_existing, ec));
    }
  }

  // Create a test schema with switches (traditionalization/简繁),
  // lua_translator@*hare/symbols (super_symbols), and contributed custom_opts.
  WriteTextFile(
      env.shared_dir / L"wanxiang_demo.schema.yaml",
      "schema:\n"
      "  schema_id: wanxiang_demo\n"
      "  name: 万象演示方案\n"
      "switches:\n"
      "  - name: ascii_mode\n"
      "    states: [中文, 西文]\n"
      "  - name: traditionalization\n"
      "    states: [简, 繁]\n"
      "    reset: 0\n"
      "engine:\n"
      "  processors:\n"
      "    - ascii_composer\n"
      "    - speller\n"
      "  segmentors:\n"
      "    - abc_segmentor\n"
      "  translators:\n"
      "    - lua_translator@*hare/symbols\n"
      "    - echo_translator\n"
      "custom_opts:\n"
      "  tone_mode: standard\n"
      "  fuzzy_pin: false\n"
      "  max_hint: 3\n");

  // Also add a shared hare-settings.yaml for wanxiang_demo AND a user override
  // to test precedence (user beats shared), plus a root hare-settings.yaml for
  // another schema to prove root files for other schemas are safely ignored!
  WriteTextFile(
      env.user_dir / L"hare-settings.yaml",
      "schema_version: 1\n"
      "schema_id: some_other_schema\n"
      "settings:\n"
      "  - id: other_opt\n"
      "    path: custom_opts/tone_mode\n"
      "    type: bool\n"
      "    label: 其他方案选项\n");
  WriteTextFile(
      env.shared_dir / L"hare-settings" / L"wanxiang_demo" /
          L"hare-settings.yaml",
      "schema_version: 1\n"
      "schema_id: wanxiang_demo\n"
      "settings:\n"
      "  - id: wx.tone\n"
      "    group: 共享方案选项\n"
      "    path: custom_opts/tone_mode\n"
      "    type: enum\n"
      "    label: 声调模式（共享版）\n"
      "    choices:\n"
      "      - standard\n"
      "      - strict\n");
  WriteTextFile(
      env.user_dir / L"hare-settings" / L"wanxiang_demo" /
          L"hare-settings.yaml",
      "schema_version: 1\n"
      "schema_id: wanxiang_demo\n"
      "settings:\n"
      "  - id: wx.tone\n"
      "    group: 万象扩展\n"
      "    path: custom_opts/tone_mode\n"
      "    type: enum\n"
      "    label: 声调模式（用户覆盖）\n"
      "    help: 控制声调辅助码匹配策略\n"
      "    keywords: [声调, 拼音]\n"
      "    choices:\n"
      "      - standard\n"
      "      - strict\n"
      "  - id: wx.fuzzy\n"
      "    group: 万象扩展\n"
      "    path: custom_opts/fuzzy_pin\n"
      "    type: bool\n"
      "    label: 模糊音开关\n");

  // List-valued show_notifications in weasel.custom.yaml -> MUST be read-only!
  WriteTextFile(
      env.user_dir / L"weasel.custom.yaml",
      "patch:\n"
      "  show_notifications:\n"
      "    - ascii_mode\n");
  WriteTextFile(
      env.user_dir / L"default.custom.yaml",
      "patch:\n"
      "  schema_list:\n"
      "    - schema: wanxiang_demo\n");

  const auto shared_before = SnapshotDirSha256(env.shared_dir);

  RimeTraits traits = env.MakeTraits();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  CHECK(rime.api->deploy_config_file("default.yaml", "config_version"));
  CHECK(rime.api->deploy_config_file("weasel.yaml", "config_version"));
  CHECK(rime.api->run_task("workspace_update"));

  // 9A. Read catalog & verify built-in + user hare-settings precedence + list
  //     show_notifications read-only protection.
  const auto cat = hare::ReadDescriptorCatalog(rime.api, env.user_dir,
                                               env.shared_dir, "wanxiang_demo");
  CHECK_MSG(cat.ok, cat.diagnostic);
  CHECK(cat.schema_id == "wanxiang_demo");
  CHECK_MSG(!cat.contributed_invalid && cat.contributed_diagnostic.empty(),
            cat.contributed_diagnostic);

  bool found_user_override = false;
  bool show_notif_readonly = false;
  for (const auto& d : cat.descriptors) {
    if (d.id == "schema:wanxiang_demo:wx.tone") {
      CHECK(d.source == hare::DescriptorSource::kSchema);
      CHECK(d.label == "声调模式（用户覆盖）");
      CHECK(d.value == "standard");
      found_user_override = true;
    }
    if (d.id == "weasel.show_notifications") {
      show_notif_readonly = !d.writable;
    }
  }
  CHECK(found_user_override);
  CHECK_MSG(show_notif_readonly,
            "list-valued show_notifications must stay read-only");

  // 9B. Verify ALL 5 mandatory Chinese search queries (SPEC-STAGE9 §14.7) +
  //     extra queries find expected items & owning workspaces!
  {
    auto has_match = [&](const std::string& q, const std::string& expect_owner,
                         const std::string& expect_substr) -> bool {
      const auto hits = hare::SearchSettingDescriptors(cat.descriptors, q);
      for (const auto& h : hits) {
        const auto* d = h.descriptor;
        if (d && d->owner == expect_owner &&
            (d->id.find(expect_substr) != std::string::npos ||
             d->label.find(expect_substr) != std::string::npos ||
             d->path.find(expect_substr) != std::string::npos)) {
          return true;
        }
      }
      return false;
    };
    CHECK_MSG(has_match("繁", "plugins", "traditionalization"),
              "query '繁' must find traditionalization switch in plugins");
    CHECK_MSG(has_match("字号", "appearance", "font"),
              "query '字号' must find font size in appearance");
    CHECK_MSG(has_match("候选", "schemas", "page_size"),
              "query '候选' must find page_size in schemas");
    CHECK_MSG(has_match("皮肤", "appearance", "skin"),
              "query '皮肤' must find skin workspace under appearance");
    CHECK_MSG(has_match("符号", "plugins", "symbols"),
              "query '符号' must find symbols in plugins");
    CHECK_MSG(has_match("Shift", "general", "shift_l"),
              "query 'Shift' must find ascii_composer Shift setting");
    CHECK_MSG(has_match("声调", "general", "wx.tone"),
              "query '声调' must find contributed schema descriptor");
  }

  // 9C. Strict hare-settings.yaml v1 parser security & bounds tests!
  {
    RimeConfig sc_cfg = {nullptr};
    CHECK(rime.api->schema_open("wanxiang_demo", &sc_cfg));
    auto expect_reject = [&](const char* label, const std::string& yaml) {
      const auto parsed = hare::ParseContributedSettingsYaml(
          yaml, "wanxiang_demo", rime.api, &sc_cfg);
      CHECK_MSG(!parsed.ok, std::string("expected reject for ") + label);
      return true;
    };
    // Bad schema_version
    if (!expect_reject("schema_version 2",
                       "schema_version: 2\nschema_id: wanxiang_demo\nsettings:\n"
                       "  - id: a\n    path: custom_opts/fuzzy_pin\n"
                       "    type: bool\n    label: x\n")) {
      rime.api->config_close(&sc_cfg);
      return false;
    }
    // Cross-schema returns schema_mismatch / found=false (never applies to current schema!)
    {
      const auto mismatch = hare::ParseContributedSettingsYaml(
          "schema_version: 1\nschema_id: other_schema\nsettings:\n"
          "  - id: a\n    path: custom_opts/fuzzy_pin\n"
          "    type: bool\n    label: x\n",
          "wanxiang_demo", rime.api, &sc_cfg);
      CHECK(!mismatch.found && mismatch.code == "schema_mismatch" &&
            mismatch.descriptors.empty());
    }
    // Protected native key style/skin
    if (!expect_reject("protected style/skin",
                       "schema_version: 1\nschema_id: wanxiang_demo\nsettings:\n"
                       "  - id: a\n    path: style/skin\n"
                       "    type: string\n    max_length: 32\n    label: x\n")) {
      rime.api->config_close(&sc_cfg);
      return false;
    }
    // Protected native key CloudSync
    if (!expect_reject("protected CloudSync",
                       "schema_version: 1\nschema_id: wanxiang_demo\nsettings:\n"
                       "  - id: a\n    path: CloudSync/endpoint\n"
                       "    type: string\n    max_length: 64\n    label: x\n")) {
      rime.api->config_close(&sc_cfg);
      return false;
    }
    // Protected engine/switches/hare_symbols
    if (!expect_reject("protected engine",
                       "schema_version: 1\nschema_id: wanxiang_demo\nsettings:\n"
                       "  - id: a\n    path: engine/translators\n"
                       "    type: string\n    max_length: 64\n    label: x\n")) {
      rime.api->config_close(&sc_cfg);
      return false;
    }
    // Unsafe path traversal / __patch
    if (!expect_reject("unsafe ../",
                       "schema_version: 1\nschema_id: wanxiang_demo\nsettings:\n"
                       "  - id: a\n    path: ../escape\n"
                       "    type: bool\n    label: x\n")) {
      rime.api->config_close(&sc_cfg);
      return false;
    }
    if (!expect_reject("unsafe __patch",
                       "schema_version: 1\nschema_id: wanxiang_demo\nsettings:\n"
                       "  - id: a\n    path: __patch/x\n"
                       "    type: bool\n    label: x\n")) {
      rime.api->config_close(&sc_cfg);
      return false;
    }
    // YAML alias / anchor
    if (!expect_reject("yaml alias",
                       "schema_version: 1\nschema_id: wanxiang_demo\n"
                       "settings:\n"
                       "  - id: &a foo\n    path: custom_opts/fuzzy_pin\n"
                       "    type: bool\n    label: *a\n")) {
      rime.api->config_close(&sc_cfg);
      return false;
    }
    // Explicit tag
    if (!expect_reject("explicit tag",
                       "schema_version: 1\nschema_id: wanxiang_demo\nsettings:\n"
                       "  - id: !!str a\n    path: custom_opts/fuzzy_pin\n"
                       "    type: bool\n    label: x\n")) {
      rime.api->config_close(&sc_cfg);
      return false;
    }
    // Duplicate setting ID
    if (!expect_reject("duplicate id",
                       "schema_version: 1\nschema_id: wanxiang_demo\nsettings:\n"
                       "  - id: dup\n    path: custom_opts/fuzzy_pin\n"
                       "    type: bool\n    label: A\n"
                       "  - id: dup\n    path: custom_opts/max_hint\n"
                       "    type: int\n    min: 0\n    max: 10\n    label: B\n")) {
      rime.api->config_close(&sc_cfg);
      return false;
    }
    // Non-existent schema scalar
    if (!expect_reject("missing schema scalar",
                       "schema_version: 1\nschema_id: wanxiang_demo\nsettings:\n"
                       "  - id: missing\n    path: custom_opts/no_such_key\n"
                       "    type: bool\n    label: Missing\n")) {
      rime.api->config_close(&sc_cfg);
      return false;
    }
    // Oversized > 64 KiB
    if (!expect_reject("oversized 64KiB",
                       "schema_version: 1\nschema_id: wanxiang_demo\n# " +
                           std::string(66u * 1024u, 'x') + "\nsettings: []\n")) {
      rime.api->config_close(&sc_cfg);
      return false;
    }
    rime.api->config_close(&sc_cfg);

    // Malformed matching user descriptor -> reports diagnostic, NO fallback to
    // shared dir, and built-in settings remain usable!
    const fs::path user_desc = env.user_dir / L"hare-settings" /
                               L"wanxiang_demo" / L"hare-settings.yaml";
    const std::string saved_user_desc = ReadTextFile(user_desc);
    WriteTextFile(user_desc,
                  "schema_version: 99\nschema_id: wanxiang_demo\nsettings: []\n");
    const auto bad_cat = hare::ReadDescriptorCatalog(
        rime.api, env.user_dir, env.shared_dir, "wanxiang_demo");
    CHECK(bad_cat.ok && bad_cat.contributed_invalid &&
          !bad_cat.contributed_diagnostic.empty());
    for (const auto& d : bad_cat.descriptors) {
      CHECK_MSG(d.source != hare::DescriptorSource::kSchema,
                "malformed user descriptor must NOT fall back to shared");
    }
    WriteTextFile(user_desc, saved_user_desc);
  }

  const hare::ConfigTarget kWeaselTarget{hare::ConfigTargetKind::kWeasel, ""};
  const hare::ConfigTarget kSchemaTarget{hare::ConfigTargetKind::kSchema,
                                         "wanxiang_demo"};

  // 9D. Apply a contributed schema setting via ExecuteGeneralApplyTransaction
  //     and verify compiled readback!
  {
    hare::SettingsDeploymentHooks hooks;
    hooks.maintenance = MakeOfflineMaintenanceHooks(run_id, "gen_apply");
    hare::GeneralApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.target = kSchemaTarget;
    const auto sc_path = env.user_dir / L"wanxiang_demo.custom.yaml";
    std::string sc_sha;
    req.expected_snapshot =
        hare::ReadTargetFileSnapshot(sc_path, nullptr, &sc_sha);
    req.expected_sha256 = sc_sha;
    req.overrides["schema:wanxiang_demo:wx.tone"] = "strict";
    req.overrides["schema:wanxiang_demo:wx.fuzzy"] = "1";
    const auto res = hare::ExecuteGeneralApplyTransaction(req, rime.api, hooks);
    CHECK_MSG(res.code == hare::ConfigTransactionCode::kSavedPendingReload,
              res.diagnostic);

    const auto cat2 = hare::ReadDescriptorCatalog(
        rime.api, env.user_dir, env.shared_dir, "wanxiang_demo");
    bool verified_tone = false;
    bool verified_fuzzy = false;
    for (const auto& d : cat2.descriptors) {
      if (d.id == "schema:wanxiang_demo:wx.tone" && d.value == "strict")
        verified_tone = true;
      if (d.id == "schema:wanxiang_demo:wx.fuzzy" && d.value == "true")
        verified_fuzzy = true;
    }
    CHECK(verified_tone && verified_fuzzy);
  }

  auto b64url = [](std::string_view s) {
    return hare::EncodeBase64Url(reinterpret_cast<const uint8_t*>(s.data()),
                                 s.size());
  };

  // 9E. ChunkedTextUpload boundary tests: 3,072 B, 3,073 B, 256 KiB, Unicode,
  //     gaps, repeats, >3072 B chunk, >256 KiB, expiry, stale validation token!
  {
    auto roundtrip = [&](const std::string& payload) -> bool {
      hare::ChunkedTextUpload up;
      CHECK(up.Begin("up_test", "doc_1", kWeaselTarget, "rev_1",
                     payload.size(), 1000));
      size_t off = 0;
      while (off < payload.size()) {
        const size_t n =
            (std::min)(hare::kAdvancedRawChunkMaxBytes, payload.size() - off);
        const std::string b64 = b64url(std::string_view(payload).substr(off, n));
        size_t next_off = 0;
        bool complete = false;
        std::string err;
        CHECK_MSG(up.AppendPart(off, b64, 1001, &next_off, &complete, &err),
                  err);
        off = next_off;
        if (off == payload.size())
          CHECK(complete);
      }
      CHECK(up.IsComplete());
      CHECK(up.Bytes() == payload);
      return true;
    };

    // Exact 3,072 B (1 chunk)
    if (!roundtrip(std::string(3072u, 'A')))
      return false;
    // Exact 3,073 B (2 chunks)
    if (!roundtrip(std::string(3073u, 'B')))
      return false;
    // Exact 256 KiB (262,144 B = 86 chunks)
    if (!roundtrip(std::string(hare::kAdvancedDocumentMaxBytes, 'C')))
      return false;
    // Multi-byte UTF-8 Chinese split across 3,072-byte boundary
    {
      std::string utf8_doc = "patch:\n  # ";
      while (utf8_doc.size() < 4200u)
        utf8_doc += "紫毫通用设置测试中文边界";
      utf8_doc += "\n";
      if (!roundtrip(utf8_doc))
        return false;
    }

    // Negative upload checks:
    hare::ChunkedTextUpload bad;
    // > 256 KiB rejected at Begin
    CHECK(!bad.Begin("up_big", "doc_1", kWeaselTarget, "rev_1",
                     hare::kAdvancedDocumentMaxBytes + 1u, 1000));
    CHECK(bad.Begin("up_neg", "doc_1", kWeaselTarget, "rev_1", 4000u, 1000));
    size_t next_off = 0;
    bool complete = false;
    std::string err;
    // Chunk gap (offset 10 instead of 0) rejected!
    CHECK(!bad.AppendPart(10, b64url("abc"), 1001, &next_off, &complete, &err));
    // Oversized chunk (> 3072 B) rejected!
    const std::string big_chunk(3073u, 'X');
    CHECK(!bad.AppendPart(0, b64url(big_chunk), 1001, &next_off, &complete,
                          &err));
    // Valid first chunk, then repeated offset 0 rejected!
    const std::string c1(2000u, 'Y');
    CHECK(bad.AppendPart(0, b64url(c1), 1001, &next_off, &complete, &err));
    CHECK(!bad.AppendPart(0, b64url(c1), 1002, &next_off, &complete, &err));
    // Expired (> 5 minutes = 300,000 ms since last activity at 1001) rejected!
    const std::string c2(2000u, 'Z');
    CHECK(!bad.AppendPart(2000, b64url(c2),
                          1001 + hare::kAdvancedUploadExpiryMs + 1, &next_off,
                          &complete, &err));
  }

  // 9F. Invalid YAML syntax validation returns exact 1-based line & column
  //     WITHOUT mutating disk, and repairing a broken custom file succeeds
  //     with retained timestamped backup!
  {
    const fs::path wc_path = env.user_dir / L"weasel.custom.yaml";
    const std::string before_disk = ReadTextFile(wc_path);
    const std::string broken_yaml =
        "patch:\n"
        "  style/font_point: 14\n"
        "  bad_bracket: [unclosed\n";
    const auto vres = hare::ValidateAdvancedTextDraft(
        broken_yaml, before_disk, kWeaselTarget, rime.api);
    CHECK(!vres.ok);
    CHECK_MSG(vres.line >= 3u && vres.column >= 1u,
              "line=" + std::to_string(vres.line) +
                  " col=" + std::to_string(vres.column));
    CHECK(ReadTextFile(wc_path) == before_disk);

    // Write broken YAML to disk to simulate pre-existing invalid custom file,
    // verify OpenAdvancedDocument flags initial_syntax_invalid yet keeps it
    // editable, then repair with valid YAML and verify backup is retained!
    WriteTextFile(wc_path, broken_yaml);
    {
      auto wt = fs::last_write_time(wc_path, ec);
      fs::last_write_time(wc_path, wt + std::chrono::seconds(3), ec);
    }
    const auto doc_broken =
        hare::OpenAdvancedDocument(env.user_dir, kWeaselTarget, rime.api);
    CHECK(doc_broken.ok && doc_broken.editable &&
          doc_broken.initial_syntax_invalid &&
          doc_broken.initial_error_line >= 3u);

    const std::string repaired_yaml =
        "patch:\n"
        "  show_notifications: true\n"
        "  style/font_point: 15\n";
    hare::SettingsDeploymentHooks hooks;
    hooks.maintenance = MakeOfflineMaintenanceHooks(run_id, "adv_repair");
    hare::AdvancedTextApplyRequest areq;
    areq.user_dir = env.user_dir;
    areq.shared_dir = env.shared_dir;
    areq.target = kWeaselTarget;
    areq.expected_snapshot = doc_broken.file_snapshot;
    areq.expected_sha256 = doc_broken.sha256;
    areq.proposed_bytes = repaired_yaml;
    const auto ares =
        hare::ExecuteAdvancedTextApplyTransaction(areq, rime.api, hooks);
    CHECK_MSG(ares.code == hare::ConfigTransactionCode::kSavedPendingReload,
              ares.diagnostic);
    CHECK(!ares.backup_file.empty() && fs::exists(ares.backup_file));
    CHECK(ReadTextFile(wc_path) == repaired_yaml);

    // Failed deploy rollback restores previous file cleanly!
    const auto doc_good =
        hare::OpenAdvancedDocument(env.user_dir, kWeaselTarget, rime.api);
    CHECK(doc_good.ok && !doc_good.initial_syntax_invalid);
    hare::SettingsDeploymentHooks fail_hooks;
    fail_hooks.maintenance = MakeOfflineMaintenanceHooks(run_id, "adv_fail");
    fail_hooks.faults.fail_deploy = true;
    hare::AdvancedTextApplyRequest fail_req;
    fail_req.user_dir = env.user_dir;
    fail_req.shared_dir = env.shared_dir;
    fail_req.target = kWeaselTarget;
    fail_req.expected_snapshot = doc_good.file_snapshot;
    fail_req.expected_sha256 = doc_good.sha256;
    fail_req.proposed_bytes = "patch:\n  style/font_point: 19\n";
    const auto fail_res = hare::ExecuteAdvancedTextApplyTransaction(
        fail_req, rime.api, fail_hooks);
    CHECK(fail_res.code == hare::ConfigTransactionCode::kDeployFailedRolledBack);
    CHECK(fail_res.rolled_back);
    CHECK(ReadTextFile(wc_path) == repaired_yaml);

    // > 256 KiB existing custom file opens read-only without touching disk!
    const fs::path big_path = env.user_dir / L"weasel.custom.yaml";
    const std::string saved_wc = ReadTextFile(big_path);
    const std::string huge_yaml =
        "patch:\n  # " + std::string(hare::kAdvancedDocumentMaxBytes + 512u, 'H') +
        "\n";
    WriteTextFile(big_path, huge_yaml);
    const auto doc_big =
        hare::OpenAdvancedDocument(env.user_dir, kWeaselTarget, rime.api);
    CHECK(doc_big.ok && doc_big.oversized_readonly && !doc_big.editable);
    CHECK(ReadTextFile(big_path) == huge_yaml);
    WriteTextFile(big_path, saved_wc);
  }

  // 9G. GeneralPanelController cross-workspace draft locks, stale validation
  //     token & wrong-target apply rejection!
  {
    hare::ConfigurationCoordinator coord;
    bool appearance_dirty = true;
    coord.RegisterExternalDirtyChecker(
        "appearance", [&](const hare::ConfigTarget& t) {
          return appearance_dirty && t.kind == hare::ConfigTargetKind::kWeasel;
        });

    std::vector<std::pair<std::wstring, hare::SkinFields>> sent;
    uint64_t fake_now = 10000;
    hare::GeneralPanelHostCallbacks cb;
    cb.resolve_target_dir = [&]() {
      hare::UserDirectoryResolution r;
      r.path = env.user_dir;
      return r;
    };
    cb.resolve_live_target_dir = cb.resolve_target_dir;
    cb.shared_dir = env.shared_dir;
    cb.post_message = [&](const std::wstring& msg) {
      std::wstring verb;
      hare::SkinFields fields;
      if (hare::ParseSkinMessageStrict(msg, &verb, &fields)) {
        sent.emplace_back(std::move(verb), std::move(fields));
      }
    };
    cb.is_host_busy = []() { return false; };
    cb.set_host_busy = [](bool, const wchar_t*) {};
    cb.read_descriptors = [&](const std::string& sid) {
      return hare::ReadDescriptorCatalog(rime.api, env.user_dir, env.shared_dir,
                                         sid);
    };
    cb.apply_general = [&](const hare::GeneralApplyRequest& req) {
      hare::SettingsDeploymentHooks hooks;
      hooks.maintenance = MakeOfflineMaintenanceHooks(run_id, "ctrl_gen");
      return hare::ExecuteGeneralApplyTransaction(req, rime.api, hooks);
    };
    cb.open_text_document = [&](const hare::ConfigTarget& t) {
      return hare::OpenAdvancedDocument(env.user_dir, t, rime.api);
    };
    cb.validate_text = [&](std::string_view p, std::string_view o,
                           const hare::ConfigTarget& t) {
      return hare::ValidateAdvancedTextDraft(p, o, t, rime.api);
    };
    cb.apply_text = [&](const hare::AdvancedTextApplyRequest& req) {
      hare::SettingsDeploymentHooks hooks;
      hooks.maintenance = MakeOfflineMaintenanceHooks(run_id, "ctrl_txt");
      return hare::ExecuteAdvancedTextApplyTransaction(req, rime.api, hooks);
    };
    cb.now_ms = [&]() { return fake_now; };
    cb.synchronous_workers_for_test = true;

    hare::GeneralPanelController ctrl(std::move(cb), &coord);
    CHECK(ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.list", {{L"request", L"1"}, {L"page", L"1"}})));
    const std::string weasel_rev = ctrl.LatestRevisionFor(kWeaselTarget);
    CHECK(!weasel_rev.empty());

    // While appearance holds weasel draft, general.begin MUST be rejected!
    sent.clear();
    CHECK(ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.begin",
        {{L"request", L"2"},
         {L"target", L"weasel"},
         {L"revision", hare::ConfigurationCoordinator::AsciiToWide(weasel_rev)}})));
    CHECK(!sent.empty() && sent.back().first == L"config.draft" &&
          sent.back().second[L"ok"] == L"0" &&
          sent.back().second[L"code"] == L"draft_conflict" &&
          sent.back().second[L"conflictOwner"] == L"appearance");

    // Release appearance -> text.open + chunked upload + stale validation
    // token rejection + valid apply + post-commit replay rejection!
    appearance_dirty = false;
    sent.clear();
    CHECK(ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.open", {{L"request", L"3"}, {L"target", L"weasel"}})));
    const std::string doc_tok = ctrl.ActiveDocumentToken();
    CHECK(!doc_tok.empty());
    const std::string doc_rev = ctrl.LatestRevisionFor(kWeaselTarget);

    const std::string payload = "patch:\n  show_notifications: false\n";
    sent.clear();
    CHECK(ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.begin",
        {{L"request", L"4"},
         {L"document", hare::ConfigurationCoordinator::AsciiToWide(doc_tok)},
         {L"revision", hare::ConfigurationCoordinator::AsciiToWide(doc_rev)},
         {L"bytes", std::to_wstring(payload.size())}})));
    const std::string up_tok = ctrl.ActiveTextUploadToken();
    CHECK(!up_tok.empty());

    CHECK(ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.part",
        {{L"request", L"5"},
         {L"upload", hare::ConfigurationCoordinator::AsciiToWide(up_tok)},
         {L"offset", L"0"},
         {L"data", hare::ConfigurationCoordinator::AsciiToWide(b64url(payload))}})));

    sent.clear();
    CHECK(ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.validate",
        {{L"request", L"6"},
         {L"upload", hare::ConfigurationCoordinator::AsciiToWide(up_tok)}})));
    CHECK(!sent.empty() && sent.back().first == L"text.validation" &&
          sent.back().second[L"ok"] == L"1");
    const std::wstring val_tok = sent.back().second[L"validation"];
    CHECK(!val_tok.empty());

    // Wrong/stale validation token MUST be rejected!
    sent.clear();
    CHECK(ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.apply",
        {{L"request", L"7"},
         {L"upload", hare::ConfigurationCoordinator::AsciiToWide(up_tok)},
         {L"revision", hare::ConfigurationCoordinator::AsciiToWide(doc_rev)},
         {L"validation", L"val_00000000000000000000000000000000"},
         {L"confirm", L"1"}})));
    CHECK(!sent.empty() && sent.back().first == L"config.result" &&
          sent.back().second[L"ok"] == L"0" &&
          sent.back().second[L"code"] == L"conflict");

    // Valid token apply succeeds!
    sent.clear();
    CHECK(ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.apply",
        {{L"request", L"8"},
         {L"upload", hare::ConfigurationCoordinator::AsciiToWide(up_tok)},
         {L"revision", hare::ConfigurationCoordinator::AsciiToWide(doc_rev)},
         {L"validation", val_tok},
         {L"confirm", L"1"}})));
    CHECK(!sent.empty() && sent.back().first == L"config.result" &&
          sent.back().second[L"ok"] == L"1");

    // Post-commit replay of same upload token MUST be rejected!
    sent.clear();
    CHECK(ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.apply",
        {{L"request", L"9"},
         {L"upload", hare::ConfigurationCoordinator::AsciiToWide(up_tok)},
         {L"revision", hare::ConfigurationCoordinator::AsciiToWide(doc_rev)},
         {L"validation", val_tok},
         {L"confirm", L"1"}})));
    CHECK(!sent.empty() && sent.back().first == L"config.result" &&
          sent.back().second[L"ok"] == L"0");

    ctrl.Shutdown();
  }

  // Protected shared source files MUST remain byte-identical!
  const auto shared_after = SnapshotDirSha256(env.shared_dir);
  CHECK(shared_before == shared_after);

  rime.api->finalize();
  std::cout << "[PASS] descriptors_search_and_advanced_text\n";
  return true;
}

// ============================================================================
// Subcase 10: Stage 9 Audit Regressions (H1–H10, M3–M11, Real Hotkey Event)
// ============================================================================
bool RunAuditRegressionsCase(const fs::path& repo_root,
                             const std::string& run_id) {
  std::cout << "[CASE] audit_regressions (" << ArchName() << ")\n";
  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;

  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "audit_regressions"))
    return false;

  WriteTextFile(env.shared_dir / L"default.yaml",
                "config_version: '1.0'\n"
                "schema_list:\n"
                "  - schema: sc_alpha\n"
                "  - schema: sc_beta\n"
                "menu:\n"
                "  page_size: 5\n"
                "switcher:\n"
                "  hotkeys:\n"
                "    - Control+grave\n"
                "    - F4\n");
  WriteTextFile(env.shared_dir / L"weasel.yaml",
                "config_version: '1.0'\n"
                "global_ascii: false\n"
                "show_notifications: true\n"
                "style:\n"
                "  color_scheme: aqua\n"
                "  font_face: 'Microsoft YaHei'\n"
                "  font_point: 14\n"
                "  horizontal: true\n"
                "  inline_preedit: true\n"
                "  layout:\n"
                "    margin_x: 12\n"
                "    margin_y: 10\n"
                "    spacing: 10\n"
                "    candidate_spacing: 5\n"
                "    hilite_spacing: 4\n"
                "    hilite_padding: 2\n"
                "    border_width: 2\n"
                "    corner_radius: 4\n"
                "preset_color_schemes:\n"
                "  aqua:\n"
                "    name: Aqua\n"
                "    back_color: 0xffffff\n"
                "    text_color: 0x000000\n"
                "    hilited_back_color: 0xeeeeee\n"
                "  dark_temple:\n"
                "    name: Dark Temple\n"
                "    back_color: 0x222222\n"
                "    text_color: 0xeeeeee\n"
                "    hilited_back_color: 0x444444\n");
  WriteTextFile(env.shared_dir / L"sc_alpha.schema.yaml",
                "schema:\n"
                "  schema_id: sc_alpha\n"
                "  name: Alpha Schema\n"
                "switches:\n"
                "  - name: ascii_mode\n"
                "    reset: 0\n"
                "    states: [中文, 西文]\n"
                "engine:\n"
                "  processors:\n"
                "    - ascii_composer\n"
                "    - speller\n"
                "  segmentors:\n"
                "    - abc_segmentor\n"
                "  translators:\n"
                "    - echo_translator\n"
                "  filters:\n"
                "    - uniquifier\n"
                "custom_enum_opt: 'a|b'\n"
                "custom_cjk_opt: \"测试中文候选样式展示文案长标签编号测试项00\"\n");
  WriteTextFile(env.shared_dir / L"sc_beta.schema.yaml",
                "schema:\n"
                "  schema_id: sc_beta\n"
                "  name: Beta Schema\n"
                "switches:\n"
                "  - name: ascii_mode\n"
                "    reset: 0\n"
                "    states: [中, 英]\n"
                "engine:\n"
                "  processors:\n"
                "    - ascii_composer\n"
                "    - speller\n"
                "  segmentors:\n"
                "    - abc_segmentor\n"
                "  translators:\n"
                "    - echo_translator\n"
                "  filters:\n"
                "    - uniquifier\n");
  // Third available-but-disabled schema that uses Stage 8 symbol processor
  // with expand_key: F4 (conflicts with default switcher hotkey F4! M4).
  WriteTextFile(env.shared_dir / L"sc_gamma.schema.yaml",
                "schema:\n"
                "  schema_id: sc_gamma\n"
                "  name: Gamma Schema\n"
                "engine:\n"
                "  processors:\n"
                "    - lua_processor@*hare.symbols*P\n"
                "    - ascii_composer\n"
                "    - speller\n"
                "  segmentors:\n"
                "    - abc_segmentor\n"
                "  translators:\n"
                "    - echo_translator\n"
                "  filters:\n"
                "    - uniquifier\n"
                "hare_symbols:\n"
                "  expand_key: F4\n");
  WriteTextFile(env.user_dir / L"sc_gamma.custom.yaml",
                "patch:\n"
                "  \"hare_symbols/expand_key\": F4\n");

  RimeTraits traits = env.MakeTraits();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  RimeModule* levers_mod = rime.api->find_module("levers");
  CHECK(levers_mod != nullptr && levers_mod->get_api != nullptr);
  rime.levers = reinterpret_cast<RimeLeversApi*>(levers_mod->get_api());
  CHECK(rime.levers != nullptr);
  CHECK(rime.api->deploy_config_file("default.yaml", "config_version"));
  CHECK(rime.api->deploy_config_file("weasel.yaml", "config_version"));
  CHECK(rime.api->run_task("workspace_update"));

  auto offline_hooks = [&](const std::string& tag) {
    hare::SettingsDeploymentHooks h;
    h.maintenance = MakeOfflineMaintenanceHooks(run_id, tag);
    return h;
  };

  // --- H8: Reserved schema IDs, case-alias locking, & membership checks ---
  {
    CHECK(!hare::IsAllowedConfigTarget(
        {hare::ConfigTargetKind::kSchema, "default"}));
    CHECK(!hare::IsAllowedConfigTarget(
        {hare::ConfigTargetKind::kSchema, "DEFAULT"}));
    CHECK(!hare::IsAllowedConfigTarget(
        {hare::ConfigTargetKind::kSchema, "weasel"}));
    CHECK(!hare::IsAllowedConfigTarget(
        {hare::ConfigTargetKind::kSchema, "WeAsEl"}));
    CHECK(hare::IsAllowedConfigTarget(
        {hare::ConfigTargetKind::kSchema, "sc_alpha"}));

    // Case-alias targets MUST resolve to identical map keys in coordinator!
    hare::ConfigurationCoordinator coord;
    weasel::FileHashSnapshot fs_snap;
    fs_snap.state = weasel::FileHashState::kAbsent;
    hare::DocumentRevision r1, r2;
    CHECK(coord.IssueRevision({hare::ConfigTargetKind::kSchema, "sc_alpha"},
                              fs_snap, "", 1, &r1));
    CHECK(coord.IssueRevision({hare::ConfigTargetKind::kSchema, "SC_ALPHA"},
                              fs_snap, "", 1, &r2));
    std::string d1, d2, conf_ws;
    CHECK(coord.BeginDraft("plugins",
                           {hare::ConfigTargetKind::kSchema, "sc_alpha"},
                           r1.token, &d1));
    CHECK(coord.MarkDraftDirty(d1, true));
    CHECK(!coord.BeginDraft("general",
                            {hare::ConfigTargetKind::kSchema, "SC_ALPHA"},
                            r2.token, &d2, &conf_ws));
    CHECK(conf_ws == "plugins");

    // Unlisted & case-mismatched schema targets MUST be rejected on open/read/tx
    const auto open_unlisted = hare::OpenAdvancedDocument(
        env.user_dir, {hare::ConfigTargetKind::kSchema, "unlisted_sc"},
        rime.api);
    CHECK(!open_unlisted.ok);
    const auto open_case_alias = hare::OpenAdvancedDocument(
        env.user_dir, {hare::ConfigTargetKind::kSchema, "SC_ALPHA"}, rime.api);
    CHECK(!open_case_alias.ok);
    const auto cat_unlisted = hare::ReadDescriptorCatalog(
        rime.api, env.user_dir, env.shared_dir, "unlisted_sc");
    CHECK(!cat_unlisted.ok);
  }

  // --- H7: Lossless reordering of schema_list & switcher/hotkeys ---
  {
    const std::string orig_def =
        "patch:\n"
        "  schema_list: # keep header comment\n"
        "    # 主方案\n"
        "    - schema: sc_alpha # inline note\n"
        "      custom_note: keep\n"
        "    - schema: sc_beta\n"
        "  switcher/hotkeys:\n"
        "    # 默认热键\n"
        "    - 'Control+grave' # 反引号\n"
        "    - F4\n";
    WriteTextFile(env.user_dir / L"default.custom.yaml", orig_def);
    CHECK(rime.api->deploy_config_file("default.yaml", "config_version"));

    const auto sw_snap = hare::ReadSwitcherSettings(
        rime.api, rime.levers, env.user_dir, env.shared_dir);
    CHECK(sw_snap.ok);

    hare::SwitcherDraftChanges ch;
    ch.update_schema_list = true;
    ch.enabled_schema_ids = {"sc_beta", "sc_alpha"};
    ch.update_hotkeys = true;
    ch.hotkeys = {"F4", "Control+grave"};

    const auto plan = hare::PlanSwitcherChanges(sw_snap, orig_def, ch, rime.api,
                                                rime.levers);
    CHECK(plan.ok && plan.changed);
    CHECK(plan.proposed_yaml.find("# 主方案") != std::string::npos);
    CHECK(plan.proposed_yaml.find("custom_note: keep") != std::string::npos);
    CHECK(plan.proposed_yaml.find("# inline note") != std::string::npos);
    CHECK(plan.proposed_yaml.find("# keep header comment") != std::string::npos);
    CHECK(plan.proposed_yaml.find("# 默认热键") != std::string::npos);
    CHECK(plan.proposed_yaml.find("'Control+grave' # 反引号") !=
          std::string::npos);
    CHECK(plan.proposed_yaml.find("sc_beta") <
          plan.proposed_yaml.find("sc_alpha"));

    // Unsupported flow-with-comment sequence MUST return kUnsupportedYaml!
    const std::string bad_flow =
        "patch:\n"
        "  switcher/hotkeys: [\n"
        "    Control+grave, # ambiguous flow comment\n"
        "    F4\n"
        "  ]\n";
    hare::SwitcherDraftChanges ch_hk;
    ch_hk.update_hotkeys = true;
    ch_hk.hotkeys = {"F4", "Control+grave"};
    const auto bad_plan = hare::PlanSwitcherChanges(sw_snap, bad_flow, ch_hk,
                                                    rime.api, rime.levers);
    CHECK(!bad_plan.ok &&
          bad_plan.error_code == hare::ConfigTransactionCode::kUnsupportedYaml);
  }

  // --- M4: Newly enabling schema with Stage 8 F4 expand_key conflicts with ---
  // --- existing switcher hotkey F4 even when hotkeys are NOT edited!       ---
  {
    const auto sw_snap = hare::ReadSwitcherSettings(
        rime.api, rime.levers, env.user_dir, env.shared_dir);
    CHECK(sw_snap.ok);
    hare::SwitcherDraftChanges ch;
    ch.update_schema_list = true;
    ch.enabled_schema_ids = {"sc_alpha", "sc_beta", "sc_gamma"};
    ch.update_hotkeys = false;
    const auto plan = hare::PlanSwitcherChanges(sw_snap, "", ch, rime.api,
                                                rime.levers);
    CHECK_MSG(!plan.ok &&
                  plan.error_code ==
                      hare::ConfigTransactionCode::kValidationFailed &&
                  plan.diagnostic.find("key_conflict") != std::string::npos,
              "M4 diagnostic=" + plan.diagnostic +
                  " ok=" + (plan.ok ? "1" : "0") +
                  " s8_count=" +
                  std::to_string(sw_snap.stage8_expand_keys.size()) +
                  " hk_count=" + std::to_string(sw_snap.hotkeys.size()));
  }

  // --- H9: Staged file tamper before publish + in-lock pre_publish_verify ---
  {
    const fs::path wsl_path = env.user_dir / L"weasel.custom.yaml";
    WriteTextFile(env.user_dir / L"weasel.custom.yaml", "patch:\n  global_ascii: false\n");
    std::string sha;
    const auto snap = hare::ReadTargetFileSnapshot(wsl_path, nullptr, &sha);

    // 9A. Tamper staged file inside before_publish_lock -> MUST reject & keep
    // target file untouched!
    {
      hare::SettingsTransactionRequest req;
      req.user_dir = env.user_dir;
      req.shared_dir = env.shared_dir;
      req.target = {hare::ConfigTargetKind::kWeasel, ""};
      req.expected_snapshot = snap;
      req.expected_sha256 = sha;
      req.proposed_bytes = "patch:\n  global_ascii: true\n";
      auto hooks = offline_hooks("h9_tamper");
      hooks.faults.before_publish_lock = [&]() {
        for (const auto& entry : fs::directory_iterator(env.user_dir)) {
          const std::wstring fn = entry.path().filename().wstring();
          if (fn.rfind(L".hare-s9.weasel.custom.yaml.tmp.", 0) == 0) {
            WriteTextFile(entry.path(), "patch:\n  global_ascii: tampered\n");
          }
        }
      };
      const auto res = hare::ExecuteSettingsTransaction(req, rime.api, hooks);
      CHECK(!res.Succeeded());
      std::string after_bytes;
      hare::ReadTargetFileSnapshot(wsl_path, &after_bytes);
      CHECK(after_bytes == "patch:\n  global_ascii: false\n");
    }

    // 9B. In-lock pre_publish_verify returns false -> kConflict & target
    // untouched!
    {
      hare::SettingsTransactionRequest req;
      req.user_dir = env.user_dir;
      req.shared_dir = env.shared_dir;
      req.target = {hare::ConfigTargetKind::kWeasel, ""};
      req.expected_snapshot = snap;
      req.expected_sha256 = sha;
      req.proposed_bytes = "patch:\n  global_ascii: true\n";
      req.pre_publish_verify = [](std::string* err) {
        if (err)
          *err = "dependency_changed_in_lock";
        return false;
      };
      auto hooks = offline_hooks("h9_prepub");
      const auto res = hare::ExecuteSettingsTransaction(req, rime.api, hooks);
      CHECK(res.code == hare::ConfigTransactionCode::kConflict);
      std::string after_bytes;
      hare::ReadTargetFileSnapshot(wsl_path, &after_bytes);
      CHECK(after_bytes == "patch:\n  global_ascii: false\n");
    }
  }

  // --- H10 (Backup sync_dir isolation) + M6 (EndMaintenance fail on rollback)
  {
    const fs::path wsl_path = env.user_dir / L"weasel.custom.yaml";
    std::string sha;
    const auto snap = hare::ReadTargetFileSnapshot(wsl_path, nullptr, &sha);

    // 10A. Backup dir overlaps configured_sync_dir -> kBackupFailed!
    {
      hare::SettingsTransactionRequest req;
      req.user_dir = env.user_dir;
      req.shared_dir = env.shared_dir;
      req.target = {hare::ConfigTargetKind::kWeasel, ""};
      req.expected_snapshot = snap;
      req.expected_sha256 = sha;
      req.proposed_bytes = "patch:\n  global_ascii: true\n";
      auto hooks = offline_hooks("h10_sync_overlap");
      hooks.configured_sync_dir = env.user_dir / L".hare-settings";
      const auto res = hare::ExecuteSettingsTransaction(req, rime.api, hooks);
      CHECK(res.code == hare::ConfigTransactionCode::kBackupFailed);
    }

    // 10B. Reparse-point `.hare-settings` junction -> kBackupFailed!
    {
      const fs::path rep_user = env.root / L"h10_reparse_user";
      const fs::path rep_dst = env.root / L"h10_reparse_dst";
      fs::create_directories(rep_user);
      fs::create_directories(rep_dst);
      WriteTextFile(rep_user / L"weasel.custom.yaml",
                    "patch:\n  global_ascii: false\n");
      const fs::path junc = rep_user / L".hare-settings";
      const std::wstring mk_cmd = L"cmd.exe /c mklink /J \"" + junc.wstring() +
                                  L"\" \"" + rep_dst.wstring() + L"\" >nul 2>&1";
      STARTUPINFOW si{};
      si.cb = sizeof(si);
      PROCESS_INFORMATION pi{};
      std::vector<wchar_t> buf(mk_cmd.begin(), mk_cmd.end());
      buf.push_back(L'\0');
      if (::CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE,
                           CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        ::WaitForSingleObject(pi.hProcess, 10000u);
        ::CloseHandle(pi.hThread);
        ::CloseHandle(pi.hProcess);
      }
      const DWORD jattrs = ::GetFileAttributesW(junc.c_str());
      CHECK(jattrs != INVALID_FILE_ATTRIBUTES &&
            (jattrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0);

      std::string rsha;
      const auto rsnap = hare::ReadTargetFileSnapshot(
          rep_user / L"weasel.custom.yaml", nullptr, &rsha);
      hare::SettingsTransactionRequest req;
      req.user_dir = rep_user;
      req.shared_dir = env.shared_dir;
      req.target = {hare::ConfigTargetKind::kWeasel, ""};
      req.expected_snapshot = rsnap;
      req.expected_sha256 = rsha;
      req.proposed_bytes = "patch:\n  global_ascii: true\n";
      const auto res = hare::ExecuteSettingsTransaction(
          req, rime.api, offline_hooks("h10_reparse"));
      CHECK(res.code == hare::ConfigTransactionCode::kBackupFailed);
    }

    // M6. Rollback succeeds, but EndMaintenance fails -> preserves
    // kDeployFailedRolledBack AND sets reload_failed == true!
    {
      hare::SettingsTransactionRequest req;
      req.user_dir = env.user_dir;
      req.shared_dir = env.shared_dir;
      req.target = {hare::ConfigTargetKind::kWeasel, ""};
      req.expected_snapshot = snap;
      req.expected_sha256 = sha;
      req.proposed_bytes = "patch:\n  global_ascii: true\n";
      auto hooks = offline_hooks("m6_rb_endmaint");
      hooks.maintenance.start_maintenance = []() {
        return hare::MaintenanceAcquireStatus::kRunningOk;
      };
      hooks.maintenance.end_maintenance = []() { return false; };
      hooks.faults.fail_deploy = true;
      const auto res = hare::ExecuteSettingsTransaction(req, rime.api, hooks);
      CHECK(res.code == hare::ConfigTransactionCode::kDeployFailedRolledBack);
      CHECK(res.rolled_back && res.reload_failed);
    }
  }

  // --- M3: Mixed CRLF/LF file protection in AdvancedSettings ---
  {
    const fs::path wsl_path = env.user_dir / L"weasel.custom.yaml";
    const std::string mixed_orig =
        "patch:\r\n  global_ascii: false\n  show_notifications: true\r\n";
    WriteTextFile(env.user_dir / L"weasel.custom.yaml", mixed_orig);
    const auto opened = hare::OpenAdvancedDocument(
        env.user_dir, {hare::ConfigTargetKind::kWeasel, ""}, rime.api);
    CHECK(opened.ok && opened.eol == "mixed");

    // Normalizing mixed EOL without acknowledgement -> kValidationFailed!
    hare::AdvancedTextApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.target = {hare::ConfigTargetKind::kWeasel, ""};
    req.expected_snapshot = opened.file_snapshot;
    req.expected_sha256 = opened.sha256;
    req.proposed_bytes =
        "patch:\n  global_ascii: true\n  show_notifications: true\n";
    req.confirm_mixed_eol_normalization = false;
    const auto r_reject = hare::ExecuteAdvancedTextApplyTransaction(
        req, rime.api, offline_hooks("m3_reject"));
    CHECK(r_reject.code == hare::ConfigTransactionCode::kValidationFailed);

    // Explicit acknowledgement -> kOk / kSavedPendingReload!
    req.confirm_mixed_eol_normalization = true;
    const auto r_ack = hare::ExecuteAdvancedTextApplyTransaction(
        req, rime.api, offline_hooks("m3_ack"));
    CHECK(r_ack.Succeeded());
  }

  // --- H1, H2, H3, H4, H5, H6, H10 (recovery lock), M7, M8, M10, M11 ---
  {
    hare::ConfigurationCoordinator coord;
    std::vector<std::pair<std::wstring, hare::SkinFields>> sent;
    auto sink = [&](const std::wstring& m) {
      std::wstring v;
      hare::SkinFields f;
      if (hare::ParseSkinMessageStrict(m, &v, &f))
        sent.emplace_back(v, f);
    };
    auto find_last = [&](const std::wstring& verb) -> hare::SkinFields {
      for (auto it = sent.rbegin(); it != sent.rend(); ++it) {
        if (it->first == verb)
          return it->second;
      }
      return {};
    };

    // Prepare AppearancePanelController + GeneralPanelController +
    // PluginPanelController sharing the same ConfigurationCoordinator!
    hare::AppearancePanelHostCallbacks ap_cb;
    ap_cb.resolve_target_dir = [&]() {
      hare::UserDirectoryResolution r;
      r.error = hare::UserDirectoryError::kNone;
      r.path = env.user_dir;
      return r;
    };
    ap_cb.shared_dir = env.shared_dir;
    ap_cb.post_message = sink;
    ap_cb.synchronous_workers_for_test = true;
    ap_cb.read_appearance_settings = [&]() {
      return hare::ReadAppearanceSettings(rime.api, env.user_dir,
                                          env.shared_dir);
    };
    ap_cb.apply_appearance = [&](const hare::AppearanceApplyRequest& req) {
      return hare::ExecuteAppearanceApplyTransaction(
          req, rime.api, offline_hooks("ap_seq"));
    };
    hare::AppearancePanelController ap_ctrl(std::move(ap_cb), &coord);

    hare::GeneralPanelHostCallbacks gn_cb;
    gn_cb.resolve_target_dir = [&]() {
      hare::UserDirectoryResolution r;
      r.error = hare::UserDirectoryError::kNone;
      r.path = env.user_dir;
      return r;
    };
    gn_cb.shared_dir = env.shared_dir;
    gn_cb.post_message = sink;
    gn_cb.synchronous_workers_for_test = true;
    gn_cb.read_descriptors = [&](const std::string& sid) {
      return hare::ReadDescriptorCatalog(rime.api, env.user_dir, env.shared_dir,
                                         sid);
    };
    gn_cb.apply_general = [&](const hare::GeneralApplyRequest& req) {
      return hare::ExecuteGeneralApplyTransaction(req, rime.api,
                                                  offline_hooks("gn_seq"));
    };
    gn_cb.open_text_document = [&](const hare::ConfigTarget& t) {
      return hare::OpenAdvancedDocument(env.user_dir, t, rime.api);
    };
    gn_cb.validate_text = [&](std::string_view p, std::string_view o,
                              const hare::ConfigTarget& t) {
      return hare::ValidateAdvancedTextDraft(p, o, t, rime.api);
    };
    gn_cb.apply_text = [&](const hare::AdvancedTextApplyRequest& req) {
      return hare::ExecuteAdvancedTextApplyTransaction(
          req, rime.api, offline_hooks("txt_seq"));
    };
    hare::GeneralPanelController gn_ctrl(std::move(gn_cb), &coord);

    hare::PluginPanelHostCallbacks pl_cb;
    pl_cb.resolve_target_dir = [&]() {
      hare::UserDirectoryResolution r;
      r.error = hare::UserDirectoryError::kNone;
      r.path = env.user_dir;
      return r;
    };
    pl_cb.shared_dir = env.shared_dir;
    pl_cb.post_message = sink;
    pl_cb.synchronous_workers_for_test = true;
    pl_cb.read_schema_catalog = [&]() {
      return hare::ReadSchemaCatalog(rime.api, env.user_dir, env.shared_dir);
    };
    hare::PluginPanelController pl_ctrl(std::move(pl_cb), &coord);

    // M8: Write contributed descriptors:
    //  1) '|' and '=' in enum choices
    //  2) 1,500+ raw UTF-8 bytes of Chinese Unicode enum choices (> 4,096
    //     percent-encoded wire chars, MUST fall back to "__detail__"!)
    std::string m8_yaml =
        "schema_version: 1\n"
        "schema_id: sc_alpha\n"
        "settings:\n"
        "  - id: pipe_eq_enum\n"
        "    path: custom_enum_opt\n"
        "    type: enum\n"
        "    label: 含特殊字符枚举\n"
        "    choices: ['a|b', 'c=d']\n"
        "  - id: long_cjk_enum\n"
        "    path: custom_cjk_opt\n"
        "    type: enum\n"
        "    label: 超长中文枚举选项\n"
        "    choices:\n";
    for (int ci = 0; ci < 14; ++ci) {
      // Each choice = 19 CJK chars (57 UTF-8 bytes) + 2 ASCII digits = 59 bytes.
      // 14 choices * 2 (choice=label) = ~1,652 raw UTF-8 bytes, ~4,900 encoded
      // wire chars (> 4,096 limit!).
      char num_buf[8];
      std::snprintf(num_buf, sizeof(num_buf), "%02d", ci);
      m8_yaml +=
          "      - \"测试中文候选样式展示文案长标签编号测试项" +
          std::string(num_buf) + "\"\n";
    }
    WriteTextFile(env.user_dir / L"hare-settings.yaml", m8_yaml);

    // M10: config.select in Plugins updates coordinator selected schema ->
    // general.list with omitted schema picks up sc_beta!
    sent.clear();
    CHECK(pl_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"config.select", {{L"request", L"1"}, {L"schema", L"sc_beta"}})));
    CHECK(coord.SelectedSchemaId() == "sc_beta");
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.list", {{L"request", L"2"}, {L"refresh", L"1"}})));
    CHECK(find_last(L"general.list")[L"schemaId"] == L"sc_beta");

    // Switch back to sc_alpha and verify M8 structured enum choices in detail,
    // escaped dom, AND > 4,096 percent-encoded wire length fallback to __detail__!
    auto check_raw_wire_fields_bounded = [&](const std::wstring& verb_filter) {
      for (const auto& entry : sent) {
        if (entry.first != verb_filter)
          continue;
        const std::wstring raw_msg =
            hare::EncodeSkinMessage(entry.first, entry.second);
        const size_t sep0 = raw_msg.find(hare::kSkinWireSeparator);
        size_t pos = sep0;
        while (pos != std::wstring::npos) {
          const size_t next = raw_msg.find(hare::kSkinWireSeparator, pos + 1);
          const std::wstring kv =
              (next == std::wstring::npos)
                  ? raw_msg.substr(pos + 1)
                  : raw_msg.substr(pos + 1, next - pos - 1);
          const size_t eq = kv.find(L'=');
          if (eq != std::wstring::npos) {
            CHECK(kv.size() - eq - 1 <= 4096u);
          }
          pos = next;
        }
      }
    };

    sent.clear();
    CHECK(pl_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"config.select", {{L"request", L"3"}, {L"schema", L"sc_alpha"}})));
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.list",
        {{L"request", L"4"}, {L"group", L"方案扩展"}, {L"refresh", L"1"}})));
    check_raw_wire_fields_bounded(L"general.list");
    auto gl = find_last(L"general.list");
    CHECK(gl[L"ok"] == L"1");
    CHECK(gl[L"item0_dom"].find(L"a%7Cb") != std::wstring::npos);
    CHECK(gl[L"item0_dom"].find(L"c%3Dd") != std::wstring::npos);
    CHECK(gl[L"item1_id"] == L"schema:sc_alpha:long_cjk_enum");
    CHECK(gl[L"item1_dom"] == L"__detail__");
    const std::wstring rev_sc = gl[L"revSchema"];
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.detail",
        {{L"request", L"5"},
         {L"revision", rev_sc},
         {L"item", L"schema:sc_alpha:pipe_eq_enum"}})));
    auto gd = find_last(L"general.detail");
    CHECK(gd[L"ok"] == L"1" && gd[L"choiceCount"] == L"2" &&
          gd[L"c0_v"] == L"a|b" && gd[L"c1_v"] == L"c=d");

    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.detail",
        {{L"request", L"6"},
         {L"revision", rev_sc},
         {L"item", L"schema:sc_alpha:long_cjk_enum"}})));
    check_raw_wire_fields_bounded(L"general.detail");
    auto gd_cjk = find_last(L"general.detail");
    CHECK(gd_cjk[L"ok"] == L"1" && gd_cjk[L"domain"] == L"__detail__" &&
          gd_cjk[L"choiceCount"] == L"14" &&
          gd_cjk[L"c0_v"] == L"测试中文候选样式展示文案长标签编号测试项00" &&
          gd_cjk[L"c13_v"] == L"测试中文候选样式展示文案长标签编号测试项13");

    // M7 + M11: Verify nav.plugins.symbols focus_item == plugins-symbols-enabled
    // AND exact alias outranks plain label substring!
    const auto full_cat = hare::ReadDescriptorCatalog(
        rime.api, env.user_dir, env.shared_dir, "sc_alpha");
    bool found_sym_nav = false;
    for (const auto& d : full_cat.descriptors) {
      if (d.id == "nav.plugins.symbols") {
        found_sym_nav = true;
        CHECK(d.focus_item == "plugins-symbols-enabled");
      }
    }
    CHECK(found_sym_nav);

    hare::SettingDescriptor d_sub;
    d_sub.id = "sub_item";
    d_sub.label = "测试候选窗口行为";  // substring "候选"
    hare::SettingDescriptor d_alias;
    d_alias.id = "alias_item";
    d_alias.label = "每页数量";
    d_alias.keywords = {"候选"};  // exact alias "候选"
    const std::vector<hare::SettingDescriptor> m11_catalog = {d_sub, d_alias};
    const auto ranked =
        hare::SearchSettingDescriptors(m11_catalog, "候选");
    CHECK(ranked.size() == 2u && ranked[0].descriptor->id == "alias_item" &&
          ranked[0].score > ranked[1].score);

    // H4 + H3 + H5: Edit Appearance -> read General & Advanced read-only ->
    // Save Appearance #1 -> Immediately Save Appearance #2 without reloading!
    sent.clear();
    CHECK(ap_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"appearance.read", {{L"request", L"10"}, {L"refresh", L"1"}})));
    const std::string ap_rev1 = ap_ctrl.LatestRevision();
    CHECK(!ap_rev1.empty());

    sent.clear();
    CHECK(ap_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"appearance.begin",
        {{L"request", L"11"},
         {L"revision", hare::ConfigurationCoordinator::AsciiToWide(ap_rev1)}})));
    auto ap_draft_msg = find_last(L"config.draft");
    CHECK(ap_draft_msg[L"ok"] == L"1" &&
          ap_draft_msg[L"workspace"] == L"appearance");
    const std::string ap_dft1 = ap_ctrl.ActiveDraftToken();

    CHECK(ap_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"appearance.set",
        {{L"request", L"12"},
         {L"draft", hare::ConfigurationCoordinator::AsciiToWide(ap_dft1)},
         {L"item", L"font_point"},
         {L"value", L"16"}})));
    CHECK(find_last(L"config.updated")[L"workspace"] == L"appearance");
    CHECK(ap_ctrl.HasDirtyDraft());

    // Read-only browse General & Advanced on the SAME weasel.custom.yaml!
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.list", {{L"request", L"13"}, {L"refresh", L"1"}})));
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.open", {{L"request", L"14"}, {L"target", L"weasel"}})));

    // H6: Redeploy-style InvalidateCache(preserve_dirty_drafts=true) MUST keep
    // Appearance's active dirty draft intact!
    ap_ctrl.InvalidateCache(/*preserve_dirty_drafts=*/true);
    CHECK(ap_ctrl.HasDirtyDraft());

    // H4: Appearance save #1 MUST STILL SUCCEED despite read-only browsing!
    sent.clear();
    CHECK(ap_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"appearance.apply",
        {{L"request", L"15"},
         {L"draft", hare::ConfigurationCoordinator::AsciiToWide(ap_dft1)},
         {L"revision", hare::ConfigurationCoordinator::AsciiToWide(ap_rev1)},
         {L"confirm", L"1"}})));
    auto ap_res1 = find_last(L"config.result");
    CHECK(ap_res1[L"ok"] == L"1");
    const std::string ap_rev2 = ap_ctrl.LatestRevision();
    CHECK(!ap_rev2.empty() && ap_rev2 != ap_rev1);

    // H3: Immediate second edit & save in Appearance WITHOUT reloading!
    sent.clear();
    CHECK(ap_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"appearance.begin",
        {{L"request", L"16"},
         {L"revision", hare::ConfigurationCoordinator::AsciiToWide(ap_rev2)}})));
    CHECK(find_last(L"config.draft")[L"ok"] == L"1");
    const std::string ap_dft2 = ap_ctrl.ActiveDraftToken();
    CHECK(ap_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"appearance.set",
        {{L"request", L"17"},
         {L"draft", hare::ConfigurationCoordinator::AsciiToWide(ap_dft2)},
         {L"item", L"font_point"},
         {L"value", L"18"}})));
    sent.clear();
    CHECK(ap_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"appearance.apply",
        {{L"request", L"18"},
         {L"draft", hare::ConfigurationCoordinator::AsciiToWide(ap_dft2)},
         {L"revision", hare::ConfigurationCoordinator::AsciiToWide(ap_rev2)},
         {L"confirm", L"1"}})));
    CHECK(find_last(L"config.result")[L"ok"] == L"1");

    // H3: Two consecutive saves in GeneralPanelController WITHOUT reloading!
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.list", {{L"request", L"19"}, {L"refresh", L"1"}})));
    const std::string gn_rev1 =
        gn_ctrl.LatestRevisionFor({hare::ConfigTargetKind::kWeasel, ""});
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.begin",
        {{L"request", L"20"},
         {L"target", L"weasel"},
         {L"revision", hare::ConfigurationCoordinator::AsciiToWide(gn_rev1)}})));
    const std::string gn_dft1 = gn_ctrl.ActiveGeneralDraftToken();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.set",
        {{L"request", L"21"},
         {L"draft", hare::ConfigurationCoordinator::AsciiToWide(gn_dft1)},
         {L"item", L"weasel.global_ascii"},
         {L"value", L"true"}})));
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.apply",
        {{L"request", L"22"},
         {L"draft", hare::ConfigurationCoordinator::AsciiToWide(gn_dft1)},
         {L"revision", hare::ConfigurationCoordinator::AsciiToWide(gn_rev1)},
         {L"confirm", L"1"}})));
    auto gn_res1 = find_last(L"config.result");
    CHECK(gn_res1[L"ok"] == L"1");
    const std::string gn_rev2 =
        gn_ctrl.LatestRevisionFor({hare::ConfigTargetKind::kWeasel, ""});
    CHECK(!gn_rev2.empty() && gn_rev2 != gn_rev1);

    // Second save immediately using gn_rev2 (without general.list reload)!
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.begin",
        {{L"request", L"23"},
         {L"target", L"weasel"},
         {L"revision", hare::ConfigurationCoordinator::AsciiToWide(gn_rev2)}})));
    const std::string gn_dft2 = gn_ctrl.ActiveGeneralDraftToken();
    CHECK(!gn_dft2.empty());

    // H6: ImportPanelController MUST block commit when Stage 9 has dirty draft!
    {
      const fs::path imp_src = env.root / L"h6_imp_src";
      fs::create_directories(imp_src);
      WriteTextFile(imp_src / L"custom_phrase.txt", "abc\tabc\t1\n");
      hare::ImportPanelHostCallbacks imp_cb;
      imp_cb.resolve_target_dir = [&]() {
        hare::UserDirectoryResolution r;
        r.error = hare::UserDirectoryError::kNone;
        r.path = env.user_dir;
        return r;
      };
      imp_cb.shared_dir = env.shared_dir;
      imp_cb.post_message = sink;
      imp_cb.synchronous_workers_for_test = true;
      imp_cb.pick_import_folder = [&](fs::path* out_p) {
        *out_p = imp_src;
        return true;
      };
      imp_cb.post_ui_task = [](std::function<void()> fn) {
        fn();
        return true;
      };
      imp_cb.check_dirty_config_drafts = [&](const hare::ImportPlan&) {
        return gn_ctrl.HasDirtyDraft() ? std::string("general") : std::string();
      };
      hare::ImportPanelController imp_ctrl(std::move(imp_cb));
      // Mark gn_ctrl dirty first!
      CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"general.set",
          {{L"request", L"24"},
           {L"draft", hare::ConfigurationCoordinator::AsciiToWide(gn_dft2)},
           {L"item", L"weasel.global_ascii"},
           {L"value", L"false"}})));
      CHECK(gn_ctrl.HasDirtyDraft());

      sent.clear();
      CHECK(imp_ctrl.HandleMessage(
          hare::EncodeSkinMessage(L"import.pick", {{L"request", L"100"}})));
      const std::wstring src_tok = find_last(L"import.source")[L"source"];
      CHECK(!src_tok.empty());
      sent.clear();
      CHECK(imp_ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"import.scan", {{L"request", L"101"},
                           {L"source", src_tok},
                           {L"categories", L"config"},
                           {L"conflict", L"replace"}})));
      const std::wstring plan_id = find_last(L"import.plan")[L"plan"];
      CHECK(!plan_id.empty());
      sent.clear();
      CHECK(imp_ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"import.commit", {{L"request", L"102"},
                             {L"plan", plan_id},
                             {L"confirm", L"1"},
                             {L"trustLua", L"0"}})));
      auto imp_res = find_last(L"import.result");
      CHECK(imp_res[L"ok"] == L"0" &&
            imp_res[L"code"] == L"import_config_draft_dirty");
      imp_ctrl.Shutdown();
    }

    // Complete second GeneralPanel save!
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.apply",
        {{L"request", L"25"},
         {L"draft", hare::ConfigurationCoordinator::AsciiToWide(gn_dft2)},
         {L"revision", hare::ConfigurationCoordinator::AsciiToWide(gn_rev2)},
         {L"confirm", L"1"}})));
    CHECK(find_last(L"config.result")[L"ok"] == L"1");

    // --- H6 (target-scoped): Applying/invalidating weasel.custom.yaml (e.g.
    // Skin apply/clear) MUST preserve an active default.custom.yaml draft in
    // GeneralPanel AND keep it submittable! ---
    {
      sent.clear();
      CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"general.list", {{L"request", L"26"}, {L"refresh", L"1"}})));
      const std::string def_rev =
          gn_ctrl.LatestRevisionFor({hare::ConfigTargetKind::kDefault, ""});
      CHECK(!def_rev.empty());
      CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"general.begin",
          {{L"request", L"27"},
           {L"target", L"default"},
           {L"revision",
            hare::ConfigurationCoordinator::AsciiToWide(def_rev)}})));
      const std::string def_dft = gn_ctrl.ActiveGeneralDraftToken();
      CHECK(!def_dft.empty());
      CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"general.set",
          {{L"request", L"28"},
           {L"draft", hare::ConfigurationCoordinator::AsciiToWide(def_dft)},
           {L"item", L"default.fold_options"},
           {L"value", L"true"}})));
      CHECK(gn_ctrl.HasDirtyDraft());

      // Simulate Skin apply/clear mutating weasel.custom.yaml ONLY!
      const hare::ConfigTarget weasel_t{hare::ConfigTargetKind::kWeasel, ""};
      coord.InvalidateTarget(weasel_t);
      gn_ctrl.InvalidateCache(/*preserve_dirty_drafts=*/true, weasel_t);

      // Active default.custom.yaml draft MUST survive and submit cleanly!
      CHECK(gn_ctrl.HasDirtyDraft());
      CHECK(gn_ctrl.ActiveGeneralDraftToken() == def_dft);
      CHECK(gn_ctrl.LatestRevisionFor(weasel_t).empty());
      CHECK(gn_ctrl.LatestRevisionFor({hare::ConfigTargetKind::kDefault, ""}) ==
            def_rev);

      sent.clear();
      CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"general.apply",
          {{L"request", L"29"},
           {L"draft", hare::ConfigurationCoordinator::AsciiToWide(def_dft)},
           {L"revision", hare::ConfigurationCoordinator::AsciiToWide(def_rev)},
           {L"confirm", L"1"}})));
      CHECK(find_last(L"config.result")[L"ok"] == L"1");
    }

    // Also verify Advanced Text dirty draft on default.custom.yaml survives
    // target-scoped weasel.custom.yaml invalidation!
    {
      sent.clear();
      CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"text.open", {{L"request", L"290"}, {L"target", L"default"}})));
      auto td_def = find_last(L"text.document");
      CHECK(td_def[L"ok"] == L"1");
      const std::wstring d_tok = td_def[L"document"];
      const std::wstring d_rev = td_def[L"revision"];
      CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"text.dirty", {{L"request", L"291"},
                          {L"document", d_tok},
                          {L"revision", d_rev},
                          {L"dirty", L"1"}})));
      CHECK(gn_ctrl.HasDirtyDraft());
      const hare::ConfigTarget weasel_t{hare::ConfigTargetKind::kWeasel, ""};
      coord.InvalidateTarget(weasel_t);
      gn_ctrl.InvalidateCache(/*preserve_dirty_drafts=*/true, weasel_t);
      CHECK(gn_ctrl.HasDirtyDraft());
      CHECK(gn_ctrl.ActiveDocumentToken() ==
            hare::ConfigurationCoordinator::WideToUtf8(d_tok));
      // Cleanly clear before next sub-test
      CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"text.dirty", {{L"request", L"292"},
                          {L"document", d_tok},
                          {L"revision", d_rev},
                          {L"dirty", L"0"}})));
      CHECK(!gn_ctrl.HasDirtyDraft());
    }

    // --- H1: Advanced editor dirty-on-edit before upload & cancel-preservation
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.open", {{L"request", L"30"}, {L"target", L"weasel"}})));
    auto td = find_last(L"text.document");
    CHECK(td[L"ok"] == L"1");
    const std::wstring doc_tok = td[L"document"];
    const std::wstring doc_rev = td[L"revision"];
    CHECK(!gn_ctrl.HasDirtyDraft());

    // First edit immediately notifies native dirty ownership (BEFORE upload!)
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.dirty", {{L"request", L"31"},
                        {L"document", doc_tok},
                        {L"revision", doc_rev},
                        {L"dirty", L"1"}})));
    CHECK(find_last(L"config.draft")[L"ok"] == L"1" &&
          find_last(L"config.draft")[L"workspace"] == L"advanced");
    CHECK(gn_ctrl.HasDirtyDraft());

    // Validation-only upload + text.cancel MUST preserve HasDirtyDraft() == true!
    const std::string body = "patch:\n  global_ascii: true\n";
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.begin", {{L"request", L"32"},
                        {L"document", doc_tok},
                        {L"revision", doc_rev},
                        {L"bytes", std::to_wstring(body.size())}})));
    const std::wstring up_tok = find_last(L"text.upload")[L"upload"];
    CHECK(!up_tok.empty());
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.cancel", {{L"request", L"33"}, {L"upload", up_tok}})));
    CHECK(gn_ctrl.HasDirtyDraft());

    // --- H2: External conflict does NOT advance writable revision! ---
    const std::string ext_disk = "patch:\n  global_ascii: true\n  # external edit\n";
    WriteTextFile(env.user_dir / L"weasel.custom.yaml", ext_disk);
    const std::string user_draft = "patch:\n  global_ascii: false\n  # user draft\n";
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.begin", {{L"request", L"34"},
                        {L"document", doc_tok},
                        {L"revision", doc_rev},
                        {L"bytes", std::to_wstring(user_draft.size())}})));
    const std::wstring up2 = find_last(L"text.upload")[L"upload"];
    const std::string b64 = hare::EncodeBase64Url(
        reinterpret_cast<const uint8_t*>(user_draft.data()), user_draft.size());
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.part",
        {{L"request", L"35"},
         {L"upload", up2},
         {L"offset", L"0"},
         {L"data", hare::ConfigurationCoordinator::AsciiToWide(b64)}})));
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.validate", {{L"request", L"36"}, {L"upload", up2}})));
    const std::wstring val2 = find_last(L"text.validation")[L"validation"];
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.apply", {{L"request", L"37"},
                        {L"upload", up2},
                        {L"revision", doc_rev},
                        {L"validation", val2},
                        {L"confirm", L"1"}})));
    auto conf_res = find_last(L"config.result");
    CHECK(conf_res[L"ok"] == L"0" && conf_res[L"code"] == L"conflict");
    // Must NOT return a new writable revision on conflict!
    CHECK(conf_res[L"revision"].empty());
    // Immediate retry with old revision MUST fail with conflict & preserve external content!
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.begin", {{L"request", L"38"},
                        {L"document", doc_tok},
                        {L"revision", doc_rev},
                        {L"bytes", std::to_wstring(user_draft.size())}})));
    CHECK(find_last(L"text.upload")[L"ok"] == L"0" &&
          find_last(L"text.upload")[L"code"] == L"conflict");
    std::string disk_after_conflict;
    hare::ReadTargetFileSnapshot(env.user_dir / L"weasel.custom.yaml",
                                 &disk_after_conflict);
    CHECK(disk_after_conflict == ext_disk);

    // --- H10: Persistent per-target recovery_required lock ---
    const hare::ConfigTarget wsl_t{hare::ConfigTargetKind::kWeasel, ""};
    coord.MarkRecoveryRequired(wsl_t, L"D:\\backup\\test");
    CHECK(coord.IsRecoveryRequired(wsl_t));
    // Re-open without reconcile=1 keeps editable=0 and blocks writes!
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.open", {{L"request", L"39"}, {L"target", L"weasel"}})));
    auto rec_doc = find_last(L"text.document");
    CHECK(rec_doc[L"ok"] == L"1" && rec_doc[L"recoveryRequired"] == L"1" &&
          rec_doc[L"editable"] == L"0");
    // Appearance begin is ALSO blocked while recovery_required is active!
    sent.clear();
    CHECK(ap_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"appearance.read", {{L"request", L"40"}, {L"refresh", L"1"}})));
    sent.clear();
    CHECK(ap_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"appearance.begin",
        {{L"request", L"41"},
         {L"revision",
          hare::ConfigurationCoordinator::AsciiToWide(ap_ctrl.LatestRevision())}})));
    CHECK(find_last(L"config.draft")[L"ok"] == L"0" &&
          find_last(L"config.draft")[L"code"] == L"recovery_required");
    // Explicit reconcile=1 clears the recovery lock!
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.open", {{L"request", L"42"},
                       {L"target", L"weasel"},
                       {L"reconcile", L"1"}})));
    CHECK(!coord.IsRecoveryRequired(wsl_t));
    CHECK(find_last(L"text.document")[L"editable"] == L"1");

    ap_ctrl.Shutdown();
    gn_ctrl.Shutdown();
    pl_ctrl.Shutdown();
  }

  // --- Real-librime engine hotkey event test (Control+grave & F4) ---
  {
    WriteTextFile(env.user_dir / L"default.custom.yaml",
                  "patch:\n"
                  "  switcher/hotkeys:\n"
                  "    - Control+grave\n"
                  "    - F4\n");
    const auto rep = hare::ExecuteWorkspaceRedeploy(
        env.user_dir, env.shared_dir, rime.api, offline_hooks("redep_hk"));
    CHECK(rep.Succeeded());

    rime.api->finalize();
    rime.api->setup(&traits);
    rime.api->initialize(&traits);
    const RimeSessionId sid = rime.api->create_session();
    CHECK(sid != 0);

    // Send F4 (XK_F4 = 0xffc1, mask = 0) -> switcher handles hotkey (True)!
    CHECK(rime.api->process_key(sid, 0xffc1, 0) != False);
    // Close switcher with Escape (XK_Escape = 0xff1b)
    rime.api->process_key(sid, 0xff1b, 0);
    // Send Control+grave (XK_grave = 0x0060, ControlMask = 1 << 2 = 4) -> True!
    CHECK(rime.api->process_key(sid, 0x0060, 4) != False);
    rime.api->process_key(sid, 0xff1b, 0);

    rime.api->destroy_session(sid);
    rime.api->finalize();
  }

  std::cout << "[PASS] audit_regressions\n";
  return true;
}

// ============================================================================
// Case 11: Final Stage 9 Sign-Off Audit Gaps Regression Suite
// Covers all 11 targeted review items:
//   H2, H6, H7, H8, H9, H10, M1, M10, M4, M5, M7
// ============================================================================
bool RunFinalSignoffGapsCase(const fs::path& repo_root,
                             const std::string& run_id) {
  std::cout << "[CASE] final_signoff_gaps (" << ArchName() << ")\n";
  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;
  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "final_signoff_gaps"))
    return false;

  const fs::path data_dir = repo_root / L"output" / L"data";
  std::error_code ec;
  for (const wchar_t* f :
       {L"weasel.yaml", L"default.yaml", L"punctuation.yaml",
        L"key_bindings.yaml", L"symbols.yaml"}) {
    if (fs::exists(data_dir / f, ec)) {
      CHECK(fs::copy_file(data_dir / f, env.shared_dir / f,
                          fs::copy_options::overwrite_existing, ec));
    }
  }
  if (fs::exists(data_dir / L"lua", ec)) {
    fs::copy(data_dir / L"lua", env.shared_dir / L"lua",
             fs::copy_options::recursive | fs::copy_options::overwrite_existing,
             ec);
  }

  auto make_schema = [](const std::string& id, const std::string& name,
                        const std::string& extra = {}) {
    return "schema:\n"
           "  schema_id: " +
           id +
           "\n"
           "  name: " +
           name +
           "\n"
           "switches:\n"
           "  - name: ascii_mode\n"
           "    states: [中文, 西文]\n"
           "    reset: 0\n"
           "engine:\n"
           "  processors:\n"
           "    - ascii_composer\n"
           "    - speller\n"
           "  segmentors:\n"
           "    - abc_segmentor\n"
           "  translators:\n"
           "    - echo_translator\n" +
           extra;
  };

  WriteTextFile(env.shared_dir / L"sc_alpha.schema.yaml",
                make_schema("sc_alpha", "Alpha方案",
                            "custom_opts:\n"
                            "  flag: false\n"));
  WriteTextFile(env.shared_dir / L"sc_beta.schema.yaml",
                "schema:\n"
                "  schema_id: sc_beta\n"
                "  name: Beta方案\n"
                "switches:\n"
                "  - name: ascii_mode\n"
                "    states: [中文, 西文]\n"
                "    reset: 0\n"
                "  - name: beta_only_switch\n"
                "    states: [乙关, 乙开]\n"
                "    reset: 0\n"
                "engine:\n"
                "  processors:\n"
                "    - ascii_composer\n"
                "    - speller\n"
                "  segmentors:\n"
                "    - abc_segmentor\n"
                "  translators:\n"
                "    - echo_translator\n");
  // Stale schema that will be compiled once and then removed from schema_list
  // (leaving stale build/sc_stale.schema.yaml on disk for H8!).
  WriteTextFile(env.shared_dir / L"sc_stale.schema.yaml",
                make_schema("sc_stale", "Stale方案"));
  // Uncompiled schema with explicit base hare_symbols/expand_key: F7 (M4).
  WriteTextFile(
      env.shared_dir / L"sc_uncompiled.schema.yaml",
      "schema:\n"
      "  schema_id: sc_uncompiled\n"
      "  name: 未编译方案\n"
      "hare_symbols:\n"
      "  expand_key: F7\n"
      "engine:\n"
      "  processors:\n"
      "    - ascii_composer\n"
      "    - lua_processor@*hare.symbols*P\n"
      "  segmentors:\n"
      "    - abc_segmentor\n"
      "  translators:\n"
      "    - echo_translator\n");

  WriteTextFile(env.user_dir / L"default.custom.yaml",
                "patch:\n"
                "  schema_list:\n"
                "    - schema: sc_alpha\n"
                "    - schema: sc_beta\n"
                "    - schema: sc_stale\n");
  {
    const auto t = fs::last_write_time(env.user_dir / L"default.custom.yaml", ec);
    if (!ec) {
      fs::last_write_time(env.user_dir / L"default.custom.yaml",
                          t - std::chrono::seconds(10), ec);
    }
  }
  WriteTextFile(env.user_dir / L"weasel.custom.yaml",
                "patch:\n"
                "  \"style/color_scheme\": aqua\n");

  RimeTraits traits = env.MakeTraits();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  CHECK(rime.api->deploy_config_file("default.yaml", "config_version"));
  CHECK(rime.api->deploy_config_file("weasel.yaml", "config_version"));
  CHECK(rime.api->run_task("workspace_update"));
  // Confirm stale build artifact exists for sc_stale, then remove sc_stale from
  // enabled schema_list while leaving build/sc_stale.schema.yaml on disk!
  CHECK(fs::exists(env.user_dir / L"build" / L"sc_stale.schema.yaml"));
  WriteTextFile(env.user_dir / L"default.custom.yaml",
                "patch:\n"
                "  schema_list:\n"
                "    - schema: sc_alpha\n"
                "    - schema: sc_beta\n");
  {
    const auto t = fs::last_write_time(env.user_dir / L"default.custom.yaml", ec);
    if (!ec) {
      fs::last_write_time(env.user_dir / L"default.custom.yaml",
                          t - std::chrono::seconds(5), ec);
    }
  }
  CHECK(rime.api->deploy_config_file("default.yaml", "config_version"));
  CHECK(rime.api->run_task("workspace_update"));
  CHECK(fs::exists(env.user_dir / L"build" / L"sc_stale.schema.yaml"));
  CHECK(!fs::exists(env.user_dir / L"build" / L"sc_uncompiled.schema.yaml"));

  RimeLeversApi* levers = nullptr;
  if (RIME_PROVIDED(rime.api, find_module)) {
    if (RimeModule* m = rime.api->find_module("levers")) {
      levers = reinterpret_cast<RimeLeversApi*>(m->get_api());
    }
  }
  CHECK(levers != nullptr);

  auto offline_hooks = [&](const char* tag) {
    hare::SettingsDeploymentHooks h;
    h.maintenance = MakeOfflineMaintenanceHooks(run_id, tag);
    return h;
  };

  // --------------------------------------------------------------------------
  // 1. H7: Unowned comments / blank-line-separated gaps in replaced sequences
  // --------------------------------------------------------------------------
  {
    const std::string with_between_gap =
        "patch:\n"
        "  schema_list:\n"
        "    - schema: sc_alpha\n"
        "\n"
        "    # standalone unowned comment between items\n"
        "\n"
        "    - schema: sc_beta\n";
    std::string raw;
    bool supported = true;
    std::string diag;
    CHECK(!hare::BuildLosslessSequencePatchYaml(
        with_between_gap, "schema_list", {"sc_beta", "sc_alpha"}, true, &raw,
        &supported, &diag));
    CHECK(!supported);

    const std::string with_leading_gap =
        "patch:\n"
        "  switcher/hotkeys:\n"
        "    # standalone leading comment\n"
        "\n"
        "    - Control+grave\n"
        "    - F4\n";
    supported = true;
    CHECK(!hare::BuildLosslessSequencePatchYaml(
        with_leading_gap, "switcher/hotkeys", {"F4", "Control+grave"}, false,
        &raw, &supported, &diag));
    CHECK(!supported);

    // Adjacent comment directly above an item (no blank line) IS owned and kept!
    const std::string with_owned_comment =
        "patch:\n"
        "  schema_list:\n"
        "    # primary schema\n"
        "    - schema: sc_alpha\n"
        "    # secondary schema\n"
        "    - schema: sc_beta\n";
    supported = false;
    CHECK(hare::BuildLosslessSequencePatchYaml(
        with_owned_comment, "schema_list", {"sc_beta", "sc_alpha"}, true, &raw,
        &supported, &diag));
    CHECK(supported && raw.find("# primary schema") != std::string::npos &&
          raw.find("# secondary schema") != std::string::npos);

    // Verify PlanSwitcherChanges refuses with kUnsupportedYaml & preserves file.
    const auto sw_snap = hare::ReadSwitcherSettings(rime.api, levers,
                                                    env.user_dir, env.shared_dir);
    CHECK(sw_snap.ok);
    hare::SwitcherDraftChanges ch;
    ch.update_schema_list = true;
    ch.enabled_schema_ids = {"sc_beta", "sc_alpha"};
    const auto plan = hare::PlanSwitcherChanges(sw_snap, with_between_gap, ch,
                                                rime.api, levers);
    CHECK(!plan.ok &&
          plan.error_code == hare::ConfigTransactionCode::kUnsupportedYaml);

    // H7: Updating an inline flow sequence MUST replace ONLY `[...]` inclusive
    // and preserve any trailing inline comment after `]` verbatim!
    const std::string flow_with_trailing_comment =
        "patch:\n"
        "  schema_list: [{schema: sc_alpha}, {schema: sc_beta}] # 保留此注释\n";
    supported = false;
    raw.clear();
    CHECK(hare::BuildLosslessSequencePatchYaml(
        flow_with_trailing_comment, "schema_list", {"sc_beta", "sc_alpha"},
        true, &raw, &supported, &diag));
    CHECK(supported);
    hare::PatchPlan flow_plan;
    flow_plan.target_kind = hare::ConfigTargetKind::kDefault;
    flow_plan.ops.push_back(hare::PatchOp::SetPatchRawYaml("schema_list", raw));
    const auto flow_res =
        hare::PatchCustomYaml(flow_with_trailing_comment, flow_plan, rime.api);
    CHECK_MSG(flow_res.status == hare::PatchStatus::kOk, flow_res.diagnostic);
    CHECK_MSG(
        flow_res.patched_yaml ==
            "patch:\n"
            "  schema_list: [{schema: sc_beta}, {schema: sc_alpha}] # 保留此注释\n",
        flow_res.patched_yaml);
  }

  // --------------------------------------------------------------------------
  // 2. H8: Strict fresh catalog membership enforcement (no stale-artifact or
  //        format-only fallback bypass!)
  // --------------------------------------------------------------------------
  {
    // Stale compiled build/sc_stale.schema.yaml exists, yet sc_stale is NOT
    // enabled: ReadPluginSettings, OpenAdvancedDocument, ReadDescriptorCatalog,
    // and PluginPanelController MUST ALL reject it!
    const auto stale_plug = hare::ReadPluginSettings(
        rime.api, env.user_dir, env.shared_dir, "sc_stale");
    CHECK(!stale_plug.ok && stale_plug.code == "schema_not_enabled");

    const auto stale_adv = hare::OpenAdvancedDocument(
        env.user_dir, {hare::ConfigTargetKind::kSchema, "sc_stale"}, rime.api);
    CHECK(!stale_adv.ok);

    // Null RimeApi must NEVER bypass schema membership!
    const auto null_rime_adv = hare::OpenAdvancedDocument(
        env.user_dir, {hare::ConfigTargetKind::kSchema, "sc_alpha"}, nullptr);
    CHECK(!null_rime_adv.ok);

    const auto stale_desc = hare::ReadDescriptorCatalog(
        rime.api, env.user_dir, env.shared_dir, "sc_stale");
    CHECK(!stale_desc.ok);

    // Catalog enumeration failure must NEVER fall back to format-only check!
    RimeApi failing_catalog_api = *rime.api;
    failing_catalog_api.get_schema_list = [](RimeSchemaList*) -> Bool {
      return False;
    };
    const auto fail_enum_desc = hare::ReadDescriptorCatalog(
        &failing_catalog_api, env.user_dir, env.shared_dir, "sc_alpha");
    CHECK(!fail_enum_desc.ok && fail_enum_desc.code == "schema_list_failed");

    const auto fail_enum_plug = hare::ReadPluginSettings(
        &failing_catalog_api, env.user_dir, env.shared_dir, "sc_alpha");
    CHECK(!fail_enum_plug.ok && fail_enum_plug.code == "schema_not_enabled");

    // PluginPanelController before config.schemas has ever been called!
    std::vector<std::pair<std::wstring, hare::SkinFields>> pl_msgs;
    hare::PluginPanelHostCallbacks pl_cb;
    pl_cb.shared_dir = env.shared_dir;
    pl_cb.synchronous_workers_for_test = true;
    pl_cb.post_message = [&](const std::wstring& raw) {
      std::wstring v;
      hare::SkinFields f;
      hare::ParseSkinMessageStrict(raw, &v, &f);
      pl_msgs.emplace_back(v, f);
    };
    pl_cb.read_schema_catalog = [&]() {
      return hare::ReadSchemaCatalog(rime.api, env.user_dir, env.shared_dir);
    };
    pl_cb.read_plugins = [&](const std::string& sid) {
      return hare::ReadPluginSettings(rime.api, env.user_dir, env.shared_dir,
                                      sid);
    };
    hare::PluginPanelController pl_ctrl(std::move(pl_cb));
    // Direct plugins.read without prior config.schemas -> rejected for sc_stale!
    CHECK(pl_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"plugins.read", {{L"request", L"1"}, {L"schema", L"sc_stale"}})));
    CHECK(!pl_msgs.empty() && pl_msgs.back().first == L"plugins.state" &&
          pl_msgs.back().second[L"ok"] == L"0" &&
          pl_msgs.back().second[L"code"] == L"schema_not_enabled");
    // Direct config.select without prior config.schemas -> rejected for sc_stale!
    pl_msgs.clear();
    CHECK(pl_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"config.select", {{L"request", L"2"}, {L"schema", L"sc_stale"}})));
    CHECK(!pl_msgs.empty() && pl_msgs.back().first == L"config.selected" &&
          pl_msgs.back().second[L"ok"] == L"0" &&
          pl_msgs.back().second[L"code"] == L"schema_not_enabled");
    pl_ctrl.Shutdown();
  }

  // --------------------------------------------------------------------------
  // 3. M4: Uncompiled schema base <schema>.schema.yaml expand_key + custom overlay
  // --------------------------------------------------------------------------
  {
    const auto sw_base = hare::ReadSwitcherSettings(
        rime.api, levers, env.user_dir, env.shared_dir);
    CHECK(sw_base.ok);
    // Base sc_uncompiled.schema.yaml declares F7 -> MUST NOT default to F8!
    auto it_f7 = sw_base.stage8_expand_keys.find("F7");
    CHECK(it_f7 != sw_base.stage8_expand_keys.end() &&
          std::find(it_f7->second.begin(), it_f7->second.end(),
                    "sc_uncompiled") != it_f7->second.end());
    auto it_f8 = sw_base.stage8_expand_keys.find("F8");
    CHECK(it_f8 == sw_base.stage8_expand_keys.end() ||
          std::find(it_f8->second.begin(), it_f8->second.end(),
                    "sc_uncompiled") == it_f8->second.end());

    // Enabling sc_uncompiled while hotkey is F7 MUST fail with key_conflict!
    hare::SwitcherDraftChanges ch_f7;
    ch_f7.update_schema_list = true;
    ch_f7.enabled_schema_ids = {"sc_alpha", "sc_beta", "sc_uncompiled"};
    ch_f7.update_hotkeys = true;
    ch_f7.hotkeys = {"F7"};
    const auto p_f7 = hare::PlanSwitcherChanges(
        sw_base, ReadTextFile(env.user_dir / L"default.custom.yaml"), ch_f7,
        rime.api, levers);
    CHECK(!p_f7.ok &&
          p_f7.diagnostic.find("key_conflict") != std::string::npos);

    // Override expand_key to F9 in sc_uncompiled.custom.yaml -> F7 now allowed,
    // F9 now conflicts!
    WriteTextFile(env.user_dir / L"sc_uncompiled.custom.yaml",
                  "patch:\n"
                  "  \"hare_symbols/expand_key\": F9\n");
    const auto sw_ovr = hare::ReadSwitcherSettings(
        rime.api, levers, env.user_dir, env.shared_dir);
    CHECK(sw_ovr.ok);
    auto it_f9 = sw_ovr.stage8_expand_keys.find("F9");
    CHECK(it_f9 != sw_ovr.stage8_expand_keys.end() &&
          std::find(it_f9->second.begin(), it_f9->second.end(),
                    "sc_uncompiled") != it_f9->second.end());
    const auto p_f7_ok = hare::PlanSwitcherChanges(
        sw_ovr, ReadTextFile(env.user_dir / L"default.custom.yaml"), ch_f7,
        rime.api, levers);
    CHECK_MSG(p_f7_ok.ok, p_f7_ok.diagnostic);
    hare::SwitcherDraftChanges ch_f9 = ch_f7;
    ch_f9.hotkeys = {"F9"};
    const auto p_f9_bad = hare::PlanSwitcherChanges(
        sw_ovr, ReadTextFile(env.user_dir / L"default.custom.yaml"), ch_f9,
        rime.api, levers);
    CHECK(!p_f9_bad.ok &&
          p_f9_bad.diagnostic.find("key_conflict") != std::string::npos);

    // H9: SwitcherSettings in-lock verification MUST catch stage8_expand_keys
    // drift (e.g. F9 -> F7 conflicting with switcher/hotkeys) occurring while
    // waiting for the maintenance lock!
    {
      const std::string def_before =
          ReadTextFile(env.user_dir / L"default.custom.yaml");
      hare::SwitcherApplyRequest sreq;
      sreq.user_dir = env.user_dir;
      sreq.shared_dir = env.shared_dir;
      sreq.expected_default_snapshot = sw_ovr.default_custom_snapshot;
      sreq.expected_default_sha256 = sw_ovr.default_custom_sha256;
      sreq.expected_dependency_fingerprint = sw_ovr.dependency_fingerprint;
      sreq.changes = ch_f7;  // enables sc_uncompiled + sets hotkeys=["F7"]
      auto h = offline_hooks("h9_switcher_s8_drift");
      h.faults.before_publish_lock = [&]() {
        WriteTextFile(env.user_dir / L"sc_uncompiled.custom.yaml",
                      "patch:\n"
                      "  \"hare_symbols/expand_key\": F7\n");
      };
      const auto sres = hare::ExecuteSwitcherApplyTransaction(
          sreq, rime.api, levers, h);
      CHECK_MSG(sres.code == hare::ConfigTransactionCode::kConflict,
                sres.diagnostic);
      CHECK(ReadTextFile(env.user_dir / L"default.custom.yaml") == def_before);
    }
  }

  // --------------------------------------------------------------------------
  // 4. H9: True streaming CNG SHA-256 (>128 KiB multi-chunk) + mandatory
  //        transaction-layer in-lock re-verification + domain callbacks
  // --------------------------------------------------------------------------
  {
    // 4A. Streaming CNG SHA-256 across 3+ chunks (200 KiB > 128 KiB)
    std::string big_data(200u * 1024u + 37u, '\0');
    for (size_t i = 0; i < big_data.size(); ++i) {
      big_data[i] = static_cast<char>((i * 131u + 17u) & 0xFFu);
    }
    const fs::path big_path = env.temp_dir / L"streaming_sha_test.bin";
    CHECK(WriteTextFile(big_path, big_data));
    std::string mem_sha;
    CHECK(hare::ComputeSha256HexString(big_data, &mem_sha));
    std::string stream_sha;
    const auto big_snap = hare::ReadTargetFileSnapshot(
        big_path, nullptr, &stream_sha, 512u * 1024u);
    CHECK(big_snap.state == weasel::FileHashState::kPresent);
    CHECK_MSG(stream_sha == mem_sha,
              "stream=" + stream_sha + " mem=" + mem_sha);
    CHECK(big_snap.hash == weasel::ComputeContentHash64(big_data));

    // 4B. AdvancedSettings in-lock source schema drift detection
    {
      const hare::ConfigTarget sc_t{hare::ConfigTargetKind::kSchema, "sc_alpha"};
      const auto adv_snap =
          hare::OpenAdvancedDocument(env.user_dir, sc_t, rime.api);
      CHECK(adv_snap.ok);
      hare::AdvancedTextApplyRequest areq;
      areq.user_dir = env.user_dir;
      areq.shared_dir = env.shared_dir;
      areq.target = sc_t;
      areq.expected_snapshot = adv_snap.file_snapshot;
      areq.expected_sha256 = adv_snap.sha256;
      areq.proposed_bytes = "patch:\n  \"menu/page_size\": 6\n";
      const std::string orig_src =
          ReadTextFile(env.shared_dir / L"sc_alpha.schema.yaml");
      auto h = offline_hooks("h9_adv");
      h.faults.before_publish_lock = [&]() {
        WriteTextFile(env.shared_dir / L"sc_alpha.schema.yaml",
                      orig_src + "\n# drifted while waiting for lock\n");
      };
      const auto ares =
          hare::ExecuteAdvancedTextApplyTransaction(areq, rime.api, h);
      WriteTextFile(env.shared_dir / L"sc_alpha.schema.yaml", orig_src);
      CHECK_MSG(ares.code == hare::ConfigTransactionCode::kConflict,
                ares.diagnostic);
    }

    // 4C. SettingsDescriptors in-lock contributed hare-settings.yaml drift
    {
      const fs::path contrib_file =
          env.user_dir / L"hare-settings" / L"sc_alpha" / L"hare-settings.yaml";
      const std::string orig_contrib =
          "schema_version: 1\n"
          "schema_id: sc_alpha\n"
          "settings:\n"
          "  - id: opt_flag\n"
          "    group: 测试扩展\n"
          "    path: custom_opts/flag\n"
          "    type: bool\n"
          "    label: 标志位\n";
      WriteTextFile(contrib_file, orig_contrib);
      const auto cat = hare::ReadDescriptorCatalog(
          rime.api, env.user_dir, env.shared_dir, "sc_alpha");
      CHECK(cat.ok);
      hare::GeneralApplyRequest greq;
      greq.user_dir = env.user_dir;
      greq.shared_dir = env.shared_dir;
      greq.target = {hare::ConfigTargetKind::kSchema, "sc_alpha"};
      greq.expected_snapshot = cat.schema_custom_snapshot;
      greq.expected_sha256 = cat.schema_custom_sha256;
      greq.overrides["schema:sc_alpha:opt_flag"] = "true";
      auto h = offline_hooks("h9_desc");
      h.faults.before_publish_lock = [&]() {
        WriteTextFile(contrib_file, orig_contrib + "\n# changed in lock\n");
      };
      const auto gres =
          hare::ExecuteGeneralApplyTransaction(greq, rime.api, h);
      CHECK_MSG(gres.code == hare::ConfigTransactionCode::kConflict,
                gres.diagnostic);
    }

    // 4D. AppearanceSettings in-lock base weasel.yaml drift detection
    {
      const auto ap_snap =
          hare::ReadAppearanceSettings(rime.api, env.user_dir, env.shared_dir);
      CHECK(ap_snap.ok);
      hare::AppearanceApplyRequest apreq;
      apreq.user_dir = env.user_dir;
      apreq.shared_dir = env.shared_dir;
      apreq.expected_custom_snapshot = ap_snap.weasel_custom_snapshot;
      apreq.expected_custom_sha256 = ap_snap.weasel_custom_sha256;
      apreq.overrides["border"] = "4";
      const std::string orig_shared_weasel =
          ReadTextFile(env.shared_dir / L"weasel.yaml");
      auto h = offline_hooks("h9_ap");
      h.faults.before_publish_lock = [&]() {
        WriteTextFile(env.shared_dir / L"weasel.yaml",
                      orig_shared_weasel + "\n# drifted base weasel\n");
      };
      const auto apres =
          hare::ExecuteAppearanceApplyTransaction(apreq, rime.api, h);
      WriteTextFile(env.shared_dir / L"weasel.yaml", orig_shared_weasel);
      CHECK_MSG(apres.code == hare::ConfigTransactionCode::kConflict,
                apres.diagnostic);
    }

    // 4E. Transaction-layer unconditional schema membership check in lock
    //     (even when caller supplies NO pre_publish_verify callback!)
    {
      static RimeApi* g_real_api = nullptr;
      static bool g_hide_schemas = false;
      g_real_api = rime.api;
      g_hide_schemas = false;
      RimeApi wrapped = *rime.api;
      wrapped.get_schema_list = [](RimeSchemaList* list) -> Bool {
        if (g_hide_schemas)
          return False;
        return g_real_api->get_schema_list(list);
      };
      const hare::ConfigTarget sc_t{hare::ConfigTargetKind::kSchema, "sc_alpha"};
      std::string orig_sha;
      const auto orig_snap = hare::ReadTargetFileSnapshot(
          hare::ResolveConfigTargetPath(env.user_dir, sc_t), nullptr, &orig_sha);
      hare::SettingsTransactionRequest tx;
      tx.user_dir = env.user_dir;
      tx.shared_dir = env.shared_dir;
      tx.target = sc_t;
      tx.expected_snapshot = orig_snap;
      tx.expected_sha256 = orig_sha;
      tx.proposed_bytes = "patch:\n  \"menu/page_size\": 7\n";
      auto h = offline_hooks("h9_tx_uncond");
      h.faults.before_publish_lock = [&]() { g_hide_schemas = true; };
      const auto tx_res = hare::ExecuteSettingsTransaction(tx, &wrapped, h);
      g_hide_schemas = false;
      CHECK_MSG(tx_res.code == hare::ConfigTransactionCode::kConflict,
                tx_res.diagnostic);
    }
  }

  // --------------------------------------------------------------------------
  // 5. M5: Post-deploy readback verification for patched sequences & order
  // --------------------------------------------------------------------------
  {
    const hare::ConfigTarget def_t{hare::ConfigTargetKind::kDefault, ""};
    const auto open_def =
        hare::OpenAdvancedDocument(env.user_dir, def_t, rime.api);
    CHECK(open_def.ok);
    const std::string reordered_yaml =
        "patch:\n"
        "  schema_list:\n"
        "    - schema: sc_beta\n"
        "    - schema: sc_alpha\n"
        "  switcher/hotkeys:\n"
        "    - F4\n"
        "    - Control+grave\n";

    // First, simulate stale compiled build (deploy_config_file / run_task
    // return True without recompiling, so compiled build/default.yaml still has
    // old order [sc_alpha, sc_beta]!) -> M5 MUST fail & roll back!
    {
      RimeApi stale_api = *rime.api;
      stale_api.deploy_config_file = [](const char*, const char*) -> Bool {
        return True;
      };
      stale_api.run_task = [](const char*) -> Bool { return True; };

      hare::AdvancedTextApplyRequest req;
      req.user_dir = env.user_dir;
      req.shared_dir = env.shared_dir;
      req.target = def_t;
      req.expected_snapshot = open_def.file_snapshot;
      req.expected_sha256 = open_def.sha256;
      req.proposed_bytes = reordered_yaml;
      const auto res = hare::ExecuteAdvancedTextApplyTransaction(
          req, &stale_api, offline_hooks("m5_stale"));
      CHECK_MSG(res.code == hare::ConfigTransactionCode::kDeployFailedRolledBack,
                res.diagnostic);
      CHECK(res.rolled_back);
      // Original default.custom.yaml order preserved after rollback!
      const std::string after_rb =
          ReadTextFile(env.user_dir / L"default.custom.yaml");
      CHECK(after_rb.find("sc_alpha") < after_rb.find("sc_beta"));
    }

    // Real librime deploy with matching sequence order -> succeeds!
    {
      const auto open_def2 =
          hare::OpenAdvancedDocument(env.user_dir, def_t, rime.api);
      CHECK(open_def2.ok);
      hare::AdvancedTextApplyRequest req;
      req.user_dir = env.user_dir;
      req.shared_dir = env.shared_dir;
      req.target = def_t;
      req.expected_snapshot = open_def2.file_snapshot;
      req.expected_sha256 = open_def2.sha256;
      req.proposed_bytes = reordered_yaml;
      const auto res = hare::ExecuteAdvancedTextApplyTransaction(
          req, rime.api, offline_hooks("m5_real"));
      CHECK_MSG(res.Succeeded(), res.diagnostic);
    }
  }

  // --------------------------------------------------------------------------
  // 6. H2: Post-release external modification after publish is detected and
  //        prevents binding caller text / issuing writable revision!
  // --------------------------------------------------------------------------
  {
    hare::ConfigurationCoordinator coord;
    std::vector<std::pair<std::wstring, hare::SkinFields>> sent;
    auto sink = [&](const std::wstring& raw) {
      std::wstring v;
      hare::SkinFields f;
      hare::ParseSkinMessageStrict(raw, &v, &f);
      sent.emplace_back(v, f);
    };
    auto find_last = [&](const wchar_t* verb) -> hare::SkinFields {
      for (auto it = sent.rbegin(); it != sent.rend(); ++it) {
        if (it->first == verb)
          return it->second;
      }
      return {};
    };

    const std::string ext_after_publish =
        "patch:\n  \"style/color_scheme\": ink\n  # external post-publish edit\n";
    bool inject_post_release = false;

    hare::GeneralPanelHostCallbacks gn_cb;
    gn_cb.resolve_target_dir = [&]() {
      hare::UserDirectoryResolution r;
      r.error = hare::UserDirectoryError::kNone;
      r.path = env.user_dir;
      return r;
    };
    gn_cb.shared_dir = env.shared_dir;
    gn_cb.post_message = sink;
    gn_cb.synchronous_workers_for_test = true;
    gn_cb.read_descriptors = [&](const std::string& sid) {
      return hare::ReadDescriptorCatalog(rime.api, env.user_dir, env.shared_dir,
                                         sid);
    };
    gn_cb.apply_general = [&](const hare::GeneralApplyRequest& req) {
      auto h = offline_hooks("h2_gn");
      if (inject_post_release) {
        h.faults.after_maintenance_release = [&]() {
          WriteTextFile(env.user_dir / L"weasel.custom.yaml", ext_after_publish);
        };
      }
      return hare::ExecuteGeneralApplyTransaction(req, rime.api, h);
    };
    gn_cb.open_text_document = [&](const hare::ConfigTarget& t) {
      return hare::OpenAdvancedDocument(env.user_dir, t, rime.api);
    };
    gn_cb.validate_text = [&](std::string_view p, std::string_view o,
                              const hare::ConfigTarget& t) {
      return hare::ValidateAdvancedTextDraft(p, o, t, rime.api);
    };
    gn_cb.apply_text = [&](const hare::AdvancedTextApplyRequest& req) {
      auto h = offline_hooks("h2_txt");
      if (inject_post_release) {
        h.faults.after_maintenance_release = [&]() {
          WriteTextFile(env.user_dir / L"weasel.custom.yaml", ext_after_publish);
        };
      }
      return hare::ExecuteAdvancedTextApplyTransaction(req, rime.api, h);
    };
    hare::GeneralPanelController gn_ctrl(std::move(gn_cb), &coord);

    // 6A. Advanced text apply with post-release external modification
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.open", {{L"request", L"10"}, {L"target", L"weasel"}})));
    auto td = find_last(L"text.document");
    CHECK(td[L"ok"] == L"1");
    const std::wstring dtok = td[L"document"];
    const std::wstring drev = td[L"revision"];
    const std::string user_body = "patch:\n  \"style/color_scheme\": azure\n";
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.begin", {{L"request", L"11"},
                        {L"document", dtok},
                        {L"revision", drev},
                        {L"target", L"weasel"},
                        {L"bytes", std::to_wstring(user_body.size())}})));
    const std::wstring utok = find_last(L"text.upload")[L"upload"];
    CHECK(!utok.empty());
    const std::string ub64 = hare::EncodeBase64Url(
        reinterpret_cast<const uint8_t*>(user_body.data()), user_body.size());
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.part",
        {{L"request", L"12"},
         {L"upload", utok},
         {L"offset", L"0"},
         {L"data", hare::ConfigurationCoordinator::AsciiToWide(ub64)}})));
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.validate", {{L"request", L"13"}, {L"upload", utok}})));
    const std::wstring vtok = find_last(L"text.validation")[L"validation"];
    CHECK(!vtok.empty());

    inject_post_release = true;
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.apply", {{L"request", L"14"},
                        {L"upload", utok},
                        {L"revision", drev},
                        {L"validation", vtok},
                        {L"target", L"weasel"},
                        {L"confirm", L"1"}})));
    inject_post_release = false;
    auto res_h2 = find_last(L"config.result");
    CHECK(res_h2[L"ok"] == L"1");
    CHECK(res_h2[L"postPublishConflict"] == L"1");
    // MUST NOT issue a writable revision for the external post-publish snapshot!
    CHECK(res_h2[L"revision"].empty());
    CHECK(gn_ctrl.LatestRevisionFor({hare::ConfigTargetKind::kWeasel, ""})
              .empty());
    // Attempting to save again without reload MUST fail with conflict!
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.begin", {{L"request", L"15"},
                        {L"document", dtok},
                        {L"revision", drev},
                        {L"target", L"weasel"},
                        {L"bytes", std::to_wstring(user_body.size())}})));
    CHECK(find_last(L"text.upload")[L"ok"] == L"0" &&
          find_last(L"text.upload")[L"code"] == L"conflict");
    CHECK(ReadTextFile(env.user_dir / L"weasel.custom.yaml") ==
          ext_after_publish);

    // ------------------------------------------------------------------------
    // 7. H10: Single-target reconcileTarget for general.list
    // ------------------------------------------------------------------------
    const hare::ConfigTarget t_def{hare::ConfigTargetKind::kDefault, ""};
    const hare::ConfigTarget t_wsl{hare::ConfigTargetKind::kWeasel, ""};
    const hare::ConfigTarget t_sc{hare::ConfigTargetKind::kSchema, "sc_alpha"};
    coord.MarkRecoveryRequired(t_def, L"D:\\bak\\def");
    coord.MarkRecoveryRequired(t_wsl, L"D:\\bak\\wsl");
    coord.MarkRecoveryRequired(t_sc, L"D:\\bak\\sc");
    CHECK(coord.IsRecoveryRequired(t_def) && coord.IsRecoveryRequired(t_wsl) &&
          coord.IsRecoveryRequired(t_sc));

    // reconcile=1 WITHOUT reconcileTarget MUST be rejected!
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.list",
        {{L"request", L"20"}, {L"schema", L"sc_alpha"}, {L"reconcile", L"1"}})));
    CHECK(find_last(L"general.list")[L"ok"] == L"0" &&
          find_last(L"general.list")[L"code"] == L"validation_failed");
    CHECK(coord.IsRecoveryRequired(t_def) && coord.IsRecoveryRequired(t_wsl) &&
          coord.IsRecoveryRequired(t_sc));

    // reconcile=1 with reconcileTarget=weasel clears ONLY weasel!
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.list", {{L"request", L"21"},
                          {L"schema", L"sc_alpha"},
                          {L"reconcile", L"1"},
                          {L"reconcileTarget", L"weasel"}})));
    auto gl_wsl = find_last(L"general.list");
    CHECK(gl_wsl[L"ok"] == L"1");
    CHECK(!coord.IsRecoveryRequired(t_wsl));
    CHECK(coord.IsRecoveryRequired(t_def));
    CHECK(coord.IsRecoveryRequired(t_sc));
    CHECK(gl_wsl[L"recoveryTargets"] == L"default|schema:sc_alpha");

    // reconcileTarget=schema:sc_alpha clears ONLY sc_alpha, keeping default locked!
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.list", {{L"request", L"22"},
                          {L"schema", L"sc_alpha"},
                          {L"reconcile", L"1"},
                          {L"reconcileTarget", L"schema:sc_alpha"}})));
    auto gl_sc = find_last(L"general.list");
    CHECK(gl_sc[L"ok"] == L"1");
    CHECK(!coord.IsRecoveryRequired(t_sc));
    CHECK(coord.IsRecoveryRequired(t_def));
    CHECK(gl_sc[L"recoveryTargets"] == L"default");
    coord.ClearRecoveryRequired(t_def);

    // ------------------------------------------------------------------------
    // 8. M1: GeneralPanel rejects text.begin/text.apply target/schema mismatch
    // ------------------------------------------------------------------------
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.open", {{L"request", L"30"},
                       {L"target", L"schema"},
                       {L"schema", L"sc_alpha"}})));
    auto sc_doc = find_last(L"text.document");
    CHECK(sc_doc[L"ok"] == L"1" && sc_doc[L"target"] == L"schema" &&
          sc_doc[L"schema"] == L"sc_alpha");
    const std::wstring sc_dtok = sc_doc[L"document"];
    const std::wstring sc_drev = sc_doc[L"revision"];
    const std::string sc_body = "patch:\n  \"menu/page_size\": 6\n";

    // text.begin claiming sc_beta against sc_alpha's docToken -> REJECTED!
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.begin", {{L"request", L"31"},
                        {L"document", sc_dtok},
                        {L"revision", sc_drev},
                        {L"target", L"schema"},
                        {L"schema", L"sc_beta"},
                        {L"bytes", std::to_wstring(sc_body.size())}})));
    CHECK(find_last(L"text.upload")[L"ok"] == L"0" &&
          find_last(L"text.upload")[L"code"] == L"conflict");

    // Valid begin/part/validate for sc_alpha, then text.apply claiming sc_beta -> REJECTED!
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.begin", {{L"request", L"32"},
                        {L"document", sc_dtok},
                        {L"revision", sc_drev},
                        {L"target", L"schema"},
                        {L"schema", L"sc_alpha"},
                        {L"bytes", std::to_wstring(sc_body.size())}})));
    const std::wstring sc_utok = find_last(L"text.upload")[L"upload"];
    CHECK(!sc_utok.empty());
    const std::string sc_b64 = hare::EncodeBase64Url(
        reinterpret_cast<const uint8_t*>(sc_body.data()), sc_body.size());
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.part",
        {{L"request", L"33"},
         {L"upload", sc_utok},
         {L"offset", L"0"},
         {L"data", hare::ConfigurationCoordinator::AsciiToWide(sc_b64)}})));
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.validate", {{L"request", L"34"}, {L"upload", sc_utok}})));
    const std::wstring sc_vtok = find_last(L"text.validation")[L"validation"];
    CHECK(!sc_vtok.empty());
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.apply", {{L"request", L"35"},
                        {L"upload", sc_utok},
                        {L"revision", sc_drev},
                        {L"validation", sc_vtok},
                        {L"target", L"schema"},
                        {L"schema", L"sc_beta"},
                        {L"confirm", L"1"}})));
    CHECK(find_last(L"config.result")[L"ok"] == L"0" &&
          find_last(L"config.result")[L"code"] == L"conflict");
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"text.cancel", {{L"request", L"350"}, {L"upload", sc_utok}})));

    // ------------------------------------------------------------------------
    // 8B. M10: general.search with schema=sc_beta reloads sc_beta's catalog
    //          instead of searching stale sc_alpha catalog & snapping back!
    // ------------------------------------------------------------------------
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.list", {{L"request", L"36"},
                          {L"schema", L"sc_alpha"},
                          {L"refresh", L"1"}})));
    CHECK(find_last(L"general.list")[L"ok"] == L"1" &&
          find_last(L"general.list")[L"schemaId"] == L"sc_alpha");

    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.search", {{L"request", L"37"},
                            {L"schema", L"sc_beta"},
                            {L"query", L"beta_only_switch"}})));
    auto gs_beta = find_last(L"general.search");
    CHECK(gs_beta[L"ok"] == L"1");
    CHECK_MSG(gs_beta[L"schemaId"] == L"sc_beta",
              WideToUtf8(gs_beta[L"schemaId"]));
    CHECK(gs_beta[L"count"] == L"1");
    CHECK(gs_beta[L"item0_id"].find(L"switch:sc_beta:") != std::wstring::npos);

    // Searching with unenabled schema sc_stale MUST be rejected!
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.search", {{L"request", L"38"},
                            {L"schema", L"sc_stale"},
                            {L"query", L"ascii"}})));
    CHECK(find_last(L"general.search")[L"ok"] == L"0");

    // ------------------------------------------------------------------------
    // 8C. M10: Active dirty general draft MUST NOT be silently dropped by
    //          cross-schema general.search or general.list; original draft
    //          remains intact and applies cleanly to disk!
    // ------------------------------------------------------------------------
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.list", {{L"request", L"39"},
                          {L"schema", L"sc_alpha"},
                          {L"refresh", L"1"}})));
    CHECK(find_last(L"general.list")[L"ok"] == L"1" &&
          find_last(L"general.list")[L"schemaId"] == L"sc_alpha");
    const std::string m10_rev_wsl =
        gn_ctrl.LatestRevisionFor({hare::ConfigTargetKind::kWeasel, ""});
    CHECK(!m10_rev_wsl.empty());

    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.begin",
        {{L"request", L"40"},
         {L"target", L"weasel"},
         {L"revision",
          hare::ConfigurationCoordinator::AsciiToWide(m10_rev_wsl)}})));
    CHECK(find_last(L"config.draft")[L"ok"] == L"1");
    const std::string m10_dft = gn_ctrl.ActiveGeneralDraftToken();
    CHECK(!m10_dft.empty());

    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.set",
        {{L"request", L"41"},
         {L"draft", hare::ConfigurationCoordinator::AsciiToWide(m10_dft)},
         {L"item", L"weasel.global_ascii"},
         {L"value", L"true"}})));
    CHECK(find_last(L"config.updated")[L"ok"] == L"1");
    CHECK(gn_ctrl.HasDirtyDraft());

    // Simulate cross-tab selection switching coordinator's selected schema to sc_beta.
    coord.SetSelectedSchemaId("sc_beta");

    // 1) general.search for sc_beta MUST be rejected without clearing draft!
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.search", {{L"request", L"42"},
                            {L"schema", L"sc_beta"},
                            {L"query", L"beta_only_switch"}})));
    auto gs_conflict = find_last(L"general.search");
    CHECK(gs_conflict[L"ok"] == L"0" && gs_conflict[L"code"] == L"draft_conflict");
    CHECK(gn_ctrl.HasDirtyDraft());
    CHECK(gn_ctrl.ActiveGeneralDraftToken() == m10_dft);

    // 2) general.list for sc_beta MUST be rejected without clearing draft!
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.list", {{L"request", L"43"}, {L"schema", L"sc_beta"}})));
    auto gl_conflict = find_last(L"general.list");
    CHECK(gl_conflict[L"ok"] == L"0" && gl_conflict[L"code"] == L"draft_conflict");
    CHECK(gn_ctrl.HasDirtyDraft());
    CHECK(gn_ctrl.ActiveGeneralDraftToken() == m10_dft);

    // 3) general.list force refresh while dirty (without reconcile) MUST be rejected!
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.list", {{L"request", L"44"},
                          {L"schema", L"sc_alpha"},
                          {L"refresh", L"1"}})));
    CHECK(find_last(L"general.list")[L"ok"] == L"0" &&
          find_last(L"general.list")[L"code"] == L"draft_conflict");
    CHECK(gn_ctrl.ActiveGeneralDraftToken() == m10_dft);

    // 4) Searching on the active dirty draft's own schema sc_alpha STILL works
    //    and preserves the draft + overlays the dirty override value!
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.search", {{L"request", L"45"},
                            {L"schema", L"sc_alpha"},
                            {L"query", L"global_ascii"}})));
    auto gs_alpha = find_last(L"general.search");
    CHECK(gs_alpha[L"ok"] == L"1");
    CHECK(gs_alpha[L"schemaId"] == L"sc_alpha");
    CHECK(gs_alpha[L"item0_id"] == L"weasel.global_ascii");
    CHECK(gs_alpha[L"item0_val"] == L"true");
    CHECK(gn_ctrl.ActiveGeneralDraftToken() == m10_dft);

    // 5) Applying the original sc_alpha general draft token SUCCEEDS and writes disk!
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.apply",
        {{L"request", L"46"},
         {L"draft", hare::ConfigurationCoordinator::AsciiToWide(m10_dft)},
         {L"revision",
          hare::ConfigurationCoordinator::AsciiToWide(m10_rev_wsl)},
         {L"confirm", L"1"}})));
    auto ga_ok = find_last(L"config.result");
    CHECK_MSG(ga_ok[L"ok"] == L"1", WideToUtf8(ga_ok[L"code"]));
    CHECK(gn_ctrl.ActiveGeneralDraftToken().empty());
    CHECK(!gn_ctrl.HasDirtyDraft());
    CHECK(ReadTextFile(env.user_dir / L"weasel.custom.yaml")
              .find("global_ascii") != std::string::npos);

    // 6) Once clean, general.search for sc_beta switches cleanly to sc_beta!
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.search", {{L"request", L"47"},
                            {L"schema", L"sc_beta"},
                            {L"query", L"beta_only_switch"}})));
    CHECK(find_last(L"general.search")[L"ok"] == L"1" &&
          find_last(L"general.search")[L"schemaId"] == L"sc_beta");

    // 7) Explicit single-target recovery reconcile STILL works cleanly (H10).
    coord.MarkRecoveryRequired(t_def, L"D:\\bak\\def2");
    coord.MarkRecoveryRequired(t_wsl, L"D:\\bak\\wsl2");
    sent.clear();
    CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"general.list", {{L"request", L"48"},
                          {L"schema", L"sc_beta"},
                          {L"reconcile", L"1"},
                          {L"reconcileTarget", L"default"}})));
    CHECK(find_last(L"general.list")[L"ok"] == L"1");
    CHECK(!coord.IsRecoveryRequired(t_def));
    CHECK(coord.IsRecoveryRequired(t_wsl));
    coord.ClearRecoveryRequired(t_wsl);

    // ------------------------------------------------------------------------
    // 8D. M10/H10: Reconciling an unrelated target (default) MUST preserve the
    //     original revision token of an active dirty weasel draft, AND
    //     HandleGeneralApply MUST enforce rev_tok == general_draft_.revision_token.
    // ------------------------------------------------------------------------
    // Case A: External modification on weasel.custom.yaml before reconciling default.
    {
      sent.clear();
      CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"general.list", {{L"request", L"50"},
                            {L"schema", L"sc_beta"},
                            {L"refresh", L"1"}})));
      CHECK(find_last(L"general.list")[L"ok"] == L"1");
      const std::string rev_old =
          gn_ctrl.LatestRevisionFor({hare::ConfigTargetKind::kWeasel, ""});
      CHECK(!rev_old.empty());

      sent.clear();
      CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"general.begin",
          {{L"request", L"51"},
           {L"target", L"weasel"},
           {L"revision",
            hare::ConfigurationCoordinator::AsciiToWide(rev_old)}})));
      CHECK(find_last(L"config.draft")[L"ok"] == L"1");
      const std::string dft_a = gn_ctrl.ActiveGeneralDraftToken();
      CHECK(!dft_a.empty());

      sent.clear();
      CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"general.set",
          {{L"request", L"52"},
           {L"draft", hare::ConfigurationCoordinator::AsciiToWide(dft_a)},
           {L"item", L"weasel.global_ascii"},
           {L"value", L"false"}})));
      CHECK(find_last(L"config.updated")[L"ok"] == L"1");

      // External editor modifies weasel.custom.yaml on disk!
      const std::string ext_weasel =
          "patch:\n  \"style/color_scheme\": aqua\n  # external edit preserved\n";
      WriteTextFile(env.user_dir / L"weasel.custom.yaml", ext_weasel);

      // Lock default recovery and reconcile ONLY default.
      coord.MarkRecoveryRequired(t_def, L"D:\\bak\\def_m10_a");
      sent.clear();
      CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"general.list", {{L"request", L"53"},
                            {L"schema", L"sc_beta"},
                            {L"reconcile", L"1"},
                            {L"reconcileTarget", L"default"}})));
      auto gl_rec_a = find_last(L"general.list");
      CHECK(gl_rec_a[L"ok"] == L"1");
      CHECK(!coord.IsRecoveryRequired(t_def));
      CHECK(gn_ctrl.ActiveGeneralDraftToken() == dft_a);
      // Preserved weasel draft MUST keep original rev_old in both controller
      // state AND general.list response!
      CHECK(gn_ctrl.LatestRevisionFor(t_wsl) == rev_old);
      CHECK(gl_rec_a[L"revWeasel"] ==
            hare::ConfigurationCoordinator::AsciiToWide(rev_old));
      CHECK(gl_rec_a[L"revision"] ==
            hare::ConfigurationCoordinator::AsciiToWide(rev_old));

      // Applying with a mismatched revision token MUST fail with conflict!
      sent.clear();
      CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"general.apply",
          {{L"request", L"54"},
           {L"draft", hare::ConfigurationCoordinator::AsciiToWide(dft_a)},
           {L"revision", L"rev_mismatched_forged"},
           {L"confirm", L"1"}})));
      CHECK(find_last(L"config.result")[L"ok"] == L"0" &&
            find_last(L"config.result")[L"code"] == L"conflict");
      CHECK(ReadTextFile(env.user_dir / L"weasel.custom.yaml") == ext_weasel);

      // Applying with original rev_old MUST ALSO fail with conflict because
      // weasel.custom.yaml was externally modified on disk!
      sent.clear();
      CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"general.apply",
          {{L"request", L"55"},
           {L"draft", hare::ConfigurationCoordinator::AsciiToWide(dft_a)},
           {L"revision",
            hare::ConfigurationCoordinator::AsciiToWide(rev_old)},
           {L"confirm", L"1"}})));
      CHECK(find_last(L"config.result")[L"ok"] == L"0" &&
            find_last(L"config.result")[L"code"] == L"conflict");
      CHECK(ReadTextFile(env.user_dir / L"weasel.custom.yaml") == ext_weasel);

      // Explicitly discard draft before Case B.
      CHECK(gn_ctrl.TryDiscardDraft(56, dft_a));
      CHECK(gn_ctrl.ActiveGeneralDraftToken().empty());
    }

    // Case B: NO external modification on weasel.custom.yaml -> reconciling
    // default preserves rev_old AND weasel draft STILL applies cleanly!
    {
      sent.clear();
      CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"general.list", {{L"request", L"60"},
                            {L"schema", L"sc_beta"},
                            {L"refresh", L"1"}})));
      CHECK(find_last(L"general.list")[L"ok"] == L"1");
      const std::string rev_old = gn_ctrl.LatestRevisionFor(t_wsl);
      CHECK(!rev_old.empty());

      sent.clear();
      CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"general.begin",
          {{L"request", L"61"},
           {L"target", L"weasel"},
           {L"revision",
            hare::ConfigurationCoordinator::AsciiToWide(rev_old)}})));
      CHECK(find_last(L"config.draft")[L"ok"] == L"1");
      const std::string dft_b = gn_ctrl.ActiveGeneralDraftToken();
      CHECK(!dft_b.empty());

      sent.clear();
      CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"general.set",
          {{L"request", L"62"},
           {L"draft", hare::ConfigurationCoordinator::AsciiToWide(dft_b)},
           {L"item", L"weasel.global_ascii"},
           {L"value", L"true"}})));
      CHECK(find_last(L"config.updated")[L"ok"] == L"1");

      // Lock default recovery and reconcile default WITHOUT touching weasel.
      coord.MarkRecoveryRequired(t_def, L"D:\\bak\\def_m10_b");
      sent.clear();
      CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"general.list", {{L"request", L"63"},
                            {L"schema", L"sc_beta"},
                            {L"reconcile", L"1"},
                            {L"reconcileTarget", L"default"}})));
      auto gl_rec_b = find_last(L"general.list");
      CHECK(gl_rec_b[L"ok"] == L"1");
      CHECK(!coord.IsRecoveryRequired(t_def));
      CHECK(gn_ctrl.ActiveGeneralDraftToken() == dft_b);
      CHECK(gn_ctrl.LatestRevisionFor(t_wsl) == rev_old);
      CHECK(gl_rec_b[L"revWeasel"] ==
            hare::ConfigurationCoordinator::AsciiToWide(rev_old));

      // Applying weasel draft with rev_old SUCCEEDS cleanly!
      sent.clear();
      CHECK(gn_ctrl.HandleMessage(hare::EncodeSkinMessage(
          L"general.apply",
          {{L"request", L"64"},
           {L"draft", hare::ConfigurationCoordinator::AsciiToWide(dft_b)},
           {L"revision",
            hare::ConfigurationCoordinator::AsciiToWide(rev_old)},
           {L"confirm", L"1"}})));
      auto ga_b = find_last(L"config.result");
      CHECK_MSG(ga_b[L"ok"] == L"1", WideToUtf8(ga_b[L"code"]));
      CHECK(gn_ctrl.ActiveGeneralDraftToken().empty());
      CHECK(ReadTextFile(env.user_dir / L"weasel.custom.yaml")
                .find("global_ascii") != std::string::npos);
    }

    gn_ctrl.Shutdown();
  }

  // --------------------------------------------------------------------------
  // 9. H6: Target-scoped invalidation for Stage 8 SymbolPanelController
  // --------------------------------------------------------------------------
  {
    std::vector<std::pair<std::wstring, hare::SkinFields>> sym_msgs;
    hare::SymbolPanelHostCallbacks scb;
    scb.resolve_target_dir = [&]() {
      hare::UserDirectoryResolution r;
      r.error = hare::UserDirectoryError::kNone;
      r.path = env.user_dir;
      return r;
    };
    scb.resolve_live_target_dir = scb.resolve_target_dir;
    scb.shared_dir = env.shared_dir;
    scb.synchronous_workers_for_test = true;
    scb.post_message = [&](const std::wstring& raw) {
      std::wstring v;
      hare::SkinFields f;
      hare::ParseSkinMessageStrict(raw, &v, &f);
      sym_msgs.emplace_back(v, f);
    };
    scb.list_schemas = [&]() { return hare::ListSymbolSchemas(rime.api); };
    auto read_sym = [&](const std::string& sid) {
      hare::SymbolSettingsLocation loc;
      loc.user_dir = env.user_dir;
      loc.shared_dir = env.shared_dir;
      loc.schema_id = sid;
      return hare::ReadSymbolSettings(rime.api, loc);
    };
    scb.read_symbols = read_sym;
    scb.apply_symbols = [&, read_sym](const hare::SymbolApplyRequest& req) {
      hare::SymbolDeployResult r;
      r.status = hare::SymbolDeployStatus::kOk;
      r.refreshed_snapshot = read_sym(req.schema_id);
      return r;
    };

    hare::SymbolPanelController sym_ctrl(std::move(scb));
    CHECK(sym_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"symbols.list", {{L"request", L"1"}, {L"page", L"1"}})));
    CHECK(sym_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"symbols.read", {{L"request", L"2"}, {L"schema", L"sc_alpha"}})));
    const std::string rev_a = sym_ctrl.LatestRevisionForSchema("sc_alpha");
    CHECK(!rev_a.empty());

    // Mutating weasel, default, or sc_beta MUST preserve sc_alpha's revision!
    sym_ctrl.InvalidateCache(hare::ConfigTarget{hare::ConfigTargetKind::kWeasel, ""});
    sym_ctrl.InvalidateCache(hare::ConfigTarget{hare::ConfigTargetKind::kDefault, ""});
    sym_ctrl.InvalidateCache(
        hare::ConfigTarget{hare::ConfigTargetKind::kSchema, "sc_beta"});
    CHECK(sym_ctrl.LatestRevisionForSchema("sc_alpha") == rev_a);

    // Existing draft on sc_alpha submits cleanly!
    sym_msgs.clear();
    CHECK(sym_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"symbols.apply",
        {{L"request", L"3"},
         {L"schema", L"sc_alpha"},
         {L"revision", hare::ConfigurationCoordinator::AsciiToWide(rev_a)},
         {L"enabled", L"1"},
         {L"expandKey", L"F8"}})));
    CHECK(!sym_msgs.empty() && sym_msgs.back().first == L"symbols.result" &&
          sym_msgs.back().second[L"ok"] == L"1");

    // Mutating sc_alpha's OWN target invalidates sc_alpha's revision!
    const std::string rev_a2 = sym_ctrl.LatestRevisionForSchema("sc_alpha");
    CHECK(!rev_a2.empty());
    sym_ctrl.InvalidateCache(
        hare::ConfigTarget{hare::ConfigTargetKind::kSchema, "sc_alpha"});
    CHECK(sym_ctrl.LatestRevisionForSchema("sc_alpha").empty());
    sym_msgs.clear();
    CHECK(sym_ctrl.HandleMessage(hare::EncodeSkinMessage(
        L"symbols.apply",
        {{L"request", L"4"},
         {L"schema", L"sc_alpha"},
         {L"revision", hare::ConfigurationCoordinator::AsciiToWide(rev_a2)},
         {L"enabled", L"0"},
         {L"expandKey", L"F8"}})));
    CHECK(!sym_msgs.empty() && sym_msgs.back().first == L"symbols.result" &&
          sym_msgs.back().second[L"ok"] == L"0" &&
          sym_msgs.back().second[L"code"] == L"conflict");
    sym_ctrl.Shutdown();
  }

  // --------------------------------------------------------------------------
  // 10. Native Slint view modules present for General & Plugins
  // --------------------------------------------------------------------------
  {
    const fs::path slint_dir = repo_root / L"WeaselDeployer" / L"slint";
    CHECK(fs::exists(slint_dir / L"GeneralSettingsView.slint"));
    CHECK(fs::exists(slint_dir / L"AdvancedEditorView.slint"));
    CHECK(fs::exists(slint_dir / L"PluginsView.slint"));
    CHECK(!fs::exists(repo_root / L"WeaselDeployer" / L"general-panel.js"));
    CHECK(!fs::exists(repo_root / L"WeaselDeployer" / L"plugin-catalog.js"));
    CHECK(!fs::exists(repo_root / L"WeaselDeployer" / L"plugins-panel.js"));
  }

  rime.api->finalize();
  std::cout << "[PASS] final_signoff_gaps\n";
  return true;
}

// ============================================================================
// Case 12: SPEC §8.5 Pure-Color Restoration After Active Miku-Equivalent Skin
// ============================================================================
bool RunPureColorSkinRestorationCase(const fs::path& repo_root,
                                     const std::string& run_id) {
  std::cout << "[CASE] pure_color_skin_restoration (" << ArchName() << ")\n";
  const HRESULT hr_co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  CHECK(SUCCEEDED(hr_co));
  struct ComGuard {
    ~ComGuard() {
      weasel::ResetPreviewGraphicsResources();
      ::CoUninitialize();
    }
  } com_guard;

  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;
  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "pure_color_skin_restoration"))
    return false;

  const fs::path data_dir = repo_root / L"output" / L"data";
  std::error_code ec;
  for (const wchar_t* f :
       {L"weasel.yaml", L"default.yaml", L"punctuation.yaml",
        L"key_bindings.yaml", L"symbols.yaml"}) {
    if (fs::exists(data_dir / f, ec)) {
      CHECK(fs::copy_file(data_dir / f, env.shared_dir / f,
                          fs::copy_options::overwrite_existing, ec));
    }
  }
  WriteTextFile(
      env.shared_dir / L"minimal_schema.schema.yaml",
      "schema:\n"
      "  schema_id: minimal_schema\n"
      "  name: Minimal\n"
      "engine:\n"
      "  processors:\n"
      "    - ascii_composer\n"
      "    - speller\n"
      "  segmentors:\n"
      "    - abc_segmentor\n"
      "  translators:\n"
      "    - echo_translator\n");
  WriteTextFile(
      env.user_dir / L"default.custom.yaml",
      "patch:\n"
      "  schema_list:\n"
      "    - schema: minimal_schema\n");

  // 1) Seed deliberately distinctive ordinary settings (inline_preedit, custom
  //    font, azure + dark_temple schemes, label_format, margins, highlight)
  const fs::path wc_path = env.user_dir / L"weasel.custom.yaml";
  WriteTextFile(
      wc_path,
      "patch:\n"
      "  \"style/inline_preedit\": true\n"
      "  \"style/font_face\": \"Consolas, Microsoft YaHei\"\n"
      "  \"style/font_point\": 17\n"
      "  \"style/color_scheme\": azure\n"
      "  \"style/color_scheme_dark\": dark_temple\n"
      "  \"style/label_format\": \"[%s]\"\n"
      "  \"style/layout/margin_x\": 16\n"
      "  \"style/layout/margin_y\": 12\n"
      "  \"style/layout/hilite_padding_x\": 8\n"
      "  \"style/layout/hilite_padding_y\": 6\n"
      "  \"style/layout/corner_radius\": 9\n"
      "  \"style/layout/border\": 2\n");

  // Publish Miku-equivalent skin (overrides inline_preedit=false, horizontal=true,
  // font_face, font_point=12, label_format="%s.", rows, transparent chrome,
  // Sogou ABGR colors, nine-slice background + foreground sprite)
  std::vector<uint8_t> miku_bg_png;
  std::vector<uint8_t> miku_sp_png;
  CHECK(EncodeSyntheticPng(352, 164, 245, 240, 232, 255, &miku_bg_png));
  CHECK(EncodeSyntheticPng(181, 154, 40, 192, 176, 255, &miku_sp_png));
  const fs::path miku_dir = env.user_dir / L"skins" / L"miku-equiv";
  CHECK(WriteBinaryFile(miku_dir / L"skin2.png", miku_bg_png));
  CHECK(WriteBinaryFile(miku_dir / L"ov_custom01.png", miku_sp_png));
  WriteTextFile(
      miku_dir / L"skin.yaml",
      "version: 1\n"
      "name: \"Miku Equiv\"\n"
      "author: \"biblion\"\n"
      "background:\n"
      "  image: \"skin2.png\"\n"
      "  mode: nine_slice\n"
      "  slice: [65, 136, 280, 22]\n"
      "  padding: [46, 94, 181, 14]\n"
      "sprite:\n"
      "  image: \"ov_custom01.png\"\n"
      "  anchor: top_right\n"
      "  pivot: top_right\n"
      "  offset: [0, 0]\n"
      "  scale: 1.0\n"
      "  z_order: foreground\n"
      "colors:\n"
      "  color_format: abgr\n"
      "  back_color: \"0x00000000\"\n"
      "  border_color: \"0x00000000\"\n"
      "  shadow_color: \"0x00000000\"\n"
      "  text_color: \"0xFF5C2E2E\"\n"
      "  hilited_text_color: \"0xFF5C2E2E\"\n"
      "  hilited_back_color: \"0x00000000\"\n"
      "  candidate_text_color: \"0xFF6F4000\"\n"
      "  candidate_back_color: \"0x00000000\"\n"
      "  label_color: \"0xFF6F4000\"\n"
      "  hilited_candidate_text_color: \"0xFF793E3E\"\n"
      "  hilited_candidate_back_color: \"0x00000000\"\n"
      "  hilited_label_color: \"0xFF793E3E\"\n"
      "  comment_text_color: \"0xFF800040\"\n"
      "  hilited_comment_text_color: \"0xFF800040\"\n"
      "layout:\n"
      "  inline_preedit: false\n"
      "  horizontal: true\n"
      "  spacing: 22\n"
      "  candidate_spacing: 25\n"
      "  margin_x: 0\n"
      "  margin_y: 0\n"
      "  border: 0\n"
      "  round_corner: 0\n"
      "  round_corner_ex: 0\n"
      "  shadow_radius: 0\n"
      "  font_face: \"Arial:0000:007f,幼圆\"\n"
      "  font_point: 12\n"
      "  label_format: \"%s.\"\n"
      "  rows:\n"
      "    preedit_margins: [94, 0, 48, 39]\n"
      "    candidate_margins: [22, 14, 46, 0]\n"
      "    font_size_px: 16\n");

  RimeTraits traits = env.MakeTraits();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  CHECK(rime.api->deploy_config_file("default.yaml", "config_version"));
  CHECK(rime.api->deploy_config_file("weasel.yaml", "config_version"));
  CHECK(rime.api->run_task("workspace_update"));

  auto bump_and_redeploy = [&]() -> bool {
    std::error_code tec;
    const auto cur_t = fs::last_write_time(wc_path, tec);
    if (!tec) {
      fs::last_write_time(wc_path, cur_t + std::chrono::seconds(3), tec);
    }
    return rime.api->deploy_config_file("weasel.yaml", "config_version") != 0;
  };

  {
    weasel::PreviewRenderer renderer;
    const RECT work_area{0, 0, 1920, 1080};

    // Capture initial ordinary WARP output (light & dark)
    const auto snap_before =
        hare::ReadAppearanceSettings(rime.api, env.user_dir, env.shared_dir);
    CHECK(snap_before.ok && !snap_before.has_active_skin);
    CHECK(snap_before.values.color_scheme == "azure");
    CHECK(snap_before.values.color_scheme_dark == "dark_temple");
    CHECK(snap_before.values.font_face == "Consolas, Microsoft YaHei");
    CHECK(snap_before.values.font_point == 17);
    CHECK(snap_before.values.border == 2);

    auto render_mode = [&](const auto& base_vals,
                           hare::AppearancePreviewTheme theme,
                           hare::AppearancePreviewMode mode,
                           const hare::AppearanceOverrideMap& ov = {}) {
      hare::AppearancePreviewRequest req;
      req.request_id = 1;
      req.sequence = 1;
      req.theme = theme;
      req.mode = mode;
      req.base_values = base_vals;
      req.overrides = ov;
      const auto pv = hare::ResolveAppearancePreviewStyle(
          rime.api, env.user_dir, env.shared_dir, req);
      return std::make_pair(
          pv, hare::RenderAppearancePreview(renderer, pv, 96, work_area, true));
    };

    const auto [pv_before_l, r_before_l] =
        render_mode(snap_before.values, hare::AppearancePreviewTheme::kLight,
                    hare::AppearancePreviewMode::kPlain);
    CHECK(pv_before_l.ok && r_before_l.ok && !r_before_l.skin_applied);
    CHECK(pv_before_l.style.inline_preedit);
    CHECK(pv_before_l.style.label_text_format == L"[%s]");

    // Pre-capture expected pure-color output AFTER the upcoming user edit
    // (border=4, font_point=19) BEFORE any skin is ever applied!
    hare::AppearanceOverrideMap planned_edit;
    planned_edit["border"] = "4";
    planned_edit["font_point"] = "19";
    const auto [pv_expect_l, r_expect_l] = render_mode(
        snap_before.values, hare::AppearancePreviewTheme::kLight,
        hare::AppearancePreviewMode::kPlain, planned_edit);
    const auto [pv_expect_d, r_expect_d] = render_mode(
        snap_before.values, hare::AppearancePreviewTheme::kDark,
        hare::AppearancePreviewMode::kPlain, planned_edit);
    CHECK(pv_expect_l.ok && r_expect_l.ok && pv_expect_d.ok && r_expect_d.ok);

    // 2) Apply Miku-equivalent skin via PatchWeaselCustomYamlText + deploy
    {
      const std::string cur_yaml = ReadTextFile(wc_path);
      const auto patched =
          weasel::PatchWeaselCustomYamlText(cur_yaml, "miku-equiv");
      CHECK_MSG(patched.status == weasel::SkinStoreStatus::kOk,
                patched.diagnostic);
      CHECK(WriteTextFile(wc_path, patched.patched_yaml));
      CHECK(bump_and_redeploy());
    }

    const auto snap_active =
        hare::ReadAppearanceSettings(rime.api, env.user_dir, env.shared_dir);
    CHECK(snap_active.ok && snap_active.has_active_skin &&
          snap_active.active_skin_id == "miku-equiv");

    // Active-skin preview applies skin visual style & differs from pure-color
    const auto [pv_skin_l, r_skin_l] =
        render_mode(snap_active.values, hare::AppearancePreviewTheme::kLight,
                    hare::AppearancePreviewMode::kActiveSkin);
    CHECK(pv_skin_l.ok && r_skin_l.ok && r_skin_l.skin_applied);
    CHECK(CountMismatchedPixels(r_before_l, r_skin_l) > 0u);

    // Pure-color comparison while Miku skin is active MUST have 0 leaked
    // skin overrides and 0 mismatched WARP pixels against r_before_l!
    const auto [pv_plain_while_active, r_plain_while_active] =
        render_mode(snap_active.values, hare::AppearancePreviewTheme::kLight,
                    hare::AppearancePreviewMode::kPlain);
    CHECK(pv_plain_while_active.ok && r_plain_while_active.ok &&
          !r_plain_while_active.skin_applied);
    CHECK(pv_plain_while_active.style.skin == nullptr);
    CHECK(pv_plain_while_active.style.inline_preedit);
    CHECK(pv_plain_while_active.style.label_text_format == L"[%s]");
    CHECK_MSG(CountMismatchedPixels(r_before_l, r_plain_while_active) == 0u,
              "pure-color comparison leaked active skin overrides!");

    // 3) Change ordinary appearance settings while Miku skin is active
    hare::SettingsDeploymentHooks hooks;
    hooks.maintenance = MakeOfflineMaintenanceHooks(run_id, "pure_restore");
    hare::AppearanceApplyRequest edit_req;
    edit_req.user_dir = env.user_dir;
    edit_req.shared_dir = env.shared_dir;
    edit_req.expected_custom_snapshot = snap_active.weasel_custom_snapshot;
    edit_req.expected_custom_sha256 = snap_active.weasel_custom_sha256;
    edit_req.overrides = planned_edit;
    const auto edit_res =
        hare::ExecuteAppearanceApplyTransaction(edit_req, rime.api, hooks);
    CHECK_MSG(edit_res.Succeeded(), edit_res.diagnostic);

    // 4) Clear skin cleanly (empty skin ID) + redeploy
    {
      const std::string cur_yaml = ReadTextFile(wc_path);
      const auto cleared = weasel::PatchWeaselCustomYamlText(cur_yaml, "");
      CHECK_MSG(cleared.status == weasel::SkinStoreStatus::kOk,
                cleared.diagnostic);
      CHECK(WriteTextFile(wc_path, cleared.patched_yaml));
      CHECK(bump_and_redeploy());
    }

    // 5) Verify ordinary settings retain user's edit with ZERO imported skin
    //    overrides and 0 mismatched WARP pixels (light AND dark)!
    const auto snap_restored =
        hare::ReadAppearanceSettings(rime.api, env.user_dir, env.shared_dir);
    CHECK(snap_restored.ok && !snap_restored.has_active_skin &&
          snap_restored.active_skin_id.empty());
    CHECK(snap_restored.values.border == 4);
    CHECK(snap_restored.values.font_point == 19);
    CHECK(snap_restored.values.font_face == "Consolas, Microsoft YaHei");
    CHECK(snap_restored.values.color_scheme == "azure");
    CHECK(snap_restored.values.color_scheme_dark == "dark_temple");

    const auto [pv_restored_l, r_restored_l] = render_mode(
        snap_restored.values, hare::AppearancePreviewTheme::kLight,
        hare::AppearancePreviewMode::kPlain);
    const auto [pv_restored_d, r_restored_d] = render_mode(
        snap_restored.values, hare::AppearancePreviewTheme::kDark,
        hare::AppearancePreviewMode::kPlain);
    CHECK(pv_restored_l.ok && r_restored_l.ok && !r_restored_l.skin_applied);
    CHECK(pv_restored_d.ok && r_restored_d.ok && !r_restored_d.skin_applied);
    CHECK(pv_restored_l.style.inline_preedit);
    CHECK(pv_restored_l.style.label_text_format == L"[%s]");
    CHECK(pv_restored_l.style.font_face == pv_before_l.style.font_face);
    CHECK(pv_restored_l.style.font_face.find(L"\u5E7C\u5706") ==
          std::wstring::npos);

    const uint64_t mismatch_l = CountMismatchedPixels(r_expect_l, r_restored_l);
    const uint64_t mismatch_d = CountMismatchedPixels(r_expect_d, r_restored_d);
    std::cout << "[INFO] Pure-color restoration WARP mismatch: light="
              << mismatch_l << ", dark=" << mismatch_d << "\n";
    CHECK_MSG(mismatch_l == 0u,
              "restored light mismatched_pixels=" + std::to_string(mismatch_l));
    CHECK_MSG(mismatch_d == 0u,
              "restored dark mismatched_pixels=" + std::to_string(mismatch_d));
  }

  rime.api->finalize();
  std::cout << "[PASS] pure_color_skin_restoration\n";
  return true;
}

bool RunWorkspaceDeploymentExitCodesCase(const fs::path& repo_root,
                                         const std::string& run_id) {
  std::cout << "[CASE] workspace_deployment_exit_codes\n";
  LoadedRime loaded;
  if (!LoadShippedRimeDll(repo_root, &loaded))
    return false;
  RimeApi* rime = loaded.api;
  CHECK(rime != nullptr);

  IsolatedEnv env;
  CHECK(env.Init(repo_root, run_id, "ws_deploy_exit"));

  // Minimal valid shared default.yaml, schema, and weasel.yaml.
  CHECK(WriteTextFile(
      env.shared_dir / L"default.yaml",
      "config_version: \"0.1\"\n"
      "schema_list:\n"
      "  - schema: mini_ws\n"));
  CHECK(WriteTextFile(
      env.shared_dir / L"mini_ws.schema.yaml",
      "schema:\n"
      "  schema_id: mini_ws\n"
      "  name: MiniWS\n"
      "engine:\n"
      "  processors:\n"
      "    - ascii_composer\n"));
  CHECK(WriteTextFile(
      env.shared_dir / L"weasel.yaml",
      "config_version: \"0.1\"\n"
      "style:\n"
      "  font_point: 14\n"));
  // Empty 0-byte placeholders mirror Configurator constructor behavior.
  CHECK(WriteTextFile(env.user_dir / L"default.custom.yaml", ""));
  CHECK(WriteTextFile(env.user_dir / L"weasel.custom.yaml", ""));

  auto get_file_mtime = [](const fs::path& p, FILETIME* out_ft) -> bool {
    HANDLE h = ::CreateFileW(p.c_str(), GENERIC_READ,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
      return false;
    const bool ok = (::GetFileTime(h, nullptr, nullptr, out_ft) != FALSE);
    ::CloseHandle(h);
    return ok;
  };
  auto set_file_mtime = [](const fs::path& p, const FILETIME& ft) -> bool {
    HANDLE h = ::CreateFileW(p.c_str(), FILE_WRITE_ATTRIBUTES,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
      return false;
    const bool ok = (::SetFileTime(h, nullptr, nullptr, &ft) != FALSE);
    ::CloseHandle(h);
    return ok;
  };
  auto add_seconds_to_filetime = [](const FILETIME& in, int64_t secs) {
    ULARGE_INTEGER u{};
    u.LowPart = in.dwLowDateTime;
    u.HighPart = in.dwHighDateTime;
    u.QuadPart = static_cast<uint64_t>(static_cast<int64_t>(u.QuadPart) +
                                       secs * 10000000LL);
    FILETIME out{};
    out.dwLowDateTime = u.LowPart;
    out.dwHighDateTime = u.HighPart;
    return out;
  };
  FILETIME base_ft{};
  ::GetSystemTimeAsFileTime(&base_ft);
  CHECK(set_file_mtime(env.shared_dir / L"weasel.yaml",
                       add_seconds_to_filetime(base_ft, -20)));
  CHECK(set_file_mtime(env.user_dir / L"weasel.custom.yaml",
                       add_seconds_to_filetime(base_ft, -20)));

  RimeTraits traits = env.MakeTraits();
  rime->setup(&traits);
  rime->deployer_initialize(nullptr);

  // 1) Valid fresh deployment succeeds.
  {
    const auto r = hare::ExecuteWorkspaceDeployment(rime, env.user_dir,
                                                    env.shared_dir);
    CHECK_MSG(r.ok, r.diagnostic);
    CHECK(fs::exists(env.user_dir / L"build" / L"default.yaml"));
    CHECK(fs::exists(env.user_dir / L"build" / L"weasel.yaml"));
  }

  // 2) Legitimate no-change repeated deployment succeeds.
  {
    const auto r = hare::ExecuteWorkspaceDeployment(rime, env.user_dir,
                                                    env.shared_dir);
    CHECK_MSG(r.ok, r.diagnostic);
  }

  // 2a) Same-second removal of an override (style/font_point: 22 -> patch: {})
  //     over shared weasel.yaml (14) MUST be rejected when deploy_config_file
  //     returns False, both with and without the fingerprint sidecar.
  {
    RimeApi spy_no_write = *rime;
    spy_no_write.deploy_config_file = [](const char*, const char*) -> Bool {
      return False;
    };
    const fs::path custom_path = env.user_dir / L"weasel.custom.yaml";
    const fs::path sidecar_path =
        env.user_dir / L"build" / L".hare-weasel-inputs.sha256";
    const FILETIME custom_ft_22 = add_seconds_to_filetime(base_ft, -18);
    CHECK(WriteTextFile(custom_path,
                        "patch:\n  \"style/font_point\": 22\n"));
    CHECK(set_file_mtime(custom_path, custom_ft_22));
    const auto dep22 = hare::ExecuteWorkspaceDeployment(rime, env.user_dir,
                                                        env.shared_dir);
    CHECK_MSG(dep22.ok, dep22.diagnostic);
    CHECK(fs::exists(sidecar_path));
    {
      RimeConfig cfg = {nullptr};
      CHECK(rime->config_open("weasel", &cfg) != False);
      int pt = 0;
      CHECK(rime->config_get_int(&cfg, "style/font_point", &pt) != False);
      rime->config_close(&cfg);
      CHECK_MSG(pt == 22, "expected font_point == 22 after override deploy");
    }

    // Legitimate unchanged re-deploy with spy STILL succeeds.
    const auto ok_unchanged = hare::ExecuteWorkspaceDeployment(
        &spy_no_write, env.user_dir, env.shared_dir);
    CHECK_MSG(ok_unchanged.ok, ok_unchanged.diagnostic);
    CHECK(ok_unchanged.weasel_config_no_change_accepted);

    // Rewrite override to patch: {} keeping the exact same FILETIME.
    FILETIME saved_ft{};
    CHECK(get_file_mtime(custom_path, &saved_ft));
    CHECK(WriteTextFile(custom_path, "patch: {}\n"));
    CHECK(set_file_mtime(custom_path, saved_ft));
    const auto removed_same_sec = hare::ExecuteWorkspaceDeployment(
        &spy_no_write, env.user_dir, env.shared_dir);
    CHECK_MSG(!removed_same_sec.ok,
              "expected failure for same-second override removal (22 -> patch: {})");

    // Without sidecar, shared/weasel.yaml base fallback MUST still reject it.
    std::error_code mv_ec;
    const fs::path saved_sidecar = env.temp_dir / L"saved_weasel_sidecar.sha256";
    fs::rename(sidecar_path, saved_sidecar, mv_ec);
    CHECK(!mv_ec);
    const auto removed_no_sidecar = hare::ExecuteWorkspaceDeployment(
        &spy_no_write, env.user_dir, env.shared_dir);
    CHECK_MSG(!removed_no_sidecar.ok,
              "expected failure for override removal without sidecar (shared base fallback)");
    fs::rename(saved_sidecar, sidecar_path, mv_ec);
    CHECK(!mv_ec);

    // Real re-deploy with newer mtime restores shared default font_point == 14.
    CHECK(set_file_mtime(custom_path, add_seconds_to_filetime(base_ft, -17)));
    const auto restored14 = hare::ExecuteWorkspaceDeployment(
        rime, env.user_dir, env.shared_dir);
    CHECK_MSG(restored14.ok, restored14.diagnostic);
    {
      RimeConfig cfg = {nullptr};
      CHECK(rime->config_open("weasel", &cfg) != False);
      int pt = 0;
      CHECK(rime->config_get_int(&cfg, "style/font_point", &pt) != False);
      rime->config_close(&cfg);
      CHECK_MSG(pt == 14, "expected font_point == 14 after removing override");
    }
    const auto ok_after_restore = hare::ExecuteWorkspaceDeployment(
        &spy_no_write, env.user_dir, env.shared_dir);
    CHECK_MSG(ok_after_restore.ok, ok_after_restore.diagnostic);
    CHECK(ok_after_restore.weasel_config_no_change_accepted);

    CHECK(WriteTextFile(custom_path, ""));
    CHECK(set_file_mtime(custom_path, add_seconds_to_filetime(base_ft, -16)));
  }

  // 2b) User weasel.yaml with matching/higher config_version succeeds.
  CHECK(WriteTextFile(
      env.user_dir / L"weasel.yaml",
      "config_version: \"9.9\"\n"
      "style:\n"
      "  font_point: 15\n"));
  CHECK(set_file_mtime(env.user_dir / L"weasel.yaml",
                       add_seconds_to_filetime(base_ft, -16)));
  {
    const auto r = hare::ExecuteWorkspaceDeployment(rime, env.user_dir,
                                                    env.shared_dir);
    CHECK_MSG(r.ok, r.diagnostic);
    RimeConfig cfg = {nullptr};
    CHECK(rime->config_open("weasel", &cfg) != False);
    int pt = 0;
    CHECK(rime->config_get_int(&cfg, "style/font_point", &pt) != False);
    rime->config_close(&cfg);
    CHECK_MSG(pt == 15, "expected compiled style/font_point == 15 after step 2b, got " + std::to_string(pt));
  }

  // 3) Spy wrapper: deploy_config_file returns False -> accepted ONLY when
  //    source YAML is valid, staging/weasel.yaml exists, and config_open works.
  {
    RimeApi spy = *rime;
    spy.deploy_config_file = [](const char*, const char*) -> Bool {
      return False;
    };
    const auto ok_no_change = hare::ExecuteWorkspaceDeployment(
        &spy, env.user_dir, env.shared_dir);
    CHECK_MSG(ok_no_change.ok, ok_no_change.diagnostic);
    CHECK(ok_no_change.weasel_config_no_change_accepted);

    // If config_open("weasel") fails while deploy_config_file returns False,
    // must fail loudly!
    static RimeApi* g_real_api = nullptr;
    g_real_api = rime;
    RimeApi spy_bad_open = spy;
    spy_bad_open.config_open = [](const char* id, RimeConfig* cfg) -> Bool {
      if (id && std::strcmp(id, "weasel") == 0) {
        return False;
      }
      return g_real_api->config_open(id, cfg);
    };
    const auto bad_open = hare::ExecuteWorkspaceDeployment(
        &spy_bad_open, env.user_dir, env.shared_dir);
    CHECK_MSG(!bad_open.ok, "expected failure when config_open(weasel) fails");

    // If staging/weasel.yaml is missing while deploy_config_file returns False,
    // must fail loudly!
    RimeApi spy_missing_staging = spy;
    spy_missing_staging.get_staging_dir_s = [](char* buf, size_t sz) {
      if (buf && sz > 0)
        buf[0] = '\0';
    };
    const fs::path empty_user = env.user_dir / L"no_staging_user";
    fs::create_directories(empty_user);
    const auto missing_staging = hare::ExecuteWorkspaceDeployment(
        &spy_missing_staging, empty_user, env.shared_dir);
    CHECK_MSG(!missing_staging.ok,
              "expected failure when staging/weasel.yaml is missing");

    // 3b) Valid edit to weasel.custom.yaml while deploy_config_file returns
    //     False and stale readable build/weasel.yaml remains -> MUST FAIL!
    const fs::path custom_path = env.user_dir / L"weasel.custom.yaml";
    const fs::path build_weasel_path = env.user_dir / L"build" / L"weasel.yaml";
    CHECK(WriteTextFile(
        custom_path,
        "patch:\n  \"style/font_point\": 22\n  \"style/color_scheme\": \"aqua\"\n"));
    CHECK(set_file_mtime(custom_path, add_seconds_to_filetime(base_ft, -12)));
    {
      const auto stale_res = hare::ExecuteWorkspaceDeployment(
          &spy, env.user_dir, env.shared_dir);
      CHECK_MSG(!stale_res.ok,
                "expected failure when weasel.custom.yaml changed and "
                "deploy_config_file returned False");
    }

    // 3c) Same-second edit (identical FILETIME) while deploy_config_file returns
    //     False -> content consistency check MUST still reject stale build!
    {
      const auto deploy_22 = hare::ExecuteWorkspaceDeployment(
          rime, env.user_dir, env.shared_dir);
      CHECK_MSG(deploy_22.ok, deploy_22.diagnostic);
      FILETIME saved_ft{};
      CHECK(get_file_mtime(custom_path, &saved_ft));
      CHECK(WriteTextFile(custom_path,
                          "patch:\n  style:\n    font_point: 26\n"));
      CHECK(set_file_mtime(custom_path, saved_ft));
      const auto same_sec_stale = hare::ExecuteWorkspaceDeployment(
          &spy, env.user_dir, env.shared_dir);
      CHECK_MSG(!same_sec_stale.ok,
                "expected failure for same-second weasel.custom.yaml edit");
    }

    // 3d) Real librime failure when build/weasel.yaml is unwritable (read-only)
    //     while remaining readable and non-empty -> MUST FAIL, then recover!
    {
      const FILETIME step_ft = add_seconds_to_filetime(base_ft, -8);
      CHECK(WriteTextFile(custom_path,
                          "patch:\n  \"style/font_point\": 28\n"));
      CHECK(set_file_mtime(custom_path, step_ft));
      const DWORD orig_attrs = ::GetFileAttributesW(build_weasel_path.c_str());
      CHECK(orig_attrs != INVALID_FILE_ATTRIBUTES);
      CHECK(::SetFileAttributesW(
                build_weasel_path.c_str(),
                orig_attrs | FILE_ATTRIBUTE_READONLY) != FALSE);
      const auto ro_fail = hare::ExecuteWorkspaceDeployment(
          rime, env.user_dir, env.shared_dir);
      ::SetFileAttributesW(build_weasel_path.c_str(),
                           orig_attrs & ~FILE_ATTRIBUTE_READONLY);
      CHECK_MSG(!ro_fail.ok,
                "expected failure when build/weasel.yaml is read-only");

      const auto recovered = hare::ExecuteWorkspaceDeployment(
          rime, env.user_dir, env.shared_dir);
      CHECK_MSG(recovered.ok, recovered.diagnostic);
      const auto unchanged_real = hare::ExecuteWorkspaceDeployment(
          rime, env.user_dir, env.shared_dir);
      CHECK_MSG(unchanged_real.ok, unchanged_real.diagnostic);
      const auto unchanged_spy = hare::ExecuteWorkspaceDeployment(
          &spy, env.user_dir, env.shared_dir);
      CHECK_MSG(unchanged_spy.ok, unchanged_spy.diagnostic);
      CHECK(unchanged_spy.weasel_config_no_change_accepted);
    }

    // Restore empty placeholder and redeploy cleanly before subsequent checks.
    CHECK(WriteTextFile(custom_path, ""));
    CHECK(set_file_mtime(custom_path, add_seconds_to_filetime(base_ft, -4)));
    {
      const auto restored = hare::ExecuteWorkspaceDeployment(
          rime, env.user_dir, env.shared_dir);
      CHECK_MSG(restored.ok, restored.diagnostic);
    }
  }

  // 4) Real failure: malformed weasel.custom.yaml even with stale build file.
  CHECK(WriteTextFile(env.user_dir / L"weasel.custom.yaml",
                      "patch:\n  - [unclosed\n"));
  {
    const auto r = hare::ExecuteWorkspaceDeployment(rime, env.user_dir,
                                                    env.shared_dir);
    CHECK_MSG(!r.ok, "expected failure for malformed weasel.custom.yaml");
  }
  CHECK(WriteTextFile(env.user_dir / L"weasel.custom.yaml", ""));

  // 5) Real failure: malformed default.custom.yaml.
  CHECK(WriteTextFile(env.user_dir / L"default.custom.yaml",
                      "patch:\n  schema_list: [broken\n"));
  {
    const auto r = hare::ExecuteWorkspaceDeployment(rime, env.user_dir,
                                                    env.shared_dir);
    CHECK_MSG(!r.ok, "expected failure for malformed default.custom.yaml");
  }
  CHECK(WriteTextFile(env.user_dir / L"default.custom.yaml", ""));

  // 5b) Real librime 1.19.0 Wanxiang-style weasel.yaml with exact .0000000Z
  //     FILETIME and simulated -1s dual-clock truncation jitter.
  {
    const fs::path user_weasel_path = env.user_dir / L"weasel.yaml";
    const fs::path user_custom_path = env.user_dir / L"weasel.custom.yaml";
    const fs::path build_weasel_path = env.user_dir / L"build" / L"weasel.yaml";
    const fs::path sidecar_path =
        env.user_dir / L"build" / L".hare-weasel-inputs.sha256";

    std::string saved_user_weasel;
    {
      std::ifstream in(user_weasel_path, std::ios::binary);
      CHECK(in.is_open());
      saved_user_weasel.assign(std::istreambuf_iterator<char>(in),
                               std::istreambuf_iterator<char>());
    }

    CHECK(WriteTextFile(
        user_weasel_path,
        "config_version: \"LTS\"\n"
        "style:\n"
        "  font_face: >-\n"
        "    Microsoft YaHei,\n"
        "    Segoe UI Emoji\n"
        "  font_point: 14\n"
        "  color_scheme: wanxiang_test\n"
        "  text_color: 0xFAFBF2\n"
        "  back_color: 0xFFBBC539\n"
        "  layout:\n"
        "    shadow_offset_y: \"8\"\n"));
    CHECK(WriteTextFile(user_custom_path, ""));

    const FILETIME raw_ft = add_seconds_to_filetime(base_ft, -30);
    ULARGE_INTEGER u{};
    u.LowPart = raw_ft.dwLowDateTime;
    u.HighPart = raw_ft.dwHighDateTime;
    u.QuadPart = (u.QuadPart / 10000000ULL) * 10000000ULL;
    FILETIME exact_ft{};
    exact_ft.dwLowDateTime = u.LowPart;
    exact_ft.dwHighDateTime = u.HighPart;
    const int64_t exact_unix_sec =
        static_cast<int64_t>((u.QuadPart - 116444736000000000ULL) /
                             10000000ULL);
    CHECK(set_file_mtime(user_weasel_path, exact_ft));
    CHECK(set_file_mtime(user_custom_path, exact_ft));

    // Fresh deploy (weasel_deploy_ok == true) succeeds and persists sidecar.
    const auto fresh_wx = hare::ExecuteWorkspaceDeployment(rime, env.user_dir,
                                                           env.shared_dir);
    CHECK_MSG(fresh_wx.ok, fresh_wx.diagnostic);
    CHECK(fs::exists(sidecar_path));

    // Simulate librime writing exact_unix_sec - 1 into __build_info/timestamps.
    std::string build_yaml;
    {
      std::ifstream in(build_weasel_path, std::ios::binary);
      CHECK(in.is_open());
      build_yaml.assign(std::istreambuf_iterator<char>(in),
                        std::istreambuf_iterator<char>());
    }
    std::string patched_yaml;
    bool in_timestamps = false;
    bool replaced = false;
    size_t pos = 0;
    while (pos <= build_yaml.size()) {
      const size_t nl = build_yaml.find('\n', pos);
      const bool has_nl = (nl != std::string::npos);
      std::string line =
          has_nl ? build_yaml.substr(pos, nl - pos) : build_yaml.substr(pos);
      if (line == "  timestamps:" || line == "  timestamps:\r") {
        in_timestamps = true;
      } else if (in_timestamps) {
        if (!line.empty() && line.rfind("    ", 0) != 0) {
          in_timestamps = false;
        } else if (line.rfind("    weasel: ", 0) == 0) {
          const bool has_cr = (!line.empty() && line.back() == '\r');
          line = "    weasel: " + std::to_string(exact_unix_sec - 1) +
                 (has_cr ? "\r" : "");
          replaced = true;
        }
      }
      patched_yaml.append(line);
      if (has_nl)
        patched_yaml.push_back('\n');
      if (!has_nl)
        break;
      pos = nl + 1;
    }
    CHECK_MSG(replaced, "failed to locate timestamps/weasel in build/weasel.yaml");
    CHECK(WriteTextFile(build_weasel_path, patched_yaml));

    RimeApi spy_no_change = *rime;
    spy_no_change.deploy_config_file = [](const char*, const char*) -> Bool {
      return False;
    };

    // Without sidecar: -1s jitter + Wanxiang folded/quoted/hex scalars pass!
    std::error_code mv_ec;
    const fs::path saved_sidecar1 = env.temp_dir / L"wx_saved_sidecar.sha256";
    fs::rename(sidecar_path, saved_sidecar1, mv_ec);
    CHECK(!mv_ec);
    const auto jitter_no_sidecar = hare::ExecuteWorkspaceDeployment(
        &spy_no_change, env.user_dir, env.shared_dir);
    CHECK_MSG(jitter_no_sidecar.ok, jitter_no_sidecar.diagnostic);
    CHECK(jitter_no_sidecar.weasel_config_no_change_accepted);
    CHECK(fs::exists(sidecar_path));

    // With sidecar present: unchanged no-change deploy also succeeds.
    const auto jitter_with_sidecar = hare::ExecuteWorkspaceDeployment(
        &spy_no_change, env.user_dir, env.shared_dir);
    CHECK_MSG(jitter_with_sidecar.ok, jitter_with_sidecar.diagnostic);
    CHECK(jitter_with_sidecar.weasel_config_no_change_accepted);

    // Stale >= 2s drift (actual - recorded == 3) without sidecar MUST fail.
    const fs::path saved_sidecar2 = env.temp_dir / L"wx_saved_sidecar2.sha256";
    fs::rename(sidecar_path, saved_sidecar2, mv_ec);
    CHECK(!mv_ec);
    CHECK(set_file_mtime(user_weasel_path,
                         add_seconds_to_filetime(exact_ft, 2)));
    const auto stale_drift = hare::ExecuteWorkspaceDeployment(
        &spy_no_change, env.user_dir, env.shared_dir);
    CHECK_MSG(!stale_drift.ok,
              "expected failure when source timestamp drifts >= 2s");

    // Restore step 2b user weasel.yaml cleanly for steps 6-7.
    CHECK(WriteTextFile(user_weasel_path, saved_user_weasel));
    CHECK(set_file_mtime(user_weasel_path,
                         add_seconds_to_filetime(base_ft, -2)));
    const auto restored_after_wx = hare::ExecuteWorkspaceDeployment(
        rime, env.user_dir, env.shared_dir);
    CHECK_MSG(restored_after_wx.ok, restored_after_wx.diagnostic);
  }

  // 6) Real failure: missing weasel.yaml in both shared_dir and user_dir.
  const fs::path no_weasel_shared = env.temp_dir / L"no_weasel_shared";
  fs::create_directories(no_weasel_shared);
  {
    const auto r = hare::ExecuteWorkspaceDeployment(rime, env.user_dir,
                                                    no_weasel_shared);
    // Remove user copy first by moving aside to avoid delete rules.
    std::error_code mv_ec;
    const fs::path moved_user_weasel = env.temp_dir / L"moved_user_weasel.yaml";
    fs::rename(env.user_dir / L"weasel.yaml", moved_user_weasel, mv_ec);
    CHECK(!mv_ec);
    const auto r_missing = hare::ExecuteWorkspaceDeployment(rime, env.user_dir,
                                                            no_weasel_shared);
    CHECK_MSG(!r_missing.ok, "expected failure when weasel.yaml source missing");
    CHECK(r.ok);
    fs::rename(moved_user_weasel, env.user_dir / L"weasel.yaml", mv_ec);
    CHECK(!mv_ec);
  }

  // 7) Real failure: rime->deploy() returns False (e.g. broken default.yaml).
  {
    RimeApi spy_deploy_fail = *rime;
    spy_deploy_fail.deploy = []() -> Bool { return False; };
    const auto r = hare::ExecuteWorkspaceDeployment(
        &spy_deploy_fail, env.user_dir, env.shared_dir);
    CHECK_MSG(!r.ok, "expected failure when rime->deploy() returns False");
  }

  // Restore clean weasel.yaml missing test with real librime missing default.yaml.
  {
    std::error_code mv_ec;
    const fs::path moved_default = env.temp_dir / L"moved_default.yaml";
    fs::rename(env.shared_dir / L"default.yaml", moved_default, mv_ec);
    CHECK(!mv_ec);
    const fs::path moved_build_default =
        env.temp_dir / L"moved_build_default.yaml";
    fs::rename(env.user_dir / L"build" / L"default.yaml", moved_build_default,
               mv_ec);
    CHECK(!mv_ec);
    const auto r = hare::ExecuteWorkspaceDeployment(rime, env.user_dir,
                                                    env.shared_dir);
    CHECK_MSG(!r.ok,
              "expected failure when default.yaml is missing from shared and build");
    fs::rename(moved_default, env.shared_dir / L"default.yaml", mv_ec);
  }

  rime->finalize();
  std::cout << "[PASS] workspace_deployment_exit_codes\n";
  return true;
}

// ============================================================================
// Case 14 (Wave UAT-2): Per-schema menu/page_size overrides & open_dir allowlist
// ============================================================================
bool RunUat2PageSizeAndOpenDirCase(const fs::path& repo_root,
                                   const std::string& run_id) {
  std::cout << "[CASE] uat2_page_size_and_open_dir (" << ArchName() << ")\n";
  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;
  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "uat2_page_size_and_open_dir"))
    return false;

  WriteTextFile(
      env.shared_dir / L"default.yaml",
      "config_version: \"1.0\"\n"
      "schema_list:\n"
      "  - schema: wanxiang\n"
      "  - schema: hardcoded_sch\n"
      "switcher:\n"
      "  hotkeys:\n"
      "    - Control+grave\n"
      "menu:\n"
      "  page_size: 5\n");

  WriteTextFile(
      env.shared_dir / L"weasel.yaml",
      "config_version: \"1.0\"\n"
      "style:\n"
      "  color_scheme: aqua\n");

  // Schema inheriting default menu (like Wanxiang)
  WriteTextFile(
      env.shared_dir / L"wanxiang.schema.yaml",
      "schema:\n"
      "  schema_id: wanxiang\n"
      "  name: 万象拼音\n"
      "  version: \"1.0\"\n"
      "menu:\n"
      "  __include: default:/menu\n"
      "engine:\n"
      "  processors:\n"
      "    - speller\n"
      "  segmentors:\n"
      "    - abc_segmentor\n"
      "  translators:\n"
      "    - echo_translator\n");

  // Schema hardcoding its own menu/page_size: 8
  WriteTextFile(
      env.shared_dir / L"hardcoded_sch.schema.yaml",
      "schema:\n"
      "  schema_id: hardcoded_sch\n"
      "  name: 固定候选方案\n"
      "  version: \"1.0\"\n"
      "menu:\n"
      "  page_size: 8\n"
      "engine:\n"
      "  processors:\n"
      "    - speller\n"
      "  segmentors:\n"
      "    - abc_segmentor\n"
      "  translators:\n"
      "    - echo_translator\n");

  const std::string initial_default_custom =
      "patch:\n"
      "  \"menu/page_size\": 6\n";
  const std::string initial_wanxiang_custom =
      "# keep-wanxiang-comment\n"
      "patch:\n"
      "  \"menu/page_size\": 6  # equal-to-global initially\n"
      "  \"switches/@0/reset\": 0\n";
  WriteTextFile(env.user_dir / L"default.custom.yaml", initial_default_custom);
  WriteTextFile(env.user_dir / L"wanxiang.custom.yaml",
                initial_wanxiang_custom);

  RimeTraits traits = env.MakeTraits();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  rime.api->initialize(&traits);
  CHECK(rime.api->deploy_config_file("default.yaml", "config_version"));
  CHECK(rime.api->deploy_config_file("weasel.yaml", "config_version"));
  CHECK(rime.api->run_task("workspace_update"));

  RimeModule* levers_mod = rime.api->find_module("levers");
  CHECK(levers_mod && levers_mod->get_api);
  auto* levers = reinterpret_cast<RimeLeversApi*>(levers_mod->get_api());
  CHECK(levers != nullptr);

  auto find_override = [](const hare::SwitcherSnapshot& snap,
                          const std::string& sid)
      -> const hare::SchemaPageSizeOverride* {
    for (const auto& ov : snap.page_size_overrides) {
      if (ov.schema_id == sid)
        return &ov;
    }
    return nullptr;
  };

  auto read_compiled_page_size = [&](const std::string& sid) -> int {
    RimeConfig cfg = {nullptr};
    if (!rime.api->schema_open(sid.c_str(), &cfg))
      return -1;
    int ps = -1;
    rime.api->config_get_int(&cfg, "menu/page_size", &ps);
    rime.api->config_close(&cfg);
    return ps;
  };

  hare::SettingsDeploymentHooks hooks;
  hooks.maintenance = MakeOfflineMaintenanceHooks(run_id, "uat2_ps");

  // 1. Equal-valued explicit override MUST still be detected (6 == 6).
  {
    const auto snap = hare::ReadSwitcherSettings(rime.api, levers, env.user_dir,
                                                 env.shared_dir);
    CHECK_MSG(snap.ok, snap.diagnostic);
    CHECK(snap.global_page_size == 6);
    const auto* wx = find_override(snap, "wanxiang");
    CHECK_MSG(wx != nullptr, "Equal-valued explicit override must be reported");
    CHECK(wx->effective_page_size == 6 && wx->direct_custom_patch &&
          !wx->source_defined);
    const auto* hc = find_override(snap, "hardcoded_sch");
    CHECK_MSG(hc != nullptr, "Source-defined override must be reported");
    CHECK(hc->effective_page_size == 8 && !hc->direct_custom_patch &&
          hc->source_defined);
  }

  // 2. Different-valued override (global 5 vs wanxiang 6): ordinary save
  // WITHOUT opt-in leaves wanxiang.custom.yaml byte-for-byte untouched!
  {
    const std::string wx_before =
        ReadTextFile(env.user_dir / L"wanxiang.custom.yaml");
    const auto cur = hare::ReadSwitcherSettings(rime.api, levers, env.user_dir,
                                                env.shared_dir);
    hare::SwitcherApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.expected_default_snapshot = cur.default_custom_snapshot;
    req.expected_default_sha256 = cur.default_custom_sha256;
    req.expected_dependency_fingerprint = cur.dependency_fingerprint;
    req.changes.update_page_size = true;
    req.changes.page_size = 5;
    const auto res =
        hare::ExecuteSwitcherApplyTransaction(req, rime.api, levers, hooks);
    CHECK_MSG(res.Succeeded(), res.diagnostic);
    CHECK(res.synced_page_size_schemas.empty());
    CHECK(res.refreshed_snapshot.global_page_size == 5);
    const std::string wx_after =
        ReadTextFile(env.user_dir / L"wanxiang.custom.yaml");
    CHECK_MSG(wx_after == wx_before,
              "Ordinary global save must not touch wanxiang.custom.yaml");
    const auto* wx = find_override(res.refreshed_snapshot, "wanxiang");
    CHECK(wx && wx->effective_page_size == 6 && wx->direct_custom_patch &&
          !wx->source_defined);
    CHECK(read_compiled_page_size("wanxiang") == 6);
  }

  // 5b. Negative validation: reject traversal / unknown IDs with zero writes.
  {
    const std::string wx_before =
        ReadTextFile(env.user_dir / L"wanxiang.custom.yaml");
    for (const std::string& bad_id :
         {"../default", "unknown_schema", "wanxiang/evil"}) {
      const auto cur = hare::ReadSwitcherSettings(rime.api, levers,
                                                  env.user_dir, env.shared_dir);
      hare::SwitcherApplyRequest req;
      req.user_dir = env.user_dir;
      req.shared_dir = env.shared_dir;
      req.expected_default_snapshot = cur.default_custom_snapshot;
      req.expected_default_sha256 = cur.default_custom_sha256;
      req.expected_dependency_fingerprint = cur.dependency_fingerprint;
      req.expected_schema_custom_baselines = cur.schema_custom_baselines;
      req.changes.sync_page_size_schemas = {bad_id};
      const auto res =
          hare::ExecuteSwitcherApplyTransaction(req, rime.api, levers, hooks);
      CHECK(!res.Succeeded() &&
            res.code == hare::ConfigTransactionCode::kValidationFailed);
    }
    CHECK(ReadTextFile(env.user_dir / L"wanxiang.custom.yaml") == wx_before);
  }

  // 3. Explicit opt-in override removal even when global is ALREADY 5!
  {
    const auto cur = hare::ReadSwitcherSettings(rime.api, levers, env.user_dir,
                                                env.shared_dir);
    hare::SwitcherApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.expected_default_snapshot = cur.default_custom_snapshot;
    req.expected_default_sha256 = cur.default_custom_sha256;
    req.expected_dependency_fingerprint = cur.dependency_fingerprint;
    req.expected_schema_custom_baselines = cur.schema_custom_baselines;
    req.changes.sync_page_size_schemas = {"wanxiang"};
    const auto res =
        hare::ExecuteSwitcherApplyTransaction(req, rime.api, levers, hooks);
    CHECK_MSG(res.Succeeded(), res.diagnostic);
    CHECK(res.synced_page_size_schemas ==
          (std::vector<std::string>{"wanxiang"}));
    const std::string wx_after =
        ReadTextFile(env.user_dir / L"wanxiang.custom.yaml");
    CHECK(wx_after.find("# keep-wanxiang-comment") != std::string::npos);
    CHECK(wx_after.find("\"switches/@0/reset\": 0") != std::string::npos);
    CHECK(wx_after.find("menu/page_size") == std::string::npos);
    CHECK(read_compiled_page_size("wanxiang") == 5);
    CHECK(find_override(res.refreshed_snapshot, "wanxiang") == nullptr);
  }

  // 4. Source-defined schema hardcoded to 8 -> opt-in writes menu/page_size: 5.
  {
    const auto cur = hare::ReadSwitcherSettings(rime.api, levers, env.user_dir,
                                                env.shared_dir);
    hare::SwitcherApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.expected_default_snapshot = cur.default_custom_snapshot;
    req.expected_default_sha256 = cur.default_custom_sha256;
    req.expected_dependency_fingerprint = cur.dependency_fingerprint;
    req.expected_schema_custom_baselines = cur.schema_custom_baselines;
    req.changes.sync_page_size_schemas = {"hardcoded_sch"};
    const auto res =
        hare::ExecuteSwitcherApplyTransaction(req, rime.api, levers, hooks);
    CHECK_MSG(res.Succeeded(), res.diagnostic);
    CHECK(res.synced_page_size_schemas ==
          (std::vector<std::string>{"hardcoded_sch"}));
    CHECK(read_compiled_page_size("hardcoded_sch") == 5);
    const auto* hc = find_override(res.refreshed_snapshot, "hardcoded_sch");
    CHECK(hc && hc->effective_page_size == 5 && hc->direct_custom_patch &&
          hc->source_defined);
  }

  // 5a. Rollback safety when schema deploy faults during opt-in sync.
  {
    const std::string wx_override_7 =
        "# rollback-guard\n"
        "patch:\n"
        "  \"menu/page_size\": 7\n";
    WriteTextFile(env.user_dir / L"wanxiang.custom.yaml", wx_override_7);
    // Advance mtime past the current integer second so librime does not skip
    // recompiling build/wanxiang.schema.yaml after step 3 in the same second.
    {
      const fs::path wx_custom = env.user_dir / L"wanxiang.custom.yaml";
      std::error_code tec;
      const auto ftime = fs::last_write_time(wx_custom, tec);
      CHECK(!tec);
      fs::last_write_time(wx_custom, ftime + std::chrono::seconds(2), tec);
      CHECK(!tec);
    }
    CHECK(rime.api->deploy_schema(
        WideToUtf8((env.shared_dir / L"wanxiang.schema.yaml").wstring())
            .c_str()));
    CHECK(read_compiled_page_size("wanxiang") == 7);

    const auto cur = hare::ReadSwitcherSettings(rime.api, levers, env.user_dir,
                                                env.shared_dir);
    hare::SettingsDeploymentHooks fault_hooks = hooks;
    fault_hooks.faults.fail_deploy = true;
    hare::SwitcherApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.expected_default_snapshot = cur.default_custom_snapshot;
    req.expected_default_sha256 = cur.default_custom_sha256;
    req.expected_dependency_fingerprint = cur.dependency_fingerprint;
    req.expected_schema_custom_baselines = cur.schema_custom_baselines;
    req.changes.sync_page_size_schemas = {"wanxiang"};
    const auto res = hare::ExecuteSwitcherApplyTransaction(
        req, rime.api, levers, fault_hooks);
    CHECK(!res.Succeeded());
    CHECK(res.code == hare::ConfigTransactionCode::kDeployFailedRolledBack);
    CHECK(res.rolled_back);
    CHECK(ReadTextFile(env.user_dir / L"wanxiang.custom.yaml") ==
          wx_override_7);
    CHECK(read_compiled_page_size("wanxiang") == 7);
  }

  // 6. maintenance.open_dir allowlist + structured schemaPageOverrides wire
  // format + syncPageSizeSchemas dirty/apply flow via SchemasPanelController.
  {
    std::vector<std::wstring> sent;
    std::vector<std::string> opened_dirs;
    hare::SchemasPanelHostCallbacks cb;
    cb.resolve_target_dir = [&]() {
      hare::UserDirectoryResolution u;
      u.path = env.user_dir;
      return u;
    };
    cb.resolve_live_target_dir = cb.resolve_target_dir;
    cb.shared_dir = env.shared_dir;
    cb.post_message = [&](const std::wstring& m) { sent.push_back(m); };
    cb.read_switcher = [&]() {
      return hare::ReadSwitcherSettings(rime.api, levers, env.user_dir,
                                        env.shared_dir);
    };
    cb.apply_switcher = [&](const hare::SwitcherApplyRequest& req) {
      return hare::ExecuteSwitcherApplyTransaction(req, rime.api, levers, hooks);
    };
    cb.open_directory = [&](const std::string& dir_key,
                            std::string* /*out_diag*/) {
      opened_dirs.push_back(dir_key);
      return true;
    };
    cb.synchronous_workers_for_test = true;

    hare::SchemasPanelController ctrl(std::move(cb));
    const std::wstring us(1, L'\x1f');

    // Reject invalid dir values & extra fields with ZERO calls to open_directory.
    const std::vector<std::wstring> bad_open_msgs = {
        L"maintenance.open_dir" + us + L"request=1" + us + L"dir=../",
        L"maintenance.open_dir" + us + L"request=2" + us + L"dir=C:\\Windows",
        L"maintenance.open_dir" + us + L"request=3" + us + L"dir=temp",
        L"maintenance.open_dir" + us + L"request=4" + us + L"dir=USER",
        L"maintenance.open_dir" + us + L"request=5",
        L"maintenance.open_dir" + us + L"request=6" + us + L"dir=user" + us +
            L"extra=1",
    };
    for (const auto& msg : bad_open_msgs) {
      sent.clear();
      CHECK(ctrl.HandleMessage(msg));
      std::wstring verb;
      hare::SkinFields f;
      CHECK(!sent.empty() && hare::ParseSkinMessageStrict(sent.back(), &verb, &f));
      CHECK(verb == L"config.result" && f[L"ok"] == L"0" &&
            f[L"code"] == L"validation_failed");
    }
    CHECK(opened_dirs.empty());

    // Accept strictly user, install, log.
    for (const std::wstring& valid_dir : {L"user", L"install", L"log"}) {
      sent.clear();
      CHECK(ctrl.HandleMessage(L"maintenance.open_dir" + us + L"request=7" +
                               us + L"dir=" + valid_dir));
      std::wstring verb;
      hare::SkinFields f;
      CHECK(!sent.empty() && hare::ParseSkinMessageStrict(sent.back(), &verb, &f));
      CHECK(verb == L"config.result" && f[L"ok"] == L"1");
    }
    CHECK(opened_dirs == (std::vector<std::string>{"user", "install", "log"}));

    // Verify structured tab-delimited schemaPageOverrides wire record & opt-in sync.
    sent.clear();
    CHECK(ctrl.HandleMessage(L"schemas.list" + us + L"request=10" + us +
                             L"page=1" + us + L"refresh=1"));
    bool saw_structured_ov = false;
    for (const auto& m : sent) {
      std::wstring verb;
      hare::SkinFields f;
      if (hare::ParseSkinMessageStrict(m, &verb, &f) &&
          verb == L"schemas.state") {
        const std::wstring ov = f[L"schemaPageOverrides"];
        CHECK(f[L"savedPageSize"] == L"5");
        if (ov.find(L"wanxiang\t7\t1\t0\t") != std::wstring::npos &&
            ov.find(L"hardcoded_sch\t5\t1\t1\t") != std::wstring::npos) {
          saw_structured_ov = true;
        }
      }
    }
    CHECK_MSG(saw_structured_ov,
              "Expected structured tab-delimited schemaPageOverrides payload");

    const std::wstring rev_w =
        hare::ConfigurationCoordinator::AsciiToWide(ctrl.LatestRevision());
    CHECK(ctrl.HandleMessage(L"schemas.begin" + us + L"request=11" + us +
                             L"revision=" + rev_w));
    const std::wstring draft_w =
        hare::ConfigurationCoordinator::AsciiToWide(ctrl.ActiveDraftToken());
    CHECK(!ctrl.HasDirtyDraft());
    CHECK(ctrl.HandleMessage(L"schemas.options" + us + L"request=12" + us +
                             L"draft=" + draft_w + us +
                             L"syncPageSizeSchemas=wanxiang"));
    CHECK(ctrl.HasDirtyDraft());
    sent.clear();
    CHECK(ctrl.HandleMessage(L"schemas.apply" + us + L"request=13" + us +
                             L"draft=" + draft_w + us + L"revision=" + rev_w +
                             us + L"confirm=1"));
    CHECK(!ctrl.HasDirtyDraft());
    CHECK(read_compiled_page_size("wanxiang") == 5);
  }

  rime.api->finalize();
  std::cout << "[PASS] uat2_page_size_and_open_dir\n";
  return true;
}

// ============================================================================
// Case 15 (Audit Fixes): H1, H2, H3, and M5 multi-target safety regressions
// ============================================================================
bool RunUatAuditFixesCase(const fs::path& repo_root,
                          const std::string& run_id) {
  std::cout << "[CASE] uat_audit_fixes (" << ArchName() << ")\n";
  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;
  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "uat_audit_fixes"))
    return false;

  WriteTextFile(
      env.shared_dir / L"default.yaml",
      "config_version: \"1.0\"\n"
      "schema_list:\n"
      "  - schema: wanxiang\n"
      "  - schema: inherit_sch\n"
      "switcher:\n"
      "  hotkeys:\n"
      "    - Control+grave\n"
      "menu:\n"
      "  page_size: 5\n");
  WriteTextFile(
      env.shared_dir / L"weasel.yaml",
      "config_version: \"1.0\"\n"
      "style:\n"
      "  color_scheme: aqua\n");
  const std::string schema_tpl =
      "schema:\n"
      "  schema_id: %ID%\n"
      "  name: %NAME%\n"
      "  version: \"1.0\"\n"
      "menu:\n"
      "  __include: default:/menu\n"
      "engine:\n"
      "  processors:\n"
      "    - speller\n"
      "  segmentors:\n"
      "    - abc_segmentor\n"
      "  translators:\n"
      "    - echo_translator\n";
  auto write_schema = [&](const std::string& id, const std::string& name) {
    std::string body = schema_tpl;
    const size_t p1 = body.find("%ID%");
    body.replace(p1, 4, id);
    const size_t p2 = body.find("%NAME%");
    body.replace(p2, 6, name);
    WriteTextFile(env.shared_dir / (std::wstring(id.begin(), id.end()) +
                                    L".schema.yaml"),
                  body);
  };
  write_schema("wanxiang", "万象拼音");
  write_schema("inherit_sch", "继承方案");

  RimeTraits traits = env.MakeTraits();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  rime.api->initialize(&traits);
  CHECK(rime.api->deploy_config_file("default.yaml", "config_version"));
  CHECK(rime.api->deploy_config_file("weasel.yaml", "config_version"));
  CHECK(rime.api->run_task("workspace_update"));

  RimeModule* levers_mod = rime.api->find_module("levers");
  CHECK(levers_mod && levers_mod->get_api);
  auto* levers = reinterpret_cast<RimeLeversApi*>(levers_mod->get_api());
  CHECK(levers != nullptr);

  auto read_compiled_ps = [&](const std::string& cfg_name,
                              bool is_schema) -> int {
    RimeConfig cfg = {nullptr};
    const bool ok = is_schema ? (rime.api->schema_open(cfg_name.c_str(), &cfg) != False)
                              : (rime.api->config_open(cfg_name.c_str(), &cfg) != False);
    if (!ok)
      return -1;
    int ps = -1;
    rime.api->config_get_int(&cfg, "menu/page_size", &ps);
    rime.api->config_close(&cfg);
    return ps;
  };
  auto bump_mtime = [](const fs::path& p, int seconds = 2) {
    std::error_code ec;
    const auto t = fs::last_write_time(p, ec);
    if (!ec) {
      fs::last_write_time(p, t + std::chrono::seconds(seconds), ec);
    }
  };
  auto tamper_schema_stage = [&]() {
    for (const auto& entry : fs::directory_iterator(env.user_dir)) {
      const std::wstring fn = entry.path().filename().wstring();
      if (fn.rfind(L".hare-s9.wanxiang.custom.yaml.tmp.", 0) == 0) {
        WriteTextFile(entry.path(), "patch:\n  \"menu/page_size\": 99\n");
      }
    }
  };
  auto has_recovery_target = [](const hare::SwitcherApplyResult& res,
                                const hare::ConfigTarget& t) {
    for (const auto& rec : res.recovery_targets) {
      if (rec.target == t)
        return true;
    }
    return false;
  };

  const fs::path def_custom = env.user_dir / L"default.custom.yaml";
  const fs::path wx_custom = env.user_dir / L"wanxiang.custom.yaml";
  hare::SettingsDeploymentHooks base_hooks;
  base_hooks.maintenance = MakeOfflineMaintenanceHooks(run_id, "uat_audit");

  // --- H1b + M5: Initially absent default.custom.yaml ---
  // M5: Step 1 creates default.custom.yaml (4), Step 2 fails via staged tamper
  // -> rollback removes default.custom.yaml AND runs workspace_update so
  // inherit_sch reverts from 4 back to 5!
  {
    WriteTextFile(wx_custom, "patch:\n  \"menu/page_size\": 6\n");
    bump_mtime(wx_custom, 2);
    CHECK(rime.api->deploy_schema(
        WideToUtf8((env.shared_dir / L"wanxiang.schema.yaml").wstring())
            .c_str()));
    CHECK(read_compiled_ps("default", false) == 5);
    CHECK(read_compiled_ps("inherit_sch", true) == 5);
    CHECK(read_compiled_ps("wanxiang", true) == 6);
    CHECK(!fs::exists(def_custom));

    const auto cur = hare::ReadSwitcherSettings(rime.api, levers, env.user_dir,
                                                env.shared_dir);
    hare::SettingsDeploymentHooks hooks = base_hooks;
    int pre_lock_calls = 0;
    hooks.faults.before_publish_lock = [&]() {
      ++pre_lock_calls;
      if (pre_lock_calls == 2) {
        tamper_schema_stage();
      }
    };
    hare::SwitcherApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.expected_default_snapshot = cur.default_custom_snapshot;
    req.expected_default_sha256 = cur.default_custom_sha256;
    req.expected_dependency_fingerprint = cur.dependency_fingerprint;
    req.expected_schema_custom_baselines = cur.schema_custom_baselines;
    req.changes.update_page_size = true;
    req.changes.page_size = 4;
    req.changes.sync_page_size_schemas = {"wanxiang"};

    const auto res =
        hare::ExecuteSwitcherApplyTransaction(req, rime.api, levers, hooks);
    CHECK_MSG(res.code == hare::ConfigTransactionCode::kDeployFailedRolledBack,
              "M5 code=" + std::string(hare::ConfigTransactionCodeString(res.code)) +
                  " diag=" + res.diagnostic);
    CHECK(res.rolled_back && !res.recovery_required);
    CHECK(!fs::exists(def_custom));
    CHECK(read_compiled_ps("default", false) == 5);
    CHECK_MSG(read_compiled_ps("inherit_sch", true) == 5,
              "M5 inherit_sch stuck at " +
                  std::to_string(read_compiled_ps("inherit_sch", true)));
    CHECK(read_compiled_ps("wanxiang", true) == 6);
  }

  // H1b: Initially absent default.custom.yaml created in Step 1, then
  // externally modified before Step 2 fails -> absent rollback MUST NOT
  // relocate or overwrite external content!
  {
    CHECK(!fs::exists(def_custom));
    const std::string ext_absent_body = "# external-edit-absent\npatch:\n  \"menu/page_size\": 9\n";
    const auto cur = hare::ReadSwitcherSettings(rime.api, levers, env.user_dir,
                                                env.shared_dir);
    hare::SettingsDeploymentHooks hooks = base_hooks;
    int pre_lock_calls = 0;
    hooks.faults.before_publish_lock = [&]() {
      ++pre_lock_calls;
      if (pre_lock_calls == 2) {
        WriteTextFile(def_custom, ext_absent_body);
        tamper_schema_stage();
      }
    };
    hare::SwitcherApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.expected_default_snapshot = cur.default_custom_snapshot;
    req.expected_default_sha256 = cur.default_custom_sha256;
    req.expected_dependency_fingerprint = cur.dependency_fingerprint;
    req.expected_schema_custom_baselines = cur.schema_custom_baselines;
    req.changes.update_page_size = true;
    req.changes.page_size = 4;
    req.changes.sync_page_size_schemas = {"wanxiang"};

    const auto res =
        hare::ExecuteSwitcherApplyTransaction(req, rime.api, levers, hooks);
    CHECK_MSG(res.code == hare::ConfigTransactionCode::kRecoveryRequired,
              "H1b code=" + std::string(hare::ConfigTransactionCodeString(res.code)) +
                  " diag=" + res.diagnostic);
    CHECK(res.recovery_required);
    CHECK(has_recovery_target(res, {hare::ConfigTargetKind::kDefault, ""}));
    CHECK_MSG(ReadTextFile(def_custom) == ext_absent_body,
              "H1b overwrote or relocated external default.custom.yaml!");
  }

  // Prepare existing default.custom.yaml=6 and wanxiang.custom.yaml=6 for H1a/H2/H3.
  const std::string def_6 = "patch:\n  \"menu/page_size\": 6\n";
  const std::string wx_6 = "patch:\n  \"menu/page_size\": 6\n";
  WriteTextFile(def_custom, def_6);
  WriteTextFile(wx_custom, wx_6);
  bump_mtime(def_custom, 4);
  bump_mtime(wx_custom, 4);
  CHECK(rime.api->deploy_config_file("default.yaml", "config_version"));
  CHECK(rime.api->run_task("workspace_update"));
  CHECK(read_compiled_ps("default", false) == 6);
  CHECK(read_compiled_ps("wanxiang", true) == 6);

  // --- H1a: Existing default.custom.yaml modified externally after Step 1 ---
  // release -> Step 2 fails -> compensation MUST NOT clobber external edit!
  {
    const std::string ext_def_9 = "# external-edit-existing\npatch:\n  \"menu/page_size\": 9\n";
    const auto cur = hare::ReadSwitcherSettings(rime.api, levers, env.user_dir,
                                                env.shared_dir);
    hare::SettingsDeploymentHooks hooks = base_hooks;
    int after_rel_calls = 0;
    int pre_lock_calls = 0;
    hooks.faults.after_maintenance_release = [&]() {
      ++after_rel_calls;
      if (after_rel_calls == 1) {
        WriteTextFile(def_custom, ext_def_9);
      }
    };
    hooks.faults.before_publish_lock = [&]() {
      ++pre_lock_calls;
      if (pre_lock_calls == 2) {
        tamper_schema_stage();
      }
    };
    hare::SwitcherApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.expected_default_snapshot = cur.default_custom_snapshot;
    req.expected_default_sha256 = cur.default_custom_sha256;
    req.expected_dependency_fingerprint = cur.dependency_fingerprint;
    req.expected_schema_custom_baselines = cur.schema_custom_baselines;
    req.changes.update_page_size = true;
    req.changes.page_size = 4;
    req.changes.sync_page_size_schemas = {"wanxiang"};

    const auto res =
        hare::ExecuteSwitcherApplyTransaction(req, rime.api, levers, hooks);
    CHECK_MSG(res.code == hare::ConfigTransactionCode::kRecoveryRequired,
              "H1a code=" + std::string(hare::ConfigTransactionCodeString(res.code)) +
                  " diag=" + res.diagnostic);
    CHECK(res.recovery_required);
    CHECK(has_recovery_target(res, {hare::ConfigTargetKind::kDefault, ""}));
    CHECK_MSG(ReadTextFile(def_custom) == ext_def_9,
              "H1a overwrote external default.custom.yaml!");
    bool saw_orig_bak = false;
    for (const auto& rec : res.recovery_targets) {
      if (rec.target == hare::ConfigTarget{hare::ConfigTargetKind::kDefault, ""} &&
          !rec.backup_path.empty() &&
          ReadTextFile(rec.backup_path) == def_6) {
        saw_orig_bak = true;
      }
    }
    CHECK_MSG(saw_orig_bak, "H1a recovery backup must contain original def_6");
  }

  // --- H3 (original backup path when compensation transaction fails) ---
  {
    WriteTextFile(def_custom, def_6);
    WriteTextFile(wx_custom, wx_6);
    bump_mtime(def_custom, 5);
    bump_mtime(wx_custom, 5);
    CHECK(rime.api->deploy_config_file("default.yaml", "config_version"));
    CHECK(rime.api->run_task("workspace_update"));

    const std::string ext_def_9 = "# ext-before-comp\npatch:\n  \"menu/page_size\": 9\n";
    const auto cur = hare::ReadSwitcherSettings(rime.api, levers, env.user_dir,
                                                env.shared_dir);
    hare::SettingsDeploymentHooks hooks = base_hooks;
    int pre_lock_calls = 0;
    hooks.faults.before_publish_lock = [&]() {
      ++pre_lock_calls;
      if (pre_lock_calls == 2) {
        // Step 1 already completed cleanly with final_snapshot_matches_published==true.
        // External write now forces ExecuteSettingsTransaction(rb_req) to fail with kConflict!
        WriteTextFile(def_custom, ext_def_9);
        tamper_schema_stage();
      }
    };
    hare::SwitcherApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.expected_default_snapshot = cur.default_custom_snapshot;
    req.expected_default_sha256 = cur.default_custom_sha256;
    req.expected_dependency_fingerprint = cur.dependency_fingerprint;
    req.expected_schema_custom_baselines = cur.schema_custom_baselines;
    req.changes.update_page_size = true;
    req.changes.page_size = 4;
    req.changes.sync_page_size_schemas = {"wanxiang"};

    const auto res =
        hare::ExecuteSwitcherApplyTransaction(req, rime.api, levers, hooks);
    CHECK_MSG(res.code == hare::ConfigTransactionCode::kRecoveryRequired,
              "H3-orig-bak code=" +
                  std::string(hare::ConfigTransactionCodeString(res.code)));
    CHECK(res.recovery_required && !res.rolled_back);
    CHECK(ReadTextFile(def_custom) == ext_def_9);
    const hare::ConfigTarget kdef{hare::ConfigTargetKind::kDefault, ""};
    bool orig_bak_ok = false;
    for (const auto& rec : res.recovery_targets) {
      if (rec.target == kdef && !rec.backup_path.empty() &&
          ReadTextFile(rec.backup_path) == def_6) {
        orig_bak_ok = true;
      }
    }
    CHECK_MSG(orig_bak_ok,
              "H3 compensation failure must return original pre-edit def_6 backup path");
  }

  // --- H1 (compensation post-publish drift must escalate to kRecoveryRequired) ---
  {
    WriteTextFile(def_custom, def_6);
    WriteTextFile(wx_custom, wx_6);
    bump_mtime(def_custom, 6);
    bump_mtime(wx_custom, 6);
    CHECK(rime.api->deploy_config_file("default.yaml", "config_version"));
    CHECK(rime.api->run_task("workspace_update"));

    const std::string ext_after_comp = "# ext-after-comp\npatch:\n  \"menu/page_size\": 9\n";
    const auto cur = hare::ReadSwitcherSettings(rime.api, levers, env.user_dir,
                                                env.shared_dir);
    hare::SettingsDeploymentHooks hooks = base_hooks;
    int pre_lock_calls = 0;
    bool comp_started = false;
    hooks.faults.before_publish_lock = [&]() {
      ++pre_lock_calls;
      if (pre_lock_calls == 2) {
        comp_started = true;
        tamper_schema_stage();
      }
    };
    hooks.faults.after_maintenance_release = [&]() {
      if (comp_started) {
        comp_started = false;
        WriteTextFile(def_custom, ext_after_comp);
      }
    };
    hare::SwitcherApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.expected_default_snapshot = cur.default_custom_snapshot;
    req.expected_default_sha256 = cur.default_custom_sha256;
    req.expected_dependency_fingerprint = cur.dependency_fingerprint;
    req.expected_schema_custom_baselines = cur.schema_custom_baselines;
    req.changes.update_page_size = true;
    req.changes.page_size = 4;
    req.changes.sync_page_size_schemas = {"wanxiang"};

    const auto res =
        hare::ExecuteSwitcherApplyTransaction(req, rime.api, levers, hooks);
    CHECK_MSG(res.code == hare::ConfigTransactionCode::kRecoveryRequired,
              "H1-comp-drift code=" +
                  std::string(hare::ConfigTransactionCodeString(res.code)) +
                  " diag=" + res.diagnostic);
    CHECK(res.recovery_required && !res.rolled_back);
    CHECK(ReadTextFile(def_custom) == ext_after_comp);
    const hare::ConfigTarget kdef{hare::ConfigTargetKind::kDefault, ""};
    bool orig_bak_ok = false;
    for (const auto& rec : res.recovery_targets) {
      if (rec.target == kdef && !rec.backup_path.empty() &&
          ReadTextFile(rec.backup_path) == def_6) {
        orig_bak_ok = true;
      }
    }
    CHECK_MSG(orig_bak_ok,
              "H1 compensation post-publish drift must keep original def_6 backup path");
  }

  // Restore clean default=6, wanxiang=6.
  WriteTextFile(def_custom, def_6);
  WriteTextFile(wx_custom, wx_6);
  bump_mtime(def_custom, 7);
  bump_mtime(wx_custom, 6);
  CHECK(rime.api->deploy_config_file("default.yaml", "config_version"));
  CHECK(rime.api->run_task("workspace_update"));

  // --- H2: External edit to wanxiang.custom.yaml (6 -> 8) without redeploy ---
  // MUST return kConflict leaving 8 untouched (both with fingerprint and with
  // expected_dependency_fingerprint = 0 relying on baseline map).
  {
    const auto cur = hare::ReadSwitcherSettings(rime.api, levers, env.user_dir,
                                                env.shared_dir);
    const std::string ext_wx_8 = "# external-edit-unredeployed\npatch:\n  \"menu/page_size\": 8\n";
    WriteTextFile(wx_custom, ext_wx_8);

    for (uint64_t fp : {cur.dependency_fingerprint, uint64_t{0}}) {
      hare::SwitcherApplyRequest req;
      req.user_dir = env.user_dir;
      req.shared_dir = env.shared_dir;
      req.expected_default_snapshot = cur.default_custom_snapshot;
      req.expected_default_sha256 = cur.default_custom_sha256;
      req.expected_dependency_fingerprint = fp;
      req.expected_schema_custom_baselines = cur.schema_custom_baselines;
      req.changes.sync_page_size_schemas = {"wanxiang"};
      const auto res = hare::ExecuteSwitcherApplyTransaction(
          req, rime.api, levers, base_hooks);
      CHECK_MSG(res.code == hare::ConfigTransactionCode::kConflict,
                "H2 fp=" + std::to_string(fp) + " code=" +
                    hare::ConfigTransactionCodeString(res.code));
      CHECK(ReadTextFile(wx_custom) == ext_wx_8);
    }
  }

  // Restore clean default=6, wanxiang=6.
  WriteTextFile(def_custom, def_6);
  WriteTextFile(wx_custom, wx_6);
  bump_mtime(def_custom, 8);
  bump_mtime(wx_custom, 8);
  CHECK(rime.api->deploy_config_file("default.yaml", "config_version"));
  CHECK(rime.api->run_task("workspace_update"));
  CHECK(read_compiled_ps("default", false) == 6);
  CHECK(read_compiled_ps("wanxiang", true) == 6);

  // --- H3: Multi-target kRecoveryRequired on wanxiang compensates default ---
  // AND locks ONLY kSchema("wanxiang"), leaving kDefault unlocked!
  {
    const auto cur = hare::ReadSwitcherSettings(rime.api, levers, env.user_dir,
                                                env.shared_dir);
    hare::SettingsDeploymentHooks hooks = base_hooks;
    int after_ren_calls = 0;
    hooks.faults.after_publish_rename_out = [&]() {
      ++after_ren_calls;
      if (after_ren_calls == 2) {
        // Race a concurrent file into the vacated wanxiang.custom.yaml slot!
        WriteTextFile(wx_custom, "patch:\n  \"menu/page_size\": 77\n");
      }
    };
    hare::SwitcherApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.expected_default_snapshot = cur.default_custom_snapshot;
    req.expected_default_sha256 = cur.default_custom_sha256;
    req.expected_dependency_fingerprint = cur.dependency_fingerprint;
    req.expected_schema_custom_baselines = cur.schema_custom_baselines;
    req.changes.update_page_size = true;
    req.changes.page_size = 4;
    req.changes.sync_page_size_schemas = {"wanxiang"};

    const auto res =
        hare::ExecuteSwitcherApplyTransaction(req, rime.api, levers, hooks);
    CHECK_MSG(res.code == hare::ConfigTransactionCode::kRecoveryRequired,
              "H3 code=" + std::string(hare::ConfigTransactionCodeString(res.code)) +
                  " diag=" + res.diagnostic);
    CHECK_MSG(res.recovery_required && res.rolled_back,
              "H3 recovery=" + std::string(res.recovery_required ? "1" : "0") +
                  " rolled_back=" + (res.rolled_back ? "1" : "0") +
                  " diag=" + res.diagnostic);
    const hare::ConfigTarget expected_wx_target{
        hare::ConfigTargetKind::kSchema, "wanxiang"};
    CHECK_MSG(res.recovery_targets.size() == 1u &&
                  res.recovery_targets[0].target == expected_wx_target,
              "H3 unexpected recovery_targets count=" +
                  std::to_string(res.recovery_targets.size()));
    CHECK(ReadTextFile(def_custom) == def_6);
    CHECK(read_compiled_ps("default", false) == 6);
  }

  // H3 controller verification: SchemasPanel marks ONLY kSchema("wanxiang")!
  {
    WriteTextFile(def_custom, def_6);
    WriteTextFile(wx_custom, wx_6);
    bump_mtime(def_custom, 10);
    bump_mtime(wx_custom, 10);
    CHECK(rime.api->deploy_config_file("default.yaml", "config_version"));
    CHECK(rime.api->run_task("workspace_update"));

    hare::ConfigurationCoordinator coord;
    std::vector<std::wstring> sent;
    hare::SchemasPanelHostCallbacks cb;
    cb.resolve_target_dir = [&]() {
      hare::UserDirectoryResolution u;
      u.path = env.user_dir;
      return u;
    };
    cb.resolve_live_target_dir = cb.resolve_target_dir;
    cb.shared_dir = env.shared_dir;
    cb.post_message = [&](const std::wstring& m) { sent.push_back(m); };
    cb.read_switcher = [&]() {
      return hare::ReadSwitcherSettings(rime.api, levers, env.user_dir,
                                        env.shared_dir);
    };
    cb.apply_switcher = [&](const hare::SwitcherApplyRequest& req) {
      hare::SettingsDeploymentHooks hooks = base_hooks;
      int after_ren_calls = 0;
      hooks.faults.after_publish_rename_out = [&]() {
        ++after_ren_calls;
        if (after_ren_calls == 2) {
          WriteTextFile(wx_custom, "patch:\n  \"menu/page_size\": 88\n");
        }
      };
      return hare::ExecuteSwitcherApplyTransaction(req, rime.api, levers,
                                                   hooks);
    };
    cb.synchronous_workers_for_test = true;

    hare::SchemasPanelController ctrl(std::move(cb), &coord);
    const std::wstring us(1, L'\x1f');
    CHECK(ctrl.HandleMessage(L"schemas.list" + us + L"request=1" + us +
                             L"page=1" + us + L"refresh=1"));
    const std::wstring rev_w =
        hare::ConfigurationCoordinator::AsciiToWide(ctrl.LatestRevision());
    CHECK(ctrl.HandleMessage(L"schemas.begin" + us + L"request=2" + us +
                             L"revision=" + rev_w));
    const std::wstring draft_w =
        hare::ConfigurationCoordinator::AsciiToWide(ctrl.ActiveDraftToken());
    CHECK(ctrl.HandleMessage(L"schemas.options" + us + L"request=3" + us +
                             L"draft=" + draft_w + us + L"pageSize=4" + us +
                             L"syncPageSizeSchemas=wanxiang"));
    sent.clear();
    CHECK(ctrl.HandleMessage(L"schemas.apply" + us + L"request=4" + us +
                             L"draft=" + draft_w + us + L"revision=" + rev_w +
                             us + L"confirm=1"));
    CHECK(coord.IsRecoveryRequired(
        {hare::ConfigTargetKind::kSchema, "wanxiang"}));
    CHECK(!coord.IsRecoveryRequired({hare::ConfigTargetKind::kDefault, ""}));
    bool saw_recovery_summary = false;
    for (const auto& m : sent) {
      if (m.find(L"wanxiang.custom.yaml") != std::wstring::npos &&
          m.find(L"recoveryRequired=1") != std::wstring::npos) {
        saw_recovery_summary = true;
      }
    }
    CHECK(saw_recovery_summary);
  }

  rime.api->finalize();
  std::cout << "[PASS] uat_audit_fixes\n";
  return true;
}

// Spawns a fresh child process for each independent Rime lifecycle case.
bool RunUserDictionaryServiceCase(const fs::path& repo_root,
                                  const std::string& run_id) {
  std::cout << "[CASE] user_dictionary_service (" << ArchName() << ")\n";
  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "user_dictionary_service"))
    return false;

  const fs::path unicode_dir = env.root / L"词典测试";
  std::error_code ec;
  fs::create_directories(unicode_dir, ec);
  CHECK(!ec);

  // 1) Boundary & contract validation (null / unprovided / empty / whitespace)
  {
    std::vector<std::string> dicts = {"stale"};
    int count = 77;
    std::string diag;
    const fs::path dummy = unicode_dir / L"dummy.txt";

    CHECK(!hare::ListUserDicts(nullptr, &dicts, &diag) && dicts.empty() &&
          !diag.empty());
    CHECK(!hare::BackupUserDict(nullptr, "hare_ud_test", &diag) &&
          !diag.empty());
    CHECK(!hare::RestoreUserDict(nullptr, dummy, &diag) && !diag.empty());
    CHECK(!hare::ExportUserDict(nullptr, "hare_ud_test", dummy, &count,
                                &diag) &&
          count == 0 && !diag.empty());
    count = 77;
    CHECK(!hare::ImportUserDict(nullptr, "hare_ud_test", dummy, &count,
                                &diag) &&
          count == 0 && !diag.empty());

    RimeLeversApi empty_api = {};
    RIME_STRUCT_INIT(RimeLeversApi, empty_api);
    CHECK(!hare::ListUserDicts(&empty_api, &dicts, &diag) && !diag.empty());
    CHECK(!hare::BackupUserDict(&empty_api, "hare_ud_test", &diag) &&
          !diag.empty());
    CHECK(!hare::RestoreUserDict(&empty_api, dummy, &diag) && !diag.empty());
    CHECK(!hare::ExportUserDict(&empty_api, "hare_ud_test", dummy, &count,
                                &diag) &&
          !diag.empty());
    CHECK(!hare::ImportUserDict(&empty_api, "hare_ud_test", dummy, &count,
                                &diag) &&
          !diag.empty());

    RimeLeversApi truncated_api = {};
    truncated_api.data_size = 0;
    CHECK(!hare::ListUserDicts(&truncated_api, &dicts, &diag) && !diag.empty());
    CHECK(!hare::BackupUserDict(&truncated_api, "hare_ud_test", &diag) &&
          !diag.empty());
    CHECK(!hare::RestoreUserDict(&truncated_api, dummy, &diag) && !diag.empty());
    CHECK(!hare::ExportUserDict(&truncated_api, "hare_ud_test", dummy, &count,
                                &diag) &&
          !diag.empty());
    CHECK(!hare::ImportUserDict(&truncated_api, "hare_ud_test", dummy, &count,
                                &diag) &&
          !diag.empty());
  }

  // 2) Real librime 1.19.0 round-trip with Unicode paths
  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;

  RimeTraits traits = env.MakeTraits();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  rime.api->initialize(&traits);
  CHECK(rime.api->run_task("installation_update") != False);

  RimeModule* levers_mod = rime.api->find_module("levers");
  CHECK(levers_mod && levers_mod->get_api);
  auto* levers = reinterpret_cast<RimeLeversApi*>(levers_mod->get_api());
  CHECK(levers != nullptr);

  {
    std::string diag;
    std::vector<std::string> dicts;
    int count = 0;
    const fs::path dummy = unicode_dir / L"dummy.txt";

    CHECK(!hare::ListUserDicts(levers, nullptr, &diag) && !diag.empty());
    CHECK(!hare::BackupUserDict(levers, "", &diag) && !diag.empty());
    CHECK(!hare::BackupUserDict(levers, "   \t ", &diag) && !diag.empty());
    CHECK(!hare::RestoreUserDict(levers, fs::path(), &diag) && !diag.empty());
    CHECK(!hare::ExportUserDict(levers, "", dummy, &count, &diag) &&
          !diag.empty());
    CHECK(!hare::ExportUserDict(levers, "hare_ud_test", fs::path(), &count,
                                &diag) &&
          !diag.empty());
    CHECK(!hare::ImportUserDict(levers, " \r\n ", dummy, &count, &diag) &&
          !diag.empty());
    CHECK(!hare::ImportUserDict(levers, "hare_ud_test", fs::path(), &count,
                                &diag) &&
          !diag.empty());

    const fs::path nul_path(std::wstring(L"foo\0bar.txt", 11));
    CHECK(!hare::RestoreUserDict(levers, nul_path, &diag) && !diag.empty());
    count = 77;
    CHECK(!hare::ExportUserDict(levers, "hare_ud_test", nul_path, &count,
                                &diag) &&
          count == 0 && !diag.empty());
    count = 77;
    CHECK(!hare::ImportUserDict(levers, "hare_ud_test", nul_path, &count,
                                &diag) &&
          count == 0 && !diag.empty());

    const fs::path snap_path = unicode_dir / L"hare_ud_test.userdb.txt";
    CHECK(WriteTextFile(
        snap_path,
        "# Rime user dictionary\n"
        "#@/db_name\thare_ud_test\n"
        "#@/db_type\tuserdb\n"
        "#@/rime_version\t1.19.0\n"
        "#@/tick\t6\n"
        "#@/user_id\ttest-hare-ud\n"
        "ce shi \t测试词条\tc=2 d=1 t=5\n"
        "zi hao \t紫毫输入法\tc=3 d=1 t=6\n"));

    CHECK_MSG(hare::RestoreUserDict(levers, snap_path, &diag), diag);

    CHECK_MSG(hare::ListUserDicts(levers, &dicts, &diag), diag);
    CHECK(std::find(dicts.begin(), dicts.end(), "hare_ud_test") != dicts.end());

    const fs::path export_path_1 = unicode_dir / L"export_1.txt";
    int exported_1 = 0;
    CHECK_MSG(hare::ExportUserDict(levers, "hare_ud_test", export_path_1,
                                   &exported_1, &diag),
              diag);
    CHECK(exported_1 >= 2);
    const std::string exported_text_1 = ReadTextFile(export_path_1);
    CHECK(exported_text_1.find("测试词条") != std::string::npos);
    CHECK(exported_text_1.find("紫毫输入法") != std::string::npos);

    const fs::path import_path = unicode_dir / L"import_extra.txt";
    CHECK(WriteTextFile(import_path, "新词条\txin ci tiao\t7\n"));
    int imported = 0;
    CHECK_MSG(hare::ImportUserDict(levers, "hare_ud_test", import_path,
                                   &imported, &diag),
              diag);
    CHECK(imported >= 1);

    const fs::path export_path_2 = unicode_dir / L"export_2.txt";
    int exported_2 = 0;
    CHECK_MSG(hare::ExportUserDict(levers, "hare_ud_test", export_path_2,
                                   &exported_2, &diag),
              diag);
    CHECK(exported_2 >= 3);
    const std::string exported_text_2 = ReadTextFile(export_path_2);
    CHECK(exported_text_2.find("新词条") != std::string::npos);

    CHECK_MSG(hare::BackupUserDict(levers, "hare_ud_test", &diag), diag);
    char sync_dir_buf[MAX_PATH] = {};
    rime.api->get_user_data_sync_dir(sync_dir_buf, _countof(sync_dir_buf));
    const fs::path backup_path =
        fs::path(hare::ConfigurationCoordinator::Utf8ToWide(sync_dir_buf)) /
        L"hare_ud_test.userdb.txt";
    CHECK(fs::exists(backup_path));
    CHECK(ReadTextFile(backup_path).find("新词条") != std::string::npos);
  }

  rime.api->finalize();
  return true;
}

bool RunDictionarySettingsWorkerCase(const fs::path& repo_root,
                                     const std::string& run_id) {
  std::cout << "[CASE] dictionary_settings_worker (" << ArchName() << ")\n";
  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "dictionary_settings_worker"))
    return false;

  const fs::path unicode_dir = env.root / L"词典工作线程";
  std::error_code ec;
  fs::create_directories(unicode_dir, ec);
  CHECK(!ec);

  static std::atomic<int> s_cloud_ops{0};
  s_cloud_ops.store(0);
  hare::SetCloudSyncActivityObserverForTest(
      [](const char*) { s_cloud_ops.fetch_add(1); });
  struct ObserverGuard {
    ~ObserverGuard() { hare::SetCloudSyncActivityObserverForTest(nullptr); }
  } obs_guard;

  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;

  // Test the exact production Configurator::Initialize sequence (setup +
  // deployer_initialize, NO extra rime->initialize call!) via SettingsWorker.
  std::atomic<bool> drifted{false};
  hare::MaintenanceAcquireStatus fake_maint =
      hare::MaintenanceAcquireStatus::kRunningOk;
  bool fake_end_ok = true;
  bool rime_initialized = false;

  hare::SettingsRimeOps ops;
  ops.ensure_user_dir = [&](std::string*) { return true; };
  ops.initialize_rime = [&](std::string*) {
    RimeTraits traits = env.MakeTraits();
    rime.api->setup(&traits);
    rime.api->deployer_initialize(&traits);
    rime_initialized = true;
    return true;
  };
  ops.run_dictionary_operation =
      [&](const hare::DictionaryRequest& req) -> hare::DictionaryResult {
    RimeModule* levers_mod = rime.api->find_module("levers");
    auto* levers = levers_mod && levers_mod->get_api
                       ? reinterpret_cast<RimeLeversApi*>(levers_mod->get_api())
                       : nullptr;
    hare::DictionaryExecutionHooks hooks;
    hooks.check_user_dir_unchanged = [&]() { return !drifted.load(); };
    hooks.maintenance.mutex_name =
        L"Local\\HareDictWorkerTestMutex-" +
        std::to_wstring(::GetCurrentProcessId());
    hooks.maintenance.start_maintenance = [&]() { return fake_maint; };
    hooks.maintenance.end_maintenance = [&]() { return fake_end_ok; };
    return hare::ExecuteDictionaryOperationWithRime(req, rime.api, levers,
                                                    env.user_dir, hooks);
  };
  ops.finalize_rime = [&]() {
    if (rime_initialized) {
      rime.api->join_maintenance_thread();
      rime.api->finalize();
      rime_initialized = false;
    }
  };

  hare::UserDirectoryResolution bound_dir;
  bound_dir.path = env.user_dir;
  bound_dir.origin = hare::UserDirectoryOrigin::kDefault;
  hare::SettingsSession session(
      bound_dir,
      std::move(ops),
      [](hare::SettingsRime*) { return hare::CloudSettingsOps{}; });
  CHECK(session.Start([]() { return true; }, /*auto_load_cloud=*/false));

  // R13 + Gap 2: run dictionary ops through real SettingsSession with a dirty
  // Cloud section and dirty Coordinator draft; shutdown cleanly on timeout so
  // no worker lambda can ever dangle on stack references.
  session.SetSectionDirty(hare::SettingsSection::kCloudSync, true);
  hare::DocumentRevision rev;
  weasel::FileHashSnapshot snap_hash;
  CHECK(session.Coordinator().IssueRevision(
      hare::ConfigTarget{hare::ConfigTargetKind::kWeasel, ""}, snap_hash,
      "abc", 1, &rev));
  std::string draft_tok;
  CHECK(session.Coordinator().BeginDraft(
      "appearance", hare::ConfigTarget{hare::ConfigTargetKind::kWeasel, ""},
      rev.token, &draft_tok));
  CHECK(session.Coordinator().MarkDraftDirty(draft_tok, true));

  auto run_sync = [&](hare::DictionaryRequest req,
                      hare::DictionaryResult* out) -> bool {
    *out = {};
    hare::DictionaryController& dict = session.Dictionary();
    const bool ok_submit = [&]() {
      if (req.operation == hare::DictionaryOperationKind::kRefresh)
        return dict.Refresh();
      if (req.operation == hare::DictionaryOperationKind::kBackup)
        return dict.BackupSelected();
      if (req.operation == hare::DictionaryOperationKind::kExport)
        return dict.ExportSelected(req.file_path);
      if (req.operation == hare::DictionaryOperationKind::kRestore) {
        if (!dict.StageRestoreConfirmation(req.file_path))
          return false;
        return dict.ConfirmPendingOperation();
      }
      if (req.operation == hare::DictionaryOperationKind::kImport) {
        if (!dict.StageImportConfirmation(req.file_path))
          return false;
        return dict.ConfirmPendingOperation();
      }
      return false;
    }();
    if (!ok_submit)
      return false;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (session.HasPendingWork() &&
           std::chrono::steady_clock::now() < deadline) {
      session.DrainCompletions();
      if (session.HasPendingWork())
        ::Sleep(10);
    }
    if (session.HasPendingWork()) {
      session.Shutdown();
      CHECK_MSG(false, "dictionary_settings_worker timed out");
      return false;
    }
    const auto& snap = dict.Snapshot();
    out->ok = snap.last_ok;
    out->operation = snap.last_operation;
    out->status_code = snap.last_status_code;
    out->diagnostic = snap.last_diagnostic;
    out->has_dictionaries = snap.loaded;
    out->dictionaries = snap.dictionaries;
    out->record_count = snap.last_record_count;
    out->snapshot_path = snap.last_snapshot_path;
    out->sync_dir = snap.sync_dir;
    out->reload_pending = snap.reload_pending;
    out->reload_failed = snap.reload_failed;
    return true;
  };

  // 1) Refresh on empty catalog
  hare::DictionaryResult res;
  hare::DictionaryRequest r_refresh;
  r_refresh.operation = hare::DictionaryOperationKind::kRefresh;
  CHECK(run_sync(r_refresh, &res));
  CHECK_MSG(res.ok && res.has_dictionaries && res.dictionaries.empty(),
            res.status_code + ":" + res.diagnostic);

  // 2) Reject invalid .userdb.txt snapshot before maintenance
  const fs::path bad_snap = unicode_dir / L"坏快照.userdb.txt";
  CHECK(WriteTextFile(bad_snap, "not a valid rime snapshot\n"));
  hare::DictionaryRequest r_bad;
  r_bad.operation = hare::DictionaryOperationKind::kRestore;
  r_bad.file_path = bad_snap;
  CHECK(run_sync(r_bad, &res));
  CHECK(!res.ok && res.status_code == "dict_invalid_snapshot");

  // 3) Maintenance busy & server unreachable block unsafe execution
  const fs::path good_snap = unicode_dir / L"hare_p1_dict.userdb.txt";
  CHECK(WriteTextFile(
      good_snap,
      "# Rime user dictionary\n"
      "#@/db_name\thare_p1_dict\n"
      "#@/db_type\tuserdb\n"
      "#@/rime_version\t1.19.0\n"
      "#@/tick\t4\n"
      "#@/user_id\ttest-p1\n"
      "zi hao \t紫毫词库\tc=3 d=1 t=4\n"));
  fake_maint = hare::MaintenanceAcquireStatus::kBusy;
  hare::DictionaryRequest r_restore;
  r_restore.operation = hare::DictionaryOperationKind::kRestore;
  r_restore.file_path = good_snap;
  CHECK(run_sync(r_restore, &res));
  CHECK(!res.ok && res.status_code == "dict_maintenance_busy");

  fake_maint = hare::MaintenanceAcquireStatus::kServerUnreachable;
  CHECK(run_sync(r_restore, &res));
  CHECK(!res.ok && res.status_code == "dict_server_unreachable");

  // 4) Offline server absent allows restore and reports reload_pending=true
  fake_maint = hare::MaintenanceAcquireStatus::kServerAbsent;
  CHECK(run_sync(r_restore, &res));
  CHECK_MSG(res.ok && res.reload_pending && !res.reload_failed,
            res.status_code + ":" + res.diagnostic);
  CHECK(std::find(res.dictionaries.begin(), res.dictionaries.end(),
                  std::string("hare_p1_dict")) != res.dictionaries.end());

  // 5) Export & Import round-trip with verified counts and EndMaintenance fail
  fake_maint = hare::MaintenanceAcquireStatus::kRunningOk;
  fake_end_ok = true;
  const fs::path export_path = unicode_dir / L"导出词条.txt";
  hare::DictionaryRequest r_export;
  r_export.operation = hare::DictionaryOperationKind::kExport;
  r_export.dict_name = "hare_p1_dict";
  r_export.file_path = export_path;
  CHECK(run_sync(r_export, &res));
  CHECK_MSG(res.ok && res.record_count.value_or(0) >= 1 &&
                fs::exists(export_path),
            res.status_code + ":" + res.diagnostic);

  const fs::path import_path = unicode_dir / L"导入新词.txt";
  CHECK(WriteTextFile(import_path, "原生设置\tyuan sheng she zhi\t5\n"));
  fake_end_ok = false;  // Simulate EndMaintenance failure after commit!
  hare::DictionaryRequest r_import;
  r_import.operation = hare::DictionaryOperationKind::kImport;
  r_import.dict_name = "hare_p1_dict";
  r_import.file_path = import_path;
  CHECK(run_sync(r_import, &res));
  CHECK_MSG(res.ok && res.record_count.value_or(0) >= 1 && res.reload_failed,
            res.status_code + ":" + res.diagnostic);

  // 6) Backup snapshot creates file in sync dir
  fake_end_ok = true;
  hare::DictionaryRequest r_backup;
  r_backup.operation = hare::DictionaryOperationKind::kBackup;
  r_backup.dict_name = "hare_p1_dict";
  CHECK(run_sync(r_backup, &res));
  CHECK_MSG(res.ok && !res.snapshot_path.empty() &&
                fs::exists(res.snapshot_path),
            res.status_code + ":" + res.diagnostic);
  CHECK(ReadTextFile(res.snapshot_path).find("原生设置") != std::string::npos);

  // 7) User-dir drift rejected cleanly
  drifted.store(true);
  CHECK(run_sync(r_refresh, &res));
  CHECK(!res.ok && res.status_code == "dict_user_dir_changed");

  // 8) Dirty drafts on real SettingsSession preserved, single-thread Rime, zero cloud calls
  CHECK(session.IsSectionDirty(hare::SettingsSection::kCloudSync));
  CHECK(session.Coordinator().HasAnyDirtyDraft());
  CHECK(s_cloud_ops.load() == 0);
  const auto diag = session.Rime().Diagnostics();
  CHECK(!diag.cross_thread_violation);
  CHECK(diag.max_concurrent_calls <= 1);
  CHECK(diag.distinct_thread_count == 1u);

  session.Shutdown();
  return true;
}

bool RunPhase2SchemasNativeControllerCase(const fs::path& repo_root,
                                          const std::string& run_id) {
  std::cout << "[CASE] phase2_schemas_native_controller (" << ArchName()
            << ")\n";
  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "phase2_schemas_native_controller"))
    return false;

  CHECK(WriteTextFile(env.shared_dir / L"default.yaml",
                      "config_version: \"1.0\"\n"
                      "schema_list:\n"
                      "  - schema: alpha_sch\n"
                      "switcher:\n"
                      "  hotkeys:\n"
                      "    - Control+grave\n"
                      "    - F4\n"
                      "menu:\n"
                      "  page_size: 5\n"));
  CHECK(WriteTextFile(env.shared_dir / L"alpha_sch.schema.yaml",
                      "schema:\n"
                      "  schema_id: alpha_sch\n"
                      "  name: Alpha Pinyin\n"
                      "menu:\n"
                      "  page_size: 9\n"
                      "engine:\n"
                      "  processors:\n"
                      "    - ascii_composer\n"
                      "    - speller\n"
                      "  segmentors:\n"
                      "    - abc_segmentor\n"
                      "  translators:\n"
                      "    - echo_translator\n"
                      "  filters:\n"
                      "    - uniquifier\n"));
  CHECK(WriteTextFile(env.shared_dir / L"beta_sch.schema.yaml",
                      "schema:\n"
                      "  schema_id: beta_sch\n"
                      "  name: Beta Minimal\n"
                      "engine:\n"
                      "  processors:\n"
                      "    - speller\n"
                      "  segmentors:\n"
                      "    - abc_segmentor\n"
                      "  translators:\n"
                      "    - echo_translator\n"
                      "  filters:\n"
                      "    - uniquifier\n"));

  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;

  bool rime_inited = false;
  auto get_levers = [&]() -> RimeLeversApi* {
    RimeModule* m = rime.api->find_module("levers");
    return (m && m->get_api) ? reinterpret_cast<RimeLeversApi*>(m->get_api())
                             : nullptr;
  };
  auto make_hooks = [&]() {
    hare::SettingsDeploymentHooks hooks;
    hooks.maintenance.mutex_name =
        L"Local\\HareP2SchemasMutex-" +
        std::to_wstring(::GetCurrentProcessId());
    hooks.maintenance.start_maintenance = []() {
      return hare::MaintenanceAcquireStatus::kServerAbsent;
    };
    hooks.maintenance.end_maintenance = []() { return true; };
    return hooks;
  };

  hare::SettingsRimeOps ops;
  ops.ensure_user_dir = [](std::string*) { return true; };
  ops.initialize_rime = [&](std::string*) {
    RimeTraits traits = env.MakeTraits();
    rime.api->setup(&traits);
    rime.api->deployer_initialize(&traits);
    rime.api->initialize(&traits);
    rime_inited = true;
    if (!rime.api->deploy_config_file("default.yaml", "config_version"))
      return false;
    for (const wchar_t* sf :
         {L"alpha_sch.schema.yaml", L"beta_sch.schema.yaml"}) {
      const std::string p = WideToUtf8((env.shared_dir / sf).wstring());
      if (!rime.api->deploy_schema(p.c_str()))
        return false;
    }
    return true;
  };
  ops.read_switcher = [&]() {
    return hare::ReadSwitcherSettings(rime.api, get_levers(), env.user_dir,
                                      env.shared_dir);
  };
  ops.apply_switcher = [&](const hare::SwitcherApplyRequest& req) {
    return hare::ExecuteSwitcherApplyTransaction(req, rime.api, get_levers(),
                                                 make_hooks());
  };
  ops.redeploy_workspace = [&]() {
    return hare::ExecuteWorkspaceRedeploy(env.user_dir, env.shared_dir,
                                          rime.api, make_hooks());
  };
  ops.finalize_rime = [&]() {
    if (rime_inited) {
      rime.api->join_maintenance_thread();
      rime.api->finalize();
      rime_inited = false;
    }
  };

  hare::UserDirectoryResolution bound;
  bound.path = env.user_dir;
  bound.origin = hare::UserDirectoryOrigin::kDefault;
  hare::SettingsSessionCallbacks cbs;
  cbs.shared_dir = env.shared_dir;
  cbs.resolve_live_user_dir = [&]() { return bound; };
  cbs.discover_tools = [&](const hare::UserDirectoryResolution& dir) {
    hare::ExternalToolCatalog cat;
    cat.hare_user_dir = dir.path;
    return cat;
  };

  hare::SettingsSession session(
      bound, std::move(ops),
      [](hare::SettingsRime*) { return hare::CloudSettingsOps{}; },
      std::move(cbs));
  CHECK(session.Start([]() { return true; }, /*auto_load_cloud=*/false));

  auto wait_idle = [&]() {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (session.HasPendingWork() &&
           std::chrono::steady_clock::now() < deadline) {
      session.DrainCompletions();
      if (session.HasPendingWork())
        ::Sleep(10);
    }
    return !session.HasPendingWork();
  };

  session.Navigate(hare::SettingsRoute{hare::SettingsSection::kSchemas,
                                       hare::SettingsSubview::kNone});
  CHECK(wait_idle());
  CHECK_MSG(session.Schemas().State().loaded,
            session.Schemas().State().status_code + ":" +
                session.Schemas().State().diagnostic);
  CHECK(session.Schemas().State().enabled_schema_ids ==
        std::vector<std::string>({"alpha_sch"}));
  CHECK(session.Schemas().State().page_size == 5);
  CHECK(!session.Schemas().State().page_size_overrides.empty());

  // Enable beta_sch, reorder before alpha_sch, set page_size=7 + opt-in sync.
  session.Schemas().ToggleSchema("beta_sch", true);
  session.Schemas().MoveEnabledSchema("beta_sch", -1);
  session.Schemas().SetPageSize(7);
  session.Schemas().ToggleSyncPageSizeSchema("alpha_sch", true);
  CHECK(session.IsSectionDirty(hare::SettingsSection::kSchemas));
  CHECK(session.Schemas().Apply());
  CHECK(wait_idle());
  CHECK_MSG(!session.IsSectionDirty(hare::SettingsSection::kSchemas),
            session.Schemas().State().status_code + ":" +
                session.Schemas().State().diagnostic);
  CHECK(session.Schemas().State().enabled_schema_ids ==
        std::vector<std::string>({"beta_sch", "alpha_sch"}));
  CHECK(session.Schemas().State().page_size == 7);
  CHECK(fs::exists(env.user_dir / L"default.custom.yaml"));
  CHECK(ReadTextFile(env.user_dir / L"default.custom.yaml").find("beta_sch") !=
        std::string::npos);
  // Gap #4: verify alpha_sch.custom.yaml page_size sync and cleared override.
  CHECK(fs::exists(env.user_dir / L"alpha_sch.custom.yaml"));
  const std::string alpha_custom =
      ReadTextFile(env.user_dir / L"alpha_sch.custom.yaml");
  CHECK(alpha_custom.find("\"menu/page_size\": 7") != std::string::npos);
  const std::string alpha_built =
      ReadTextFile(env.user_dir / L"build" / L"alpha_sch.schema.yaml");
  CHECK(alpha_built.find("page_size: 7") != std::string::npos);
  bool alpha_eff_7 = false;
  for (const auto& ov : session.Schemas().State().page_size_overrides) {
    if (ov.schema_id == "alpha_sch") {
      alpha_eff_7 = (ov.effective_page_size == 7 && ov.direct_custom_patch);
    }
  }
  CHECK(alpha_eff_7);

  // Dirty draft preserved across Redeploy Saved Only.
  session.Schemas().SetPageSize(6);
  CHECK(session.IsSectionDirty(hare::SettingsSection::kSchemas));
  CHECK(session.Schemas().RequestRedeployOnly());
  CHECK(session.Schemas().State().redeploy_guard_open);
  CHECK(session.Schemas().ConfirmRedeploySavedOnly());
  CHECK(wait_idle());
  CHECK(session.IsSectionDirty(hare::SettingsSection::kSchemas));
  CHECK(session.Schemas().State().page_size == 6);
  CHECK(session.Schemas().State().reload_pending);

  session.Shutdown();
  return true;
}

bool RunPhase2PluginsNativeControllerCase(const fs::path& repo_root,
                                          const std::string& run_id) {
  std::cout << "[CASE] phase2_plugins_native_controller (" << ArchName()
            << ")\n";
  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "phase2_plugins_native_controller"))
    return false;

  WriteTextFile(env.shared_dir / L"lua" / L"hare_test_mod.lua",
                "local M = {}\n"
                "M.P = function(key, env) return 2 end\n"
                "M.T = function(input, seg, env) end\n"
                "M.F = function(input, env)\n"
                "  for cand in input:iter() do yield(cand) end\n"
                "end\n"
                "return M\n");
  WriteTextFile(env.shared_dir / L"lua" / L"hare" / L"symbols.lua",
                "return { P = function() return 2 end, F = function(i) for c in i:iter() do yield(c) end end }\n");
  WriteTextFile(env.shared_dir / L"lua" / L"hare" / L"symbols_data.lua",
                "return {}\n");
  WriteTextFile(env.shared_dir / L"default.yaml",
                "config_version: '0.40'\n"
                "schema_list:\n"
                "  - schema: lua_demo\n"
                "menu:\n"
                "  page_size: 5\n");
  WriteTextFile(env.shared_dir / L"lua_demo.schema.yaml",
                "schema:\n"
                "  schema_id: lua_demo\n"
                "  name: LuaDemo\n"
                "switches:\n"
                "  - name: ascii_mode\n"
                "    reset: 0\n"
                "    states: [ZH, EN]\n"
                "engine:\n"
                "  processors:\n"
                "    - ascii_composer\n"
                "    - lua_processor@*hare_test_mod*P\n"
                "    - speller\n"
                "  segmentors:\n"
                "    - abc_segmentor\n"
                "  translators:\n"
                "    - lua_translator@*hare_test_mod*T\n"
                "  filters:\n"
                "    - lua_filter@*hare_test_mod*F\n"
                "    - uniquifier\n");

  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;

  bool rime_inited = false;
  auto make_dep_hooks = [&]() {
    hare::SettingsDeploymentHooks hooks;
    hooks.maintenance.mutex_name =
        L"Local\\HareP2PluginsMutex-" +
        std::to_wstring(::GetCurrentProcessId());
    hooks.maintenance.start_maintenance = []() {
      return hare::MaintenanceAcquireStatus::kServerAbsent;
    };
    hooks.maintenance.end_maintenance = []() { return true; };
    return hooks;
  };
  auto make_sym_hooks = [&]() {
    hare::SymbolDeployHooks hooks;
    hooks.maintenance.mutex_name =
        L"Local\\HareP2SymbolsMutex-" +
        std::to_wstring(::GetCurrentProcessId());
    hooks.maintenance.start_maintenance = []() {
      return hare::MaintenanceAcquireStatus::kServerAbsent;
    };
    hooks.maintenance.end_maintenance = []() { return true; };
    return hooks;
  };

  hare::SettingsRimeOps ops;
  ops.ensure_user_dir = [](std::string*) { return true; };
  ops.initialize_rime = [&](std::string*) {
    RimeTraits traits = env.MakeTraits();
    rime.api->setup(&traits);
    rime.api->deployer_initialize(&traits);
    rime.api->initialize(&traits);
    rime_inited = true;
    if (!rime.api->deploy_config_file("default.yaml", "config_version"))
      return false;
    const std::string p =
        WideToUtf8((env.shared_dir / L"lua_demo.schema.yaml").wstring());
    if (!rime.api->deploy_schema(p.c_str()))
      return false;
    return true;
  };
  ops.read_schema_catalog = [&]() {
    return hare::ReadSchemaCatalog(rime.api, env.user_dir, env.shared_dir);
  };
  ops.read_plugins = [&](const std::string& sid) {
    return hare::ReadPluginSettings(rime.api, env.user_dir, env.shared_dir,
                                    sid);
  };
  ops.read_symbols = [&](const hare::SymbolReadRequest& req) {
    hare::SymbolSettingsLocation loc;
    loc.user_dir = env.user_dir;
    loc.shared_dir = env.shared_dir;
    loc.schema_id = req.schema_id;
    return hare::ReadSymbolSettings(rime.api, loc);
  };
  ops.apply_plugins = [&](const hare::PluginApplyRequest& req) {
    return hare::ExecutePluginApplyTransaction(req, rime.api, make_dep_hooks());
  };
  ops.apply_symbols = [&](const hare::SymbolApplyRequest& req) {
    return hare::ExecuteSymbolDeployTransaction(req, rime.api,
                                                make_sym_hooks());
  };
  ops.finalize_rime = [&]() {
    if (rime_inited) {
      rime.api->join_maintenance_thread();
      rime.api->finalize();
      rime_inited = false;
    }
  };

  hare::UserDirectoryResolution bound;
  bound.path = env.user_dir;
  bound.origin = hare::UserDirectoryOrigin::kDefault;
  hare::SettingsSessionCallbacks cbs;
  cbs.shared_dir = env.shared_dir;
  cbs.resolve_live_user_dir = [&]() { return bound; };

  hare::SettingsSession session(
      bound, std::move(ops),
      [](hare::SettingsRime*) { return hare::CloudSettingsOps{}; },
      std::move(cbs));
  CHECK(session.Start([]() { return true; }, /*auto_load_cloud=*/false));

  auto wait_idle = [&]() {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (session.HasPendingWork() &&
           std::chrono::steady_clock::now() < deadline) {
      session.DrainCompletions();
      if (session.HasPendingWork())
        ::Sleep(10);
    }
    return !session.HasPendingWork();
  };

  session.Navigate(hare::SettingsRoute{hare::SettingsSection::kPlugins,
                                       hare::SettingsSubview::kNone});
  CHECK(wait_idle());
  CHECK(session.Plugins().State().loaded);
  CHECK(session.Plugins().State().selected_schema_id == "lua_demo");
  CHECK(session.Plugins().State().count_all >= 4);

  // Cross-draft conflict: editing Symbols locks Plugins.
  CHECK(session.Plugins().SetSymbolsEnabled(true));
  CHECK(session.Plugins().State().plugins_readonly_by_conflict);
  CHECK(!session.Plugins().SetSwitchReset("sw:0", 1));

  // Commit Stage 8 hare.symbols on real librime.
  CHECK(session.Plugins().Apply());
  CHECK(wait_idle());
  CHECK_MSG(!session.IsSectionDirty(hare::SettingsSection::kPlugins),
            session.Plugins().State().status_code + ":" +
                session.Plugins().State().diagnostic);
  CHECK(session.Plugins().State().symbols_enabled);
  const std::string custom_after_sym =
      ReadTextFile(env.user_dir / L"lua_demo.custom.yaml");
  CHECK(custom_after_sym.find("hare.symbols") != std::string::npos);

  // Now toggle Lua filter off & deploy via PluginsSettingsController.
  std::string filter_id;
  for (const auto& lc : session.Plugins().State().effective_lua_components) {
    if (lc.pipeline == hare::LuaPipelineKind::kFilter &&
        lc.module_name.find("hare_test_mod") != std::string::npos) {
      filter_id = lc.item_id;
      break;
    }
  }
  CHECK(!filter_id.empty());
  CHECK(session.Plugins().SetLuaEnabled(filter_id, false));
  CHECK(session.Plugins().State().symbols_readonly_by_conflict);
  CHECK(session.Plugins().Apply());
  CHECK(wait_idle());
  CHECK_MSG(!session.IsSectionDirty(hare::SettingsSection::kPlugins),
            session.Plugins().State().status_code + ":" +
                session.Plugins().State().diagnostic);
  CHECK(ReadTextFile(env.user_dir / L"lua_demo.custom.yaml")
            .find("hare.symbols") != std::string::npos);
  // Gap #5: confirm filter is actually disabled in deployed config & snapshot,
  // then re-enable it cleanly and verify active again.
  bool found_disabled = false;
  for (const auto& lc : session.Plugins().State().effective_lua_components) {
    if (lc.item_id == filter_id) {
      found_disabled = !lc.enabled;
      break;
    }
  }
  CHECK(found_disabled);
  const std::string built_disabled =
      ReadTextFile(env.user_dir / L"build" / L"lua_demo.schema.yaml");
  CHECK(built_disabled.find("lua_filter@*hare_test_mod*F") ==
        std::string::npos);
  CHECK(session.Plugins().SetLuaEnabled(filter_id, true));
  CHECK(session.Plugins().Apply());
  CHECK(wait_idle());
  CHECK_MSG(!session.IsSectionDirty(hare::SettingsSection::kPlugins),
            session.Plugins().State().status_code + ":" +
                session.Plugins().State().diagnostic);
  bool found_reenabled = false;
  for (const auto& lc : session.Plugins().State().effective_lua_components) {
    if (lc.item_id == filter_id) {
      found_reenabled = lc.enabled;
      break;
    }
  }
  CHECK(found_reenabled);
  const std::string built_reenabled =
      ReadTextFile(env.user_dir / L"build" / L"lua_demo.schema.yaml");
  CHECK(built_reenabled.find("lua_filter@*hare_test_mod*F") !=
        std::string::npos);

  session.Shutdown();
  return true;
}

bool RunPhase2SlintStagedDataDiscoveryCase(const fs::path& repo_root,
                                           const std::string& run_id) {
  std::cout << "[CASE] phase2_slint_staged_data_discovery (" << ArchName()
            << ")\n";
#ifdef _WIN64
  const fs::path staged_bin = repo_root / L"output";
#else
  const fs::path staged_bin = repo_root / L"output" / L"Win32";
#endif
  const fs::path staged_data = repo_root / L"output" / L"data";
  CHECK(fs::exists(staged_bin / L"HareDeployer.exe"));
  CHECK(fs::exists(staged_bin / L"slint_cpp.dll"));
  CHECK(fs::exists(staged_bin / L"VCRUNTIME140.dll"));
  CHECK(fs::exists(staged_data / L"default.yaml"));
  CHECK(fs::exists(staged_data / L"luna_pinyin.schema.yaml"));
  CHECK(fs::exists(staged_data / L"lua" / L"hare" / L"symbols.lua"));
  CHECK(fs::exists(staged_data / L"lua" / L"hare" / L"symbols_data.lua"));

  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "phase2_slint_staged_data_discovery"))
    return false;

  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;

  RimeTraits traits = env.MakeTraits();
  const std::string staged_utf8 = WideToUtf8(staged_data.wstring());
  traits.shared_data_dir = staged_utf8.c_str();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  rime.api->initialize(&traits);
  CHECK(rime.api->deploy_config_file("default.yaml", "config_version"));
  const std::string luna_path =
      WideToUtf8((staged_data / L"luna_pinyin.schema.yaml").wstring());
  CHECK(rime.api->deploy_schema(luna_path.c_str()));

  RimeModule* levers_mod = rime.api->find_module("levers");
  auto* levers = (levers_mod && levers_mod->get_api)
                     ? reinterpret_cast<RimeLeversApi*>(levers_mod->get_api())
                     : nullptr;
  CHECK(levers != nullptr);

  const hare::SwitcherSnapshot sw =
      hare::ReadSwitcherSettings(rime.api, levers, env.user_dir, staged_data);
  CHECK_MSG(sw.ok && !sw.schemas.empty(), sw.diagnostic);

  hare::SymbolSettingsLocation loc;
  loc.user_dir = env.user_dir;
  loc.shared_dir = staged_data;
  loc.schema_id = "luna_pinyin";
  const hare::SymbolSettingsSnapshot sym =
      hare::ReadSymbolSettings(rime.api, loc);
  CHECK_MSG(sym.ok && sym.modules_present, sym.diagnostic);

  rime.api->join_maintenance_thread();
  rime.api->finalize();
  return true;
}

bool WriteSolidTestPng(const fs::path& path,
                       uint32_t w,
                       uint32_t h,
                       uint8_t r,
                       uint8_t g,
                       uint8_t b,
                       uint8_t a) {
  using Microsoft::WRL::ComPtr;
  ComPtr<IWICImagingFactory> wic;
  if (FAILED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(wic.ReleaseAndGetAddressOf())))) {
    return false;
  }
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapEncoder> enc;
  ComPtr<IWICBitmapFrameEncode> frame;
  WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
  std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4u);
  for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
    pixels[i * 4u + 0u] = b;
    pixels[i * 4u + 1u] = g;
    pixels[i * 4u + 2u] = r;
    pixels[i * 4u + 3u] = a;
  }
  return SUCCEEDED(wic->CreateStream(stream.ReleaseAndGetAddressOf())) &&
         SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
         SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr,
                                      enc.ReleaseAndGetAddressOf())) &&
         SUCCEEDED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
         SUCCEEDED(enc->CreateNewFrame(frame.ReleaseAndGetAddressOf(), nullptr)) &&
         SUCCEEDED(frame->Initialize(nullptr)) &&
         SUCCEEDED(frame->SetSize(w, h)) &&
         SUCCEEDED(frame->SetPixelFormat(&fmt)) &&
         SUCCEEDED(frame->WritePixels(h, w * 4u,
                                      static_cast<UINT>(pixels.size()),
                                      pixels.data())) &&
         SUCCEEDED(frame->Commit()) &&
         SUCCEEDED(enc->Commit());
}

bool RunPhase3AppearanceAndSkinsNativeCase(const fs::path& repo_root,
                                           const std::string& run_id) {
  std::cout << "[CASE] phase3_appearance_and_skins_native (" << ArchName()
            << ")\n";
  const HRESULT co_hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  struct CoUninitGuard {
    bool initialized = false;
    ~CoUninitGuard() {
      weasel::ResetPreviewGraphicsResources();
      if (initialized)
        ::CoUninitialize();
    }
  } com_guard{SUCCEEDED(co_hr)};
  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "phase3_appearance_and_skins_native"))
    return false;

  WriteTextFile(env.shared_dir / L"default.yaml",
                "config_version: '1'\n"
                "schema_list:\n"
                "  - schema: demo\n");
  WriteTextFile(env.shared_dir / L"weasel.yaml",
                "config_version: '1'\n"
                "style:\n"
                "  color_scheme: aqua\n"
                "  font_face: Microsoft YaHei\n"
                "  font_point: 14\n"
                "  layout:\n"
                "    corner_radius: 4\n"
                "    border: 2\n"
                "preset_color_schemes:\n"
                "  aqua:\n"
                "    name: Aqua\n"
                "    back_color: 0xffffff\n"
                "    text_color: 0x000000\n"
                "    hilited_candidate_back_color: 0xa84e6b\n"
                "    hilited_candidate_text_color: 0xffffff\n");
  WriteTextFile(env.shared_dir / L"demo.schema.yaml",
                "schema:\n"
                "  schema_id: demo\n"
                "  name: Demo\n");

  const fs::path test_bg_png = env.root / L"fixture_bg.png";
  CHECK(WriteSolidTestPng(test_bg_png, 80, 48, 107, 78, 168, 220));

  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;

  bool rime_inited = false;
  auto make_dep_hooks = [&]() {
    hare::SettingsDeploymentHooks hooks;
    hooks.maintenance.mutex_name =
        L"Local\\HareP3AppearanceMutex-" +
        std::to_wstring(::GetCurrentProcessId());
    hooks.maintenance.start_maintenance = []() {
      return hare::MaintenanceAcquireStatus::kServerAbsent;
    };
    hooks.maintenance.end_maintenance = []() { return true; };
    return hooks;
  };

  hare::SettingsRimeOps ops;
  ops.ensure_user_dir = [](std::string*) { return true; };
  ops.initialize_rime = [&](std::string*) {
    RimeTraits traits = env.MakeTraits();
    rime.api->setup(&traits);
    rime.api->deployer_initialize(&traits);
    rime.api->initialize(&traits);
    rime_inited = true;
    return rime.api->deploy_config_file("weasel.yaml", "config_version") !=
           False;
  };
  ops.read_appearance = [&]() {
    hare::AppearanceSnapshot snap;
    RimeConfig cfg = {nullptr};
    if (rime.api->config_open("weasel", &cfg)) {
      char buf[256] = {};
      if (rime.api->config_get_string(&cfg, "style/skin", buf, sizeof(buf)))
        snap.active_skin_id = buf;
      rime.api->config_close(&cfg);
    }
    snap.valid = true;
    return snap;
  };
  ops.read_appearance_settings = [&]() {
    return hare::ReadAppearanceSettings(rime.api, env.user_dir, env.shared_dir);
  };
  ops.resolve_appearance_preview = [&](const hare::AppearancePreviewRequest& req) {
    return hare::ResolveAppearancePreviewStyle(rime.api, env.user_dir,
                                               env.shared_dir, req);
  };
  ops.apply_appearance = [&](const hare::AppearanceApplyRequest& req) {
    return hare::ExecuteAppearanceApplyTransaction(req, rime.api,
                                                   make_dep_hooks());
  };
  ops.deploy_skin = [&](const std::string& target_skin_id,
                        const weasel::FileHashSnapshot& expected_yaml) {
    weasel::SkinDeployHooks hooks;
    hooks.mutex_name = L"Local\\HareP3SkinMutex-" +
                       std::to_wstring(::GetCurrentProcessId());
    hooks.start_maintenance = []() { return false; };
    hooks.end_maintenance = []() {};
    return weasel::ExecuteSkinDeployTransaction(env.user_dir, target_skin_id,
                                                expected_yaml, rime.api, hooks);
  };
  ops.finalize_rime = [&]() {
    if (rime_inited) {
      rime.api->join_maintenance_thread();
      rime.api->finalize();
      rime_inited = false;
    }
  };

  hare::UserDirectoryResolution bound;
  bound.path = env.user_dir;
  bound.origin = hare::UserDirectoryOrigin::kDefault;
  hare::SettingsSessionCallbacks scbs;
  scbs.shared_dir = env.shared_dir;
  scbs.resolve_live_user_dir = [bound]() { return bound; };
  scbs.get_window_dpi = []() -> UINT { return 144; };

  hare::SettingsSession session(
      bound, std::move(ops),
      [](hare::SettingsRime*) { return hare::CloudSettingsOps{}; },
      std::move(scbs));
  CHECK(session.Start([]() { return true; }, /*auto_load_cloud=*/false));
  auto wait_idle = [&]() {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < deadline) {
      session.DrainCompletions();
      if (!session.IsBusy() && !session.HasPendingWork() &&
          !session.Appearance().State().preview_loading) {
        return true;
      }
      ::Sleep(15);
    }
    return false;
  };

  session.Navigate({hare::SettingsSection::kAppearance,
                    hare::SettingsSubview::kNone});
  CHECK(wait_idle());
  CHECK(session.Appearance().State().loaded);
  CHECK(session.Appearance().State().preview_has_image);
  CHECK(session.Appearance().State().latest_preview_result.png_bytes.empty());
  CHECK(!session.Appearance().State().latest_preview_result.pbgra_pixels.empty());

  CHECK(session.Appearance().SetField("font_point", "18"));
  CHECK(session.Appearance().SetField("corner_radius", "10"));
  CHECK(session.Appearance().Apply());
  CHECK(wait_idle());
  CHECK_MSG(!session.Appearance().HasDirtyDraft(),
            session.Appearance().State().status_code + ":" +
                session.Appearance().State().diagnostic);
  CHECK(ReadTextFile(env.user_dir / L"weasel.custom.yaml").find("18") !=
        std::string::npos);

  session.Navigate({hare::SettingsSection::kAppearance,
                    hare::SettingsSubview::kAppearanceSkinsCatalog});
  CHECK(wait_idle());

  // P1-4: Edit Appearance while weasel.custom.yaml exists -> load Skins Catalog
  // -> return to Appearance -> Save & Deploy must succeed (matching CNG SHA-256).
  session.Navigate({hare::SettingsSection::kAppearance,
                    hare::SettingsSubview::kNone});
  CHECK(wait_idle());
  CHECK(session.Appearance().SetField("margin_x", "16"));
  CHECK(session.Appearance().HasDirtyDraft());
  session.Navigate({hare::SettingsSection::kAppearance,
                    hare::SettingsSubview::kAppearanceSkinsCatalog});
  CHECK(wait_idle());
  CHECK(session.Skins().Refresh(false));
  CHECK(wait_idle());
  session.Navigate({hare::SettingsSection::kAppearance,
                    hare::SettingsSubview::kNone});
  CHECK(wait_idle());
  CHECK(session.Appearance().Apply());
  CHECK(wait_idle());
  CHECK_MSG(!session.Appearance().HasDirtyDraft(),
            session.Appearance().State().status_code + ":" +
                session.Appearance().State().diagnostic);
  CHECK(ReadTextFile(env.user_dir / L"weasel.custom.yaml").find("16") !=
        std::string::npos);

  session.Navigate({hare::SettingsSection::kAppearance,
                    hare::SettingsSubview::kAppearanceSkinsCatalog});
  CHECK(wait_idle());
  CHECK(session.Skins().ImportFromFile(test_bg_png));
  CHECK(wait_idle());
  CHECK(session.Skins().State().in_editor);
  CHECK(session.Skins().State().preview_has_image);
  const std::string sid = session.Skins().State().draft->skin_id;
  CHECK(session.Skins().SaveAndApply());
  CHECK(wait_idle());
  CHECK_MSG(!session.Skins().HasDirtyDraft(),
            session.Skins().State().status_code + ":" +
                session.Skins().State().diagnostic);
  CHECK_MSG(session.Skins().State().active_skin_id == sid,
            "active=" + session.Skins().State().active_skin_id +
                " sid=" + sid +
                " status=" + session.Skins().State().status_code +
                " diag=" + session.Skins().State().diagnostic);
  CHECK(ReadTextFile(env.user_dir / L"weasel.custom.yaml").find(sid) !=
        std::string::npos);

  session.Skins().RequestClearToPureColor();
  CHECK(session.Skins().ConfirmClearToPureColor());
  CHECK(wait_idle());
  CHECK(session.Skins().State().active_skin_id.empty());

  std::string rec_err;
  hare::RecycleSkinDirDiagnostics rec_diag;
  CHECK_MSG(hare::MoveUserSkinDirToRecycleBinEx(env.user_dir, sid, &rec_err,
                                                &rec_diag),
            rec_err);
  CHECK(rec_diag.seen_post_delete);
  CHECK(rec_diag.recycle_item_created);
  CHECK(SUCCEEDED(rec_diag.delete_hr));
  CHECK((rec_diag.sink_flags & TSF_DELETE_RECYCLE_IF_POSSIBLE) != 0u);
  CHECK(!rec_diag.aborted);
  CHECK(!rec_diag.refused_permanent_delete);
  CHECK(!fs::exists(env.user_dir / L"skins" /
                    std::wstring(sid.begin(), sid.end())));

  session.Shutdown();
  weasel::ResetPreviewGraphicsResources();
  return true;
}

bool RunPhase4SlintGeneralAdvancedImportRealRimeCase(const fs::path& repo_root,
                                                     const std::string& run_id) {
  std::cout << "[CASE] phase4_slint_general_advanced_import_real_rime ("
            << ArchName() << ")\n";
  IsolatedEnv env;
  if (!env.Init(repo_root, run_id,
                "phase4_slint_general_advanced_import_real_rime")) {
    return false;
  }
  WriteTextFile(env.shared_dir / L"default.yaml",
                "config_version: '1'\n"
                "schema_list:\n"
                "  - schema: sc_p4\n");
  WriteTextFile(env.shared_dir / L"weasel.yaml",
                "config_version: '1'\n"
                "show_notifications: true\n"
                "show_notifications_time: 1000\n"
                "style:\n"
                "  color_scheme: aqua\n"
                "  font_face: Microsoft YaHei\n"
                "  font_point: 14\n");
  WriteTextFile(env.shared_dir / L"sc_p4.schema.yaml",
                "schema:\n"
                "  schema_id: sc_p4\n"
                "  name: Phase4 Schema\n"
                "custom_opts:\n"
                "  auto_select: false\n");
  WriteTextFile(env.user_dir / L"default.custom.yaml",
                "patch:\n  schema_list:\n    - schema: sc_p4\n");
  WriteTextFile(env.user_dir / L"weasel.custom.yaml",
                "patch:\n  show_notifications_time: 1200\n");
  // Valid hare-settings.yaml v1 extension
  const fs::path contrib_dir = env.user_dir / L"hare-settings" / L"sc_p4";
  fs::create_directories(contrib_dir);
  WriteTextFile(contrib_dir / L"hare-settings.yaml",
                "schema_version: 1\nschema_id: sc_p4\nsettings:\n"
                "  - id: p4.flag\n    path: custom_opts/auto_select\n"
                "    type: bool\n    label: AutoSelect\n    group: 方案扩展\n");

  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;

  bool rime_inited = false;
  auto make_dep_hooks = [&]() {
    hare::SettingsDeploymentHooks hooks;
    hooks.maintenance.mutex_name =
        L"Local\\HareP4RealRimeMutex-" +
        std::to_wstring(::GetCurrentProcessId());
    hooks.maintenance.start_maintenance = []() {
      return hare::MaintenanceAcquireStatus::kServerAbsent;
    };
    hooks.maintenance.end_maintenance = []() { return true; };
    return hooks;
  };

  hare::SettingsRimeOps ops;
  ops.ensure_user_dir = [](std::string*) { return true; };
  ops.initialize_rime = [&](std::string*) {
    RimeTraits traits = env.MakeTraits();
    rime.api->setup(&traits);
    rime.api->deployer_initialize(&traits);
    rime.api->initialize(&traits);
    rime_inited = true;
    const bool ok =
        rime.api->deploy_config_file("default.yaml", "config_version") !=
            False &&
        rime.api->deploy_config_file("weasel.yaml", "config_version") !=
            False &&
        rime.api->run_task("workspace_update") != False;
    return ok;
  };
  ops.read_descriptors = [&](const std::string& sid) {
    return hare::ReadDescriptorCatalog(rime.api, env.user_dir, env.shared_dir,
                                       sid);
  };
  ops.apply_general = [&](const hare::GeneralApplyRequest& req) {
    return hare::ExecuteGeneralApplyTransaction(req, rime.api,
                                                make_dep_hooks());
  };
  ops.open_text_document = [&](const hare::ConfigTarget& target) {
    return hare::OpenAdvancedDocument(env.user_dir, target, rime.api);
  };
  ops.validate_text = [&](std::string_view proposed,
                          std::string_view original,
                          const hare::ConfigTarget& target) {
    return hare::ValidateAdvancedTextDraft(proposed, original, target,
                                           rime.api);
  };
  ops.apply_text = [&](const hare::AdvancedTextApplyRequest& req) {
    return hare::ExecuteAdvancedTextApplyTransaction(req, rime.api,
                                                     make_dep_hooks());
  };
  ops.run_import = [&](const hare::ImportPlan& plan,
                       const std::atomic<bool>* cancel,
                       const hare::TransactionProgressCallback& progress) {
    hare::ImportDeploymentHooks hooks;
    hooks.shared_dir = env.shared_dir;
    hooks.maintenance.mutex_name =
        L"Local\\HareP4ImportMutex-" +
        std::to_wstring(::GetCurrentProcessId());
    hooks.maintenance.start_maintenance = []() {
      return hare::MaintenanceAcquireStatus::kServerAbsent;
    };
    hooks.maintenance.end_maintenance = []() { return true; };
    RimeLeversApi* levers = nullptr;
    if (RIME_PROVIDED(rime.api, find_module)) {
      if (RimeModule* m = rime.api->find_module("levers"); m && m->get_api) {
        levers = reinterpret_cast<RimeLeversApi*>(m->get_api());
      }
    }
    return hare::ExecuteImportWithRime(
        plan, rime.api, levers, env.user_dir / L"sync", cancel, progress,
        hooks);
  };
  ops.finalize_rime = [&]() {
    if (rime_inited) {
      rime.api->join_maintenance_thread();
      rime.api->finalize();
      rime_inited = false;
    }
  };

  hare::UserDirectoryResolution bound;
  bound.path = env.user_dir;
  bound.origin = hare::UserDirectoryOrigin::kDefault;
  size_t cloud_sync_calls = 0;
  size_t cloud_meta_reads = 0;
  hare::SettingsSessionCallbacks scbs;
  scbs.shared_dir = env.shared_dir;
  scbs.resolve_live_user_dir = [bound]() { return bound; };
  scbs.available_bytes_override_for_test = 100ULL * 1024ULL * 1024ULL;
  scbs.resolve_weasel_source_dir = []() {
    return hare::UserDirectoryResolution{};
  };

  hare::SettingsSession session(
      bound, std::move(ops),
      [&](hare::SettingsRime*) {
        hare::CloudSettingsOps cops;
        cops.load_for_editing = [&]() {
          ++cloud_meta_reads;
          return hare::SyncConfig{};
        };
        cops.has_cached_data_key = []() { return true; };
        cops.run_sync = [&]() {
          ++cloud_sync_calls;
          return hare::SettingsSyncResult{};
        };
        return cops;
      },
      std::move(scbs));

  CHECK(session.Start([]() { return true; }, /*auto_load_cloud=*/false));
  auto wait_idle = [&]() {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < deadline) {
      session.DrainCompletions();
      if (!session.IsBusy() && !session.HasPendingWork())
        return true;
      ::Sleep(15);
    }
    return false;
  };

  // 1. General descriptors: nav.schemas.dict ranks #1 for "词典", valid ext loaded
  session.Navigate(hare::SettingsRoute{hare::SettingsSection::kGeneral,
                                       hare::SettingsSubview::kNone});
  CHECK(wait_idle());
  CHECK(session.General().State().loaded);
  CHECK(session.General().State().schema_id == "sc_p4");
  CHECK_MSG(!session.General().State().contributed_invalid,
            session.General().State().contributed_diagnostic);
  bool found_p4_flag = false;
  for (const auto& d : session.General().State().catalog) {
    if (d.id == "schema:sc_p4:p4.flag") {
      found_p4_flag = true;
      break;
    }
  }
  CHECK(found_p4_flag);
  session.General().SetSearchQuery("词典");
  CHECK(!session.General().State().filtered_indices.empty());
  CHECK(session.General().State().catalog[
            session.General().State().filtered_indices.front()].id ==
        "nav.schemas.dict");
  session.General().SetSearchQuery("");

  // 2. Edit built-in int -> apply -> verify on disk -> reset to inherited -> apply -> verify removed
  CHECK(session.General().SetDescriptorValue("weasel.show_notifications_time",
                                             "1500"));
  CHECK(session.General().ApplyGeneral());
  CHECK(wait_idle());
  CHECK(!session.General().HasDirtyGeneralDraft());
  const std::string after_edit = ReadTextFile(env.user_dir / L"weasel.custom.yaml");
  CHECK(after_edit.find("1500") != std::string::npos);

  CHECK(session.General().ResetDescriptorToInherited(
      "weasel.show_notifications_time"));
  CHECK(session.General().ApplyGeneral());
  CHECK(wait_idle());
  const std::string after_reset = ReadTextFile(env.user_dir / L"weasel.custom.yaml");
  CHECK(after_reset.find("show_notifications_time") == std::string::npos);

  // 3. Invalid hare-settings.yaml surfaces diagnostic cleanly
  WriteTextFile(contrib_dir / L"hare-settings.yaml",
                "schema_version: 99\nbad: [\n");
  CHECK(session.General().Refresh(false, std::nullopt));
  CHECK(wait_idle());
  CHECK(session.General().State().contributed_invalid);

  // 4. Direct Advanced YAML Editor validation + apply (no Base64URL chunks)
  session.Navigate(hare::SettingsRoute{hare::SettingsSection::kGeneral,
                                       hare::SettingsSubview::kGeneralAdvanced});
  CHECK(wait_idle());
  CHECK(session.General().State().adv_loaded);
  CHECK(session.General().SetAdvancedText("patch:\r\n  style/layout: [broken\r\n"));
  CHECK(session.General().ValidateAdvanced());
  CHECK(wait_idle());
  CHECK(!session.General().State().adv_validation_ok);
  CHECK(session.General().State().adv_error_line >= 2u);

  CHECK(session.General().SetAdvancedText("patch:\r\n  style/font_point: 17\r\n"));
  CHECK(session.General().ApplyAdvanced(false));
  CHECK(wait_idle());
  CHECK(!session.General().HasDirtyAdvancedDraft());
  CHECK(ReadTextFile(env.user_dir / L"weasel.custom.yaml").find("17") !=
        std::string::npos);

  // 5. Real 5-stage local data import with config + Lua trust gate + snapshot
  const fs::path imp_src = env.root / L"p4_imp_src";
  fs::create_directories(imp_src / L"lua");
  WriteTextFile(imp_src / L"lua" / L"p4_test.lua", "return {}\n");
  WriteTextFile(imp_src / L"sc_p4.custom.yaml", "patch:\n  test_flag: true\n");
  WriteTextFile(imp_src / L"sc_p4.userdb.txt",
                "# Rime user dictionary\n"
                "#@/db_name\tsc_p4\n"
                "#@/db_type\tuserdb\n"
                "#@/rime_version\t1.11.2\n"
                "#@/tick\t42\n"
                "#@/user_id\ttest-machine\n"
                "zi hao \t紫毫\tc=5 d=1.25 t=42\n");
  session.Navigate(hare::SettingsRoute{hare::SettingsSection::kImport,
                                       hare::SettingsSubview::kNone});
  CHECK(wait_idle());
  session.Import().SetCustomFolder(imp_src);
  session.Import().ToggleCategory(hare::ImportCategory::kLua, true);
  CHECK(session.Import().Scan());
  CHECK(wait_idle());
  CHECK(session.Import().State().stage == hare::ImportStage::kPlanReview);
  CHECK(session.Import().State().requires_lua_trust);
  CHECK(!session.Import().Commit());
  session.Import().SetTrustLuaConfirmed(true);
  const size_t reads_before = cloud_meta_reads;
  CHECK(session.Import().Commit());
  CHECK(wait_idle());
  CHECK(session.Import().State().stage == hare::ImportStage::kResult);
  CHECK(session.Import().State().result_ok);
  CHECK(session.Import().State().files_published >= 1u);
  CHECK(session.Import().State().dicts_restored >= 1u);
  CHECK(fs::exists(env.user_dir / L"lua" / L"p4_test.lua"));
  CHECK(cloud_sync_calls == 0u);
  CHECK(cloud_meta_reads > reads_before);

  session.Shutdown();
  return true;
}

bool RunSubcaseInChildProcess(const std::string& case_name,
                              const std::string& run_id) {
  const std::wstring exe = GetExePath().wstring();
  std::wstring cmd =
      L"\"" + exe + L"\" --case " +
      std::wstring(case_name.begin(), case_name.end()) + L" --run-id " +
      std::wstring(run_id.begin(), run_id.end());
  std::vector<wchar_t> cmd_buf(cmd.begin(), cmd.end());
  cmd_buf.push_back(L'\0');

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  if (!::CreateProcessW(exe.c_str(), cmd_buf.data(), nullptr, nullptr, TRUE, 0,
                        nullptr, nullptr, &si, &pi)) {
    std::cerr << "[FAIL] CreateProcessW failed for case " << case_name << "\n";
    return false;
  }
  const DWORD wait = ::WaitForSingleObject(pi.hProcess, 300000u);
  DWORD exit_code = 1;
  if (wait == WAIT_OBJECT_0) {
    ::GetExitCodeProcess(pi.hProcess, &exit_code);
  } else {
    ::TerminateProcess(pi.hProcess, 2);
    std::cerr << "[FAIL] Child process timed out after 300000 ms for case "
              << case_name << "\n";
  }
  ::CloseHandle(pi.hThread);
  ::CloseHandle(pi.hProcess);
  return wait == WAIT_OBJECT_0 && exit_code == 0;
}

}  // namespace

int main(int argc, char** argv) {
  const fs::path repo_root = GetRepoRoot();
  std::string subcase;
  std::string run_id;
  fs::path export_preview_dir;

  for (int i = 1; i + 1 < argc; ++i) {
    if (std::strcmp(argv[i], "--case") == 0) {
      subcase = argv[++i];
    } else if (std::strcmp(argv[i], "--run-id") == 0) {
      run_id = argv[++i];
    } else if (std::strcmp(argv[i], "--export-preview-dir") == 0) {
      const char* dir_arg = argv[++i];
      export_preview_dir =
          fs::path(hare::ConfigurationCoordinator::Utf8ToWide(dir_arg));
    }
  }
  if (run_id.empty()) {
    run_id = std::to_string(::GetTickCount64()) + "_" +
             std::to_string(::GetCurrentProcessId());
  }

  if (!subcase.empty()) {
    bool ok = false;
    if (subcase == "resources_and_worker") {
      ok = RunResourcesAndWorkerCase(repo_root, run_id);
    } else if (subcase == "yaml_patcher") {
      ok = RunYamlPatcherCase(repo_root, run_id);
    } else if (subcase == "deployment_transactions") {
      ok = RunDeploymentTransactionsCase(repo_root, run_id);
    } else if (subcase == "plugins_switches_real_lua") {
      ok = RunRealLuaAndSwitchesCase(repo_root, run_id);
    } else if (subcase == "stage8_mixed_and_wanxiang") {
      ok = RunStage8MixedAndWanxiangCase(repo_root, run_id);
    } else if (subcase == "switcher_schemas_and_redeploy") {
      ok = RunSwitcherSchemasAndRedeployCase(repo_root, run_id);
    } else if (subcase == "tools_and_dict_handoff") {
      ok = RunToolsAndDictHandoffCase(repo_root, run_id);
    } else if (subcase == "appearance_render_and_warp_parity") {
      ok = RunAppearanceRenderAndWarpParityCase(repo_root, run_id,
                                                export_preview_dir);
    } else if (subcase == "descriptors_search_and_advanced_text") {
      ok = RunDescriptorsSearchAndAdvancedTextCase(repo_root, run_id);
    } else if (subcase == "audit_regressions") {
      ok = RunAuditRegressionsCase(repo_root, run_id);
    } else if (subcase == "final_signoff_gaps") {
      ok = RunFinalSignoffGapsCase(repo_root, run_id);
    } else if (subcase == "pure_color_skin_restoration") {
      ok = RunPureColorSkinRestorationCase(repo_root, run_id);
    } else if (subcase == "workspace_deployment_exit_codes") {
      ok = RunWorkspaceDeploymentExitCodesCase(repo_root, run_id);
    } else if (subcase == "uat2_page_size_and_open_dir") {
      ok = RunUat2PageSizeAndOpenDirCase(repo_root, run_id);
    } else if (subcase == "uat_audit_fixes") {
      ok = RunUatAuditFixesCase(repo_root, run_id);
    } else if (subcase == "user_dictionary_service") {
      ok = RunUserDictionaryServiceCase(repo_root, run_id);
    } else if (subcase == "dictionary_settings_worker") {
      ok = RunDictionarySettingsWorkerCase(repo_root, run_id);
    } else if (subcase == "phase2_schemas_native_controller") {
      ok = RunPhase2SchemasNativeControllerCase(repo_root, run_id);
    } else if (subcase == "phase2_plugins_native_controller") {
      ok = RunPhase2PluginsNativeControllerCase(repo_root, run_id);
    } else if (subcase == "phase2_slint_staged_data_discovery") {
      ok = RunPhase2SlintStagedDataDiscoveryCase(repo_root, run_id);
    } else if (subcase == "phase3_appearance_and_skins_native") {
      ok = RunPhase3AppearanceAndSkinsNativeCase(repo_root, run_id);
    } else if (subcase == "phase4_slint_general_advanced_import_real_rime") {
      ok = RunPhase4SlintGeneralAdvancedImportRealRimeCase(repo_root, run_id);
    } else {
      std::cerr << "[FAIL] Unknown subcase: " << subcase << "\n";
      return 1;
    }
    return (ok && g_failures == 0) ? 0 : 1;
  }

  std::cout << "=== TestStage9Core (" << ArchName() << ", run=" << run_id
            << ") ===\n";
  const std::vector<std::string> cases = {
      "resources_and_worker",
      "yaml_patcher",
      "deployment_transactions",
      "plugins_switches_real_lua",
      "stage8_mixed_and_wanxiang",
      "switcher_schemas_and_redeploy",
      "tools_and_dict_handoff",
      "appearance_render_and_warp_parity",
      "descriptors_search_and_advanced_text",
      "audit_regressions",
      "final_signoff_gaps",
      "pure_color_skin_restoration",
      "workspace_deployment_exit_codes",
      "uat2_page_size_and_open_dir",
      "uat_audit_fixes",
      "user_dictionary_service",
      "dictionary_settings_worker",
      "phase2_schemas_native_controller",
      "phase2_plugins_native_controller",
      "phase3_appearance_and_skins_native",
      "phase4_slint_general_advanced_import_real_rime",
  };
  for (const auto& c : cases) {
    if (!RunSubcaseInChildProcess(c, run_id)) {
      std::cerr << "=== FAILED in subcase: " << c << " (" << ArchName()
                << ") ===\n";
      return 1;
    }
  }
  std::cout << "=== ALL TestStage9Core PASSED (" << ArchName() << ") ===\n";
  return 0;
}
