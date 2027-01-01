// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include "SettingsBindings.h"

#include "PreviewImageAdapter.h"

#include <WeaselUtility.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

namespace hare {

namespace {

std::string WideToUtf8(const std::wstring& text) {
  if (text.empty())
    return {};
  const int n = ::WideCharToMultiByte(
      CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0,
      nullptr, nullptr);
  if (n <= 0)
    return {};
  std::string out(static_cast<size_t>(n), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        out.data(), n, nullptr, nullptr);
  return out;
}

std::wstring Utf8ToWide(const std::string& text) {
  if (text.empty())
    return {};
  const int n = ::MultiByteToWideChar(
      CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  if (n <= 0)
    return {};
  std::wstring out(static_cast<size_t>(n), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        out.data(), n);
  return out;
}

std::string ToLowerAscii(std::string s) {
  for (char& ch : s) {
    if (ch >= 'A' && ch <= 'Z')
      ch = static_cast<char>(ch - 'A' + 'a');
  }
  return s;
}

bool ContainsCaseInsensitive(const std::string& haystack,
                             const std::string& needle_lower) {
  if (needle_lower.empty())
    return true;
  return ToLowerAscii(haystack).find(needle_lower) != std::string::npos;
}

void WipeSlintSharedString(slint::SharedString* s) {
  if (!s)
    return;
  *s = "";
}

int BackendToIndex(SyncConfig::Backend b) {
  switch (b) {
    case SyncConfig::Backend::kLocalDir:
      return 1;
    case SyncConfig::Backend::kS3:
      return 2;
    case SyncConfig::Backend::kWebDav:
      return 3;
    case SyncConfig::Backend::kWorker:
      return 4;
    case SyncConfig::Backend::kNone:
    default:
      return 0;
  }
}

SyncConfig::Backend IndexToBackend(int idx) {
  switch (idx) {
    case 1:
      return SyncConfig::Backend::kLocalDir;
    case 2:
      return SyncConfig::Backend::kS3;
    case 3:
      return SyncConfig::Backend::kWebDav;
    case 4:
      return SyncConfig::Backend::kWorker;
    case 0:
    default:
      return SyncConfig::Backend::kNone;
  }
}

bool ParseIntervalStrict(const std::string& text, int* out) {
  if (!out)
    return false;
  if (text.empty()) {
    *out = 0;
    return true;
  }
  char* end = nullptr;
  const long val = std::strtol(text.c_str(), &end, 10);
  if (!end || *end != '\0' || val < 0 || val > 1440) {
    return false;
  }
  *out = static_cast<int>(val);
  return true;
}

std::string PickStr(SettingsLocale loc,
                    const char* zh_cn,
                    const char* zh_tw,
                    const char* en_us) {
  switch (loc) {
    case SettingsLocale::kZhCn:
      return zh_cn;
    case SettingsLocale::kZhTw:
      return zh_tw;
    case SettingsLocale::kEnUs:
    default:
      return en_us;
  }
}

std::string SectionDisplayName(SettingsLocale loc, SettingsSection s) {
  switch (s) {
    case SettingsSection::kCloudSync:
      return PickStr(loc, "云同步", "雲同步", "Cloud Sync");
    case SettingsSection::kAppearance:
      return PickStr(loc, "外观", "外觀", "Appearance");
    case SettingsSection::kSchemas:
      return PickStr(loc, "方案与部署", "方案與部署", "Schemas & Deployment");
    case SettingsSection::kPlugins:
      return PickStr(loc, "插件与开关", "外掛與開關", "Plugins & Switches");
    case SettingsSection::kGeneral:
      return PickStr(loc, "通用设置", "一般設定", "General Settings");
    case SettingsSection::kImport:
    default:
      return PickStr(loc, "数据导入", "資料匯入", "Data Import");
  }
}

int SymbolKeyToIndex(const std::string& key) {
  if (key == "F6")
    return 0;
  if (key == "F7")
    return 1;
  if (key == "F9")
    return 3;
  return 2;
}

std::string SymbolOwnershipBadge(SettingsLocale loc,
                                 SymbolOwnershipStatus st,
                                 bool enabled) {
  switch (st) {
    case SymbolOwnershipStatus::kConflict:
      return PickStr(loc, "冲突", "衝突", "Conflict");
    case SymbolOwnershipStatus::kInherited:
      return PickStr(loc, "继承", "繼承", "Inherited");
    case SymbolOwnershipStatus::kUnsupportedPipeline:
    case SymbolOwnershipStatus::kUnsupportedYaml:
      return PickStr(loc, "只读", "唯讀", "Read-only");
    case SymbolOwnershipStatus::kManaged:
      return enabled ? PickStr(loc, "已启用", "已啟用", "Enabled")
                     : PickStr(loc, "未启用", "未啟用", "Disabled");
    case SymbolOwnershipStatus::kAbsent:
    default:
      return enabled ? PickStr(loc, "已启用", "已啟用", "Enabled")
                     : PickStr(loc, "未启用", "未啟用", "Disabled");
  }
}

std::string LuaOwnershipBadge(SettingsLocale loc, PluginItemOwnership own) {
  switch (own) {
    case PluginItemOwnership::kDisabledManaged:
      return PickStr(loc, "已停用", "已停用", "Disabled");
    case PluginItemOwnership::kReadOnlyConditional:
      return PickStr(loc, "条件只读", "條件唯讀", "Conditional");
    case PluginItemOwnership::kReadOnlyStaleOwnership:
      return PickStr(loc, "状态过期", "狀態過期", "Stale");
    case PluginItemOwnership::kReadOnlyUnsupportedYaml:
      return PickStr(loc, "只读", "唯讀", "Read-only");
    case PluginItemOwnership::kSpecializedStage8:
      return PickStr(loc, "内置托管", "內建託管", "Built-in");
    case PluginItemOwnership::kActive:
    default:
      return {};
  }
}

std::string SwitchStateSummary(const SchemaSwitchInfo& sw) {
  if (!sw.states.empty()) {
    std::string out;
    for (size_t i = 0; i < sw.states.size(); ++i) {
      if (i > 0)
        out += " / ";
      out += sw.states[i];
    }
    return out;
  }
  return {};
}

std::string ToolRelationString(ExternalToolDirectoryRelation rel) {
  switch (rel) {
    case ExternalToolDirectoryRelation::kSameAsHare:
      return "same";
    case ExternalToolDirectoryRelation::kDifferentFromHare:
      return "different";
    case ExternalToolDirectoryRelation::kUnknown:
    default:
      return "unknown";
  }
}

}  // namespace

std::string FormatCapturedRimeHotkey(bool ctrl,
                                     bool alt,
                                     bool shift,
                                     const std::string& key_text) {
  if (key_text.empty())
    return {};

  std::string base;
  if (key_text.size() == 1u) {
    const unsigned char c = static_cast<unsigned char>(key_text[0]);
    if (c >= 'a' && c <= 'z') {
      base.assign(1u, static_cast<char>(c));
    } else if (c >= 'A' && c <= 'Z') {
      base.assign(1u, static_cast<char>(std::tolower(c)));
    } else if (c >= '0' && c <= '9') {
      base.assign(1u, static_cast<char>(c));
    } else {
      switch (c) {
        case '`':
        case '~':
          base = "grave";
          break;
        case ' ':
          base = "space";
          break;
        case '\t':
          base = "Tab";
          break;
        case '\n':
        case '\r':
          base = "Return";
          break;
        case 0x08:
          base = "BackSpace";
          break;
        case 0x7F:
          base = "Delete";
          break;
        case '-':
        case '_':
          base = "minus";
          break;
        case '=':
        case '+':
          base = "equal";
          break;
        case '[':
        case '{':
          base = "bracketleft";
          break;
        case ']':
        case '}':
          base = "bracketright";
          break;
        case '\\':
        case '|':
          base = "backslash";
          break;
        case ';':
        case ':':
          base = "semicolon";
          break;
        case '\'':
        case '"':
          base = "apostrophe";
          break;
        case ',':
        case '<':
          base = "comma";
          break;
        case '.':
        case '>':
          base = "period";
          break;
        case '/':
        case '?':
          base = "slash";
          break;
        default:
          return {};
      }
    }
  } else if (key_text.size() == 3u &&
             static_cast<unsigned char>(key_text[0]) == 0xEFu &&
             static_cast<unsigned char>(key_text[1]) == 0x9Cu) {
    const unsigned char b2 = static_cast<unsigned char>(key_text[2]);
    if (b2 >= 0x84u && b2 <= 0x8Fu) {
      base = "F" + std::to_string(static_cast<int>(b2 - 0x84u + 1u));
    } else if (b2 == 0x80u) {
      base = "Up";
    } else if (b2 == 0x81u) {
      base = "Down";
    } else if (b2 == 0x82u) {
      base = "Left";
    } else if (b2 == 0x83u) {
      base = "Right";
    } else if (b2 == 0xA7u) {
      base = "Insert";
    } else if (b2 == 0xA8u) {
      base = "Delete";
    } else if (b2 == 0xA9u) {
      base = "Home";
    } else if (b2 == 0xABu) {
      base = "End";
    } else if (b2 == 0xACu) {
      base = "Page_Up";
    } else if (b2 == 0xADu) {
      base = "Page_Down";
    } else {
      return {};
    }
  } else {
    return {};
  }

  std::string out;
  if (ctrl)
    out += "Control+";
  if (alt)
    out += "Alt+";
  if (shift)
    out += "Shift+";
  out += base;
  return ValidateRimeHotkey(out) ? out : std::string();
}

SettingsLocale DetectSettingsLocale() {
  const LANGID lang = get_language_id();
  if (lang == MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_SIMPLIFIED))
    return SettingsLocale::kZhCn;
  if (lang == MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_TRADITIONAL))
    return SettingsLocale::kZhTw;
  return SettingsLocale::kEnUs;
}

