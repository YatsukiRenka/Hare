// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SwitcherSettings.h"

#include "ConfigurationPanel.h"
#include "SymbolSettings.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <sstream>
#include <utility>

namespace hare {

namespace {

struct RimeConfigGuard {
  RimeApi* rime = nullptr;
  RimeConfig cfg = {nullptr};
  bool open = false;
  ~RimeConfigGuard() {
    if (open && rime && rime->config_close) {
      rime->config_close(&cfg);
    }
  }
};

struct SwitcherSettingsGuard {
  RimeLeversApi* levers = nullptr;
  RimeSwitcherSettings* settings = nullptr;
  ~SwitcherSettingsGuard() {
    if (settings && levers && RIME_PROVIDED(levers, custom_settings_destroy)) {
      levers->custom_settings_destroy(
          reinterpret_cast<RimeCustomSettings*>(settings));
    }
  }
};

struct LeversSchemaListGuard {
  RimeLeversApi* levers = nullptr;
  RimeSchemaList list = {0, nullptr};
  bool active = false;
  ~LeversSchemaListGuard() {
    if (active && levers && RIME_PROVIDED(levers, schema_list_destroy)) {
      levers->schema_list_destroy(&list);
    }
  }
};

uint64_t Fnv1a64(uint64_t seed, std::string_view s) {
  uint64_t h = seed;
  for (unsigned char c : s) {
    h ^= static_cast<uint64_t>(c);
    h *= 1099511628211ULL;
  }
  return h;
}

std::string SafeStr(const char* s) {
  return s ? std::string(s) : std::string();
}

std::string TrimAscii(std::string_view s) {
  size_t b = 0;
  while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) {
    ++b;
  }
  size_t e = s.size();
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) {
    --e;
  }
  return std::string(s.substr(b, e - b));
}

std::optional<int> ParsePositiveIntScalar(const weasel::SkinYamlNode& node) {
  if (node.kind != weasel::SkinYamlNode::Kind::kScalar)
    return std::nullopt;
  const std::string trimmed = TrimAscii(node.scalar);
  if (trimmed.empty() || trimmed.size() > 9u)
    return std::nullopt;
  int val = 0;
  for (unsigned char c : trimmed) {
    if (c < '0' || c > '9')
      return std::nullopt;
    val = val * 10 + static_cast<int>(c - '0');
  }
  return val > 0 ? std::optional<int>(val) : std::nullopt;
}

weasel::SkinYamlLimits MakeRelaxedSchemaYamlLimits() {
  weasel::SkinYamlLimits parse_lim;
  parse_lim.max_bytes = 1024u * 1024u;
  parse_lim.max_depth = 32;
  parse_lim.max_scalars = 16384;
  parse_lim.reject_duplicate_keys = false;
  parse_lim.reject_aliases = false;
  parse_lim.reject_tags = false;
  parse_lim.reject_merge_keys = false;
  parse_lim.require_single_document = false;
  return parse_lim;
}

std::optional<int> ReadSourceSchemaPageSize(
    const std::filesystem::path& user_dir,
    const std::filesystem::path& shared_dir,
    const std::string& schema_id) {
  std::filesystem::path src_path;
  if (!LocateVerifiedSourceSchemaFile(user_dir, shared_dir, schema_id,
                                      &src_path)) {
    return std::nullopt;
  }
  std::string src_bytes;
  if (ReadTargetFileSnapshot(src_path, &src_bytes, nullptr, 1024u * 1024u)
          .state != weasel::FileHashState::kPresent ||
      src_bytes.empty()) {
    return std::nullopt;
  }
  weasel::SkinYamlNode src_root;
  weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
  if (!weasel::ParseSkinYamlDocument(src_bytes, MakeRelaxedSchemaYamlLimits(),
                                     &src_root, &yerr, nullptr) ||
      src_root.kind != weasel::SkinYamlNode::Kind::kMapping) {
    return std::nullopt;
  }
  if (const auto* menu = src_root.Find("menu")) {
    if (menu->kind == weasel::SkinYamlNode::Kind::kMapping) {
      if (const auto* ps = menu->Find("page_size")) {
        if (auto parsed = ParsePositiveIntScalar(*ps))
          return parsed;
      }
    }
  }
  if (const auto* flat_ps = src_root.Find("menu/page_size")) {
    if (auto parsed = ParsePositiveIntScalar(*flat_ps))
      return parsed;
  }
  return std::nullopt;
}

bool VerifySchemaPageSizeState(RimeApi* rime,
                               const std::string& schema_id,
                               std::optional<int> expected_page_size,
                               bool expect_explicit_int,
                               std::string* out_error) {
  if (!rime || !RIME_PROVIDED(rime, schema_open) ||
      !RIME_PROVIDED(rime, config_close)) {
    if (out_error)
      *out_error = "Rime schema_open unavailable";
    return false;
  }
  RimeConfigGuard sc_cfg{rime};
  if (!rime->schema_open(schema_id.c_str(), &sc_cfg.cfg)) {
    if (out_error)
      *out_error = "Failed to open deployed schema: " + schema_id;
    return false;
  }
  sc_cfg.open = true;
  int actual_ps = 0;
  const bool has_ps = RIME_PROVIDED(rime, config_get_int) &&
                      rime->config_get_int(&sc_cfg.cfg, "menu/page_size",
                                           &actual_ps);
  if (!expected_page_size.has_value()) {
    if (has_ps && actual_ps > 0) {
      if (out_error) {
        *out_error = "Expected schema menu/page_size to be absent after "
                     "rollback in " +
                     schema_id;
      }
      return false;
    }
    return true;
  }
  if (!has_ps) {
    if (!expect_explicit_int)
      return true;
    if (out_error) {
      *out_error = "Expected explicit menu/page_size=" +
                   std::to_string(*expected_page_size) + " missing in " +
                   schema_id;
    }
    return false;
  }
  if (actual_ps != *expected_page_size) {
    if (out_error) {
      *out_error = "Schema " + schema_id + " menu/page_size=" +
                   std::to_string(actual_ps) + " does not match expected " +
                   std::to_string(*expected_page_size);
    }
    return false;
  }
  return true;
}

std::filesystem::path MakeUniqueRollbackRelocatePath(
    const std::filesystem::path& dst_dir,
    const std::wstring& fname) {
  std::filesystem::path candidate = dst_dir / (L"rolled-back-" + fname);
  std::error_code ec;
  if (!std::filesystem::exists(candidate, ec) && !ec) {
    return candidate;
  }
  for (int i = 1; i <= 999; ++i) {
    candidate = dst_dir / (L"rolled-back-" + fname + L"." + std::to_wstring(i));
    ec.clear();
    if (!std::filesystem::exists(candidate, ec) && !ec) {
      return candidate;
    }
  }
  return dst_dir / (L"rolled-back-" + fname + L"." +
                    std::to_wstring(::GetTickCount64()));
}

bool VerifyBaselineSchemasPageSizes(
    RimeApi* rime,
    const std::map<std::string, std::optional<int>>& baseline_sizes,
    const std::set<std::string>& skip_schemas,
    std::string* out_error) {
  for (const auto& [sid, expected_ps] : baseline_sizes) {
    if (skip_schemas.count(sid) > 0)
      continue;
    if (!VerifySchemaPageSizeState(rime, sid, expected_ps,
                                   expected_ps.has_value(), out_error)) {
      return false;
    }
  }
  return true;
}

bool RunDefaultRollbackDeployOnce(RimeApi* rime,
                                   const std::filesystem::path& user_dir,
                                   const std::filesystem::path& shared_dir,
                                   std::string* out_err) {
  if (!rime || !RIME_PROVIDED(rime, deploy_config_file) ||
      !rime->deploy_config_file("default.yaml", "config_version")) {
    if (out_err)
      *out_err = "deploy_config_file(default.yaml) failed during rollback";
    return false;
  }
  if (!RIME_PROVIDED(rime, run_task)) {
    if (out_err)
      *out_err = "rime->run_task unavailable during rollback";
    return false;
  }
  if (rime->run_task("workspace_update")) {
    return true;
  }
  if (!RIME_PROVIDED(rime, config_open) || !RIME_PROVIDED(rime, config_close) ||
      !RIME_PROVIDED(rime, config_list_size) ||
      !RIME_PROVIDED(rime, config_get_string) ||
      !RIME_PROVIDED(rime, deploy_schema)) {
    if (out_err)
      *out_err = "workspace_update failed after absent default rollback";
    return false;
  }
  RimeConfigGuard def_cfg{rime};
  if (!rime->config_open("default", &def_cfg.cfg)) {
    if (out_err) {
      *out_err = "workspace_update failed and default config is unreadable "
                 "during rollback";
    }
    return false;
  }
  def_cfg.open = true;
  bool has_missing_entry = false;
  std::vector<std::filesystem::path> available_sources;
  const size_t n = rime->config_list_size(&def_cfg.cfg, "schema_list");
  for (size_t i = 0; i < n; ++i) {
    const std::string key = "schema_list/@" + std::to_string(i) + "/schema";
    char buf[128] = {};
    if (!rime->config_get_string(&def_cfg.cfg, key.c_str(), buf, sizeof(buf)) ||
        buf[0] == '\0') {
      continue;
    }
    std::filesystem::path src;
    if (LocateVerifiedSourceSchemaFile(user_dir, shared_dir, buf, &src)) {
      available_sources.push_back(std::move(src));
    } else {
      has_missing_entry = true;
    }
  }
  if (!has_missing_entry || available_sources.empty()) {
    if (out_err)
      *out_err = "workspace_update failed after absent default rollback";
    return false;
  }
  for (const auto& src : available_sources) {
    const std::string src_utf8 = ConfigurationCoordinator::WideToUtf8(src.wstring());
    if (!rime->deploy_schema(src_utf8.c_str())) {
      if (out_err) {
        *out_err = "Failed to deploy available schema during rollback: " +
                   src_utf8;
      }
      return false;
    }
  }
  return true;
}

