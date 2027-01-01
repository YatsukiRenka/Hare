// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka
//
// Real-librime automated acceptance suite for Stage 8: Symbol Candidates.
// Runs against the shipped output\rime.dll (x64) / output\Win32\rime.dll
// (Win32) in fully isolated .temp\symbol-tests\ directories.

#include "SymbolPanel.h"
#include "SymbolSettings.h"

#include <rime_api.h>
#include <rime_levers_api.h>
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void FailImpl(const char* expr, const char* file, int line,
              const std::string& detail = {}) {
  ++g_failures;
  std::cerr << "[FAIL] " << file << ":" << line << ": " << expr;
  if (!detail.empty())
    std::cerr << " (" << detail << ")";
  std::cerr << "\n";
}

#define CHECK(expr)                                      \
  do {                                                   \
    if (!(expr)) {                                       \
      FailImpl(#expr, __FILE__, __LINE__);               \
      return false;                                      \
    }                                                    \
  } while (0)

#define CHECK_MSG(expr, msg)                             \
  do {                                                   \
    if (!(expr)) {                                       \
      FailImpl(#expr, __FILE__, __LINE__, (msg));        \
      return false;                                      \
    }                                                    \
  } while (0)

std::string WideToUtf8(const std::wstring& w) {
  if (w.empty())
    return {};
  const int n = ::WideCharToMultiByte(
      CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr,
      nullptr);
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
  // msbuild\Release\<arch>\TestSymbolCandidates.exe -> up 3 dirs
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
  CHECK_MSG(fs::exists(expected), "missing shipped rime.dll: " + expected.string());

  HMODULE h = ::LoadLibraryW(expected.c_str());
  CHECK_MSG(h != nullptr, "LoadLibraryW failed for " + expected.string());
  out->mod = h;

  wchar_t actual_buf[MAX_PATH] = {};
  const DWORD actual_len = ::GetModuleFileNameW(h, actual_buf, MAX_PATH);
  const fs::path actual = fs::weakly_canonical(std::wstring(actual_buf, actual_len));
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
            std::string("unexpected librime version: ") + (ver ? ver : "null"));
  return true;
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
    root = repo_root / L".temp" / L"symbol-tests" /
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

    // Copy staged production Hare Lua modules into isolated shared dir.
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
    t.distribution_name = "HareTest";
    t.distribution_code_name = "HareTest";
    t.distribution_version = "0.1.0";
    t.app_name = "rime.hare_symbol_test";
    t.min_log_level = 2;  // ERROR
    return t;
  }
};

constexpr int kKeyF6 = 0xFFC3;
constexpr int kKeyF7 = 0xFFC4;
constexpr int kKeyF8 = 0xFFC5;
constexpr int kKeyF9 = 0xFFC6;
constexpr int kKeyEscape = 0xFF1B;
constexpr int kKeyBackSpace = 0xFF08;
constexpr int kKeySpace = 0x0020;
constexpr int kKeyEqual = 0x003D;
constexpr int kKeyMinus = 0x002D;
constexpr int kKeyComma = 0x002C;
constexpr int kKeyShiftMask = 1 << 0;
constexpr int kKeyCtrlMask = 1 << 2;
constexpr int kKeyReleaseMask = 1 << 30;

void TypeAscii(RimeApi* rime, RimeSessionId sid, const std::string& keys) {
  for (unsigned char c : keys) {
    rime->process_key(sid, static_cast<int>(c), 0);
  }
}

std::vector<std::string> GetAllCandidates(RimeApi* rime, RimeSessionId sid) {
  std::vector<std::string> out;
  RimeCandidateListIterator it = {};
  if (rime->candidate_list_begin(sid, &it)) {
    while (rime->candidate_list_next(&it)) {
      out.emplace_back(it.candidate.text ? it.candidate.text : "");
    }
    rime->candidate_list_end(&it);
  }
  return out;
}

struct PageSnapshot {
  int page_size = 0;
  int page_no = 0;
  bool is_last_page = false;
  int highlighted_index = 0;
  std::vector<std::string> texts;
  std::vector<std::string> comments;
  std::string preedit;
};

PageSnapshot GetPageSnapshot(RimeApi* rime, RimeSessionId sid) {
  PageSnapshot snap;
  RimeContext ctx = {};
  RIME_STRUCT_INIT(RimeContext, ctx);
  if (rime->get_context(sid, &ctx)) {
    snap.page_size = ctx.menu.page_size;
    snap.page_no = ctx.menu.page_no;
    snap.is_last_page = ctx.menu.is_last_page != False;
    snap.highlighted_index = ctx.menu.highlighted_candidate_index;
    if (ctx.composition.preedit)
      snap.preedit = ctx.composition.preedit;
    for (int i = 0; i < ctx.menu.num_candidates; ++i) {
      snap.texts.emplace_back(ctx.menu.candidates[i].text
                                  ? ctx.menu.candidates[i].text
                                  : "");
      snap.comments.emplace_back(ctx.menu.candidates[i].comment
                                     ? ctx.menu.candidates[i].comment
                                     : "");
    }
    rime->free_context(&ctx);
  }
  return snap;
}

std::string ConsumeCommit(RimeApi* rime, RimeSessionId sid) {
  RimeCommit commit = {};
  RIME_STRUCT_INIT(RimeCommit, commit);
  std::string text;
  if (rime->get_commit(sid, &commit)) {
    if (commit.text)
      text = commit.text;
    rime->free_commit(&commit);
  }
  return text;
}

std::string JoinVec(const std::vector<std::string>& v) {
  std::string s = "[";
  for (size_t i = 0; i < v.size(); ++i) {
    if (i)
      s += ", ";
    s += v[i];
  }
  s += "]";
  return s;
}

// Deterministic test-only Lua translator. Contains ZERO Hare insertion,
// expansion, or lookup logic — strictly provides deterministic native ranking.
const char* kFixtureTranslatorLua = R"LUA(
local M = {}

local TABLE = {
  yi = { "一", "以", "已", "意", "依", "易", "衣" },
  you = { "有", "又", "由", "右", "友", "油", "游" },
  shang = { "上", "商", "伤", "尚", "赏", "晌", "裳" },
  yuan = { "原", "元", "圆", "院", "远", "源", "愿" },
  fang = { "方", "放", "房", "防", "芳", "访", "仿" },
  ling = { "零", "灵", "领", "令", "另", "龄" },
  er = { "二", "而", "儿", "耳", "尔", "饵" },
  san = { "三", "散", "伞", "叁", "桑", "嗓" },
  si = { "四", "思", "死", "私", "司", "丝" },
  wu = { "五", "无", "物", "务", "武", "午" },
  liu = { "六", "流", "留", "刘", "柳", "溜" },
  qi = { "七", "起", "期", "其", "气", "奇" },
  ba = { "八", "把", "吧", "爸", "巴", "拔" },
  jiu = { "九", "就", "久", "旧", "酒", "救" },
  shi = { "十", "是", "时", "事", "实", "使" },
  shiyi = { "十一", "示意", "适宜", "失意", "时宜", "拾遗" },
  shier = { "十二", "示儿", "食饵", "事儿", "时而", "拾贰" },
  shisan = { "十三", "失散", "尸山", "石山", "时散", "拾叁" },
  shisi = { "十四", "实事", "失色", "时事", "逝世", "拾肆" },
  shiwu = { "十五", "事物", "失误", "食物", "实务", "拾伍" },
  shiliu = { "十六", "石榴", "气流", "滞留", "实录", "拾陆" },
  shiqi = { "十七", "时期", "士气", "湿气", "拾起", "拾柒" },
  shiba = { "十八", "试吧", "石坝", "拾捌", "实吧", "示吧" },
  shijiu = { "十九", "诗酒", "石臼", "持久", "拾玖", "时久" },
  ershi = { "二十", "儿时", "二是", "而是", "二世", "贰拾" },
  ["shi'yi"] = { "十一", "示意", "适宜", "失意", "时宜", "拾遗" },
  ["shi_yi"] = { "十一", "示意", "适宜", "失意", "时宜", "拾遗" },
  shorttwo = { "右", "又" },
  shortone = { "上" },
  dups = { "一", "一", "以", "已", "意", "依", "易" },
  rankoneprim = { "①", "一", "以", "已", "意", "依" },
  laterprim = { "一", "以", "①", "已", "意", "依" },
  uh = { "上", "商", "伤", "尚", "赏", "晌" },
  ["y;a"] = { "右", "又", "由", "有", "友", "油" },
  wwqq = { "圓", "原", "元", "院", "远", "源" },
  multiword = { "无", "上", "方", "右", "心", "星" },
  ptwotest = { "无", "右", "又", "由", "友" },
  ni = { "你", "泥", "拟", "逆", "匿", "妮" },
  zzzz = { "测试", "文本", "普通", "候选", "其他", "词语" },
  ["/sym"] = { "符号命令1", "符号命令2" },
  ["`abc"] = { "反查结果1", "反查结果2" },
}

function M.func(input, seg, env)
  if input == "__luaver" then
    yield(Candidate("probe", seg.start, seg._end, _VERSION, ""))
    return
  end
  if input == "emptyzero" then
    return
  end
  if input == "dupflood" then
    -- M3: 200 duplicate "一" candidates before distinct candidates.
    for _ = 1, 200 do
      local c = Candidate("phrase", seg.start, seg._end, "一", "")
      c.preedit = input
      yield(c)
    end
    for _, w in ipairs({ "以", "已", "意", "依", "易" }) do
      local c = Candidate("phrase", seg.start, seg._end, w, "")
      c.preedit = input
      yield(c)
    end
    return
  end
  if input == "niyi" then
    -- C1: First candidate spans [seg.start, seg.start + 2) so selecting "你"
    -- confirms the prefix while leaving "yi" as the active unconfirmed segment!
    local prefix = Candidate("phrase", seg.start, seg.start + 2, "你", "")
    prefix.preedit = "ni"
    yield(prefix)
    return
  end
  if input == "yixx" then
    -- Partial-span candidate covering only first 2 bytes of a 4-byte segment.
    yield(Candidate("phrase", seg.start, seg.start + 2, "一", ""))
    yield(Candidate("phrase", seg.start, seg._end, "不匹配词", ""))
    return
  end
  local list = TABLE[input]
  if not list then
    return
  end
  for i = 1, #list do
    local c = Candidate("phrase", seg.start, seg._end, list[i], "")
    c.preedit = input
    yield(c)
  end
end

return M
)LUA";

std::string MakeDefaultYaml(const std::vector<std::string>& schemas,
                            int page_size = 5) {
  std::ostringstream os;
  os << "config_version: \"1.0\"\n"
     << "schema_list:\n";
  for (const auto& s : schemas) {
    os << "  - schema: " << s << "\n";
  }
  os << "switcher:\n"
     << "  hotkeys:\n"
     << "    - F4\n"
     << "    - Control+grave\n"
     << "menu:\n"
     << "  page_size: " << page_size << "\n"
     << "key_binder:\n"
     << "  bindings:\n"
     << "    - { when: has_menu, accept: minus, send: Page_Up }\n"
     << "    - { when: has_menu, accept: equal, send: Page_Down }\n"
     << "    - { when: has_menu, accept: comma, send: Page_Up }\n"
     << "    - { when: has_menu, accept: period, send: Page_Down }\n";
  return os.str();
}

std::string MakeFixtureSchemaYaml(const std::string& id,
                                  const std::string& name,
                                  int page_size = 5,
                                  bool include_uniquifier = true,
                                  const std::string& extra_yaml = {}) {
  std::ostringstream os;
  os << "schema:\n"
     << "  schema_id: " << id << "\n"
     << "  name: " << name << "\n"
     << "  version: \"1.0\"\n"
     << "switches:\n"
     << "  - name: ascii_mode\n"
     << "    reset: 0\n"
     << "    states: [中文, 西文]\n"
     << "engine:\n"
     << "  processors:\n"
     << "    - key_binder\n"
     << "    - speller\n"
     << "    - selector\n"
     << "    - navigator\n"
     << "    - express_editor\n"
     << "  segmentors:\n"
     << "    - abc_segmentor\n"
     << "    - fallback_segmentor\n"
     << "  translators:\n"
     << "    - lua_translator@*fixture_trans\n"
     << "  filters:\n";
  if (include_uniquifier) {
    os << "    - uniquifier\n";
  }
  os << "speller:\n"
     << "  alphabet: \"abcdefghijklmnopqrstuvwxyz';_/`\"\n"
     << "  delimiter: \" \"\n"
     << "key_binder:\n"
     << "  import_preset: default\n"
     << "menu:\n"
     << "  page_size: " << page_size << "\n"
     << extra_yaml;
  return os.str();
}

hare::SymbolDeployHooks MakeIsolatedDeployHooks(const std::wstring& tag,
                                                bool server_running = true) {
  hare::SymbolDeployHooks hooks;
  hooks.maintenance.mutex_name =
      L"Local\\HareSymbolTestMutex_" + tag + L"_" +
      std::to_wstring(::GetCurrentProcessId());
  hooks.maintenance.start_maintenance = [server_running]() {
    return server_running ? hare::MaintenanceAcquireStatus::kRunningOk
                          : hare::MaintenanceAcquireStatus::kServerAbsent;
  };
  hooks.maintenance.end_maintenance = []() { return true; };
  return hooks;
}

