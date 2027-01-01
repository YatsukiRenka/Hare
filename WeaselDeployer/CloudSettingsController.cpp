// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "CloudSettingsController.h"

#include <windows.h>

#include "CloudCrypto.h"
#include "Configurator.h"
#include "HareCloudSync.h"

#include <limits>
#include <utility>

namespace hare {

namespace {

const char* KeySetupStatusCode(KeySetupResult result) {
  switch (result) {
    case KeySetupResult::kOk:
      return "key_ok";
    case KeySetupResult::kPasswordTooShort:
      return "key_short";
    case KeySetupResult::kNoBackend:
      return "key_no_backend";
    case KeySetupResult::kWrongPassword:
      return "key_wrong_password";
    case KeySetupResult::kKeyGenerationFailed:
      return "key_generate_failed";
    case KeySetupResult::kPublishFailed:
      return "key_publish_failed";
    case KeySetupResult::kCacheFailed:
      return "key_cache_failed";
    case KeySetupResult::kStorageUnreachable:
    default:
      return "key_unreachable";
  }
}

bool ValidateInterval(int minutes) {
  return minutes >= 0 && minutes <= static_cast<int>(kMaxIntervalMinutes);
}

void MergeEmptySecrets(SyncConfig* target, const SyncConfig& stored) {
  if (target->access_key.empty())
    target->access_key = stored.access_key;
  if (target->secret_key.empty())
    target->secret_key = stored.secret_key;
  if (target->dav_password.empty())
    target->dav_password = stored.dav_password;
  if (target->worker_token.empty())
    target->worker_token = stored.worker_token;
}

}  // namespace

void SecureWipeString(std::string* value) {
  if (value && !value->empty()) {
    ::SecureZeroMemory(value->data(), value->size());
    value->clear();
  }
}

void SecureWipeSyncConfig(SyncConfig* config) {
  if (!config)
    return;
  SecureWipeString(&config->access_key);
  SecureWipeString(&config->secret_key);
  SecureWipeString(&config->dav_password);
  SecureWipeString(&config->worker_token);
}

size_t CloudPasswordUtf16Length(std::string_view utf8) {
  if (utf8.empty())
    return 0;
  if (utf8.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) {
    return 0;
  }
  const int units = ::MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
      static_cast<int>(utf8.size()), nullptr, 0);
  return units > 0 ? static_cast<size_t>(units) : 0;
}

SecretString::~SecretString() {
  SecureWipeString(&value);
}

SecretSyncConfig::~SecretSyncConfig() {
  SecureWipeSyncConfig(&config);
}

CloudDraft::~CloudDraft() {
  WipeSecrets();
}

void CloudDraft::WipeSecrets() {
  SecureWipeString(&access_key);
  SecureWipeString(&secret_key);
  SecureWipeString(&dav_password);
  SecureWipeString(&worker_token);
}

SyncConfig CloudDraft::ToSyncConfig() const {
  SyncConfig config;
  config.backend = backend;
  config.local_dir = local_dir;
  config.endpoint = endpoint;
  config.bucket = bucket;
  config.prefix = prefix.empty() ? "hare/" : prefix;
  config.access_key = access_key;
  config.secret_key = secret_key;
  config.dav_url = dav_url;
  config.dav_username = dav_username;
  config.dav_password = dav_password;
  config.worker_url = worker_url;
  config.worker_token = worker_token;
  return config;
}

CloudSecretInput::~CloudSecretInput() {
  Wipe();
}

void CloudSecretInput::Wipe() {
  SecureWipeString(&password);
  SecureWipeString(&confirm_password);
}

CloudSettingsController::CloudSettingsController(
    CloudControllerCallbacks callbacks)
    : callbacks_(std::move(callbacks)), alive_(std::make_shared<bool>(true)) {}