bool CompensateRestoreAbsentTarget(
    const std::filesystem::path& user_dir,
    const std::filesystem::path& shared_dir,
    const ConfigTarget& target,
    const std::filesystem::path& backup_dir,
    const weasel::FileHashSnapshot& expected_published_snap,
    const std::string& expected_published_sha256,
    const std::function<bool(RimeApi*, std::string*)>& verify_rollback,
    const SettingsDeploymentHooks& hooks,
    RimeApi* rime,
    std::string* out_err) {
  const std::filesystem::path target_path =
      ResolveConfigTargetPath(user_dir, target);
  if (target_path.empty()) {
    if (out_err)
      *out_err = "Invalid target path for absent rollback";
    return false;
  }
  ImportMaintenanceGuard maint(hooks.maintenance);
  const MaintenanceAcquireStatus mst = maint.Acquire();
  if (mst == MaintenanceAcquireStatus::kBusy ||
      mst == MaintenanceAcquireStatus::kServerUnreachable) {
    if (out_err)
      *out_err = "Failed to acquire maintenance lock for absent rollback";
    return false;
  }
  const std::wstring fname = target_path.filename().wstring();
  const std::filesystem::path dst_dir =
      backup_dir.empty() ? user_dir / L".hare-settings" : backup_dir;
  std::error_code ec;
  std::filesystem::create_directories(dst_dir, ec);
  if (ec) {
    if (out_err) {
      *out_err =
          "Failed to prepare rollback backup dir: " + ec.message();
    }
    maint.Release();
    return false;
  }
  const std::filesystem::path dst =
      MakeUniqueRollbackRelocatePath(dst_dir, fname);
  bool conflict = false;
  std::string reloc_err;
  if (!RelocatePublishedAbsentFileChecked(target_path, dst,
                                          expected_published_snap,
                                          expected_published_sha256, &conflict,
                                          &reloc_err)) {
    if (out_err)
      *out_err = reloc_err;
    maint.Release();
    return false;
  }
  if (ReadTargetFileSnapshot(target_path).state !=
      weasel::FileHashState::kAbsent) {
    if (out_err)
      *out_err = "Target still present after absent rollback relocation";
    maint.Release();
    return false;
  }
  bool ok = false;
  std::string dep_err;
  for (int attempt = 0; attempt < 2; ++attempt) {
    if (attempt > 0) {
      ::Sleep(1100u);
    }
    dep_err.clear();
    if (RunDefaultRollbackDeployOnce(rime, user_dir, shared_dir, &dep_err) &&
        (!verify_rollback || verify_rollback(rime, &dep_err))) {
      ok = true;
      break;
    }
  }
  const bool rel_ok = maint.Release();
  if (!ok || !rel_ok) {
    if (out_err) {
      *out_err = !ok ? dep_err
                     : "Failed to resume HareServer after absent rollback";
    }
    return false;
  }
  return true;
}

bool CompensateRestoreAbsentSchemaTarget(
    const std::filesystem::path& user_dir,
    const std::filesystem::path& shared_dir,
    const std::string& schema_id,
    const std::filesystem::path& backup_dir,
    const weasel::FileHashSnapshot& expected_published_snap,
    const std::string& expected_published_sha256,
    std::optional<int> baseline_eff_ps,
    bool baseline_explicit_int,
    const SettingsDeploymentHooks& hooks,
    RimeApi* rime,
    std::string* out_err) {
  const ConfigTarget target{ConfigTargetKind::kSchema, schema_id};
  const std::filesystem::path target_path =
      ResolveConfigTargetPath(user_dir, target);
  if (target_path.empty()) {
    if (out_err)
      *out_err = "Invalid schema path for absent rollback: " + schema_id;
    return false;
  }
  ImportMaintenanceGuard maint(hooks.maintenance);
  const MaintenanceAcquireStatus mst = maint.Acquire();
  if (mst == MaintenanceAcquireStatus::kBusy ||
      mst == MaintenanceAcquireStatus::kServerUnreachable) {
    if (out_err)
      *out_err = "Failed to acquire maintenance lock for schema absent rollback";
    return false;
  }
  const std::filesystem::path dst_dir =
      backup_dir.empty() ? user_dir / L".hare-settings" : backup_dir;
  std::error_code ec;
  std::filesystem::create_directories(dst_dir, ec);
  if (ec) {
    if (out_err) {
      *out_err = "Failed to prepare schema rollback backup dir: " +
                 ec.message();
    }
    maint.Release();
    return false;
  }
  const std::filesystem::path dst =
      MakeUniqueRollbackRelocatePath(dst_dir, target_path.filename().wstring());
  bool conflict = false;
  std::string reloc_err;
  if (!RelocatePublishedAbsentFileChecked(target_path, dst,
                                          expected_published_snap,
                                          expected_published_sha256, &conflict,
                                          &reloc_err)) {
    if (out_err)
      *out_err = reloc_err;
    maint.Release();
    return false;
  }
  if (ReadTargetFileSnapshot(target_path).state !=
      weasel::FileHashState::kAbsent) {
    if (out_err) {
      *out_err = "Schema custom file still present after absent rollback: " +
                 schema_id;
    }
    maint.Release();
    return false;
  }
  std::filesystem::path src_path;
  bool ok = false;
  std::string dep_err;
  if (rime && RIME_PROVIDED(rime, deploy_schema) &&
      LocateVerifiedSourceSchemaFile(user_dir, shared_dir, schema_id,
                                     &src_path)) {
    const DependentSchemaGraph dep_graph =
        FindTransitiveDependentEnabledSchemas(rime, user_dir, shared_dir,
                                              schema_id);
    const std::string src_utf8 =
        ConfigurationCoordinator::WideToUtf8(src_path.wstring());
    for (int attempt = 0; attempt < 2; ++attempt) {
      if (attempt > 0) {
        ::Sleep(1100u);
      }
      dep_err.clear();
      bool step_ok = rime->deploy_schema(src_utf8.c_str()) != False;
      if (!step_ok) {
        dep_err = "Failed to redeploy schema after absent rollback: " +
                  schema_id;
      } else if (!dep_graph.complete) {
        if (!RIME_PROVIDED(rime, run_task) ||
            !rime->run_task("workspace_update")) {
          step_ok = false;
          dep_err = "workspace_update failed for dependent schemas after "
                    "absent rollback: " +
                    schema_id;
        }
      } else {
        for (const auto& [dep_id, dep_src] : dep_graph.dependents) {
          const std::string dep_utf8 =
              ConfigurationCoordinator::WideToUtf8(dep_src.wstring());
          if (!rime->deploy_schema(dep_utf8.c_str())) {
            step_ok = false;
            dep_err = "Failed to redeploy dependent schema: " + dep_id;
            break;
          }
        }
      }
      if (step_ok &&
          VerifySchemaPageSizeState(rime, schema_id, baseline_eff_ps,
                                    baseline_explicit_int, &dep_err)) {
        ok = true;
        break;
      }
    }
  } else {
    dep_err = "Failed to locate source schema for absent rollback: " + schema_id;
  }
  const bool rel_ok = maint.Release();
  if (!ok || !rel_ok) {
    if (out_err) {
      *out_err = !ok ? dep_err
                     : "Failed to resume HareServer after schema absent "
                       "rollback: " +
                           schema_id;
    }
    return false;
  }
  return true;
}

std::vector<std::string> ReadConfigStringList(RimeApi* rime,
                                              RimeConfig* cfg,
                                              const char* path,
                                              size_t limit = 512u) {
  std::vector<std::string> out;
  if (!rime || !cfg || !RIME_PROVIDED(rime, config_begin_list) ||
      !RIME_PROVIDED(rime, config_next) || !RIME_PROVIDED(rime, config_end) ||
      !RIME_PROVIDED(rime, config_get_string)) {
    return out;
  }
  RimeConfigIterator it = {};
  if (!rime->config_begin_list(&it, cfg, path))
    return out;
  char buf[512] = {};
  while (rime->config_next(&it) && out.size() < limit) {
    buf[0] = '\0';
    if (rime->config_get_string(cfg, it.path, buf, sizeof(buf)) &&
        buf[0] != '\0') {
      out.emplace_back(buf);
    }
  }
  rime->config_end(&it);
  return out;
}

std::vector<std::string> ReadSchemaListFromConfig(RimeApi* rime,
                                                  RimeConfig* cfg) {
  std::vector<std::string> out;
  if (!rime || !cfg || !RIME_PROVIDED(rime, config_begin_list) ||
      !RIME_PROVIDED(rime, config_next) || !RIME_PROVIDED(rime, config_end) ||
      !RIME_PROVIDED(rime, config_get_string)) {
    return out;
  }
  RimeConfigIterator it = {};
  if (!rime->config_begin_list(&it, cfg, "schema_list"))
    return out;
  char buf[256] = {};
  while (rime->config_next(&it) && out.size() < 512u) {
    const std::string p = std::string(it.path) + "/schema";
    buf[0] = '\0';
    if (rime->config_get_string(cfg, p.c_str(), buf, sizeof(buf)) &&
        buf[0] != '\0') {
      out.emplace_back(buf);
    }
  }
  rime->config_end(&it);
  return out;
}

std::vector<std::string> ParseCommaHotkeys(const std::string& csv) {
  std::vector<std::string> out;
  size_t pos = 0;
  while (pos < csv.size()) {
    const size_t comma = csv.find(',', pos);
    const std::string part = TrimAscii(
        comma == std::string::npos ? std::string_view(csv).substr(pos)
                                   : std::string_view(csv).substr(pos, comma - pos));
    if (!part.empty())
      out.push_back(part);
    if (comma == std::string::npos)
      break;
    pos = comma + 1u;
  }
  return out;
}

bool IsSupportedBaseKey(const std::string& key) {
  if (key.empty())
    return false;
  if (key.size() == 1u) {
    const unsigned char c = static_cast<unsigned char>(key[0]);
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9');
  }
  if (key.size() >= 2u && key[0] == 'F') {
    const std::string num = key.substr(1u);
    if (num.size() <= 2u &&
        std::all_of(num.begin(), num.end(), [](unsigned char c) {
          return c >= '0' && c <= '9';
        })) {
      const int fnum = std::stoi(num);
      if (fnum >= 1 && fnum <= 12)
        return true;
    }
  }
  static const char* const kNamedKeys[] = {
      "grave",      "Tab",         "space",        "Return",    "Escape",
      "BackSpace",  "Delete",      "Insert",       "Home",      "End",
      "Prior",      "Next",        "Page_Up",      "Page_Down", "Left",
      "Right",      "Up",          "Down",         "minus",     "equal",
      "bracketleft","bracketright","backslash",    "semicolon", "apostrophe",
      "comma",      "period",      "slash",
  };
  for (const char* name : kNamedKeys) {
    if (key == name)
      return true;
  }
  return false;
}

std::string SerializeSchemaListYaml(const std::vector<std::string>& ids) {
  std::ostringstream ss;
  for (size_t i = 0; i < ids.size(); ++i) {
    if (i > 0)
      ss << "\n";
    ss << "- schema: " << ids[i];
  }
  return ss.str();
}

std::string SerializeStringSequenceYaml(const std::vector<std::string>& items) {
  std::ostringstream ss;
  for (size_t i = 0; i < items.size(); ++i) {
    if (i > 0)
      ss << "\n";
    ss << "- " << FormatYamlDoubleQuoted(items[i]);
  }
  return ss.str();
}

