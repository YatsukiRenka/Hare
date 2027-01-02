// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "AdvancedSettings.h"

#include "ConfigurationPanel.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <utility>

namespace hare {

namespace {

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

bool HasUtf8Bom(std::string_view s) {
  return s.size() >= 3u && static_cast<unsigned char>(s[0]) == 0xEFu &&
         static_cast<unsigned char>(s[1]) == 0xBBu &&
         static_cast<unsigned char>(s[2]) == 0xBFu;
}

std::string DetectEolKind(std::string_view s) {
  bool saw_crlf = false;
  bool saw_lf = false;
  bool saw_cr = false;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\r') {
      if (i + 1u < s.size() && s[i + 1u] == '\n') {
        saw_crlf = true;
        ++i;
      } else {
        saw_cr = true;
      }
    } else if (s[i] == '\n') {
      saw_lf = true;
    }
  }
  const int kinds = (saw_crlf ? 1 : 0) + (saw_lf ? 1 : 0) + (saw_cr ? 1 : 0);
  if (kinds > 1 || saw_cr)
    return "mixed";
  if (saw_lf)
    return "\n";
  return "\r\n";
}

bool HasRimeDirectiveSegment(std::string_view path) {
  if (path.find('@') != std::string_view::npos ||
      path.find('+') != std::string_view::npos ||
      path.find(':') != std::string_view::npos) {
    return true;
  }
  size_t pos = 0;
  while (pos <= path.size()) {
    const size_t slash = path.find('/', pos);
    const std::string_view seg =
        (slash == std::string_view::npos) ? path.substr(pos)
                                          : path.substr(pos, slash - pos);
    if (seg.size() >= 2u && seg[0] == '_' && seg[1] == '_')
      return true;
    if (slash == std::string_view::npos)
      break;
    pos = slash + 1u;
  }
  return false;
}

bool VerifyEffectiveScalarMatches(RimeApi* api,
                                  RimeConfig* cfg,
                                  const std::string& path,
                                  const std::string& expected_val,
                                  std::string* out_err) {
  char buf[1024] = {};
  if (RIME_PROVIDED(api, config_get_string) &&
      api->config_get_string(cfg, path.c_str(), buf, sizeof(buf) - 1)) {
    if (std::string(buf) == expected_val)
      return true;
  }
  Bool b = False;
  if ((expected_val == "true" || expected_val == "false") &&
      RIME_PROVIDED(api, config_get_bool) &&
      api->config_get_bool(cfg, path.c_str(), &b)) {
    if ((b ? "true" : "false") == expected_val)
      return true;
  }
  int iv = 0;
  if (RIME_PROVIDED(api, config_get_int) &&
      api->config_get_int(cfg, path.c_str(), &iv)) {
    if (std::to_string(iv) == expected_val)
      return true;
  }
  if (out_err) {
    *out_err =
        "Deployed config does not reflect proposed patch entry at " + path;
  }
  return false;
}

