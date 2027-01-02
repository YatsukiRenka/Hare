// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#pragma warning(push)
#pragma warning(disable : 4060 4099 4244 4267 4305)
#include <slint.h>
#include "SettingsApp.h"
#pragma warning(pop)

#include "AppearanceSettingsController.h"
#include "CloudSettingsController.h"
#include "DictionaryController.h"
#include "GeneralSettingsController.h"
#include "ImportSettingsController.h"
#include "PluginsSettingsController.h"
#include "SchemasSettingsController.h"
#include "SettingsSession.h"
#include "ShortcutsSettingsController.h"
#include "SkinsSettingsController.h"

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>

namespace hare {

struct SkinThumbnailCache {
  struct AssetKey {
    std::string asset_id;
    uint64_t content_revision = 0;
    bool operator<(const AssetKey& o) const {
      return asset_id != o.asset_id ? asset_id < o.asset_id
                                    : content_revision < o.content_revision;
    }
  };
  struct CatalogKey {
    std::string skin_id;
    uint64_t catalog_generation = 0;
    uint64_t saved_revision = 0;
    bool operator<(const CatalogKey& o) const {
      if (skin_id != o.skin_id)
        return skin_id < o.skin_id;
      if (catalog_generation != o.catalog_generation)
        return catalog_generation < o.catalog_generation;
      return saved_revision < o.saved_revision;
    }
  };
  std::map<AssetKey, slint::Image> assets;
  std::map<CatalogKey, slint::Image> catalog;

  void Clear() {
    assets.clear();
    catalog.clear();
  }
};

enum class SettingsLocale {
  kZhCn,
  kZhTw,
  kEnUs,
};

SettingsLocale DetectSettingsLocale();

void ApplySettingsLocalization(SettingsApp& ui, SettingsLocale locale);

std::string LocalizedCloudBannerFooterSummary(SettingsLocale loc,
                                              const std::string& level);
std::string LocalizedCloudStatusText(SettingsLocale locale,
                                     const std::string& code,
                                     bool config_saved_with_key_error = false);
std::string LocalizedDictionaryStatusText(SettingsLocale locale,
                                          const DictionarySnapshot& snap);
std::string LocalizedSchemasStatusText(SettingsLocale locale,
                                       const SchemasViewState& state);
std::string LocalizedPluginsStatusText(SettingsLocale locale,
                                       const PluginsViewState& state);
std::string LocalizedShortcutsStatusText(SettingsLocale locale,
                                         const ShortcutsViewState& state);
std::string LocalizedGeneralStatusText(SettingsLocale locale,
                                       const GeneralViewState& state,
                                       bool for_advanced);
std::string LocalizedImportStatusText(SettingsLocale locale,
                                      const ImportViewState& state);
std::string LocalizedDirtySectionList(SettingsLocale locale,
                                      const std::set<SettingsSection>& dirty);

// Converts a Slint key-pressed event payload into a canonical Rime hotkey
// string validated via ValidateRimeHotkey. Returns empty string if unsupported.
std::string FormatCapturedRimeHotkey(bool ctrl,
                                     bool alt,
                                     bool shift,
                                     const std::string& key_text);

void ApplyCloudSnapshotToUi(SettingsApp& ui,
                            const CloudSnapshot& snap,
                            SettingsLocale locale,
                            bool overwrite_fields = true,
                            bool update_shared_chrome = true);

void ApplyDictionarySnapshotToUi(SettingsApp& ui,
                                 const DictionarySnapshot& snap,
                                 SettingsLocale locale);

void ApplySchemasStateToUi(SettingsApp& ui,
                           const SchemasViewState& state,
                           SettingsLocale locale,
                           bool sync_search_input = false);

void ApplyPluginsStateToUi(SettingsApp& ui,
                           const PluginsViewState& state,
                           SettingsLocale locale,
                           bool sync_search_input = false);

void ApplyShortcutsStateToUi(SettingsApp& ui,
                             const ShortcutsViewState& state,
                             SettingsLocale locale,
                             bool update_shared_chrome = true,
                             bool sync_search_input = false);

void ApplyAppearanceStateToUi(SettingsApp& ui,
                              const AppearanceViewState& state,
                              SettingsLocale locale,
                              bool update_shared_chrome = true);

void ApplySkinsStateToUi(SettingsApp& ui,
                         const SkinsViewState& state,
                         SettingsLocale locale,
                         bool update_shared_chrome = true,
                         SkinThumbnailCache* thumb_cache = nullptr);

void ApplyGeneralStateToUi(SettingsApp& ui,
                           const GeneralViewState& state,
                           SettingsLocale locale,
                           bool update_shared_chrome = true,
                           bool for_advanced = false,
                           bool force_rebuild_rows = true,
                           std::vector<ConfigTarget>* out_adv_targets = nullptr);

void ApplyImportStateToUi(SettingsApp& ui,
                          const ImportViewState& state,
                          SettingsLocale locale,
                          bool update_shared_chrome = true);

void ApplyDirtyStateToUi(SettingsApp& ui,
                         const std::set<SettingsSection>& dirty,
                         SettingsLocale locale);

struct SettingsPlatformCallbacks {
  std::function<bool(std::filesystem::path* out_path)> pick_local_sync_folder;
  std::function<bool(std::filesystem::path* out_path)> pick_restore_snapshot;
  std::function<bool(const std::string& dict_name,
                     std::filesystem::path* out_path)>
      pick_export_text;
  std::function<bool(std::filesystem::path* out_path)> pick_import_text;
  std::function<bool(bool allow_ssf, std::filesystem::path* out_path)>
      pick_skin_import_file;
  std::function<bool(std::filesystem::path* out_path)> pick_import_folder;
  std::function<void(const std::filesystem::path& path)> reveal_in_explorer;
  std::function<void(const std::string& text)> copy_to_clipboard;
  std::function<void()> request_close_window;
  std::function<void()> final_close_ready;
};

// Connects a Slint SettingsApp instance to a SettingsSession on the UI thread.
class SettingsBindings {
 public:
  SettingsBindings(slint::ComponentHandle<SettingsApp> ui,
                   SettingsSession* session,
                   SettingsLocale locale,
                   SettingsPlatformCallbacks platform);
  ~SettingsBindings();

