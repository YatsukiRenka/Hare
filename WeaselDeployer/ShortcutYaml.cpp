// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "ShortcutYaml.h"

#include "ConfigurationPanel.h"
#include "SettingsDeployment.h"
#include "ShortcutKeys.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>
#include <utility>

namespace hare {

namespace {

static const char* const kActionKeys[] = {
    "send", "send_sequence", "toggle", "set_option", "unset_option", "select",
};

weasel::SkinYamlLimits MakeStrictCustomLimits() {
  weasel::SkinYamlLimits limits;
  limits.max_bytes = kCustomYamlMaxBytes;
  limits.max_depth = kCustomYamlMaxDepth;
  limits.max_scalars = kCustomYamlMaxScalars;
  limits.reject_duplicate_keys = true;
  limits.reject_aliases = true;
  limits.reject_tags = true;
  limits.reject_merge_keys = true;
  limits.require_single_document = true;
  return limits;
}

bool IsOnlyWhitespaceOrComments(std::string_view text) {
  const size_t bom = DetectYamlUtf8Bom(text);
  for (size_t i = bom; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '#') {
      while (i < text.size() && text[i] != '\n')
        ++i;
      continue;
    }
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
      return false;
  }
  return true;
}

std::string SafeYamlScalar(std::string_view s) {
  if (s.empty())
    return "\"\"";
  bool need_quote = false;
  if (s == "true" || s == "false" || s == "null" || s == "Null" ||
      s == "NULL" || s == "~" || s == "yes" || s == "no" || s == "on" ||
      s == "off") {
    need_quote = true;
  }
  for (unsigned char c : s) {
    const bool simple = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' ||
                        c == '+' || c == '.';
    if (!simple) {
      need_quote = true;
      break;
    }
  }
  if (!need_quote &&
      (s.front() == '+' || s.front() == '-' || s.front() == '.')) {
    // Plain punctuation like "minus" is fine; leading '-' / '+' can look like
    // YAML numeric/indicator tokens.
    need_quote = true;
  }
  return need_quote ? FormatYamlDoubleQuoted(s) : std::string(s);
}

bool IsKeyBinderFamilyKey(std::string_view key) {
  return key == "key_binder" || key.rfind("key_binder/", 0) == 0;
}

bool IsBindingListPatchKey(std::string_view key) {
  return key == "key_binder/bindings" || key == "key_binder/bindings/+";
}

bool IsIndexedBindingPatchKey(std::string_view key) {
  return key.rfind("key_binder/bindings/@", 0) == 0;
}

std::string TrimLineIndent(std::string_view line, size_t max_spaces) {
  size_t i = 0;
  while (i < line.size() && i < max_spaces && line[i] == ' ')
    ++i;
  return std::string(line.substr(i));
}

size_t FindLineStartLocal(std::string_view text, size_t pos) {
  const size_t bom = DetectYamlUtf8Bom(text);
  size_t p = (std::min)(pos, text.size());
  while (p > bom && text[p - 1] != '\n')
    --p;
  return p;
}

size_t AdvanceLineEndLocal(std::string_view text, size_t pos, bool* had_nl) {
  if (had_nl)
    *had_nl = false;
  size_t p = (std::min)(pos, text.size());
  while (p < text.size() && text[p] != '\n')
    ++p;
  if (p < text.size() && text[p] == '\n') {
    if (had_nl)
      *had_nl = true;
    ++p;
  }
  return p;
}

bool ExtractBlockSeqItemRanges(
    std::string_view text,
    const std::vector<weasel::SkinYamlEvent>& events,
    const weasel::SkinYamlNode& seq_node,
    size_t seq_key_line_end,
    std::vector<std::pair<size_t, size_t>>* out_ranges,
    size_t* out_indent,
    std::string* out_diag) {
  out_ranges->clear();
  if (out_indent)
    *out_indent = 2u;
  if (seq_node.kind != weasel::SkinYamlNode::Kind::kSequence ||
      seq_node.is_flow) {
    if (out_diag)
      *out_diag = "Expected block sequence";
    return false;
  }
  size_t common_indent = std::string::npos;
  size_t prev_end = seq_key_line_end;
  for (size_t i = 0; i < seq_node.seq.size(); ++i) {
    const auto& item = seq_node.seq[i];
    const size_t item_start = item.span.start_byte;
    if (item_start < prev_end || item_start >= text.size()) {
      if (out_diag)
        *out_diag = "Unsupported block sequence item layout";
      return false;
    }
    size_t dash_pos = std::string::npos;
    size_t dash_line_start = std::string::npos;
    size_t scan = item_start;
    while (scan > prev_end) {
      --scan;
      if (text[scan] == '-') {
        if (scan + 1u >= text.size())
          continue;
        const char next = text[scan + 1u];
        if (next != ' ' && next != '\t' && next != '\r' && next != '\n')
          continue;
        const size_t ls = FindLineStartLocal(text, scan);
        if (ls < prev_end)
          break;
        bool indent_only = true;
        for (size_t p = ls; p < scan; ++p) {
          if (text[p] != ' ') {
            indent_only = false;
            break;
          }
        }
        if (indent_only) {
          dash_pos = scan;
          dash_line_start = ls;
          break;
        }
      }
    }
    if (dash_pos == std::string::npos || dash_line_start == std::string::npos) {
      if (out_diag)
        *out_diag = "Cannot locate sequence '-' marker";
      return false;
    }
    const size_t indent_len = dash_pos - dash_line_start;
    if (common_indent == std::string::npos) {
      common_indent = indent_len;
    } else if (indent_len != common_indent) {
      if (out_diag)
        *out_diag = "Inconsistent sequence item indentation";
      return false;
    }
    size_t last_byte = (item.kind == weasel::SkinYamlNode::Kind::kScalar)
                           ? item.span.end_byte
                           : FindYamlNodeLastContentEndByte(events, item);
    if (last_byte < item.span.start_byte)
      last_byte = item.span.start_byte;
    if (last_byte > text.size()) {
      if (out_diag)
        *out_diag = "Sequence item end byte out of bounds";
      return false;
    }
    size_t line_end = last_byte;
    while (line_end < text.size() && text[line_end] != '\n' &&
           text[line_end] != '\r') {
      ++line_end;
    }
    bool had_nl = false;
    const size_t next_line_start = AdvanceLineEndLocal(text, line_end, &had_nl);
    out_ranges->emplace_back(dash_line_start, next_line_start);
    prev_end = next_line_start;
  }
  if (out_indent && common_indent != std::string::npos)
    *out_indent = common_indent;
  return true;
}

bool ExtractFlowSeqItemRanges(
    std::string_view text,
    const weasel::SkinYamlNode& seq_node,
    std::vector<std::pair<size_t, size_t>>* out_ranges) {
  out_ranges->clear();
  if (!seq_node.is_flow)
    return false;
  for (const auto& item : seq_node.seq) {
    if (item.span.start_byte >= item.span.end_byte ||
        item.span.end_byte > text.size()) {
      return false;
    }
    out_ranges->emplace_back(item.span.start_byte, item.span.end_byte);
  }
  return true;
}

std::string DedentBlockItemRaw(std::string_view raw, size_t common_indent) {
  std::string out;
  size_t pos = 0;
  bool first = true;
  while (pos < raw.size()) {
    const size_t nl = raw.find('\n', pos);
    const size_t end = (nl == std::string_view::npos) ? raw.size() : nl;
    size_t trim_end = end;
    if (trim_end > pos && raw[trim_end - 1] == '\r')
      --trim_end;
    const std::string_view line = raw.substr(pos, trim_end - pos);
    if (!first)
      out.push_back('\n');
    first = false;
    out += TrimLineIndent(line, common_indent);
    if (nl == std::string_view::npos)
      break;
    pos = nl + 1u;
  }
  return out;
}

bool GetIntField(const weasel::SkinYamlNode& map_node,
                 const char* key,
                 int* out) {
  const auto* n = map_node.Find(key);
  if (!n || n->kind != weasel::SkinYamlNode::Kind::kScalar || n->scalar.empty())
    return false;
  size_t i = 0;
  int64_t val = 0;
  bool neg = false;
  if (n->scalar[0] == '-') {
    neg = true;
    i = 1u;
  }
  if (i >= n->scalar.size())
    return false;
  for (; i < n->scalar.size(); ++i) {
    if (n->scalar[i] < '0' || n->scalar[i] > '9')
      return false;
    val = val * 10 + (n->scalar[i] - '0');
    if (val > 2147483647LL)
      return false;
  }
  *out = static_cast<int>(neg ? -val : val);
  return true;
}

bool GetSizeField(const weasel::SkinYamlNode& map_node,
                  const char* key,
                  size_t* out) {
  int iv = 0;
  if (!GetIntField(map_node, key, &iv) || iv < 0)
    return false;
  *out = static_cast<size_t>(iv);
  return true;
}

std::string GetStringField(const weasel::SkinYamlNode& map_node,
                           const char* key) {
  const auto* n = map_node.Find(key);
  if (!n || n->kind != weasel::SkinYamlNode::Kind::kScalar)
    return {};
  return n->scalar;
}

bool GetBoolField(const weasel::SkinYamlNode& map_node,
                  const char* key,
                  bool default_val) {
  const auto* n = map_node.Find(key);
  if (!n || n->kind != weasel::SkinYamlNode::Kind::kScalar)
    return default_val;
  if (n->scalar == "true" || n->scalar == "1")
    return true;
  if (n->scalar == "false" || n->scalar == "0")
    return false;
  return default_val;
}

bool IsAllowedPatchKeyForFragment(std::string_view key) {
  if (key == "key_binder/bindings" || key == "key_binder/bindings/+" ||
      key == "key_binder/import_preset" ||
      key == "ascii_composer/switch_key" ||
      key == "ascii_composer/bindings" ||
      key == "ascii_composer/good_old_caps_lock" ||
      key == "ascii_composer/inline_uppercase" ||
      key == "ascii_composer/inline_keypad" ||
      key == "menu/alternative_select_keys" ||
      key == "switcher/hotkeys" ||
      key == "style/paging_on_scroll" ||
      key == "editor/bindings" ||
      key == "navigator/bindings" ||
      key == "navigator/vertical/bindings" ||
      key == "chord_composer/bindings" ||
      key == "selector/bindings" ||
      key == "selector/linear/bindings" ||
      key == "selector/vertical/bindings" ||
      key == "selector/vertical/linear/bindings") {
    return true;
  }
  if (key.rfind("ascii_composer/switch_key/", 0) == 0 ||
      key.rfind("key_binder/", 0) == 0 ||
      key.rfind("editor/bindings/", 0) == 0 ||
      key.rfind("navigator/", 0) == 0 ||
      key.rfind("selector/", 0) == 0 ||
      key.rfind("chord_composer/bindings/", 0) == 0) {
    return true;
  }
  return false;
}

bool ExtractKeySlice(std::string_view text,
                     const std::vector<weasel::SkinYamlEvent>& events,
                     const weasel::SkinYamlNode& patch_node,
                     std::string_view key,
                     std::string* out_slice,
                     bool include_trailing_inline_comment = false) {
  out_slice->clear();
  std::vector<YamlMappingEntrySpan> entries;
  if (!ExtractYamlMappingEntrySpans(events, patch_node, &entries))
    return false;
  for (const auto& e : entries) {
    if (e.key == key && e.value_node) {
      const size_t s = e.value_node->span.start_byte;
      size_t end_b = FindYamlNodeLastContentEndByte(events, *e.value_node);
      if (include_trailing_inline_comment && end_b <= text.size()) {
        while (end_b < text.size() && text[end_b] != '\n' &&
               text[end_b] != '\r') {
          ++end_b;
        }
      }
      if (s <= end_b && end_b <= text.size()) {
        *out_slice = std::string(text.substr(s, end_b - s));
        return true;
      }
      return true;
    }
  }
  return false;
}

bool TargetFilenamesEqual(std::string_view a,
                          std::string_view b,
                          ConfigTargetKind kind) {
  if (kind != ConfigTargetKind::kSchema)
    return a == b;
  if (a.size() != b.size())
    return false;
  for (size_t i = 0; i < a.size(); ++i) {
    const unsigned char ca = static_cast<unsigned char>(a[i]);
    const unsigned char cb = static_cast<unsigned char>(b[i]);
    const int la = (ca >= 'A' && ca <= 'Z') ? (ca - 'A' + 'a') : ca;
    const int lb = (cb >= 'A' && cb <= 'Z') ? (cb - 'A' + 'a') : cb;
    if (la != lb)
      return false;
  }
  return true;
}

// R6-P1-02: Canonical exclusion source bucket ("default" | "schema" | "custom")
// shared across Rebase base tagging and metadata exclusion matching.
std::string NormalizeExclusionSourceBucket(std::string_view src,
                                           const ConfigTarget& target) {
  if (src == "default" || src == "schema" || src == "custom") {
    return std::string(src);
  }
  if (src.empty())
    return {};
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
  if (TargetFilenamesEqual(src, ConfigTargetFilename(target), target.kind)) {
    return "custom";
  }
  if (lower.size() > 5u && lower.substr(lower.size() - 5u) == ".yaml") {
    return (target.kind == ConfigTargetKind::kSchema) ? "schema" : "default";
  }
  return {};
}

std::string DedentContinuationLines(std::string_view text,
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
    out += first ? std::string(line) : TrimLineIndent(line, base_indent);
    first = false;
    if (nl == std::string_view::npos)
      break;
    pos = nl + 1u;
  }
  return out;
}