// M5: Recursively verifies scalars, sequences (exact element count & order),
// and mapping items inside sequences (e.g. schema_list, switcher/hotkeys) in
// the compiled Rime config against the proposed patch tree.
bool VerifyEffectiveNodeMatches(RimeApi* api,
                                RimeConfig* cfg,
                                const std::string& path,
                                const weasel::SkinYamlNode& expected,
                                std::string* out_err) {
  if (expected.kind == weasel::SkinYamlNode::Kind::kMapping) {
    for (const auto& [k, v] : expected.map) {
      if (HasRimeDirectiveSegment(k))
        continue;
      const std::string full = path.empty() ? k : (path + "/" + k);
      if (!VerifyEffectiveNodeMatches(api, cfg, full, v, out_err))
        return false;
    }
    return true;
  }
  if (expected.kind == weasel::SkinYamlNode::Kind::kSequence) {
    if (path.empty())
      return true;
    if (!RIME_PROVIDED(api, config_list_size)) {
      if (out_err)
        *out_err = "rime->config_list_size unavailable to verify " + path;
      return false;
    }
    const size_t actual_len = api->config_list_size(cfg, path.c_str());
    if (actual_len != expected.seq.size()) {
      if (out_err) {
        *out_err = "Deployed sequence length mismatch at " + path +
                   " (expected " + std::to_string(expected.seq.size()) +
                   ", got " + std::to_string(actual_len) + ")";
      }
      return false;
    }
    for (size_t i = 0; i < expected.seq.size(); ++i) {
      const std::string elem_path = path + "/@" + std::to_string(i);
      if (!VerifyEffectiveNodeMatches(api, cfg, elem_path, expected.seq[i],
                                      out_err)) {
        return false;
      }
    }
    return true;
  }
  if (expected.kind == weasel::SkinYamlNode::Kind::kScalar) {
    if (path.empty())
      return true;
    return VerifyEffectiveScalarMatches(api, cfg, path, expected.scalar,
                                        out_err);
  }
  return true;
}

bool HasMeaningfulContent(std::string_view bytes) {
  const size_t bom = HasUtf8Bom(bytes) ? 3u : 0u;
  for (size_t i = bom; i < bytes.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(bytes[i]);
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
      return true;
  }
  return false;
}

bool VerifyEffectivePatchReflectsProposed(
    RimeApi* api,
    RimeConfig* cfg,
    std::string_view proposed_bytes,
    std::string* out_err) {
  if (!api || !cfg || !HasMeaningfulContent(proposed_bytes))
    return true;
  weasel::SkinYamlLimits limits;
  limits.max_bytes = kCustomYamlMaxBytes;
  limits.max_depth = kCustomYamlMaxDepth;
  limits.max_scalars = kCustomYamlMaxScalars;
  weasel::SkinYamlNode root;
  weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
  if (!weasel::ParseSkinYamlDocument(std::string(proposed_bytes), limits, &root,
                                     &yerr, nullptr) ||
      root.kind != weasel::SkinYamlNode::Kind::kMapping) {
    return true;
  }
  const weasel::SkinYamlNode* patch = root.Find("patch");
  if (!patch || patch->kind != weasel::SkinYamlNode::Kind::kMapping)
    return true;

  return VerifyEffectiveNodeMatches(api, cfg, "", *patch, out_err);
}

bool IsValidUtf8NoNul(std::string_view s) {
  if (s.find('\0') != std::string_view::npos)
    return false;
  if (s.empty())
    return true;
  const int wlen = ::MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()),
      nullptr, 0);
  return wlen > 0;
}

bool ContainsManagedTopLevelRegion(std::string_view bytes) {
  return bytes.find("hare_stage9") != std::string_view::npos ||
         bytes.find("hare_symbols") != std::string_view::npos ||
         bytes.find("hare_shortcuts") != std::string_view::npos;
}

bool ProbeFileSizeNoReparse(const std::filesystem::path& path,
                            bool* out_exists,
                            uint64_t* out_size,
                            std::string* out_err) {
  if (out_exists)
    *out_exists = false;
  if (out_size)
    *out_size = 0;
  const DWORD attrs = ::GetFileAttributesW(path.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES) {
    const DWORD err = ::GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
      return true;
    if (out_err)
      *out_err = "Failed to inspect target file";
    return false;
  }
  if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
      (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    if (out_exists)
      *out_exists = true;
    if (out_err)
      *out_err = "Target path is a directory or reparse point";
    return false;
  }
  HANDLE h = ::CreateFileW(
      path.c_str(), FILE_READ_ATTRIBUTES,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
      nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    if (out_exists)
      *out_exists = true;
    if (out_err)
      *out_err = "Failed to open target file attributes";
    return false;
  }
  BY_HANDLE_FILE_INFORMATION info{};
  const BOOL ok = ::GetFileInformationByHandle(h, &info);
  ::CloseHandle(h);
  if (!ok || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
    if (out_exists)
      *out_exists = true;
    if (out_err)
      *out_err = "Target file failed reparse check";
    return false;
  }
  if (out_exists)
    *out_exists = true;
  if (out_size) {
    *out_size =
        (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
  }
  return true;
}

}  // namespace