void ApplySettingsLocalization(SettingsApp& ui, SettingsLocale loc) {
  ui.global<Theme>().set_is_zh_tw(loc == SettingsLocale::kZhTw);
  auto& t = ui.global<L10n>();

  auto set = [&](const char* cn, const char* tw, const char* en) {
    return slint::SharedString(PickStr(loc, cn, tw, en).c_str());
  };

  t.set_window_title(set("紫毫设置", "紫毫設定", "Hare Settings"));
  t.set_search_placeholder(
      set("搜索设置  Ctrl+K", "搜尋設定  Ctrl+K", "Search settings  Ctrl+K"));
  t.set_search_short(set("搜索", "搜尋", "Search"));
  t.set_a11y_selected(set("已选中", "已選取", "Selected"));
  t.set_a11y_nav_scroll_left(
      set("向左滚动标签", "向左捲動分頁", "Scroll tabs left"));
  t.set_a11y_nav_scroll_right(
      set("向右滚动标签", "向右捲動分頁", "Scroll tabs right"));
  t.set_nav_cloud(set("云同步", "雲同步", "Cloud Sync"));
  t.set_nav_appearance(set("外观", "外觀", "Appearance"));
  t.set_nav_schemas(
      set("方案与部署", "方案與部署", "Schemas & Deployment"));
  t.set_nav_plugins(
      set("插件与开关", "外掛與開關", "Plugins & Switches"));
  t.set_nav_general(set("通用设置", "一般設定", "General Settings"));
  t.set_nav_import(set("数据导入", "資料匯入", "Data Import"));
  t.set_dirty_badge(set("未保存", "未儲存", "Unsaved"));
  t.set_dirty_tooltip(set("此分区有未保存修改", "此分區有未儲存修改",
                          "This section has unsaved changes"));
  t.set_other_sections_dirty(
      set("其他分区有未保存修改", "其他分區有未儲存修改",
          "Other sections have unsaved changes"));
  t.set_copy_label(set("复制", "複製", "Copy"));
  t.set_copied_label(set("已复制", "已複製", "Copied"));
  t.set_cancel_label(set("取消", "取消", "Cancel"));
  t.set_back_to_schemas(
      set("← 返回方案与部署", "← 返回方案與部署", "← Back to Schemas"));

  t.set_prefix_info(set("[提示]", "[提示]", "[Info]"));
  t.set_prefix_warn(set("[警告]", "[警告]", "[Warning]"));
  t.set_prefix_error(set("[错误]", "[錯誤]", "[Error]"));
  t.set_prefix_ok(set("[已保存]", "[已儲存]", "[Saved]"));
  t.set_prefix_recovery(set("[需恢复]", "[需復原]", "[Recovery]"));

  // Cloud Sync
  t.set_cloud_title(set("云同步设置", "雲同步設定", "Cloud Sync Settings"));
  t.set_cloud_subtitle(
      set("词库快照在离开本机前已用主密码派生的密钥加密，凭证以 DPAPI 存在本机。",
          "詞庫快照在離開本機前已用主密碼派生的金鑰加密，憑證以 DPAPI 存在本機。",
          "Snapshots are encrypted locally with your master password before leaving this device. Credentials use Windows DPAPI."));
  t.set_cloud_backend_title(set("存储后端", "儲存後端", "Storage Backend"));
  t.set_backend_none(set("关闭", "關閉", "Disabled"));
  t.set_backend_local(set("本地目录", "本機目錄", "Local Dir"));
  t.set_backend_s3(set("S3 兼容存储", "S3 相容儲存", "S3-Compatible"));
  t.set_backend_webdav("WebDAV");
  t.set_backend_worker(set("Worker 代理", "Worker 代理", "Worker Proxy"));
  t.set_cloud_none_hint(
      set("云同步已关闭。本地输入与词典管理功能不受影响。",
          "雲同步已關閉。本機輸入與詞典管理功能不受影響。",
          "Cloud sync is disabled. Local input and dictionary management continue normally."));
  t.set_lbl_local_dir(set("目录路径", "目錄路徑", "Directory path"));
  t.set_ph_local_dir("D:\\Sync\\Hare");
  t.set_btn_browse(set("浏览…", "瀏覽…", "Browse…"));
  t.set_hint_local_dir(
      set("选择由 OneDrive、Dropbox 或 Syncthing 等工具同步的本地目录。",
          "選擇由 OneDrive、Dropbox 或 Syncthing 等工具同步的本機目錄。",
          "Choose a folder synced by OneDrive, Dropbox, or Syncthing."));
  t.set_lbl_endpoint("Endpoint");
  t.set_ph_endpoint(
      set("https://<账号>.r2.cloudflarestorage.com",
          "https://<帳號>.r2.cloudflarestorage.com",
          "https://<account>.r2.cloudflarestorage.com"));
  t.set_lbl_bucket(set("桶名", "Bucket 名稱", "Bucket"));
  t.set_lbl_prefix(set("前缀", "前綴", "Prefix"));
  t.set_ph_prefix("hare/");
  t.set_lbl_access_key("Access Key ID");
  t.set_lbl_secret_key("Secret Access Key");
  t.set_lbl_dav_url(set("服务地址", "服務網址", "Service URL"));
  t.set_ph_dav_url("https://dav.example.com/hare/");
  t.set_lbl_dav_user(set("用户名", "使用者名稱", "Username"));
  t.set_lbl_dav_password(set("应用密码", "應用程式密碼", "App Password"));
  t.set_hint_webdav(
      set("使用坚果云时，请创建专用“应用密码”，不要填写登录密码。",
          "使用堅果雲時，請建立專用「應用程式密碼」，不要填寫登入密碼。",
          "For Jianguoyun, create a dedicated app password instead of your account password."));
  t.set_lbl_worker_url(set("Worker 网址", "Worker 網址", "Worker URL"));
  t.set_ph_worker_url("https://hare-sync.<you>.workers.dev");
  t.set_lbl_worker_token(set("访问口令", "存取權杖", "Access Token"));
  t.set_hint_worker(
      set("口令需与 Cloudflare Worker 中配置的密钥一致。",
          "權杖需與 Cloudflare Worker 中設定的密鑰一致。",
          "Token must match the secret configured on your Cloudflare Worker."));
  t.set_hint_saved_secret(
      set("已保存的凭证不会回显，留空即保持不变。",
          "已儲存的憑證不會回顯，留空即保持不變。",
          "Saved credentials are never echoed back. Leave blank to keep existing values."));
  t.set_ph_secret_saved(set("已保存", "已儲存", "Saved"));
  t.set_cloud_schedule_title(set("同步计划", "同步排程", "Sync Schedule"));
  t.set_lbl_interval(set("间隔（分钟，0 为不定时）",
                         "間隔（分鐘，0 為不定時）",
                         "Interval (minutes, 0 = manual only)"));
  t.set_lbl_sync_startup(
      set("启动时同步一次", "啟動時同步一次", "Sync once at startup"));
  t.set_hint_schedule(
      set("HareServer 将在后台按此间隔触发同步（0–1440 分钟）。",
          "HareServer 將在背景按此間隔觸發同步（0–1440 分鐘）。",
          "HareServer runs scheduled sync in the background (0–1440 minutes)."));
  t.set_err_interval(set("请输入 0 到 1440 之间的整数。",
                         "請輸入 0 到 1440 之間的整數。",
                         "Enter an integer between 0 and 1440."));
  t.set_cloud_key_title(set("主密码", "主密碼", "Master Password"));
  t.set_lbl_password(set("主密码（至少 10 位）",
                         "主密碼（至少 10 位）",
                         "Master password (min 10 chars)"));
  t.set_lbl_password_confirm(
      set("再输一次", "再次輸入", "Confirm password"));
  t.set_key_state_ready(
      set("本机已缓存数据密钥，无需再次输入密码；换密码或换存储后再输。",
          "本機已快取資料金鑰，無需再次輸入密碼；換密碼或換儲存後再輸。",
          "Data key is cached locally. No password needed unless rotating or switching storage."));
  t.set_key_state_missing(
      set("本机尚未持有数据密钥，同步会一直失败，直到在此设定主密码。",
          "本機尚未持有資料金鑰，同步會一直失敗，直到在此設定主密碼。",
          "No local data key cached yet. Set up your master password before syncing."));
  t.set_cloud_device_title(set("本机", "本機", "This Device"));
  t.set_lbl_install_id(set("设备标识", "裝置識別碼", "Installation ID"));
  t.set_install_id_empty(set("尚未部署", "尚未部署", "Not deployed yet"));
  t.set_lbl_sync_dir(set("快照目录", "快照目錄", "Snapshot directory"));
  t.set_btn_cloud_test(set("测试连接", "測試連線", "Test"));
  t.set_btn_cloud_key(set("建立密钥", "建立金鑰", "Set Key"));
  t.set_btn_cloud_sync(set("立即同步", "立即同步", "Sync Now"));
  t.set_btn_cloud_save(set("保存", "儲存", "Save"));

  // Schemas & Deployment
  t.set_schemas_title(
      set("方案与部署", "方案與部署", "Schemas & Deployment"));
  t.set_schemas_subtitle(
      set("管理输入方案、热键、候选数量、外部工具与窗口内用户词典快照。",
          "管理輸入方案、快速鍵、候選數量、外部工具與視窗內使用者詞典快照。",
          "Manage schemas, hotkeys, page size, external tools, and in-window user dictionary snapshots."));
  t.set_schemas_dict_card_title(
      set("用户词典管理", "使用者詞典管理", "User Dictionary Management"));
  t.set_schemas_dict_card_body(
      set("在当前窗口内备份、恢复、导出或导入 Rime 用户词典快照，不会关闭设置窗口或丢失未保存草稿。",
          "在目前視窗內備份、復原、匯出或匯入 Rime 使用者詞典快照，不會關閉設定視窗或遺失未儲存草稿。",
          "Back up, restore/merge, export, or import Rime user dictionaries inside this window without closing Settings or losing unsaved drafts."));
  t.set_btn_open_dict(
      set("管理用户词典 →", "管理使用者詞典 →", "Manage Dictionaries →"));
  t.set_btn_redeploy_only(
      set("仅重新部署", "僅重新部署", "Redeploy Only"));
  t.set_btn_refresh_state(set("刷新状态", "重新整理", "Refresh"));
  t.set_btn_discard(set("放弃修改", "放棄修改", "Discard"));
  t.set_btn_undo(set("撤销修改", "撤銷修改", "Undo"));
  t.set_btn_save_deploy(set("保存并部署", "儲存並部署", "Save & Deploy"));
  t.set_btn_reload_disk(
      set("重新载入磁盘状态", "重新載入磁碟狀態", "Reload from Disk"));
  t.set_schemas_redeploy_guard_msg(
      set("「方案与部署」存在未保存修改。请选择要执行的部署方式：",
          "「方案與部署」存在未儲存修改。請選擇要執行的部署方式：",
          "Schemas & Deployment has unsaved changes. Choose how to proceed:"));
  t.set_btn_redeploy_save_deploy(
      set("保存并部署当前修改", "儲存並部署目前修改", "Save & Deploy Draft"));
  t.set_btn_redeploy_saved_only(
      set("仅重新部署已保存配置", "僅重新部署已儲存設定", "Redeploy Saved Only"));
  t.set_schemas_enabled_title(
      set("已启用方案", "已啟用方案", "Enabled Schemas"));
  t.set_schemas_fix_order_hint(
      set("switcher/fix_schema_list_order 已开启：候选顺序将保持固定。",
          "switcher/fix_schema_list_order 已開啟：候選順序將保持固定。",
          "switcher/fix_schema_list_order is enabled; schema order remains fixed."));
  t.set_schemas_empty_enabled(
      set("请至少保留一个已启用方案后再保存。",
          "請至少保留一個已啟用方案後再儲存。",
          "Enable at least one input schema before saving."));
  t.set_a11y_move_up(set("上移", "上移", "Move up"));
  t.set_a11y_move_down(set("下移", "下移", "Move down"));
  t.set_btn_remove(set("移除", "移除", "Remove"));
  t.set_schemas_available_title(
      set("可用方案", "可用方案", "Available Schemas"));
  t.set_schemas_search_ph(
      set("搜索方案名称、ID 或说明…", "搜尋方案名稱、ID 或說明…",
          "Search schema name, ID, or description…"));
  t.set_btn_detail(set("详情", "詳情", "Details"));
  t.set_btn_collapse(set("收起", "收起", "Hide"));
  t.set_btn_enable(set("启用", "啟用", "Enable"));
  t.set_badge_enabled(set("已启用", "已啟用", "Enabled"));
  t.set_badge_disabled(set("已停用", "已停用", "Disabled"));
  t.set_schemas_no_match(
      set("未找到匹配的方案。", "未找到符合的方案。", "No matching schemas found."));
  t.set_lbl_version(set("版本：", "版本：", "Version: "));
  t.set_lbl_author(set("作者：", "作者：", "Author: "));
  t.set_schemas_hotkeys_title(
      set("全局切换快捷键", "全域切換快速鍵", "Global Switcher Hotkeys"));
  t.set_btn_reset_defaults(set("恢复默认", "恢復預設", "Reset Defaults"));
  t.set_a11y_remove_hotkey(
      set("移除快捷键", "移除快速鍵", "Remove hotkey"));
  t.set_ph_hotkey(
      set("例如 Control+grave", "例如 Control+grave", "e.g. Control+grave"));
  t.set_btn_add(set("添加", "新增", "Add"));
  t.set_btn_capture_key(set("捕获按键", "擷取按鍵", "Capture Key"));
  t.set_btn_capture_stop(
      set("请按下组合键（Esc 取消）", "請按下組合鍵（Esc 取消）", "Press key (Esc)"));
  t.set_schemas_capture_prompt(
      set("请按下组合键，按 Esc 或点击外部取消",
          "請按下組合鍵，按 Esc 或點擊外部取消",
          "Press a key combination (Esc or click outside to cancel)"));
  t.set_lbl_presets(set("常用：", "常用：", "Presets: "));
  t.set_schemas_page_size_title(
      set("默认候选数量", "預設候選數量", "Default Candidate Page Size"));
  t.set_schemas_page_size_desc(
      set("menu/page_size（每页 1–10 个候选词）",
          "menu/page_size（每頁 1–10 個候選詞）",
          "menu/page_size (1–10 candidates per page)"));
  t.set_schemas_page_size_unit(
      set("个候选词 / 页", "個候選詞 / 頁", "candidates / page"));
  t.set_a11y_decrease(set("减少候选数量", "減少候選數量", "Decrease page size"));
  t.set_a11y_increase(set("增加候选数量", "增加候選數量", "Increase page size"));
  t.set_schemas_page_size_note(
      set("部分方案（如万象）会单独覆盖 menu/page_size，如需统一请在下方勾选同步。",
          "部分方案（如萬象）會單獨覆寫 menu/page_size，如需統一請在下方勾選同步。",
          "Some schemas (e.g. Wanxiang) explicitly override menu/page_size."));
  t.set_schemas_override_box_title(
      set("分方案 page_size 覆盖同步", "分方案 page_size 覆寫同步",
          "Per-schema page_size overrides"));
  t.set_schemas_override_box_hint(
      set("勾选需要在保存时同步更新的已启用方案：",
          "勾選需要在儲存時同步更新的已啟用方案：",
          "Select enabled schemas to sync when saving:"));
  t.set_schemas_tools_title(
      set("外部 Rime 配置工具与目录", "外部 Rime 設定工具與目錄",
          "External Rime Tools & Folders"));
  t.set_btn_refresh_tools(set("刷新检测", "重新整理", "Refresh Tools"));
  t.set_lbl_hare_user_dir(
      set("紫毫当前用户目录", "紫毫目前使用者目錄", "Hare User Directory"));
  t.set_btn_open_user_dir(
      set("打开用户文件夹", "開啟使用者資料夾", "Open User Folder"));
  t.set_btn_open_program_dir(
      set("打开程序文件夹", "開啟程式資料夾", "Open Program Folder"));
  t.set_btn_open_log_dir(
      set("打开日志文件夹", "開啟日誌資料夾", "Open Log Folder"));
  t.set_badge_dir_same(set("目录一致", "目錄一致", "Dir Matches"));
  t.set_badge_dir_diff(set("目录不同", "目錄不同", "Dir Differs"));
  t.set_badge_dir_unknown(set("目录未知", "目錄未知", "Dir Unknown"));
  t.set_btn_launch(set("启动", "啟動", "Launch"));
  t.set_schemas_tools_empty(
      set("未检测到受支持的外部 Rime 配置工具。",
          "未偵測到受支援的外部 Rime 設定工具。",
          "No external Rime configuration tools detected."));
  t.set_schemas_tool_confirm_title(
      set("确认启动外部工具？", "確認啟動外部工具？",
          "Confirm External Tool Launch"));
  t.set_schemas_tool_confirm_warn(
      set("该工具可能操作与紫毫不同的 Rime 用户目录，请在启动前确认。",
          "該工具可能操作與紫毫不同的 Rime 使用者目錄，請在啟動前確認。",
          "This tool may target a different Rime user directory than Hare. Verify before launching."));
  t.set_lbl_tool_exe(set("程序路径：", "程式路徑：", "Executable: "));
  t.set_lbl_tool_target(set("目标目录：", "目標目錄：", "Target dir: "));
  t.set_btn_confirm_launch(set("确认启动", "確認啟動", "Launch Anyway"));
  t.set_recovery_banner_msg(
      set("上次配置部署未能完整收尾，已暂停写入以保护原文件。请先核对下方保留的备份文件，手动还原后再重新载入。",
          "上次設定部署未能完整收尾，已暫停寫入以保護原檔案。請先核對下方保留的備份檔案，手動還原後再重新載入。",
          "Previous deployment did not finish cleanly. Writes are locked. Review the backup below, then reload from disk."));
  t.set_drift_banner_msg(
      set("检测到紫毫用户目录配置已在外部变更，请关闭并重新打开设置窗口后再继续操作。",
          "偵測到紫毫使用者目錄設定已在外部變更，請關閉並重新開啟設定視窗後再繼續操作。",
          "Hare user directory changed externally. Reopen Settings before continuing."));
  t.set_conflict_banner_msg(
      set("其他分区存在针对此配置文件的未保存草稿，当前区域暂为只读。",
          "其他分區存在針對此設定檔的未儲存草稿，目前區域暫為唯讀。",
          "Another workspace holds an unsaved draft for this target file."));
  t.set_conflict_reload_banner_msg(
      set("配置文件已在外部发生变更，请先重新载入磁盘状态后再保存。",
          "設定檔已在外部發生變更，請先重新載入磁碟狀態後再儲存。",
          "This configuration file changed externally. Reload from disk before saving."));

  // Plugins & Switches
  t.set_plugins_title(set("插件与开关", "外掛與開關", "Plugins & Switches"));
  t.set_plugins_subtitle(
      set("按输入方案配置符号候选、方案开关与可逆 Lua 组件。",
          "依輸入方案設定符號候選、方案開關與可逆 Lua 元件。",
          "Configure symbol candidates, schema switches, and reversible Lua components per schema."));
  t.set_lbl_active_schema(set("输入方案", "輸入方案", "Input Schema"));
  t.set_plugins_switch_guard_msg(
      set("当前方案有未保存修改，切换方案将放弃这些更改。",
          "目前方案有未儲存修改，切換方案將放棄這些變更。",
          "Current schema has unsaved changes. Switching will discard them."));
  t.set_btn_stay_schema(
      set("留在当前方案", "留在目前方案", "Stay on Schema"));
  t.set_btn_discard_switch(
      set("放弃更改并切换", "放棄變更並切換", "Discard & Switch"));
  t.set_symbols_title(set("符号候选", "符號候選", "Symbol Candidates"));
  t.set_badge_builtin_managed(set("内置托管", "內建託管", "Built-in"));
  t.set_badge_overridden(set("已覆盖", "已覆寫", "Overridden"));
  t.set_badge_conflict(set("冲突", "衝突", "Conflict"));
  t.set_badge_readonly(set("只读", "唯讀", "Read-only"));
  t.set_badge_paired(set("成对", "成對", "Paired"));
  t.set_badge_inherited(set("继承", "繼承", "Inherited"));
  t.set_symbols_enable_label(
      set("为当前方案启用符号候选", "為目前方案啟用符號候選",
          "Enable symbol candidates for this schema"));
  t.set_symbols_enable_desc(
      set("在候选中附加常用符号建议，并可使用功能键展开完整符号列表。",
          "在候選中附加常用符號建議，並可使用功能鍵展開完整符號清單。",
          "Appends special symbol suggestions and lets you expand them with a function key."));
  t.set_lbl_symbols_key(
      set("展开符号快捷键", "展開符號快速鍵", "Expand hotkey"));
  t.set_lbl_target_file(set("写入目标：", "寫入目標：", "Target file: "));
  t.set_symbols_preview_title(
      set("效果示例（只读）", "效果範例（唯讀）", "Live Example (Read-only)"));
  t.set_symbols_preview_line1("yi  →  一  以  已  意  ①");
  t.set_symbols_preview_line2("you →  有  又  由  右  →");
  t.set_symbols_preview_hint(
      set("按 Esc 或退格键退出符号展开模式。",
          "按 Esc 或退格鍵退出符號展開模式。",
          "Press Esc or Backspace to exit symbol expansion."));
  t.set_plugins_filter_ph(
      set("搜索开关名、Lua 模块名或表达式…",
          "搜尋開關名、Lua 模組名或表達式…",
          "Search switch, Lua module, or prescription…"));
  t.set_filter_all(set("全部", "全部", "All"));
  t.set_filter_switch(set("开关", "開關", "Switches"));
  t.set_plugins_switches_title(set("方案开关", "方案開關", "Schema Switches"));
  t.set_plugins_switches_hint(
      set("已排除上方托管的 hare_symbols；修改默认值会影响 save_options 运行态行为。",
          "已排除上方託管的 hare_symbols；修改預設值會影響 save_options 執行態行為。",
          "hare_symbols is managed above. Changing defaults affects save_options runtime state."));
  t.set_plugins_switches_empty(
      set("没有匹配的方案开关。", "沒有符合的方案開關。",
          "No matching schema switches."));
  t.set_plugins_lua_title(set("Lua 组件", "Lua 元件", "Lua Components"));
  t.set_plugins_lua_hint(
      set("可逆启用或停用处理器（P）、滤镜（F）与翻译器（T），不会执行任何 Lua 脚本。",
          "可逆啟用或停用處理器（P）、濾鏡（F）與翻譯器（T），不會執行任何 Lua 腳本。",
          "Toggle Lua processors (P), filters (F), and translators (T) reversibly without executing Lua scripts."));
  t.set_plugins_lua_empty(
      set("没有匹配的 Lua 组件。", "沒有符合的 Lua 元件。",
          "No matching Lua components."));
  t.set_plugins_paired_warn(
      set("检测到成对的处理器 / 滤镜组件状态不一致，请确认是否符合预期。",
          "偵測到成對的處理器 / 濾鏡元件狀態不一致，請確認是否符合預期。",
          "Paired processor/filter components are out of sync. Check related rows."));
  t.set_btn_expand_expr(set("展开表达式", "展開表達式", "Show expression"));
  t.set_btn_collapse_expr(set("收起表达式", "收起表達式", "Hide expression"));
  t.set_conflict_sym_by_plug(
      set("下方「开关与 Lua 组件」草稿正占用此方案的 .custom.yaml，符号候选暂为只读。",
          "下方「開關與 Lua 元件」草稿正佔用此方案的 .custom.yaml，符號候選暫為唯讀。",
          "Switches/Lua draft currently holds this schema's custom.yaml. Symbol settings are read-only."));
  t.set_conflict_plug_by_sym(
      set("上方「符号候选」草稿正占用此方案的 .custom.yaml，开关与 Lua 组件暂为只读。",
          "上方「符號候選」草稿正佔用此方案的 .custom.yaml，開關與 Lua 元件暫為唯讀。",
          "Symbol Candidates draft currently holds this schema's custom.yaml. Switches/Lua are read-only."));
  t.set_btn_goto_plugins(
      set("前往下方开关与 Lua 组件", "前往下方開關與 Lua 元件",
          "Go to Switches & Lua"));
  t.set_btn_goto_symbols(
      set("前往符号候选", "前往符號候選", "Go to Symbol Candidates"));
  t.set_btn_save_other_draft(
      set("保存并部署原草稿", "儲存並部署原草稿", "Save & Deploy Draft"));
  t.set_btn_discard_other_edit(
      set("放弃原草稿并在此编辑", "放棄原草稿並在此編輯",
          "Discard Draft & Edit Here"));
  t.set_lbl_inherit(set("继承", "繼承", "Inherit"));
  t.set_a11y_toggle_lua(
      set("切换 Lua 组件", "切換 Lua 元件", "Toggle Lua component"));
  t.set_a11y_switch_select(
      set("默认开关值", "預設開關值", "Default switch value"));

  // Dictionary view
  t.set_dict_title(
      set("用户词典管理", "使用者詞典管理", "User Dictionary Management"));
  t.set_dict_subtitle(
      set("在本地安全维护 Rime 用户词典快照与文本导入导出。",
          "在本機安全維護 Rime 使用者詞典快照與文字匯入匯出。",
          "Back up, restore, export, and import Rime user dictionary snapshots locally."));
  t.set_dict_info_banner(
      set("词典操作在本地 Rime 维护窗口内串行执行，保留所有未保存的设置草稿，不触发云同步。",
          "詞典操作在本機 Rime 維護視窗內序列執行，保留所有未儲存的設定草稿，不觸發雲同步。",
          "Dictionary operations run serially in local Rime maintenance mode, preserve all unsaved settings drafts, and never trigger cloud sync."));
  t.set_dict_list_title(
      set("用户词典列表", "使用者詞典清單", "User Dictionaries"));
  t.set_dict_actions_title(set("词典操作", "詞典操作", "Dictionary Actions"));
  t.set_dict_selected_prefix(set("当前选中：", "目前選取：", "Selected: "));
  t.set_dict_none_selected(set("未选中", "未選取", "None"));
  t.set_dict_empty_title(set("当前未发现用户词典", "目前未發現使用者詞典",
                             "No user dictionaries found"));
  t.set_dict_empty_body(
      set("你仍可点击「恢复 / 合并快照…」导入已有词典备份。",
          "你仍可點擊「還原 / 合併快照…」匯入既有詞典備份。",
          "You can still click \"Restore / Merge Snapshot…\" to import an existing backup."));
  t.set_dict_group_safe(set("安全备份与导出", "安全備份與匯出",
                            "Backup & Export"));
  t.set_dict_group_merge(
      set("合并与导入（需确认）", "合併與匯入（需確認）",
          "Merge & Import (confirmation required)"));
  t.set_btn_dict_refresh(set("刷新列表", "重新整理", "Refresh List"));
  t.set_btn_dict_backup(set("备份快照 (.userdb.txt)",
                            "備份快照 (.userdb.txt)",
                            "Backup Snapshot (.userdb.txt)"));
  t.set_btn_dict_export(set("导出文本 (*.txt)…", "匯出文字 (*.txt)…",
                            "Export Text (*.txt)…"));
  t.set_btn_dict_restore(set("恢复 / 合并快照…", "復原 / 合併快照…",
                             "Restore / Merge Snapshot…"));
  t.set_btn_dict_import(set("导入文本到选中词典…",
                            "匯入文字至選取詞典…",
                            "Import Text into Selected…"));
  t.set_dict_confirm_restore_title(
      set("确认恢复 / 合并用户词典快照？",
          "確認復原 / 合併使用者詞典快照？",
          "Confirm Snapshot Restore / Merge"));
  t.set_dict_confirm_import_title(
      set("确认将文本词条导入选中词典？",
          "確認將文字詞條匯入選取詞典？",
          "Confirm Text Import"));
  t.set_dict_confirm_warn(
      set("提示：librime 词典合并不可原子回滚，建议先点击「备份快照」留存副本。",
          "提示：librime 詞典合併不可原子回滾，建議先點擊「備份快照」留存副本。",
          "librime dictionary merge is not atomically reversible. Consider backing up a snapshot first."));
  t.set_dict_confirm_target(
      set("目标词典：", "目標詞典：", "Target dictionary: "));
  t.set_dict_confirm_source(set("源文件：", "來源檔案：", "Source file: "));
  t.set_btn_dict_confirm_exec(
      set("确认执行", "確認執行", "Confirm & Run"));
  t.set_dict_result_title(
      set("最近操作结果", "最近操作結果", "Latest Operation Result"));
  t.set_dict_result_ok_badge(set("已完成", "已完成", "Completed"));
  t.set_dict_result_err_badge(set("失败", "失敗", "Failed"));
  t.set_btn_reveal_explorer(
      set("在资源管理器中定位", "在檔案總管中顯示", "Show in Explorer"));
  t.set_dict_reload_pending(
      set("操作已完成，但未检测到正在运行的紫毫服务。变更已写入磁盘，下次启动输入法时生效。",
          "操作已完成，但未偵測到執行中的紫毫服務。變更已寫入磁碟，下次啟動輸入法時生效。",
          "Completed offline: HareServer is not running. Changes apply next time the IME starts."));
  t.set_dict_reload_failed(
      set("文件已写入，但通知紫毫服务结束维护失败。请手动重新部署或重启服务。",
          "檔案已寫入，但通知紫毫服務結束維護失敗。請手動重新部署或重啟服務。",
          "Data changed, but EndMaintenance failed. Please redeploy or restart HareServer."));
  t.set_dict_count_suffix(set(" 项", " 項", " items"));
  t.set_btn_return_schemas(
      set("返回方案与部署", "返回方案與部署", "Back to Schemas"));

  // Close modal
  t.set_close_modal_title(
      set("存在未保存的修改", "存在未儲存的修改", "Unsaved changes"));
  t.set_close_modal_body(
      set("以下分区仍有未保存的草稿，关闭窗口将放弃这些更改：",
          "以下分區仍有未儲存的草稿，關閉視窗將放棄這些變更：",
          "The following sections have unsaved changes. Closing now will discard them:"));
  t.set_btn_close_review(
      set("返回检查", "返回檢查", "Return & Review"));
  t.set_btn_close_discard(
      set("放弃修改并关闭", "放棄修改並關閉", "Discard & Close"));

  // Appearance (§3.2)
  t.set_ap_tab_style(set("样式与字体", "樣式與字型", "Style & Fonts"));
  t.set_ap_tab_skins(set("图片皮肤", "圖片皮膚", "Image Skins"));
  t.set_ap_subtitle(
      set("配置配色方案、DirectWrite 系统字体、布局尺寸与实时 Direct2D 预览。",
          "設定配色方案、DirectWrite 系統字型、版面尺寸與即時 Direct2D 預覽。",
          "Configure color schemes, DirectWrite fonts, layout metrics, and live Direct2D preview."));
  t.set_ap_conflict_by_skins(
      set("「图片皮肤」当前持有 weasel.custom.yaml 的未保存草稿，样式与字体已设为只读。",
          "「圖片皮膚」目前持有 weasel.custom.yaml 的未儲存草稿，樣式與字型已設為唯讀。",
          "Image Skins currently holds an unsaved draft for weasel.custom.yaml. Style & Fonts is read-only."));
  t.set_btn_goto_skins(set("前往图片皮肤", "前往圖片皮膚", "Go to Image Skins"));
  t.set_btn_goto_style(set("前往样式与字体", "前往樣式與字型", "Go to Style & Fonts"));
  t.set_ap_schemes_title(set("配色方案", "配色方案", "Color Schemes"));
  t.set_ap_schemes_filter_ph(
      set("过滤配色方案…", "篩選配色方案…", "Filter color schemes…"));
  t.set_lbl_scheme_light(
      set("亮色配色 (style/color_scheme)",
          "亮色配色 (style/color_scheme)",
          "Light scheme (style/color_scheme)"));
  t.set_lbl_scheme_dark(
      set("暗色配色 (style/color_scheme_dark)",
          "暗色配色 (style/color_scheme_dark)",
          "Dark scheme (style/color_scheme_dark)"));
  t.set_ap_follow_light(
      set("跟随亮色方案", "跟隨亮色方案", "Follow light scheme"));
  t.set_ap_scheme_missing(
      set("当前所选配色方案在已部署预设中不存在。",
          "目前所選配色方案在已部署預設中不存在。",
          "Selected color scheme is missing from deployed presets."));
  t.set_ap_fonts_title(
      set("字体（DirectWrite 系统字体）",
          "字型（DirectWrite 系統字型）",
          "Fonts (DirectWrite)"));
  t.set_btn_pick_font(set("选择系统字体", "選擇系統字型", "System Fonts"));
  t.set_lbl_font_primary(set("候选字体", "候選字型", "Candidate font"));
  t.set_lbl_font_label(set("序号字体", "序號字型", "Label font"));
  t.set_lbl_font_comment(set("注释字体", "註解字型", "Comment font"));
  t.set_btn_change(set("更换", "更換", "Change"));
  t.set_ap_font_search_ph(
      set("搜索中文或英文字体族名…", "搜尋中文或英文字型家族名稱…",
          "Search localized or English font family…"));
  t.set_btn_inherit_primary(
      set("继承候选字体", "繼承候選字型", "Inherit Candidate Font"));
  t.set_btn_refresh_fonts(
      set("刷新字体列表", "重新整理字型清單", "Refresh Fonts"));
  t.set_ap_font_empty(
      set("未找到匹配的字体。", "未找到符合的字型。", "No matching fonts found."));
  t.set_ap_font_raw_expand(
      set("展开完整字体表达式（回退字体、字重与字符范围）",
          "展開完整字型運算式（備援字型、字重與字元範圍）",
          "Show full font expressions (fallbacks, weight, ranges)"));
  t.set_ap_font_raw_collapse(
      set("收起完整字体表达式", "收起完整字型運算式", "Hide full font expressions"));
  t.set_ap_layout_title(
      set("基础布局与外观", "基礎版面與外觀", "Layout & Appearance"));
  t.set_lbl_layout_type(set("排列方向", "排列方向", "Layout"));
  t.set_lbl_align_type(set("对齐方式", "對齊方式", "Alignment"));
  t.set_lbl_preedit_type(set("编码显示", "編碼顯示", "Preedit display"));
  t.set_lbl_inline_preedit(
      set("行内显示编码 (inline_preedit)",
          "行內顯示編碼 (inline_preedit)",
          "Inline preedit (inline_preedit)"));
  t.set_lbl_vertical_reverse(
      set("竖排自动换向 (vertical_auto_reverse)",
          "直排自動換向 (vertical_auto_reverse)",
          "Auto reverse vertical (vertical_auto_reverse)"));
  t.set_lbl_corner_radius(set("窗口圆角", "視窗圓角", "Corner radius"));
  t.set_lbl_hilited_radius(set("高亮圆角", "反白圓角", "Highlight radius"));
  t.set_lbl_border_w(set("边框宽度", "邊框寬度", "Border width"));
  t.set_lbl_margin_x(set("水平边距", "水平邊距", "Margin X"));
  t.set_lbl_margin_y(set("垂直边距", "垂直邊距", "Margin Y"));
  t.set_lbl_cand_spacing(set("候选间距", "候選間距", "Candidate spacing"));
  t.set_lbl_spacing(set("编码间距", "編碼間距", "Preedit spacing"));
  t.set_lbl_hilite_spacing(set("高亮间距", "反白間距", "Highlight spacing"));
  t.set_lbl_shadow_radius(set("阴影半径", "陰影半徑", "Shadow radius"));
  t.set_ap_more_expand(
      set("更多细节：高亮内边距、阴影偏移、宽高限制与标记文本",
          "更多細節：反白內邊距、陰影偏移、寬高限制與標記文字",
          "More details: highlight padding, shadow offset, size limits & mark text"));
  t.set_ap_more_collapse(
      set("收起更多细节", "收起更多細節", "Hide advanced layout details"));
  t.set_lbl_hilite_pad_x(set("高亮水平内边距", "反白水平內邊距", "Highlight pad X"));
  t.set_lbl_hilite_pad_y(set("高亮垂直内边距", "反白垂直內邊距", "Highlight pad Y"));
  t.set_lbl_shadow_off_x(set("阴影偏移 X", "陰影偏移 X", "Shadow offset X"));
  t.set_lbl_shadow_off_y(set("阴影偏移 Y", "陰影偏移 Y", "Shadow offset Y"));
  t.set_lbl_min_width(set("最小宽度", "最小寬度", "Min width"));
  t.set_lbl_min_height(set("最小高度", "最小高度", "Min height"));
  t.set_lbl_max_width(set("最大宽度", "最大寬度", "Max width"));
  t.set_lbl_max_height(set("最大高度", "最大高度", "Max height"));
  t.set_lbl_label_format(set("序号格式", "序號格式", "Label format"));
  t.set_lbl_mark_text(set("标记文本", "標記文字", "Mark text"));
  t.set_ap_preview_title(
      set("实时 Direct2D 预览", "即時 Direct2D 預覽", "Live Direct2D Preview"));
  t.set_ap_preview_theme_light(set("亮色", "亮色", "Light"));
  t.set_ap_preview_theme_dark(set("暗色", "暗色", "Dark"));
  t.set_ap_preview_mode_skin(set("当前皮肤", "目前皮膚", "Active Skin"));
  t.set_ap_preview_mode_plain(set("纯色对比", "純色對比", "Plain Color"));
  t.set_ap_preview_scope_base(set("基础样式", "基礎樣式", "Base Style"));
  t.set_ap_preview_scope_schema(set("方案生效", "方案生效", "Effective Schema"));
  t.set_ap_preview_loading(
      set("正在渲染 Direct2D 预览…", "正在算繪 Direct2D 預覽…",
          "Rendering Direct2D preview…"));
  t.set_ap_preview_collapse(set("收起预览 ▲", "收起預覽 ▲", "Hide preview ▲"));
  t.set_ap_preview_expand(set("展开预览 ▼", "展開預覽 ▼", "Show preview ▼"));
  t.set_ap_skin_fallback_warn(
      set("皮肤素材不可用，已回退纯色预览。",
          "皮膚素材無法使用，已退回純色預覽。",
          "Skin assets unavailable; fell back to plain preview."));
  t.set_ap_dark_fallback_note(
      set("跟随亮色方案", "跟隨亮色方案", "Following light scheme"));
  t.set_ap_active_skin_card(
      set("当前正叠加图片皮肤渲染候选窗。", "目前正疊加圖片皮膚算繪候選窗。",
          "An image skin is currently layered on top of this style."));
  t.set_btn_use_plain_clear(
      set("使用纯色（清除皮肤）", "使用純色（清除皮膚）", "Use Plain (Clear Skin)"));
  t.set_btn_edit_skin(set("编辑皮肤", "編輯皮膚", "Edit Skin"));
  t.set_ap_schema_override_card(
      set("当前方案单独覆盖了部分样式配置。", "目前方案單獨覆寫了部分樣式設定。",
          "Current input schema defines style overrides."));
  t.set_btn_revert_changes(set("还原更改", "還原變更", "Revert"));
  t.set_btn_reset(set("重置", "重設", "Reset"));
  t.set_lbl_unit_pt(set("pt", "pt", "pt"));

  // Image Skins Catalog & Editor (§3.2B / §3.2C)
  t.set_skins_title(set("皮肤", "皮膚", "Skins"));
  t.set_skins_subtitle(
      set("浏览、导入、新建并编辑图片皮肤，支持实时 Direct2D 与 APNG 动图预览。",
          "瀏覽、匯入、新增並編輯圖片皮膚，支援即時 Direct2D 與 APNG 動圖預覽。",
          "Browse, import, create, and customize image skins with live Direct2D and APNG preview."));
  t.set_skins_conflict_by_ap(
      set("「样式与字体」当前持有 weasel.custom.yaml 的未保存草稿，部署操作已锁定。",
          "「樣式與字型」目前持有 weasel.custom.yaml 的未儲存草稿，部署操作已鎖定。",
          "Style & Fonts currently holds an unsaved draft for weasel.custom.yaml. Deploy actions are locked."));
  t.set_btn_new_skin(set("新建皮肤", "新增皮膚", "New Skin"));
  t.set_btn_clear_pure(set("恢复纯色样式", "恢復純色樣式", "Restore Plain Style"));
  t.set_btn_import_file(set("导入文件…", "匯入檔案…", "Import File…"));
  t.set_skins_drop_idle(
      set("拖入 .ssf 皮肤包或 PNG/APNG/JPEG/BMP 图片，或点击选择文件",
          "拖入 .ssf 皮膚包或 PNG/APNG/JPEG/BMP 圖片，或點擊選擇檔案",
          "Drop a .ssf skin archive or PNG/APNG/JPEG/BMP image here, or click to browse"));
  t.set_skins_drop_limits(
      set("体积限制：.ssf ≤ 32 MiB / 单图 ≤ 16 MiB",
          "容量限制：.ssf ≤ 32 MiB / 單圖 ≤ 16 MiB",
          "Limits: .ssf ≤ 32 MiB / single image ≤ 16 MiB"));
  t.set_skins_drop_active(
      set("松开鼠标以导入该皮肤文件：", "放開滑鼠以匯入此皮膚檔案：",
          "Release to import this skin file: "));
  t.set_skins_empty_title(
      set("尚未发现图片皮肤", "尚未發現圖片皮膚", "No image skins found"));
  t.set_skins_empty_body(
      set("导入搜狗 .ssf 皮肤包或单张图片，或点击「新建皮肤」开始制作。",
          "匯入搜狗 .ssf 皮膚包或單張圖片，或點擊「新增皮膚」開始製作。",
          "Import a Sogou .ssf package or image, or create a brand-new skin to get started."));
  t.set_badge_active_skin(set("当前使用", "目前使用", "Active"));
  t.set_badge_builtin_ro(set("内置只读", "內建唯讀", "Built-in RO"));
  t.set_badge_apng(set("APNG", "APNG", "APNG"));
  t.set_badge_invalid(set("无效", "無效", "Invalid"));
  t.set_btn_edit(set("编辑", "編輯", "Edit"));
  t.set_btn_view_copy(set("查看 / 复制", "檢視 / 複製", "View / Copy"));
  t.set_btn_apply(set("应用", "套用", "Apply"));
  t.set_btn_applied(set("已应用", "已套用", "Applied"));
  t.set_btn_delete(set("删除", "刪除", "Delete"));
  t.set_skins_clear_confirm_title(
      set("确认恢复纯色样式？", "確認恢復純色樣式？",
          "Restore plain color style?"));
  t.set_skins_clear_confirm_body(
      set("此操作会清除 weasel.custom.yaml 中的 style/skin，不会删除本地皮肤文件。",
          "此操作會清除 weasel.custom.yaml 中的 style/skin，不會刪除本機皮膚檔案。",
          "This clears style/skin in weasel.custom.yaml. Your skin files remain intact."));
  t.set_btn_confirm_clear(
      set("确认恢复纯色", "確認恢復純色", "Confirm Restore Plain"));
  t.set_skins_del_confirm_title(
      set("确认将此用户皮肤移至回收站？", "確認將此使用者皮膚移至資源回收筒？",
          "Move this user skin to the Recycle Bin?"));
  t.set_skins_del_confirm_body(
      set("皮肤目录将送入 Windows 回收站，可随时恢复。",
          "皮膚目錄將送入 Windows 資源回收筒，可隨時復原。",
          "Skin files are moved to the Windows Recycle Bin and can be restored there."));
  t.set_skins_del_active_note(
      set("该皮肤当前正在使用，将先清除为纯色样式后再移至回收站。",
          "該皮膚目前正在使用，將先清除為純色樣式後再移至資源回收筒。",
          "This skin is currently active. It will be cleared to plain style before moving to the Recycle Bin."));
  t.set_btn_confirm_recycle(
      set("移至回收站", "移至資源回收筒", "Move to Recycle Bin"));
  t.set_btn_back_to_skins(set("← 返回列表", "← 返回清單", "← Back to Skins"));
  t.set_skin_editor_title_prefix(
      set("编辑皮肤：", "編輯皮膚：", "Edit Skin: "));
  t.set_skin_variant_light(set("亮色配置", "亮色設定", "Light"));
  t.set_skin_variant_dark(set("暗色覆盖", "暗色覆寫", "Dark Override"));
  t.set_skin_dark_info(
      set("暗色覆盖中未单独修改的项自动继承亮色配置。",
          "暗色覆寫中未單獨修改的項目自動繼承亮色設定。",
          "Fields not edited under Dark Override automatically inherit from the Light variant."));
  t.set_skin_shared_ro_warn(
      set("此皮肤为内置只读皮肤，可复制为我的皮肤后再修改。",
          "此皮膚為內建唯讀皮膚，可複製為我的皮膚後再修改。",
          "This is a read-only built-in skin. Copy it to your user folder to customize."));
  t.set_btn_copy_to_user(
      set("复制为我的皮肤并编辑", "複製為我的皮膚並編輯", "Copy & Edit"));
  t.set_skin_assets_title(set("已导入素材条", "已匯入素材條", "Imported Assets"));
  t.set_btn_import_more_img(
      set("继续导入图片…", "繼續匯入圖片…", "Import Image…"));
  t.set_skin_basic_title(set("基本信息", "基本資訊", "Basic Info"));
  t.set_lbl_skin_name(set("显示名称", "顯示名稱", "Display name"));
  t.set_lbl_skin_author(set("作者", "作者", "Author"));
  t.set_lbl_skin_id(
      set("皮肤 ID（只读）：", "皮膚 ID（唯讀）：", "Skin ID (read-only): "));
  t.set_skin_bg_title(set("背景图", "背景圖", "Background Image"));
  t.set_badge_inherit_light(set("继承亮色", "繼承亮色", "Inherits Light"));
  t.set_badge_dark_override(set("暗色独立", "暗色獨立", "Dark Override"));
  t.set_btn_reset_inherit(
      set("重置为继承", "重設為繼承", "Reset to Inherit"));
  t.set_btn_replace(set("更换", "更換", "Replace"));
  t.set_btn_clear(set("清除", "清除", "Clear"));
  t.set_lbl_bg_mode(set("模式", "模式", "Mode"));
  t.set_lbl_mode_stretch(set("拉伸", "拉伸", "Stretch"));
  t.set_lbl_mode_nineslice(set("九宫格", "九宮格", "9-Slice"));
  t.set_lbl_repeat_x(set("水平填充", "水平填滿", "Repeat X"));
  t.set_lbl_repeat_y(set("垂直填充", "垂直填滿", "Repeat Y"));
  t.set_lbl_tile(set("平铺", "平鋪", "Tile"));
  t.set_lbl_slice_insets(
      set("切边（像素）", "切邊（像素）", "9-Slice Insets (px)"));
  t.set_lbl_content_padding(
      set("内容留白（像素）", "內容留白（像素）", "Content Padding (px)"));
  t.set_lbl_left(set("左", "左", "Left"));
  t.set_lbl_top(set("上", "上", "Top"));
  t.set_lbl_right(set("右", "右", "Right"));
  t.set_lbl_bottom(set("下", "下", "Bottom"));
  t.set_err_slice_h(
      set("左 + 右 必须小于原图宽度。", "左 + 右 必須小於原圖寬度。",
          "Left + Right must be less than image width."));
  t.set_err_slice_v(
      set("上 + 下 必须小于原图高度。", "上 + 下 必須小於原圖高度。",
          "Top + Bottom must be less than image height."));
  t.set_skin_sprites_title(
      set("立绘（最多 4 张）", "立繪（最多 4 張）", "Sprites (max 4)"));
  t.set_lbl_slot(set("槽位", "槽位", "Slot"));
  t.set_btn_add_slot(set("+ 添加", "+ 新增", "+ Add"));
  t.set_lbl_anchor(set("锚点（3×3）", "錨點（3×3）", "Anchor (3×3)"));
  t.set_lbl_pivot(set("基准点（3×3）", "基準點（3×3）", "Pivot (3×3)"));
  t.set_lbl_offset_x(set("偏移 X", "偏移 X", "Offset X"));
  t.set_lbl_offset_y(set("偏移 Y", "偏移 Y", "Offset Y"));
  t.set_btn_zero(set("归零", "歸零", "Zero"));
  t.set_lbl_scale(set("缩放", "縮放", "Scale"));
  t.set_lbl_zorder(set("层级", "層級", "Layer"));
  t.set_lbl_z_behind(set("文字下方", "文字下方", "Behind Text"));
  t.set_lbl_z_above(set("前景覆盖", "前景覆蓋", "Foreground"));
  t.set_skin_layout_expand(
      set("皮肤专属布局与字体覆盖（12 项）", "皮膚專屬版面與字型覆寫（12 項）",
          "Skin-specific layout & font overrides (12 fields)"));
  t.set_skin_layout_collapse(
      set("收起皮肤专属布局覆盖", "收起皮膚專屬版面覆寫",
          "Hide skin-specific layout overrides"));
  t.set_btn_reset_layout(
      set("恢复继承普通布局", "恢復繼承一般版面", "Reset to Normal Layout"));
  t.set_lbl_zoom(set("缩放", "縮放", "Zoom"));
  t.set_lbl_zoom_fit(set("适应", "適應", "Fit"));
  t.set_lbl_guides(set("参考线", "參考線", "Guides"));
  t.set_lbl_frame_fmt_prefix(set("帧 ", "影格 ", "Frame "));
  t.set_btn_play(set("播放", "播放", "Play"));
  t.set_btn_pause(set("暂停", "暫停", "Pause"));
  t.set_a11y_prev_frame(set("上一帧", "上一影格", "Previous frame"));
  t.set_a11y_next_frame(set("下一帧", "下一影格", "Next frame"));
  t.set_lbl_drag_sprite(set("拖拽立绘", "拖曳立繪", "Drag sprite"));
  t.set_btn_save_only(set("仅保存", "僅儲存", "Save Only"));
  t.set_btn_apply_skin(set("应用此皮肤", "套用此皮膚", "Apply Skin"));
  t.set_btn_save_apply(set("保存并应用", "儲存並套用", "Save & Apply"));
  t.set_lbl_horizontal(set("横向候选", "橫向候選", "Horizontal candidates"));
  t.set_lbl_font_face(set("字体名", "字型名稱", "Font face"));
  t.set_lbl_font_point(set("字号", "字級", "Font point"));
  t.set_skin_no_asset(set("尚未选择图片", "尚未選擇圖片", "No image selected"));
  t.set_skin_unsaved_draft_prefix(
      set("有未保存的皮肤编辑草稿：", "有未儲存的皮膚編輯草稿：",
          "Unsaved skin draft: "));
  t.set_skin_draft_guard_body(
      set("当前已有未保存的皮肤草稿，继续此操作会替换或放弃未保存修改。",
          "目前已有未儲存的皮膚草稿，繼續此操作會取代或放棄未儲存變更。",
          "An unsaved skin draft is open. Continuing will replace or discard unsaved edits."));
  t.set_btn_continue_editing(set("继续编辑", "繼續編輯", "Continue Editing"));
  t.set_btn_discard_draft(set("放弃草稿", "放棄草稿", "Discard Draft"));
  t.set_btn_back_to_draft(
      set("回到当前草稿", "回到目前草稿", "Back to Draft"));
  t.set_btn_discard_and_continue(
      set("放弃当前草稿并继续", "放棄目前草稿並繼續", "Discard & Continue"));
  t.set_skin_leave_guard_title(
      set("有未保存的皮肤修改", "有未儲存的皮膚變更", "Unsaved skin changes"));
  t.set_skin_leave_guard_body(
      set("返回皮肤列表前，请选择继续编辑、先保存皮肤文件，或放弃未保存修改。",
          "返回皮膚清單前，請選擇繼續編輯、先儲存皮膚檔案，或放棄未儲存變更。",
          "Before returning to Skins, choose to keep editing, save the skin files, or discard changes."));
  t.set_btn_save_and_back(
      set("保存并返回", "儲存並返回", "Save & Return"));
  t.set_btn_discard_and_back(
      set("放弃修改并返回", "放棄變更並返回", "Discard & Return"));
  t.set_skin_asset_tag_bg(set("背景", "背景", "BG"));
  t.set_skin_asset_tag_sprite(set("立绘", "立繪", "Sprite"));
  t.set_skin_fg_overlay_warn(
      set("前景覆盖层会绘制在候选文字上方，请注意不要遮挡文字。",
          "前景覆蓋層會繪製在候選文字上方，請注意不要遮擋文字。",
          "Foreground layer draws above candidate text; avoid obscuring text."));
  t.set_a11y_drag_sprite(
      set("拖拽或用方向键微调立绘偏移", "拖曳或用方向鍵微調立繪偏移",
          "Drag or use arrow keys to nudge sprite offset"));
  t.set_a11y_dropzone(
      set("皮肤文件拖放导入区域，按回车或点击浏览文件",
          "皮膚檔案拖放匯入區域，按 Enter 或點擊瀏覽檔案",
          "Skin file dropzone, press Enter or click to browse"));
  t.set_a11y_slider_apng(
      set("APNG 帧进度滑块", "APNG 影格進度滑桿", "APNG frame scrubber"));
  t.set_a11y_slider_scale(
      set("立绘缩放滑块", "立繪縮放滑桿", "Sprite scale slider"));

  // Phase 4: General Settings & Unified Search
  t.set_gen_subtitle(
      set("统一检索内置设置、方案扩展、功能直达入口，或直接编辑受保护的 custom YAML。",
          "統一檢索內建設定、方案擴充、功能直達入口，或直接編輯受保護的 custom YAML。",
          "Search built-in settings, schema extensions, navigation shortcuts, or edit custom YAML directly."));
  t.set_gen_tab_common(set("常用与搜索", "常用與搜尋", "Common & Search"));
  t.set_gen_tab_advanced(set("高级文本", "進階文字", "Advanced YAML"));
  t.set_gen_search_placeholder(
      set("搜索设置、开关、字号、候选、皮肤、词典、符号或 Lua 模块… (Ctrl+F)",
          "搜尋設定、開關、字號、候選、皮膚、詞典、符號或 Lua 模組… (Ctrl+F)",
          "Search settings, switches, fonts, skins, dicts, symbols, or Lua... (Ctrl+F)"));
  t.set_gen_btn_clear(set("清空", "清除", "Clear"));
  t.set_gen_schema_badge_prefix(set("当前方案：", "目前方案：", "Active schema: "));
  t.set_gen_grp_all(set("全部", "全部", "All"));
  t.set_gen_grp_status(set("状态与提示", "狀態與提示", "Status & Tips"));
  t.set_gen_grp_behavior(set("行为与热键", "行為與熱鍵", "Behavior & Hotkeys"));
  t.set_gen_grp_render(set("渲染与交互", "算繪與互動", "Rendering & Input"));
  t.set_gen_grp_schema(set("方案扩展", "方案擴充", "Schema Extensions"));
  t.set_gen_grp_appearance(set("外观与皮肤", "外觀與皮膚", "Appearance & Skins"));
  t.set_gen_grp_schemas_plugins(set("方案与插件", "方案與外掛", "Schemas & Plugins"));
  t.set_gen_badge_inherited(set("继承", "繼承", "Inherited"));
  t.set_gen_badge_explicit(set("已覆盖", "已覆寫", "Overridden"));
  t.set_gen_badge_managed(set("受托管", "受託管", "Managed"));
  t.set_gen_badge_readonly(set("只读", "唯讀", "Read-only"));
  t.set_gen_badge_shortcut(set("快捷跳转", "快速跳轉", "Shortcut"));
  t.set_gen_btn_reset_inherit(set("恢复继承", "恢復繼承", "Reset"));
  t.set_gen_btn_goto_setting(set("前往设置 →", "前往設定 →", "Open Setting →"));
  t.set_gen_empty_msg(
      set("未找到匹配的设置项。", "找不到相符的設定項目。", "No matching settings found."));
  t.set_gen_btn_goto_advanced(set("前往高级文本", "前往進階文字", "Open Advanced YAML"));
  t.set_gen_contrib_invalid_prefix(
      set("方案扩展 hare-settings.yaml 校验未通过：",
          "方案擴充 hare-settings.yaml 驗證未通過：",
          "Invalid hare-settings.yaml extension: "));
  t.set_gen_conflict_single_target(
      set("当前已有针对另一配置文件的未保存修改：",
          "目前已有針對另一設定檔的未儲存變更：",
          "Unsaved General edits already exist for "));
  t.set_gen_a11y_search(set("搜索全部设置", "搜尋全部設定", "Search all settings"));

  // Phase 4: Direct Bounded Advanced YAML Editor
  t.set_adv_lbl_target(set("目标文件", "目標檔案", "Target file"));
  t.set_adv_target_weasel(
      set("weasel.custom.yaml（紫毫外观与行为）",
          "weasel.custom.yaml（紫毫外觀與行為）",
          "weasel.custom.yaml (Hare UI & behavior)"));
  t.set_adv_target_default(
      set("default.custom.yaml（全局方案与热键）",
          "default.custom.yaml（全域方案與熱鍵）",
          "default.custom.yaml (Global schemas & hotkeys)"));
  t.set_adv_target_schema(
      set("方案 .custom.yaml", "方案 .custom.yaml", "Schema .custom.yaml"));
  t.set_adv_info_backup(
      set("每次保存并部署前会自动在 .hare-settings 生成完整备份；失败自动回滚。",
          "每次儲存並部署前會自動於 .hare-settings 建立完整備份；失敗自動回滾。",
          "A full backup is created under .hare-settings before saving and deploying; failures roll back automatically."));
  t.set_adv_oversized_msg(
      set("当前文件超过 256 KiB 编辑上限，已锁定为只读视图。请使用外部编辑器修改后点击「重新载入」。",
          "目前檔案超過 256 KiB 編輯上限，已鎖定為唯讀檢視。請以外部編輯器修改後點擊「重新載入」。",
          "This file exceeds the 256 KiB editor limit and is locked read-only. Edit externally and click Reload."));
  t.set_adv_encoding_readonly_msg(
      set("当前文件包含无效 UTF-8 或嵌入空字节，已锁定为只读。",
          "目前檔案包含無效 UTF-8 或嵌入空位元組，已鎖定為唯讀。",
          "This file contains invalid UTF-8 or embedded NUL bytes and is locked read-only."));
  t.set_adv_managed_msg(
      set("检测到受托管区域（hare_symbols / hare_stage9），手动修改可能与专用设置页冲突。",
          "偵測到受託管區域（hare_symbols / hare_stage9），手動修改可能與專用設定頁衝突。",
          "Contains managed hare_symbols / hare_stage9 sections. Editing them manually may conflict with dedicated views."));
  t.set_adv_mixed_eol_msg(
      set("检测到混用 CRLF/LF 换行符，保存前请勾选确认统一规范为 CRLF。",
          "偵測到混用 CRLF/LF 換行符，儲存前請勾選確認統一規範為 CRLF。",
          "Mixed CRLF/LF line endings detected. Confirm normalization before saving."));
  t.set_adv_mixed_eol_check(
      set("确认保存时将全文混合换行统一规范为 CRLF",
          "確認儲存時將全文混合換行統一規範為 CRLF",
          "Normalize mixed line endings to CRLF on save"));
  t.set_adv_guard_switch_msg(
      set("当前文件存在未保存编辑，切换目标文件前请选择保存或放弃修改。",
          "目前檔案存在未儲存編輯，切換目標檔案前請選擇儲存或放棄變更。",
          "You have unsaved edits in the current file. Save or discard before switching target files?"));
  t.set_adv_guard_reload_msg(
      set("当前文件存在未保存编辑，重新载入前请选择保存或放弃修改。",
          "目前檔案存在未儲存編輯，重新載入前請選擇儲存或放棄變更。",
          "You have unsaved edits in the current file. Save or discard before reloading from disk?"));
  t.set_adv_btn_save_continue(set("保存并部署", "儲存並部署", "Save & Continue"));
  t.set_adv_btn_discard_continue(
      set("放弃修改并继续", "放棄變更並繼續", "Discard & Continue"));
  t.set_adv_btn_cancel(set("取消", "取消", "Cancel"));
  t.set_adv_btn_locate_error(set("定位错误行", "定位錯誤行", "Jump to Error"));
  t.set_adv_empty_confirm_title(
      set("确认清空现有自定义配置？", "確認清空現有自訂設定？",
          "Clear this custom configuration?"));
  t.set_adv_empty_confirm_body(
      set("原文件将先完整备份至 .hare-settings，确认后写入空文件并重新部署。",
          "原檔案將先完整備份至 .hare-settings，確認後寫入空檔案並重新部署。",
          "The original file will be backed up to .hare-settings before publishing an empty file."));
  t.set_adv_btn_confirm_empty(set("确认清空并部署", "確認清空並部署", "Clear & Deploy"));
  t.set_adv_btn_reload(set("重新载入", "重新載入", "Reload"));
  t.set_adv_btn_validate(set("校验语法", "驗證語法", "Validate YAML"));
  t.set_adv_lines_suffix(set(" 行", " 行", " lines"));
  t.set_adv_readonly_badge(set("只读", "唯讀", "Read-only"));
  t.set_adv_a11y_editor(
      set("高级 YAML 文本编辑器", "進階 YAML 文字編輯器",
          "Advanced YAML text editor"));

  // Phase 4: 5-Stage Local Data Import
  t.set_imp_subtitle(
      set("从官方小狼毫或其他 Rime 目录本地导入配置、词库、皮肤与快照，不触发任何云同步。",
          "從官方小狼毫或其他 Rime 目錄本機匯入設定、詞庫、皮膚與快照，不觸發任何雲同步。",
          "Import Rime configurations, dictionaries, skins, and snapshots locally without cloud sync activity."));
  t.set_imp_btn_redetect(set("重新检测目录", "重新偵測目錄", "Redetect Folders"));
  t.set_imp_card_target(set("目标目录（紫毫）", "目標目錄（紫毫）", "Target Folder (Hare)"));
  t.set_imp_card_source(set("导入来源", "匯入來源", "Import Source"));
  t.set_imp_src_weasel(set("官方小狼毫目录", "官方小狼毫目錄", "Official Weasel folder"));
  t.set_imp_src_custom(set("其他 Rime 目录", "其他 Rime 目錄", "Other Rime folder"));
  t.set_imp_btn_pick_folder(set("选择其他目录…", "選擇其他目錄…", "Choose Other Folder…"));
  t.set_imp_src_missing(set("未检测到", "未偵測到", "Not detected"));
  t.set_imp_shared_blocked(
      set("紫毫与官方小狼毫共用同一目录，已禁止导入以防覆盖正在使用的文件。",
          "紫毫與官方小狼毫共用同一目錄，已禁止匯入以防覆寫使用中的檔案。",
          "Hare and official Weasel share the same directory. Importing is blocked to prevent overwriting live files."));
  t.set_imp_journal_blocked(
      set("检测到上次导入遗留的未完成恢复日志，已禁止新的导入提交。请按恢复步骤核对 backup 目录与恢复日志。",
          "偵測到上次匯入遺留的未完成復原日誌，已禁止新的匯入提交。請依復原步驟核對 backup 目錄與日誌。",
          "An unfinished recovery journal from a prior import was found. Review the backup and journal before starting a new import."));
  t.set_imp_idle_title(set("准备就绪，等待扫描", "準備就緒，等待掃描", "Ready to scan"));
  t.set_imp_idle_body(
      set("扫描为严格只读操作：不会修改源目录、不会写入目标目录、也不会执行任何 Lua 脚本。",
          "掃描為嚴格唯讀操作：不會修改來源目錄、不會寫入目標目錄、也不會執行任何 Lua 指令碼。",
          "Scanning is strictly read-only: it never modifies the source folder, never writes the target folder, and never executes Lua scripts."));
  t.set_imp_btn_scan(set("扫描源目录", "掃描來源目錄", "Scan Source Folder"));
  t.set_imp_btn_rescan(set("重新扫描", "重新掃描", "Rescan"));
  t.set_imp_empty_title(
      set("未发现可导入的项目", "未發現可匯入的項目", "No importable items found"));
  t.set_imp_empty_body(
      set("所选导入类别在当前源目录中未找到匹配文件或词典快照。",
          "所選匯入類別在目前來源目錄中未找到相符檔案或詞典快照。",
          "No matching files or dictionary snapshots were found for the selected categories."));
  t.set_imp_leveldb_heading(
      set("如何迁移 LevelDB 词库", "如何遷移 LevelDB 詞庫",
          "How to migrate LevelDB dictionaries"));
  t.set_imp_leveldb_title(
      set("仅检测到原始 LevelDB 用户词库目录",
          "僅偵測到原始 LevelDB 使用者詞庫目錄",
          "Only raw LevelDB user databases were detected"));
  t.set_imp_leveldb_step1(
      set("1. 打开原小狼毫 / Rime 的用户词典管理工具。",
          "1. 開啟原小狼毫 / Rime 的使用者詞典管理工具。",
          "1. Open your previous Weasel/Rime user dictionary management tool."));
  t.set_imp_leveldb_step2(
      set("2. 将每个用户词典导出为 .userdb.txt 快照文件。",
          "2. 將每個使用者詞典匯出為 .userdb.txt 快照檔案。",
          "2. Export each user dictionary to a .userdb.txt snapshot file."));
  t.set_imp_leveldb_step3(
      set("3. 将导出的快照放入源目录后点击「重新扫描」。",
          "3. 將匯出的快照放入來源目錄後點擊「重新掃描」。",
          "3. Save snapshots into the source folder and click Rescan."));
  t.set_imp_stat_selected(set("已选文件与快照", "已選檔案與快照", "Selected items"));
  t.set_imp_stat_conflicts(set("存在冲突", "存在衝突", "Conflicts"));
  t.set_imp_stat_excluded(set("已排除 / 无效", "已排除 / 無效", "Excluded / Invalid"));
  t.set_imp_stat_space(set("预计所需空间", "預計所需空間", "Required space"));
  t.set_imp_btn_expand_details(set("展开文件明细", "展開檔案明細", "Show File Details"));
  t.set_imp_btn_collapse_details(set("收起文件明细", "收合檔案明細", "Hide File Details"));
  t.set_imp_card_categories(set("导入类别", "匯入類別", "Categories"));
  t.set_imp_card_conflict(set("冲突处理策略", "衝突處理策略", "Conflict Policy"));
  t.set_imp_pol_keep(set("保留已有（推荐）", "保留既有（建議）", "Keep existing (recommended)"));
  t.set_imp_pol_replace(
      set("覆盖并备份旧文件", "覆寫並備份舊檔案", "Replace & back up existing"));
  t.set_imp_pol_note1(set("内容完全相同的文件始终跳过。", "內容完全相同的檔案始終略過。", "Identical files are always skipped."));
  t.set_imp_pol_note2(set("被覆盖文件将先备份至 .hare-import。", "被覆寫檔案將先備份至 .hare-import。", "Replaced files are backed up under .hare-import."));
  t.set_imp_pol_note3(set("用户词典快照以增量方式合并。", "使用者詞典快照以增量方式合併。", "User dictionary snapshots are merged incrementally."));
  t.set_imp_col_cat(set("类别", "類別", "Category"));
  t.set_imp_col_path(set("相对路径", "相對路徑", "Relative Path"));
  t.set_imp_col_size(set("大小", "大小", "Size"));
  t.set_imp_col_action(set("处理方式", "處理方式", "Action"));
  t.set_imp_confirm_title(set("最终确认", "最終確認", "Final Confirmation"));
  t.set_imp_fact_source(set("来源", "來源", "Source"));
  t.set_imp_fact_target(set("目标", "目標", "Target"));
  t.set_imp_fact_add(set("新增 / 合并", "新增 / 合併", "Add / Merge"));
  t.set_imp_fact_replace(set("覆盖并备份", "覆寫並備份", "Replace & Backup"));
  t.set_imp_fact_space(set("空间（需 / 可用）", "空間（需 / 可用）", "Space (Req / Avail)"));
  t.set_imp_fact_backup(set("备份位置", "備份位置", "Backup Location"));
  t.set_imp_cloud_isolation(
      set("本地数据导入不会触发任何云同步活动。",
          "本機資料匯入不會觸發任何雲同步活動。",
          "Local import does not trigger any cloud sync activity."));
  t.set_imp_lua_trust_check(
      set("我了解导入的 Lua 脚本将以当前用户权限执行，并确认来源目录完全可信。",
          "我瞭解匯入的 Lua 指令碼將以目前使用者權限執行，並確認來源目錄完全可信。",
          "I understand imported Lua scripts run with my user permissions and trust the source folder."));
  t.set_imp_dirty_conflict_prefix(
      set("以下未保存草稿会影响导入目标文件：",
          "以下未儲存草稿會影響匯入目標檔案：",
          "Unsaved drafts affect imported files: "));
  t.set_imp_btn_goto_draft(set("前往处理草稿", "前往處理草稿", "Review Draft"));
  t.set_imp_space_error(
      set("目标磁盘可用空间不足，无法安全执行导入。",
          "目標磁碟可用空間不足，無法安全執行匯入。",
          "Insufficient free disk space on the target volume."));
  t.set_imp_btn_start(set("开始导入", "開始匯入", "Start Import"));
  t.set_imp_prog_title(set("正在执行本地数据导入…", "正在執行本機資料匯入…", "Importing local data…"));
  t.set_imp_prog_stage_prefix(set("阶段 ", "階段 ", "Stage "));
  t.set_imp_prog_cancellable(
      set("当前处于准备阶段，可安全取消。", "目前處於準備階段，可安全取消。",
          "Preparation can be cancelled safely right now."));
  t.set_imp_prog_protected(
      set("已进入受保护写入 / 发布阶段，为保护文件一致性暂不可取消。",
          "已進入受保護寫入 / 發佈階段，為保護檔案一致性暫不可取消。",
          "Protected write/publish phase is running; cancellation is disabled to protect your files."));
  t.set_imp_btn_cancel(set("取消导入", "取消匯入", "Cancel Import"));
  t.set_imp_res_title(set("导入结果", "匯入結果", "Import Result"));
  t.set_imp_res_published(set("已写入文件", "已寫入檔案", "Files published"));
  t.set_imp_res_backed_up(set("已备份旧文件", "已備份舊檔案", "Files backed up"));
  t.set_imp_res_skipped(set("已跳过项", "已略過項目", "Skipped"));
  t.set_imp_res_dict_ok(set("已合并词库", "已合併詞庫", "Dicts merged"));
  t.set_imp_res_dict_fail(set("合并失败词库", "合併失敗詞庫", "Dicts failed"));
  t.set_imp_res_dict_unattempted(set("未尝试词库", "未嘗試詞庫", "Dicts skipped"));
  t.set_imp_lbl_backup_path(set("保留备份目录", "保留備份目錄", "Backup directory"));
  t.set_imp_lbl_journal_path(set("恢复日志路径", "復原日誌路徑", "Recovery journal"));
  t.set_imp_rec_step1(
      set("1. 保持备份目录与恢复日志原样，勿手动删除。",
          "1. 保持備份目錄與復原日誌原樣，勿手動刪除。",
          "1. Keep the backup directory and recovery journal untouched."));
  t.set_imp_rec_step2(
      set("2. 根据恢复日志核对受影响文件，必要时从备份目录还原。",
          "2. 依據復原日誌核對受影響檔案，必要時自備份目錄還原。",
          "2. Inspect affected files and restore original backups if needed."));
  t.set_imp_rec_step3(
      set("3. 确认用户目录正常后，再移走已处理的恢复日志。",
          "3. 確認使用者目錄正常後，再移走已處理的復原日誌。",
          "3. Remove the resolved journal only after verifying your user folder."));
  t.set_imp_btn_return(set("返回概览", "返回概覽", "Back to Overview"));
  t.set_imp_cat_config(set("配置文件 YAML", "設定檔 YAML", "Config YAML"));
  t.set_imp_cat_dicts(set("词库文件", "詞庫檔案", "Dictionaries"));
  t.set_imp_cat_opencc(set("OpenCC 滤镜", "OpenCC 濾鏡", "OpenCC"));
  t.set_imp_cat_skins(set("图片皮肤", "圖片皮膚", "Skins"));
  t.set_imp_cat_snapshots(set("词典快照", "詞典快照", "Dict Snapshots"));
  t.set_imp_cat_lua(set("Lua 脚本", "Lua 指令碼", "Lua Scripts"));
  t.set_imp_cat_gram(set("语言模型", "語言模型", "Language Model"));
  t.set_imp_st_1(set("扫描", "掃描", "Scan"));
  t.set_imp_st_2(set("暂存", "暫存", "Stage"));
  t.set_imp_st_3(set("备份", "備份", "Backup"));
  t.set_imp_st_4(set("发布", "發佈", "Publish"));
  t.set_imp_st_5(set("部署", "部署", "Deploy"));
  t.set_imp_st_6(set("词库", "詞庫", "Dicts"));
  t.set_imp_st_7(set("重载", "重載", "Reload"));
}

