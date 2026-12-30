// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "PluginSettings.h"

#include "../RimeWithWeasel/SkinYaml.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <sstream>
#include <utility>

namespace hare {

namespace {

constexpr const char* kStage9MetadataRootKey = "hare_stage9";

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

uint64_t Fnv1a64(uint64_t seed, std::string_view s) {
  uint64_t h = seed;
  for (unsigned char c : s) {
    h ^= static_cast<uint64_t>(c);
    h *= 1099511628211ULL;
  }
  return h;
}

std::string ComputeListSha256(const std::vector<std::string>& items) {
  std::string joined;
  for (const auto& s : items) {
    joined += s;
    joined.push_back('\x1f');
  }
  std::string hex;
  ComputeSha256HexString(joined, &hex);
  return hex;
}

std::string ComputeManagedPatchFingerprint(
    LuaPipelineKind pipeline,
    size_t base_index,
    const std::string& prescription,
    const std::string& source_fp,
    const std::string& pipeline_fp) {
  std::string material = "v1|";
  material += LuaPipelineKindName(pipeline);
  material += "|";
  material += std::to_string(base_index);
  material += "|";
  material += prescription;
  material += "|";
  material += source_fp;
  material += "|";
  material += pipeline_fp;
  std::string hex;
  ComputeSha256HexString(material, &hex);
  return hex.size() >= 16u ? hex.substr(0, 16u) : hex;
}

std::string MakeIndexedPatchKey(LuaPipelineKind kind, size_t base_index) {
  return std::string(LuaPipelineConfigPath(kind)) + "/@" +
         std::to_string(base_index);
}

std::string MakeSwitchResetPatchKey(size_t switch_index) {
  return "switches/@" + std::to_string(switch_index) + "/reset";
}

bool ParsePipelineKindName(const std::string& name, LuaPipelineKind* out) {
  if (!out)
    return false;
  if (name == "processor") {
    *out = LuaPipelineKind::kProcessor;
    return true;
  }
  if (name == "filter") {
    *out = LuaPipelineKind::kFilter;
    return true;
  }
  if (name == "translator") {
    *out = LuaPipelineKind::kTranslator;
    return true;
  }
  return false;
}

bool ParseNonNegativeSize(const std::string& s, size_t* out) {
  if (!out || s.empty() || s.size() > 10u)
    return false;
  size_t val = 0;
  for (unsigned char c : s) {
    if (c < '0' || c > '9')
      return false;
    val = val * 10u + static_cast<size_t>(c - '0');
  }
  *out = val;
  return true;
}

bool ReadStringList(RimeApi* rime,
                    RimeConfig* cfg,
                    const std::string& path,
                    size_t limit,
                    std::vector<std::string>* out,
                    bool* out_limit_exceeded) {
  if (out)
    out->clear();
  if (out_limit_exceeded)
    *out_limit_exceeded = false;
  if (!rime || !cfg || !RIME_PROVIDED(rime, config_begin_list) ||
      !RIME_PROVIDED(rime, config_next) || !RIME_PROVIDED(rime, config_end) ||
      !RIME_PROVIDED(rime, config_get_string)) {
    return false;
  }
  RimeConfigIterator it = {};
  if (!rime->config_begin_list(&it, cfg, path.c_str()))
    return false;
  char buf[512] = {};
  while (rime->config_next(&it)) {
    if (out->size() >= limit) {
      if (out_limit_exceeded)
        *out_limit_exceeded = true;
      rime->config_end(&it);
      return false;
    }
    buf[0] = '\0';
    if (rime->config_get_string(cfg, it.path, buf, sizeof(buf))) {
      out->emplace_back(buf);
    }
  }
  rime->config_end(&it);
  return true;
}

struct RawPipelineEntry {
  std::string prescription;
  bool is_conditional = false;
  std::string when_expr;
};

bool ReadPipelineEntries(RimeApi* rime,
                         RimeConfig* cfg,
                         const char* config_path,
                         std::vector<RawPipelineEntry>* out,
                         bool* out_limit_exceeded) {
  out->clear();
  if (out_limit_exceeded)
    *out_limit_exceeded = false;
  if (!rime || !cfg || !RIME_PROVIDED(rime, config_begin_list) ||
      !RIME_PROVIDED(rime, config_next) || !RIME_PROVIDED(rime, config_end) ||
      !RIME_PROVIDED(rime, config_get_string)) {
    return true;
  }
  RimeConfigIterator it = {};
  if (!rime->config_begin_list(&it, cfg, config_path))
    return true;

  char buf[1024] = {};
  while (rime->config_next(&it)) {
    if (out->size() >= kMaxPipelineComponents) {
      if (out_limit_exceeded)
        *out_limit_exceeded = true;
      rime->config_end(&it);
      return false;
    }
    RawPipelineEntry entry;
    buf[0] = '\0';
    if (rime->config_get_string(cfg, it.path, buf, sizeof(buf)) &&
        buf[0] != '\0') {
      entry.prescription = buf;
    } else {
      // Mapping-form conditional component: { name: ..., when: ... }
      const std::string name_path = std::string(it.path) + "/name";
      const std::string when_path = std::string(it.path) + "/when";
      buf[0] = '\0';
      if (rime->config_get_string(cfg, name_path.c_str(), buf, sizeof(buf)) &&
          buf[0] != '\0') {
        entry.prescription = buf;
        entry.is_conditional = true;
        buf[0] = '\0';
        if (rime->config_get_string(cfg, when_path.c_str(), buf, sizeof(buf)) &&
            buf[0] != '\0') {
          entry.when_expr = buf;
        }
      }
    }
    if (!entry.prescription.empty()) {
      out->push_back(std::move(entry));
    }
  }
  rime->config_end(&it);
  return true;
}

std::set<std::string> ReadSaveOptionsSet(RimeApi* rime, RimeConfig* schema_cfg) {
  std::set<std::string> saved;
  auto collect = [&](RimeConfig* cfg) {
    if (!cfg)
      return;
    std::vector<std::string> items;
    bool dummy = false;
    ReadStringList(rime, cfg, "switcher/save_options", 256u, &items, &dummy);
    for (const auto& s : items) {
      if (!s.empty())
        saved.insert(s);
    }
  };
  if (rime && RIME_PROVIDED(rime, config_open)) {
    RimeConfigGuard def_cfg{rime};
    if (rime->config_open("default", &def_cfg.cfg)) {
      def_cfg.open = true;
      collect(&def_cfg.cfg);
    }
  }
  collect(schema_cfg);
  return saved;
}

uint64_t ComputeSwitchIdentityFingerprint(const SchemaSwitchInfo& sw) {
  uint64_t h = 14695981039346656037ULL;
  h = Fnv1a64(h, "N:");
  h = Fnv1a64(h, sw.name);
  h = Fnv1a64(h, "|O:");
  for (const auto& o : sw.options) {
    h = Fnv1a64(h, o);
    h = Fnv1a64(h, "\x1f");
  }
  h = Fnv1a64(h, "|S:");
  for (const auto& st : sw.states) {
    h = Fnv1a64(h, st);
    h = Fnv1a64(h, "\x1f");
  }
  return h == 0 ? 1ULL : h;
}

struct ParsedCustomState {
  bool valid_yaml = true;
  bool metadata_present = false;
  bool metadata_corrupt = false;
  std::string diagnostic;
  std::vector<DisabledLuaMetadataEntry> disabled_entries;
  std::map<std::string, bool> patch_null_keys;
  std::set<size_t> custom_switch_reset_indices;
  bool has_overlapping_processors = false;
  bool has_overlapping_filters = false;
  bool has_overlapping_translators = false;
  bool has_overlapping_switches = false;
};

ParsedCustomState InspectCustomYamlForPlugins(const std::string& custom_utf8) {
  ParsedCustomState st;
  if (custom_utf8.empty())
    return st;

  weasel::SkinYamlLimits limits;
  limits.max_bytes = kCustomYamlMaxBytes;
  limits.max_depth = kCustomYamlMaxDepth;
  limits.max_scalars = kCustomYamlMaxScalars;
  limits.reject_duplicate_keys = true;
  limits.reject_aliases = true;
  limits.reject_tags = true;
  limits.reject_merge_keys = true;
  limits.require_single_document = true;

  weasel::SkinYamlNode root;
  weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
  std::string ydetail;
  const bool parsed =
      weasel::ParseSkinYamlDocument(custom_utf8, limits, &root, &yerr, &ydetail);
  if (!parsed && yerr == weasel::SkinYamlError::kEmptyDocument) {
    return st;
  }
  if (!parsed) {
    st.valid_yaml = false;
    st.diagnostic = ydetail;
    return st;
  }
  if (root.kind == weasel::SkinYamlNode::Kind::kNull)
    return st;
  if (root.kind != weasel::SkinYamlNode::Kind::kMapping) {
    st.valid_yaml = false;
    st.diagnostic = "Custom YAML root must be a mapping";
    return st;
  }

  const auto& sym_desc = GetSymbolFeatureDescriptor();

  // Inspect `patch:` for null overrides, switch resets, and overlapping manual
  // directives (excluding Stage 8's recognized hare.symbols entries).
  const weasel::SkinYamlNode* patch = root.Find("patch");
  if (patch && patch->kind != weasel::SkinYamlNode::Kind::kNull) {
    if (patch->kind != weasel::SkinYamlNode::Kind::kMapping) {
      st.valid_yaml = false;
      st.diagnostic = "patch must be a YAML mapping";
      return st;
    }
    for (const auto& [k, v] : patch->map) {
      // Check Stage 8 recognized entries first so they never trigger overlap.
      if (k == "engine/processors/@before 0" &&
          v.kind == weasel::SkinYamlNode::Kind::kScalar &&
          v.scalar == sym_desc.processor_prescription) {
        continue;
      }
      if ((k == "engine/filters/@before last" || k == "engine/filters/@next") &&
          v.kind == weasel::SkinYamlNode::Kind::kScalar &&
          v.scalar == sym_desc.filter_prescription) {
        continue;
      }
      if (k == "switches/@next" &&
          v.kind == weasel::SkinYamlNode::Kind::kMapping) {
        const auto* nm = v.Find("name");
        if (nm && nm->kind == weasel::SkinYamlNode::Kind::kScalar &&
            nm->scalar == sym_desc.switch_name) {
          continue;
        }
      }

      if (v.kind == weasel::SkinYamlNode::Kind::kNull) {
        st.patch_null_keys[k] = true;
      }

      // Track switches/@N/reset
      if (k.rfind("switches/@", 0) == 0 && k.size() > 16u &&
          k.compare(k.size() - 6u, 6u, "/reset") == 0) {
        const std::string idx_str = k.substr(10u, k.size() - 16u);
        size_t idx = 0;
        if (ParseNonNegativeSize(idx_str, &idx)) {
          st.custom_switch_reset_indices.insert(idx);
        }
      }

      if (k == "engine" && v.kind == weasel::SkinYamlNode::Kind::kMapping) {
        if (v.Find("processors"))
          st.has_overlapping_processors = true;
        if (v.Find("filters"))
          st.has_overlapping_filters = true;
        if (v.Find("translators"))
          st.has_overlapping_translators = true;
      }
      if (k == "engine/processors" ||
          (k.rfind("engine/processors/@", 0) == 0 &&
           v.kind != weasel::SkinYamlNode::Kind::kNull)) {
        st.has_overlapping_processors = true;
      }
      if (k == "engine/filters" ||
          (k.rfind("engine/filters/@", 0) == 0 &&
           v.kind != weasel::SkinYamlNode::Kind::kNull)) {
        st.has_overlapping_filters = true;
      }
      if (k == "engine/translators" ||
          (k.rfind("engine/translators/@", 0) == 0 &&
           v.kind != weasel::SkinYamlNode::Kind::kNull)) {
        st.has_overlapping_translators = true;
      }
      if (k == "switches" ||
          (k.rfind("switches/@", 0) == 0 &&
           (k.size() <= 16u || k.compare(k.size() - 6u, 6u, "/reset") != 0))) {
        st.has_overlapping_switches = true;
      }
    }
  }

  // Inspect reserved `hare_stage9` metadata block (untrusted input!).
  const weasel::SkinYamlNode* meta = root.Find(kStage9MetadataRootKey);
  if (!meta)
    return st;

  st.metadata_present = true;
  if (meta->kind != weasel::SkinYamlNode::Kind::kMapping) {
    st.metadata_corrupt = true;
    st.diagnostic = "hare_stage9 metadata must be a mapping";
    return st;
  }

  const weasel::SkinYamlNode* ver = meta->Find("version");
  if (!ver || ver->kind != weasel::SkinYamlNode::Kind::kScalar ||
      ver->scalar != "1") {
    st.metadata_corrupt = true;
    st.diagnostic = "Unsupported hare_stage9 metadata version";
    return st;
  }

  const weasel::SkinYamlNode* disabled = meta->Find("disabled_lua");
  if (!disabled || disabled->kind == weasel::SkinYamlNode::Kind::kNull) {
    return st;
  }
  if (disabled->kind != weasel::SkinYamlNode::Kind::kSequence) {
    st.metadata_corrupt = true;
    st.diagnostic = "hare_stage9.disabled_lua must be a sequence";
    return st;
  }
  if (disabled->seq.size() > kMaxPipelineComponents) {
    st.metadata_corrupt = true;
    st.diagnostic = "hare_stage9.disabled_lua exceeds limit";
    return st;
  }

  std::set<std::pair<int, size_t>> seen_keys;
  for (const auto& item : disabled->seq) {
    if (item.kind != weasel::SkinYamlNode::Kind::kMapping) {
      st.metadata_corrupt = true;
      st.diagnostic = "Malformed entry in hare_stage9.disabled_lua";
      return st;
    }
    auto req_scalar = [&](const char* field, std::string* out) -> bool {
      const auto* n = item.Find(field);
      if (!n || n->kind != weasel::SkinYamlNode::Kind::kScalar ||
          n->scalar.empty()) {
        return false;
      }
      *out = n->scalar;
      return true;
    };

    std::string s_ver, s_pipe, s_idx, s_presc, s_src_fp, s_pipe_fp, s_patch_fp;
    if (!req_scalar("version", &s_ver) || s_ver != "1" ||
        !req_scalar("pipeline", &s_pipe) || !req_scalar("index", &s_idx) ||
        !req_scalar("prescription", &s_presc) ||
        !req_scalar("sourceFingerprint", &s_src_fp) ||
        !req_scalar("pipelineFingerprint", &s_pipe_fp) ||
        !req_scalar("patchFingerprint", &s_patch_fp)) {
      st.metadata_corrupt = true;
      st.diagnostic = "Incomplete hare_stage9.disabled_lua entry";
      return st;
    }

    DisabledLuaMetadataEntry entry;
    if (!ParsePipelineKindName(s_pipe, &entry.pipeline) ||
        !ParseNonNegativeSize(s_idx, &entry.base_index) ||
        entry.base_index >= kMaxPipelineComponents) {
      st.metadata_corrupt = true;
      st.diagnostic = "Invalid pipeline or index in hare_stage9.disabled_lua";
      return st;
    }
    if (!seen_keys.insert({static_cast<int>(entry.pipeline), entry.base_index})
             .second) {
      st.metadata_corrupt = true;
      st.diagnostic = "Duplicate ownership entry in hare_stage9.disabled_lua";
      return st;
    }
    entry.prescription = s_presc;
    entry.source_fingerprint = s_src_fp;
    entry.pipeline_fingerprint = s_pipe_fp;
    entry.patch_fingerprint = s_patch_fp;

    // Verify patchFingerprint integrity AND presence of matching null override
    // in `patch:`!
    const std::string expected_pfp = ComputeManagedPatchFingerprint(
        entry.pipeline, entry.base_index, entry.prescription,
        entry.source_fingerprint, entry.pipeline_fingerprint);
    if (entry.patch_fingerprint != expected_pfp) {
      st.metadata_corrupt = true;
      st.diagnostic =
          "hare_stage9 metadata fingerprint mismatch (externally modified)";
      return st;
    }
    const std::string patch_key =
        MakeIndexedPatchKey(entry.pipeline, entry.base_index);
    if (st.patch_null_keys.find(patch_key) == st.patch_null_keys.end()) {
      st.metadata_corrupt = true;
      st.diagnostic =
          "Missing matching indexed null override in patch for " + patch_key;
      return st;
    }

    st.disabled_entries.push_back(std::move(entry));
  }

  return st;
}

std::string SerializeStage9MetadataYaml(
    const std::vector<DisabledLuaMetadataEntry>& entries) {
  std::ostringstream ss;
  ss << "version: 1\n";
  ss << "disabled_lua:\n";
  for (const auto& e : entries) {
    ss << "  - version: 1\n";
    ss << "    pipeline: " << FormatYamlDoubleQuoted(LuaPipelineKindName(e.pipeline))
       << "\n";
    ss << "    index: " << e.base_index << "\n";
    ss << "    prescription: " << FormatYamlDoubleQuoted(e.prescription) << "\n";
    ss << "    sourceFingerprint: "
       << FormatYamlDoubleQuoted(e.source_fingerprint) << "\n";
    ss << "    pipelineFingerprint: "
       << FormatYamlDoubleQuoted(e.pipeline_fingerprint) << "\n";
    ss << "    patchFingerprint: " << FormatYamlDoubleQuoted(e.patch_fingerprint)
       << "\n";
  }
  return ss.str();
}

std::string PipelineShortCode(LuaPipelineKind kind) {
  switch (kind) {
    case LuaPipelineKind::kProcessor:
      return "p";
    case LuaPipelineKind::kFilter:
      return "f";
    case LuaPipelineKind::kTranslator:
      return "t";
  }
  return "x";
}

bool VerifyDeployedPluginState(RimeApi* rime,
                               const std::string& schema_id,
                               const PluginPatchPlan& plan,
                               std::string* out_error) {
  if (!rime || !RIME_PROVIDED(rime, schema_open) ||
      !RIME_PROVIDED(rime, config_close)) {
    if (out_error)
      *out_error = "Rime schema_open unavailable";
    return false;
  }
  RimeConfigGuard guard{rime};
  if (!rime->schema_open(schema_id.c_str(), &guard.cfg)) {
    if (out_error)
      *out_error = "Failed to reopen deployed schema for verification";
    return false;
  }
  guard.open = true;

  const auto& sym_desc = GetSymbolFeatureDescriptor();

  auto check_pipeline = [&](LuaPipelineKind kind,
                            const std::vector<std::string>& expected_base,
                            const char* stage8_presc) -> bool {
    std::vector<RawPipelineEntry> actual_raw;
    bool lim = false;
    if (!ReadPipelineEntries(rime, &guard.cfg, LuaPipelineConfigPath(kind),
                             &actual_raw, &lim) ||
        lim) {
      if (out_error)
        *out_error = std::string("Failed to read deployed ") +
                     LuaPipelineConfigPath(kind);
      return false;
    }
    std::vector<std::string> actual_base;
    for (const auto& item : actual_raw) {
      if (stage8_presc && item.prescription == stage8_presc)
        continue;
      actual_base.push_back(item.prescription);
    }
    if (actual_base != expected_base) {
      if (out_error) {
        *out_error = std::string("Deployed ") + LuaPipelineConfigPath(kind) +
                     " did not match expected sequence";
      }
      return false;
    }
    return true;
  };

  if (!check_pipeline(LuaPipelineKind::kProcessor, plan.expected_base_processors,
                      sym_desc.processor_prescription) ||
      !check_pipeline(LuaPipelineKind::kFilter, plan.expected_base_filters,
                      sym_desc.filter_prescription) ||
      !check_pipeline(LuaPipelineKind::kTranslator,
                      plan.expected_base_translators, nullptr)) {
    return false;
  }

  // Verify switch reset defaults.
  if (!plan.expected_switch_resets.empty()) {
    for (const auto& [sw_idx, expected_reset] : plan.expected_switch_resets) {
      const std::string reset_path = MakeSwitchResetPatchKey(sw_idx);
      int actual_reset = 0;
      const Bool has_reset =
          RIME_PROVIDED(rime, config_get_int)
              ? rime->config_get_int(&guard.cfg, reset_path.c_str(),
                                     &actual_reset)
              : False;
      if (expected_reset.has_value()) {
        if (!has_reset || actual_reset != *expected_reset) {
          if (out_error) {
            *out_error = "Deployed switch reset mismatch at " + reset_path;
          }
          return false;
        }
      }
      // Note: when expected_reset is nullopt (inherited), base schema may still
      // provide a default reset, so we only require the custom override was
      // removed (already verified by CustomYamlPatch post-condition).
    }
  }

  return true;
}

}  // namespace

const char* LuaPipelineKindName(LuaPipelineKind kind) {
  switch (kind) {
    case LuaPipelineKind::kProcessor:
      return "processor";
    case LuaPipelineKind::kFilter:
      return "filter";
    case LuaPipelineKind::kTranslator:
      return "translator";
  }
  return "filter";
}

const char* LuaPipelineConfigPath(LuaPipelineKind kind) {
  switch (kind) {
    case LuaPipelineKind::kProcessor:
      return "engine/processors";
    case LuaPipelineKind::kFilter:
      return "engine/filters";
    case LuaPipelineKind::kTranslator:
      return "engine/translators";
  }
  return "engine/filters";
}

const char* LuaPipelinePrefix(LuaPipelineKind kind) {
  switch (kind) {
    case LuaPipelineKind::kProcessor:
      return "lua_processor@";
    case LuaPipelineKind::kFilter:
      return "lua_filter@";
    case LuaPipelineKind::kTranslator:
      return "lua_translator@";
  }
  return "lua_filter@";
}

void ParseLuaPrescriptionDisplay(const std::string& prescription,
                                 LuaPipelineKind kind,
                                 std::string* out_module_name,
                                 std::string* out_subcomponent,
                                 std::string* out_namespace,
                                 bool* out_starred) {
  if (out_module_name)
    out_module_name->clear();
  if (out_subcomponent)
    out_subcomponent->clear();
  if (out_namespace)
    out_namespace->clear();
  if (out_starred)
    *out_starred = false;

  const std::string prefix = LuaPipelinePrefix(kind);
  std::string rest = prescription;
  if (rest.rfind(prefix, 0) == 0) {
    rest = rest.substr(prefix.size());
  }

  // Optional trailing @namespace (e.g. *mod@ns or func@ns).
  const size_t ns_at = rest.find('@');
  if (ns_at != std::string::npos) {
    if (out_namespace)
      *out_namespace = rest.substr(ns_at + 1u);
    rest = rest.substr(0, ns_at);
  }

  if (!rest.empty() && rest[0] == '*') {
    if (out_starred)
      *out_starred = true;
    rest = rest.substr(1u);
    // Optional *subcomponent (e.g. wanxiang.super_sequence*P).
    const size_t sub_star = rest.find('*');
    if (sub_star != std::string::npos) {
      if (out_subcomponent)
        *out_subcomponent = rest.substr(sub_star + 1u);
      rest = rest.substr(0, sub_star);
    }
  }

  if (out_module_name)
    *out_module_name = rest;
}

PluginSnapshot ReadPluginSettings(RimeApi* rime,
                                  const std::filesystem::path& user_dir,
                                  const std::filesystem::path& shared_dir,
                                  const std::string& schema_id) {
  PluginSnapshot snap;
  snap.schema_id = schema_id;

  if (!IsValidSchemaId(schema_id)) {
    snap.code = "validation_failed";
    snap.diagnostic = "Invalid schema ID";
    return snap;
  }
  if (!rime || !RIME_PROVIDED(rime, schema_open) ||
      !RIME_PROVIDED(rime, config_close)) {
    snap.code = "rime_api_unavailable";
    snap.diagnostic = "Rime schema_open API unavailable";
    return snap;
  }
  // H8: Strictly verify schema membership against freshly enumerated enabled
  // schemas BEFORE reading or opening any (potentially stale) build artifacts!
  if (!IsEnumeratedEnabledSchema(rime, schema_id)) {
    snap.code = "schema_not_enabled";
    snap.diagnostic = "Schema is not an enumerated enabled schema member";
    return snap;
  }

  const ConfigTarget target{ConfigTargetKind::kSchema, schema_id};
  snap.target_filename = ConfigTargetFilename(target);
  const std::filesystem::path custom_path =
      ResolveConfigTargetPath(user_dir, target);

  std::string custom_bytes;
  snap.source_snapshot =
      ReadTargetFileSnapshot(custom_path, &custom_bytes, &snap.source_sha256);
  if (snap.source_snapshot.state == weasel::FileHashState::kReadError) {
    snap.code = "conflict";
    snap.diagnostic =
        "Failed to read custom.yaml: " + snap.source_snapshot.error_detail;
    return snap;
  }

  // Compute source schema fingerprint (from verified <schema_id>.schema.yaml).
  std::filesystem::path src_schema;
  if (LocateVerifiedSourceSchemaFile(user_dir, shared_dir, schema_id,
                                     &src_schema)) {
    std::string src_sha;
    const auto src_snap =
        ReadTargetFileSnapshot(src_schema, nullptr, &src_sha, 1024u * 1024u);
    if (src_snap.state == weasel::FileHashState::kPresent) {
      snap.schema_source_fingerprint = src_sha;
    }
  }

  // Read Stage 8 integrated symbol snapshot for the same schema.
  {
    SymbolSettingsLocation sym_loc;
    sym_loc.user_dir = user_dir;
    sym_loc.shared_dir = shared_dir;
    sym_loc.schema_id = schema_id;
    snap.symbol_snapshot = ReadSymbolSettings(rime, sym_loc);
  }

  // Inspect existing custom.yaml for `hare_stage9` metadata & overlaps.
  const ParsedCustomState custom_state = InspectCustomYamlForPlugins(custom_bytes);
  if (!custom_state.valid_yaml) {
    snap.unsupported_yaml = true;
    snap.ownership_diagnostic = custom_state.diagnostic;
  } else if (custom_state.metadata_corrupt) {
    snap.stale_managed_ownership = true;
    snap.ownership_diagnostic = custom_state.diagnostic;
  }

  RimeConfigGuard guard{rime};
  if (!rime->schema_open(schema_id.c_str(), &guard.cfg)) {
    snap.code = "schema_open_failed";
    snap.diagnostic = "Failed to open deployed schema: " + schema_id;
    return snap;
  }
  guard.open = true;

  // Read schema display name.
  if (RIME_PROVIDED(rime, config_get_string)) {
    char name_buf[256] = {};
    if (rime->config_get_string(&guard.cfg, "schema/name", name_buf,
                                sizeof(name_buf)) &&
        name_buf[0] != '\0') {
      snap.schema_name = name_buf;
    } else {
      snap.schema_name = schema_id;
    }
  } else {
    snap.schema_name = schema_id;
  }

  const auto& sym_desc = GetSymbolFeatureDescriptor();

  // Process each of the 3 pipelines.
  auto process_pipeline = [&](LuaPipelineKind kind,
                              const char* stage8_presc,
                              bool* out_has_stage8,
                              std::vector<std::string>* out_base_list,
                              std::string* out_fp,
                              bool has_overlap) -> bool {
    std::vector<RawPipelineEntry> deployed_raw;
    bool limit_hit = false;
    if (!ReadPipelineEntries(rime, &guard.cfg, LuaPipelineConfigPath(kind),
                             &deployed_raw, &limit_hit) ||
        limit_hit) {
      snap.code = "validation_failed";
      snap.diagnostic = std::string("Pipeline component limit exceeded in ") +
                        LuaPipelineConfigPath(kind);
      return false;
    }

    // Separate Stage 8 recognized entry from the generic deployed list.
    struct ActiveEntry {
      RawPipelineEntry raw;
      int deployed_index = -1;
    };
    std::vector<ActiveEntry> active_no_s8;
    for (size_t i = 0; i < deployed_raw.size(); ++i) {
      if (stage8_presc && deployed_raw[i].prescription == stage8_presc) {
        if (out_has_stage8)
          *out_has_stage8 = true;
        continue;
      }
      active_no_s8.push_back(ActiveEntry{deployed_raw[i], static_cast<int>(i)});
    }

    // Gather validated disabled entries for this pipeline sorted by base_index.
    std::vector<DisabledLuaMetadataEntry> pipe_disabled;
    if (!custom_state.metadata_corrupt && custom_state.valid_yaml) {
      for (const auto& de : custom_state.disabled_entries) {
        if (de.pipeline == kind) {
          pipe_disabled.push_back(de);
        }
      }
      std::sort(pipe_disabled.begin(), pipe_disabled.end(),
                [](const DisabledLuaMetadataEntry& a,
                   const DisabledLuaMetadataEntry& b) {
                  return a.base_index < b.base_index;
                });
    }

    // Reconstruct unmanaged base list by re-inserting disabled entries at their
    // original base_index positions.
    struct BaseSlot {
      RawPipelineEntry raw;
      bool enabled = true;
      int deployed_index = -1;
      bool is_disabled_managed = false;
    };
    std::vector<BaseSlot> reconstructed;
    reconstructed.reserve(active_no_s8.size() + pipe_disabled.size());
    for (const auto& a : active_no_s8) {
      reconstructed.push_back(BaseSlot{a.raw, true, a.deployed_index, false});
    }

    bool pipeline_stale = snap.stale_managed_ownership;
    for (const auto& de : pipe_disabled) {
      if (de.base_index > reconstructed.size()) {
        pipeline_stale = true;
        snap.stale_managed_ownership = true;
        if (snap.ownership_diagnostic.empty()) {
          snap.ownership_diagnostic =
              "Schema upgrade invalidated managed index in " +
              std::string(LuaPipelineConfigPath(kind));
        }
        continue;
      }
      RawPipelineEntry r;
      r.prescription = de.prescription;
      reconstructed.insert(
          reconstructed.begin() + static_cast<ptrdiff_t>(de.base_index),
          BaseSlot{r, false, -1, true});
    }

    out_base_list->clear();
    out_base_list->reserve(reconstructed.size());
    for (const auto& slot : reconstructed) {
      out_base_list->push_back(slot.raw.prescription);
    }
    *out_fp = ComputeListSha256(*out_base_list);

    // Verify sourceFingerprint & pipelineFingerprint on every disabled entry
    // to detect schema source upgrades!
    for (const auto& de : pipe_disabled) {
      if ((!snap.schema_source_fingerprint.empty() &&
           de.source_fingerprint != snap.schema_source_fingerprint) ||
          de.pipeline_fingerprint != *out_fp) {
        pipeline_stale = true;
        snap.stale_managed_ownership = true;
        if (snap.ownership_diagnostic.empty()) {
          snap.ownership_diagnostic =
              "Schema source changed since managed Lua disable; reconcile "
              "before editing";
        }
      }
      snap.disabled_entries.push_back(de);
    }

    // Emit LuaComponentInfo for every `lua_*@` entry in reconstructed order.
    const std::string lua_prefix = LuaPipelinePrefix(kind);
    for (size_t base_idx = 0; base_idx < reconstructed.size(); ++base_idx) {
      const auto& slot = reconstructed[base_idx];
      if (slot.raw.prescription.rfind(lua_prefix, 0) != 0)
        continue;

      LuaComponentInfo info;
      info.item_id = "lua:" + PipelineShortCode(kind) + ":" +
                     std::to_string(base_idx);
      info.pipeline = kind;
      info.base_index = base_idx;
      info.effective_index = slot.deployed_index;
      info.prescription = slot.raw.prescription;
      ParseLuaPrescriptionDisplay(info.prescription, kind, &info.module_name,
                                  &info.subcomponent, &info.namespace_name,
                                  &info.is_starred_module);
      info.is_conditional = slot.raw.is_conditional;
      info.condition_when = slot.raw.when_expr;
      info.enabled = slot.enabled;

      if (snap.unsupported_yaml || has_overlap) {
        info.writable = false;
        info.ownership = PluginItemOwnership::kReadOnlyUnsupportedYaml;
        info.readonly_reason = has_overlap ? "overlapping_pipeline_patch"
                                           : "unsupported_yaml";
      } else if (pipeline_stale) {
        info.writable = false;
        info.ownership = PluginItemOwnership::kReadOnlyStaleOwnership;
        info.readonly_reason = "stale_managed_ownership";
      } else if (info.is_conditional) {
        info.writable = false;
        info.ownership = PluginItemOwnership::kReadOnlyConditional;
        info.readonly_reason = "conditional_declaration";
      } else if (slot.is_disabled_managed) {
        info.writable = true;
        info.ownership = PluginItemOwnership::kDisabledManaged;
      } else {
        info.writable = true;
        info.ownership = PluginItemOwnership::kActive;
      }

      snap.lua_components.push_back(std::move(info));
    }
    return true;
  };

  if (!process_pipeline(LuaPipelineKind::kProcessor,
                        sym_desc.processor_prescription,
                        &snap.has_stage8_processor, &snap.base_processors,
                        &snap.processors_fingerprint,
                        custom_state.has_overlapping_processors) ||
      !process_pipeline(LuaPipelineKind::kFilter, sym_desc.filter_prescription,
                        &snap.has_stage8_filter, &snap.base_filters,
                        &snap.filters_fingerprint,
                        custom_state.has_overlapping_filters) ||
      !process_pipeline(LuaPipelineKind::kTranslator, nullptr, nullptr,
                        &snap.base_translators, &snap.translators_fingerprint,
                        custom_state.has_overlapping_translators)) {
    return snap;
  }

  // Identify paired processor/filter components sharing the same module_name.
  for (size_t i = 0; i < snap.lua_components.size(); ++i) {
    auto& a = snap.lua_components[i];
    if (a.module_name.empty())
      continue;
    for (size_t j = 0; j < snap.lua_components.size(); ++j) {
      if (i == j)
        continue;
      const auto& b = snap.lua_components[j];
      if (b.module_name == a.module_name && b.pipeline != a.pipeline) {
        a.has_paired_component = true;
        a.paired_item_ids.push_back(b.item_id);
      }
    }
  }

  // Discover schema switches (excluding recognized Stage 8 hare_symbols).
  const std::set<std::string> save_options =
      ReadSaveOptionsSet(rime, &guard.cfg);
  uint64_t sw_list_fp = 14695981039346656037ULL;

  if (RIME_PROVIDED(rime, config_begin_list) &&
      RIME_PROVIDED(rime, config_next) && RIME_PROVIDED(rime, config_end)) {
    RimeConfigIterator it = {};
    if (rime->config_begin_list(&it, &guard.cfg, "switches")) {
      size_t idx = 0;
      char buf[512] = {};
      while (rime->config_next(&it)) {
        if (idx >= kMaxSchemaSwitches) {
          rime->config_end(&it);
          snap.code = "validation_failed";
          snap.diagnostic = "Schema switches exceed 512 limit";
          return snap;
        }
        SchemaSwitchInfo sw;
        sw.index = idx;
        sw.item_id = "sw:" + std::to_string(idx);

        const std::string base_path(it.path);
        buf[0] = '\0';
        if (RIME_PROVIDED(rime, config_get_string) &&
            rime->config_get_string(&guard.cfg, (base_path + "/name").c_str(),
                                    buf, sizeof(buf)) &&
            buf[0] != '\0') {
          sw.name = buf;
        }

        bool opt_lim = false;
        bool state_lim = false;
        bool abbrev_lim = false;
        ReadStringList(rime, &guard.cfg, base_path + "/options",
                       kMaxSwitchOptionsOrStates, &sw.options, &opt_lim);
        ReadStringList(rime, &guard.cfg, base_path + "/states",
                       kMaxSwitchOptionsOrStates, &sw.states, &state_lim);
        ReadStringList(rime, &guard.cfg, base_path + "/abbrev",
                       kMaxSwitchOptionsOrStates, &sw.abbrev, &abbrev_lim);
        if (opt_lim || state_lim || abbrev_lim) {
          rime->config_end(&it);
          snap.code = "validation_failed";
          snap.diagnostic = "Switch options/states exceed 64 limit";
          return snap;
        }

        int reset_val = 0;
        if (RIME_PROVIDED(rime, config_get_int) &&
            rime->config_get_int(&guard.cfg, (base_path + "/reset").c_str(),
                                 &reset_val)) {
          sw.has_reset = true;
          sw.reset = reset_val;
        }

        sw.has_custom_reset_override =
            custom_state.custom_switch_reset_indices.count(idx) > 0;
        sw.identity_fingerprint = ComputeSwitchIdentityFingerprint(sw);

        sw_list_fp = Fnv1a64(sw_list_fp, sw.name);
        for (const auto& o : sw.options) {
          sw_list_fp = Fnv1a64(sw_list_fp, o);
          sw_list_fp = Fnv1a64(sw_list_fp, ",");
        }
        sw_list_fp = Fnv1a64(sw_list_fp, ";");

        // Recognize Stage 8's hare_symbols switch and suppress it from generic
        // switch list!
        if (sw.name == sym_desc.switch_name && sw.options.empty()) {
          snap.has_stage8_switch = true;
          ++idx;
          continue;
        }

        if (!sw.name.empty() && sw.options.empty()) {
          sw.kind = SwitchKind::kBinary;
          sw.runtime_persisted = save_options.count(sw.name) > 0;
        } else if (sw.options.size() >= 2u && sw.name.empty()) {
          sw.kind = SwitchKind::kRadioOptions;
          for (const auto& opt : sw.options) {
            if (save_options.count(opt) > 0) {
              sw.runtime_persisted = true;
              break;
            }
          }
        } else {
          sw.kind = SwitchKind::kUnsupported;
          sw.writable = false;
          sw.readonly_reason = "unsupported_switch_declaration";
        }

        if (sw.writable && (snap.unsupported_yaml ||
                            custom_state.has_overlapping_switches)) {
          sw.writable = false;
          sw.readonly_reason = custom_state.has_overlapping_switches
                                   ? "overlapping_switches_patch"
                                   : "unsupported_yaml";
        }

        snap.switches.push_back(std::move(sw));
        ++idx;
      }
      rime->config_end(&it);
    }
  }

  snap.switches_fingerprint = sw_list_fp == 0 ? 1ULL : sw_list_fp;

  // Combined dependency fingerprint across source schema, all 3 pipelines, and
  // switch list.
  uint64_t dep_fp = 14695981039346656037ULL;
  dep_fp = Fnv1a64(dep_fp, snap.schema_source_fingerprint);
  dep_fp = Fnv1a64(dep_fp, "|");
  dep_fp = Fnv1a64(dep_fp, snap.processors_fingerprint);
  dep_fp = Fnv1a64(dep_fp, "|");
  dep_fp = Fnv1a64(dep_fp, snap.filters_fingerprint);
  dep_fp = Fnv1a64(dep_fp, "|");
  dep_fp = Fnv1a64(dep_fp, snap.translators_fingerprint);
  dep_fp = Fnv1a64(dep_fp, "|");
  dep_fp = Fnv1a64(dep_fp, std::to_string(snap.switches_fingerprint));
  snap.combined_dependency_fingerprint = dep_fp == 0 ? 1ULL : dep_fp;

  snap.ok = true;
  snap.code = "ok";
  return snap;
}

PluginPatchPlan PlanPluginChanges(const PluginSnapshot& snapshot,
                                  const std::string& original_custom_yaml,
                                  const PluginDraftChanges& changes,
                                  RimeApi* rime) {
  PluginPatchPlan plan;
  if (!snapshot.ok) {
    plan.error_code = ConfigTransactionCode::kConflict;
    plan.diagnostic = "Invalid plugin snapshot";
    return plan;
  }
  if (snapshot.unsupported_yaml) {
    plan.error_code = ConfigTransactionCode::kUnsupportedYaml;
    plan.diagnostic = snapshot.ownership_diagnostic.empty()
                          ? "Existing custom YAML cannot be automatically edited"
                          : snapshot.ownership_diagnostic;
    return plan;
  }

  // Index snapshot items by item_id.
  std::map<std::string, const LuaComponentInfo*> lua_by_id;
  for (const auto& c : snapshot.lua_components) {
    lua_by_id[c.item_id] = &c;
  }
  std::map<std::string, const SchemaSwitchInfo*> sw_by_id;
  for (const auto& s : snapshot.switches) {
    sw_by_id[s.item_id] = &s;
  }

  // Build desired disabled set from current disabled_entries + requested Lua
  // changes.
  std::map<std::pair<LuaPipelineKind, size_t>, DisabledLuaMetadataEntry>
      next_disabled;
  for (const auto& de : snapshot.disabled_entries) {
    next_disabled[{de.pipeline, de.base_index}] = de;
  }

  PatchPlan yaml_plan;
  yaml_plan.target_kind = ConfigTargetKind::kSchema;
  bool touched_lua = false;

  std::set<std::string> seen_lua_ids;
  for (const auto& ch : changes.lua_changes) {
    if (!seen_lua_ids.insert(ch.item_id).second) {
      plan.error_code = ConfigTransactionCode::kValidationFailed;
      plan.diagnostic = "Duplicate Lua change item_id: " + ch.item_id;
      return plan;
    }
    const auto it = lua_by_id.find(ch.item_id);
    if (it == lua_by_id.end()) {
      plan.error_code = ConfigTransactionCode::kValidationFailed;
      plan.diagnostic = "Unknown Lua item_id: " + ch.item_id;
      return plan;
    }
    const LuaComponentInfo& comp = *it->second;
    if (comp.enabled == ch.enabled)
      continue;  // No-op for this item.

    if (!comp.writable) {
      plan.error_code =
          (comp.ownership == PluginItemOwnership::kReadOnlyStaleOwnership)
              ? ConfigTransactionCode::kConflict
              : ConfigTransactionCode::kUnsupportedYaml;
      plan.diagnostic = "Lua component is read-only: " + comp.readonly_reason;
      return plan;
    }

    touched_lua = true;
    const std::string key = MakeIndexedPatchKey(comp.pipeline, comp.base_index);
    const std::string& pipe_fp =
        (comp.pipeline == LuaPipelineKind::kProcessor)
            ? snapshot.processors_fingerprint
            : ((comp.pipeline == LuaPipelineKind::kFilter)
                   ? snapshot.filters_fingerprint
                   : snapshot.translators_fingerprint);

    if (!ch.enabled) {
      yaml_plan.ops.push_back(PatchOp::SetPatchNull(key));
      DisabledLuaMetadataEntry entry;
      entry.version = kStage9ManagedMetadataVersion;
      entry.pipeline = comp.pipeline;
      entry.base_index = comp.base_index;
      entry.prescription = comp.prescription;
      entry.source_fingerprint = snapshot.schema_source_fingerprint;
      entry.pipeline_fingerprint = pipe_fp;
      entry.patch_fingerprint = ComputeManagedPatchFingerprint(
          entry.pipeline, entry.base_index, entry.prescription,
          entry.source_fingerprint, entry.pipeline_fingerprint);
      next_disabled[{comp.pipeline, comp.base_index}] = std::move(entry);
    } else {
      yaml_plan.ops.push_back(PatchOp::RemovePatchKey(key));
      next_disabled.erase({comp.pipeline, comp.base_index});
    }
  }

  // Build expected post-deployment base lists & enforce final-translator guard!
  auto build_expected_base = [&](LuaPipelineKind kind,
                                 const std::vector<std::string>& base) {
    std::vector<std::string> res;
    res.reserve(base.size());
    for (size_t i = 0; i < base.size(); ++i) {
      if (next_disabled.find({kind, i}) == next_disabled.end()) {
        res.push_back(base[i]);
      }
    }
    return res;
  };
  plan.expected_base_processors =
      build_expected_base(LuaPipelineKind::kProcessor, snapshot.base_processors);
  plan.expected_base_filters =
      build_expected_base(LuaPipelineKind::kFilter, snapshot.base_filters);
  plan.expected_base_translators =
      build_expected_base(LuaPipelineKind::kTranslator, snapshot.base_translators);

  if (!snapshot.base_translators.empty() &&
      plan.expected_base_translators.empty()) {
    plan.error_code = ConfigTransactionCode::kValidationFailed;
    plan.diagnostic =
        "Cannot disable the final usable translator in engine/translators";
    return plan;
  }

  if (touched_lua) {
    if (next_disabled.empty()) {
      yaml_plan.ops.push_back(PatchOp::RemoveTopLevelKey(kStage9MetadataRootKey));
    } else {
      std::vector<DisabledLuaMetadataEntry> ordered;
      ordered.reserve(next_disabled.size());
      for (const auto& [k, v] : next_disabled) {
        ordered.push_back(v);
      }
      yaml_plan.ops.push_back(PatchOp::SetTopLevelRawYaml(
          kStage9MetadataRootKey, SerializeStage9MetadataYaml(ordered)));
    }
  }

  // Plan switch reset changes.
  std::set<std::string> seen_sw_ids;
  for (const auto& ch : changes.switch_changes) {
    if (!seen_sw_ids.insert(ch.item_id).second) {
      plan.error_code = ConfigTransactionCode::kValidationFailed;
      plan.diagnostic = "Duplicate switch change item_id: " + ch.item_id;
      return plan;
    }
    const auto it = sw_by_id.find(ch.item_id);
    if (it == sw_by_id.end()) {
      plan.error_code = ConfigTransactionCode::kValidationFailed;
      plan.diagnostic = "Unknown switch item_id: " + ch.item_id;
      return plan;
    }
    const SchemaSwitchInfo& sw = *it->second;
    if (!sw.writable) {
      plan.error_code = ConfigTransactionCode::kUnsupportedYaml;
      plan.diagnostic = "Switch is read-only: " + sw.readonly_reason;
      return plan;
    }

    const std::string key = MakeSwitchResetPatchKey(sw.index);
    if (!ch.reset_value.has_value()) {
      // Restore inherited behavior by removing owned switches/@N/reset.
      if (!sw.has_custom_reset_override)
        continue;
      yaml_plan.ops.push_back(PatchOp::RemovePatchKey(key));
      plan.expected_switch_resets[sw.index] = std::nullopt;
    } else {
      const int v = *ch.reset_value;
      if (sw.kind == SwitchKind::kBinary) {
        if (v != 0 && v != 1) {
          plan.error_code = ConfigTransactionCode::kValidationFailed;
          plan.diagnostic = "Binary switch reset must be 0 or 1";
          return plan;
        }
      } else if (sw.kind == SwitchKind::kRadioOptions) {
        if (v < 0 || static_cast<size_t>(v) >= sw.options.size()) {
          plan.error_code = ConfigTransactionCode::kValidationFailed;
          plan.diagnostic = "Radio switch reset out of options range";
          return plan;
        }
      } else {
        plan.error_code = ConfigTransactionCode::kUnsupportedYaml;
        plan.diagnostic = "Unsupported switch type";
        return plan;
      }

      if (sw.has_reset && sw.reset == v && sw.has_custom_reset_override) {
        continue;  // Exact override already present.
      }
      yaml_plan.ops.push_back(PatchOp::SetPatchInt(key, v));
      plan.expected_switch_resets[sw.index] = v;
    }
  }

  if (yaml_plan.ops.empty()) {
    plan.ok = true;
    plan.changed = false;
    plan.proposed_yaml = original_custom_yaml;
    return plan;
  }

  const PatchResult pr = PatchCustomYaml(original_custom_yaml, yaml_plan, rime);
  if (pr.status == PatchStatus::kUnchanged) {
    plan.ok = true;
    plan.changed = false;
    plan.proposed_yaml = original_custom_yaml;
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

PluginApplyResult ExecutePluginApplyTransaction(
    const PluginApplyRequest& request,
    RimeApi* rime,
    const SettingsDeploymentHooks& hooks) {
  PluginApplyResult out;
  out.phase = "validate";

  if (!IsValidSchemaId(request.schema_id)) {
    out.code = ConfigTransactionCode::kValidationFailed;
    out.diagnostic = "Invalid schema ID";
    return out;
  }
  // H8: Strictly verify fresh schema catalog membership before mutating.
  if (!IsEnumeratedEnabledSchema(rime, request.schema_id)) {
    out.code = ConfigTransactionCode::kValidationFailed;
    out.diagnostic = "Schema is not an enumerated enabled schema member";
    return out;
  }
  if (hooks.check_user_dir_unchanged && !hooks.check_user_dir_unchanged()) {
    out.code = ConfigTransactionCode::kConflict;
    out.diagnostic = "Bound Hare user directory drifted externally";
    return out;
  }

  // Re-read current snapshot and verify caller preconditions.
  const PluginSnapshot current = ReadPluginSettings(
      rime, request.user_dir, request.shared_dir, request.schema_id);
  if (!current.ok) {
    out.code = ConfigTransactionCode::kConflict;
    out.diagnostic = current.diagnostic;
    return out;
  }
  if (!FileHashSnapshotsEqual(request.expected_source_snapshot,
                              current.source_snapshot) ||
      (!request.expected_source_sha256.empty() &&
       request.expected_source_sha256 != current.source_sha256)) {
    out.code = ConfigTransactionCode::kConflict;
    out.diagnostic = "Schema custom.yaml changed externally since read";
    out.refreshed_snapshot = current;
    return out;
  }
  if (request.expected_dependency_fingerprint != 0 &&
      request.expected_dependency_fingerprint !=
          current.combined_dependency_fingerprint) {
    out.code = ConfigTransactionCode::kConflict;
    out.diagnostic = "Schema pipeline or switches changed since snapshot read";
    out.refreshed_snapshot = current;
    return out;
  }

  const ConfigTarget target{ConfigTargetKind::kSchema, request.schema_id};
  const std::filesystem::path custom_path =
      ResolveConfigTargetPath(request.user_dir, target);
  std::string orig_bytes;
  std::string orig_sha;
  const weasel::FileHashSnapshot pre_snap =
      ReadTargetFileSnapshot(custom_path, &orig_bytes, &orig_sha);
  if (!FileHashSnapshotsEqual(pre_snap, current.source_snapshot) ||
      orig_sha != current.source_sha256) {
    out.code = ConfigTransactionCode::kConflict;
    out.diagnostic = "Schema custom.yaml changed before planning";
    return out;
  }

  const PluginPatchPlan patch_plan =
      PlanPluginChanges(current, orig_bytes, request.changes, rime);
  if (!patch_plan.ok) {
    out.code = patch_plan.error_code;
    out.diagnostic = patch_plan.diagnostic;
    out.refreshed_snapshot = current;
    return out;
  }
  if (!patch_plan.changed) {
    out.code = ConfigTransactionCode::kUnchanged;
    out.refreshed_snapshot = current;
    return out;
  }

  // Snapshot original baseline for rollback verification.
  PluginPatchPlan baseline_plan;
  baseline_plan.expected_base_processors = current.base_processors;
  baseline_plan.expected_base_filters = current.base_filters;
  baseline_plan.expected_base_translators = current.base_translators;
  // Remove currently-disabled entries from baseline expected deployed lists.
  auto strip_disabled = [&](LuaPipelineKind kind,
                            const std::vector<std::string>& base) {
    std::set<size_t> dis;
    for (const auto& de : current.disabled_entries) {
      if (de.pipeline == kind)
        dis.insert(de.base_index);
    }
    std::vector<std::string> active;
    for (size_t i = 0; i < base.size(); ++i) {
      if (dis.count(i) == 0)
        active.push_back(base[i]);
    }
    return active;
  };
  baseline_plan.expected_base_processors =
      strip_disabled(LuaPipelineKind::kProcessor, current.base_processors);
  baseline_plan.expected_base_filters =
      strip_disabled(LuaPipelineKind::kFilter, current.base_filters);
  baseline_plan.expected_base_translators =
      strip_disabled(LuaPipelineKind::kTranslator, current.base_translators);

  SettingsTransactionRequest tx_req;
  tx_req.user_dir = request.user_dir;
  tx_req.shared_dir = request.shared_dir;
  tx_req.target = target;
  tx_req.expected_snapshot = pre_snap;
  tx_req.expected_sha256 = orig_sha;
  tx_req.proposed_bytes = patch_plan.proposed_yaml;
  // H9: Re-verify directory identity, schema membership, and dependency
  // fingerprints INSIDE the maintenance lock before mutating disk!
  tx_req.pre_publish_verify = [&request, &current, rime](
                                  std::string* out_err) -> bool {
    if (!IsSafeDirectoryNoReparse(request.user_dir)) {
      if (out_err)
        *out_err = "User directory failed no-reparse check in lock";
      return false;
    }
    if (!IsEnumeratedEnabledSchema(rime, request.schema_id)) {
      if (out_err)
        *out_err = "Schema is no longer an enumerated enabled member";
      return false;
    }
    std::filesystem::path src_check;
    if (!LocateVerifiedSourceSchemaFile(request.user_dir, request.shared_dir,
                                        request.schema_id, &src_check)) {
      if (out_err)
        *out_err = "Schema source file missing or unsafe in lock";
      return false;
    }
    const PluginSnapshot locked_snap = ReadPluginSettings(
        rime, request.user_dir, request.shared_dir, request.schema_id);
    if (!locked_snap.ok ||
        !FileHashSnapshotsEqual(locked_snap.source_snapshot,
                                current.source_snapshot) ||
        locked_snap.source_sha256 != current.source_sha256 ||
        locked_snap.combined_dependency_fingerprint !=
            current.combined_dependency_fingerprint) {
      if (out_err)
        *out_err = "Schema source or dependency fingerprint changed in lock";
      return false;
    }
    return true;
  };
  tx_req.verify_deployed = [&request, &patch_plan](RimeApi* r,
                                                   std::string* err) {
    return VerifyDeployedPluginState(r, request.schema_id, patch_plan, err);
  };
  tx_req.verify_rollback = [&request, &baseline_plan](RimeApi* r,
                                                      std::string* err) {
    return VerifyDeployedPluginState(r, request.schema_id, baseline_plan, err);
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
    out.refreshed_snapshot = ReadPluginSettings(
        rime, request.user_dir, request.shared_dir, request.schema_id);
    if (tx_res.Succeeded() && out.refreshed_snapshot.ok &&
        (!FileHashSnapshotsEqual(out.refreshed_snapshot.source_snapshot,
                                 tx_res.final_snapshot) ||
         out.refreshed_snapshot.source_sha256 != tx_res.final_sha256)) {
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

}  // namespace hare