bool VerifyDeployedSwitcherState(RimeApi* rime,
                                 const SwitcherPatchPlan& plan,
                                 std::string* out_error) {
  if (!rime || !RIME_PROVIDED(rime, config_open) ||
      !RIME_PROVIDED(rime, config_close)) {
    if (out_error)
      *out_error = "Rime config_open unavailable";
    return false;
  }
  RimeConfigGuard def_cfg{rime};
  if (!rime->config_open("default", &def_cfg.cfg)) {
    if (out_error)
      *out_error = "Failed to open deployed default config";
    return false;
  }
  def_cfg.open = true;

  if (!plan.expected_schema_ids.empty()) {
    const auto actual_schemas = ReadSchemaListFromConfig(rime, &def_cfg.cfg);
    if (actual_schemas != plan.expected_schema_ids) {
      if (out_error)
        *out_error = "Deployed default schema_list does not match expected order";
      return false;
    }
  }
  if (!plan.expected_hotkeys.empty()) {
    const auto actual_hk =
        ReadConfigStringList(rime, &def_cfg.cfg, "switcher/hotkeys", 32u);
    if (actual_hk != plan.expected_hotkeys) {
      if (out_error)
        *out_error = "Deployed switcher/hotkeys does not match expected list";
      return false;
    }
  }
  if (plan.expected_page_size.has_value()) {
    int actual_ps = 0;
    if (!RIME_PROVIDED(rime, config_get_int) ||
        !rime->config_get_int(&def_cfg.cfg, "menu/page_size", &actual_ps) ||
        actual_ps != *plan.expected_page_size) {
      if (out_error)
        *out_error = "Deployed menu/page_size does not match expected value";
      return false;
    }
  }
  return true;
}

}  // namespace

bool ValidateRimeHotkey(const std::string& hotkey, std::string* out_error) {
  if (out_error)
    out_error->clear();
  if (hotkey.empty() || hotkey.size() > kMaxHotkeyAsciiLen) {
    if (out_error)
      *out_error = "Hotkey length must be 1..64 ASCII characters";
    return false;
  }
  for (unsigned char c : hotkey) {
    if (c <= 0x20u || c >= 0x7Fu) {
      if (out_error)
        *out_error = "Hotkey must contain printable non-space ASCII only";
      return false;
    }
  }

  std::vector<std::string> parts;
  size_t pos = 0;
  while (pos <= hotkey.size()) {
    const size_t plus = hotkey.find('+', pos);
    const std::string seg =
        (plus == std::string::npos) ? hotkey.substr(pos)
                                    : hotkey.substr(pos, plus - pos);
    if (seg.empty()) {
      if (out_error)
        *out_error = "Hotkey contains empty segment";
      return false;
    }
    parts.push_back(seg);
    if (plus == std::string::npos)
      break;
    pos = plus + 1u;
  }

  if (parts.empty()) {
    if (out_error)
      *out_error = "Empty hotkey";
    return false;
  }

  // All segments except the final one must be unique modifiers from
  // {Control, Alt, Shift}.
  std::set<std::string> seen_mods;
  for (size_t i = 0; i + 1 < parts.size(); ++i) {
    const std::string& mod = parts[i];
    if (mod != "Control" && mod != "Alt" && mod != "Shift") {
      if (out_error)
        *out_error = "Unsupported hotkey modifier: " + mod;
      return false;
    }
    if (!seen_mods.insert(mod).second) {
      if (out_error)
        *out_error = "Duplicate modifier in hotkey: " + mod;
      return false;
    }
  }

  const std::string& key = parts.back();
  if (key == "Control" || key == "Alt" || key == "Shift") {
    if (out_error)
      *out_error = "Modifier-only hotkey is not allowed";
    return false;
  }
  if (!IsSupportedBaseKey(key)) {
    if (out_error)
      *out_error = "Unsupported hotkey key name: " + key;
    return false;
  }
  return true;
}

bool ValidateSwitcherHotkeyList(
    const std::vector<std::string>& hotkeys,
    const std::map<std::string, std::vector<std::string>>& stage8_expand_keys,
    std::string* out_error_code,
    std::string* out_diagnostic) {
  if (out_error_code)
    out_error_code->clear();
  if (out_diagnostic)
    out_diagnostic->clear();

  if (hotkeys.empty()) {
    if (out_error_code)
      *out_error_code = "invalid_key";
    if (out_diagnostic)
      *out_diagnostic = "At least one switcher hotkey is required";
    return false;
  }
  if (hotkeys.size() > kMaxSwitcherHotkeys) {
    if (out_error_code)
      *out_error_code = "invalid_key";
    if (out_diagnostic)
      *out_diagnostic = "At most 8 switcher hotkeys are allowed";
    return false;
  }

  std::set<std::string> seen;
  for (const auto& hk : hotkeys) {
    std::string err;
    if (!ValidateRimeHotkey(hk, &err)) {
      if (out_error_code)
        *out_error_code = "invalid_key";
      if (out_diagnostic)
        *out_diagnostic = err;
      return false;
    }
    if (!seen.insert(hk).second) {
      if (out_error_code)
        *out_error_code = "invalid_key";
      if (out_diagnostic)
        *out_diagnostic = "Duplicate switcher hotkey: " + hk;
      return false;
    }
    const auto cit = stage8_expand_keys.find(hk);
    if (cit != stage8_expand_keys.end() && !cit->second.empty()) {
      if (out_error_code)
        *out_error_code = "key_conflict";
      if (out_diagnostic) {
        *out_diagnostic = "Hotkey '" + hk +
                          "' conflicts with Stage 8 symbol expand_key in " +
                          cit->second.front();
      }
      return false;
    }
  }
  return true;
}