CloudSnapshot CloudSettingsController::BuildRedactedSnapshotFromOps(
    const CloudSettingsOps& ops) {
  CloudSnapshot target;
  if (ops.load_for_editing) {
    SecretSyncConfig cfg(ops.load_for_editing());
    target.backend = cfg.config.backend;
    target.local_dir = cfg.config.local_dir;
    target.endpoint = cfg.config.endpoint;
    target.bucket = cfg.config.bucket;
    target.prefix = cfg.config.prefix;
    target.dav_url = cfg.config.dav_url;
    target.dav_username = cfg.config.dav_username;
    target.worker_url = cfg.config.worker_url;
    target.has_access_key = !cfg.config.access_key.empty();
    target.has_secret_key = !cfg.config.secret_key.empty();
    target.has_dav_password = !cfg.config.dav_password.empty();
    target.has_worker_token = !cfg.config.worker_token.empty();
  }
  if (ops.has_cached_data_key) {
    target.has_data_key = ops.has_cached_data_key();
  }
  if (ops.read_interval_minutes) {
    target.interval_minutes = static_cast<int>(ops.read_interval_minutes());
  }
  if (ops.read_sync_on_startup) {
    target.sync_on_startup = ops.read_sync_on_startup();
  }
  if (ops.read_installation_id) {
    target.installation_id = ops.read_installation_id();
  }
  if (ops.read_sync_dir) {
    target.sync_dir = ops.read_sync_dir();
  }
  target.loaded = true;
  return target;
}

void CloudSettingsController::ApplyFullRefreshedFields(
    const CloudSnapshot& refreshed) {
  snapshot_.backend = refreshed.backend;
  snapshot_.local_dir = refreshed.local_dir;
  snapshot_.endpoint = refreshed.endpoint;
  snapshot_.bucket = refreshed.bucket;
  snapshot_.prefix = refreshed.prefix;
  snapshot_.dav_url = refreshed.dav_url;
  snapshot_.dav_username = refreshed.dav_username;
  snapshot_.worker_url = refreshed.worker_url;
  snapshot_.interval_minutes = refreshed.interval_minutes;
  snapshot_.sync_on_startup = refreshed.sync_on_startup;
  ApplyMetadataOnlyFields(refreshed);
}

void CloudSettingsController::ApplyMetadataOnlyFields(
    const CloudSnapshot& refreshed) {
  snapshot_.has_access_key = refreshed.has_access_key;
  snapshot_.has_secret_key = refreshed.has_secret_key;
  snapshot_.has_dav_password = refreshed.has_dav_password;
  snapshot_.has_worker_token = refreshed.has_worker_token;
  snapshot_.has_data_key = refreshed.has_data_key;
  snapshot_.installation_id = refreshed.installation_id;
  snapshot_.sync_dir = refreshed.sync_dir;
  snapshot_.loaded = refreshed.loaded;
}

void CloudSettingsController::Load() {
  const CloudSnapshot refreshed = BuildRedactedSnapshotFromOps(callbacks_.ops);
  ApplyFullRefreshedFields(refreshed);
  snapshot_.projection = CloudSnapshotProjection::kInitialLoad;
  snapshot_.clear_secrets = true;
  snapshot_.clear_passwords = true;
  snapshot_.config_committed = false;
  snapshot_.config_saved_with_key_error = false;
  if (snapshot_.status_level != "busy") {
    snapshot_.status_level.clear();
    snapshot_.status_code.clear();
  }
  EmitState();
  snapshot_.clear_secrets = false;
  snapshot_.clear_passwords = false;
  snapshot_.projection = CloudSnapshotProjection::kStatusOnly;
}

bool CloudSettingsController::LoadAsync() {
  TaskOutcome failure;
  failure.is_initial_load = false;
  failure.level = "error";
  failure.code = "load_failed";

  CloudSettingsOps ops = callbacks_.ops;
  return SubmitCloudJob(
      SettingsJobKind::kCloudRead, "busy_load", failure,
      [ops = std::move(ops)]() -> TaskOutcome {
        TaskOutcome out;
        out.ok = true;
        out.is_initial_load = true;
        out.has_refreshed = true;
        out.clear_secrets = true;
        out.clear_passwords = true;
        out.refreshed = BuildRedactedSnapshotFromOps(ops);
        out.level.clear();
        out.code.clear();
        return out;
      });
}