AdvancedDocumentSnapshot OpenAdvancedDocument(
    const std::filesystem::path& user_dir,
    const ConfigTarget& target,
    RimeApi* rime) {
  AdvancedDocumentSnapshot snap;
  snap.target = target;

  if (!IsAllowedConfigTarget(target)) {
    snap.code = "validation_failed";
    snap.diagnostic = "Target is outside the allowlist";
    return snap;
  }
  // H8: Strictly verify schema target membership against freshly enumerated
  // enabled schemas (never fall back when rime is null or enumeration fails).
  if (target.kind == ConfigTargetKind::kSchema &&
      (!rime || !IsEnumeratedEnabledSchema(rime, target.schema_id))) {
    snap.code = "validation_failed";
    snap.diagnostic = "Schema target is not an enumerated enabled schema";
    snap.editable = false;
    return snap;
  }
  snap.display_filename = ConfigTargetFilename(target);
  const std::filesystem::path path = ResolveConfigTargetPath(user_dir, target);
  if (path.empty()) {
    snap.code = "validation_failed";
    snap.diagnostic = "Unsafe target path";
    return snap;
  }

  bool exists = false;
  uint64_t fsize = 0;
  std::string probe_err;
  if (!ProbeFileSizeNoReparse(path, &exists, &fsize, &probe_err)) {
    snap.code = "read_failed";
    snap.diagnostic = probe_err;
    snap.editable = false;
    return snap;
  }
  snap.actual_file_size = fsize;

  if (exists && fsize > kAdvancedDocumentMaxBytes) {
    // SPEC-STAGE9 §11.2: Files > 256 KiB open read-only with clear diagnostic
    // without touching disk!
    snap.ok = true;
    snap.code = "ok";
    snap.editable = false;
    snap.oversized_readonly = true;
    snap.diagnostic =
        "File exceeds 256 KiB safety limit; switched to read-only diagnostic mode";
    snap.file_snapshot.state = weasel::FileHashState::kPresent;
    return snap;
  }

  std::string raw;
  std::string sha;
  snap.file_snapshot =
      ReadTargetFileSnapshot(path, &raw, &sha, kAdvancedDocumentMaxBytes);
  if (snap.file_snapshot.state == weasel::FileHashState::kReadError) {
    snap.code = "read_failed";
    snap.diagnostic = snap.file_snapshot.error_detail.empty()
                          ? "Failed to read target file"
                          : snap.file_snapshot.error_detail;
    snap.editable = false;
    return snap;
  }

  if (snap.file_snapshot.state == weasel::FileHashState::kPresent &&
      !IsValidUtf8NoNul(raw)) {
    snap.ok = true;
    snap.code = "ok";
    snap.editable = false;
    snap.diagnostic =
        "File contains invalid UTF-8 or embedded NUL bytes; read-only mode";
    return snap;
  }

  snap.raw_bytes = std::move(raw);
  snap.sha256 = std::move(sha);
  snap.has_bom = HasUtf8Bom(snap.raw_bytes);
  snap.eol = DetectEolKind(snap.raw_bytes);
  snap.has_managed_regions = ContainsManagedTopLevelRegion(snap.raw_bytes);
  snap.editable = true;

  // Check initial syntax without blocking repair!
  if (!snap.raw_bytes.empty()) {
    const auto val = ValidateCustomYaml(snap.raw_bytes, target.kind, rime);
    if (!val.ok) {
      snap.initial_syntax_invalid = true;
      snap.initial_error_line = val.line;
      snap.initial_error_column = val.column;
      snap.initial_error_diagnostic = val.diagnostic;
    }
  }

  snap.ok = true;
  snap.code = "ok";
  return snap;
}