SwitcherSnapshot ReadSwitcherSettings(RimeApi* rime,
                                      RimeLeversApi* levers,
                                      const std::filesystem::path& user_dir,
                                      const std::filesystem::path& shared_dir) {
  SwitcherSnapshot snap;
  snap.user_dir = user_dir;
  snap.default_hotkeys = {"Control+grave", "Control+Shift+grave", "F4"};

  if (!rime || !levers || !RIME_PROVIDED(levers, switcher_settings_init) ||
      !RIME_PROVIDED(levers, get_available_schema_list) ||
      !RIME_PROVIDED(levers, get_selected_schema_list) ||
      !RIME_PROVIDED(levers, schema_list_destroy) ||
      !RIME_PROVIDED(levers, custom_settings_destroy)) {
    snap.code = "rime_api_unavailable";
    snap.diagnostic = "Rime or levers API unavailable";
    return snap;
  }

  const ConfigTarget def_target{ConfigTargetKind::kDefault, ""};
  const std::filesystem::path def_custom_path =
      ResolveConfigTargetPath(user_dir, def_target);
  std::string def_custom_bytes;
  snap.default_custom_snapshot = ReadTargetFileSnapshot(
      def_custom_path, &def_custom_bytes, &snap.default_custom_sha256);
  if (snap.default_custom_snapshot.state == weasel::FileHashState::kReadError) {
    snap.code = "conflict";
    snap.diagnostic = "Failed to read default.custom.yaml: " +
                      snap.default_custom_snapshot.error_detail;
    return snap;
  }

  if (snap.default_custom_snapshot.state == weasel::FileHashState::kPresent &&
      !def_custom_bytes.empty()) {
    const auto val =
        ValidateCustomYaml(def_custom_bytes, ConfigTargetKind::kDefault, rime);
    if (!val.ok) {
      snap.unsupported_yaml = true;
      snap.diagnostic = val.diagnostic;
    }
  }

  SwitcherSettingsGuard ss_guard{levers, levers->switcher_settings_init()};
  if (!ss_guard.settings) {
    snap.code = "rime_api_unavailable";
    snap.diagnostic = "switcher_settings_init returned null";
    return snap;
  }

  // Note SPEC-STAGE9 §8.1: load_settings may return false when
  // default.custom.yaml is absent/empty; continue with effective config.
  if (RIME_PROVIDED(levers, load_settings)) {
    levers->load_settings(
        reinterpret_cast<RimeCustomSettings*>(ss_guard.settings));
  }

  LeversSchemaListGuard avail_guard{levers};
  if (levers->get_available_schema_list(ss_guard.settings, &avail_guard.list)) {
    avail_guard.active = true;
  }
  LeversSchemaListGuard sel_guard{levers};
  if (levers->get_selected_schema_list(ss_guard.settings, &sel_guard.list)) {
    sel_guard.active = true;
  }

  // Copy all available schema metadata before destroying levers lists.
  std::map<std::string, SwitcherSchemaItem> avail_by_id;
  std::vector<std::string> avail_order;
  for (size_t i = 0; i < avail_guard.list.size && avail_guard.list.list; ++i) {
    const RimeSchemaListItem& item = avail_guard.list.list[i];
    auto* info = reinterpret_cast<RimeSchemaInfo*>(item.reserved);
    std::string id = SafeStr(item.schema_id);
    if (id.empty() && info && RIME_PROVIDED(levers, get_schema_id)) {
      id = SafeStr(levers->get_schema_id(info));
    }
    if (id.empty() || !IsValidSchemaId(id) || avail_by_id.count(id) > 0)
      continue;

    SwitcherSchemaItem rec;
    rec.schema_id = id;
    rec.name = SafeStr(item.name);
    if (info) {
      if (rec.name.empty() && RIME_PROVIDED(levers, get_schema_name))
        rec.name = SafeStr(levers->get_schema_name(info));
      if (RIME_PROVIDED(levers, get_schema_version))
        rec.version = SafeStr(levers->get_schema_version(info));
      if (RIME_PROVIDED(levers, get_schema_author))
        rec.author = SafeStr(levers->get_schema_author(info));
      if (RIME_PROVIDED(levers, get_schema_description))
        rec.description = SafeStr(levers->get_schema_description(info));
    }
    if (rec.name.empty())
      rec.name = rec.schema_id;
    rec.source_available = true;
    avail_order.push_back(id);
    avail_by_id[id] = std::move(rec);
  }

  // Collect selected schema IDs in configured order.
  std::vector<std::string> selected_ids;
  std::set<std::string> seen_selected;
  for (size_t i = 0; i < sel_guard.list.size && sel_guard.list.list; ++i) {
    const RimeSchemaListItem& item = sel_guard.list.list[i];
    const std::string id = SafeStr(item.schema_id);
    if (id.empty() || !seen_selected.insert(id).second)
      continue;
    selected_ids.push_back(id);
  }

  // Read effective deployed `default` config for fallback selected list,
  // hotkeys, page_size, and fix_schema_list_order.
  if (RIME_PROVIDED(rime, config_open) && RIME_PROVIDED(rime, config_close)) {
    RimeConfigGuard def_cfg{rime};
    if (rime->config_open("default", &def_cfg.cfg)) {
      def_cfg.open = true;
      if (selected_ids.empty()) {
        for (const auto& id : ReadSchemaListFromConfig(rime, &def_cfg.cfg)) {
          if (!id.empty() && seen_selected.insert(id).second) {
            selected_ids.push_back(id);
          }
        }
      }
      snap.hotkeys =
          ReadConfigStringList(rime, &def_cfg.cfg, "switcher/hotkeys", 32u);
      int ps = 5;
      if (RIME_PROVIDED(rime, config_get_int) &&
          rime->config_get_int(&def_cfg.cfg, "menu/page_size", &ps) && ps > 0) {
        snap.global_page_size = ps;
      }
      Bool fix_ord = False;
      if (RIME_PROVIDED(rime, config_get_bool) &&
          rime->config_get_bool(&def_cfg.cfg, "switcher/fix_schema_list_order",
                                &fix_ord)) {
        snap.fix_schema_list_order = (fix_ord != False);
      }
    }
  }

  if (snap.hotkeys.empty() && RIME_PROVIDED(levers, get_hotkeys)) {
    const char* hk_raw = levers->get_hotkeys(ss_guard.settings);
    if (hk_raw && hk_raw[0] != '\0') {
      snap.hotkeys = ParseCommaHotkeys(hk_raw);
    }
  }

  // Join selected schemas first (preserving missing-but-selected entries!),
  // then remaining available schemas in deterministic order.
  std::set<std::string> emitted;
  int order_idx = 0;
  for (const auto& id : selected_ids) {
    snap.enabled_schema_ids.push_back(id);
    auto ait = avail_by_id.find(id);
    if (ait != avail_by_id.end()) {
      SwitcherSchemaItem rec = ait->second;
      rec.selected = true;
      rec.configured_order = order_idx++;
      snap.schemas.push_back(std::move(rec));
    } else {
      SwitcherSchemaItem missing;
      missing.schema_id = id;
      missing.name = id;
      missing.source_available = false;
      missing.selected = true;
      missing.configured_order = order_idx++;
      snap.schemas.push_back(std::move(missing));
    }
    emitted.insert(id);
  }
  for (const auto& id : avail_order) {
    if (emitted.count(id) > 0)
      continue;
    SwitcherSchemaItem rec = avail_by_id[id];
    rec.selected = false;
    rec.configured_order = -1;
    snap.schemas.push_back(std::move(rec));
  }

  // Inspect ALL available schemas (including currently disabled ones that may
  // be newly enabled in this save! M4) for schema-specific menu/page_size
  // overrides and Stage 8 hare_symbols/expand_key bindings.
  if (RIME_PROVIDED(rime, schema_open) && RIME_PROVIDED(rime, config_close)) {
    const auto& sym_desc = GetSymbolFeatureDescriptor();
    for (auto& sc : snap.schemas) {
      if (!sc.source_available)
        continue;
      std::string custom_bytes;
      std::string custom_sha;
      const auto csnap = ReadTargetFileSnapshot(
          ResolveConfigTargetPath(user_dir,
                                  {ConfigTargetKind::kSchema, sc.schema_id}),
          &custom_bytes, &custom_sha);
      snap.schema_custom_baselines[sc.schema_id] = {csnap, custom_sha};
      const bool has_custom =
          csnap.state == weasel::FileHashState::kPresent;

      bool detected_s8_from_rime = false;
      std::optional<int> compiled_ps;
      RimeConfigGuard sc_cfg{rime};
      if (rime->schema_open(sc.schema_id.c_str(), &sc_cfg.cfg)) {
        sc_cfg.open = true;

        int sc_ps = 0;
        if (RIME_PROVIDED(rime, config_get_int) &&
            rime->config_get_int(&sc_cfg.cfg, "menu/page_size", &sc_ps) &&
            sc_ps > 0) {
          compiled_ps = sc_ps;
        }

        const auto procs =
            ReadConfigStringList(rime, &sc_cfg.cfg, "engine/processors", 512u);
        bool has_s8 = false;
        for (const auto& p : procs) {
          if (p == sym_desc.processor_prescription) {
            has_s8 = true;
            break;
          }
        }
        if (has_s8) {
          detected_s8_from_rime = true;
          char kbuf[64] = {};
          std::string expand_key = sym_desc.default_expand_key;
          if (RIME_PROVIDED(rime, config_get_string) &&
              rime->config_get_string(&sc_cfg.cfg, sym_desc.expand_key_path,
                                      kbuf, sizeof(kbuf)) &&
              kbuf[0] != '\0') {
            expand_key = kbuf;
          }
          snap.stage8_expand_keys[expand_key].push_back(sc.schema_id);
        }
      }

      if (sc.selected) {
        bool direct_custom = false;
        std::optional<int> custom_ps;
        if (has_custom && !custom_bytes.empty()) {
          const auto own =
              InspectPatchOwnership(custom_bytes, "menu/page_size");
          if (own.state == PatchKeyOwnershipState::kDirectKey) {
            direct_custom = true;
            custom_ps = ParsePositiveIntScalar(own.value_node);
          }
        }
        const std::optional<int> source_ps =
            ReadSourceSchemaPageSize(user_dir, shared_dir, sc.schema_id);
        const bool source_defined = source_ps.has_value();
        const int eff_ps = compiled_ps.value_or(
            custom_ps.value_or(source_ps.value_or(snap.global_page_size)));
        if (direct_custom || eff_ps != snap.global_page_size) {
          sc.effective_page_size = eff_ps;
          SchemaPageSizeOverride ov;
          ov.schema_id = sc.schema_id;
          ov.schema_name = sc.name;
          ov.effective_page_size = eff_ps;
          ov.direct_custom_patch = direct_custom;
          ov.source_defined = source_defined;
          ov.custom_file_snapshot = csnap;
          ov.custom_file_sha256 = custom_sha;
          snap.page_size_overrides.push_back(std::move(ov));
        }
      }

      if (!detected_s8_from_rime) {
        // Fallback for an available-but-not-yet-deployed (or uncompiled custom)
        // schema: inspect <schema>.custom.yaml and source <schema>.schema.yaml
        // directly so enabling it catches Stage 8 expand_key collisions before
        // commit (M4).
        std::string src_bytes;
        std::filesystem::path src_path;
        if (LocateVerifiedSourceSchemaFile(user_dir, shared_dir, sc.schema_id,
                                           &src_path)) {
          ReadTargetFileSnapshot(src_path, &src_bytes, nullptr, 1024u * 1024u);
        }
        const bool has_s8_in_custom =
            has_custom &&
            custom_bytes.find(sym_desc.processor_prescription) !=
                std::string::npos;
        const bool has_s8_in_src =
            !src_bytes.empty() &&
            src_bytes.find(sym_desc.processor_prescription) !=
                std::string::npos;
        if (has_s8_in_custom || has_s8_in_src) {
          // M4: Resolve uncompiled schema expand_key by reading base
          // <schema>.schema.yaml first (user_dir > shared_dir precedence via
          // LocateVerifiedSourceSchemaFile), then overlaying
          // <schema>.custom.yaml (`patch/hare_symbols/expand_key` or nested
          // `patch/hare_symbols: { expand_key: ... }`), falling back to "F8"
          // only when neither defines it.
          std::string expand_key = sym_desc.default_expand_key;
          weasel::SkinYamlLimits parse_lim = MakeRelaxedSchemaYamlLimits();

          if (!src_bytes.empty()) {
            weasel::SkinYamlNode src_root;
            weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
            if (weasel::ParseSkinYamlDocument(src_bytes, parse_lim, &src_root,
                                              &yerr, nullptr) &&
                src_root.kind == weasel::SkinYamlNode::Kind::kMapping) {
              const auto* hs = src_root.Find("hare_symbols");
              if (hs && hs->kind == weasel::SkinYamlNode::Kind::kMapping) {
                const auto* ek = hs->Find("expand_key");
                if (ek && ek->kind == weasel::SkinYamlNode::Kind::kScalar &&
                    !ek->scalar.empty()) {
                  expand_key = ek->scalar;
                }
              }
              const auto* flat_ek = src_root.Find(sym_desc.expand_key_path);
              if (flat_ek &&
                  flat_ek->kind == weasel::SkinYamlNode::Kind::kScalar &&
                  !flat_ek->scalar.empty()) {
                expand_key = flat_ek->scalar;
              }
            }
          }

          if (has_custom) {
            const auto own = InspectPatchOwnership(custom_bytes,
                                                   sym_desc.expand_key_path);
            if (own.state == PatchKeyOwnershipState::kDirectKey &&
                own.value_node.kind == weasel::SkinYamlNode::Kind::kScalar &&
                !own.value_node.scalar.empty()) {
              expand_key = own.value_node.scalar;
            } else {
              weasel::SkinYamlNode cust_root;
              weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
              if (weasel::ParseSkinYamlDocument(custom_bytes, parse_lim,
                                                &cust_root, &yerr, nullptr) &&
                  cust_root.kind == weasel::SkinYamlNode::Kind::kMapping) {
                const auto* patch = cust_root.Find("patch");
                if (patch &&
                    patch->kind == weasel::SkinYamlNode::Kind::kMapping) {
                  const auto* hs = patch->Find("hare_symbols");
                  if (hs && hs->kind == weasel::SkinYamlNode::Kind::kMapping) {
                    const auto* ek = hs->Find("expand_key");
                    if (ek && ek->kind == weasel::SkinYamlNode::Kind::kScalar &&
                        !ek->scalar.empty()) {
                      expand_key = ek->scalar;
                    }
                  }
                  const auto* flat_ek = patch->Find(sym_desc.expand_key_path);
                  if (flat_ek &&
                      flat_ek->kind == weasel::SkinYamlNode::Kind::kScalar &&
                      !flat_ek->scalar.empty()) {
                    expand_key = flat_ek->scalar;
                  }
                }
              }
            }
          }
          snap.stage8_expand_keys[expand_key].push_back(sc.schema_id);
        }
      }
    }
  }

  // Dependency fingerprint across enabled order, hotkeys, page_size,
  // Stage 8 expand_key bindings across schemas (H9), and default.custom.yaml SHA-256.
  // Also record effective alternative_select_keys & page_size for cross-validation.
  if (rime && RIME_PROVIDED(rime, config_open) &&
      RIME_PROVIDED(rime, config_close) &&
      RIME_PROVIDED(rime, config_get_string)) {
    RimeConfigGuard def_cfg{rime};
    if (rime->config_open("default", &def_cfg.cfg)) {
      def_cfg.open = true;
      char abuf[128] = {};
      if (rime->config_get_string(&def_cfg.cfg, "menu/alternative_select_keys",
                                  abuf, sizeof(abuf)) &&
          abuf[0] != '\0') {
        snap.global_alternative_select_keys = abuf;
      }
    }
  }
  if (rime && RIME_PROVIDED(rime, schema_open) &&
      RIME_PROVIDED(rime, config_close)) {
    for (const auto& sc : snap.schemas) {
      if (!sc.source_available)
        continue;
      RimeConfigGuard sc_cfg{rime};
      if (rime->schema_open(sc.schema_id.c_str(), &sc_cfg.cfg)) {
        sc_cfg.open = true;
        int eff_ps = snap.global_page_size;
        if (RIME_PROVIDED(rime, config_get_int)) {
          int v = 0;
          if (rime->config_get_int(&sc_cfg.cfg, "menu/page_size", &v) && v > 0)
            eff_ps = v;
        }
        snap.schema_effective_page_size[sc.schema_id] = eff_ps;
        if (RIME_PROVIDED(rime, config_get_string)) {
          char abuf[128] = {};
          if (rime->config_get_string(&sc_cfg.cfg,
                                      "menu/alternative_select_keys", abuf,
                                      sizeof(abuf)) &&
              abuf[0] != '\0') {
            snap.schema_alternative_select_keys[sc.schema_id] = abuf;
          }
        }
      }
    }
  }

  uint64_t fp = 14695981039346656037ULL;
  fp = Fnv1a64(fp, snap.default_custom_sha256);
  fp = Fnv1a64(fp, "|S:");
  for (const auto& id : snap.enabled_schema_ids) {
    fp = Fnv1a64(fp, id);
    fp = Fnv1a64(fp, ",");
  }
  fp = Fnv1a64(fp, "|H:");
  for (const auto& hk : snap.hotkeys) {
    fp = Fnv1a64(fp, hk);
    fp = Fnv1a64(fp, ",");
  }
  fp = Fnv1a64(fp, "|P:" + std::to_string(snap.global_page_size));
  fp = Fnv1a64(fp, "|OV:");
  for (const auto& ov : snap.page_size_overrides) {
    fp = Fnv1a64(fp, ov.schema_id);
    fp = Fnv1a64(fp, ":");
    fp = Fnv1a64(fp, std::to_string(ov.effective_page_size));
    fp = Fnv1a64(fp, ov.direct_custom_patch ? ":1:" : ":0:");
    fp = Fnv1a64(fp, ov.source_defined ? "1;" : "0;");
  }
  fp = Fnv1a64(fp, "|SC:");
  for (const auto& [sid, base] : snap.schema_custom_baselines) {
    fp = Fnv1a64(fp, sid);
    fp = Fnv1a64(fp, ":");
    fp = Fnv1a64(fp, std::to_string(static_cast<int>(base.snapshot.state)));
    fp = Fnv1a64(fp, ":");
    fp = Fnv1a64(fp, std::to_string(base.snapshot.hash));
    fp = Fnv1a64(fp, ":");
    fp = Fnv1a64(fp, base.sha256);
    fp = Fnv1a64(fp, ";");
  }
  fp = Fnv1a64(fp, "|S8:");
  for (const auto& [k, sids] : snap.stage8_expand_keys) {
    fp = Fnv1a64(fp, k);
    fp = Fnv1a64(fp, "=");
    for (const auto& sid : sids) {
      fp = Fnv1a64(fp, sid);
      fp = Fnv1a64(fp, ";");
    }
    fp = Fnv1a64(fp, "|");
  }
  snap.dependency_fingerprint = fp == 0 ? 1ULL : fp;

  (void)shared_dir;
  snap.ok = true;
  snap.code = "ok";
  return snap;
}