std::string LocalizedCloudBannerFooterSummary(SettingsLocale loc,
                                              const std::string& level) {
  if (level == "recovery") {
    return PickStr(loc, "需恢复处理，请按上方提示操作",
                   "需復原處理，請依上方提示操作",
                   "Recovery required — see banner above");
  }
  return PickStr(loc, "同步需要处理，请查看上方提示",
                 "同步需要處理，請查看上方提示",
                 "Sync needs attention — see banner above");
}

std::string LocalizedCloudStatusText(SettingsLocale loc,
                                     const std::string& code,
                                     bool config_saved_with_key_error) {
  if (code.empty())
    return {};
  if (code == "busy_load")
    return PickStr(loc, "正在加载云同步设置…", "正在載入雲同步設定…",
                   "Loading cloud sync settings…");
  if (code == "load_failed")
    return PickStr(loc, "云同步设置读取失败。", "雲同步設定讀取失敗。",
                   "Failed to load cloud sync settings.");
  if (code == "busy_save")
    return PickStr(loc, "正在保存设置…", "正在儲存設定…", "Saving settings…");
  if (code == "busy_test")
    return PickStr(loc, "正在连接存储…", "正在連線儲存…", "Testing connection…");
  if (code == "busy_key")
    return PickStr(loc, "正在派生密钥，约需数秒…",
                   "正在派生金鑰，約需數秒…", "Deriving data key…");
  if (code == "busy_sync")
    return PickStr(loc, "正在同步…", "正在同步…", "Syncing…");
  if (code == "busy_conflict")
    return PickStr(loc, "另一项任务正在运行，请等待完成后重试。",
                   "另一項任務正在執行，請等待完成後重試。",
                   "Another operation is running. Please wait and retry.");
  if (code == "saved")
    return PickStr(loc, "设置已保存", "設定已儲存", "Settings saved.");
  if (code == "save_failed")
    return PickStr(loc, "设置写入失败，注册表不可写。",
                   "設定寫入失敗，登錄檔不可寫。",
                   "Failed to save settings to the registry.");
  if (code == "interval_invalid")
    return PickStr(loc, "同步间隔必须是 0 到 1440 之间的整数。",
                   "同步間隔必須是 0 到 1440 之間的整數。",
                   "Sync interval must be an integer between 0 and 1440.");
  if (code == "test_ok")
    return PickStr(loc, "连接成功", "連線成功", "Connection succeeded.");
  if (code == "test_incomplete")
    return PickStr(loc, "配置尚不完整", "設定尚不完整",
                   "Backend configuration is incomplete.");
  if (code == "test_unreachable")
    return PickStr(loc, "连不上：请检查地址、凭证与网络。",
                   "連不上：請檢查網址、憑證與網路。",
                   "Unreachable: check URL, credentials, and network.");
  if (code == "key_ok")
    return PickStr(loc, "数据密钥已就绪", "資料金鑰已就緒",
                   "Data key is ready.");
  if (config_saved_with_key_error) {
    if (code == "key_unreachable")
      return PickStr(
          loc, "配置已保存，但存储不可达，未能建立密钥。",
          "設定已儲存，但儲存不可達，未能建立金鑰。",
          "Configuration saved, but storage is unreachable; data key was not established.");
    if (code == "key_wrong_password")
      return PickStr(
          loc, "配置已保存，但主密码与远端现有密钥不匹配。",
          "設定已儲存，但主密碼與遠端現有金鑰不符。",
          "Configuration saved, but the master password does not match the existing remote key.");
    if (code == "key_no_backend")
      return PickStr(
          loc, "配置已保存，但后端配置不完整，未能建立密钥。",
          "設定已儲存，但後端設定不完整，未能建立金鑰。",
          "Configuration saved, but backend configuration is incomplete; data key was not established.");
    if (code == "key_generate_failed")
      return PickStr(loc, "配置已保存，但生成数据密钥失败。",
                     "設定已儲存，但產生資料金鑰失敗。",
                     "Configuration saved, but generating the data key failed.");
    if (code == "key_publish_failed")
      return PickStr(
          loc, "配置已保存，但密钥未能写入存储。",
          "設定已儲存，但金鑰未能寫入儲存。",
          "Configuration saved, but publishing the data key to storage failed.");
    if (code == "key_cache_failed")
      return PickStr(
          loc, "配置已保存，但密钥未能缓存到本机。",
          "設定已儲存，但金鑰未能快取至本機。",
          "Configuration saved, but caching the data key locally failed.");
    return PickStr(loc, "配置已保存，但建立数据密钥失败。",
                   "設定已儲存，但建立資料金鑰失敗。",
                   "Configuration saved, but establishing the data key failed.");
  }
  if (code == "key_short")
    return PickStr(loc, "主密码至少需要 10 位。", "主密碼至少需要 10 位。",
                   "Master password must be at least 10 characters.");
  if (code == "key_mismatch")
    return PickStr(loc, "两次输入的主密码不一致。",
                   "兩次輸入的主密碼不一致。", "Passwords do not match.");
  if (code == "key_no_backend")
    return PickStr(loc, "后端配置不完整，先填好再建立密钥。",
                   "後端設定不完整，先填好再建立金鑰。",
                   "Complete backend configuration before setting up the key.");
  if (code == "key_wrong_password")
    return PickStr(loc, "密码不对：这个存储上的密钥解不开。",
                   "密碼錯誤：無法解開此儲存上的金鑰。",
                   "Wrong password: could not unwrap the stored data key.");
  if (code == "key_generate_failed")
    return PickStr(loc, "生成密钥失败", "產生金鑰失敗",
                   "Failed to generate data key.");
  if (code == "key_publish_failed")
    return PickStr(loc, "密钥写不进存储", "金鑰無法寫入儲存",
                   "Failed to publish wrapped data key.");
  if (code == "key_cache_failed")
    return PickStr(loc, "密钥无法缓存到本机", "金鑰無法快取至本機",
                   "Failed to cache data key locally.");
  if (code == "key_unreachable")
    return PickStr(loc, "存储不可达，未做任何改动。",
                   "儲存不可達，未做任何變更。",
                   "Storage unreachable; no changes made.");
  if (code == "sync_ok")
    return PickStr(loc, "同步完成", "同步完成", "Sync completed.");
  if (code == "sync_cloud_failed")
    return PickStr(loc, "本机词库已合并，但云端这一轮失败：请检查密钥与连接。",
                   "本機詞庫已合併，但雲端這一輪失敗：請檢查金鑰與連線。",
                   "Local merge finished, but cloud transfer failed: check key and connection.");
  if (code == "sync_unsupported_snapshot_format")
    return PickStr(
        loc,
        "存储中有此版本不读取的旧格式快照。必须删除这些词库快照（不要删除数据密钥）；各设备会在下次同步时重新上传。主密码和已存的数据密钥仍然有效。",
        "儲存中有此版本不讀取的舊格式快照。必須刪除這些詞庫快照（不要刪除資料金鑰）；各裝置會在下次同步時重新上傳。主密碼和已存的資料金鑰仍然有效。",
        "Legacy snapshot format found in storage. Remove old dictionary snapshots (keep the data key); devices will re-upload on next sync.");
  if (code == "sync_local_recovery_required")
    return PickStr(
        loc,
        "本地文件事务未能完整收尾。请停止同步并保留同步目录里的 .hare.bak.* 文件，用它检查或恢复原内容。",
        "本機檔案事務未能完整收尾。請停止同步並保留同步目錄裡的 .hare.bak.* 檔案，用它檢查或復原原內容。",
        "Local file transaction needs recovery. Stop syncing and inspect .hare.bak.* files in your sync directory.");
  if (code == "sync_user_dir_changed")
    return PickStr(
        loc,
        "检测到紫毫用户目录配置已在外部变更，请关闭并重新打开设置窗口后再执行同步。",
        "偵測到紫毫使用者目錄設定已在外部變更，請關閉並重新開啟設定視窗後再執行同步。",
        "Hare user directory changed externally. Reopen Settings before syncing.");
  return PickStr(loc, "同步失败", "同步失敗", "Sync failed.");
}

std::string LocalizedDictionaryStatusText(SettingsLocale loc,
                                          const DictionarySnapshot& snap) {
  const std::string& code = snap.last_status_code;
  if (code == "dict_refreshed")
    return PickStr(loc, "已刷新用户词典列表。", "已重新整理使用者詞典清單。",
                   "User dictionary list refreshed.");
  if (code == "dict_empty")
    return PickStr(loc, "当前未发现用户词典。", "目前未發現使用者詞典。",
                   "No user dictionaries found.");
  if (code == "dict_backup_ok")
    return PickStr(loc, "已备份用户词典快照。", "已備份使用者詞典快照。",
                   "User dictionary snapshot backed up.");
  if (code == "dict_restore_ok") {
    if (snap.list_refresh_failed)
      return PickStr(
          loc,
          "已恢复并合并用户词典快照，但刷新词典列表失败，请点击「刷新列表」重试。",
          "已復原並合併使用者詞典快照，但重新整理詞典清單失敗，請點擊「重新整理」重試。",
          "Snapshot restored and merged, but refreshing the dictionary list failed. Click \"Refresh List\" to retry.");
    return PickStr(loc, "已恢复并合并用户词典快照，列表已刷新。",
                   "已復原並合併使用者詞典快照，清單已重新整理。",
                   "Snapshot restored and merged. Catalog refreshed.");
  }
  if (code == "dict_export_ok") {
    const std::string n =
        snap.last_record_count.has_value()
            ? std::to_string(*snap.last_record_count)
            : "0";
    if (loc == SettingsLocale::kZhCn)
      return "已导出 " + n + " 条记录。";
    if (loc == SettingsLocale::kZhTw)
      return "已匯出 " + n + " 筆記錄。";
    return "Exported " + n + " records.";
  }
  if (code == "dict_import_ok") {
    const std::string n =
        snap.last_record_count.has_value()
            ? std::to_string(*snap.last_record_count)
            : "0";
    if (snap.list_refresh_failed) {
      if (loc == SettingsLocale::kZhCn)
        return "已导入 " + n +
               " 条记录，但刷新词典列表失败，请点击「刷新列表」重试。";
      if (loc == SettingsLocale::kZhTw)
        return "已匯入 " + n +
               " 筆記錄，但重新整理詞典清單失敗，請點擊「重新整理」重試。";
      return "Imported " + n +
             " records, but refreshing the dictionary list failed. Click \"Refresh List\" to retry.";
    }
    if (loc == SettingsLocale::kZhCn)
      return "已导入 " + n + " 条记录，词典列表已刷新。";
    if (loc == SettingsLocale::kZhTw)
      return "已匯入 " + n + " 筆記錄，詞典清單已重新整理。";
    return "Imported " + n + " records. Catalog refreshed.";
  }
  if (code == "dict_selection_required")
    return PickStr(loc, "请先选择一个用户词典。", "請先選取一個使用者詞典。",
                   "Please select a user dictionary first.");
  if (code == "dict_selection_mismatch")
    return PickStr(
        loc,
        "当前选中的词典已变更，导入确认已取消。请重新确认目标词典。",
        "目前選取的詞典已變更，匯入確認已取消。請重新確認目標詞典。",
        "Selected dictionary changed; import confirmation was cancelled. Please retry.");
  if (code == "dict_invalid_snapshot")
    return PickStr(loc, "所选快照文件不存在或格式无效。",
                   "所選快照檔案不存在或格式無效。",
                   "Selected snapshot file is missing or invalid.");
  if (code == "dict_invalid_source")
    return PickStr(loc, "所选导入文本文件不存在或不可用。",
                   "所選匯入文字檔案不存在或不可用。",
                   "Selected import text file is missing or invalid.");
  if (code == "dict_invalid_destination")
    return PickStr(loc, "导出目标路径无效。", "匯出目標路徑無效。",
                   "Export destination path is invalid.");
  if (code == "dict_maintenance_busy")
    return PickStr(loc, "另一项部署或维护任务正在运行，请稍后重试。",
                   "另一項部署或維護任務正在執行，請稍後重試。",
                   "Another deployment or maintenance task is running.");
  if (code == "dict_server_unreachable")
    return PickStr(loc, "无法连接紫毫服务进入维护模式，已阻止词典写入。",
                   "無法連線紫毫服務進入維護模式，已阻止詞典寫入。",
                   "Unable to reach HareServer for maintenance mode.");
  if (code == "dict_user_dir_changed")
    return PickStr(loc, "紫毫用户目录已在外部变更，请重新打开设置窗口。",
                   "紫毫使用者目錄已在外部變更，請重新開啟設定視窗。",
                   "Hare user directory changed externally. Reopen Settings.");
  if (code == "dict_levers_unavailable")
    return PickStr(loc, "Rime levers 词典接口不可用。",
                   "Rime levers 詞典介面不可用。",
                   "Rime levers dictionary API is unavailable.");
  if (code == "dict_export_file_lost")
    return PickStr(loc, "导出完成但未找到目标文件。",
                   "匯出完成但未找到目標檔案。",
                   "Export completed, but output file was not found.");
  if (code == "busy_conflict")
    return PickStr(loc, "另一项任务正在运行，请等待完成后重试。",
                   "另一項任務正在執行，請等待完成後重試。",
                   "Another operation is running. Please wait and retry.");
  return PickStr(loc, "词典操作失败。", "詞典操作失敗。",
                 "Dictionary operation failed.");
}

std::string LocalizedSchemasStatusText(SettingsLocale loc,
                                       const SchemasViewState& state) {
  const std::string& code = state.status_code;
  if (code.empty())
    return {};
  if (code == "busy_load")
    return PickStr(loc, "正在读取方案与外部工具…", "正在讀取方案與外部工具…",
                   "Loading schemas & tools…");
  if (code == "busy_apply")
    return PickStr(loc, "正在保存并部署方案配置…", "正在儲存並部署方案設定…",
                   "Saving and deploying schemas…");
  if (code == "busy_redeploy")
    return PickStr(loc, "正在重新部署工作区…", "正在重新部署工作區…",
                   "Redeploying workspace…");
  if (code == "ok" || code == "unchanged")
    return PickStr(loc, "方案配置已部署。", "方案設定已部署。",
                   "Schema configuration deployed.");
  if (code == "redeploy_ok")
    return PickStr(loc, "工作区重新部署已完成。", "工作區重新部署已完成。",
                   "Workspace redeploy completed.");
  if (code == "saved_pending_reload")
    return PickStr(loc, "配置已写入磁盘，下次启动输入法时生效。",
                   "設定已寫入磁碟，下次啟動輸入法時生效。",
                   "Saved to disk; applies on next IME start.");
  if (code == "reload_failed")
    return PickStr(loc, "配置已写入，但通知服务重载失败。",
                   "設定已寫入，但通知服務重載失敗。",
                   "Saved, but notifying HareServer to reload failed.");
  if (code == "refresh_kept_draft")
    return PickStr(loc, "已刷新磁盘状态，保留当前未保存草稿。",
                   "已重新整理磁碟狀態，保留目前未儲存草稿。",
                   "Refreshed while preserving your unsaved draft.");
  if (code == "schema_list_empty")
    return PickStr(loc, "请至少保留一个已启用方案。",
                   "請至少保留一個已啟用方案。",
                   "At least one enabled schema is required.");
  if (code == "invalid_key")
    return PickStr(loc, "快捷键无效或超出 1–8 项限制。",
                   "快速鍵無效或超出 1–8 項限制。",
                   "Invalid hotkey or exceeds 1–8 entries.");
  if (code == "key_conflict")
    return PickStr(loc, "快捷键与已启用方案的符号展开键冲突。",
                   "快速鍵與已啟用方案的符號展開鍵衝突。",
                   "Hotkey conflicts with an enabled schema's symbol expand key.");
  if (code == "page_size_invalid")
    return PickStr(loc, "默认候选数量必须在 1 到 10 之间。",
                   "預設候選數量必須在 1 到 10 之間。",
                   "Default page size must be between 1 and 10.");
  if (code == "recovery_required")
    return PickStr(loc, "需手动恢复后才能继续写入，请查看上方提示。",
                   "需手動復原後才能繼續寫入，請查看上方提示。",
                   "Recovery required — see banner above.");
  if (code == "user_dir_changed")
    return PickStr(loc, "用户目录已在外部变更，请重新打开设置。",
                   "使用者目錄已在外部變更，請重新開啟設定。",
                   "User directory changed externally; reopen Settings.");
  if (code == "draft_conflict" || code == "conflict")
    return PickStr(loc, "目标配置正被其他分区占用或已在外变更。",
                   "目標設定正被其他分區佔用或已在外部變更。",
                   "Target file is locked by another draft or changed externally.");
  if (code == "tool_launched")
    return PickStr(loc, "已启动外部配置工具。", "已啟動外部設定工具。",
                   "External tool launched.");
  if (code == "tool_launch_failed" || code == "tool_not_found")
    return PickStr(loc, "启动外部工具失败。", "啟動外部工具失敗。",
                   "Failed to launch external tool.");
  if (code == "open_dir_ok")
    return PickStr(loc, "已在资源管理器中打开目录。",
                   "已在檔案總管中開啟目錄。", "Opened folder in Explorer.");
  if (code == "open_dir_invalid" || code == "open_dir_failed")
    return PickStr(loc, "无法打开目标目录。", "無法開啟目標目錄。",
                   "Unable to open folder.");
  if (code == "busy_conflict")
    return PickStr(loc, "另一项任务正在运行，请等待完成后重试。",
                   "另一項任務正在執行，請等待完成後重試。",
                   "Another operation is running. Please wait and retry.");
  return PickStr(loc, "方案部署操作失败。", "方案部署操作失敗。",
                 "Schema deployment operation failed.");
}

