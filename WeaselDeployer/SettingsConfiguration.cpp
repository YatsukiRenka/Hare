// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SettingsConfiguration.h"

#include "SymbolSettings.h"

#include <windows.h>
#include <bcrypt.h>

#include <set>
#include <utility>

#pragma comment(lib, "bcrypt.lib")

namespace hare {

namespace {

constexpr size_t kMaxEnumeratedSchemas = 512u;

bool ReadBoolConfig(RimeApi* rime,
                    const char* config_id,
                    const char* key,
                    bool default_val) {
  if (!rime || !RIME_PROVIDED(rime, config_open) ||
      !RIME_PROVIDED(rime, config_close) ||
      !RIME_PROVIDED(rime, config_get_bool)) {
    return default_val;
  }
  RimeConfig cfg = {nullptr};
  if (!rime->config_open(config_id, &cfg))
    return default_val;
  Bool val = default_val ? True : False;
  const Bool ok = rime->config_get_bool(&cfg, key, &val);
  rime->config_close(&cfg);
  return ok ? (val != False) : default_val;
}

std::string ReadUserPreviouslySelectedSchema(RimeApi* rime) {
  if (!rime || !RIME_PROVIDED(rime, user_config_open) ||
      !RIME_PROVIDED(rime, config_close) ||
      !RIME_PROVIDED(rime, config_get_string)) {
    return {};
  }
  RimeConfig user_cfg = {nullptr};
  if (!rime->user_config_open("user", &user_cfg))
    return {};
  char buf[256] = {};
  std::string out;
  if (rime->config_get_string(&user_cfg, "var/previously_selected_schema", buf,
                              sizeof(buf)) &&
      buf[0] != '\0') {
    out = buf;
  }
  rime->config_close(&user_cfg);
  return out;
}

}  // namespace

bool GenerateCsprngSessionToken(const char* prefix,
                                bool fail_for_test,
                                std::string* out_token) {
  if (!out_token)
    return false;
  out_token->clear();
  if (fail_for_test)
    return false;
  uint8_t raw[16] = {};
  if (::BCryptGenRandom(nullptr, raw, sizeof(raw),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
    return false;
  }
  static constexpr char kHex[] = "0123456789abcdef";
  const std::string pfx = prefix ? prefix : "tok_";
  out_token->reserve(pfx.size() + 32u);
  *out_token = pfx;
  for (uint8_t b : raw) {
    out_token->push_back(kHex[(b >> 4) & 0x0Fu]);
    out_token->push_back(kHex[b & 0x0Fu]);
  }
  return true;
}

bool IsValidOpaqueSessionToken(const std::string& token,
                               size_t min_len,
                               size_t max_len) {
  if (token.size() < min_len || token.size() > max_len)
    return false;
  for (unsigned char c : token) {
    const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                    (c >= 'A' && c <= 'Z') || c == '-' || c == '_';
    if (!ok)
      return false;
  }
  return true;
}

SchemaCatalogResult ReadSchemaCatalog(RimeApi* rime,
                                      const std::filesystem::path& user_dir,
                                      const std::filesystem::path& shared_dir,
                                      uint64_t catalog_generation) {
  SchemaCatalogResult res;
  res.catalog_generation = catalog_generation;
  if (!rime || !RIME_PROVIDED(rime, get_schema_list) ||
      !RIME_PROVIDED(rime, free_schema_list)) {
    res.error_code = "rime_api_unavailable";
    return res;
  }

  RimeSchemaList list = {};
  if (!rime->get_schema_list(&list)) {
    res.error_code = "schema_list_failed";
    return res;
  }

  std::set<std::string> seen;
  for (size_t i = 0; i < list.size && res.schemas.size() < kMaxEnumeratedSchemas;
       ++i) {
    const RimeSchemaListItem& item = list.list[i];
    if (!item.schema_id)
      continue;
    const std::string id(item.schema_id);
    if (!IsValidSchemaId(id) || !seen.insert(id).second)
      continue;
    SchemaTarget target;
    target.schema_id = id;
    target.display_name =
        (item.name && item.name[0] != '\0') ? std::string(item.name) : id;
    target.catalog_generation = catalog_generation;
    LocateVerifiedSourceSchemaFile(user_dir, shared_dir, id,
                                   &target.source_path);
    res.schemas.push_back(std::move(target));
  }
  rime->free_schema_list(&list);

  if (!res.schemas.empty()) {
    const bool fix_order =
        ReadBoolConfig(rime, "default", "switcher/fix_schema_list_order", false);
    if (fix_order) {
      res.selected_schema_id = res.schemas.front().schema_id;
    } else {
      const std::string prev = ReadUserPreviouslySelectedSchema(rime);
      if (!prev.empty() && seen.count(prev) > 0) {
        res.selected_schema_id = prev;
      } else {
        res.selected_schema_id = res.schemas.front().schema_id;
      }
    }
  }

  res.ok = true;
  return res;
}

CustomDocumentSnapshot ReadCustomDocumentSnapshot(
    const std::filesystem::path& user_dir,
    const ConfigTarget& target) {
  CustomDocumentSnapshot snap;
  snap.target = target;
  snap.display_filename = ConfigTargetFilename(target);
  if (!IsAllowedConfigTarget(target) || user_dir.empty()) {
    snap.ok = false;
    snap.editable = false;
    snap.diagnostic = "Invalid configuration target";
    return snap;
  }
  const std::filesystem::path path = ResolveConfigTargetPath(user_dir, target);
  snap.file_snapshot =
      ReadTargetFileSnapshot(path, &snap.utf8_bytes, &snap.sha256);
  if (snap.file_snapshot.state == weasel::FileHashState::kReadError) {
    snap.ok = false;
    snap.editable = false;
    snap.diagnostic = snap.file_snapshot.error_detail;
    return snap;
  }
  snap.has_bom = snap.utf8_bytes.size() >= 3u &&
                 static_cast<unsigned char>(snap.utf8_bytes[0]) == 0xEFu &&
                 static_cast<unsigned char>(snap.utf8_bytes[1]) == 0xBBu &&
                 static_cast<unsigned char>(snap.utf8_bytes[2]) == 0xBFu;
  snap.eol = "\r\n";
  for (size_t i = 0; i < snap.utf8_bytes.size(); ++i) {
    if (snap.utf8_bytes[i] == '\n') {
      snap.eol = (i > 0 && snap.utf8_bytes[i - 1] == '\r') ? "\r\n" : "\n";
      break;
    }
  }
  snap.ok = true;
  snap.editable = true;
  return snap;
}

}  // namespace hare
