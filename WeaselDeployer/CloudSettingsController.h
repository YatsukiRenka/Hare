// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "CloudSync.h"
#include "SettingsRime.h"
#include "SettingsWorker.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace hare {

// Zeroes a std::string buffer unconditionally using SecureZeroMemory.
void SecureWipeString(std::string* value);

// Zeroes all credential fields on a SyncConfig unconditionally.
void SecureWipeSyncConfig(SyncConfig* config);

// Computes UTF-16 code unit count for a UTF-8 password.
// Returns 0 for empty, oversized, or invalid UTF-8 input.
size_t CloudPasswordUtf16Length(std::string_view utf8);

// RAII secret holders whose destructors unconditionally wipe plaintext buffers
// across normal completion, validation failure, cancellation, and exceptions.
struct SecretString {
  std::string value;

  SecretString() = default;
  explicit SecretString(std::string v) : value(std::move(v)) {}
  SecretString(const SecretString&) = delete;
  SecretString& operator=(const SecretString&) = delete;
  SecretString(SecretString&&) = default;
  SecretString& operator=(SecretString&&) = default;
  ~SecretString();
};

struct SecretSyncConfig {
  SyncConfig config;

  SecretSyncConfig() = default;
  explicit SecretSyncConfig(SyncConfig c) : config(std::move(c)) {}
  SecretSyncConfig(const SecretSyncConfig&) = delete;
  SecretSyncConfig& operator=(const SecretSyncConfig&) = delete;
  SecretSyncConfig(SecretSyncConfig&&) = default;
  SecretSyncConfig& operator=(SecretSyncConfig&&) = default;
  ~SecretSyncConfig();
};

// Transient editable Cloud Sync form payload. Always wiped on destruction.
struct CloudDraft {
  SyncConfig::Backend backend = SyncConfig::Backend::kNone;
  std::wstring local_dir;
  std::string endpoint;
  std::string bucket;
  std::string prefix;
  std::string access_key;
  std::string secret_key;
  std::string dav_url;
  std::string dav_username;
  std::string dav_password;
  std::string worker_url;
  std::string worker_token;
  int interval_minutes = 60;
  bool sync_on_startup = true;

  CloudDraft() = default;
  CloudDraft(const CloudDraft&) = default;
  CloudDraft& operator=(const CloudDraft&) = default;
  CloudDraft(CloudDraft&&) = default;
  CloudDraft& operator=(CloudDraft&&) = default;
  ~CloudDraft();

  void WipeSecrets();
  SyncConfig ToSyncConfig() const;
};

struct CloudSecretInput {
  std::string password;
  std::string confirm_password;

  CloudSecretInput() = default;
  CloudSecretInput(const CloudSecretInput&) = default;
  CloudSecretInput& operator=(const CloudSecretInput&) = default;
  CloudSecretInput(CloudSecretInput&&) = default;
  CloudSecretInput& operator=(CloudSecretInput&&) = default;
  ~CloudSecretInput();

  void Wipe();
};

enum class CloudSnapshotProjection {
  kInitialLoad,
  kCommittedConfig,
  kStatusOnly,
};

// Redacted Cloud Sync view snapshot. Never carries plaintext secrets.
struct CloudSnapshot {
  SyncConfig::Backend backend = SyncConfig::Backend::kNone;
  std::wstring local_dir;
  std::string endpoint;
  std::string bucket;
  std::string prefix;
  std::string dav_url;
  std::string dav_username;
  std::string worker_url;

  bool has_access_key = false;
  bool has_secret_key = false;
  bool has_dav_password = false;
  bool has_worker_token = false;
  bool has_data_key = false;

  int interval_minutes = 60;
  bool sync_on_startup = true;
  std::wstring installation_id;
  std::filesystem::path sync_dir;

  CloudSnapshotProjection projection = CloudSnapshotProjection::kStatusOnly;
  uint64_t committed_draft_revision = 0;
  bool config_committed = false;
  bool config_saved_with_key_error = false;

  bool loaded = false;
  bool busy = false;
  bool clear_secrets = false;
  bool clear_passwords = false;
  std::string status_level;  // "", "busy", "ok", "warn", "error", "recovery"
  std::string status_code;
};

struct CloudSettingsOps {
  std::function<SyncConfig()> load_for_editing;
  std::function<bool()> has_cached_data_key;
  std::function<unsigned()> read_interval_minutes;
  std::function<bool()> read_sync_on_startup;
  std::function<std::wstring()> read_installation_id;
  std::function<std::filesystem::path()> read_sync_dir;
  // Must execute config.Save() and SaveSyncSchedule() consecutively on the
  // SAME worker thread (CloudSync.cpp pending save is thread_local).
  std::function<bool(const SyncConfig& config,
                     unsigned interval_minutes,
                     bool on_startup)>
      save_config_and_schedule;
  std::function<BackendTestResult(const SyncConfig& config)> test_backend;
  std::function<KeySetupResult(const std::string& password)> setup_data_key;
  std::function<SettingsSyncResult()> run_sync;
};

struct CloudControllerCallbacks {
  SettingsWorker* worker = nullptr;
  CloudSettingsOps ops;
  std::function<void(const CloudSnapshot&)> on_state_changed;
  std::function<void(bool busy, const char* operation)> on_busy_changed;
  std::function<bool()> is_external_busy;
};

// Typed UI-thread controller for Cloud Sync.
// LoadAsync/Save/Test/SetKey NEVER touch librime or create the user directory;
// only Sync() triggers lazy SettingsRime initialization.
class CloudSettingsController {
 public:
  explicit CloudSettingsController(CloudControllerCallbacks callbacks);
  ~CloudSettingsController() = default;

  CloudSettingsController(const CloudSettingsController&) = delete;
  CloudSettingsController& operator=(const CloudSettingsController&) = delete;

  const CloudSnapshot& Snapshot() const { return snapshot_; }
  uint64_t MarkDraftEdited() { return ++draft_revision_; }
  uint64_t CurrentDraftRevision() const { return draft_revision_; }

  void Load();
  bool LoadAsync();
  // Refreshes redacted credential/data-key/device metadata on the worker
  // without changing busy state, status messages, or unsaved form inputs.
  bool RefreshMetadataAsync();
  bool Save(CloudDraft draft);
  bool Test(CloudDraft draft);
  bool SetKey(CloudDraft draft, CloudSecretInput secret);
  bool Sync();

  void Shutdown();

 private:
  struct TaskOutcome {
    bool ok = false;
    bool is_initial_load = false;
    bool has_refreshed = false;
    bool config_committed = false;
    bool config_saved_with_key_error = false;
    bool clear_secrets = false;
    bool clear_passwords = false;
    uint64_t submitted_revision = 0;
    CloudSnapshot refreshed;
    std::string level = "error";
    std::string code;
  };

  static CloudSnapshot BuildRedactedSnapshotFromOps(
      const CloudSettingsOps& ops);
  void ApplyFullRefreshedFields(const CloudSnapshot& refreshed);
  void ApplyMetadataOnlyFields(const CloudSnapshot& refreshed);
  bool SubmitCloudJob(SettingsJobKind kind,
                      const char* busy_code,
                      TaskOutcome failure,
                      std::function<TaskOutcome()> work);
  void EmitState();

  CloudControllerCallbacks callbacks_;
  CloudSnapshot snapshot_;
  uint64_t draft_revision_ = 1;
  std::shared_ptr<bool> alive_;
};

}  // namespace hare
