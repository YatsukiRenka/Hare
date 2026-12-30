// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SwitcherSettings.h"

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
      bool detected_s8_from_rime = false;
      RimeConfigGuard sc_cfg{rime};
      if (rime->schema_open(sc.schema_id.c_str(), &sc_cfg.cfg)) {
        sc_cfg.open = true;

        if (sc.selected) {
          int sc_ps = 0;
          if (RIME_PROVIDED(rime, config_get_int) &&
              rime->config_get_int(&sc_cfg.cfg, "menu/page_size", &sc_ps) &&
              sc_ps > 0 && sc_ps != snap.global_page_size) {
            sc.effective_page_size = sc_ps;
          }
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

      if (!detected_s8_from_rime) {
        // Fallback for an available-but-not-yet-deployed (or uncompiled custom)
        // schema: inspect <schema>.custom.yaml and source <schema>.schema.yaml
        // directly so enabling it catches Stage 8 expand_key collisions before
        // commit (M4).
        std::string custom_bytes;
        const auto csnap = ReadTargetFileSnapshot(
            ResolveConfigTargetPath(user_dir,
                                    {ConfigTargetKind::kSchema, sc.schema_id}),
            &custom_bytes, nullptr);
        std::string src_bytes;
        std::filesystem::path src_path;
        if (LocateVerifiedSourceSchemaFile(user_dir, shared_dir, sc.schema_id,
                                           &src_path)) {
          ReadTargetFileSnapshot(src_path, &src_bytes, nullptr, 1024u * 1024u);
        }
        const bool has_s8_in_custom =
            csnap.state == weasel::FileHashState::kPresent &&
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
          weasel::SkinYamlLimits parse_lim;
          parse_lim.max_bytes = 1024u * 1024u;
          parse_lim.max_depth = 32;
          parse_lim.max_scalars = 16384;
          parse_lim.reject_duplicate_keys = false;
          parse_lim.reject_aliases = false;
          parse_lim.reject_tags = false;
          parse_lim.reject_merge_keys = false;
          parse_lim.require_single_document = false;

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

          if (csnap.state == weasel::FileHashState::kPresent) {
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
  if (!plan.changed) {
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

  SettingsTransactionRequest tx_req;
  tx_req.user_dir = request.user_dir;
  tx_req.shared_dir = request.shared_dir;
  tx_req.target = target;
  tx_req.expected_snapshot = pre_snap;
  tx_req.expected_sha256 = orig_sha;
  tx_req.proposed_bytes = plan.proposed_yaml;
  // H9: Re-verify switcher snapshot, dependency fingerprint (including
  // stage8_expand_keys), AND hotkey-vs-stage8 conflict rules inside lock.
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

  const SettingsTransactionResult tx_res =
      ExecuteSettingsTransaction(tx_req, rime, hooks);
  out.code = tx_res.code;
  out.phase = tx_res.phase;
  out.diagnostic = tx_res.diagnostic;
  out.backup_dir = tx_res.backup_dir;
  out.backup_file = tx_res.backup_file;
  out.final_snapshot_matches_published = tx_res.final_snapshot_matches_published;
  out.rolled_back = tx_res.rolled_back;
  out.recovery_required = tx_res.recovery_required;
  out.reload_pending = tx_res.reload_pending;
  out.reload_failed = tx_res.reload_failed;

  if (!tx_res.recovery_required && tx_res.final_snapshot_matches_published) {
    out.refreshed_snapshot = ReadSwitcherSettings(rime, levers, request.user_dir,
                                                  request.shared_dir);
    if (tx_res.Succeeded() && out.refreshed_snapshot.ok &&
        (!FileHashSnapshotsEqual(
             out.refreshed_snapshot.default_custom_snapshot,
             tx_res.final_snapshot) ||
         out.refreshed_snapshot.default_custom_sha256 != tx_res.final_sha256)) {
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