std::string LocalizedPluginsStatusText(SettingsLocale loc,
                                       const PluginsViewState& state) {
  const std::string& code = state.status_code;
  if (code.empty())
    return {};
  if (code == "busy_load")
    return PickStr(loc, "正在加载方案插件与开关…", "正在載入方案外掛與開關…",
                   "Loading plugins & switches…");
  if (code == "busy_apply")
    return PickStr(loc, "正在保存并部署方案设置…", "正在儲存並部署方案設定…",
                   "Saving and deploying schema settings…");
  if (code == "ok" || code == "unchanged")
    return PickStr(loc, "方案插件与开关已部署。", "方案外掛與開關已部署。",
                   "Plugins & switches deployed.");
  if (code == "saved_pending_reload")
    return PickStr(loc, "配置已写入磁盘，下次启动输入法时生效。",
                   "設定已寫入磁碟，下次啟動輸入法時生效。",
                   "Saved to disk; applies on next IME start.");
  if (code == "reload_failed")
    return PickStr(loc, "配置已写入，但通知服务重载失败。",
                   "設定已寫入，但通知服務重載失敗。",
                   "Saved, but notifying HareServer to reload failed.");
  if (code == "paired_mismatch")
    return PickStr(loc, "成对组件状态不一致，请检查相关条目。",
                   "成對元件狀態不一致，請檢查相關項目。",
                   "Paired processor/filter components differ.");
  if (code == "final_translator_required")
    return PickStr(loc, "不能停用最后一个可用翻译器。",
                   "不能停用最後一個可用翻譯器。",
                   "Cannot disable the final usable translator.");
  if (code == "key_conflict")
    return PickStr(loc, "该展开快捷键与其他功能存在冲突。",
                   "該展開快速鍵與其他功能存在衝突。",
                   "Expand hotkey conflicts with another binding.");
  if (code == "invalid_key")
    return PickStr(loc, "展开快捷键必须为 F6–F9。",
                   "展開快速鍵必須為 F6–F9。",
                   "Expand hotkey must be F6–F9.");
  if (code == "recovery_required")
    return PickStr(loc, "需手动恢复后才能继续写入，请查看上方提示。",
                   "需手動復原後才能繼續寫入，請查看上方提示。",
                   "Recovery required — see banner above.");
  if (code == "draft_conflict" || code == "conflict")
    return PickStr(loc, "同一方案的 .custom.yaml 存在未保存草稿冲突。",
                   "同一方案的 .custom.yaml 存在未儲存草稿衝突。",
                   "Target custom.yaml is locked by another draft.");
  if (code == "user_dir_changed")
    return PickStr(loc, "用户目录已在外部变更，请重新打开设置。",
                   "使用者目錄已在外部變更，請重新開啟設定。",
                   "User directory changed externally; reopen Settings.");
  if (code == "readonly_item")
    return PickStr(loc, "该条目为只读状态，无法修改。",
                   "該項目為唯讀狀態，無法修改。",
                   "This item is read-only.");
  if (code == "busy_conflict")
    return PickStr(loc, "另一项任务正在运行，请等待完成后重试。",
                   "另一項任務正在執行，請等待完成後重試。",
                   "Another operation is running. Please wait and retry.");
  return PickStr(loc, "插件与开关操作失败。", "外掛與開關操作失敗。",
                 "Plugin operation failed.");
}

std::string LocalizedDirtySectionList(SettingsLocale loc,
                                      const std::set<SettingsSection>& dirty) {
  std::string out;
  for (SettingsSection s : dirty) {
    if (!out.empty()) {
      out += (loc == SettingsLocale::kEnUs) ? ", " : "、";
    }
    out += SectionDisplayName(loc, s);
  }
  return out;
}

void ApplyCloudSnapshotToUi(SettingsApp& ui,
                            const CloudSnapshot& snap,
                            SettingsLocale locale,
                            bool overwrite_fields,
                            bool update_shared_chrome) {
  if (overwrite_fields) {
    ui.set_cloud_backend_index(BackendToIndex(snap.backend));
    ui.set_cloud_local_dir(WideToUtf8(snap.local_dir).c_str());
    ui.set_cloud_endpoint(snap.endpoint.c_str());
    ui.set_cloud_bucket(snap.bucket.c_str());
    ui.set_cloud_prefix(snap.prefix.empty() ? "hare/" : snap.prefix.c_str());
    ui.set_cloud_dav_url(snap.dav_url.c_str());
    ui.set_cloud_dav_username(snap.dav_username.c_str());
    ui.set_cloud_worker_url(snap.worker_url.c_str());
    ui.set_cloud_interval_text(std::to_string(snap.interval_minutes).c_str());
    ui.set_cloud_sync_on_startup(snap.sync_on_startup);
  }

  ui.set_cloud_has_access_key(snap.has_access_key);
  ui.set_cloud_has_secret_key(snap.has_secret_key);
  ui.set_cloud_has_dav_password(snap.has_dav_password);
  ui.set_cloud_has_worker_token(snap.has_worker_token);
  ui.set_cloud_has_data_key(snap.has_data_key);
  ui.set_cloud_installation_id(WideToUtf8(snap.installation_id).c_str());
  ui.set_cloud_sync_dir(WideToUtf8(snap.sync_dir.wstring()).c_str());

  if (snap.clear_secrets) {
    auto ak = ui.get_cloud_access_key();
    auto sk = ui.get_cloud_secret_key();
    auto dp = ui.get_cloud_dav_password();
    auto wt = ui.get_cloud_worker_token();
    WipeSlintSharedString(&ak);
    WipeSlintSharedString(&sk);
    WipeSlintSharedString(&dp);
    WipeSlintSharedString(&wt);
    ui.set_cloud_access_key("");
    ui.set_cloud_secret_key("");
    ui.set_cloud_dav_password("");
    ui.set_cloud_worker_token("");
  }
  if (snap.clear_passwords || snap.clear_secrets) {
    auto p = ui.get_cloud_password();
    auto c = ui.get_cloud_password_confirm();
    WipeSlintSharedString(&p);
    WipeSlintSharedString(&c);
    ui.set_cloud_password("");
    ui.set_cloud_password_confirm("");
  }

  const bool interval_err = (snap.status_code == "interval_invalid");
  const bool pw_err = (snap.status_code == "key_short" ||
                       snap.status_code == "key_mismatch");
  ui.set_cloud_interval_error(interval_err);
  ui.set_cloud_password_error(pw_err);
  ui.set_cloud_password_error_text(
      pw_err ? LocalizedCloudStatusText(locale, snap.status_code).c_str() : "");

  if (!update_shared_chrome)
    return;

  const std::string msg = LocalizedCloudStatusText(
      locale, snap.status_code, snap.config_saved_with_key_error);
  const bool show_banner = (snap.status_level == "recovery" ||
                            snap.status_code == "sync_user_dir_changed");
  if (show_banner) {
    ui.set_banner_visible(true);
    ui.set_banner_severity(snap.status_level == "recovery" ? "recovery"
                                                           : "error");
    ui.set_banner_message(msg.c_str());
    ui.set_banner_detail(
        snap.status_level == "recovery" && !snap.sync_dir.empty()
            ? WideToUtf8(snap.sync_dir.wstring()).c_str()
            : "");
    ui.set_footer_status(
        LocalizedCloudBannerFooterSummary(locale, snap.status_level).c_str());
    ui.set_footer_status_level(snap.status_level.c_str());
  } else {
    ui.set_footer_status(msg.c_str());
    ui.set_footer_status_level(snap.status_level.c_str());
    if (snap.status_level == "ok" || snap.status_level.empty()) {
      ui.set_banner_visible(false);
      ui.set_banner_message("");
      ui.set_banner_detail("");
    }
  }
}

void ApplyDictionarySnapshotToUi(SettingsApp& ui,
                                 const DictionarySnapshot& snap,
                                 SettingsLocale locale) {
  std::vector<DictItemData> rows;
  rows.reserve(snap.dictionaries.size());
  for (const auto& name : snap.dictionaries) {
    rows.push_back(DictItemData{slint::SharedString(name.c_str())});
  }
  ui.set_dict_items(
      std::make_shared<slint::VectorModel<DictItemData>>(std::move(rows)));
  ui.set_dict_count(static_cast<int>(snap.dictionaries.size()));
  ui.set_dict_selected(snap.selected_dict.c_str());
  ui.set_dict_sync_dir(WideToUtf8(snap.sync_dir.wstring()).c_str());
  ui.set_dict_loading(snap.loading);

  if (snap.pending_confirm.has_value()) {
    const auto& c = *snap.pending_confirm;
    const bool is_import = (c.operation == DictionaryOperationKind::kImport);
    ui.set_dict_confirm_visible(true);
    ui.set_dict_confirm_is_import(is_import);
    const auto& t = ui.global<L10n>();
    ui.set_dict_confirm_title(is_import ? t.get_dict_confirm_import_title()
                                        : t.get_dict_confirm_restore_title());
    ui.set_dict_confirm_target(is_import ? c.dict_name.c_str() : "");
    ui.set_dict_confirm_file_path(WideToUtf8(c.file_path.wstring()).c_str());
  } else {
    ui.set_dict_confirm_visible(false);
    ui.set_dict_confirm_target("");
    ui.set_dict_confirm_file_path("");
  }

  ui.set_dict_has_result(snap.has_result);
  ui.set_dict_result_ok(snap.last_ok);
  ui.set_dict_result_message(
      snap.has_result ? LocalizedDictionaryStatusText(locale, snap).c_str()
                      : "");
  ui.set_dict_result_path(WideToUtf8(snap.last_snapshot_path.wstring()).c_str());
  ui.set_dict_reload_pending(snap.reload_pending);
  ui.set_dict_reload_failed(snap.reload_failed);
}

void ApplySchemasStateToUi(SettingsApp& ui,
                           const SchemasViewState& state,
                           SettingsLocale locale,
                           bool sync_search_input) {
  ui.set_schemas_fix_order(state.fix_schema_list_order);
  ui.set_schemas_redeploy_guard_open(state.redeploy_guard_open);
  ui.set_schemas_recovery_locked(state.recovery_locked);
  ui.set_schemas_recovery_backup_path(
      WideToUtf8(state.recovery_backup_path).c_str());
  ui.set_schemas_drift_locked(state.user_dir_drifted);
  ui.set_schemas_conflict_locked(state.conflict_locked);
  ui.set_schemas_conflict_owner(state.conflict_owner.c_str());
  ui.set_schemas_conflict_reload_required(state.conflict_reload_required);
  ui.set_schemas_reload_pending(state.reload_pending);
  ui.set_schemas_reload_failed(state.reload_failed);

  if (sync_search_input) {
    ui.set_schemas_search_query(state.schema_search_query.c_str());
  }

  const std::string q_lower = ToLowerAscii(state.schema_search_query);
  std::vector<EnabledSchemaRow> enabled_rows;
  std::vector<AvailableSchemaRow> avail_rows;
  const int total_en = static_cast<int>(state.enabled_schema_ids.size());

  std::string det_name, det_ver, det_author, det_desc;
  for (const auto& s : state.all_schemas) {
    if (s.schema_id == state.detail_schema_id) {
      det_name = s.name.empty() ? s.schema_id : s.name;
      det_ver = s.version.empty() ? "—" : s.version;
      det_author = s.author.empty() ? "—" : s.author;
      det_desc = s.description;
    }
    if (s.selected) {
      EnabledSchemaRow r;
      r.schema_id = s.schema_id.c_str();
      r.name = (s.name.empty() ? s.schema_id : s.name).c_str();
      r.order = s.configured_order + 1;
      r.can_move_up = (s.configured_order > 0);
      r.can_move_down = (s.configured_order + 1 < total_en);
      enabled_rows.push_back(std::move(r));
    }
    const std::string hay = s.name + " " + s.schema_id + " " + s.description;
    if (ContainsCaseInsensitive(hay, q_lower)) {
      AvailableSchemaRow ar;
      ar.schema_id = s.schema_id.c_str();
      ar.name = (s.name.empty() ? s.schema_id : s.name).c_str();
      ar.selected = s.selected;
      ar.version = s.version.c_str();
      ar.author = s.author.c_str();
      ar.description = s.description.c_str();
      avail_rows.push_back(std::move(ar));
    }
  }
  ui.set_schemas_enabled(
      std::make_shared<slint::VectorModel<EnabledSchemaRow>>(
          std::move(enabled_rows)));
  ui.set_schemas_enabled_count(total_en);
  ui.set_schemas_available_count(static_cast<int>(avail_rows.size()));
  ui.set_schemas_available(
      std::make_shared<slint::VectorModel<AvailableSchemaRow>>(
          std::move(avail_rows)));

  ui.set_schemas_detail_id(det_name.empty() ? ""
                                            : state.detail_schema_id.c_str());
  ui.set_schemas_detail_name(det_name.c_str());
  ui.set_schemas_detail_version(det_ver.c_str());
  ui.set_schemas_detail_author(det_author.c_str());
  ui.set_schemas_detail_desc(det_desc.c_str());

  std::vector<HotkeyChipData> hk_rows;
  hk_rows.reserve(state.hotkeys.size());
  for (const auto& hk : state.hotkeys) {
    hk_rows.push_back(HotkeyChipData{slint::SharedString(hk.c_str())});
  }
  ui.set_schemas_hotkeys(
      std::make_shared<slint::VectorModel<HotkeyChipData>>(std::move(hk_rows)));
  if (!state.hotkey_error_code.empty()) {
    std::string err = state.hotkey_error_code == "key_conflict"
                          ? LocalizedSchemasStatusText(locale, state)
                          : PickStr(locale, "快捷键无效：", "快速鍵無效：",
                                    "Invalid hotkey: ") +
                                state.hotkey_error_detail;
    if (state.hotkey_error_code == "key_conflict" &&
        !state.hotkey_error_detail.empty()) {
      err += " (" + state.hotkey_error_detail + ")";
    }
    ui.set_schemas_hotkey_error(err.c_str());
  } else {
    ui.set_schemas_hotkey_error("");
  }

  ui.set_schemas_page_size(state.page_size);
  std::vector<PageSizeOverrideRow> ov_rows;
  ov_rows.reserve(state.page_size_overrides.size());
  for (const auto& ov : state.page_size_overrides) {
    PageSizeOverrideRow r;
    r.schema_id = ov.schema_id.c_str();
    r.name = (ov.schema_name.empty() ? ov.schema_id : ov.schema_name).c_str();
    r.effective_size = ov.effective_page_size;
    r.synced = state.sync_page_size_schemas.count(ov.schema_id) > 0;
    ov_rows.push_back(std::move(r));
  }
  ui.set_schemas_page_size_overrides(
      std::make_shared<slint::VectorModel<PageSizeOverrideRow>>(
          std::move(ov_rows)));

  ui.set_schemas_hare_user_dir(WideToUtf8(state.user_dir.wstring()).c_str());
  std::vector<ExternalToolRow> tool_rows;
  tool_rows.reserve(state.tool_catalog.tools.size());
  for (const auto& t : state.tool_catalog.tools) {
    ExternalToolRow tr;
    tr.token = t.launch_token.c_str();
    tr.name = t.display_name.c_str();
    tr.exe_path = WideToUtf8(t.executable_path.wstring()).c_str();
    tr.target_dir = WideToUtf8(t.target_directory.wstring()).c_str();
    tr.relation = ToolRelationString(t.relation).c_str();
    tr.requires_confirm = t.requires_confirmation;
    tool_rows.push_back(std::move(tr));
  }
  ui.set_schemas_tools(
      std::make_shared<slint::VectorModel<ExternalToolRow>>(
          std::move(tool_rows)));

  if (state.pending_tool_launch.has_value()) {
    const auto& pt = *state.pending_tool_launch;
    ui.set_schemas_tool_confirm_visible(true);
    ui.set_schemas_tool_confirm_name(pt.display_name.c_str());
    ui.set_schemas_tool_confirm_exe(
        WideToUtf8(pt.executable_path.wstring()).c_str());
    ui.set_schemas_tool_confirm_target(
        WideToUtf8(pt.target_directory.wstring()).c_str());
  } else {
    ui.set_schemas_tool_confirm_visible(false);
    ui.set_schemas_tool_confirm_name("");
    ui.set_schemas_tool_confirm_exe("");
    ui.set_schemas_tool_confirm_target("");
  }

  ui.set_banner_visible(false);
  ui.set_footer_status(LocalizedSchemasStatusText(locale, state).c_str());
  ui.set_footer_status_level(state.status_level.c_str());
}

void ApplyPluginsStateToUi(SettingsApp& ui,
                           const PluginsViewState& state,
                           SettingsLocale locale,
                           bool sync_search_input) {
  std::vector<slint::SharedString> labels;
  int sel_idx = 0;
  for (size_t i = 0; i < state.schemas.size(); ++i) {
    const auto& s = state.schemas[i];
    std::string lbl = s.display_name.empty() ? s.schema_id : s.display_name;
    if (!s.display_name.empty() && s.display_name != s.schema_id) {
      lbl += " (" + s.schema_id + ")";
    }
    labels.emplace_back(lbl.c_str());
    if (s.schema_id == state.selected_schema_id) {
      sel_idx = static_cast<int>(i);
    }
  }
  ui.set_plugins_schema_labels(
      std::make_shared<slint::VectorModel<slint::SharedString>>(
          std::move(labels)));
  ui.set_plugins_schema_index(sel_idx);

  ui.set_plugins_switch_guard_open(!state.pending_schema_switch.empty());
  std::string pending_name = state.pending_schema_switch;
  for (const auto& s : state.schemas) {
    if (s.schema_id == state.pending_schema_switch) {
      pending_name = s.display_name.empty() ? s.schema_id : s.display_name;
      break;
    }
  }
  ui.set_plugins_pending_schema_name(pending_name.c_str());

  ui.set_plugins_recovery_locked(state.recovery_locked);
  ui.set_plugins_recovery_backup_path(
      WideToUtf8(state.recovery_backup_path).c_str());
  ui.set_plugins_conflict_reload_required(state.conflict_reload_required);
  ui.set_plugins_drift_locked(state.user_dir_drifted);
  ui.set_plugins_reload_pending(state.reload_pending);
  ui.set_plugins_reload_failed(state.reload_failed);

  ui.set_plugins_symbols_editable(state.symbols_editable);
  ui.set_plugins_symbols_conflict_locked(state.symbols_readonly_by_conflict);
  ui.set_plugins_symbols_conflict_owner(state.symbols_conflict_owner.c_str());
  ui.set_plugins_symbols_enabled(state.symbols_enabled);
  ui.set_plugins_symbols_key_index(SymbolKeyToIndex(state.symbols_expand_key));
  ui.set_plugins_symbols_key_label(state.symbols_expand_key.c_str());
  ui.set_plugins_symbols_key_conflict(
      state.symbols_key_conflict_reason.c_str());
  ui.set_plugins_symbols_ownership_badge(
      SymbolOwnershipBadge(locale, state.symbol_snapshot.ownership,
                           state.symbols_enabled)
          .c_str());
  ui.set_plugins_target_filename(state.target_filename.c_str());
  ui.set_plugins_symbols_diagnostic(
      state.symbol_snapshot.diagnostic.c_str());

  if (sync_search_input) {
    ui.set_plugins_search_query(state.search_query.c_str());
  }
  ui.set_plugins_filter_kind(static_cast<int>(state.filter_kind));
  ui.set_plugins_count_all(state.count_all);
  ui.set_plugins_count_switch(state.count_switch);
  ui.set_plugins_count_p(state.count_processor);
  ui.set_plugins_count_f(state.count_filter);
  ui.set_plugins_count_t(state.count_translator);

  ui.set_plugins_editable(state.plugins_editable);
  ui.set_plugins_conflict_locked(state.plugins_readonly_by_conflict);
  ui.set_plugins_conflict_owner(state.plugins_conflict_owner.c_str());
  ui.set_plugins_paired_warning(state.paired_warning);

  const std::string inherit_lbl =
      PickStr(locale, "继承", "繼承", "Inherit");
  std::vector<PluginSwitchRow> sw_rows;
  sw_rows.reserve(state.filtered_switches.size());
  for (const auto& sw : state.filtered_switches) {
    PluginSwitchRow r;
    r.item_id = sw.item_id.c_str();
    r.name = sw.name.c_str();
    r.state_summary = SwitchStateSummary(sw).c_str();
    if (!sw.writable) {
      r.badge_text = PickStr(locale, "只读", "唯讀", "Read-only").c_str();
    } else if (sw.has_custom_reset_override) {
      r.badge_text = PickStr(locale, "已覆盖", "已覆寫", "Overridden").c_str();
    } else {
      r.badge_text = PickStr(locale, "继承", "繼承", "Inherited").c_str();
    }
    r.writable = sw.writable;

    std::vector<slint::SharedString> opts;
    opts.emplace_back(inherit_lbl.c_str());
    if (sw.kind == SwitchKind::kBinary) {
      opts.emplace_back(
          sw.states.size() >= 1u ? sw.states[0].c_str() : "0");
      opts.emplace_back(
          sw.states.size() >= 2u ? sw.states[1].c_str() : "1");
    } else if (sw.kind == SwitchKind::kRadioOptions) {
      for (size_t i = 0; i < sw.options.size(); ++i) {
        const std::string lbl =
            (i < sw.states.size() && !sw.states[i].empty()) ? sw.states[i]
                                                            : sw.options[i];
        opts.emplace_back(lbl.c_str());
      }
    }
    int sel = 0;
    if (sw.has_custom_reset_override && sw.has_reset && sw.reset >= 0 &&
        static_cast<size_t>(sw.reset + 1) < opts.size()) {
      sel = sw.reset + 1;
    }
    r.options =
        std::make_shared<slint::VectorModel<slint::SharedString>>(
            std::move(opts));
    r.selected_index = sel;
    sw_rows.push_back(std::move(r));
  }
  ui.set_plugins_switches(
      std::make_shared<slint::VectorModel<PluginSwitchRow>>(
          std::move(sw_rows)));
  ui.set_plugins_sync_generation(ui.get_plugins_sync_generation() + 1);

  std::vector<PluginLuaRow> lua_rows;
  lua_rows.reserve(state.filtered_lua_components.size());
  for (const auto& lc : state.filtered_lua_components) {
    PluginLuaRow r;
    r.item_id = lc.item_id.c_str();
    r.kind_tag = (lc.pipeline == LuaPipelineKind::kProcessor)
                     ? "P"
                     : (lc.pipeline == LuaPipelineKind::kFilter ? "F" : "T");
    std::string mname =
        lc.module_name.empty() ? lc.prescription : lc.module_name;
    if (!lc.subcomponent.empty())
      mname += "*" + lc.subcomponent;
    r.module_name = mname.c_str();
    r.ownership_badge = LuaOwnershipBadge(locale, lc.ownership).c_str();
    r.paired = lc.has_paired_component;
    r.prescription = lc.prescription.c_str();
    r.enabled = lc.enabled;
    r.writable = lc.writable;
    r.expanded = state.expanded_lua_ids.count(lc.item_id) > 0;
    lua_rows.push_back(std::move(r));
  }
  ui.set_plugins_lua(
      std::make_shared<slint::VectorModel<PluginLuaRow>>(std::move(lua_rows)));

  ui.set_banner_visible(false);
  ui.set_footer_status(LocalizedPluginsStatusText(locale, state).c_str());
  ui.set_footer_status_level(state.status_level.c_str());
}

void ApplyAppearanceStateToUi(SettingsApp& ui,
                              const AppearanceViewState& state,
                              SettingsLocale locale,
                              bool update_shared_chrome) {
  auto layout_labels = std::make_shared<slint::VectorModel<slint::SharedString>>();
  layout_labels->push_back(PickStr(locale, "竖排 (vertical)", "直排 (vertical)", "Vertical").c_str());
  layout_labels->push_back(PickStr(locale, "横排 (horizontal)", "橫排 (horizontal)", "Horizontal").c_str());
  layout_labels->push_back(PickStr(locale, "竖文 (vertical_text)", "直文 (vertical_text)", "Vertical Text").c_str());
  layout_labels->push_back(PickStr(locale, "竖排全屏", "直排全螢幕", "Vertical Fullscreen").c_str());
  layout_labels->push_back(PickStr(locale, "横排全屏", "橫排全螢幕", "Horizontal Fullscreen").c_str());
  layout_labels->push_back(PickStr(locale, "竖文全屏", "直文全螢幕", "Vertical Text Fullscreen").c_str());
  ui.set_ap_layout_type_labels(layout_labels);

  auto align_labels = std::make_shared<slint::VectorModel<slint::SharedString>>();
  align_labels->push_back(PickStr(locale, "顶部对齐", "頂部對齊", "Top").c_str());
  align_labels->push_back(PickStr(locale, "居中对齐", "置中對齊", "Center").c_str());
  align_labels->push_back(PickStr(locale, "底部对齐", "底部對齊", "Bottom").c_str());
  ui.set_ap_align_type_labels(align_labels);

  auto preedit_labels = std::make_shared<slint::VectorModel<slint::SharedString>>();
  preedit_labels->push_back(PickStr(locale, "原始编码", "原始編碼", "Composition").c_str());
  preedit_labels->push_back(PickStr(locale, "预览首选", "預覽首選", "Preview").c_str());
  preedit_labels->push_back(PickStr(locale, "全部预览", "全部預覽", "Preview All").c_str());
  ui.set_ap_preedit_type_labels(preedit_labels);

  ui.set_ap_recovery_locked(state.recovery_locked);
  ui.set_ap_recovery_backup_path(WideToUtf8(state.recovery_backup_path).c_str());
  ui.set_ap_drift_locked(state.drift_locked);
  ui.set_ap_conflict_locked(state.conflict_locked);
  ui.set_ap_conflict_owner(state.conflict_owner.c_str());
  ui.set_ap_conflict_reload_required(state.conflict_reload_required);
  ui.set_ap_reload_pending(state.reload_pending);
  ui.set_ap_reload_failed(state.reload_failed);
  ui.set_ap_scheme_count(static_cast<int>(state.filtered_schemes.size()));

  std::vector<slint::SharedString> light_labels;
  std::vector<slint::SharedString> dark_labels;
  dark_labels.push_back(PickStr(locale, "跟随亮色方案", "跟隨亮色方案", "Follow light scheme").c_str());
  int light_idx = 0;
  int dark_idx = 0;
  for (size_t i = 0; i < state.filtered_schemes.size(); ++i) {
    const auto& s = state.filtered_schemes[i];
    const std::string lbl = s.name.empty() ? s.id : (s.name + " (" + s.id + ")");
    light_labels.emplace_back(lbl.c_str());
    dark_labels.emplace_back(lbl.c_str());
    if (s.id == state.effective_values.color_scheme) {
      light_idx = static_cast<int>(i);
    }
    if (s.id == state.effective_values.color_scheme_dark) {
      dark_idx = static_cast<int>(i + 1u);
    }
  }
  ui.set_ap_light_scheme_labels(
      std::make_shared<slint::VectorModel<slint::SharedString>>(std::move(light_labels)));
  ui.set_ap_dark_scheme_labels(
      std::make_shared<slint::VectorModel<slint::SharedString>>(std::move(dark_labels)));
  ui.set_ap_light_scheme_index(light_idx);
  ui.set_ap_dark_scheme_index(dark_idx);
  ui.set_ap_light_scheme_missing(state.light_scheme_missing);
  ui.set_ap_dark_scheme_missing(state.dark_scheme_missing);

  const auto& v = state.effective_values;
  ui.set_ap_primary_font_label(ExtractPrimaryFontFamily(v.font_face).c_str());
  ui.set_ap_primary_font_point(std::to_string(v.font_point).c_str());
  ui.set_ap_label_font_label(ExtractPrimaryFontFamily(v.label_font_face).c_str());
  ui.set_ap_label_font_point(
      v.label_font_point.has_value() ? std::to_string(*v.label_font_point).c_str() : "");
  ui.set_ap_comment_font_label(ExtractPrimaryFontFamily(v.comment_font_face).c_str());
  ui.set_ap_comment_font_point(
      v.comment_font_point.has_value() ? std::to_string(*v.comment_font_point).c_str() : "");
  ui.set_ap_raw_font_face(v.font_face.c_str());
  ui.set_ap_raw_label_font_face(v.label_font_face.c_str());
  ui.set_ap_raw_comment_font_face(v.comment_font_face.c_str());

  ui.set_ap_font_picker_target(static_cast<int>(state.font_picker_target));
  ui.set_ap_font_loading(state.font_loading);
  std::vector<AppearanceFontItem> font_items;
  font_items.reserve(state.fonts.size());
  for (const auto& f : state.fonts) {
    AppearanceFontItem fi;
    fi.token = f.token.c_str();
    fi.display_name = WideToUtf8(f.localized_name).c_str();
    fi.english_name = WideToUtf8(f.english_name).c_str();
    font_items.push_back(std::move(fi));
  }
  ui.set_ap_fonts(
      std::make_shared<slint::VectorModel<AppearanceFontItem>>(std::move(font_items)));

  int lidx = 0;
  if (v.layout_type == "horizontal") lidx = 1;
  else if (v.layout_type == "vertical_text") lidx = 2;
  else if (v.layout_type == "vertical+fullscreen") lidx = 3;
  else if (v.layout_type == "horizontal+fullscreen") lidx = 4;
  else if (v.layout_type == "vertical_text+fullscreen") lidx = 5;
  ui.set_ap_layout_type_index(lidx);

  int aidx = 1;
  if (v.align_type == "top") aidx = 0;
  else if (v.align_type == "bottom") aidx = 2;
  ui.set_ap_align_type_index(aidx);

  int pidx = 0;
  if (v.preedit_type == "preview") pidx = 1;
  else if (v.preedit_type == "preview_all") pidx = 2;
  ui.set_ap_preedit_type_index(pidx);

  ui.set_ap_inline_preedit(v.inline_preedit);
  ui.set_ap_vertical_auto_reverse(v.vertical_auto_reverse);
  ui.set_ap_corner_radius(std::to_string(v.corner_radius).c_str());
  ui.set_ap_hilited_corner_radius(std::to_string(v.hilited_corner_radius).c_str());
  ui.set_ap_border_width(std::to_string(v.border).c_str());
  ui.set_ap_margin_x(std::to_string(v.margin_x).c_str());
  ui.set_ap_margin_y(std::to_string(v.margin_y).c_str());
  ui.set_ap_candidate_spacing(std::to_string(v.candidate_spacing).c_str());
  ui.set_ap_spacing(std::to_string(v.spacing).c_str());
  ui.set_ap_hilite_spacing(std::to_string(v.hilite_spacing).c_str());
  ui.set_ap_shadow_radius(std::to_string(v.shadow_radius).c_str());
  ui.set_ap_hilite_padding_x(std::to_string(v.hilite_padding_x).c_str());
  ui.set_ap_hilite_padding_y(std::to_string(v.hilite_padding_y).c_str());
  ui.set_ap_shadow_offset_x(std::to_string(v.shadow_offset_x).c_str());
  ui.set_ap_shadow_offset_y(std::to_string(v.shadow_offset_y).c_str());
  ui.set_ap_min_width(std::to_string(v.min_width).c_str());
  ui.set_ap_min_height(std::to_string(v.min_height).c_str());
  ui.set_ap_max_width(std::to_string(v.max_width).c_str());
  ui.set_ap_max_height(std::to_string(v.max_height).c_str());
  ui.set_ap_label_format(v.label_format.c_str());
  ui.set_ap_mark_text(v.mark_text.c_str());

  auto err_of = [&](const char* k) -> const char* {
    auto it = state.field_errors.find(k);
    return (it == state.field_errors.end()) ? "" : it->second.c_str();
  };
  ui.set_ap_err_font_point(err_of("font_point"));
  ui.set_ap_err_corner_radius(err_of("corner_radius"));
  ui.set_ap_err_border_width(err_of("border"));

  ui.set_ap_preview_theme_index(
      state.preview_theme == AppearancePreviewTheme::kDark ? 1 : 0);
  ui.set_ap_preview_mode_index(
      state.preview_mode == AppearancePreviewMode::kPlain ? 1 : 0);
  ui.set_ap_preview_scope_index(
      state.preview_scope == AppearancePreviewScope::kEffectiveSchema ? 1 : 0);
  ui.set_ap_preview_dpi(static_cast<int>(state.preview_dpi));
  ui.set_ap_resolved_scheme_id(state.resolved_scheme_id.c_str());
  ui.set_ap_dark_fallback_to_light(state.dark_fallback_to_light);
  ui.set_ap_skin_fallback_warning(state.skin_fallback_warning);
  ui.set_ap_preview_loading(state.preview_loading);
  ui.set_ap_has_active_skin(state.has_active_skin);
  ui.set_ap_active_skin_id(state.active_skin_id.c_str());
  ui.set_ap_schema_override_applied(state.schema_override_applied);
  ui.set_ap_schema_override_name(state.schema_override_schema_name.c_str());
  ui.set_ap_sync_generation(ui.get_ap_sync_generation() + 1);

  std::string msg;
  if (state.status_code == "loaded" || state.status_code == "reloaded")
    msg = PickStr(locale, "外观设置已加载。", "外觀設定已載入。", "Appearance loaded.");
  else if (state.status_code == "ok")
    msg = PickStr(locale, "外观已保存并部署。", "外觀已儲存並部署。", "Appearance saved & deployed.");
  else if (state.status_code == "saved_pending_reload")
    msg = PickStr(locale, "已保存（服务离线，下次启动生效）。", "已儲存（服務離線，下次啟動生效）。", "Saved (offline; applies on next start).");
  else if (state.status_code == "reload_failed")
    msg = PickStr(locale, "已写入但通知服务重载失败。", "已寫入但通知服務重載失敗。", "Saved, but server reload failed.");
  else if (state.status_code == "conflict" || state.status_code == "post_publish_conflict")
    msg = PickStr(locale, "配置已在外部变化，请重新载入磁盘状态。", "設定已在外部變更，請重新載入磁碟狀態。", "File changed externally; reload from disk.");
  else if (state.status_code == "discarded")
    msg = PickStr(locale, "已还原未保存的外观更改。", "已還原未儲存的外觀變更。", "Reverted unsaved appearance changes.");
  else if (state.status_code == "validation_failed")
    msg = state.diagnostic.empty()
              ? PickStr(locale, "部分数值超出范围。", "部分數值超出範圍。", "Some values are out of range.")
              : state.diagnostic;
  else if (state.status_code == "applying")
    msg = PickStr(locale, "正在保存并部署外观…", "正在儲存並部署外觀…", "Saving & deploying appearance…");
  else if (state.status_code == "loading")
    msg = PickStr(locale, "正在读取外观设置…", "正在讀取外觀設定…", "Loading appearance…");
  else if (!state.status_code.empty())
    msg = state.status_code;
  if (update_shared_chrome) {
    ui.set_banner_visible(false);
    ui.set_footer_status(msg.c_str());
    ui.set_footer_status_level(state.status_level.c_str());
  }
}