SwitcherPatchPlan PlanSwitcherChanges(
    const SwitcherSnapshot& snapshot,
    const std::string& original_default_custom_yaml,
    const SwitcherDraftChanges& changes,
    RimeApi* rime,
    RimeLeversApi* levers) {
  SwitcherPatchPlan plan;
  if (!snapshot.ok) {
    plan.error_code = ConfigTransactionCode::kConflict;
    plan.diagnostic = "Invalid switcher snapshot";
    return plan;
  }
  if (snapshot.unsupported_yaml) {
    plan.error_code = ConfigTransactionCode::kUnsupportedYaml;
    plan.diagnostic = snapshot.diagnostic.empty()
                          ? "Existing default.custom.yaml cannot be patched"
                          : snapshot.diagnostic;
    return plan;
  }

  std::set<std::string> known_ids;
  std::set<std::string> available_ids;
  for (const auto& s : snapshot.schemas) {
    known_ids.insert(s.schema_id);
    if (s.source_available)
      available_ids.insert(s.schema_id);
  }

  PatchPlan yaml_plan;
  yaml_plan.target_kind = ConfigTargetKind::kDefault;

  // 1. Validate & plan schema_list changes.
  if (changes.update_schema_list) {
    if (changes.enabled_schema_ids.empty()) {
      plan.error_code = ConfigTransactionCode::kValidationFailed;
      plan.diagnostic = "At least one enabled schema is required";
      return plan;
    }
    std::set<std::string> seen;
    bool all_available = true;
    size_t valid_available_count = 0;
    for (const auto& id : changes.enabled_schema_ids) {
      if (!IsValidSchemaId(id) || known_ids.count(id) == 0) {
        plan.error_code = ConfigTransactionCode::kValidationFailed;
        plan.diagnostic = "Unknown or invalid schema ID: " + id;
        return plan;
      }
      if (!seen.insert(id).second) {
        plan.error_code = ConfigTransactionCode::kValidationFailed;
        plan.diagnostic = "Duplicate schema ID in enabled list: " + id;
        return plan;
      }
      if (available_ids.count(id) > 0) {
        ++valid_available_count;
      } else {
        all_available = false;
      }
    }
    if (valid_available_count == 0) {
      plan.error_code = ConfigTransactionCode::kValidationFailed;
      plan.diagnostic = "At least one available schema must remain enabled";
      return plan;
    }

    // Validate ordered selection through levers select_schemas on a transient
    // SwitcherSettings instance (never calling save_settings!).
    if (levers && all_available &&
        RIME_PROVIDED(levers, switcher_settings_init) &&
        RIME_PROVIDED(levers, select_schemas) &&
        RIME_PROVIDED(levers, custom_settings_destroy)) {
      SwitcherSettingsGuard tmp{levers, levers->switcher_settings_init()};
      if (tmp.settings) {
        std::vector<const char*> c_ids;
        c_ids.reserve(changes.enabled_schema_ids.size());
        for (const auto& id : changes.enabled_schema_ids)
          c_ids.push_back(id.c_str());
        if (!levers->select_schemas(tmp.settings, c_ids.data(),
                                    static_cast<int>(c_ids.size()))) {
          plan.error_code = ConfigTransactionCode::kValidationFailed;
          plan.diagnostic = "Rime levers select_schemas rejected schema list";
          return plan;
        }
      }
    }

    if (changes.enabled_schema_ids != snapshot.enabled_schema_ids) {
      std::string raw_list;
      bool supported = true;
      std::string seq_diag;
      if (!BuildLosslessSequencePatchYaml(original_default_custom_yaml,
                                          "schema_list",
                                          changes.enabled_schema_ids,
                                          /*is_schema_list=*/true, &raw_list,
                                          &supported, &seq_diag) ||
          !supported) {
        plan.error_code = ConfigTransactionCode::kUnsupportedYaml;
        plan.diagnostic = seq_diag.empty()
                              ? "Existing schema_list structure cannot be "
                                "losslessly reordered"
                              : seq_diag;
        return plan;
      }
      yaml_plan.ops.push_back(PatchOp::SetPatchRawYaml("schema_list", raw_list));
      plan.expected_schema_ids = changes.enabled_schema_ids;
    }
  }

  // 2. Validate switcher/hotkeys against the FULL post-commit enabled schema
  // set (M4: even if switcher/hotkeys itself was not edited in this save!).
  if (changes.update_hotkeys || changes.update_schema_list) {
    std::set<std::string> active_set;
    if (changes.update_schema_list) {
      active_set.insert(changes.enabled_schema_ids.begin(),
                        changes.enabled_schema_ids.end());
    } else {
      active_set.insert(snapshot.enabled_schema_ids.begin(),
                        snapshot.enabled_schema_ids.end());
    }
    std::map<std::string, std::vector<std::string>> relevant_s8;
    for (const auto& [k, sids] : snapshot.stage8_expand_keys) {
      for (const auto& sid : sids) {
        if (active_set.count(sid) > 0)
          relevant_s8[k].push_back(sid);
      }
    }

    const std::vector<std::string>& effective_hotkeys =
        changes.update_hotkeys ? changes.hotkeys : snapshot.hotkeys;
    if (changes.update_hotkeys || !effective_hotkeys.empty()) {
      std::string hk_code;
      std::string hk_diag;
      if (!ValidateSwitcherHotkeyList(effective_hotkeys, relevant_s8, &hk_code,
                                      &hk_diag)) {
        plan.error_code = ConfigTransactionCode::kValidationFailed;
        plan.diagnostic =
            (hk_code == "key_conflict" ? "key_conflict: " : "invalid_key: ") +
            hk_diag;
        return plan;
      }
    }

    if (changes.update_hotkeys && changes.hotkeys != snapshot.hotkeys) {
      std::string raw_hk;
      bool supported = true;
      std::string seq_diag;
      if (!BuildLosslessSequencePatchYaml(original_default_custom_yaml,
                                          "switcher/hotkeys", changes.hotkeys,
                                          /*is_schema_list=*/false, &raw_hk,
                                          &supported, &seq_diag) ||
          !supported) {
        plan.error_code = ConfigTransactionCode::kUnsupportedYaml;
        plan.diagnostic = seq_diag.empty()
                              ? "Existing switcher/hotkeys structure cannot be "
                                "losslessly reordered"
                              : seq_diag;
        return plan;
      }
      yaml_plan.ops.push_back(
          PatchOp::SetPatchRawYaml("switcher/hotkeys", raw_hk));
      plan.expected_hotkeys = changes.hotkeys;
    }
  }

  // 3. Validate & plan menu/page_size changes.
  if (changes.update_page_size) {
    if (changes.page_size < kMinPageSize || changes.page_size > kMaxPageSize) {
      plan.error_code = ConfigTransactionCode::kValidationFailed;
      plan.diagnostic = "menu/page_size must be between 1 and 10";
      return plan;
    }
    if (changes.page_size != snapshot.global_page_size) {
      yaml_plan.ops.push_back(
          PatchOp::SetPatchInt("menu/page_size", changes.page_size));
      plan.expected_page_size = changes.page_size;
    }
  }

  // Cross-validate alternative_select_keys length >= effective page_size for
  // every post-commit enabled schema (SPEC-shortcuts.md §3.4).
  {
    const std::vector<std::string>& post_enabled =
        changes.update_schema_list ? changes.enabled_schema_ids
                                   : snapshot.enabled_schema_ids;
    const int next_global_ps =
        changes.update_page_size ? changes.page_size : snapshot.global_page_size;
    std::set<std::string> sync_set(changes.sync_page_size_schemas.begin(),
                                   changes.sync_page_size_schemas.end());
    std::map<std::string, int> ov_ps;
    for (const auto& ov : snapshot.page_size_overrides) {
      ov_ps[ov.schema_id] = ov.effective_page_size;
    }
    for (const auto& sid : post_enabled) {
      int eff_ps = next_global_ps;
      if (sync_set.count(sid) == 0) {
        const auto oit = ov_ps.find(sid);
        if (oit != ov_ps.end() && oit->second > 0) {
          eff_ps = oit->second;
        }
      }
      std::string alt_keys = snapshot.global_alternative_select_keys;
      const auto ait = snapshot.schema_alternative_select_keys.find(sid);
      if (ait != snapshot.schema_alternative_select_keys.end()) {
        alt_keys = ait->second;
      }
      if (!alt_keys.empty() && static_cast<int>(alt_keys.size()) < eff_ps) {
        plan.error_code = ConfigTransactionCode::kValidationFailed;
        plan.diagnostic = "alternative_select_keys_too_short: " + sid +
                          " (length " + std::to_string(alt_keys.size()) +
                          " < page_size " + std::to_string(eff_ps) + ")";
        return plan;
      }
    }
  }

  if (yaml_plan.ops.empty()) {
    plan.ok = true;
    plan.changed = false;
    plan.proposed_yaml = original_default_custom_yaml;
    return plan;
  }

  const PatchResult pr =
      PatchCustomYaml(original_default_custom_yaml, yaml_plan, rime);
  if (pr.status == PatchStatus::kUnchanged) {
    plan.ok = true;
    plan.changed = false;
    plan.proposed_yaml = original_default_custom_yaml;
    return plan;
  }
  if (pr.status != PatchStatus::kOk) {
    plan.error_code = (pr.status == PatchStatus::kValidationFailed)
                          ? ConfigTransactionCode::kValidationFailed
                          : ConfigTransactionCode::kUnsupportedYaml;
    plan.diagnostic = pr.diagnostic;
    return plan;
  }

  plan.ok = true;
  plan.changed = true;
  plan.proposed_yaml = std::move(pr.patched_yaml);
  return plan;
}