bool CloudSettingsController::RefreshMetadataAsync() {
  if (!callbacks_.worker)
    return false;
  auto refreshed = std::make_shared<CloudSnapshot>();
  std::weak_ptr<bool> weak_alive = alive_;
  CloudSettingsOps ops = callbacks_.ops;
  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      SettingsJobKind::kCloudRead,
      [ops = std::move(ops), refreshed]() {
        *refreshed = BuildRedactedSnapshotFromOps(ops);
      },
      [this, weak_alive, refreshed](bool work_ok) {
        if (weak_alive.expired() || !work_ok || !refreshed->loaded)
          return;
        ApplyMetadataOnlyFields(*refreshed);
        snapshot_.projection = CloudSnapshotProjection::kStatusOnly;
        snapshot_.clear_secrets = false;
        snapshot_.clear_passwords = false;
        snapshot_.config_committed = false;
        EmitState();
      },
      /*exclusive=*/false);
  return submitted == SettingsSubmitResult::kAccepted;
}

bool CloudSettingsController::Save(CloudDraft draft) {
  if (!ValidateInterval(draft.interval_minutes)) {
    draft.WipeSecrets();
    snapshot_.projection = CloudSnapshotProjection::kStatusOnly;
    snapshot_.config_committed = false;
    snapshot_.config_saved_with_key_error = false;
    snapshot_.clear_secrets = false;
    snapshot_.clear_passwords = false;
    snapshot_.status_level = "error";
    snapshot_.status_code = "interval_invalid";
    EmitState();
    return false;
  }

  const uint64_t submitted_revision = draft_revision_;
  auto secret_cfg = std::make_shared<SecretSyncConfig>(draft.ToSyncConfig());
  draft.WipeSecrets();
  const unsigned interval = static_cast<unsigned>(draft.interval_minutes);
  const bool on_startup = draft.sync_on_startup;

  TaskOutcome failure;
  failure.submitted_revision = submitted_revision;
  failure.level = "error";
  failure.code = "save_failed";

  CloudSettingsOps ops = callbacks_.ops;
  return SubmitCloudJob(
      SettingsJobKind::kCloudMutation, "busy_save", failure,
      [ops = std::move(ops), secret_cfg, interval, on_startup,
       submitted_revision]() -> TaskOutcome {
        TaskOutcome out;
        out.submitted_revision = submitted_revision;
        const bool ok =
            ops.save_config_and_schedule &&
            ops.save_config_and_schedule(secret_cfg->config, interval,
                                         on_startup);
        SecureWipeSyncConfig(&secret_cfg->config);
        out.ok = ok;
        out.config_committed = ok;
        out.clear_secrets = ok;
        out.level = ok ? "ok" : "error";
        out.code = ok ? "saved" : "save_failed";
        if (ok) {
          out.has_refreshed = true;
          out.refreshed = BuildRedactedSnapshotFromOps(ops);
        }
        return out;
      });
}

