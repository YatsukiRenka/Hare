// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "CustomYamlPatch.h"

#include "SymbolSettings.h"

#ifndef YAML_DECLARE_STATIC
#define YAML_DECLARE_STATIC
#endif
#include "../third_party/libyaml/include/yaml.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>
#include <utility>

namespace hare {

namespace {

weasel::SkinYamlLimits MakeCustomYamlLimits() {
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

std::string DetectEol(std::string_view text) {
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\n') {
      if (i > 0 && text[i - 1] == '\r')
        return "\r\n";
      return "\n";
    }
  }
  return "\r\n";
}

size_t Utf8BomLength(std::string_view text) {
  if (text.size() >= 3u &&
      static_cast<unsigned char>(text[0]) == 0xEFu &&
      static_cast<unsigned char>(text[1]) == 0xBBu &&
      static_cast<unsigned char>(text[2]) == 0xBFu) {
    return 3u;
  }
  return 0u;
}

std::string NormalizeEols(std::string_view text, const std::string& eol) {
  std::string out;
  out.reserve(text.size() + 16u);
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\r') {
      if (i + 1 < text.size() && text[i + 1] == '\n') {
        ++i;
      }
      out.append(eol);
    } else if (text[i] == '\n') {
      out.append(eol);
    } else {
      out.push_back(text[i]);
    }
  }
  return out;
}

std::string IndentMultiline(std::string_view raw,
                            const std::string& indent,
                            const std::string& eol) {
  const std::string normalized = NormalizeEols(raw, eol);
  std::string out;
  out.reserve(normalized.size() + 32u);
  size_t pos = 0;
  bool first = true;
  while (pos < normalized.size()) {
    const size_t nl = normalized.find(eol, pos);
    const size_t end = (nl == std::string::npos) ? normalized.size() : nl;
    const std::string_view line(normalized.data() + pos, end - pos);
    if (!first)
      out.append(eol);
    if (!line.empty()) {
      out.append(indent);
      out.append(line.data(), line.size());
    }
    first = false;
    if (nl == std::string::npos)
      break;
    pos = nl + eol.size();
  }
  return out;
}

// Probes libyaml parser mark directly so syntax errors carry exact 1-based
// line/column diagnostics without modifying RimeWithWeasel/SkinYaml.cpp.
void ProbeLibYamlErrorMark(std::string_view bytes,
                           size_t* out_line,
                           size_t* out_column,
                           std::string* out_problem) {
  if (out_line)
    *out_line = 0;
  if (out_column)
    *out_column = 0;
  if (out_problem)
    out_problem->clear();

  const size_t bom = Utf8BomLength(bytes);
  const unsigned char* data =
      reinterpret_cast<const unsigned char*>(bytes.data() + bom);
  const size_t len = bytes.size() - bom;

  yaml_parser_t parser;
  if (!yaml_parser_initialize(&parser))
    return;
  yaml_parser_set_encoding(&parser, YAML_UTF8_ENCODING);
  yaml_parser_set_input_string(&parser, data, len);

  yaml_event_t event;
  for (;;) {
    if (!yaml_parser_parse(&parser, &event)) {
      if (out_line)
        *out_line = parser.problem_mark.line + 1u;
      if (out_column)
        *out_column = parser.problem_mark.column + 1u;
      if (out_problem && parser.problem)
        *out_problem = parser.problem;
      break;
    }
    const bool done = (event.type == YAML_STREAM_END_EVENT);
    yaml_event_delete(&event);
    if (done)
      break;
  }
  yaml_parser_delete(&parser);
}

bool ValidateWithLibrime(std::string_view yaml_utf8,
                         RimeApi* rime,
                         std::string* out_diag) {
  if (!rime)
    return true;
  if (!RIME_PROVIDED(rime, config_init) ||
      !RIME_PROVIDED(rime, config_load_string) ||
      !RIME_PROVIDED(rime, config_close)) {
    return true;
  }
  RimeConfig cfg = {nullptr};
  if (!rime->config_init(&cfg)) {
    if (out_diag)
      *out_diag = "rime->config_init failed";
    return false;
  }
  std::string body(yaml_utf8.substr(Utf8BomLength(yaml_utf8)));
  const Bool loaded = rime->config_load_string(&cfg, body.c_str());
  rime->config_close(&cfg);
  if (!loaded) {
    if (out_diag)
      *out_diag = "librime rejected the proposed custom YAML";
    return false;
  }
  return true;
}

std::vector<std::string> SplitSlashPath(std::string_view path) {
  std::vector<std::string> segs;
  size_t pos = 0;
  while (pos <= path.size()) {
    const size_t slash = path.find('/', pos);
    if (slash == std::string_view::npos) {
      segs.emplace_back(path.substr(pos));
      break;
    }
    segs.emplace_back(path.substr(pos, slash - pos));
    pos = slash + 1u;
  }
  return segs;
}

// Returns true if two slash-separated paths have an ancestor/descendant
// relationship (excluding exact equality) OR if a nested mapping key collides
// with a slash-key prefix.
bool SlashPathsOverlap(std::string_view a, std::string_view b) {
  if (a == b)
    return false;
  const auto sa = SplitSlashPath(a);
  const auto sb = SplitSlashPath(b);
  if (sa.empty() || sb.empty())
    return false;
  const size_t min_n = (std::min)(sa.size(), sb.size());
  for (size_t i = 0; i < min_n; ++i) {
    if (sa[i] != sb[i])
      return false;
  }
  return true;
}

// Checks whether a nested mapping entry `existing_key: existing_val` under
// `patch:` overlaps a target slash path `target_key`.
bool MappingEntryOverlapsPath(const std::string& existing_key,
                              const weasel::SkinYamlNode& existing_val,
                              const std::string& target_key) {
  if (existing_key == target_key)
    return false;
  if (SlashPathsOverlap(existing_key, target_key))
    return true;
  // Also inspect nested mapping keys recursively (e.g. `engine: { filters: ... }`).
  if (existing_val.kind == weasel::SkinYamlNode::Kind::kMapping) {
    const auto tsegs = SplitSlashPath(target_key);
    const auto esegs = SplitSlashPath(existing_key);
    if (esegs.size() < tsegs.size()) {
      bool prefix = true;
      for (size_t i = 0; i < esegs.size(); ++i) {
        if (esegs[i] != tsegs[i]) {
          prefix = false;
          break;
        }
      }
      if (prefix) {
        return true;
      }
    }
  }
  return false;
}

struct MappingEntrySpan {
  std::string key;
  weasel::SkinYamlSpan key_span;
  weasel::SkinYamlSpan value_span;
  const weasel::SkinYamlNode* value_node = nullptr;
};

// Extracts exact key/value spans for direct children of `mapping_node`.
bool ExtractMappingEntrySpans(const std::vector<weasel::SkinYamlEvent>& events,
                              const weasel::SkinYamlNode& mapping_node,
                              std::vector<MappingEntrySpan>* out_entries) {
  out_entries->clear();
  if (mapping_node.kind != weasel::SkinYamlNode::Kind::kMapping)
    return false;

  for (size_t i = 0; i < events.size(); ++i) {
    if (events[i].kind != weasel::SkinYamlEventKind::kMappingStart ||
        events[i].span.start_byte != mapping_node.span.start_byte) {
      continue;
    }

    int depth = 0;
    bool expect_key = true;
    size_t child_idx = 0;
    MappingEntrySpan cur;

    for (size_t j = i + 1; j < events.size(); ++j) {
      const auto k = events[j].kind;
      if (depth == 0 && k == weasel::SkinYamlEventKind::kMappingEnd) {
        return out_entries->size() == mapping_node.map.size();
      }
      if (depth == 0) {
        if (expect_key) {
          if (child_idx >= mapping_node.map.size())
            return false;
          cur = MappingEntrySpan{};
          cur.key = mapping_node.map[child_idx].first;
          cur.key_span = events[j].span;
          cur.value_node = &mapping_node.map[child_idx].second;
          cur.value_span = cur.value_node->span;
          expect_key = false;
        } else {
          if (k == weasel::SkinYamlEventKind::kMappingStart ||
              k == weasel::SkinYamlEventKind::kSequenceStart) {
            ++depth;
          } else {
            out_entries->push_back(cur);
            ++child_idx;
            expect_key = true;
          }
        }
      } else {
        if (k == weasel::SkinYamlEventKind::kMappingStart ||
            k == weasel::SkinYamlEventKind::kSequenceStart) {
          ++depth;
        } else if (k == weasel::SkinYamlEventKind::kMappingEnd ||
                   k == weasel::SkinYamlEventKind::kSequenceEnd) {
          --depth;
          if (depth == 0) {
            out_entries->push_back(cur);
            ++child_idx;
            expect_key = true;
          }
        }
      }
    }
  }
  return false;
}

size_t FindLineStart(std::string_view text, size_t pos) {
  const size_t bom = Utf8BomLength(text);
  size_t p = (std::min)(pos, text.size());
  while (p > bom && text[p - 1] != '\n') {
    --p;
  }
  return p;
}

size_t AdvancePastLineEnd(std::string_view text, size_t pos, bool* had_nl) {
  if (had_nl)
    *had_nl = false;
  size_t p = (std::min)(pos, text.size());
  while (p < text.size() && text[p] != '\n') {
    ++p;
  }
  if (p < text.size() && text[p] == '\n') {
    if (had_nl)
      *had_nl = true;
    ++p;
  }
  return p;
}

// Never insert new entries inside a preceding Stage 8 managed comment block:
// if the next line at `pos` is `# hare:symbols:end`, advance past it.
size_t AdvancePastTrailingManagedEndMarker(std::string_view text,
                                           size_t pos,
                                           bool* had_nl) {
  while (pos < text.size()) {
    size_t p = pos;
    while (p < text.size() && (text[p] == ' ' || text[p] == '\t')) {
      ++p;
    }
    size_t line_end = p;
    while (line_end < text.size() && text[line_end] != '\n' &&
           text[line_end] != '\r') {
      ++line_end;
    }
    size_t trim_end = line_end;
    while (trim_end > p &&
           (text[trim_end - 1] == ' ' || text[trim_end - 1] == '\t')) {
      --trim_end;
    }
    const std::string_view trimmed(text.data() + p, trim_end - p);
    if (trimmed == "# hare:symbols:end") {
      pos = AdvancePastLineEnd(text, line_end, had_nl);
      continue;
    }
    break;
  }
  return pos;
}