AdvancedTextValidationResult ValidateAdvancedTextDraft(
    std::string_view proposed_bytes,
    std::string_view original_bytes,
    const ConfigTarget& target,
    RimeApi* rime) {
  AdvancedTextValidationResult res;
  if (!IsAllowedConfigTarget(target)) {
    res.code = "validation_failed";
    res.diagnostic = "Disallowed configuration target";
    return res;
  }
  if (proposed_bytes.size() > kAdvancedDocumentMaxBytes) {
    res.code = "validation_failed";
    res.diagnostic = "Proposed document exceeds 256 KiB safety limit";
    return res;
  }
  if (!IsValidUtf8NoNul(proposed_bytes)) {
    res.code = "validation_failed";
    res.diagnostic = "Proposed document contains invalid UTF-8 or embedded NUL";
    return res;
  }

  ComputeSha256HexString(proposed_bytes, &res.sha256);

  if (HasMeaningfulContent(original_bytes) &&
      !HasMeaningfulContent(proposed_bytes)) {
    res.empty_transition_warning = true;
  }
  if (ContainsManagedTopLevelRegion(original_bytes) ||
      ContainsManagedTopLevelRegion(proposed_bytes)) {
    res.managed_region_warning = true;
  }

  if (HasMeaningfulContent(proposed_bytes)) {
    const auto val = ValidateCustomYaml(proposed_bytes, target.kind, rime);
    if (!val.ok) {
      res.ok = false;
      res.code = val.code.empty() ? "validation_failed" : val.code;
      res.line = val.line;
      res.column = val.column;
      res.diagnostic = val.diagnostic;
      return res;
    }
  }

  res.ok = true;
  res.code = "ok";
  return res;
}