bool CloudSettingsController::Test(CloudDraft draft) {
  auto secret_cfg = std::make_shared<SecretSyncConfig>(draft.ToSyncConfig());
  draft.WipeSecrets();

  TaskOutcome failure;
  failure.level = "error";
  failure.code = "test_unreachable";

  auto load_fn = callbacks_.ops.load_for_editing;
  auto test_fn = callbacks_.ops.test_backend;
  return SubmitCloudJob(
      SettingsJobKind::kCloudMutation, "busy_test", failure,
      [load_fn, test_fn, secret_cfg]() -> TaskOutcome {
        if (load_fn) {
          SecretSyncConfig stored(load_fn());
          MergeEmptySecrets(&secret_cfg->config, stored.config);
        }
        TaskOutcome out;
        if (!test_fn) {
          SecureWipeSyncConfig(&secret_cfg->config);
          out.level = "error";
          out.code = "test_unreachable";
          return out;
        }
        const BackendTestResult res = test_fn(secret_cfg->config);
        SecureWipeSyncConfig(&secret_cfg->config);
        // Never clear transient UI secret inputs on Test so users can test
        // before clicking Save; native buffers are wiped immediately above.
        switch (res) {
          case BackendTestResult::kOk:
            out.ok = true;
            out.level = "ok";
            out.code = "test_ok";
            break;
          case BackendTestResult::kNotConfigured:
            out.level = "warn";
            out.code = "test_incomplete";
            break;
          case BackendTestResult::kUnreachable:
          default:
            out.level = "error";
            out.code = "test_unreachable";
            break;
        }
        return out;
      });
}

bool CloudSettingsController::SetKey(CloudDraft draft,
                                     CloudSecretInput secret) {
  if (!ValidateInterval(draft.interval_minutes)) {
    draft.WipeSecrets();
    secret.Wipe();
    snapshot_.projection = CloudSnapshotProjection::kStatusOnly;
    snapshot_.config_committed = false;
    snapshot_.config_saved_with_key_error = false;
    snapshot_.clear_secrets = false;
    snapshot_.clear_passwords = true;
    snapshot_.status_level = "error";
    snapshot_.status_code = "interval_invalid";
    EmitState();
    snapshot_.clear_passwords = false;
    return false;
  }
  if (secret.password != secret.confirm_password) {
    draft.WipeSecrets();
    secret.Wipe();
    snapshot_.projection = CloudSnapshotProjection::kStatusOnly;
    snapshot_.config_committed = false;
    snapshot_.config_saved_with_key_error = false;
    snapshot_.clear_secrets = false;
    snapshot_.clear_passwords = true;
    snapshot_.status_level = "error";
    snapshot_.status_code = "key_mismatch";
    EmitState();
    snapshot_.clear_passwords = false;
    return false;
  }
  if (CloudPasswordUtf16Length(secret.password) < kMinPasswordLength) {
    draft.WipeSecrets();
    secret.Wipe();
    snapshot_.projection = CloudSnapshotProjection::kStatusOnly;
    snapshot_.config_committed = false;
    snapshot_.config_saved_with_key_error = false;
    snapshot_.clear_secrets = false;
    snapshot_.clear_passwords = true;
    snapshot_.status_level = "error";
    snapshot_.status_code = "key_short";
    EmitState();
    snapshot_.clear_passwords = false;
    return false;
  }

  const uint64_t submitted_revision = draft_revision_;
  auto secret_cfg = std::make_shared<SecretSyncConfig>(draft.ToSyncConfig());
  draft.WipeSecrets();
  auto secret_pw = std::make_shared<SecretString>(std::move(secret.password));
  secret.Wipe();
  const unsigned interval = static_cast<unsigned>(draft.interval_minutes);
  const bool on_startup = draft.sync_on_startup;

  TaskOutcome failure;
  failure.submitted_revision = submitted_revision;
  failure.clear_passwords = true;
  failure.level = "error";
  failure.code = "key_unreachable";

  CloudSettingsOps ops = callbacks_.ops;
  return SubmitCloudJob(
      SettingsJobKind::kCloudMutation, "busy_key", failure,
      [ops = std::move(ops), secret_cfg, secret_pw, interval, on_startup,
       submitted_revision]() -> TaskOutcome {
        TaskOutcome out;
        out.submitted_revision = submitted_revision;
        out.clear_passwords = true;

        if (!ops.save_config_and_schedule ||
            !ops.save_config_and_schedule(secret_cfg->config, interval,
                                          on_startup)) {
          SecureWipeSyncConfig(&secret_cfg->config);
          SecureWipeString(&secret_pw->value);
          out.level = "error";
          out.code = "save_failed";
          return out;
        }
        SecureWipeSyncConfig(&secret_cfg->config);
        out.config_committed = true;
        out.clear_secrets = true;

        if (!ops.setup_data_key) {
          SecureWipeString(&secret_pw->value);
          out.config_saved_with_key_error = true;
          out.level = "error";
          out.code = "key_unreachable";
          out.has_refreshed = true;
          out.refreshed = BuildRedactedSnapshotFromOps(ops);
          return out;
        }

        const KeySetupResult setup = ops.setup_data_key(secret_pw->value);
        SecureWipeString(&secret_pw->value);
        out.ok = (setup == KeySetupResult::kOk);
        out.config_saved_with_key_error = !out.ok;
        out.level = out.ok ? "ok" : "error";
        out.code = KeySetupStatusCode(setup);
        out.has_refreshed = true;
        out.refreshed = BuildRedactedSnapshotFromOps(ops);
        return out;
      });
}