// ============================================================================
// Subcase 1: Main Real-librime Deterministic Translator & State Machine Suite
// ============================================================================
bool RunMainEngineCase(const fs::path& repo_root, const std::string& run_id) {
  std::cout << "[CASE] main_engine (" << ArchName() << ")\n";
  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;

  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "main_engine"))
    return false;

  CHECK(WriteTextFile(env.shared_dir / L"lua" / L"fixture_trans.lua",
                      kFixtureTranslatorLua));
  CHECK(WriteTextFile(env.shared_dir / L"default.yaml",
                      MakeDefaultYaml({"fixture"}, 5)));
  CHECK(WriteTextFile(env.shared_dir / L"fixture.schema.yaml",
                      MakeFixtureSchemaYaml("fixture", "FixtureSchema", 5, true)));

  RimeTraits traits = env.MakeTraits();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  CHECK(rime.api->prebuild() != False);
  CHECK(rime.api->deploy() != False);

  // Use production ReadSymbolSettings + ExecuteSymbolDeployTransaction to
  // enable hare.symbols on `fixture`!
  const hare::SymbolSettingsLocation loc{env.user_dir, env.shared_dir,
                                         "fixture"};
  const hare::SymbolSettingsSnapshot before =
      hare::ReadSymbolSettings(rime.api, loc);
  CHECK(before.ok);
  CHECK(!before.enabled);
  CHECK(before.ownership == hare::SymbolOwnershipStatus::kAbsent);
  CHECK(before.modules_present);
  CHECK(before.insert_mode == hare::SymbolFilterInsertMode::kBeforeLastUniquifier);

  hare::SymbolApplyRequest apply_req;
  apply_req.user_dir = env.user_dir;
  apply_req.shared_dir = env.shared_dir;
  apply_req.schema_id = "fixture";
  apply_req.enable = true;
  apply_req.expand_key = "F8";
  apply_req.expected_source_snapshot = before.source_snapshot;
  apply_req.expected_pipeline_fingerprint = before.pipeline_fingerprint;

  const hare::SymbolDeployResult dep = hare::ExecuteSymbolDeployTransaction(
      apply_req, rime.api, MakeIsolatedDeployHooks(L"main"));
  CHECK_MSG(dep.status == hare::SymbolDeployStatus::kOk, dep.diagnostic);
  CHECK(dep.refreshed_snapshot.enabled);
  CHECK(dep.refreshed_snapshot.ownership ==
        hare::SymbolOwnershipStatus::kManaged);

  // Re-initialize real typing engine after deployment.
  rime.api->finalize();
  rime.api->initialize(&traits);

  RimeSessionId sid = rime.api->create_session();
  CHECK(sid != 0);
  CHECK(rime.api->select_schema(sid, "fixture") != False);
  CHECK(rime.api->get_option(sid, "hare_symbols") != False);

  // 1. Verify Lua 5.4 runtime via probe translator.
  TypeAscii(rime.api, sid, "__luaver");
  auto probe = GetAllCandidates(rime.api, sid);
  CHECK_MSG(!probe.empty() && probe[0] == "Lua 5.4",
            "expected Lua 5.4, got " + JoinVec(probe));
  rime.api->clear_composition(sid);

  // 2. SPEC §9.3 exact deterministic normal + F8 expanded assertions (page 5).
  struct CoreCase {
    const char* input;
    std::vector<std::string> expected_all;
    std::vector<std::string> expected_expanded;
  };
  const std::vector<CoreCase> core_cases = {
      {"yi",
       {"一", "以", "已", "意", "①", "依", "易", "衣"},
       {"①", "Ⅰ", "⑴", "⒈", "ⅰ", "❶", "㈠", "㊀"}},
      {"you",
       {"有", "又", "由", "右", "→", "友", "油", "游"},
       {"→", "➔", "➜", "➡", "⇨", "☞", "⇒", "↦", "⟶"}},
      {"shang",
       {"上", "商", "伤", "尚", "↑", "赏", "晌", "裳"},
       {"↑", "⬆", "⇧", "⇑", "☝", "↟"}},
      {"yuan",
       {"原", "元", "圆", "院", "○", "远", "源", "愿"},
       {"○", "●", "◎", "◯", "⊙", "◉"}},
      {"fang",
       {"方", "放", "房", "防", "□", "芳", "访", "仿"},
       {"□", "■", "▢", "▣", "◻", "◼"}},
  };

  for (const auto& tc : core_cases) {
    rime.api->clear_composition(sid);
    TypeAscii(rime.api, sid, tc.input);
    const auto all = GetAllCandidates(rime.api, sid);
    CHECK_MSG(all == tc.expected_all,
              std::string(tc.input) + " normal mismatch: got " + JoinVec(all));
    const PageSnapshot p1 = GetPageSnapshot(rime.api, sid);
    CHECK(p1.page_size == 5);
    CHECK(p1.page_no == 0);
    CHECK(!p1.is_last_page);
    CHECK(p1.highlighted_index == 0);
    CHECK(p1.texts.size() == 5);
    CHECK(p1.texts[4] == tc.expected_all[4]);
    CHECK(p1.comments[4].empty());

    // Press F8 -> exact expanded array!
    CHECK(rime.api->process_key(sid, kKeyF8, 0) != False);
    const auto exp = GetAllCandidates(rime.api, sid);
    CHECK_MSG(exp == tc.expected_expanded,
              std::string(tc.input) + " expanded mismatch: got " + JoinVec(exp));
    const PageSnapshot ep = GetPageSnapshot(rime.api, sid);
    CHECK(ep.page_no == 0);
    CHECK(ep.highlighted_index == 0);
    CHECK(ep.comments[0].empty());

    // Cancel via F8 again -> ordinary menu restored.
    CHECK(rime.api->process_key(sid, kKeyF8, 0) != False);
    CHECK(GetAllCandidates(rime.api, sid) == tc.expected_all);
  }

  // 3. All 21 ordinals 0..20.
  const std::vector<std::pair<const char*, const char*>> ordinals = {
      {"ling", "⓪"},   {"yi", "①"},     {"er", "②"},     {"san", "③"},
      {"si", "④"},     {"wu", "⑤"},     {"liu", "⑥"},    {"qi", "⑦"},
      {"ba", "⑧"},     {"jiu", "⑨"},    {"shi", "⑩"},    {"shiyi", "⑪"},
      {"shier", "⑫"},  {"shisan", "⑬"}, {"shisi", "⑭"},  {"shiwu", "⑮"},
      {"shiliu", "⑯"}, {"shiqi", "⑰"},  {"shiba", "⑱"},  {"shijiu", "⑲"},
      {"ershi", "⑳"},
  };
  for (const auto& [py, sym] : ordinals) {
    rime.api->clear_composition(sid);
    TypeAscii(rime.api, sid, py);
    const PageSnapshot p = GetPageSnapshot(rime.api, sid);
    CHECK_MSG(p.texts.size() == 5 && p.texts[4] == sym,
              std::string("ordinal ") + py + " got " + JoinVec(p.texts));
  }

  // 4. Separated pinyin (`shi'yi`, `shi_yi`).
  for (const char* sep : {"shi'yi", "shi_yi"}) {
    rime.api->clear_composition(sid);
    TypeAscii(rime.api, sid, sep);
    const PageSnapshot p = GetPageSnapshot(rime.api, sid);
    CHECK_MSG(p.texts.size() == 5 && p.texts[4] == "⑪",
              std::string("separated ") + sep + " got " + JoinVec(p.texts));
  }

  // 5. Short menus (2, 1, 0 native candidates).
  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "shorttwo");
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"右", "又", "→"}));

  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "shortone");
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"上", "↑"}));

  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "emptyzero");
  CHECK(GetAllCandidates(rime.api, sid).empty());

  // 6. Duplicate native candidates with terminal uniquifier.
  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "dups");
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"一", "以", "已", "意", "①", "依", "易"}));

  // 7. Existing primary at rank 1 vs later.
  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "rankoneprim");
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"①", "一", "以", "已", "意", "依"}));

  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "laterprim");
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"一", "以", "已", "意", "①", "依"}));

  // 8. Shuangpin (`uh`), auxiliary (`y;a`), shape code (`wwqq`).
  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "uh");
  CHECK((GetPageSnapshot(rime.api, sid).texts ==
         std::vector<std::string>{"上", "商", "伤", "尚", "↑"}));

  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "y;a");
  CHECK((GetPageSnapshot(rime.api, sid).texts ==
         std::vector<std::string>{"右", "又", "由", "有", "→"}));

  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "wwqq");
  CHECK((GetPageSnapshot(rime.api, sid).texts ==
         std::vector<std::string>{"圓", "原", "元", "院", "○"}));

  // 9. Explicit highlight expansion + highlight restoration on Escape/BackSpace.
  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "multiword");
  CHECK(rime.api->highlight_candidate_on_current_page(sid, 2) != False);  // "方"
  CHECK(rime.api->process_key(sid, kKeyF8, 0) != False);
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"□", "■", "▢", "▣", "◻", "◼"}));
  // Cancel via Escape -> returns to ordinary menu with highlight index 2!
  CHECK(rime.api->process_key(sid, kKeyEscape, 0) != False);
  {
    const PageSnapshot restored = GetPageSnapshot(rime.api, sid);
    CHECK(restored.highlighted_index == 2);
    CHECK(restored.texts[2] == "方");
  }
  // Expand again & cancel via BackSpace -> does NOT delete raw input!
  CHECK(rime.api->process_key(sid, kKeyF8, 0) != False);
  CHECK(rime.api->process_key(sid, kKeyBackSpace, 0) != False);
  {
    const char* raw_in = rime.api->get_input(sid);
    CHECK(raw_in && std::string(raw_in) == "multiword");
    CHECK(GetPageSnapshot(rime.api, sid).highlighted_index == 2);
  }

  // 10. Partial-span candidate must NOT trigger symbol insertion.
  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "yixx");
  {
    const auto all = GetAllCandidates(rime.api, sid);
    CHECK(std::find(all.begin(), all.end(), "①") == all.end());
  }

  // 11. Expansion paging (`you` has 9 symbols, 2 pages of 5) + selection & commit.
  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "you");
  CHECK(rime.api->process_key(sid, kKeyF8, 0) != False);
  {
    const PageSnapshot p0 = GetPageSnapshot(rime.api, sid);
    CHECK(p0.page_no == 0 && !p0.is_last_page && p0.texts.size() == 5);
    CHECK(p0.texts[0] == "→" && p0.texts[4] == "⇨");
  }
  CHECK(rime.api->process_key(sid, kKeyEqual, 0) != False);
  {
    const PageSnapshot p1 = GetPageSnapshot(rime.api, sid);
    CHECK(p1.page_no == 1 && p1.is_last_page && p1.texts.size() == 4);
    CHECK(p1.texts[0] == "☞" && p1.texts[3] == "⟶");
  }
  CHECK(rime.api->process_key(sid, kKeyMinus, 0) != False);
  CHECK(GetPageSnapshot(rime.api, sid).page_no == 0);
  // Select #2 (`➔`) via number key '2' and verify exact UTF-8 commit.
  CHECK(rime.api->process_key(sid, '2', 0) != False);
  CHECK(ConsumeCommit(rime.api, sid) == "➔");

  // Next composition starts in ordinary mode!
  TypeAscii(rime.api, sid, "yi");
  CHECK(GetPageSnapshot(rime.api, sid).texts[0] == "一");
  // Select slot 5 via C API `select_candidate_on_current_page`.
  CHECK(rime.api->select_candidate_on_current_page(sid, 4) != False);
  CHECK(ConsumeCommit(rime.api, sid) == "①");

  // 12. Real confirmed-prefix retention (C1): type `niyi`, select `你`
  //     confirming [0, 2) while keeping active segment `yi` [2, 4) open,
  //     verify ① inserted, F8 expands `yi`, Escape returns to ordinary `yi`
  //     without losing `你`, and F8 + Space commits exact UTF-8 `你①`!
  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "niyi");
  CHECK(rime.api->select_candidate_on_current_page(sid, 0) != False);
  {
    const PageSnapshot after_prefix = GetPageSnapshot(rime.api, sid);
    CHECK_MSG(after_prefix.texts.size() == 5 && after_prefix.texts[4] == "①",
              "confirmed prefix active yi page mismatch: " +
                  JoinVec(after_prefix.texts));
  }
  CHECK(rime.api->process_key(sid, kKeyF8, 0) != False);
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"①", "Ⅰ", "⑴", "⒈", "ⅰ", "❶", "㈠", "㊀"}));
  CHECK(rime.api->process_key(sid, kKeyEscape, 0) != False);
  CHECK(GetPageSnapshot(rime.api, sid).texts[0] == "一");
  CHECK(rime.api->process_key(sid, kKeyF8, 0) != False);
  CHECK(rime.api->process_key(sid, kKeySpace, 0) != False);
  CHECK_MSG(ConsumeCommit(rime.api, sid) == "你①",
            "confirmed prefix commit did not preserve 你");

  // 12b. M2: Expanded state + modified combos (Ctrl+F8, Shift+F8) MUST NOT
  //      desync state; subsequent Escape / BackSpace still cancels cleanly!
  //      Ordinary typing (`a`) during expansion invalidates via group-0
  //      update_notifier and transitions back to normal mode!
  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "yi");
  CHECK(rime.api->process_key(sid, kKeyF8, 0) != False);
  CHECK(GetPageSnapshot(rime.api, sid).texts[0] == "①");
  CHECK(rime.api->process_key(sid, kKeyF8, kKeyCtrlMask) == False);
  CHECK(GetPageSnapshot(rime.api, sid).texts[0] == "①");
  CHECK(rime.api->process_key(sid, kKeyEscape, 0) != False);
  CHECK(GetPageSnapshot(rime.api, sid).texts[0] == "一");
  CHECK(GetPageSnapshot(rime.api, sid).texts[4] == "①");

  CHECK(rime.api->process_key(sid, kKeyF8, 0) != False);
  CHECK(rime.api->process_key(sid, kKeyF8, kKeyShiftMask) == False);
  CHECK(rime.api->process_key(sid, kKeyBackSpace, 0) != False);
  {
    const char* raw_in = rime.api->get_input(sid);
    CHECK(raw_in && std::string(raw_in) == "yi");
    CHECK(GetPageSnapshot(rime.api, sid).texts[0] == "一");
  }

  // Ordinary typing while expanded transitions immediately to normal mode!
  CHECK(rime.api->process_key(sid, kKeyF8, 0) != False);
  CHECK(GetPageSnapshot(rime.api, sid).texts[0] == "①");
  TypeAscii(rime.api, sid, "xx");  // input becomes `yixx`
  {
    const auto all = GetAllCandidates(rime.api, sid);
    CHECK_MSG(std::find(all.begin(), all.end(), "①") == all.end(),
              "ordinary typing during expansion failed to leave expanded mode");
  }

  // 12c. M3: Duplicate-candidate flood (200 duplicate "一" before distinct
  //      candidates) resolves cleanly under MAX_RAW_BUFFER = 64!
  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "dupflood");
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"一", "以", "已", "意", "①", "依", "易"}));

  // 13. Runtime switch off (`hare_symbols = False`) during expansion & normal.
  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "yi");
  CHECK(rime.api->process_key(sid, kKeyF8, 0) != False);
  CHECK(GetPageSnapshot(rime.api, sid).texts[0] == "①");
  rime.api->set_option(sid, "hare_symbols", False);
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"一", "以", "已", "意", "依", "易", "衣"}));
  CHECK(rime.api->process_key(sid, kKeyF8, 0) == False);
  rime.api->set_option(sid, "hare_symbols", True);

  // 14. Key delegation: idle, modified, release, unmatched, comma.
  rime.api->clear_composition(sid);
  CHECK(rime.api->process_key(sid, kKeyF8, 0) == False);  // idle
  TypeAscii(rime.api, sid, "yi");
  CHECK(rime.api->process_key(sid, kKeyF8, kKeyCtrlMask) == False);
  CHECK(rime.api->process_key(sid, kKeyF8, kKeyShiftMask) == False);
  CHECK(rime.api->process_key(sid, kKeyF8, kKeyReleaseMask) == False);
  // Comma still works as native key_binder binding!
  CHECK(rime.api->process_key(sid, kKeyEqual, 0) != False);
  CHECK(GetPageSnapshot(rime.api, sid).page_no == 1);
  CHECK(rime.api->process_key(sid, kKeyComma, 0) != False);
  CHECK(GetPageSnapshot(rime.api, sid).page_no == 0);

  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "zzzz");
  CHECK(rime.api->process_key(sid, kKeyF8, 0) == False);  // unmatched

  // 15. Special modes (`/sym`, `` `abc ``, `ascii_mode`).
  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "/sym");
  CHECK(rime.api->process_key(sid, kKeyF8, 0) == False);
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"符号命令1", "符号命令2"}));

  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "`abc");
  CHECK(rime.api->process_key(sid, kKeyF8, 0) == False);

  rime.api->clear_composition(sid);
  rime.api->set_option(sid, "ascii_mode", True);
  CHECK(rime.api->process_key(sid, kKeyF8, 0) == False);
  rime.api->set_option(sid, "ascii_mode", False);

  // 16. Concurrent session isolation.
  RimeSessionId sid2 = rime.api->create_session();
  CHECK(sid2 != 0);
  CHECK(rime.api->select_schema(sid2, "fixture") != False);
  rime.api->clear_composition(sid);
  rime.api->clear_composition(sid2);
  TypeAscii(rime.api, sid, "yi");
  TypeAscii(rime.api, sid2, "yi");
  CHECK(rime.api->process_key(sid, kKeyF8, 0) != False);
  CHECK(GetPageSnapshot(rime.api, sid).texts[0] == "①");
  // sid2 MUST stay in normal mode!
  CHECK(GetPageSnapshot(rime.api, sid2).texts[0] == "一");
  CHECK(GetPageSnapshot(rime.api, sid2).texts[4] == "①");
  rime.api->destroy_session(sid2);

  rime.api->destroy_session(sid);
  rime.api->finalize();
  std::cout << "[PASS] main_engine\n";
  return true;
}

