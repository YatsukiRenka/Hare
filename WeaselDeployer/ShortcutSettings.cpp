// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "ShortcutSettings.h"

#include "ConfigurationPanel.h"
#include "SwitcherSettings.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <set>
#include <sstream>
#include <utility>

namespace hare {

namespace {

namespace fs = std::filesystem;

struct ScopedRimeConfig {
  RimeApi* rime = nullptr;
  RimeConfig cfg = {nullptr};
  bool open = false;
  ~ScopedRimeConfig() {
    if (open && rime && RIME_PROVIDED(rime, config_close)) {
      rime->config_close(&cfg);
    }
  }
};

struct ScopedRimeIter {
  RimeApi* rime = nullptr;
  RimeConfigIterator iter = {nullptr};
  bool active = false;
  ~ScopedRimeIter() {
    if (active && rime && RIME_PROVIDED(rime, config_end)) {
      rime->config_end(&iter);
    }
  }
};

static const char* const kActionKeyNames[] = {
    "send", "send_sequence", "toggle", "set_option", "unset_option", "select",
};

static const char* const kPrimaryAsciiSwitchKeys[] = {
    "Shift_L", "Shift_R", "Control_L", "Control_R", "Caps_Lock", "Eisu_toggle",
};

static const char* const kAdvancedAsciiSwitchKeys[] = {
    "Alt_L", "Alt_R", "Super_L", "Super_R",
};

static const char* const kSelectorLayouts[] = {
    "", "linear", "vertical", "vertical/linear",
};

static const char* const kNavigatorLayouts[] = {
    "", "vertical",
};

std::string SelectorConfigPath(std::string_view layout) {
  if (layout.empty())
    return "selector/bindings";
  return "selector/" + std::string(layout) + "/bindings";
}

std::string NavigatorConfigPath(std::string_view layout) {
  if (layout.empty())
    return "navigator/bindings";
  return "navigator/" + std::string(layout) + "/bindings";
}

std::string ProcessorMapConfigPath(std::string_view processor,
                                   std::string_view layout) {
  if (processor == "selector")
    return SelectorConfigPath(layout);
  if (processor == "navigator")
    return NavigatorConfigPath(layout);
  if (processor == "editor")
    return "editor/bindings";
  if (processor == "chord_composer")
    return "chord_composer/bindings";
  if (processor == "ascii_composer")
    return "ascii_composer/bindings";
  return {};
}

uint64_t Fnv1a64(uint64_t seed, std::string_view s) {
  uint64_t h = seed;
  for (unsigned char c : s) {
    h ^= static_cast<uint64_t>(c);
    h *= 1099511628211ULL;
  }
  return h;
}

std::string ReadConfigStringFull(RimeApi* rime,
                                 RimeConfig* cfg,
                                 const char* path) {
  if (!rime || !cfg || !path)
    return {};
  if (RIME_PROVIDED(rime, config_get_cstring)) {
    const char* s = rime->config_get_cstring(cfg, path);
    if (s)
      return std::string(s);
    return {};
  }
  if (RIME_PROVIDED(rime, config_get_string)) {
    char buf[2048] = {};
    if (rime->config_get_string(cfg, path, buf, sizeof(buf) - 1u)) {
      return std::string(buf);
    }
  }
  return {};
}

bool ReadConfigBoolOptional(RimeApi* rime,
                            RimeConfig* cfg,
                            const char* path,
                            bool* out) {
  if (!rime || !cfg || !path || !out || !RIME_PROVIDED(rime, config_get_bool))
    return false;
  Bool v = False;
  if (!rime->config_get_bool(cfg, path, &v))
    return false;
  *out = (v != False);
  return true;
}

std::vector<std::string> ReadConfigStringSeq(RimeApi* rime,
                                             RimeConfig* cfg,
                                             const char* path,
                                             size_t limit,
                                             bool* out_truncated = nullptr) {
  std::vector<std::string> out;
  if (out_truncated)
    *out_truncated = false;
  if (!rime || !cfg || !path || !RIME_PROVIDED(rime, config_begin_list) ||
      !RIME_PROVIDED(rime, config_next) || !RIME_PROVIDED(rime, config_end)) {
    return out;
  }
  ScopedRimeIter it{rime};
  if (!rime->config_begin_list(&it.iter, cfg, path))
    return out;
  it.active = true;
  while (rime->config_next(&it.iter)) {
    if (out.size() >= limit) {
      if (out_truncated)
        *out_truncated = true;
      break;
    }
    out.push_back(ReadConfigStringFull(rime, cfg, it.iter.path));
  }
  return out;
}

std::vector<std::pair<std::string, std::string>> ReadConfigStringMap(
    RimeApi* rime,
    RimeConfig* cfg,
    const char* path) {
  std::vector<std::pair<std::string, std::string>> out;
  if (!rime || !cfg || !path || !RIME_PROVIDED(rime, config_begin_map) ||
      !RIME_PROVIDED(rime, config_next) || !RIME_PROVIDED(rime, config_end)) {
    return out;
  }
  ScopedRimeIter it{rime};
  if (!rime->config_begin_map(&it.iter, cfg, path))
    return out;
  it.active = true;
  while (rime->config_next(&it.iter)) {
    if (!it.iter.key || !it.iter.path)
      continue;
    out.emplace_back(std::string(it.iter.key),
                     ReadConfigStringFull(rime, cfg, it.iter.path));
  }
  return out;
}

std::vector<std::string> ReadConfigMapKeys(RimeApi* rime,
                                           RimeConfig* cfg,
                                           const char* path) {
  std::vector<std::string> out;
  if (!rime || !cfg || !path || !RIME_PROVIDED(rime, config_begin_map) ||
      !RIME_PROVIDED(rime, config_next) || !RIME_PROVIDED(rime, config_end)) {
    return out;
  }
  ScopedRimeIter it{rime};
  if (!rime->config_begin_map(&it.iter, cfg, path))
    return out;
  it.active = true;
  while (rime->config_next(&it.iter)) {
    if (it.iter.key)
      out.emplace_back(it.iter.key);
  }
  return out;
}

std::string DedentContinuationLinesLocal(std::string_view text,
                                         size_t base_indent) {
  std::string out;
  size_t pos = 0;
  bool first = true;
  while (pos < text.size()) {
    const size_t nl = text.find('\n', pos);
    const size_t end = (nl == std::string_view::npos) ? text.size() : nl;
    size_t trim = end;
    if (trim > pos && text[trim - 1] == '\r')
      --trim;
    const std::string_view line = text.substr(pos, trim - pos);
    if (!first)
      out.push_back('\n');
    if (first) {
      out.append(line.data(), line.size());
    } else {
      size_t sp = 0;
      while (sp < line.size() && sp < base_indent && line[sp] == ' ')
        ++sp;
      out.append(line.data() + sp, line.size() - sp);
    }
    first = false;
    if (nl == std::string_view::npos)
      break;
    pos = nl + 1u;
  }
  return out;
}

std::string SliceYamlNodeRaw(const std::string& bytes,
                             const std::vector<weasel::SkinYamlEvent>& events,
                             const weasel::SkinYamlNode& node) {
  const size_t s = node.span.start_byte;
  const size_t e = FindYamlNodeLastContentEndByte(events, node);
  if (s > e || e > bytes.size())
    return {};
  size_t ls = s;
  const size_t bom = DetectYamlUtf8Bom(bytes);
  while (ls > bom && bytes[ls - 1] != '\n')
    --ls;
  const size_t base_indent = s - ls;
  return DedentContinuationLinesLocal(
      std::string_view(bytes.data() + s, e - s), base_indent);
}

weasel::SkinYamlLimits MakeSourceYamlLimits() {
  weasel::SkinYamlLimits lim;
  lim.max_bytes = kShortcutMaxSourceBytes;
  lim.max_depth = 32;
  lim.max_scalars = 16384;
  lim.reject_duplicate_keys = false;
  lim.reject_aliases = false;
  lim.reject_tags = false;
  lim.reject_merge_keys = false;
  lim.require_single_document = false;
  return lim;
}

std::string SerializeRimeConfigNodeCanonical(RimeApi* rime,
                                             RimeConfig* cfg,
                                             const char* path,
                                             int depth = 0) {
  if (!rime || !cfg || !path || depth > 16)
    return "null";
  auto escape_str = [](std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2u);
    out.push_back('"');
    for (char c : s) {
      if (c == '\\' || c == '"')
        out.push_back('\\');
      out.push_back(c);
    }
    out.push_back('"');
    return out;
  };
  if (RIME_PROVIDED(rime, config_begin_map) &&
      RIME_PROVIDED(rime, config_next) && RIME_PROVIDED(rime, config_end)) {
    ScopedRimeIter mit{rime};
    if (rime->config_begin_map(&mit.iter, cfg, path)) {
      mit.active = true;
      std::vector<std::pair<std::string, std::string>> entries;
      while (rime->config_next(&mit.iter)) {
        if (!mit.iter.key || !mit.iter.path)
          continue;
        entries.emplace_back(
            std::string(mit.iter.key),
            SerializeRimeConfigNodeCanonical(rime, cfg, mit.iter.path,
                                             depth + 1));
      }
      std::sort(entries.begin(), entries.end(),
                [](const auto& a, const auto& b) { return a.first < b.first; });
      std::string out = "{";
      for (size_t i = 0; i < entries.size(); ++i) {
        if (i > 0)
          out.push_back(',');
        out += escape_str(entries[i].first) + "=" + entries[i].second;
      }
      out.push_back('}');
      return out;
    }
  }
  if (RIME_PROVIDED(rime, config_begin_list) &&
      RIME_PROVIDED(rime, config_next) && RIME_PROVIDED(rime, config_end)) {
    ScopedRimeIter lit{rime};
    if (rime->config_begin_list(&lit.iter, cfg, path)) {
      lit.active = true;
      std::string out = "[";
      bool first = true;
      while (rime->config_next(&lit.iter)) {
        if (!lit.iter.path)
          continue;
        if (!first)
          out.push_back(',');
        out += SerializeRimeConfigNodeCanonical(rime, cfg, lit.iter.path,
                                                depth + 1);
        first = false;
      }
      out.push_back(']');
      return out;
    }
  }
  const std::string val = ReadConfigStringFull(rime, cfg, path);
  if (val.empty()) {
    const char* raw_c = RIME_PROVIDED(rime, config_get_cstring)
                            ? rime->config_get_cstring(cfg, path)
                            : nullptr;
    if (!raw_c)
      return "null";
  }
  return escape_str(val);
}

std::string EnsureOpaqueCanonical(const ShortcutBindingItem& item) {
  if (!item.opaque_canonical.empty())
    return item.opaque_canonical;
  if (item.raw_yaml.empty())
    return {};
  weasel::SkinYamlNode n;
  weasel::SkinYamlError err = weasel::SkinYamlError::kOk;
  if (!weasel::ParseSkinYamlDocument(item.raw_yaml, MakeSourceYamlLimits(), &n,
                                     &err, nullptr)) {
    return {};
  }
  return SerializeSkinYamlNodeCanonical(n, 0);
}

bool LocateVerifiedYamlFile(
    const fs::path& user_dir,
    const fs::path& shared_dir,
    std::string_view rel_name,
    fs::path* out_path,
    std::string* out_bytes,
    std::string* out_sha,
    std::map<fs::path, std::string>* out_dep_hashes = nullptr,
    std::map<std::string, fs::path>* out_resolved_sources = nullptr) {
  if (out_path)
    out_path->clear();
  if (out_bytes)
    out_bytes->clear();
  if (out_sha)
    out_sha->clear();
  if (rel_name.empty() || rel_name.find("..") != std::string_view::npos ||
      rel_name.find('\\') != std::string_view::npos ||
      rel_name.find(':') != std::string_view::npos) {
    return false;
  }
  const std::wstring wname =
      ConfigurationCoordinator::Utf8ToWide(std::string(rel_name));
  const fs::path candidates[2] = {user_dir / wname, shared_dir / wname};
  for (size_t i = 0; i < 2; ++i) {
    if (candidates[i].empty())
      continue;
    if (i == 0 && user_dir.empty())
      continue;
    if (i == 1 && shared_dir.empty())
      continue;
    std::string bytes;
    std::string sha;
    const auto snap = ReadTargetFileSnapshot(candidates[i], &bytes, &sha,
                                             kShortcutMaxSourceBytes);
    if (snap.state == weasel::FileHashState::kPresent) {
      if (out_dep_hashes)
        (*out_dep_hashes)[candidates[i]] = sha;
      if (out_resolved_sources)
        (*out_resolved_sources)[std::string(rel_name)] = candidates[i];
      if (out_path)
        *out_path = candidates[i];
      if (out_bytes)
        *out_bytes = std::move(bytes);
      if (out_sha)
        *out_sha = std::move(sha);
      return true;
    }
  }
  return false;
}

bool ParseSourceYamlRoot(
    const std::string& bytes,
    weasel::SkinYamlNode* out_root,
    std::vector<weasel::SkinYamlEvent>* out_events = nullptr) {
  if (!out_root)
    return false;
  weasel::SkinYamlError err = weasel::SkinYamlError::kOk;
  if (out_events) {
    if (!weasel::InspectYamlEvents(bytes, MakeSourceYamlLimits(), out_events,
                                   &err, nullptr)) {
      return false;
    }
  }
  return weasel::ParseSkinYamlDocument(bytes, MakeSourceYamlLimits(), out_root,
                                       &err, nullptr) &&
         out_root->kind == weasel::SkinYamlNode::Kind::kMapping;
}

void CollectNonBindingsKeyBinderRawFields(
    const weasel::SkinYamlNode& root,
    const std::string& bytes,
    const std::vector<weasel::SkinYamlEvent>& events,
    bool from_custom_patch,
    std::map<std::string, std::string>* out_fields) {
  if (!out_fields)
    return;
  if (from_custom_patch) {
    const auto* patch = root.Find("patch");
    if (!patch || patch->kind != weasel::SkinYamlNode::Kind::kMapping)
      return;
    for (const auto& [k, v] : patch->map) {
      if (k.rfind("key_binder/", 0) == 0 && k != "key_binder/bindings" &&
          k != "key_binder/bindings/+" && k != "key_binder/import_preset") {
        const std::string raw = SliceYamlNodeRaw(bytes, events, v);
        if (!raw.empty())
          (*out_fields)[k] = raw;
      }
    }
    return;
  }
  const auto* kb = root.Find("key_binder");
  if (!kb || kb->kind != weasel::SkinYamlNode::Kind::kMapping)
    return;
  for (const auto& [k, v] : kb->map) {
    if (k == "bindings" || k == "import_preset")
      continue;
    const std::string raw = SliceYamlNodeRaw(bytes, events, v);
    if (!raw.empty())
      (*out_fields)["key_binder/" + k] = raw;
  }
}

const weasel::SkinYamlNode* LookupYamlNodePath(
    const weasel::SkinYamlNode& root,
    std::string_view slash_path) {
  if (const auto* direct = root.Find(std::string(slash_path)))
    return direct;
  const weasel::SkinYamlNode* cur = &root;
  size_t pos = 0;
  while (cur && pos <= slash_path.size()) {
    const size_t slash = slash_path.find('/', pos);
    const std::string_view seg =
        (slash == std::string_view::npos) ? slash_path.substr(pos)
                                          : slash_path.substr(pos, slash - pos);
    if (cur->kind != weasel::SkinYamlNode::Kind::kMapping)
      return nullptr;
    cur = cur->Find(std::string(seg));
    if (slash == std::string_view::npos)
      break;
    pos = slash + 1u;
  }
  return cur;
}

struct AttributedSourceEntry {
  ShortcutBindingItem item;
  ShortcutOrigin origin = ShortcutOrigin::kUnresolved;
  std::string source_path;
  std::string preset_origin;
  bool in_custom_append = false;
  size_t custom_item_index = 0;
  bool hare_managed = false;
};

// Cycle-safe resolver for `key_binder/bindings` in a source YAML document
// (handles `__patch` fragment lists like `key_bindings:/emacs_editing`).
bool ResolveSourceBindingsNode(
    const fs::path& user_dir,
    const fs::path& shared_dir,
    const std::string& current_file,
    const std::string& source_bytes,
    const std::vector<weasel::SkinYamlEvent>& source_events,
    const weasel::SkinYamlNode& node,
    ShortcutOrigin origin,
    const std::string& preset_hint,
    int depth,
    std::set<std::string>* active_stack,
    std::map<fs::path, std::string>* dep_hashes,
    std::vector<AttributedSourceEntry>* out_entries,
    std::map<std::string, fs::path>* resolved_sources = nullptr) {
  if (depth > kShortcutMaxDependencyDepth || !out_entries)
    return false;
  if (node.kind == weasel::SkinYamlNode::Kind::kSequence) {
    for (const auto& item_n : node.seq) {
      const std::string raw =
          SliceYamlNodeRaw(source_bytes, source_events, item_n);
      ShortcutBindingItem bi;
      ParseShortcutBindingNode(item_n, raw, &bi);
      bi.origin_hint = preset_hint;
      AttributedSourceEntry entry;
      entry.item = std::move(bi);
      entry.origin = origin;
      entry.source_path = current_file;
      entry.preset_origin = preset_hint;
      out_entries->push_back(std::move(entry));
    }
    return true;
  }
  if (node.kind != weasel::SkinYamlNode::Kind::kMapping)
    return false;

  // Handle `__include` / `__patch` fragment lists inside key_binder/bindings.
  auto resolve_ref = [&](const std::string& ref, int next_depth) -> bool {
    const size_t colon = ref.find(":/");
    if (colon == std::string::npos)
      return false;
    std::string ref_file = ref.substr(0, colon);
    if (ref_file.find(".yaml") == std::string::npos) {
      ref_file += ".yaml";
    }
    const std::string ref_path = ref.substr(colon + 2u);
    const std::string guard_key = ref_file + ":/" + ref_path;
    if (active_stack && active_stack->count(guard_key) > 0)
      return false;
    fs::path p;
    std::string bytes;
    if (!LocateVerifiedYamlFile(user_dir, shared_dir, ref_file, &p, &bytes,
                                nullptr, dep_hashes, resolved_sources)) {
      return false;
    }
    weasel::SkinYamlNode ref_root;
    std::vector<weasel::SkinYamlEvent> ref_events;
    if (!ParseSourceYamlRoot(bytes, &ref_root, &ref_events))
      return false;
    const auto* sub = LookupYamlNodePath(ref_root, ref_path);
    if (!sub)
      return false;
    if (active_stack)
      active_stack->insert(guard_key);
    // R5-P1-03: Separate legacy import_preset provenance from schema-local
    // __include/__patch references: keep child_preset_hint empty when resolving
    // schema-local bindings so IsImportedPresetRule stays false while ref_file
    // is still tracked in source_path / dep_hashes / resolved_sources.
    const std::string child_preset_hint =
        preset_hint.empty() ? std::string() : (ref_file + ":/" + ref_path);
    bool ok = false;
    if (sub->kind == weasel::SkinYamlNode::Kind::kMapping) {
      if (const auto* app = sub->Find("__append")) {
        ok = ResolveSourceBindingsNode(user_dir, shared_dir, ref_file, bytes,
                                       ref_events, *app, origin,
                                       child_preset_hint, next_depth,
                                       active_stack, dep_hashes, out_entries,
                                       resolved_sources);
      } else {
        ok = ResolveSourceBindingsNode(user_dir, shared_dir, ref_file, bytes,
                                       ref_events, *sub, origin,
                                       child_preset_hint, next_depth,
                                       active_stack, dep_hashes, out_entries,
                                       resolved_sources);
      }
    } else {
      ok = ResolveSourceBindingsNode(user_dir, shared_dir, ref_file, bytes,
                                     ref_events, *sub, origin,
                                     child_preset_hint, next_depth,
                                     active_stack, dep_hashes, out_entries,
                                     resolved_sources);
    }
    if (active_stack)
      active_stack->erase(guard_key);
    return ok;
  };

  if (const auto* inc = node.Find("__include")) {
    if (inc->kind == weasel::SkinYamlNode::Kind::kScalar) {
      if (!resolve_ref(inc->scalar, depth + 1))
        return false;
    } else {
      return false;
    }
  }
  if (const auto* patch = node.Find("__patch")) {
    if (patch->kind == weasel::SkinYamlNode::Kind::kSequence) {
      for (const auto& pe : patch->seq) {
        if (pe.kind == weasel::SkinYamlNode::Kind::kScalar) {
          if (!resolve_ref(pe.scalar, depth + 1))
            return false;
        } else {
          return false;
        }
      }
    } else if (patch->kind == weasel::SkinYamlNode::Kind::kScalar) {
      if (!resolve_ref(patch->scalar, depth + 1))
        return false;
    } else {
      return false;
    }
  }
  if (const auto* app = node.Find("__append")) {
    if (!ResolveSourceBindingsNode(user_dir, shared_dir, current_file,
                                   source_bytes, source_events, *app, origin,
                                   preset_hint, depth + 1, active_stack,
                                   dep_hashes, out_entries,
                                   resolved_sources)) {
      return false;
    }
  }
  return true;
}

bool IsImportedPresetRule(const ShortcutRule& r, const ConfigTarget& target) {
  if (target.kind != ConfigTargetKind::kSchema)
    return false;
  if (!r.preset_origin.empty())
    return true;
  if (r.origin == ShortcutOrigin::kDefault)
    return true;
  const std::string target_fname =
      CanonicalizeConfigTargetSchemaId(ConfigTargetFilename(target));
  if (!r.source_path.empty() &&
      CanonicalizeConfigTargetSchemaId(r.source_path) != target_fname &&
      r.original_target.kind == ConfigTargetKind::kDefault) {
    return true;
  }
  return false;
}

std::string CanonicalExclusionSourceForRule(const ShortcutRule& r,
                                             const ConfigTarget& target) {
  if (target.kind == ConfigTargetKind::kDefault) {
    return (r.origin == ShortcutOrigin::kUserCustom) ? "custom" : "default";
  }
  if (IsImportedPresetRule(r, target))
    return "default";
  if (r.origin == ShortcutOrigin::kUserCustom)
    return "custom";
  return "schema";
}

std::string NormalizeExclusionBucketLocal(std::string_view src,
                                          const ConfigTarget& target) {
  if (src == "default" || src == "schema" || src == "custom") {
    return std::string(src);
  }
  std::string lower;
  lower.reserve(src.size());
  for (unsigned char ch : src) {
    lower.push_back(static_cast<char>((ch >= 'A' && ch <= 'Z') ? (ch - 'A' + 'a')
                                                               : ch));
  }
  if (lower == "default.yaml" || lower == "default.custom.yaml" ||
      lower.find("key_bindings") != std::string::npos) {
    return "default";
  }
  if (CanonicalizeConfigTargetSchemaId(src) ==
      CanonicalizeConfigTargetSchemaId(ConfigTargetFilename(target))) {
    return "custom";
  }
  if (lower.size() > 5u && lower.substr(lower.size() - 5u) == ".yaml") {
    return (target.kind == ConfigTargetKind::kSchema) ? "schema" : "default";
  }
  return {};
}

// R6-P2-01: Derive effective preset from restored candidate YAML + schema
// source preset rather than stale pre-restore snapshot flags.
std::string ResolveRestoredEffectivePreset(
    const ShortcutSchemaSnapshot& ss,
    const ShortcutBindingFamilyInspection& restored_fam) {
  std::string eff_preset = ss.source_import_preset;
  bool eff_suppressed = ss.source_import_preset_suppressed;
  if (restored_fam.has_import_preset) {
    if (restored_fam.import_preset_is_null) {
      eff_suppressed = true;
      eff_preset.clear();
    } else {
      eff_suppressed = false;
      eff_preset = restored_fam.import_preset_value;
    }
  }
  return eff_suppressed ? std::string() : eff_preset;
}

std::string TrimRawYamlForCompare(std::string_view sv) {
  size_t s = 0;
  while (s < sv.size() && (sv[s] == ' ' || sv[s] == '\t' || sv[s] == '\r' ||
                           sv[s] == '\n')) {
    ++s;
  }
  size_t e = sv.size();
  while (e > s && (sv[e - 1u] == ' ' || sv[e - 1u] == '\t' ||
                   sv[e - 1u] == '\r' || sv[e - 1u] == '\n')) {
    --e;
  }
  return std::string(sv.substr(s, e - s));
}

std::map<std::string, size_t> CountFamilyFileOccurrences(
    const ShortcutBindingFamilyInspection& fam) {
  std::map<std::string, size_t> counts;
  if (fam.has_direct_bindings) {
    for (const auto& bi : fam.direct_items) {
      counts[bi.semantic_fingerprint]++;
    }
  }
  if (fam.has_append_bindings) {
    for (const auto& bi : fam.append_items) {
      counts[bi.semantic_fingerprint]++;
    }
  }
  return counts;
}

size_t ComputeFamilyFileOccAt(const ShortcutBindingFamilyInspection& fam,
                              bool in_append,
                              size_t idx,
                              const std::string& sem) {
  size_t occ = 0;
  if (fam.has_direct_bindings) {
    const size_t limit = in_append ? fam.direct_items.size()
                                   : (std::min)(idx, fam.direct_items.size());
    for (size_t i = 0; i < limit; ++i) {
      if (fam.direct_items[i].semantic_fingerprint == sem)
        ++occ;
    }
  }
  if (in_append && fam.has_append_bindings) {
    const size_t limit = (std::min)(idx, fam.append_items.size());
    for (size_t i = 0; i < limit; ++i) {
      if (fam.append_items[i].semantic_fingerprint == sem)
        ++occ;
    }
  }
  return occ;
}

std::string NormalizeKeyTextForRule(std::string_view key_text,
                                    ShortcutKeyPurpose purpose,
                                    const ShortcutKeyResolver* resolver,
                                    ShortcutKey* out_key) {
  const auto parsed = ParseShortcutKey(key_text, purpose, resolver);
  if (parsed.ok) {
    if (out_key)
      *out_key = parsed.key;
    return parsed.key.canonical;
  }
  if (out_key) {
    out_key->keycode = 0;
    out_key->modifiers = 0;
    out_key->canonical.assign(key_text.data(), key_text.size());
    out_key->original.assign(key_text.data(), key_text.size());
  }
  return std::string(key_text);
}

std::string SemanticKeyForRule(const ShortcutRule& r) {
  return ComputeBindingSemanticId(
      ShortcutConditionString(r.condition),
      r.event.canonical.empty() ? r.event.original : r.event.canonical,
      ShortcutActionKindString(r.action.kind), r.action.payload, r.raw_yaml);
}

// Recomputes condition-priority & last-rule-wins shadowing per SPEC-shortcuts.md §2.4.
void RecomputeRuleShadowing(std::vector<ShortcutRule>* rules) {
  if (!rules)
    return;
  for (auto& r : *rules) {
    r.shadowed = false;
    r.winner_rule_id.clear();
  }
  for (size_t i = 0; i < rules->size(); ++i) {
    auto& a = (*rules)[i];
    if (a.disabled_managed || a.unsupported || a.event.keycode == 0)
      continue;
    for (size_t j = rules->size(); j > i + 1u; --j) {
      const auto& b = (*rules)[j - 1u];
      if (b.disabled_managed || b.unsupported || b.event.keycode == 0)
        continue;
      if (SameShortcutEvent(a.event, b.event) && a.condition == b.condition) {
        a.shadowed = true;
        a.winner_rule_id = b.id;
        break;
      }
    }
  }
}

void AssignOccurrencesAndIds(const std::string& scope_prefix,
                             std::vector<ShortcutRule>* rules) {
  std::map<std::string, size_t> occ;
  for (size_t i = 0; i < rules->size(); ++i) {
    auto& r = (*rules)[i];
    r.deployed_ordinal = i;
    if (r.semantic_fingerprint.empty()) {
      r.semantic_fingerprint = SemanticKeyForRule(r);
    }
    r.occurrence = occ[r.semantic_fingerprint]++;
    if (r.id.empty()) {
      r.id = scope_prefix + ":" + r.semantic_fingerprint + ":" +
             std::to_string(r.occurrence);
    }
  }
}

bool RuleMatches(const ShortcutRule& r,
                 ShortcutCondition cond,
                 std::string_view canonical_key,
                 ShortcutActionKind action,
                 std::string_view payload,
                 const ShortcutKeyResolver* resolver) {
  if (r.disabled_managed || r.unsupported)
    return false;
  if (r.condition != cond || r.action.kind != action)
    return false;
  const auto want = ParseShortcutKey(canonical_key, ShortcutKeyPurpose::kAccept,
                                     resolver);
  if (want.ok && r.event.keycode != 0) {
    if (!SameShortcutEvent(r.event, want.key))
      return false;
  } else if (r.event.canonical != canonical_key &&
             r.event.original != canonical_key) {
    return false;
  }
  if (action == ShortcutActionKind::kSend) {
    const auto want_p =
        ParseShortcutKey(payload, ShortcutKeyPurpose::kSend, resolver);
    const auto got_p =
        ParseShortcutKey(r.action.payload, ShortcutKeyPurpose::kSend, resolver);
    if (want_p.ok && got_p.ok) {
      return SameShortcutEvent(want_p.key, got_p.key);
    }
  }
  return r.action.payload == payload;
}

std::vector<ShortcutPresetState> ComputePresetStates(
    const std::vector<ShortcutRule>& rules,
    const std::vector<ShortcutProcessorBinding>& selector_bindings,
    const ShortcutKeyResolver* resolver) {
  std::vector<ShortcutPresetState> out;
  const ShortcutPresetId kAll[] = {
      ShortcutPresetId::kPagingMinusEqual,
      ShortcutPresetId::kPagingBrackets,
      ShortcutPresetId::kPagingCommaPeriod,
      ShortcutPresetId::kPagingTab,
      ShortcutPresetId::kEmacsEditing,
      ShortcutPresetId::kMoveByWordWithTab,
      ShortcutPresetId::kRotateCandidateWithTab,
  };

  for (ShortcutPresetId pid : kAll) {
    ShortcutPresetState st;
    st.id = pid;
    if (pid == ShortcutPresetId::kRotateCandidateWithTab) {
      const auto entries = GetRotateTabSelectorEntries();
      size_t layout_ok = 0;
      for (const char* lay : kSelectorLayouts) {
        size_t matched = 0;
        for (const auto& [k, act] : entries) {
          for (const auto& sb : selector_bindings) {
            if (sb.layout == lay && sb.key.canonical == k &&
                sb.action == act) {
              ++matched;
              break;
            }
          }
        }
        if (matched == entries.size()) {
          ++layout_ok;
        } else if (matched > 0) {
          st.layout_diffs.push_back(std::string(lay[0] ? lay : "default"));
        }
      }
      if (layout_ok == 4u) {
        st.status = ShortcutPresetStatus::kOn;
      } else if (layout_ok == 0 && st.layout_diffs.empty()) {
        st.status = ShortcutPresetStatus::kOff;
      } else {
        st.status = ShortcutPresetStatus::kPartial;
      }
      out.push_back(std::move(st));
      continue;
    }

    const auto items = GetShortcutPresetBindingItems(pid);
    size_t matched_active = 0;
    size_t matched_shadowed = 0;
    for (const auto& want : items) {
      const ShortcutCondition wc = ParseShortcutCondition(want.when);
      const ShortcutActionKind wa = ParseShortcutActionKind(want.action);
      bool found_active = false;
      bool found_shadowed = false;
      for (const auto& r : rules) {
        if (RuleMatches(r, wc, want.accept, wa, want.payload, resolver)) {
          if (!r.shadowed) {
            found_active = true;
            st.active_rule_ids.push_back(r.id);
          } else {
            found_shadowed = true;
          }
        }
      }
      if (found_active) {
        ++matched_active;
      } else if (found_shadowed) {
        ++matched_shadowed;
      } else {
        ShortcutMissingPresetItem mi;
        mi.when = want.when;
        mi.accept = want.accept;
        mi.action = want.action;
        mi.payload = want.payload;
        st.missing_items.push_back(std::move(mi));
        st.missing_descriptions.push_back(want.when + " " + want.accept +
                                          " -> " + want.payload);
      }
    }
    if (matched_active == items.size()) {
      st.status = ShortcutPresetStatus::kOn;
    } else if (matched_active == 0 && matched_shadowed == 0) {
      st.status = ShortcutPresetStatus::kOff;
    } else if (matched_active == 0 && matched_shadowed > 0) {
      st.status = ShortcutPresetStatus::kOverridden;
    } else {
      st.status = ShortcutPresetStatus::kPartial;
    }
    out.push_back(std::move(st));
  }
  return out;
}

std::vector<ShortcutBindingItem> RulesToBindingItems(
    const std::vector<ShortcutRule>& rules) {
  std::vector<ShortcutBindingItem> out;
  for (const auto& r : rules) {
    if (r.disabled_managed)
      continue;
    ShortcutBindingItem bi;
    bi.when = ShortcutConditionString(r.condition);
    bi.accept = r.event.original.empty() ? r.event.canonical
                                         : r.event.original;
    bi.action = ShortcutActionKindString(r.action.kind);
    bi.payload = r.action.original_payload.empty() ? r.action.payload
                                                   : r.action.original_payload;
    bi.is_opaque = r.is_opaque;
    bi.opaque_canonical = r.opaque_canonical;
    bi.raw_yaml = r.raw_yaml;
    bi.semantic_fingerprint =
        r.semantic_fingerprint.empty()
            ? ComputeBindingSemanticId(bi.when, bi.accept, bi.action,
                                       bi.payload, bi.raw_yaml)
            : r.semantic_fingerprint;
    out.push_back(std::move(bi));
  }
  return out;
}

bool ComputeSourceBaseFingerprint(
    const std::vector<ShortcutBindingItem>& default_items,
    const std::vector<ShortcutBindingItem>& local_items,
    const std::string& import_preset,
    std::string* out_hex) {
  std::string mat = "preset=" + import_preset + "\n";
  for (const auto& b : default_items) {
    mat += "D:" + b.semantic_fingerprint + "\n";
  }
  for (const auto& b : local_items) {
    mat += "S:" + b.semantic_fingerprint + "\n";
  }
  return ComputeSha256HexString(mat, out_hex);
}

// R5-P2-01: Single canonical effective-preset & base-fingerprint helper shared
// identically by Read, initial projection materialization, and Rebase.
std::string ResolveEffectiveBaseFingerprintPreset(
    const ShortcutSchemaSnapshot& ss,
    const ShortcutManagedMetadata& meta) {
  if (meta.present && meta.valid &&
      meta.mode == ShortcutManagedMode::kDetachedProjection) {
    if (meta.has_import_preset_original) {
      return meta.import_preset_was_present ? meta.import_preset_original
                                            : std::string();
    }
    return ss.source_import_preset_suppressed ? std::string()
                                              : ss.source_import_preset;
  }
  return ss.import_preset_suppressed ? std::string() : ss.import_preset;
}

bool ComputeCanonicalShortcutBaseFingerprint(
    const ShortcutSnapshot& snapshot,
    const ShortcutSchemaSnapshot* sc_snap,
    const std::string& effective_preset,
    const std::vector<ShortcutRule>& effective_default_rules,
    std::string* out_hex) {
  if (!sc_snap) {
    return ComputeSourceBaseFingerprint(
        snapshot.global.default_source_bindings, {}, "default", out_hex);
  }
  std::vector<ShortcutBindingItem> preset_items;
  if (effective_preset == "default") {
    preset_items = RulesToBindingItems(effective_default_rules);
  } else if (!effective_preset.empty()) {
    preset_items = sc_snap->preset_source_bindings;
  }
  return ComputeSourceBaseFingerprint(
      preset_items, sc_snap->schema_local_source_bindings, effective_preset,
      out_hex);
}

std::vector<ShortcutRule> ReadDeployedBindings(
    RimeApi* rime,
    RimeConfig* cfg,
    const std::string& scope_prefix,
    const ShortcutKeyResolver* resolver,
    bool* out_truncated) {
  std::vector<ShortcutRule> rules;
  if (out_truncated)
    *out_truncated = false;
  if (!rime || !cfg || !RIME_PROVIDED(rime, config_begin_list) ||
      !RIME_PROVIDED(rime, config_next) || !RIME_PROVIDED(rime, config_end)) {
    return rules;
  }
  ScopedRimeIter it{rime};
  if (!rime->config_begin_list(&it.iter, cfg, "key_binder/bindings"))
    return rules;
  it.active = true;
  while (rime->config_next(&it.iter)) {
    if (rules.size() >= kShortcutMaxRulesPerSchema) {
      if (out_truncated)
        *out_truncated = true;
      break;
    }
    const std::string base = it.iter.path ? std::string(it.iter.path) : "";
    if (base.empty())
      continue;
    ShortcutRule r;
    const std::string when_s =
        ReadConfigStringFull(rime, cfg, (base + "/when").c_str());
    const std::string accept_s =
        ReadConfigStringFull(rime, cfg, (base + "/accept").c_str());
    r.condition = ParseShortcutCondition(when_s);
    NormalizeKeyTextForRule(accept_s, ShortcutKeyPurpose::kAccept, resolver,
                            &r.event);

    int action_count = 0;
    bool has_extra_key = false;
    {
      ScopedRimeIter map_it{rime};
      if (RIME_PROVIDED(rime, config_begin_map) &&
          rime->config_begin_map(&map_it.iter, cfg, base.c_str())) {
        map_it.active = true;
        while (rime->config_next(&map_it.iter)) {
          if (!map_it.iter.key || !map_it.iter.path)
            continue;
          const std::string_view k(map_it.iter.key);
          if (k == "when" || k == "accept")
            continue;
          bool is_action = false;
          for (const char* ak : kActionKeyNames) {
            if (k == ak) {
              is_action = true;
              break;
            }
          }
          if (is_action) {
            const std::string val =
                ReadConfigStringFull(rime, cfg, map_it.iter.path);
            if (action_count == 0) {
              r.action.kind = ParseShortcutActionKind(k);
              r.action.payload = val;
              r.action.original_payload = val;
            }
            ++action_count;
          } else {
            has_extra_key = true;
          }
        }
      }
    }

    if (r.condition == ShortcutCondition::kUnsupported ||
        r.event.keycode == 0 ||
        r.action.kind == ShortcutActionKind::kUnsupported ||
        r.action.payload.empty() || action_count != 1 || has_extra_key) {
      r.unsupported = true;
      r.is_opaque = has_extra_key || (action_count != 1);
      r.writable = false;
      r.readonly_reason = has_extra_key ? "schema_extension_rule"
                                        : "unsupported_binding_rule";
    }
    if (r.is_opaque) {
      r.opaque_canonical =
          SerializeRimeConfigNodeCanonical(rime, cfg, base.c_str(), 0);
    }
    r.semantic_fingerprint = SemanticKeyForRule(r);
    rules.push_back(std::move(r));
  }
  AssignOccurrencesAndIds(scope_prefix, &rules);
  RecomputeRuleShadowing(&rules);
  return rules;
}

bool AttributeCompiledRules(
    const std::vector<AttributedSourceEntry>& expected_sources,
    const ShortcutManagedMetadata& target_meta,
    const ConfigTarget& default_target,
    const ConfigTarget& schema_target,
    std::vector<ShortcutRule>* compiled_rules,
    std::string* out_diag) {
  if (!compiled_rules)
    return false;
  if (expected_sources.size() != compiled_rules->size()) {
    if (out_diag) {
      *out_diag = "Compiled rule count (" +
                  std::to_string(compiled_rules->size()) +
                  ") differs from resolved source count (" +
                  std::to_string(expected_sources.size()) + ")";
    }
    for (auto& r : *compiled_rules) {
      r.origin = ShortcutOrigin::kUnresolved;
      r.writable = false;
      if (r.readonly_reason.empty())
        r.readonly_reason = "unresolved_source_attribution";
    }
    return false;
  }

  std::set<std::string> managed_keys;
  for (const auto& me : target_meta.entries) {
    if (me.enabled && (me.op == "add" || me.op == "override" || me.op == "edit")) {
      managed_keys.insert(me.semantic_id + "#" + std::to_string(me.occurrence));
    }
  }

  bool all_exact = true;
  std::map<std::string, size_t> occ_check;
  for (size_t i = 0; i < compiled_rules->size(); ++i) {
    auto& r = (*compiled_rules)[i];
    const auto& src = expected_sources[i];
    const std::string src_sem = ComputeBindingSemanticId(
        src.item.when, src.item.accept, src.item.action, src.item.payload,
        src.item.raw_yaml);
    const std::string r_sem = ComputeBindingSemanticId(
        ShortcutConditionString(r.condition),
        r.event.original.empty() ? r.event.canonical : r.event.original,
        ShortcutActionKindString(r.action.kind), r.action.original_payload,
        r.raw_yaml);
    const bool match_canon = (src.item.when == ShortcutConditionString(r.condition) &&
                              src.item.action == ShortcutActionKindString(r.action.kind) &&
                              src.item.payload == r.action.original_payload &&
                              (src.item.accept == r.event.original ||
                               src.item.accept == r.event.canonical));
    const bool opaque_match =
        src.item.is_opaque && r.is_opaque &&
        !EnsureOpaqueCanonical(src.item).empty() &&
        EnsureOpaqueCanonical(src.item) == r.opaque_canonical;
    if (!match_canon && src_sem != r_sem && !opaque_match) {
      all_exact = false;
      r.origin = ShortcutOrigin::kUnresolved;
      r.writable = false;
      if (r.readonly_reason.empty())
        r.readonly_reason = "unresolved_source_attribution";
      continue;
    }

    r.source_ordinal = i;
    r.source_path = src.source_path;
    r.preset_origin = src.preset_origin;
    r.in_custom_append = src.in_custom_append;
    r.custom_item_index = src.custom_item_index;
    if (!src.item.raw_yaml.empty()) {
      r.raw_yaml = src.item.raw_yaml;
    }
    if (src.item.is_opaque) {
      r.is_opaque = true;
      if (r.opaque_canonical.empty()) {
        r.opaque_canonical = EnsureOpaqueCanonical(src.item);
      }
    }
    const bool from_target_file =
        !src.source_path.empty() &&
        CanonicalizeConfigTargetSchemaId(src.source_path) ==
            CanonicalizeConfigTargetSchemaId(
                ConfigTargetFilename(schema_target));
    size_t file_occ = 0;
    if (from_target_file) {
      file_occ = occ_check[r.semantic_fingerprint]++;
    }
    bool is_managed = src.hare_managed;
    if (!is_managed && from_target_file && target_meta.present &&
        target_meta.valid) {
      is_managed =
          managed_keys.count(r.semantic_fingerprint + "#" +
                             std::to_string(file_occ)) > 0;
    }
    if (is_managed) {
      r.origin = ShortcutOrigin::kHareManaged;
      r.original_target =
          (schema_target.kind == ConfigTargetKind::kSchema &&
           !src.source_path.empty() &&
           CanonicalizeConfigTargetSchemaId(src.source_path) ==
               CanonicalizeConfigTargetSchemaId(
                   ConfigTargetFilename(schema_target)))
              ? schema_target
              : default_target;
    } else {
      r.origin = src.origin;
      r.original_target =
          (schema_target.kind == ConfigTargetKind::kSchema &&
           !from_target_file &&
           (src.origin == ShortcutOrigin::kDefault ||
            !src.preset_origin.empty() ||
            CanonicalizeConfigTargetSchemaId(src.source_path) ==
                CanonicalizeConfigTargetSchemaId(
                    ConfigTargetFilename(default_target))))
              ? default_target
              : ((src.origin == ShortcutOrigin::kDefault) ? default_target
                                                          : schema_target);
    }
  }
  if (!all_exact && out_diag && out_diag->empty()) {
    *out_diag = "One or more compiled bindings did not match source segments";
  }
  return all_exact;
}

bool CheckExplicitRootPatchIncludesCustom(const weasel::SkinYamlNode& root,
                                          const std::string& schema_id,
                                          bool* out_has_explicit_patch) {
  if (out_has_explicit_patch)
    *out_has_explicit_patch = false;
  const auto* p = root.Find("__patch");
  if (!p)
    return true;  // AutoPatchConfigPlugin injects <schema>.custom:/patch?
  if (out_has_explicit_patch)
    *out_has_explicit_patch = true;
  const std::string expected_prefix = schema_id + ".custom:";
  auto check_scalar = [&](const weasel::SkinYamlNode& n) {
    return n.kind == weasel::SkinYamlNode::Kind::kScalar &&
           n.scalar.rfind(expected_prefix, 0) == 0;
  };
  if (p->kind == weasel::SkinYamlNode::Kind::kScalar)
    return check_scalar(*p);
  if (p->kind == weasel::SkinYamlNode::Kind::kSequence) {
    for (const auto& it : p->seq) {
      if (check_scalar(it))
        return true;
    }
  }
  return false;
}

int FindProcessorOrder(const std::vector<std::string>& procs,
                       std::string_view name) {
  for (size_t i = 0; i < procs.size(); ++i) {
    if (procs[i] == name)
      return static_cast<int>(i);
  }
  return -1;
}

std::vector<ShortcutProcessorBinding> ReadProcessorBindings(
    RimeApi* rime,
    RimeConfig* cfg,
    const std::string& processor,
    const std::string& layout,
    int proc_order,
    const ShortcutKeyResolver* resolver) {
  std::vector<ShortcutProcessorBinding> out;
  const std::string path = ProcessorMapConfigPath(processor, layout);
  if (path.empty())
    return out;
  const auto entries = ReadConfigStringMap(rime, cfg, path.c_str());
  for (const auto& [k, act] : entries) {
    ShortcutProcessorBinding b;
    b.processor = processor;
    b.layout = layout;
    b.config_path = path;
    NormalizeKeyTextForRule(k, ShortcutKeyPurpose::kProcessorMap, resolver,
                            &b.key);
    b.action = act;
    b.origin = ShortcutOrigin::kDefault;
    b.processor_order = proc_order;
    b.id = processor + ":" + layout + ":" + b.key.canonical;
    out.push_back(std::move(b));
  }
  return out;
}

void ReadSpecialTriggersForSchema(RimeApi* rime,
                                  RimeConfig* cfg,
                                  const ShortcutKeyResolver* resolver,
                                  std::vector<ShortcutSpecialTrigger>* out) {
  static const char* const kSingleKeyPaths[] = {
      "key_binder/tips_key",
      "super_tips/tips_key",
      "tips/key",
      "key_binder/search",
      "key_binder/shijian_keys",
      "partial_commit/first_key",
      "partial_commit/last_key",
      "unicode/key",
  };
  for (const char* path : kSingleKeyPaths) {
    const std::string v = ReadConfigStringFull(rime, cfg, path);
    if (v.empty())
      continue;
    ShortcutSpecialTrigger tr;
    tr.path = path;
    tr.key_text = v;
    NormalizeKeyTextForRule(v, ShortcutKeyPurpose::kAccept, resolver,
                            &tr.parsed_key);
    tr.is_char_set = false;
    out->push_back(std::move(tr));
  }
  static const char* const kCharSetPaths[] = {
      "speller/alphabet",
      "speller/initials",
      "speller/finals",
      "speller/delimiter",
  };
  for (const char* path : kCharSetPaths) {
    const std::string v = ReadConfigStringFull(rime, cfg, path);
    if (v.empty())
      continue;
    ShortcutSpecialTrigger tr;
    tr.path = path;
    tr.key_text = v;
    tr.is_char_set = true;
    out->push_back(std::move(tr));
  }
  for (const auto& [k, v] :
       ReadConfigStringMap(rime, cfg, "super_sequence")) {
    if (v.empty())
      continue;
    ShortcutSpecialTrigger tr;
    tr.path = "super_sequence/" + k;
    tr.key_text = v;
    NormalizeKeyTextForRule(v, ShortcutKeyPurpose::kAccept, resolver,
                            &tr.parsed_key);
    out->push_back(std::move(tr));
  }
}

void ReadReadonlyExtensions(RimeApi* rime,
                            RimeConfig* cfg,
                            std::vector<ShortcutReadonlyExtension>* out) {
  const auto sc_actions =
      ReadConfigStringMap(rime, cfg, "streaming_chord/actions");
  if (!sc_actions.empty()) {
    ShortcutReadonlyExtension ext;
    ext.config_path = "streaming_chord/actions";
    ext.summary = "streaming_chord action map (read-only)";
    ext.entries = sc_actions;
    out->push_back(std::move(ext));
  }
}

ShortcutConflict MakeConflict(ShortcutConflictSeverity sev,
                              const std::string& code,
                              const std::string& schema_id,
                              const std::string& event,
                              const std::string& condition,
                              std::vector<std::string> rule_ids,
                              std::vector<std::string> args,
                              const std::string& winner = {},
                              bool is_compat = false) {
  ShortcutConflict c;
  c.severity = sev;
  c.code = code;
  c.schema_id = schema_id;
  c.normalized_event = event;
  c.condition_text = condition;
  c.rule_ids = std::move(rule_ids);
  c.explanation_args = std::move(args);
  c.winner_code = winner;
  c.winner_description = winner;
  c.is_compat_pair = is_compat;
  std::string key = code + "|" + schema_id + "|" + event + "|" + condition;
  for (const auto& rid : c.rule_ids)
    key += "|" + rid;
  std::string hex;
  c.id = ComputeSha256HexString(key, &hex) ? hex.substr(0, 16u) : key;
  return c;
}

std::string ConflictIdentityKey(const ShortcutConflict& c) {
  return c.code + "|" + c.schema_id + "|" + c.normalized_event + "|" +
         c.condition_text;
}

bool ContainsAsciiKeyChar(std::string_view char_set, int keycode) {
  if (keycode < 0x21 || keycode > 0x7E)
    return false;
  return char_set.find(static_cast<char>(keycode)) != std::string_view::npos;
}

// R8-P1-01: Allocate a guaranteed-unique managed entry ID across ALL existing
// entries (enabled and disabled), avoiding collisions after delete+re-add.
std::string AllocateUniqueManagedId(const ShortcutManagedMetadata& meta,
                                    const char* prefix,
                                    std::string_view semantic_fingerprint) {
  std::set<std::string> used_ids;
  for (const auto& e : meta.entries) {
    if (!e.id.empty()) {
      used_ids.insert(e.id);
    }
  }
  const std::string base =
      std::string(prefix) + "_" +
      std::string(semantic_fingerprint.substr(0, 12)) + "_";
  for (size_t idx = 0;; ++idx) {
    std::string candidate = base + std::to_string(idx);
    if (used_ids.count(candidate) == 0) {
      return candidate;
    }
  }
}

// R8-P1-02 + R9-P2-01: Cancel same-batch disable+restore pairs targeting the
// exact same active Hare-managed rule in kAppend mode using exact projection
// predicates and semantic-interference guards so original YAML bytes, order,
// and priority are 100% preserved without misclassifying local removals.
std::vector<ShortcutMutation> CancelNoOpAppendDisableRestorePairs(
    ShortcutManagedMode initial_mode,
    const std::vector<ShortcutRule>& initial_rules,
    const ConfigTarget& exact_target,
    const std::vector<ShortcutMutation>& mutations,
    const ShortcutKeyResolver* resolver) {
  if (initial_mode == ShortcutManagedMode::kGlobalProjection ||
      initial_mode == ShortcutManagedMode::kLocalProjection ||
      initial_mode == ShortcutManagedMode::kDetachedProjection) {
    return mutations;
  }
  auto is_local_removable_for_disable_edit = [&](const ShortcutRule& r) {
    return !IsImportedPresetRule(r, exact_target) &&
           (r.origin == ShortcutOrigin::kHareManaged ||
            r.origin == ShortcutOrigin::kUserCustom);
  };
  auto is_local_removable_for_preset_disable = [&](const ShortcutRule& r) {
    return !IsImportedPresetRule(r, exact_target) &&
           r.origin == ShortcutOrigin::kHareManaged;
  };
  auto rule_sem = [](const ShortcutRule& r) -> std::string {
    return r.semantic_fingerprint.empty() ? SemanticKeyForRule(r)
                                          : r.semantic_fingerprint;
  };

  std::vector<ShortcutRule> sim_rules = initial_rules;
  std::set<std::string> initial_active_managed_ids;
  for (const auto& r : initial_rules) {
    if (!r.disabled_managed && !IsImportedPresetRule(r, exact_target) &&
        r.origin == ShortcutOrigin::kHareManaged && !r.id.empty()) {
      initial_active_managed_ids.insert(r.id);
    }
  }
  std::vector<bool> cancelled(mutations.size(), false);
  std::map<std::string, size_t> open_disable_idx;
  std::map<std::string, ShortcutRule> open_disable_rule;
  bool entered_projection = false;
  auto clear_open = [&]() {
    open_disable_idx.clear();
    open_disable_rule.clear();
  };
  auto erase_open_by_id = [&](const std::string& id) {
    open_disable_idx.erase(id);
    open_disable_rule.erase(id);
  };
  auto erase_open_by_semantic = [&](const std::string& sem) {
    for (auto it = open_disable_idx.begin(); it != open_disable_idx.end();) {
      const auto rit = open_disable_rule.find(it->first);
      if (rit != open_disable_rule.end() && rule_sem(rit->second) == sem) {
        open_disable_rule.erase(rit);
        it = open_disable_idx.erase(it);
      } else {
        ++it;
      }
    }
  };
  auto append_sim_managed = [&](const ShortcutKey& key,
                                std::string_view cond_text,
                                ShortcutActionKind action_kind,
                                std::string_view payload,
                                const std::string& pair_id) {
    ShortcutRule r;
    r.event = key;
    r.condition = ParseShortcutCondition(cond_text);
    r.action.kind = action_kind;
    r.action.payload = std::string(payload);
    r.action.original_payload = std::string(payload);
    r.origin = ShortcutOrigin::kHareManaged;
    r.original_target = exact_target;
    r.source_path = ConfigTargetFilename(exact_target);
    r.pair_id = pair_id;
    r.semantic_fingerprint = SemanticKeyForRule(r);
    r.id = "draft:" + r.semantic_fingerprint + ":" +
           std::to_string(sim_rules.size());
    sim_rules.push_back(std::move(r));
  };

  for (size_t i = 0; i < mutations.size(); ++i) {
    const auto& m = mutations[i];
    switch (m.op) {
      case ShortcutMutationOp::kRestoreInheritance:
        entered_projection = false;
        clear_open();
        initial_active_managed_ids.clear();
        sim_rules.clear();
        break;
      case ShortcutMutationOp::kRebaseProjection:
        clear_open();
        break;
      case ShortcutMutationOp::kAddRule:
      case ShortcutMutationOp::kOverrideRule: {
        const auto parsed =
            ParseShortcutKey(m.key_text, ShortcutKeyPurpose::kAccept, resolver);
        if (parsed.ok) {
          const auto pair = GetShortcutCompatibilityPair(parsed.key);
          const std::string pid =
              (m.include_compat_pair && pair.alternate.has_value())
                  ? ("pair:" + pair.primary.canonical)
                  : "";
          append_sim_managed(pair.primary, m.condition_text, m.action_kind,
                             m.payload, pid);
          if (m.include_compat_pair && pair.alternate.has_value()) {
            append_sim_managed(*pair.alternate, m.condition_text, m.action_kind,
                               m.payload, pid);
          }
        }
        break;
      }
      case ShortcutMutationOp::kEditRule: {
        ShortcutRule* found = nullptr;
        for (auto& r : sim_rules) {
          if (r.id == m.rule_id) {
            found = &r;
            break;
          }
        }
        if (found && !is_local_removable_for_disable_edit(*found)) {
          entered_projection = true;
          clear_open();
        } else {
          if (!m.rule_id.empty()) {
            erase_open_by_id(m.rule_id);
            initial_active_managed_ids.erase(m.rule_id);
          }
          if (found) {
            const auto parsed = ParseShortcutKey(
                m.key_text, ShortcutKeyPurpose::kAccept, resolver);
            if (parsed.ok)
              found->event = parsed.key;
            found->condition = ParseShortcutCondition(m.condition_text);
            found->action.kind = m.action_kind;
            found->action.payload = m.payload;
            found->action.original_payload = m.payload;
            found->semantic_fingerprint = SemanticKeyForRule(*found);
          }
        }
        break;
      }
      case ShortcutMutationOp::kDeleteRule: {
        if (m.disable_all_duplicates && !m.expected_semantic_id.empty()) {
          erase_open_by_semantic(m.expected_semantic_id);
        }
        std::vector<ShortcutRule*> matched;
        bool hits_projection = false;
        for (auto& r : sim_rules) {
          if (r.disabled_managed)
            continue;
          const bool hit =
              (r.id == m.rule_id) ||
              (m.disable_all_duplicates && !m.expected_semantic_id.empty() &&
               rule_sem(r) == m.expected_semantic_id);
          if (hit) {
            matched.push_back(&r);
            if (!is_local_removable_for_disable_edit(r))
              hits_projection = true;
          }
        }
        if (hits_projection) {
          entered_projection = true;
          clear_open();
        } else {
          if (!m.rule_id.empty()) {
            erase_open_by_id(m.rule_id);
            initial_active_managed_ids.erase(m.rule_id);
          }
          for (ShortcutRule* r : matched) {
            r->disabled_managed = true;
            erase_open_by_id(r->id);
            initial_active_managed_ids.erase(r->id);
          }
        }
        break;
      }
      case ShortcutMutationOp::kDisableRule: {
        if (m.disable_all_duplicates && !m.expected_semantic_id.empty()) {
          erase_open_by_semantic(m.expected_semantic_id);
        }
        std::vector<ShortcutRule*> matched;
        bool hits_projection = false;
        for (auto& r : sim_rules) {
          if (r.disabled_managed)
            continue;
          const bool hit =
              (r.id == m.rule_id) ||
              (m.disable_all_duplicates && !m.expected_semantic_id.empty() &&
               rule_sem(r) == m.expected_semantic_id);
          if (hit) {
            matched.push_back(&r);
            if (!is_local_removable_for_disable_edit(r))
              hits_projection = true;
          }
        }
        if (hits_projection) {
          entered_projection = true;
          clear_open();
        } else if (!matched.empty()) {
          if (!entered_projection && !m.disable_all_duplicates &&
              matched.size() == 1u &&
              initial_active_managed_ids.count(matched[0]->id) > 0 &&
              open_disable_idx.count(matched[0]->id) == 0) {
            open_disable_rule[matched[0]->id] = *matched[0];
            open_disable_idx[matched[0]->id] = i;
          }
          for (ShortcutRule* r : matched) {
            r->disabled_managed = true;
          }
        }
        break;
      }
      case ShortcutMutationOp::kSetPreset: {
        if (m.preset_id == ShortcutPresetId::kRotateCandidateWithTab)
          break;
        const auto pitems = GetShortcutPresetBindingItems(m.preset_id);
        // Semantic/RuleMatches interference guard for both enable and disable.
        for (auto it = open_disable_idx.begin();
             it != open_disable_idx.end();) {
          const auto rit = open_disable_rule.find(it->first);
          bool interferes = false;
          if (rit != open_disable_rule.end()) {
            for (const auto& bi : pitems) {
              if (RuleMatches(rit->second, ParseShortcutCondition(bi.when),
                              bi.accept, ParseShortcutActionKind(bi.action),
                              bi.payload, resolver)) {
                interferes = true;
                break;
              }
            }
          }
          if (interferes) {
            if (rit != open_disable_rule.end())
              open_disable_rule.erase(rit);
            it = open_disable_idx.erase(it);
          } else {
            ++it;
          }
        }
        if (m.bool_value) {
          RecomputeRuleShadowing(&sim_rules);
          for (const auto& bi : pitems) {
            const ShortcutCondition wc = ParseShortcutCondition(bi.when);
            const ShortcutActionKind wa = ParseShortcutActionKind(bi.action);
            bool active = false;
            for (const auto& r : sim_rules) {
              if (RuleMatches(r, wc, bi.accept, wa, bi.payload, resolver) &&
                  !r.shadowed) {
                active = true;
                break;
              }
            }
            if (!active) {
              const auto pk = ParseShortcutKey(
                  bi.accept, ShortcutKeyPurpose::kAccept, resolver);
              if (pk.ok) {
                append_sim_managed(pk.key, bi.when, wa, bi.payload, "");
              }
            }
          }
        } else {
          std::vector<ShortcutRule*> matched;
          bool hits_projection = false;
          for (const auto& bi : pitems) {
            const ShortcutCondition wc = ParseShortcutCondition(bi.when);
            const ShortcutActionKind wa = ParseShortcutActionKind(bi.action);
            for (auto& r : sim_rules) {
              if (RuleMatches(r, wc, bi.accept, wa, bi.payload, resolver)) {
                if (std::find(matched.begin(), matched.end(), &r) ==
                    matched.end()) {
                  matched.push_back(&r);
                  if (!is_local_removable_for_preset_disable(r)) {
                    hits_projection = true;
                  }
                }
              }
            }
          }
          if (hits_projection) {
            entered_projection = true;
            clear_open();
          } else {
            for (ShortcutRule* r : matched) {
              r->disabled_managed = true;
            }
          }
        }
        break;
      }
      case ShortcutMutationOp::kRestoreRule: {
        if (!entered_projection && !m.rule_id.empty()) {
          if (const auto it = open_disable_idx.find(m.rule_id);
              it != open_disable_idx.end()) {
            cancelled[it->second] = true;
            cancelled[i] = true;
            open_disable_rule.erase(m.rule_id);
            open_disable_idx.erase(it);
            for (auto& r : sim_rules) {
              if (r.id == m.rule_id) {
                r.disabled_managed = false;
                break;
              }
            }
            break;
          }
        }
        if (!m.rule_id.empty()) {
          for (size_t idx = 0; idx < sim_rules.size(); ++idx) {
            if (sim_rules[idx].id == m.rule_id) {
              const bool is_local_managed =
                  (!IsImportedPresetRule(sim_rules[idx], exact_target) &&
                   sim_rules[idx].origin == ShortcutOrigin::kHareManaged);
              if (!entered_projection && is_local_managed) {
                ShortcutRule moved = std::move(sim_rules[idx]);
                sim_rules.erase(sim_rules.begin() +
                                static_cast<ptrdiff_t>(idx));
                moved.disabled_managed = false;
                sim_rules.push_back(std::move(moved));
              } else {
                sim_rules[idx].disabled_managed = false;
              }
              break;
            }
          }
        }
        break;
      }
      default:
        break;
    }
  }
  std::vector<ShortcutMutation> out;
  out.reserve(mutations.size());
  for (size_t i = 0; i < mutations.size(); ++i) {
    if (!cancelled[i]) {
      out.push_back(mutations[i]);
    }
  }
  return out;
}

void ApplyRuleOpToList(const ShortcutMutation& m,
                       const ShortcutKeyResolver* resolver,
                       std::vector<ShortcutRule>* rules,
                       std::vector<ShortcutBindingItem>* source_items,
                       bool* out_used_projection,
                       bool in_projection_mode = false) {
  if (!rules)
    return;
  if (m.op == ShortcutMutationOp::kAddRule ||
      m.op == ShortcutMutationOp::kOverrideRule) {
    auto add_one = [&](const ShortcutKey& key, const std::string& pair_id) {
      ShortcutRule r;
      r.event = key;
      r.condition = ParseShortcutCondition(m.condition_text);
      r.action.kind = m.action_kind;
      r.action.payload = m.payload;
      r.action.original_payload = m.payload;
      r.origin = ShortcutOrigin::kHareManaged;
      r.original_target = m.target;
      r.source_path = ConfigTargetFilename(m.target);
      r.pair_id = pair_id;
      r.semantic_fingerprint = SemanticKeyForRule(r);
      r.id = "draft:" + r.semantic_fingerprint + ":" +
             std::to_string(rules->size());
      rules->push_back(std::move(r));
      if (source_items) {
        ShortcutBindingItem bi;
        bi.when = m.condition_text;
        bi.accept = key.canonical;
        bi.action = ShortcutActionKindString(m.action_kind);
        bi.payload = m.payload;
        bi.semantic_fingerprint =
            ComputeBindingSemanticId(bi.when, bi.accept, bi.action, bi.payload);
        source_items->push_back(std::move(bi));
      }
    };
    const auto parsed =
        ParseShortcutKey(m.key_text, ShortcutKeyPurpose::kAccept, resolver);
    if (!parsed.ok)
      return;
    const auto pair = GetShortcutCompatibilityPair(parsed.key);
    const std::string pid =
        (m.include_compat_pair && pair.alternate.has_value())
            ? ("pair:" + pair.primary.canonical)
            : "";
    add_one(pair.primary, pid);
    if (m.include_compat_pair && pair.alternate.has_value()) {
      add_one(*pair.alternate, pid);
    }
  } else if (m.op == ShortcutMutationOp::kEditRule) {
    for (auto& r : *rules) {
      if (r.id == m.rule_id) {
        if (out_used_projection &&
            (r.origin == ShortcutOrigin::kDefault ||
             r.origin == ShortcutOrigin::kSchema ||
             IsImportedPresetRule(r, m.target))) {
          *out_used_projection = true;
        }
        const auto parsed =
            ParseShortcutKey(m.key_text, ShortcutKeyPurpose::kAccept, resolver);
        if (parsed.ok)
          r.event = parsed.key;
        r.condition = ParseShortcutCondition(m.condition_text);
        r.action.kind = m.action_kind;
        r.action.payload = m.payload;
        r.action.original_payload = m.payload;
        r.semantic_fingerprint = SemanticKeyForRule(r);
        break;
      }
    }
  } else if (m.op == ShortcutMutationOp::kDisableRule ||
             m.op == ShortcutMutationOp::kDeleteRule) {
    bool hit_inherited = false;
    for (auto& r : *rules) {
      const bool match_id = (r.id == m.rule_id);
      const bool match_dup =
          m.disable_all_duplicates && !m.expected_semantic_id.empty() &&
          r.semantic_fingerprint == m.expected_semantic_id;
      if (match_id || match_dup) {
        if (r.origin == ShortcutOrigin::kDefault ||
            r.origin == ShortcutOrigin::kSchema) {
          hit_inherited = true;
        }
        r.disabled_managed = true;
      }
    }
    if (hit_inherited && out_used_projection) {
      *out_used_projection = true;
    }
  } else if (m.op == ShortcutMutationOp::kRestoreRule) {
    for (size_t idx = 0; idx < rules->size(); ++idx) {
      if ((*rules)[idx].id == m.rule_id) {
        const bool is_target_managed =
            (!IsImportedPresetRule((*rules)[idx], m.target) &&
             (*rules)[idx].origin == ShortcutOrigin::kHareManaged);
        if (!in_projection_mode && is_target_managed) {
          // R8-P1-02: In kAppend mode, restoring a managed rule appends it to
          // the end of YAML, so move the rule to the end of preview rules too.
          ShortcutRule moved = std::move((*rules)[idx]);
          rules->erase(rules->begin() + static_cast<ptrdiff_t>(idx));
          moved.disabled_managed = false;
          rules->push_back(std::move(moved));
          std::map<std::string, size_t> sem_occ;
          for (auto& r : *rules) {
            if (r.disabled_managed)
              continue;
            const std::string s = r.semantic_fingerprint.empty()
                                      ? SemanticKeyForRule(r)
                                      : r.semantic_fingerprint;
            r.occurrence = sem_occ[s]++;
          }
        } else {
          (*rules)[idx].disabled_managed = false;
        }
        break;
      }
    }
  }
}

bool ValidateAlternativeSelectKeysInternal(std::string_view value,
                                           int required_page_size,
                                           ShortcutValidationResult* out) {
  if (!out)
    return false;
  out->ok = false;
  if (value.empty()) {
    out->ok = true;
    out->code = "ok";
    return true;
  }
  if (static_cast<int>(value.size()) > kShortcutMaxAltSelectKeys) {
    out->code = "alt_keys_too_long";
    out->diagnostic =
        "menu/alternative_select_keys must be at most 10 ASCII characters";
    return false;
  }
  std::set<char> seen;
  for (unsigned char c : value) {
    if (c <= 0x20u || c > 0x7Eu) {
      out->code = "alt_keys_invalid_char";
      out->diagnostic =
          "menu/alternative_select_keys must contain printable non-whitespace "
          "ASCII characters only";
      return false;
    }
    if (!seen.insert(static_cast<char>(c)).second) {
      out->code = "alt_keys_duplicate";
      out->diagnostic =
          "menu/alternative_select_keys contains duplicate character '" +
          std::string(1, static_cast<char>(c)) + "'";
      return false;
    }
  }
  if (static_cast<int>(value.size()) < required_page_size) {
    out->code = "alt_keys_too_short";
    out->diagnostic =
        "menu/alternative_select_keys length (" +
        std::to_string(value.size()) + ") is smaller than page_size (" +
        std::to_string(required_page_size) + ")";
    return false;
  }
  out->ok = true;
  out->code = "ok";
  return true;
}

std::string FormatProcessorMapRawYaml(
    const std::vector<ShortcutProcessorBinding>& bindings,
    std::string_view layout_filter) {
  std::string out;
  bool any = false;
  for (const auto& b : bindings) {
    if (b.layout != layout_filter)
      continue;
    if (any)
      out.push_back('\n');
    out += FormatYamlDoubleQuoted(b.key.canonical) + ": " + b.action;
    any = true;
  }
  return any ? out : "{}";
}

std::string FormatAsciiSwitchMapRawYaml(
    const std::map<std::string, std::string>& kv) {
  if (kv.empty())
    return "{}";
  std::string out;
  bool first = true;
  for (const auto& [k, v] : kv) {
    if (!first)
      out.push_back('\n');
    out += k + ": " + v;
    first = false;
  }
  return out;
}

}  // namespace

const char* ShortcutConditionString(ShortcutCondition c) {
  switch (c) {
    case ShortcutCondition::kPredicting:
      return "predicting";
    case ShortcutCondition::kPaging:
      return "paging";
    case ShortcutCondition::kHasMenu:
      return "has_menu";
    case ShortcutCondition::kComposing:
      return "composing";
    case ShortcutCondition::kAlways:
      return "always";
    case ShortcutCondition::kUnsupported:
      return "unsupported";
  }
  return "unsupported";
}

ShortcutCondition ParseShortcutCondition(std::string_view s) {
  if (s == "predicting")
    return ShortcutCondition::kPredicting;
  if (s == "paging")
    return ShortcutCondition::kPaging;
  if (s == "has_menu")
    return ShortcutCondition::kHasMenu;
  if (s == "composing")
    return ShortcutCondition::kComposing;
  if (s == "always")
    return ShortcutCondition::kAlways;
  return ShortcutCondition::kUnsupported;
}

int ShortcutConditionPriority(ShortcutCondition c) {
  if (c == ShortcutCondition::kUnsupported)
    return 99;
  return static_cast<int>(c);
}

const char* ShortcutActionKindString(ShortcutActionKind k) {
  switch (k) {
    case ShortcutActionKind::kSend:
      return "send";
    case ShortcutActionKind::kSendSequence:
      return "send_sequence";
    case ShortcutActionKind::kToggle:
      return "toggle";
    case ShortcutActionKind::kSelect:
      return "select";
    case ShortcutActionKind::kSetOption:
      return "set_option";
    case ShortcutActionKind::kUnsetOption:
      return "unset_option";
    case ShortcutActionKind::kUnsupported:
      return "unsupported";
  }
  return "unsupported";
}

ShortcutActionKind ParseShortcutActionKind(std::string_view s) {
  if (s == "send")
    return ShortcutActionKind::kSend;
  if (s == "send_sequence")
    return ShortcutActionKind::kSendSequence;
  if (s == "toggle")
    return ShortcutActionKind::kToggle;
  if (s == "select")
    return ShortcutActionKind::kSelect;
  if (s == "set_option")
    return ShortcutActionKind::kSetOption;
  if (s == "unset_option")
    return ShortcutActionKind::kUnsetOption;
  return ShortcutActionKind::kUnsupported;
}

const char* ShortcutOriginString(ShortcutOrigin o) {
  switch (o) {
    case ShortcutOrigin::kDefault:
      return "default.yaml";
    case ShortcutOrigin::kSchema:
      return "schema";
    case ShortcutOrigin::kHareManaged:
      return "hare_managed";
    case ShortcutOrigin::kUserCustom:
      return "user_custom";
    case ShortcutOrigin::kUnresolved:
      return "unresolved";
  }
  return "unresolved";
}

const char* ShortcutPresetStatusString(ShortcutPresetStatus s) {
  switch (s) {
    case ShortcutPresetStatus::kOff:
      return "off";
    case ShortcutPresetStatus::kOn:
      return "on";
    case ShortcutPresetStatus::kPartial:
      return "partial";
    case ShortcutPresetStatus::kOverridden:
      return "overridden";
  }
  return "off";
}

const char* ShortcutGlobalImpactKindString(ShortcutGlobalImpactKind k) {
  switch (k) {
    case ShortcutGlobalImpactKind::kEffective:
      return "effective";
    case ShortcutGlobalImpactKind::kPartiallyEffective:
      return "partially_effective";
    case ShortcutGlobalImpactKind::kOverriddenLocally:
      return "overridden_locally";
    case ShortcutGlobalImpactKind::kNotInherited:
      return "not_inherited";
    case ShortcutGlobalImpactKind::kProcessorUnavailable:
      return "processor_unavailable";
    case ShortcutGlobalImpactKind::kUnableToDetermine:
      return "unable_to_determine";
  }
  return "unable_to_determine";
}

const char* ShortcutConflictSeverityString(ShortcutConflictSeverity s) {
  switch (s) {
    case ShortcutConflictSeverity::kInfo:
      return "info";
    case ShortcutConflictSeverity::kReview:
      return "review";
    case ShortcutConflictSeverity::kError:
      return "error";
  }
  return "info";
}

ShortcutSwitchRole ClassifySchemaSwitch(const SchemaSwitchInfo& sw) {
  auto is_conv = [](std::string_view n) {
    return n == "s2s" || n == "s2t" || n == "s2hk" || n == "s2tw" ||
           n == "zh_hant" || n == "zh_hans" || n == "zh_hant_hk" ||
           n == "zh_hant_tw" || n == "simplification" ||
           n == "traditionalization";
  };
  auto is_ext = [](std::string_view n) {
    return n == "extended_charset" || n == "charset_filter" ||
           n == "cjk_min_extension";
  };
  if (sw.kind == SwitchKind::kRadioOptions) {
    for (const auto& o : sw.options) {
      if (is_conv(o))
        return ShortcutSwitchRole::kConversion;
    }
    return ShortcutSwitchRole::kOther;
  }
  if (sw.name == "ascii_mode" || sw.name == "ascii_punct" ||
      sw.name == "full_shape") {
    return ShortcutSwitchRole::kStandard;
  }
  if (is_conv(sw.name))
    return ShortcutSwitchRole::kConversion;
  if (is_ext(sw.name))
    return ShortcutSwitchRole::kExtendedCharset;
  return ShortcutSwitchRole::kOther;
}

bool IsCapsLockCoercedValue(std::string_view val) {
  return val == "inline_ascii" || val == "set_ascii_mode" ||
         val == "unset_ascii_mode";
}

bool IsValidAsciiSwitchKeyValue(std::string_view val, bool for_caps_lock) {
  if (val == "noop" || val == "commit_text" || val == "commit_code" ||
      val == "clear") {
    return true;
  }
  if (!for_caps_lock &&
      (val == "inline_ascii" || val == "set_ascii_mode" ||
       val == "unset_ascii_mode")) {
    return true;
  }
  return false;
}

bool IsValidProcessorAction(std::string_view processor,
                            std::string_view action) {
  if (processor == "selector") {
    return action == "previous_candidate" || action == "next_candidate" ||
           action == "previous_page" || action == "next_page" ||
           action == "home" || action == "end" || action == "noop";
  }
  if (processor == "editor") {
    return action == "confirm" || action == "toggle_selection" ||
           action == "commit_comment" || action == "commit_raw_input" ||
           action == "commit_script_text" || action == "commit_composition" ||
           action == "revert" || action == "back" ||
           action == "back_syllable" || action == "delete_candidate" ||
           action == "delete" || action == "cancel" || action == "noop";
  }
  if (processor == "navigator") {
    return action == "rewind" || action == "forward" ||
           action == "left_by_char" || action == "right_by_char" ||
           action == "left_by_syllable" || action == "right_by_syllable" ||
           action == "left_by_char_no_loop" ||
           action == "right_by_char_no_loop" ||
           action == "left_by_syllable_no_loop" ||
           action == "right_by_syllable_no_loop" || action == "home" ||
           action == "end" || action == "noop";
  }
  if (processor == "chord_composer") {
    return action == "commit_raw_input" || action == "noop";
  }
  if (processor == "ascii_composer") {
    return action == "commit_raw_input" ||
           action == "commit_raw_input_with_space" || action == "noop";
  }
  return false;
}

std::vector<ShortcutBindingItem> GetShortcutPresetBindingItems(
    ShortcutPresetId preset_id) {
  auto make = [](const char* w, const char* a, const char* act,
                 const char* p) {
    ShortcutBindingItem item;
    item.when = w;
    item.accept = a;
    item.action = act;
    item.payload = p;
    item.semantic_fingerprint = ComputeBindingSemanticId(w, a, act, p);
    return item;
  };
  switch (preset_id) {
    case ShortcutPresetId::kPagingMinusEqual:
      return {
          make("has_menu", "minus", "send", "Page_Up"),
          make("has_menu", "equal", "send", "Page_Down"),
      };
    case ShortcutPresetId::kPagingBrackets:
      return {
          make("paging", "bracketleft", "send", "Page_Up"),
          make("has_menu", "bracketright", "send", "Page_Down"),
      };
    case ShortcutPresetId::kPagingCommaPeriod:
      return {
          make("paging", "comma", "send", "Page_Up"),
          make("has_menu", "period", "send", "Page_Down"),
      };
    case ShortcutPresetId::kPagingTab:
      return {
          make("has_menu", "ISO_Left_Tab", "send", "Page_Up"),
          make("has_menu", "Shift+Tab", "send", "Page_Up"),
          make("has_menu", "Tab", "send", "Page_Down"),
      };
    case ShortcutPresetId::kEmacsEditing:
      return {
          make("composing", "Control+p", "send", "Up"),
          make("composing", "Control+n", "send", "Down"),
          make("composing", "Control+b", "send", "Left"),
          make("composing", "Control+f", "send", "Right"),
          make("composing", "Control+a", "send", "Home"),
          make("composing", "Control+e", "send", "End"),
          make("composing", "Control+d", "send", "Delete"),
          make("composing", "Control+k", "send", "Shift+Delete"),
          make("composing", "Control+h", "send", "BackSpace"),
          make("composing", "Control+g", "send", "Escape"),
          make("composing", "Control+bracketleft", "send", "Escape"),
          make("composing", "Control+y", "send", "Page_Up"),
          make("composing", "Alt+v", "send", "Page_Up"),
          make("composing", "Control+v", "send", "Page_Down"),
      };
    case ShortcutPresetId::kMoveByWordWithTab:
      return {
          make("composing", "ISO_Left_Tab", "send", "Shift+Left"),
          make("composing", "Shift+Tab", "send", "Shift+Left"),
          make("composing", "Tab", "send", "Shift+Right"),
      };
    case ShortcutPresetId::kRotateCandidateWithTab:
      return {};
  }
  return {};
}

std::vector<std::pair<std::string, std::string>> GetRotateTabSelectorEntries() {
  return {
      {"ISO_Left_Tab", "previous_candidate"},
      {"Shift+Tab", "previous_candidate"},
      {"Tab", "next_candidate"},
  };
}

ShortcutValidationResult ValidateAlternativeSelectKeys(
    std::string_view value,
    int required_page_size) {
  ShortcutValidationResult res;
  ValidateAlternativeSelectKeysInternal(value, required_page_size, &res);
  return res;
}

ShortcutSnapshot ReadShortcutSettings(RimeApi* rime,
                                      RimeLeversApi* /*levers*/,
                                      const ShortcutReadRequest& request) {
  ShortcutSnapshot snap;
  snap.user_dir = request.user_dir;
  snap.shared_dir = request.shared_dir;
  if (!rime) {
    snap.code = "rime_api_unavailable";
    snap.diagnostic = "RimeApi unavailable";
    return snap;
  }

  snap.catalog = ReadSchemaCatalog(rime, request.user_dir, request.shared_dir);
  if (!snap.catalog.ok) {
    snap.code = snap.catalog.error_code.empty() ? "schema_list_failed"
                                                : snap.catalog.error_code;
    snap.diagnostic = "Failed to enumerate enabled schemas";
    return snap;
  }

  // Respect preferred_schema_id when it is an enabled schema member.
  if (!request.preferred_schema_id.empty()) {
    for (const auto& s : snap.catalog.schemas) {
      if (CanonicalizeConfigTargetSchemaId(s.schema_id) ==
          CanonicalizeConfigTargetSchemaId(request.preferred_schema_id)) {
        snap.selected_schema_id = s.schema_id;
        break;
      }
    }
  }
  if (snap.selected_schema_id.empty()) {
    snap.selected_schema_id = snap.catalog.selected_schema_id;
  }

  // Discover unresolved multi-target batches without touching disk.
  snap.unresolved_batches = DiscoverUnresolvedBatchTransactions(request.user_dir);
  for (const auto& ub : snap.unresolved_batches) {
    snap.unresolved_batch_dirs.push_back(
        ConfigurationCoordinator::WideToUtf8(ub.transaction_dir.wstring()));
  }

  const ConfigTarget default_target{ConfigTargetKind::kDefault, ""};
  const ConfigTarget weasel_target{ConfigTargetKind::kWeasel, ""};

  auto load_doc = [&](const ConfigTarget& t) -> ShortcutDocument& {
    const ConfigTarget canon = CanonicalizeConfigTarget(t);
    auto& entry = snap.documents[canon];
    entry.doc = ReadCustomDocumentSnapshot(request.user_dir, canon);
    if (entry.doc.ok) {
      entry.binding_family =
          InspectShortcutBindingFamily(entry.doc.utf8_bytes, canon.kind);
      if (!entry.binding_family.valid_yaml ||
          !entry.binding_family.supported) {
        entry.unsupported_yaml = true;
        entry.diagnostic = entry.binding_family.diagnostic;
      }
      entry.metadata =
          ParseShortcutManagedMetadata(entry.doc.utf8_bytes, canon);
      if (entry.metadata.ownership_conflict) {
        entry.ownership_conflict = true;
        entry.diagnostic = entry.metadata.diagnostic;
      }
    } else {
      entry.unsupported_yaml = true;
      entry.diagnostic = entry.doc.diagnostic;
    }
    return entry;
  };

  ShortcutDocument& default_doc = load_doc(default_target);
  ShortcutDocument& weasel_doc = load_doc(weasel_target);

  // Read deployed `default` config & source `default.yaml`.
  std::vector<AttributedSourceEntry> default_source_entries;
  std::map<std::string, std::string> default_kb_raw_fields;
  {
    fs::path def_src_path;
    std::string def_src_bytes;
    if (LocateVerifiedYamlFile(request.user_dir, request.shared_dir,
                               "default.yaml", &def_src_path, &def_src_bytes,
                               &snap.global.default_source_fingerprint,
                               &snap.dependency_file_sha256s,
                               &snap.resolved_source_files)) {
      weasel::SkinYamlNode def_root;
      std::vector<weasel::SkinYamlEvent> def_events;
      if (ParseSourceYamlRoot(def_src_bytes, &def_root, &def_events)) {
        snap.default_source_verified = true;
        CollectNonBindingsKeyBinderRawFields(def_root, def_src_bytes,
                                             def_events, false,
                                             &default_kb_raw_fields);
        if (const auto* kb = LookupYamlNodePath(def_root, "key_binder/bindings")) {
          std::set<std::string> stack;
          if (!ResolveSourceBindingsNode(
                  request.user_dir, request.shared_dir, "default.yaml",
                  def_src_bytes, def_events, *kb, ShortcutOrigin::kDefault,
                  "default.yaml", 0, &stack, &snap.dependency_file_sha256s,
                  &default_source_entries, &snap.resolved_source_files)) {
            snap.default_attribution_exact = false;
            snap.diagnostics.push_back(
                "default.yaml key_binder/bindings resolution incomplete");
          }
        }
        if (const auto* hk = LookupYamlNodePath(def_root, "switcher/hotkeys")) {
          if (hk->kind == weasel::SkinYamlNode::Kind::kSequence) {
            for (const auto& item : hk->seq) {
              if (item.kind == weasel::SkinYamlNode::Kind::kScalar)
                snap.global.default_switcher_hotkeys.push_back(item.scalar);
            }
          }
        }
        if (const auto* ask =
                LookupYamlNodePath(def_root, "menu/alternative_select_keys")) {
          if (ask->kind == weasel::SkinYamlNode::Kind::kScalar)
            snap.global.default_source_alt_select_keys = ask->scalar;
        }
        static const char* const kAsciiFlags[] = {
            "good_old_caps_lock", "inline_uppercase", "inline_keypad"};
        for (const char* af : kAsciiFlags) {
          const std::string p = std::string("ascii_composer/") + af;
          if (const auto* fn = LookupYamlNodePath(def_root, p)) {
            if (fn->kind == weasel::SkinYamlNode::Kind::kScalar) {
              snap.global.default_source_ascii_flags[af] =
                  (fn->scalar == "true" || fn->scalar == "1" ||
                   fn->scalar == "yes" || fn->scalar == "on");
            }
          }
        }
        if (const auto* sw =
                LookupYamlNodePath(def_root, "ascii_composer/switch_key")) {
          if (sw->kind == weasel::SkinYamlNode::Kind::kMapping) {
            for (const auto& [k, v] : sw->map) {
              if (v.kind == weasel::SkinYamlNode::Kind::kScalar)
                snap.global.default_source_ascii_switch_keys[k] = v.scalar;
            }
          }
        }
        auto read_src_proc_map =
            [&](const weasel::SkinYamlNode& root_n, const std::string& path,
                std::map<std::string, std::map<std::string, std::string>>* out_m) {
              if (const auto* mn = LookupYamlNodePath(root_n, path)) {
                if (mn->kind == weasel::SkinYamlNode::Kind::kMapping) {
                  std::map<std::string, std::string> entries;
                  for (const auto& [k, v] : mn->map) {
                    if (v.kind == weasel::SkinYamlNode::Kind::kScalar)
                      entries[k] = v.scalar;
                  }
                  (*out_m)[path] = std::move(entries);
                }
              }
            };
        read_src_proc_map(def_root, "ascii_composer/bindings",
                          &snap.global.default_source_processor_maps);
        for (const char* lay : kSelectorLayouts) {
          read_src_proc_map(def_root, ProcessorMapConfigPath("selector", lay),
                            &snap.global.default_source_processor_maps);
        }
        for (const char* lay : kNavigatorLayouts) {
          read_src_proc_map(def_root, ProcessorMapConfigPath("navigator", lay),
                            &snap.global.default_source_processor_maps);
        }
      }
    }

    ScopedRimeConfig def_cfg{rime};
    if (RIME_PROVIDED(rime, config_open) &&
        rime->config_open("default", &def_cfg.cfg)) {
      def_cfg.open = true;
      snap.global.switcher_hotkeys =
          ReadConfigStringSeq(rime, &def_cfg.cfg, "switcher/hotkeys", 64u);
      snap.global.switcher_overridden =
          default_doc.doc.utf8_bytes.find("switcher/hotkeys") !=
          std::string::npos;
      int ps = 5;
      if (RIME_PROVIDED(rime, config_get_int) &&
          rime->config_get_int(&def_cfg.cfg, "menu/page_size", &ps) && ps > 0) {
        snap.global.page_size = ps;
      }
      snap.global.alternative_select_keys = ReadConfigStringFull(
          rime, &def_cfg.cfg, "menu/alternative_select_keys");

      {
        bool af_val = false;
        if (ReadConfigBoolOptional(rime, &def_cfg.cfg,
                                   "ascii_composer/good_old_caps_lock",
                                   &af_val)) {
          snap.global.ascii_good_old_caps_lock = af_val;
          snap.global.deployed_ascii_flags["good_old_caps_lock"] = af_val;
        }
        if (ReadConfigBoolOptional(rime, &def_cfg.cfg,
                                   "ascii_composer/inline_uppercase",
                                   &af_val)) {
          snap.global.ascii_inline_uppercase = af_val;
          snap.global.deployed_ascii_flags["inline_uppercase"] = af_val;
        }
        if (ReadConfigBoolOptional(rime, &def_cfg.cfg,
                                   "ascii_composer/inline_keypad", &af_val)) {
          snap.global.ascii_inline_keypad = af_val;
          snap.global.deployed_ascii_flags["inline_keypad"] = af_val;
        }
      }

      for (const auto& [k, v] : ReadConfigStringMap(
               rime, &def_cfg.cfg, "ascii_composer/switch_key")) {
        snap.global.ascii_switch_keys[k] = v;
      }
      snap.global.ascii_composer_bindings = ReadProcessorBindings(
          rime, &def_cfg.cfg, "ascii_composer", "", -1, &request.resolver);
      for (const char* lay : kSelectorLayouts) {
        auto bs = ReadProcessorBindings(rime, &def_cfg.cfg, "selector", lay, -1,
                                        &request.resolver);
        snap.global.selector_bindings.insert(
            snap.global.selector_bindings.end(), bs.begin(), bs.end());
      }
      for (const char* lay : kNavigatorLayouts) {
        auto bs = ReadProcessorBindings(rime, &def_cfg.cfg, "navigator", lay,
                                        -1, &request.resolver);
        snap.global.navigator_bindings.insert(
            snap.global.navigator_bindings.end(), bs.begin(), bs.end());
      }

      bool trunc = false;
      snap.global.default_effective_rules = ReadDeployedBindings(
          rime, &def_cfg.cfg, "default", &request.resolver, &trunc);
      snap.default_bindings_truncated = trunc;
      if (trunc) {
        snap.default_attribution_exact = false;
        snap.diagnostics.push_back(
            "default key_binder/bindings exceeded 4096-entry limit");
      }
    }
  }

  for (const auto& e : default_source_entries) {
    snap.global.default_source_bindings.push_back(e.item);
  }

  // Combine resolved default source with default.custom.yaml for attribution.
  std::vector<AttributedSourceEntry> resolved_default_with_custom;
  if (default_doc.binding_family.has_direct_bindings) {
    for (size_t i = 0; i < default_doc.binding_family.direct_items.size(); ++i) {
      AttributedSourceEntry ae;
      ae.item = default_doc.binding_family.direct_items[i];
      ae.origin = (default_doc.metadata.present &&
                   default_doc.metadata.mode ==
                       ShortcutManagedMode::kGlobalProjection)
                      ? ShortcutOrigin::kDefault
                      : ShortcutOrigin::kUserCustom;
      ae.source_path = ConfigTargetFilename(default_target);
      ae.in_custom_append = false;
      ae.custom_item_index = i;
      resolved_default_with_custom.push_back(std::move(ae));
    }
  } else {
    resolved_default_with_custom = default_source_entries;
  }
  if (default_doc.binding_family.has_append_bindings) {
    for (size_t i = 0; i < default_doc.binding_family.append_items.size(); ++i) {
      AttributedSourceEntry ae;
      ae.item = default_doc.binding_family.append_items[i];
      ae.origin = ShortcutOrigin::kUserCustom;
      ae.source_path = ConfigTargetFilename(default_target);
      ae.in_custom_append = true;
      ae.custom_item_index = i;
      resolved_default_with_custom.push_back(std::move(ae));
    }
  }
  {
    std::string diag;
    const bool attr_ok = AttributeCompiledRules(
        resolved_default_with_custom, default_doc.metadata, default_target,
        default_target, &snap.global.default_effective_rules, &diag);
    snap.default_attribution_exact = snap.default_attribution_exact && attr_ok;
    if (!diag.empty()) {
      snap.diagnostics.push_back("default: " + diag);
    }
    // R4-P1-02: Propagate global attribution back onto
    // resolved_default_with_custom BEFORE appending disabled entries so
    // imported default.custom.yaml Hare-managed rules retain consistent
    // kHareManaged attribution & preset_origin="default" on schema reads.
    if (attr_ok && snap.global.default_effective_rules.size() ==
                       resolved_default_with_custom.size()) {
      for (size_t i = 0; i < resolved_default_with_custom.size(); ++i) {
        auto& dr = snap.global.default_effective_rules[i];
        dr.preset_origin = "default";
        auto& ae = resolved_default_with_custom[i];
        ae.origin = dr.origin;
        ae.hare_managed = (dr.origin == ShortcutOrigin::kHareManaged);
        ae.preset_origin = "default";
      }
    } else {
      std::set<std::string> global_managed_keys;
      if (default_doc.metadata.present && default_doc.metadata.valid) {
        for (const auto& me : default_doc.metadata.entries) {
          if (me.enabled &&
              (me.op == "add" || me.op == "override" || me.op == "edit")) {
            global_managed_keys.insert(me.semantic_id + "#" +
                                       std::to_string(me.occurrence));
          }
        }
      }
      const std::string def_custom_fname =
          CanonicalizeConfigTargetSchemaId(ConfigTargetFilename(default_target));
      std::map<std::string, size_t> def_occ;
      for (auto& dr : snap.global.default_effective_rules) {
        dr.preset_origin = "default";
      }
      for (auto& ae : resolved_default_with_custom) {
        ae.preset_origin = "default";
        if (CanonicalizeConfigTargetSchemaId(ae.source_path) ==
            def_custom_fname) {
          const std::string sem =
              ae.item.semantic_fingerprint.empty()
                  ? ComputeBindingSemanticId(ae.item.when, ae.item.accept,
                                             ae.item.action, ae.item.payload,
                                             ae.item.raw_yaml)
                  : ae.item.semantic_fingerprint;
          const size_t occ = def_occ[sem]++;
          if (global_managed_keys.count(sem + "#" + std::to_string(occ)) > 0) {
            ae.origin = ShortcutOrigin::kHareManaged;
            ae.hare_managed = true;
          }
        }
      }
    }
    // Surface disabled Hare-managed entries so kRestoreRule can re-enable them.
    if (default_doc.metadata.present && default_doc.metadata.valid) {
      for (const auto& me : default_doc.metadata.entries) {
        if (!me.enabled && (me.op == "add" || me.op == "override")) {
          ShortcutRule dr;
          dr.id = "disabled:" + me.id;
          NormalizeKeyTextForRule(me.accept, ShortcutKeyPurpose::kAccept,
                                  &request.resolver, &dr.event);
          dr.condition = ParseShortcutCondition(me.when);
          dr.action.kind = ParseShortcutActionKind(me.action);
          dr.action.payload = me.payload;
          dr.action.original_payload = me.payload;
          dr.origin = ShortcutOrigin::kHareManaged;
          dr.original_target = default_target;
          dr.source_path = ConfigTargetFilename(default_target);
          dr.semantic_fingerprint = me.semantic_id;
          dr.occurrence = me.occurrence;
          dr.pair_id = me.pair_id;
          dr.disabled_managed = true;
          snap.global.default_effective_rules.push_back(std::move(dr));
        }
      }
    }
  }

  // Read deployed `weasel` config and source `weasel.yaml` for `style/paging_on_scroll`.
  {
    fs::path w_src_path;
    std::string w_src_bytes;
    if (LocateVerifiedYamlFile(request.user_dir, request.shared_dir,
                               "weasel.yaml", &w_src_path, &w_src_bytes,
                               nullptr, &snap.dependency_file_sha256s,
                               &snap.resolved_source_files)) {
      weasel::SkinYamlNode wroot;
      if (ParseSourceYamlRoot(w_src_bytes, &wroot)) {
        if (const auto* pn =
                LookupYamlNodePath(wroot, "style/paging_on_scroll")) {
          if (pn->kind == weasel::SkinYamlNode::Kind::kScalar) {
            snap.global.default_source_paging_on_scroll =
                (pn->scalar == "true" || pn->scalar == "1" ||
                 pn->scalar == "yes" || pn->scalar == "on");
          }
        }
      }
    }
    ScopedRimeConfig w_cfg{rime};
    if (RIME_PROVIDED(rime, config_open) &&
        rime->config_open("weasel", &w_cfg.cfg)) {
      w_cfg.open = true;
      snap.global.paging_on_scroll_present = ReadConfigBoolOptional(
          rime, &w_cfg.cfg, "style/paging_on_scroll",
          &snap.global.paging_on_scroll);
    }
    snap.global.paging_on_scroll_overridden =
        weasel_doc.doc.utf8_bytes.find("style/paging_on_scroll") !=
        std::string::npos;
  }

  // Detect default.custom.yaml source drift against stored base_fingerprint.
  if (default_doc.metadata.present && default_doc.metadata.valid &&
      !default_doc.metadata.base_fingerprint.empty()) {
    std::string cur_base_fp;
    ComputeCanonicalShortcutBaseFingerprint(snap, nullptr, "default", {},
                                            &cur_base_fp);
    if (!cur_base_fp.empty() &&
        cur_base_fp != default_doc.metadata.base_fingerprint) {
      default_doc.source_changed = true;
    }
  }

  // Read every enabled schema snapshot.
  uint64_t combined_fp = 14695981039346656037ULL;
  combined_fp = Fnv1a64(combined_fp, default_doc.doc.sha256);
  combined_fp = Fnv1a64(combined_fp, "|");
  combined_fp = Fnv1a64(combined_fp, weasel_doc.doc.sha256);
  combined_fp = Fnv1a64(combined_fp, "|");

  for (const auto& sc_target : snap.catalog.schemas) {
    const std::string& sid = sc_target.schema_id;
    const ConfigTarget ct{ConfigTargetKind::kSchema, sid};
    ShortcutDocument& sc_doc = load_doc(ct);
    combined_fp = Fnv1a64(combined_fp, sid);
    combined_fp = Fnv1a64(combined_fp, "=");
    combined_fp = Fnv1a64(combined_fp, sc_doc.doc.sha256);
    combined_fp = Fnv1a64(combined_fp, ";");

    ShortcutSchemaSnapshot ss;
    ss.target = sc_target;
    ss.default_source_bindings = snap.global.default_source_bindings;

    // Inspect schema source YAML (following parent `__include` up to depth 32).
    std::string cur_file = sid + ".schema.yaml";
    std::vector<AttributedSourceEntry> local_source_entries;
    std::set<std::string> visited_files;
    std::map<std::string, std::string> schema_kb_raw_fields;
    bool local_source_complete = true;
    for (int depth = 0; depth < kShortcutMaxDependencyDepth; ++depth) {
      if (!visited_files.insert(cur_file).second)
        break;
      fs::path p;
      std::string bytes;
      std::string src_sha;
      if (!LocateVerifiedYamlFile(request.user_dir, request.shared_dir,
                                  cur_file, &p, &bytes, &src_sha,
                                  &snap.dependency_file_sha256s,
                                  &snap.resolved_source_files)) {
        if (depth > 0)
          local_source_complete = false;
        break;
      }
      if (depth == 0) {
        ss.source_verified = true;
        ss.source_fingerprint = src_sha;
      }
      ss.import_chain.push_back(cur_file);
      weasel::SkinYamlNode root;
      std::vector<weasel::SkinYamlEvent> events;
      if (!ParseSourceYamlRoot(bytes, &root, &events)) {
        local_source_complete = false;
        break;
      }
      std::map<std::string, std::string> layer_kb;
      CollectNonBindingsKeyBinderRawFields(root, bytes, events, false,
                                           &layer_kb);
      for (auto& [k, v] : layer_kb) {
        if (schema_kb_raw_fields.count(k) == 0)
          schema_kb_raw_fields[k] = std::move(v);
      }
      if (depth == 0) {
        ss.includes_custom_patch = CheckExplicitRootPatchIncludesCustom(
            root, sid, &ss.has_explicit_root_patch);
      }
      if (ss.import_preset.empty()) {
        if (const auto* ip =
                LookupYamlNodePath(root, "key_binder/import_preset")) {
          if (ip->kind == weasel::SkinYamlNode::Kind::kNull) {
            ss.import_preset_suppressed = true;
          } else if (ip->kind == weasel::SkinYamlNode::Kind::kScalar) {
            ss.import_preset = ip->scalar;
          }
        }
      }
      if (local_source_entries.empty()) {
        if (const auto* kb = LookupYamlNodePath(root, "key_binder/bindings")) {
          std::set<std::string> stack;
          if (!ResolveSourceBindingsNode(
                  request.user_dir, request.shared_dir, cur_file, bytes,
                  events, *kb, ShortcutOrigin::kSchema, /*preset_hint=*/"", 0,
                  &stack, &snap.dependency_file_sha256s, &local_source_entries,
                  &snap.resolved_source_files)) {
            local_source_complete = false;
          }
        }
      }
      if (ss.source_alt_select_keys.empty()) {
        if (const auto* ask =
                LookupYamlNodePath(root, "menu/alternative_select_keys")) {
          if (ask->kind == weasel::SkinYamlNode::Kind::kScalar)
            ss.source_alt_select_keys = ask->scalar;
        }
      }
      static const char* const kAsciiFlags[] = {
          "good_old_caps_lock", "inline_uppercase", "inline_keypad"};
      for (const char* af : kAsciiFlags) {
        if (ss.source_ascii_flags.count(af) > 0)
          continue;
        if (const auto* fn = LookupYamlNodePath(
                root, std::string("ascii_composer/") + af)) {
          if (fn->kind == weasel::SkinYamlNode::Kind::kScalar) {
            ss.source_ascii_flags[af] =
                (fn->scalar == "true" || fn->scalar == "1" ||
                 fn->scalar == "yes" || fn->scalar == "on");
          }
        }
      }
      if (ss.source_ascii_switch_keys.empty()) {
        if (const auto* sw =
                LookupYamlNodePath(root, "ascii_composer/switch_key")) {
          if (sw->kind == weasel::SkinYamlNode::Kind::kMapping) {
            for (const auto& [k, v] : sw->map) {
              if (v.kind == weasel::SkinYamlNode::Kind::kScalar)
                ss.source_ascii_switch_keys[k] = v.scalar;
            }
          }
        }
      }
      auto read_sc_proc_map = [&](const std::string& mpath) {
        if (ss.source_processor_maps.count(mpath) > 0)
          return;
        if (const auto* mn = LookupYamlNodePath(root, mpath)) {
          if (mn->kind == weasel::SkinYamlNode::Kind::kMapping) {
            std::map<std::string, std::string> entries;
            for (const auto& [k, v] : mn->map) {
              if (v.kind == weasel::SkinYamlNode::Kind::kScalar)
                entries[k] = v.scalar;
            }
            ss.source_processor_maps[mpath] = std::move(entries);
          }
        }
      };
      read_sc_proc_map("ascii_composer/bindings");
      read_sc_proc_map("editor/bindings");
      read_sc_proc_map("chord_composer/bindings");
      for (const char* lay : kSelectorLayouts)
        read_sc_proc_map(ProcessorMapConfigPath("selector", lay));
      for (const char* lay : kNavigatorLayouts)
        read_sc_proc_map(ProcessorMapConfigPath("navigator", lay));
      if (root.Find("ascii_composer/switch_key") ||
          (root.Find("ascii_composer") &&
           LookupYamlNodePath(root, "ascii_composer/switch_key"))) {
        ss.has_local_ascii_switch_map = true;
      }
      if (root.Find("ascii_composer/bindings") ||
          (root.Find("ascii_composer") &&
           LookupYamlNodePath(root, "ascii_composer/bindings"))) {
        ss.has_local_ascii_bindings_map = true;
      }
      if (const auto* inc = root.Find("__include")) {
        if (inc->kind == weasel::SkinYamlNode::Kind::kScalar) {
          const size_t colon = inc->scalar.find(".schema:");
          if (colon != std::string::npos && colon > 0) {
            cur_file = inc->scalar.substr(0, colon) + ".schema.yaml";
            continue;
          }
        }
      }
      break;
    }

    ss.source_import_preset = ss.import_preset;
    ss.source_import_preset_suppressed = ss.import_preset_suppressed;
    if (sc_doc.binding_family.has_import_preset) {
      if (sc_doc.binding_family.import_preset_is_null) {
        ss.import_preset_suppressed = true;
        ss.import_preset.clear();
      } else {
        ss.import_preset_suppressed = false;
        ss.import_preset = sc_doc.binding_family.import_preset_value;
      }
    }
    for (const auto& e : local_source_entries) {
      ss.schema_local_source_bindings.push_back(e.item);
    }

    // Also preserve raw non-bindings key_binder/* fields from schema custom.yaml.
    std::map<std::string, std::string> custom_kb_raw_fields;
    if (sc_doc.doc.ok && !sc_doc.doc.utf8_bytes.empty()) {
      weasel::SkinYamlNode croot;
      std::vector<weasel::SkinYamlEvent> cevents;
      if (ParseSourceYamlRoot(sc_doc.doc.utf8_bytes, &croot, &cevents)) {
        CollectNonBindingsKeyBinderRawFields(croot, sc_doc.doc.utf8_bytes,
                                             cevents, true,
                                             &custom_kb_raw_fields);
      }
    }

    // Open deployed schema configuration as runtime truth.
    std::vector<std::string> deployed_kb_keys;
    ScopedRimeConfig sc_cfg{rime};
    if (RIME_PROVIDED(rime, schema_open) &&
        rime->schema_open(sid.c_str(), &sc_cfg.cfg)) {
      sc_cfg.open = true;
      ss.processor_order =
          ReadConfigStringSeq(rime, &sc_cfg.cfg, "engine/processors", 512u);
      ss.deployed_filters =
          ReadConfigStringSeq(rime, &sc_cfg.cfg, "engine/filters", 512u);
      ss.has_key_binder =
          FindProcessorOrder(ss.processor_order, "key_binder") >= 0;
      ss.has_ascii_composer =
          FindProcessorOrder(ss.processor_order, "ascii_composer") >= 0;
      ss.has_selector = FindProcessorOrder(ss.processor_order, "selector") >= 0;
      ss.has_editor = FindProcessorOrder(ss.processor_order, "editor") >= 0;
      ss.has_navigator =
          FindProcessorOrder(ss.processor_order, "navigator") >= 0;
      ss.has_chord_composer =
          FindProcessorOrder(ss.processor_order, "chord_composer") >= 0;

      for (const auto& k : ReadConfigMapKeys(rime, &sc_cfg.cfg, "key_binder")) {
        if (k == "bindings" || k == "import_preset")
          continue;
        deployed_kb_keys.push_back("key_binder/" + k);
      }

      int ps = snap.global.page_size;
      if (RIME_PROVIDED(rime, config_get_int) &&
          rime->config_get_int(&sc_cfg.cfg, "menu/page_size", &ps) && ps > 0) {
        ss.page_size = ps;
      }

      const std::string alt_keys = ReadConfigStringFull(
          rime, &sc_cfg.cfg, "menu/alternative_select_keys");
      if (!alt_keys.empty()) {
        ss.alternative_select_keys.deployed_value = alt_keys;
      }
      ss.alternative_select_keys.target = ct;
      ss.alternative_select_keys.overridden =
          sc_doc.doc.utf8_bytes.find("menu/alternative_select_keys") !=
          std::string::npos;
      ss.alternative_select_labels = ReadConfigStringSeq(
          rime, &sc_cfg.cfg, "menu/alternative_select_labels", 32u);

      ss.ascii_good_old_caps_lock = snap.global.ascii_good_old_caps_lock;
      ss.ascii_inline_uppercase = snap.global.ascii_inline_uppercase;
      ss.ascii_inline_keypad = snap.global.ascii_inline_keypad;
      {
        bool af_val = false;
        if (ReadConfigBoolOptional(rime, &sc_cfg.cfg,
                                   "ascii_composer/good_old_caps_lock",
                                   &af_val)) {
          ss.ascii_good_old_caps_lock = af_val;
          ss.deployed_ascii_flags["good_old_caps_lock"] = af_val;
        }
        if (ReadConfigBoolOptional(rime, &sc_cfg.cfg,
                                   "ascii_composer/inline_uppercase",
                                   &af_val)) {
          ss.ascii_inline_uppercase = af_val;
          ss.deployed_ascii_flags["inline_uppercase"] = af_val;
        }
        if (ReadConfigBoolOptional(rime, &sc_cfg.cfg,
                                   "ascii_composer/inline_keypad", &af_val)) {
          ss.ascii_inline_keypad = af_val;
          ss.deployed_ascii_flags["inline_keypad"] = af_val;
        }
      }

      const auto sw_map = ReadConfigStringMap(
          rime, &sc_cfg.cfg, "ascii_composer/switch_key");
      if (!sw_map.empty()) {
        ss.has_deployed_ascii_switch_keys = true;
        for (const auto& [k, v] : sw_map) {
          ss.deployed_ascii_switch_keys[k] = v;
          ss.ascii_switch_keys[k] = v;
        }
      } else {
        ss.has_deployed_ascii_switch_keys = false;
        ss.deployed_ascii_switch_keys.clear();
        ss.ascii_switch_keys = snap.global.ascii_switch_keys;
      }
      if (ss.has_deployed_ascii_switch_keys ||
          sc_doc.doc.utf8_bytes.find("ascii_composer/switch_key") !=
              std::string::npos) {
        ss.has_local_ascii_switch_map = true;
      }
      if (sc_doc.doc.utf8_bytes.find("ascii_composer/bindings") !=
          std::string::npos) {
        ss.has_local_ascii_bindings_map = true;
      }

      const int sel_ord = FindProcessorOrder(ss.processor_order, "selector");
      const int ed_ord = FindProcessorOrder(ss.processor_order, "editor");
      const int nav_ord = FindProcessorOrder(ss.processor_order, "navigator");
      const int ch_ord =
          FindProcessorOrder(ss.processor_order, "chord_composer");
      const int ac_ord =
          FindProcessorOrder(ss.processor_order, "ascii_composer");

      for (const char* lay : kSelectorLayouts) {
        auto bs = ReadProcessorBindings(rime, &sc_cfg.cfg, "selector", lay,
                                        sel_ord, &request.resolver);
        ss.selector_bindings.insert(ss.selector_bindings.end(), bs.begin(),
                                    bs.end());
      }
      ss.editor_bindings = ReadProcessorBindings(
          rime, &sc_cfg.cfg, "editor", "", ed_ord, &request.resolver);
      for (const char* lay : kNavigatorLayouts) {
        auto bs = ReadProcessorBindings(rime, &sc_cfg.cfg, "navigator", lay,
                                        nav_ord, &request.resolver);
        ss.navigator_bindings.insert(ss.navigator_bindings.end(), bs.begin(),
                                     bs.end());
      }
      if (ss.has_chord_composer) {
        ss.chord_bindings = ReadProcessorBindings(
            rime, &sc_cfg.cfg, "chord_composer", "", ch_ord, &request.resolver);
      }
      ss.ascii_composer_bindings = ReadProcessorBindings(
          rime, &sc_cfg.cfg, "ascii_composer", "", ac_ord, &request.resolver);

      ReadSpecialTriggersForSchema(rime, &sc_cfg.cfg, &request.resolver,
                                   &ss.special_triggers);
      ReadReadonlyExtensions(rime, &sc_cfg.cfg, &ss.readonly_extensions);

      bool trunc = false;
      ss.effective_rules = ReadDeployedBindings(rime, &sc_cfg.cfg, sid,
                                                &request.resolver, &trunc);
      ss.bindings_truncated = trunc;
      if (trunc) {
        snap.diagnostics.push_back(sid +
                                   ": key_binder/bindings exceeded 4096-entry limit");
      }
    }

    // Build expected ordered source sequence & verbatim key_binder/* raw fields.
    std::vector<AttributedSourceEntry> expected_entries;
    std::map<std::string, std::string> preset_kb_raw_fields;
    bool preset_source_complete = true;
    size_t imported_prefix_count = 0;
    if (!ss.import_preset_suppressed && !ss.import_preset.empty()) {
      if (ss.import_preset == "default") {
        preset_kb_raw_fields = default_kb_raw_fields;
        if (default_doc.doc.ok && !default_doc.doc.utf8_bytes.empty()) {
          weasel::SkinYamlNode dcroot;
          std::vector<weasel::SkinYamlEvent> dcevents;
          if (ParseSourceYamlRoot(default_doc.doc.utf8_bytes, &dcroot,
                                  &dcevents)) {
            CollectNonBindingsKeyBinderRawFields(
                dcroot, default_doc.doc.utf8_bytes, dcevents, true,
                &preset_kb_raw_fields);
          }
        }
        expected_entries.insert(expected_entries.end(),
                                resolved_default_with_custom.begin(),
                                resolved_default_with_custom.end());
        imported_prefix_count = resolved_default_with_custom.size();
      } else {
        fs::path pp;
        std::string pbytes;
        const std::string preset_file = ss.import_preset + ".yaml";
        if (LocateVerifiedYamlFile(request.user_dir, request.shared_dir,
                                   preset_file, &pp, &pbytes, nullptr,
                                   &snap.dependency_file_sha256s,
                                   &snap.resolved_source_files)) {
          weasel::SkinYamlNode proot;
          std::vector<weasel::SkinYamlEvent> pevents;
          if (ParseSourceYamlRoot(pbytes, &proot, &pevents)) {
            CollectNonBindingsKeyBinderRawFields(proot, pbytes, pevents, false,
                                                 &preset_kb_raw_fields);
            if (const auto* pkb =
                    LookupYamlNodePath(proot, "key_binder/bindings")) {
              std::set<std::string> stack;
              if (!ResolveSourceBindingsNode(
                      request.user_dir, request.shared_dir, preset_file, pbytes,
                      pevents, *pkb, ShortcutOrigin::kDefault, preset_file, 0,
                      &stack, &snap.dependency_file_sha256s,
                      &expected_entries, &snap.resolved_source_files)) {
                preset_source_complete = false;
              }
            }
          } else {
            preset_source_complete = false;
          }
        } else {
          preset_source_complete = false;
        }
        for (const auto& pe : expected_entries) {
          ss.preset_source_bindings.push_back(pe.item);
        }
        imported_prefix_count = expected_entries.size();
      }
    } else if (sc_doc.metadata.present && sc_doc.metadata.valid &&
               sc_doc.metadata.mode ==
                   ShortcutManagedMode::kDetachedProjection) {
      // R2-P1-03: Even when detached (`import_preset: null`), keep resolving
      // the metadata's recorded original preset so source_changed detection
      // and kRebaseProjection reconstruct from the latest upstream source!
      const std::string orig_preset =
          sc_doc.metadata.has_import_preset_original
              ? (sc_doc.metadata.import_preset_was_present
                     ? sc_doc.metadata.import_preset_original
                     : std::string())
              : (ss.source_import_preset_suppressed ? std::string()
                                                    : ss.source_import_preset);
      if (!orig_preset.empty() && orig_preset != "default") {
        fs::path pp;
        std::string pbytes;
        const std::string preset_file = orig_preset + ".yaml";
        if (LocateVerifiedYamlFile(request.user_dir, request.shared_dir,
                                   preset_file, &pp, &pbytes, nullptr,
                                   &snap.dependency_file_sha256s,
                                   &snap.resolved_source_files)) {
          weasel::SkinYamlNode proot;
          std::vector<weasel::SkinYamlEvent> pevents;
          if (ParseSourceYamlRoot(pbytes, &proot, &pevents)) {
            if (const auto* pkb =
                    LookupYamlNodePath(proot, "key_binder/bindings")) {
              std::set<std::string> stack;
              std::vector<AttributedSourceEntry> pentries;
              if (ResolveSourceBindingsNode(
                      request.user_dir, request.shared_dir, preset_file, pbytes,
                      pevents, *pkb, ShortcutOrigin::kDefault, preset_file, 0,
                      &stack, &snap.dependency_file_sha256s, &pentries,
                      &snap.resolved_source_files)) {
                for (const auto& pe : pentries)
                  ss.preset_source_bindings.push_back(pe.item);
              }
            }
          }
        }
      }
    }

    // Merge verbatim non-bindings key_binder/* fields in Rime precedence order.
    ss.preserved_kb_raw_fields = std::move(preset_kb_raw_fields);
    for (auto& [k, v] : schema_kb_raw_fields)
      ss.preserved_kb_raw_fields[k] = std::move(v);
    for (auto& [k, v] : custom_kb_raw_fields)
      ss.preserved_kb_raw_fields[k] = std::move(v);

    if (sc_doc.binding_family.has_direct_bindings) {
      for (size_t i = 0; i < sc_doc.binding_family.direct_items.size(); ++i) {
        AttributedSourceEntry ae;
        ae.item = sc_doc.binding_family.direct_items[i];
        ae.origin = (sc_doc.metadata.present &&
                     (sc_doc.metadata.mode ==
                          ShortcutManagedMode::kLocalProjection ||
                      sc_doc.metadata.mode ==
                          ShortcutManagedMode::kDetachedProjection))
                        ? ShortcutOrigin::kSchema
                        : ShortcutOrigin::kUserCustom;
        ae.source_path = ConfigTargetFilename(ct);
        ae.in_custom_append = false;
        ae.custom_item_index = i;
        expected_entries.push_back(std::move(ae));
      }
    } else {
      expected_entries.insert(expected_entries.end(),
                              local_source_entries.begin(),
                              local_source_entries.end());
    }
    if (sc_doc.binding_family.has_append_bindings) {
      for (size_t i = 0; i < sc_doc.binding_family.append_items.size(); ++i) {
        AttributedSourceEntry ae;
        ae.item = sc_doc.binding_family.append_items[i];
        ae.origin = ShortcutOrigin::kUserCustom;
        ae.source_path = ConfigTargetFilename(ct);
        ae.in_custom_append = true;
        ae.custom_item_index = i;
        expected_entries.push_back(std::move(ae));
      }
    }

    ss.attribution_exact =
        !ss.bindings_truncated && local_source_complete &&
        preset_source_complete &&
        AttributeCompiledRules(expected_entries, sc_doc.metadata,
                               default_target, ct, &ss.effective_rules,
                               &ss.attribution_diagnostic);

    // Separate schema-local attributed rules for true librime merge previews.
    if (ss.attribution_exact &&
        imported_prefix_count <= ss.effective_rules.size()) {
      ss.local_attributed_rules.assign(
          ss.effective_rules.begin() +
              static_cast<ptrdiff_t>(imported_prefix_count),
          ss.effective_rules.end());
    }

    // Surface disabled Hare-managed entries for kRestoreRule after reload.
    if (sc_doc.metadata.present && sc_doc.metadata.valid) {
      for (const auto& me : sc_doc.metadata.entries) {
        if (!me.enabled && (me.op == "add" || me.op == "override")) {
          ShortcutRule dr;
          dr.id = "disabled:" + me.id;
          NormalizeKeyTextForRule(me.accept, ShortcutKeyPurpose::kAccept,
                                  &request.resolver, &dr.event);
          dr.condition = ParseShortcutCondition(me.when);
          dr.action.kind = ParseShortcutActionKind(me.action);
          dr.action.payload = me.payload;
          dr.action.original_payload = me.payload;
          dr.origin = ShortcutOrigin::kHareManaged;
          dr.original_target = ct;
          dr.source_path = ConfigTargetFilename(ct);
          dr.semantic_fingerprint = me.semantic_id;
          dr.occurrence = me.occurrence;
          dr.pair_id = me.pair_id;
          dr.disabled_managed = true;
          ss.effective_rules.push_back(std::move(dr));
        }
      }
    }

    // P1-03: Strict materialization safety gate.
    bool missing_opaque_local = false;
    bool missing_opaque_all = false;
    for (size_t i = 0; i < ss.effective_rules.size(); ++i) {
      const auto& r = ss.effective_rules[i];
      if (r.disabled_managed)
        continue;
      if (r.is_opaque && r.raw_yaml.empty()) {
        missing_opaque_all = true;
        if (i >= imported_prefix_count)
          missing_opaque_local = true;
      }
    }
    bool missing_kb_raw = false;
    for (const auto& dk : deployed_kb_keys) {
      if (ss.preserved_kb_raw_fields.count(dk) == 0) {
        missing_kb_raw = true;
        break;
      }
    }
    if (!ss.source_verified || !ss.attribution_exact || ss.bindings_truncated) {
      ss.can_safely_materialize_local = false;
      ss.can_safely_materialize_detached = false;
      ss.materialize_block_reason =
          ss.attribution_diagnostic.empty()
              ? "incomplete_source_attribution"
              : ss.attribution_diagnostic;
    } else {
      if (missing_opaque_local) {
        ss.can_safely_materialize_local = false;
        ss.materialize_block_reason = "opaque_rule_raw_yaml_missing";
      }
      if (missing_opaque_all || missing_kb_raw) {
        ss.can_safely_materialize_detached = false;
        if (ss.materialize_block_reason.empty()) {
          ss.materialize_block_reason = missing_kb_raw
                                            ? "non_scalar_key_binder_unverified"
                                            : "opaque_rule_raw_yaml_missing";
        }
      }
    }

    // R2-P1-03 + R5-P2-01: Shared canonical source fingerprint using recorded
    // original preset when detached and resolved effective default rules.
    const std::string fp_preset =
        ResolveEffectiveBaseFingerprintPreset(ss, sc_doc.metadata);
    ComputeCanonicalShortcutBaseFingerprint(
        snap, &ss, fp_preset, snap.global.default_effective_rules,
        &ss.base_bindings_fingerprint);
    if (sc_doc.metadata.present && sc_doc.metadata.valid &&
        !sc_doc.metadata.base_fingerprint.empty() &&
        sc_doc.metadata.base_fingerprint != ss.base_bindings_fingerprint) {
      sc_doc.source_changed = true;
    }

    // Reuse PluginSettings for switch discovery (excludes hare_symbols).
    const PluginSnapshot plugins =
        ReadPluginSettings(rime, request.user_dir, request.shared_dir, sid);
    if (plugins.ok) {
      ss.switches = plugins.switches;
    }
    SymbolSettingsLocation sym_loc;
    sym_loc.user_dir = request.user_dir;
    sym_loc.shared_dir = request.shared_dir;
    sym_loc.schema_id = sid;
    ss.symbol_snapshot = ReadSymbolSettings(rime, sym_loc);

    ss.presets = ComputePresetStates(ss.effective_rules, ss.selector_bindings,
                                     &request.resolver);
    uint64_t sfp = 14695981039346656037ULL;
    sfp = Fnv1a64(sfp, ss.source_fingerprint);
    sfp = Fnv1a64(sfp, "|");
    sfp = Fnv1a64(sfp, sc_doc.doc.sha256);
    sfp = Fnv1a64(sfp, "|");
    sfp = Fnv1a64(sfp, ss.base_bindings_fingerprint);
    ss.dependency_fingerprint = (sfp == 0 ? 1ULL : sfp);
    combined_fp = Fnv1a64(combined_fp, std::to_string(ss.dependency_fingerprint));

    snap.schemas[sid] = std::move(ss);
  }

  snap.combined_dependency_fingerprint = (combined_fp == 0 ? 1ULL : combined_fp);
  snap.ok = true;
  snap.code = "ok";
  return snap;
}

ShortcutValidationResult ValidateShortcutMutation(
    const ShortcutSnapshot& snapshot,
    const ShortcutDraftSet& /*drafts*/,
    const ShortcutMutation& mutation,
    const ShortcutKeyResolver* resolver) {
  ShortcutValidationResult res;
  res.ok = false;

  if (!IsAllowedConfigTarget(mutation.target)) {
    res.code = "invalid_target";
    res.diagnostic = "Target file is outside allowlist";
    return res;
  }

  const auto doc_it = snapshot.documents.find(CanonicalizeConfigTarget(mutation.target));
  if (doc_it != snapshot.documents.end()) {
    if (doc_it->second.unsupported_yaml &&
        mutation.op != ShortcutMutationOp::kRestoreInheritance) {
      res.code = "unsupported_yaml";
      res.diagnostic = doc_it->second.diagnostic;
      return res;
    }
    if (doc_it->second.ownership_conflict &&
        mutation.op != ShortcutMutationOp::kRestoreInheritance) {
      res.code = "ownership_conflict";
      res.diagnostic = doc_it->second.diagnostic;
      return res;
    }
  }

  auto validate_rule_fields = [&](bool require_key) -> bool {
    const ShortcutCondition cond =
        ParseShortcutCondition(mutation.condition_text);
    if (cond == ShortcutCondition::kUnsupported) {
      res.code = "invalid_condition";
      res.diagnostic = "Unsupported binding condition: " + mutation.condition_text;
      return false;
    }
    if (require_key) {
      const auto parsed = ParseShortcutKey(
          mutation.key_text, ShortcutKeyPurpose::kAccept, resolver);
      if (!parsed.ok) {
        res.code = parsed.code;
        res.diagnostic = parsed.diagnostic;
        return false;
      }
      res.parsed_events.push_back(parsed.key);
    }
    switch (mutation.action_kind) {
      case ShortcutActionKind::kSend: {
        const auto sp = ParseShortcutKey(
            mutation.payload, ShortcutKeyPurpose::kSend, resolver);
        if (!sp.ok) {
          res.code = sp.code;
          res.diagnostic = "Invalid send target: " + sp.diagnostic;
          return false;
        }
        break;
      }
      case ShortcutActionKind::kSendSequence: {
        const auto sq = ValidateShortcutSequence(mutation.payload, resolver);
        if (!sq.ok) {
          res.code = sq.code;
          res.diagnostic = sq.diagnostic;
          return false;
        }
        break;
      }
      case ShortcutActionKind::kToggle:
      case ShortcutActionKind::kSetOption:
      case ShortcutActionKind::kUnsetOption: {
        if (!IsValidOptionIdentifier(mutation.payload)) {
          res.code = "invalid_option";
          res.diagnostic = "Invalid option identifier: " + mutation.payload;
          return false;
        }
        break;
      }
      case ShortcutActionKind::kSelect: {
        if (mutation.payload != ".next") {
          bool enabled = false;
          for (const auto& s : snapshot.catalog.schemas) {
            if (s.schema_id == mutation.payload) {
              enabled = true;
              break;
            }
          }
          if (!enabled) {
            res.code = "invalid_schema_target";
            res.diagnostic =
                "select target must be '.next' or an enabled schema ID";
            return false;
          }
        }
        break;
      }
      case ShortcutActionKind::kUnsupported:
      default:
        res.code = "invalid_action";
        res.diagnostic = "Binding action is required";
        return false;
    }
    return true;
  };

  if (mutation.target.kind == ConfigTargetKind::kSchema) {
    for (const auto& [sid, ss] : snapshot.schemas) {
      if (CanonicalizeConfigTargetSchemaId(sid) ==
          CanonicalizeConfigTargetSchemaId(mutation.target.schema_id)) {
        if (ss.has_explicit_root_patch && !ss.includes_custom_patch) {
          res.code = "custom_patch_not_included";
          res.diagnostic =
              "Schema explicit __patch does not include " + sid +
              ".custom.yaml";
          return res;
        }
        break;
      }
    }
  }

  auto find_schema_snap = [&](const std::string& sid)
      -> const ShortcutSchemaSnapshot* {
    const std::string want = CanonicalizeConfigTargetSchemaId(sid);
    for (const auto& [k, ss] : snapshot.schemas) {
      if (CanonicalizeConfigTargetSchemaId(k) == want)
        return &ss;
    }
    return nullptr;
  };

  auto is_valid_processor_name = [](std::string_view p) {
    return p == "selector" || p == "editor" || p == "navigator" ||
           p == "chord_composer" || p == "ascii_composer";
  };

  auto check_projection_preconditions = [&](bool detached,
                                            bool confirm_flag) -> bool {
    if (!confirm_flag) {
      res.code = "projection_confirmation_required";
      res.diagnostic =
          "Disabling or modifying inherited rules requires explicit "
          "confirmation";
      return false;
    }
    if (mutation.target.kind == ConfigTargetKind::kDefault) {
      if (!snapshot.default_source_verified ||
          !snapshot.default_attribution_exact ||
          snapshot.default_bindings_truncated) {
        res.code = "unsupported_yaml";
        res.diagnostic =
            "Default source attribution is incomplete; edit in Advanced YAML";
        return false;
      }
      for (const auto& r : snapshot.global.default_effective_rules) {
        if (!r.disabled_managed && r.is_opaque && r.raw_yaml.empty()) {
          res.code = "unsupported_yaml";
          res.diagnostic =
              "Opaque default rule cannot be reconstructed safely; edit in "
              "Advanced YAML";
          return false;
        }
      }
      return true;
    }
    const auto* ss = find_schema_snap(mutation.target.schema_id);
    if (!ss) {
      res.code = "invalid_target";
      res.diagnostic = "Schema not found in snapshot";
      return false;
    }
    if (detached && !ss->can_safely_materialize_detached) {
      res.code = "unsupported_yaml";
      res.diagnostic = ss->materialize_block_reason.empty()
                           ? "Cannot safely detach key_binder preset; edit in "
                             "Advanced YAML"
                           : ss->materialize_block_reason;
      return false;
    }
    if (!detached && !ss->can_safely_materialize_local) {
      res.code = "unsupported_yaml";
      res.diagnostic = ss->materialize_block_reason.empty()
                           ? "Cannot safely materialize local bindings; edit "
                             "in Advanced YAML"
                           : ss->materialize_block_reason;
      return false;
    }
    return true;
  };

  switch (mutation.op) {
    case ShortcutMutationOp::kAddRule:
    case ShortcutMutationOp::kOverrideRule:
    case ShortcutMutationOp::kEditRule:
      if (!validate_rule_fields(/*require_key=*/true))
        return res;
      if (mutation.op == ShortcutMutationOp::kEditRule &&
          !mutation.rule_id.empty()) {
        const auto& rules =
            (mutation.target.kind == ConfigTargetKind::kDefault)
                ? snapshot.global.default_effective_rules
                : (find_schema_snap(mutation.target.schema_id)
                       ? find_schema_snap(mutation.target.schema_id)
                             ->effective_rules
                       : snapshot.global.default_effective_rules);
        for (const auto& r : rules) {
          if (r.id == mutation.rule_id &&
              (r.origin == ShortcutOrigin::kDefault ||
               r.origin == ShortcutOrigin::kSchema ||
               IsImportedPresetRule(r, mutation.target))) {
            const bool detached = IsImportedPresetRule(r, mutation.target);
            if (!check_projection_preconditions(detached,
                                                mutation.confirm_projection)) {
              return res;
            }
            break;
          }
        }
      }
      break;
    case ShortcutMutationOp::kDisableRule:
    case ShortcutMutationOp::kDeleteRule: {
      const auto& rules =
          (mutation.target.kind == ConfigTargetKind::kDefault)
              ? snapshot.global.default_effective_rules
              : (find_schema_snap(mutation.target.schema_id)
                     ? find_schema_snap(mutation.target.schema_id)
                           ->effective_rules
                     : snapshot.global.default_effective_rules);
      bool hits_inherited = false;
      bool hits_default_from_schema = false;
      for (const auto& r : rules) {
        const bool hit =
            (r.id == mutation.rule_id) ||
            (mutation.disable_all_duplicates &&
             !mutation.expected_semantic_id.empty() &&
             r.semantic_fingerprint == mutation.expected_semantic_id);
        if (!hit)
          continue;
        if (r.origin == ShortcutOrigin::kDefault ||
            r.origin == ShortcutOrigin::kSchema ||
            IsImportedPresetRule(r, mutation.target)) {
          hits_inherited = true;
          if (IsImportedPresetRule(r, mutation.target)) {
            hits_default_from_schema = true;
          }
        }
      }
      if (hits_inherited &&
          !check_projection_preconditions(hits_default_from_schema,
                                          mutation.confirm_projection)) {
        return res;
      }
      break;
    }
    case ShortcutMutationOp::kRestoreRule:
    case ShortcutMutationOp::kRestoreInheritance:
    case ShortcutMutationOp::kRestoreSwitcherHotkeys:
    case ShortcutMutationOp::kRestorePagingOnScroll:
    case ShortcutMutationOp::kRestoreAlternativeSelectKeys:
    case ShortcutMutationOp::kRestoreAsciiSwitchMap:
    case ShortcutMutationOp::kRestoreAsciiFlag:
    case ShortcutMutationOp::kSetPagingOnScroll:
      break;
    case ShortcutMutationOp::kRebaseProjection:
      if (!mutation.confirm_projection) {
        res.code = "projection_confirmation_required";
        res.diagnostic = "Rebasing a projection requires explicit confirmation";
        return res;
      }
      if (mutation.target.kind == ConfigTargetKind::kSchema) {
        const auto* ss = find_schema_snap(mutation.target.schema_id);
        if (!ss || !ss->source_verified || !ss->attribution_exact ||
            ss->bindings_truncated) {
          res.code = "unsupported_yaml";
          res.diagnostic =
              "Cannot rebase without complete verified source attribution";
          return res;
        }
      } else if (!snapshot.default_source_verified ||
                 !snapshot.default_attribution_exact ||
                 snapshot.default_bindings_truncated) {
        res.code = "unsupported_yaml";
        res.diagnostic =
            "Cannot rebase default projection without complete source "
            "attribution";
        return res;
      }
      break;
    case ShortcutMutationOp::kSetPreset: {
      if (!mutation.bool_value &&
          mutation.preset_id != ShortcutPresetId::kRotateCandidateWithTab) {
        const auto& rules =
            (mutation.target.kind == ConfigTargetKind::kDefault)
                ? snapshot.global.default_effective_rules
                : (find_schema_snap(mutation.target.schema_id)
                       ? find_schema_snap(mutation.target.schema_id)
                             ->effective_rules
                       : snapshot.global.default_effective_rules);
        bool hits_inherited = false;
        bool hits_default_from_schema = false;
        for (const auto& bi : GetShortcutPresetBindingItems(mutation.preset_id)) {
          const ShortcutCondition wc = ParseShortcutCondition(bi.when);
          const ShortcutActionKind wa = ParseShortcutActionKind(bi.action);
          for (const auto& r : rules) {
            if (!RuleMatches(r, wc, bi.accept, wa, bi.payload, resolver))
              continue;
            if (r.origin == ShortcutOrigin::kDefault ||
                r.origin == ShortcutOrigin::kSchema ||
                IsImportedPresetRule(r, mutation.target)) {
              hits_inherited = true;
              if (IsImportedPresetRule(r, mutation.target)) {
                hits_default_from_schema = true;
              }
            }
          }
        }
        if (hits_inherited &&
            !check_projection_preconditions(hits_default_from_schema,
                                            mutation.confirm_projection)) {
          return res;
        }
      }
      break;
    }
    case ShortcutMutationOp::kSetSwitcherHotkeys: {
      if (mutation.hotkeys.empty() ||
          mutation.hotkeys.size() > kMaxSwitcherHotkeys) {
        res.code = "invalid_hotkey_count";
        res.diagnostic = "switcher/hotkeys must contain 1 to 8 entries";
        return res;
      }
      std::vector<ShortcutKey> seen;
      for (const auto& hk : mutation.hotkeys) {
        const auto pk =
            ParseShortcutKey(hk, ShortcutKeyPurpose::kSwitcher, resolver);
        if (!pk.ok) {
          res.code = pk.code;
          res.diagnostic = pk.diagnostic;
          return res;
        }
        for (const auto& s : seen) {
          if (SameShortcutEvent(s, pk.key)) {
            res.code = "duplicate_key";
            res.diagnostic = "Duplicate switcher hotkey: " + pk.key.canonical;
            return res;
          }
        }
        seen.push_back(pk.key);
      }
      break;
    }
    case ShortcutMutationOp::kSetSymbolExpandKey: {
      if (!IsAllowedSymbolExpandKey(mutation.key_text)) {
        res.code = "invalid_key";
        res.diagnostic = "Symbol expand key must be F6, F7, F8, or F9";
        return res;
      }
      const auto* ss = find_schema_snap(mutation.schema_id);
      if (!ss || !ss->symbol_snapshot.enabled ||
          ss->symbol_snapshot.ownership != SymbolOwnershipStatus::kManaged ||
          !ss->symbol_snapshot.modules_present) {
        res.code = "symbol_readonly";
        res.diagnostic =
            "Symbol expand key is editable only for an enabled intact managed "
            "block";
        return res;
      }
      break;
    }
    case ShortcutMutationOp::kSetAlternativeSelectKeys: {
      int required_ps = snapshot.global.page_size;
      if (mutation.target.kind == ConfigTargetKind::kDefault) {
        for (const auto& [sid, ss] : snapshot.schemas) {
          if (!ss.alternative_select_keys.overridden &&
              ss.page_size > required_ps) {
            required_ps = ss.page_size;
          }
        }
      } else if (const auto* ss = find_schema_snap(mutation.schema_id)) {
        required_ps = ss->page_size;
      }
      if (!ValidateAlternativeSelectKeysInternal(mutation.payload, required_ps,
                                                 &res)) {
        return res;
      }
      break;
    }
    case ShortcutMutationOp::kSetAsciiSwitchKey: {
      const bool is_caps = (mutation.field_key == "Caps_Lock");
      if (!IsKnownAsciiComposerKeyName(mutation.field_key)) {
        res.code = "invalid_key";
        res.diagnostic =
            "Unknown ascii_composer/switch_key key: " + mutation.field_key;
        return res;
      }
      if (!IsValidAsciiSwitchKeyValue(mutation.payload, is_caps)) {
        res.code = is_caps ? "caps_lock_coerced_value" : "invalid_action";
        res.diagnostic =
            is_caps ? "Caps_Lock only permits noop, commit_text, commit_code, "
                      "or clear"
                    : "Invalid ascii_composer/switch_key action: " +
                          mutation.payload;
        return res;
      }
      break;
    }
    case ShortcutMutationOp::kSetAsciiFlag: {
      if (mutation.field_key != "good_old_caps_lock" &&
          mutation.field_key != "inline_uppercase" &&
          mutation.field_key != "inline_keypad") {
        res.code = "invalid_field";
        res.diagnostic = "Unknown ascii_composer flag: " + mutation.field_key;
        return res;
      }
      break;
    }
    case ShortcutMutationOp::kSetAsciiBinding:
    case ShortcutMutationOp::kSetProcessorBinding: {
      const std::string proc =
          (mutation.op == ShortcutMutationOp::kSetAsciiBinding)
              ? "ascii_composer"
              : mutation.field_key;
      if (!is_valid_processor_name(proc)) {
        res.code = "invalid_field";
        res.diagnostic = "Unknown processor map: " + proc;
        return res;
      }
      const auto pk = ParseShortcutKey(
          mutation.key_text, ShortcutKeyPurpose::kProcessorMap, resolver);
      if (!pk.ok) {
        res.code = pk.code;
        res.diagnostic = pk.diagnostic;
        return res;
      }
      if (!IsValidProcessorAction(proc, mutation.payload)) {
        res.code = "invalid_action";
        res.diagnostic =
            "Invalid action '" + mutation.payload + "' for " + proc;
        return res;
      }
      break;
    }
    case ShortcutMutationOp::kRemoveAsciiBinding:
    case ShortcutMutationOp::kRemoveProcessorBinding: {
      const std::string proc =
          (mutation.op == ShortcutMutationOp::kRemoveAsciiBinding)
              ? "ascii_composer"
              : mutation.field_key;
      if (!is_valid_processor_name(proc)) {
        res.code = "invalid_field";
        res.diagnostic = "Unknown processor map: " + proc;
        return res;
      }
      const auto pk = ParseShortcutKey(
          mutation.key_text, ShortcutKeyPurpose::kProcessorMap, resolver);
      if (!pk.ok) {
        res.code = pk.code;
        res.diagnostic = pk.diagnostic;
        return res;
      }
      break;
    }
    case ShortcutMutationOp::kRestoreProcessorMap:
      if (!is_valid_processor_name(mutation.field_key)) {
        res.code = "invalid_field";
        res.diagnostic = "Unknown processor map: " + mutation.field_key;
        return res;
      }
      break;
    default:
      res.code = "unsupported_mutation";
      res.diagnostic = "Unsupported shortcut mutation operation";
      return res;
  }

  res.ok = true;
  res.code = "ok";
  return res;
}

std::vector<ShortcutConflict> AnalyzeShortcutConflicts(
    const ShortcutProjection& projection,
    const ShortcutSnapshot* snapshot) {
  std::vector<ShortcutConflict> conflicts;

  // Duplicate switcher hotkeys check.
  std::vector<ShortcutKey> sw_keys;
  for (const auto& hk : projection.switcher_hotkeys) {
    const auto pk = ParseShortcutKey(hk, ShortcutKeyPurpose::kSwitcher, nullptr);
    if (!pk.ok)
      continue;
    for (const auto& prev : sw_keys) {
      if (SameShortcutEvent(prev, pk.key)) {
        conflicts.push_back(MakeConflict(
            ShortcutConflictSeverity::kError, "duplicate_switcher_hotkey", "",
            pk.key.canonical, "always", {}, {hk}));
        break;
      }
    }
    sw_keys.push_back(pk.key);
  }

  for (const auto& [sid, ps] : projection.schemas) {
    const ShortcutSchemaSnapshot* base_ss = nullptr;
    if (snapshot) {
      const auto it = snapshot->schemas.find(sid);
      if (it != snapshot->schemas.end())
        base_ss = &it->second;
    }

    // 1. Switcher hotkey vs hare_symbols/expand_key (all enabled schemas).
    if (ps.symbol_enabled && !ps.symbol_expand_key.empty()) {
      const auto sym_pk = ParseShortcutKey(ps.symbol_expand_key,
                                           ShortcutKeyPurpose::kAccept, nullptr);
      if (sym_pk.ok) {
        for (const auto& hk : sw_keys) {
          if (SameShortcutEvent(hk, sym_pk.key)) {
            conflicts.push_back(MakeConflict(
                ShortcutConflictSeverity::kError, "switcher_symbol_conflict",
                sid, sym_pk.key.canonical, "always", {},
                {sid, ps.symbol_expand_key}, "switcher"));
          }
        }
        // symbols.lua:492-524 disables expansion on ANY matching key_binder
        // binding (even shadowed!), editor/navigator/selector binding, or trigger.
        for (const auto& r : ps.effective_rules) {
          if (r.disabled_managed)
            continue;
          if (r.event.keycode != 0 && SameShortcutEvent(r.event, sym_pk.key)) {
            conflicts.push_back(MakeConflict(
                ShortcutConflictSeverity::kError, "symbol_key_reserved", sid,
                sym_pk.key.canonical, ShortcutConditionString(r.condition),
                {r.id}, {sid, ps.symbol_expand_key, "key_binder/bindings"}));
          }
        }
        auto check_pmap = [&](const std::vector<ShortcutProcessorBinding>& bs,
                              const char* label) {
          for (const auto& b : bs) {
            if (b.key.keycode != 0 && SameShortcutEvent(b.key, sym_pk.key)) {
              conflicts.push_back(MakeConflict(
                  ShortcutConflictSeverity::kError, "symbol_key_reserved", sid,
                  sym_pk.key.canonical, "always", {b.id},
                  {sid, ps.symbol_expand_key, label}));
            }
          }
        };
        check_pmap(ps.editor_bindings, "editor/bindings");
        check_pmap(ps.navigator_bindings, "navigator/bindings");
        check_pmap(ps.selector_bindings, "selector/bindings");
        if (base_ss) {
          for (const auto& tr : base_ss->special_triggers) {
            if (!tr.is_char_set &&
                (tr.path == "key_binder/tips_key" ||
                 tr.path == "super_tips/tips_key" ||
                 tr.path == "tips/key" ||
                 tr.path == "key_binder/search") &&
                tr.parsed_key.keycode != 0 &&
                SameShortcutEvent(tr.parsed_key, sym_pk.key)) {
              conflicts.push_back(MakeConflict(
                  ShortcutConflictSeverity::kError, "symbol_key_reserved", sid,
                  sym_pk.key.canonical, "always", {},
                  {sid, ps.symbol_expand_key, tr.path}));
            }
          }
        }
      }
    }

    // 2. Same-event/same-condition duplicates inside key_binder/bindings.
    for (size_t i = 0; i < ps.effective_rules.size(); ++i) {
      const auto& a = ps.effective_rules[i];
      if (a.disabled_managed || a.unsupported || a.event.keycode == 0)
        continue;
      // Switcher pre-empts key_binder unconditionally (engine.cc:528-551).
      for (const auto& hk : sw_keys) {
        if (SameShortcutEvent(hk, a.event)) {
          conflicts.push_back(MakeConflict(
              ShortcutConflictSeverity::kReview, "switcher_preempts_rule", sid,
              a.event.canonical, ShortcutConditionString(a.condition), {a.id},
              {sid, a.event.canonical}, "switcher"));
        }
      }
      for (size_t j = i + 1u; j < ps.effective_rules.size(); ++j) {
        const auto& b = ps.effective_rules[j];
        if (b.disabled_managed || b.unsupported || b.event.keycode == 0)
          continue;
        if (!SameShortcutEvent(a.event, b.event))
          continue;
        if (a.condition == b.condition) {
          const bool same_act = (a.action.kind == b.action.kind &&
                                 a.action.payload == b.action.payload);
          conflicts.push_back(MakeConflict(
              same_act ? ShortcutConflictSeverity::kInfo
                       : ShortcutConflictSeverity::kReview,
              same_act ? "duplicate_identical_rule" : "rule_shadowed", sid,
              a.event.canonical, ShortcutConditionString(a.condition),
              {a.id, b.id},
              {a.event.canonical, ShortcutActionKindString(a.action.kind),
               ShortcutActionKindString(b.action.kind)},
              same_act ? "later_rule" : "later_rule"));
          conflicts.back().winner_description = b.id;
        } else {
          // Different conditions: priority order determines effective winner.
          const bool a_wins = ShortcutConditionPriority(a.condition) <
                              ShortcutConditionPriority(b.condition);
          conflicts.push_back(MakeConflict(
              ShortcutConflictSeverity::kInfo, "condition_overlap", sid,
              a.event.canonical,
              std::string(ShortcutConditionString(a.condition)) + "/" +
                  ShortcutConditionString(b.condition),
              {a.id, b.id},
              {a.event.canonical, ShortcutConditionString(a.condition),
               ShortcutConditionString(b.condition)},
              "higher_priority_condition"));
          conflicts.back().winner_description = a_wins ? a.id : b.id;
        }
      }

      // 3. Special schema triggers (Wanxiang super_tips comma, partial_commit,
      // speller/alphabet, etc.).
      if (base_ss) {
        for (const auto& tr : base_ss->special_triggers) {
          if (tr.is_char_set) {
            if (a.event.modifiers == 0 &&
                ContainsAsciiKeyChar(tr.key_text, a.event.keycode)) {
              conflicts.push_back(MakeConflict(
                  ShortcutConflictSeverity::kReview, "alphabet_overlap", sid,
                  a.event.canonical, ShortcutConditionString(a.condition),
                  {a.id}, {tr.path, a.event.canonical}));
            }
          } else if (tr.parsed_key.keycode != 0 &&
                     SameShortcutEvent(tr.parsed_key, a.event)) {
            conflicts.push_back(MakeConflict(
                ShortcutConflictSeverity::kReview, "schema_trigger_overlap",
                sid, a.event.canonical, ShortcutConditionString(a.condition),
                {a.id}, {tr.path, a.event.canonical}));
          }
        }
      }
    }

    // 4. Three-way Tab competition (word movement vs paging vs selector rotation).
    bool tab_word = false;
    bool tab_paging = false;
    bool tab_rotate = false;
    std::vector<std::string> tab_ids;
    for (const auto& pr : ps.presets) {
      if (pr.id == ShortcutPresetId::kMoveByWordWithTab &&
          pr.status != ShortcutPresetStatus::kOff) {
        tab_word = true;
        tab_ids.insert(tab_ids.end(), pr.active_rule_ids.begin(),
                       pr.active_rule_ids.end());
      } else if (pr.id == ShortcutPresetId::kPagingTab &&
                 pr.status != ShortcutPresetStatus::kOff) {
        tab_paging = true;
        tab_ids.insert(tab_ids.end(), pr.active_rule_ids.begin(),
                       pr.active_rule_ids.end());
      } else if (pr.id == ShortcutPresetId::kRotateCandidateWithTab &&
                 pr.status != ShortcutPresetStatus::kOff) {
        tab_rotate = true;
      }
    }
    if ((tab_word ? 1 : 0) + (tab_paging ? 1 : 0) + (tab_rotate ? 1 : 0) >= 2) {
      std::string winner = "key_binder";
      if (base_ss) {
        const int kb_o = FindProcessorOrder(base_ss->processor_order, "key_binder");
        const int sel_o = FindProcessorOrder(base_ss->processor_order, "selector");
        if (sel_o >= 0 && (kb_o < 0 || sel_o < kb_o) && tab_rotate)
          winner = "selector";
      }
      ShortcutConflict c = MakeConflict(
          ShortcutConflictSeverity::kReview, "tab_competition", sid, "Tab",
          "composing/has_menu", tab_ids,
          {tab_word ? "word" : "", tab_paging ? "paging" : "",
           tab_rotate ? "rotate" : ""},
          winner);
      c.resolutions.push_back(
          {ShortcutResolutionKind::kKeepTabWord, "keep_tab_word", "", "hk-word-tab",
           {ConfigTargetKind::kSchema, sid}});
      c.resolutions.push_back(
          {ShortcutResolutionKind::kKeepTabPaging, "keep_tab_paging", "",
           "hk-paging", {ConfigTargetKind::kSchema, sid}});
      c.resolutions.push_back(
          {ShortcutResolutionKind::kKeepTabRotate, "keep_tab_rotate", "",
           "hk-rotate-tab", {ConfigTargetKind::kSchema, sid}});
      conflicts.push_back(std::move(c));
    }

    // 5. Caps_Lock coerced value warning.
    const auto caps_it = ps.ascii_switch_keys.find("Caps_Lock");
    if (caps_it != ps.ascii_switch_keys.end() &&
        IsCapsLockCoercedValue(caps_it->second)) {
      conflicts.push_back(MakeConflict(
          ShortcutConflictSeverity::kReview, "caps_lock_coerced", sid,
          "Caps_Lock", "tap", {}, {caps_it->second}, "clear"));
    }

    // 6. Alternative selection keys overlap with speller/special triggers.
    if (!ps.alternative_select_keys.empty() && base_ss) {
      for (unsigned char ch : ps.alternative_select_keys) {
        for (const auto& tr : base_ss->special_triggers) {
          if (tr.is_char_set && ContainsAsciiKeyChar(tr.key_text, ch)) {
            conflicts.push_back(MakeConflict(
                ShortcutConflictSeverity::kReview, "alt_select_key_overlap",
                sid, std::string(1, static_cast<char>(ch)), "has_menu", {},
                {tr.path, std::string(1, static_cast<char>(ch))}));
            break;
          }
        }
      }
    }
  }

  // R2-P1-06 + R3-P1-03: Build a compilation-context-independent multiset
  // signature using (origin, source_path, semantic, action, payload,
  // per-entry occurrence) instead of scoped display rule IDs so unrelated
  // global edits never falsely escalate pre-existing conflicts to kError while
  // still flagging a newly added 3rd conflicting action on the same key.
  for (auto& c : conflicts) {
    std::string sig = c.code + "|" + c.schema_id + "|" + c.normalized_event +
                      "|" + c.condition_text + "|" + c.winner_code;
    const auto ps_it = projection.schemas.find(c.schema_id);
    if (!c.rule_ids.empty() && ps_it != projection.schemas.end()) {
      const auto& erules = ps_it->second.effective_rules;
      for (const auto& rid : c.rule_ids) {
        bool found_rule = false;
        for (const auto& r : erules) {
          if (r.id == rid) {
            const std::string sem = r.semantic_fingerprint.empty()
                                        ? SemanticKeyForRule(r)
                                        : r.semantic_fingerprint;
            sig += "|R(" + std::string(ShortcutOriginString(r.origin)) + "," +
                   r.source_path + "," + sem + "," +
                   std::string(ShortcutActionKindString(r.action.kind)) + ":" +
                   r.action.payload + "#" + std::to_string(r.occurrence) + ")";
            found_rule = true;
            break;
          }
        }
        if (!found_rule) {
          sig += "|R:" + rid;
        }
      }
    } else if (!c.explanation_args.empty()) {
      for (const auto& a : c.explanation_args)
        sig += "|A:" + a;
    }
    c.comparison_signature = std::move(sig);
  }

  return conflicts;
}

namespace {

std::vector<ShortcutRule> BuildRulesFromBindingItems(
    const std::vector<ShortcutBindingItem>& items,
    ShortcutOrigin origin,
    const std::string& source_path,
    const ShortcutKeyResolver* resolver) {
  std::vector<ShortcutRule> out;
  out.reserve(items.size());
  for (const auto& bi : items) {
    ShortcutRule r;
    r.condition = ParseShortcutCondition(bi.when);
    NormalizeKeyTextForRule(bi.accept, ShortcutKeyPurpose::kAccept, resolver,
                            &r.event);
    r.action.kind = ParseShortcutActionKind(bi.action);
    r.action.payload = bi.payload;
    r.action.original_payload = bi.payload;
    r.origin = origin;
    r.source_path = source_path;
    r.raw_yaml = bi.raw_yaml;
    r.is_opaque = bi.is_opaque;
    r.opaque_canonical = bi.is_opaque ? EnsureOpaqueCanonical(bi) : std::string();
    r.semantic_fingerprint = bi.semantic_fingerprint.empty()
                                 ? ComputeBindingSemanticId(
                                       bi.when, bi.accept, bi.action,
                                       bi.payload, bi.raw_yaml)
                                 : bi.semantic_fingerprint;
    out.push_back(std::move(r));
  }
  return out;
}

// R2-P1-02: Re-parse preserved custom contributions from candidate restored
// YAML and compile expected effective rules in true librime merge order.
std::vector<ShortcutRule> BuildEffectiveRulesAfterRestore(
    const ShortcutSnapshot& snapshot,
    const ShortcutSchemaSnapshot* sc_snap,
    const std::vector<ShortcutRule>& projected_default_rules,
    std::string_view restored_custom_yaml,
    const ShortcutKeyResolver* resolver) {
  const ConfigTarget target =
      sc_snap ? ConfigTarget{ConfigTargetKind::kSchema, sc_snap->target.schema_id}
              : ConfigTarget{ConfigTargetKind::kDefault, ""};
  const ShortcutBindingFamilyInspection fam =
      InspectShortcutBindingFamily(restored_custom_yaml, target.kind);
  std::vector<ShortcutRule> out;
  if (!sc_snap) {
    if (fam.has_direct_bindings) {
      auto direct = BuildRulesFromBindingItems(
          fam.direct_items, ShortcutOrigin::kUserCustom,
          ConfigTargetFilename(target), resolver);
      out.insert(out.end(), direct.begin(), direct.end());
    } else {
      auto def = BuildRulesFromBindingItems(
          snapshot.global.default_source_bindings, ShortcutOrigin::kDefault,
          "default.yaml", resolver);
      out.insert(out.end(), def.begin(), def.end());
    }
    if (fam.has_append_bindings) {
      auto app = BuildRulesFromBindingItems(
          fam.append_items, ShortcutOrigin::kUserCustom,
          ConfigTargetFilename(target), resolver);
      out.insert(out.end(), app.begin(), app.end());
    }
    AssignOccurrencesAndIds("default", &out);
    RecomputeRuleShadowing(&out);
    return out;
  }

  const std::string eff_preset =
      ResolveRestoredEffectivePreset(*sc_snap, fam);
  if (!eff_preset.empty()) {
    if (eff_preset == "default") {
      for (const auto& dr : projected_default_rules) {
        if (!dr.disabled_managed) {
          ShortcutRule copy = dr;
          copy.preset_origin = "default";
          out.push_back(std::move(copy));
        }
      }
    } else {
      auto pr = BuildRulesFromBindingItems(sc_snap->preset_source_bindings,
                                           ShortcutOrigin::kDefault,
                                           eff_preset + ".yaml", resolver);
      for (auto& r : pr)
        r.preset_origin = eff_preset + ".yaml";
      out.insert(out.end(), pr.begin(), pr.end());
    }
  }
  if (fam.has_direct_bindings) {
    auto direct = BuildRulesFromBindingItems(
        fam.direct_items, ShortcutOrigin::kUserCustom,
        ConfigTargetFilename(target), resolver);
    out.insert(out.end(), direct.begin(), direct.end());
  } else {
    auto loc = BuildRulesFromBindingItems(
        sc_snap->schema_local_source_bindings, ShortcutOrigin::kSchema,
        sc_snap->target.schema_id + ".schema.yaml", resolver);
    out.insert(out.end(), loc.begin(), loc.end());
  }
  if (fam.has_append_bindings) {
    auto app = BuildRulesFromBindingItems(
        fam.append_items, ShortcutOrigin::kUserCustom,
        ConfigTargetFilename(target), resolver);
    out.insert(out.end(), app.begin(), app.end());
  }
  AssignOccurrencesAndIds(sc_snap->target.schema_id, &out);
  RecomputeRuleShadowing(&out);
  return out;
}

// R3-P1-02 + R7-P1-01: Preserve each schema's stable inherited rule IDs across
// preview and cross-target persistence using strict two-pass ID assignment so
// newly introduced upstream duplicates cannot steal reserved baseline IDs.
void RebindSchemaRuleIdsFromBaseline(
    const std::string& sid,
    const std::vector<ShortcutRule>& baseline_rules,
    std::vector<ShortcutRule>* rules) {
  auto make_key = [](const ShortcutRule& r, size_t src_occ) {
    const std::string sem = r.semantic_fingerprint.empty()
                                ? SemanticKeyForRule(r)
                                : r.semantic_fingerprint;
    return std::string(ShortcutOriginString(r.origin)) + "|" + r.source_path +
           "|" + sem + "|" + std::to_string(src_occ);
  };
  std::map<std::string, size_t> base_src_occ;
  std::map<std::string, std::string> base_id_by_key;
  std::map<std::string, size_t> base_key_counts;
  std::map<std::string, size_t> base_id_counts;
  for (const auto& br : baseline_rules) {
    if (br.disabled_managed)
      continue;
    const std::string sem = br.semantic_fingerprint.empty()
                                ? SemanticKeyForRule(br)
                                : br.semantic_fingerprint;
    const std::string base_k = std::string(ShortcutOriginString(br.origin)) +
                               "|" + br.source_path + "|" + sem;
    const size_t occ = base_src_occ[base_k]++;
    const std::string full_k = make_key(br, occ);
    base_key_counts[full_k]++;
    base_id_by_key[full_k] = br.id;
    if (!br.id.empty()) {
      base_id_counts[br.id]++;
    }
  }

  std::map<std::string, size_t> cur_src_occ;
  std::map<std::string, size_t> cur_sem_occ;
  std::set<std::string> used_ids;
  // R9-P1-01: Reserve disabled managed baseline IDs so Pass 2 can never
  // synthesize an active ID colliding with `"disabled:*"`.
  for (const auto& br : baseline_rules) {
    if (br.disabled_managed && !br.id.empty()) {
      used_ids.insert(br.id);
    }
  }
  std::vector<bool> matched(rules->size(), false);
  // Pass 1: Reserve unambiguous baseline identities first.
  for (size_t i = 0; i < rules->size(); ++i) {
    auto& r = (*rules)[i];
    r.deployed_ordinal = i;
    if (r.semantic_fingerprint.empty()) {
      r.semantic_fingerprint = SemanticKeyForRule(r);
    }
    r.occurrence = cur_sem_occ[r.semantic_fingerprint]++;
    const std::string src_k = std::string(ShortcutOriginString(r.origin)) +
                              "|" + r.source_path + "|" +
                              r.semantic_fingerprint;
    const size_t socc = cur_src_occ[src_k]++;
    const std::string lookup = make_key(r, socc);
    const auto cit = base_key_counts.find(lookup);
    if (cit == base_key_counts.end() || cit->second != 1u)
      continue;
    const auto it = base_id_by_key.find(lookup);
    if (it == base_id_by_key.end() || it->second.empty())
      continue;
    const auto id_cit = base_id_counts.find(it->second);
    if (id_cit == base_id_counts.end() || id_cit->second != 1u)
      continue;
    if (used_ids.count(it->second) == 0) {
      r.id = it->second;
      used_ids.insert(r.id);
      matched[i] = true;
    }
  }
  // Pass 2: Assign fresh non-colliding IDs to unmatched / newly added rules.
  for (size_t i = 0; i < rules->size(); ++i) {
    if (matched[i])
      continue;
    auto& r = (*rules)[i];
    std::string candidate =
        sid + ":" + r.semantic_fingerprint + ":" + std::to_string(r.occurrence);
    size_t disamb = 0;
    while (used_ids.count(candidate) > 0) {
      candidate = sid + ":" + r.semantic_fingerprint + ":" +
                  std::to_string(r.occurrence) + "_" + std::to_string(++disamb);
    }
    r.id = candidate;
    used_ids.insert(r.id);
  }
}

// R9-P1-01: Rebuild schema effective rules from projected global default rules
// + schema-local attributed rules while preserving the schema's own
// `disabled:<id>` Hare-managed entries intact for preview and persistence.
std::vector<ShortcutRule> ComposeSchemaRulesFromProjectedGlobal(
    const ShortcutSchemaSnapshot& ss,
    const std::vector<ShortcutRule>& projected_default_rules) {
  std::vector<ShortcutRule> out;
  for (const auto& dr : projected_default_rules) {
    if (!dr.disabled_managed) {
      ShortcutRule copy = dr;
      copy.preset_origin = "default";
      out.push_back(std::move(copy));
    }
  }
  for (const auto& lr : ss.local_attributed_rules) {
    out.push_back(lr);
  }
  RebindSchemaRuleIdsFromBaseline(ss.target.schema_id, ss.effective_rules,
                                  &out);
  for (const auto& base_r : ss.effective_rules) {
    if (base_r.disabled_managed) {
      out.push_back(base_r);
    }
  }
  return out;
}

// R2-P1-03 + R3-P1-01: Reconstruct rebase base items using metadata's
// recorded original preset (even when detached with import_preset: null),
// latest source files, AND preserved hand-written user bindings from
// `cur_meta.original_fragments` in original merge order.
bool BuildRebaseBaseItems(
    const ShortcutSnapshot& snapshot,
    const ShortcutSchemaSnapshot* sc_snap,
    const ShortcutManagedMetadata& cur_meta,
    const std::vector<ShortcutRule>& projected_default_rules,
    std::vector<ShortcutBindingItem>* out_new_base,
    std::string* out_new_fp,
    std::string* out_diag = nullptr) {
  out_new_base->clear();
  const ConfigTargetKind target_kind =
      sc_snap ? ConfigTargetKind::kSchema : ConfigTargetKind::kDefault;
  bool orig_has_direct = false;
  std::vector<ShortcutBindingItem> orig_direct;
  std::vector<ShortcutBindingItem> orig_append;
  if (!ExtractOriginalFragmentBindings(cur_meta, target_kind, &orig_has_direct,
                                       &orig_direct, &orig_append, out_diag)) {
    return false;
  }
  auto append_tagged = [&](const std::vector<ShortcutBindingItem>& src,
                           const char* bucket) {
    for (const auto& item : src) {
      ShortcutBindingItem copy = item;
      copy.origin_hint = bucket;
      out_new_base->push_back(std::move(copy));
    }
  };
  if (!sc_snap) {
    if (orig_has_direct) {
      append_tagged(orig_direct, "custom");
    } else {
      append_tagged(snapshot.global.default_source_bindings, "default");
    }
    append_tagged(orig_append, "custom");
    ComputeCanonicalShortcutBaseFingerprint(snapshot, nullptr, "default", {},
                                            out_new_fp);
    return true;
  }
  const std::string orig_preset =
      ResolveEffectiveBaseFingerprintPreset(*sc_snap, cur_meta);
  std::vector<ShortcutBindingItem> preset_items;
  if (!orig_preset.empty()) {
    if (orig_preset == "default") {
      preset_items = RulesToBindingItems(projected_default_rules);
    } else {
      preset_items = sc_snap->preset_source_bindings;
    }
  }
  if (cur_meta.mode == ShortcutManagedMode::kDetachedProjection) {
    append_tagged(preset_items, "default");
  }
  if (orig_has_direct) {
    append_tagged(orig_direct, "custom");
  } else {
    append_tagged(sc_snap->schema_local_source_bindings, "schema");
  }
  append_tagged(orig_append, "custom");
  ComputeCanonicalShortcutBaseFingerprint(
      snapshot, sc_snap, orig_preset, projected_default_rules, out_new_fp);
  return true;
}

std::vector<ShortcutRule> BuildEffectiveRulesFromRebasedYaml(
    const ShortcutSchemaSnapshot* sc_snap,
    const ShortcutManagedMetadata& cur_meta,
    const std::vector<ShortcutRule>& projected_default_rules,
    std::string_view rebased_yaml,
    const ShortcutKeyResolver* resolver,
    const std::vector<ShortcutRule>* baseline_rules = nullptr) {
  const ConfigTarget target =
      sc_snap ? ConfigTarget{ConfigTargetKind::kSchema, sc_snap->target.schema_id}
              : ConfigTarget{ConfigTargetKind::kDefault, ""};
  const ShortcutBindingFamilyInspection fam =
      InspectShortcutBindingFamily(rebased_yaml, target.kind);
  // R6-P1-01: Re-attribute rebuilt rebased direct rules against fresh
  // post-rebase metadata entries and restore disabled managed entries.
  const ShortcutManagedMetadata parsed_meta =
      ParseShortcutManagedMetadata(rebased_yaml, target);
  const ShortcutManagedMetadata& eff_meta =
      (parsed_meta.present && parsed_meta.valid) ? parsed_meta : cur_meta;
  std::set<std::string> managed_keys;
  for (const auto& me : eff_meta.entries) {
    if (me.enabled &&
        (me.op == "add" || me.op == "override" || me.op == "edit")) {
      managed_keys.insert(me.semantic_id + "#" + std::to_string(me.occurrence));
    }
  }
  const std::string target_fname = ConfigTargetFilename(target);
  const ConfigTarget default_target{ConfigTargetKind::kDefault, ""};
  auto build_reattributed_direct = [&](ShortcutOrigin base_origin) {
    auto direct = BuildRulesFromBindingItems(fam.direct_items, base_origin,
                                             target_fname, resolver);
    std::map<std::string, size_t> file_occ;
    for (size_t i = 0; i < direct.size(); ++i) {
      auto& r = direct[i];
      r.in_custom_append = false;
      r.custom_item_index = i;
      const size_t focc = file_occ[r.semantic_fingerprint]++;
      if (managed_keys.count(r.semantic_fingerprint + "#" +
                             std::to_string(focc)) > 0) {
        r.origin = ShortcutOrigin::kHareManaged;
        r.original_target = target;
        r.source_path = target_fname;
      } else {
        r.original_target = sc_snap ? target : default_target;
      }
    }
    return direct;
  };

  std::vector<ShortcutRule> out;
  const std::string scope_id = sc_snap ? sc_snap->target.schema_id : "default";
  if (sc_snap && cur_meta.mode == ShortcutManagedMode::kLocalProjection) {
    const std::string eff_preset = sc_snap->import_preset_suppressed
                                       ? std::string()
                                       : sc_snap->import_preset;
    if (eff_preset == "default") {
      for (const auto& dr : projected_default_rules) {
        if (!dr.disabled_managed) {
          ShortcutRule copy = dr;
          copy.preset_origin = "default";
          out.push_back(std::move(copy));
        }
      }
    } else if (!eff_preset.empty()) {
      auto pr = BuildRulesFromBindingItems(sc_snap->preset_source_bindings,
                                           ShortcutOrigin::kDefault,
                                           eff_preset + ".yaml", resolver);
      for (auto& r : pr)
        r.preset_origin = eff_preset + ".yaml";
      out.insert(out.end(), pr.begin(), pr.end());
    }
    auto direct = build_reattributed_direct(ShortcutOrigin::kSchema);
    out.insert(out.end(), direct.begin(), direct.end());
  } else {
    auto direct = build_reattributed_direct(
        sc_snap ? ShortcutOrigin::kSchema : ShortcutOrigin::kDefault);
    out.insert(out.end(), direct.begin(), direct.end());
  }

  if (baseline_rules) {
    RebindSchemaRuleIdsFromBaseline(scope_id, *baseline_rules, &out);
  } else {
    AssignOccurrencesAndIds(scope_id, &out);
  }

  for (const auto& me : eff_meta.entries) {
    if (!me.enabled && (me.op == "add" || me.op == "override")) {
      ShortcutRule dr;
      dr.id = "disabled:" + me.id;
      NormalizeKeyTextForRule(me.accept, ShortcutKeyPurpose::kAccept, resolver,
                              &dr.event);
      dr.condition = ParseShortcutCondition(me.when);
      dr.action.kind = ParseShortcutActionKind(me.action);
      dr.action.payload = me.payload;
      dr.action.original_payload = me.payload;
      dr.origin = ShortcutOrigin::kHareManaged;
      dr.original_target = target;
      dr.source_path = target_fname;
      dr.semantic_fingerprint = me.semantic_id;
      dr.occurrence = me.occurrence;
      dr.pair_id = me.pair_id;
      dr.disabled_managed = true;
      out.push_back(std::move(dr));
    }
  }
  RecomputeRuleShadowing(&out);
  return out;
}

}  // namespace

ShortcutProjection ProjectShortcutDrafts(
    const ShortcutSnapshot& snapshot,
    const ShortcutDraftSet& drafts,
    const ShortcutKeyResolver* resolver) {
  ShortcutProjection proj;
  proj.global = snapshot.global;
  proj.switcher_hotkeys = snapshot.global.switcher_hotkeys;
  proj.paging_on_scroll = snapshot.global.paging_on_scroll;

  // Build baseline projection with empty drafts for conflict diffing.
  if (!drafts.empty()) {
    ShortcutDraftSet empty;
    const ShortcutProjection base_proj =
        ProjectShortcutDrafts(snapshot, empty, resolver);
    proj.baseline_conflicts = base_proj.conflicts;
  }

  auto apply_preset_missing_only =
      [&](ShortcutPresetId pid, const ConfigTarget& target,
          std::vector<ShortcutRule>* rules, bool* out_proj_used) {
        for (const auto& bi : GetShortcutPresetBindingItems(pid)) {
          const ShortcutCondition wc = ParseShortcutCondition(bi.when);
          const ShortcutActionKind wa = ParseShortcutActionKind(bi.action);
          bool already_active = false;
          for (const auto& r : *rules) {
            if (RuleMatches(r, wc, bi.accept, wa, bi.payload, resolver) &&
                !r.shadowed) {
              already_active = true;
              break;
            }
          }
          if (already_active)
            continue;
          ShortcutMutation sub;
          sub.op = ShortcutMutationOp::kAddRule;
          sub.target = target;
          sub.condition_text = bi.when;
          sub.key_text = bi.accept;
          sub.action_kind = wa;
          sub.payload = bi.payload;
          ApplyRuleOpToList(sub, resolver, rules, nullptr, out_proj_used);
        }
      };

  auto apply_processor_op = [&](std::vector<ShortcutProcessorBinding>* list,
                                const std::string& proc,
                                const std::string& layout,
                                const std::string& key_text,
                                const std::string& payload, bool is_add) {
    ShortcutKey parsed_k;
    NormalizeKeyTextForRule(key_text, ShortcutKeyPurpose::kProcessorMap,
                            resolver, &parsed_k);
    list->erase(std::remove_if(list->begin(), list->end(),
                               [&](const ShortcutProcessorBinding& b) {
                                 return b.layout == layout &&
                                        SameShortcutEvent(b.key, parsed_k);
                               }),
                list->end());
    if (is_add) {
      ShortcutProcessorBinding nb;
      nb.processor = proc;
      nb.layout = layout;
      nb.config_path = ProcessorMapConfigPath(proc, layout);
      nb.key = parsed_k;
      nb.action = payload;
      nb.origin = ShortcutOrigin::kHareManaged;
      nb.id = proc + ":" + layout + ":" + parsed_k.canonical;
      list->push_back(std::move(nb));
    }
  };

  // R2-P1-06: Scope explicit override intent strictly to the confirmed
  // (event, condition) conflict — never insert a wildcard condition!
  std::set<std::string> override_intents;
  auto record_override_intent = [&](const ShortcutMutation& m,
                                    const std::string& schema_key) {
    if (!m.explicit_override_intent &&
        m.op != ShortcutMutationOp::kOverrideRule) {
      return;
    }
    const auto pk =
        ParseShortcutKey(m.key_text, ShortcutKeyPurpose::kAccept, resolver);
    if (!pk.ok)
      return;
    override_intents.insert(schema_key + "|" + pk.key.canonical + "|" +
                            m.condition_text);
  };

  // Step 1: Apply global target mutations (default.custom.yaml, weasel.custom.yaml)
  // directly onto proj.global FIRST (P1-06 true librime merge order).
  bool global_rule_edited = false;
  std::vector<ShortcutKey> global_added_rule_keys;
  std::set<std::string> touched_global_fields;
  for (const auto& [target, draft] : drafts) {
    if (target.kind == ConfigTargetKind::kWeasel) {
      for (const auto& m : draft.mutations) {
        if (m.op == ShortcutMutationOp::kSetPagingOnScroll)
          proj.global.paging_on_scroll = m.bool_value;
        else if (m.op == ShortcutMutationOp::kRestorePagingOnScroll)
          proj.global.paging_on_scroll = false;
      }
      continue;
    }
    if (target.kind != ConfigTargetKind::kDefault)
      continue;
    const ConfigTarget def_target{ConfigTargetKind::kDefault, ""};
    const auto def_doc_it = snapshot.documents.find(def_target);
    const ShortcutManagedMode def_init_mode =
        (def_doc_it != snapshot.documents.end() &&
         def_doc_it->second.metadata.present &&
         def_doc_it->second.metadata.valid)
            ? def_doc_it->second.metadata.mode
            : ShortcutManagedMode::kAppend;
    bool global_in_proj =
        (def_init_mode == ShortcutManagedMode::kGlobalProjection ||
         def_init_mode == ShortcutManagedMode::kLocalProjection ||
         def_init_mode == ShortcutManagedMode::kDetachedProjection);
    const auto eff_global_mutations = CancelNoOpAppendDisableRestorePairs(
        def_init_mode, proj.global.default_effective_rules, def_target,
        draft.mutations, resolver);
    for (const auto& m : eff_global_mutations) {
      record_override_intent(m, "*");
      switch (m.op) {
        case ShortcutMutationOp::kSetSwitcherHotkeys:
          proj.global.switcher_hotkeys = m.hotkeys;
          break;
        case ShortcutMutationOp::kRestoreSwitcherHotkeys:
          proj.global.switcher_hotkeys =
              snapshot.global.default_switcher_hotkeys;
          break;
        case ShortcutMutationOp::kSetAsciiSwitchKey:
          touched_global_fields.insert("ascii_switch");
          proj.global.ascii_switch_keys[m.field_key] = m.payload;
          break;
        case ShortcutMutationOp::kRestoreAsciiSwitchMap:
          touched_global_fields.insert("ascii_switch");
          proj.global.ascii_switch_keys =
              snapshot.global.default_source_ascii_switch_keys;
          break;
        case ShortcutMutationOp::kSetAsciiFlag:
          touched_global_fields.insert("ascii_flag");
          if (m.field_key == "good_old_caps_lock")
            proj.global.ascii_good_old_caps_lock = m.bool_value;
          else if (m.field_key == "inline_uppercase")
            proj.global.ascii_inline_uppercase = m.bool_value;
          else if (m.field_key == "inline_keypad")
            proj.global.ascii_inline_keypad = m.bool_value;
          break;
        case ShortcutMutationOp::kRestoreAsciiFlag: {
          touched_global_fields.insert("ascii_flag");
          const auto fit =
              snapshot.global.default_source_ascii_flags.find(m.field_key);
          const bool fv =
              (fit != snapshot.global.default_source_ascii_flags.end() &&
               fit->second.has_value())
                  ? *fit->second
                  : (m.field_key == "good_old_caps_lock");
          if (m.field_key == "good_old_caps_lock")
            proj.global.ascii_good_old_caps_lock = fv;
          else if (m.field_key == "inline_uppercase")
            proj.global.ascii_inline_uppercase = fv;
          else if (m.field_key == "inline_keypad")
            proj.global.ascii_inline_keypad = fv;
          break;
        }
        case ShortcutMutationOp::kSetAlternativeSelectKeys:
          touched_global_fields.insert("alt_select_keys");
          proj.global.alternative_select_keys = m.payload;
          break;
        case ShortcutMutationOp::kRestoreAlternativeSelectKeys:
          touched_global_fields.insert("alt_select_keys");
          proj.global.alternative_select_keys =
              snapshot.global.default_source_alt_select_keys;
          break;
        case ShortcutMutationOp::kSetAsciiBinding:
          apply_processor_op(&proj.global.ascii_composer_bindings,
                             "ascii_composer", "", m.key_text, m.payload, true);
          break;
        case ShortcutMutationOp::kRemoveAsciiBinding:
          apply_processor_op(&proj.global.ascii_composer_bindings,
                             "ascii_composer", "", m.key_text, "", false);
          break;
        case ShortcutMutationOp::kSetProcessorBinding:
        case ShortcutMutationOp::kRemoveProcessorBinding: {
          const bool is_add = (m.op == ShortcutMutationOp::kSetProcessorBinding);
          if (m.field_key == "selector") {
            apply_processor_op(&proj.global.selector_bindings, "selector",
                               m.layout, m.key_text, m.payload, is_add);
          } else if (m.field_key == "navigator") {
            apply_processor_op(&proj.global.navigator_bindings, "navigator",
                               m.layout, m.key_text, m.payload, is_add);
          } else if (m.field_key == "ascii_composer") {
            apply_processor_op(&proj.global.ascii_composer_bindings,
                               "ascii_composer", "", m.key_text, m.payload,
                               is_add);
          }
          break;
        }
        case ShortcutMutationOp::kAddRule:
        case ShortcutMutationOp::kOverrideRule: {
          global_rule_edited = true;
          const auto pk = ParseShortcutKey(
              m.key_text, ShortcutKeyPurpose::kAccept, resolver);
          if (pk.ok)
            global_added_rule_keys.push_back(pk.key);
          ApplyRuleOpToList(m, resolver, &proj.global.default_effective_rules,
                            nullptr, &global_in_proj, global_in_proj);
          break;
        }
        case ShortcutMutationOp::kEditRule:
        case ShortcutMutationOp::kDisableRule:
        case ShortcutMutationOp::kDeleteRule:
        case ShortcutMutationOp::kRestoreRule:
          global_rule_edited = true;
          ApplyRuleOpToList(m, resolver, &proj.global.default_effective_rules,
                            nullptr, &global_in_proj, global_in_proj);
          break;
        case ShortcutMutationOp::kRestoreInheritance: {
          global_rule_edited = true;
          global_in_proj = false;
          const auto def_dit = snapshot.documents.find(
              ConfigTarget{ConfigTargetKind::kDefault, ""});
          if (def_dit != snapshot.documents.end()) {
            const PatchResult pr = RestoreShortcutInheritance(
                def_dit->second.doc.utf8_bytes,
                ConfigTarget{ConfigTargetKind::kDefault, ""}, nullptr);
            if (pr.status == PatchStatus::kOk ||
                pr.status == PatchStatus::kUnchanged) {
              proj.global.default_effective_rules =
                  BuildEffectiveRulesAfterRestore(
                      snapshot, nullptr, {}, pr.patched_yaml, resolver);
              break;
            }
          }
          proj.global.default_effective_rules =
              BuildEffectiveRulesAfterRestore(snapshot, nullptr, {}, "",
                                              resolver);
          break;
        }
        case ShortcutMutationOp::kRebaseProjection: {
          global_rule_edited = true;
          const auto def_dit = snapshot.documents.find(
              ConfigTarget{ConfigTargetKind::kDefault, ""});
          if (def_dit != snapshot.documents.end()) {
            std::vector<ShortcutBindingItem> new_base;
            std::string new_fp;
            if (BuildRebaseBaseItems(snapshot, nullptr, def_dit->second.metadata,
                                     {}, &new_base, &new_fp)) {
              const PatchResult pr = RebaseShortcutProjection(
                  def_dit->second.doc.utf8_bytes,
                  ConfigTarget{ConfigTargetKind::kDefault, ""}, new_base,
                  new_fp, {}, nullptr);
              if (pr.status == PatchStatus::kOk ||
                  pr.status == PatchStatus::kUnchanged) {
                const auto prev_def_rules = proj.global.default_effective_rules;
                const auto rebased_meta = ParseShortcutManagedMetadata(
                    pr.patched_yaml,
                    ConfigTarget{ConfigTargetKind::kDefault, ""});
                proj.global.default_effective_rules =
                    BuildEffectiveRulesFromRebasedYaml(
                        nullptr, rebased_meta, {}, pr.patched_yaml, resolver,
                        &prev_def_rules);
              }
            }
          }
          break;
        }
        case ShortcutMutationOp::kSetPreset:
          global_rule_edited = true;
          if (m.preset_id == ShortcutPresetId::kRotateCandidateWithTab) {
            for (const char* lay : kSelectorLayouts) {
              for (const auto& [k, act] : GetRotateTabSelectorEntries()) {
                apply_processor_op(&proj.global.selector_bindings, "selector",
                                   lay, k, act, m.bool_value);
              }
            }
          } else if (m.bool_value) {
            RecomputeRuleShadowing(&proj.global.default_effective_rules);
            apply_preset_missing_only(m.preset_id, target,
                                      &proj.global.default_effective_rules,
                                      nullptr);
          } else {
            for (const auto& bi : GetShortcutPresetBindingItems(m.preset_id)) {
              const ShortcutCondition wc = ParseShortcutCondition(bi.when);
              const ShortcutActionKind wa = ParseShortcutActionKind(bi.action);
              for (const auto& r : proj.global.default_effective_rules) {
                if (RuleMatches(r, wc, bi.accept, wa, bi.payload, resolver) &&
                    (IsImportedPresetRule(r, def_target) ||
                     r.origin != ShortcutOrigin::kHareManaged)) {
                  global_in_proj = true;
                }
              }
              ShortcutMutation sub;
              sub.op = ShortcutMutationOp::kDisableRule;
              sub.target = target;
              sub.condition_text = bi.when;
              sub.key_text = bi.accept;
              sub.action_kind = wa;
              sub.payload = bi.payload;
              sub.disable_all_duplicates = true;
              sub.expected_semantic_id = bi.semantic_fingerprint;
              ApplyRuleOpToList(sub, resolver,
                                &proj.global.default_effective_rules, nullptr,
                                &global_in_proj, global_in_proj);
            }
          }
          break;
        default:
          break;
      }
    }
  }
  RecomputeRuleShadowing(&proj.global.default_effective_rules);
  proj.switcher_hotkeys = proj.global.switcher_hotkeys;
  proj.paging_on_scroll = proj.global.paging_on_scroll;

  // Step 2: Compose per-schema effective state in REAL librime merge order
  // (projected default rules BEFORE schema-local rules when import_preset == default!).
  for (const auto& [sid, ss] : snapshot.schemas) {
    ShortcutProjectionSchema ps;
    ps.schema_id = sid;
    if (global_rule_edited && !ss.import_preset_suppressed &&
        ss.import_preset == "default" && ss.attribution_exact) {
      ps.effective_rules = ComposeSchemaRulesFromProjectedGlobal(
          ss, proj.global.default_effective_rules);
    } else {
      ps.effective_rules = ss.effective_rules;
    }
    ps.selector_bindings = ss.selector_bindings;
    ps.editor_bindings = ss.editor_bindings;
    ps.navigator_bindings = ss.navigator_bindings;
    ps.chord_bindings = ss.chord_bindings;
    ps.ascii_composer_bindings = ss.ascii_composer_bindings;
    ps.ascii_switch_keys = ss.ascii_switch_keys;
    ps.ascii_good_old_caps_lock = ss.ascii_good_old_caps_lock;
    ps.ascii_inline_uppercase = ss.ascii_inline_uppercase;
    ps.ascii_inline_keypad = ss.ascii_inline_keypad;
    ps.alternative_select_keys =
        ss.alternative_select_keys.deployed_value.value_or("");
    ps.symbol_expand_key = ss.symbol_snapshot.expand_key;
    ps.symbol_enabled = ss.symbol_snapshot.enabled;
    ps.has_local_ascii_switch_map = ss.has_local_ascii_switch_map;

    if (touched_global_fields.count("ascii_switch") > 0 &&
        !ss.has_local_ascii_switch_map) {
      ps.ascii_switch_keys = proj.global.ascii_switch_keys;
    }
    if (touched_global_fields.count("ascii_flag") > 0) {
      ps.ascii_good_old_caps_lock = proj.global.ascii_good_old_caps_lock;
      ps.ascii_inline_uppercase = proj.global.ascii_inline_uppercase;
      ps.ascii_inline_keypad = proj.global.ascii_inline_keypad;
    }
    if (touched_global_fields.count("alt_select_keys") > 0 &&
        !ss.alternative_select_keys.overridden) {
      ps.alternative_select_keys = proj.global.alternative_select_keys;
    }
    proj.schemas[sid] = std::move(ps);
  }

  // Step 3: Apply schema-scoped mutations on top of merged schema state.
  for (const auto& [target, draft] : drafts) {
    if (target.kind != ConfigTargetKind::kSchema)
      continue;
    std::string matched_sid;
    for (const auto& [sid, ps] : proj.schemas) {
      if (CanonicalizeConfigTargetSchemaId(sid) ==
          CanonicalizeConfigTargetSchemaId(target.schema_id)) {
        matched_sid = sid;
        break;
      }
    }
    if (matched_sid.empty())
      continue;
    auto& ps = proj.schemas[matched_sid];
    const auto sit = snapshot.schemas.find(matched_sid);
    const ConfigTarget exact_sc_target = CanonicalizeConfigTarget(target);
    const auto sc_doc_it = snapshot.documents.find(exact_sc_target);
    const ShortcutManagedMode sc_init_mode =
        (sc_doc_it != snapshot.documents.end() &&
         sc_doc_it->second.metadata.present &&
         sc_doc_it->second.metadata.valid)
            ? sc_doc_it->second.metadata.mode
            : ShortcutManagedMode::kAppend;
    bool sc_in_proj =
        (sc_init_mode == ShortcutManagedMode::kGlobalProjection ||
         sc_init_mode == ShortcutManagedMode::kLocalProjection ||
         sc_init_mode == ShortcutManagedMode::kDetachedProjection);
    const auto eff_sc_mutations = CancelNoOpAppendDisableRestorePairs(
        sc_init_mode, ps.effective_rules, exact_sc_target, draft.mutations,
        resolver);
    for (const auto& m : eff_sc_mutations) {
      record_override_intent(m, matched_sid);
      switch (m.op) {
        case ShortcutMutationOp::kSetSymbolExpandKey:
          ps.symbol_expand_key = m.key_text;
          break;
        case ShortcutMutationOp::kSetAlternativeSelectKeys:
          ps.alternative_select_keys = m.payload;
          break;
        case ShortcutMutationOp::kRestoreAlternativeSelectKeys:
          ps.alternative_select_keys = proj.global.alternative_select_keys;
          break;
        case ShortcutMutationOp::kSetAsciiSwitchKey:
          ps.has_local_ascii_switch_map = true;
          ps.ascii_switch_keys[m.field_key] = m.payload;
          break;
        case ShortcutMutationOp::kRestoreAsciiSwitchMap:
          if (sit != snapshot.schemas.end() &&
              !sit->second.source_ascii_switch_keys.empty()) {
            ps.has_local_ascii_switch_map = true;
            ps.ascii_switch_keys = sit->second.source_ascii_switch_keys;
          } else {
            ps.has_local_ascii_switch_map = false;
            ps.ascii_switch_keys = proj.global.ascii_switch_keys;
          }
          break;
        case ShortcutMutationOp::kSetAsciiFlag:
          if (m.field_key == "good_old_caps_lock")
            ps.ascii_good_old_caps_lock = m.bool_value;
          else if (m.field_key == "inline_uppercase")
            ps.ascii_inline_uppercase = m.bool_value;
          else if (m.field_key == "inline_keypad")
            ps.ascii_inline_keypad = m.bool_value;
          break;
        case ShortcutMutationOp::kRestoreAsciiFlag:
          if (m.field_key == "good_old_caps_lock")
            ps.ascii_good_old_caps_lock = proj.global.ascii_good_old_caps_lock;
          else if (m.field_key == "inline_uppercase")
            ps.ascii_inline_uppercase = proj.global.ascii_inline_uppercase;
          else if (m.field_key == "inline_keypad")
            ps.ascii_inline_keypad = proj.global.ascii_inline_keypad;
          break;
        case ShortcutMutationOp::kSetAsciiBinding:
          apply_processor_op(&ps.ascii_composer_bindings, "ascii_composer", "",
                             m.key_text, m.payload, true);
          break;
        case ShortcutMutationOp::kRemoveAsciiBinding:
          apply_processor_op(&ps.ascii_composer_bindings, "ascii_composer", "",
                             m.key_text, "", false);
          break;
        case ShortcutMutationOp::kSetProcessorBinding:
        case ShortcutMutationOp::kRemoveProcessorBinding: {
          const bool is_add = (m.op == ShortcutMutationOp::kSetProcessorBinding);
          if (m.field_key == "selector") {
            apply_processor_op(&ps.selector_bindings, "selector", m.layout,
                               m.key_text, m.payload, is_add);
          } else if (m.field_key == "editor") {
            apply_processor_op(&ps.editor_bindings, "editor", m.layout,
                               m.key_text, m.payload, is_add);
          } else if (m.field_key == "navigator") {
            apply_processor_op(&ps.navigator_bindings, "navigator", m.layout,
                               m.key_text, m.payload, is_add);
          } else if (m.field_key == "chord_composer") {
            apply_processor_op(&ps.chord_bindings, "chord_composer", m.layout,
                               m.key_text, m.payload, is_add);
          } else if (m.field_key == "ascii_composer") {
            apply_processor_op(&ps.ascii_composer_bindings, "ascii_composer",
                               "", m.key_text, m.payload, is_add);
          }
          break;
        }
        case ShortcutMutationOp::kRestoreInheritance: {
          sc_in_proj = false;
          const auto sc_dit = snapshot.documents.find(
              CanonicalizeConfigTarget(target));
          const ShortcutSchemaSnapshot* ssnap =
              (sit != snapshot.schemas.end()) ? &sit->second : nullptr;
          if (sc_dit != snapshot.documents.end()) {
            const PatchResult pr = RestoreShortcutInheritance(
                sc_dit->second.doc.utf8_bytes, target, nullptr);
            if (pr.status == PatchStatus::kOk ||
                pr.status == PatchStatus::kUnchanged) {
              ps.effective_rules = BuildEffectiveRulesAfterRestore(
                  snapshot, ssnap, proj.global.default_effective_rules,
                  pr.patched_yaml, resolver);
              break;
            }
          }
          ps.effective_rules = BuildEffectiveRulesAfterRestore(
              snapshot, ssnap, proj.global.default_effective_rules, "",
              resolver);
          break;
        }
        case ShortcutMutationOp::kRebaseProjection: {
          const auto sc_dit = snapshot.documents.find(
              CanonicalizeConfigTarget(target));
          const ShortcutSchemaSnapshot* ssnap =
              (sit != snapshot.schemas.end()) ? &sit->second : nullptr;
          if (sc_dit != snapshot.documents.end() && ssnap) {
            std::vector<ShortcutBindingItem> new_base;
            std::string new_fp;
            if (BuildRebaseBaseItems(snapshot, ssnap, sc_dit->second.metadata,
                                     proj.global.default_effective_rules,
                                     &new_base, &new_fp)) {
              const PatchResult pr = RebaseShortcutProjection(
                  sc_dit->second.doc.utf8_bytes, target, new_base, new_fp,
                  ssnap->preserved_kb_raw_fields, nullptr);
              if (pr.status == PatchStatus::kOk ||
                  pr.status == PatchStatus::kUnchanged) {
                const auto prev_sc_rules = ps.effective_rules;
                const auto rebased_meta =
                    ParseShortcutManagedMetadata(pr.patched_yaml, target);
                ps.effective_rules = BuildEffectiveRulesFromRebasedYaml(
                    ssnap, rebased_meta, proj.global.default_effective_rules,
                    pr.patched_yaml, resolver, &prev_sc_rules);
              }
            }
          }
          break;
        }
        case ShortcutMutationOp::kAddRule:
        case ShortcutMutationOp::kOverrideRule:
        case ShortcutMutationOp::kEditRule:
        case ShortcutMutationOp::kDisableRule:
        case ShortcutMutationOp::kDeleteRule:
        case ShortcutMutationOp::kRestoreRule:
          ApplyRuleOpToList(m, resolver, &ps.effective_rules, nullptr,
                            &ps.uses_projection, sc_in_proj);
          if (ps.uses_projection)
            sc_in_proj = true;
          break;
        case ShortcutMutationOp::kSetPreset: {
          if (m.preset_id == ShortcutPresetId::kRotateCandidateWithTab) {
            for (const char* lay : kSelectorLayouts) {
              for (const auto& [k, act] : GetRotateTabSelectorEntries()) {
                apply_processor_op(&ps.selector_bindings, "selector", lay, k,
                                   act, m.bool_value);
              }
            }
          } else if (m.bool_value) {
            RecomputeRuleShadowing(&ps.effective_rules);
            apply_preset_missing_only(m.preset_id, target, &ps.effective_rules,
                                      &ps.uses_projection);
          } else {
            for (const auto& bi : GetShortcutPresetBindingItems(m.preset_id)) {
              const ShortcutCondition wc = ParseShortcutCondition(bi.when);
              const ShortcutActionKind wa = ParseShortcutActionKind(bi.action);
              for (const auto& r : ps.effective_rules) {
                if (RuleMatches(r, wc, bi.accept, wa, bi.payload, resolver) &&
                    (IsImportedPresetRule(r, exact_sc_target) ||
                     r.origin != ShortcutOrigin::kHareManaged)) {
                  ps.uses_projection = true;
                  sc_in_proj = true;
                }
              }
              ShortcutMutation sub;
              sub.op = ShortcutMutationOp::kDisableRule;
              sub.target = target;
              sub.condition_text = bi.when;
              sub.key_text = bi.accept;
              sub.action_kind = wa;
              sub.payload = bi.payload;
              sub.disable_all_duplicates = true;
              sub.expected_semantic_id = bi.semantic_fingerprint;
              ApplyRuleOpToList(sub, resolver, &ps.effective_rules, nullptr,
                                &ps.uses_projection, sc_in_proj);
              if (ps.uses_projection)
                sc_in_proj = true;
            }
          }
          break;
        }
        default:
          break;
      }
    }
  }

  // Finalize shadowing, presets, and global impact classification.
  for (auto& [sid, ps] : proj.schemas) {
    RecomputeRuleShadowing(&ps.effective_rules);
    ps.presets =
        ComputePresetStates(ps.effective_rules, ps.selector_bindings, resolver);

    const auto sit = snapshot.schemas.find(sid);
    if (sit == snapshot.schemas.end())
      continue;
    const auto& ss = sit->second;
    ShortcutGlobalImpactEntry imp;
    imp.schema_id = sid;
    imp.schema_name = ss.target.display_name;
    if (!ss.source_verified || !ss.attribution_exact) {
      imp.kind = ShortcutGlobalImpactKind::kUnableToDetermine;
      imp.detail = ss.attribution_diagnostic;
    } else if (global_rule_edited && !ss.has_key_binder) {
      imp.kind = ShortcutGlobalImpactKind::kProcessorUnavailable;
      imp.detail = "key_binder processor not enabled";
    } else if (global_rule_edited &&
               (ss.import_preset_suppressed || ss.import_preset != "default")) {
      imp.kind = ShortcutGlobalImpactKind::kNotInherited;
      imp.detail = "does not import default key_binder preset";
    } else if (touched_global_fields.count("ascii_switch") > 0 &&
               ss.has_local_ascii_switch_map) {
      imp.kind = ShortcutGlobalImpactKind::kOverriddenLocally;
      imp.detail = "schema defines local ascii_composer/switch_key map";
    } else {
      bool any_overridden = false;
      bool any_effective = false;
      for (const auto& gk : global_added_rule_keys) {
        bool local_hit = false;
        for (const auto& lr : ss.local_attributed_rules) {
          if (!lr.disabled_managed && !lr.unsupported &&
              SameShortcutEvent(lr.event, gk)) {
            local_hit = true;
            break;
          }
        }
        if (local_hit)
          any_overridden = true;
        else
          any_effective = true;
      }
      if (any_overridden && any_effective) {
        imp.kind = ShortcutGlobalImpactKind::kPartiallyEffective;
        imp.detail = "some global rules are overridden by local schema rules";
      } else if (any_overridden && !any_effective) {
        imp.kind = ShortcutGlobalImpactKind::kOverriddenLocally;
        imp.detail = "overridden by local schema rule";
      } else {
        imp.kind = ShortcutGlobalImpactKind::kEffective;
      }
    }
    proj.global_impacts.push_back(std::move(imp));
  }

  proj.conflicts = AnalyzeShortcutConflicts(proj, &snapshot);

  // R2-P1-06: Compare conflict multisets by full structural signature and
  // occurrence index, and scope explicit_override_intent strictly to the
  // confirmed (event, condition) without wildcarding.
  std::map<std::string, size_t> base_occ_counter;
  std::map<std::string, ShortcutConflictSeverity> base_sev;
  for (const auto& bc : proj.baseline_conflicts) {
    const std::string& sig = bc.comparison_signature.empty()
                                 ? ConflictIdentityKey(bc)
                                 : bc.comparison_signature;
    const size_t occ = base_occ_counter[sig]++;
    base_sev[sig + "@occ=" + std::to_string(occ)] = bc.severity;
  }
  std::map<std::string, size_t> cur_occ_counter;
  for (auto& c : proj.conflicts) {
    if (drafts.empty()) {
      c.is_new_or_worsened = false;
    } else {
      const std::string& sig = c.comparison_signature.empty()
                                   ? ConflictIdentityKey(c)
                                   : c.comparison_signature;
      const size_t occ = cur_occ_counter[sig]++;
      const auto it = base_sev.find(sig + "@occ=" + std::to_string(occ));
      c.is_new_or_worsened =
          (it == base_sev.end() ||
           static_cast<int>(c.severity) > static_cast<int>(it->second));
    }
    if (c.is_new_or_worsened &&
        (c.code == "rule_shadowed" || c.code == "switcher_preempts_rule")) {
      const bool explicit_ok =
          override_intents.count(c.schema_id + "|" + c.normalized_event + "|" +
                                 c.condition_text) > 0 ||
          override_intents.count("*|" + c.normalized_event + "|" +
                                 c.condition_text) > 0;
      if (!explicit_ok) {
        c.severity = ShortcutConflictSeverity::kError;
      }
    }
    if (c.severity == ShortcutConflictSeverity::kError) {
      proj.has_error_conflict = true;
      if (c.is_new_or_worsened || drafts.empty())
        proj.has_new_error_conflict = true;
    }
  }
  return proj;
}

ShortcutPlan PlanShortcutChanges(const ShortcutSnapshot& snapshot,
                                 const ShortcutDraftSet& drafts,
                                 RimeApi* rime,
                                 const ShortcutKeyResolver* resolver) {
  ShortcutPlan plan;
  plan.projection = ProjectShortcutDrafts(snapshot, drafts, resolver);
  plan.conflicts = plan.projection.conflicts;

  // Validate every mutation first.
  for (const auto& [target, draft] : drafts) {
    for (const auto& m : draft.mutations) {
      const auto vr = ValidateShortcutMutation(snapshot, drafts, m, resolver);
      if (!vr.ok) {
        plan.error_code = (vr.code == "unsupported_yaml")
                              ? ConfigTransactionCode::kUnsupportedYaml
                              : (vr.code == "ownership_conflict")
                                    ? ConfigTransactionCode::kConflict
                                    : ConfigTransactionCode::kValidationFailed;
        plan.diagnostic = vr.diagnostic;
        return plan;
      }
    }
  }

  // Block on newly introduced or worsened Error-level conflicts.
  for (const auto& c : plan.conflicts) {
    if (c.severity == ShortcutConflictSeverity::kError && c.is_new_or_worsened) {
      plan.error_code = ConfigTransactionCode::kValidationFailed;
      plan.diagnostic = "Blocking shortcut conflict: " + c.code +
                        " (" + c.normalized_event + ")";
      return plan;
    }
  }

  // Check target documents.
  // R2-P1-04: Because std::map<ConfigTarget, ...> visits kDefault before
  // kSchema, feed post-global default rules into schema planning & readback!
  std::vector<ShortcutRule> post_global_default_rules =
      snapshot.global.default_effective_rules;
  std::map<std::string, std::string> post_global_ascii_switch_keys =
      snapshot.global.ascii_switch_keys;
  bool global_bindings_changed = false;

  for (const auto& [raw_target, draft] : drafts) {
    if (draft.mutations.empty())
      continue;
    const ConfigTarget target = CanonicalizeConfigTarget(raw_target);
    const auto doc_it = snapshot.documents.find(target);
    if (doc_it == snapshot.documents.end()) {
      plan.error_code = ConfigTransactionCode::kConflict;
      plan.diagnostic =
          "Missing baseline document for " + ConfigTargetFilename(target);
      return plan;
    }
    const ShortcutDocument& sdoc = doc_it->second;
    std::string cur_bytes = sdoc.doc.utf8_bytes;

    // P2-01: Preserve exact original schema_id spelling for filenames & deploy.
    ConfigTarget exact_target = target;
    const ShortcutSchemaSnapshot* sc_snap = nullptr;
    if (target.kind == ConfigTargetKind::kSchema) {
      for (const auto& [sid, ss] : snapshot.schemas) {
        if (CanonicalizeConfigTargetSchemaId(sid) ==
            CanonicalizeConfigTargetSchemaId(target.schema_id)) {
          sc_snap = &ss;
          exact_target.schema_id = ss.target.schema_id;
          break;
        }
      }
      if (!sc_snap) {
        plan.error_code = ConfigTransactionCode::kValidationFailed;
        plan.diagnostic =
            "Schema not found in snapshot: " + target.schema_id;
        return plan;
      }
    }

    // Pure RestoreInheritance works even if ownership_conflict is false and
    // skips unrelated non-binding edits.
    const bool restore_only =
        (draft.mutations.size() == 1u &&
         draft.mutations[0].op == ShortcutMutationOp::kRestoreInheritance);
    if (restore_only) {
      const PatchResult pr =
          RestoreShortcutInheritance(cur_bytes, exact_target, rime);
      if (pr.status != PatchStatus::kOk && pr.status != PatchStatus::kUnchanged) {
        plan.error_code = (pr.status == PatchStatus::kConflict)
                              ? ConfigTransactionCode::kConflict
                              : ConfigTransactionCode::kUnsupportedYaml;
        plan.diagnostic = pr.diagnostic;
        return plan;
      }
      ShortcutPlanDocument pd;
      pd.target = exact_target;
      pd.expected_snapshot = sdoc.doc.file_snapshot;
      pd.expected_sha256 = sdoc.doc.sha256;
      pd.original_bytes = sdoc.doc.utf8_bytes;
      pd.proposed_bytes = pr.patched_yaml;
      pd.changed = pr.changed;
      if (pd.changed) {
        // R2-P1-02: Re-parse preserved custom contributions from restored YAML
        // so hand-written user rules (e.g. F1) are included in readback verify!
        pd.verify_bindings_exact = true;
        const std::vector<ShortcutRule> exp_rules =
            BuildEffectiveRulesAfterRestore(
                snapshot, sc_snap, post_global_default_rules, pr.patched_yaml,
                resolver);
        pd.expected_bindings = RulesToBindingItems(exp_rules);
        if (target.kind == ConfigTargetKind::kDefault) {
          post_global_default_rules = exp_rules;
          global_bindings_changed = true;
        }
        plan.changed = true;
        plan.documents.push_back(std::move(pd));
      }
      continue;
    }

    if (sdoc.unsupported_yaml || sdoc.ownership_conflict) {
      plan.error_code = sdoc.ownership_conflict
                            ? ConfigTransactionCode::kConflict
                            : ConfigTransactionCode::kUnsupportedYaml;
      plan.diagnostic = sdoc.diagnostic;
      return plan;
    }

    ShortcutPlanDocument pd;
    pd.target = exact_target;
    pd.expected_snapshot = sdoc.doc.file_snapshot;
    pd.expected_sha256 = sdoc.doc.sha256;
    pd.original_bytes = sdoc.doc.utf8_bytes;

    // P1-04: Coalesce non-binding logical fields in causal order so repeated
    // edits or set-then-restore never emit duplicate or out-of-order PatchOps.
    enum class FieldIntent { kUnchanged = 0, kSet, kRestore };
    FieldIntent switcher_intent = FieldIntent::kUnchanged;
    std::vector<std::string> switcher_val;
    FieldIntent paging_scroll_intent = FieldIntent::kUnchanged;
    bool paging_scroll_val = false;
    FieldIntent alt_keys_intent = FieldIntent::kUnchanged;
    std::string alt_keys_val;
    std::optional<std::string> symbol_key_change;
    std::map<std::string, std::pair<FieldIntent, bool>> ascii_flag_intents;

    bool ascii_switch_restore_all = false;
    bool ascii_switch_clear_before_set = false;
    bool ascii_switch_edited = false;
    std::map<std::string, std::string> ascii_switch_updates;
    std::set<std::string> ascii_switch_removals;
    auto seed_schema_ascii_switch_if_needed = [&]() {
      if (target.kind == ConfigTargetKind::kSchema && !ascii_switch_edited) {
        const auto sub_info = InspectExistingPatchSubkeys(
            cur_bytes, "ascii_composer/switch_key");
        if (!sub_info.has_parent_map &&
            sub_info.flat_subkey_raw_values.empty() && sc_snap) {
          // R3-P1-05: Seed first local pin from schema's own deployed map if
          // present, otherwise from this batch's post-global effective map.
          const auto& seed_map = sc_snap->has_deployed_ascii_switch_keys
                                     ? sc_snap->deployed_ascii_switch_keys
                                     : post_global_ascii_switch_keys;
          for (const auto& [k, v] : seed_map) {
            ascii_switch_updates[k] = v;
          }
        }
      }
      ascii_switch_edited = true;
    };

    struct ProcMapIntent {
      bool restore_all = false;
      bool edited = false;
      std::map<std::string, std::string> updates;
      std::set<std::string> removals;
    };
    std::map<std::pair<std::string, std::string>, ProcMapIntent> proc_intents;
    auto seed_proc_map_if_needed = [&](const std::string& proc,
                                       const std::string& layout,
                                       ProcMapIntent* pi) {
      if (pi->edited)
        return;
      pi->edited = true;
      const std::string path = ProcessorMapConfigPath(proc, layout);
      const auto sub_info = InspectExistingPatchSubkeys(cur_bytes, path);
      if (!sub_info.has_parent_map && sub_info.flat_subkey_raw_values.empty()) {
        const std::vector<ShortcutProcessorBinding>* base_list = nullptr;
        if (proc == "selector") {
          base_list = sc_snap ? &sc_snap->selector_bindings
                              : &snapshot.global.selector_bindings;
        } else if (proc == "navigator") {
          base_list = sc_snap ? &sc_snap->navigator_bindings
                              : &snapshot.global.navigator_bindings;
        } else if (proc == "editor" && sc_snap) {
          base_list = &sc_snap->editor_bindings;
        } else if (proc == "chord_composer" && sc_snap) {
          base_list = &sc_snap->chord_bindings;
        } else if (proc == "ascii_composer") {
          base_list = sc_snap ? &sc_snap->ascii_composer_bindings
                              : &snapshot.global.ascii_composer_bindings;
        }
        if (base_list) {
          for (const auto& b : *base_list) {
            if (b.layout == layout && !b.key.canonical.empty()) {
              pi->updates[b.key.canonical] = b.action;
            }
          }
        }
      }
    };

    std::vector<ShortcutMutation> binding_mutations;
    for (const auto& m : draft.mutations) {
      switch (m.op) {
        case ShortcutMutationOp::kSetSwitcherHotkeys:
          switcher_intent = FieldIntent::kSet;
          switcher_val = m.hotkeys;
          break;
        case ShortcutMutationOp::kRestoreSwitcherHotkeys:
          switcher_intent = FieldIntent::kRestore;
          switcher_val.clear();
          break;
        case ShortcutMutationOp::kSetPagingOnScroll:
          paging_scroll_intent = FieldIntent::kSet;
          paging_scroll_val = m.bool_value;
          break;
        case ShortcutMutationOp::kRestorePagingOnScroll:
          paging_scroll_intent = FieldIntent::kRestore;
          break;
        case ShortcutMutationOp::kSetSymbolExpandKey:
          symbol_key_change = m.key_text;
          break;
        case ShortcutMutationOp::kSetAlternativeSelectKeys:
          alt_keys_intent = FieldIntent::kSet;
          alt_keys_val = m.payload;
          break;
        case ShortcutMutationOp::kRestoreAlternativeSelectKeys:
          alt_keys_intent = FieldIntent::kRestore;
          alt_keys_val.clear();
          break;
        case ShortcutMutationOp::kSetAsciiFlag:
          ascii_flag_intents[m.field_key] = {FieldIntent::kSet, m.bool_value};
          break;
        case ShortcutMutationOp::kRestoreAsciiFlag:
          ascii_flag_intents[m.field_key] = {FieldIntent::kRestore, false};
          break;
        case ShortcutMutationOp::kSetAsciiSwitchKey:
          if (ascii_switch_restore_all) {
            ascii_switch_restore_all = false;
            ascii_switch_clear_before_set = true;
            ascii_switch_edited = false;
            ascii_switch_updates.clear();
            ascii_switch_removals.clear();
            if (target.kind == ConfigTargetKind::kSchema && sc_snap) {
              // R4-P2-01: Seed restore-then-re-edit from the projected
              // effective map (schema source map if present, else this batch's
              // post-global effective map), never stale snapshot globals.
              const auto& seed_map = !sc_snap->source_ascii_switch_keys.empty()
                                         ? sc_snap->source_ascii_switch_keys
                                         : post_global_ascii_switch_keys;
              for (const auto& [k, v] : seed_map) {
                ascii_switch_updates[k] = v;
              }
              ascii_switch_edited = true;
            }
          }
          seed_schema_ascii_switch_if_needed();
          ascii_switch_removals.erase(m.field_key);
          ascii_switch_updates[m.field_key] = m.payload;
          break;
        case ShortcutMutationOp::kRestoreAsciiSwitchMap:
          ascii_switch_restore_all = true;
          ascii_switch_clear_before_set = false;
          ascii_switch_edited = false;
          ascii_switch_updates.clear();
          ascii_switch_removals.clear();
          break;
        case ShortcutMutationOp::kSetAsciiBinding:
        case ShortcutMutationOp::kRemoveAsciiBinding: {
          auto& pi = proc_intents[{"ascii_composer", ""}];
          if (pi.restore_all) {
            pi.restore_all = false;
            pi.edited = false;
            pi.updates.clear();
            pi.removals.clear();
          }
          seed_proc_map_if_needed("ascii_composer", "", &pi);
          ShortcutKey pk;
          NormalizeKeyTextForRule(m.key_text, ShortcutKeyPurpose::kProcessorMap,
                                  resolver, &pk);
          if (m.op == ShortcutMutationOp::kSetAsciiBinding) {
            pi.removals.erase(pk.canonical);
            pi.updates[pk.canonical] = m.payload;
          } else {
            pi.updates.erase(pk.canonical);
            pi.removals.insert(pk.canonical);
          }
          break;
        }
        case ShortcutMutationOp::kSetProcessorBinding:
        case ShortcutMutationOp::kRemoveProcessorBinding: {
          const std::string eff_layout =
              (m.field_key == "selector" || m.field_key == "navigator")
                  ? m.layout
                  : std::string();
          auto& pi = proc_intents[{m.field_key, eff_layout}];
          if (pi.restore_all) {
            pi.restore_all = false;
            pi.edited = false;
            pi.updates.clear();
            pi.removals.clear();
          }
          seed_proc_map_if_needed(m.field_key, eff_layout, &pi);
          ShortcutKey pk;
          NormalizeKeyTextForRule(m.key_text, ShortcutKeyPurpose::kProcessorMap,
                                  resolver, &pk);
          if (m.op == ShortcutMutationOp::kSetProcessorBinding) {
            pi.removals.erase(pk.canonical);
            pi.updates[pk.canonical] = m.payload;
          } else {
            pi.updates.erase(pk.canonical);
            pi.removals.insert(pk.canonical);
          }
          break;
        }
        case ShortcutMutationOp::kRestoreProcessorMap: {
          const std::string eff_layout =
              (m.field_key == "selector" || m.field_key == "navigator")
                  ? m.layout
                  : std::string();
          auto& pi = proc_intents[{m.field_key, eff_layout}];
          pi.restore_all = true;
          pi.edited = false;
          pi.updates.clear();
          pi.removals.clear();
          break;
        }
        case ShortcutMutationOp::kSetPreset:
          if (m.preset_id == ShortcutPresetId::kRotateCandidateWithTab) {
            for (const char* lay : kSelectorLayouts) {
              auto& pi = proc_intents[{"selector", lay}];
              if (pi.restore_all) {
                pi.restore_all = false;
                pi.edited = false;
                pi.updates.clear();
                pi.removals.clear();
              }
              seed_proc_map_if_needed("selector", lay, &pi);
              for (const auto& [k, act] : GetRotateTabSelectorEntries()) {
                if (m.bool_value) {
                  pi.removals.erase(k);
                  pi.updates[k] = act;
                } else {
                  pi.updates.erase(k);
                  pi.removals.insert(k);
                }
              }
            }
          } else {
            binding_mutations.push_back(m);
          }
          break;
        case ShortcutMutationOp::kAddRule:
        case ShortcutMutationOp::kOverrideRule:
        case ShortcutMutationOp::kEditRule:
        case ShortcutMutationOp::kDisableRule:
        case ShortcutMutationOp::kDeleteRule:
        case ShortcutMutationOp::kRestoreRule:
        case ShortcutMutationOp::kRestoreInheritance:
        case ShortcutMutationOp::kRebaseProjection:
          binding_mutations.push_back(m);
          break;
        default:
          plan.error_code = ConfigTransactionCode::kValidationFailed;
          plan.diagnostic = "Unsupported shortcut mutation operation";
          return plan;
      }
    }

    // Apply coalesced non-binding scalar patches (unique PatchOp per key).
    std::vector<PatchOp> remove_stage;
    std::vector<PatchOp> set_stage;
    if (switcher_intent == FieldIntent::kSet) {
      std::string raw_hk;
      bool supported = true;
      std::string sdiag;
      if (!BuildLosslessSequencePatchYaml(cur_bytes, "switcher/hotkeys",
                                          switcher_val, false, &raw_hk,
                                          &supported, &sdiag) ||
          !supported) {
        plan.error_code = ConfigTransactionCode::kUnsupportedYaml;
        plan.diagnostic = sdiag.empty()
                              ? "Cannot losslessly edit switcher/hotkeys"
                              : sdiag;
        return plan;
      }
      set_stage.push_back(PatchOp::SetPatchRawYaml("switcher/hotkeys", raw_hk));
      pd.verify_switcher_hotkeys = true;
      pd.expected_switcher_hotkeys = switcher_val;
    } else if (switcher_intent == FieldIntent::kRestore) {
      remove_stage.push_back(PatchOp::RemovePatchKey("switcher/hotkeys"));
      pd.verify_switcher_hotkeys = true;
      pd.expected_switcher_hotkeys = snapshot.global.default_switcher_hotkeys;
    }

    if (paging_scroll_intent == FieldIntent::kSet) {
      set_stage.push_back(
          PatchOp::SetPatchBool("style/paging_on_scroll", paging_scroll_val));
      pd.verify_paging_on_scroll = true;
      pd.expected_paging_on_scroll = paging_scroll_val;
    } else if (paging_scroll_intent == FieldIntent::kRestore) {
      remove_stage.push_back(PatchOp::RemovePatchKey("style/paging_on_scroll"));
      pd.verify_paging_on_scroll = true;
      pd.expected_paging_on_scroll =
          snapshot.global.default_source_paging_on_scroll;
    }

    const ShortcutProjectionSchema* proj_sc = nullptr;
    if (sc_snap) {
      const auto pit = plan.projection.schemas.find(sc_snap->target.schema_id);
      if (pit != plan.projection.schemas.end())
        proj_sc = &pit->second;
    }

    if (alt_keys_intent == FieldIntent::kSet) {
      set_stage.push_back(PatchOp::SetPatchString(
          "menu/alternative_select_keys", alt_keys_val));
      pd.verify_alt_select_keys = true;
      pd.expected_alt_select_keys = alt_keys_val;
    } else if (alt_keys_intent == FieldIntent::kRestore) {
      remove_stage.push_back(
          PatchOp::RemovePatchKey("menu/alternative_select_keys"));
      pd.verify_alt_select_keys = true;
      pd.expected_alt_select_keys =
          proj_sc ? proj_sc->alternative_select_keys
                  : plan.projection.global.alternative_select_keys;
    }

    for (const auto& [flag, fi] : ascii_flag_intents) {
      const std::string path = "ascii_composer/" + flag;
      if (fi.first == FieldIntent::kSet) {
        set_stage.push_back(PatchOp::SetPatchBool(path, fi.second));
        pd.expected_ascii_flags[flag] = fi.second;
        pd.expected_ascii_flags_opt[flag] = fi.second;
      } else if (fi.first == FieldIntent::kRestore) {
        remove_stage.push_back(PatchOp::RemovePatchKey(path));
        std::optional<bool> exp_opt;
        if (sc_snap) {
          if (const auto sfit = sc_snap->source_ascii_flags.find(flag);
              sfit != sc_snap->source_ascii_flags.end() &&
              sfit->second.has_value()) {
            exp_opt = sfit->second;
          } else if (const auto dfit =
                         snapshot.global.deployed_ascii_flags.find(flag);
                     dfit != snapshot.global.deployed_ascii_flags.end() &&
                     dfit->second.has_value()) {
            exp_opt = dfit->second;
          } else if (const auto gfit =
                         snapshot.global.default_source_ascii_flags.find(flag);
                     gfit != snapshot.global.default_source_ascii_flags.end()) {
            exp_opt = gfit->second;
          }
        } else {
          if (const auto gfit =
                  snapshot.global.default_source_ascii_flags.find(flag);
              gfit != snapshot.global.default_source_ascii_flags.end()) {
            exp_opt = gfit->second;
          }
        }
        pd.expected_ascii_flags_opt[flag] = exp_opt;
      }
    }

    if (!remove_stage.empty() || !set_stage.empty()) {
      const PatchResult staged = ApplyStagedCustomYamlOps(
          cur_bytes, exact_target.kind, remove_stage, set_stage, rime);
      if (staged.status != PatchStatus::kOk &&
          staged.status != PatchStatus::kUnchanged) {
        plan.error_code = (staged.status == PatchStatus::kValidationFailed)
                              ? ConfigTransactionCode::kValidationFailed
                              : ConfigTransactionCode::kUnsupportedYaml;
        plan.diagnostic = staged.diagnostic;
        return plan;
      }
      cur_bytes = staged.patched_yaml;
    }

    // P1-05: Apply ascii_composer/switch_key cleanly without overlapping parent+child removes!
    auto apply_nested_map_intent = [&](const std::string& path,
                                       bool restore_all,
                                       const std::map<std::string, std::string>& upds,
                                       const std::set<std::string>& rems,
                                       std::map<std::string, std::string>* out_expect)
        -> bool {
      if (restore_all) {
        const auto sub = InspectExistingPatchSubkeys(cur_bytes, path);
        if (!sub.valid || sub.has_nested_ancestor) {
          plan.error_code = ConfigTransactionCode::kUnsupportedYaml;
          plan.diagnostic = sub.diagnostic.empty()
                                ? ("Nested ancestor overlaps " + path)
                                : sub.diagnostic;
          return false;
        }
        std::vector<PatchOp> rs;
        if (sub.has_parent_map) {
          rs.push_back(PatchOp::RemovePatchKey(path));
        } else {
          for (const auto& [sk, _] : sub.flat_subkey_raw_values) {
            rs.push_back(PatchOp::RemovePatchKey(path + "/" + sk));
          }
        }
        if (!rs.empty()) {
          const PatchResult pr = ApplyStagedCustomYamlOps(
              cur_bytes, exact_target.kind, rs, {}, rime);
          if (pr.status != PatchStatus::kOk &&
              pr.status != PatchStatus::kUnchanged) {
            plan.error_code = ConfigTransactionCode::kUnsupportedYaml;
            plan.diagnostic = pr.diagnostic;
            return false;
          }
          cur_bytes = pr.patched_yaml;
        }
        return true;
      }
      if (upds.empty() && rems.empty())
        return true;
      std::vector<std::pair<std::string, std::string>> uv(upds.begin(),
                                                          upds.end());
      std::vector<std::string> rv(rems.begin(), rems.end());
      const PatchResult pr = PatchNestedMappingKeyLossless(
          cur_bytes, exact_target.kind, path, uv, rv, rime);
      if (pr.status != PatchStatus::kOk &&
          pr.status != PatchStatus::kUnchanged) {
        plan.error_code = (pr.status == PatchStatus::kValidationFailed)
                              ? ConfigTransactionCode::kValidationFailed
                              : ConfigTransactionCode::kUnsupportedYaml;
        plan.diagnostic = pr.diagnostic;
        return false;
      }
      cur_bytes = pr.patched_yaml;
      if (out_expect) {
        for (const auto& [k, v] : upds)
          (*out_expect)[k] = v;
      }
      return true;
    };

    if (ascii_switch_restore_all || ascii_switch_edited) {
      if (ascii_switch_clear_before_set && !ascii_switch_restore_all) {
        // R4-P2-01: Drop pre-restore local switch_key entries (e.g. extra
        // Alt_L) before writing the newly seeded map.
        if (!apply_nested_map_intent("ascii_composer/switch_key", true, {}, {},
                                     nullptr)) {
          return plan;
        }
      }
      if (target.kind == ConfigTargetKind::kDefault &&
          !ascii_switch_restore_all) {
        const auto sub = InspectExistingPatchSubkeys(
            cur_bytes, "ascii_composer/switch_key");
        if (sub.has_parent_map) {
          if (!apply_nested_map_intent("ascii_composer/switch_key", false,
                                       ascii_switch_updates,
                                       ascii_switch_removals,
                                       nullptr)) {
            return plan;
          }
        } else {
          std::vector<PatchOp> sw_set;
          for (const auto& [k, v] : ascii_switch_updates) {
            sw_set.push_back(
                PatchOp::SetPatchString("ascii_composer/switch_key/" + k, v));
          }
          const PatchResult pr = ApplyStagedCustomYamlOps(
              cur_bytes, exact_target.kind, {}, sw_set, rime);
          if (pr.status != PatchStatus::kOk &&
              pr.status != PatchStatus::kUnchanged) {
            plan.error_code = ConfigTransactionCode::kUnsupportedYaml;
            plan.diagnostic = pr.diagnostic;
            return plan;
          }
          cur_bytes = pr.patched_yaml;
        }
      } else {
        if (!apply_nested_map_intent(
                "ascii_composer/switch_key", ascii_switch_restore_all,
                ascii_switch_updates, ascii_switch_removals, nullptr)) {
          return plan;
        }
      }
      // R2-P1-07 + R3-P1-05: Verify the FULL exact deployed switch_key map on
      // both edit and restore (empty {} when schema restores to global
      // fallback!).
      pd.verify_ascii_switch_exact = true;
      if (ascii_switch_restore_all) {
        if (sc_snap) {
          pd.expected_ascii_switch_keys = sc_snap->source_ascii_switch_keys;
        } else {
          pd.expected_ascii_switch_keys =
              snapshot.global.default_source_ascii_switch_keys;
        }
      } else {
        pd.expected_ascii_switch_keys =
            proj_sc ? proj_sc->ascii_switch_keys
                    : plan.projection.global.ascii_switch_keys;
      }
      if (target.kind == ConfigTargetKind::kDefault) {
        post_global_ascii_switch_keys = pd.expected_ascii_switch_keys;
      }
    }

    for (const auto& [pl, pi] : proc_intents) {
      const std::string path = ProcessorMapConfigPath(pl.first, pl.second);
      if (!apply_nested_map_intent(path, pi.restore_all, pi.updates,
                                   pi.removals, nullptr)) {
        return plan;
      }
      // R2-P1-07: Always populate FULL expected map (including empty/restored).
      pd.verify_processor_map_paths.insert(path);
      std::map<std::string, std::string> full_expected;
      if (pi.restore_all) {
        if (sc_snap) {
          if (const auto sit = sc_snap->source_processor_maps.find(path);
              sit != sc_snap->source_processor_maps.end()) {
            full_expected = sit->second;
          } else if (const auto git =
                         snapshot.global.default_source_processor_maps.find(
                             path);
                     git != snapshot.global.default_source_processor_maps.end()) {
            full_expected = git->second;
          }
        } else if (const auto git =
                       snapshot.global.default_source_processor_maps.find(path);
                   git != snapshot.global.default_source_processor_maps.end()) {
          full_expected = git->second;
        }
      } else {
        const std::vector<ShortcutProcessorBinding>* eff_list = nullptr;
        if (proj_sc) {
          if (pl.first == "selector")
            eff_list = &proj_sc->selector_bindings;
          else if (pl.first == "editor")
            eff_list = &proj_sc->editor_bindings;
          else if (pl.first == "navigator")
            eff_list = &proj_sc->navigator_bindings;
          else if (pl.first == "chord_composer")
            eff_list = &proj_sc->chord_bindings;
          else if (pl.first == "ascii_composer")
            eff_list = &proj_sc->ascii_composer_bindings;
        } else {
          if (pl.first == "selector")
            eff_list = &plan.projection.global.selector_bindings;
          else if (pl.first == "navigator")
            eff_list = &plan.projection.global.navigator_bindings;
          else if (pl.first == "ascii_composer")
            eff_list = &plan.projection.global.ascii_composer_bindings;
        }
        if (eff_list) {
          for (const auto& b : *eff_list) {
            if (b.config_path == path && !b.key.canonical.empty()) {
              full_expected[b.key.canonical] = b.action;
            }
          }
        }
      }
      pd.expected_processor_maps[path] = std::move(full_expected);
    }

    // Apply key-only symbol expand key update on the same schema custom file.
    if (symbol_key_change.has_value() && sc_snap) {
      const SymbolPatchResult sp = PlanSymbolExpandKeyOnlyUpdate(
          cur_bytes, sc_snap->symbol_snapshot, *symbol_key_change, rime);
      if (sp.status != SymbolPatchStatus::kOk &&
          sp.status != SymbolPatchStatus::kUnchanged) {
        plan.error_code = (sp.status == SymbolPatchStatus::kInvalidKey)
                              ? ConfigTransactionCode::kValidationFailed
                              : ConfigTransactionCode::kConflict;
        plan.diagnostic = sp.diagnostic;
        return plan;
      }
      cur_bytes = sp.patched_yaml;
      pd.expected_symbol_expand_key = *symbol_key_change;
      pd.symbol_insert_mode = sc_snap->symbol_snapshot.insert_mode;
      pd.expected_symbol_filters = sc_snap->deployed_filters;
    }

    // P1-01 / P1-02 / P1-03 / P1-07: Execute ALL key_binder/bindings mutations
    // causally in order on (cur_bytes, cur_meta, cur_rules).
    if (!binding_mutations.empty()) {
      ShortcutManagedMetadata cur_meta = sdoc.metadata;
      if (cur_meta.present && cur_meta.valid) {
        cur_meta.target = ConfigTargetFilename(exact_target);
      } else {
        cur_meta = ShortcutManagedMetadata{};
        cur_meta.version = kShortcutManagedMetadataVersion;
        cur_meta.target = ConfigTargetFilename(exact_target);
        cur_meta.mode = ShortcutManagedMode::kAppend;
      }
      if (cur_meta.base_fingerprint.empty()) {
        if (sc_snap) {
          const std::string fp_preset =
              ResolveEffectiveBaseFingerprintPreset(*sc_snap, cur_meta);
          ComputeCanonicalShortcutBaseFingerprint(
              snapshot, sc_snap, fp_preset, post_global_default_rules,
              &cur_meta.base_fingerprint);
        } else {
          ComputeCanonicalShortcutBaseFingerprint(
              snapshot, nullptr, "default", {}, &cur_meta.base_fingerprint);
        }
      }

      // R2-P1-04: When default.custom.yaml also changed in this same Apply,
      // seed schema planning from the post-global default contributions plus
      // schema-local attributed rules (real librime merge order!).
      std::vector<ShortcutRule> cur_rules;
      if (sc_snap) {
        if (global_bindings_changed && !sc_snap->import_preset_suppressed &&
            sc_snap->import_preset == "default" && sc_snap->attribution_exact) {
          cur_rules = ComposeSchemaRulesFromProjectedGlobal(
              *sc_snap, post_global_default_rules);
        } else {
          cur_rules = sc_snap->effective_rules;
        }
      } else {
        cur_rules = snapshot.global.default_effective_rules;
      }

      // R8-P1-02 + R9-P2-01: Cancel same-batch disable+restore pairs for
      // managed rules in kAppend mode before mutating YAML or setting exact
      // readback checks.
      binding_mutations = CancelNoOpAppendDisableRestorePairs(
          cur_meta.mode, cur_rules, exact_target, binding_mutations, resolver);

      auto rule_to_item = [](const ShortcutRule& r,
                             ShortcutBindingItem* out,
                             std::string* err) -> bool {
        if (r.is_opaque && r.raw_yaml.empty()) {
          if (err) {
            *err =
                "Opaque extension rule lacks verbatim raw YAML; cannot "
                "materialize safely";
          }
          return false;
        }
        *out = ShortcutBindingItem{};
        out->when = ShortcutConditionString(r.condition);
        out->accept = r.event.original.empty() ? r.event.canonical
                                               : r.event.original;
        out->action = ShortcutActionKindString(r.action.kind);
        out->payload = r.action.original_payload.empty()
                           ? r.action.payload
                           : r.action.original_payload;
        out->is_opaque = r.is_opaque;
        out->raw_yaml = r.raw_yaml;
        out->semantic_fingerprint =
            r.semantic_fingerprint.empty()
                ? ComputeBindingSemanticId(out->when, out->accept, out->action,
                                           out->payload, out->raw_yaml)
                : r.semantic_fingerprint;
        return true;
      };

      auto target_fname_canon =
          CanonicalizeConfigTargetSchemaId(ConfigTargetFilename(exact_target));

      auto is_from_exact_target = [&](const ShortcutRule& r) {
        return !r.source_path.empty() &&
               CanonicalizeConfigTargetSchemaId(r.source_path) ==
                   target_fname_canon;
      };

      auto is_projection_mode = [&]() {
        return cur_meta.mode == ShortcutManagedMode::kGlobalProjection ||
               cur_meta.mode == ShortcutManagedMode::kLocalProjection ||
               cur_meta.mode == ShortcutManagedMode::kDetachedProjection;
      };

      auto is_in_projection_list = [&](const ShortcutRule& r) {
        return !(cur_meta.mode == ShortcutManagedMode::kLocalProjection &&
                 IsImportedPresetRule(r, exact_target));
      };

      auto sync_rule_custom_indices_from_family =
          [&](const ShortcutBindingFamilyInspection& fam) {
            size_t direct_pos = 0;
            size_t append_pos = 0;
            const bool proj_mode = is_projection_mode();
            for (auto& cr : cur_rules) {
              if (cr.disabled_managed)
                continue;
              if (proj_mode) {
                if (!is_in_projection_list(cr) || !fam.has_direct_bindings)
                  continue;
                while (direct_pos < fam.direct_items.size() &&
                       fam.direct_items[direct_pos].semantic_fingerprint !=
                           cr.semantic_fingerprint) {
                  ++direct_pos;
                }
                if (direct_pos < fam.direct_items.size()) {
                  cr.in_custom_append = false;
                  cr.custom_item_index = direct_pos;
                  if (!fam.direct_items[direct_pos].raw_yaml.empty())
                    cr.raw_yaml = fam.direct_items[direct_pos].raw_yaml;
                  ++direct_pos;
                }
                continue;
              }
              if (!is_from_exact_target(cr) ||
                  IsImportedPresetRule(cr, exact_target)) {
                continue;
              }
              if (cr.in_custom_append && fam.has_append_bindings) {
                while (append_pos < fam.append_items.size() &&
                       fam.append_items[append_pos].semantic_fingerprint !=
                           cr.semantic_fingerprint) {
                  ++append_pos;
                }
                if (append_pos < fam.append_items.size()) {
                  cr.custom_item_index = append_pos;
                  if (!fam.append_items[append_pos].raw_yaml.empty())
                    cr.raw_yaml = fam.append_items[append_pos].raw_yaml;
                  ++append_pos;
                }
              } else if (!cr.in_custom_append && fam.has_direct_bindings) {
                while (direct_pos < fam.direct_items.size() &&
                       fam.direct_items[direct_pos].semantic_fingerprint !=
                           cr.semantic_fingerprint) {
                  ++direct_pos;
                }
                if (direct_pos < fam.direct_items.size()) {
                  cr.custom_item_index = direct_pos;
                  if (!fam.direct_items[direct_pos].raw_yaml.empty())
                    cr.raw_yaml = fam.direct_items[direct_pos].raw_yaml;
                  ++direct_pos;
                }
              }
            }
          };

      // R4-P1-01 + R5-P1-01: Locate live custom/projection rule strictly by
      // (source_file, list_kind, semantic, per-list occurrence) and verify raw
      // YAML fragment. Refuse modification if ambiguous or drifted.
      auto find_live_custom_index =
          [&](const ShortcutBindingFamilyInspection& fam,
              const ShortcutRule& r, bool* out_in_append,
              size_t* out_idx, size_t* out_file_occ) -> bool {
        const bool proj_mode = is_projection_mode();
        if (proj_mode) {
          if (!is_in_projection_list(r) || !fam.has_direct_bindings)
            return false;
        } else {
          if (!is_from_exact_target(r) || IsImportedPresetRule(r, exact_target))
            return false;
        }
        const bool in_app = proj_mode ? false : r.in_custom_append;
        if (in_app ? !fam.has_append_bindings : !fam.has_direct_bindings)
          return false;
        const auto& items = in_app ? fam.append_items : fam.direct_items;
        const std::string want = r.semantic_fingerprint.empty()
                                     ? SemanticKeyForRule(r)
                                     : r.semantic_fingerprint;
        size_t target_list_occ = 0;
        bool saw_self = false;
        for (const auto& cr : cur_rules) {
          if (&cr == &r) {
            saw_self = true;
            break;
          }
          if (cr.disabled_managed)
            continue;
          if (proj_mode) {
            if (!is_in_projection_list(cr))
              continue;
          } else {
            if (!is_from_exact_target(cr) ||
                IsImportedPresetRule(cr, exact_target) ||
                cr.in_custom_append != in_app) {
              continue;
            }
          }
          const std::string csem = cr.semantic_fingerprint.empty()
                                       ? SemanticKeyForRule(cr)
                                       : cr.semantic_fingerprint;
          if (csem == want)
            ++target_list_occ;
        }
        if (!saw_self)
          return false;

        std::vector<size_t> matching_indices;
        for (size_t i = 0; i < items.size(); ++i) {
          if (items[i].semantic_fingerprint == want)
            matching_indices.push_back(i);
        }
        if (target_list_occ >= matching_indices.size())
          return false;

        size_t idx = matching_indices[target_list_occ];
        if (!r.raw_yaml.empty() && !items[idx].raw_yaml.empty()) {
          const std::string want_raw = TrimRawYamlForCompare(r.raw_yaml);
          const std::string got_raw = TrimRawYamlForCompare(items[idx].raw_yaml);
          if (want_raw != got_raw) {
            size_t raw_hits = 0;
            size_t raw_idx = 0;
            for (size_t mi : matching_indices) {
              if (TrimRawYamlForCompare(items[mi].raw_yaml) == want_raw) {
                raw_idx = mi;
                ++raw_hits;
              }
            }
            if (raw_hits == 1u && r.custom_item_index == raw_idx) {
              idx = raw_idx;
            } else {
              return false;
            }
          }
        }
        if (out_in_append)
          *out_in_append = in_app;
        if (out_idx)
          *out_idx = idx;
        if (out_file_occ)
          *out_file_occ = ComputeFamilyFileOccAt(fam, in_app, idx, want);
        return true;
      };

      auto count_materialized_occurrences =
          [&](ShortcutManagedMode mode,
              const std::set<std::string>& exclude_ids) {
            std::map<std::string, size_t> counts;
            for (const auto& r : cur_rules) {
              if (r.disabled_managed)
                continue;
              if (exclude_ids.count(r.id) > 0)
                continue;
              if (mode == ShortcutManagedMode::kLocalProjection &&
                  IsImportedPresetRule(r, exact_target)) {
                continue;
              }
              const std::string sem = r.semantic_fingerprint.empty()
                                          ? SemanticKeyForRule(r)
                                          : r.semantic_fingerprint;
              counts[sem]++;
            }
            return counts;
          };

      auto ensure_projection_mode = [&](bool detached,
                                        const std::set<std::string>& extra_disable_ids,
                                        const std::vector<ShortcutBindingItem>& extra_append) -> bool {
        const bool was_projection_mode = is_projection_mode();
        if (target.kind == ConfigTargetKind::kDefault) {
          if (!snapshot.default_source_verified ||
              !snapshot.default_attribution_exact ||
              snapshot.default_bindings_truncated) {
            plan.error_code = ConfigTransactionCode::kUnsupportedYaml;
            plan.diagnostic =
                "Default source attribution is incomplete; edit in Advanced "
                "YAML";
            return false;
          }
          cur_meta.mode = ShortcutManagedMode::kGlobalProjection;
          pd.projection_summary =
              "Pins resolved default.yaml bindings in default.custom.yaml";
        } else if (detached) {
          if (!sc_snap->can_safely_materialize_detached) {
            plan.error_code = ConfigTransactionCode::kUnsupportedYaml;
            plan.diagnostic = sc_snap->materialize_block_reason;
            return false;
          }
          cur_meta.mode = ShortcutManagedMode::kDetachedProjection;
          if (!cur_meta.has_import_preset_original) {
            const ShortcutBindingFamilyInspection live_fam =
                InspectShortcutBindingFamily(cur_bytes, exact_target.kind);
            const std::string live_preset =
                ResolveRestoredEffectivePreset(*sc_snap, live_fam);
            cur_meta.has_import_preset_original = true;
            cur_meta.import_preset_was_present = !live_preset.empty();
            cur_meta.import_preset_original = live_preset;
          }
          pd.projection_summary =
              "Detaches key_binder/import_preset via YAML null and pins filtered "
              "effective bindings locally";
        } else {
          if (!sc_snap->can_safely_materialize_local) {
            plan.error_code = ConfigTransactionCode::kUnsupportedYaml;
            plan.diagnostic = sc_snap->materialize_block_reason;
            return false;
          }
          if (cur_meta.mode != ShortcutManagedMode::kDetachedProjection) {
            cur_meta.mode = ShortcutManagedMode::kLocalProjection;
            pd.projection_summary =
                "Pins filtered schema-local bindings while keeping "
                "import_preset";
          }
        }
        pd.requires_projection_confirm = true;
        plan.requires_projection_confirmation = true;

        // R5-P2-01 + R6-P2-01: When first transitioning into projection mode,
        // stamp the canonical base fingerprint using the live effective preset
        // from candidate YAML and live post-global default rules.
        if (!was_projection_mode) {
          if (target.kind == ConfigTargetKind::kDefault) {
            ComputeCanonicalShortcutBaseFingerprint(
                snapshot, nullptr, "default", {}, &cur_meta.base_fingerprint);
          } else if (sc_snap) {
            const ShortcutBindingFamilyInspection live_fam =
                InspectShortcutBindingFamily(cur_bytes, exact_target.kind);
            const std::string fp_preset =
                (cur_meta.mode == ShortcutManagedMode::kDetachedProjection)
                    ? ResolveEffectiveBaseFingerprintPreset(*sc_snap, cur_meta)
                    : ResolveRestoredEffectivePreset(*sc_snap, live_fam);
            ComputeCanonicalShortcutBaseFingerprint(
                snapshot, sc_snap, fp_preset, post_global_default_rules,
                &cur_meta.base_fingerprint);
          }
        }

        std::vector<ShortcutBindingItem> materialized;
        for (const auto& r : cur_rules) {
          if (r.disabled_managed)
            continue;
          if (extra_disable_ids.count(r.id) > 0)
            continue;
          // R4-P1-02: Skip ALL imported preset rules (including imported
          // default.custom.yaml Hare-managed/user-custom entries) so
          // kLocalProjection never duplicates them!
          if (cur_meta.mode == ShortcutManagedMode::kLocalProjection &&
              IsImportedPresetRule(r, exact_target)) {
            continue;
          }
          ShortcutBindingItem bi;
          std::string rerr;
          if (!rule_to_item(r, &bi, &rerr)) {
            plan.error_code = ConfigTransactionCode::kUnsupportedYaml;
            plan.diagnostic = rerr;
            return false;
          }
          materialized.push_back(std::move(bi));
        }
        for (const auto& bi : extra_append) {
          materialized.push_back(bi);
        }

        const PatchResult pr = ApplyShortcutProjectionYaml(
            cur_bytes, exact_target, cur_meta.mode, materialized,
            sc_snap ? sc_snap->preserved_kb_raw_fields
                    : std::map<std::string, std::string>{},
            cur_meta, rime);
        if (pr.status != PatchStatus::kOk &&
            pr.status != PatchStatus::kUnchanged) {
          plan.error_code = (pr.status == PatchStatus::kValidationFailed)
                                ? ConfigTransactionCode::kValidationFailed
                                : ConfigTransactionCode::kUnsupportedYaml;
          plan.diagnostic = pr.diagnostic;
          return false;
        }
        cur_bytes = pr.patched_yaml;
        cur_meta = ParseShortcutManagedMetadata(cur_bytes, exact_target);
        for (auto& r : cur_rules) {
          if (extra_disable_ids.count(r.id) > 0)
            r.disabled_managed = true;
        }
        return true;
      };

      auto append_items_now = [&](const std::vector<ShortcutBindingItem>& items,
                                  const std::string& op_name,
                                  const std::string& pair_id) -> bool {
        if (items.empty())
          return true;
        // R4-P1-01: Record exact per-file occurrence index for each appended
        // managed entry so existing hand-written duplicates keep kUserCustom.
        std::map<std::string, size_t> pre_counts;
        if (is_projection_mode()) {
          pre_counts = count_materialized_occurrences(cur_meta.mode, {});
        } else {
          const ShortcutBindingFamilyInspection pre_fam =
              InspectShortcutBindingFamily(cur_bytes, exact_target.kind);
          pre_counts = CountFamilyFileOccurrences(pre_fam);
        }
        for (const auto& bi : items) {
          ShortcutManagedEntry me;
          me.id = AllocateUniqueManagedId(cur_meta, "m",
                                          bi.semantic_fingerprint);
          me.op = op_name;
          me.semantic_id = bi.semantic_fingerprint;
          me.occurrence = pre_counts[bi.semantic_fingerprint]++;
          me.source = ConfigTargetFilename(exact_target);
          me.accept = bi.accept;
          me.when = bi.when;
          me.action = bi.action;
          me.payload = bi.payload;
          me.pair_id = pair_id;
          me.enabled = true;
          cur_meta.entries.push_back(std::move(me));
        }
        if (is_projection_mode()) {
          const bool detached =
              (cur_meta.mode == ShortcutManagedMode::kDetachedProjection);
          if (!ensure_projection_mode(detached, {}, items))
            return false;
        } else {
          const PatchResult pr = AppendShortcutBindingsLossless(
              cur_bytes, exact_target.kind, items, &cur_meta, rime);
          if (pr.status != PatchStatus::kOk &&
              pr.status != PatchStatus::kUnchanged) {
            plan.error_code = (pr.status == PatchStatus::kValidationFailed)
                                  ? ConfigTransactionCode::kValidationFailed
                                  : ConfigTransactionCode::kUnsupportedYaml;
            plan.diagnostic = pr.diagnostic;
            return false;
          }
          cur_bytes = pr.patched_yaml;
          cur_meta = ParseShortcutManagedMetadata(cur_bytes, exact_target);
        }
        const ShortcutBindingFamilyInspection post_fam =
            InspectShortcutBindingFamily(cur_bytes, exact_target.kind);
        const bool appended_to_append =
            (!is_projection_mode() && post_fam.has_append_bindings);
        const auto& post_list = appended_to_append ? post_fam.append_items
                                                   : post_fam.direct_items;
        const size_t base_idx =
            (post_list.size() >= items.size())
                ? (post_list.size() - items.size())
                : 0u;
        for (size_t ii = 0; ii < items.size(); ++ii) {
          const auto& bi = items[ii];
          ShortcutRule nr;
          nr.condition = ParseShortcutCondition(bi.when);
          NormalizeKeyTextForRule(bi.accept, ShortcutKeyPurpose::kAccept,
                                  resolver, &nr.event);
          nr.action.kind = ParseShortcutActionKind(bi.action);
          nr.action.payload = bi.payload;
          nr.action.original_payload = bi.payload;
          nr.origin = ShortcutOrigin::kHareManaged;
          nr.original_target = exact_target;
          nr.source_path = ConfigTargetFilename(exact_target);
          nr.semantic_fingerprint = bi.semantic_fingerprint;
          nr.pair_id = pair_id;
          nr.in_custom_append = appended_to_append;
          const size_t post_idx = base_idx + ii;
          if (post_idx < post_list.size()) {
            nr.custom_item_index = post_idx;
            nr.raw_yaml = post_list[post_idx].raw_yaml;
          }
          size_t occ = 0;
          for (const auto& cr : cur_rules) {
            if (!cr.disabled_managed &&
                cr.semantic_fingerprint == bi.semantic_fingerprint) {
              ++occ;
            }
          }
          nr.occurrence = occ;
          nr.id = "draft:" + bi.semantic_fingerprint + ":" +
                  std::to_string(cur_rules.size());
          cur_rules.push_back(std::move(nr));
        }
        return true;
      };

      // R6-P1-02: Compute canonical source bucket & per-contribution-source
      // occurrence for projection exclusions (never global merged occurrence).
      auto resolve_exclusion_for_rule =
          [&](const ShortcutManagedMetadata& ref_meta,
              const ShortcutRule& hr) -> ShortcutProjectionExcluded {
        const std::string hsem = hr.semantic_fingerprint.empty()
                                     ? SemanticKeyForRule(hr)
                                     : hr.semantic_fingerprint;
        const bool in_proj =
            (ref_meta.mode == ShortcutManagedMode::kGlobalProjection ||
             ref_meta.mode == ShortcutManagedMode::kLocalProjection ||
             ref_meta.mode == ShortcutManagedMode::kDetachedProjection);
        const bool is_local_imported =
            (ref_meta.mode == ShortcutManagedMode::kLocalProjection &&
             IsImportedPresetRule(hr, exact_target));
        if (!in_proj || is_local_imported) {
          const std::string bucket =
              CanonicalExclusionSourceForRule(hr, exact_target);
          size_t per_source_occ = 0;
          for (const auto& cr : cur_rules) {
            if (&cr == &hr)
              break;
            if (cr.disabled_managed)
              continue;
            if (!IsImportedPresetRule(cr, exact_target) &&
                cr.origin == ShortcutOrigin::kHareManaged) {
              continue;
            }
            const std::string csem = cr.semantic_fingerprint.empty()
                                         ? SemanticKeyForRule(cr)
                                         : cr.semantic_fingerprint;
            if (csem == hsem &&
                CanonicalExclusionSourceForRule(cr, exact_target) == bucket) {
              ++per_source_occ;
            }
          }
          return {hsem, per_source_occ, bucket};
        }

        // Already in projection mode excluding a materialized base item: map
        // hr's base-only ordinal onto remaining items from BuildRebaseBaseItems.
        struct TaggedBaseItem {
          std::string bucket;
          std::string sem;
          size_t per_source_occ = 0;
        };
        std::vector<ShortcutBindingItem> base_items;
        std::string tmp_fp;
        if (BuildRebaseBaseItems(snapshot, sc_snap, ref_meta,
                                 post_global_default_rules, &base_items,
                                 &tmp_fp)) {
          std::vector<TaggedBaseItem> remaining;
          std::map<std::pair<std::string, std::string>, size_t> bucket_occ;
          for (const auto& bi : base_items) {
            const std::string b =
                NormalizeExclusionBucketLocal(bi.origin_hint, exact_target);
            const size_t socc = bucket_occ[{b, bi.semantic_fingerprint}]++;
            bool already_excl = false;
            for (const auto& ex : ref_meta.excluded) {
              if (NormalizeExclusionBucketLocal(ex.source, exact_target) == b &&
                  ex.semantic_id == bi.semantic_fingerprint &&
                  ex.occurrence == socc) {
                already_excl = true;
                break;
              }
            }
            if (!already_excl) {
              remaining.push_back({b, bi.semantic_fingerprint, socc});
            }
          }
          size_t base_pos = 0;
          bool found_self = false;
          for (const auto& cr : cur_rules) {
            if (&cr == &hr) {
              found_self = true;
              break;
            }
            if (cr.disabled_managed || !is_in_projection_list(cr))
              continue;
            if (!IsImportedPresetRule(cr, exact_target) &&
                cr.origin == ShortcutOrigin::kHareManaged) {
              continue;
            }
            ++base_pos;
          }
          if (found_self && base_pos < remaining.size() &&
              remaining[base_pos].sem == hsem) {
            return {hsem, remaining[base_pos].per_source_occ,
                    remaining[base_pos].bucket};
          }
        }

        const std::string bucket =
            CanonicalExclusionSourceForRule(hr, exact_target);
        size_t occ = 0;
        for (const auto& cr : cur_rules) {
          if (&cr == &hr)
            break;
          if (cr.disabled_managed)
            continue;
          if (!IsImportedPresetRule(cr, exact_target) &&
              cr.origin == ShortcutOrigin::kHareManaged) {
            continue;
          }
          const std::string csem = cr.semantic_fingerprint.empty()
                                       ? SemanticKeyForRule(cr)
                                       : cr.semantic_fingerprint;
          if (csem == hsem &&
              CanonicalExclusionSourceForRule(cr, exact_target) == bucket) {
            ++occ;
          }
        }
        std::vector<size_t> existing_ex;
        for (const auto& ex : ref_meta.excluded) {
          if (ex.semantic_id == hsem &&
              NormalizeExclusionBucketLocal(ex.source, exact_target) ==
                  bucket) {
            existing_ex.push_back(ex.occurrence);
          }
        }
        std::sort(existing_ex.begin(), existing_ex.end());
        for (size_t eocc : existing_ex) {
          if (eocc <= occ)
            ++occ;
        }
        return {hsem, occ, bucket};
      };

      std::map<std::string, ShortcutProjectionExcluded>
          batch_excluded_by_rule_id;
      std::map<std::string, std::string> batch_disabled_managed_entry_id;

      for (const auto& m : binding_mutations) {
        if (m.op == ShortcutMutationOp::kRestoreInheritance) {
          batch_excluded_by_rule_id.clear();
          batch_disabled_managed_entry_id.clear();
          const PatchResult pr =
              RestoreShortcutInheritance(cur_bytes, exact_target, rime);
          if (pr.status != PatchStatus::kOk &&
              pr.status != PatchStatus::kUnchanged) {
            plan.error_code = (pr.status == PatchStatus::kConflict)
                                  ? ConfigTransactionCode::kConflict
                                  : ConfigTransactionCode::kUnsupportedYaml;
            plan.diagnostic = pr.diagnostic;
            return plan;
          }
          cur_bytes = pr.patched_yaml;
          cur_meta = ShortcutManagedMetadata{};
          cur_meta.version = kShortcutManagedMetadataVersion;
          cur_meta.target = ConfigTargetFilename(exact_target);
          cur_meta.mode = ShortcutManagedMode::kAppend;
          if (sc_snap) {
            // R6-P2-01: Derive restored effective preset from restored
            // candidate YAML + schema source (never stale pre-restore flags).
            const ShortcutBindingFamilyInspection restored_fam =
                InspectShortcutBindingFamily(cur_bytes, exact_target.kind);
            const std::string restored_preset =
                ResolveRestoredEffectivePreset(*sc_snap, restored_fam);
            ComputeCanonicalShortcutBaseFingerprint(
                snapshot, sc_snap, restored_preset, post_global_default_rules,
                &cur_meta.base_fingerprint);
          } else {
            ComputeCanonicalShortcutBaseFingerprint(
                snapshot, nullptr, "default", {}, &cur_meta.base_fingerprint);
          }
          // R2-P1-02: Re-parse preserved custom contributions from restored YAML!
          cur_rules = BuildEffectiveRulesAfterRestore(
              snapshot, sc_snap, post_global_default_rules, cur_bytes,
              resolver);
          continue;
        }

        if (m.op == ShortcutMutationOp::kRebaseProjection) {
          batch_excluded_by_rule_id.clear();
          batch_disabled_managed_entry_id.clear();
          // R2-P1-03 + R3-P1-01 + R6-P1-01: Reconstruct rebase from metadata's
          // recorded original preset, latest source files, and preserved
          // hand-written fragments, updating YAML, metadata, AND re-attributed
          // cur_rules (preserving pre-rebase IDs and disabled managed entries).
          std::vector<ShortcutBindingItem> new_base;
          std::string new_fp;
          std::string rb_diag;
          if (!BuildRebaseBaseItems(snapshot, sc_snap, cur_meta,
                                    post_global_default_rules, &new_base,
                                    &new_fp, &rb_diag)) {
            plan.error_code = ConfigTransactionCode::kConflict;
            plan.diagnostic = rb_diag;
            return plan;
          }
          const PatchResult pr = RebaseShortcutProjection(
              cur_bytes, exact_target, new_base, new_fp,
              sc_snap ? sc_snap->preserved_kb_raw_fields
                      : std::map<std::string, std::string>{},
              rime);
          if (pr.status != PatchStatus::kOk &&
              pr.status != PatchStatus::kUnchanged) {
            plan.error_code = (pr.status == PatchStatus::kConflict)
                                  ? ConfigTransactionCode::kConflict
                                  : ConfigTransactionCode::kUnsupportedYaml;
            plan.diagnostic = pr.diagnostic;
            return plan;
          }
          const auto prev_rules = cur_rules;
          cur_bytes = pr.patched_yaml;
          cur_meta = ParseShortcutManagedMetadata(cur_bytes, exact_target);
          cur_rules = BuildEffectiveRulesFromRebasedYaml(
              sc_snap, cur_meta, post_global_default_rules, cur_bytes,
              resolver, &prev_rules);
          continue;
        }

        if (m.op == ShortcutMutationOp::kAddRule ||
            m.op == ShortcutMutationOp::kOverrideRule) {
          const auto pk = ParseShortcutKey(
              m.key_text, ShortcutKeyPurpose::kAccept, resolver);
          if (!pk.ok) {
            plan.error_code = ConfigTransactionCode::kValidationFailed;
            plan.diagnostic = pk.diagnostic;
            return plan;
          }
          const auto pair = GetShortcutCompatibilityPair(pk.key);
          const std::string pair_id =
              (m.include_compat_pair && pair.alternate.has_value())
                  ? ("pair:" + pair.primary.canonical)
                  : "";
          std::vector<ShortcutBindingItem> items;
          auto push_one = [&](const ShortcutKey& k) {
            ShortcutBindingItem bi;
            bi.when = m.condition_text;
            bi.accept = k.canonical;
            bi.action = ShortcutActionKindString(m.action_kind);
            bi.payload = m.payload;
            bi.semantic_fingerprint = ComputeBindingSemanticId(
                bi.when, bi.accept, bi.action, bi.payload);
            items.push_back(std::move(bi));
          };
          push_one(pair.primary);
          if (m.include_compat_pair && pair.alternate.has_value()) {
            push_one(*pair.alternate);
          }
          if (!append_items_now(
                  items,
                  (m.op == ShortcutMutationOp::kOverrideRule) ? "override"
                                                              : "add",
                  pair_id)) {
            return plan;
          }
          continue;
        }

        if (m.op == ShortcutMutationOp::kEditRule) {
          ShortcutRule* target_rule = nullptr;
          for (auto& r : cur_rules) {
            if (r.id == m.rule_id) {
              target_rule = &r;
              break;
            }
          }
          if (!target_rule) {
            plan.error_code = ConfigTransactionCode::kConflict;
            plan.diagnostic = "Rule not found for edit: " + m.rule_id;
            return plan;
          }
          const auto pk = ParseShortcutKey(
              m.key_text, ShortcutKeyPurpose::kAccept, resolver);
          if (!pk.ok) {
            plan.error_code = ConfigTransactionCode::kValidationFailed;
            plan.diagnostic = pk.diagnostic;
            return plan;
          }
          ShortcutBindingItem repl;
          repl.when = m.condition_text;
          repl.accept = pk.key.canonical;
          repl.action = ShortcutActionKindString(m.action_kind);
          repl.payload = m.payload;
          repl.semantic_fingerprint = ComputeBindingSemanticId(
              repl.when, repl.accept, repl.action, repl.payload);

          if (!IsImportedPresetRule(*target_rule, exact_target) &&
              (target_rule->origin == ShortcutOrigin::kHareManaged ||
               target_rule->origin == ShortcutOrigin::kUserCustom)) {
            const ShortcutBindingFamilyInspection fam =
                InspectShortcutBindingFamily(cur_bytes, exact_target.kind);
            bool in_append = false;
            size_t live_idx = 0;
            size_t old_file_occ = 0;
            if (!find_live_custom_index(fam, *target_rule, &in_append,
                                        &live_idx, &old_file_occ)) {
              plan.error_code = ConfigTransactionCode::kConflict;
              plan.diagnostic =
                  "Target custom binding missing or ambiguous in YAML";
              return plan;
            }
            const std::string old_sem =
                target_rule->semantic_fingerprint.empty()
                    ? SemanticKeyForRule(*target_rule)
                    : target_rule->semantic_fingerprint;
            const size_t new_file_occ = ComputeFamilyFileOccAt(
                fam, in_append, live_idx, repl.semantic_fingerprint);
            const std::string list_key = in_append ? "key_binder/bindings/+"
                                                   : "key_binder/bindings";
            if (!is_projection_mode() &&
                target_rule->origin == ShortcutOrigin::kUserCustom) {
              bool has_frag = false;
              for (const auto& f : cur_meta.original_fragments) {
                if (f.key == list_key)
                  has_frag = true;
              }
              if (!has_frag) {
                std::vector<ShortcutOriginalFragment> captured;
                std::string cdiag;
                if (!CaptureOriginalKeyBinderFragments(
                        cur_bytes, exact_target.kind, {list_key}, &captured,
                        &cdiag)) {
                  plan.error_code = ConfigTransactionCode::kUnsupportedYaml;
                  plan.diagnostic = cdiag;
                  return plan;
                }
                for (auto& f : captured)
                  cur_meta.original_fragments.push_back(std::move(f));
              }
              cur_meta.append_target_key = list_key;
              if (old_sem != repl.semantic_fingerprint) {
                for (auto& me : cur_meta.entries) {
                  if (!me.enabled)
                    continue;
                  if (me.semantic_id == old_sem &&
                      me.occurrence > old_file_occ) {
                    --me.occurrence;
                  } else if (me.semantic_id == repl.semantic_fingerprint &&
                             me.occurrence >= new_file_occ) {
                    ++me.occurrence;
                  }
                }
              }
              ShortcutManagedEntry me;
              me.id = AllocateUniqueManagedId(cur_meta, "e",
                                              repl.semantic_fingerprint);
              me.op = "edit";
              me.semantic_id = repl.semantic_fingerprint;
              me.occurrence = new_file_occ;
              me.source = ConfigTargetFilename(exact_target);
              me.accept = repl.accept;
              me.when = repl.when;
              me.action = repl.action;
              me.payload = repl.payload;
              me.enabled = true;
              cur_meta.entries.push_back(std::move(me));
            } else {
              size_t edited_idx = cur_meta.entries.size();
              for (size_t ei = 0; ei < cur_meta.entries.size(); ++ei) {
                auto& me = cur_meta.entries[ei];
                if (me.enabled && me.semantic_id == old_sem &&
                    me.occurrence == old_file_occ) {
                  me.semantic_id = repl.semantic_fingerprint;
                  me.occurrence = new_file_occ;
                  me.when = repl.when;
                  me.accept = repl.accept;
                  me.action = repl.action;
                  me.payload = repl.payload;
                  edited_idx = ei;
                  break;
                }
              }
              if (edited_idx == cur_meta.entries.size() && cur_meta.present) {
                plan.error_code = ConfigTransactionCode::kConflict;
                plan.diagnostic =
                    "Managed metadata entry missing or mismatched for edit";
                return plan;
              }
              if (old_sem != repl.semantic_fingerprint) {
                for (size_t ei = 0; ei < cur_meta.entries.size(); ++ei) {
                  if (ei == edited_idx)
                    continue;
                  auto& me = cur_meta.entries[ei];
                  if (!me.enabled)
                    continue;
                  if (me.semantic_id == old_sem &&
                      me.occurrence > old_file_occ) {
                    --me.occurrence;
                  } else if (me.semantic_id == repl.semantic_fingerprint &&
                             me.occurrence >= new_file_occ) {
                    ++me.occurrence;
                  }
                }
              }
            }
            const PatchResult pr = EditShortcutBindingInPlace(
                cur_bytes, exact_target.kind, in_append, live_idx, repl,
                &cur_meta, rime);
            if (pr.status != PatchStatus::kOk &&
                pr.status != PatchStatus::kUnchanged) {
              plan.error_code = (pr.status == PatchStatus::kConflict)
                                    ? ConfigTransactionCode::kConflict
                                    : ConfigTransactionCode::kUnsupportedYaml;
              plan.diagnostic = pr.diagnostic;
              return plan;
            }
            cur_bytes = pr.patched_yaml;
            cur_meta = ParseShortcutManagedMetadata(cur_bytes, exact_target);
            target_rule->event = pk.key;
            target_rule->condition = ParseShortcutCondition(repl.when);
            target_rule->action.kind = m.action_kind;
            target_rule->action.payload = repl.payload;
            target_rule->action.original_payload = repl.payload;
            target_rule->semantic_fingerprint = repl.semantic_fingerprint;
            target_rule->in_custom_append = in_append;
            target_rule->custom_item_index = live_idx;
            const ShortcutBindingFamilyInspection post_fam =
                InspectShortcutBindingFamily(cur_bytes, exact_target.kind);
            const auto& plist = in_append ? post_fam.append_items
                                          : post_fam.direct_items;
            if (live_idx < plist.size()) {
              target_rule->raw_yaml = plist[live_idx].raw_yaml;
            } else {
              target_rule->raw_yaml.clear();
            }
          } else {
            // R2-P1-03 + R4-P1-02: Inherited rule edit = checked disable +
            // managed override replacement in projection AND update cur_rules!
            const bool detached =
                IsImportedPresetRule(*target_rule, exact_target) ||
                (cur_meta.mode == ShortcutManagedMode::kDetachedProjection);
            const ShortcutManagedMode target_mode =
                detached ? ShortcutManagedMode::kDetachedProjection
                         : ((target.kind == ConfigTargetKind::kDefault)
                                ? ShortcutManagedMode::kGlobalProjection
                                : ((cur_meta.mode ==
                                    ShortcutManagedMode::kDetachedProjection)
                                       ? ShortcutManagedMode::kDetachedProjection
                                       : ShortcutManagedMode::kLocalProjection));
            auto pre_counts =
                count_materialized_occurrences(target_mode, {target_rule->id});
            const ShortcutProjectionExcluded ex =
                resolve_exclusion_for_rule(cur_meta, *target_rule);
            cur_meta.excluded.push_back(ex);
            batch_excluded_by_rule_id[target_rule->id] = ex;
            ShortcutManagedEntry me;
            me.id = AllocateUniqueManagedId(cur_meta, "o",
                                            repl.semantic_fingerprint);
            me.op = "override";
            me.semantic_id = repl.semantic_fingerprint;
            me.occurrence = pre_counts[repl.semantic_fingerprint]++;
            me.source = ConfigTargetFilename(exact_target);
            me.accept = repl.accept;
            me.when = repl.when;
            me.action = repl.action;
            me.payload = repl.payload;
            me.enabled = true;
            cur_meta.entries.push_back(std::move(me));
            if (!ensure_projection_mode(detached, {target_rule->id}, {repl}))
              return plan;
            const ShortcutBindingFamilyInspection post_fam =
                InspectShortcutBindingFamily(cur_bytes, exact_target.kind);
            ShortcutRule nr;
            nr.condition = ParseShortcutCondition(repl.when);
            nr.event = pk.key;
            nr.action.kind = m.action_kind;
            nr.action.payload = repl.payload;
            nr.action.original_payload = repl.payload;
            nr.origin = ShortcutOrigin::kHareManaged;
            nr.original_target = exact_target;
            nr.source_path = ConfigTargetFilename(exact_target);
            nr.semantic_fingerprint = repl.semantic_fingerprint;
            nr.in_custom_append = false;
            if (!post_fam.direct_items.empty()) {
              nr.custom_item_index = post_fam.direct_items.size() - 1u;
              nr.raw_yaml = post_fam.direct_items.back().raw_yaml;
            }
            nr.id = "draft:" + repl.semantic_fingerprint + ":" +
                    std::to_string(cur_rules.size());
            cur_rules.push_back(std::move(nr));
          }
          continue;
        }

        if (m.op == ShortcutMutationOp::kDisableRule ||
            m.op == ShortcutMutationOp::kDeleteRule) {
          std::vector<ShortcutRule*> hits;
          for (auto& r : cur_rules) {
            if (r.disabled_managed)
              continue;
            if (r.id == m.rule_id ||
                (m.disable_all_duplicates && !m.expected_semantic_id.empty() &&
                 r.semantic_fingerprint == m.expected_semantic_id)) {
              hits.push_back(&r);
            }
          }
          if (hits.empty()) {
            plan.error_code = ConfigTransactionCode::kConflict;
            plan.diagnostic = "Rule not found for disable/delete: " + m.rule_id;
            return plan;
          }
          std::set<std::string> proj_disable_ids;
          bool touches_default_from_schema = false;
          if (is_projection_mode()) {
            // R5-P1-01: In projection mode, process hits in reverse order and
            // update metadata.entries directly for kHareManaged rules (never
            // leaving deleted/disabled managed entries enabled to resurrect on
            // Rebase!). Only record `excluded` for genuine source items.
            const ShortcutBindingFamilyInspection fam =
                InspectShortcutBindingFamily(cur_bytes, exact_target.kind);
            const ShortcutManagedMetadata pre_meta = cur_meta;
            for (size_t hi = hits.size(); hi > 0; --hi) {
              ShortcutRule* hr = hits[hi - 1u];
              const std::string hsem = hr->semantic_fingerprint.empty()
                                           ? SemanticKeyForRule(*hr)
                                           : hr->semantic_fingerprint;
              if (!IsImportedPresetRule(*hr, exact_target) &&
                  hr->origin == ShortcutOrigin::kHareManaged) {
                bool in_append = false;
                size_t live_idx = 0;
                size_t target_file_occ = 0;
                if (!find_live_custom_index(fam, *hr, &in_append, &live_idx,
                                            &target_file_occ)) {
                  plan.error_code = ConfigTransactionCode::kConflict;
                  plan.diagnostic =
                      "Managed projection rule missing or ambiguous in YAML";
                  return plan;
                }
                bool matched_entry = false;
                for (auto eit = cur_meta.entries.begin();
                     eit != cur_meta.entries.end();) {
                  if (eit->enabled && eit->semantic_id == hsem &&
                      eit->occurrence == target_file_occ) {
                    matched_entry = true;
                    if (m.op == ShortcutMutationOp::kDeleteRule) {
                      eit = cur_meta.entries.erase(eit);
                    } else {
                      eit->enabled = false;
                      batch_disabled_managed_entry_id[hr->id] = eit->id;
                      ++eit;
                    }
                    break;
                  } else {
                    ++eit;
                  }
                }
                if (!matched_entry) {
                  plan.error_code = ConfigTransactionCode::kConflict;
                  plan.diagnostic =
                      "Managed metadata entry missing or ambiguous for removal";
                  return plan;
                }
                for (auto& me : cur_meta.entries) {
                  if (me.enabled && me.semantic_id == hsem &&
                      me.occurrence > target_file_occ) {
                    --me.occurrence;
                  }
                }
                proj_disable_ids.insert(hr->id);
              } else {
                if (is_in_projection_list(*hr)) {
                  bool in_append = false;
                  size_t live_idx = 0;
                  size_t target_file_occ = 0;
                  if (find_live_custom_index(fam, *hr, &in_append, &live_idx,
                                             &target_file_occ)) {
                    for (auto& me : cur_meta.entries) {
                      if (me.enabled && me.semantic_id == hsem &&
                          me.occurrence > target_file_occ) {
                        --me.occurrence;
                      }
                    }
                  }
                }
                proj_disable_ids.insert(hr->id);
                if (IsImportedPresetRule(*hr, exact_target)) {
                  touches_default_from_schema = true;
                }
                const ShortcutProjectionExcluded ex =
                    resolve_exclusion_for_rule(pre_meta, *hr);
                cur_meta.excluded.push_back(ex);
                batch_excluded_by_rule_id[hr->id] = ex;
              }
            }
            if (!proj_disable_ids.empty()) {
              const bool keep_detached =
                  touches_default_from_schema ||
                  (cur_meta.mode == ShortcutManagedMode::kDetachedProjection);
              if (!ensure_projection_mode(keep_detached, proj_disable_ids,
                                          {})) {
                return plan;
              }
              const ShortcutBindingFamilyInspection post_fam =
                  InspectShortcutBindingFamily(cur_bytes, exact_target.kind);
              sync_rule_custom_indices_from_family(post_fam);
            }
            continue;
          }
          const ShortcutManagedMetadata pre_meta_append = cur_meta;
          for (ShortcutRule* hr : hits) {
            if (!IsImportedPresetRule(*hr, exact_target) &&
                (hr->origin == ShortcutOrigin::kHareManaged ||
                 hr->origin == ShortcutOrigin::kUserCustom)) {
              const ShortcutBindingFamilyInspection fam =
                  InspectShortcutBindingFamily(cur_bytes, exact_target.kind);
              bool in_append = false;
              size_t live_idx = 0;
              size_t target_file_occ = 0;
              if (!find_live_custom_index(fam, *hr, &in_append, &live_idx,
                                          &target_file_occ)) {
                plan.error_code = ConfigTransactionCode::kConflict;
                plan.diagnostic =
                    "Custom rule missing or ambiguous in YAML";
                return plan;
              }
              if (hr->origin == ShortcutOrigin::kUserCustom &&
                  !cur_meta.present) {
                const std::string lk = in_append ? "key_binder/bindings/+"
                                                 : "key_binder/bindings";
                std::vector<ShortcutOriginalFragment> captured;
                std::string cdiag;
                if (!CaptureOriginalKeyBinderFragments(
                        cur_bytes, exact_target.kind, {lk}, &captured,
                        &cdiag)) {
                  plan.error_code = ConfigTransactionCode::kUnsupportedYaml;
                  plan.diagnostic = cdiag;
                  return plan;
                }
                for (auto& f : captured)
                  cur_meta.original_fragments.push_back(std::move(f));
                cur_meta.append_target_key = lk;
              }
              const std::string hsem = hr->semantic_fingerprint.empty()
                                           ? SemanticKeyForRule(*hr)
                                           : hr->semantic_fingerprint;
              bool matched_entry = false;
              for (auto eit = cur_meta.entries.begin();
                   eit != cur_meta.entries.end();) {
                if (eit->enabled && eit->semantic_id == hsem &&
                    eit->occurrence == target_file_occ) {
                  matched_entry = true;
                  if (m.op == ShortcutMutationOp::kDeleteRule) {
                    eit = cur_meta.entries.erase(eit);
                  } else {
                    eit->enabled = false;
                    batch_disabled_managed_entry_id[hr->id] = eit->id;
                    ++eit;
                  }
                  break;
                } else {
                  ++eit;
                }
              }
              if (hr->origin == ShortcutOrigin::kHareManaged &&
                  !matched_entry) {
                plan.error_code = ConfigTransactionCode::kConflict;
                plan.diagnostic =
                    "Managed metadata entry missing or ambiguous for removal";
                return plan;
              }
              for (auto& me : cur_meta.entries) {
                if (me.enabled && me.semantic_id == hsem &&
                    me.occurrence > target_file_occ) {
                  --me.occurrence;
                }
              }
              const PatchResult pr = RemoveShortcutBindingItem(
                  cur_bytes, exact_target.kind, in_append, live_idx, &cur_meta,
                  rime);
              if (pr.status != PatchStatus::kOk &&
                  pr.status != PatchStatus::kUnchanged) {
                plan.error_code = (pr.status == PatchStatus::kConflict)
                                      ? ConfigTransactionCode::kConflict
                                      : ConfigTransactionCode::kUnsupportedYaml;
                plan.diagnostic = pr.diagnostic;
                return plan;
              }
              cur_bytes = pr.patched_yaml;
              cur_meta = ParseShortcutManagedMetadata(cur_bytes, exact_target);
              hr->disabled_managed = true;
              const ShortcutBindingFamilyInspection post_fam =
                  InspectShortcutBindingFamily(cur_bytes, exact_target.kind);
              sync_rule_custom_indices_from_family(post_fam);
            } else {
              proj_disable_ids.insert(hr->id);
              if (IsImportedPresetRule(*hr, exact_target)) {
                touches_default_from_schema = true;
              }
              const ShortcutProjectionExcluded ex =
                  resolve_exclusion_for_rule(pre_meta_append, *hr);
              cur_meta.excluded.push_back(ex);
              batch_excluded_by_rule_id[hr->id] = ex;
            }
          }
          if (!proj_disable_ids.empty()) {
            if (!ensure_projection_mode(touches_default_from_schema,
                                        proj_disable_ids, {})) {
              return plan;
            }
          }
          continue;
        }

        if (m.op == ShortcutMutationOp::kRestoreRule) {
          size_t target_idx = cur_rules.size();
          for (size_t ri = 0; ri < cur_rules.size(); ++ri) {
            if (cur_rules[ri].id == m.rule_id) {
              target_idx = ri;
              break;
            }
          }
          if (target_idx == cur_rules.size()) {
            plan.error_code = ConfigTransactionCode::kConflict;
            plan.diagnostic = "Rule not found for restore: " + m.rule_id;
            return plan;
          }
          ShortcutRule* target_rule = &cur_rules[target_idx];
          const std::string tsem = target_rule->semantic_fingerprint.empty()
                                       ? SemanticKeyForRule(*target_rule)
                                       : target_rule->semantic_fingerprint;
          const bool is_target_managed =
              (!IsImportedPresetRule(*target_rule, exact_target) &&
               target_rule->origin == ShortcutOrigin::kHareManaged);
          if (is_target_managed) {
            // R7-P1-02: Scan ALL entries for an exact full-ID match first;
            // only fall back to semantic matching when unique (refuse ambiguity).
            const auto b_it =
                batch_disabled_managed_entry_id.find(target_rule->id);
            const std::string exact_batch_id =
                (b_it != batch_disabled_managed_entry_id.end()) ? b_it->second
                                                                : std::string();
            std::vector<size_t> exact_matches;
            for (size_t ei = 0; ei < cur_meta.entries.size(); ++ei) {
              const auto& me = cur_meta.entries[ei];
              if (me.enabled)
                continue;
              if (target_rule->id == "disabled:" + me.id ||
                  (!exact_batch_id.empty() && me.id == exact_batch_id)) {
                exact_matches.push_back(ei);
              }
            }
            size_t matched_idx = cur_meta.entries.size();
            if (exact_matches.size() > 1u) {
              plan.error_code = ConfigTransactionCode::kConflict;
              plan.diagnostic =
                  "Multiple disabled managed entries match exact rule ID: " +
                  m.rule_id;
              return plan;
            }
            if (exact_matches.size() == 1u) {
              matched_idx = exact_matches[0];
            } else {
              std::vector<size_t> sem_matches;
              for (size_t ei = 0; ei < cur_meta.entries.size(); ++ei) {
                const auto& me = cur_meta.entries[ei];
                if (!me.enabled && me.semantic_id == tsem) {
                  sem_matches.push_back(ei);
                }
              }
              if (sem_matches.size() == 1u) {
                matched_idx = sem_matches[0];
              } else if (sem_matches.size() > 1u) {
                plan.error_code = ConfigTransactionCode::kConflict;
                plan.diagnostic =
                    "Multiple disabled managed entries share semantic_id; "
                    "exact entry ID required: " +
                    m.rule_id;
                return plan;
              } else {
                plan.error_code = ConfigTransactionCode::kConflict;
                plan.diagnostic =
                    "Disabled managed entry not found for restore: " +
                    m.rule_id;
                return plan;
              }
            }
            auto& me = cur_meta.entries[matched_idx];
            ShortcutBindingItem bi;
            bi.when = me.when;
            bi.accept = me.accept;
            bi.action = me.action;
            bi.payload = me.payload;
            bi.semantic_fingerprint = me.semantic_id;
            batch_disabled_managed_entry_id.erase(target_rule->id);
            if (is_projection_mode()) {
              // R5-P1-02: target_rule is already present in cur_rules, so
              // re-enable it in place and pass an empty extra_append to avoid
              // duplicating the binding in YAML.
              size_t new_occ = 0;
              for (const auto& cr : cur_rules) {
                if (&cr == target_rule)
                  break;
                if (cr.disabled_managed || !is_in_projection_list(cr))
                  continue;
                const std::string csem = cr.semantic_fingerprint.empty()
                                             ? SemanticKeyForRule(cr)
                                             : cr.semantic_fingerprint;
                if (csem == bi.semantic_fingerprint)
                  ++new_occ;
              }
              for (size_t ei = 0; ei < cur_meta.entries.size(); ++ei) {
                if (ei == matched_idx)
                  continue;
                auto& other = cur_meta.entries[ei];
                if (other.enabled &&
                    other.semantic_id == bi.semantic_fingerprint &&
                    other.occurrence >= new_occ) {
                  ++other.occurrence;
                }
              }
              me.occurrence = new_occ;
              me.enabled = true;
              target_rule->disabled_managed = false;
              const bool detached =
                  (cur_meta.mode == ShortcutManagedMode::kDetachedProjection);
              if (!ensure_projection_mode(detached, {}, {}))
                return plan;
              const ShortcutBindingFamilyInspection post_fam =
                  InspectShortcutBindingFamily(cur_bytes, exact_target.kind);
              target_rule->in_custom_append = false;
              sync_rule_custom_indices_from_family(post_fam);
            } else {
              const ShortcutBindingFamilyInspection pre_fam =
                  InspectShortcutBindingFamily(cur_bytes, exact_target.kind);
              auto pre_counts = CountFamilyFileOccurrences(pre_fam);
              me.occurrence = pre_counts[bi.semantic_fingerprint]++;
              me.enabled = true;
              target_rule->disabled_managed = false;
              const PatchResult pr = AppendShortcutBindingsLossless(
                  cur_bytes, exact_target.kind, {bi}, &cur_meta, rime);
              if (pr.status != PatchStatus::kOk &&
                  pr.status != PatchStatus::kUnchanged) {
                plan.error_code = ConfigTransactionCode::kUnsupportedYaml;
                plan.diagnostic = pr.diagnostic;
                return plan;
              }
              cur_bytes = pr.patched_yaml;
              cur_meta = ParseShortcutManagedMetadata(cur_bytes, exact_target);
              const ShortcutBindingFamilyInspection post_fam =
                  InspectShortcutBindingFamily(cur_bytes, exact_target.kind);
              const bool appended_to_append = post_fam.has_append_bindings;
              const auto& plist = appended_to_append ? post_fam.append_items
                                                     : post_fam.direct_items;
              // R8-P1-02: Move the re-enabled rule to the end of cur_rules so
              // cur_rules, expected_bindings, and YAML order stay identical.
              ShortcutRule moved = std::move(cur_rules[target_idx]);
              cur_rules.erase(cur_rules.begin() +
                              static_cast<ptrdiff_t>(target_idx));
              moved.disabled_managed = false;
              moved.in_custom_append = appended_to_append;
              if (!plist.empty()) {
                moved.custom_item_index = plist.size() - 1u;
                moved.raw_yaml = plist.back().raw_yaml;
              }
              cur_rules.push_back(std::move(moved));
              std::map<std::string, size_t> sem_occ;
              for (auto& r : cur_rules) {
                if (r.disabled_managed)
                  continue;
                const std::string s = r.semantic_fingerprint.empty()
                                          ? SemanticKeyForRule(r)
                                          : r.semantic_fingerprint;
                r.occurrence = sem_occ[s]++;
              }
              sync_rule_custom_indices_from_family(post_fam);
            }
            continue;
          }

          // R7-P1-02: Restore excluded source rule strictly by
          // (canonical_source_bucket, semantic_id, per_source_occurrence).
          std::string want_bucket;
          std::string want_sem = tsem;
          size_t want_occ = 0;
          if (const auto ex_it = batch_excluded_by_rule_id.find(target_rule->id);
              ex_it != batch_excluded_by_rule_id.end()) {
            want_bucket = NormalizeExclusionBucketLocal(ex_it->second.source,
                                                        exact_target);
            want_sem = ex_it->second.semantic_id;
            want_occ = ex_it->second.occurrence;
          } else {
            want_bucket =
                CanonicalExclusionSourceForRule(*target_rule, exact_target);
            for (const auto& cr : cur_rules) {
              if (&cr == target_rule)
                break;
              if (!IsImportedPresetRule(cr, exact_target) &&
                  cr.origin == ShortcutOrigin::kHareManaged) {
                continue;
              }
              const std::string csem = cr.semantic_fingerprint.empty()
                                           ? SemanticKeyForRule(cr)
                                           : cr.semantic_fingerprint;
              if (csem == want_sem &&
                  CanonicalExclusionSourceForRule(cr, exact_target) ==
                      want_bucket) {
                ++want_occ;
              }
            }
          }
          std::vector<size_t> exact_excl_matches;
          for (size_t ei = 0; ei < cur_meta.excluded.size(); ++ei) {
            const auto& ex = cur_meta.excluded[ei];
            if (ex.semantic_id == want_sem &&
                NormalizeExclusionBucketLocal(ex.source, exact_target) ==
                    want_bucket &&
                ex.occurrence == want_occ) {
              exact_excl_matches.push_back(ei);
            }
          }
          if (exact_excl_matches.size() != 1u) {
            plan.error_code = ConfigTransactionCode::kConflict;
            plan.diagnostic =
                "Excluded shortcut entry missing or ambiguous for restore: " +
                m.rule_id;
            return plan;
          }
          cur_meta.excluded.erase(
              cur_meta.excluded.begin() +
              static_cast<ptrdiff_t>(exact_excl_matches[0]));
          batch_excluded_by_rule_id.erase(target_rule->id);
          if (cur_meta.excluded.empty() && cur_meta.entries.empty()) {
            const PatchResult pr =
                RestoreShortcutInheritance(cur_bytes, exact_target, rime);
            if (pr.status != PatchStatus::kOk &&
                pr.status != PatchStatus::kUnchanged) {
              plan.error_code = ConfigTransactionCode::kConflict;
              plan.diagnostic = pr.diagnostic;
              return plan;
            }
            cur_bytes = pr.patched_yaml;
            cur_meta = ShortcutManagedMetadata{};
            cur_meta.version = kShortcutManagedMetadataVersion;
            cur_meta.target = ConfigTargetFilename(exact_target);
            cur_meta.mode = ShortcutManagedMode::kAppend;
            if (sc_snap) {
              const ShortcutBindingFamilyInspection restored_fam =
                  InspectShortcutBindingFamily(cur_bytes, exact_target.kind);
              const std::string restored_preset =
                  ResolveRestoredEffectivePreset(*sc_snap, restored_fam);
              ComputeCanonicalShortcutBaseFingerprint(
                  snapshot, sc_snap, restored_preset, post_global_default_rules,
                  &cur_meta.base_fingerprint);
            } else {
              ComputeCanonicalShortcutBaseFingerprint(
                  snapshot, nullptr, "default", {}, &cur_meta.base_fingerprint);
            }
            target_rule->disabled_managed = false;
          } else {
            if (is_in_projection_list(*target_rule)) {
              size_t restored_file_occ = 0;
              for (const auto& cr : cur_rules) {
                if (&cr == target_rule)
                  break;
                if (cr.disabled_managed || !is_in_projection_list(cr))
                  continue;
                const std::string csem = cr.semantic_fingerprint.empty()
                                             ? SemanticKeyForRule(cr)
                                             : cr.semantic_fingerprint;
                if (csem == want_sem)
                  ++restored_file_occ;
              }
              for (auto& me : cur_meta.entries) {
                if (me.enabled && me.semantic_id == want_sem &&
                    me.occurrence >= restored_file_occ) {
                  ++me.occurrence;
                }
              }
            }
            target_rule->disabled_managed = false;
            const bool detached =
                (cur_meta.mode == ShortcutManagedMode::kDetachedProjection);
            if (!ensure_projection_mode(detached, {}, {}))
              return plan;
            const ShortcutBindingFamilyInspection post_fam =
                InspectShortcutBindingFamily(cur_bytes, exact_target.kind);
            sync_rule_custom_indices_from_family(post_fam);
          }
          continue;
        }

        if (m.op == ShortcutMutationOp::kSetPreset) {
          const auto pitems = GetShortcutPresetBindingItems(m.preset_id);
          if (m.bool_value) {
            // P1-07: Only append missing (not already active+unshadowed) members!
            RecomputeRuleShadowing(&cur_rules);
            std::vector<ShortcutBindingItem> missing;
            for (const auto& bi : pitems) {
              const ShortcutCondition wc = ParseShortcutCondition(bi.when);
              const ShortcutActionKind wa = ParseShortcutActionKind(bi.action);
              bool active = false;
              for (const auto& r : cur_rules) {
                if (RuleMatches(r, wc, bi.accept, wa, bi.payload, resolver) &&
                    !r.shadowed) {
                  active = true;
                  break;
                }
              }
              if (!active)
                missing.push_back(bi);
            }
            if (!append_items_now(missing, "add", ""))
              return plan;
          } else {
            std::set<std::string> proj_disable_ids;
            bool touches_default_from_schema = false;
            if (is_projection_mode()) {
              // R5-P1-01: Update managed metadata entries directly in
              // projection mode when disabling preset rules (reverse order).
              std::vector<ShortcutRule*> matched_rules;
              for (const auto& bi : pitems) {
                const ShortcutCondition wc = ParseShortcutCondition(bi.when);
                const ShortcutActionKind wa = ParseShortcutActionKind(bi.action);
                for (auto& r : cur_rules) {
                  if (RuleMatches(r, wc, bi.accept, wa, bi.payload, resolver)) {
                    if (std::find(matched_rules.begin(), matched_rules.end(),
                                  &r) == matched_rules.end()) {
                      matched_rules.push_back(&r);
                    }
                  }
                }
              }
              std::sort(matched_rules.begin(), matched_rules.end(),
                        [&](const ShortcutRule* a, const ShortcutRule* b) {
                          return a > b;
                        });
              const ShortcutBindingFamilyInspection fam =
                  InspectShortcutBindingFamily(cur_bytes, exact_target.kind);
              const ShortcutManagedMetadata pre_meta = cur_meta;
              for (ShortcutRule* hr : matched_rules) {
                const std::string rsem = hr->semantic_fingerprint.empty()
                                             ? SemanticKeyForRule(*hr)
                                             : hr->semantic_fingerprint;
                if (!IsImportedPresetRule(*hr, exact_target) &&
                    hr->origin == ShortcutOrigin::kHareManaged) {
                  bool in_append = false;
                  size_t live_idx = 0;
                  size_t target_file_occ = 0;
                  if (!find_live_custom_index(fam, *hr, &in_append, &live_idx,
                                              &target_file_occ)) {
                    plan.error_code = ConfigTransactionCode::kConflict;
                    plan.diagnostic =
                        "Managed projection rule missing or ambiguous for "
                        "preset disable";
                    return plan;
                  }
                  bool matched_entry = false;
                  for (auto& me : cur_meta.entries) {
                    if (me.enabled && me.semantic_id == rsem &&
                        me.occurrence == target_file_occ) {
                      me.enabled = false;
                      batch_disabled_managed_entry_id[hr->id] = me.id;
                      matched_entry = true;
                      break;
                    }
                  }
                  if (!matched_entry) {
                    plan.error_code = ConfigTransactionCode::kConflict;
                    plan.diagnostic =
                        "Managed metadata entry missing or ambiguous for "
                        "preset disable";
                    return plan;
                  }
                  for (auto& me : cur_meta.entries) {
                    if (me.enabled && me.semantic_id == rsem &&
                        me.occurrence > target_file_occ) {
                      --me.occurrence;
                    }
                  }
                  proj_disable_ids.insert(hr->id);
                } else {
                  if (is_in_projection_list(*hr)) {
                    bool in_append = false;
                    size_t live_idx = 0;
                    size_t target_file_occ = 0;
                    if (find_live_custom_index(fam, *hr, &in_append, &live_idx,
                                               &target_file_occ)) {
                      for (auto& me : cur_meta.entries) {
                        if (me.enabled && me.semantic_id == rsem &&
                            me.occurrence > target_file_occ) {
                          --me.occurrence;
                        }
                      }
                    }
                  }
                  proj_disable_ids.insert(hr->id);
                  if (IsImportedPresetRule(*hr, exact_target)) {
                    touches_default_from_schema = true;
                  }
                  const ShortcutProjectionExcluded ex =
                      resolve_exclusion_for_rule(pre_meta, *hr);
                  cur_meta.excluded.push_back(ex);
                  batch_excluded_by_rule_id[hr->id] = ex;
                }
              }
              if (!proj_disable_ids.empty()) {
                const bool keep_detached =
                    touches_default_from_schema ||
                    (cur_meta.mode == ShortcutManagedMode::kDetachedProjection);
                if (!ensure_projection_mode(keep_detached, proj_disable_ids,
                                            {})) {
                  return plan;
                }
                const ShortcutBindingFamilyInspection post_fam =
                    InspectShortcutBindingFamily(cur_bytes, exact_target.kind);
                sync_rule_custom_indices_from_family(post_fam);
              }
              continue;
            }
            const ShortcutManagedMetadata pre_meta_preset = cur_meta;
            for (const auto& bi : pitems) {
              const ShortcutCondition wc = ParseShortcutCondition(bi.when);
              const ShortcutActionKind wa = ParseShortcutActionKind(bi.action);
              for (auto& r : cur_rules) {
                if (!RuleMatches(r, wc, bi.accept, wa, bi.payload, resolver))
                  continue;
                if (!IsImportedPresetRule(r, exact_target) &&
                    r.origin == ShortcutOrigin::kHareManaged) {
                  const ShortcutBindingFamilyInspection fam =
                      InspectShortcutBindingFamily(cur_bytes, exact_target.kind);
                  bool in_append = false;
                  size_t live_idx = 0;
                  size_t target_file_occ = 0;
                  if (find_live_custom_index(fam, r, &in_append, &live_idx,
                                             &target_file_occ)) {
                    const std::string rsem = r.semantic_fingerprint.empty()
                                                 ? SemanticKeyForRule(r)
                                                 : r.semantic_fingerprint;
                    bool matched_entry = false;
                    for (auto& me : cur_meta.entries) {
                      if (me.enabled && me.semantic_id == rsem &&
                          me.occurrence == target_file_occ) {
                        me.enabled = false;
                        batch_disabled_managed_entry_id[r.id] = me.id;
                        matched_entry = true;
                        break;
                      }
                    }
                    if (!matched_entry) {
                      plan.error_code = ConfigTransactionCode::kConflict;
                      plan.diagnostic =
                          "Managed metadata entry missing or ambiguous for "
                          "preset disable";
                      return plan;
                    }
                    for (auto& me : cur_meta.entries) {
                      if (me.enabled && me.semantic_id == rsem &&
                          me.occurrence > target_file_occ) {
                        --me.occurrence;
                      }
                    }
                    const PatchResult pr = RemoveShortcutBindingItem(
                        cur_bytes, exact_target.kind, in_append, live_idx,
                        &cur_meta, rime);
                    if (pr.status != PatchStatus::kOk &&
                        pr.status != PatchStatus::kUnchanged) {
                      plan.error_code = ConfigTransactionCode::kUnsupportedYaml;
                      plan.diagnostic = pr.diagnostic;
                      return plan;
                    }
                    cur_bytes = pr.patched_yaml;
                    cur_meta =
                        ParseShortcutManagedMetadata(cur_bytes, exact_target);
                    r.disabled_managed = true;
                    const ShortcutBindingFamilyInspection post_fam =
                        InspectShortcutBindingFamily(cur_bytes,
                                                     exact_target.kind);
                    sync_rule_custom_indices_from_family(post_fam);
                  }
                } else {
                  proj_disable_ids.insert(r.id);
                  if (IsImportedPresetRule(r, exact_target)) {
                    touches_default_from_schema = true;
                  }
                  const ShortcutProjectionExcluded ex =
                      resolve_exclusion_for_rule(pre_meta_preset, r);
                  cur_meta.excluded.push_back(ex);
                  batch_excluded_by_rule_id[r.id] = ex;
                }
              }
            }
            if (!proj_disable_ids.empty()) {
              if (!ensure_projection_mode(touches_default_from_schema,
                                          proj_disable_ids, {})) {
                return plan;
              }
            }
          }
          continue;
        }
      }

      // P1-09: Always populate exact ordered runtime expectations for ANY
      // key_binder/bindings mutation (not only projections!).
      if (!binding_mutations.empty()) {
        pd.verify_bindings_exact = true;
        RecomputeRuleShadowing(&cur_rules);
        pd.expected_bindings = RulesToBindingItems(cur_rules);
        if (target.kind == ConfigTargetKind::kDefault) {
          post_global_default_rules = cur_rules;
          global_bindings_changed = true;
        }
      }
    }

    pd.proposed_bytes = std::move(cur_bytes);
    pd.changed = (pd.proposed_bytes != pd.original_bytes);
    if (pd.changed) {
      plan.changed = true;
      plan.documents.push_back(std::move(pd));
    }
  }

  plan.ok = true;
  plan.error_code = ConfigTransactionCode::kOk;
  return plan;
}

ShortcutApplyResult ExecuteShortcutApplyTransaction(
    const ShortcutApplyRequest& request,
    RimeApi* rime,
    RimeLeversApi* levers,
    const SettingsDeploymentHooks& hooks) {
  ShortcutApplyResult out;
  out.phase = "validate";

  if (hooks.check_user_dir_unchanged && !hooks.check_user_dir_unchanged()) {
    out.code = ConfigTransactionCode::kConflict;
    out.diagnostic = "Bound Hare user directory drifted externally";
    return out;
  }

  ShortcutReadRequest read_req;
  read_req.user_dir = request.user_dir;
  read_req.shared_dir = request.shared_dir;
  read_req.preferred_schema_id = request.preferred_schema_id;
  read_req.resolver = request.resolver;

  const ShortcutSnapshot current = ReadShortcutSettings(rime, levers, read_req);
  if (!current.ok) {
    out.code = ConfigTransactionCode::kConflict;
    out.diagnostic = current.diagnostic;
    return out;
  }
  if (request.expected_dependency_fingerprint != 0 &&
      request.expected_dependency_fingerprint !=
          current.combined_dependency_fingerprint) {
    out.code = ConfigTransactionCode::kConflict;
    out.diagnostic = "Shortcut dependencies changed externally since read";
    return out;
  }
  for (const auto& [target, exp_snap] : request.expected_snapshots) {
    const auto dit = current.documents.find(CanonicalizeConfigTarget(target));
    if (dit == current.documents.end() ||
        !FileHashSnapshotsEqual(dit->second.doc.file_snapshot, exp_snap)) {
      out.code = ConfigTransactionCode::kConflict;
      out.diagnostic =
          "Target changed externally since read: " + ConfigTargetFilename(target);
      return out;
    }
  }
  for (const auto& [target, exp_sha] : request.expected_sha256s) {
    const auto dit = current.documents.find(CanonicalizeConfigTarget(target));
    if (dit == current.documents.end() ||
        (!exp_sha.empty() && dit->second.doc.sha256 != exp_sha)) {
      out.code = ConfigTransactionCode::kConflict;
      out.diagnostic = "Target SHA-256 mismatch: " + ConfigTargetFilename(target);
      return out;
    }
  }

  const ShortcutPlan plan =
      PlanShortcutChanges(current, request.drafts, rime, &request.resolver);
  if (!plan.ok) {
    out.code = plan.error_code;
    out.diagnostic = plan.diagnostic;
    return out;
  }
  if (!plan.changed || plan.documents.empty()) {
    out.code = ConfigTransactionCode::kUnchanged;
    out.has_trusted_refresh = true;
    out.refreshed_snapshot = current;
    return out;
  }

  SettingsBatchRequest batch_req;
  batch_req.user_dir = request.user_dir;
  batch_req.shared_dir = request.shared_dir;
  batch_req.expected_dependency_fingerprint =
      current.combined_dependency_fingerprint;
  batch_req.skip_unresolved_batch_check =
      request.skip_unresolved_batch_check_for_test;
  batch_req.faults = request.batch_faults;

  for (const auto& pd : plan.documents) {
    SettingsBatchDocument bd;
    bd.target = pd.target;
    bd.expected_snapshot = pd.expected_snapshot;
    bd.expected_sha256 = pd.expected_sha256;
    bd.proposed_bytes = pd.proposed_bytes;
    batch_req.documents.push_back(std::move(bd));
  }

  // P1-08: Real production pre_publish_verify executed INSIDE the maintenance
  // lock before publishing EACH target. Re-verifies every source/preset/include
  // file SHA-256 and every non-published custom document SHA-256!
  std::set<ConfigTarget> batch_targets;
  for (const auto& pd : plan.documents) {
    batch_targets.insert(CanonicalizeConfigTarget(pd.target));
  }
  batch_req.pre_publish_verify =
      [&current, &batch_targets](
          const std::vector<ConfigTarget>& /*already_published*/,
          std::string* err) -> bool {
    // Bonus Concurrency Hardening: Re-resolve every source file path inside the
    // maintenance lock so a newly appearing higher-priority user file (e.g.
    // <user_dir>/default.yaml) aborts publish cleanly.
    for (const auto& [rel_name, orig_path] : current.resolved_source_files) {
      const std::wstring wname = ConfigurationCoordinator::Utf8ToWide(rel_name);
      const fs::path user_override = current.user_dir / wname;
      if (!current.user_dir.empty() && orig_path != user_override) {
        std::error_code ec;
        const auto st = fs::symlink_status(user_override, ec);
        if (!ec && st.type() != fs::file_type::not_found) {
          if (err) {
            *err = "Higher-priority user source file appeared inside "
                   "maintenance lock: " +
                   rel_name;
          }
          return false;
        }
      }
      fs::path live_path;
      std::string live_sha;
      if (!LocateVerifiedYamlFile(current.user_dir, current.shared_dir,
                                  rel_name, &live_path, nullptr, &live_sha) ||
          live_path != orig_path) {
        if (err) {
          *err = "Source file selection changed inside maintenance lock: " +
                 rel_name;
        }
        return false;
      }
      const auto h_it = current.dependency_file_sha256s.find(orig_path);
      if (h_it == current.dependency_file_sha256s.end() ||
          live_sha != h_it->second) {
        if (err) {
          *err = "Source dependency changed inside maintenance lock: " +
                 rel_name;
        }
        return false;
      }
    }
    for (const auto& [dep_path, exp_sha] : current.dependency_file_sha256s) {
      std::string live_sha;
      const auto live_snap =
          ReadTargetFileSnapshot(dep_path, nullptr, &live_sha,
                                 kShortcutMaxSourceBytes);
      if (live_snap.state != weasel::FileHashState::kPresent ||
          live_sha != exp_sha) {
        if (err) {
          *err = "Source dependency changed inside maintenance lock: " +
                 ConfigurationCoordinator::WideToUtf8(
                     dep_path.filename().wstring());
        }
        return false;
      }
    }
    for (const auto& [ct, sdoc] : current.documents) {
      if (batch_targets.count(CanonicalizeConfigTarget(ct)) > 0)
        continue;
      const fs::path tp = ResolveConfigTargetPath(current.user_dir, sdoc.doc.target);
      std::string live_sha;
      const auto live_snap = ReadTargetFileSnapshot(tp, nullptr, &live_sha);
      if (!FileHashSnapshotsEqual(live_snap, sdoc.doc.file_snapshot) ||
          live_sha != sdoc.doc.sha256) {
        if (err) {
          *err = "Sibling configuration changed inside maintenance lock: " +
                 ConfigTargetFilename(sdoc.doc.target);
        }
        return false;
      }
    }
    return true;
  };

  auto verify_ordered_bindings = [&](RimeApi* r, const ConfigTarget& target,
                                     const std::vector<ShortcutBindingItem>& want,
                                     const ShortcutKeyResolver* res_ptr,
                                     std::string* err) -> bool {
    ScopedRimeConfig cfg{r};
    const bool opened =
        (target.kind == ConfigTargetKind::kDefault)
            ? (r->config_open("default", &cfg.cfg) != False)
            : (r->schema_open(target.schema_id.c_str(), &cfg.cfg) != False);
    if (!opened) {
      if (err)
        *err = "Failed to open config for bindings readback check";
      return false;
    }
    cfg.open = true;
    bool trunc = false;
    const auto actual = ReadDeployedBindings(
        r, &cfg.cfg, ConfigTargetFilename(target), res_ptr, &trunc);
    if (trunc) {
      if (err)
        *err = "Deployed key_binder/bindings exceeded verification limit";
      return false;
    }
    if (actual.size() != want.size()) {
      if (err) {
        *err = "Deployed key_binder/bindings count mismatch (expected " +
               std::to_string(want.size()) + ", got " +
               std::to_string(actual.size()) + ")";
      }
      return false;
    }
    for (size_t i = 0; i < want.size(); ++i) {
      const auto& w = want[i];
      const auto& g = actual[i];
      if (w.is_opaque) {
        const std::string want_canon = EnsureOpaqueCanonical(w);
        if (!g.is_opaque || want_canon.empty() ||
            g.opaque_canonical != want_canon) {
          if (err) {
            *err = "Opaque binding mismatch at index " + std::to_string(i);
          }
          return false;
        }
        continue;
      }
      if (g.is_opaque) {
        if (err)
          *err = "Unexpected opaque binding at index " + std::to_string(i);
        return false;
      }
      const ShortcutCondition wc = ParseShortcutCondition(w.when);
      const ShortcutActionKind wa = ParseShortcutActionKind(w.action);
      const auto wk =
          ParseShortcutKey(w.accept, ShortcutKeyPurpose::kAccept, res_ptr);
      bool key_ok = wk.ok && g.event.keycode != 0
                        ? SameShortcutEvent(g.event, wk.key)
                        : (g.event.original == w.accept ||
                           g.event.canonical == w.accept);
      bool payload_ok = (g.action.original_payload == w.payload ||
                         g.action.payload == w.payload);
      if (!payload_ok && wa == ShortcutActionKind::kSend) {
        const auto wp =
            ParseShortcutKey(w.payload, ShortcutKeyPurpose::kSend, res_ptr);
        const auto gp = ParseShortcutKey(g.action.payload,
                                         ShortcutKeyPurpose::kSend, res_ptr);
        payload_ok = wp.ok && gp.ok && SameShortcutEvent(wp.key, gp.key);
      }
      if (g.condition != wc || !key_ok || g.action.kind != wa || !payload_ok) {
        if (err) {
          *err = "Deployed key_binder/bindings mismatch at index " +
                 std::to_string(i) + " (expected " + w.when + " " + w.accept +
                 " " + w.action + ":" + w.payload + ")";
        }
        return false;
      }
    }
    return true;
  };

  // R2-P1-07: Strict bijective equality check for string maps (proves removals
  // vanished AND no unexpected extra keys appeared).
  auto verify_string_map_exact =
      [&](RimeApi* r, const ConfigTarget& target, const std::string& path,
          const std::map<std::string, std::string>& want, bool key_is_shortcut,
          const ShortcutKeyResolver* res_ptr, std::string* err) -> bool {
    ScopedRimeConfig cfg{r};
    const bool opened =
        (target.kind == ConfigTargetKind::kDefault)
            ? (r->config_open("default", &cfg.cfg) != False)
            : (r->schema_open(target.schema_id.c_str(), &cfg.cfg) != False);
    if (!opened) {
      if (err)
        *err = "Failed to open config for map verify: " + path;
      return false;
    }
    cfg.open = true;
    const auto actual_vec = ReadConfigStringMap(r, &cfg.cfg, path.c_str());
    if (actual_vec.size() != want.size()) {
      if (err) {
        *err = "Deployed map size mismatch at " + path + " (expected " +
               std::to_string(want.size()) + ", got " +
               std::to_string(actual_vec.size()) + ")";
      }
      return false;
    }
    std::vector<bool> matched(actual_vec.size(), false);
    for (const auto& [wk, wv] : want) {
      const ShortcutKeyParseResult wp =
          key_is_shortcut
              ? ParseShortcutKey(wk, ShortcutKeyPurpose::kProcessorMap, res_ptr)
              : ShortcutKeyParseResult{};
      bool found = false;
      for (size_t ai = 0; ai < actual_vec.size(); ++ai) {
        if (matched[ai])
          continue;
        const auto& [ak, av] = actual_vec[ai];
        bool key_match = (ak == wk);
        if (!key_match && key_is_shortcut && wp.ok) {
          const auto ap =
              ParseShortcutKey(ak, ShortcutKeyPurpose::kProcessorMap, res_ptr);
          key_match = ap.ok && SameShortcutEvent(wp.key, ap.key);
        }
        if (key_match && av == wv) {
          matched[ai] = true;
          found = true;
          break;
        }
      }
      if (!found) {
        if (err)
          *err = "Deployed map mismatch at " + path + "[" + wk +
                 "] expected " + wv;
        return false;
      }
    }
    return true;
  };

  auto verify_target_runtime_state =
      [&](RimeApi* r, const ShortcutPlanDocument& expect, bool is_rollback,
          std::string* err) -> bool {
    const std::string tag = is_rollback ? "Rollback " : "Deployed ";
    if (expect.verify_switcher_hotkeys ||
        !expect.expected_switcher_hotkeys.empty()) {
      ScopedRimeConfig def_cfg{r};
      if (!r->config_open("default", &def_cfg.cfg)) {
        if (err)
          *err = tag + "failed to open default config";
        return false;
      }
      def_cfg.open = true;
      const auto actual =
          ReadConfigStringSeq(r, &def_cfg.cfg, "switcher/hotkeys", 64u);
      if (actual != expect.expected_switcher_hotkeys) {
        if (err)
          *err = tag + "switcher/hotkeys mismatch";
        return false;
      }
    }
    if (expect.verify_paging_on_scroll) {
      ScopedRimeConfig w_cfg{r};
      if (!r->config_open("weasel", &w_cfg.cfg)) {
        if (err)
          *err = tag + "failed to open weasel config";
        return false;
      }
      w_cfg.open = true;
      bool val = false;
      const bool present = ReadConfigBoolOptional(
          r, &w_cfg.cfg, "style/paging_on_scroll", &val);
      if (expect.expected_paging_on_scroll.has_value()) {
        if (!present || val != *expect.expected_paging_on_scroll) {
          if (err)
            *err = tag + "style/paging_on_scroll mismatch";
          return false;
        }
      } else if (present) {
        if (err)
          *err = tag + "style/paging_on_scroll expected absent";
        return false;
      }
    }
    if (expect.expected_symbol_expand_key.has_value() &&
        expect.target.kind == ConfigTargetKind::kSchema) {
      std::vector<std::string> procs;
      const auto sit = current.schemas.find(expect.target.schema_id);
      if (sit != current.schemas.end())
        procs = sit->second.processor_order;
      if (!VerifyDeployedSymbolState(r, expect.target.schema_id,
                                     *expect.expected_symbol_expand_key, procs,
                                     expect.expected_symbol_filters, err)) {
        return false;
      }
    }
    if (expect.verify_alt_select_keys) {
      ScopedRimeConfig cfg{r};
      const bool opened =
          (expect.target.kind == ConfigTargetKind::kDefault)
              ? (r->config_open("default", &cfg.cfg) != False)
              : (r->schema_open(expect.target.schema_id.c_str(), &cfg.cfg) !=
                 False);
      if (!opened) {
        if (err)
          *err = tag + "failed to open config for alternative_select_keys";
        return false;
      }
      cfg.open = true;
      const std::string actual =
          ReadConfigStringFull(r, &cfg.cfg, "menu/alternative_select_keys");
      if (actual != expect.expected_alt_select_keys.value_or("")) {
        if (err)
          *err = tag + "menu/alternative_select_keys mismatch";
        return false;
      }
    }
    if (expect.verify_ascii_switch_exact) {
      if (!verify_string_map_exact(r, expect.target,
                                   "ascii_composer/switch_key",
                                   expect.expected_ascii_switch_keys, false,
                                   &request.resolver, err)) {
        return false;
      }
    }
    if (!expect.expected_ascii_flags_opt.empty()) {
      ScopedRimeConfig cfg{r};
      const bool opened =
          (expect.target.kind == ConfigTargetKind::kDefault)
              ? (r->config_open("default", &cfg.cfg) != False)
              : (r->schema_open(expect.target.schema_id.c_str(), &cfg.cfg) !=
                 False);
      if (!opened) {
        if (err)
          *err = tag + "failed to open config for ascii_composer flags";
        return false;
      }
      cfg.open = true;
      for (const auto& [k, want_opt] : expect.expected_ascii_flags_opt) {
        bool got = false;
        const bool present = ReadConfigBoolOptional(
            r, &cfg.cfg, ("ascii_composer/" + k).c_str(), &got);
        if (want_opt.has_value()) {
          if (!present || got != *want_opt) {
            if (err)
              *err = tag + "ascii_composer/" + k + " mismatch";
            return false;
          }
        } else if (present) {
          if (err)
            *err = tag + "ascii_composer/" + k + " expected absent";
          return false;
        }
      }
    }
    for (const auto& path : expect.verify_processor_map_paths) {
      const auto mit = expect.expected_processor_maps.find(path);
      const std::map<std::string, std::string> empty_map;
      const auto& want_map = (mit != expect.expected_processor_maps.end())
                                 ? mit->second
                                 : empty_map;
      if (!verify_string_map_exact(r, expect.target, path, want_map, true,
                                   &request.resolver, err)) {
        return false;
      }
    }
    if (expect.verify_bindings_exact) {
      if (!verify_ordered_bindings(r, expect.target, expect.expected_bindings,
                                   &request.resolver, err)) {
        return false;
      }
    }
    return true;
  };

  batch_req.verify_deployed = [&plan, &verify_target_runtime_state](
                                  RimeApi* r, std::string* err) -> bool {
    for (const auto& pd : plan.documents) {
      if (!verify_target_runtime_state(r, pd, false, err))
        return false;
    }
    return true;
  };

  // R2-P1-07: Build full original expectations covering every touched field on
  // default, weasel, and schema targets, and verify through the EXACT same
  // strict verifier used for forward deployment!
  batch_req.verify_rollback = [&plan, &current, &verify_target_runtime_state](
                                  RimeApi* r, std::string* err) -> bool {
    for (const auto& pd : plan.documents) {
      ShortcutPlanDocument orig_expect;
      orig_expect.target = pd.target;
      if (pd.target.kind == ConfigTargetKind::kWeasel) {
        if (pd.verify_paging_on_scroll) {
          orig_expect.verify_paging_on_scroll = true;
          orig_expect.expected_paging_on_scroll =
              current.global.paging_on_scroll_present
                  ? std::optional<bool>(current.global.paging_on_scroll)
                  : std::nullopt;
        }
      } else if (pd.target.kind == ConfigTargetKind::kDefault) {
        orig_expect.verify_switcher_hotkeys = true;
        orig_expect.expected_switcher_hotkeys = current.global.switcher_hotkeys;
        if (pd.verify_alt_select_keys) {
          orig_expect.verify_alt_select_keys = true;
          orig_expect.expected_alt_select_keys =
              current.global.alternative_select_keys;
        }
        if (pd.verify_ascii_switch_exact) {
          orig_expect.verify_ascii_switch_exact = true;
          orig_expect.expected_ascii_switch_keys =
              current.global.ascii_switch_keys;
        }
        for (const auto& [fk, _] : pd.expected_ascii_flags_opt) {
          const auto dit = current.global.deployed_ascii_flags.find(fk);
          orig_expect.expected_ascii_flags_opt[fk] =
              (dit != current.global.deployed_ascii_flags.end())
                  ? dit->second
                  : std::nullopt;
        }
        for (const auto& path : pd.verify_processor_map_paths) {
          orig_expect.verify_processor_map_paths.insert(path);
          std::map<std::string, std::string> orig_map;
          auto collect_from =
              [&](const std::vector<ShortcutProcessorBinding>& list) {
                for (const auto& b : list) {
                  if (b.config_path == path)
                    orig_map[b.key.canonical] = b.action;
                }
              };
          collect_from(current.global.selector_bindings);
          collect_from(current.global.navigator_bindings);
          collect_from(current.global.ascii_composer_bindings);
          orig_expect.expected_processor_maps[path] = std::move(orig_map);
        }
        if (pd.verify_bindings_exact) {
          orig_expect.verify_bindings_exact = true;
          orig_expect.expected_bindings =
              RulesToBindingItems(current.global.default_effective_rules);
        }
      } else if (pd.target.kind == ConfigTargetKind::kSchema) {
        const auto sit = current.schemas.find(pd.target.schema_id);
        if (sit == current.schemas.end())
          continue;
        const auto& ss = sit->second;
        if (pd.verify_bindings_exact) {
          orig_expect.verify_bindings_exact = true;
          orig_expect.expected_bindings =
              RulesToBindingItems(ss.effective_rules);
        }
        if (pd.expected_symbol_expand_key.has_value()) {
          orig_expect.expected_symbol_expand_key =
              ss.symbol_snapshot.expand_key;
          orig_expect.expected_symbol_filters = ss.deployed_filters;
        }
        if (pd.verify_alt_select_keys) {
          orig_expect.verify_alt_select_keys = true;
          orig_expect.expected_alt_select_keys =
              ss.alternative_select_keys.deployed_value.value_or("");
        }
        if (pd.verify_ascii_switch_exact) {
          orig_expect.verify_ascii_switch_exact = true;
          orig_expect.expected_ascii_switch_keys =
              ss.deployed_ascii_switch_keys;
        }
        for (const auto& [fk, _] : pd.expected_ascii_flags_opt) {
          const auto dit = ss.deployed_ascii_flags.find(fk);
          orig_expect.expected_ascii_flags_opt[fk] =
              (dit != ss.deployed_ascii_flags.end()) ? dit->second
                                                     : std::nullopt;
        }
        for (const auto& path : pd.verify_processor_map_paths) {
          orig_expect.verify_processor_map_paths.insert(path);
          std::map<std::string, std::string> orig_map;
          auto collect_from =
              [&](const std::vector<ShortcutProcessorBinding>& list) {
                for (const auto& b : list) {
                  if (b.config_path == path)
                    orig_map[b.key.canonical] = b.action;
                }
              };
          collect_from(ss.selector_bindings);
          collect_from(ss.editor_bindings);
          collect_from(ss.navigator_bindings);
          collect_from(ss.chord_bindings);
          collect_from(ss.ascii_composer_bindings);
          orig_expect.expected_processor_maps[path] = std::move(orig_map);
        }
      }
      if (!verify_target_runtime_state(r, orig_expect, true, err))
        return false;
    }
    return true;
  };

  const SettingsBatchResult bres =
      ExecuteSettingsBatchTransaction(batch_req, rime, hooks);
  out.code = bres.code;
  out.phase = bres.phase;
  out.diagnostic = bres.diagnostic;
  out.backup_dir = bres.transaction_dir;
  out.batch_id = bres.batch_id;
  out.manifest_sha256 = bres.manifest_sha256;
  out.target_results = bres.target_results;
  out.recovery_records = bres.recovery_records;
  out.all_final_snapshots_match_published =
      bres.all_final_snapshots_match_published;
  out.all_final_snapshots_match_original =
      bres.all_final_snapshots_match_original;
  out.rolled_back = bres.rolled_back;
  out.recovery_required = bres.recovery_required;
  out.reload_pending = bres.reload_pending;
  out.reload_failed = bres.reload_failed;

  // P1-12: Strict snapshot correlation on BOTH post-success and post-rollback
  // refreshes before authorizing any revision re-issue!
  if (out.Succeeded() && out.all_final_snapshots_match_published) {
    out.refreshed_snapshot = ReadShortcutSettings(rime, levers, read_req);
    bool match_ok = out.refreshed_snapshot.ok;
    for (const auto& tr : out.target_results) {
      if (!tr.published)
        continue;
      const auto dit = out.refreshed_snapshot.documents.find(
          CanonicalizeConfigTarget(tr.target));
      if (dit == out.refreshed_snapshot.documents.end() ||
          dit->second.doc.file_snapshot.state != weasel::FileHashState::kPresent ||
          !FileHashSnapshotsEqual(dit->second.doc.file_snapshot,
                                  tr.published_snapshot) ||
          dit->second.doc.sha256 != tr.published_sha256) {
        match_ok = false;
        out.all_final_snapshots_match_published = false;
        break;
      }
    }
    out.has_trusted_refresh = match_ok;
  } else if (out.rolled_back && out.all_final_snapshots_match_original) {
    out.refreshed_snapshot = ReadShortcutSettings(rime, levers, read_req);
    bool match_ok = out.refreshed_snapshot.ok;
    for (const auto& tr : out.target_results) {
      const auto dit = out.refreshed_snapshot.documents.find(
          CanonicalizeConfigTarget(tr.target));
      if (dit == out.refreshed_snapshot.documents.end()) {
        match_ok = false;
        out.all_final_snapshots_match_original = false;
        break;
      }
      if (!tr.existed_before) {
        if (dit->second.doc.file_snapshot.state !=
            weasel::FileHashState::kAbsent) {
          match_ok = false;
          out.all_final_snapshots_match_original = false;
          break;
        }
      } else {
        if (dit->second.doc.file_snapshot.state !=
                weasel::FileHashState::kPresent ||
            !FileHashSnapshotsEqual(dit->second.doc.file_snapshot,
                                    tr.original_snapshot) ||
            dit->second.doc.sha256 != tr.original_sha256) {
          match_ok = false;
          out.all_final_snapshots_match_original = false;
          break;
        }
      }
    }
    out.has_trusted_refresh = match_ok;
  }
  return out;
}

}  // namespace hare