bool CloudSettingsController::Sync() {
  TaskOutcome failure;
  failure.level = "error";
  failure.code = "sync_failed";

  CloudSettingsOps ops = callbacks_.ops;
  return SubmitCloudJob(
      SettingsJobKind::kCloudSync, "busy_sync", failure,
      [ops = std::move(ops)]() -> TaskOutcome {
        TaskOutcome out;
        if (!ops.run_sync) {
          out.level = "error";
          out.code = "sync_failed";
          return out;
        }
        const SettingsSyncResult res = ops.run_sync();
        if (res.dir_changed) {
          out.level = "error";
          out.code = "sync_user_dir_changed";
        } else if (res.configurator_outcome == 0) {
          out.ok = true;
          out.level = "ok";
          out.code = "sync_ok";
        } else if (res.configurator_outcome == kCloudSyncFailed) {
          switch (res.cloud_error) {
            case CloudSyncError::kUnsupportedSnapshotFormat:
              out.level = "recovery";
              out.code = "sync_unsupported_snapshot_format";
              break;
            case CloudSyncError::kLocalRecoveryRequired:
              out.level = "recovery";
              out.code = "sync_local_recovery_required";
              break;
            default:
              out.level = "error";
              out.code = "sync_cloud_failed";
              break;
          }
        } else {
          out.level = "error";
          out.code = "sync_failed";
        }
        out.has_refreshed = true;
        out.refreshed = BuildRedactedSnapshotFromOps(ops);
        return out;
      });
}