void AppendManagedKeyValuesForFingerprint(std::string_view yaml_utf8,
                                          const ShortcutManagedMetadata& meta,
                                          std::string* out_material) {
  out_material->clear();
  *out_material += "v=" + std::to_string(meta.version) + "\n";
  *out_material += std::string("mode=") + ShortcutManagedModeString(meta.mode) + "\n";
  *out_material += "target=" + meta.target + "\n";
  *out_material += "base=" + meta.base_fingerprint + "\n";
  if (!meta.append_target_key.empty()) {
    *out_material += "append_target=" + meta.append_target_key + "\n";
  }
  for (const auto& e : meta.entries) {
    *out_material += "entry:" + e.id + "|" + e.op + "|" + e.semantic_id + "|" +
                     std::to_string(e.occurrence) + "|" + e.source + "|" +
                     e.accept + "|" + e.when + "|" + e.action + "|" +
                     e.payload + "|" + e.pair_id + "|" +
                     (e.enabled ? "1" : "0") + "\n";
  }
  for (const auto& ex : meta.excluded) {
    *out_material += "excl:" + ex.semantic_id + "|" +
                     std::to_string(ex.occurrence) + "|" + ex.source + "\n";
  }

  std::string input(yaml_utf8);
  std::vector<weasel::SkinYamlEvent> events;
  weasel::SkinYamlNode root;
  weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
  if (!weasel::InspectYamlEvents(input, MakeStrictCustomLimits(), &events,
                                 &yerr, nullptr) ||
      !weasel::ParseSkinYamlDocument(input, MakeStrictCustomLimits(), &root,
                                     &yerr, nullptr) ||
      root.kind != weasel::SkinYamlNode::Kind::kMapping) {
    return;
  }
  const auto* patch = root.Find("patch");
  if (!patch || patch->kind != weasel::SkinYamlNode::Kind::kMapping)
    return;

  std::set<std::string> owned_keys;
  if (meta.mode == ShortcutManagedMode::kGlobalProjection ||
      meta.mode == ShortcutManagedMode::kLocalProjection) {
    owned_keys.insert("key_binder/bindings");
  } else if (meta.mode == ShortcutManagedMode::kDetachedProjection) {
    owned_keys.insert("key_binder/bindings");
    owned_keys.insert("key_binder/import_preset");
  } else if (meta.mode == ShortcutManagedMode::kAppend) {
    if (!meta.append_target_key.empty() &&
        patch->Find(meta.append_target_key)) {
      owned_keys.insert(meta.append_target_key);
    } else if (patch->Find("key_binder/bindings/+")) {
      owned_keys.insert("key_binder/bindings/+");
    } else if (patch->Find("key_binder/bindings")) {
      owned_keys.insert("key_binder/bindings");
    }
  }
  for (const auto& f : meta.original_fragments) {
    if (IsAllowedPatchKeyForFragment(f.key)) {
      owned_keys.insert(f.key);
    }
  }
  for (const auto& key : owned_keys) {
    std::string slice;
    if (ExtractKeySlice(input, events, *patch, key, &slice)) {
      *out_material += "owned[" + key + "]=" + slice + "\n";
    } else {
      *out_material += "owned[" + key + "]=<absent>\n";
    }
  }
}

bool FormatBlockBindingItem(const ShortcutBindingItem& item,
                            std::string* out_item,
                            std::string* out_diag) {
  if (!out_item)
    return false;
  out_item->clear();
  if (item.is_opaque) {
    if (item.raw_yaml.empty()) {
      if (out_diag) {
        *out_diag =
            "Cannot serialize opaque binding item without verbatim raw YAML";
      }
      return false;
    }
    std::string raw = item.raw_yaml;
    while (!raw.empty() && (raw.back() == '\r' || raw.back() == '\n'))
      raw.pop_back();
    if (raw.find('\n') == std::string::npos) {
      if (raw.rfind("- ", 0) == 0) {
        *out_item = std::move(raw);
      } else {
        *out_item = "- " + raw;
      }
      return true;
    }
    // Multi-line block mapping: prefix line 0 with "- " and indent continuations.
    size_t pos = 0;
    bool first = true;
    while (pos < raw.size()) {
      const size_t nl = raw.find('\n', pos);
      const size_t end = (nl == std::string::npos) ? raw.size() : nl;
      size_t trim = end;
      if (trim > pos && raw[trim - 1] == '\r')
        --trim;
      const std::string_view line(raw.data() + pos, trim - pos);
      if (first) {
        *out_item += (line.rfind("- ", 0) == 0) ? std::string(line)
                                                : ("- " + std::string(line));
        first = false;
      } else {
        out_item->push_back('\n');
        *out_item += line.empty() ? std::string() : ("  " + std::string(line));
      }
      if (nl == std::string::npos)
        break;
      pos = nl + 1u;
    }
    return true;
  }
  if (item.when.empty() || item.accept.empty() || item.action.empty() ||
      item.payload.empty()) {
    if (out_diag) {
      *out_diag = "Cannot serialize incomplete native binding item";
    }
    return false;
  }
  *out_item = "- " + FormatShortcutBindingInlineYaml(item);
  return true;
}

bool MakeRawBindingsBlockYaml(const std::vector<ShortcutBindingItem>& items,
                              bool flow_style,
                              std::string* out_yaml,
                              std::string* out_diag) {
  if (!out_yaml)
    return false;
  out_yaml->clear();
  if (items.empty()) {
    *out_yaml = "[]";
    return true;
  }
  if (flow_style) {
    std::string out = "[";
    for (size_t i = 0; i < items.size(); ++i) {
      if (items[i].is_opaque &&
          (items[i].raw_yaml.empty() ||
           items[i].raw_yaml.find('\n') != std::string::npos)) {
        if (out_diag)
          *out_diag = "Cannot serialize multi-line/missing opaque item as flow";
        return false;
      }
      if (i > 0)
        out += ", ";
      out += FormatShortcutBindingInlineYaml(items[i]);
    }
    out += "]";
    *out_yaml = std::move(out);
    return true;
  }
  std::string out;
  for (size_t i = 0; i < items.size(); ++i) {
    if (i > 0)
      out.push_back('\n');
    std::string line;
    if (!FormatBlockBindingItem(items[i], &line, out_diag))
      return false;
    out += line;
  }
  *out_yaml = std::move(out);
  return true;
}

bool ValidateRestoredFragment(std::string_view key,
                              std::string_view raw_bytes,
                              ConfigTargetKind target_kind,
                              std::string* out_diag) {
  if (!IsAllowedPatchKeyForFragment(key)) {
    if (out_diag)
      *out_diag = "Fragment references non-allowlisted key: " + std::string(key);
    return false;
  }
  if (raw_bytes.size() > 64u * 1024u) {
    if (out_diag)
      *out_diag = "Restoration fragment exceeds size limit";
    return false;
  }
  PatchPlan test_plan;
  test_plan.target_kind = target_kind;
  test_plan.ops.push_back(
      PatchOp::SetPatchRawYaml(std::string(key), std::string(raw_bytes)));
  const PatchResult pr = PatchCustomYaml("", test_plan, nullptr);
  if (pr.status != PatchStatus::kOk && pr.status != PatchStatus::kUnchanged) {
    if (out_diag)
      *out_diag = "Restoration fragment failed YAML validation: " + pr.diagnostic;
    return false;
  }
  return true;
}

}  // namespace

const char* ShortcutManagedModeString(ShortcutManagedMode mode) {
  switch (mode) {
    case ShortcutManagedMode::kNone:
      return "none";
    case ShortcutManagedMode::kAppend:
      return "append";
    case ShortcutManagedMode::kLocalProjection:
      return "local_projection";
    case ShortcutManagedMode::kGlobalProjection:
      return "global_projection";
    case ShortcutManagedMode::kDetachedProjection:
      return "detached_projection";
  }
  return "none";
}

ShortcutManagedMode ParseShortcutManagedMode(std::string_view s) {
  if (s == "append")
    return ShortcutManagedMode::kAppend;
  if (s == "local_projection")
    return ShortcutManagedMode::kLocalProjection;
  if (s == "global_projection")
    return ShortcutManagedMode::kGlobalProjection;
  if (s == "detached_projection")
    return ShortcutManagedMode::kDetachedProjection;
  return ShortcutManagedMode::kNone;
}

std::string EncodeShortcutFragment(std::string_view raw_bytes) {
  return EncodeBase64Url(reinterpret_cast<const uint8_t*>(raw_bytes.data()),
                         raw_bytes.size());
}

bool DecodeShortcutFragment(const std::string& b64, std::string* out_bytes) {
  if (!out_bytes)
    return false;
  out_bytes->clear();
  std::vector<uint8_t> raw;
  if (!DecodeBase64Url(b64, &raw))
    return false;
  out_bytes->assign(reinterpret_cast<const char*>(raw.data()), raw.size());
  return true;
}

std::string ComputeBindingSemanticId(std::string_view when,
                                     std::string_view accept,
                                     std::string_view action,
                                     std::string_view payload,
                                     std::string_view raw_fallback) {
  std::string material;
  if (!action.empty()) {
    material.reserve(when.size() + accept.size() + action.size() +
                     payload.size() + 16u);
    material += when;
    material.push_back('|');
    material += accept;
    material.push_back('|');
    material += action;
    material.push_back('|');
    material += payload;
  } else {
    material = "opaque|";
    material += raw_fallback;
  }
  std::string hex;
  if (!ComputeSha256HexString(material, &hex))
    return material;
  return hex.substr(0, 24u);
}

std::string FormatShortcutBindingInlineYaml(const ShortcutBindingItem& item) {
  if (item.is_opaque && !item.raw_yaml.empty()) {
    std::string raw = item.raw_yaml;
    if (raw.size() >= 2u && raw[0] == '-' && raw[1] == ' ')
      raw.erase(0, 2u);
    return raw;
  }
  std::string out = "{ when: ";
  out += SafeYamlScalar(item.when);
  out += ", accept: ";
  out += SafeYamlScalar(item.accept);
  out += ", ";
  out += item.action;
  out += ": ";
  out += SafeYamlScalar(item.payload);
  out += " }";
  return out;
}

std::string SerializeSkinYamlNodeCanonical(const weasel::SkinYamlNode& node,
                                           int depth) {
  if (depth > 16)
    return "<depth>";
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
  switch (node.kind) {
    case weasel::SkinYamlNode::Kind::kNull:
      return "null";
    case weasel::SkinYamlNode::Kind::kScalar:
      return escape_str(node.scalar);
    case weasel::SkinYamlNode::Kind::kSequence: {
      std::string out = "[";
      for (size_t i = 0; i < node.seq.size(); ++i) {
        if (i > 0)
          out.push_back(',');
        out += SerializeSkinYamlNodeCanonical(node.seq[i], depth + 1);
      }
      out.push_back(']');
      return out;
    }
    case weasel::SkinYamlNode::Kind::kMapping: {
      std::vector<std::pair<std::string, const weasel::SkinYamlNode*>> sorted;
      sorted.reserve(node.map.size());
      for (const auto& [k, v] : node.map) {
        sorted.emplace_back(k, &v);
      }
      std::sort(sorted.begin(), sorted.end(),
                [](const auto& a, const auto& b) { return a.first < b.first; });
      std::string out = "{";
      for (size_t i = 0; i < sorted.size(); ++i) {
        if (i > 0)
          out.push_back(',');
        out += escape_str(sorted[i].first) + "=" +
               SerializeSkinYamlNodeCanonical(*sorted[i].second, depth + 1);
      }
      out.push_back('}');
      return out;
    }
  }
  return "null";
}