namespace {

void ProjectSkinPreviewImageToUi(SettingsApp& ui,
                                 const SkinsViewState& state,
                                 uint64_t* last_gen) {
  if (state.preview_has_image && state.preview_generation != *last_gen &&
      state.latest_preview_result.ok) {
    slint::Image img;
    if (PresentPreviewImage(state.latest_preview_result, &img, nullptr)) {
      const auto& pr = state.latest_preview_result;
      ui.set_skin_ed_preview_image(img);
      ui.set_skin_ed_preview_px_width(static_cast<int>(pr.width));
      ui.set_skin_ed_preview_px_height(static_cast<int>(pr.height));
      ui.set_skin_ed_preview_has_image(true);
      *last_gen = state.preview_generation;
      if (pr.width > 0 && pr.height > 0) {
        const float fw = static_cast<float>(pr.width);
        const float fh = static_cast<float>(pr.height);
        const auto& br = pr.padded_body_rect;
        const bool has_body = (br.right > br.left && br.bottom > br.top);
        ui.set_skin_ed_has_body_guide(has_body);
        if (has_body) {
          ui.set_skin_ed_body_gx(static_cast<float>(br.left) / fw);
          ui.set_skin_ed_body_gy(static_cast<float>(br.top) / fh);
          ui.set_skin_ed_body_gw(static_cast<float>(br.right - br.left) / fw);
          ui.set_skin_ed_body_gh(static_cast<float>(br.bottom - br.top) / fh);
        }
        RECT sr = {};
        bool has_sr = false;
        const size_t sidx =
            static_cast<size_t>(std::max(0, state.selected_sprite_index));
        if (sidx < pr.sprite_rects.size()) {
          sr = pr.sprite_rects[sidx];
          has_sr = (sr.right > sr.left && sr.bottom > sr.top);
        } else if (pr.sprite_rect.right > pr.sprite_rect.left &&
                   pr.sprite_rect.bottom > pr.sprite_rect.top) {
          sr = pr.sprite_rect;
          has_sr = true;
        }
        ui.set_skin_ed_has_sprite_guide(has_sr);
        if (has_sr) {
          ui.set_skin_ed_sprite_gx(static_cast<float>(sr.left) / fw);
          ui.set_skin_ed_sprite_gy(static_cast<float>(sr.top) / fh);
          ui.set_skin_ed_sprite_gw(static_cast<float>(sr.right - sr.left) / fw);
          ui.set_skin_ed_sprite_gh(static_cast<float>(sr.bottom - sr.top) / fh);
        }
      }
    }
  } else if (!state.preview_has_image) {
    ui.set_skin_ed_preview_has_image(false);
    ui.set_skin_ed_has_body_guide(false);
    ui.set_skin_ed_has_sprite_guide(false);
  }
}

}  // namespace

void ApplySkinsStateToUi(SettingsApp& ui,
                         const SkinsViewState& state,
                         SettingsLocale locale,
                         bool update_shared_chrome,
                         SkinThumbnailCache* thumb_cache) {
  ui.set_skins_recovery_locked(state.recovery_locked);
  ui.set_skins_recovery_backup_path(WideToUtf8(state.recovery_backup_path).c_str());
  ui.set_skins_drift_locked(state.drift_locked);
  ui.set_skins_conflict_locked(state.conflict_locked);
  ui.set_skins_conflict_reload_required(state.conflict_reload_required);
  ui.set_skins_drop_active(state.drop_active);
  ui.set_skins_drop_preview_name(WideToUtf8(state.drop_preview_filename).c_str());
  ui.set_skins_clear_confirm_open(state.clear_confirm_open);
  ui.set_skins_delete_confirm_id(state.pending_delete_skin_id.c_str());
  ui.set_skins_delete_confirm_name(WideToUtf8(state.pending_delete_skin_name).c_str());
  ui.set_skins_delete_confirm_active(state.pending_delete_is_active);
  ui.set_skin_ed_dirty(state.dirty);
  ui.set_skins_has_unsaved_draft(state.dirty && state.draft.has_value());
  ui.set_skins_unsaved_draft_name(
      state.draft.has_value()
          ? WideToUtf8(state.draft->name.empty()
                           ? std::wstring(state.draft->skin_id.begin(),
                                          state.draft->skin_id.end())
                           : state.draft->name)
                .c_str()
          : "");
  ui.set_skins_draft_guard_open(
      state.pending_draft_action.kind != SkinPendingDraftActionKind::kNone &&
      state.pending_draft_action.kind !=
          SkinPendingDraftActionKind::kBackToCatalog);
  ui.set_skin_ed_leave_guard_open(
      state.pending_draft_action.kind ==
      SkinPendingDraftActionKind::kBackToCatalog);
  ui.set_skin_ed_can_save_leave(
      state.draft.has_value() && !state.shared_readonly &&
      !state.slice_invalid && !state.recovery_locked && !state.drift_locked &&
      !state.busy);

  std::vector<SkinCatalogCardData> cards;
  cards.reserve(state.catalog.size());
  std::set<SkinThumbnailCache::CatalogKey> live_catalog_keys;
  for (const auto& item : state.catalog) {
    SkinCatalogCardData c;
    c.skin_id = item.entry.skin_id.c_str();
    c.display_name = WideToUtf8(item.entry.display_name).c_str();
    c.author = WideToUtf8(item.entry.author).c_str();
    c.shared = item.entry.shared;
    c.active = item.entry.active;
    c.valid = item.entry.valid;
    c.has_apng = item.has_apng;
    c.diagnostic = item.entry.diagnostic_detail.c_str();
    if (item.has_thumb && item.thumb_result.ok) {
      if (thumb_cache) {
        const SkinThumbnailCache::CatalogKey key{item.entry.skin_id,
                                                 state.catalog_generation,
                                                 item.entry.saved_revision};
        live_catalog_keys.insert(key);
        auto it = thumb_cache->catalog.find(key);
        if (it != thumb_cache->catalog.end()) {
          c.has_thumb = true;
          c.thumb_image = it->second;
        } else {
          slint::Image img;
          if (PresentPreviewImage(item.thumb_result, &img, nullptr)) {
            thumb_cache->catalog.emplace(key, img);
            c.has_thumb = true;
            c.thumb_image = img;
          }
        }
      } else {
        slint::Image img;
        if (PresentPreviewImage(item.thumb_result, &img, nullptr)) {
          c.has_thumb = true;
          c.thumb_image = img;
        }
      }
    }
    cards.push_back(std::move(c));
  }
  if (thumb_cache) {
    for (auto it = thumb_cache->catalog.begin();
         it != thumb_cache->catalog.end();) {
      if (it->first.catalog_generation != state.catalog_generation ||
          live_catalog_keys.count(it->first) == 0u) {
        it = thumb_cache->catalog.erase(it);
      } else {
        ++it;
      }
    }
  }
  ui.set_skins_cards(
      std::make_shared<slint::VectorModel<SkinCatalogCardData>>(std::move(cards)));

  ui.set_skin_ed_shared_readonly(state.shared_readonly);
  ui.set_skin_ed_editing_dark(state.editing_dark);
  std::string warn_join;
  for (size_t i = 0; i < state.import_warnings.size(); ++i) {
    if (i > 0) warn_join += " | ";
    warn_join += state.import_warnings[i];
  }
  ui.set_skin_ed_import_warnings(warn_join.c_str());

  if (state.draft.has_value()) {
    const auto& d = *state.draft;
    const weasel::SkinVariantSpec& spec = state.editing_dark ? d.dark : d.light;
    ui.set_skin_ed_id(d.skin_id.c_str());
    ui.set_skin_ed_name(WideToUtf8(d.name).c_str());
    ui.set_skin_ed_author(WideToUtf8(d.author).c_str());

    std::vector<SkinAssetItem> assets;
    assets.reserve(d.assets.size());
    std::set<SkinThumbnailCache::AssetKey> live_asset_keys;
    slint::Image bg_thumb;
    bool bg_has_thumb = false;
    int bg_w = 0;
    int bg_h = 0;
    std::string bg_label;
    for (const auto& a : d.assets) {
      SkinAssetItem ai;
      ai.asset_id = a.asset_id.c_str();
      ai.label = WideToUtf8(a.source_label.empty() ? a.filename : a.source_label).c_str();
      ai.dims = (std::to_string(a.width) + "×" + std::to_string(a.height)).c_str();
      ai.is_animated = a.is_animated && a.frame_count > 1u;
      if (!a.png_bytes.empty()) {
        bool have_ti = false;
        slint::Image ti;
        if (thumb_cache) {
          const SkinThumbnailCache::AssetKey akey{a.asset_id,
                                                  a.content_revision};
          live_asset_keys.insert(akey);
          auto ait = thumb_cache->assets.find(akey);
          if (ait != thumb_cache->assets.end()) {
            ti = ait->second;
            have_ti = true;
          } else if (DecodePngBytesToSlintImage(a.png_bytes, 160, 120, &ti,
                                                nullptr)) {
            thumb_cache->assets.emplace(akey, ti);
            have_ti = true;
          }
        } else {
          have_ti = DecodePngBytesToSlintImage(a.png_bytes, 160, 120, &ti,
                                               nullptr);
        }
        if (have_ti) {
          ai.has_thumb = true;
          ai.thumb_image = ti;
          if (!spec.background_image.empty() &&
              a.filename == spec.background_image) {
            bg_thumb = ti;
            bg_has_thumb = true;
          }
        }
      }
      if (!spec.background_image.empty() && a.filename == spec.background_image) {
        bg_w = static_cast<int>(a.width);
        bg_h = static_cast<int>(a.height);
        bg_label = std::string(ai.label);
      }
      assets.push_back(std::move(ai));
    }
    if (thumb_cache) {
      for (auto it = thumb_cache->assets.begin();
           it != thumb_cache->assets.end();) {
        if (live_asset_keys.count(it->first) == 0u) {
          it = thumb_cache->assets.erase(it);
        } else {
          ++it;
        }
      }
    }
    ui.set_skin_ed_assets(
        std::make_shared<slint::VectorModel<SkinAssetItem>>(std::move(assets)));

    ui.set_skin_ed_bg_dark_overridden(
        state.dark_overrides.bg_asset || state.dark_overrides.bg_mode ||
        state.dark_overrides.bg_repeat || state.dark_overrides.bg_slice ||
        state.dark_overrides.bg_pad);
    ui.set_skin_ed_bg_asset_label(bg_label.c_str());
    ui.set_skin_ed_bg_asset_width(bg_w);
    ui.set_skin_ed_bg_asset_height(bg_h);
    ui.set_skin_ed_bg_has_thumb(bg_has_thumb);
    if (bg_has_thumb)
      ui.set_skin_ed_bg_thumb_image(bg_thumb);
    ui.set_skin_ed_bg_mode(spec.background_mode == weasel::SkinBgMode::NineSlice ? 1 : 0);
    ui.set_skin_ed_bg_repeat_x(spec.background_repeat_x == weasel::SkinBgRepeat::Tile ? 1 : 0);
    ui.set_skin_ed_bg_repeat_y(spec.background_repeat_y == weasel::SkinBgRepeat::Tile ? 1 : 0);
    ui.set_skin_ed_bg_slice_l(std::to_string(spec.background_slice.left).c_str());
    ui.set_skin_ed_bg_slice_t(std::to_string(spec.background_slice.top).c_str());
    ui.set_skin_ed_bg_slice_r(std::to_string(spec.background_slice.right).c_str());
    ui.set_skin_ed_bg_slice_b(std::to_string(spec.background_slice.bottom).c_str());
    ui.set_skin_ed_slice_invalid(state.slice_invalid);
    if (state.slice_error_code == "slice_horizontal_overflow") {
      ui.set_skin_ed_slice_error(
          PickStr(locale, "左 + 右 必须小于原图宽度。", "左 + 右 必須小於原圖寬度。",
                  "Left + Right must be less than image width.").c_str());
    } else if (state.slice_error_code == "slice_vertical_overflow") {
      ui.set_skin_ed_slice_error(
          PickStr(locale, "上 + 下 必须小于原图高度。", "上 + 下 必須小於原圖高度。",
                  "Top + Bottom must be less than image height.").c_str());
    } else {
      ui.set_skin_ed_slice_error(state.editor_error_detail.c_str());
    }
    ui.set_skin_ed_bg_pad_l(std::to_string(spec.background_padding.left).c_str());
    ui.set_skin_ed_bg_pad_t(std::to_string(spec.background_padding.top).c_str());
    ui.set_skin_ed_bg_pad_r(std::to_string(spec.background_padding.right).c_str());
    ui.set_skin_ed_bg_pad_b(std::to_string(spec.background_padding.bottom).c_str());

    ui.set_skin_ed_sp_dark_overridden(
        state.dark_overrides.sprites || state.dark_overrides.sp_asset ||
        state.dark_overrides.sp_anchor || state.dark_overrides.sp_pivot ||
        state.dark_overrides.sp_offset || state.dark_overrides.sp_scale ||
        state.dark_overrides.sp_z);
    std::vector<SkinSpriteSlotItem> slots;
    for (size_t i = 0; i < spec.sprites.size(); ++i) {
      SkinSpriteSlotItem si;
      si.index = static_cast<int>(i);
      si.label = (PickStr(locale, "槽位 ", "槽位 ", "Slot ") + std::to_string(i + 1)).c_str();
      slots.push_back(std::move(si));
    }
    ui.set_skin_ed_sprite_slots(
        std::make_shared<slint::VectorModel<SkinSpriteSlotItem>>(std::move(slots)));
    ui.set_skin_ed_selected_sprite(state.selected_sprite_index);
    if (!spec.sprites.empty()) {
      const size_t idx = static_cast<size_t>(
          std::clamp(state.selected_sprite_index, 0, static_cast<int>(spec.sprites.size() - 1)));
      const auto& sp = spec.sprites[idx];
      ui.set_skin_ed_sp_asset_label(WideToUtf8(sp.image).c_str());
      ui.set_skin_ed_sp_anchor(static_cast<int>(sp.anchor));
      ui.set_skin_ed_sp_pivot(static_cast<int>(sp.pivot));
      ui.set_skin_ed_sp_offset_x(std::to_string(sp.offset_x).c_str());
      ui.set_skin_ed_sp_offset_y(std::to_string(sp.offset_y).c_str());
      ui.set_skin_ed_sp_scale(sp.scale_thousandths);
      ui.set_skin_ed_sp_z(sp.z_order == weasel::SkinSpriteZOrder::Foreground ? 1 : 0);
    } else {
      ui.set_skin_ed_sp_asset_label("");
    }

    ui.set_skin_ed_layout_dark_overridden(state.dark_overrides.layout);
    const auto& lo = spec.layout;
    ui.set_skin_ed_layout_inline_preedit(lo.has(weasel::kSkinLayoutInlinePreedit) && lo.inline_preedit);
    ui.set_skin_ed_layout_horizontal(lo.has(weasel::kSkinLayoutHorizontal) && lo.horizontal);
    ui.set_skin_ed_layout_font_face(lo.has(weasel::kSkinLayoutFontFace) ? WideToUtf8(lo.font_face).c_str() : "");
    ui.set_skin_ed_layout_font_point(lo.has(weasel::kSkinLayoutFontPoint) ? std::to_string(lo.font_point).c_str() : "");
    ui.set_skin_ed_layout_spacing(lo.has(weasel::kSkinLayoutSpacing) ? std::to_string(lo.spacing).c_str() : "");
    ui.set_skin_ed_layout_cand_spacing(lo.has(weasel::kSkinLayoutCandidateSpacing) ? std::to_string(lo.candidate_spacing).c_str() : "");
    ui.set_skin_ed_layout_label_format(lo.has(weasel::kSkinLayoutLabelFormat) ? WideToUtf8(lo.label_format).c_str() : "");
    ui.set_skin_ed_layout_min_width(lo.has(weasel::kSkinLayoutMinWidth) ? std::to_string(lo.min_width).c_str() : "");
    ui.set_skin_ed_layout_min_height(lo.has(weasel::kSkinLayoutMinHeight) ? std::to_string(lo.min_height).c_str() : "");
    ui.set_skin_ed_layout_border(lo.has(weasel::kSkinLayoutBorder) ? std::to_string(lo.border).c_str() : "");
    ui.set_skin_ed_layout_round_corner(lo.has(weasel::kSkinLayoutRoundCorner) ? std::to_string(lo.round_corner).c_str() : "");
    ui.set_skin_ed_layout_shadow(lo.has(weasel::kSkinLayoutShadowRadius) ? std::to_string(lo.shadow_radius).c_str() : "");
  } else if (thumb_cache) {
    thumb_cache->assets.clear();
  }

  ui.set_skin_ed_preview_dark(state.preview_dark);
  ui.set_skin_ed_zoom_mode(state.preview_zoom_mode);
  ui.set_skin_ed_show_guides(state.show_guides);
  ui.set_skin_ed_preview_dpi(static_cast<int>(state.preview_dpi));
  ui.set_skin_ed_apng_animated(state.apng_animated);
  ui.set_skin_ed_apng_playing(state.apng_playing);
  ui.set_skin_ed_apng_frame_index(static_cast<int>(state.apng_frame_index));
  ui.set_skin_ed_apng_frame_count(static_cast<int>(state.apng_frame_count));
  ui.set_skin_ed_apng_frame_delay_ms(static_cast<int>(state.apng_frame_delay_ms));
  ui.set_skins_sync_generation(ui.get_skins_sync_generation() + 1);

  std::string msg;
  if (state.status_code == "skin_saved")
    msg = PickStr(locale, "皮肤文件已保存（尚未应用）。", "皮膚檔案已儲存（尚未套用）。", "Skin saved (not yet applied).");
  else if (state.status_code == "skin_recycled")
    msg = PickStr(locale, "皮肤目录已移至回收站。", "皮膚目錄已移至資源回收筒。", "Skin moved to Recycle Bin.");
  else if (state.status_code == "skin_applied")
    msg = PickStr(locale, "皮肤已应用并部署。", "皮膚已套用並部署。", "Skin applied & deployed.");
  else if (state.status_code == "skin_cleared")
    msg = PickStr(locale, "已恢复纯色样式。", "已恢復純色樣式。", "Restored plain color style.");
  else if (state.status_code == "skin_saved_deploy_failed" || state.status_code == "skin_saved_deploy_conflict")
    msg = PickStr(locale, "皮肤文件已保存，但应用至 weasel.custom.yaml 失败。", "皮膚檔案已儲存，但套用至 weasel.custom.yaml 失敗。", "Skin files saved, but applying to weasel.custom.yaml failed.");
  else if (state.status_code == "skin_imported" || state.status_code == "asset_imported")
    msg = PickStr(locale, "素材已导入。", "素材已匯入。", "Asset imported.");
  else if (state.status_code == "skin_copied")
    msg = PickStr(locale, "已复制为可编辑用户皮肤。", "已複製為可編輯使用者皮膚。", "Copied as editable user skin.");
  else if (state.status_code == "skin_delete_state_changed")
    msg = PickStr(locale, "皮肤使用状态已变化，已取消删除，请刷新后重试。", "皮膚使用狀態已變更，已取消刪除，請重新整理後重試。", "Skin active state changed; delete cancelled. Please review and try again.");
  else if (state.status_code == "skin_import_discarded")
    msg = PickStr(locale, "当前编辑草稿已切换，异步导入的素材已丢弃。", "目前編輯草稿已切換，非同步匯入的素材已捨棄。", "Draft changed while importing; imported asset was discarded.");
  else if (state.status_code == "recycle_bin_unavailable")
    msg = PickStr(locale, "回收站不可用，未执行删除以防永久丢失。", "資源回收筒無法使用，未執行刪除以防永久遺失。", "Recycle Bin is unavailable; deletion refused to prevent permanent loss.");
  else if (state.status_code == "recycle_aborted")
    msg = PickStr(locale, "移至回收站操作被中止，皮肤文件保留。", "移至資源回收筒作業已中止，皮膚檔案保留。", "Move to Recycle Bin was aborted; skin files were kept.");
  else if (state.status_code == "recycle_not_confirmed")
    msg = PickStr(locale, "无法确认已进入回收站，已中止删除。", "無法確認已進入資源回收筒，已中止刪除。", "Could not confirm Recycle Bin entry; deletion aborted.");
  else if (state.status_code == "unsafe_reparse_point")
    msg = PickStr(locale, "检测到不安全的符号链接或联接点，已拒绝删除。", "偵測到不安全的符號連結或聯接點，已拒絕刪除。", "Unsafe reparse point detected; deletion refused.");
  else if (state.status_code == "user_dir_changed")
    msg = PickStr(locale, "检测到用户目录已切换，已阻止本次写入，请重新打开设置。", "偵測到使用者目錄已切換，已阻止本次寫入，請重新開啟設定。", "User directory changed; write blocked. Please reopen settings.");
  else if (!state.status_code.empty())
    msg = state.status_code;
  if (update_shared_chrome) {
    ui.set_banner_visible(false);
    ui.set_footer_status(msg.c_str());
    ui.set_footer_status_level(state.status_level.c_str());
  }
}

namespace {

std::string FormatBytesCompact(uint64_t bytes) {
  char buf[64] = {};
  if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
    std::snprintf(buf, sizeof(buf), "%.2f GB",
                  static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
  } else if (bytes >= 1024ULL * 1024ULL) {
    std::snprintf(buf, sizeof(buf), "%.1f MB",
                  static_cast<double>(bytes) / (1024.0 * 1024.0));
  } else if (bytes >= 1024ULL) {
    std::snprintf(buf, sizeof(buf), "%.1f KB",
                  static_cast<double>(bytes) / 1024.0);
  } else {
    std::snprintf(buf, sizeof(buf), "%llu B",
                  static_cast<unsigned long long>(bytes));
  }
  return std::string(buf);
}

std::string BuildLineNumberGutter(size_t line_count) {
  const size_t n = (std::max<size_t>)(1u, line_count);
  std::string out;
  out.reserve(n * 4u);
  for (size_t i = 1; i <= n; ++i) {
    if (i > 1)
      out.push_back('\n');
    out += std::to_string(i);
  }
  return out;
}

int ComputeUtf8ByteOffset(const std::string& text,
                          size_t line_1based,
                          size_t col_1based) {
  if (line_1based <= 1 && col_1based <= 1)
    return 0;
  size_t line = 1;
  size_t pos = 0;
  while (pos < text.size() && line < line_1based) {
    if (text[pos] == '\r') {
      ++pos;
      if (pos < text.size() && text[pos] == '\n')
        ++pos;
      ++line;
    } else if (text[pos] == '\n') {
      ++pos;
      ++line;
    } else {
      ++pos;
    }
  }
  size_t col = 1;
  while (pos < text.size() && col < col_1based && text[pos] != '\r' &&
         text[pos] != '\n') {
    ++pos;
    ++col;
  }
  return static_cast<int>(pos);
}

std::string LocalizedImportCategoryLabel(SettingsLocale loc,
                                         ImportCategory cat) {
  switch (cat) {
    case ImportCategory::kConfig:
      return PickStr(loc, "配置文件 YAML", "設定檔 YAML", "Config YAML");
    case ImportCategory::kDicts:
      return PickStr(loc, "词库文件", "詞庫檔案", "Dictionaries");
    case ImportCategory::kOpenCC:
      return PickStr(loc, "OpenCC 滤镜", "OpenCC 濾鏡", "OpenCC");
    case ImportCategory::kSkins:
      return PickStr(loc, "图片皮肤", "圖片皮膚", "Skins");
    case ImportCategory::kSnapshots:
      return PickStr(loc, "词典快照", "詞典快照", "Dict Snapshots");
    case ImportCategory::kLua:
      return PickStr(loc, "Lua 脚本", "Lua 指令碼", "Lua Scripts");
    case ImportCategory::kGram:
      return PickStr(loc, "语言模型", "語言模型", "Language Model");
  }
  return "Config";
}

std::string LocalizedImportDetailAction(SettingsLocale loc,
                                        const std::string& action,
                                        std::string* out_tone) {
  if (action == "add") {
    if (out_tone) *out_tone = "ok";
    return PickStr(loc, "新增", "新增", "Add");
  }
  if (action == "replace") {
    if (out_tone) *out_tone = "warn";
    return PickStr(loc, "覆盖备份", "覆寫備份", "Replace");
  }
  if (action == "merge") {
    if (out_tone) *out_tone = "accent";
    return PickStr(loc, "增量合并", "增量合併", "Merge");
  }
  if (action == "identical_skip") {
    if (out_tone) *out_tone = "neutral";
    return PickStr(loc, "相同跳过", "相同略過", "Identical");
  }
  if (action == "keep_skip") {
    if (out_tone) *out_tone = "neutral";
    return PickStr(loc, "保留跳过", "保留略過", "Keep");
  }
  if (action == "missing_dep") {
    if (out_tone) *out_tone = "warn";
    return PickStr(loc, "缺依赖", "缺相依", "Missing dep");
  }
  if (action == "invalid") {
    if (out_tone) *out_tone = "error";
    return PickStr(loc, "无效", "無效", "Invalid");
  }
  if (out_tone) *out_tone = "neutral";
  return PickStr(loc, "已排除", "已排除", "Excluded");
}

std::string LocalizedImportPhaseLabel(SettingsLocale loc,
                                      const std::string& phase) {
  if (phase == "scanning")
    return PickStr(loc, "正在扫描源目录…", "正在掃描來源目錄…",
                   "Scanning source folder…");
  if (phase == "staging")
    return PickStr(loc, "正在暂存并校验文件…", "正在暫存並驗證檔案…",
                   "Staging and verifying files…");
  if (phase == "backup")
    return PickStr(loc, "正在备份现有文件…", "正在備份現有檔案…",
                   "Backing up existing files…");
  if (phase == "publishing")
    return PickStr(loc, "正在发布新文件…", "正在發佈新檔案…",
                   "Publishing imported files…");
  if (phase == "deployment" || phase == "deploying")
    return PickStr(loc, "正在重新部署配置…", "正在重新部署設定…",
                   "Deploying configuration…");
  if (phase == "dictionaries" || phase == "restoring_dicts")
    return PickStr(loc, "正在合并用户词典快照…", "正在合併使用者詞典快照…",
                   "Merging dictionary snapshots…");
  if (phase == "reloading")
    return PickStr(loc, "正在通知紫毫服务重载…", "正在通知紫毫服務重載…",
                   "Reloading HareServer…");
  return PickStr(loc, "正在处理…", "正在處理…", "Working…");
}

std::string FormatAdvancedErrorSummary(SettingsLocale loc,
                                       size_t line,
                                       size_t column,
                                       const std::string& diag) {
  if (line == 0)
    return diag;
  const size_t col = (std::max<size_t>)(1u, column);
  if (loc == SettingsLocale::kZhCn) {
    return "第 " + std::to_string(line) + " 行第 " + std::to_string(col) +
           " 列：" + diag;
  }
  if (loc == SettingsLocale::kZhTw) {
    return "第 " + std::to_string(line) + " 行第 " + std::to_string(col) +
           " 欄：" + diag;
  }
  return "Line " + std::to_string(line) + ", Col " + std::to_string(col) +
         ": " + diag;
}

void LocalizeDescriptorLabelAndHelp(const SettingDescriptor& d,
                                    SettingsLocale loc,
                                    std::string* out_label,
                                    std::string* out_help) {
  // Never translate schema-contributed hare-settings.yaml labels/help;
  // render them verbatim as plain text.
  if (d.source == DescriptorSource::kSchema ||
      loc == SettingsLocale::kZhCn) {
    *out_label = d.label;
    *out_help = d.help;
    return;
  }
  struct LocalizedPair {
    const char* id;
    const char* zh_tw_label;
    const char* zh_tw_help;
    const char* en_label;
    const char* en_help;
  };
  static const LocalizedPair kTable[] = {
      {"weasel.global_ascii", "全域中英文狀態",
       "在所有視窗之間共用中英文切換狀態。", "Global ASCII Mode",
       "Share Chinese/English state across all application windows."},
      {"weasel.show_notifications", "顯示狀態提示",
       "切換中英文或方案時於游標旁顯示提示氣泡。", "Show Status Notifications",
       "Display a brief status bubble when toggling mode or schema."},
      {"weasel.show_notifications_time", "提示顯示時長",
       "狀態提示氣泡停留時間（毫秒，0–10000）。", "Notification Duration (ms)",
       "How long the status notification remains visible (0–10000 ms)."},
      {"weasel.display_tray_icon", "顯示系統匣圖示",
       "在 Windows 通知區域顯示紫毫圖示。", "Show Tray Icon",
       "Display the Hare status icon in the Windows notification area."},
      {"weasel.ascii_tip_follow_cursor", "英文提示跟隨游標",
       "中英文提示跟隨輸入游標顯示。", "Follow Cursor for ASCII Tip",
       "Anchor the mode notification near the text caret."},
      {"weasel.paging_on_scroll", "滾輪翻頁",
       "在候選窗上使用滾輪翻頁。", "Scroll Wheel Paging",
       "Turn candidate pages using the mouse wheel."},
      {"weasel.enhanced_position", "增強候選窗定位",
       "針對部分應用程式啟用增強游標定位。", "Enhanced Window Positioning",
       "Improve candidate window placement in apps with partial caret info."},
      {"weasel.click_to_capture", "點擊截圖",
       "點擊候選窗將影像複製到剪貼簿。", "Click to Capture",
       "Click the candidate window to copy its image to the clipboard."},
      {"weasel.candidate_abbreviate_length", "候選縮寫長度",
       "超長候選詞截斷字數（0 為不截斷）。", "Candidate Abbreviation Length",
       "Maximum characters before truncating long candidates (0 disables)."},
      {"weasel.preedit_type", "編碼顯示方式",
       "控制編碼區顯示原始編碼或首選預覽。", "Preedit Display Mode",
       "Show raw composition, inline preview, or full preview."},
      {"weasel.hover_type", "懸停效果",
       "滑鼠移過候選詞時的回饋樣式。", "Hover Highlight Style",
       "Highlight feedback when hovering over a candidate."},
      {"weasel.antialias_mode", "字型算繪",
       "控制 DirectWrite 文字抗鋸齒模式。", "Font Antialiasing",
       "DirectWrite text rendering antialiasing mode."},
      {"weasel.mark_text", "高亮標記文字",
       "顯示在選中候選詞左側的裝飾標記。", "Highlight Mark Text",
       "Decorative marker shown beside the active candidate (max 32 chars)."},
      {"default.switcher_caption", "方案選單標題",
       "方案選單開啟時顯示的標題。", "Schema Menu Caption",
       "Heading shown at the top of the schema switcher menu."},
      {"default.fold_options", "摺疊方案開關",
       "在方案選單將開關摺疊為單行。", "Fold Schema Options",
       "Display schema switches folded onto a single line."},
      {"default.abbreviate_options", "簡寫開關名稱",
       "在摺疊開關時使用簡寫名稱。", "Abbreviate Option Names",
       "Use short option abbreviations inside the folded switcher menu."},
      {"default.option_list_separator", "開關分隔符",
       "多個摺疊開關之間的分隔符號。", "Option Separator",
       "Separator string inserted between folded switch labels."},
      {"default.fix_schema_list_order", "固定方案順序",
       "始終依設定順序排列方案選單。", "Fix Schema Order",
       "Keep schema menu order fixed instead of sorting by recent use."},
      {"default.good_old_caps_lock", "傳統大寫鎖定行為",
       "Caps Lock 切換大寫字母模式。", "Classic Caps Lock Behavior",
       "Toggle uppercase input with Caps Lock instead of temporary ASCII."},
      {"default.shift_l", "左 Shift 行為",
       "短按左 Shift 時的切換行為。", "Left Shift Behavior",
       "Action on tapping Left Shift during composition."},
      {"default.shift_r", "右 Shift 行為",
       "短按右 Shift 時的切換行為。", "Right Shift Behavior",
       "Action on tapping Right Shift during composition."},
      {"default.control_l", "左 Ctrl 行為",
       "短按左 Ctrl 時的切換行為。", "Left Ctrl Behavior",
       "Action on tapping Left Ctrl during composition."},
      {"default.control_r", "右 Ctrl 行為",
       "短按右 Ctrl 時的切換行為。", "Right Ctrl Behavior",
       "Action on tapping Right Ctrl during composition."},
      {"default.caps_lock", "Caps Lock 行為",
       "按下 Caps Lock 時的切換行為。", "Caps Lock Behavior",
       "Action on pressing Caps Lock during composition."},
      {"nav.appearance.font_point", "候選字號與字型",
       "前往「外觀 · 樣式與字型」調整字型與字號。", "Candidate Font & Size",
       "Configure candidate font family, size, and fallback list in Style & Fonts."},
      {"nav.appearance.label_font_point", "序號字號（0 為隱藏）",
       "前往「外觀 · 樣式與字型」調整序號字型與字號。", "Label Font Size (0 hides)",
       "Adjust candidate index label font and size in Style & Fonts."},
      {"nav.appearance.comment_font_point", "註解字號（0 為隱藏）",
       "前往「外觀 · 樣式與字型」調整註解字型與字號。", "Comment Font Size (0 hides)",
       "Adjust candidate comment font and size in Style & Fonts."},
      {"nav.appearance.schemes", "亮色與暗色配色方案",
       "前往「外觀 · 樣式與字型」選擇配色與即時預覽。", "Light & Dark Color Schemes",
       "Pick light/dark presets and inspect Direct2D preview in Style & Fonts."},
      {"nav.appearance.layout", "候選窗版面、圓角與間距",
       "前往「外觀 · 樣式與字型」調整版面尺寸。", "Layout, Corners & Spacing",
       "Adjust orientation, corners, border, and spacing in Style & Fonts."},
      {"nav.appearance.skin", "圖片皮膚",
       "前往「外觀 · 圖片皮膚」管理與編輯皮膚。", "Image Skins",
       "Manage local/built-in skins, import .ssf packs, and edit nine-slice art."},
      {"nav.schemas.page_size", "每頁候選數量",
       "前往「方案與部署」設定全域每頁候選數（1–10）。", "Candidates Per Page",
       "Set global menu/page_size (1–10) in Schemas & Deployment."},
      {"nav.schemas.order", "已啟用輸入方案與順序",
       "前往「方案與部署」啟用或排序方案。", "Enabled Schemas & Order",
       "Enable, reorder, or redeploy input schemas in Schemas & Deployment."},
      {"nav.schemas.hotkeys", "方案切換快捷鍵",
       "前往「方案與部署」編輯選單快捷鍵。", "Schema Switcher Hotkeys",
       "Capture and edit global switcher hotkeys in Schemas & Deployment."},
      {"nav.schemas.dict", "使用者詞典管理",
       "在目前視窗內備份、復原、匯出或匯入 Rime 使用者詞典快照。",
       "User Dictionary Management",
       "Back up, restore, export, or import Rime user dictionaries in-window without losing drafts."},
      {"nav.plugins.symbols", "紫毫符號候選 (hare.symbols)",
       "前往「外掛與開關」啟用符號候選與展開鍵。", "Hare Symbol Candidates",
       "Enable built-in symbol candidates and F6–F9 expansion keys in Plugins & Switches."},
      {"nav.general.advanced", "進階文字編輯 (custom.yaml)",
       "在「一般設定 · 進階文字」中直接檢視與編輯 weasel/default/方案 custom.yaml，儲存前自動備份。",
       "Advanced YAML Editor (custom.yaml)",
       "Inspect and edit weasel, default, or schema custom.yaml directly with automatic backups."},
  };
  for (const auto& entry : kTable) {
    if (d.id == entry.id) {
      if (loc == SettingsLocale::kZhTw) {
        *out_label = entry.zh_tw_label;
        *out_help = entry.zh_tw_help;
      } else {
        *out_label = entry.en_label;
        *out_help = entry.en_help;
      }
      return;
    }
  }
  *out_label = d.label;
  *out_help = d.help;
}

std::string LocalizedWorkspaceNameList(SettingsLocale loc,
                                       const std::string& csv) {
  if (csv.empty())
    return {};
  std::string out;
  size_t pos = 0;
  while (pos <= csv.size()) {
    const size_t comma = csv.find(',', pos);
    const std::string tok =
        (comma == std::string::npos) ? csv.substr(pos)
                                     : csv.substr(pos, comma - pos);
    std::string label = tok;
    if (tok == "cloud")
      label = PickStr(loc, "云同步", "雲同步", "Cloud Sync");
    else if (tok == "skins")
      label = PickStr(loc, "图片皮肤", "圖片皮膚", "Image Skins");
    else if (tok == "appearance")
      label = PickStr(loc, "样式与字体", "樣式與字型", "Style & Fonts");
    else if (tok == "schemas")
      label = PickStr(loc, "方案与部署", "方案與部署", "Schemas & Deployment");
    else if (tok == "plugins" || tok == "symbols")
      label = PickStr(loc, "插件与开关", "外掛與開關", "Plugins & Switches");
    else if (tok == "general")
      label = PickStr(loc, "通用设置", "一般設定", "General Settings");
    else if (tok == "advanced")
      label = PickStr(loc, "高级文本", "進階文字", "Advanced YAML");
    if (!tok.empty()) {
      if (!out.empty())
        out += PickStr(loc, "、", "、", ", ");
      out += label;
    }
    if (comma == std::string::npos)
      break;
    pos = comma + 1;
  }
  return out;
}

}  // namespace