  SettingsBindings(const SettingsBindings&) = delete;
  SettingsBindings& operator=(const SettingsBindings&) = delete;

  void Attach();
  void StartInitialCloudLoad();
  void WipeAllUiSecrets();
  void DrainAndSyncTimer();
  void OnLocaleChanged(SettingsLocale locale);

  // Event hooks invoked by SettingsSession callbacks on the UI thread.
  void HandleRouteChanged(const SettingsRoute& route);
  void HandleCloudChanged(const CloudSnapshot& snap);
  void HandleDictionaryChanged(const DictionarySnapshot& snap);
  void HandleSchemasChanged(const SchemasViewState& state);
  void HandlePluginsChanged(const PluginsViewState& state);
  void HandleShortcutsChanged(const ShortcutsViewState& state);
  void HandleAppearanceChanged(const AppearanceViewState& state);
  void HandleSkinsChanged(const SkinsViewState& state);
  void HandleSkinPreviewFrameUpdated(const SkinsViewState& state);
  void HandleGeneralChanged(const GeneralViewState& state);
  void HandleImportChanged(const ImportViewState& state);
  void HandleDirtyChanged(const std::set<SettingsSection>& dirty);
  void HandleOperationChanged(const SessionOperationState& op);

  // Native window integration hooks (Phase 3).
  void HandleDpiChanged(UINT dpi);
  void HandleWindowVisibilityChanged(bool visible);
  void CancelActiveShortcutCapture();
  void HandleDropHoverChanged(bool active, const std::filesystem::path& path);
  void HandleExternalFileDropped(const std::filesystem::path& path);
  void RefreshCheckerboardTheme();

  SettingsLocale Locale() const { return locale_; }
  void GetThumbnailCacheSizesForTest(size_t* catalog_entries,
                                       size_t* asset_entries) const;
  bool IsApngTimerRunningForTest() const { return apng_timer_.running(); }
  uint32_t LastScheduledApngDelayMsForTest() const {
    return last_apng_timer_delay_ms_;
  }
  void SyncApngTimerForTest(bool force_restart = true) {
    SyncApngTimer(force_restart);
  }
  const std::string& LastAppliedFocusItemForTest() const {
    return last_applied_focus_item_;
  }

 private:
  CloudDraft ReadCloudDraftFromUi() const;
  CloudSecretInput ReadCloudSecretFromUi() const;
  void ClearCloudSecretsInUi();
  void ClearCloudPasswordsInUi();
  void EnsureDrainTimer();
  void StopDrainTimerIfIdle();
  void TryApplyPendingSemanticFocus();
  void SyncApngTimer(bool force_restart = false);
  void StopApngTimer();
  void ScheduleCatalogThumbTimer();
  void StopCatalogThumbTimer();
  void SyncShortcutsCaptureToUi();
  void StartShortcutsCapture(const std::string& kind,
                             const std::string& row_id,
                             const std::string& title);
  void OpenRuleEditorFor(int mode, const std::string& rule_id);
  void RefreshRuleEditorPreview();
  void SyncShortcutsAuxStateToUi();

