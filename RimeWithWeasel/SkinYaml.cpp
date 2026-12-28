// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SkinYaml.h"

#include <yaml.h>

#include <set>

namespace weasel {
namespace {

struct ParserGuard {
  yaml_parser_t parser{};
  bool initialized = false;

  bool Init() {
    initialized = (yaml_parser_initialize(&parser) != 0);
    return initialized;
  }
  ~ParserGuard() {
    if (initialized)
      yaml_parser_delete(&parser);
  }
};

struct EventGuard {
  yaml_event_t event{};
  bool valid = false;

  ~EventGuard() {
    if (valid)
      yaml_event_delete(&event);
  }
};

void SetError(SkinYamlError* out_err,
              std::string* out_detail,
              SkinYamlError code,
              const std::string& detail) {
  if (out_err)
    *out_err = code;
  if (out_detail)
    *out_detail = detail;
}

size_t LookupByteOffset(const std::vector<size_t>& table, size_t char_index) {
  if (table.empty())
    return 0;
  if (char_index >= table.size())
    return table.back();
  return table[char_index];
}

SkinYamlSpan ConvertSpan(const yaml_mark_t& start,
                         const yaml_mark_t& end,
                         const std::vector<size_t>& char_to_byte) {
  SkinYamlSpan span;
  span.start_byte = LookupByteOffset(char_to_byte, start.index);
  span.end_byte = LookupByteOffset(char_to_byte, end.index);
  span.start_line = start.line;
  span.start_column = start.column;
  span.end_line = end.line;
  span.end_column = end.column;
  return span;
}

bool IsPlainNullScalar(const std::string& val, bool is_quoted) {
  if (is_quoted)
    return false;
  return val.empty() || val == "~" || val == "null" || val == "Null" ||
         val == "NULL";
}

}  // namespace

bool BuildUtf8CharOffsetTable(const std::string& input,
                              size_t* bom_bytes,
                              std::vector<size_t>* char_to_byte) {
  if (bom_bytes)
    *bom_bytes = 0;
  if (char_to_byte)
    char_to_byte->clear();

  // Reject UTF-16 / UTF-32 BOMs explicitly.
  if (input.size() >= 2) {
    const unsigned char b0 = static_cast<unsigned char>(input[0]);
    const unsigned char b1 = static_cast<unsigned char>(input[1]);
    if ((b0 == 0xFF && b1 == 0xFE) || (b0 == 0xFE && b1 == 0xFF))
      return false;
  }
  if (input.size() >= 4) {
    const unsigned char b0 = static_cast<unsigned char>(input[0]);
    const unsigned char b1 = static_cast<unsigned char>(input[1]);
    const unsigned char b2 = static_cast<unsigned char>(input[2]);
    const unsigned char b3 = static_cast<unsigned char>(input[3]);
    if (b0 == 0x00 && b1 == 0x00 && b2 == 0xFE && b3 == 0xFF)
      return false;
  }

  size_t pos = 0;
  if (input.size() >= 3 &&
      static_cast<unsigned char>(input[0]) == 0xEF &&
      static_cast<unsigned char>(input[1]) == 0xBB &&
      static_cast<unsigned char>(input[2]) == 0xBF) {
    pos = 3;
    if (bom_bytes)
      *bom_bytes = 3;
  }

  if (char_to_byte)
    char_to_byte->reserve(input.size() - pos + 1);

  while (pos < input.size()) {
    if (char_to_byte)
      char_to_byte->push_back(pos);
    const unsigned char b0 = static_cast<unsigned char>(input[pos]);
    if (b0 == 0)
      return false;  // Embedded NUL not allowed in UTF-8 YAML text.

    size_t width = 0;
    uint32_t cp = 0;
    if ((b0 & 0x80) == 0x00) {
      width = 1;
      cp = b0;
    } else if ((b0 & 0xE0) == 0xC0) {
      width = 2;
      cp = b0 & 0x1F;
    } else if ((b0 & 0xF0) == 0xE0) {
      width = 3;
      cp = b0 & 0x0F;
    } else if ((b0 & 0xF8) == 0xF0) {
      width = 4;
      cp = b0 & 0x07;
    } else {
      return false;
    }

    if (pos + width > input.size())
      return false;

    for (size_t k = 1; k < width; ++k) {
      const unsigned char bk = static_cast<unsigned char>(input[pos + k]);
      if ((bk & 0xC0) != 0x80)
        return false;
      cp = (cp << 6) | (bk & 0x3F);
    }

    if ((width == 2 && cp < 0x80) || (width == 3 && cp < 0x800) ||
        (width == 4 && cp < 0x10000))
      return false;
    if ((cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF)
      return false;

    pos += width;
  }

  if (char_to_byte)
    char_to_byte->push_back(input.size());
  return true;
}

bool InspectYamlEvents(const std::string& utf8,
                       const SkinYamlLimits& limits,
                       std::vector<SkinYamlEvent>* events,
                       SkinYamlError* error,
                       std::string* error_detail) {
  if (events)
    events->clear();
  SetError(error, error_detail, SkinYamlError::kOk, "");

  if (utf8.size() > limits.max_bytes) {
    SetError(error, error_detail, SkinYamlError::kTooLarge,
             "YAML input exceeds size limit");
    return false;
  }

  size_t bom_bytes = 0;
  std::vector<size_t> char_to_byte;
  if (!BuildUtf8CharOffsetTable(utf8, &bom_bytes, &char_to_byte)) {
    SetError(error, error_detail, SkinYamlError::kInvalidUtf8,
             "YAML input is not valid UTF-8");
    return false;
  }

  ParserGuard guard;
  if (!guard.Init()) {
    SetError(error, error_detail, SkinYamlError::kParseError,
             "Failed to initialize libyaml parser");
    return false;
  }

  const unsigned char* input_ptr =
      reinterpret_cast<const unsigned char*>(utf8.data() + bom_bytes);
  const size_t input_len = utf8.size() - bom_bytes;
  yaml_parser_set_input_string(&guard.parser, input_ptr, input_len);
  yaml_parser_set_encoding(&guard.parser, YAML_UTF8_ENCODING);

  int depth = 0;
  int doc_count = 0;
  int scalar_values = 0;
  int mapping_keys = 0;
  // Track whether each open container is a mapping, and if so whether the next
  // child is a key (true) or value (false).
  struct ContainerState {
    bool is_mapping = false;
    bool expecting_key = false;
  };
  std::vector<ContainerState> stack;

  auto advance_parent_after_node = [&]() {
    if (!stack.empty() && stack.back().is_mapping) {
      stack.back().expecting_key = !stack.back().expecting_key;
    }
  };

  for (;;) {
    EventGuard ev;
    if (!yaml_parser_parse(&guard.parser, &ev.event)) {
      std::string msg =
          guard.parser.problem ? guard.parser.problem : "YAML parse error";
      SetError(error, error_detail, SkinYamlError::kParseError, msg);
      return false;
    }
    ev.valid = true;

    const yaml_event_type_t type = ev.event.type;
    SkinYamlEvent out_ev;
    out_ev.span = ConvertSpan(ev.event.start_mark, ev.event.end_mark,
                              char_to_byte);

    switch (type) {
      case YAML_STREAM_START_EVENT:
        out_ev.kind = SkinYamlEventKind::kStreamStart;
        if (events)
          events->push_back(std::move(out_ev));
        break;

      case YAML_STREAM_END_EVENT:
        out_ev.kind = SkinYamlEventKind::kStreamEnd;
        if (events)
          events->push_back(std::move(out_ev));
        return true;

      case YAML_DOCUMENT_START_EVENT:
        ++doc_count;
        if (limits.require_single_document && doc_count > 1) {
          SetError(error, error_detail, SkinYamlError::kMultipleDocuments,
                   "Multiple YAML documents are not allowed");
          return false;
        }
        out_ev.kind = SkinYamlEventKind::kDocumentStart;
        if (events)
          events->push_back(std::move(out_ev));
        break;

      case YAML_DOCUMENT_END_EVENT:
        out_ev.kind = SkinYamlEventKind::kDocumentEnd;
        if (events)
          events->push_back(std::move(out_ev));
        break;

      case YAML_ALIAS_EVENT:
        if (limits.reject_aliases) {
          SetError(error, error_detail, SkinYamlError::kAliasNotAllowed,
                   "YAML aliases are not allowed");
          return false;
        }
        out_ev.kind = SkinYamlEventKind::kAlias;
        if (ev.event.data.alias.anchor) {
          out_ev.anchor =
              reinterpret_cast<const char*>(ev.event.data.alias.anchor);
        }
        advance_parent_after_node();
        if (events)
          events->push_back(std::move(out_ev));
        break;

      case YAML_SCALAR_EVENT: {
        const auto& sc = ev.event.data.scalar;
        if (limits.reject_tags && sc.tag != nullptr) {
          SetError(error, error_detail, SkinYamlError::kTagNotAllowed,
                   "Explicit YAML tags are not allowed");
          return false;
        }
        out_ev.kind = SkinYamlEventKind::kScalar;
        if (sc.value && sc.length > 0) {
          out_ev.value.assign(reinterpret_cast<const char*>(sc.value),
                              sc.length);
        }
        if (sc.anchor)
          out_ev.anchor = reinterpret_cast<const char*>(sc.anchor);
        if (sc.tag)
          out_ev.tag = reinterpret_cast<const char*>(sc.tag);
        out_ev.is_quoted = (sc.style == YAML_SINGLE_QUOTED_SCALAR_STYLE ||
                            sc.style == YAML_DOUBLE_QUOTED_SCALAR_STYLE);

        const bool in_key_pos =
            !stack.empty() && stack.back().is_mapping &&
            stack.back().expecting_key;
        if (in_key_pos) {
          if (limits.reject_merge_keys && !out_ev.is_quoted &&
              out_ev.value == "<<") {
            SetError(error, error_detail, SkinYamlError::kMergeKeyNotAllowed,
                     "YAML merge keys are not allowed");
            return false;
          }
          ++mapping_keys;
          if (mapping_keys > limits.max_scalars) {
            SetError(error, error_detail, SkinYamlError::kMaxScalarsExceeded,
                     "YAML exceeds maximum mapping entry count");
            return false;
          }
        } else {
          ++scalar_values;
          if (scalar_values > limits.max_scalars) {
            SetError(error, error_detail, SkinYamlError::kMaxScalarsExceeded,
                     "YAML exceeds maximum scalar value count");
            return false;
          }
        }
        advance_parent_after_node();
        if (events)
          events->push_back(std::move(out_ev));
        break;
      }

      case YAML_SEQUENCE_START_EVENT: {
        const auto& sq = ev.event.data.sequence_start;
        if (limits.reject_tags && sq.tag != nullptr) {
          SetError(error, error_detail, SkinYamlError::kTagNotAllowed,
                   "Explicit YAML tags are not allowed");
          return false;
        }
        if (!stack.empty() && stack.back().is_mapping &&
            stack.back().expecting_key) {
          SetError(error, error_detail, SkinYamlError::kNonScalarKey,
                   "Complex sequence mapping keys are not supported");
          return false;
        }
        ++depth;
        if (depth > limits.max_depth) {
          SetError(error, error_detail, SkinYamlError::kMaxDepthExceeded,
                   "YAML exceeds maximum nesting depth");
          return false;
        }
        out_ev.kind = SkinYamlEventKind::kSequenceStart;
        if (sq.anchor)
          out_ev.anchor = reinterpret_cast<const char*>(sq.anchor);
        if (sq.tag)
          out_ev.tag = reinterpret_cast<const char*>(sq.tag);
        out_ev.is_flow = (sq.style == YAML_FLOW_SEQUENCE_STYLE);
        stack.push_back({false, false});
        if (events)
          events->push_back(std::move(out_ev));
        break;
      }

      case YAML_SEQUENCE_END_EVENT:
        if (!stack.empty())
          stack.pop_back();
        --depth;
        advance_parent_after_node();
        out_ev.kind = SkinYamlEventKind::kSequenceEnd;
        if (events)
          events->push_back(std::move(out_ev));
        break;

      case YAML_MAPPING_START_EVENT: {
        const auto& mp = ev.event.data.mapping_start;
        if (limits.reject_tags && mp.tag != nullptr) {
          SetError(error, error_detail, SkinYamlError::kTagNotAllowed,
                   "Explicit YAML tags are not allowed");
          return false;
        }
        if (!stack.empty() && stack.back().is_mapping &&
            stack.back().expecting_key) {
          SetError(error, error_detail, SkinYamlError::kNonScalarKey,
                   "Complex mapping keys are not supported");
          return false;
        }
        ++depth;
        if (depth > limits.max_depth) {
          SetError(error, error_detail, SkinYamlError::kMaxDepthExceeded,
                   "YAML exceeds maximum nesting depth");
          return false;
        }
        out_ev.kind = SkinYamlEventKind::kMappingStart;
        if (mp.anchor)
          out_ev.anchor = reinterpret_cast<const char*>(mp.anchor);
        if (mp.tag)
          out_ev.tag = reinterpret_cast<const char*>(mp.tag);
        out_ev.is_flow = (mp.style == YAML_FLOW_MAPPING_STYLE);
        stack.push_back({true, true});
        if (events)
          events->push_back(std::move(out_ev));
        break;
      }

      case YAML_MAPPING_END_EVENT:
        if (!stack.empty())
          stack.pop_back();
        --depth;
        advance_parent_after_node();
        out_ev.kind = SkinYamlEventKind::kMappingEnd;
        if (events)
          events->push_back(std::move(out_ev));
        break;

      default:
        break;
    }
  }
}

namespace {

bool BuildNodeFromEvents(const std::vector<SkinYamlEvent>& events,
                         size_t* idx,
                         const SkinYamlLimits& limits,
                         SkinYamlNode* out,
                         SkinYamlError* error,
                         std::string* error_detail) {
  if (*idx >= events.size()) {
    SetError(error, error_detail, SkinYamlError::kParseError,
             "Unexpected end of YAML event stream");
    return false;
  }

  const SkinYamlEvent& ev = events[*idx];
  ++(*idx);

  if (ev.kind == SkinYamlEventKind::kScalar) {
    out->span = ev.span;
    out->is_quoted = ev.is_quoted;
    if (IsPlainNullScalar(ev.value, ev.is_quoted)) {
      out->kind = SkinYamlNode::Kind::kNull;
      out->scalar.clear();
    } else {
      out->kind = SkinYamlNode::Kind::kScalar;
      out->scalar = ev.value;
    }
    return true;
  }

  if (ev.kind == SkinYamlEventKind::kSequenceStart) {
    out->kind = SkinYamlNode::Kind::kSequence;
    out->is_flow = ev.is_flow;
    out->span = ev.span;
    while (*idx < events.size() &&
           events[*idx].kind != SkinYamlEventKind::kSequenceEnd) {
      SkinYamlNode item;
      if (!BuildNodeFromEvents(events, idx, limits, &item, error, error_detail))
        return false;
      out->seq.push_back(std::move(item));
    }
    if (*idx >= events.size() ||
        events[*idx].kind != SkinYamlEventKind::kSequenceEnd) {
      SetError(error, error_detail, SkinYamlError::kParseError,
               "Unterminated YAML sequence");
      return false;
    }
    out->span.end_byte = events[*idx].span.end_byte;
    out->span.end_line = events[*idx].span.end_line;
    out->span.end_column = events[*idx].span.end_column;
    ++(*idx);
    return true;
  }

  if (ev.kind == SkinYamlEventKind::kMappingStart) {
    out->kind = SkinYamlNode::Kind::kMapping;
    out->is_flow = ev.is_flow;
    out->span = ev.span;
    std::set<std::string> seen_keys;
    while (*idx < events.size() &&
           events[*idx].kind != SkinYamlEventKind::kMappingEnd) {
      const SkinYamlEvent& key_ev = events[*idx];
      if (key_ev.kind != SkinYamlEventKind::kScalar) {
        SetError(error, error_detail, SkinYamlError::kNonScalarKey,
                 "Mapping key must be a scalar");
        return false;
      }
      const std::string key = key_ev.value;
      ++(*idx);

      if (limits.reject_duplicate_keys && !seen_keys.insert(key).second) {
        SetError(error, error_detail, SkinYamlError::kDuplicateKey,
                 "Duplicate YAML mapping key: " + key);
        return false;
      }

      SkinYamlNode val;
      if (!BuildNodeFromEvents(events, idx, limits, &val, error, error_detail))
        return false;
      out->map.emplace_back(key, std::move(val));
    }
    if (*idx >= events.size() ||
        events[*idx].kind != SkinYamlEventKind::kMappingEnd) {
      SetError(error, error_detail, SkinYamlError::kParseError,
               "Unterminated YAML mapping");
      return false;
    }
    out->span.end_byte = events[*idx].span.end_byte;
    out->span.end_line = events[*idx].span.end_line;
    out->span.end_column = events[*idx].span.end_column;
    ++(*idx);
    return true;
  }

  SetError(error, error_detail, SkinYamlError::kParseError,
           "Unexpected YAML event");
  return false;
}

}  // namespace

bool ParseSkinYamlDocument(const std::string& utf8,
                           const SkinYamlLimits& limits,
                           SkinYamlNode* root,
                           SkinYamlError* error,
                           std::string* error_detail) {
  if (root)
    *root = SkinYamlNode{};

  std::vector<SkinYamlEvent> events;
  if (!InspectYamlEvents(utf8, limits, &events, error, error_detail))
    return false;

  size_t idx = 0;
  while (idx < events.size() &&
         events[idx].kind != SkinYamlEventKind::kDocumentStart) {
    ++idx;
  }
  if (idx >= events.size()) {
    SetError(error, error_detail, SkinYamlError::kEmptyDocument,
             "YAML stream contains no document");
    return false;
  }
  ++idx;  // skip kDocumentStart

  if (idx >= events.size() ||
      events[idx].kind == SkinYamlEventKind::kDocumentEnd) {
    SetError(error, error_detail, SkinYamlError::kEmptyDocument,
             "YAML document is empty");
    return false;
  }

  SkinYamlNode parsed;
  if (!BuildNodeFromEvents(events, &idx, limits, &parsed, error, error_detail))
    return false;

  if (idx >= events.size() ||
      events[idx].kind != SkinYamlEventKind::kDocumentEnd) {
    SetError(error, error_detail, SkinYamlError::kParseError,
             "Unexpected trailing content in YAML document");
    return false;
  }

  if (root)
    *root = std::move(parsed);
  SetError(error, error_detail, SkinYamlError::kOk, "");
  return true;
}

}  // namespace weasel