std::string DetectIndentAtByte(std::string_view text, size_t pos) {
  const size_t ls = FindLineStart(text, pos);
  size_t p = ls;
  while (p < text.size() && (text[p] == ' ' || text[p] == '\t')) {
    ++p;
  }
  return std::string(text.substr(ls, p - ls));
}

size_t NodeLastContentEndByte(
    const std::vector<weasel::SkinYamlEvent>& events,
    const weasel::SkinYamlNode& node) {
  if (node.kind != weasel::SkinYamlNode::Kind::kMapping &&
      node.kind != weasel::SkinYamlNode::Kind::kSequence) {
    return node.span.end_byte;
  }
  const auto start_kind = (node.kind == weasel::SkinYamlNode::Kind::kMapping)
                              ? weasel::SkinYamlEventKind::kMappingStart
                              : weasel::SkinYamlEventKind::kSequenceStart;
  for (size_t i = 0; i < events.size(); ++i) {
    if (events[i].kind != start_kind ||
        events[i].span.start_byte != node.span.start_byte) {
      continue;
    }
    int depth = 1;
    size_t last_end = (events[i].span.end_byte > events[i].span.start_byte)
                          ? events[i].span.end_byte
                          : node.span.start_byte;
    for (size_t j = i + 1; j < events.size(); ++j) {
      const auto k = events[j].kind;
      const bool has_real_span =
          (events[j].span.end_byte > events[j].span.start_byte);
      if (k == weasel::SkinYamlEventKind::kMappingStart ||
          k == weasel::SkinYamlEventKind::kSequenceStart) {
        ++depth;
        if (has_real_span && events[j].span.end_byte > last_end)
          last_end = events[j].span.end_byte;
      } else if (k == weasel::SkinYamlEventKind::kMappingEnd ||
                 k == weasel::SkinYamlEventKind::kSequenceEnd) {
        --depth;
        if (has_real_span && events[j].span.end_byte > last_end)
          last_end = events[j].span.end_byte;
        if (depth == 0) {
          return last_end;
        }
      } else if (k == weasel::SkinYamlEventKind::kScalar) {
        if (has_real_span && events[j].span.end_byte > last_end)
          last_end = events[j].span.end_byte;
      }
    }
  }
  return node.span.end_byte;
}

size_t BlockMappingLastContentEndByte(
    const std::vector<weasel::SkinYamlEvent>& events,
    const weasel::SkinYamlNode& mapping) {
  return NodeLastContentEndByte(events, mapping);
}

size_t FindColonAfterKey(std::string_view text, size_t key_end) {
  size_t p = (std::min)(key_end, text.size());
  while (p < text.size() && text[p] != ':' && text[p] != '\r' &&
         text[p] != '\n') {
    ++p;
  }
  return (p < text.size() && text[p] == ':') ? p : std::string::npos;
}

// Formats the RHS value of a PatchOp.
bool LooksLikeBlockMappingRawYaml(std::string_view raw) {
  size_t pos = 0;
  while (pos < raw.size() && (raw[pos] == ' ' || raw[pos] == '\t'))
    ++pos;
  if (pos >= raw.size())
    return false;
  const char first = raw[pos];
  if (first == '{' || first == '[' || first == '"' || first == '\'')
    return false;
  const std::string_view tail = raw.substr(pos);
  return tail.find(": ") != std::string_view::npos ||
         tail.find(":\t") != std::string_view::npos || tail.back() == ':';
}

std::string FormatPatchValueInlineOrBlock(const PatchOp& op,
                                          const std::string& child_indent,
                                          const std::string& eol,
                                          bool is_flow,
                                          bool* out_is_multiline) {
  if (out_is_multiline)
    *out_is_multiline = false;
  switch (op.value_kind) {
    case PatchValueKind::kNull:
      return "null";
    case PatchValueKind::kBool:
      return op.bool_value ? "true" : "false";
    case PatchValueKind::kInt:
      return std::to_string(op.int_value);
    case PatchValueKind::kString:
      return FormatYamlDoubleQuoted(op.value);
    case PatchValueKind::kRawYaml: {
      const bool has_nl = op.value.find('\n') != std::string::npos ||
                          op.value.find('\r') != std::string::npos;
      const bool starts_block_seq =
          !op.value.empty() && op.value[0] == '-' &&
          (op.value.size() == 1u || op.value[1] == ' ' || op.value[1] == '\t');
      const bool starts_block_map = LooksLikeBlockMappingRawYaml(op.value);
      if ((!has_nl && !starts_block_seq && !starts_block_map) || is_flow) {
        return NormalizeEols(op.value, eol);
      }
      if (out_is_multiline)
        *out_is_multiline = true;
      return IndentMultiline(op.value, child_indent, eol);
    }
  }
  return "null";
}

bool KeyNeedsQuoting(std::string_view key) {
  if (key.empty())
    return true;
  if (key.find('/') != std::string_view::npos ||
      key.find('@') != std::string_view::npos ||
      key.find(' ') != std::string_view::npos ||
      key.find(':') != std::string_view::npos) {
    return true;
  }
  for (unsigned char c : key) {
    const bool simple = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-';
    if (!simple)
      return true;
  }
  return false;
}

std::string FormatKeyToken(std::string_view key) {
  return KeyNeedsQuoting(key) ? FormatYamlDoubleQuoted(key) : std::string(key);
}

std::string FormatBlockMappingEntry(const PatchOp& op,
                                    const std::string& entry_indent,
                                    const std::string& eol) {
  bool multiline = false;
  const std::string val = FormatPatchValueInlineOrBlock(
      op, entry_indent + "  ", eol, /*is_flow=*/false, &multiline);
  std::string out = entry_indent + FormatKeyToken(op.key) + ":";
  if (multiline) {
    out += eol + val + eol;
  } else {
    out += " " + val + eol;
  }
  return out;
}

std::string FormatFlowMappingEntry(const PatchOp& op, const std::string& eol) {
  bool multiline = false;
  const std::string val =
      FormatPatchValueInlineOrBlock(op, "", eol, /*is_flow=*/true, &multiline);
  return FormatKeyToken(op.key) + ": " + val;
}

struct TextEdit {
  size_t start = 0;
  size_t end = 0;
  std::string replacement;
};

bool ApplyDescendingEdits(std::string* text,
                          std::vector<TextEdit> edits,
                          std::string* out_diag) {
  if (!text)
    return false;
  std::sort(edits.begin(), edits.end(), [](const TextEdit& a, const TextEdit& b) {
    if (a.start != b.start)
      return a.start > b.start;
    return a.end > b.end;
  });
  for (size_t i = 0; i + 1 < edits.size(); ++i) {
    // Since sorted descending by start: edits[i].start >= edits[i+1].start.
    // Overlap occurs if edits[i+1].end > edits[i].start.
    if (edits[i + 1].end > edits[i].start) {
      if (out_diag)
        *out_diag = "Overlapping YAML source edit spans";
      return false;
    }
  }
  for (const auto& ed : edits) {
    if (ed.start > ed.end || ed.end > text->size()) {
      if (out_diag)
        *out_diag = "Out-of-bounds YAML source edit span";
      return false;
    }
    text->replace(ed.start, ed.end - ed.start, ed.replacement);
  }
  return true;
}

// Computes exact byte range to erase for a block mapping entry (including its
// line indentation and trailing newline, while preserving any following line
// comments or document-end markers).
bool ComputeBlockEntryEraseSpan(
    std::string_view text,
    const std::vector<weasel::SkinYamlEvent>& events,
    const MappingEntrySpan& entry,
    size_t* out_start,
    size_t* out_end) {
  const size_t ls = FindLineStart(text, entry.key_span.start_byte);
  // Only erase whole line if there is nothing before key on its line except ws.
  for (size_t p = ls; p < entry.key_span.start_byte; ++p) {
    if (text[p] != ' ' && text[p] != '\t')
      return false;
  }
  size_t val_end = entry.key_span.end_byte;
  if (entry.value_node) {
    const size_t content_end = NodeLastContentEndByte(events, *entry.value_node);
    if (content_end > val_end)
      val_end = content_end;
  } else if (entry.value_span.end_byte > val_end) {
    val_end = entry.value_span.end_byte;
  }
  bool had_nl = false;
  size_t le = AdvancePastLineEnd(text, val_end, &had_nl);
  if (val_end > ls && val_end <= text.size() &&
      (text[val_end - 1] == '\n' || text[val_end - 1] == '\r')) {
    le = val_end;
  }
  *out_start = ls;
  *out_end = le;
  return *out_start <= *out_end && *out_end <= text.size();
}

// Computes exact byte range to erase for a flow mapping entry (handling leading
// or trailing comma cleanly).
bool ComputeFlowEntryEraseSpan(std::string_view text,
                               const weasel::SkinYamlNode& parent_flow,
                               const std::vector<MappingEntrySpan>& entries,
                               size_t entry_idx,
                               size_t* out_start,
                               size_t* out_end) {
  if (entry_idx >= entries.size())
    return false;
  const auto& entry = entries[entry_idx];
  size_t s = entry.key_span.start_byte;
  size_t e = (entry.value_span.end_byte > entry.key_span.end_byte)
                 ? entry.value_span.end_byte
                 : entry.key_span.end_byte;

  // Prefer consuming a following comma if present, else a preceding comma.
  size_t fwd = e;
  while (fwd < parent_flow.span.end_byte &&
         (text[fwd] == ' ' || text[fwd] == '\t' || text[fwd] == '\r' ||
          text[fwd] == '\n')) {
    ++fwd;
  }
  if (fwd < parent_flow.span.end_byte && text[fwd] == ',') {
    e = fwd + 1u;
    while (e < parent_flow.span.end_byte &&
           (text[e] == ' ' || text[e] == '\t')) {
      ++e;
    }
  } else {
    size_t back = s;
    while (back > parent_flow.span.start_byte &&
           (text[back - 1] == ' ' || text[back - 1] == '\t' ||
            text[back - 1] == '\r' || text[back - 1] == '\n')) {
      --back;
    }
    if (back > parent_flow.span.start_byte && text[back - 1] == ',') {
      s = back - 1u;
    }
  }

  *out_start = s;
  *out_end = e;
  return *out_start <= *out_end && *out_end <= text.size();
}