namespace {

bool CollectExistingPatchKeys(std::string_view yaml_utf8,
                              std::set<std::string>* out_keys) {
  if (!out_keys)
    return false;
  out_keys->clear();
  if (IsOnlyWhitespaceOrComments(yaml_utf8))
    return true;
  weasel::SkinYamlNode root;
  weasel::SkinYamlError err = weasel::SkinYamlError::kOk;
  if (!weasel::ParseSkinYamlDocument(std::string(yaml_utf8),
                                     MakeStrictCustomLimits(), &root, &err,
                                     nullptr)) {
    return false;
  }
  if (const auto* patch = root.Find("patch");
      patch && patch->kind == weasel::SkinYamlNode::Kind::kMapping) {
    for (const auto& [k, _] : patch->map) {
      out_keys->insert(k);
    }
  }
  return true;
}

}  // namespace

bool ParseShortcutBindingNode(const weasel::SkinYamlNode& node,
                              std::string_view raw_slice,
                              ShortcutBindingItem* out_item) {
  if (!out_item)
    return false;
  *out_item = ShortcutBindingItem{};
  out_item->raw_yaml.assign(raw_slice.data(), raw_slice.size());
  if (node.kind != weasel::SkinYamlNode::Kind::kMapping) {
    out_item->is_opaque = true;
    out_item->semantic_fingerprint =
        ComputeBindingSemanticId("", "", "", "", raw_slice);
    return true;
  }

  const auto* when_n = node.Find("when");
  const auto* accept_n = node.Find("accept");
  if (!when_n || when_n->kind != weasel::SkinYamlNode::Kind::kScalar ||
      !accept_n || accept_n->kind != weasel::SkinYamlNode::Kind::kScalar) {
    out_item->is_opaque = true;
    out_item->semantic_fingerprint =
        ComputeBindingSemanticId("", "", "", "", raw_slice);
    return true;
  }

  out_item->when = when_n->scalar;
  out_item->accept = accept_n->scalar;

  int action_count = 0;
  for (const char* ak : kActionKeys) {
    const auto* an = node.Find(ak);
    if (!an)
      continue;
    if (an->kind == weasel::SkinYamlNode::Kind::kScalar) {
      if (action_count == 0) {
        out_item->action = ak;
        out_item->payload = an->scalar;
      }
      ++action_count;
    } else {
      out_item->is_opaque = true;
    }
  }

  // Recognize Wanxiang extension keys (`match`, `option`, etc.) as opaque so
  // they are preserved verbatim rather than rewritten as native rules.
  for (const auto& [k, v] : node.map) {
    if (k == "when" || k == "accept")
      continue;
    bool known_action = false;
    for (const char* ak : kActionKeys) {
      if (k == ak) {
        known_action = true;
        break;
      }
    }
    if (!known_action) {
      out_item->is_opaque = true;
    }
  }

  if (action_count != 1) {
    out_item->is_opaque = true;
  }
  if (out_item->is_opaque) {
    out_item->opaque_canonical = SerializeSkinYamlNodeCanonical(node, 0);
  }
  out_item->semantic_fingerprint = ComputeBindingSemanticId(
      out_item->when, out_item->accept, out_item->action, out_item->payload,
      raw_slice);
  return true;
}

ShortcutBindingFamilyInspection InspectShortcutBindingFamily(
    std::string_view original_utf8,
    ConfigTargetKind target_kind) {
  ShortcutBindingFamilyInspection info;
  if (IsOnlyWhitespaceOrComments(original_utf8))
    return info;

  const auto val = ValidateCustomYaml(original_utf8, target_kind, nullptr);
  if (!val.ok) {
    info.valid_yaml = false;
    info.supported = false;
    info.diagnostic = val.diagnostic;
    return info;
  }

  std::string input(original_utf8);
  std::vector<weasel::SkinYamlEvent> events;
  weasel::SkinYamlNode root;
  weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
  std::string ydiag;
  if (!weasel::InspectYamlEvents(input, MakeStrictCustomLimits(), &events,
                                 &yerr, &ydiag) ||
      !weasel::ParseSkinYamlDocument(input, MakeStrictCustomLimits(), &root,
                                     &yerr, &ydiag)) {
    info.valid_yaml = false;
    info.supported = false;
    info.diagnostic = ydiag;
    return info;
  }
  if (root.kind == weasel::SkinYamlNode::Kind::kNull)
    return info;
  if (root.kind != weasel::SkinYamlNode::Kind::kMapping) {
    info.supported = false;
    info.diagnostic = "Custom YAML root must be a mapping";
    return info;
  }
  const auto* patch = root.Find("patch");
  if (!patch || patch->kind == weasel::SkinYamlNode::Kind::kNull)
    return info;
  if (patch->kind != weasel::SkinYamlNode::Kind::kMapping) {
    info.supported = false;
    info.diagnostic = "patch must be a mapping";
    return info;
  }

  auto populate_seq = [&](const weasel::SkinYamlNode& seq_node,
                          std::vector<ShortcutBindingItem>* out_items) -> bool {
    if (seq_node.kind != weasel::SkinYamlNode::Kind::kSequence) {
      info.supported = false;
      info.diagnostic = "key_binder/bindings must be a sequence";
      return false;
    }
    std::map<std::string, size_t> occ_counter;
    for (const auto& item_node : seq_node.seq) {
      const size_t s = item_node.span.start_byte;
      const size_t e = FindYamlNodeLastContentEndByte(events, item_node);
      std::string_view raw;
      if (s <= e && e <= input.size()) {
        raw = std::string_view(input.data() + s, e - s);
      }
      ShortcutBindingItem parsed;
      ParseShortcutBindingNode(item_node, raw, &parsed);
      parsed.occurrence = occ_counter[parsed.semantic_fingerprint]++;
      out_items->push_back(std::move(parsed));
    }
    return true;
  };

  for (const auto& [k, v] : patch->map) {
    if (k == "key_binder/bindings") {
      info.has_direct_bindings = true;
      if (!populate_seq(v, &info.direct_items))
        return info;
    } else if (k == "key_binder/bindings/+") {
      info.has_append_bindings = true;
      if (!populate_seq(v, &info.append_items))
        return info;
    } else if (k == "key_binder/import_preset") {
      info.has_import_preset = true;
      if (v.kind == weasel::SkinYamlNode::Kind::kNull) {
        info.import_preset_is_null = true;
      } else if (v.kind == weasel::SkinYamlNode::Kind::kScalar) {
        info.import_preset_value = v.scalar;
      } else {
        info.supported = false;
        info.has_indexed_or_overlapping = true;
        info.diagnostic = "key_binder/import_preset must be scalar or null";
        return info;
      }
    } else if (IsIndexedBindingPatchKey(k) || k == "key_binder") {
      info.has_indexed_or_overlapping = true;
      info.supported = false;
      info.diagnostic = "Unsupported key_binder patch entry: " + k;
      return info;
    } else if (IsKeyBinderFamilyKey(k) &&
               k.find('@') != std::string::npos) {
      info.has_indexed_or_overlapping = true;
      info.supported = false;
      info.diagnostic = "Unsupported indexed key_binder patch: " + k;
      return info;
    }
  }
  return info;
}

std::string ComputeShortcutManagedFingerprint(
    std::string_view yaml_utf8,
    const ShortcutManagedMetadata& meta) {
  std::string material;
  AppendManagedKeyValuesForFingerprint(yaml_utf8, meta, &material);
  std::string hex;
  if (!ComputeSha256HexString(material, &hex))
    return {};
  return hex;
}

ShortcutManagedMetadata ParseShortcutManagedMetadata(
    std::string_view original_utf8,
    const ConfigTarget& target) {
  ShortcutManagedMetadata meta;
  if (IsOnlyWhitespaceOrComments(original_utf8))
    return meta;

  std::string input(original_utf8);
  weasel::SkinYamlNode root;
  weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
  std::string ydiag;
  if (!weasel::ParseSkinYamlDocument(input, MakeStrictCustomLimits(), &root,
                                     &yerr, &ydiag)) {
    meta.valid = false;
    meta.diagnostic = ydiag;
    return meta;
  }
  if (root.kind != weasel::SkinYamlNode::Kind::kMapping)
    return meta;
  const auto* node = root.Find(kShortcutMetadataKey);
  if (!node)
    return meta;

  meta.present = true;
  if (node->kind != weasel::SkinYamlNode::Kind::kMapping) {
    meta.valid = false;
    meta.ownership_conflict = true;
    meta.diagnostic = "hare_shortcuts must be a YAML mapping";
    return meta;
  }

  if (!GetIntField(*node, "version", &meta.version) ||
      meta.version != kShortcutManagedMetadataVersion) {
    meta.valid = false;
    meta.ownership_conflict = true;
    meta.diagnostic = "Unsupported hare_shortcuts metadata version";
    return meta;
  }

  meta.mode = ParseShortcutManagedMode(GetStringField(*node, "mode"));
  if (meta.mode == ShortcutManagedMode::kNone) {
    meta.valid = false;
    meta.ownership_conflict = true;
    meta.diagnostic = "Invalid hare_shortcuts mode";
    return meta;
  }

  meta.target = GetStringField(*node, "target");
  const std::string expected_target = ConfigTargetFilename(target);
  if (meta.target.empty() ||
      !TargetFilenamesEqual(meta.target, expected_target, target.kind)) {
    meta.valid = false;
    meta.ownership_conflict = true;
    meta.diagnostic = "hare_shortcuts target mismatch";
    return meta;
  }

  meta.append_target_key = GetStringField(*node, "append_target_key");
  if (!meta.append_target_key.empty() &&
      !IsBindingListPatchKey(meta.append_target_key)) {
    meta.valid = false;
    meta.ownership_conflict = true;
    meta.diagnostic = "Invalid hare_shortcuts append_target_key";
    return meta;
  }

  meta.base_fingerprint = GetStringField(*node, "base_fingerprint");
  meta.managed_fingerprint = GetStringField(*node, "managed_fingerprint");
  if (meta.managed_fingerprint.size() != 64u) {
    meta.valid = false;
    meta.ownership_conflict = true;
    meta.diagnostic = "Missing or invalid hare_shortcuts managed_fingerprint";
    return meta;
  }

  if (const auto* entries = node->Find("entries")) {
    if (entries->kind != weasel::SkinYamlNode::Kind::kSequence) {
      meta.valid = false;
      meta.ownership_conflict = true;
      meta.diagnostic = "hare_shortcuts/entries must be a sequence";
      return meta;
    }
    std::set<std::string> seen_entry_ids;
    for (const auto& item : entries->seq) {
      if (item.kind != weasel::SkinYamlNode::Kind::kMapping) {
        meta.valid = false;
        meta.ownership_conflict = true;
        meta.diagnostic = "Invalid hare_shortcuts entry node";
        return meta;
      }
      ShortcutManagedEntry e;
      e.id = GetStringField(item, "id");
      if (!e.id.empty() && !seen_entry_ids.insert(e.id).second) {
        meta.valid = false;
        meta.ownership_conflict = true;
        meta.diagnostic = "Duplicate hare_shortcuts entry id: " + e.id;
        return meta;
      }
      e.op = GetStringField(item, "op");
      e.semantic_id = GetStringField(item, "semantic_id");
      GetSizeField(item, "occurrence", &e.occurrence);
      e.source = GetStringField(item, "source");
      e.accept = GetStringField(item, "accept");
      e.when = GetStringField(item, "when");
      e.action = GetStringField(item, "action");
      e.payload = GetStringField(item, "payload");
      e.pair_id = GetStringField(item, "pair_id");
      e.enabled = GetBoolField(item, "enabled", true);
      meta.entries.push_back(std::move(e));
    }
  }

  if (const auto* frags = node->Find("original_fragments")) {
    if (frags->kind != weasel::SkinYamlNode::Kind::kSequence) {
      meta.valid = false;
      meta.ownership_conflict = true;
      meta.diagnostic = "hare_shortcuts/original_fragments must be a sequence";
      return meta;
    }
    for (const auto& item : frags->seq) {
      if (item.kind != weasel::SkinYamlNode::Kind::kMapping) {
        meta.valid = false;
        meta.ownership_conflict = true;
        meta.diagnostic = "Invalid hare_shortcuts fragment node";
        return meta;
      }
      ShortcutOriginalFragment f;
      f.key = GetStringField(item, "key");
      f.present = GetBoolField(item, "present", false);
      f.raw_b64 = GetStringField(item, "raw_b64");
      if (!IsAllowedPatchKeyForFragment(f.key)) {
        meta.valid = false;
        meta.ownership_conflict = true;
        meta.diagnostic =
            "hare_shortcuts fragment targets disallowed key: " + f.key;
        return meta;
      }
      if (f.present) {
        std::string decoded;
        std::string fdiag;
        if (!DecodeShortcutFragment(f.raw_b64, &decoded) ||
            !ValidateRestoredFragment(f.key, decoded, target.kind, &fdiag)) {
          meta.valid = false;
          meta.ownership_conflict = true;
          meta.diagnostic = fdiag.empty() ? "Invalid restoration fragment" : fdiag;
          return meta;
        }
      }
      meta.original_fragments.push_back(std::move(f));
    }
  }

  if (const auto* excl = node->Find("excluded")) {
    if (excl->kind != weasel::SkinYamlNode::Kind::kSequence) {
      meta.valid = false;
      meta.ownership_conflict = true;
      meta.diagnostic = "hare_shortcuts/excluded must be a sequence";
      return meta;
    }
    for (const auto& item : excl->seq) {
      if (item.kind != weasel::SkinYamlNode::Kind::kMapping) {
        meta.valid = false;
        meta.ownership_conflict = true;
        meta.diagnostic = "Invalid hare_shortcuts excluded node";
        return meta;
      }
      ShortcutProjectionExcluded ex;
      ex.semantic_id = GetStringField(item, "semantic_id");
      GetSizeField(item, "occurrence", &ex.occurrence);
      ex.source = GetStringField(item, "source");
      meta.excluded.push_back(std::move(ex));
    }
  }

  if (const auto* ipo = node->Find("import_preset_original")) {
    meta.has_import_preset_original = true;
    if (ipo->kind == weasel::SkinYamlNode::Kind::kMapping) {
      meta.import_preset_was_present = GetBoolField(*ipo, "present", false);
      meta.import_preset_original = GetStringField(*ipo, "value");
    }
  }

  const std::string recomputed =
      ComputeShortcutManagedFingerprint(original_utf8, meta);
  if (recomputed.empty() || recomputed != meta.managed_fingerprint) {
    meta.valid = false;
    meta.ownership_conflict = true;
    meta.diagnostic =
        "Managed shortcut region was externally modified (fingerprint mismatch)";
    return meta;
  }
  return meta;
}