std::string LocalizedGeneralStatusText(SettingsLocale loc,
                                       const GeneralViewState& st,
                                       bool for_advanced) {
  const std::string& code = for_advanced ? st.adv_status_code : st.status_code;
  const std::string& diag =
      for_advanced ? st.adv_status_diagnostic : st.status_diagnostic;
  if (code.empty())
    return {};
  if (code == "loading")
    return PickStr(loc, "正在读取配置…", "正在讀取設定…",
                   "Loading configuration…");
  if (code == "validating")
    return PickStr(loc, "正在校验 YAML 语法…", "正在驗證 YAML 語法…",
                   "Validating YAML syntax…");
  if (code == "applying")
    return PickStr(loc, "正在保存并部署配置，请稍候…",
                   "正在儲存並部署設定，請稍候…",
                   "Saving and deploying configuration…");
  if (code == "ok" || code == "unchanged")
    return PickStr(loc, "已保存并部署。", "已儲存並部署。",
                   "Saved and deployed.");
  if (code == "validation_ok")
    return PickStr(loc, "YAML 语法校验通过。", "YAML 語法驗證通過。",
                   "YAML syntax is valid.");
  if (code == "saved_pending_reload")
    return PickStr(loc, "已写入磁盘；紫毫服务未运行，下次启动时生效。",
                   "已寫入磁碟；紫毫服務未執行，下次啟動時生效。",
                   "Saved offline; applies next time HareServer starts.");
  if (code == "reload_failed")
    return PickStr(loc, "文件已写入，但重载服务失败。",
                   "檔案已寫入，但重載服務失敗。",
                   "Saved, but reloading HareServer failed.");
  if (code == "post_publish_conflict")
    return PickStr(loc, "文件发布后检测到外部变更，请重新载入后再继续。",
                   "檔案發佈後偵測到外部變更，請重新載入後再繼續。",
                   "File changed externally after publish. Reload before editing.");
  if (code == "mixed_eol_confirm_required")
    return PickStr(loc, "请先勾选确认将混合换行统一规范为 CRLF。",
                   "請先勾選確認將混合換行統一規範為 CRLF。",
                   "Confirm mixed line-ending normalization before saving.");
  if (code == "general_single_target_lock")
    return PickStr(loc, "一次仅能修改一个配置文件，请先保存或撤销当前草稿。",
                   "一次僅能修改一個設定檔，請先儲存或復原目前草稿。",
                   "Only one target file can be edited at a time. Save or discard first.");
  if (code == "oversized")
    return PickStr(loc, "内容超过 256 KiB 编辑上限。",
                   "內容超過 256 KiB 編輯上限。",
                   "Content exceeds the 256 KiB editor limit.");
  if (code == "encoding_readonly")
    return PickStr(loc,
                   "当前文件包含无效 UTF-8 或嵌入空字节，已锁定为只读。",
                   "目前檔案包含無效 UTF-8 或嵌入空位元組，已鎖定為唯讀。",
                   "File contains invalid UTF-8 or embedded NUL bytes and is locked read-only.");
  if (code == "user_dir_changed")
    return PickStr(loc, "用户目录已在外部变更，请重开设置窗口。",
                   "使用者目錄已在外部變更，請重開設定視窗。",
                   "User directory changed externally. Reopen Settings.");
  if (code == "recovery_required")
    return PickStr(loc, "需先核对备份并从磁盘重新载入。",
                   "需先核對備份並從磁碟重新載入。",
                   "Review backup and reload from disk first.");
  if (code == "stale_revision" || code == "conflict" ||
      code == "draft_conflict")
    return PickStr(loc, "配置状态冲突，请查看上方提示。",
                   "設定狀態衝突，請查看上方提示。",
                   "Configuration conflict — see banner above.");
  if (code == "validation_failed") {
    const std::string base =
        PickStr(loc, "校验未通过：", "驗證未通過：", "Validation failed: ");
    return diag.empty() ? base : (base + diag);
  }
  return diag.empty() ? code : diag;
}

std::string LocalizedImportStatusText(SettingsLocale loc,
                                      const ImportViewState& st) {
  const std::string& code =
      st.status_code.empty() ? st.result_code : st.status_code;
  if (code.empty())
    return {};
  if (code == "scanning")
    return PickStr(loc, "正在扫描源目录…", "正在掃描來源目錄…",
                   "Scanning source folder…");
  if (code == "importing")
    return PickStr(loc, "正在执行本地导入，请勿关闭窗口…",
                   "正在執行本機匯入，請勿關閉視窗…",
                   "Importing local data…");
  if (code == "import_ok")
    return PickStr(loc, "本地导入完成。", "本機匯入完成。", "Import completed.");
  if (code == "import_ok_with_skipped")
    return PickStr(loc, "本地导入完成（部分项目已跳过）。",
                   "本機匯入完成（部分項目已略過）。",
                   "Import completed with skipped items.");
  if (code == "import_ok_reload_pending")
    return PickStr(loc, "导入完成；紫毫服务未运行，下次启动时生效。",
                   "匯入完成；紫毫服務未執行，下次啟動時生效。",
                   "Import completed offline; applies on next start.");
  if (code == "partial_dictionary_import")
    return PickStr(loc, "文件已导入，但部分词典合并失败，请查看下方明细。",
                   "檔案已匯入，但部分詞典合併失敗，請查看下方明細。",
                   "Files imported, but some dictionary merges failed.");
  if (code == "import_cancelled")
    return PickStr(loc, "导入已取消，未改动现有数据。",
                   "匯入已取消，未改動現有資料。",
                   "Import cancelled; existing data unchanged.");
  if (code == "import_shared_dir")
    return PickStr(loc, "紫毫与小狼毫共用同一目录，已禁止导入。",
                   "紫毫與小狼毫共用同一目錄，已禁止匯入。",
                   "Shared Weasel/Hare directory; import blocked.");
  if (code == "import_unresolved_journal")
    return PickStr(loc, "检测到未完成的恢复日志，已禁止新导入。",
                   "偵測到未完成的復原日誌，已禁止新匯入。",
                   "Unfinished recovery journal blocks new import.");
  if (code == "import_space_insufficient")
    return PickStr(loc, "目标磁盘空间不足。", "目標磁碟空間不足。",
                   "Insufficient disk space on target volume.");
  if (code == "import_lua_trust_required")
    return PickStr(loc, "请先勾选 Lua 脚本安全信任确认。",
                   "請先勾選 Lua 指令碼安全信任確認。",
                   "Confirm Lua script trust checkbox first.");
  if (code == "import_config_draft_dirty" || code == "import_skin_draft_dirty")
    return PickStr(loc, "请先保存或放弃冲突分区的未保存草稿。",
                   "請先儲存或放棄衝突分區的未儲存草稿。",
                   "Resolve unsaved drafts in conflicting tabs first.");
  if (code == "import_source_unavailable")
    return PickStr(loc, "无法访问所选源目录。", "無法存取所選來源目錄。",
                   "Source folder is unavailable.");
  if (code == "import_source_overlap")
    return PickStr(loc, "源目录与目标目录存在重叠，已禁止导入。",
                   "來源目錄與目標目錄重疊，已禁止匯入。",
                   "Source and target folders overlap.");
  if (code == "import_target_changed")
    return PickStr(loc, "用户目录已在外部变更，请重开设置窗口。",
                   "使用者目錄已在外部變更，請重開設定視窗。",
                   "Target user directory changed externally.");
  if (code == "import_plan_expired")
    return PickStr(loc, "扫描计划已过期，请重新扫描。",
                   "掃描計畫已過期，請重新掃描。",
                   "Import plan expired. Please rescan.");
  if (code == "import_deploy_failed")
    return PickStr(loc, "部署失败，已自动回滚。",
                   "部署失敗，已自動回滾。",
                   "Deployment failed and was rolled back.");
  if (code == "import_rolled_back")
    return PickStr(loc, "导入失败，已回滚原有文件。",
                   "匯入失敗，已回滾原有檔案。",
                   "Import failed and was rolled back.");
  if (code == "recovery_required")
    return PickStr(loc, "需要手动恢复，请按页面内的备份与日志指引处理。",
                   "需要手動恢復，請按頁面內的備份與日誌指引處理。",
                   "Manual recovery required. Follow the backup and journal guidance on this page.");
  if (code == "import_busy")
    return PickStr(loc, "另一项操作正在进行中。",
                   "另一項操作正在進行中。", "Another operation is running.");
  return code;
}

namespace {

void BuildAdvancedTargetOptions(const GeneralViewState& st,
                                SettingsLocale loc,
                                std::vector<ConfigTarget>* out_targets,
                                std::vector<slint::SharedString>* out_labels,
                                int* out_selected_index) {
  std::vector<ConfigTarget> targets;
  std::vector<slint::SharedString> labels;

  targets.push_back(ConfigTarget{ConfigTargetKind::kWeasel, ""});
  labels.emplace_back(PickStr(loc,
                              "weasel.custom.yaml（紫毫外观与行为）",
                              "weasel.custom.yaml（紫毫外觀與行為）",
                              "weasel.custom.yaml (Hare UI & behavior)"));
  targets.push_back(ConfigTarget{ConfigTargetKind::kDefault, ""});
  labels.emplace_back(PickStr(loc,
                              "default.custom.yaml（全局方案与热键）",
                              "default.custom.yaml（全域方案與熱鍵）",
                              "default.custom.yaml (Global schemas & hotkeys)"));

  if (!st.schema_id.empty()) {
    targets.push_back(ConfigTarget{ConfigTargetKind::kSchema, st.schema_id});
    labels.emplace_back(st.schema_id + ".custom.yaml");
  }
  if (st.adv_target.kind == ConfigTargetKind::kSchema &&
      !st.adv_target.schema_id.empty()) {
    const ConfigTarget canon_adv = CanonicalizeConfigTarget(st.adv_target);
    bool exists = false;
    for (const auto& t : targets) {
      if (CanonicalizeConfigTarget(t) == canon_adv) {
        exists = true;
        break;
      }
    }
    if (!exists) {
      targets.push_back(st.adv_target);
      labels.emplace_back(st.adv_target.schema_id + ".custom.yaml");
    }
  }

  int selected_idx = 0;
  const ConfigTarget canon_cur = CanonicalizeConfigTarget(st.adv_target);
  for (size_t i = 0; i < targets.size(); ++i) {
    if (CanonicalizeConfigTarget(targets[i]) == canon_cur) {
      selected_idx = static_cast<int>(i);
      break;
    }
  }

  if (out_targets)
    *out_targets = std::move(targets);
  if (out_labels)
    *out_labels = std::move(labels);
  if (out_selected_index)
    *out_selected_index = selected_idx;
}

}  // namespace

void ApplyGeneralStateToUi(SettingsApp& ui,
                           const GeneralViewState& st,
                           SettingsLocale loc,
                           bool update_shared_chrome,
                           bool for_advanced,
                           bool force_rebuild_rows,
                           std::vector<ConfigTarget>* out_adv_targets) {
  // --- Common & Search data ---
  ui.set_gen_sync_generation(static_cast<int>(st.sync_generation));
  ui.set_gen_schema_name(slint::SharedString(st.schema_name));
  if (std::string(ui.get_gen_search_query()) != st.search_query) {
    ui.set_gen_search_query(slint::SharedString(st.search_query));
  }
  ui.set_gen_active_group(slint::SharedString(st.active_group));
  ui.set_gen_loading(st.loading);
  ui.set_gen_dirty(st.general_dirty);
  ui.set_gen_has_errors(!st.field_errors.empty());
  ui.set_gen_drift_locked(st.drift_locked);
  ui.set_gen_recovery_locked(st.recovery_locked);
  ui.set_gen_recovery_backup_path(
      slint::SharedString(WideToUtf8(st.recovery_backup_path)));
  ui.set_gen_conflict_reload_required(st.conflict_reload_required);
  ui.set_gen_conflict_locked(st.conflict_locked);
  ui.set_gen_conflict_owner_label(
      slint::SharedString(LocalizedWorkspaceNameList(loc, st.conflict_owner)));
  ui.set_gen_conflict_target_file(
      slint::SharedString(st.conflict_target_filename));
  ui.set_gen_contributed_invalid(st.contributed_invalid);
  ui.set_gen_contributed_diagnostic(
      slint::SharedString(st.contributed_diagnostic));
  ui.set_gen_reload_pending(st.reload_pending);
  ui.set_gen_reload_failed(st.reload_failed);

  auto make_row = [&](size_t idx) -> GeneralDescriptorRow {
    const auto& d = st.catalog[idx];
    GeneralDescriptorRow row;
    row.id = slint::SharedString(d.id);
    std::string disp_label;
    std::string disp_help;
    LocalizeDescriptorLabelAndHelp(d, loc, &disp_label, &disp_help);
    row.label = slint::SharedString(disp_label);
    row.yaml_path = slint::SharedString(d.path);
    row.help = slint::SharedString(disp_help);
    row.override_state = static_cast<int>(d.override_state);
    if (d.type == DescriptorValueType::kBool)
      row.control_kind = 0;
    else if (d.type == DescriptorValueType::kInt)
      row.control_kind = 1;
    else if (d.type == DescriptorValueType::kEnum)
      row.control_kind = 2;
    else if (d.type == DescriptorValueType::kString)
      row.control_kind = 3;
    else
      row.control_kind = 4;

    std::string effective_val = d.value;
    const auto ov_it = st.general_overrides.find(d.id);
    if (ov_it != st.general_overrides.end()) {
      effective_val = ov_it->second;
      row.override_state = 1;
    }
    if (st.general_removals.count(d.id) > 0) {
      row.override_state = 0;
    }

    row.writable = d.writable;
    row.can_reset = d.writable &&
                    (d.override_state == DescriptorOverrideState::kExplicit ||
                     ov_it != st.general_overrides.end()) &&
                    st.general_removals.count(d.id) == 0;
    row.bool_value = (effective_val == "true" || effective_val == "1");
    row.text_value = slint::SharedString(effective_val);
    if (d.type == DescriptorValueType::kInt) {
      row.range_hint = slint::SharedString(
          std::to_string(d.min_int) + ".." + std::to_string(d.max_int));
    } else if (d.type == DescriptorValueType::kString && d.max_length > 0) {
      row.range_hint = slint::SharedString(
          PickStr(loc, "≤ ", "≤ ", "max ") + std::to_string(d.max_length));
    }

    std::vector<slint::SharedString> labels;
    int selected_idx = 0;
    for (size_t k = 0; k < d.choices.size(); ++k) {
      const std::string& lbl =
          (k < d.choice_labels.size() && !d.choice_labels[k].empty())
              ? d.choice_labels[k]
              : d.choices[k];
      labels.emplace_back(lbl);
      if (d.choices[k] == effective_val) {
        selected_idx = static_cast<int>(k);
      }
    }
    row.enum_labels =
        std::make_shared<slint::VectorModel<slint::SharedString>>(
            std::move(labels));
    row.enum_index = selected_idx;

    const auto err_it = st.field_errors.find(d.id);
    if (err_it != st.field_errors.end()) {
      row.error_text = slint::SharedString(err_it->second);
    }
    row.readonly_reason = slint::SharedString(d.readonly_reason);
    return row;
  };

  if (force_rebuild_rows) {
    std::vector<GeneralDescriptorRow> rows;
    rows.reserve(st.filtered_indices.size());
    for (size_t idx : st.filtered_indices) {
      if (idx < st.catalog.size()) {
        rows.push_back(make_row(idx));
      }
    }
    ui.set_gen_rows(
        std::make_shared<slint::VectorModel<GeneralDescriptorRow>>(
            std::move(rows)));
  } else {
    auto model = ui.get_gen_rows();
    if (model && model->row_count() == st.filtered_indices.size()) {
      for (size_t i = 0; i < st.filtered_indices.size(); ++i) {
        const size_t cat_idx = st.filtered_indices[i];
        if (cat_idx >= st.catalog.size())
          continue;
        auto cur_opt = model->row_data(i);
        if (!cur_opt)
          continue;
        const auto& d = st.catalog[cat_idx];
        const auto ov_it = st.general_overrides.find(d.id);
        std::string effective_val = d.value;
        int new_override = static_cast<int>(d.override_state);
        if (ov_it != st.general_overrides.end()) {
          effective_val = ov_it->second;
          new_override = 1;
        }
        if (st.general_removals.count(d.id) > 0) {
          new_override = 0;
        }
        const bool new_bool = (effective_val == "true" || effective_val == "1");
        int new_enum_idx = cur_opt->enum_index;
        for (size_t k = 0; k < d.choices.size(); ++k) {
          if (d.choices[k] == effective_val) {
            new_enum_idx = static_cast<int>(k);
            break;
          }
        }
        const auto err_it = st.field_errors.find(d.id);
        const std::string new_err =
            (err_it != st.field_errors.end()) ? err_it->second : "";
        const bool new_reset =
            d.writable &&
            (d.override_state == DescriptorOverrideState::kExplicit ||
             ov_it != st.general_overrides.end()) &&
            st.general_removals.count(d.id) == 0;
        if (std::string(cur_opt->error_text) != new_err ||
            cur_opt->can_reset != new_reset ||
            cur_opt->override_state != new_override ||
            cur_opt->bool_value != new_bool ||
            cur_opt->enum_index != new_enum_idx) {
          cur_opt->error_text = slint::SharedString(new_err);
          cur_opt->can_reset = new_reset;
          cur_opt->override_state = new_override;
          cur_opt->bool_value = new_bool;
          cur_opt->enum_index = new_enum_idx;
          model->set_row_data(i, *cur_opt);
        }
      }
    }
  }

  // --- Advanced YAML Editor data (single source of truth for labels & target map) ---
  std::vector<ConfigTarget> target_options;
  std::vector<slint::SharedString> target_labels;
  int adv_idx = 0;
  BuildAdvancedTargetOptions(st, loc, &target_options, &target_labels,
                             &adv_idx);
  if (out_adv_targets) {
    *out_adv_targets = std::move(target_options);
  }
  ui.set_adv_target_labels(
      std::make_shared<slint::VectorModel<slint::SharedString>>(
          std::move(target_labels)));
  ui.set_adv_target_index(adv_idx);
  ui.set_adv_sync_generation(static_cast<int>(st.sync_generation));
  ui.set_adv_filename(slint::SharedString(st.adv_filename));

  const std::string eol_tag =
      (st.adv_eol == "\n") ? "LF"
                           : (st.adv_eol == "mixed" ? "MIXED" : "CRLF");
  ui.set_adv_eol_badge(
      slint::SharedString(std::string(st.adv_has_bom ? "UTF-8 BOM · " : "UTF-8 · ") + eol_tag));
  ui.set_adv_size_badge(slint::SharedString(
      FormatBytesCompact(st.adv_actual_file_size) + " · " +
      std::to_string(st.adv_line_count) +
      PickStr(loc, " 行", " 行", " lines")));
  ui.set_adv_dirty(st.adv_dirty);
  ui.set_adv_loading(st.adv_loading);
  ui.set_adv_editable(st.adv_editable);
  ui.set_adv_oversized_readonly(st.adv_oversized_readonly);
  std::string adv_ro_diag;
  if (!st.adv_oversized_readonly &&
      (!st.adv_readonly_diagnostic.empty() ||
       st.adv_status_code == "encoding_readonly")) {
    adv_ro_diag =
        st.adv_readonly_diagnostic.empty()
            ? PickStr(loc,
                      "当前文件包含无效 UTF-8 或嵌入空字节，已锁定为只读。",
                      "目前檔案包含無效 UTF-8 或嵌入空位元組，已鎖定為唯讀。",
                      "This file contains invalid UTF-8 or embedded NUL bytes and is locked read-only.")
            : st.adv_readonly_diagnostic;
  }
  ui.set_adv_readonly_diagnostic(slint::SharedString(adv_ro_diag));
  ui.set_adv_has_managed_regions(st.adv_has_managed_regions);
  ui.set_adv_mixed_eol(st.adv_eol == "mixed");
  ui.set_adv_confirm_mixed_eol(st.adv_confirm_mixed_eol);
  ui.set_adv_empty_confirm_open(st.adv_empty_confirm_open);
  ui.set_adv_guard_kind(static_cast<int>(st.adv_pending_guard));
  ui.set_adv_drift_locked(st.adv_drift_locked);
  ui.set_adv_recovery_locked(st.adv_recovery_locked);
  ui.set_adv_recovery_backup_path(
      slint::SharedString(WideToUtf8(st.adv_recovery_backup_path)));
  ui.set_adv_conflict_locked(st.adv_conflict_locked);
  ui.set_adv_conflict_owner_label(slint::SharedString(
      LocalizedWorkspaceNameList(loc, st.adv_conflict_owner)));
  ui.set_adv_conflict_reload_required(st.adv_conflict_reload_required);
  ui.set_adv_reload_pending(st.adv_reload_pending);
  ui.set_adv_reload_failed(st.adv_reload_failed);
  ui.set_adv_editor_text(slint::SharedString(st.adv_text));
  ui.set_adv_text_sync_gen(static_cast<int>(st.adv_text_sync_gen));
  ui.set_adv_gutter_text(
      slint::SharedString(BuildLineNumberGutter(st.adv_line_count)));
  ui.set_adv_error_line(static_cast<int>(st.adv_error_line));
  ui.set_adv_error_column(static_cast<int>(st.adv_error_column));
  ui.set_adv_error_byte_offset(ComputeUtf8ByteOffset(
      st.adv_text, st.adv_error_line, st.adv_error_column));
  ui.set_adv_error_diagnostic(slint::SharedString(st.adv_error_diagnostic));
  ui.set_adv_error_summary(slint::SharedString(FormatAdvancedErrorSummary(
      loc, st.adv_error_line, st.adv_error_column, st.adv_error_diagnostic)));

  if (update_shared_chrome) {
    ui.set_banner_visible(false);
    const std::string status = LocalizedGeneralStatusText(loc, st, for_advanced);
    ui.set_footer_status(slint::SharedString(status));
    ui.set_footer_status_level(slint::SharedString(
        for_advanced ? st.adv_status_level : st.status_level));
  }
}

void ApplyImportStateToUi(SettingsApp& ui,
                          const ImportViewState& st,
                          SettingsLocale loc,
                          bool update_shared_chrome) {
  ui.set_imp_stage(static_cast<int>(st.stage));
  ui.set_imp_target_dir(
      slint::SharedString(WideToUtf8(st.target_dir.wstring())));
  ui.set_imp_weasel_source_dir(
      slint::SharedString(WideToUtf8(st.weasel_source_dir.wstring())));
  ui.set_imp_weasel_source_available(st.weasel_source_available);
  ui.set_imp_source_kind(static_cast<int>(st.source_kind));
  ui.set_imp_custom_source_dir(
      slint::SharedString(WideToUtf8(st.custom_source_dir.wstring())));
  ui.set_imp_drift_locked(st.drift_locked);
  ui.set_imp_shared_dir_blocked(st.shared_dir_blocked);
  ui.set_imp_unresolved_journal_blocked(st.unresolved_journal_blocked);
  ui.set_imp_unresolved_journal_dir(
      slint::SharedString(WideToUtf8(st.unresolved_journal_dir.wstring())));
  const bool show_err =
      st.stage == ImportStage::kIdle &&
      !st.status_code.empty() && st.status_level == "error" &&
      !st.shared_dir_blocked && !st.unresolved_journal_blocked &&
      !st.drift_locked;
  ui.set_imp_error_message(
      slint::SharedString(show_err ? LocalizedImportStatusText(loc, st) : ""));

  ui.set_imp_leveldb_only(st.leveldb_only);
  ui.set_imp_stat_selected(slint::SharedString(
      std::to_string(st.total_selected_files + st.total_selected_snapshots)));
  ui.set_imp_stat_conflicts(
      slint::SharedString(std::to_string(st.conflict_count)));
  ui.set_imp_stat_excluded(slint::SharedString(
      std::to_string(st.excluded_count + st.invalid_count)));
  ui.set_imp_stat_space(
      slint::SharedString(FormatBytesCompact(st.required_bytes)));
  ui.set_imp_conflict_policy(static_cast<int>(st.options.conflict_policy));
  ui.set_imp_details_expanded(st.details_expanded);

  std::vector<ImportCategoryRow> cat_rows;
  cat_rows.reserve(st.category_stats.size());
  for (const auto& c : st.category_stats) {
    ImportCategoryRow r;
    r.id = static_cast<int>(c.category);
    r.label = slint::SharedString(LocalizedImportCategoryLabel(loc, c.category));
    r.selected = c.selected;
    r.count_text = slint::SharedString(
        std::to_string(c.file_count) + PickStr(loc, " 项", " 項", ""));
    r.size_text = slint::SharedString(FormatBytesCompact(c.total_bytes));
    cat_rows.push_back(std::move(r));
  }
  ui.set_imp_categories(
      std::make_shared<slint::VectorModel<ImportCategoryRow>>(
          std::move(cat_rows)));

  std::vector<ImportDetailItem> detail_items;
  detail_items.reserve(st.detail_rows.size());
  for (const auto& d : st.detail_rows) {
    ImportDetailItem item;
    item.category = slint::SharedString(d.category);
    item.path = slint::SharedString(WideToUtf8(d.relative_path));
    item.size_text = slint::SharedString(
        d.size_bytes > 0 ? FormatBytesCompact(d.size_bytes) : "—");
    std::string tone;
    item.action_label =
        slint::SharedString(LocalizedImportDetailAction(loc, d.action, &tone));
    item.action_tone = slint::SharedString(tone);
    detail_items.push_back(std::move(item));
  }
  ui.set_imp_detail_rows(
      std::make_shared<slint::VectorModel<ImportDetailItem>>(
          std::move(detail_items)));

  ui.set_imp_fact_source(
      slint::SharedString(WideToUtf8(st.plan_source_root.wstring())));
  ui.set_imp_fact_target(
      slint::SharedString(WideToUtf8(st.plan_target_root.wstring())));
  ui.set_imp_fact_add_merge(slint::SharedString(
      std::to_string(st.total_selected_files > st.replacement_count
                         ? (st.total_selected_files - st.replacement_count)
                         : 0) +
      " / " + std::to_string(st.total_selected_snapshots)));
  ui.set_imp_fact_replace(
      slint::SharedString(std::to_string(st.replacement_count)));
  ui.set_imp_fact_space(slint::SharedString(
      FormatBytesCompact(st.required_bytes) + " / " +
      FormatBytesCompact(st.available_bytes)));
  ui.set_imp_fact_backup(
      slint::SharedString(WideToUtf8(st.plan_backup_preview.wstring())));
  ui.set_imp_requires_lua_trust(st.requires_lua_trust);
  ui.set_imp_trust_lua_confirmed(st.trust_lua_confirmed);
  ui.set_imp_space_sufficient(st.space_sufficient);
  ui.set_imp_dirty_draft_workspaces(slint::SharedString(
      LocalizedWorkspaceNameList(loc, st.dirty_draft_workspaces)));
  const bool can_commit =
      st.has_plan && st.can_commit && st.space_sufficient &&
      !st.drift_locked && !st.shared_dir_blocked &&
      !st.unresolved_journal_blocked &&
      (!st.requires_lua_trust || st.trust_lua_confirmed) &&
      st.dirty_draft_workspaces.empty();
  ui.set_imp_can_commit(can_commit);

  ui.set_imp_progress_stage_index(st.progress_stage_index);
  ui.set_imp_progress_phase_label(
      slint::SharedString(LocalizedImportPhaseLabel(loc, st.progress_phase)));
  if (st.progress_total > 0) {
    ui.set_imp_progress_count_text(slint::SharedString(
        std::to_string(st.progress_completed) + " / " +
        std::to_string(st.progress_total)));
    ui.set_imp_progress_ratio(
        static_cast<float>(st.progress_completed) /
        static_cast<float>(st.progress_total));
  } else {
    ui.set_imp_progress_count_text("");
    ui.set_imp_progress_ratio(0.0f);
  }
  ui.set_imp_progress_cancellable(st.progress_cancellable);

  std::string badge_text;
  std::string badge_tone = "neutral";
  if (st.result_status == ImportResultStatus::kOk) {
    badge_text = PickStr(loc, "导入成功", "匯入成功", "Succeeded");
    badge_tone = st.reload_pending ? "warn" : "ok";
  } else if (st.result_status == ImportResultStatus::kPartialDictionaryImport) {
    badge_text = PickStr(loc, "部分完成", "部分完成", "Partial");
    badge_tone = "warn";
  } else if (st.result_status == ImportResultStatus::kCancelled) {
    badge_text = PickStr(loc, "已取消", "已取消", "Cancelled");
    badge_tone = "warn";
  } else if (st.result_status == ImportResultStatus::kRolledBack) {
    badge_text = PickStr(loc, "已回滚", "已回滾", "Rolled Back");
    badge_tone = "error";
  } else {
    badge_text = PickStr(loc, "需要手动恢复", "需要手動復原", "Recovery Needed");
    badge_tone = "error";
  }
  ui.set_imp_result_badge_text(slint::SharedString(badge_text));
  ui.set_imp_result_badge_tone(slint::SharedString(badge_tone));
  ui.set_imp_result_summary(
      slint::SharedString(LocalizedImportStatusText(loc, st)));
  ui.set_imp_res_published(
      slint::SharedString(std::to_string(st.files_published)));
  ui.set_imp_res_backed_up(
      slint::SharedString(std::to_string(st.files_backed_up)));
  ui.set_imp_res_skipped(
      slint::SharedString(std::to_string(st.files_skipped)));
  ui.set_imp_res_dict_ok(
      slint::SharedString(std::to_string(st.dicts_restored)));
  ui.set_imp_res_dict_fail(
      slint::SharedString(std::to_string(st.dicts_failed)));
  ui.set_imp_res_dict_unattempted(
      slint::SharedString(std::to_string(st.dicts_unattempted)));
  ui.set_imp_res_backup_dir(
      slint::SharedString(WideToUtf8(st.backup_dir.wstring())));
  ui.set_imp_res_journal_path(
      slint::SharedString(WideToUtf8(st.journal_path.wstring())));
  ui.set_imp_res_recovery_required(st.recovery_required);
  ui.set_imp_res_reload_pending(st.reload_pending);

  std::string affected;
  for (size_t i = 0; i < st.affected_paths.size() && i < 12u; ++i) {
    if (i > 0)
      affected.push_back('\n');
    affected += WideToUtf8(st.affected_paths[i].wstring());
  }
  ui.set_imp_res_affected_text(slint::SharedString(affected));

  if (update_shared_chrome) {
    ui.set_banner_visible(false);
    ui.set_footer_status(
        slint::SharedString(LocalizedImportStatusText(loc, st)));
    ui.set_footer_status_level(slint::SharedString(st.status_level));
  }
}