SwitcherApplyResult ExecuteSwitcherApplyTransaction(
    const SwitcherApplyRequest& request,
    RimeApi* rime,
    RimeLeversApi* levers,
    const SettingsDeploymentHooks& hooks) {
  SwitcherApplyResult out;
  out.phase = "validate";

  if (hooks.check_user_dir_unchanged && !hooks.check_user_dir_unchanged()) {
    out.code = ConfigTransactionCode::kConflict;
    out.diagnostic = "Bound Hare user directory drifted externally";
    return out;
  }

  const SwitcherSnapshot current =
      ReadSwitcherSettings(rime, levers, request.user_dir, request.shared_dir);
  if (!current.ok) {
    out.code = ConfigTransactionCode::kConflict;
    out.diagnostic = current.diagnostic;
    return out;
  }
  if (!FileHashSnapshotsEqual(request.expected_default_snapshot,
                              current.default_custom_snapshot) ||
      (!request.expected_default_sha256.empty() &&
       request.expected_default_sha256 != current.default_custom_sha256)) {
    out.code = ConfigTransactionCode::kConflict;
    out.diagnostic = "default.custom.yaml changed externally since read";
    out.refreshed_snapshot = current;
    return out;
  }
  if (request.expected_dependency_fingerprint != 0 &&
      request.expected_dependency_fingerprint !=
          current.dependency_fingerprint) {
    out.code = ConfigTransactionCode::kConflict;
    out.diagnostic = "Switcher configuration changed externally since read";
    out.refreshed_snapshot = current;
    return out;
  }

  const ConfigTarget target{ConfigTargetKind::kDefault, ""};
  const std::filesystem::path def_path =
      ResolveConfigTargetPath(request.user_dir, target);
  std::string orig_bytes;
  std::string orig_sha;
  const weasel::FileHashSnapshot pre_snap =
      ReadTargetFileSnapshot(def_path, &orig_bytes, &orig_sha);
  if (!FileHashSnapshotsEqual(pre_snap, current.default_custom_snapshot) ||
      orig_sha != current.default_custom_sha256) {
    out.code = ConfigTransactionCode::kConflict;
    out.diagnostic = "default.custom.yaml changed before planning";
    return out;
  }

  const SwitcherPatchPlan plan =
      PlanSwitcherChanges(current, orig_bytes, request.changes, rime, levers);
  if (!plan.ok) {
    out.code = plan.error_code;
    out.diagnostic = plan.diagnostic;
    out.refreshed_snapshot = current;
    return out;
  }

  // Pre-plan explicit opt-in per-schema menu/page_size sync edits before
  // mutating anything on disk. Empty sync_page_size_schemas NEVER touches any
  // <schema>.custom.yaml.
  struct PlannedSchemaPageSizeEdit {
    std::string schema_id;
    ConfigTarget target;
    weasel::FileHashSnapshot orig_snap;
    std::string orig_sha;
    std::string orig_bytes;
    std::string proposed_yaml;
    int expected_page_size = 5;
    bool expect_explicit_int = false;
    std::optional<int> baseline_eff_ps;
    bool baseline_explicit_int = false;
  };
  std::vector<PlannedSchemaPageSizeEdit> planned_schema_edits;
  const int target_page_size = request.changes.update_page_size
                                   ? request.changes.page_size
                                   : current.global_page_size;
  if (!request.changes.sync_page_size_schemas.empty()) {
    if (target_page_size < kMinPageSize || target_page_size > kMaxPageSize) {
      out.code = ConfigTransactionCode::kValidationFailed;
      out.diagnostic = "menu/page_size must be between 1 and 10";
      out.refreshed_snapshot = current;
      return out;
    }
    const std::vector<std::string>& post_enabled =
        request.changes.update_schema_list ? request.changes.enabled_schema_ids
                                           : current.enabled_schema_ids;
    std::set<std::string> enabled_set(post_enabled.begin(), post_enabled.end());
    std::set<std::string> available_set;
    for (const auto& s : current.schemas) {
      if (s.source_available)
        available_set.insert(s.schema_id);
    }
    std::set<std::string> seen_sync;
    for (const auto& sid : request.changes.sync_page_size_schemas) {
      if (!IsValidSchemaId(sid) || enabled_set.count(sid) == 0 ||
          available_set.count(sid) == 0) {
        out.code = ConfigTransactionCode::kValidationFailed;
        out.diagnostic =
            "Invalid or disabled schema in sync_page_size_schemas: " + sid;
        out.refreshed_snapshot = current;
        return out;
      }
      if (!seen_sync.insert(sid).second) {
        out.code = ConfigTransactionCode::kValidationFailed;
        out.diagnostic = "Duplicate schema in sync_page_size_schemas: " + sid;
        out.refreshed_snapshot = current;
        return out;
      }

      const auto base_it = request.expected_schema_custom_baselines.find(sid);
      if (base_it == request.expected_schema_custom_baselines.end()) {
        out.code = ConfigTransactionCode::kConflict;
        out.diagnostic = "Missing read-time baseline for " + sid + ".custom.yaml";
        out.refreshed_snapshot = current;
        return out;
      }
      const SchemaCustomFileBaseline& expected_base = base_it->second;

      const ConfigTarget sc_target{ConfigTargetKind::kSchema, sid};
      const std::filesystem::path sc_path =
          ResolveConfigTargetPath(request.user_dir, sc_target);
      std::string sc_orig_bytes;
      std::string sc_orig_sha;
      const weasel::FileHashSnapshot sc_orig_snap =
          ReadTargetFileSnapshot(sc_path, &sc_orig_bytes, &sc_orig_sha);
      if (sc_orig_snap.state == weasel::FileHashState::kReadError) {
        out.code = ConfigTransactionCode::kConflict;
        out.diagnostic = "Failed to read " + sid + ".custom.yaml: " +
                         sc_orig_snap.error_detail;
        out.refreshed_snapshot = current;
        return out;
      }
      if (!FileHashSnapshotsEqual(sc_orig_snap, expected_base.snapshot) ||
          (!expected_base.sha256.empty() &&
           sc_orig_sha != expected_base.sha256)) {
        out.code = ConfigTransactionCode::kConflict;
        out.diagnostic = sid + ".custom.yaml changed externally since read";
        out.refreshed_snapshot = current;
        return out;
      }

      const std::optional<int> source_ps =
          ReadSourceSchemaPageSize(request.user_dir, request.shared_dir, sid);
      PatchPlan sc_plan;
      sc_plan.target_kind = ConfigTargetKind::kSchema;
      bool expect_explicit_int = false;
      if (source_ps.has_value() && *source_ps != target_page_size) {
        sc_plan.ops.push_back(
            PatchOp::SetPatchInt("menu/page_size", target_page_size));
        expect_explicit_int = true;
      } else {
        sc_plan.ops.push_back(PatchOp::RemovePatchKey("menu/page_size"));
        expect_explicit_int = false;
      }

      const PatchResult pr = PatchCustomYaml(sc_orig_bytes, sc_plan, rime);
      if (pr.status == PatchStatus::kUnchanged) {
        continue;
      }
      if (pr.status != PatchStatus::kOk) {
        out.code = (pr.status == PatchStatus::kValidationFailed)
                       ? ConfigTransactionCode::kValidationFailed
                       : ConfigTransactionCode::kUnsupportedYaml;
        out.diagnostic = sid + ".custom.yaml: " + pr.diagnostic;
        out.refreshed_snapshot = current;
        return out;
      }

      std::optional<int> baseline_eff_ps;
      bool baseline_explicit = false;
      if (rime && RIME_PROVIDED(rime, schema_open) &&
          RIME_PROVIDED(rime, config_close) &&
          RIME_PROVIDED(rime, config_get_int)) {
        RimeConfigGuard sc_cfg{rime};
        if (rime->schema_open(sid.c_str(), &sc_cfg.cfg)) {
          sc_cfg.open = true;
          int bps = 0;
          if (rime->config_get_int(&sc_cfg.cfg, "menu/page_size", &bps) &&
              bps > 0) {
            baseline_eff_ps = bps;
            baseline_explicit = true;
          }
        }
      }

      PlannedSchemaPageSizeEdit edit;
      edit.schema_id = sid;
      edit.target = sc_target;
      edit.orig_snap = expected_base.snapshot;
      edit.orig_sha = expected_base.sha256.empty() ? sc_orig_sha
                                                   : expected_base.sha256;
      edit.orig_bytes = std::move(sc_orig_bytes);
      edit.proposed_yaml = pr.patched_yaml;
      edit.expected_page_size = target_page_size;
      edit.expect_explicit_int = expect_explicit_int;
      edit.baseline_eff_ps = baseline_eff_ps;
      edit.baseline_explicit_int = baseline_explicit;
      planned_schema_edits.push_back(std::move(edit));
    }
  }

  if (!plan.changed && planned_schema_edits.empty()) {
    out.code = ConfigTransactionCode::kUnchanged;
    out.refreshed_snapshot = current;
    return out;
  }

  SwitcherPatchPlan baseline_plan;
  if (!plan.expected_schema_ids.empty())
    baseline_plan.expected_schema_ids = current.enabled_schema_ids;
  if (!plan.expected_hotkeys.empty())
    baseline_plan.expected_hotkeys = current.hotkeys;
  if (plan.expected_page_size.has_value())
    baseline_plan.expected_page_size = current.global_page_size;

  std::map<std::string, std::optional<int>> baseline_schema_page_sizes;
  if (rime && RIME_PROVIDED(rime, schema_open) &&
      RIME_PROVIDED(rime, config_close) &&
      RIME_PROVIDED(rime, config_get_int)) {
    std::set<std::string> avail_ids;
    for (const auto& s : current.schemas) {
      if (s.source_available)
        avail_ids.insert(s.schema_id);
    }
    for (const auto& sid : current.enabled_schema_ids) {
      if (avail_ids.count(sid) == 0)
        continue;
      RimeConfigGuard sc_cfg{rime};
      if (rime->schema_open(sid.c_str(), &sc_cfg.cfg)) {
        sc_cfg.open = true;
        int bps = 0;
        if (rime->config_get_int(&sc_cfg.cfg, "menu/page_size", &bps) &&
            bps > 0) {
          baseline_schema_page_sizes[sid] = bps;
        } else {
          baseline_schema_page_sizes[sid] = std::nullopt;
        }
      }
    }
  }

  auto backup_display_for = [](const SettingsTransactionResult& r) {
    return !r.backup_file.empty() ? r.backup_file.wstring()
                                  : r.backup_dir.wstring();
  };
  auto record_recovery = [&](const ConfigTarget& rec_target,
                             const std::wstring& bak_path) {
    for (auto& existing : out.recovery_targets) {
      if (existing.target == rec_target) {
        if (existing.backup_path.empty() && !bak_path.empty()) {
          existing.backup_path = bak_path;
        }
        return;
      }
    }
    out.recovery_targets.push_back({rec_target, bak_path});
  };
  auto verify_default_rollback = [&](RimeApi* r, std::string* err) {
    if (!VerifyDeployedSwitcherState(r, baseline_plan, err))
      return false;
    std::set<std::string> skip_schemas;
    for (const auto& rec : out.recovery_targets) {
      if (rec.target.kind == ConfigTargetKind::kSchema &&
          !rec.target.schema_id.empty()) {
        skip_schemas.insert(rec.target.schema_id);
      }
    }
    return VerifyBaselineSchemasPageSizes(r, baseline_schema_page_sizes,
                                          skip_schemas, err);
  };

  bool step1_committed = false;
  SettingsTransactionResult step1_res;
  if (plan.changed) {
    SettingsTransactionRequest tx_req;
    tx_req.user_dir = request.user_dir;
    tx_req.shared_dir = request.shared_dir;
    tx_req.target = target;
    tx_req.expected_snapshot = pre_snap;
    tx_req.expected_sha256 = orig_sha;
    tx_req.proposed_bytes = plan.proposed_yaml;
    // H9: Re-verify switcher snapshot, dependency fingerprint (including
    // stage8_expand_keys and page_size_overrides), AND hotkey-vs-stage8
    // conflict rules inside lock.
    tx_req.pre_publish_verify = [&request, &current, rime, levers](
                                    std::string* out_err) -> bool {
      if (!IsSafeDirectoryNoReparse(request.user_dir)) {
        if (out_err)
          *out_err = "User directory failed no-reparse check in lock";
        return false;
      }
      const SwitcherSnapshot locked = ReadSwitcherSettings(
          rime, levers, request.user_dir, request.shared_dir);
      if (!locked.ok ||
          !FileHashSnapshotsEqual(locked.default_custom_snapshot,
                                  current.default_custom_snapshot) ||
          locked.default_custom_sha256 != current.default_custom_sha256 ||
          locked.dependency_fingerprint != current.dependency_fingerprint ||
          locked.stage8_expand_keys != current.stage8_expand_keys) {
        if (out_err)
          *out_err = "Switcher configuration or Stage 8 expand_key dependencies "
                     "changed inside maintenance lock";
        return false;
      }
      if (request.changes.update_hotkeys || request.changes.update_schema_list) {
        std::set<std::string> active_set;
        if (request.changes.update_schema_list) {
          active_set.insert(request.changes.enabled_schema_ids.begin(),
                            request.changes.enabled_schema_ids.end());
        } else {
          active_set.insert(locked.enabled_schema_ids.begin(),
                            locked.enabled_schema_ids.end());
        }
        std::map<std::string, std::vector<std::string>> rel_s8;
        for (const auto& [k, sids] : locked.stage8_expand_keys) {
          for (const auto& sid : sids) {
            if (active_set.count(sid) > 0)
              rel_s8[k].push_back(sid);
          }
        }
        const std::vector<std::string>& eff_hk =
            request.changes.update_hotkeys ? request.changes.hotkeys
                                           : locked.hotkeys;
        if (request.changes.update_hotkeys || !eff_hk.empty()) {
          std::string hk_code;
          std::string hk_diag;
          if (!ValidateSwitcherHotkeyList(eff_hk, rel_s8, &hk_code, &hk_diag)) {
            if (out_err)
              *out_err = (hk_code.empty() ? "key_conflict" : hk_code) + ": " +
                         hk_diag;
            return false;
          }
        }
      }
      return true;
    };
    tx_req.verify_deployed = [&plan](RimeApi* r, std::string* err) {
      return VerifyDeployedSwitcherState(r, plan, err);
    };
    tx_req.verify_rollback = [&baseline_plan](RimeApi* r, std::string* err) {
      return VerifyDeployedSwitcherState(r, baseline_plan, err);
    };

    step1_res = ExecuteSettingsTransaction(tx_req, rime, hooks);
    out.code = step1_res.code;
    out.phase = step1_res.phase;
    out.diagnostic = step1_res.diagnostic;
    out.backup_dir = step1_res.backup_dir;
    out.backup_file = step1_res.backup_file;
    out.final_snapshot_matches_published =
        step1_res.final_snapshot_matches_published;
    out.rolled_back = step1_res.rolled_back;
    out.recovery_required = step1_res.recovery_required;
    out.reload_pending = step1_res.reload_pending;
    out.reload_failed = step1_res.reload_failed;
    if (!step1_res.Succeeded()) {
      if (step1_res.recovery_required) {
        record_recovery(target, backup_display_for(step1_res));
      } else if (step1_res.final_snapshot_matches_published) {
        out.refreshed_snapshot = ReadSwitcherSettings(
            rime, levers, request.user_dir, request.shared_dir);
      }
      return out;
    }
    step1_committed = true;
  }

  // Step B: Execute opted-in <schema>.custom.yaml updates through checked
  // SettingsDeployment transactions; compensate-roll back on failure.
  struct CommittedSchemaEdit {
    const PlannedSchemaPageSizeEdit* edit = nullptr;
    SettingsTransactionResult tx_res;
  };
  std::vector<CommittedSchemaEdit> committed_schemas;

  auto compensate_all = [&](std::string* out_comp_err) -> bool {
    SettingsDeploymentHooks rb_hooks = hooks;
    rb_hooks.faults.fail_deploy = false;
    rb_hooks.faults.fail_publish = false;
    rb_hooks.faults.fail_staging_write = false;
    rb_hooks.faults.fail_backup_create = false;
    bool all_ok = true;
    for (auto rit = committed_schemas.rbegin(); rit != committed_schemas.rend();
         ++rit) {
      const auto* e = rit->edit;
      if (!rit->tx_res.final_snapshot_matches_published) {
        all_ok = false;
        const std::string msg =
            e->schema_id + ".custom.yaml was modified externally after publish; "
                           "skipped compensating rollback";
        if (out_comp_err) {
          if (!out_comp_err->empty())
            *out_comp_err += "; ";
          *out_comp_err += msg;
        }
        record_recovery(e->target, backup_display_for(rit->tx_res));
        continue;
      }
      if (e->orig_snap.state == weasel::FileHashState::kAbsent) {
        std::string err;
        if (!CompensateRestoreAbsentSchemaTarget(
                request.user_dir, request.shared_dir, e->schema_id,
                rit->tx_res.backup_dir, rit->tx_res.published_snapshot,
                rit->tx_res.published_sha256, e->baseline_eff_ps,
                e->baseline_explicit_int, rb_hooks, rime, &err)) {
          all_ok = false;
          if (out_comp_err) {
            if (!out_comp_err->empty())
              *out_comp_err += "; ";
            *out_comp_err += err;
          }
          record_recovery(e->target, backup_display_for(rit->tx_res));
        }
      } else {
        SettingsTransactionRequest rb_req;
        rb_req.user_dir = request.user_dir;
        rb_req.shared_dir = request.shared_dir;
        rb_req.target = e->target;
        rb_req.expected_snapshot = rit->tx_res.published_snapshot;
        rb_req.expected_sha256 = rit->tx_res.published_sha256;
        rb_req.proposed_bytes = e->orig_bytes;
        rb_req.skip_unresolved_batch_check = true;
        rb_req.verify_deployed = [e](RimeApi* r, std::string* err) {
          return VerifySchemaPageSizeState(r, e->schema_id, e->baseline_eff_ps,
                                           e->baseline_explicit_int, err);
        };
        const auto rb_res = ExecuteSettingsTransaction(rb_req, rime, rb_hooks);
        if (!rb_res.Succeeded() || !rb_res.final_snapshot_matches_published) {
          all_ok = false;
          if (out_comp_err) {
            if (!out_comp_err->empty())
              *out_comp_err += "; ";
            *out_comp_err +=
                !rb_res.diagnostic.empty()
                    ? rb_res.diagnostic
                    : "compensating rollback target was modified externally "
                      "after publish";
            if (!rb_res.backup_file.empty()) {
              *out_comp_err +=
                  " (compensation_backup=" +
                  ConfigurationCoordinator::WideToUtf8(
                      rb_res.backup_file.wstring()) +
                  ")";
            }
          }
          const std::wstring orig_bak = backup_display_for(rit->tx_res);
          record_recovery(e->target, !orig_bak.empty()
                                         ? orig_bak
                                         : rb_res.backup_file.wstring());
        }
      }
    }
    if (step1_committed) {
      if (!step1_res.final_snapshot_matches_published) {
        all_ok = false;
        const std::string msg =
            "default.custom.yaml was modified externally after publish; skipped "
            "compensating rollback";
        if (out_comp_err) {
          if (!out_comp_err->empty())
            *out_comp_err += "; ";
          *out_comp_err += msg;
        }
        record_recovery(target, backup_display_for(step1_res));
      } else if (pre_snap.state == weasel::FileHashState::kAbsent) {
        std::string err;
        if (!CompensateRestoreAbsentTarget(
                request.user_dir, request.shared_dir, target,
                step1_res.backup_dir, step1_res.published_snapshot,
                step1_res.published_sha256, verify_default_rollback, rb_hooks,
                rime, &err)) {
          all_ok = false;
          if (out_comp_err) {
            if (!out_comp_err->empty())
              *out_comp_err += "; ";
            *out_comp_err += err;
          }
          record_recovery(target, backup_display_for(step1_res));
        }
      } else {
        SettingsTransactionRequest rb_req;
        rb_req.user_dir = request.user_dir;
        rb_req.shared_dir = request.shared_dir;
        rb_req.target = target;
        rb_req.expected_snapshot = step1_res.published_snapshot;
        rb_req.expected_sha256 = step1_res.published_sha256;
        rb_req.proposed_bytes = orig_bytes;
        rb_req.skip_unresolved_batch_check = true;
        rb_req.verify_deployed = verify_default_rollback;
        const auto rb_res = ExecuteSettingsTransaction(rb_req, rime, rb_hooks);
        if (!rb_res.Succeeded() || !rb_res.final_snapshot_matches_published) {
          all_ok = false;
          if (out_comp_err) {
            if (!out_comp_err->empty())
              *out_comp_err += "; ";
            *out_comp_err +=
                !rb_res.diagnostic.empty()
                    ? rb_res.diagnostic
                    : "compensating rollback target was modified externally "
                      "after publish";
            if (!rb_res.backup_file.empty()) {
              *out_comp_err +=
                  " (compensation_backup=" +
                  ConfigurationCoordinator::WideToUtf8(
                      rb_res.backup_file.wstring()) +
                  ")";
            }
          }
          const std::wstring orig_bak = backup_display_for(step1_res);
          record_recovery(target, !orig_bak.empty()
                                      ? orig_bak
                                      : rb_res.backup_file.wstring());
        }
      }
    }
    return all_ok;
  };

  for (const auto& edit : planned_schema_edits) {
    SettingsTransactionRequest sc_req;
    sc_req.user_dir = request.user_dir;
    sc_req.shared_dir = request.shared_dir;
    sc_req.target = edit.target;
    sc_req.expected_snapshot = edit.orig_snap;
    sc_req.expected_sha256 = edit.orig_sha;
    sc_req.proposed_bytes = edit.proposed_yaml;
    sc_req.verify_deployed = [&edit](RimeApi* r, std::string* err) {
      return VerifySchemaPageSizeState(r, edit.schema_id,
                                       edit.expected_page_size,
                                       edit.expect_explicit_int, err);
    };
    sc_req.verify_rollback = [&edit](RimeApi* r, std::string* err) {
      return VerifySchemaPageSizeState(r, edit.schema_id, edit.baseline_eff_ps,
                                       edit.baseline_explicit_int, err);
    };
    const SettingsTransactionResult sc_res =
        ExecuteSettingsTransaction(sc_req, rime, hooks);
    out.reload_pending = out.reload_pending || sc_res.reload_pending;
    out.reload_failed = out.reload_failed || sc_res.reload_failed;
    if (out.backup_dir.empty())
      out.backup_dir = sc_res.backup_dir;
    if (out.backup_file.empty())
      out.backup_file = sc_res.backup_file;

    if (!sc_res.Succeeded()) {
      out.phase = sc_res.phase;
      out.diagnostic = edit.schema_id + ".custom.yaml: " + sc_res.diagnostic;
      if (sc_res.recovery_required) {
        out.code = ConfigTransactionCode::kRecoveryRequired;
        out.recovery_required = true;
        out.backup_dir = sc_res.backup_dir;
        out.backup_file = sc_res.backup_file;
        record_recovery(edit.target, backup_display_for(sc_res));
        std::string comp_err;
        if (compensate_all(&comp_err)) {
          if (!committed_schemas.empty() || step1_committed) {
            out.rolled_back = true;
          }
        } else {
          out.diagnostic += "; compensation failed: " + comp_err;
        }
        return out;
      }
      std::string comp_err;
      if (!compensate_all(&comp_err)) {
        out.code = ConfigTransactionCode::kRecoveryRequired;
        out.recovery_required = true;
        out.diagnostic += "; compensation failed: " + comp_err;
        return out;
      }
      out.code = sc_res.code;
      out.rolled_back = true;
      out.refreshed_snapshot = ReadSwitcherSettings(
          rime, levers, request.user_dir, request.shared_dir);
      return out;
    }

    out.final_snapshot_matches_published =
        out.final_snapshot_matches_published &&
        sc_res.final_snapshot_matches_published;
    out.synced_page_size_schemas.push_back(edit.schema_id);
    committed_schemas.push_back({&edit, sc_res});
  }

  if (!step1_committed) {
    out.code = out.reload_failed
                   ? ConfigTransactionCode::kReloadFailed
                   : (out.reload_pending
                          ? ConfigTransactionCode::kSavedPendingReload
                          : ConfigTransactionCode::kOk);
    out.phase = "complete";
  } else if (out.reload_failed) {
    out.code = ConfigTransactionCode::kReloadFailed;
  } else if (out.reload_pending) {
    out.code = ConfigTransactionCode::kSavedPendingReload;
  }

  if (!out.recovery_required && out.final_snapshot_matches_published) {
    out.refreshed_snapshot = ReadSwitcherSettings(rime, levers, request.user_dir,
                                                  request.shared_dir);
    if (step1_committed && step1_res.Succeeded() && out.refreshed_snapshot.ok &&
        (!FileHashSnapshotsEqual(
             out.refreshed_snapshot.default_custom_snapshot,
             step1_res.published_snapshot) ||
         out.refreshed_snapshot.default_custom_sha256 !=
             step1_res.published_sha256)) {
      out.final_snapshot_matches_published = false;
      if (!out.diagnostic.empty())
        out.diagnostic += "; ";
      out.diagnostic +=
          "Target file was modified externally after publish; reload required "
          "before further edits";
    }
  }
  return out;
}