// ============================================================================
// Subcase 2: Wanxiang-like Pipeline (page_size 6, F7 conflict, custom F9,
//            page_size 1, and luna_pinyin-like pipeline)
// ============================================================================
bool RunWanxiangPipelineCase(const fs::path& repo_root,
                             const std::string& run_id) {
  std::cout << "[CASE] wanxiang_pipeline (" << ArchName() << ")\n";
  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;

  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "wanxiang_pipeline"))
    return false;

  CHECK(WriteTextFile(env.shared_dir / L"lua" / L"fixture_trans.lua",
                      kFixtureTranslatorLua));
  // Pass-through dummy filter simulating Wanxiang's super_sequence*F.
  CHECK(WriteTextFile(env.shared_dir / L"lua" / L"dummy_seq.lua",
                      "local F = {}\n"
                      "function F.func(input, env)\n"
                      "  for c in input:iter() do yield(c) end\n"
                      "end\n"
                      "return { F = F }\n"));
  CHECK(WriteTextFile(
      env.shared_dir / L"default.yaml",
      MakeDefaultYaml({"wanxiang_sim", "page1_sim", "page2_sim",
                       "ns_uniq_sim", "bad_pipe", "bad_filter_item"},
                      5)));

  const std::string wanxiang_extra =
      "key_binder:\n"
      "  tips_key: comma\n"
      "  bindings:\n"
      "    - { when: composing, accept: F7, send: Escape }\n"
      "    - { when: has_menu, accept: minus, send: Page_Up }\n"
      "    - { when: has_menu, accept: equal, send: Page_Down }\n";
  const std::string wanxiang_schema =
      "schema:\n"
      "  schema_id: wanxiang_sim\n"
      "  name: 万象模拟\n"
      "  version: \"1.0\"\n"
      "switches:\n"
      "  - name: ascii_mode\n"
      "    reset: 0\n"
      "engine:\n"
      "  processors:\n"
      "    - key_binder\n"
      "    - speller\n"
      "    - selector\n"
      "    - navigator\n"
      "    - express_editor\n"
      "  segmentors:\n"
      "    - abc_segmentor\n"
      "    - fallback_segmentor\n"
      "  translators:\n"
      "    - lua_translator@*fixture_trans\n"
      "  filters:\n"
      "    - lua_filter@*dummy_seq*F\n"
      "    - uniquifier\n"
      "speller:\n"
      "  alphabet: \"abcdefghijklmnopqrstuvwxyz';_\"\n"
      "menu:\n"
      "  page_size: 6\n" +
      wanxiang_extra;
  CHECK(WriteTextFile(env.shared_dir / L"wanxiang_sim.schema.yaml",
                      wanxiang_schema));
  CHECK(WriteTextFile(env.shared_dir / L"page1_sim.schema.yaml",
                      MakeFixtureSchemaYaml("page1_sim", "Page1Sim", 1, true)));
  // M4: page_size = 2 schema to verify normal & F8 share exact lookup window.
  CHECK(WriteTextFile(env.shared_dir / L"page2_sim.schema.yaml",
                      MakeFixtureSchemaYaml("page2_sim", "Page2Sim", 2, true)));
  // M5: namespaced terminal `uniquifier@custom` schema.
  const std::string ns_uniq_schema =
      "schema:\n"
      "  schema_id: ns_uniq_sim\n"
      "  name: NsUniqSim\n"
      "switches:\n"
      "  - name: ascii_mode\n"
      "    reset: 0\n"
      "engine:\n"
      "  processors:\n"
      "    - key_binder\n"
      "    - speller\n"
      "    - selector\n"
      "    - navigator\n"
      "    - express_editor\n"
      "  segmentors:\n"
      "    - abc_segmentor\n"
      "    - fallback_segmentor\n"
      "  translators:\n"
      "    - lua_translator@*fixture_trans\n"
      "  filters:\n"
      "    - uniquifier@custom\n"
      "speller:\n"
      "  alphabet: \"abcdefghijklmnopqrstuvwxyz';_\"\n"
      "menu:\n"
      "  page_size: 5\n";
  CHECK(WriteTextFile(env.shared_dir / L"ns_uniq_sim.schema.yaml",
                      ns_uniq_schema));
  // M5: unreadable / non-string filter entry -> must be rejected as unsupported_pipeline!
  const std::string bad_filter_item_schema =
      "schema:\n"
      "  schema_id: bad_filter_item\n"
      "  name: BadFilterItem\n"
      "engine:\n"
      "  processors:\n"
      "    - speller\n"
      "  segmentors:\n"
      "    - abc_segmentor\n"
      "  translators:\n"
      "    - lua_translator@*fixture_trans\n"
      "  filters:\n"
      "    - { broken: map_entry }\n"
      "    - uniquifier\n";
  CHECK(WriteTextFile(env.shared_dir / L"bad_filter_item.schema.yaml",
                      bad_filter_item_schema));
  // Non-terminal uniquifier -> must be rejected as unsupported_pipeline!
  const std::string bad_pipe_schema =
      "schema:\n"
      "  schema_id: bad_pipe\n"
      "  name: BadPipe\n"
      "engine:\n"
      "  processors:\n"
      "    - speller\n"
      "  segmentors:\n"
      "    - abc_segmentor\n"
      "  translators:\n"
      "    - lua_translator@*fixture_trans\n"
      "  filters:\n"
      "    - uniquifier\n"
      "    - lua_filter@*dummy_seq*F\n";
  CHECK(WriteTextFile(env.shared_dir / L"bad_pipe.schema.yaml",
                      bad_pipe_schema));

  RimeTraits traits = env.MakeTraits();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  CHECK(rime.api->prebuild() != False);
  CHECK(rime.api->deploy() != False);

  // Check unsupported_pipeline detection on bad_pipe & bad_filter_item (M5).
  {
    const auto bad = hare::ReadSymbolSettings(
        rime.api, {env.user_dir, env.shared_dir, "bad_pipe"});
    CHECK(bad.ok);
    CHECK(bad.ownership == hare::SymbolOwnershipStatus::kUnsupportedPipeline);

    const auto bad2 = hare::ReadSymbolSettings(
        rime.api, {env.user_dir, env.shared_dir, "bad_filter_item"});
    CHECK(bad2.ok);
    CHECK(bad2.ownership == hare::SymbolOwnershipStatus::kUnsupportedPipeline);

    // M5: uniquifier@custom MUST be recognized as kBeforeLastUniquifier!
    const auto ns_u = hare::ReadSymbolSettings(
        rime.api, {env.user_dir, env.shared_dir, "ns_uniq_sim"});
    CHECK(ns_u.ok);
    CHECK(ns_u.insert_mode ==
          hare::SymbolFilterInsertMode::kBeforeLastUniquifier);
    hare::SymbolApplyRequest ns_req;
    ns_req.user_dir = env.user_dir;
    ns_req.shared_dir = env.shared_dir;
    ns_req.schema_id = "ns_uniq_sim";
    ns_req.enable = true;
    ns_req.expand_key = "F8";
    ns_req.expected_source_snapshot = ns_u.source_snapshot;
    ns_req.expected_pipeline_fingerprint = ns_u.pipeline_fingerprint;
    CHECK(hare::ExecuteSymbolDeployTransaction(
              ns_req, rime.api, MakeIsolatedDeployHooks(L"ns_u"))
              .status == hare::SymbolDeployStatus::kOk);
  }

  // Check F7 conflict detection on wanxiang_sim.
  const auto snap = hare::ReadSymbolSettings(
      rime.api, {env.user_dir, env.shared_dir, "wanxiang_sim"});
  CHECK(snap.ok);
  bool saw_f7_conflict = false;
  bool saw_f9_ok = false;
  for (const auto& k : snap.available_keys) {
    if (k.key == "F7") {
      saw_f7_conflict = (!k.available && k.conflict_reason == "key_binder/bindings");
    }
    if (k.key == "F9") {
      saw_f9_ok = k.available;
    }
  }
  CHECK(saw_f7_conflict);
  CHECK(saw_f9_ok);

  // Attempting to enable with conflicting F7 must be rejected with kKeyConflict!
  {
    hare::SymbolApplyRequest bad_key_req;
    bad_key_req.user_dir = env.user_dir;
    bad_key_req.shared_dir = env.shared_dir;
    bad_key_req.schema_id = "wanxiang_sim";
    bad_key_req.enable = true;
    bad_key_req.expand_key = "F7";
    bad_key_req.expected_source_snapshot = snap.source_snapshot;
    bad_key_req.expected_pipeline_fingerprint = snap.pipeline_fingerprint;
    const auto r = hare::ExecuteSymbolDeployTransaction(
        bad_key_req, rime.api, MakeIsolatedDeployHooks(L"wx_f7"));
    CHECK(r.status == hare::SymbolDeployStatus::kKeyConflict);
  }

  // Enable wanxiang_sim with custom trigger F9 + enable page1_sim with F8.
  {
    hare::SymbolApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.schema_id = "wanxiang_sim";
    req.enable = true;
    req.expand_key = "F9";
    req.expected_source_snapshot = snap.source_snapshot;
    req.expected_pipeline_fingerprint = snap.pipeline_fingerprint;
    const auto r = hare::ExecuteSymbolDeployTransaction(
        req, rime.api, MakeIsolatedDeployHooks(L"wx_f9"));
    CHECK_MSG(r.status == hare::SymbolDeployStatus::kOk, r.diagnostic);
  }
  {
    const auto p1s = hare::ReadSymbolSettings(
        rime.api, {env.user_dir, env.shared_dir, "page1_sim"});
    hare::SymbolApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.schema_id = "page1_sim";
    req.enable = true;
    req.expand_key = "F8";
    req.expected_source_snapshot = p1s.source_snapshot;
    req.expected_pipeline_fingerprint = p1s.pipeline_fingerprint;
    const auto r = hare::ExecuteSymbolDeployTransaction(
        req, rime.api, MakeIsolatedDeployHooks(L"p1_f8"));
    CHECK_MSG(r.status == hare::SymbolDeployStatus::kOk, r.diagnostic);
  }
  {
    const auto p2s = hare::ReadSymbolSettings(
        rime.api, {env.user_dir, env.shared_dir, "page2_sim"});
    hare::SymbolApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.schema_id = "page2_sim";
    req.enable = true;
    req.expand_key = "F8";
    req.expected_source_snapshot = p2s.source_snapshot;
    req.expected_pipeline_fingerprint = p2s.pipeline_fingerprint;
    const auto r = hare::ExecuteSymbolDeployTransaction(
        req, rime.api, MakeIsolatedDeployHooks(L"p2_f8"));
    CHECK_MSG(r.status == hare::SymbolDeployStatus::kOk, r.diagnostic);
  }

  rime.api->finalize();
  rime.api->initialize(&traits);

  RimeSessionId sid = rime.api->create_session();
  CHECK(sid != 0);
  CHECK(rime.api->select_schema(sid, "wanxiang_sim") != False);

  // Page size 6: yi -> 一 以 已 意 依 ① 易 衣!
  TypeAscii(rime.api, sid, "yi");
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"一", "以", "已", "意", "依", "①", "易", "衣"}));
  // Custom trigger F9: F8 must NOT expand; F9 MUST expand!
  CHECK(rime.api->process_key(sid, kKeyF8, 0) == False);
  CHECK(rime.api->process_key(sid, kKeyF9, 0) != False);
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"①", "Ⅰ", "⑴", "⒈", "ⅰ", "❶", "㈠", "㊀"}));
  CHECK(rime.api->process_key(sid, kKeyF9, 0) != False);
  CHECK(GetPageSnapshot(rime.api, sid).texts[0] == "一");

  // Page size 1: preserves rank 1 in normal mode, explicit F8 expansion works!
  CHECK(rime.api->select_schema(sid, "page1_sim") != False);
  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "yi");
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"一", "以", "已", "意", "依", "易", "衣"}));
  CHECK(rime.api->process_key(sid, kKeyF8, 0) != False);
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"①", "Ⅰ", "⑴", "⒈", "ⅰ", "❶", "㈠", "㊀"}));

  // M4: Page size 2 consistency — `p2test` has rank 1="无", rank 2="右".
  // Lookup window for page_size=2 is 1, so normal mode does NOT insert →,
  // and F8 at rank 0 ALSO returns False (zero disagreement!). Highlighting
  // rank 1 ("右") explicitly expands →!
  CHECK(rime.api->select_schema(sid, "page2_sim") != False);
  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "ptwotest");
  CHECK((GetPageSnapshot(rime.api, sid).texts ==
         std::vector<std::string>{"无", "右"}));
  CHECK(rime.api->process_key(sid, kKeyF8, 0) == False);
  CHECK(rime.api->highlight_candidate_on_current_page(sid, 1) != False);
  CHECK(rime.api->process_key(sid, kKeyF8, 0) != False);
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"→", "➔", "➜", "➡", "⇨", "☞", "⇒", "↦", "⟶"}));

  // M5: Namespaced `uniquifier@custom` handles duplicate candidates cleanly.
  CHECK(rime.api->select_schema(sid, "ns_uniq_sim") != False);
  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "dups");
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"一", "以", "已", "意", "①", "依", "易"}));

  rime.api->destroy_session(sid);
  rime.api->finalize();
  std::cout << "[PASS] wanxiang_pipeline\n";
  return true;
}

