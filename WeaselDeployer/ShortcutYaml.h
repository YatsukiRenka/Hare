// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "CustomYamlPatch.h"

#include <rime_api.h>

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hare {

constexpr int kShortcutManagedMetadataVersion = 1;
constexpr const char* kShortcutMetadataKey = "hare_shortcuts";

enum class ShortcutManagedMode {
  kNone = 0,
  kAppend,
  kLocalProjection,
  kGlobalProjection,
  kDetachedProjection,
};

const char* ShortcutManagedModeString(ShortcutManagedMode mode);
ShortcutManagedMode ParseShortcutManagedMode(std::string_view s);

struct ShortcutManagedEntry {
  std::string id;
  std::string op;  // "add", "override", "disable", "edit", "delete"
  std::string semantic_id;
  size_t occurrence = 0;
  std::string source;
  std::string accept;
  std::string when;
  std::string action;
  std::string payload;
  std::string pair_id;
  bool enabled = true;
};

struct ShortcutOriginalFragment {
  std::string key;
  bool present = false;
  std::string raw_b64;
};

struct ShortcutProjectionExcluded {
  std::string semantic_id;
  size_t occurrence = 0;
  std::string source;
};

struct ShortcutManagedMetadata {
  bool present = false;
  bool valid = true;
  bool ownership_conflict = false;
  std::string diagnostic;

  int version = kShortcutManagedMetadataVersion;
  ShortcutManagedMode mode = ShortcutManagedMode::kNone;
  std::string target;
  std::string base_fingerprint;
  std::string managed_fingerprint;
  std::string append_target_key;
  std::vector<ShortcutManagedEntry> entries;
  std::vector<ShortcutOriginalFragment> original_fragments;
  std::vector<ShortcutProjectionExcluded> excluded;
  bool has_import_preset_original = false;
  bool import_preset_was_present = false;
  std::string import_preset_original;
};

struct NestedPatchSubkeysInfo {
  bool valid = true;
  bool has_parent_map = false;
  bool has_nested_ancestor = false;
  std::vector<std::pair<std::string, std::string>> flat_subkey_raw_values;
  std::string diagnostic;
};

struct ShortcutBindingItem {
  std::string when;
  std::string accept;
  std::string action;   // "send", "send_sequence", "toggle", "set_option", "unset_option", "select", or ""
  std::string payload;
  bool is_opaque = false;
  std::string opaque_canonical;
  std::string raw_yaml;
  std::string semantic_fingerprint;
  size_t occurrence = 0;
  std::string origin_hint;
};

// Deterministic structural serialization of a SkinYamlNode used to compare
// opaque extension bindings across YAML source and deployed RimeConfig.
std::string SerializeSkinYamlNodeCanonical(const weasel::SkinYamlNode& node,
                                           int depth = 0);

struct ShortcutBindingFamilyInspection {
  bool valid_yaml = true;
  bool supported = true;
  bool has_direct_bindings = false;
  bool has_append_bindings = false;
  bool has_import_preset = false;
  bool import_preset_is_null = false;
  std::string import_preset_value;
  bool has_indexed_or_overlapping = false;
  std::string diagnostic;
  std::vector<ShortcutBindingItem> direct_items;
  std::vector<ShortcutBindingItem> append_items;
};

// Computes canonical semantic fingerprint for a binding rule's normalized tuple.
std::string ComputeBindingSemanticId(std::string_view when,
                                     std::string_view accept,
                                     std::string_view action,
                                     std::string_view payload,
                                     std::string_view raw_fallback = {});

// Formats a single binding mapping item as inline flow YAML:
// { when: ..., accept: ..., <action>: ... }
std::string FormatShortcutBindingInlineYaml(const ShortcutBindingItem& item);

// Parses one binding mapping node from SkinYaml into ShortcutBindingItem.
bool ParseShortcutBindingNode(const weasel::SkinYamlNode& node,
                              std::string_view raw_slice,
                              ShortcutBindingItem* out_item);

// Inspects key_binder/bindings family ownership inside a *.custom.yaml file.
ShortcutBindingFamilyInspection InspectShortcutBindingFamily(
    std::string_view original_utf8,
    ConfigTargetKind target_kind);

// Parses and validates top-level `hare_shortcuts` managed metadata, checking
// version, target identity, Base64URL restoration fragments, and managed SHA-256
// fingerprint against live owned spans in `original_utf8`.
ShortcutManagedMetadata ParseShortcutManagedMetadata(
    std::string_view original_utf8,
    const ConfigTarget& target);

// Computes SHA-256 fingerprint over owned patch entries and metadata operation
// identities to detect out-of-band edits to Hare-managed regions.
std::string ComputeShortcutManagedFingerprint(
    std::string_view yaml_utf8,
    const ShortcutManagedMetadata& meta);

// Serializes `hare_shortcuts` metadata into top-level block YAML.
std::string SerializeShortcutManagedMetadataYaml(
    const ShortcutManagedMetadata& meta);

// Appends one or more binding items into key_binder/bindings/+ (or existing
// unambiguous direct/append list preserving block/flow style).
PatchResult AppendShortcutBindingsLossless(
    std::string_view original_utf8,
    ConfigTargetKind target_kind,
    const std::vector<ShortcutBindingItem>& new_items,
    const ShortcutManagedMetadata* updated_meta,
    RimeApi* rime = nullptr);

// Edits a specific binding item's scalar fields in place by exact occurrence
// within `patch:key_binder/bindings` or `patch:key_binder/bindings/+`.
PatchResult EditShortcutBindingInPlace(
    std::string_view original_utf8,
    ConfigTargetKind target_kind,
    bool in_append_list,
    size_t item_index,
    const ShortcutBindingItem& replacement,
    const ShortcutManagedMetadata* updated_meta,
    RimeApi* rime = nullptr);

// Removes a specific binding item by exact occurrence from either
// `patch:key_binder/bindings` or `patch:key_binder/bindings/+`.
PatchResult RemoveShortcutBindingItem(
    std::string_view original_utf8,
    ConfigTargetKind target_kind,
    bool in_append_list,
    size_t item_index,
    const ShortcutManagedMetadata* updated_meta,
    RimeApi* rime = nullptr);

// Materializes a binding projection (`global_projection`, `local_projection`,
// or `detached_projection`). For `detached_projection`, writes an ACTUAL YAML
// null (`~`) for `key_binder/import_preset` and preserves `preserved_kb_fields`.
PatchResult ApplyShortcutProjectionYaml(
    std::string_view original_utf8,
    const ConfigTarget& target,
    ShortcutManagedMode mode,
    const std::vector<ShortcutBindingItem>& materialized_items,
    const std::map<std::string, std::string>& preserved_kb_raw_fields,
    const ShortcutManagedMetadata& meta,
    RimeApi* rime = nullptr);

// Applies staged patch ops (removing conflicting ancestor/child keys before
// setting replacements) and reparses between stages.
PatchResult ApplyStagedCustomYamlOps(
    std::string_view original_utf8,
    ConfigTargetKind target_kind,
    const std::vector<PatchOp>& remove_stage,
    const std::vector<PatchOp>& set_stage,
    RimeApi* rime = nullptr);

// Restores inheritance for a verified `hare_shortcuts` managed document,
// recovering original_fragments while retaining independent user edits outside
// owned paths and removing empty metadata.
PatchResult RestoreShortcutInheritance(
    std::string_view original_utf8,
    const ConfigTarget& target,
    RimeApi* rime = nullptr);

// Rebases a managed projection onto a newly verified source list and
// base_fingerprint, reapplying active managed entries and excluded identities.
PatchResult RebaseShortcutProjection(
    std::string_view original_utf8,
    const ConfigTarget& target,
    const std::vector<ShortcutBindingItem>& new_base_items,
    const std::string& new_base_fingerprint,
    const std::map<std::string, std::string>& preserved_kb_raw_fields,
    RimeApi* rime = nullptr);

// Updates ONLY the `hare_shortcuts` metadata top-level mapping while keeping
// `patch:` intact.
PatchResult WriteShortcutManagedMetadata(
    std::string_view original_utf8,
    ConfigTargetKind target_kind,
    const ShortcutManagedMetadata& meta,
    RimeApi* rime = nullptr);

// Captures exact original raw value fragments (including trailing inline
// comments) for the specified allowlisted patch keys.
bool CaptureOriginalKeyBinderFragments(
    std::string_view original_utf8,
    ConfigTargetKind target_kind,
    const std::vector<std::string>& keys_to_capture,
    std::vector<ShortcutOriginalFragment>* out_fragments,
    std::string* out_diag = nullptr);

// Extracts original direct/append binding items recorded in
// `meta.original_fragments` so projection rebasing preserves hand-written user
// rules in their original merge order.
bool ExtractOriginalFragmentBindings(
    const ShortcutManagedMetadata& meta,
    ConfigTargetKind target_kind,
    bool* out_has_direct,
    std::vector<ShortcutBindingItem>* out_direct_items,
    std::vector<ShortcutBindingItem>* out_append_items,
    std::string* out_diag = nullptr);

// Inspects how a mapping patch key (e.g. "ascii_composer/switch_key") is
// currently spelled in `patch:`: as a parent mapping, flat slash subkeys, or
// blocked by a nested ancestor mapping.
NestedPatchSubkeysInfo InspectExistingPatchSubkeys(
    std::string_view original_utf8,
    std::string_view parent_patch_key);

// Losslessly updates or removes entries inside a mapping patch key such as
// `ascii_composer/switch_key` or `selector/bindings` without ever emitting
// overlapping parent+child removals. Preserves unknown keys and comments.
PatchResult PatchNestedMappingKeyLossless(
    std::string_view original_utf8,
    ConfigTargetKind target_kind,
    std::string_view parent_patch_key,
    const std::vector<std::pair<std::string, std::string>>& updates,
    const std::vector<std::string>& removals,
    RimeApi* rime = nullptr);

// Encodes/decodes exact UTF-8 byte fragments using Base64URL for restoration.
std::string EncodeShortcutFragment(std::string_view raw_bytes);
bool DecodeShortcutFragment(const std::string& b64, std::string* out_bytes);

}  // namespace hare