bool VerifyPostConditions(std::string_view patched_utf8,
                          const PatchPlan& plan,
                          std::string* out_diag) {
  weasel::SkinYamlNode root;
  weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
  std::string ydetail;
  const bool parsed = weasel::ParseSkinYamlDocument(
      std::string(patched_utf8), MakeCustomYamlLimits(), &root, &yerr, &ydetail);
  const bool is_empty = (!parsed && yerr == weasel::SkinYamlError::kEmptyDocument) ||
                        (parsed && root.kind == weasel::SkinYamlNode::Kind::kNull);
  if (!parsed && !is_empty) {
    if (out_diag)
      *out_diag = "Reparse after patch failed: " + ydetail;
    return false;
  }
  const weasel::SkinYamlNode* patch =
      (!is_empty && root.kind == weasel::SkinYamlNode::Kind::kMapping)
          ? root.Find("patch")
          : nullptr;

  for (const auto& op : plan.ops) {
    if (op.kind == PatchOpKind::kSetPatchValue) {
      if (!patch || patch->kind != weasel::SkinYamlNode::Kind::kMapping) {
        if (out_diag)
          *out_diag = "Post-condition failed: patch mapping missing";
        return false;
      }
      const weasel::SkinYamlNode* node = patch->Find(op.key);
      if (!node) {
        if (out_diag)
          *out_diag = "Post-condition failed: missing patch key " + op.key;
        return false;
      }
      if (op.value_kind == PatchValueKind::kNull) {
        if (node->kind != weasel::SkinYamlNode::Kind::kNull) {
          if (out_diag)
            *out_diag = "Post-condition failed: expected null for " + op.key;
          return false;
        }
      } else if (op.value_kind == PatchValueKind::kBool) {
        const std::string expected = op.bool_value ? "true" : "false";
        if (node->kind != weasel::SkinYamlNode::Kind::kScalar ||
            node->scalar != expected) {
          if (out_diag)
            *out_diag = "Post-condition failed: bool mismatch for " + op.key;
          return false;
        }
      } else if (op.value_kind == PatchValueKind::kInt) {
        if (node->kind != weasel::SkinYamlNode::Kind::kScalar ||
            node->scalar != std::to_string(op.int_value)) {
          if (out_diag)
            *out_diag = "Post-condition failed: int mismatch for " + op.key;
          return false;
        }
      } else if (op.value_kind == PatchValueKind::kString) {
        if (node->kind != weasel::SkinYamlNode::Kind::kScalar ||
            node->scalar != op.value) {
          if (out_diag)
            *out_diag = "Post-condition failed: string mismatch for " + op.key;
          return false;
        }
      }
    } else if (op.kind == PatchOpKind::kRemovePatchKey) {
      if (patch && patch->kind == weasel::SkinYamlNode::Kind::kMapping &&
          patch->Find(op.key) != nullptr) {
        if (out_diag)
          *out_diag = "Post-condition failed: removed patch key still present: " +
                      op.key;
        return false;
      }
    } else if (op.kind == PatchOpKind::kSetTopLevelRawYaml) {
      if (is_empty || root.kind != weasel::SkinYamlNode::Kind::kMapping ||
          root.Find(op.key) == nullptr) {
        if (out_diag)
          *out_diag = "Post-condition failed: missing top-level key " + op.key;
        return false;
      }
    } else if (op.kind == PatchOpKind::kRemoveTopLevelKey) {
      if (!is_empty && root.kind == weasel::SkinYamlNode::Kind::kMapping &&
          root.Find(op.key) != nullptr) {
        if (out_diag)
          *out_diag =
              "Post-condition failed: removed top-level key still present: " +
              op.key;
        return false;
      }
    }
  }
  return true;
}

}  // namespace

std::string CanonicalizeConfigTargetSchemaId(std::string_view schema_id) {
  std::string out;
  out.reserve(schema_id.size());
  for (unsigned char c : schema_id) {
    if (c >= 'A' && c <= 'Z')
      out.push_back(static_cast<char>(c - 'A' + 'a'));
    else
      out.push_back(static_cast<char>(c));
  }
  return out;
}

ConfigTarget CanonicalizeConfigTarget(const ConfigTarget& target) {
  ConfigTarget c;
  c.kind = target.kind;
  if (target.kind == ConfigTargetKind::kSchema) {
    c.schema_id = CanonicalizeConfigTargetSchemaId(target.schema_id);
  }
  return c;
}

bool IsAllowedConfigTarget(const ConfigTarget& target) {
  switch (target.kind) {
    case ConfigTargetKind::kDefault:
    case ConfigTargetKind::kWeasel:
      return target.schema_id.empty();
    case ConfigTargetKind::kSchema: {
      if (!IsValidSchemaId(target.schema_id))
        return false;
      const std::string lower =
          CanonicalizeConfigTargetSchemaId(target.schema_id);
      if (lower == "default" || lower == "weasel")
        return false;
      return true;
    }
  }
  return false;
}

std::string ConfigTargetFilename(const ConfigTarget& target) {
  if (!IsAllowedConfigTarget(target))
    return {};
  switch (target.kind) {
    case ConfigTargetKind::kDefault:
      return "default.custom.yaml";
    case ConfigTargetKind::kWeasel:
      return "weasel.custom.yaml";
    case ConfigTargetKind::kSchema:
      return target.schema_id + ".custom.yaml";
  }
  return {};
}

std::filesystem::path ResolveConfigTargetPath(
    const std::filesystem::path& user_dir,
    const ConfigTarget& target) {
  if (user_dir.empty() || !IsAllowedConfigTarget(target))
    return {};
  const std::string filename = ConfigTargetFilename(target);
  if (filename.empty())
    return {};
  std::wstring wname;
  wname.reserve(filename.size());
  for (unsigned char c : filename) {
    wname.push_back(static_cast<wchar_t>(c));
  }
  return user_dir / wname;
}