// ============================================================================
// Subcase 3: User Override Shadowing (<user_dir>\lua\hare\symbols_data.lua)
// ============================================================================
bool RunUserOverrideCase(const fs::path& repo_root, const std::string& run_id) {
  std::cout << "[CASE] user_override (" << ArchName() << ")\n";
  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;

  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "user_override"))
    return false;

  CHECK(WriteTextFile(env.shared_dir / L"lua" / L"fixture_trans.lua",
                      kFixtureTranslatorLua));
  CHECK(WriteTextFile(env.shared_dir / L"default.yaml",
                      MakeDefaultYaml({"fixture"}, 5)));
  CHECK(WriteTextFile(env.shared_dir / L"fixture.schema.yaml",
                      MakeFixtureSchemaYaml("fixture", "Fixture", 5, true)));
  // User override completely shadows shared symbols_data.lua!
  CHECK(WriteTextFile(
      env.user_dir / L"lua" / L"hare" / L"symbols_data.lua",
      "return {\n"
      "  version = 1,\n"
      "  entries = {\n"
      "    { id = 'custom_yi', pinyin = { 'yi' }, words = { '一' }, symbols = { '★', '☆', '✦' } },\n"
      "  },\n"
      "}\n"));

  RimeTraits traits = env.MakeTraits();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  CHECK(rime.api->prebuild() != False);
  CHECK(rime.api->deploy() != False);

  const auto snap = hare::ReadSymbolSettings(
      rime.api, {env.user_dir, env.shared_dir, "fixture"});
  hare::SymbolApplyRequest req;
  req.user_dir = env.user_dir;
  req.shared_dir = env.shared_dir;
  req.schema_id = "fixture";
  req.enable = true;
  req.expand_key = "F8";
  req.expected_source_snapshot = snap.source_snapshot;
  req.expected_pipeline_fingerprint = snap.pipeline_fingerprint;
  CHECK(hare::ExecuteSymbolDeployTransaction(
            req, rime.api, MakeIsolatedDeployHooks(L"override"))
            .status == hare::SymbolDeployStatus::kOk);

  rime.api->finalize();
  rime.api->initialize(&traits);

  RimeSessionId sid = rime.api->create_session();
  CHECK(sid != 0);
  CHECK(rime.api->select_schema(sid, "fixture") != False);
  TypeAscii(rime.api, sid, "yi");
  CHECK((GetPageSnapshot(rime.api, sid).texts ==
         std::vector<std::string>{"一", "以", "已", "意", "★"}));
  CHECK(rime.api->process_key(sid, kKeyF8, 0) != False);
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"★", "☆", "✦"}));
  // `you` was removed by complete replacement override -> no arrow inserted!
  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "you");
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"有", "又", "由", "右", "友", "油", "游"}));

  rime.api->destroy_session(sid);
  rime.api->finalize();
  std::cout << "[PASS] user_override\n";
  return true;
}

// ============================================================================
// Subcase 4: Invalid User Data Module Graceful Degradation
// ============================================================================
bool RunInvalidDataCase(const fs::path& repo_root, const std::string& run_id) {
  std::cout << "[CASE] invalid_data (" << ArchName() << ")\n";
  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;

  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "invalid_data"))
    return false;

  CHECK(WriteTextFile(env.shared_dir / L"lua" / L"fixture_trans.lua",
                      kFixtureTranslatorLua));
  CHECK(WriteTextFile(env.shared_dir / L"default.yaml",
                      MakeDefaultYaml({"fixture"}, 5)));
  CHECK(WriteTextFile(env.shared_dir / L"fixture.schema.yaml",
                      MakeFixtureSchemaYaml("fixture", "Fixture", 5, true)));
  // Corrupt data module (wrong version + duplicate IDs).
  CHECK(WriteTextFile(env.user_dir / L"lua" / L"hare" / L"symbols_data.lua",
                      "return { version = 999, entries = {} }\n"));

  RimeTraits traits = env.MakeTraits();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  CHECK(rime.api->prebuild() != False);
  CHECK(rime.api->deploy() != False);

  const auto snap = hare::ReadSymbolSettings(
      rime.api, {env.user_dir, env.shared_dir, "fixture"});
  hare::SymbolApplyRequest req;
  req.user_dir = env.user_dir;
  req.shared_dir = env.shared_dir;
  req.schema_id = "fixture";
  req.enable = true;
  req.expand_key = "F8";
  req.expected_source_snapshot = snap.source_snapshot;
  req.expected_pipeline_fingerprint = snap.pipeline_fingerprint;
  CHECK(hare::ExecuteSymbolDeployTransaction(
            req, rime.api, MakeIsolatedDeployHooks(L"invalid"))
            .status == hare::SymbolDeployStatus::kOk);

  rime.api->finalize();
  rime.api->initialize(&traits);

  RimeSessionId sid = rime.api->create_session();
  CHECK(sid != 0);
  CHECK(rime.api->select_schema(sid, "fixture") != False);
  TypeAscii(rime.api, sid, "yi");
  // Native candidates remain completely intact; F8 passes through safely.
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"一", "以", "已", "意", "依", "易", "衣"}));
  CHECK(rime.api->process_key(sid, kKeyF8, 0) == False);

  rime.api->destroy_session(sid);
  rime.api->finalize();
  std::cout << "[PASS] invalid_data\n";
  return true;
}

// ============================================================================
// Subcase 5: Real table_translator Dictionary Learning Non-Pollution Test
// ============================================================================
bool RunLearningCase(const fs::path& repo_root, const std::string& run_id) {
  std::cout << "[CASE] learning_test (" << ArchName() << ")\n";
  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;

  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "learning_test"))
    return false;

  CHECK(WriteTextFile(env.shared_dir / L"default.yaml",
                      MakeDefaultYaml({"learn_tbl"}, 5)));
  const std::string dict_yaml =
      "---\n"
      "name: learn_tbl\n"
      "version: \"1.0\"\n"
      "sort: by_weight\n"
      "...\n"
      "你好\tni\t100\n"
      "一\tyi\t100\n"
      "以\tyi\t90\n"
      "已\tyi\t80\n"
      "意\tyi\t70\n"
      "依\tyi\t60\n"
      "右\tyou\t100\n"
      "又\tyou\t90\n"
      "由\tyou\t80\n"
      "有\tyou\t70\n"
      "友\tyou\t60\n";
  CHECK(WriteTextFile(env.shared_dir / L"learn_tbl.dict.yaml", dict_yaml));
  const std::string schema_yaml =
      "schema:\n"
      "  schema_id: learn_tbl\n"
      "  name: LearnTbl\n"
      "switches:\n"
      "  - name: ascii_mode\n"
      "    reset: 0\n"
      "engine:\n"
      "  processors:\n"
      "    - key_binder\n"
      "    - speller\n"
      "    - selector\n"
      "    - navigator\n"
      "    - express_editor\n"
      "  segmentors:\n"
      "    - abc_segmentor\n"
      "    - fallback_segmentor\n"
      "  translators:\n"
      "    - table_translator\n"
      "  filters:\n"
      "    - uniquifier\n"
      "speller:\n"
      "  alphabet: zyxwvutsrqponmlkjihgfedcba\n"
      "translator:\n"
      "  dictionary: learn_tbl\n"
      "  enable_user_dict: true\n"
      "  enable_sentence: false\n"
      "menu:\n"
      "  page_size: 5\n";
  CHECK(WriteTextFile(env.shared_dir / L"learn_tbl.schema.yaml", schema_yaml));

  RimeTraits traits = env.MakeTraits();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  CHECK(rime.api->prebuild() != False);
  CHECK(rime.api->deploy() != False);

  const auto snap = hare::ReadSymbolSettings(
      rime.api, {env.user_dir, env.shared_dir, "learn_tbl"});
  hare::SymbolApplyRequest req;
  req.user_dir = env.user_dir;
  req.shared_dir = env.shared_dir;
  req.schema_id = "learn_tbl";
  req.enable = true;
  req.expand_key = "F8";
  req.expected_source_snapshot = snap.source_snapshot;
  req.expected_pipeline_fingerprint = snap.pipeline_fingerprint;
  CHECK(hare::ExecuteSymbolDeployTransaction(
            req, rime.api, MakeIsolatedDeployHooks(L"learn"))
            .status == hare::SymbolDeployStatus::kOk);

  rime.api->finalize();
  rime.api->initialize(&traits);

  RimeSessionId sid = rime.api->create_session();
  CHECK(sid != 0);
  CHECK(rime.api->select_schema(sid, "learn_tbl") != False);

  // Positive learning control: commit normal phrase "你好".
  TypeAscii(rime.api, sid, "ni");
  CHECK(rime.api->process_key(sid, kKeySpace, 0) != False);
  CHECK(ConsumeCommit(rime.api, sid) == "你好");

  // Repeatedly commit ordinary Hare symbol ① and expanded symbols Ⅰ and →.
  for (int i = 0; i < 3; ++i) {
    TypeAscii(rime.api, sid, "yi");
    CHECK(GetPageSnapshot(rime.api, sid).texts[4] == "①");
    CHECK(rime.api->select_candidate_on_current_page(sid, 4) != False);
    CHECK(ConsumeCommit(rime.api, sid) == "①");

    TypeAscii(rime.api, sid, "yi");
    CHECK(rime.api->process_key(sid, kKeyF8, 0) != False);
    CHECK(rime.api->process_key(sid, '2', 0) != False);
    CHECK(ConsumeCommit(rime.api, sid) == "Ⅰ");

    TypeAscii(rime.api, sid, "you");
    CHECK(rime.api->process_key(sid, kKeyF8, 0) != False);
    CHECK(rime.api->process_key(sid, kKeySpace, 0) != False);
    CHECK(ConsumeCommit(rime.api, sid) == "→");
  }

  rime.api->destroy_session(sid);
  rime.api->finalize();

  // Export userdict through levers API and verify positive control + zero
  // symbol pollution!
  rime.api->deployer_initialize(&traits);
  RimeModule* levers_mod = rime.api->find_module("levers");
  CHECK(levers_mod != nullptr && levers_mod->get_api != nullptr);
  auto* levers = reinterpret_cast<RimeLeversApi*>(levers_mod->get_api());
  CHECK(levers != nullptr && RIME_PROVIDED(levers, export_user_dict));

  const fs::path export_path = env.root / L"learn_tbl_export.txt";
  const std::string export_utf8 = WideToUtf8(export_path.wstring());
  const int exported = levers->export_user_dict("learn_tbl", export_utf8.c_str());
  CHECK_MSG(exported >= 1, "positive control user_dict export returned " +
                               std::to_string(exported));

  const std::string dump = ReadTextFile(export_path);
  CHECK_MSG(dump.find("你好") != std::string::npos,
            "positive learning control missing from exported userdict");
  CHECK_MSG(dump.find("①") == std::string::npos,
            "ordinary Hare symbol polluted userdict!");
  CHECK_MSG(dump.find("Ⅰ") == std::string::npos,
            "expanded Hare symbol Ⅰ polluted userdict!");
  CHECK_MSG(dump.find("→") == std::string::npos,
            "expanded Hare symbol → polluted userdict!");

  rime.api->finalize();
  std::cout << "[PASS] learning_test\n";
  return true;
}