void ApplyDirtyStateToUi(SettingsApp& ui,
                         const std::set<SettingsSection>& dirty,
                         SettingsLocale locale) {
  ui.set_dirty_cloud(dirty.count(SettingsSection::kCloudSync) > 0);
  ui.set_dirty_appearance(dirty.count(SettingsSection::kAppearance) > 0);
  ui.set_dirty_schemas(dirty.count(SettingsSection::kSchemas) > 0);
  ui.set_dirty_plugins(dirty.count(SettingsSection::kPlugins) > 0);
  ui.set_dirty_general(dirty.count(SettingsSection::kGeneral) > 0);
  ui.set_dirty_import(dirty.count(SettingsSection::kImport) > 0);
  ui.set_close_modal_dirty_list(
      LocalizedDirtySectionList(locale, dirty).c_str());
}

SettingsBindings::SettingsBindings(slint::ComponentHandle<SettingsApp> ui,
                                   SettingsSession* session,
                                   SettingsLocale locale,
                                   SettingsPlatformCallbacks platform)
    : ui_(std::move(ui)),
      session_(session),
      locale_(locale),
      platform_(std::move(platform)) {}

void SettingsBindings::Attach() {
  ApplySettingsLocalization(*ui_, locale_);

  ui_->on_semantic_focus_applied(
      [this](const slint::SharedString& id, bool ok) {
        if (ok) {
          last_applied_focus_item_ = std::string(id);
          ui_->set_active_focus_target("");
        }
      });

  ui_->on_navigate([this](int section, int subview) {
    if (!session_)
      return;
    SettingsRoute route;
    route.section = static_cast<SettingsSection>(section);
    route.subview = static_cast<SettingsSubview>(subview);
    session_->Navigate(route);
  });

  ui_->on_copy_text([this](const slint::SharedString& text) {
    if (platform_.copy_to_clipboard) {
      platform_.copy_to_clipboard(std::string(text));
    }
  });

  ui_->on_reveal_path([this](const slint::SharedString& path) {
    if (platform_.reveal_in_explorer && !path.empty()) {
      platform_.reveal_in_explorer(
          std::filesystem::path(Utf8ToWide(std::string(path))));
    }
  });

  // Cloud Sync
  ui_->on_cloud_backend_changed([this](int /*idx*/) {
    if (!applying_cloud_ && session_) {
      session_->Cloud().MarkDraftEdited();
      session_->SetSectionDirty(SettingsSection::kCloudSync, true);
    }
  });

  ui_->on_cloud_draft_edited([this]() {
    if (!applying_cloud_ && session_) {
      session_->Cloud().MarkDraftEdited();
      session_->SetSectionDirty(SettingsSection::kCloudSync, true);
    }
  });

  ui_->on_cloud_browse_local_dir([this]() {
    if (!platform_.pick_local_sync_folder)
      return;
    std::filesystem::path chosen;
    if (platform_.pick_local_sync_folder(&chosen) && !chosen.empty()) {
      ui_->set_cloud_local_dir(WideToUtf8(chosen.wstring()).c_str());
      if (session_) {
        session_->Cloud().MarkDraftEdited();
        session_->SetSectionDirty(SettingsSection::kCloudSync, true);
      }
    }
  });

  ui_->on_cloud_test([this]() {
    if (!session_)
      return;
    CloudDraft draft = ReadCloudDraftFromUi();
    if (session_->Cloud().Test(std::move(draft))) {
      EnsureDrainTimer();
    }
  });

  ui_->on_cloud_save([this]() {
    if (!session_)
      return;
    CloudDraft draft = ReadCloudDraftFromUi();
    if (draft.interval_minutes < 0) {
      draft.WipeSecrets();
      ui_->set_cloud_interval_error(true);
      ui_->set_footer_status(
          LocalizedCloudStatusText(locale_, "interval_invalid").c_str());
      ui_->set_footer_status_level("error");
      return;
    }
    if (session_->Cloud().Save(std::move(draft))) {
      EnsureDrainTimer();
    }
  });

  ui_->on_cloud_set_key([this]() {
    if (!session_)
      return;
    CloudDraft draft = ReadCloudDraftFromUi();
    CloudSecretInput secret = ReadCloudSecretFromUi();
    ClearCloudPasswordsInUi();
    if (session_->Cloud().SetKey(std::move(draft), std::move(secret))) {
      EnsureDrainTimer();
    }
  });

  ui_->on_cloud_sync([this]() {
    if (!session_)
      return;
    if (session_->Cloud().Sync()) {
      EnsureDrainTimer();
    }
  });

  // Dictionary
  ui_->on_dict_refresh([this]() {
    if (session_ && session_->Dictionary().Refresh())
      EnsureDrainTimer();
  });
  ui_->on_dict_select([this](const slint::SharedString& name) {
    if (session_)
      session_->Dictionary().SelectDictionary(std::string(name));
  });
  ui_->on_dict_backup([this]() {
    if (session_ && session_->Dictionary().BackupSelected())
      EnsureDrainTimer();
  });
  ui_->on_dict_export([this]() {
    if (!session_ || !platform_.pick_export_text)
      return;
    const std::string dict = session_->Dictionary().Snapshot().selected_dict;
    std::filesystem::path dest;
    if (platform_.pick_export_text(dict, &dest) && !dest.empty()) {
      if (session_->Dictionary().ExportSelected(dest))
        EnsureDrainTimer();
    }
  });
  ui_->on_dict_restore([this]() {
    if (!session_ || !platform_.pick_restore_snapshot)
      return;
    std::filesystem::path snap;
    if (platform_.pick_restore_snapshot(&snap) && !snap.empty()) {
      session_->Dictionary().StageRestoreConfirmation(snap);
    }
  });
  ui_->on_dict_import([this]() {
    if (!session_ || !platform_.pick_import_text)
      return;
    std::filesystem::path src;
    if (platform_.pick_import_text(&src) && !src.empty()) {
      session_->Dictionary().StageImportConfirmation(src);
    }
  });
  ui_->on_dict_confirm_cancel([this]() {
    if (session_)
      session_->Dictionary().CancelPendingConfirmation();
  });
  ui_->on_dict_confirm_execute([this]() {
    if (session_ && session_->Dictionary().ConfirmPendingOperation())
      EnsureDrainTimer();
  });

  // Schemas & Deployment
  ui_->on_schemas_refresh([this]() {
    if (session_ && session_->Schemas().Refresh(/*reconcile_recovery=*/false))
      EnsureDrainTimer();
  });
  ui_->on_schemas_reload_disk([this]() {
    if (session_ && session_->Schemas().Refresh(/*reconcile_recovery=*/true))
      EnsureDrainTimer();
  });
  ui_->on_schemas_discard([this]() {
    if (session_)
      session_->Schemas().DiscardDraft();
  });
  ui_->on_schemas_apply([this]() {
    if (session_ && session_->Schemas().Apply())
      EnsureDrainTimer();
  });
  ui_->on_schemas_redeploy_only([this]() {
    if (session_ && session_->Schemas().RequestRedeployOnly())
      EnsureDrainTimer();
  });
  ui_->on_schemas_redeploy_save_deploy([this]() {
    if (session_ && session_->Schemas().Apply())
      EnsureDrainTimer();
  });
  ui_->on_schemas_redeploy_saved_only([this]() {
    if (session_ && session_->Schemas().ConfirmRedeploySavedOnly())
      EnsureDrainTimer();
  });
  ui_->on_schemas_redeploy_cancel([this]() {
    if (session_)
      session_->Schemas().CancelRedeployGuard();
  });
  ui_->on_schemas_toggle([this](const slint::SharedString& id, bool en) {
    if (session_)
      session_->Schemas().ToggleSchema(std::string(id), en);
  });
  ui_->on_schemas_move([this](const slint::SharedString& id, int delta) {
    if (session_)
      session_->Schemas().MoveEnabledSchema(std::string(id), delta);
  });
  ui_->on_schemas_search_edited([this](const slint::SharedString& q) {
    if (session_)
      session_->Schemas().SetSchemaSearchQuery(std::string(q));
  });
  ui_->on_schemas_detail_clicked([this](const slint::SharedString& id) {
    if (session_)
      session_->Schemas().SetDetailSchema(std::string(id));
  });
  ui_->on_schemas_hotkey_add([this](const slint::SharedString& hk) {
    if (session_ && session_->Schemas().AddHotkey(std::string(hk))) {
      ui_->set_schemas_hotkey_input("");
    }
  });
  ui_->on_schemas_hotkey_remove([this](int idx) {
    if (session_ && idx >= 0)
      session_->Schemas().RemoveHotkey(static_cast<size_t>(idx));
  });
  ui_->on_schemas_hotkey_reset_defaults([this]() {
    if (session_)
      session_->Schemas().ResetDefaultHotkeys();
  });
  ui_->on_schemas_hotkey_captured(
      [this](bool c, bool a, bool s, const slint::SharedString& text) {
        if (!session_)
          return;
        const std::string hk =
            FormatCapturedRimeHotkey(c, a, s, std::string(text));
        if (!hk.empty()) {
          ui_->set_schemas_hotkey_input(hk.c_str());
          if (session_->Schemas().AddHotkey(hk)) {
            ui_->set_schemas_hotkey_input("");
          }
        }
      });
  ui_->on_schemas_page_size_changed([this](int sz) {
    if (session_)
      session_->Schemas().SetPageSize(sz);
  });
  ui_->on_schemas_sync_override_toggled(
      [this](const slint::SharedString& id, bool sync) {
        if (session_)
          session_->Schemas().ToggleSyncPageSizeSchema(std::string(id), sync);
      });
  ui_->on_schemas_refresh_tools([this]() {
    if (session_ && session_->Schemas().RefreshTools())
      EnsureDrainTimer();
  });
  ui_->on_schemas_open_directory([this](const slint::SharedString& key) {
    if (session_)
      session_->Schemas().OpenDirectory(std::string(key));
  });
  ui_->on_schemas_launch_tool([this](const slint::SharedString& tok) {
    if (session_ && session_->Schemas().RequestLaunchTool(std::string(tok)))
      EnsureDrainTimer();
  });
  ui_->on_schemas_tool_confirm_cancel([this]() {
    if (session_)
      session_->Schemas().CancelLaunchTool();
  });
  ui_->on_schemas_tool_confirm_execute([this]() {
    if (session_ && session_->Schemas().ConfirmLaunchTool())
      EnsureDrainTimer();
  });

  // Plugins & Switches
  ui_->on_plugins_schema_selected([this](int idx) {
    if (applying_plugins_ || !session_)
      return;
    const auto& list = session_->Plugins().State().schemas;
    if (idx >= 0 && static_cast<size_t>(idx) < list.size()) {
      if (session_->Plugins().RequestSelectSchema(list[idx].schema_id))
        EnsureDrainTimer();
    }
  });
  ui_->on_plugins_switch_guard_stay([this]() {
    if (session_)
      session_->Plugins().CancelSchemaSwitch();
  });
  ui_->on_plugins_switch_guard_discard([this]() {
    if (session_ && session_->Plugins().ConfirmSchemaSwitchDiscard())
      EnsureDrainTimer();
  });
  ui_->on_plugins_reload_disk([this]() {
    if (session_ && session_->Plugins().Refresh(/*reconcile_recovery=*/true))
      EnsureDrainTimer();
  });
  ui_->on_plugins_discard([this]() {
    if (session_)
      session_->Plugins().DiscardDraft();
  });
  ui_->on_plugins_apply([this]() {
    if (session_ && session_->Plugins().Apply())
      EnsureDrainTimer();
  });
  ui_->on_plugins_symbols_enabled_toggled([this](bool en) {
    if (session_)
      session_->Plugins().SetSymbolsEnabled(en);
  });
  ui_->on_plugins_symbols_key_selected([this](const slint::SharedString& key) {
    if (!applying_plugins_ && session_)
      session_->Plugins().SetSymbolsExpandKey(std::string(key));
  });
  ui_->on_plugins_discard_other_edit_symbols([this]() {
    if (session_)
      session_->Plugins().DiscardOtherDraftAndEditSymbols();
  });
  ui_->on_plugins_discard_other_edit_plugins([this]() {
    if (session_)
      session_->Plugins().DiscardOtherDraftAndEditPlugins();
  });
  ui_->on_plugins_save_other_draft([this]() {
    if (session_ && session_->Plugins().SaveOtherDraft())
      EnsureDrainTimer();
  });
  ui_->on_plugins_search_edited([this](const slint::SharedString& q) {
    if (session_)
      session_->Plugins().SetSearchQuery(std::string(q));
  });
  ui_->on_plugins_filter_changed([this](int kind) {
    if (session_ && kind >= 0 && kind <= 4) {
      session_->Plugins().SetFilterKind(static_cast<PluginFilterKind>(kind));
    }
  });
  ui_->on_plugins_switch_value_selected(
      [this](const slint::SharedString& id, int idx) {
        if (applying_plugins_ || !session_)
          return;
        std::optional<int> reset;
        if (idx > 0)
          reset = idx - 1;
        session_->Plugins().SetSwitchReset(std::string(id), reset);
      });
  ui_->on_plugins_lua_toggled([this](const slint::SharedString& id, bool en) {
    if (session_)
      session_->Plugins().SetLuaEnabled(std::string(id), en);
  });
  ui_->on_plugins_lua_expand_toggled([this](const slint::SharedString& id) {
    if (session_)
      session_->Plugins().ToggleLuaExpanded(std::string(id));
  });

  // Close modal
  ui_->on_close_modal_cancel([this]() {
    if (session_)
      session_->CancelCloseModal();
  });
  ui_->on_close_modal_discard([this]() {
    if (!session_)
      return;
    StopApngTimer();
    StopCatalogThumbTimer();
    const CloseDecision decision = session_->ConfirmCloseDiscardDrafts();
    if (decision == CloseDecision::kAllowImmediate) {
      if (platform_.final_close_ready)
        platform_.final_close_ready();
    } else if (decision == CloseDecision::kWaitForBusyOperation) {
      EnsureDrainTimer();
    }
  });

  // Appearance (Style & Fonts)
  ui_->on_ap_reload_disk([this]() {
    if (session_ && session_->Appearance().Refresh(/*reconcile_recovery=*/true))
      EnsureDrainTimer();
  });
  ui_->on_ap_discard([this]() {
    if (session_)
      session_->Appearance().DiscardDraft();
  });
  ui_->on_ap_apply([this]() {
    if (session_ && session_->Appearance().Apply())
      EnsureDrainTimer();
  });
  ui_->on_ap_edit_active_skin([this]() {
    if (!session_)
      return;
    const std::string sid = session_->Appearance().State().active_skin_id;
    session_->Navigate({SettingsSection::kAppearance,
                        SettingsSubview::kAppearanceSkinsCatalog});
    if (!sid.empty() && session_->Skins().OpenSkinWhenReady(sid)) {
      EnsureDrainTimer();
    }
  });
  ui_->on_ap_clear_skin_clicked([this]() {
    if (!session_)
      return;
    session_->Navigate({SettingsSection::kAppearance,
                        SettingsSubview::kAppearanceSkinsCatalog});
    session_->Skins().RequestClearToPureColor();
  });
  ui_->on_ap_scheme_filter_edited([this](const slint::SharedString& q) {
    if (session_)
      session_->Appearance().SetSchemeFilter(std::string(q));
  });
  ui_->on_ap_light_scheme_selected([this](int idx) {
    if (applying_appearance_ || !session_)
      return;
    const auto& list = session_->Appearance().State().filtered_schemes;
    if (idx >= 0 && static_cast<size_t>(idx) < list.size()) {
      session_->Appearance().SetField("color_scheme", list[static_cast<size_t>(idx)].id);
      EnsureDrainTimer();
    }
  });
  ui_->on_ap_dark_scheme_selected([this](int idx) {
    if (applying_appearance_ || !session_)
      return;
    if (idx <= 0) {
      session_->Appearance().SetField("color_scheme_dark",
                                      kAppearanceInheritSentinel);
      EnsureDrainTimer();
      return;
    }
    const auto& list = session_->Appearance().State().filtered_schemes;
    const size_t sidx = static_cast<size_t>(idx - 1);
    if (sidx < list.size()) {
      session_->Appearance().SetField("color_scheme_dark", list[sidx].id);
      EnsureDrainTimer();
    }
  });
  ui_->on_ap_open_font_picker([this](int target) {
    if (!session_)
      return;
    session_->Appearance().OpenFontPicker(
        static_cast<AppearanceFontPickerTarget>(std::clamp(target, 0, 3)));
    EnsureDrainTimer();
  });
  ui_->on_ap_close_font_picker([this]() {
    if (session_)
      session_->Appearance().CloseFontPicker();
  });
  ui_->on_ap_font_query_edited([this](const slint::SharedString& q) {
    if (session_ && session_->Appearance().QueryFonts(Utf8ToWide(std::string(q)), 1, false))
      EnsureDrainTimer();
  });
  ui_->on_ap_font_refresh_clicked([this]() {
    if (!session_)
      return;
    const std::wstring q = session_->Appearance().State().font_query;
    if (session_->Appearance().QueryFonts(q, 1, /*force_reload=*/true))
      EnsureDrainTimer();
  });
  ui_->on_ap_font_picked([this](const slint::SharedString& family) {
    if (!session_)
      return;
    const auto target = session_->Appearance().State().font_picker_target;
    if (session_->Appearance().PickFontFamily(target, std::string(family)))
      EnsureDrainTimer();
  });
  ui_->on_ap_inherit_font([this](int target) {
    if (!session_)
      return;
    if (target == 2) {
      session_->Appearance().SetField("label_font_face", kAppearanceInheritSentinel);
      session_->Appearance().SetField("label_font_point", kAppearanceInheritSentinel);
    } else if (target == 3) {
      session_->Appearance().SetField("comment_font_face", kAppearanceInheritSentinel);
      session_->Appearance().SetField("comment_font_point", kAppearanceInheritSentinel);
    }
    EnsureDrainTimer();
  });
  ui_->on_ap_field_edited([this](const slint::SharedString& id,
                                 const slint::SharedString& val) {
    if (applying_appearance_ || !session_)
      return;
    if (session_->Appearance().SetField(std::string(id), std::string(val)))
      EnsureDrainTimer();
  });
  ui_->on_ap_layout_type_selected([this](int idx) {
    if (applying_appearance_ || !session_)
      return;
    static const char* const kVals[] = {
        "vertical", "horizontal", "vertical_text",
        "vertical+fullscreen", "horizontal+fullscreen", "vertical_text+fullscreen"};
    if (idx >= 0 && idx < 6) {
      session_->Appearance().SetField("layout_type", kVals[idx]);
      EnsureDrainTimer();
    }
  });
  ui_->on_ap_align_type_selected([this](int idx) {
    if (applying_appearance_ || !session_)
      return;
    static const char* const kVals[] = {"top", "center", "bottom"};
    if (idx >= 0 && idx < 3) {
      session_->Appearance().SetField("align_type", kVals[idx]);
      EnsureDrainTimer();
    }
  });
  ui_->on_ap_preedit_type_selected([this](int idx) {
    if (applying_appearance_ || !session_)
      return;
    static const char* const kVals[] = {"composition", "preview", "preview_all"};
    if (idx >= 0 && idx < 3) {
      session_->Appearance().SetField("preedit_type", kVals[idx]);
      EnsureDrainTimer();
    }
  });
  ui_->on_ap_bool_toggled([this](const slint::SharedString& id, bool val) {
    if (applying_appearance_ || !session_)
      return;
    if (session_->Appearance().SetField(std::string(id), val ? "true" : "false"))
      EnsureDrainTimer();
  });
  ui_->on_ap_preview_theme_changed([this](int idx) {
    if (!session_)
      return;
    session_->Appearance().SetPreviewTheme(
        idx == 1 ? AppearancePreviewTheme::kDark : AppearancePreviewTheme::kLight);
    EnsureDrainTimer();
  });
  ui_->on_ap_preview_mode_changed([this](int idx) {
    if (!session_)
      return;
    session_->Appearance().SetPreviewMode(
        idx == 1 ? AppearancePreviewMode::kPlain : AppearancePreviewMode::kActiveSkin);
    EnsureDrainTimer();
  });
  ui_->on_ap_preview_scope_changed([this](int idx) {
    if (!session_)
      return;
    session_->Appearance().SetPreviewScope(
        idx == 1 ? AppearancePreviewScope::kEffectiveSchema
                 : AppearancePreviewScope::kBase);
    EnsureDrainTimer();
  });

  // Skins Catalog & Editor
  ui_->on_skins_refresh([this]() {
    if (session_ && session_->Skins().Refresh(false))
      EnsureDrainTimer();
  });
  ui_->on_skins_reload_disk([this]() {
    if (session_ && session_->Skins().Refresh(/*reconcile_recovery=*/true))
      EnsureDrainTimer();
  });
  ui_->on_skins_new([this]() {
    if (session_)
      session_->Skins().CreateNewSkin();
  });
  ui_->on_skins_clear_pure([this]() {
    if (session_)
      session_->Skins().RequestClearToPureColor();
  });
  ui_->on_skins_import_file([this]() {
    if (!session_ || !platform_.pick_skin_import_file)
      return;
    std::filesystem::path chosen;
    if (platform_.pick_skin_import_file(/*allow_ssf=*/true, &chosen) &&
        !chosen.empty()) {
      if (session_->Skins().ImportFromFile(chosen)) {
        EnsureDrainTimer();
      }
    }
  });
  ui_->on_skins_edit([this](const slint::SharedString& id) {
    if (session_ && session_->Skins().OpenSkinForEdit(std::string(id))) {
      EnsureDrainTimer();
    }
  });
  ui_->on_skins_resume_draft([this]() {
    if (session_)
      session_->Skins().ResumeActiveDraft();
  });
  ui_->on_skins_discard_draft([this]() {
    if (session_) {
      StopApngTimer();
      session_->Skins().DiscardDraft();
    }
  });
  ui_->on_skins_draft_guard_stay([this]() {
    if (session_ && !session_->Skins().ResumeActiveDraft()) {
      session_->Skins().CancelPendingDraftAction();
    }
  });
  ui_->on_skins_draft_guard_discard([this]() {
    if (session_ && session_->Skins().ConfirmDiscardPendingDraftAction()) {
      EnsureDrainTimer();
    }
  });
  ui_->on_skins_apply_card([this](const slint::SharedString& id) {
    if (session_ && session_->Skins().RequestApplySkin(std::string(id)))
      EnsureDrainTimer();
  });
  ui_->on_skins_delete([this](const slint::SharedString& id) {
    if (session_)
      session_->Skins().RequestDeleteSkin(std::string(id));
  });
  ui_->on_skins_clear_confirm_cancel([this]() {
    if (session_)
      session_->Skins().CancelClearToPureColor();
  });
  ui_->on_skins_clear_confirm_execute([this]() {
    if (session_ && session_->Skins().ConfirmClearToPureColor())
      EnsureDrainTimer();
  });
  ui_->on_skins_delete_confirm_cancel([this]() {
    if (session_)
      session_->Skins().CancelDeleteSkin();
  });
  ui_->on_skins_delete_confirm_execute([this]() {
    if (session_ && session_->Skins().ConfirmDeleteSkin())
      EnsureDrainTimer();
  });

  ui_->on_skin_ed_back([this]() {
    if (session_)
      session_->Skins().BackToCatalog();
  });
  ui_->on_skin_ed_leave_stay([this]() {
    if (session_)
      session_->Skins().CancelPendingDraftAction();
  });
  ui_->on_skin_ed_leave_save([this]() {
    if (session_ && session_->Skins().ConfirmSaveAndBackToCatalog()) {
      EnsureDrainTimer();
    }
  });
  ui_->on_skin_ed_leave_discard([this]() {
    if (session_) {
      StopApngTimer();
      session_->Skins().ConfirmDiscardPendingDraftAction();
    }
  });
  ui_->on_skin_ed_variant_changed([this](bool dark) {
    if (session_)
      session_->Skins().SetEditingDark(dark);
  });
  ui_->on_skin_ed_copy_to_user([this]() {
    if (session_)
      session_->Skins().CopySharedSkinToUser();
  });
  ui_->on_skin_ed_import_asset([this]() {
    if (!session_ || !platform_.pick_skin_import_file)
      return;
    std::filesystem::path chosen;
    if (platform_.pick_skin_import_file(/*allow_ssf=*/false, &chosen) &&
        !chosen.empty()) {
      if (session_->Skins().ImportFromFile(chosen))
        EnsureDrainTimer();
    }
  });
  ui_->on_skin_ed_asset_assign_bg([this](const slint::SharedString& id) {
    if (session_)
      session_->Skins().SetBackgroundAsset(std::string(id));
  });
  ui_->on_skin_ed_asset_assign_sprite([this](const slint::SharedString& id) {
    if (session_)
      session_->Skins().SetSpriteAsset(std::string(id));
  });
  ui_->on_skin_ed_name_edited([this](const slint::SharedString& t) {
    if (!applying_skins_ && session_)
      session_->Skins().SetName(Utf8ToWide(std::string(t)));
  });
  ui_->on_skin_ed_author_edited([this](const slint::SharedString& t) {
    if (!applying_skins_ && session_)
      session_->Skins().SetAuthor(Utf8ToWide(std::string(t)));
  });
  ui_->on_skin_ed_bg_clear([this]() {
    if (session_)
      session_->Skins().ClearBackground();
  });
  ui_->on_skin_ed_bg_mode_changed([this](int m) {
    if (session_)
      session_->Skins().SetBackgroundMode(m == 1 ? weasel::SkinBgMode::NineSlice
                                                 : weasel::SkinBgMode::Stretch);
  });
  ui_->on_skin_ed_bg_repeat_changed([this](int rx, int ry) {
    if (!applying_skins_ && session_) {
      session_->Skins().SetBackgroundRepeat(
          rx == 1 ? weasel::SkinBgRepeat::Tile : weasel::SkinBgRepeat::Stretch,
          ry == 1 ? weasel::SkinBgRepeat::Tile : weasel::SkinBgRepeat::Stretch);
    }
  });
  ui_->on_skin_ed_bg_slice_edited([this](int l, int t, int r, int b) {
    if (!applying_skins_ && session_)
      session_->Skins().SetBackgroundSlice(l, t, r, b);
  });
  ui_->on_skin_ed_bg_pad_edited([this](int l, int t, int r, int b) {
    if (!applying_skins_ && session_)
      session_->Skins().SetBackgroundPadding(l, t, r, b);
  });
  ui_->on_skin_ed_reset_dark_group([this](const slint::SharedString& g) {
    if (session_)
      session_->Skins().ResetDarkGroup(std::string(g));
  });
  ui_->on_skin_ed_sprite_add([this]() {
    if (session_)
      session_->Skins().AddSpriteSlot();
  });
  ui_->on_skin_ed_sprite_select([this](int i) {
    if (session_)
      session_->Skins().SelectSpriteSlot(i);
  });
  ui_->on_skin_ed_sprite_remove([this](int i) {
    if (session_)
      session_->Skins().RemoveSpriteSlot(i);
  });
  ui_->on_skin_ed_sprite_clear([this]() {
    if (session_)
      session_->Skins().ClearSpriteAsset();
  });
  ui_->on_skin_ed_sprite_anchor_picked([this](int a) {
    if (session_ && a >= 0 && a <= 8)
      session_->Skins().SetSpriteAnchor(static_cast<weasel::SkinAnchor>(a));
  });
  ui_->on_skin_ed_sprite_pivot_picked([this](int p) {
    if (session_ && p >= 0 && p <= 8)
      session_->Skins().SetSpritePivot(static_cast<weasel::SkinAnchor>(p));
  });
  ui_->on_skin_ed_sprite_offset_edited([this](int x, int y) {
    if (!applying_skins_ && session_)
      session_->Skins().SetSpriteOffset(x, y);
  });
  ui_->on_skin_ed_sprite_nudge([this](int dx, int dy) {
    if (session_)
      session_->Skins().NudgeSpriteOffset(dx, dy);
  });
  ui_->on_skin_ed_sprite_offset_zero([this]() {
    if (session_)
      session_->Skins().ResetSpriteOffset();
  });
  ui_->on_skin_ed_sprite_scale_changed([this](int s) {
    if (!applying_skins_ && session_)
      session_->Skins().SetSpriteScaleThousandths(s);
  });
  ui_->on_skin_ed_sprite_z_changed([this](int z) {
    if (session_)
      session_->Skins().SetSpriteZOrder(
          z == 1 ? weasel::SkinSpriteZOrder::Foreground
                 : weasel::SkinSpriteZOrder::BehindText);
  });
  ui_->on_skin_ed_layout_bool_changed([this](const slint::SharedString& k, bool v) {
    if (applying_skins_ || !session_)
      return;
    const std::string key(k);
    if (key == "inline_preedit")
      session_->Skins().SetLayoutBool(weasel::kSkinLayoutInlinePreedit, v);
    else if (key == "horizontal")
      session_->Skins().SetLayoutBool(weasel::kSkinLayoutHorizontal, v);
  });
  ui_->on_skin_ed_layout_text_changed([this](const slint::SharedString& k,
                                             const slint::SharedString& t) {
    if (applying_skins_ || !session_)
      return;
    const std::string key(k);
    const std::string s(t);
    auto parse_opt = [](const std::string& raw) -> std::optional<int> {
      if (raw.empty()) return std::nullopt;
      char* end = nullptr;
      const long val = std::strtol(raw.c_str(), &end, 10);
      if (end == raw.c_str() || *end != '\0') return std::nullopt;
      return static_cast<int>(val);
    };
    if (key == "font_face")
      session_->Skins().SetLayoutString(weasel::kSkinLayoutFontFace,
                                        s.empty() ? std::nullopt : std::optional<std::wstring>(Utf8ToWide(s)));
    else if (key == "label_format")
      session_->Skins().SetLayoutString(weasel::kSkinLayoutLabelFormat,
                                        s.empty() ? std::nullopt : std::optional<std::wstring>(Utf8ToWide(s)));
    else if (key == "font_point")
      session_->Skins().SetLayoutInt(weasel::kSkinLayoutFontPoint, parse_opt(s));
    else if (key == "spacing")
      session_->Skins().SetLayoutInt(weasel::kSkinLayoutSpacing, parse_opt(s));
    else if (key == "cand_spacing")
      session_->Skins().SetLayoutInt(weasel::kSkinLayoutCandidateSpacing, parse_opt(s));
    else if (key == "min_width")
      session_->Skins().SetLayoutInt(weasel::kSkinLayoutMinWidth, parse_opt(s));
    else if (key == "min_height")
      session_->Skins().SetLayoutInt(weasel::kSkinLayoutMinHeight, parse_opt(s));
    else if (key == "border")
      session_->Skins().SetLayoutInt(weasel::kSkinLayoutBorder, parse_opt(s));
    else if (key == "round_corner")
      session_->Skins().SetLayoutInt(weasel::kSkinLayoutRoundCorner, parse_opt(s));
    else if (key == "shadow")
      session_->Skins().SetLayoutInt(weasel::kSkinLayoutShadowRadius, parse_opt(s));
  });
  ui_->on_skin_ed_layout_reset([this]() {
    if (session_)
      session_->Skins().ResetLayoutOverrides();
  });
  ui_->on_skin_ed_preview_theme_changed([this](bool d) {
    if (session_)
      session_->Skins().SetPreviewTheme(d);
  });
  ui_->on_skin_ed_preview_zoom_changed([this](int m) {
    if (session_)
      session_->Skins().SetPreviewZoom(m);
  });
  ui_->on_skin_ed_preview_guides_toggled([this](bool s) {
    if (session_)
      session_->Skins().SetShowGuides(s);
  });
  ui_->on_skin_ed_apng_toggle_play([this]() {
    if (!session_)
      return;
    const uint64_t now_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
    session_->Skins().ToggleApngPlay(now_ms);
    SyncApngTimer(/*force_restart=*/true);
  });
  ui_->on_skin_ed_apng_step([this](int delta) {
    if (!session_)
      return;
    session_->Skins().StepApngFrame(delta);
    SyncApngTimer(/*force_restart=*/true);
  });
  ui_->on_skin_ed_apng_seek([this](int index) {
    if (!session_)
      return;
    if (index >= 0) {
      session_->Skins().SeekApngFrame(static_cast<uint32_t>(index));
      SyncApngTimer(/*force_restart=*/true);
    }
  });
  ui_->on_skin_ed_discard([this]() {
    if (!session_)
      return;
    StopApngTimer();
    session_->Skins().DiscardDraft();
  });
  ui_->on_skin_ed_save_only([this]() {
    if (session_ && session_->Skins().SaveOnly())
      EnsureDrainTimer();
  });
  ui_->on_skin_ed_apply_active([this]() {
    if (session_ && session_->Skins().ApplyActiveDraft())
      EnsureDrainTimer();
  });
  ui_->on_skin_ed_save_apply([this]() {
    if (session_ && session_->Skins().SaveAndApply())
      EnsureDrainTimer();
  });

  // Phase 4: General Settings (Common & Search)
  ui_->on_gen_search_edited([this](const slint::SharedString& q) {
    if (!applying_general_ && session_) {
      session_->General().SetSearchQuery(std::string(q));
    }
  });
  ui_->on_gen_search_cleared([this]() {
    if (!session_)
      return;
    session_->General().SetSearchQuery("");
    session_->General().SetGroupFilter("all");
  });
  ui_->on_gen_group_selected([this](const slint::SharedString& g) {
    if (session_) {
      session_->General().SetGroupFilter(std::string(g));
    }
  });
  ui_->on_gen_bool_edited([this](const slint::SharedString& id, bool val) {
    if (!applying_general_ && session_) {
      session_->General().SetDescriptorValue(std::string(id),
                                             val ? "true" : "false");
    }
  });
  ui_->on_gen_text_edited([this](const slint::SharedString& id,
                                 const slint::SharedString& val) {
    if (!applying_general_ && session_) {
      session_->General().SetDescriptorValue(std::string(id), std::string(val));
    }
  });
  ui_->on_gen_enum_selected([this](const slint::SharedString& id, int idx) {
    if (applying_general_ || !session_ || idx < 0)
      return;
    const std::string item_id(id);
    for (const auto& d : session_->General().State().catalog) {
      if (d.id == item_id && static_cast<size_t>(idx) < d.choices.size()) {
        session_->General().SetDescriptorValue(item_id, d.choices[idx]);
        break;
      }
    }
  });
  ui_->on_gen_reset_clicked([this](const slint::SharedString& id) {
    if (session_) {
      session_->General().ResetDescriptorToInherited(std::string(id));
    }
  });
  ui_->on_gen_action_clicked([this](const slint::SharedString& id) {
    if (!session_)
      return;
    const std::string item_id(id);
    for (const auto& d : session_->General().State().catalog) {
      if (d.id == item_id) {
        const GeneralNavTarget nav = ResolveDescriptorNavigation(d);
        SettingsRoute route;
        route.section = static_cast<SettingsSection>(nav.section);
        route.subview = static_cast<SettingsSubview>(nav.subview);
        route.target_schema_id = nav.target_schema_id;
        route.focus_item = nav.focus_item;
        session_->Navigate(route);
        break;
      }
    }
  });
  ui_->on_gen_reload_disk([this]() {
    if (session_ &&
        session_->General().Refresh(/*reconcile_recovery=*/true,
                                    session_->General().State().recovery_target)) {
      EnsureDrainTimer();
    }
  });
  ui_->on_gen_discard([this]() {
    if (session_) {
      session_->General().DiscardGeneralDraft();
      EnsureDrainTimer();
    }
  });
  ui_->on_gen_apply([this]() {
    if (session_ && session_->General().ApplyGeneral()) {
      EnsureDrainTimer();
    }
  });

  // Phase 4: Direct Bounded Advanced YAML Editor
  ui_->on_adv_target_selected([this](int idx) {
    if (applying_general_ || !session_)
      return;
    if (idx < 0 || static_cast<size_t>(idx) >= adv_target_options_.size())
      return;
    const ConfigTarget target = adv_target_options_[static_cast<size_t>(idx)];
    if (session_->General().RequestSelectAdvancedTarget(target)) {
      EnsureDrainTimer();
    }
  });
  ui_->on_adv_text_edited([this](const slint::SharedString& txt) {
    if (!applying_general_ && session_) {
      session_->General().SetAdvancedText(std::string(txt));
    }
  });
  ui_->on_adv_mixed_eol_toggled([this](bool confirmed) {
    if (!applying_general_ && session_) {
      session_->General().SetAdvancedConfirmMixedEol(confirmed);
    }
  });
  ui_->on_adv_guard_save_continue([this]() {
    if (session_ && session_->General().ConfirmAdvancedGuardSaveAndContinue()) {
      EnsureDrainTimer();
    }
  });
  ui_->on_adv_guard_discard_continue([this]() {
    if (session_ &&
        session_->General().ConfirmAdvancedGuardDiscardAndContinue()) {
      EnsureDrainTimer();
    }
  });
  ui_->on_adv_guard_cancel([this]() {
    if (session_) {
      session_->General().CancelAdvancedGuard();
    }
  });
  ui_->on_adv_empty_confirm_cancel([this]() {
    if (session_) {
      session_->General().CancelAdvancedEmptyConfirm();
    }
  });
  ui_->on_adv_empty_confirm_execute([this]() {
    if (session_ && session_->General().ApplyAdvanced(/*confirm_empty=*/true)) {
      EnsureDrainTimer();
    }
  });
  ui_->on_adv_reload_disk([this]() {
    if (session_ &&
        session_->General().RequestReloadAdvanced(
            session_->General().State().adv_recovery_locked)) {
      EnsureDrainTimer();
    }
  });
  ui_->on_adv_validate([this]() {
    if (session_ && session_->General().ValidateAdvanced()) {
      EnsureDrainTimer();
    }
  });
  ui_->on_adv_apply([this]() {
    if (session_ && session_->General().ApplyAdvanced(/*confirm_empty=*/false)) {
      EnsureDrainTimer();
    }
  });

  // Phase 4: 5-Stage Local Data Import
  ui_->on_imp_redetect([this]() {
    if (session_ && session_->Import().RefreshInfo()) {
      EnsureDrainTimer();
    }
  });
  ui_->on_imp_source_kind_selected([this](int k) {
    if (session_) {
      session_->Import().SelectSourceKind(
          k == 1 ? ImportSourceSelection::kCustomFolder
                 : ImportSourceSelection::kOfficialWeasel);
    }
  });
  ui_->on_imp_pick_folder([this]() {
    if (!session_ || !platform_.pick_import_folder)
      return;
    std::filesystem::path picked;
    if (platform_.pick_import_folder(&picked) && !picked.empty()) {
      session_->Import().SetCustomFolder(picked);
    }
  });
  ui_->on_imp_category_toggled([this](int id, bool en) {
    if (applying_import_ || !session_)
      return;
    if (id < 0 || id > 6)
      return;
    session_->Import().ToggleCategory(static_cast<ImportCategory>(id), en);
    EnsureDrainTimer();
  });
  ui_->on_imp_conflict_policy_selected([this](int p) {
    if (applying_import_ || !session_)
      return;
    session_->Import().SetConflictPolicy(
        p == 1 ? ConflictPolicy::kReplace : ConflictPolicy::kKeep);
    EnsureDrainTimer();
  });
  ui_->on_imp_toggle_details([this]() {
    if (session_) {
      session_->Import().ToggleDetailsExpanded();
    }
  });
  ui_->on_imp_lua_trust_toggled([this](bool b) {
    if (!applying_import_ && session_) {
      session_->Import().SetTrustLuaConfirmed(b);
    }
  });
  ui_->on_imp_goto_dirty_draft([this]() {
    if (!session_)
      return;
    const auto& st = session_->Import().State();
    if (st.dirty_draft_jump_section >= 0) {
      session_->Navigate(SettingsRoute{
          static_cast<SettingsSection>(st.dirty_draft_jump_section),
          static_cast<SettingsSubview>(st.dirty_draft_jump_subview)});
    }
  });
  ui_->on_imp_scan([this]() {
    if (session_ && session_->Import().Scan()) {
      EnsureDrainTimer();
    }
  });
  ui_->on_imp_commit([this]() {
    if (session_ && session_->Import().Commit()) {
      EnsureDrainTimer();
    }
  });
  ui_->on_imp_cancel([this]() {
    if (session_) {
      session_->Import().CancelActiveOperation();
    }
  });
  ui_->on_imp_return_overview([this]() {
    if (session_) {
      session_->Import().ReturnToOverview();
    }
  });

  RefreshCheckerboardTheme();
}