std::string SerializeShortcutManagedMetadataYaml(
    const ShortcutManagedMetadata& meta) {
  std::string out;
  out += "version: " + std::to_string(meta.version) + "\n";
  out += std::string("mode: ") + ShortcutManagedModeString(meta.mode) + "\n";
  out += "target: " + FormatYamlDoubleQuoted(meta.target) + "\n";
  out +=
      "base_fingerprint: " + FormatYamlDoubleQuoted(meta.base_fingerprint) + "\n";
  out += "managed_fingerprint: " +
         FormatYamlDoubleQuoted(meta.managed_fingerprint) + "\n";
  if (!meta.append_target_key.empty()) {
    out += "append_target_key: " +
           FormatYamlDoubleQuoted(meta.append_target_key) + "\n";
  }

  if (!meta.entries.empty()) {
    out += "entries:\n";
    for (const auto& e : meta.entries) {
      out += "  - id: " + FormatYamlDoubleQuoted(e.id) + "\n";
      out += "    op: " + FormatYamlDoubleQuoted(e.op) + "\n";
      out += "    semantic_id: " + FormatYamlDoubleQuoted(e.semantic_id) + "\n";
      out += "    occurrence: " + std::to_string(e.occurrence) + "\n";
      if (!e.source.empty())
        out += "    source: " + FormatYamlDoubleQuoted(e.source) + "\n";
      if (!e.accept.empty())
        out += "    accept: " + FormatYamlDoubleQuoted(e.accept) + "\n";
      if (!e.when.empty())
        out += "    when: " + FormatYamlDoubleQuoted(e.when) + "\n";
      if (!e.action.empty())
        out += "    action: " + FormatYamlDoubleQuoted(e.action) + "\n";
      if (!e.payload.empty())
        out += "    payload: " + FormatYamlDoubleQuoted(e.payload) + "\n";
      if (!e.pair_id.empty())
        out += "    pair_id: " + FormatYamlDoubleQuoted(e.pair_id) + "\n";
      out += std::string("    enabled: ") + (e.enabled ? "true" : "false") + "\n";
    }
  }

  if (!meta.original_fragments.empty()) {
    out += "original_fragments:\n";
    for (const auto& f : meta.original_fragments) {
      out += "  - key: " + FormatYamlDoubleQuoted(f.key) + "\n";
      out += std::string("    present: ") + (f.present ? "true" : "false") + "\n";
      if (f.present) {
        out += "    raw_b64: " + FormatYamlDoubleQuoted(f.raw_b64) + "\n";
      }
    }
  }

  if (!meta.excluded.empty()) {
    out += "excluded:\n";
    for (const auto& ex : meta.excluded) {
      out += "  - semantic_id: " + FormatYamlDoubleQuoted(ex.semantic_id) + "\n";
      out += "    occurrence: " + std::to_string(ex.occurrence) + "\n";
      if (!ex.source.empty())
        out += "    source: " + FormatYamlDoubleQuoted(ex.source) + "\n";
    }
  }

  if (meta.has_import_preset_original) {
    out += "import_preset_original:\n";
    out += std::string("  present: ") +
           (meta.import_preset_was_present ? "true" : "false") + "\n";
    if (meta.import_preset_was_present) {
      out += "  value: " + FormatYamlDoubleQuoted(meta.import_preset_original) +
             "\n";
    }
  }
  return out;
}

PatchResult ApplyStagedCustomYamlOps(std::string_view original_utf8,
                                     ConfigTargetKind target_kind,
                                     const std::vector<PatchOp>& remove_stage,
                                     const std::vector<PatchOp>& set_stage,
                                     RimeApi* rime) {
  std::string current(original_utf8);
  bool any_changed = false;

  if (!remove_stage.empty()) {
    PatchPlan rem_plan;
    rem_plan.target_kind = target_kind;
    rem_plan.ops = remove_stage;
    const PatchResult pr = PatchCustomYaml(current, rem_plan, rime);
    if (pr.status != PatchStatus::kOk && pr.status != PatchStatus::kUnchanged) {
      return pr;
    }
    if (pr.changed) {
      current = pr.patched_yaml;
      any_changed = true;
    }
  }

  if (!set_stage.empty()) {
    PatchPlan set_plan;
    set_plan.target_kind = target_kind;
    set_plan.ops = set_stage;
    const PatchResult pr = PatchCustomYaml(current, set_plan, rime);
    if (pr.status != PatchStatus::kOk && pr.status != PatchStatus::kUnchanged) {
      return pr;
    }
    if (pr.changed) {
      current = pr.patched_yaml;
      any_changed = true;
    }
  }

  PatchResult out;
  out.status = any_changed ? PatchStatus::kOk : PatchStatus::kUnchanged;
  out.changed = any_changed;
  out.patched_yaml = std::move(current);
  return out;
}

PatchResult WriteShortcutManagedMetadata(std::string_view original_utf8,
                                         ConfigTargetKind target_kind,
                                         const ShortcutManagedMetadata& meta,
                                         RimeApi* rime) {
  ShortcutManagedMetadata stamped = meta;
  stamped.version = kShortcutManagedMetadataVersion;
  stamped.managed_fingerprint =
      ComputeShortcutManagedFingerprint(original_utf8, stamped);
  if (stamped.managed_fingerprint.empty()) {
    PatchResult err;
    err.status = PatchStatus::kValidationFailed;
    err.diagnostic = "Failed to compute hare_shortcuts managed fingerprint";
    return err;
  }
  PatchPlan plan;
  plan.target_kind = target_kind;
  plan.ops.push_back(PatchOp::SetTopLevelRawYaml(
      kShortcutMetadataKey, SerializeShortcutManagedMetadataYaml(stamped)));
  return PatchCustomYaml(original_utf8, plan, rime);
}

PatchResult AppendShortcutBindingsLossless(
    std::string_view original_utf8,
    ConfigTargetKind target_kind,
    const std::vector<ShortcutBindingItem>& new_items,
    const ShortcutManagedMetadata* updated_meta,
    RimeApi* rime) {
  if (new_items.empty()) {
    PatchResult u;
    u.status = PatchStatus::kUnchanged;
    u.patched_yaml.assign(original_utf8.data(), original_utf8.size());
    return u;
  }

  const ShortcutBindingFamilyInspection fam =
      InspectShortcutBindingFamily(original_utf8, target_kind);
  if (!fam.supported) {
    PatchResult err;
    err.status = PatchStatus::kUnsupportedYaml;
    err.diagnostic = fam.diagnostic;
    return err;
  }

  // Prefer key_binder/bindings/+; if direct list exists without append list,
  // append directly into that existing list preserving style/comments.
  const std::string target_key =
      (fam.has_append_bindings || !fam.has_direct_bindings)
          ? "key_binder/bindings/+"
          : "key_binder/bindings";

  std::optional<ShortcutManagedMetadata> stamped_meta;
  if (updated_meta) {
    stamped_meta = *updated_meta;
    const std::string meta_sid =
        (target_kind == ConfigTargetKind::kSchema &&
         stamped_meta->target.size() > 12u)
            ? stamped_meta->target.substr(0, stamped_meta->target.size() - 12u)
            : std::string();
    const ShortcutManagedMetadata existing_meta = ParseShortcutManagedMetadata(
        original_utf8, ConfigTarget{target_kind, meta_sid});
    if (stamped_meta->mode == ShortcutManagedMode::kAppend) {
      stamped_meta->append_target_key = target_key;
    }
    bool has_frag = false;
    for (const auto& f : stamped_meta->original_fragments) {
      if (f.key == target_key) {
        has_frag = true;
        break;
      }
    }
    if (!has_frag && !existing_meta.present) {
      std::vector<ShortcutOriginalFragment> captured;
      std::string cap_diag;
      if (!CaptureOriginalKeyBinderFragments(original_utf8, target_kind,
                                             {target_key}, &captured,
                                             &cap_diag)) {
        PatchResult err;
        err.status = PatchStatus::kUnsupportedYaml;
        err.diagnostic = cap_diag;
        return err;
      }
      for (auto& f : captured) {
        stamped_meta->original_fragments.push_back(std::move(f));
      }
    }
  }

  std::string out(original_utf8);
  const std::string eol = DetectYamlEol(out);
  bool patched_existing_list = false;

  if ((target_key == "key_binder/bindings/+" && fam.has_append_bindings) ||
      (target_key == "key_binder/bindings" && fam.has_direct_bindings)) {
    std::vector<weasel::SkinYamlEvent> events;
    weasel::SkinYamlNode root;
    weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
    std::string ydiag;
    if (!weasel::InspectYamlEvents(out, MakeStrictCustomLimits(), &events,
                                   &yerr, &ydiag) ||
        !weasel::ParseSkinYamlDocument(out, MakeStrictCustomLimits(), &root,
                                       &yerr, &ydiag)) {
      PatchResult err;
      err.status = PatchStatus::kUnsupportedYaml;
      err.diagnostic = ydiag;
      return err;
    }
    const auto* patch = root.Find("patch");
    const auto* seq = patch ? patch->Find(target_key) : nullptr;
    if (!patch || !seq || seq->kind != weasel::SkinYamlNode::Kind::kSequence) {
      PatchResult err;
      err.status = PatchStatus::kUnsupportedYaml;
      err.diagnostic = "Expected binding sequence under " + target_key;
      return err;
    }

    if (seq->is_flow) {
      if (seq->span.end_byte == 0 || out[seq->span.end_byte - 1u] != ']') {
        PatchResult err;
        err.status = PatchStatus::kUnsupportedYaml;
        err.diagnostic = "Malformed flow binding sequence";
        return err;
      }
      const size_t close_pos = seq->span.end_byte - 1u;
      std::string ins;
      if (!seq->seq.empty())
        ins += ", ";
      for (size_t i = 0; i < new_items.size(); ++i) {
        if (i > 0)
          ins += ", ";
        ins += FormatShortcutBindingInlineYaml(new_items[i]);
      }
      std::vector<YamlTextEdit> edits = {YamlTextEdit{close_pos, close_pos, ins}};
      std::string ed_diag;
      if (!ApplyDescendingYamlEdits(&out, std::move(edits), &ed_diag)) {
        PatchResult err;
        err.status = PatchStatus::kUnsupportedYaml;
        err.diagnostic = ed_diag;
        return err;
      }
      patched_existing_list = true;
    } else {
      std::vector<YamlMappingEntrySpan> patch_entries;
      if (!ExtractYamlMappingEntrySpans(events, *patch, &patch_entries)) {
        PatchResult err;
        err.status = PatchStatus::kUnsupportedYaml;
        err.diagnostic = "Cannot align patch mapping entries";
        return err;
      }
      size_t ins_pos = std::string::npos;
      size_t item_indent = 4u;
      bool had_nl = true;
      for (const auto& pe : patch_entries) {
        if (pe.key == target_key) {
          bool key_had_nl = false;
          const size_t key_line_end =
              AdvanceLineEndLocal(out, pe.key_span.end_byte, &key_had_nl);
          std::vector<std::pair<size_t, size_t>> ranges;
          std::string rdiag;
          if (!seq->seq.empty() &&
              ExtractBlockSeqItemRanges(out, events, *seq, key_line_end,
                                        &ranges, &item_indent, &rdiag)) {
            ins_pos = ranges.back().second;
            had_nl = (ins_pos > 0 && out[ins_pos - 1] == '\n');
          } else {
            size_t es = 0;
            size_t ee = 0;
            if (!ComputeYamlBlockEntryEraseSpan(out, events, pe, &es, &ee)) {
              PatchResult err;
              err.status = PatchStatus::kUnsupportedYaml;
              err.diagnostic = rdiag.empty() ? "Cannot compute list end" : rdiag;
              return err;
            }
            ins_pos = ee;
            const size_t key_ls = FindLineStartLocal(out, pe.key_span.start_byte);
            item_indent = (pe.key_span.start_byte - key_ls) + 2u;
            had_nl = (ins_pos > 0 && out[ins_pos - 1] == '\n');
          }
          break;
        }
      }
      if (ins_pos == std::string::npos) {
        PatchResult err;
        err.status = PatchStatus::kUnsupportedYaml;
        err.diagnostic = "Unable to locate append offset in " + target_key;
        return err;
      }
      std::string block;
      if (!had_nl && ins_pos > 0)
        block += eol;
      const std::string pad(item_indent, ' ');
      for (const auto& item : new_items) {
        std::string fmt;
        std::string fdiag;
        if (!FormatBlockBindingItem(item, &fmt, &fdiag)) {
          PatchResult err;
          err.status = PatchStatus::kUnsupportedYaml;
          err.diagnostic = fdiag;
          return err;
        }
        size_t p = 0;
        while (p <= fmt.size()) {
          const size_t nl = fmt.find('\n', p);
          const size_t e = (nl == std::string::npos) ? fmt.size() : nl;
          block += pad;
          block.append(fmt.data() + p, e - p);
          block += eol;
          if (nl == std::string::npos)
            break;
          p = nl + 1u;
        }
      }
      std::vector<YamlTextEdit> edits = {YamlTextEdit{ins_pos, ins_pos, block}};
      std::string ed_diag;
      if (!ApplyDescendingYamlEdits(&out, std::move(edits), &ed_diag)) {
        PatchResult err;
        err.status = PatchStatus::kUnsupportedYaml;
        err.diagnostic = ed_diag;
        return err;
      }
      patched_existing_list = true;
    }
  }

  if (!patched_existing_list) {
    bool flow_style = false;
    {
      weasel::SkinYamlNode tmp_root;
      if (weasel::ParseSkinYamlDocument(out, MakeStrictCustomLimits(), &tmp_root,
                                        nullptr, nullptr) &&
          tmp_root.kind == weasel::SkinYamlNode::Kind::kMapping) {
        const auto* pnode = tmp_root.Find("patch");
        if (pnode && pnode->kind == weasel::SkinYamlNode::Kind::kMapping &&
            pnode->is_flow && !pnode->map.empty()) {
          flow_style = true;
        }
      }
    }
    std::string raw_block;
    std::string bdiag;
    if (!MakeRawBindingsBlockYaml(new_items, flow_style, &raw_block, &bdiag)) {
      PatchResult err;
      err.status = PatchStatus::kUnsupportedYaml;
      err.diagnostic = bdiag;
      return err;
    }
    PatchPlan plan;
    plan.target_kind = target_kind;
    plan.ops.push_back(PatchOp::SetPatchRawYaml(target_key, raw_block));
    const PatchResult pr = PatchCustomYaml(out, plan, rime);
    if (pr.status != PatchStatus::kOk && pr.status != PatchStatus::kUnchanged) {
      return pr;
    }
    out = pr.patched_yaml;
  }

  if (stamped_meta.has_value()) {
    const PatchResult mr =
        WriteShortcutManagedMetadata(out, target_kind, *stamped_meta, rime);
    if (mr.status != PatchStatus::kOk && mr.status != PatchStatus::kUnchanged) {
      return mr;
    }
    out = mr.patched_yaml;
  } else {
    const auto val = ValidateCustomYaml(out, target_kind, rime);
    if (!val.ok) {
      PatchResult err;
      err.status = (val.code == "unsupported_yaml")
                       ? PatchStatus::kUnsupportedYaml
                       : PatchStatus::kValidationFailed;
      err.diagnostic = val.diagnostic;
      return err;
    }
  }

  PatchResult res;
  res.status = (out == original_utf8) ? PatchStatus::kUnchanged : PatchStatus::kOk;
  res.changed = (out != original_utf8);
  res.patched_yaml = std::move(out);
  return res;
}