// ============================================================================
// Subcase 6: Source-Preserving Patcher, Checked Deployment Faults, Rapid
//            Toggle, Inheritance, and SymbolPanel Bridge Security Tests
// ============================================================================
bool RunPatcherAndBridgeCase(const fs::path& repo_root,
                             const std::string& run_id) {
  std::cout << "[CASE] patcher_and_bridge (" << ArchName() << ")\n";
  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;

  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "patcher_and_bridge"))
    return false;

  CHECK(WriteTextFile(env.shared_dir / L"lua" / L"fixture_trans.lua",
                      kFixtureTranslatorLua));
  CHECK(WriteTextFile(
      env.shared_dir / L"default.yaml",
      MakeDefaultYaml({"fixture", "child_sim", "grandchild_sim"}, 5)));
  CHECK(WriteTextFile(env.shared_dir / L"fixture.schema.yaml",
                      MakeFixtureSchemaYaml("fixture", "Fixture", 5, true)));
  // 3-level inheritance chain (fixture -> child_sim -> grandchild_sim) to
  // verify M6 transitive cycle-safe dependent schema deployment on enable,
  // disable, and rollback.
  const std::string child_schema =
      "schema:\n"
      "  schema_id: child_sim\n"
      "  name: ChildSim\n"
      "switches:\n"
      "  - name: ascii_mode\n"
      "    reset: 0\n"
      "engine:\n"
      "  __include: fixture.schema:/engine\n";
  const std::string grandchild_schema =
      "schema:\n"
      "  schema_id: grandchild_sim\n"
      "  name: GrandchildSim\n"
      "switches:\n"
      "  - name: ascii_mode\n"
      "    reset: 0\n"
      "engine:\n"
      "  __include: child_sim.schema:/engine\n";
  CHECK(WriteTextFile(env.shared_dir / L"child_sim.schema.yaml", child_schema));
  CHECK(WriteTextFile(env.shared_dir / L"grandchild_sim.schema.yaml",
                      grandchild_schema));

  RimeTraits traits = env.MakeTraits();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  CHECK(rime.api->prebuild() != False);
  CHECK(rime.api->deploy() != False);

  // --- A. Pure source-preserving patcher matrix ---
  {
    // 1. UTF-8 BOM + LF + Wanxiang comments & nested list-index directives!
    const std::string wx_orig =
        "\xEF\xBB\xBF# Wanxiang custom header\n"
        "patch:\n"
        "  # keep user comment\n"
        "  \"speller/algebra/__patch\":\n"
        "    - wanxiang_algebra:/zrm\n"
        "  \"switches/@1/reset\": 1  # trailing comment\n";

    hare::SymbolPatchRequest en;
    en.enable = true;
    en.expand_key = "F8";
    en.insert_mode = hare::SymbolFilterInsertMode::kBeforeLastUniquifier;
    const auto r1 = hare::PatchSymbolSettingsText(wx_orig, en, rime.api);
    CHECK_MSG(r1.status == hare::SymbolPatchStatus::kOk && r1.changed,
              r1.diagnostic);
    // Preserves BOM, comments, LF, Wanxiang directives!
    CHECK(r1.patched_yaml.rfind("\xEF\xBB\xBF# Wanxiang custom header\n", 0) == 0);
    CHECK(r1.patched_yaml.find("\"speller/algebra/__patch\":") != std::string::npos);
    CHECK(r1.patched_yaml.find("\"switches/@1/reset\": 1  # trailing comment") !=
          std::string::npos);
    CHECK(r1.patched_yaml.find('\r') == std::string::npos);

    // 2. Repeated identical enable -> kUnchanged!
    const auto r2 = hare::PatchSymbolSettingsText(r1.patched_yaml, en, rime.api);
    CHECK(r2.status == hare::SymbolPatchStatus::kUnchanged && !r2.changed);

    // 3. Key change (F8 -> F9) replaces ONLY key value span!
    en.expand_key = "F9";
    const auto r3 = hare::PatchSymbolSettingsText(r1.patched_yaml, en, rime.api);
    CHECK(r3.status == hare::SymbolPatchStatus::kOk && r3.changed);
    CHECK(r3.patched_yaml.find("\"hare_symbols/expand_key\": \"F9\"") !=
          std::string::npos);
    CHECK(r3.patched_yaml.find("# keep user comment") != std::string::npos);

    // 4. Disable restores exact original bytes!
    hare::SymbolPatchRequest dis;
    dis.enable = false;
    const auto r4 = hare::PatchSymbolSettingsText(r3.patched_yaml, dis, rime.api);
    CHECK(r4.status == hare::SymbolPatchStatus::kOk && r4.changed);
    CHECK_MSG(r4.patched_yaml == wx_orig, "disable did not cleanly round-trip");

    // 5. Empty / comments-only / empty `patch:` / flow `patch: {a: 1}`.
    const auto r_empty = hare::PatchSymbolSettingsText("", en, rime.api);
    CHECK(r_empty.status == hare::SymbolPatchStatus::kOk);
    const auto r_empty_dis =
        hare::PatchSymbolSettingsText(r_empty.patched_yaml, dis, rime.api);
    CHECK(r_empty_dis.status == hare::SymbolPatchStatus::kOk);
    CHECK(r_empty_dis.patched_yaml.find("patch: {}") != std::string::npos);

    const auto r_null_patch =
        hare::PatchSymbolSettingsText("# note\r\npatch:\r\n", en, rime.api);
    CHECK(r_null_patch.status == hare::SymbolPatchStatus::kOk);
    CHECK(r_null_patch.patched_yaml.find("\r\n") != std::string::npos);

    const auto r_flow =
        hare::PatchSymbolSettingsText("patch: {foo: bar}\n", en, rime.api);
    CHECK_MSG(r_flow.status == hare::SymbolPatchStatus::kOk, r_flow.diagnostic);
    const auto r_flow_dis =
        hare::PatchSymbolSettingsText(r_flow.patched_yaml, dis, rime.api);
    CHECK_MSG(r_flow_dis.status == hare::SymbolPatchStatus::kOk,
              r_flow_dis.diagnostic);
    CHECK(r_flow_dis.patched_yaml.find("foo: bar") != std::string::npos);

    // 6. Conflict & unsupported YAML rejections.
    const auto r_manual = hare::PatchSymbolSettingsText(
        "patch:\n  \"hare_symbols/expand_key\": F6\n", en, rime.api);
    CHECK(r_manual.status == hare::SymbolPatchStatus::kConflict);

    // Externally modified managed block -> kConflict!
    std::string tampered = r1.patched_yaml;
    const size_t p = tampered.find("lua_processor@*hare.symbols*P");
    CHECK(p != std::string::npos);
    tampered.replace(p, 29, "lua_processor@*custom.proc");
    CHECK(hare::PatchSymbolSettingsText(tampered, en, rime.api).status ==
          hare::SymbolPatchStatus::kConflict);

    // H4: Editing switch `states` labels inside managed block -> kConflict on
    // BOTH enable and disable (must NOT silently delete user edits!).
    {
      std::string tampered_states = r1.patched_yaml;
      const size_t sp = tampered_states.find("符号关");
      CHECK(sp != std::string::npos);
      tampered_states.replace(sp, std::strlen("符号关"), "自定义关闭");
      const size_t sp2 = tampered_states.find("符号开");
      CHECK(sp2 != std::string::npos);
      tampered_states.replace(sp2, std::strlen("符号开"), "自定义开启");
      CHECK(hare::PatchSymbolSettingsText(tampered_states, en, rime.api)
                .status == hare::SymbolPatchStatus::kConflict);
      CHECK(hare::PatchSymbolSettingsText(tampered_states, dis, rime.api)
                .status == hare::SymbolPatchStatus::kConflict);
    }

    // H4: Adding a manual comment inside the managed block -> kConflict!
    {
      std::string tampered_comment = r1.patched_yaml;
      const size_t ep = tampered_comment.find("# hare:symbols:end");
      CHECK(ep != std::string::npos);
      tampered_comment.insert(ep, "  # manual user note\n");
      CHECK(hare::PatchSymbolSettingsText(tampered_comment, dis, rime.api)
                .status == hare::SymbolPatchStatus::kConflict);
    }

    // H4: Manually editing valid enum value `"F8"` -> `"F9"` inside the managed
    // block (preserving exact formatting & header comment) MUST mismatch the
    // canonical header fingerprint and return kConflict on enable & disable!
    {
      CHECK(r1.patched_yaml.find("# hare:managed:hare.symbols:v1:") !=
            std::string::npos);
      std::string tampered_key = r1.patched_yaml;
      const size_t kp = tampered_key.find("\"F8\"");
      CHECK(kp != std::string::npos);
      tampered_key.replace(kp, 4, "\"F9\"");
      CHECK(hare::PatchSymbolSettingsText(tampered_key, en, rime.api).status ==
            hare::SymbolPatchStatus::kConflict);
      CHECK(hare::PatchSymbolSettingsText(tampered_key, dis, rime.api).status ==
            hare::SymbolPatchStatus::kConflict);
    }

    // Overlapping whole-list edit -> kUnsupportedYaml!
    CHECK(hare::PatchSymbolSettingsText(
              "patch:\n  engine/filters:\n    - uniquifier\n", en, rime.api)
              .status == hare::SymbolPatchStatus::kUnsupportedYaml);

    // Alias / merge key -> kUnsupportedYaml!
    CHECK(hare::PatchSymbolSettingsText(
              "defaults: &d\n  a: 1\npatch:\n  <<: *d\n", en, rime.api)
              .status == hare::SymbolPatchStatus::kUnsupportedYaml);
  }

  // --- B. Checked Deployment Transactions, Rapid Toggle, Faults & Ordering ---
  const hare::SymbolSettingsLocation loc{env.user_dir, env.shared_dir,
                                         "fixture"};
  const fs::path fixture_custom = env.user_dir / L"fixture.custom.yaml";

  // 0a. M1: When fixture.custom.yaml is kAbsent before publish and deployment
  //     fails, rollback MUST remove it recoverably and leave state == kAbsent
  //     (NOT an empty YAML file!).
  {
    const auto s_absent = hare::ReadSymbolSettings(rime.api, loc);
    CHECK(s_absent.source_snapshot.state == weasel::FileHashState::kAbsent);
    hare::SymbolApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.schema_id = "fixture";
    req.enable = true;
    req.expand_key = "F8";
    req.expected_source_snapshot = s_absent.source_snapshot;
    req.expected_pipeline_fingerprint = s_absent.pipeline_fingerprint;
    auto hooks = MakeIsolatedDeployHooks(L"m1_absent_rb", true);
    hooks.faults.fail_deploy = true;
    const auto r = hare::ExecuteSymbolDeployTransaction(req, rime.api, hooks);
    CHECK(r.status == hare::SymbolDeployStatus::kDeployFailedRolledBack);
    CHECK(!fs::exists(fixture_custom));
    CHECK(r.refreshed_snapshot.source_snapshot.state ==
          weasel::FileHashState::kAbsent);
  }

  // 0b. H1: External file creation during mtime wait when original was kAbsent
  //     MUST NOT be overwritten (non-replacing atomic publish -> kConflict)!
  {
    const auto s_absent = hare::ReadSymbolSettings(rime.api, loc);
    CHECK(s_absent.source_snapshot.state == weasel::FileHashState::kAbsent);
    hare::SymbolApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.schema_id = "fixture";
    req.enable = true;
    req.expand_key = "F8";
    req.expected_source_snapshot = s_absent.source_snapshot;
    req.expected_pipeline_fingerprint = s_absent.pipeline_fingerprint;
    auto hooks = MakeIsolatedDeployHooks(L"h1_absent_race", true);
    hooks.faults.during_publish_mtime_wait = [&]() {
      WriteTextFile(fixture_custom, "# created externally during mtime wait\n");
    };
    const auto r = hare::ExecuteSymbolDeployTransaction(req, rime.api, hooks);
    CHECK(r.status == hare::SymbolDeployStatus::kConflict);
    CHECK(ReadTextFile(fixture_custom) ==
          "# created externally during mtime wait\n");
    // Reset to clean empty patch for next test via Recycle Bin semantics.
    CHECK(WriteTextFile(fixture_custom, "patch: {}\n"));
  }

  // 1. Rapid enable -> disable -> enable within 1 second + mutex-before-EndMaint ordering!
  std::vector<std::string> maint_events;
  {
    const auto s0 = hare::ReadSymbolSettings(rime.api, loc);
    hare::SymbolApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.schema_id = "fixture";
    req.enable = true;
    req.expand_key = "F8";
    req.expected_source_snapshot = s0.source_snapshot;
    req.expected_pipeline_fingerprint = s0.pipeline_fingerprint;

    auto hooks = MakeIsolatedDeployHooks(L"rapid1", true);
    hooks.maintenance.order_observer = [&](const char* ev) {
      maint_events.emplace_back(ev);
    };
    const auto d1 = hare::ExecuteSymbolDeployTransaction(req, rime.api, hooks);
    CHECK_MSG(d1.status == hare::SymbolDeployStatus::kOk, d1.diagnostic);
    CHECK(d1.refreshed_snapshot.enabled);

    // Verify mutex was released strictly BEFORE end_maintenance!
    auto it_mut = std::find(maint_events.begin(), maint_events.end(),
                            "mutex_released");
    auto it_end = std::find(maint_events.begin(), maint_events.end(),
                            "maintenance_ended");
    CHECK(it_mut != maint_events.end() && it_end != maint_events.end() &&
          it_mut < it_end);

    // Immediately disable within the same second!
    req.enable = false;
    req.expected_source_snapshot = d1.refreshed_snapshot.source_snapshot;
    req.expected_pipeline_fingerprint =
        d1.refreshed_snapshot.pipeline_fingerprint;
    const auto d2 = hare::ExecuteSymbolDeployTransaction(
        req, rime.api, MakeIsolatedDeployHooks(L"rapid2", false));
    CHECK_MSG(d2.status == hare::SymbolDeployStatus::kSavedPendingReload,
              d2.diagnostic);
    CHECK(d2.reload_pending);
    CHECK(!d2.refreshed_snapshot.enabled);

    // Immediately re-enable within the same second!
    req.enable = true;
    req.expand_key = "F6";
    req.expected_source_snapshot = d2.refreshed_snapshot.source_snapshot;
    req.expected_pipeline_fingerprint =
        d2.refreshed_snapshot.pipeline_fingerprint;
    const auto d3 = hare::ExecuteSymbolDeployTransaction(
        req, rime.api, MakeIsolatedDeployHooks(L"rapid3", true));
    CHECK_MSG(d3.status == hare::SymbolDeployStatus::kOk, d3.diagnostic);
    CHECK(d3.refreshed_snapshot.enabled &&
          d3.refreshed_snapshot.expand_key == "F6");
  }

  // 2. M6: 3-level transitive inheritance (fixture -> child_sim ->
  //    grandchild_sim) verified DIRECTLY after parent enable, disable, and
  //    rollback with ZERO manual extra `deploy_schema` calls!
  {
    const auto child_snap = hare::ReadSymbolSettings(
        rime.api, {env.user_dir, env.shared_dir, "child_sim"});
    const auto grand_snap = hare::ReadSymbolSettings(
        rime.api, {env.user_dir, env.shared_dir, "grandchild_sim"});
    CHECK(child_snap.ok && grand_snap.ok);
    CHECK_MSG(child_snap.ownership == hare::SymbolOwnershipStatus::kInherited,
              "child_sim not redeployed by parent enable: " +
                  child_snap.diagnostic);
    CHECK_MSG(grand_snap.ownership == hare::SymbolOwnershipStatus::kInherited,
              "grandchild_sim not redeployed transitively by parent enable: " +
                  grand_snap.diagnostic);

    // Disable on fixture -> BOTH child_sim and grandchild_sim return to kAbsent!
    const auto cur_en = hare::ReadSymbolSettings(rime.api, loc);
    hare::SymbolApplyRequest dis_req;
    dis_req.user_dir = env.user_dir;
    dis_req.shared_dir = env.shared_dir;
    dis_req.schema_id = "fixture";
    dis_req.enable = false;
    dis_req.expected_source_snapshot = cur_en.source_snapshot;
    dis_req.expected_pipeline_fingerprint = cur_en.pipeline_fingerprint;
    const auto dis_res = hare::ExecuteSymbolDeployTransaction(
        dis_req, rime.api, MakeIsolatedDeployHooks(L"m6_dis", true));
    CHECK_MSG(dis_res.status == hare::SymbolDeployStatus::kOk,
              dis_res.diagnostic);
    CHECK(hare::ReadSymbolSettings(rime.api,
                                   {env.user_dir, env.shared_dir, "child_sim"})
              .ownership == hare::SymbolOwnershipStatus::kAbsent);
    CHECK(hare::ReadSymbolSettings(
              rime.api, {env.user_dir, env.shared_dir, "grandchild_sim"})
              .ownership == hare::SymbolOwnershipStatus::kAbsent);

    // Rollback on fixture (failing enable) -> BOTH child_sim and grandchild_sim
    // stay cleanly kAbsent!
    hare::SymbolApplyRequest rb_en_req;
    rb_en_req.user_dir = env.user_dir;
    rb_en_req.shared_dir = env.shared_dir;
    rb_en_req.schema_id = "fixture";
    rb_en_req.enable = true;
    rb_en_req.expand_key = "F6";
    rb_en_req.expected_source_snapshot =
        dis_res.refreshed_snapshot.source_snapshot;
    rb_en_req.expected_pipeline_fingerprint =
        dis_res.refreshed_snapshot.pipeline_fingerprint;
    auto rb_hooks = MakeIsolatedDeployHooks(L"m6_rb_en", true);
    rb_hooks.faults.fail_deploy = true;
    const auto rb_res =
        hare::ExecuteSymbolDeployTransaction(rb_en_req, rime.api, rb_hooks);
    CHECK(rb_res.status == hare::SymbolDeployStatus::kDeployFailedRolledBack);
    CHECK(hare::ReadSymbolSettings(rime.api,
                                   {env.user_dir, env.shared_dir, "child_sim"})
              .ownership == hare::SymbolOwnershipStatus::kAbsent);
    CHECK(hare::ReadSymbolSettings(
              rime.api, {env.user_dir, env.shared_dir, "grandchild_sim"})
              .ownership == hare::SymbolOwnershipStatus::kAbsent);

    // Re-enable F6 cleanly and verify failing disable rolls BOTH child_sim and
    // grandchild_sim back to kInherited!
    rb_en_req.expected_source_snapshot =
        rb_res.refreshed_snapshot.source_snapshot;
    rb_en_req.expected_pipeline_fingerprint =
        rb_res.refreshed_snapshot.pipeline_fingerprint;
    const auto re_en = hare::ExecuteSymbolDeployTransaction(
        rb_en_req, rime.api, MakeIsolatedDeployHooks(L"m6_reen", true));
    CHECK_MSG(re_en.status == hare::SymbolDeployStatus::kOk, re_en.diagnostic);
    CHECK(hare::ReadSymbolSettings(
              rime.api, {env.user_dir, env.shared_dir, "grandchild_sim"})
              .ownership == hare::SymbolOwnershipStatus::kInherited);

    hare::SymbolApplyRequest rb_dis_req = dis_req;
    rb_dis_req.expected_source_snapshot =
        re_en.refreshed_snapshot.source_snapshot;
    rb_dis_req.expected_pipeline_fingerprint =
        re_en.refreshed_snapshot.pipeline_fingerprint;
    auto rb_dis_hooks = MakeIsolatedDeployHooks(L"m6_rb_dis", true);
    rb_dis_hooks.faults.fail_deploy = true;
    const auto rb_dis_res = hare::ExecuteSymbolDeployTransaction(
        rb_dis_req, rime.api, rb_dis_hooks);
    CHECK(rb_dis_res.status ==
          hare::SymbolDeployStatus::kDeployFailedRolledBack);
    CHECK(hare::ReadSymbolSettings(rime.api,
                                   {env.user_dir, env.shared_dir, "child_sim"})
              .ownership == hare::SymbolOwnershipStatus::kInherited);
    CHECK(hare::ReadSymbolSettings(
              rime.api, {env.user_dir, env.shared_dir, "grandchild_sim"})
              .ownership == hare::SymbolOwnershipStatus::kInherited);
  }

  // 2a. H4: Manual valid-enum edit ("F6" -> "F9") directly on disk inside the
  //     managed block is caught as kConflict by ReadSymbolSettings AND refused
  //     by ExecuteSymbolDeployTransaction on disable!
  {
    const std::string saved_disk = ReadTextFile(fixture_custom);
    std::string tampered_disk = saved_disk;
    const size_t kp = tampered_disk.find("\"F6\"");
    CHECK(kp != std::string::npos);
    tampered_disk.replace(kp, 4, "\"F9\"");
    CHECK(WriteTextFile(fixture_custom, tampered_disk));
    const auto tampered_snap = hare::ReadSymbolSettings(rime.api, loc);
    CHECK(tampered_snap.ok);
    CHECK(tampered_snap.ownership == hare::SymbolOwnershipStatus::kConflict);
    hare::SymbolApplyRequest dis_tampered;
    dis_tampered.user_dir = env.user_dir;
    dis_tampered.shared_dir = env.shared_dir;
    dis_tampered.schema_id = "fixture";
    dis_tampered.enable = false;
    dis_tampered.expected_source_snapshot = tampered_snap.source_snapshot;
    dis_tampered.expected_pipeline_fingerprint =
        tampered_snap.pipeline_fingerprint;
    const auto dis_tampered_res = hare::ExecuteSymbolDeployTransaction(
        dis_tampered, rime.api, MakeIsolatedDeployHooks(L"h4_tampered", true));
    CHECK(dis_tampered_res.status == hare::SymbolDeployStatus::kConflict);
    CHECK(ReadTextFile(fixture_custom) == tampered_disk);
    CHECK(WriteTextFile(fixture_custom, saved_disk));
  }

  // 2b. H3: When EndMaintenance() returns false, config stays deployed and
  //     verified, mutex was released BEFORE end_maintenance, and result reports
  //     kReloadFailed ("reload_failed") — NEVER falsely reporting ok!
  {
    const auto cur_h3 = hare::ReadSymbolSettings(rime.api, loc);
    hare::SymbolApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.schema_id = "fixture";
    req.enable = true;
    req.expand_key = "F8";
    req.expected_source_snapshot = cur_h3.source_snapshot;
    req.expected_pipeline_fingerprint = cur_h3.pipeline_fingerprint;

    std::vector<std::string> h3_events;
    auto hooks = MakeIsolatedDeployHooks(L"h3_reload_fail", true);
    hooks.maintenance.end_maintenance = []() { return false; };
    hooks.maintenance.order_observer = [&](const char* ev) {
      h3_events.emplace_back(ev);
    };
    const auto r = hare::ExecuteSymbolDeployTransaction(req, rime.api, hooks);
    CHECK(r.status == hare::SymbolDeployStatus::kReloadFailed);
    CHECK(std::string(hare::SymbolDeployStatusCode(r.status)) ==
          "reload_failed");
    CHECK(r.refreshed_snapshot.enabled &&
          r.refreshed_snapshot.expand_key == "F8");
    auto it_mut =
        std::find(h3_events.begin(), h3_events.end(), "mutex_released");
    auto it_end =
        std::find(h3_events.begin(), h3_events.end(), "maintenance_ended");
    CHECK(it_mut != h3_events.end() && it_end != h3_events.end() &&
          it_mut < it_end);

    // Switch back to F6 so subsequent tests start from known F6 state.
    req.expand_key = "F6";
    req.expected_source_snapshot = r.refreshed_snapshot.source_snapshot;
    req.expected_pipeline_fingerprint =
        r.refreshed_snapshot.pipeline_fingerprint;
    CHECK(hare::ExecuteSymbolDeployTransaction(
              req, rime.api, MakeIsolatedDeployHooks(L"h3_restore_f6", true))
              .status == hare::SymbolDeployStatus::kOk);
  }

  // 3. Busy mutex, unreachable server, staging failure, backup failure,
  //    deploy failure with verified rollback, external edit before replace,
  //    and external edit before rollback -> kRecoveryRequired!
  {
    const auto cur = hare::ReadSymbolSettings(rime.api, loc);
    hare::SymbolApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.schema_id = "fixture";
    req.enable = true;
    req.expand_key = "F9";
    req.expected_source_snapshot = cur.source_snapshot;
    req.expected_pipeline_fingerprint = cur.pipeline_fingerprint;

    // Busy mutex:
    const std::wstring busy_mutex_name =
        L"Local\\HareSymbolBusyTest_" + std::to_wstring(::GetCurrentProcessId());
    HANDLE held = ::CreateMutexW(nullptr, TRUE, busy_mutex_name.c_str());
    CHECK(held != nullptr);
    {
      auto hooks = MakeIsolatedDeployHooks(L"busy", true);
      hooks.maintenance.mutex_name = busy_mutex_name;
      CHECK(hare::ExecuteSymbolDeployTransaction(req, rime.api, hooks).status ==
            hare::SymbolDeployStatus::kBusy);
    }
    ::CloseHandle(held);

    // Unreachable running server -> kMaintenanceFailed:
    {
      auto hooks = MakeIsolatedDeployHooks(L"unreach", true);
      hooks.maintenance.start_maintenance = []() {
        return hare::MaintenanceAcquireStatus::kServerUnreachable;
      };
      CHECK(hare::ExecuteSymbolDeployTransaction(req, rime.api, hooks).status ==
            hare::SymbolDeployStatus::kMaintenanceFailed);
    }

    // Backup creation failure -> kBackupFailed:
    {
      auto hooks = MakeIsolatedDeployHooks(L"bakfail", true);
      hooks.faults.fail_backup_create = true;
      CHECK(hare::ExecuteSymbolDeployTransaction(req, rime.api, hooks).status ==
            hare::SymbolDeployStatus::kBackupFailed);
    }

    // Staging write failure:
    {
      auto hooks = MakeIsolatedDeployHooks(L"stagefail", true);
      hooks.faults.fail_staging_write = true;
      CHECK(hare::ExecuteSymbolDeployTransaction(req, rime.api, hooks).status ==
            hare::SymbolDeployStatus::kDeployFailedRolledBack);
    }

    // Deploy failure -> automatic rollback & original F6 restored!
    {
      auto hooks = MakeIsolatedDeployHooks(L"depfail", true);
      hooks.faults.fail_deploy = true;
      const auto r = hare::ExecuteSymbolDeployTransaction(req, rime.api, hooks);
      CHECK(r.status == hare::SymbolDeployStatus::kDeployFailedRolledBack);
      CHECK(r.refreshed_snapshot.enabled &&
            r.refreshed_snapshot.expand_key == "F6");
    }

    // H1: External edit during publish mtime wait window -> kConflict without
    // overwriting external edit!
    const fs::path custom_path = env.user_dir / L"fixture.custom.yaml";
    const std::string saved_before_race = ReadTextFile(custom_path);
    {
      auto hooks = MakeIsolatedDeployHooks(L"race_mtime_pub", true);
      hooks.faults.during_publish_mtime_wait = [&]() {
        WriteTextFile(custom_path,
                      saved_before_race + "# external edit during mtime wait\n");
      };
      const auto r = hare::ExecuteSymbolDeployTransaction(req, rime.api, hooks);
      CHECK(r.status == hare::SymbolDeployStatus::kConflict);
      CHECK(ReadTextFile(custom_path).find("# external edit during mtime wait") !=
            std::string::npos);
    }
    CHECK(WriteTextFile(custom_path, saved_before_race));

    // External edit right before replace -> kConflict without overwriting!
    {
      auto hooks = MakeIsolatedDeployHooks(L"race1", true);
      hooks.faults.before_custom_yaml_replace = [&]() {
        WriteTextFile(custom_path, saved_before_race + "# external edit\n");
      };
      const auto r = hare::ExecuteSymbolDeployTransaction(req, rime.api, hooks);
      CHECK(r.status == hare::SymbolDeployStatus::kConflict);
      CHECK(ReadTextFile(custom_path).find("# external edit") !=
            std::string::npos);
    }
    // Restore file for next test.
    CHECK(WriteTextFile(custom_path, saved_before_race));

    // H1: External edit during rollback mtime wait -> kRecoveryRequired,
    // intervening edit preserved, backup intact!
    {
      const auto cur2 = hare::ReadSymbolSettings(rime.api, loc);
      req.expected_source_snapshot = cur2.source_snapshot;
      req.expected_pipeline_fingerprint = cur2.pipeline_fingerprint;
      auto hooks = MakeIsolatedDeployHooks(L"race_rb", true);
      hooks.faults.fail_deploy = true;
      hooks.faults.during_rollback_mtime_wait = [&]() {
        WriteTextFile(custom_path, "# user intervening edit during deploy\n");
      };
      const auto r = hare::ExecuteSymbolDeployTransaction(req, rime.api, hooks);
      CHECK(r.status == hare::SymbolDeployStatus::kRecoveryRequired);
      CHECK(!r.backup_path.empty() && fs::exists(r.backup_path));
      CHECK(ReadTextFile(custom_path) == "# user intervening edit during deploy\n");
    }
    CHECK(WriteTextFile(custom_path, saved_before_race));

    // H1: Concurrent creator racing in AFTER locked rename-out during publish
    // -> non-replace publish sees ERROR_ALREADY_EXISTS, returns
    // kRecoveryRequired, preserves BOTH racing target AND original backup/swap!
    {
      const auto cur3 = hare::ReadSymbolSettings(rime.api, loc);
      req.expected_source_snapshot = cur3.source_snapshot;
      req.expected_pipeline_fingerprint = cur3.pipeline_fingerprint;
      auto hooks = MakeIsolatedDeployHooks(L"race_post_rename_pub", true);
      hooks.faults.after_publish_rename_out = [&]() {
        WriteTextFile(custom_path, "# concurrent writer after publish rename-out\n");
      };
      const auto r = hare::ExecuteSymbolDeployTransaction(req, rime.api, hooks);
      CHECK(r.status == hare::SymbolDeployStatus::kRecoveryRequired);
      CHECK(ReadTextFile(custom_path) ==
            "# concurrent writer after publish rename-out\n");
      CHECK(!r.backup_path.empty() && fs::exists(r.backup_path));
      CHECK(ReadTextFile(r.backup_path) == saved_before_race);
    }
    CHECK(WriteTextFile(custom_path, saved_before_race));

    // H1: Concurrent creator racing in AFTER locked rename-out during rollback
    // -> non-replace restore sees ERROR_ALREADY_EXISTS, returns
    // kRecoveryRequired, preserves BOTH racing target AND backup!
    {
      const auto cur4 = hare::ReadSymbolSettings(rime.api, loc);
      req.expected_source_snapshot = cur4.source_snapshot;
      req.expected_pipeline_fingerprint = cur4.pipeline_fingerprint;
      auto hooks = MakeIsolatedDeployHooks(L"race_post_rename_rb", true);
      hooks.faults.fail_deploy = true;
      hooks.faults.after_rollback_rename_out = [&]() {
        WriteTextFile(custom_path,
                      "# concurrent writer after rollback rename-out\n");
      };
      const auto r = hare::ExecuteSymbolDeployTransaction(req, rime.api, hooks);
      CHECK(r.status == hare::SymbolDeployStatus::kRecoveryRequired);
      CHECK(ReadTextFile(custom_path) ==
            "# concurrent writer after rollback rename-out\n");
      CHECK(!r.backup_path.empty() && fs::exists(r.backup_path));
      CHECK(ReadTextFile(r.backup_path) == saved_before_race);
    }
    CHECK(WriteTextFile(custom_path, saved_before_race));
  }

  // --- C. SymbolPanelController Bridge & Security Validation Tests ---
  {
    std::vector<std::wstring> posted;
    bool dir_drifted = false;
    bool host_busy = false;

    hare::SymbolPanelHostCallbacks cb;
    cb.resolve_target_dir = [&]() {
      hare::UserDirectoryResolution r;
      r.path = env.user_dir;
      r.error = hare::UserDirectoryError::kNone;
      return r;
    };
    cb.resolve_live_target_dir = [&]() {
      hare::UserDirectoryResolution r;
      r.path = dir_drifted ? (env.root / L"other_user_dir") : env.user_dir;
      r.error = hare::UserDirectoryError::kNone;
      return r;
    };
    cb.shared_dir = env.shared_dir;
    cb.post_message = [&](const std::wstring& msg) { posted.push_back(msg); };
    cb.is_host_busy = [&]() { return host_busy; };
    cb.set_host_busy = [&](bool on, const wchar_t*) { host_busy = on; };
    cb.list_schemas = [&]() { return hare::ListSymbolSchemas(rime.api); };
    cb.read_symbols = [&](const std::string& id) {
      return hare::ReadSymbolSettings(rime.api,
                                      {env.user_dir, env.shared_dir, id});
    };
    cb.apply_symbols = [&](const hare::SymbolApplyRequest& r) {
      return hare::ExecuteSymbolDeployTransaction(
          r, rime.api, MakeIsolatedDeployHooks(L"panel", true));
    };
    cb.synchronous_workers_for_test = true;

    hare::SymbolPanelController ctrl(std::move(cb));

    // Reject path injection, unknown fields, bad keys!
    std::string err;
    CHECK(!hare::ValidateSymbolVerbFields(
        L"symbols.read", {{L"request", L"1"}, {L"schema", L"../evil"}}, &err));
    CHECK(!hare::ValidateSymbolVerbFields(
        L"symbols.read", {{L"request", L"1"}, {L"schema", L"CON"}}, &err));
    CHECK(!hare::ValidateSymbolVerbFields(
        L"symbols.read", {{L"request", L"1"}, {L"schema", L"a:b"}}, &err));
    CHECK(!hare::ValidateSymbolVerbFields(
        L"symbols.list", {{L"request", L"1"}, {L"path", L"C:\\evil"}}, &err));
    CHECK(!hare::ValidateSymbolVerbFields(
        L"symbols.apply",
        {{L"request", L"1"},
         {L"schema", L"fixture"},
         {L"revision", L"rev_0123456789abcdef0123456789abcdef"},
         {L"enabled", L"1"},
         {L"expandKey", L"F4"}},
        &err));

    // Happy path: list -> read -> apply!
    CHECK(ctrl.HandleMessage(L"symbols.list\x1f" L"request=1\x1f" L"page=1"));
    CHECK(!posted.empty() && posted.back().find(L"symbols.list") == 0);
    CHECK(posted.back().find(L"fixture") != std::wstring::npos);

    CHECK(ctrl.HandleMessage(
        L"symbols.read\x1f" L"request=2\x1f" L"schema=fixture"));
    CHECK(posted.back().find(L"symbols.state") == 0);
    const std::string rev1 = ctrl.LatestRevisionForSchema("fixture");
    CHECK(!rev1.empty());

    // Stale / bogus revision rejected with conflict!
    CHECK(ctrl.HandleMessage(
        L"symbols.apply\x1f" L"request=3\x1f" L"schema=fixture\x1f"
        L"revision=rev_deadbeefdeadbeefdeadbeefdeadbeef\x1f"
        L"enabled=1\x1f" L"expandKey=F8"));
    CHECK(posted.back().find(L"code=conflict") != std::wstring::npos);

    // Valid apply (F6 -> F8) succeeds and rotates revision!
    const std::wstring rev1_w(rev1.begin(), rev1.end());
    CHECK(ctrl.HandleMessage(L"symbols.apply\x1f" L"request=4\x1f"
                             L"schema=fixture\x1f" L"revision=" +
                             rev1_w + L"\x1f" L"enabled=1\x1f" L"expandKey=F8"));
    CHECK(posted.back().find(L"ok=1") != std::wstring::npos);
    const std::string rev2 = ctrl.LatestRevisionForSchema("fixture");
    CHECK(!rev2.empty() && rev2 != rev1);

    // Reusing old rev1 now fails as stale!
    CHECK(ctrl.HandleMessage(L"symbols.apply\x1f" L"request=5\x1f"
                             L"schema=fixture\x1f" L"revision=" +
                             rev1_w + L"\x1f" L"enabled=0\x1f" L"expandKey=F8"));
    CHECK(posted.back().find(L"code=conflict") != std::wstring::npos);

    // Mid-session user-dir drift rejected!
    dir_drifted = true;
    const std::wstring rev2_w(rev2.begin(), rev2.end());
    CHECK(ctrl.HandleMessage(L"symbols.apply\x1f" L"request=6\x1f"
                             L"schema=fixture\x1f" L"revision=" +
                             rev2_w + L"\x1f" L"enabled=0\x1f" L"expandKey=F8"));
    CHECK(posted.back().find(L"code=conflict") != std::wstring::npos);
    dir_drifted = false;

    // Busy lock rejected!
    host_busy = true;
    CHECK(ctrl.HandleMessage(L"symbols.apply\x1f" L"request=7\x1f"
                             L"schema=fixture\x1f" L"revision=" +
                             rev2_w + L"\x1f" L"enabled=0\x1f" L"expandKey=F8"));
    CHECK(posted.back().find(L"code=busy") != std::wstring::npos);
    host_busy = false;

    // M8: BCryptGenRandom failure refuses revision issuance and blocks commits!
    {
      std::vector<std::wstring> rng_posted;
      hare::SymbolPanelHostCallbacks rng_cb;
      rng_cb.resolve_target_dir = [&]() {
        hare::UserDirectoryResolution r;
        r.path = env.user_dir;
        r.error = hare::UserDirectoryError::kNone;
        return r;
      };
      rng_cb.shared_dir = env.shared_dir;
      rng_cb.post_message = [&](const std::wstring& msg) {
        rng_posted.push_back(msg);
      };
      rng_cb.list_schemas = [&]() { return hare::ListSymbolSchemas(rime.api); };
      rng_cb.read_symbols = [&](const std::string& id) {
        return hare::ReadSymbolSettings(rime.api,
                                        {env.user_dir, env.shared_dir, id});
      };
      rng_cb.synchronous_workers_for_test = true;
      rng_cb.fail_rng_for_test = true;

      hare::SymbolPanelController rng_ctrl(std::move(rng_cb));
      CHECK(rng_ctrl.HandleMessage(
          L"symbols.list\x1f" L"request=1\x1f" L"page=1"));
      CHECK(rng_ctrl.HandleMessage(
          L"symbols.read\x1f" L"request=2\x1f" L"schema=fixture"));
      CHECK(!rng_posted.empty() &&
            rng_posted.back().find(L"code=read_failed") != std::wstring::npos);
      CHECK(rng_ctrl.LatestRevisionForSchema("fixture").empty());
    }
  }

  // --- D. AssembleFullSettingsPageHtml 10-arg, 1.5 MiB ceiling & negative tests (C3) ---
  {
    const std::string shell_html =
        "<html><head><style>/* __SKIN_PANEL_CSS__ */\n"
        "/* __IMPORT_PANEL_CSS__ */\n"
        "/* __PLUGINS_PANEL_CSS__ */</style></head><body>"
        "<div id='tab-plugins'></div>"
        "<!-- __SKIN_PANEL_HTML__ -->"
        "<!-- __IMPORT_PANEL_HTML__ -->"
        "<!-- __PLUGINS_PANEL_HTML__ -->"
        "<script>/* __SKIN_PANEL_JS__ */\n"
        "/* __IMPORT_PANEL_JS__ */\n"
        "/* __PLUGINS_PANEL_JS__ */</script></body></html>";
    const std::string skin_css = "/*skin*/";
    const std::string skin_html = "<div id='skin-root'></div>";
    const std::string skin_js = "void 0;";
    const std::string imp_css = "/*imp*/";
    const std::string imp_html = "<div id='import-root'></div>";
    const std::string imp_js = "void 0;";
    const std::string plg_css = "/*plg*/";
    const std::string plg_html = "<div id='plugins-symbols-card'></div>";
    const std::string plg_js = "void 0;";

    std::string assembled;
    const bool ok = hare::AssembleFullSettingsPageHtml(
        shell_html, skin_css, skin_html, skin_js, imp_css, imp_html, imp_js,
        plg_css, plg_html, plg_js, &assembled);
    CHECK(ok);
    CHECK(assembled.size() < hare::kMaxAssembledSettingsPageBytes);
    CHECK(assembled.find("tab-plugins") != std::string::npos);
    CHECK(assembled.find("plugins-symbols-card") != std::string::npos);
    CHECK(assembled.find("__PLUGINS_PANEL_JS__") == std::string::npos);
    std::cout << "[INFO] Assembled settings HTML size: " << assembled.size()
              << " bytes (limit " << hare::kMaxAssembledSettingsPageBytes
              << ")\n";

    // C3 Negative 1: Oversized (> 1.5 MiB) rejected!
    std::string huge_js(hare::kMaxAssembledSettingsPageBytes + 16u, ' ');
    std::string rejected;
    CHECK(!hare::AssembleFullSettingsPageHtml(
        shell_html, skin_css, skin_html, skin_js, imp_css, imp_html, imp_js,
        plg_css, plg_html, huge_js, &rejected));

    // C3 Negative 2: Missing marker rejected!
    std::string missing_marker = shell_html;
    const size_t mp = missing_marker.find("/* __PLUGINS_PANEL_JS__ */");
    CHECK(mp != std::string::npos);
    missing_marker.erase(mp, std::strlen("/* __PLUGINS_PANEL_JS__ */"));
    CHECK(!hare::AssembleFullSettingsPageHtml(
        missing_marker, skin_css, skin_html, skin_js, imp_css, imp_html, imp_js,
        plg_css, plg_html, plg_js, &rejected));

    // C3 Negative 3: Duplicate marker rejected!
    std::string dup_marker = shell_html;
    const size_t dp = dup_marker.find("/* __PLUGINS_PANEL_CSS__ */");
    CHECK(dp != std::string::npos);
    dup_marker.insert(dp, "/* __PLUGINS_PANEL_CSS__ */\n");
    CHECK(!hare::AssembleFullSettingsPageHtml(
        dup_marker, skin_css, skin_html, skin_js, imp_css, imp_html, imp_js,
        plg_css, plg_html, plg_js, &rejected));
  }

  rime.api->finalize();
  std::cout << "[PASS] patcher_and_bridge\n";
  return true;
}