void SettingsBindings::OnLocaleChanged(SettingsLocale locale) {
  locale_ = locale;
  ApplySettingsLocalization(*ui_, locale_);
  last_gen_rows_key_.clear();
  if (session_) {
    const auto dirty_vec = session_->DirtySections();
    std::set<SettingsSection> dirty_set(dirty_vec.begin(), dirty_vec.end());
    ApplyDirtyStateToUi(*ui_, dirty_set, locale_);
    const auto route = session_->CurrentRoute();
    if (route.section == SettingsSection::kGeneral) {
      HandleGeneralChanged(session_->General().State());
    } else if (route.section == SettingsSection::kImport) {
      HandleImportChanged(session_->Import().State());
    }
  }
}

void SettingsBindings::HandleRouteChanged(const SettingsRoute& route) {
  ui_->set_active_section(static_cast<int>(route.section));
  ui_->set_active_subview(static_cast<int>(route.subview));
  if (!route.focus_item.empty()) {
    pending_focus_route_ = route;
  } else if (pending_focus_route_.has_value() &&
             !pending_focus_route_->SameView(route)) {
    pending_focus_route_.reset();
    ui_->set_active_focus_target("");
  } else {
    ui_->set_active_focus_target("");
  }
  if (!session_)
    return;
  if (route.section == SettingsSection::kCloudSync) {
    applying_cloud_ = true;
    ApplyCloudSnapshotToUi(*ui_, session_->Cloud().Snapshot(), locale_,
                           /*overwrite_fields=*/false,
                           /*update_shared_chrome=*/true);
    applying_cloud_ = false;
  } else if (route.section == SettingsSection::kAppearance &&
             route.subview == SettingsSubview::kNone) {
    HandleAppearanceChanged(session_->Appearance().State());
    StopApngTimer();
  } else if (route.section == SettingsSection::kAppearance &&
             route.subview == SettingsSubview::kAppearanceSkinsCatalog) {
    HandleSkinsChanged(session_->Skins().State());
    StopApngTimer();
    ScheduleCatalogThumbTimer();
  } else if (route.section == SettingsSection::kAppearance &&
             route.subview == SettingsSubview::kAppearanceSkinEditor) {
    HandleSkinsChanged(session_->Skins().State());
    SyncApngTimer(/*force_restart=*/false);
  } else if (route.section == SettingsSection::kSchemas &&
             route.subview == SettingsSubview::kNone) {
    HandleSchemasChanged(session_->Schemas().State());
    StopApngTimer();
  } else if (route.section == SettingsSection::kPlugins) {
    HandlePluginsChanged(session_->Plugins().State());
    StopApngTimer();
  } else if (route.section == SettingsSection::kGeneral) {
    HandleGeneralChanged(session_->General().State());
    if (route.subview == SettingsSubview::kNone &&
        ui_->get_gen_search_focus_pending()) {
      ui_->invoke_focus_general_search();
    }
    StopApngTimer();
  } else if (route.section == SettingsSection::kImport) {
    HandleImportChanged(session_->Import().State());
    StopApngTimer();
  } else {
    ui_->set_banner_visible(false);
    ui_->set_footer_status("");
    ui_->set_footer_status_level("");
    StopApngTimer();
  }
  TryApplyPendingSemanticFocus();
}

void SettingsBindings::TryApplyPendingSemanticFocus() {
  if (!pending_focus_route_.has_value() || !session_)
    return;
  const SettingsRoute& target = *pending_focus_route_;
  const SettingsRoute cur = session_->CurrentRoute();
  if (!cur.SameView(target)) {
    pending_focus_route_.reset();
    return;
  }

  bool ready = false;
  if (cur.section == SettingsSection::kCloudSync) {
    ready = session_->Cloud().Snapshot().loaded;
  } else if (cur.section == SettingsSection::kAppearance &&
             cur.subview == SettingsSubview::kNone) {
    ready = session_->Appearance().State().loaded;
  } else if (cur.section == SettingsSection::kAppearance &&
             cur.subview == SettingsSubview::kAppearanceSkinsCatalog) {
    ready = session_->Skins().State().loaded;
  } else if (cur.section == SettingsSection::kSchemas &&
             cur.subview == SettingsSubview::kNone) {
    ready = session_->Schemas().State().loaded;
  } else if (cur.section == SettingsSection::kSchemas &&
             cur.subview == SettingsSubview::kSchemasDictManagement) {
    ready = session_->Dictionary().Snapshot().loaded;
  } else if (cur.section == SettingsSection::kPlugins) {
    const auto& pst = session_->Plugins().State();
    if (!pst.pending_schema_switch.empty()) {
      // Dirty schema-switch guard opened; do not apply stale focus into old schema.
      pending_focus_route_.reset();
      return;
    }
    ready = pst.loaded && !pst.loading &&
            (target.target_schema_id.empty() ||
             pst.selected_schema_id == target.target_schema_id);
  } else if (cur.section == SettingsSection::kGeneral &&
             cur.subview == SettingsSubview::kNone) {
    ready = session_->General().State().loaded;
  } else if (cur.section == SettingsSection::kGeneral &&
             cur.subview == SettingsSubview::kGeneralAdvanced) {
    ready = session_->General().State().adv_loaded;
  } else if (cur.section == SettingsSection::kImport) {
    ready = session_->Import().State().loaded;
  }

  if (!ready)
    return;

  const std::string focus = target.focus_item;
  // Reset before mutating Plugins state to avoid re-entrancy via EmitState().
  pending_focus_route_.reset();
  last_applied_focus_item_.clear();
  ui_->set_focused_control_id("");
  ui_->set_plugins_focus_switch_index(-1);
  if (focus == "adv-editor") {
    ui_->invoke_focus_advanced_editor();
  } else if (focus == "sc-hk-input") {
    ui_->invoke_set_workspace_scroll_y(-320.0f);
  } else if (focus == "sc-page-size") {
    ui_->invoke_set_workspace_scroll_y(-520.0f);
  } else if (focus == "sc-enabled-list" || focus == "dict-list" ||
             focus == "plugins-symbols-enabled" || focus == "skin-btn-import" ||
             focus == "ap-color-scheme" || focus == "cloud-backend" ||
             focus == "cloud-sync" || focus == "import-source" ||
             focus == "import-pick") {
    ui_->invoke_set_workspace_scroll_y(0.0f);
  } else if (cur.section == SettingsSection::kPlugins) {
    bool filters_cleared = false;
    session_->Plugins().RevealItemForFocus(focus, &filters_cleared);
    const auto& pst = session_->Plugins().State();
    if (filters_cleared) {
      applying_plugins_ = true;
      ApplyPluginsStateToUi(*ui_, pst, locale_, /*sync_search_input=*/true);
      applying_plugins_ = false;
    }
    int switch_idx = -1;
    for (size_t i = 0; i < pst.filtered_switches.size(); ++i) {
      if (pst.filtered_switches[i].item_id == focus) {
        switch_idx = static_cast<int>(i);
        break;
      }
    }
    if (switch_idx >= 0) {
      ui_->set_plugins_focus_switch_index(switch_idx);
      ui_->invoke_set_workspace_scroll_y(-280.0f);
    } else {
      int lua_idx = -1;
      for (size_t i = 0; i < pst.filtered_lua_components.size(); ++i) {
        if (pst.filtered_lua_components[i].item_id == focus) {
          lua_idx = static_cast<int>(i);
          break;
        }
      }
      if (lua_idx >= 0) {
        ui_->invoke_set_workspace_scroll_y(
            -520.0f - static_cast<float>(lua_idx) * 56.0f);
      }
    }
  }
  ui_->set_active_focus_target(slint::SharedString(focus));
  ui_->set_active_focus_gen(ui_->get_active_focus_gen() + 1);
}

void SettingsBindings::StartInitialCloudLoad() {
  if (session_ && session_->BeginInitialCloudLoad()) {
    EnsureDrainTimer();
  }
}

void SettingsBindings::WipeAllUiSecrets() {
  ClearCloudSecretsInUi();
  ClearCloudPasswordsInUi();
}

void SettingsBindings::HandleCloudChanged(const CloudSnapshot& snap) {
  applying_cloud_ = true;
  const bool overwrite =
      (snap.projection == CloudSnapshotProjection::kInitialLoad ||
       snap.projection == CloudSnapshotProjection::kCommittedConfig);
  const bool on_cloud =
      (!session_ ||
       session_->CurrentRoute().section == SettingsSection::kCloudSync);
  if (snap.loaded)
    cloud_loaded_once_ = true;
  ApplyCloudSnapshotToUi(*ui_, snap, locale_, overwrite,
                         /*update_shared_chrome=*/on_cloud);
  applying_cloud_ = false;
  if (snap.busy) {
    EnsureDrainTimer();
  } else {
    StopDrainTimerIfIdle();
  }
}

void SettingsBindings::HandleDictionaryChanged(
    const DictionarySnapshot& snap) {
  ApplyDictionarySnapshotToUi(*ui_, snap, locale_);
  TryApplyPendingSemanticFocus();
  if (snap.busy) {
    EnsureDrainTimer();
  } else {
    StopDrainTimerIfIdle();
  }
}

void SettingsBindings::HandleSchemasChanged(const SchemasViewState& state) {
  if (!session_ ||
      (session_->CurrentRoute().section == SettingsSection::kSchemas &&
       session_->CurrentRoute().subview == SettingsSubview::kNone)) {
    ApplySchemasStateToUi(*ui_, state, locale_, /*sync_search_input=*/false);
  }
  TryApplyPendingSemanticFocus();
  if (state.busy || state.loading || state.tools_loading) {
    EnsureDrainTimer();
  } else {
    StopDrainTimerIfIdle();
  }
}

void SettingsBindings::HandlePluginsChanged(const PluginsViewState& state) {
  applying_plugins_ = true;
  if (!session_ ||
      session_->CurrentRoute().section == SettingsSection::kPlugins) {
    ApplyPluginsStateToUi(*ui_, state, locale_, /*sync_search_input=*/false);
  }
  applying_plugins_ = false;
  TryApplyPendingSemanticFocus();
  if (state.busy || state.loading) {
    EnsureDrainTimer();
  } else {
    StopDrainTimerIfIdle();
  }
}

void SettingsBindings::HandleAppearanceChanged(
    const AppearanceViewState& state) {
  applying_appearance_ = true;
  if (state.preview_has_image &&
      state.preview_generation != last_ap_preview_gen_ &&
      state.latest_preview_result.ok) {
    slint::Image img;
    if (PresentPreviewImage(state.latest_preview_result, &img, nullptr)) {
      ui_->set_ap_preview_image(img);
      ui_->set_ap_preview_px_width(
          static_cast<int>(state.latest_preview_result.width));
      ui_->set_ap_preview_px_height(
          static_cast<int>(state.latest_preview_result.height));
      ui_->set_ap_preview_has_image(true);
      last_ap_preview_gen_ = state.preview_generation;
    }
  } else if (!state.preview_has_image) {
    ui_->set_ap_preview_has_image(false);
  }
  const bool on_ap_style =
      !session_ ||
      (session_->CurrentRoute().section == SettingsSection::kAppearance &&
       session_->CurrentRoute().subview == SettingsSubview::kNone);
  ApplyAppearanceStateToUi(*ui_, state, locale_,
                           /*update_shared_chrome=*/on_ap_style);
  applying_appearance_ = false;
  TryApplyPendingSemanticFocus();
  if (state.busy || state.loading || state.font_loading ||
      state.preview_loading) {
    EnsureDrainTimer();
  } else {
    StopDrainTimerIfIdle();
  }
}

void SettingsBindings::HandleSkinPreviewFrameUpdated(
    const SkinsViewState& state) {
  // Fast path: update only the preview image, guides, and APNG counters without
  // rebuilding asset/catalog models or decoding PNG thumbnails.
  ProjectSkinPreviewImageToUi(*ui_, state, &last_skin_preview_gen_);
  ui_->set_skin_ed_apng_animated(state.apng_animated);
  ui_->set_skin_ed_apng_playing(state.apng_playing);
  ui_->set_skin_ed_apng_frame_index(static_cast<int>(state.apng_frame_index));
  ui_->set_skin_ed_apng_frame_count(static_cast<int>(state.apng_frame_count));
  ui_->set_skin_ed_apng_frame_delay_ms(
      static_cast<int>(state.apng_frame_delay_ms));
}

void SettingsBindings::HandleSkinsChanged(const SkinsViewState& state) {
  applying_skins_ = true;
  ProjectSkinPreviewImageToUi(*ui_, state, &last_skin_preview_gen_);
  const bool on_skins =
      !session_ ||
      (session_->CurrentRoute().section == SettingsSection::kAppearance &&
       (session_->CurrentRoute().subview ==
            SettingsSubview::kAppearanceSkinsCatalog ||
        session_->CurrentRoute().subview ==
            SettingsSubview::kAppearanceSkinEditor));
  ApplySkinsStateToUi(*ui_, state, locale_,
                      /*update_shared_chrome=*/on_skins,
                      &skin_thumb_cache_);
  applying_skins_ = false;
  TryApplyPendingSemanticFocus();
  if (state.in_editor && !state.busy && !state.recovery_locked &&
      !state.conflict_reload_required && !state.drift_locked) {
    SyncApngTimer(/*force_restart=*/false);
  } else {
    StopApngTimer();
    if (session_ && !state.in_editor &&
        session_->CurrentRoute().section == SettingsSection::kAppearance &&
        session_->CurrentRoute().subview ==
            SettingsSubview::kAppearanceSkinsCatalog &&
        !state.catalog.empty()) {
      ScheduleCatalogThumbTimer();
    }
  }
  if (state.busy || state.loading) {
    EnsureDrainTimer();
  } else {
    StopDrainTimerIfIdle();
  }
}

void SettingsBindings::HandleDpiChanged(UINT dpi) {
  if (!session_)
    return;
  session_->Appearance().SetDpi(dpi);
  session_->Skins().SetDpi(dpi);
  EnsureDrainTimer();
}

void SettingsBindings::HandleWindowVisibilityChanged(bool visible) {
  window_visible_ = visible;
  if (!visible && session_) {
    session_->Skins().PauseApng();
    StopApngTimer();
  }
}

void SettingsBindings::HandleDropHoverChanged(
    bool active,
    const std::filesystem::path& path) {
  if (session_) {
    session_->Skins().SetDropHoverState(active, path);
  }
}

void SettingsBindings::HandleExternalFileDropped(
    const std::filesystem::path& path) {
  if (!session_ || path.empty())
    return;
  if (session_->Skins().ImportFromFile(path)) {
    EnsureDrainTimer();
  }
}

void SettingsBindings::RefreshCheckerboardTheme() {
  const bool dark = ui_->global<Theme>().get_dark_mode();
  ui_->set_checkerboard_image(MakeCheckerboardTileImage(dark));
}

void SettingsBindings::GetThumbnailCacheSizesForTest(
    size_t* catalog_entries,
    size_t* asset_entries) const {
  if (catalog_entries)
    *catalog_entries = skin_thumb_cache_.catalog.size();
  if (asset_entries)
    *asset_entries = skin_thumb_cache_.assets.size();
}

void SettingsBindings::SyncApngTimer(bool force_restart) {
  if (!session_ || !window_visible_ ||
      session_->CurrentRoute().section != SettingsSection::kAppearance ||
      session_->CurrentRoute().subview !=
          SettingsSubview::kAppearanceSkinEditor ||
      ui_->get_close_modal_visible()) {
    StopApngTimer();
    return;
  }
  const auto& st = session_->Skins().State();
  if (!st.apng_animated || !st.apng_playing || st.busy ||
      st.recovery_locked || st.conflict_reload_required || st.drift_locked) {
    StopApngTimer();
    return;
  }
  if (!force_restart && apng_timer_.running()) {
    return;
  }
  const uint32_t raw_delay =
      st.apng_next_delay_ms > 0 ? st.apng_next_delay_ms : st.apng_frame_delay_ms;
  const uint32_t delay_ms = std::clamp<uint32_t>(raw_delay, 1u, 60000u);
  last_apng_timer_delay_ms_ = delay_ms;
  apng_timer_.start(
      slint::TimerMode::SingleShot, std::chrono::milliseconds(delay_ms),
      [this]() {
        if (!session_ || !window_visible_)
          return;
        const uint64_t now_ms = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch())
                .count());
        uint32_t next_delay = 0;
        session_->Skins().AdvanceApng(now_ms, &next_delay);
        if (session_->Skins().State().apng_playing) {
          SyncApngTimer(/*force_restart=*/true);
        } else {
          StopApngTimer();
        }
      });
}

void SettingsBindings::StopApngTimer() {
  apng_timer_.stop();
  last_apng_timer_delay_ms_ = 0;
}

void SettingsBindings::ScheduleCatalogThumbTimer() {
  if (thumb_timer_.running() || !session_)
    return;
  thumb_timer_.start(
      slint::TimerMode::SingleShot, std::chrono::milliseconds(16),
      [this]() {
        if (!session_)
          return;
        if (session_->CurrentRoute().section != SettingsSection::kAppearance ||
            session_->CurrentRoute().subview !=
                SettingsSubview::kAppearanceSkinsCatalog) {
          return;
        }
        if (session_->Skins().RenderNextCatalogThumbnail()) {
          ScheduleCatalogThumbTimer();
        }
      });
}

void SettingsBindings::StopCatalogThumbTimer() {
  thumb_timer_.stop();
}

void SettingsBindings::HandleGeneralChanged(const GeneralViewState& state) {
  applying_general_ = true;
  const bool on_general_common =
      !session_ ||
      (session_->CurrentRoute().section == SettingsSection::kGeneral &&
       session_->CurrentRoute().subview == SettingsSubview::kNone);
  const bool on_general_adv =
      session_ &&
      session_->CurrentRoute().section == SettingsSection::kGeneral &&
      session_->CurrentRoute().subview == SettingsSubview::kGeneralAdvanced;

  std::string rows_key =
      state.active_group + "|" + state.search_query + "|";
  rows_key += std::to_string(state.filtered_indices.size());
  for (size_t idx : state.filtered_indices) {
    if (idx < state.catalog.size()) {
      rows_key += ",";
      rows_key += state.catalog[idx].id;
    }
  }
  const bool force_rebuild =
      (rows_key != last_gen_rows_key_) ||
      (state.sync_generation != last_gen_sync_gen_);
  last_gen_rows_key_ = std::move(rows_key);
  last_gen_sync_gen_ = state.sync_generation;

  // Always project data properties even from background tabs; gate only shared
  // Band 4 Footer status on active section/subview.
  ApplyGeneralStateToUi(*ui_, state, locale_,
                        /*update_shared_chrome=*/(on_general_common ||
                                                  on_general_adv),
                        /*for_advanced=*/on_general_adv,
                        /*force_rebuild_rows=*/force_rebuild,
                        &adv_target_options_);
  applying_general_ = false;
  TryApplyPendingSemanticFocus();
  if (state.busy || state.loading || state.adv_loading ||
      state.adv_validating) {
    EnsureDrainTimer();
  } else {
    StopDrainTimerIfIdle();
  }
}

void SettingsBindings::HandleImportChanged(const ImportViewState& state) {
  applying_import_ = true;
  const bool on_import =
      !session_ || session_->CurrentRoute().section == SettingsSection::kImport;
  ApplyImportStateToUi(*ui_, state, locale_,
                       /*update_shared_chrome=*/on_import);
  applying_import_ = false;
  if (state.busy || state.loading ||
      (session_ && session_->Import().HasPendingProgress())) {
    EnsureDrainTimer();
  } else {
    StopDrainTimerIfIdle();
  }
}

void SettingsBindings::HandleDirtyChanged(
    const std::set<SettingsSection>& dirty) {
  ApplyDirtyStateToUi(*ui_, dirty, locale_);
}

void SettingsBindings::HandleOperationChanged(const SessionOperationState& op) {
  ui_->set_global_busy(op.busy || op.close_pending);
  ui_->set_close_modal_visible(op.close_modal_open);
  if (op.close_modal_open) {
    if (session_) {
      session_->Skins().PauseApng();
    }
    StopApngTimer();
  }
  if (op.busy || op.close_pending) {
    EnsureDrainTimer();
  } else {
    StopDrainTimerIfIdle();
  }
}

void SettingsBindings::DrainAndSyncTimer() {
  if (!session_)
    return;
  session_->DrainCompletions();
  StopDrainTimerIfIdle();
}

void SettingsBindings::EnsureDrainTimer() {
  if (!drain_timer_.running()) {
    drain_timer_.start(
        slint::TimerMode::Repeated, std::chrono::milliseconds(100),
        [this]() { DrainAndSyncTimer(); });
  }
}

void SettingsBindings::StopDrainTimerIfIdle() {
  if (session_ && !session_->HasPendingWork()) {
    drain_timer_.stop();
  }
}

CloudDraft SettingsBindings::ReadCloudDraftFromUi() const {
  CloudDraft draft;
  draft.backend = IndexToBackend(ui_->get_cloud_backend_index());
  draft.local_dir = Utf8ToWide(std::string(ui_->get_cloud_local_dir()));
  draft.endpoint = std::string(ui_->get_cloud_endpoint());
  draft.bucket = std::string(ui_->get_cloud_bucket());
  draft.prefix = std::string(ui_->get_cloud_prefix());
  draft.access_key = std::string(ui_->get_cloud_access_key());
  draft.secret_key = std::string(ui_->get_cloud_secret_key());
  draft.dav_url = std::string(ui_->get_cloud_dav_url());
  draft.dav_username = std::string(ui_->get_cloud_dav_username());
  draft.dav_password = std::string(ui_->get_cloud_dav_password());
  draft.worker_url = std::string(ui_->get_cloud_worker_url());
  draft.worker_token = std::string(ui_->get_cloud_worker_token());
  int minutes = 0;
  if (!ParseIntervalStrict(std::string(ui_->get_cloud_interval_text()),
                           &minutes)) {
    minutes = -1;
  }
  draft.interval_minutes = minutes;
  draft.sync_on_startup = ui_->get_cloud_sync_on_startup();
  return draft;
}

CloudSecretInput SettingsBindings::ReadCloudSecretFromUi() const {
  CloudSecretInput s;
  s.password = std::string(ui_->get_cloud_password());
  s.confirm_password = std::string(ui_->get_cloud_password_confirm());
  return s;
}

void SettingsBindings::ClearCloudSecretsInUi() {
  auto ak = ui_->get_cloud_access_key();
  auto sk = ui_->get_cloud_secret_key();
  auto dp = ui_->get_cloud_dav_password();
  auto wt = ui_->get_cloud_worker_token();
  WipeSlintSharedString(&ak);
  WipeSlintSharedString(&sk);
  WipeSlintSharedString(&dp);
  WipeSlintSharedString(&wt);
  ui_->set_cloud_access_key("");
  ui_->set_cloud_secret_key("");
  ui_->set_cloud_dav_password("");
  ui_->set_cloud_worker_token("");
}

void SettingsBindings::ClearCloudPasswordsInUi() {
  auto p = ui_->get_cloud_password();
  auto c = ui_->get_cloud_password_confirm();
  WipeSlintSharedString(&p);
  WipeSlintSharedString(&c);
  ui_->set_cloud_password("");
  ui_->set_cloud_password_confirm("");
}

}  // namespace hare