AdvancedTextApplyResult ExecuteAdvancedTextApplyTransaction(
    const AdvancedTextApplyRequest& request,
    RimeApi* rime,
    const SettingsDeploymentHooks& hooks) {
  AdvancedTextApplyResult res;
  if (!rime || !RIME_PROVIDED(rime, config_open)) {
    res.code = ConfigTransactionCode::kDeployFailed;
    res.phase = "validate";
    res.diagnostic = "RimeApi unavailable";
    return res;
  }
  if (!IsAllowedConfigTarget(request.target)) {
    res.code = ConfigTransactionCode::kValidationFailed;
    res.phase = "validate";
    res.diagnostic = "Disallowed configuration target";
    return res;
  }
  // H8: Verify schema target membership against host-enumerated schemas.
  if (request.target.kind == ConfigTargetKind::kSchema &&
      !IsEnumeratedEnabledSchema(rime, request.target.schema_id)) {
    res.code = ConfigTransactionCode::kValidationFailed;
    res.phase = "validate";
    res.diagnostic = "Schema target is not an enumerated enabled schema";
    return res;
  }
  if (hooks.check_user_dir_unchanged && !hooks.check_user_dir_unchanged()) {
    res.code = ConfigTransactionCode::kConflict;
    res.phase = "validate";
    res.diagnostic = "user_dir_changed";
    return res;
  }

  const std::filesystem::path target_path =
      ResolveConfigTargetPath(request.user_dir, request.target);
  std::string orig_bytes;
  std::string orig_sha;
  const weasel::FileHashSnapshot live_snap =
      ReadTargetFileSnapshot(target_path, &orig_bytes, &orig_sha,
                             kAdvancedDocumentMaxBytes);
  if (live_snap.state == weasel::FileHashState::kReadError ||
      !FileHashSnapshotsEqual(live_snap, request.expected_snapshot) ||
      (!request.expected_sha256.empty() &&
       orig_sha != request.expected_sha256)) {
    res.code = ConfigTransactionCode::kConflict;
    res.phase = "validate";
    res.diagnostic = "Target file changed externally";
    res.final_snapshot = live_snap;
    res.final_sha256 = orig_sha;
    return res;
  }

  const auto val = ValidateAdvancedTextDraft(request.proposed_bytes, orig_bytes,
                                             request.target, rime);
  if (!val.ok) {
    res.code = (val.code == "unsupported_yaml")
                   ? ConfigTransactionCode::kUnsupportedYaml
                   : ConfigTransactionCode::kValidationFailed;
    res.phase = "validate";
    res.error_line = val.line;
    res.error_column = val.column;
    res.diagnostic = val.diagnostic;
    return res;
  }

  if (val.empty_transition_warning && !request.confirm_empty_transition) {
    res.code = ConfigTransactionCode::kValidationFailed;
    res.phase = "validate";
    res.diagnostic =
        "Clearing a non-empty custom YAML requires explicit confirmation";
    return res;
  }

  // M3: If the original file had mixed CRLF/LF line endings and proposed_bytes
  // normalized them, require explicit user acknowledgement!
  if (live_snap.state == weasel::FileHashState::kPresent &&
      DetectEolKind(orig_bytes) == "mixed" &&
      DetectEolKind(request.proposed_bytes) != "mixed" &&
      !request.confirm_mixed_eol_normalization) {
    res.code = ConfigTransactionCode::kValidationFailed;
    res.phase = "validate";
    res.diagnostic =
        "Original file has mixed CRLF/LF line endings; explicit normalization "
        "acknowledgement is required";
    return res;
  }

  if (live_snap.state == weasel::FileHashState::kPresent &&
      orig_bytes == request.proposed_bytes) {
    res.code = ConfigTransactionCode::kUnchanged;
    res.phase = "validate";
    res.final_snapshot = live_snap;
    res.final_sha256 = orig_sha;
    return res;
  }

  // H9: Snapshot source dependency fingerprints before acquiring lock so
  // in-lock pre_publish_verify catches any drift while waiting for maintenance.
  std::filesystem::path expected_src_schema_path;
  weasel::FileHashSnapshot expected_src_schema_snap;
  std::string expected_src_schema_sha;
  std::filesystem::path expected_base_user_path;
  weasel::FileHashSnapshot expected_base_user_snap;
  std::string expected_base_user_sha;
  std::filesystem::path expected_base_shared_path;
  weasel::FileHashSnapshot expected_base_shared_snap;
  std::string expected_base_shared_sha;

  if (request.target.kind == ConfigTargetKind::kSchema) {
    if (!LocateVerifiedSourceSchemaFile(request.user_dir, request.shared_dir,
                                        request.target.schema_id,
                                        &expected_src_schema_path)) {
      res.code = ConfigTransactionCode::kDeployFailed;
      res.phase = "validate";
      res.diagnostic = "Verified source schema file could not be located";
      return res;
    }
    expected_src_schema_snap = ReadTargetFileSnapshot(
        expected_src_schema_path, nullptr, &expected_src_schema_sha,
        1024u * 1024u);
  } else {
    const wchar_t* base_name =
        (request.target.kind == ConfigTargetKind::kWeasel) ? L"weasel.yaml"
                                                           : L"default.yaml";
    expected_base_user_path = request.user_dir / base_name;
    expected_base_user_snap = ReadTargetFileSnapshot(
        expected_base_user_path, nullptr, &expected_base_user_sha,
        1024u * 1024u);
    if (!request.shared_dir.empty()) {
      expected_base_shared_path = request.shared_dir / base_name;
      expected_base_shared_snap = ReadTargetFileSnapshot(
          expected_base_shared_path, nullptr, &expected_base_shared_sha,
          1024u * 1024u);
    }
  }

  SettingsTransactionRequest tx;
  tx.user_dir = request.user_dir;
  tx.shared_dir = request.shared_dir;
  tx.target = request.target;
  tx.expected_snapshot = request.expected_snapshot;
  tx.expected_sha256 = request.expected_sha256;
  tx.proposed_bytes = request.proposed_bytes;
  const ConfigTarget target_copy = request.target;
  const std::filesystem::path user_dir_copy = request.user_dir;
  const std::filesystem::path shared_dir_copy = request.shared_dir;
  const std::string proposed_copy = request.proposed_bytes;
  tx.pre_publish_verify = [target_copy, user_dir_copy, shared_dir_copy, rime,
                           expected_src_schema_path, expected_src_schema_snap,
                           expected_src_schema_sha, expected_base_user_path,
                           expected_base_user_snap, expected_base_user_sha,
                           expected_base_shared_path, expected_base_shared_snap,
                           expected_base_shared_sha](
                              std::string* out_err) -> bool {
    if (!IsAllowedConfigTarget(target_copy)) {
      if (out_err)
        *out_err = "Target failed allowlist check inside lock";
      return false;
    }
    if (!IsSafeDirectoryNoReparse(user_dir_copy)) {
      if (out_err)
        *out_err = "User directory failed no-reparse check inside lock";
      return false;
    }
    if (target_copy.kind == ConfigTargetKind::kSchema) {
      if (!IsEnumeratedEnabledSchema(rime, target_copy.schema_id)) {
        if (out_err)
          *out_err = "Schema is no longer an enumerated enabled member";
        return false;
      }
      std::filesystem::path cur_src;
      if (!LocateVerifiedSourceSchemaFile(user_dir_copy, shared_dir_copy,
                                          target_copy.schema_id, &cur_src) ||
          cur_src != expected_src_schema_path) {
        if (out_err)
          *out_err = "Source schema file path changed inside lock";
        return false;
      }
      std::string cur_sha;
      const auto cur_snap =
          ReadTargetFileSnapshot(cur_src, nullptr, &cur_sha, 1024u * 1024u);
      if (!FileHashSnapshotsEqual(cur_snap, expected_src_schema_snap) ||
          cur_sha != expected_src_schema_sha) {
        if (out_err)
          *out_err = "Source schema file content drifted inside lock";
        return false;
      }
    } else {
      std::string cur_user_sha;
      const auto cur_user_snap = ReadTargetFileSnapshot(
          expected_base_user_path, nullptr, &cur_user_sha, 1024u * 1024u);
      if (!FileHashSnapshotsEqual(cur_user_snap, expected_base_user_snap) ||
          cur_user_sha != expected_base_user_sha) {
        if (out_err)
          *out_err = "Base YAML dependency in user_dir drifted inside lock";
        return false;
      }
      if (!expected_base_shared_path.empty()) {
        std::string cur_shared_sha;
        const auto cur_shared_snap = ReadTargetFileSnapshot(
            expected_base_shared_path, nullptr, &cur_shared_sha, 1024u * 1024u);
        if (!FileHashSnapshotsEqual(cur_shared_snap,
                                    expected_base_shared_snap) ||
            cur_shared_sha != expected_base_shared_sha) {
          if (out_err)
            *out_err = "Base YAML dependency in shared_dir drifted inside lock";
          return false;
        }
      }
      std::string col_detail;
      if (HasProtectedBaseFileCollision(
              user_dir_copy, shared_dir_copy, target_copy.kind,
              target_copy.kind == ConfigTargetKind::kDefault, &col_detail)) {
        if (out_err)
          *out_err = col_detail;
        return false;
      }
    }
    return true;
  };
  tx.verify_deployed = [target_copy, user_dir_copy, proposed_copy](
                           RimeApi* api, std::string* out_err) -> bool {
    // M5: Verify compiled build artifact exists and deployed effective config
    // reflects the proposed patch entries (preventing stale-build false pass!).
    std::filesystem::path build_file;
    if (target_copy.kind == ConfigTargetKind::kWeasel) {
      build_file = user_dir_copy / L"build" / L"weasel.yaml";
    } else if (target_copy.kind == ConfigTargetKind::kDefault) {
      build_file = user_dir_copy / L"build" / L"default.yaml";
    } else {
      std::wstring wsid;
      for (unsigned char c : target_copy.schema_id)
        wsid.push_back(static_cast<wchar_t>(c));
      build_file = user_dir_copy / L"build" / (wsid + L".schema.yaml");
    }
    if (ReadTargetFileSnapshot(build_file, nullptr, nullptr, 1024u * 1024u)
            .state != weasel::FileHashState::kPresent) {
      if (out_err)
        *out_err = "Compiled build artifact missing after deployment";
      return false;
    }

    ScopedRimeConfig cfg;
    cfg.rime = api;
    if (target_copy.kind == ConfigTargetKind::kWeasel) {
      cfg.open = api->config_open("weasel", &cfg.cfg) != False;
    } else if (target_copy.kind == ConfigTargetKind::kDefault) {
      cfg.open = api->config_open("default", &cfg.cfg) != False;
    } else {
      cfg.open = RIME_PROVIDED(api, schema_open) &&
                 api->schema_open(target_copy.schema_id.c_str(), &cfg.cfg) !=
                     False;
    }
    if (!cfg.open) {
      if (out_err)
        *out_err = "Deployed configuration could not be reopened";
      return false;
    }
    return VerifyEffectivePatchReflectsProposed(api, &cfg.cfg, proposed_copy,
                                                out_err);
  };

  const SettingsTransactionResult tx_res =
      ExecuteSettingsTransaction(tx, rime, hooks);
  res.code = tx_res.code;
  res.phase = tx_res.phase;
  res.diagnostic = tx_res.diagnostic;
  res.backup_dir = tx_res.backup_dir;
  res.backup_file = tx_res.backup_file;
  res.final_snapshot = tx_res.final_snapshot;
  res.final_sha256 = tx_res.final_sha256;
  res.final_snapshot_matches_published = tx_res.final_snapshot_matches_published;
  res.rolled_back = tx_res.rolled_back;
  res.recovery_required = tx_res.recovery_required;
  res.reload_pending = tx_res.reload_pending;
  res.reload_failed = tx_res.reload_failed;
  return res;
}