PatchResult EditShortcutBindingInPlace(
    std::string_view original_utf8,
    ConfigTargetKind target_kind,
    bool in_append_list,
    size_t item_index,
    const ShortcutBindingItem& replacement,
    const ShortcutManagedMetadata* updated_meta,
    RimeApi* rime) {
  const std::string target_key =
      in_append_list ? "key_binder/bindings/+" : "key_binder/bindings";
  std::string out(original_utf8);
  std::vector<weasel::SkinYamlEvent> events;
  weasel::SkinYamlNode root;
  weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
  std::string ydiag;
  if (!weasel::InspectYamlEvents(out, MakeStrictCustomLimits(), &events, &yerr,
                                 &ydiag) ||
      !weasel::ParseSkinYamlDocument(out, MakeStrictCustomLimits(), &root,
                                     &yerr, &ydiag) ||
      root.kind != weasel::SkinYamlNode::Kind::kMapping) {
    PatchResult err;
    err.status = PatchStatus::kUnsupportedYaml;
    err.diagnostic = ydiag.empty() ? "Cannot parse YAML for in-place edit" : ydiag;
    return err;
  }
  const auto* patch = root.Find("patch");
  const auto* seq = patch ? patch->Find(target_key) : nullptr;
  if (!seq || seq->kind != weasel::SkinYamlNode::Kind::kSequence ||
      item_index >= seq->seq.size()) {
    PatchResult err;
    err.status = PatchStatus::kConflict;
    err.diagnostic = "Target binding item no longer exists at index";
    return err;
  }
  const auto& item_node = seq->seq[item_index];
  if (item_node.kind != weasel::SkinYamlNode::Kind::kMapping) {
    PatchResult err;
    err.status = PatchStatus::kUnsupportedYaml;
    err.diagnostic = "Binding item is not a YAML mapping";
    return err;
  }

  std::vector<YamlMappingEntrySpan> item_entries;
  if (!ExtractYamlMappingEntrySpans(events, item_node, &item_entries)) {
    PatchResult err;
    err.status = PatchStatus::kUnsupportedYaml;
    err.diagnostic = "Cannot align binding item mapping spans";
    return err;
  }

  // Try pure scalar replacement when the exact same action key exists.
  const YamlMappingEntrySpan* when_e = nullptr;
  const YamlMappingEntrySpan* accept_e = nullptr;
  const YamlMappingEntrySpan* action_e = nullptr;
  int action_count = 0;
  for (const auto& e : item_entries) {
    if (e.key == "when")
      when_e = &e;
    else if (e.key == "accept")
      accept_e = &e;
    else {
      for (const char* ak : kActionKeys) {
        if (e.key == ak) {
          action_e = &e;
          ++action_count;
          break;
        }
      }
    }
  }

  std::vector<YamlTextEdit> edits;
  if (when_e && accept_e && action_e && action_count == 1 &&
      when_e->value_node && accept_e->value_node && action_e->value_node &&
      when_e->value_node->kind == weasel::SkinYamlNode::Kind::kScalar &&
      accept_e->value_node->kind == weasel::SkinYamlNode::Kind::kScalar &&
      action_e->value_node->kind == weasel::SkinYamlNode::Kind::kScalar &&
      action_e->key == replacement.action) {
    if (when_e->value_node->scalar != replacement.when) {
      edits.push_back(YamlTextEdit{when_e->value_span.start_byte,
                                   when_e->value_span.end_byte,
                                   SafeYamlScalar(replacement.when)});
    }
    if (accept_e->value_node->scalar != replacement.accept) {
      edits.push_back(YamlTextEdit{accept_e->value_span.start_byte,
                                   accept_e->value_span.end_byte,
                                   SafeYamlScalar(replacement.accept)});
    }
    if (action_e->value_node->scalar != replacement.payload) {
      edits.push_back(YamlTextEdit{action_e->value_span.start_byte,
                                   action_e->value_span.end_byte,
                                   SafeYamlScalar(replacement.payload)});
    }
  } else {
    // Action kind changed (e.g. send -> toggle): replace this item's exact span.
    const size_t s = item_node.span.start_byte;
    const size_t e = FindYamlNodeLastContentEndByte(events, item_node);
    if (s >= e || e > out.size()) {
      PatchResult err;
      err.status = PatchStatus::kUnsupportedYaml;
      err.diagnostic = "Invalid binding item byte span";
      return err;
    }
    edits.push_back(
        YamlTextEdit{s, e, FormatShortcutBindingInlineYaml(replacement)});
  }

  if (!edits.empty()) {
    std::string ed_diag;
    if (!ApplyDescendingYamlEdits(&out, std::move(edits), &ed_diag)) {
      PatchResult err;
      err.status = PatchStatus::kUnsupportedYaml;
      err.diagnostic = ed_diag;
      return err;
    }
  }

  if (updated_meta) {
    const PatchResult mr =
        WriteShortcutManagedMetadata(out, target_kind, *updated_meta, rime);
    if (mr.status != PatchStatus::kOk && mr.status != PatchStatus::kUnchanged) {
      return mr;
    }
    out = mr.patched_yaml;
  } else {
    const auto val = ValidateCustomYaml(out, target_kind, rime);
    if (!val.ok) {
      PatchResult err;
      err.status = (val.code == "unsupported_yaml")
                       ? PatchStatus::kUnsupportedYaml
                       : PatchStatus::kValidationFailed;
      err.diagnostic = val.diagnostic;
      return err;
    }
  }

  PatchResult res;
  res.status = (out == original_utf8) ? PatchStatus::kUnchanged : PatchStatus::kOk;
  res.changed = (out != original_utf8);
  res.patched_yaml = std::move(out);
  return res;
}