// ============================================================================
// Subcase 7: C2 — Real bundled `luna_pinyin` + Real Ziranma Shuangpin Schema
// ============================================================================
bool RunRealSchemasCase(const fs::path& repo_root, const std::string& run_id) {
  std::cout << "[CASE] real_schemas (" << ArchName() << ")\n";
  LoadedRime rime;
  if (!LoadShippedRimeDll(repo_root, &rime))
    return false;

  IsolatedEnv env;
  if (!env.Init(repo_root, run_id, "real_schemas"))
    return false;

  // Copy real bundled luna_pinyin assets from output\data\ into isolated shared_dir.
  const fs::path bundled = repo_root / L"output" / L"data";
  const std::vector<std::wstring> files = {
      L"default.yaml",            L"luna_pinyin.schema.yaml",
      L"luna_pinyin.dict.yaml",   L"pinyin.yaml",
      L"key_bindings.yaml",       L"punctuation.yaml",
      L"symbols.yaml",            L"stroke.schema.yaml",
      L"stroke.dict.yaml",        L"essay.txt",
  };
  std::error_code ec;
  for (const auto& f : files) {
    CHECK_MSG(fs::exists(bundled / f),
              "missing bundled asset: " + WideToUtf8(f));
    fs::copy_file(bundled / f, env.shared_dir / f,
                  fs::copy_options::overwrite_existing, ec);
    CHECK(!ec);
  }
  if (fs::exists(bundled / L"opencc")) {
    fs::copy(bundled / L"opencc", env.shared_dir / L"opencc",
             fs::copy_options::recursive | fs::copy_options::overwrite_existing,
             ec);
    CHECK(!ec);
  }

  // Real Ziranma Double-Pinyin (Shuangpin) schema backed by real luna_pinyin
  // dictionary and real script_translator!
  const std::string shuangpin_schema =
      "schema:\n"
      "  schema_id: double_pinyin_zrm_test\n"
      "  name: 自然码双拼测试\n"
      "  version: \"1.0\"\n"
      "switches:\n"
      "  - name: ascii_mode\n"
      "    reset: 0\n"
      "engine:\n"
      "  processors:\n"
      "    - ascii_composer\n"
      "    - key_binder\n"
      "    - speller\n"
      "    - selector\n"
      "    - navigator\n"
      "    - express_editor\n"
      "  segmentors:\n"
      "    - ascii_segmentor\n"
      "    - abc_segmentor\n"
      "    - fallback_segmentor\n"
      "  translators:\n"
      "    - script_translator\n"
      "  filters:\n"
      "    - uniquifier\n"
      "speller:\n"
      "  alphabet: zyxwvutsrqponmlkjihgfedcba\n"
      "  delimiter: \" '\"\n"
      "  algebra:\n"
      "    - erase/^xx$/\n"
      "    - derive/^([jqxy])u$/$1v/\n"
      "    - derive/^([aoe])([ioun])$/$1$1$2/\n"
      "    - xform/^([aoe])(ng)?$/$1$1$2/\n"
      "    - xform/iu$/Q/\n"
      "    - xform/[iu]a$/W/\n"
      "    - xform/[uv]an$/R/\n"
      "    - xform/[uv]e$/T/\n"
      "    - xform/ing$|uai$/Y/\n"
      "    - xform/^sh/U/\n"
      "    - xform/^ch/I/\n"
      "    - xform/^zh/V/\n"
      "    - xform/uo$/O/\n"
      "    - xform/[uv]n$/P/\n"
      "    - xform/i?ong$/S/\n"
      "    - xform/[iu]ang$/D/\n"
      "    - xform/(.)en$/$1F/\n"
      "    - xform/(.)eng$/$1G/\n"
      "    - xform/(.)ang$/$1H/\n"
      "    - xform/ian$/M/\n"
      "    - xform/(.)an$/$1J/\n"
      "    - xform/iao$/C/\n"
      "    - xform/(.)ao$/$1K/\n"
      "    - xform/(.)ai$/$1L/\n"
      "    - xform/(.)ei$/$1Z/\n"
      "    - xform/ie$/X/\n"
      "    - xform/ui$/V/\n"
      "    - xform/(.)ou$/$1B/\n"
      "    - xform/in$/N/\n"
      "    - xlit/QWRTYUIOPSDFGHJKLZXCVBNM/qwrtyuiopsdfghjklzxcvbnm/\n"
      "translator:\n"
      "  dictionary: luna_pinyin\n"
      "key_binder:\n"
      "  import_preset: default\n"
      "menu:\n"
      "  page_size: 5\n";
  CHECK(WriteTextFile(env.shared_dir / L"double_pinyin_zrm_test.schema.yaml",
                      shuangpin_schema));
  CHECK(WriteTextFile(
      env.user_dir / L"default.custom.yaml",
      "patch:\n"
      "  schema_list:\n"
      "    - schema: luna_pinyin\n"
      "    - schema: double_pinyin_zrm_test\n"
      "  menu/page_size: 5\n"));

  RimeTraits traits = env.MakeTraits();
  rime.api->setup(&traits);
  rime.api->deployer_initialize(&traits);
  CHECK(rime.api->prebuild() != False);
  CHECK(rime.api->deploy() != False);

  // Capture disabled baselines for BOTH real luna_pinyin and real
  // double_pinyin_zrm_test first!
  rime.api->finalize();
  rime.api->initialize(&traits);
  RimeSessionId sid = rime.api->create_session();
  CHECK(sid != 0);
  CHECK(rime.api->select_schema(sid, "luna_pinyin") != False);
  TypeAscii(rime.api, sid, "yi");
  const PageSnapshot base_yi = GetPageSnapshot(rime.api, sid);
  CHECK(!base_yi.texts.empty());
  const std::string base_yi_rank1 = base_yi.texts[0];
  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "you");
  const PageSnapshot base_you = GetPageSnapshot(rime.api, sid);
  CHECK(!base_you.texts.empty());
  const std::string base_you_rank1 = base_you.texts[0];

  CHECK(rime.api->select_schema(sid, "double_pinyin_zrm_test") != False);
  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "uh");
  const PageSnapshot base_sp_uh = GetPageSnapshot(rime.api, sid);
  CHECK(!base_sp_uh.texts.empty());
  const std::string base_sp_uh_rank1 = base_sp_uh.texts[0];
  CHECK(std::find(base_sp_uh.texts.begin(), base_sp_uh.texts.end(), "↑") ==
        base_sp_uh.texts.end());
  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "fh");
  const PageSnapshot base_sp_fh = GetPageSnapshot(rime.api, sid);
  CHECK(!base_sp_fh.texts.empty());
  const std::string base_sp_fh_rank1 = base_sp_fh.texts[0];
  CHECK(std::find(base_sp_fh.texts.begin(), base_sp_fh.texts.end(), "□") ==
        base_sp_fh.texts.end());
  rime.api->destroy_session(sid);
  rime.api->finalize();

  // Enable hare.symbols on BOTH real luna_pinyin and real double_pinyin_zrm_test
  // using production ExecuteSymbolDeployTransaction!
  rime.api->deployer_initialize(&traits);
  for (const char* schema_id : {"luna_pinyin", "double_pinyin_zrm_test"}) {
    const auto s = hare::ReadSymbolSettings(
        rime.api, {env.user_dir, env.shared_dir, schema_id});
    CHECK_MSG(s.ok && s.ownership == hare::SymbolOwnershipStatus::kAbsent,
              std::string(schema_id) + ": " + s.diagnostic);
    hare::SymbolApplyRequest req;
    req.user_dir = env.user_dir;
    req.shared_dir = env.shared_dir;
    req.schema_id = schema_id;
    req.enable = true;
    req.expand_key = "F8";
    req.expected_source_snapshot = s.source_snapshot;
    req.expected_pipeline_fingerprint = s.pipeline_fingerprint;
    const auto r = hare::ExecuteSymbolDeployTransaction(
        req, rime.api, MakeIsolatedDeployHooks(L"real_schema", true));
    CHECK_MSG(r.status == hare::SymbolDeployStatus::kOk,
              std::string(schema_id) + ": " + r.diagnostic);
  }
  rime.api->finalize();

  // Verify enabled behavior on BOTH real schemas!
  rime.api->initialize(&traits);
  sid = rime.api->create_session();
  CHECK(sid != 0);

  // 1. Real bundled luna_pinyin: rank 1 preserved, ① / → at slot 5, F8 expands!
  CHECK(rime.api->select_schema(sid, "luna_pinyin") != False);
  TypeAscii(rime.api, sid, "yi");
  {
    const PageSnapshot p = GetPageSnapshot(rime.api, sid);
    CHECK(p.texts.size() == 5);
    CHECK_MSG(p.texts[0] == base_yi_rank1, "luna_pinyin rank #1 displaced!");
    CHECK_MSG(p.texts[4] == "①", "luna_pinyin yi page 1 end: " + JoinVec(p.texts));
  }
  CHECK(rime.api->process_key(sid, kKeyF8, 0) != False);
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"①", "Ⅰ", "⑴", "⒈", "ⅰ", "❶", "㈠", "㊀"}));
  CHECK(rime.api->process_key(sid, kKeyEscape, 0) != False);
  CHECK(GetPageSnapshot(rime.api, sid).texts[0] == base_yi_rank1);

  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "you");
  {
    const PageSnapshot p = GetPageSnapshot(rime.api, sid);
    CHECK(p.texts.size() == 5);
    CHECK(p.texts[0] == base_you_rank1);
    CHECK_MSG(p.texts[4] == "→", "luna_pinyin you page 1 end: " + JoinVec(p.texts));
  }
  CHECK(rime.api->process_key(sid, kKeyF8, 0) != False);
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"→", "➔", "➜", "➡", "⇨", "☞", "⇒", "↦", "⟶"}));

  // 2. Real Ziranma Shuangpin: raw `uh` (= shang -> 上) preserves disabled
  //    rank #1 and resolves ↑ via candidate-text matching, and raw `fh`
  //    (= fang -> 方) preserves disabled rank #1 and resolves □!
  CHECK(rime.api->select_schema(sid, "double_pinyin_zrm_test") != False);
  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "uh");
  {
    const PageSnapshot p = GetPageSnapshot(rime.api, sid);
    CHECK(p.texts.size() == 5);
    CHECK_MSG(p.texts[0] == base_sp_uh_rank1,
              "real Shuangpin `uh` rank #1 displaced!");
    CHECK_MSG(p.texts[4] == "↑",
              "real Shuangpin `uh` (shang) mismatch: " + JoinVec(p.texts));
  }
  CHECK(rime.api->process_key(sid, kKeyF8, 0) != False);
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"↑", "⬆", "⇧", "⇑", "☝", "↟"}));

  rime.api->clear_composition(sid);
  TypeAscii(rime.api, sid, "fh");
  {
    const PageSnapshot p = GetPageSnapshot(rime.api, sid);
    CHECK(p.texts.size() == 5);
    CHECK_MSG(p.texts[0] == base_sp_fh_rank1,
              "real Shuangpin `fh` rank #1 displaced!");
    CHECK_MSG(p.texts[4] == "□",
              "real Shuangpin `fh` (fang) mismatch: " + JoinVec(p.texts));
  }
  CHECK(rime.api->process_key(sid, kKeyF8, 0) != False);
  CHECK((GetAllCandidates(rime.api, sid) ==
         std::vector<std::string>{"□", "■", "▢", "▣", "◻", "◼"}));

  rime.api->destroy_session(sid);
  rime.api->finalize();
  std::cout << "[PASS] real_schemas\n";
  return true;
}