bool ChunkedTextUpload::Begin(std::string upload_token,
                              std::string document_token,
                              ConfigTarget target,
                              std::string revision_token,
                              size_t expected_bytes,
                              uint64_t now_ms,
                              std::string* out_error) {
  Reset();
  if (upload_token.empty() || document_token.empty() ||
      revision_token.empty() || !IsAllowedConfigTarget(target)) {
    if (out_error)
      *out_error = "Invalid upload parameters";
    return false;
  }
  if (expected_bytes > kAdvancedDocumentMaxBytes) {
    if (out_error)
      *out_error = "Upload size exceeds 256 KiB limit";
    return false;
  }
  upload_token_ = std::move(upload_token);
  document_token_ = std::move(document_token);
  target_ = std::move(target);
  revision_token_ = std::move(revision_token);
  expected_bytes_ = expected_bytes;
  received_bytes_ = 0;
  chunk_count_ = 0;
  last_activity_ms_ = now_ms;
  buffer_.clear();
  buffer_.reserve(expected_bytes);
  active_ = true;
  consumed_ = false;
  return true;
}

bool ChunkedTextUpload::IsExpired(uint64_t now_ms) const {
  if (!active_)
    return true;
  if (now_ms < last_activity_ms_)
    return false;
  return (now_ms - last_activity_ms_) > kAdvancedUploadExpiryMs;
}