PatchResult RemoveShortcutBindingItem(
    std::string_view original_utf8,
    ConfigTargetKind target_kind,
    bool in_append_list,
    size_t item_index,
    const ShortcutManagedMetadata* updated_meta,
    RimeApi* rime) {
  const std::string target_key =
      in_append_list ? "key_binder/bindings/+" : "key_binder/bindings";
  std::string out(original_utf8);
  std::vector<weasel::SkinYamlEvent> events;
  weasel::SkinYamlNode root;
  weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
  std::string ydiag;
  if (!weasel::InspectYamlEvents(out, MakeStrictCustomLimits(), &events, &yerr,
                                 &ydiag) ||
      !weasel::ParseSkinYamlDocument(out, MakeStrictCustomLimits(), &root,
                                     &yerr, &ydiag) ||
      root.kind != weasel::SkinYamlNode::Kind::kMapping) {
    PatchResult err;
    err.status = PatchStatus::kUnsupportedYaml;
    err.diagnostic = ydiag.empty() ? "Cannot parse YAML for removal" : ydiag;
    return err;
  }
  const auto* patch = root.Find("patch");
  const auto* seq = patch ? patch->Find(target_key) : nullptr;
  if (!seq || seq->kind != weasel::SkinYamlNode::Kind::kSequence ||
      item_index >= seq->seq.size()) {
    PatchResult err;
    err.status = PatchStatus::kConflict;
    err.diagnostic = "Target binding item no longer exists at index";
    return err;
  }

  if (seq->seq.size() == 1u) {
    // Removing the final item removes the patch key cleanly.
    PatchPlan rem;
    rem.target_kind = target_kind;
    rem.ops.push_back(PatchOp::RemovePatchKey(target_key));
    const PatchResult pr = PatchCustomYaml(out, rem, rime);
    if (pr.status != PatchStatus::kOk && pr.status != PatchStatus::kUnchanged)
      return pr;
    out = pr.patched_yaml;
  } else if (seq->is_flow) {
    std::vector<std::pair<size_t, size_t>> ranges;
    if (!ExtractFlowSeqItemRanges(out, *seq, &ranges)) {
      PatchResult err;
      err.status = PatchStatus::kUnsupportedYaml;
      err.diagnostic = "Cannot extract flow binding item spans";
      return err;
    }
    std::string rebuilt = "[";
    bool first = true;
    for (size_t i = 0; i < ranges.size(); ++i) {
      if (i == item_index)
        continue;
      if (!first)
        rebuilt += ", ";
      rebuilt.append(out.data() + ranges[i].first,
                     ranges[i].second - ranges[i].first);
      first = false;
    }
    rebuilt += "]";
    std::vector<YamlTextEdit> edits = {
        YamlTextEdit{seq->span.start_byte, seq->span.end_byte, rebuilt}};
    std::string ed_diag;
    if (!ApplyDescendingYamlEdits(&out, std::move(edits), &ed_diag)) {
      PatchResult err;
      err.status = PatchStatus::kUnsupportedYaml;
      err.diagnostic = ed_diag;
      return err;
    }
  } else {
    std::vector<YamlMappingEntrySpan> patch_entries;
    if (!ExtractYamlMappingEntrySpans(events, *patch, &patch_entries)) {
      PatchResult err;
      err.status = PatchStatus::kUnsupportedYaml;
      err.diagnostic = "Cannot align patch mapping entries";
      return err;
    }
    size_t key_line_end = 0;
    bool found = false;
    for (const auto& pe : patch_entries) {
      if (pe.key == target_key) {
        bool had_nl = false;
        key_line_end = AdvanceLineEndLocal(out, pe.key_span.end_byte, &had_nl);
        found = true;
        break;
      }
    }
    std::vector<std::pair<size_t, size_t>> ranges;
    size_t indent = 0;
    std::string rdiag;
    if (!found || !ExtractBlockSeqItemRanges(out, events, *seq, key_line_end,
                                             &ranges, &indent, &rdiag)) {
      PatchResult err;
      err.status = PatchStatus::kUnsupportedYaml;
      err.diagnostic = rdiag.empty() ? "Cannot extract block item span" : rdiag;
      return err;
    }
    std::vector<YamlTextEdit> edits = {
        YamlTextEdit{ranges[item_index].first, ranges[item_index].second, ""}};
    std::string ed_diag;
    if (!ApplyDescendingYamlEdits(&out, std::move(edits), &ed_diag)) {
      PatchResult err;
      err.status = PatchStatus::kUnsupportedYaml;
      err.diagnostic = ed_diag;
      return err;
    }
  }

  if (updated_meta) {
    const PatchResult mr =
        WriteShortcutManagedMetadata(out, target_kind, *updated_meta, rime);
    if (mr.status != PatchStatus::kOk && mr.status != PatchStatus::kUnchanged) {
      return mr;
    }
    out = mr.patched_yaml;
  } else {
    const auto val = ValidateCustomYaml(out, target_kind, rime);
    if (!val.ok) {
      PatchResult err;
      err.status = (val.code == "unsupported_yaml")
                       ? PatchStatus::kUnsupportedYaml
                       : PatchStatus::kValidationFailed;
      err.diagnostic = val.diagnostic;
      return err;
    }
  }

  PatchResult res;
  res.status = (out == original_utf8) ? PatchStatus::kUnchanged : PatchStatus::kOk;
  res.changed = (out != original_utf8);
  res.patched_yaml = std::move(out);
  return res;
}

PatchResult ApplyShortcutProjectionYaml(
    std::string_view original_utf8,
    const ConfigTarget& target,
    ShortcutManagedMode mode,
    const std::vector<ShortcutBindingItem>& materialized_items,
    const std::map<std::string, std::string>& preserved_kb_raw_fields,
    const ShortcutManagedMetadata& meta,
    RimeApi* rime) {
  const ShortcutBindingFamilyInspection fam =
      InspectShortcutBindingFamily(original_utf8, target.kind);
  if (!fam.supported) {
    PatchResult err;
    err.status = PatchStatus::kUnsupportedYaml;
    err.diagnostic = fam.diagnostic;
    return err;
  }

  std::vector<PatchOp> remove_stage;
  std::vector<PatchOp> set_stage;

  // Always remove conflicting key_binder/bindings/+ when materializing direct
  // key_binder/bindings to avoid duplicate execution or overlap errors.
  if (fam.has_append_bindings) {
    remove_stage.push_back(PatchOp::RemovePatchKey("key_binder/bindings/+"));
  }

  std::string raw_block;
  std::string bdiag;
  if (!MakeRawBindingsBlockYaml(materialized_items, /*flow_style=*/false,
                                &raw_block, &bdiag)) {
    PatchResult err;
    err.status = PatchStatus::kUnsupportedYaml;
    err.diagnostic = bdiag;
    return err;
  }
  set_stage.push_back(PatchOp::SetPatchRawYaml("key_binder/bindings", raw_block));

  if (mode == ShortcutManagedMode::kDetachedProjection) {
    // Write an ACTUAL YAML null (never the string "null"!) so librime's
    // LegacyPresetConfigPlugin suppresses key_binder/import_preset cleanly.
    set_stage.push_back(PatchOp::SetPatchNull("key_binder/import_preset"));
    for (const auto& [kb_key, kb_raw] : preserved_kb_raw_fields) {
      if (kb_key == "key_binder/bindings" ||
          kb_key == "key_binder/bindings/+" ||
          kb_key == "key_binder/import_preset") {
        continue;
      }
      set_stage.push_back(PatchOp::SetPatchRawYaml(kb_key, kb_raw));
    }
  }

  // Capture original fragments before overwriting if not already recorded.
  ShortcutManagedMetadata stamped = meta;
  stamped.mode = mode;
  stamped.target = ConfigTargetFilename(target);
  {
    std::vector<std::string> capture_keys = {"key_binder/bindings",
                                             "key_binder/bindings/+"};
    if (mode == ShortcutManagedMode::kDetachedProjection) {
      capture_keys.push_back("key_binder/import_preset");
      for (const auto& [kb_key, _] : preserved_kb_raw_fields) {
        if (kb_key != "key_binder/bindings" &&
            kb_key != "key_binder/bindings/+" &&
            kb_key != "key_binder/import_preset") {
          capture_keys.push_back(kb_key);
        }
      }
    }
    std::vector<std::string> missing_keys;
    for (const auto& ck : capture_keys) {
      bool exists = false;
      for (const auto& ef : stamped.original_fragments) {
        if (ef.key == ck) {
          exists = true;
          break;
        }
      }
      if (!exists)
        missing_keys.push_back(ck);
    }
    if (!missing_keys.empty()) {
      std::vector<ShortcutOriginalFragment> captured;
      std::string cap_diag;
      if (!CaptureOriginalKeyBinderFragments(original_utf8, target.kind,
                                             missing_keys, &captured,
                                             &cap_diag)) {
        PatchResult err;
        err.status = PatchStatus::kUnsupportedYaml;
        err.diagnostic = cap_diag;
        return err;
      }
      for (auto& f : captured) {
        stamped.original_fragments.push_back(std::move(f));
      }
    }
  }

  const PatchResult staged = ApplyStagedCustomYamlOps(
      original_utf8, target.kind, remove_stage, set_stage, rime);
  if (staged.status != PatchStatus::kOk &&
      staged.status != PatchStatus::kUnchanged) {
    return staged;
  }

  return WriteShortcutManagedMetadata(staged.patched_yaml, target.kind, stamped,
                                      rime);
}

PatchResult RestoreShortcutInheritance(std::string_view original_utf8,
                                       const ConfigTarget& target,
                                       RimeApi* rime) {
  const ShortcutManagedMetadata meta =
      ParseShortcutManagedMetadata(original_utf8, target);
  if (!meta.present) {
    PatchResult u;
    u.status = PatchStatus::kUnchanged;
    u.patched_yaml.assign(original_utf8.data(), original_utf8.size());
    return u;
  }
  if (!meta.valid || meta.ownership_conflict) {
    PatchResult err;
    err.status = PatchStatus::kConflict;
    err.diagnostic =
        meta.diagnostic.empty()
            ? "Cannot restore inheritance because managed region was modified"
            : meta.diagnostic;
    return err;
  }

  // P1-01: For kAppend mode, remove ONLY verified Hare-managed items from the
  // existing list so hand-written user rules (e.g. F1 + inline comments) remain
  // intact byte-for-byte!
  if (meta.mode == ShortcutManagedMode::kAppend) {
    const ShortcutBindingFamilyInspection fam =
        InspectShortcutBindingFamily(original_utf8, target.kind);
    if (!fam.supported) {
      PatchResult err;
      err.status = PatchStatus::kUnsupportedYaml;
      err.diagnostic = fam.diagnostic;
      return err;
    }
    std::string append_key = meta.append_target_key;
    if (append_key.empty()) {
      append_key = fam.has_append_bindings ? "key_binder/bindings/+"
                                           : "key_binder/bindings";
    }
    const bool in_append = (append_key == "key_binder/bindings/+");
    const auto& live_items = in_append ? fam.append_items : fam.direct_items;
    bool list_present = in_append ? fam.has_append_bindings
                                  : fam.has_direct_bindings;

    bool orig_was_present = false;
    bool has_orig_frag = false;
    std::string orig_raw_decoded;
    for (const auto& f : meta.original_fragments) {
      if (f.key == append_key) {
        has_orig_frag = true;
        orig_was_present = f.present;
        if (f.present) {
          DecodeShortcutFragment(f.raw_b64, &orig_raw_decoded);
        }
        break;
      }
    }

    std::vector<const ShortcutManagedEntry*> active_entries;
    bool has_inplace_user_edit = false;
    for (const auto& e : meta.entries) {
      if (!e.enabled)
        continue;
      if (e.op == "edit") {
        has_inplace_user_edit = true;
      } else if (e.op == "add" || e.op == "override") {
        active_entries.push_back(&e);
      }
    }

    std::string cur(original_utf8);
    if (has_inplace_user_edit && has_orig_frag) {
      std::vector<PatchOp> rs = {PatchOp::RemovePatchKey(append_key)};
      std::vector<PatchOp> ss;
      if (orig_was_present) {
        ss.push_back(PatchOp::SetPatchRawYaml(append_key, orig_raw_decoded));
      }
      const PatchResult pr =
          ApplyStagedCustomYamlOps(cur, target.kind, rs, ss, nullptr);
      if (pr.status != PatchStatus::kOk &&
          pr.status != PatchStatus::kUnchanged) {
        return pr;
      }
      cur = pr.patched_yaml;
    } else if (list_present && !active_entries.empty()) {
      // R4-P1-01: Match managed entries strictly by (semantic_id,
      // per-file occurrence) so duplicate user rules stay untouched.
      std::map<std::string, size_t> direct_base_occ;
      if (in_append && fam.has_direct_bindings) {
        for (const auto& di : fam.direct_items) {
          direct_base_occ[di.semantic_fingerprint]++;
        }
      }
      std::map<std::string, size_t> list_occ;
      std::vector<size_t> live_file_occ(live_items.size(), 0);
      for (size_t li = 0; li < live_items.size(); ++li) {
        const std::string& sem = live_items[li].semantic_fingerprint;
        live_file_occ[li] = direct_base_occ[sem] + list_occ[sem]++;
      }

      std::vector<bool> matched(live_items.size(), false);
      std::vector<size_t> to_remove;
      for (size_t ei = active_entries.size(); ei > 0; --ei) {
        const auto& e = *active_entries[ei - 1u];
        const std::string want_sem =
            e.semantic_id.empty()
                ? ComputeBindingSemanticId(e.when, e.accept, e.action,
                                           e.payload)
                : e.semantic_id;
        size_t match_count = 0;
        size_t match_idx = 0;
        for (size_t li = 0; li < live_items.size(); ++li) {
          if (matched[li])
            continue;
          if (live_items[li].semantic_fingerprint == want_sem &&
              live_file_occ[li] == e.occurrence) {
            match_idx = li;
            ++match_count;
          }
        }
        if (match_count != 1u) {
          PatchResult err;
          err.status = PatchStatus::kConflict;
          err.diagnostic =
              "Managed shortcut entry missing or ambiguous in list; refusing "
              "destructive restore";
          return err;
        }
        matched[match_idx] = true;
        to_remove.push_back(match_idx);
      }

      if (to_remove.size() == live_items.size() && !orig_was_present) {
        // Every item was managed and key did not exist originally: remove key.
        PatchPlan rem;
        rem.target_kind = target.kind;
        rem.ops.push_back(PatchOp::RemovePatchKey(append_key));
        const PatchResult pr = PatchCustomYaml(cur, rem, nullptr);
        if (pr.status != PatchStatus::kOk &&
            pr.status != PatchStatus::kUnchanged) {
          return pr;
        }
        cur = pr.patched_yaml;
      } else {
        // Remove managed items descending by index, preserving user items & comments.
        std::sort(to_remove.rbegin(), to_remove.rend());
        for (size_t rem_idx : to_remove) {
          const PatchResult pr = RemoveShortcutBindingItem(
              cur, target.kind, in_append, rem_idx, nullptr, nullptr);
          if (pr.status != PatchStatus::kOk &&
              pr.status != PatchStatus::kUnchanged) {
            return pr;
          }
          cur = pr.patched_yaml;
        }
      }
    } else if (!active_entries.empty() && !list_present) {
      PatchResult err;
      err.status = PatchStatus::kConflict;
      err.diagnostic =
          "Managed binding list was removed externally; refusing restore";
      return err;
    } else if (active_entries.empty() && has_orig_frag) {
      std::vector<PatchOp> rs = {PatchOp::RemovePatchKey(append_key)};
      std::vector<PatchOp> ss;
      if (orig_was_present) {
        ss.push_back(PatchOp::SetPatchRawYaml(append_key, orig_raw_decoded));
      }
      const PatchResult pr =
          ApplyStagedCustomYamlOps(cur, target.kind, rs, ss, nullptr);
      if (pr.status != PatchStatus::kOk &&
          pr.status != PatchStatus::kUnchanged) {
        return pr;
      }
      cur = pr.patched_yaml;
    }

    // Finally remove top-level hare_shortcuts metadata.
    PatchPlan rem_meta;
    rem_meta.target_kind = target.kind;
    rem_meta.ops.push_back(PatchOp::RemoveTopLevelKey(kShortcutMetadataKey));
    const PatchResult mr = PatchCustomYaml(cur, rem_meta, rime);
    if (mr.status != PatchStatus::kOk && mr.status != PatchStatus::kUnchanged)
      return mr;
    PatchResult out = mr;
    out.changed = (out.patched_yaml != original_utf8);
    out.status = out.changed ? PatchStatus::kOk : PatchStatus::kUnchanged;
    return out;
  }

  // Projection modes: restore recorded original_fragments byte-for-byte.
  // R2-P1-01: Emit RemovePatchKey ONLY for binding keys that actually exist in
  // the current YAML so absent `/+` never triggers parent/child overlap with
  // an existing direct `key_binder/bindings` list.
  std::set<std::string> existing_patch_keys;
  if (!CollectExistingPatchKeys(original_utf8, &existing_patch_keys)) {
    PatchResult err;
    err.status = PatchStatus::kUnsupportedYaml;
    err.diagnostic = "Failed to inspect existing patch keys before restore";
    return err;
  }

  std::vector<PatchOp> remove_stage;
  std::vector<PatchOp> set_stage;
  std::set<std::string> emitted_removes;
  auto maybe_remove_patch_key = [&](const std::string& key) {
    if (existing_patch_keys.count(key) > 0 &&
        emitted_removes.insert(key).second) {
      remove_stage.push_back(PatchOp::RemovePatchKey(key));
    }
  };

  std::set<std::string> fragment_keys;
  for (const auto& f : meta.original_fragments) {
    fragment_keys.insert(f.key);
    maybe_remove_patch_key(f.key);
    if (f.present) {
      std::string decoded;
      std::string diag;
      if (!DecodeShortcutFragment(f.raw_b64, &decoded) ||
          !ValidateRestoredFragment(f.key, decoded, target.kind, &diag)) {
        PatchResult err;
        err.status = PatchStatus::kConflict;
        err.diagnostic = diag.empty() ? "Invalid restoration fragment" : diag;
        return err;
      }
      set_stage.push_back(PatchOp::SetPatchRawYaml(f.key, decoded));
    }
  }

  if (fragment_keys.count("key_binder/bindings") == 0 &&
      (meta.mode == ShortcutManagedMode::kGlobalProjection ||
       meta.mode == ShortcutManagedMode::kLocalProjection ||
       meta.mode == ShortcutManagedMode::kDetachedProjection)) {
    maybe_remove_patch_key("key_binder/bindings");
  }
  if (meta.mode == ShortcutManagedMode::kDetachedProjection &&
      fragment_keys.count("key_binder/import_preset") == 0) {
    maybe_remove_patch_key("key_binder/import_preset");
    if (meta.has_import_preset_original && meta.import_preset_was_present &&
        !meta.import_preset_original.empty()) {
      set_stage.push_back(PatchOp::SetPatchString(
          "key_binder/import_preset", meta.import_preset_original));
    }
  }

  // Always drop the top-level hare_shortcuts metadata on full restore.
  remove_stage.push_back(PatchOp::RemoveTopLevelKey(kShortcutMetadataKey));

  const PatchResult staged = ApplyStagedCustomYamlOps(
      original_utf8, target.kind, remove_stage, set_stage, rime);
  if (staged.status != PatchStatus::kOk &&
      staged.status != PatchStatus::kUnchanged) {
    return staged;
  }

  PatchResult out = staged;
  out.changed = (out.patched_yaml != original_utf8);
  out.status = out.changed ? PatchStatus::kOk : PatchStatus::kUnchanged;
  return out;
}