  slint::ComponentHandle<SettingsApp> ui_;
  SettingsSession* session_ = nullptr;
  SettingsLocale locale_ = SettingsLocale::kZhCn;
  SettingsPlatformCallbacks platform_;
  bool cloud_loaded_once_ = false;
  bool applying_cloud_ = false;
  bool applying_plugins_ = false;
  bool applying_shortcuts_ = false;
  bool applying_appearance_ = false;
  bool applying_skins_ = false;
  bool applying_general_ = false;
  bool applying_import_ = false;
  std::string last_gen_rows_key_;
  uint64_t last_gen_sync_gen_ = 0;
  uint64_t last_adv_text_sync_gen_ = 0;
  std::vector<ConfigTarget> adv_target_options_;
  std::optional<SettingsRoute> pending_focus_route_;
  std::string last_applied_focus_item_;
  bool window_visible_ = true;
  uint64_t last_ap_preview_gen_ = 0;
  uint64_t last_skin_preview_gen_ = 0;
  uint32_t last_apng_timer_delay_ms_ = 0;
  SkinThumbnailCache skin_thumb_cache_;
  slint::Timer drain_timer_;
  slint::Timer apng_timer_;
  slint::Timer thumb_timer_;
  slint::Timer capture_timer_;

  // Shortcuts transient UI capture / rule editor / confirm state
  int capture_state_ = 0;  // 0=Idle, 1=Armed, 2=Preview, 3=Unsupported
  std::string capture_kind_;  // "row", "switcher", "rule_editor"
  std::string capture_row_id_;
  std::string capture_title_;
  std::string capture_candidate_key_;
  std::string capture_compat_key_;
  bool capture_has_compat_ = false;
  bool capture_include_compat_ = false;
  std::string capture_conflict_text_;
  bool capture_conflict_blocking_ = false;
  std::string capture_unsupported_reason_;
  std::string capture_manual_error_;
  int capture_countdown_ = 10;
  std::string capture_return_focus_id_;
  bool rule_editor_open_ = false;
  int rule_editor_mode_ = 0;
  std::string rule_editor_rule_id_;
  int rule_editor_when_idx_ = 2;
  int rule_editor_action_idx_ = 0;
  std::string rule_editor_accept_;
  std::string rule_editor_payload_;
  bool rule_editor_include_compat_ = false;
  bool disable_confirm_open_ = false;
  std::string disable_confirm_rule_id_;
  std::string disable_confirm_detail_;
  bool delete_confirm_open_ = false;
  std::string delete_confirm_rule_id_;
  std::string delete_confirm_detail_;
  bool ascii_pin_confirm_open_ = false;
  std::string ascii_pin_key_name_;
  std::string ascii_pin_value_;
  bool conflicts_panel_open_ = false;
  int selector_layout_tab_ = 0;
  int proc_tab_ = 0;
  std::set<std::string> expanded_rule_ids_;
  std::string shortcuts_switcher_error_;
  std::string shortcuts_alt_keys_error_;
  std::vector<ShortcutModeRow> cached_mode_rows_;
  std::vector<std::string> cached_direct_schema_ids_;
  std::vector<ShortcutProcessorRow> cached_selector_rows_;
  std::vector<ShortcutProcessorRow> cached_ascii_binding_rows_;
  std::vector<ShortcutProcessorRow> cached_proc_rows_;
  std::vector<ShortcutBindingPairRow> cached_custom_paging_rows_;
  std::vector<ShortcutBindingPairRow> cached_quick_cand_rows_;
  std::vector<ShortcutBindingPairRow> cached_editing_rows_;
  std::map<std::string, int> pending_mode_option_idx_;
  std::string shortcuts_proc_add_error_;
  std::shared_ptr<bool> bindings_alive_ = std::make_shared<bool>(true);
  uint64_t rule_editor_val_gen_ = 0;
  bool rule_editor_val_pending_ = false;
  bool rule_editor_val_resolved_ = false;
  std::string rule_editor_val_raw_;
  std::string rule_editor_val_canonical_;
  bool rule_editor_val_ok_ = false;
  uint64_t capture_val_gen_ = 0;
  bool capture_val_pending_ = false;
  uint64_t switcher_val_gen_ = 0;
  bool switcher_val_pending_ = false;
};

}  // namespace hare