bool ChunkedTextUpload::AppendPart(size_t offset,
                                   std::string_view base64url_data,
                                   uint64_t now_ms,
                                   size_t* out_next_offset,
                                   bool* out_complete,
                                   std::string* out_error) {
  if (!active_ || consumed_) {
    if (out_error)
      *out_error = "Upload session is not active";
    return false;
  }
  if (IsExpired(now_ms)) {
    Reset();
    if (out_error)
      *out_error = "Upload session expired";
    return false;
  }
  if (offset != received_bytes_) {
    if (out_error)
      *out_error = "Chunk offset mismatch (gap or duplicate)";
    return false;
  }
  if (chunk_count_ >= kAdvancedMaxChunks) {
    if (out_error)
      *out_error = "Chunk count exceeds maximum 86";
    return false;
  }
  // Base64URL encoded limit for 3,072 raw bytes is 4,096 chars.
  if (base64url_data.size() > 4096u) {
    if (out_error)
      *out_error = "Encoded chunk exceeds 4096 characters";
    return false;
  }

  std::vector<uint8_t> decoded;
  if (!base64url_data.empty()) {
    if (!DecodeBase64Url(std::string(base64url_data), &decoded)) {
      if (out_error)
        *out_error = "Invalid Base64URL chunk data";
      return false;
    }
  }
  if (decoded.size() > kAdvancedRawChunkMaxBytes) {
    if (out_error)
      *out_error = "Decoded chunk exceeds 3072 raw bytes";
    return false;
  }
  if (received_bytes_ + decoded.size() > expected_bytes_) {
    if (out_error)
      *out_error = "Chunk overflows declared total byte count";
    return false;
  }
  if (decoded.empty() && expected_bytes_ > 0) {
    if (out_error)
      *out_error = "Unexpected empty chunk for non-empty upload";
    return false;
  }

  buffer_.append(reinterpret_cast<const char*>(decoded.data()), decoded.size());
  received_bytes_ += decoded.size();
  ++chunk_count_;
  last_activity_ms_ = now_ms;
  // Invalidates any prior validation token when bytes change.
  validation_token_.clear();
  validated_sha256_.clear();

  if (out_next_offset)
    *out_next_offset = received_bytes_;
  if (out_complete)
    *out_complete = (received_bytes_ == expected_bytes_);
  return true;
}