PatchResult RebaseShortcutProjection(
    std::string_view original_utf8,
    const ConfigTarget& target,
    const std::vector<ShortcutBindingItem>& new_base_items,
    const std::string& new_base_fingerprint,
    const std::map<std::string, std::string>& preserved_kb_raw_fields,
    RimeApi* rime) {
  ShortcutManagedMetadata meta =
      ParseShortcutManagedMetadata(original_utf8, target);
  if (!meta.present || !meta.valid || meta.ownership_conflict) {
    PatchResult err;
    err.status = PatchStatus::kConflict;
    err.diagnostic =
        meta.diagnostic.empty()
            ? "Cannot rebase without valid hare_shortcuts metadata"
            : meta.diagnostic;
    return err;
  }

  // R6-P1-02: Validate exclusion buckets and filter strictly by
  // (canonical source bucket, semantic_id, per-source occurrence).
  std::vector<std::string> excl_buckets(meta.excluded.size());
  for (size_t ei = 0; ei < meta.excluded.size(); ++ei) {
    const std::string bucket =
        NormalizeExclusionSourceBucket(meta.excluded[ei].source, target);
    if (bucket.empty()) {
      PatchResult err;
      err.status = PatchStatus::kConflict;
      err.diagnostic =
          "Excluded shortcut entry has unverified source; refusing rebase";
      return err;
    }
    if (meta.mode == ShortcutManagedMode::kLocalProjection &&
        bucket == "default") {
      PatchResult err;
      err.status = PatchStatus::kConflict;
      err.diagnostic =
          "Local projection cannot exclude imported default source entry";
      return err;
    }
    excl_buckets[ei] = bucket;
  }

  std::vector<ShortcutBindingItem> rebased;
  std::map<std::pair<std::string, std::string>, size_t> bucket_occ;
  std::vector<size_t> matched_counts(meta.excluded.size(), 0u);
  std::set<std::string> base_semantics;
  for (const auto& item : new_base_items) {
    const std::string item_bucket =
        NormalizeExclusionSourceBucket(item.origin_hint, target);
    if (!meta.excluded.empty() && item_bucket.empty()) {
      PatchResult err;
      err.status = PatchStatus::kConflict;
      err.diagnostic =
          "Rebase base item lacks verified canonical source bucket";
      return err;
    }
    base_semantics.insert(item.semantic_fingerprint);
    const size_t cur_occ =
        bucket_occ[{item_bucket, item.semantic_fingerprint}]++;
    bool is_excl = false;
    for (size_t ei = 0; ei < meta.excluded.size(); ++ei) {
      const auto& ex = meta.excluded[ei];
      if (excl_buckets[ei] == item_bucket &&
          ex.semantic_id == item.semantic_fingerprint &&
          ex.occurrence == cur_occ) {
        ++matched_counts[ei];
        is_excl = true;
        break;
      }
    }
    if (!is_excl)
      rebased.push_back(item);
  }
  for (size_t ei = 0; ei < meta.excluded.size(); ++ei) {
    if (matched_counts[ei] == 0u &&
        base_semantics.count(meta.excluded[ei].semantic_id) > 0u) {
      PatchResult err;
      err.status = PatchStatus::kConflict;
      err.diagnostic =
          "Excluded shortcut entry could not be matched uniquely during rebase";
      return err;
    }
  }

  // Reapply active managed additions/overrides and update exact per-file
  // occurrence indices in metadata.
  std::map<std::string, size_t> rebased_occ;
  for (const auto& item : rebased) {
    rebased_occ[item.semantic_fingerprint]++;
  }
  for (auto& e : meta.entries) {
    if (!e.enabled)
      continue;
    if (e.op == "add" || e.op == "override") {
      ShortcutBindingItem added;
      added.when = e.when;
      added.accept = e.accept;
      added.action = e.action;
      added.payload = e.payload;
      added.semantic_fingerprint =
          ComputeBindingSemanticId(e.when, e.accept, e.action, e.payload);
      e.occurrence = rebased_occ[added.semantic_fingerprint]++;
      rebased.push_back(std::move(added));
    }
  }

  meta.base_fingerprint = new_base_fingerprint;
  return ApplyShortcutProjectionYaml(original_utf8, target, meta.mode, rebased,
                                     preserved_kb_raw_fields, meta, rime);
}

bool ExtractOriginalFragmentBindings(
    const ShortcutManagedMetadata& meta,
    ConfigTargetKind target_kind,
    bool* out_has_direct,
    std::vector<ShortcutBindingItem>* out_direct_items,
    std::vector<ShortcutBindingItem>* out_append_items,
    std::string* out_diag) {
  if (out_has_direct)
    *out_has_direct = false;
  if (out_direct_items)
    out_direct_items->clear();
  if (out_append_items)
    out_append_items->clear();
  for (const auto& f : meta.original_fragments) {
    if (!f.present)
      continue;
    if (f.key != "key_binder/bindings" && f.key != "key_binder/bindings/+")
      continue;
    std::string decoded;
    if (!DecodeShortcutFragment(f.raw_b64, &decoded)) {
      if (out_diag)
        *out_diag = "Corrupt base64 in original_fragments for " + f.key;
      return false;
    }
    std::string vdiag;
    if (!ValidateRestoredFragment(f.key, decoded, target_kind, &vdiag)) {
      if (out_diag)
        *out_diag = vdiag.empty()
                        ? ("Invalid original fragment for " + f.key)
                        : vdiag;
      return false;
    }
    const PatchResult synth = ApplyStagedCustomYamlOps(
        "", target_kind, {}, {PatchOp::SetPatchRawYaml(f.key, decoded)},
        nullptr);
    if (synth.status != PatchStatus::kOk &&
        synth.status != PatchStatus::kUnchanged) {
      if (out_diag)
        *out_diag = synth.diagnostic.empty()
                        ? ("Failed to parse original fragment for " + f.key)
                        : synth.diagnostic;
      return false;
    }
    const ShortcutBindingFamilyInspection fam =
        InspectShortcutBindingFamily(synth.patched_yaml, target_kind);
    if (!fam.supported) {
      if (out_diag)
        *out_diag = fam.diagnostic;
      return false;
    }
    if (f.key == "key_binder/bindings") {
      if (out_has_direct)
        *out_has_direct = fam.has_direct_bindings;
      if (out_direct_items)
        *out_direct_items = fam.direct_items;
    } else {
      if (out_append_items)
        *out_append_items = fam.append_items;
    }
  }
  return true;
}

bool CaptureOriginalKeyBinderFragments(
    std::string_view original_utf8,
    ConfigTargetKind target_kind,
    const std::vector<std::string>& keys_to_capture,
    std::vector<ShortcutOriginalFragment>* out_fragments,
    std::string* out_diag) {
  if (!out_fragments)
    return false;
  out_fragments->clear();
  for (const auto& k : keys_to_capture) {
    if (!IsAllowedPatchKeyForFragment(k)) {
      if (out_diag)
        *out_diag = "Disallowed fragment capture key: " + k;
      return false;
    }
  }
  if (IsOnlyWhitespaceOrComments(original_utf8)) {
    for (const auto& k : keys_to_capture) {
      ShortcutOriginalFragment f;
      f.key = k;
      f.present = false;
      out_fragments->push_back(std::move(f));
    }
    return true;
  }
  std::string input(original_utf8);
  std::vector<weasel::SkinYamlEvent> events;
  weasel::SkinYamlNode root;
  weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
  std::string ydiag;
  if (!weasel::InspectYamlEvents(input, MakeStrictCustomLimits(), &events,
                                 &yerr, &ydiag) ||
      !weasel::ParseSkinYamlDocument(input, MakeStrictCustomLimits(), &root,
                                     &yerr, &ydiag) ||
      root.kind != weasel::SkinYamlNode::Kind::kMapping) {
    if (out_diag)
      *out_diag = ydiag.empty() ? "Cannot parse YAML to capture fragments"
                                : ydiag;
    return false;
  }
  const auto* patch = root.Find("patch");
  for (const auto& k : keys_to_capture) {
    ShortcutOriginalFragment f;
    f.key = k;
    f.present = false;
    if (patch && patch->kind == weasel::SkinYamlNode::Kind::kMapping) {
      const auto* vn = patch->Find(k);
      if (vn) {
        std::string slice;
        if (ExtractKeySlice(input, events, *patch, k, &slice,
                            /*include_trailing_inline_comment=*/true)) {
          const size_t ls = FindLineStartLocal(input, vn->span.start_byte);
          const size_t base_indent = vn->span.start_byte - ls;
          slice = DedentContinuationLines(slice, base_indent);
          std::string vdiag;
          if (!ValidateRestoredFragment(k, slice, target_kind, &vdiag)) {
            if (out_diag)
              *out_diag = vdiag;
            return false;
          }
          f.present = true;
          f.raw_b64 = EncodeShortcutFragment(slice);
        }
      }
    }
    out_fragments->push_back(std::move(f));
  }
  return true;
}

