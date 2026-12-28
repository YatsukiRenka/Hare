// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <HareSkinStyle.h>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace weasel {

enum class SkinYamlError {
  kOk = 0,
  kTooLarge,
  kInvalidUtf8,
  kParseError,
  kMultipleDocuments,
  kMaxDepthExceeded,
  kMaxScalarsExceeded,
  kDuplicateKey,
  kAliasNotAllowed,
  kTagNotAllowed,
  kMergeKeyNotAllowed,
  kNonScalarKey,
  kEmptyDocument,
};

struct SkinYamlLimits {
  size_t max_bytes = kSkinManifestMaxBytes;
  int max_depth = kSkinYamlMaxDepth;
  int max_scalars = kSkinYamlMaxScalars;
  bool reject_duplicate_keys = true;
  bool reject_aliases = true;
  bool reject_tags = true;
  bool reject_merge_keys = true;
  bool require_single_document = true;
};

struct SkinYamlSpan {
  size_t start_byte = 0;
  size_t end_byte = 0;
  size_t start_line = 0;
  size_t start_column = 0;
  size_t end_line = 0;
  size_t end_column = 0;
};

enum class SkinYamlEventKind {
  kStreamStart,
  kStreamEnd,
  kDocumentStart,
  kDocumentEnd,
  kAlias,
  kScalar,
  kSequenceStart,
  kSequenceEnd,
  kMappingStart,
  kMappingEnd,
};

struct SkinYamlEvent {
  SkinYamlEventKind kind = SkinYamlEventKind::kStreamStart;
  std::string value;
  std::string anchor;
  std::string tag;
  bool is_quoted = false;
  bool is_flow = false;
  SkinYamlSpan span;
};

struct SkinYamlNode {
  enum class Kind {
    kNull,
    kScalar,
    kSequence,
    kMapping,
  };

  Kind kind = Kind::kNull;
  std::string scalar;
  bool is_quoted = false;
  bool is_flow = false;
  SkinYamlSpan span;
  std::vector<SkinYamlNode> seq;
  std::vector<std::pair<std::string, SkinYamlNode>> map;

  const SkinYamlNode* Find(const std::string& key) const {
    if (kind != Kind::kMapping)
      return nullptr;
    for (const auto& entry : map) {
      if (entry.first == key)
        return &entry.second;
    }
    return nullptr;
  }
};

// Validates UTF-8 (allowing an optional leading UTF-8 BOM, rejecting UTF-16/32
// BOMs and embedded NUL bytes) and builds a character-index-to-byte-offset map
// for converting libyaml mark.index positions to exact UTF-8 byte offsets.
bool BuildUtf8CharOffsetTable(const std::string& input,
                              size_t* bom_bytes,
                              std::vector<size_t>* char_to_byte);

// Inspects YAML events through libyaml with exact UTF-8 byte spans and bounded
// size/depth/scalar checks. Reusable for source-preserving YAML edits.
bool InspectYamlEvents(const std::string& utf8,
                       const SkinYamlLimits& limits,
                       std::vector<SkinYamlEvent>* events,
                       SkinYamlError* error,
                       std::string* error_detail = nullptr);

// Parses a single bounded UTF-8 YAML document into a tree, enforcing skin
// manifest safety constraints (size, depth, scalar count, duplicate keys,
// aliases, tags, merge keys, single document).
bool ParseSkinYamlDocument(const std::string& utf8,
                           const SkinYamlLimits& limits,
                           SkinYamlNode* root,
                           SkinYamlError* error,
                           std::string* error_detail = nullptr);

}  // namespace weasel