std::string FormatYamlDoubleQuoted(std::string_view value) {
  std::string out;
  out.reserve(value.size() + 2u);
  out.push_back('"');
  for (unsigned char c : value) {
    if (c == '\\') {
      out += "\\\\";
    } else if (c == '"') {
      out += "\\\"";
    } else if (c == '\n') {
      out += "\\n";
    } else if (c == '\r') {
      out += "\\r";
    } else if (c == '\t') {
      out += "\\t";
    } else if (c < 0x20u) {
      char buf[8] = {};
      std::snprintf(buf, sizeof(buf), "\\x%02x", static_cast<unsigned>(c));
      out += buf;
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
  out.push_back('"');
  return out;
}

CustomYamlValidationResult ValidateCustomYaml(std::string_view bytes,
                                              ConfigTargetKind /*target_kind*/,
                                              RimeApi* rime) {
  CustomYamlValidationResult res;
  if (bytes.size() > kCustomYamlMaxBytes) {
    res.code = "validation_failed";
    res.diagnostic = "Custom YAML exceeds 256 KiB limit";
    return res;
  }

  std::string input(bytes);
  std::vector<weasel::SkinYamlEvent> events;
  weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
  std::string ydetail;
  if (!weasel::InspectYamlEvents(input, MakeCustomYamlLimits(), &events, &yerr,
                                 &ydetail)) {
    if (yerr == weasel::SkinYamlError::kParseError) {
      res.code = "validation_failed";
      std::string problem;
      ProbeLibYamlErrorMark(bytes, &res.line, &res.column, &problem);
      res.diagnostic = !problem.empty() ? problem : ydetail;
    } else if (yerr == weasel::SkinYamlError::kInvalidUtf8 ||
               yerr == weasel::SkinYamlError::kTooLarge ||
               yerr == weasel::SkinYamlError::kMaxDepthExceeded ||
               yerr == weasel::SkinYamlError::kMaxScalarsExceeded ||
               yerr == weasel::SkinYamlError::kMultipleDocuments) {
      res.code = "validation_failed";
      res.diagnostic = ydetail;
    } else {
      res.code = "unsupported_yaml";
      res.diagnostic = ydetail;
    }
    return res;
  }

  int total_scalars = 0;
  for (const auto& ev : events) {
    if (ev.kind == weasel::SkinYamlEventKind::kScalar) {
      if (++total_scalars > kCustomYamlMaxScalars) {
        res.code = "validation_failed";
        res.diagnostic = "Custom YAML exceeds 4096 scalar limit";
        return res;
      }
    }
  }

  weasel::SkinYamlNode root;
  const bool parsed = weasel::ParseSkinYamlDocument(
      input, MakeCustomYamlLimits(), &root, &yerr, &ydetail);

  if (!parsed && yerr == weasel::SkinYamlError::kEmptyDocument) {
    // Empty or comments-only custom.yaml is valid.
    res.ok = true;
    res.code = "ok";
    return res;
  }

  if (!parsed) {
    if (yerr == weasel::SkinYamlError::kParseError) {
      res.code = "validation_failed";
      std::string problem;
      ProbeLibYamlErrorMark(bytes, &res.line, &res.column, &problem);
      res.diagnostic = !problem.empty() ? problem : ydetail;
    } else if (yerr == weasel::SkinYamlError::kInvalidUtf8 ||
               yerr == weasel::SkinYamlError::kTooLarge ||
               yerr == weasel::SkinYamlError::kMaxDepthExceeded ||
               yerr == weasel::SkinYamlError::kMaxScalarsExceeded ||
               yerr == weasel::SkinYamlError::kMultipleDocuments) {
      res.code = "validation_failed";
      res.diagnostic = ydetail;
    } else {
      res.code = "unsupported_yaml";
      res.diagnostic = ydetail;
    }
    return res;
  }

  if (root.kind != weasel::SkinYamlNode::Kind::kNull &&
      root.kind != weasel::SkinYamlNode::Kind::kMapping) {
    res.code = "validation_failed";
    res.diagnostic = "Custom YAML root must be a mapping";
    return res;
  }

  if (root.kind == weasel::SkinYamlNode::Kind::kMapping) {
    const weasel::SkinYamlNode* patch = root.Find("patch");
    if (patch && patch->kind != weasel::SkinYamlNode::Kind::kNull &&
        patch->kind != weasel::SkinYamlNode::Kind::kMapping) {
      res.code = "validation_failed";
      res.diagnostic = "Top-level patch must be a YAML mapping";
      return res;
    }
  }

  std::string rime_diag;
  if (!ValidateWithLibrime(bytes, rime, &rime_diag)) {
    res.code = "validation_failed";
    res.diagnostic = rime_diag;
    return res;
  }

  res.ok = true;
  res.code = "ok";
  return res;
}

PatchOwnershipInfo InspectPatchOwnership(std::string_view original_utf8,
                                         std::string_view patch_key) {
  PatchOwnershipInfo info;
  const std::string input(original_utf8);
  weasel::SkinYamlNode root;
  weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
  std::string ydetail;
  const bool parsed = weasel::ParseSkinYamlDocument(
      input, MakeCustomYamlLimits(), &root, &yerr, &ydetail);
  if (!parsed && yerr == weasel::SkinYamlError::kEmptyDocument) {
    info.state = PatchKeyOwnershipState::kAbsent;
    return info;
  }
  if (!parsed) {
    info.state = PatchKeyOwnershipState::kUnsupportedYaml;
    info.diagnostic = ydetail;
    return info;
  }
  if (root.kind == weasel::SkinYamlNode::Kind::kNull) {
    info.state = PatchKeyOwnershipState::kAbsent;
    return info;
  }
  if (root.kind != weasel::SkinYamlNode::Kind::kMapping) {
    info.state = PatchKeyOwnershipState::kUnsupportedYaml;
    info.diagnostic = "Root is not a YAML mapping";
    return info;
  }
  const weasel::SkinYamlNode* patch = root.Find("patch");
  if (!patch || patch->kind == weasel::SkinYamlNode::Kind::kNull) {
    info.state = PatchKeyOwnershipState::kAbsent;
    return info;
  }
  if (patch->kind != weasel::SkinYamlNode::Kind::kMapping) {
    info.state = PatchKeyOwnershipState::kUnsupportedYaml;
    info.diagnostic = "patch is not a YAML mapping";
    return info;
  }

  const std::string target(patch_key);
  for (const auto& [k, v] : patch->map) {
    if (MappingEntryOverlapsPath(k, v, target)) {
      info.state = PatchKeyOwnershipState::kOverlapped;
      info.diagnostic = "Overlapping patch key: " + k;
      return info;
    }
  }
  const weasel::SkinYamlNode* direct = patch->Find(target);
  if (direct) {
    info.state = PatchKeyOwnershipState::kDirectKey;
    info.value_node = *direct;
    return info;
  }
  info.state = PatchKeyOwnershipState::kAbsent;
  return info;
}

PatchResult PatchCustomYaml(std::string_view original_utf8,
                            const PatchPlan& plan,
                            RimeApi* rime) {
  PatchResult res;
  if (plan.ops.empty()) {
    res.status = PatchStatus::kUnchanged;
    res.changed = false;
    res.patched_yaml.assign(original_utf8.data(), original_utf8.size());
    return res;
  }

  // Validate duplicate target keys inside the plan itself.
  std::set<std::string> seen_patch_keys;
  std::set<std::string> seen_top_keys;
  for (const auto& op : plan.ops) {
    if (op.key.empty()) {
      res.status = PatchStatus::kValidationFailed;
      res.diagnostic = "PatchOp key must not be empty";
      return res;
    }
    if (op.kind == PatchOpKind::kSetPatchValue ||
        op.kind == PatchOpKind::kRemovePatchKey) {
      if (!seen_patch_keys.insert(op.key).second) {
        res.status = PatchStatus::kValidationFailed;
        res.diagnostic = "Duplicate patch key in PatchPlan: " + op.key;
        return res;
      }
    } else {
      if (op.key == "patch") {
        res.status = PatchStatus::kValidationFailed;
        res.diagnostic = "Top-level op cannot replace patch directly";
        return res;
      }
      if (!seen_top_keys.insert(op.key).second) {
        res.status = PatchStatus::kValidationFailed;
        res.diagnostic = "Duplicate top-level key in PatchPlan: " + op.key;
        return res;
      }
    }
  }

  // Validate original document first.
  const CustomYamlValidationResult pre_val =
      ValidateCustomYaml(original_utf8, plan.target_kind, nullptr);
  if (!pre_val.ok) {
    res.status = (pre_val.code == "validation_failed")
                     ? PatchStatus::kValidationFailed
                     : PatchStatus::kUnsupportedYaml;
    res.diagnostic = pre_val.diagnostic;
    res.error_line = pre_val.line;
    res.error_column = pre_val.column;
    return res;
  }

  std::string out(original_utf8);
  const std::string eol = DetectEol(original_utf8);
  const size_t bom = Utf8BomLength(original_utf8);

  std::vector<weasel::SkinYamlEvent> events;
  weasel::SkinYamlNode root;
  weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
  std::string ydetail;
  const auto limits = MakeCustomYamlLimits();

  if (!weasel::InspectYamlEvents(out, limits, &events, &yerr, &ydetail)) {
    res.status = PatchStatus::kUnsupportedYaml;
    res.diagnostic = ydetail;
    return res;
  }
  const bool parsed =
      weasel::ParseSkinYamlDocument(out, limits, &root, &yerr, &ydetail);
  const bool empty_or_null =
      (!parsed && yerr == weasel::SkinYamlError::kEmptyDocument) ||
      (parsed && root.kind == weasel::SkinYamlNode::Kind::kNull);

  // Separate patch ops and top-level ops.
  std::vector<const PatchOp*> patch_sets;
  std::vector<const PatchOp*> patch_removes;
  std::vector<const PatchOp*> top_sets;
  std::vector<const PatchOp*> top_removes;
  for (const auto& op : plan.ops) {
    switch (op.kind) {
      case PatchOpKind::kSetPatchValue:
        patch_sets.push_back(&op);
        break;
      case PatchOpKind::kRemovePatchKey:
        patch_removes.push_back(&op);
        break;
      case PatchOpKind::kSetTopLevelRawYaml:
        top_sets.push_back(&op);
        break;
      case PatchOpKind::kRemoveTopLevelKey:
        top_removes.push_back(&op);
        break;
    }
  }

  // Extract root & patch spans when present.
  std::vector<MappingEntrySpan> root_entries;
  std::vector<MappingEntrySpan> patch_entries;
  const weasel::SkinYamlNode* patch_node = nullptr;
  const MappingEntrySpan* patch_root_entry = nullptr;

  if (!empty_or_null) {
    if (root.kind != weasel::SkinYamlNode::Kind::kMapping) {
      res.status = PatchStatus::kUnsupportedYaml;
      res.diagnostic = "Custom YAML root must be a mapping";
      return res;
    }
    if (!ExtractMappingEntrySpans(events, root, &root_entries)) {
      res.status = PatchStatus::kUnsupportedYaml;
      res.diagnostic = "Failed to align root mapping offsets";
      return res;
    }
    patch_node = root.Find("patch");
    for (const auto& re : root_entries) {
      if (re.key == "patch") {
        patch_root_entry = &re;
        break;
      }
    }
    if (patch_node && patch_node->kind == weasel::SkinYamlNode::Kind::kMapping) {
      if (!ExtractMappingEntrySpans(events, *patch_node, &patch_entries)) {
        res.status = PatchStatus::kUnsupportedYaml;
        res.diagnostic = "Failed to align patch mapping offsets";
        return res;
      }
    }
  }

  // Check overlapping keys inside existing `patch:` for every patch op.
  if (patch_node && patch_node->kind == weasel::SkinYamlNode::Kind::kMapping) {
    for (const auto& op : plan.ops) {
      if (op.kind != PatchOpKind::kSetPatchValue &&
          op.kind != PatchOpKind::kRemovePatchKey) {
        continue;
      }
      for (const auto& [k, v] : patch_node->map) {
        if (MappingEntryOverlapsPath(k, v, op.key)) {
          res.status = PatchStatus::kUnsupportedYaml;
          res.diagnostic =
              "Overlapping patch entry '" + k + "' conflicts with '" + op.key + "'";
          return res;
        }
      }
    }
  }

  // Helper to check if an existing patch node already holds the exact desired
  // scalar value (for true no-op detection).
  auto node_matches_op = [](const weasel::SkinYamlNode& node,
                            const PatchOp& op) -> bool {
    switch (op.value_kind) {
      case PatchValueKind::kNull:
        return node.kind == weasel::SkinYamlNode::Kind::kNull;
      case PatchValueKind::kBool:
        return node.kind == weasel::SkinYamlNode::Kind::kScalar &&
               node.scalar == (op.bool_value ? "true" : "false");
      case PatchValueKind::kInt:
        return node.kind == weasel::SkinYamlNode::Kind::kScalar &&
               node.scalar == std::to_string(op.int_value);
      case PatchValueKind::kString:
        return node.kind == weasel::SkinYamlNode::Kind::kScalar &&
               node.scalar == op.value;
      case PatchValueKind::kRawYaml:
        return false;
    }
    return false;
  };

  std::vector<TextEdit> edits;
  bool any_logical_change = false;

  // --- 1. Handle patch mapping modifications ---
  std::vector<const PatchOp*> new_patch_entries;
  std::set<size_t> removed_patch_indices;

  if (patch_node && patch_node->kind == weasel::SkinYamlNode::Kind::kMapping) {
    // Existing block or flow `patch` mapping.
    for (const PatchOp* op : patch_removes) {
      for (size_t idx = 0; idx < patch_entries.size(); ++idx) {
        if (patch_entries[idx].key == op->key) {
          removed_patch_indices.insert(idx);
          any_logical_change = true;
          break;
        }
      }
    }

    for (const PatchOp* op : patch_sets) {
      bool found = false;
      for (size_t idx = 0; idx < patch_entries.size(); ++idx) {
        if (patch_entries[idx].key == op->key) {
          found = true;
          const auto& entry = patch_entries[idx];
          if (node_matches_op(*entry.value_node, *op)) {
            break;  // Already identical!
          }
          any_logical_change = true;
          if (patch_node->is_flow) {
            bool ml = false;
            const std::string rhs = FormatPatchValueInlineOrBlock(
                *op, "", eol, /*is_flow=*/true, &ml);
            const size_t colon = FindColonAfterKey(out, entry.key_span.end_byte);
            if (colon == std::string::npos) {
              res.status = PatchStatus::kUnsupportedYaml;
              res.diagnostic = "Cannot locate colon for flow patch key";
              return res;
            }
            const size_t rep_start =
                (entry.value_span.start_byte < entry.value_span.end_byte)
                    ? entry.value_span.start_byte
                    : colon + 1u;
            const size_t rep_end =
                (entry.value_span.start_byte < entry.value_span.end_byte)
                    ? entry.value_span.end_byte
                    : colon + 1u;
            const std::string rep =
                (rep_start == colon + 1u) ? (" " + rhs) : rhs;
            edits.push_back(TextEdit{rep_start, rep_end, rep});
          } else {
            const std::string entry_indent =
                DetectIndentAtByte(out, entry.key_span.start_byte);
            bool ml = false;
            const std::string rhs = FormatPatchValueInlineOrBlock(
                *op, entry_indent + "  ", eol, /*is_flow=*/false, &ml);
            const size_t colon = FindColonAfterKey(out, entry.key_span.end_byte);
            if (colon == std::string::npos) {
              res.status = PatchStatus::kUnsupportedYaml;
              res.diagnostic = "Cannot locate colon for block patch key";
              return res;
            }
            if (!ml && entry.value_span.start_byte < entry.value_span.end_byte &&
                entry.value_node->kind != weasel::SkinYamlNode::Kind::kMapping &&
                entry.value_node->kind != weasel::SkinYamlNode::Kind::kSequence) {
              // Replace scalar value token in place, preserving any inline comment!
              edits.push_back(TextEdit{entry.value_span.start_byte,
                                       entry.value_span.end_byte, rhs});
            } else if (!ml &&
                       entry.value_node->kind ==
                           weasel::SkinYamlNode::Kind::kSequence &&
                       entry.value_node->is_flow) {
              // H7: For an existing flow sequence (`[...]`) replaced with an
              // inline value, replace ONLY the exact value_span (`[` through
              // `]` inclusive) so both the key prefix AND any trailing
              // whitespace/inline comment after `]` are preserved verbatim!
              const size_t vs = entry.value_span.start_byte;
              const size_t ve = entry.value_span.end_byte;
              if (vs >= ve || ve > out.size() || out[vs] != '[' ||
                  out[ve - 1u] != ']') {
                res.status = PatchStatus::kUnsupportedYaml;
                res.diagnostic =
                    "Cannot confirm exact flow sequence value span bounds";
                return res;
              }
              edits.push_back(TextEdit{vs, ve, rhs});
            } else if (ml &&
                       entry.value_node->kind ==
                           weasel::SkinYamlNode::Kind::kSequence &&
                       entry.value_node->is_flow) {
              // R7-P2-01: Preserve original key spelling, colon, trailing `#
              // comment`, BOM, and EOL when replacing a single-line flow
              // sequence with a multi-line block sequence.
              const size_t vs = entry.value_span.start_byte;
              const size_t ve = entry.value_span.end_byte;
              bool single_line_plain_flow =
                  (colon < vs && vs < ve && ve <= out.size() &&
                   out[vs] == '[' && out[ve - 1u] == ']');
              for (size_t p = colon + 1u; single_line_plain_flow && p < vs;
                   ++p) {
                if (out[p] != ' ' && out[p] != '\t')
                  single_line_plain_flow = false;
              }
              for (size_t p = vs; single_line_plain_flow && p < ve; ++p) {
                if (out[p] == '\r' || out[p] == '\n')
                  single_line_plain_flow = false;
              }
              if (single_line_plain_flow) {
                bool key_had_nl = false;
                const size_t key_line_end =
                    AdvancePastLineEnd(out, ve, &key_had_nl);
                std::string trailing_raw = out.substr(ve, key_line_end - ve);
                while (!trailing_raw.empty() &&
                       (trailing_raw.back() == '\r' ||
                        trailing_raw.back() == '\n')) {
                  trailing_raw.pop_back();
                }
                const size_t non_ws = trailing_raw.find_first_not_of(" \t");
                if (non_ws == std::string::npos ||
                    trailing_raw[non_ws] == '#') {
                  std::string kept_comment;
                  if (non_ws != std::string::npos) {
                    kept_comment = (trailing_raw[0] == '#')
                                       ? (" " + trailing_raw)
                                       : trailing_raw;
                  }
                  edits.push_back(TextEdit{colon + 1u, key_line_end,
                                           kept_comment + eol + rhs + eol});
                  break;
                }
              }
              size_t es = 0;
              size_t ee = 0;
              if (!ComputeBlockEntryEraseSpan(out, events, entry, &es, &ee)) {
                res.status = PatchStatus::kUnsupportedYaml;
                res.diagnostic = "Cannot replace complex patch entry cleanly";
                return res;
              }
              edits.push_back(TextEdit{
                  es, ee, FormatBlockMappingEntry(*op, entry_indent, eol)});
            } else {
              // Replace entire key-value entry cleanly, preserving any inline
              // comment on the key line when replacing an existing multi-line
              // block value.
              size_t es = 0;
              size_t ee = 0;
              if (!ComputeBlockEntryEraseSpan(out, events, entry, &es, &ee)) {
                res.status = PatchStatus::kUnsupportedYaml;
                res.diagnostic = "Cannot replace complex patch entry cleanly";
                return res;
              }
              bool key_had_nl = false;
              const size_t key_line_end =
                  AdvancePastLineEnd(out, colon + 1u, &key_had_nl);
              bool only_ws_or_comment_after_colon = true;
              for (size_t p = colon + 1u; p < key_line_end; ++p) {
                const char ch = out[p];
                if (ch == '#')
                  break;
                if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
                  only_ws_or_comment_after_colon = false;
                  break;
                }
              }
              if (ml && key_had_nl && key_line_end < ee &&
                  only_ws_or_comment_after_colon) {
                edits.push_back(TextEdit{key_line_end, ee, rhs + eol});
              } else {
                edits.push_back(TextEdit{
                    es, ee, FormatBlockMappingEntry(*op, entry_indent, eol)});
              }
            }
          }
          break;
        }
      }
      if (!found) {
        new_patch_entries.push_back(op);
        any_logical_change = true;
      }
    }

    // Apply removals inside existing `patch`.
    if (!removed_patch_indices.empty()) {
      if (patch_node->is_flow) {
        // Reconstruct remaining flow entries only if multiple removals would
        // risk adjacent comma overlap; otherwise erase exact span.
        if (removed_patch_indices.size() == patch_entries.size() &&
            new_patch_entries.empty()) {
          edits.push_back(TextEdit{patch_node->span.start_byte,
                                   patch_node->span.end_byte, "{}"});
        } else if (removed_patch_indices.size() == 1u) {
          size_t es = 0;
          size_t ee = 0;
          const size_t idx = *removed_patch_indices.begin();
          if (!ComputeFlowEntryEraseSpan(out, *patch_node, patch_entries, idx,
                                         &es, &ee)) {
            res.status = PatchStatus::kUnsupportedYaml;
            res.diagnostic = "Cannot remove entry from flow patch mapping";
            return res;
          }
          edits.push_back(TextEdit{es, ee, ""});
        } else {
          // Multiple removals in a flow mapping: preserve each retained raw
          // slice verbatim.
          std::string rebuilt = "{";
          bool first = true;
          for (size_t idx = 0; idx < patch_entries.size(); ++idx) {
            if (removed_patch_indices.count(idx))
              continue;
            const auto& e = patch_entries[idx];
            const size_t end_b = (e.value_span.end_byte > e.key_span.end_byte)
                                     ? e.value_span.end_byte
                                     : e.key_span.end_byte;
            if (!first)
              rebuilt += ", ";
            rebuilt.append(out.data() + e.key_span.start_byte,
                           end_b - e.key_span.start_byte);
            first = false;
          }
          for (const PatchOp* op : new_patch_entries) {
            if (!first)
              rebuilt += ", ";
            rebuilt += FormatFlowMappingEntry(*op, eol);
            first = false;
          }
          rebuilt += "}";
          new_patch_entries.clear();
          edits.push_back(TextEdit{patch_node->span.start_byte,
                                   patch_node->span.end_byte, rebuilt});
        }
      } else {
        for (size_t idx : removed_patch_indices) {
          size_t es = 0;
          size_t ee = 0;
          if (!ComputeBlockEntryEraseSpan(out, events, patch_entries[idx], &es,
                                          &ee)) {
            res.status = PatchStatus::kUnsupportedYaml;
            res.diagnostic = "Cannot remove entry from block patch mapping";
            return res;
          }
          edits.push_back(TextEdit{es, ee, ""});
        }
        // If ALL entries in block `patch:` were removed and no new ones are
        // added, turn `patch:` into `patch: {}` so YAML stays valid!
        if (removed_patch_indices.size() == patch_entries.size() &&
            new_patch_entries.empty() && patch_root_entry) {
          const size_t colon =
              FindColonAfterKey(out, patch_root_entry->key_span.end_byte);
          if (colon != std::string::npos) {
            edits.push_back(TextEdit{colon + 1u, colon + 1u, " {}"});
          }
        }
      }
    }

    // Append new entries into existing `patch`.
    if (!new_patch_entries.empty()) {
      if (patch_node->is_flow) {
        if (patch_node->span.end_byte == 0 ||
            out[patch_node->span.end_byte - 1u] != '}') {
          res.status = PatchStatus::kUnsupportedYaml;
          res.diagnostic = "Malformed flow patch mapping";
          return res;
        }
        bool any_block_raw = false;
        for (const PatchOp* op : new_patch_entries) {
          if (op->value_kind == PatchValueKind::kRawYaml) {
            const bool has_nl = op->value.find('\n') != std::string::npos ||
                                op->value.find('\r') != std::string::npos;
            const bool starts_block_seq =
                !op->value.empty() && op->value[0] == '-' &&
                (op->value.size() == 1u || op->value[1] == ' ' ||
                 op->value[1] == '\t');
            if (has_nl || starts_block_seq ||
                LooksLikeBlockMappingRawYaml(op->value)) {
              any_block_raw = true;
              break;
            }
          }
        }
        const bool will_have_existing =
            patch_entries.size() > removed_patch_indices.size();
        if (!will_have_existing && any_block_raw) {
          // Convert empty flow `patch: {}` to block `patch:` so multiline raw
          // YAML entries remain valid.
          size_t rep_start = patch_node->span.start_byte;
          while (rep_start > bom &&
                 (out[rep_start - 1u] == ' ' || out[rep_start - 1u] == '\t')) {
            --rep_start;
          }
          size_t rep_end = patch_node->span.end_byte;
          if (rep_end < out.size() && out[rep_end] == '\r') {
            ++rep_end;
            if (rep_end < out.size() && out[rep_end] == '\n')
              ++rep_end;
          } else if (rep_end < out.size() && out[rep_end] == '\n') {
            ++rep_end;
          }
          std::string block = eol;
          for (const PatchOp* op : new_patch_entries) {
            block += FormatBlockMappingEntry(*op, "  ", eol);
          }
          edits.push_back(TextEdit{rep_start, rep_end, block});
        } else {
          const size_t close_pos = patch_node->span.end_byte - 1u;
          std::string ins;
          if (will_have_existing) {
            size_t back = close_pos;
            while (back > patch_node->span.start_byte &&
                   (out[back - 1] == ' ' || out[back - 1] == '\t' ||
                    out[back - 1] == '\r' || out[back - 1] == '\n')) {
              --back;
            }
            if (back > patch_node->span.start_byte && out[back - 1] != ',') {
              ins += ", ";
            }
          }
          for (size_t i = 0; i < new_patch_entries.size(); ++i) {
            if (i > 0)
              ins += ", ";
            ins += FormatFlowMappingEntry(*new_patch_entries[i], eol);
          }
          edits.push_back(TextEdit{close_pos, close_pos, ins});
        }
      } else {
        const std::string child_indent =
            patch_entries.empty()
                ? "  "
                : DetectIndentAtByte(out, patch_entries[0].key_span.start_byte);
        bool had_nl = false;
        size_t ins_pos = AdvancePastLineEnd(
            out, BlockMappingLastContentEndByte(events, *patch_node), &had_nl);
        ins_pos = AdvancePastTrailingManagedEndMarker(out, ins_pos, &had_nl);
        std::string block;
        if (!had_nl && ins_pos > bom)
          block.append(eol);
        for (const PatchOp* op : new_patch_entries) {
          block += FormatBlockMappingEntry(*op, child_indent, eol);
        }
        edits.push_back(TextEdit{ins_pos, ins_pos, block});
      }
    }
  } else if (!patch_sets.empty()) {
    // `patch` is absent or null in document, and we have new patch keys to add.
    any_logical_change = true;
    if (empty_or_null) {
      std::string block;
      if (out.size() > bom && out.back() != '\n')
        block.append(eol);
      block += "patch:" + eol;
      for (const PatchOp* op : patch_sets) {
        block += FormatBlockMappingEntry(*op, "  ", eol);
      }
      edits.push_back(TextEdit{out.size(), out.size(), block});
    } else if (patch_node && patch_node->kind == weasel::SkinYamlNode::Kind::kNull &&
               patch_root_entry) {
      if (root.is_flow) {
        std::string rep = "{";
        for (size_t i = 0; i < patch_sets.size(); ++i) {
          if (i > 0)
            rep += ", ";
          rep += FormatFlowMappingEntry(*patch_sets[i], eol);
        }
        rep += "}";
        if (patch_node->span.start_byte == patch_node->span.end_byte) {
          edits.push_back(
              TextEdit{patch_node->span.start_byte, patch_node->span.end_byte,
                       " " + rep});
        } else {
          edits.push_back(
              TextEdit{patch_node->span.start_byte, patch_node->span.end_byte,
                       rep});
        }
      } else {
        const size_t colon =
            FindColonAfterKey(out, patch_root_entry->key_span.end_byte);
        if (colon == std::string::npos) {
          res.status = PatchStatus::kUnsupportedYaml;
          res.diagnostic = "Cannot locate colon for null patch key";
          return res;
        }
        const std::string root_indent =
            DetectIndentAtByte(out, patch_root_entry->key_span.start_byte);
        bool had_nl = false;
        const size_t line_end = AdvancePastLineEnd(
            out,
            (patch_node->span.end_byte > colon) ? patch_node->span.end_byte
                                                : colon + 1u,
            &had_nl);
        // Preserve any inline comment after `patch:`? Only erase explicit null
        // token if present (`patch: null` or `patch: ~`), then insert block on
        // next line.
        if (patch_node->span.end_byte > patch_node->span.start_byte) {
          edits.push_back(TextEdit{patch_node->span.start_byte,
                                   patch_node->span.end_byte, ""});
        }
        std::string block;
        if (!had_nl)
          block.append(eol);
        for (const PatchOp* op : patch_sets) {
          block += FormatBlockMappingEntry(*op, root_indent + "  ", eol);
        }
        edits.push_back(TextEdit{line_end, line_end, block});
      }
    } else if (!patch_node) {
      if (root.is_flow) {
        if (root.span.end_byte == 0 || out[root.span.end_byte - 1u] != '}') {
          res.status = PatchStatus::kUnsupportedYaml;
          res.diagnostic = "Malformed flow root mapping";
          return res;
        }
        const size_t close_pos = root.span.end_byte - 1u;
        std::string ins;
        if (!root.map.empty())
          ins += ", ";
        ins += "patch: {";
        for (size_t i = 0; i < patch_sets.size(); ++i) {
          if (i > 0)
            ins += ", ";
          ins += FormatFlowMappingEntry(*patch_sets[i], eol);
        }
        ins += "}";
        edits.push_back(TextEdit{close_pos, close_pos, ins});
      } else {
        bool had_nl = false;
        const size_t ins_pos = AdvancePastLineEnd(
            out, BlockMappingLastContentEndByte(events, root), &had_nl);
        std::string block;
        if (!had_nl && ins_pos > bom)
          block.append(eol);
        block += "patch:" + eol;
        for (const PatchOp* op : patch_sets) {
          block += FormatBlockMappingEntry(*op, "  ", eol);
        }
        edits.push_back(TextEdit{ins_pos, ins_pos, block});
      }
    }
  }

  // --- 2. Handle top-level keys (outside `patch:`, e.g. `hare_stage9`) ---
  std::vector<const PatchOp*> new_top_entries;
  if (!empty_or_null && root.kind == weasel::SkinYamlNode::Kind::kMapping) {
    for (const PatchOp* op : top_removes) {
      for (size_t idx = 0; idx < root_entries.size(); ++idx) {
        if (root_entries[idx].key == op->key) {
          any_logical_change = true;
          if (root.is_flow) {
            size_t es = 0;
            size_t ee = 0;
            if (!ComputeFlowEntryEraseSpan(out, root, root_entries, idx, &es,
                                           &ee)) {
              res.status = PatchStatus::kUnsupportedYaml;
              res.diagnostic = "Cannot remove top-level flow key";
              return res;
            }
            edits.push_back(TextEdit{es, ee, ""});
          } else {
            size_t es = 0;
            size_t ee = 0;
            if (!ComputeBlockEntryEraseSpan(out, events, root_entries[idx], &es,
                                          &ee)) {
              res.status = PatchStatus::kUnsupportedYaml;
              res.diagnostic = "Cannot remove top-level block key";
              return res;
            }
            edits.push_back(TextEdit{es, ee, ""});
          }
          break;
        }
      }
    }

    for (const PatchOp* op : top_sets) {
      bool found = false;
      for (size_t idx = 0; idx < root_entries.size(); ++idx) {
        if (root_entries[idx].key == op->key) {
          found = true;
          any_logical_change = true;
          if (root.is_flow) {
            res.status = PatchStatus::kUnsupportedYaml;
            res.diagnostic =
                "Flow root mapping does not support top-level block metadata";
            return res;
          }
          size_t es = 0;
          size_t ee = 0;
          if (!ComputeBlockEntryEraseSpan(out, events, root_entries[idx], &es,
                                          &ee)) {
            res.status = PatchStatus::kUnsupportedYaml;
            res.diagnostic = "Cannot replace top-level key cleanly";
            return res;
          }
          const std::string indent =
              DetectIndentAtByte(out, root_entries[idx].key_span.start_byte);
          edits.push_back(
              TextEdit{es, ee, FormatBlockMappingEntry(*op, indent, eol)});
          break;
        }
      }
      if (!found) {
        new_top_entries.push_back(op);
        any_logical_change = true;
      }
    }
  } else {
    for (const PatchOp* op : top_sets) {
      new_top_entries.push_back(op);
      any_logical_change = true;
    }
  }

  if (!new_top_entries.empty()) {
    if (!empty_or_null && root.is_flow) {
      res.status = PatchStatus::kUnsupportedYaml;
      res.diagnostic =
          "Flow root mapping does not support top-level block metadata";
      return res;
    }
    size_t ins_pos = out.size();
    bool had_nl = (out.size() > bom && out.back() == '\n');
    if (!empty_or_null) {
      ins_pos = AdvancePastLineEnd(
          out, BlockMappingLastContentEndByte(events, root), &had_nl);
      ins_pos = AdvancePastTrailingManagedEndMarker(out, ins_pos, &had_nl);
    }
    std::string block;
    if (!had_nl && ins_pos > bom)
      block.append(eol);
    for (const PatchOp* op : new_top_entries) {
      block += FormatBlockMappingEntry(*op, "", eol);
    }
    // If an earlier edit already inserts at exact `ins_pos` (e.g., empty doc
    // inserting both `patch:` and `hare_stage9:`), merge cleanly so there is no
    // duplicate insertion at the same offset.
    bool merged = false;
    for (auto& ed : edits) {
      if (ed.start == ins_pos && ed.end == ins_pos) {
        if (!ed.replacement.empty() && ed.replacement.back() != '\n')
          ed.replacement.append(eol);
        ed.replacement.append(block);
        merged = true;
        break;
      }
    }
    if (!merged) {
      edits.push_back(TextEdit{ins_pos, ins_pos, block});
    }
  }

  if (!any_logical_change || edits.empty()) {
    res.status = PatchStatus::kUnchanged;
    res.changed = false;
    res.patched_yaml.assign(original_utf8.data(), original_utf8.size());
    return res;
  }

  if (!ApplyDescendingEdits(&out, std::move(edits), &res.diagnostic)) {
    res.status = PatchStatus::kUnsupportedYaml;
    return res;
  }

  if (out == original_utf8) {
    res.status = PatchStatus::kUnchanged;
    res.changed = false;
    res.patched_yaml = std::move(out);
    return res;
  }

  // Reparse complete result with libyaml + librime and verify logical patch.
  const CustomYamlValidationResult post_val =
      ValidateCustomYaml(out, plan.target_kind, rime);
  if (!post_val.ok) {
    res.status = (post_val.code == "validation_failed")
                     ? PatchStatus::kValidationFailed
                     : PatchStatus::kUnsupportedYaml;
    res.diagnostic = post_val.diagnostic;
    res.error_line = post_val.line;
    res.error_column = post_val.column;
    return res;
  }

  if (!VerifyPostConditions(out, plan, &res.diagnostic)) {
    res.status = PatchStatus::kUnsupportedYaml;
    return res;
  }

  res.status = PatchStatus::kOk;
  res.changed = true;
  res.patched_yaml = std::move(out);
  return res;
}

bool BuildLosslessSequencePatchYaml(
    std::string_view original_utf8,
    std::string_view patch_key,
    const std::vector<std::string>& desired_keys,
    bool is_schema_list,
    std::string* out_raw_yaml,
    bool* out_supported,
    std::string* out_diagnostic) {
  if (out_raw_yaml)
    out_raw_yaml->clear();
  if (out_supported)
    *out_supported = true;
  if (out_diagnostic)
    out_diagnostic->clear();

  auto synthesize_item = [&](const std::string& key, bool flow) -> std::string {
    if (is_schema_list) {
      return flow ? ("{schema: " + key + "}") : ("- schema: " + key);
    }
    return flow ? FormatYamlDoubleQuoted(key)
                : ("- " + FormatYamlDoubleQuoted(key));
  };

  auto synthesize_all = [&](bool flow) -> std::string {
    std::string out;
    if (flow)
      out += "[";
    for (size_t i = 0; i < desired_keys.size(); ++i) {
      if (i > 0)
        out += flow ? ", " : "\n";
      out += synthesize_item(desired_keys[i], flow);
    }
    if (flow)
      out += "]";
    return out;
  };

  auto fail_unsupported = [&](const std::string& diag) -> bool {
    if (out_supported)
      *out_supported = false;
    if (out_diagnostic)
      *out_diagnostic = diag;
    return false;
  };

  // Empty original document: synthesize clean block YAML.
  const size_t bom = Utf8BomLength(original_utf8);
  bool only_ws_or_comments = true;
  for (size_t i = bom; i < original_utf8.size(); ++i) {
    const char c = original_utf8[i];
    if (c == '#') {
      while (i < original_utf8.size() && original_utf8[i] != '\n')
        ++i;
      continue;
    }
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
      only_ws_or_comments = false;
      break;
    }
  }
  if (only_ws_or_comments) {
    if (out_raw_yaml)
      *out_raw_yaml = synthesize_all(/*flow=*/false);
    return true;
  }

  std::string input(original_utf8);
  std::vector<weasel::SkinYamlEvent> events;
  weasel::SkinYamlNode root;
  weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
  std::string ydiag;
  if (!weasel::InspectYamlEvents(input, MakeCustomYamlLimits(), &events, &yerr,
                                 &ydiag) ||
      !weasel::ParseSkinYamlDocument(input, MakeCustomYamlLimits(), &root,
                                     &yerr, &ydiag)) {
    return fail_unsupported("Existing YAML cannot be parsed for sequence edit: " +
                            ydiag);
  }
  if (root.kind == weasel::SkinYamlNode::Kind::kNull) {
    if (out_raw_yaml)
      *out_raw_yaml = synthesize_all(/*flow=*/false);
    return true;
  }
  if (root.kind != weasel::SkinYamlNode::Kind::kMapping) {
    return fail_unsupported("Root YAML is not a mapping");
  }
  const weasel::SkinYamlNode* patch_node = root.Find("patch");
  if (!patch_node || patch_node->kind == weasel::SkinYamlNode::Kind::kNull) {
    if (out_raw_yaml)
      *out_raw_yaml = synthesize_all(/*flow=*/false);
    return true;
  }
  if (patch_node->kind != weasel::SkinYamlNode::Kind::kMapping) {
    return fail_unsupported("Existing patch node is not a mapping");
  }
  const weasel::SkinYamlNode* seq_node = patch_node->Find(std::string(patch_key));
  if (!seq_node) {
    if (out_raw_yaml)
      *out_raw_yaml = synthesize_all(/*flow=*/false);
    return true;
  }
  if (seq_node->kind != weasel::SkinYamlNode::Kind::kSequence) {
    return fail_unsupported("Existing patch/" + std::string(patch_key) +
                            " is not a YAML sequence");
  }

  // Extract logical keys for all existing items and check for unsupported
  // structures (non-mapping schema entries, non-scalar hotkeys, duplicates).
  std::vector<std::string> existing_keys;
  existing_keys.reserve(seq_node->seq.size());
  std::set<std::string> seen_existing;
  for (const auto& item : seq_node->seq) {
    std::string key;
    if (is_schema_list) {
      if (item.kind != weasel::SkinYamlNode::Kind::kMapping) {
        return fail_unsupported("schema_list contains non-mapping entry");
      }
      const auto* sc = item.Find("schema");
      if (!sc || sc->kind != weasel::SkinYamlNode::Kind::kScalar ||
          sc->scalar.empty()) {
        return fail_unsupported("schema_list entry missing scalar schema key");
      }
      key = sc->scalar;
    } else {
      if (item.kind != weasel::SkinYamlNode::Kind::kScalar ||
          item.scalar.empty()) {
        return fail_unsupported("Sequence entry is not a non-empty scalar");
      }
      key = item.scalar;
    }
    if (!seen_existing.insert(key).second) {
      return fail_unsupported("Existing sequence contains duplicate entry: " +
                              key);
    }
    existing_keys.push_back(std::move(key));
  }

  if (seq_node->seq.empty()) {
    if (seq_node->is_flow) {
      const size_t sb = seq_node->span.start_byte;
      const size_t eb = seq_node->span.end_byte;
      if (sb < eb && eb <= input.size()) {
        for (size_t p = sb; p < eb; ++p) {
          if (input[p] == '#') {
            return fail_unsupported(
                "Empty flow sequence contains comments that cannot be "
                "losslessly preserved");
          }
        }
      }
    }
    if (out_raw_yaml)
      *out_raw_yaml = synthesize_all(/*flow=*/seq_node->is_flow);
    return true;
  }

  // Flow sequence `[...]`: preserve exact item slices unless comments exist
  // inside the flow sequence (ambiguous ownership -> unsupported_yaml).
  if (seq_node->is_flow) {
    const size_t sb = seq_node->span.start_byte;
    const size_t eb = seq_node->span.end_byte;
    if (sb >= eb || eb > input.size()) {
      return fail_unsupported("Invalid flow sequence byte span");
    }
    char in_quote = '\0';
    for (size_t p = sb; p < eb; ++p) {
      const char ch = input[p];
      if (in_quote != '\0') {
        if (ch == '\\' && in_quote == '"') {
          ++p;
          continue;
        }
        if (ch == in_quote)
          in_quote = '\0';
      } else if (ch == '"' || ch == '\'') {
        in_quote = ch;
      } else if (ch == '#' &&
                 (p == sb || input[p - 1] == ' ' || input[p - 1] == '\t' ||
                  input[p - 1] == '\n' || input[p - 1] == '\r')) {
        return fail_unsupported(
            "Flow sequence with inline/block comments cannot be safely reordered");
      }
    }
    std::map<std::string, std::string> raw_by_key;
    for (size_t i = 0; i < seq_node->seq.size(); ++i) {
      const auto& item = seq_node->seq[i];
      if (item.span.start_byte >= item.span.end_byte ||
          item.span.end_byte > input.size()) {
        return fail_unsupported("Invalid flow sequence item span");
      }
      raw_by_key[existing_keys[i]] =
          input.substr(item.span.start_byte,
                       item.span.end_byte - item.span.start_byte);
    }
    std::string rebuilt = "[";
    for (size_t i = 0; i < desired_keys.size(); ++i) {
      if (i > 0)
        rebuilt += ", ";
      const auto it = raw_by_key.find(desired_keys[i]);
      rebuilt += (it != raw_by_key.end())
                     ? it->second
                     : synthesize_item(desired_keys[i], /*flow=*/true);
    }
    rebuilt += "]";
    if (out_raw_yaml)
      *out_raw_yaml = std::move(rebuilt);
    return true;
  }

  // Block sequence: locate patch_key line end and every item's exact `-`
  // indicator line, trailing inline comment, and preceding comment block.
  std::vector<MappingEntrySpan> patch_entries;
  if (!ExtractMappingEntrySpans(events, *patch_node, &patch_entries)) {
    return fail_unsupported("Failed to extract patch mapping spans");
  }
  size_t key_line_end = 0;
  size_t replaced_span_end = 0;
  bool found_key_entry = false;
  for (const auto& pe : patch_entries) {
    if (pe.key == patch_key) {
      bool had_nl = false;
      key_line_end = AdvancePastLineEnd(input, pe.key_span.end_byte, &had_nl);
      size_t es = 0;
      if (!ComputeBlockEntryEraseSpan(input, events, pe, &es,
                                      &replaced_span_end)) {
        return fail_unsupported("Cannot compute replaced span for patch sequence");
      }
      found_key_entry = true;
      break;
    }
  }
  if (!found_key_entry || replaced_span_end < key_line_end) {
    return fail_unsupported("Cannot locate patch sequence key line");
  }

  struct BlockItemSlice {
    std::string key;
    size_t dash_line_start = 0;
    size_t attached_start = 0;
    size_t content_end = 0;
  };
  std::vector<BlockItemSlice> slices;
  slices.reserve(seq_node->seq.size());
  size_t common_indent = std::string::npos;
  size_t prev_end = key_line_end;

  for (size_t i = 0; i < seq_node->seq.size(); ++i) {
    const auto& item = seq_node->seq[i];
    const size_t item_start = item.span.start_byte;
    if (item_start < prev_end || item_start >= input.size()) {
      return fail_unsupported("Unsupported block sequence item layout");
    }

    // Scan backward from item_start to prev_end to find the '-' sequence entry
    // indicator on a line whose prefix before '-' is pure indentation.
    size_t dash_pos = std::string::npos;
    size_t dash_line_start = std::string::npos;
    size_t scan = item_start;
    while (scan > prev_end) {
      --scan;
      if (input[scan] == '-') {
        const bool after_ok =
            (scan + 1u < input.size()) &&
            (input[scan + 1u] == ' ' || input[scan + 1u] == '\t' ||
             input[scan + 1u] == '\r' || input[scan + 1u] == '\n');
        if (!after_ok)
          continue;
        const size_t ls = FindLineStart(input, scan);
        if (ls < prev_end)
          break;
        bool indent_only = true;
        for (size_t p = ls; p < scan; ++p) {
          if (input[p] != ' ') {
            indent_only = false;
            break;
          }
        }
        if (indent_only) {
          // Verify nothing except whitespace/comments between dash+1 and item_start.
          bool clean_gap = true;
          for (size_t p = scan + 1u; p < item_start; ++p) {
            const char ch = input[p];
            if (ch == '#') {
              while (p < item_start && input[p] != '\n')
                ++p;
              continue;
            }
            if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
              clean_gap = false;
              break;
            }
          }
          if (clean_gap) {
            dash_pos = scan;
            dash_line_start = ls;
            break;
          }
        }
      }
    }
    if (dash_pos == std::string::npos || dash_line_start == std::string::npos) {
      return fail_unsupported("Cannot determine unambiguous '-' span for sequence item");
    }

    const size_t indent_len = dash_pos - dash_line_start;
    if (common_indent == std::string::npos) {
      common_indent = indent_len;
    } else if (indent_len != common_indent) {
      return fail_unsupported("Inconsistent sequence item indentation");
    }

    // End of item: last scalar/content byte of node (NOT item.span.end_byte
    // for block mappings, because libyaml places block MAPPING_END on the start
    // of the following line!), extended to end of that line (preserving any
    // inline comment on the item's final line, excluding EOL).
    size_t last_byte =
        (item.kind == weasel::SkinYamlNode::Kind::kScalar)
            ? item.span.end_byte
            : NodeLastContentEndByte(events, item);
    if (last_byte < item.span.start_byte)
      last_byte = item.span.start_byte;
    if (last_byte > input.size())
      return fail_unsupported("Sequence item end byte out of bounds");
    size_t line_end = last_byte;
    while (line_end < input.size() && input[line_end] != '\n' &&
           input[line_end] != '\r') {
      ++line_end;
    }
    bool had_nl = false;
    const size_t next_line_start = AdvancePastLineEnd(input, line_end, &had_nl);

    // Attach immediately preceding contiguous comment lines (stopping at blank
    // lines or prev_end) to this item so comments like `# 主方案` move with it!
    size_t attached = dash_line_start;
    while (attached > prev_end) {
      // Step back over previous line's newline.
      size_t prev_end_no_nl = attached;
      if (prev_end_no_nl > prev_end && input[prev_end_no_nl - 1] == '\n')
        --prev_end_no_nl;
      if (prev_end_no_nl > prev_end && input[prev_end_no_nl - 1] == '\r')
        --prev_end_no_nl;
      const size_t pls = FindLineStart(input, prev_end_no_nl);
      if (pls < prev_end)
        break;
      size_t first_non_ws = pls;
      while (first_non_ws < prev_end_no_nl &&
             (input[first_non_ws] == ' ' || input[first_non_ws] == '\t')) {
        ++first_non_ws;
      }
      if (first_non_ws < prev_end_no_nl && input[first_non_ws] == '#' &&
          (first_non_ws - pls) >= common_indent) {
        attached = pls;
      } else {
        break;
      }
    }

    slices.push_back(BlockItemSlice{existing_keys[i], dash_line_start, attached,
                                    line_end});
    prev_end = next_line_start;
  }

  // H7: Inspect EVERY unowned gap inside [key_line_end, replaced_span_end) —
  // before the first item slice, between every consecutive pair of item slices,
  // and after the last item slice. If ANY unowned gap contains non-whitespace
  // bytes (e.g. standalone `# comments` separated by blank lines), refuse
  // automatic rewrite and return unsupported_yaml so zero comments are lost!
  auto gap_has_non_whitespace = [&](size_t from, size_t to) -> bool {
    if (from >= to || to > input.size())
      return false;
    for (size_t p = from; p < to; ++p) {
      const char ch = input[p];
      if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n')
        return true;
    }
    return false;
  };
  if (slices.empty()) {
    return fail_unsupported("Block sequence has no ownable item slices");
  }
  if (slices.front().attached_start < key_line_end ||
      gap_has_non_whitespace(key_line_end, slices.front().attached_start)) {
    return fail_unsupported(
        "Sequence contains unowned comment or content before first item");
  }
  for (size_t i = 1u; i < slices.size(); ++i) {
    if (slices[i].attached_start < slices[i - 1u].content_end ||
        gap_has_non_whitespace(slices[i - 1u].content_end,
                               slices[i].attached_start)) {
      return fail_unsupported(
          "Sequence contains unowned comment or content between items");
    }
  }
  if (replaced_span_end < slices.back().content_end ||
      gap_has_non_whitespace(slices.back().content_end, replaced_span_end)) {
    return fail_unsupported(
        "Sequence contains unowned trailing comment or content inside "
        "replaced span");
  }

  // Strip `common_indent` leading spaces from each line of each item's slice.
  std::map<std::string, std::string> raw_by_key;
  for (const auto& sl : slices) {
    const std::string_view raw(input.data() + sl.attached_start,
                               sl.content_end - sl.attached_start);
    std::string dedented;
    dedented.reserve(raw.size());
    size_t pos = 0;
    bool first_line = true;
    while (pos <= raw.size()) {
      size_t nl = raw.find('\n', pos);
      const size_t end = (nl == std::string_view::npos) ? raw.size() : nl;
      size_t trim_cr = end;
      if (trim_cr > pos && raw[trim_cr - 1] == '\r')
        --trim_cr;
      const std::string_view line = raw.substr(pos, trim_cr - pos);
      if (!first_line)
        dedented.push_back('\n');
      first_line = false;
      if (!line.empty()) {
        size_t sp = 0;
        while (sp < line.size() && sp < common_indent && line[sp] == ' ')
          ++sp;
        if (sp < common_indent) {
          return fail_unsupported(
              "Sequence item line has smaller indentation than '-' marker");
        }
        dedented.append(line.data() + sp, line.size() - sp);
      }
      if (nl == std::string_view::npos)
        break;
      pos = nl + 1u;
    }
    raw_by_key[sl.key] = std::move(dedented);
  }

  std::string rebuilt;
  for (size_t i = 0; i < desired_keys.size(); ++i) {
    if (i > 0)
      rebuilt.push_back('\n');
    const auto it = raw_by_key.find(desired_keys[i]);
    rebuilt += (it != raw_by_key.end())
                   ? it->second
                   : synthesize_item(desired_keys[i], /*flow=*/false);
  }
  if (out_raw_yaml)
    *out_raw_yaml = std::move(rebuilt);
  return true;
}