bool CloudSettingsController::SubmitCloudJob(
    SettingsJobKind kind,
    const char* busy_code,
    TaskOutcome failure,
    std::function<TaskOutcome()> work) {
  if (snapshot_.busy ||
      (callbacks_.is_external_busy && callbacks_.is_external_busy()) ||
      (callbacks_.worker && callbacks_.worker->IsBusy())) {
    snapshot_.projection = CloudSnapshotProjection::kStatusOnly;
    snapshot_.config_committed = false;
    snapshot_.config_saved_with_key_error = false;
    snapshot_.clear_secrets = false;
    snapshot_.clear_passwords = false;
    snapshot_.status_level = "error";
    snapshot_.status_code = "busy_conflict";
    EmitState();
    return false;
  }
  if (!callbacks_.worker) {
    snapshot_.projection = CloudSnapshotProjection::kStatusOnly;
    snapshot_.config_committed = false;
    snapshot_.config_saved_with_key_error = false;
    snapshot_.clear_secrets = failure.clear_secrets;
    snapshot_.clear_passwords = failure.clear_passwords;
    snapshot_.status_level = "error";
    snapshot_.status_code = failure.code;
    EmitState();
    snapshot_.clear_secrets = false;
    snapshot_.clear_passwords = false;
    return false;
  }

  snapshot_.busy = true;
  snapshot_.projection = CloudSnapshotProjection::kStatusOnly;
  snapshot_.config_committed = false;
  snapshot_.config_saved_with_key_error = false;
  snapshot_.clear_secrets = false;
  snapshot_.clear_passwords = false;
  snapshot_.status_level = "busy";
  snapshot_.status_code = busy_code;
  if (callbacks_.on_busy_changed)
    callbacks_.on_busy_changed(true, "cloud");
  EmitState();

  auto outcome = std::make_shared<TaskOutcome>(std::move(failure));
  std::weak_ptr<bool> weak_alive = alive_;
  const SettingsSubmitResult submitted = callbacks_.worker->Submit(
      kind,
      [outcome, work = std::move(work)]() mutable { *outcome = work(); },
      [this, weak_alive, outcome](bool work_ok) {
        if (weak_alive.expired())
          return;
        snapshot_.busy = false;
        if (callbacks_.on_busy_changed)
          callbacks_.on_busy_changed(false, "");

        const bool matches_current_revision =
            (outcome->submitted_revision == 0 ||
             outcome->submitted_revision == draft_revision_);

        if (outcome->is_initial_load && work_ok && outcome->has_refreshed) {
          ApplyFullRefreshedFields(outcome->refreshed);
          snapshot_.projection = CloudSnapshotProjection::kInitialLoad;
          snapshot_.config_committed = false;
          snapshot_.config_saved_with_key_error = false;
        } else if (outcome->config_committed) {
          snapshot_.config_committed = true;
          snapshot_.committed_draft_revision = outcome->submitted_revision;
          snapshot_.config_saved_with_key_error =
              outcome->config_saved_with_key_error;
          if (outcome->has_refreshed) {
            if (matches_current_revision) {
              ApplyFullRefreshedFields(outcome->refreshed);
              snapshot_.projection = CloudSnapshotProjection::kCommittedConfig;
            } else {
              ApplyMetadataOnlyFields(outcome->refreshed);
              snapshot_.projection = CloudSnapshotProjection::kStatusOnly;
            }
          } else {
            snapshot_.projection = CloudSnapshotProjection::kStatusOnly;
          }
        } else {
          snapshot_.config_committed = false;
          snapshot_.config_saved_with_key_error = false;
          snapshot_.projection = CloudSnapshotProjection::kStatusOnly;
          if (outcome->has_refreshed) {
            ApplyMetadataOnlyFields(outcome->refreshed);
          }
        }

        snapshot_.clear_secrets =
            outcome->clear_secrets && matches_current_revision;
        snapshot_.clear_passwords =
            outcome->clear_passwords && matches_current_revision;
        if (!work_ok && outcome->ok) {
          snapshot_.status_level = "error";
          snapshot_.status_code = outcome->is_initial_load ? "load_failed"
                                                           : "sync_failed";
        } else {
          snapshot_.status_level = outcome->level;
          snapshot_.status_code = outcome->code;
        }
        EmitState();
        snapshot_.clear_secrets = false;
        snapshot_.clear_passwords = false;
        snapshot_.config_committed = false;
        snapshot_.projection = CloudSnapshotProjection::kStatusOnly;
      },
      /*exclusive=*/true);

  if (submitted == SettingsSubmitResult::kAccepted) {
    return true;
  }

  snapshot_.busy = false;
  if (callbacks_.on_busy_changed)
    callbacks_.on_busy_changed(false, "");
  snapshot_.projection = CloudSnapshotProjection::kStatusOnly;
  snapshot_.config_committed = false;
  snapshot_.config_saved_with_key_error = false;
  snapshot_.clear_secrets = outcome->clear_secrets;
  snapshot_.clear_passwords = outcome->clear_passwords;
  snapshot_.status_level = "error";
  snapshot_.status_code =
      submitted == SettingsSubmitResult::kBusy ? "busy_conflict" : outcome->code;
  EmitState();
  snapshot_.clear_secrets = false;
  snapshot_.clear_passwords = false;
  return false;
}

void CloudSettingsController::EmitState() {
  if (callbacks_.on_state_changed) {
    callbacks_.on_state_changed(snapshot_);
  }
}

void CloudSettingsController::Shutdown() {
  alive_.reset();
}

}  // namespace hare