WorkspaceRedeployResult ExecuteWorkspaceRedeploy(
    const std::filesystem::path& user_dir,
    const std::filesystem::path& shared_dir,
    RimeApi* rime,
    const SettingsDeploymentHooks& hooks) {
  WorkspaceRedeployResult res;
  res.phase = "validate";

  if (!IsSafeDirectoryNoReparse(user_dir)) {
    res.code = ConfigTransactionCode::kValidationFailed;
    res.diagnostic = "Hare user directory is missing or unsafe";
    return res;
  }
  if (hooks.check_user_dir_unchanged && !hooks.check_user_dir_unchanged()) {
    res.code = ConfigTransactionCode::kConflict;
    res.diagnostic = "Bound Hare user directory drifted externally";
    return res;
  }
  if (!rime || !RIME_PROVIDED(rime, deploy_config_file) ||
      !RIME_PROVIDED(rime, run_task) || !RIME_PROVIDED(rime, config_open) ||
      !RIME_PROVIDED(rime, config_close)) {
    res.code = ConfigTransactionCode::kDeployFailed;
    res.diagnostic = "Required Rime deployment APIs unavailable";
    return res;
  }

  std::string base_col;
  if (HasProtectedBaseFileCollision(user_dir, shared_dir,
                                    ConfigTargetKind::kDefault,
                                    /*workspace_update=*/true, &base_col)) {
    res.code = ConfigTransactionCode::kBaseFileConflict;
    res.diagnostic = base_col;
    return res;
  }

  res.phase = "maintenance";
  ImportMaintenanceGuard maint(hooks.maintenance);
  const MaintenanceAcquireStatus st = maint.Acquire();
  if (st == MaintenanceAcquireStatus::kBusy) {
    res.code = ConfigTransactionCode::kBusy;
    res.diagnostic = "Another deployment owns maintenance";
    return res;
  }
  if (st == MaintenanceAcquireStatus::kServerUnreachable) {
    res.code = ConfigTransactionCode::kMaintenanceFailed;
    res.diagnostic = "HareServer is running but unreachable";
    return res;
  }

  auto release_maint_on_error = [&]() {
    if (!maint.Release()) {
      res.reload_failed = true;
      if (!res.diagnostic.empty())
        res.diagnostic += "; ";
      res.diagnostic += "HareServer EndMaintenance failed";
    }
  };

  res.phase = "deploy";
  if (hooks.faults.fail_deploy) {
    res.code = ConfigTransactionCode::kDeployFailed;
    res.diagnostic = "Injected workspace redeploy failure";
    release_maint_on_error();
    return res;
  }

  if (!rime->deploy_config_file("default.yaml", "config_version")) {
    res.code = ConfigTransactionCode::kDeployFailed;
    res.diagnostic = "deploy_config_file(default.yaml) failed";
    release_maint_on_error();
    return res;
  }
  if (!rime->run_task("workspace_update")) {
    res.code = ConfigTransactionCode::kDeployFailed;
    res.diagnostic = "workspace_update failed";
    release_maint_on_error();
    return res;
  }
  const bool has_weasel_yaml =
      std::filesystem::exists(shared_dir / L"weasel.yaml") ||
      std::filesystem::exists(user_dir / L"weasel.yaml");
  if (has_weasel_yaml) {
    if (!rime->deploy_config_file("weasel.yaml", "config_version")) {
      res.code = ConfigTransactionCode::kDeployFailed;
      res.diagnostic = "deploy_config_file(weasel.yaml) failed";
      release_maint_on_error();
      return res;
    }
  }

  // M5: Strengthen post-deploy verification — check compiled build artifacts
  // exist, default/weasel configs open cleanly, and every available enabled
  // schema in schema_list has a compiled build artifact and opens via
  // schema_open!
  res.phase = "verify";
  {
    const auto def_build = user_dir / L"build" / L"default.yaml";
    std::string def_build_bytes;
    if (ReadTargetFileSnapshot(def_build, &def_build_bytes, nullptr,
                               1024u * 1024u)
                .state != weasel::FileHashState::kPresent ||
        def_build_bytes.empty()) {
      res.code = ConfigTransactionCode::kDeployFailed;
      res.diagnostic = "Compiled build/default.yaml artifact missing or empty";
      release_maint_on_error();
      return res;
    }
    RimeConfigGuard def_cfg{rime};
    if (!rime->config_open("default", &def_cfg.cfg)) {
      res.code = ConfigTransactionCode::kDeployFailed;
      res.diagnostic = "Deployed default config is unreadable";
      release_maint_on_error();
      return res;
    }
    def_cfg.open = true;
    const auto schemas = ReadSchemaListFromConfig(rime, &def_cfg.cfg);
    res.enabled_schema_count = schemas.size();
    for (const auto& sid : schemas) {
      std::filesystem::path src;
      if (!LocateVerifiedSourceSchemaFile(user_dir, shared_dir, sid, &src))
        continue;
      std::wstring wsid;
      for (unsigned char c : sid)
        wsid.push_back(static_cast<wchar_t>(c));
      const auto sc_build = user_dir / L"build" / (wsid + L".schema.yaml");
      if (ReadTargetFileSnapshot(sc_build, nullptr, nullptr, 1024u * 1024u)
              .state != weasel::FileHashState::kPresent) {
        res.code = ConfigTransactionCode::kDeployFailed;
        res.diagnostic = "Compiled build artifact missing for schema: " + sid;
        release_maint_on_error();
        return res;
      }
      if (RIME_PROVIDED(rime, schema_open)) {
        RimeConfigGuard sc_cfg{rime};
        if (!rime->schema_open(sid.c_str(), &sc_cfg.cfg)) {
          res.code = ConfigTransactionCode::kDeployFailed;
          res.diagnostic = "Deployed schema unreadable after redeploy: " + sid;
          release_maint_on_error();
          return res;
        }
        sc_cfg.open = true;
      }
    }
    if (has_weasel_yaml) {
      const auto wsl_build = user_dir / L"build" / L"weasel.yaml";
      if (ReadTargetFileSnapshot(wsl_build, nullptr, nullptr, 1024u * 1024u)
              .state != weasel::FileHashState::kPresent) {
        res.code = ConfigTransactionCode::kDeployFailed;
        res.diagnostic = "Compiled build/weasel.yaml artifact missing";
        release_maint_on_error();
        return res;
      }
      RimeConfigGuard wsl_cfg{rime};
      if (!rime->config_open("weasel", &wsl_cfg.cfg)) {
        res.code = ConfigTransactionCode::kDeployFailed;
        res.diagnostic = "Deployed weasel config is unreadable";
        release_maint_on_error();
        return res;
      }
      wsl_cfg.open = true;
    }
  }

  res.phase = "resume";
  res.reload_pending = maint.IsReloadPending();
  const bool release_ok = maint.Release();
  if (!release_ok) {
    res.code = ConfigTransactionCode::kReloadFailed;
    res.reload_failed = true;
    res.diagnostic =
        "Workspace redeployed, but notifying HareServer to end maintenance failed";
    return res;
  }

  res.code = res.reload_pending ? ConfigTransactionCode::kSavedPendingReload
                                : ConfigTransactionCode::kOk;
  return res;
}

}  // namespace hare