std::string DetectYamlEol(std::string_view text) {
  return DetectEol(text);
}

size_t DetectYamlUtf8Bom(std::string_view text) {
  return Utf8BomLength(text);
}

bool ApplyDescendingYamlEdits(std::string* text,
                              std::vector<YamlTextEdit> edits,
                              std::string* out_diag) {
  std::vector<TextEdit> internal;
  internal.reserve(edits.size());
  for (auto& ed : edits) {
    internal.push_back(TextEdit{ed.start, ed.end, std::move(ed.replacement)});
  }
  return ApplyDescendingEdits(text, std::move(internal), out_diag);
}

bool ExtractYamlMappingEntrySpans(
    const std::vector<weasel::SkinYamlEvent>& events,
    const weasel::SkinYamlNode& mapping_node,
    std::vector<YamlMappingEntrySpan>* out_entries) {
  if (!out_entries)
    return false;
  out_entries->clear();
  std::vector<MappingEntrySpan> internal;
  if (!ExtractMappingEntrySpans(events, mapping_node, &internal))
    return false;
  out_entries->reserve(internal.size());
  for (auto& e : internal) {
    out_entries->push_back(YamlMappingEntrySpan{
        std::move(e.key), e.key_span, e.value_span, e.value_node});
  }
  return true;
}

size_t FindYamlNodeLastContentEndByte(
    const std::vector<weasel::SkinYamlEvent>& events,
    const weasel::SkinYamlNode& node) {
  return NodeLastContentEndByte(events, node);
}

bool ComputeYamlBlockEntryEraseSpan(
    std::string_view text,
    const std::vector<weasel::SkinYamlEvent>& events,
    const YamlMappingEntrySpan& entry,
    size_t* out_start,
    size_t* out_end) {
  if (!out_start || !out_end)
    return false;
  MappingEntrySpan internal;
  internal.key = entry.key;
  internal.key_span = entry.key_span;
  internal.value_span = entry.value_span;
  internal.value_node = entry.value_node;
  return ComputeBlockEntryEraseSpan(text, events, internal, out_start, out_end);
}

}  // namespace hare