bool RunChildSubcase(const std::wstring& exe_path,
                     const std::wstring& run_id,
                     const std::wstring& subcase) {
  std::wstring cmd =
      L"\"" + exe_path + L"\" --run-id " + run_id + L" --subcase " + subcase;
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  std::vector<wchar_t> cmd_buf(cmd.begin(), cmd.end());
  cmd_buf.push_back(L'\0');
  if (!::CreateProcessW(exe_path.c_str(), cmd_buf.data(), nullptr, nullptr,
                        TRUE, 0, nullptr, nullptr, &si, &pi)) {
    std::cerr << "[FAIL] CreateProcessW failed for subcase\n";
    return false;
  }
  constexpr DWORD kChildTimeoutMs = 300000u;
  const DWORD wait = ::WaitForSingleObject(pi.hProcess, kChildTimeoutMs);
  if (wait == WAIT_TIMEOUT) {
    ::TerminateProcess(pi.hProcess, 1);
    ::WaitForSingleObject(pi.hProcess, 5000u);
    std::cerr << "[FAIL] Subcase timed out after " << kChildTimeoutMs
              << " ms: " << WideToUtf8(subcase) << "\n";
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    return false;
  }
  if (wait != WAIT_OBJECT_0) {
    ::TerminateProcess(pi.hProcess, 1);
    std::cerr << "[FAIL] WaitForSingleObject failed (status=" << wait
              << ", err=" << ::GetLastError()
              << ") for subcase: " << WideToUtf8(subcase) << "\n";
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    return false;
  }
  DWORD exit_code = 1;
  ::GetExitCodeProcess(pi.hProcess, &exit_code);
  ::CloseHandle(pi.hThread);
  ::CloseHandle(pi.hProcess);
  return exit_code == 0;
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
  const fs::path repo_root = GetRepoRoot();
  std::wstring run_id = L"run_" + std::to_wstring(::GetTickCount64()) + L"_" +
                        std::to_wstring(::GetCurrentProcessId());
  std::wstring subcase;

  for (int i = 1; i + 1 < argc; ++i) {
    if (wcscmp(argv[i], L"--run-id") == 0) {
      run_id = argv[++i];
    } else if (wcscmp(argv[i], L"--subcase") == 0) {
      subcase = argv[++i];
    }
  }

  const std::string run_id_ascii = WideToUtf8(run_id);

  if (!subcase.empty()) {
    bool ok = false;
    if (subcase == L"main_engine") {
      ok = RunMainEngineCase(repo_root, run_id_ascii);
    } else if (subcase == L"wanxiang_pipeline") {
      ok = RunWanxiangPipelineCase(repo_root, run_id_ascii);
    } else if (subcase == L"user_override") {
      ok = RunUserOverrideCase(repo_root, run_id_ascii);
    } else if (subcase == L"invalid_data") {
      ok = RunInvalidDataCase(repo_root, run_id_ascii);
    } else if (subcase == L"learning_test") {
      ok = RunLearningCase(repo_root, run_id_ascii);
    } else if (subcase == L"patcher_and_bridge") {
      ok = RunPatcherAndBridgeCase(repo_root, run_id_ascii);
    } else if (subcase == L"real_schemas") {
      ok = RunRealSchemasCase(repo_root, run_id_ascii);
    } else {
      std::cerr << "Unknown subcase\n";
      return 2;
    }
    return (ok && g_failures == 0) ? 0 : 1;
  }

  // Orchestrator mode: run each isolated real-librime fixture in its own fresh
  // process so librime module caches and RimeTraits never bleed across cases.
  const std::wstring exe = GetExePath().wstring();
  const std::vector<std::wstring> cases = {
      L"main_engine",
      L"wanxiang_pipeline",
      L"user_override",
      L"invalid_data",
      L"learning_test",
      L"patcher_and_bridge",
      L"real_schemas",
  };
  for (const auto& c : cases) {
    if (!RunChildSubcase(exe, run_id, c)) {
      std::cerr << "[FAIL] Subcase failed: " << WideToUtf8(c) << "\n";
      return 1;
    }
  }

  std::cout << "ALL TestSymbolCandidates (" << ArchName() << ") PASSED.\n";
  return 0;
}