NestedPatchSubkeysInfo InspectExistingPatchSubkeys(
    std::string_view original_utf8,
    std::string_view parent_patch_key) {
  NestedPatchSubkeysInfo info;
  if (IsOnlyWhitespaceOrComments(original_utf8))
    return info;
  std::string input(original_utf8);
  std::vector<weasel::SkinYamlEvent> events;
  weasel::SkinYamlNode root;
  weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
  std::string ydiag;
  if (!weasel::InspectYamlEvents(input, MakeStrictCustomLimits(), &events,
                                 &yerr, &ydiag) ||
      !weasel::ParseSkinYamlDocument(input, MakeStrictCustomLimits(), &root,
                                     &yerr, &ydiag)) {
    info.valid = false;
    info.diagnostic = ydiag;
    return info;
  }
  if (root.kind != weasel::SkinYamlNode::Kind::kMapping)
    return info;
  const auto* patch = root.Find("patch");
  if (!patch || patch->kind != weasel::SkinYamlNode::Kind::kMapping)
    return info;

  const std::string parent_str(parent_patch_key);
  const std::string prefix = parent_str + "/";
  for (const auto& [k, v] : patch->map) {
    if (k == parent_str) {
      if (v.kind == weasel::SkinYamlNode::Kind::kMapping) {
        info.has_parent_map = true;
      } else {
        info.valid = false;
        info.diagnostic =
            "Existing patch entry '" + k + "' is not a mapping";
        return info;
      }
    } else if (k.rfind(prefix, 0) == 0) {
      std::string slice;
      ExtractKeySlice(input, events, *patch, k, &slice, false);
      info.flat_subkey_raw_values.emplace_back(k.substr(prefix.size()),
                                               std::move(slice));
    } else if (parent_str.size() > k.size() &&
               parent_str.rfind(k + "/", 0) == 0) {
      info.has_nested_ancestor = true;
    } else if (v.kind == weasel::SkinYamlNode::Kind::kMapping &&
               parent_str.rfind(k + "/", 0) == 0) {
      info.has_nested_ancestor = true;
    }
  }
  return info;
}

PatchResult PatchNestedMappingKeyLossless(
    std::string_view original_utf8,
    ConfigTargetKind target_kind,
    std::string_view parent_patch_key,
    const std::vector<std::pair<std::string, std::string>>& updates,
    const std::vector<std::string>& removals,
    RimeApi* rime) {
  const std::string parent_str(parent_patch_key);
  const std::string prefix = parent_str + "/";
  const NestedPatchSubkeysInfo info =
      InspectExistingPatchSubkeys(original_utf8, parent_patch_key);
  if (!info.valid) {
    PatchResult err;
    err.status = PatchStatus::kUnsupportedYaml;
    err.diagnostic = info.diagnostic;
    return err;
  }
  if (info.has_nested_ancestor) {
    PatchResult err;
    err.status = PatchStatus::kUnsupportedYaml;
    err.diagnostic =
        "Existing nested ancestor mapping overlaps " + parent_str;
    return err;
  }
  if (info.has_parent_map && !info.flat_subkey_raw_values.empty()) {
    PatchResult err;
    err.status = PatchStatus::kUnsupportedYaml;
    err.diagnostic = "Conflicting parent map and flat subkeys for " + parent_str;
    return err;
  }

  // Case 1: Parent mapping already exists under patch: -> edit children in-place!
  if (info.has_parent_map) {
    std::string out(original_utf8);
    const std::string eol = DetectYamlEol(out);
    std::vector<weasel::SkinYamlEvent> events;
    weasel::SkinYamlNode root;
    weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
    std::string ydiag;
    if (!weasel::InspectYamlEvents(out, MakeStrictCustomLimits(), &events,
                                   &yerr, &ydiag) ||
        !weasel::ParseSkinYamlDocument(out, MakeStrictCustomLimits(), &root,
                                       &yerr, &ydiag) ||
        root.kind != weasel::SkinYamlNode::Kind::kMapping) {
      PatchResult err;
      err.status = PatchStatus::kUnsupportedYaml;
      err.diagnostic = ydiag;
      return err;
    }
    const auto* patch = root.Find("patch");
    const auto* map_node = patch ? patch->Find(parent_str) : nullptr;
    if (!patch || !map_node ||
        map_node->kind != weasel::SkinYamlNode::Kind::kMapping) {
      PatchResult err;
      err.status = PatchStatus::kUnsupportedYaml;
      err.diagnostic = "Expected mapping under " + parent_str;
      return err;
    }

    std::vector<YamlMappingEntrySpan> entries;
    if (!ExtractYamlMappingEntrySpans(events, *map_node, &entries)) {
      PatchResult err;
      err.status = PatchStatus::kUnsupportedYaml;
      err.diagnostic = "Cannot align mapping spans for " + parent_str;
      return err;
    }

    std::set<std::string> rem_set(removals.begin(), removals.end());
    std::map<std::string, std::string> upd_map(updates.begin(), updates.end());
    std::map<std::string, std::string> updated_existing;
    std::set<size_t> removed_idx;
    std::vector<YamlTextEdit> edits;

    for (size_t i = 0; i < entries.size(); ++i) {
      const auto& e = entries[i];
      if (rem_set.count(e.key) > 0 && upd_map.count(e.key) == 0) {
        removed_idx.insert(i);
      } else if (auto it = upd_map.find(e.key); it != upd_map.end()) {
        // R2-P2-02: Remember updated value so flow-mapping rebuild emits edits.
        updated_existing[e.key] = it->second;
        if (e.value_node &&
            e.value_node->kind == weasel::SkinYamlNode::Kind::kScalar &&
            e.value_node->scalar != it->second) {
          edits.push_back(YamlTextEdit{e.value_span.start_byte,
                                       e.value_span.end_byte,
                                       SafeYamlScalar(it->second)});
        } else if (e.value_node &&
                   e.value_node->kind != weasel::SkinYamlNode::Kind::kScalar) {
          const size_t end_b =
              FindYamlNodeLastContentEndByte(events, *e.value_node);
          edits.push_back(YamlTextEdit{e.value_span.start_byte, end_b,
                                       SafeYamlScalar(it->second)});
        }
        upd_map.erase(it);
      }
    }

    // Apply removals (block or flow).
    if (!removed_idx.empty()) {
      if (map_node->is_flow) {
        std::string rebuilt = "{";
        bool first = true;
        for (size_t i = 0; i < entries.size(); ++i) {
          if (removed_idx.count(i) > 0)
            continue;
          if (!first)
            rebuilt += ", ";
          if (auto uit = updated_existing.find(entries[i].key);
              uit != updated_existing.end()) {
            rebuilt += SafeYamlScalar(entries[i].key) + ": " +
                       SafeYamlScalar(uit->second);
          } else {
            const size_t ks = entries[i].key_span.start_byte;
            const size_t ve =
                entries[i].value_node
                    ? FindYamlNodeLastContentEndByte(events,
                                                     *entries[i].value_node)
                    : entries[i].value_span.end_byte;
            rebuilt.append(out.data() + ks, ve - ks);
          }
          first = false;
        }
        for (const auto& [k, v] : upd_map) {
          if (!first)
            rebuilt += ", ";
          rebuilt += SafeYamlScalar(k) + ": " + SafeYamlScalar(v);
          first = false;
        }
        rebuilt += "}";
        edits.clear();
        edits.push_back(
            YamlTextEdit{map_node->span.start_byte, map_node->span.end_byte,
                         rebuilt});
        upd_map.clear();
      } else {
        for (size_t idx : removed_idx) {
          size_t es = 0, ee = 0;
          if (!ComputeYamlBlockEntryEraseSpan(out, events, entries[idx], &es,
                                              &ee)) {
            PatchResult err;
            err.status = PatchStatus::kUnsupportedYaml;
            err.diagnostic = "Cannot remove entry inside " + parent_str;
            return err;
          }
          edits.push_back(YamlTextEdit{es, ee, ""});
        }
      }
    }

    // Append new keys to existing mapping.
    if (!upd_map.empty()) {
      if (map_node->is_flow) {
        const size_t close_pos = map_node->span.end_byte - 1u;
        std::string ins;
        if (entries.size() > removed_idx.size())
          ins += ", ";
        bool first = true;
        for (const auto& [k, v] : upd_map) {
          if (!first)
            ins += ", ";
          ins += SafeYamlScalar(k) + ": " + SafeYamlScalar(v);
          first = false;
        }
        edits.push_back(YamlTextEdit{close_pos, close_pos, ins});
      } else {
        size_t indent_len = 4u;
        if (!entries.empty()) {
          const size_t ls = FindLineStartLocal(out, entries[0].key_span.start_byte);
          indent_len = entries[0].key_span.start_byte - ls;
        } else {
          std::vector<YamlMappingEntrySpan> patch_entries;
          if (ExtractYamlMappingEntrySpans(events, *patch, &patch_entries)) {
            for (const auto& pe : patch_entries) {
              if (pe.key == parent_str) {
                const size_t ls = FindLineStartLocal(out, pe.key_span.start_byte);
                indent_len = (pe.key_span.start_byte - ls) + 2u;
                break;
              }
            }
          }
        }
        const std::string pad(indent_len, ' ');
        const size_t last_b = FindYamlNodeLastContentEndByte(events, *map_node);
        bool had_nl = false;
        const size_t ins_pos = AdvanceLineEndLocal(out, last_b, &had_nl);
        std::string block;
        if (!had_nl && ins_pos > 0)
          block += eol;
        for (const auto& [k, v] : upd_map) {
          block += pad + SafeYamlScalar(k) + ": " + SafeYamlScalar(v) + eol;
        }
        edits.push_back(YamlTextEdit{ins_pos, ins_pos, block});
      }
    }

    if (!edits.empty()) {
      std::string ed_diag;
      if (!ApplyDescendingYamlEdits(&out, std::move(edits), &ed_diag)) {
        PatchResult err;
        err.status = PatchStatus::kUnsupportedYaml;
        err.diagnostic = ed_diag;
        return err;
      }
    }
    const auto val = ValidateCustomYaml(out, target_kind, rime);
    if (!val.ok) {
      PatchResult err;
      err.status = (val.code == "unsupported_yaml")
                       ? PatchStatus::kUnsupportedYaml
                       : PatchStatus::kValidationFailed;
      err.diagnostic = val.diagnostic;
      return err;
    }
    PatchResult res;
    res.changed = (out != original_utf8);
    res.status = res.changed ? PatchStatus::kOk : PatchStatus::kUnchanged;
    res.patched_yaml = std::move(out);
    return res;
  }

  // Case 2: No parent mapping exists -> only remove flat subkeys that actually
  // exist (preserving unknown flat subkeys inside the newly built map!).
  std::vector<PatchOp> remove_stage;
  std::map<std::string, std::string> combined_raw;
  std::set<std::string> rem_set(removals.begin(), removals.end());
  for (const auto& [sk, raw_val] : info.flat_subkey_raw_values) {
    remove_stage.push_back(PatchOp::RemovePatchKey(prefix + sk));
    if (rem_set.count(sk) == 0) {
      combined_raw[sk] = raw_val;
    }
  }
  for (const auto& [k, v] : updates) {
    combined_raw[k] = SafeYamlScalar(v);
  }
  std::vector<PatchOp> set_stage;
  if (!combined_raw.empty()) {
    std::string raw_map;
    bool first = true;
    for (const auto& [k, rv] : combined_raw) {
      if (!first)
        raw_map.push_back('\n');
      raw_map += SafeYamlScalar(k) + ": " + rv;
      first = false;
    }
    set_stage.push_back(PatchOp::SetPatchRawYaml(parent_str, raw_map));
  }
  return ApplyStagedCustomYamlOps(original_utf8, target_kind, remove_stage,
                                  set_stage, rime);
}

}  // namespace hare