void ChunkedTextUpload::BindValidation(std::string validation_token,
                                       std::string sha256) {
  validation_token_ = std::move(validation_token);
  validated_sha256_ = std::move(sha256);
}

bool ChunkedTextUpload::VerifyValidationToken(
    const std::string& validation_token,
    const std::string& expected_revision,
    uint64_t now_ms,
    std::string* out_error) const {
  if (!active_ || consumed_) {
    if (out_error)
      *out_error = "Upload already consumed or inactive";
    return false;
  }
  if (IsExpired(now_ms)) {
    if (out_error)
      *out_error = "Upload expired";
    return false;
  }
  if (!IsComplete()) {
    if (out_error)
      *out_error = "Upload is incomplete";
    return false;
  }
  if (revision_token_ != expected_revision) {
    if (out_error)
      *out_error = "Revision mismatch";
    return false;
  }
  if (validation_token_.empty() || validation_token != validation_token_) {
    if (out_error)
      *out_error = "Invalid or stale validation token";
    return false;
  }
  std::string cur_sha;
  if (!ComputeSha256HexString(buffer_, &cur_sha) ||
      cur_sha != validated_sha256_) {
    if (out_error)
      *out_error = "Uploaded bytes digest mismatch";
    return false;
  }
  return true;
}

void ChunkedTextUpload::MarkConsumed() {
  consumed_ = true;
  active_ = false;
  validation_token_.clear();
  validated_sha256_.clear();
  buffer_.clear();
}

void ChunkedTextUpload::Reset() {
  active_ = false;
  consumed_ = false;
  upload_token_.clear();
  document_token_.clear();
  target_ = ConfigTarget{};
  revision_token_.clear();
  expected_bytes_ = 0;
  received_bytes_ = 0;
  chunk_count_ = 0;
  last_activity_ms_ = 0;
  buffer_.clear();
  validation_token_.clear();
  validated_sha256_.clear();
}

}  // namespace hare
