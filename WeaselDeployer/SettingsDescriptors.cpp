// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#include "SettingsDescriptors.h"

#include "ConfigurationPanel.h"
#include "../RimeWithWeasel/SkinYaml.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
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

struct ScopedRimeIter {
  RimeApi* rime = nullptr;
  RimeConfigIterator iter = {nullptr};
  bool active = false;
  ~ScopedRimeIter() {
    if (active && rime && RIME_PROVIDED(rime, config_end)) {
      rime->config_end(&iter);
    }
  }
};

bool ParseStrictInt32(std::string_view text, int* out) {
  if (!out || text.empty() || text.size() > 11u)
    return false;
  size_t i = 0;
  bool neg = false;
  if (text[0] == '-') {
    neg = true;
    i = 1;
    if (i == text.size())
      return false;
  } else if (text[0] == '+') {
    i = 1;
    if (i == text.size())
      return false;
  }
  int64_t val = 0;
  for (; i < text.size(); ++i) {
    const char c = text[i];
    if (c < '0' || c > '9')
      return false;
    val = val * 10 + (c - '0');
    if (val > 2147483648LL)
      return false;
  }
  if (neg)
    val = -val;
  if (val < -2147483648LL || val > 2147483647LL)
    return false;
  *out = static_cast<int>(val);
  return true;
}

bool ValidateUtf8NoControl(std::string_view text,
                           size_t min_codepoints,
                           size_t max_codepoints) {
  for (unsigned char c : text) {
    if (c < 0x20u || c == 0x7Fu)
      return false;
  }
  if (text.empty()) {
    return min_codepoints == 0;
  }
  const int wlen = ::MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
      static_cast<int>(text.size()), nullptr, 0);
  if (wlen <= 0)
    return false;
  // Count UTF-16 code units as bounded proxy (each BMP char = 1, surrogate = 2)
  const size_t len = static_cast<size_t>(wlen);
  return len >= min_codepoints && len <= max_codepoints;
}

std::wstring ToLowerUnicodeW(const std::wstring& s) {
  if (s.empty())
    return {};
  const int needed = ::LCMapStringEx(
      LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, s.data(),
      static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr, 0);
  if (needed <= 0) {
    std::wstring out = s;
    for (wchar_t& ch : out) {
      if (ch >= L'A' && ch <= L'Z')
        ch = static_cast<wchar_t>(ch - L'A' + L'a');
    }
    return out;
  }
  std::wstring out(static_cast<size_t>(needed), L'\0');
  ::LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, s.data(),
                  static_cast<int>(s.size()), &out[0], needed, nullptr, nullptr,
                  0);
  return out;
}

std::wstring TrimW(const std::wstring& s) {
  size_t a = 0;
  while (a < s.size() && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' ||
                          s[a] == L'\n')) {
    ++a;
  }
  size_t b = s.size();
  while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' ||
                   s[b - 1] == L'\n')) {
    --b;
  }
  return s.substr(a, b - a);
}

bool IsValidAsciiDescriptorId(std::string_view id) {
  if (id.empty() || id.size() > 64u)
    return false;
  for (unsigned char c : id) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
    if (!ok)
      return false;
  }
  return true;
}

bool IsProtectedContributedRoot(std::string_view seg) {
  return seg == "engine" || seg == "switches" || seg == "schema" ||
         seg == "schema_list" || seg == "patch" || seg == "style" ||
         seg == "preset_color_schemes" || seg == "hare_symbols" ||
         seg == "hare_stage9" || seg == "hare_shortcuts" ||
         seg == "cloud_sync" || seg == "CloudSync" || seg == "switcher" ||
         seg == "app_options";
}

bool IsProtectedContributedShortcutPath(std::string_view path) {
  if (path == "key_binder/bindings" || path == "key_binder/import_preset" ||
      path == "menu/alternative_select_keys" || path == "menu/page_size" ||
      path == "editor/bindings" || path == "chord_composer/bindings" ||
      path == "ascii_composer/switch_key" ||
      path == "ascii_composer/bindings" ||
      path == "ascii_composer/good_old_caps_lock" ||
      path == "ascii_composer/inline_uppercase" ||
      path == "ascii_composer/inline_keypad") {
    return true;
  }
  if (path.rfind("ascii_composer/switch_key/", 0) == 0 ||
      path.rfind("ascii_composer/bindings/", 0) == 0 ||
      path.rfind("editor/bindings/", 0) == 0 ||
      path.rfind("chord_composer/bindings/", 0) == 0 ||
      path.rfind("selector/", 0) == 0 ||
      path.rfind("navigator/", 0) == 0) {
    return true;
  }
  return false;
}

bool IsSafeContributedSchemaPath(std::string_view path,
                                 std::string* out_reason) {
  if (path.empty() || path.size() > 160u) {
    if (out_reason)
      *out_reason = "Path is empty or exceeds 160 bytes";
    return false;
  }
  if (path.front() == '/' || path.back() == '/') {
    if (out_reason)
      *out_reason = "Path must not start or end with '/'";
    return false;
  }
  for (unsigned char c : path) {
    if (c == '@' || c == '+' || c == '=' || c == ':' || c == '\\' ||
        c < 0x20u || c >= 0x7Fu) {
      if (out_reason)
        *out_reason = "Path contains forbidden character";
      return false;
    }
  }

  size_t pos = 0;
  size_t seg_count = 0;
  while (pos <= path.size()) {
    const size_t slash = path.find('/', pos);
    const std::string_view seg =
        (slash == std::string_view::npos)
            ? path.substr(pos)
            : path.substr(pos, slash - pos);
    if (seg.empty()) {
      if (out_reason)
        *out_reason = "Path contains empty segment";
      return false;
    }
    if (seg == "." || seg == ".." || seg.size() >= 2u && seg.substr(0, 2) == "__") {
      if (out_reason)
        *out_reason = "Path contains traversal or Rime directive segment";
      return false;
    }
    for (unsigned char c : seg) {
      const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '_' || c == '-';
      if (!ok) {
        if (out_reason)
          *out_reason = "Path segment must be ASCII identifier characters";
        return false;
      }
    }
    if (seg_count == 0 && IsProtectedContributedRoot(seg)) {
      if (out_reason)
        *out_reason = "Path targets a protected native configuration section";
      return false;
    }
    ++seg_count;
    if (seg_count > 8u) {
      if (out_reason)
        *out_reason = "Path exceeds maximum 8 segments";
      return false;
    }
    if (slash == std::string_view::npos)
      break;
    pos = slash + 1u;
  }
  if (seg_count >= 1u && IsProtectedContributedShortcutPath(path)) {
    if (out_reason)
      *out_reason = "Path targets a protected Shortcuts configuration path";
    return false;
  }
  return seg_count >= 1u;
}

bool ReadSafeBoundedFile(const std::filesystem::path& path,
                         size_t max_bytes,
                         bool* out_exists,
                         std::string* out_bytes,
                         std::string* out_error) {
  if (out_exists)
    *out_exists = false;
  if (out_bytes)
    out_bytes->clear();
  if (out_error)
    out_error->clear();

  const DWORD attrs = ::GetFileAttributesW(path.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES) {
    const DWORD err = ::GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
      return true;  // Absent cleanly
    }
    if (out_error)
      *out_error = "Failed to stat descriptor file";
    return false;
  }
  if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
      (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    if (out_exists)
      *out_exists = true;
    if (out_error)
      *out_error = "Descriptor path is a directory or reparse point";
    return false;
  }

  HANDLE h = ::CreateFileW(
      path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
      nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    if (out_exists)
      *out_exists = true;
    if (out_error)
      *out_error = "Failed to open descriptor file";
    return false;
  }
  struct HGuard {
    HANDLE handle;
    ~HGuard() { ::CloseHandle(handle); }
  } guard{h};

  BY_HANDLE_FILE_INFORMATION info{};
  if (!::GetFileInformationByHandle(h, &info) ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
    if (out_exists)
      *out_exists = true;
    if (out_error)
      *out_error = "Descriptor file failed reparse check";
    return false;
  }
  if (out_exists)
    *out_exists = true;

  const uint64_t fsize =
      (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
  if (fsize > max_bytes) {
    if (out_error)
      *out_error = "Descriptor file exceeds 64 KiB limit";
    return false;
  }

  std::string data(static_cast<size_t>(fsize), '\0');
  size_t total = 0;
  while (total < data.size()) {
    DWORD got = 0;
    const DWORD to_read = static_cast<DWORD>(data.size() - total);
    if (!::ReadFile(h, &data[total], to_read, &got, nullptr) || got == 0) {
      if (out_error)
        *out_error = "Failed reading descriptor file";
      return false;
    }
    total += got;
  }
  if (out_bytes)
    *out_bytes = std::move(data);
  return true;
}

bool CheckEffectiveSchemaScalarCompatible(RimeApi* rime,
                                          RimeConfig* schema_config,
                                          const SettingDescriptor& desc,
                                          std::string* out_current_val) {
  if (out_current_val)
    out_current_val->clear();
  if (!rime || !schema_config)
    return true;  // Pure parser unit test without RimeConfig

  if (desc.type == DescriptorValueType::kBool) {
    Bool b = False;
    if (!RIME_PROVIDED(rime, config_get_bool) ||
        !rime->config_get_bool(schema_config, desc.path.c_str(), &b)) {
      return false;
    }
    if (out_current_val)
      *out_current_val = b ? "true" : "false";
    return true;
  }
  if (desc.type == DescriptorValueType::kInt) {
    int iv = 0;
    if (!RIME_PROVIDED(rime, config_get_int) ||
        !rime->config_get_int(schema_config, desc.path.c_str(), &iv)) {
      return false;
    }
    if (out_current_val)
      *out_current_val = std::to_string(iv);
    return true;
  }
  if (desc.type == DescriptorValueType::kEnum ||
      desc.type == DescriptorValueType::kString) {
    char buf[1024] = {};
    if (!RIME_PROVIDED(rime, config_get_string) ||
        !rime->config_get_string(schema_config, desc.path.c_str(), buf,
                                 sizeof(buf) - 1)) {
      return false;
    }
    if (out_current_val)
      *out_current_val = buf;
    return true;
  }
  return false;
}

void InspectCustomPatchKeys(std::string_view custom_yaml_utf8,
                            ConfigTargetKind kind,
                            std::set<std::string>* out_keys,
                            bool* out_unsupported) {
  if (out_keys)
    out_keys->clear();
  if (out_unsupported)
    *out_unsupported = false;
  if (custom_yaml_utf8.empty())
    return;

  const auto v = ValidateCustomYaml(custom_yaml_utf8, kind, nullptr);
  if (!v.ok) {
    if (out_unsupported)
      *out_unsupported = true;
    return;
  }

  weasel::SkinYamlLimits limits;
  limits.max_bytes = kCustomYamlMaxBytes;
  limits.max_depth = kCustomYamlMaxDepth;
  limits.max_scalars = kCustomYamlMaxScalars;
  weasel::SkinYamlNode root;
  weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
  std::string err;
  if (!weasel::ParseSkinYamlDocument(std::string(custom_yaml_utf8), limits,
                                     &root, &yerr, &err)) {
    if (out_unsupported)
      *out_unsupported = true;
    return;
  }
  if (root.kind != weasel::SkinYamlNode::Kind::kMapping)
    return;
  const auto* patch = root.Find("patch");
  if (!patch || patch->kind != weasel::SkinYamlNode::Kind::kMapping)
    return;

  // Flatten direct slash keys and up to 3-level nested mapping keys.
  for (const auto& e : patch->map) {
    if (e.second.kind == weasel::SkinYamlNode::Kind::kMapping) {
      for (const auto& sub : e.second.map) {
        if (sub.second.kind == weasel::SkinYamlNode::Kind::kMapping) {
          for (const auto& sub2 : sub.second.map) {
            if (out_keys)
              out_keys->insert(e.first + "/" + sub.first + "/" + sub2.first);
          }
        } else {
          if (out_keys)
            out_keys->insert(e.first + "/" + sub.first);
        }
      }
    } else {
      if (out_keys)
        out_keys->insert(e.first);
    }
  }
}

std::vector<SettingDescriptor> BuildBuiltinEditableDescriptors() {
  std::vector<SettingDescriptor> list;
  const ConfigTarget weasel_t{ConfigTargetKind::kWeasel, ""};
  const ConfigTarget default_t{ConfigTargetKind::kDefault, ""};

  auto add_bool = [&](std::string id, ConfigTarget target, std::string path,
                      std::string label, std::string help, std::string group,
                      std::vector<std::string> kw) {
    SettingDescriptor d;
    d.id = std::move(id);
    d.source = DescriptorSource::kBuiltin;
    d.target = std::move(target);
    d.path = std::move(path);
    d.type = DescriptorValueType::kBool;
    d.label = std::move(label);
    d.help = std::move(help);
    d.group = std::move(group);
    d.keywords = std::move(kw);
    d.owner = "general";
    list.push_back(std::move(d));
  };

  auto add_int = [&](std::string id, ConfigTarget target, std::string path,
                     int lo, int hi, std::string label, std::string help,
                     std::string group, std::vector<std::string> kw) {
    SettingDescriptor d;
    d.id = std::move(id);
    d.source = DescriptorSource::kBuiltin;
    d.target = std::move(target);
    d.path = std::move(path);
    d.type = DescriptorValueType::kInt;
    d.min_int = lo;
    d.max_int = hi;
    d.label = std::move(label);
    d.help = std::move(help);
    d.group = std::move(group);
    d.keywords = std::move(kw);
    d.owner = "general";
    list.push_back(std::move(d));
  };

  auto add_enum = [&](std::string id, ConfigTarget target, std::string path,
                      std::vector<std::string> choices,
                      std::vector<std::string> choice_labels, std::string label,
                      std::string help, std::string group,
                      std::vector<std::string> kw) {
    SettingDescriptor d;
    d.id = std::move(id);
    d.source = DescriptorSource::kBuiltin;
    d.target = std::move(target);
    d.path = std::move(path);
    d.type = DescriptorValueType::kEnum;
    d.choices = std::move(choices);
    d.choice_labels = std::move(choice_labels);
    d.label = std::move(label);
    d.help = std::move(help);
    d.group = std::move(group);
    d.keywords = std::move(kw);
    d.owner = "general";
    list.push_back(std::move(d));
  };

  auto add_str = [&](std::string id, ConfigTarget target, std::string path,
                     size_t max_len, std::string label, std::string help,
                     std::string group, std::vector<std::string> kw) {
    SettingDescriptor d;
    d.id = std::move(id);
    d.source = DescriptorSource::kBuiltin;
    d.target = std::move(target);
    d.path = std::move(path);
    d.type = DescriptorValueType::kString;
    d.max_length = max_len;
    d.label = std::move(label);
    d.help = std::move(help);
    d.group = std::move(group);
    d.keywords = std::move(kw);
    d.owner = "general";
    list.push_back(std::move(d));
  };

  // --- Weasel built-in settings (SPEC-STAGE9 §10.2) ---
  add_bool("weasel.global_ascii", weasel_t, "global_ascii", "全局中英文状态",
           "在所有应用窗口之间共享中英文切换状态，而不是按应用独立记忆。",
           "行为与热键", {"中英文", "英文", "ascii", "全局"});
  add_bool("weasel.show_notifications", weasel_t, "show_notifications",
           "显示状态提示", "切换中英文、简繁或方案时在光标旁弹出状态提示气泡。",
           "状态与提示", {"通知", "提示", "气泡", "状态"});
  add_int("weasel.show_notifications_time", weasel_t, "show_notifications_time",
          0, 10000, "提示显示时长",
          "状态提示气泡的停留时长（毫秒，0–10000）。", "状态与提示",
          {"通知", "时长", "毫秒", "提示"});
  add_bool("weasel.display_tray_icon", weasel_t, "style/display_tray_icon",
           "显示托盘图标", "在 Windows 通知区域显示紫毫输入法状态图标。",
           "状态与提示", {"托盘", "图标", "任务栏"});
  add_bool("weasel.ascii_tip_follow_cursor", weasel_t,
           "style/ascii_tip_follow_cursor", "英文提示跟随光标",
           "中英文切换提示跟随文本输入光标，而非固定在屏幕角落。", "状态与提示",
           {"英文", "光标", "提示", "跟随"});
  add_bool("weasel.enhanced_position", weasel_t, "style/enhanced_position",
           "增强候选窗定位",
           "在部分不汇报精确光标位置的应用中启用增强候选窗跟随定位。",
           "渲染与交互", {"定位", "跟随", "候选窗", "光标"});
  add_bool("weasel.click_to_capture", weasel_t, "style/click_to_capture",
           "点击截屏", "允许点击候选窗将候选图像复制到剪贴板。", "渲染与交互",
           {"截屏", "截图", "剪贴板"});
  add_int("weasel.candidate_abbreviate_length", weasel_t,
          "style/candidate_abbreviate_length", 0, 128, "候选缩写长度",
          "超长候选词截断显示的最大字符数（0 表示不缩写）。", "渲染与交互",
          {"候选", "缩写", "截断", "长度"});
  add_enum("weasel.preedit_type", weasel_t, "style/preedit_type",
           {"composition", "preview", "preview_all"},
           {"编码 (composition)", "预览 (preview)", "预览全部 (preview_all)"},
           "编码显示方式", "控制候选窗顶部或行内编码区展示原始编码或首选预览。",
           "渲染与交互", {"编码", "预览", "行内", "候选"});
  add_enum("weasel.hover_type", weasel_t, "style/hover_type",
           {"none", "semi_hilite", "hilite"},
           {"无 (none)", "半高亮 (semi_hilite)", "高亮 (hilite)"}, "悬停效果",
           "鼠标移到候选词上时的高亮反馈样式。", "渲染与交互",
           {"悬停", "鼠标", "高亮", "候选"});
  add_enum("weasel.antialias_mode", weasel_t, "style/antialias_mode",
           {"default", "cleartype", "grayscale", "aliased", "force_dword"},
           {"默认 (default)", "ClearType", "灰度 (grayscale)",
            "无抗锯齿 (aliased)", "强制 DWORD 对齐 (force_dword)"},
           "字体渲染", "控制 DirectWrite 渲染候选文字时的抗锯齿模式。",
           "渲染与交互", {"字体", "渲染", "抗锯齿", "ClearType", "清晰度"});
  add_str("weasel.mark_text", weasel_t, "style/mark_text", 32u, "高亮标记文本",
          "显示在当前选中候选词左侧的装饰标记字符（最多 32 字）。",
          "渲染与交互", {"标记", "高亮", "候选", "装饰"});

  // --- Default built-in settings (SPEC-STAGE9 §10.2) ---
  add_str("default.switcher_caption", default_t, "switcher/caption", 64u,
          "方案菜单标题", "按下方案选单快捷键后显示的标题文字。", "行为与热键",
          {"方案", "菜单", "标题", "switcher"});
  add_bool("default.fold_options", default_t, "switcher/fold_options",
           "折叠方案开关", "在方案选单中将所有开关选项折叠到单行显示。",
           "行为与热键", {"方案", "开关", "折叠", "菜单"});
  add_bool("default.abbreviate_options", default_t,
           "switcher/abbreviate_options", "简写开关名称",
           "在折叠后的方案选单中使用开关简写（abbrev）。", "行为与热键",
           {"简写", "开关", "菜单"});
  add_str("default.option_list_separator", default_t,
          "switcher/option_list_separator", 16u, "开关分隔符",
          "方案选单中多个折叠开关之间的分隔符号。", "行为与热键",
          {"分隔符", "开关", "菜单"});
  add_bool("default.fix_schema_list_order", default_t,
           "switcher/fix_schema_list_order", "固定方案顺序",
           "始终按配置顺序展示方案选单，而不将最近使用的方案置顶。",
           "行为与热键", {"方案", "顺序", "固定"});

  return list;
}

std::vector<SettingDescriptor> BuildSpecializedNavDescriptors() {
  std::vector<SettingDescriptor> list;
  auto add_nav = [&](std::string id, ConfigTarget target, std::string path,
                     std::string label, std::string help, std::string group,
                     std::string owner, std::string subtab,
                     std::string focus_item, std::vector<std::string> kw) {
    SettingDescriptor d;
    d.id = std::move(id);
    d.source = DescriptorSource::kSpecialized;
    d.target = std::move(target);
    d.path = std::move(path);
    d.type = DescriptorValueType::kAction;
    d.label = std::move(label);
    d.help = std::move(help);
    d.group = std::move(group);
    d.owner = std::move(owner);
    d.focus_subtab = std::move(subtab);
    d.focus_item = std::move(focus_item);
    d.keywords = std::move(kw);
    d.writable = false;
    list.push_back(std::move(d));
  };

  const ConfigTarget weasel_t{ConfigTargetKind::kWeasel, ""};
  const ConfigTarget default_t{ConfigTargetKind::kDefault, ""};

  add_nav("nav.appearance.font_point", weasel_t, "style/font_point",
          "候选字号与字体",
          "在「外观 · 样式与字体」中调整候选字体族、字号及复合字体表达式。",
          "外观与皮肤", "appearance", "style", "ap-font-point",
          {"字号", "字体", "候选", "字号大小", "font_point", "font_face"});
  add_nav("nav.appearance.label_font_point", weasel_t, "style/label_font_point",
          "序号字号（0 为隐藏）",
          "在「外观 · 样式与字体」中调整序号字体与字号，设为 0 可隐藏序号。",
          "外观与皮肤", "appearance", "style", "ap-label-font-point",
          {"字号", "序号", "label_font_point"});
  add_nav("nav.appearance.comment_font_point", weasel_t,
          "style/comment_font_point", "注释字号（0 为隐藏）",
          "在「外观 · 样式与字体」中调整注释字体与字号，设为 0 可隐藏注释。",
          "外观与皮肤", "appearance", "style", "ap-comment-font-point",
          {"字号", "注释", "comment_font_point"});
  add_nav("nav.appearance.schemes", weasel_t, "style/color_scheme",
          "亮色与暗色配色方案",
          "在「外观 · 样式与字体」中选择预设配色并查看原生 Direct2D 预览。",
          "外观与皮肤", "appearance", "style", "ap-color-scheme",
          {"配色", "主题", "暗色", "皮肤", "color_scheme"});
  add_nav("nav.appearance.layout", weasel_t, "style/layout/type",
          "候选窗布局、圆角与间距",
          "在「外观 · 样式与字体」中设置横排/竖排、圆角、边框与候选间距。",
          "外观与皮肤", "appearance", "style", "ap-layout-type",
          {"候选", "布局", "横排", "竖排", "圆角", "边框", "间距"});
  add_nav("nav.appearance.skin", weasel_t, "style/skin", "图片皮肤",
          "在「外观 · 图片皮肤」中管理本地/内置皮肤、导入 .ssf 皮肤包与九宫格编辑。",
          "外观与皮肤", "appearance", "skin", "skin-btn-import",
          {"皮肤", "图片皮肤", "ssf", "背景", "立绘", "外观"});
  add_nav("nav.schemas.page_size", default_t, "menu/page_size",
          "每页候选数量",
          "在「方案与部署」中设置全局每页显示的候选词个数（1–10）。",
          "方案与插件", "schemas", "", "sc-page-size",
          {"候选", "候选数量", "每页", "page_size", "个数"});
  add_nav("nav.schemas.order", default_t, "schema_list",
          "已启用输入方案与顺序",
          "在「方案与部署」中启用、停用输入方案并调整排序或触发重新部署。",
          "方案与插件", "schemas", "", "sc-enabled-list",
          {"方案", "输入法", "排序", "重新部署"});
  add_nav("nav.schemas.dict", default_t, "user_dictionary",
          "用户词典管理",
          "在当前窗口内备份、恢复、导出或导入 Rime 用户词典快照，保留未保存设置草稿。",
          "方案与插件", "schemas", "dict", "dict-list",
          {"词典", "用户词库", "快照", "备份", "恢复", "导入", "导出",
           "userdb", "dict", "dictionary", "backup", "restore"});
  add_nav("nav.schemas.hotkeys", default_t, "switcher/hotkeys",
          "方案切换快捷键",
          "在「快捷键 · 选单与内置」中捕获与编辑全局方案选单快捷键（如 Control+grave、F4）。",
          "行为与热键", "shortcuts", "features", "sc-hk-input",
          {"热键", "快捷键", "快捷鍵", "F4", "hotkeys", "switcher", "Control+grave"});
  add_nav("weasel.paging_on_scroll", weasel_t, "style/paging_on_scroll",
          "滚轮翻页",
          "在「快捷键 · 候选与翻页」中控制鼠标滚轮切换整页候选或逐项高亮。",
          "行为与热键", "shortcuts", "candidates", "hk-wheel",
          {"滚轮", "滾輪", "翻页", "翻頁", "scroll", "wheel", "paging_on_scroll"});
  add_nav("default.good_old_caps_lock", default_t,
          "ascii_composer/good_old_caps_lock", "传统大写锁定行为",
          "在「快捷键 · 中英切换」中控制 Caps Lock 大写锁定行为。",
          "行为与热键", "shortcuts", "ascii", "hk-ascii-good_old_caps_lock",
          {"Caps Lock", "大写", "大寫", "good_old_caps_lock", "ascii_composer"});
  add_nav("default.shift_l", default_t, "ascii_composer/switch_key/Shift_L",
          "左 Shift 行为",
          "在「快捷键 · 中英切换」中配置短按左 Shift 键的中英文切换行为。",
          "行为与热键", "shortcuts", "ascii", "hk-ascii-Shift_L",
          {"Shift", "Shift_L", "左Shift", "中英文", "中英切換", "切换", "ascii_composer"});
  add_nav("default.shift_r", default_t, "ascii_composer/switch_key/Shift_R",
          "右 Shift 行为",
          "在「快捷键 · 中英切换」中配置短按右 Shift 键的中英文切换行为。",
          "行为与热键", "shortcuts", "ascii", "hk-ascii-Shift_R",
          {"Shift", "Shift_R", "右Shift", "中英文", "中英切換", "切换", "ascii_composer"});
  add_nav("default.control_l", default_t, "ascii_composer/switch_key/Control_L",
          "左 Ctrl 行为",
          "在「快捷键 · 中英切换」中配置短按左 Ctrl 键的中英文切换行为。",
          "行为与热键", "shortcuts", "ascii", "hk-ascii-Control_L",
          {"Ctrl", "Control_L", "左Ctrl", "中英文", "中英切換", "ascii_composer"});
  add_nav("default.control_r", default_t, "ascii_composer/switch_key/Control_R",
          "右 Ctrl 行为",
          "在「快捷键 · 中英切换」中配置短按右 Ctrl 键的中英文切换行为。",
          "行为与热键", "shortcuts", "ascii", "hk-ascii-Control_R",
          {"Ctrl", "Control_R", "右Ctrl", "中英文", "中英切換", "ascii_composer"});
  add_nav("default.caps_lock", default_t, "ascii_composer/switch_key/Caps_Lock",
          "Caps Lock 行为",
          "在「快捷键 · 中英切换」中配置短按 Caps Lock 键的处理方式。",
          "行为与热键", "shortcuts", "ascii", "hk-ascii-Caps_Lock",
          {"Caps Lock", "大写", "大寫", "切换", "ascii_composer"});
  add_nav("nav.shortcuts.punct", default_t, "key_binder/bindings (ascii_punct)",
          "中英文标点切换",
          "在「快捷键 · 模式与开关」中配置中英文标点快捷键（如 Control+period、Control+Shift+3）。",
          "行为与热键", "shortcuts", "modes", "hk-ascii-punct",
          {"标点", "標點", "ascii_punct", "punctuation", "Control+period", "Ctrl+."});
  add_nav("nav.shortcuts.paging", default_t, "key_binder/bindings (Page_Up/Page_Down)",
          "候选翻页按键预设",
          "在「快捷键 · 候选与翻页」中配置 - / =、[ / ]、, / .、Tab 翻页与自定义翻页键。",
          "行为与热键", "shortcuts", "candidates", "hk-paging",
          {"翻页", "翻頁", "paging", "Page_Up", "Page_Down", "minus", "equal", "comma", "period"});
  add_nav("nav.shortcuts.rotate_tab", default_t, "selector/*/bindings",
          "Tab 轮换候选词",
          "在「快捷键 · 候选与翻页」中配置四套候选窗布局的 Tab 轮换候选与选择器映射。",
          "行为与热键", "shortcuts", "candidates", "hk-rotate-tab",
          {"Tab", "轮换", "輪換", "rotate", "selector", "previous_candidate", "next_candidate"});
  add_nav("nav.shortcuts.select_keys", default_t, "menu/alternative_select_keys",
          "自定义选词键",
          "在「快捷键 · 候选与翻页」中设置候选选词字符序列并查看候选标签覆盖。",
          "行为与热键", "shortcuts", "candidates", "hk-select-keys",
          {"选词键", "選詞鍵", "alternative_select_keys", "select keys"});
  add_nav("nav.shortcuts.symbol_expand", default_t, "hare_symbols/expand_key",
          "展开符号快捷键",
          "在「快捷键 · 选单与内置」中配置已启用符号候选功能的展开键（F6–F9）。",
          "行为与热键", "shortcuts", "features", "hk-symbol-expand",
          {"符号", "符號", "展开", "展開", "expand_key", "F6", "F7", "F8", "F9", "hare_symbols"});
  add_nav("nav.shortcuts.emacs", default_t, "key_binder/bindings (emacs_editing)",
          "Emacs 风格编辑",
          "在「快捷键 · 编辑与导航」中启用或停用 Emacs 风格光标与编辑快捷键预设。",
          "行为与热键", "shortcuts", "editing", "hk-emacs",
          {"Emacs", "emacs_editing", "编辑", "編輯", "Ctrl+p", "Ctrl+n"});
  add_nav("nav.shortcuts.word_tab", default_t, "key_binder/bindings (move_by_word_with_tab)",
          "Tab 按词跳转",
          "在「快捷键 · 编辑与导航」中配置 Tab / Shift+Tab 按词或音节跳转。",
          "行为与热键", "shortcuts", "editing", "hk-word-tab",
          {"按词", "按詞", "move_by_word_with_tab", "Tab", "Shift+Tab", "ISO_Left_Tab"});
  add_nav("nav.shortcuts.schema_select", default_t, "key_binder/bindings (select)",
          "快速切换方案",
          "在「快捷键 · 模式与开关」中配置 .next 或直达指定方案的快捷键。",
          "行为与热键", "shortcuts", "modes", "hk-schema-select",
          {"切换方案", "切換方案", ".next", "select", "schema switch"});
  add_nav("nav.shortcuts.rules", default_t, "key_binder/bindings",
          "全部快捷键规则",
          "在「快捷键 · 全部规则」中查看、筛选、新增或覆盖所有生效按键规则与冲突。",
          "行为与热键", "shortcuts", "rules", "hk-rule-search",
          {"规则", "規則", "key_binder", "bindings", "冲突", "衝突", "all rules"});
  add_nav("nav.plugins.symbols", default_t, "hare_symbols",
          "紫毫符号候选 (hare.symbols)",
          "在「插件与开关」中启用内置符号候选并配置展开同组符号快捷键（F6–F9）。",
          "方案与插件", "plugins", "", "plugins-symbols-enabled",
          {"符号", "符号候选", "hare.symbols", "F8", "插件"});
  add_nav("nav.general.advanced", weasel_t, "*.custom.yaml",
          "高级文本编辑 (custom.yaml)",
          "在「通用设置 · 高级文本」中直接查看与编辑 weasel/default/方案 custom.yaml，保存前自动备份。",
          "行为与热键", "general", "advanced", "adv-editor",
          {"高级", "高级文本", "YAML", "yaml", "custom", "custom.yaml", "源码",
           "直接编辑", "advanced", "editor", "raw"});

  return list;
}

void PopulateBuiltinCurrentValue(RimeApi* rime,
                                 RimeConfig* cfg,
                                 const std::set<std::string>& explicit_keys,
                                 bool target_unsupported_yaml,
                                 SettingDescriptor* desc) {
  if (!desc)
    return;
  if (explicit_keys.count(desc->path)) {
    desc->override_state = DescriptorOverrideState::kExplicit;
  } else {
    desc->override_state = DescriptorOverrideState::kInherited;
  }
  if (target_unsupported_yaml) {
    desc->writable = false;
    desc->override_state = DescriptorOverrideState::kUnsupported;
    desc->readonly_reason = "目标 custom.yaml 包含不支持自动改写的结构";
  }

  if (!rime || !cfg)
    return;

  if (desc->id == "weasel.show_notifications") {
    // Special check per SPEC-STAGE9 §10.2: show_notifications may be a list!
    Bool b = False;
    if (RIME_PROVIDED(rime, config_get_bool) &&
        rime->config_get_bool(cfg, desc->path.c_str(), &b)) {
      desc->value = b ? "true" : "false";
      return;
    }
    ScopedRimeIter list_it;
    list_it.rime = rime;
    list_it.active =
        RIME_PROVIDED(rime, config_begin_list) &&
        rime->config_begin_list(&list_it.iter, cfg, desc->path.c_str()) !=
            False;
    if (list_it.active) {
      desc->value = "[list]";
      desc->writable = false;
      desc->override_state = DescriptorOverrideState::kUnsupported;
      desc->readonly_reason =
          "当前 show_notifications 为列表配置，请前往「高级文本」编辑以保留原条目";
      return;
    }
    desc->value = "true";
    return;
  }

  if (desc->type == DescriptorValueType::kBool) {
    Bool b = False;
    if (RIME_PROVIDED(rime, config_get_bool) &&
        rime->config_get_bool(cfg, desc->path.c_str(), &b)) {
      desc->value = b ? "true" : "false";
    } else {
      desc->value = "false";
    }
  } else if (desc->type == DescriptorValueType::kInt) {
    int iv = 0;
    if (RIME_PROVIDED(rime, config_get_int) &&
        rime->config_get_int(cfg, desc->path.c_str(), &iv)) {
      desc->value = std::to_string(iv);
    } else {
      desc->value = "0";
    }
  } else if (desc->type == DescriptorValueType::kEnum ||
             desc->type == DescriptorValueType::kString) {
    char buf[512] = {};
    if (RIME_PROVIDED(rime, config_get_string) &&
        rime->config_get_string(cfg, desc->path.c_str(), buf,
                                sizeof(buf) - 1)) {
      desc->value = buf;
    } else if (!desc->choices.empty()) {
      desc->value = desc->choices.front();
    }
  }
}

}  // namespace

const char* DescriptorSourceString(DescriptorSource s) {
  switch (s) {
    case DescriptorSource::kBuiltin:
      return "builtin";
    case DescriptorSource::kSchema:
      return "schema";
    case DescriptorSource::kSwitch:
      return "switch";
    case DescriptorSource::kPlugin:
      return "plugin";
    case DescriptorSource::kSpecialized:
      return "specialized";
  }
  return "builtin";
}

const char* DescriptorValueTypeString(DescriptorValueType t) {
  switch (t) {
    case DescriptorValueType::kBool:
      return "bool";
    case DescriptorValueType::kInt:
      return "int";
    case DescriptorValueType::kEnum:
      return "enum";
    case DescriptorValueType::kString:
      return "string";
    case DescriptorValueType::kSwitch:
      return "switch";
    case DescriptorValueType::kPlugin:
      return "plugin";
    case DescriptorValueType::kAction:
      return "action";
  }
  return "string";
}

const char* DescriptorOverrideStateString(DescriptorOverrideState s) {
  switch (s) {
    case DescriptorOverrideState::kInherited:
      return "inherited";
    case DescriptorOverrideState::kExplicit:
      return "explicit";
    case DescriptorOverrideState::kManaged:
      return "managed";
    case DescriptorOverrideState::kUnsupported:
      return "unsupported";
  }
  return "inherited";
}

ContributedDescriptorParseResult ParseContributedSettingsYaml(
    std::string_view yaml_utf8,
    const std::string& expected_schema_id,
    RimeApi* rime,
    RimeConfig* schema_config) {
  ContributedDescriptorParseResult res;
  res.found = true;

  auto fail = [&](std::string diag) {
    res.ok = false;
    res.code = "descriptor_invalid";
    res.diagnostic = std::move(diag);
    res.descriptors.clear();
    return res;
  };

  if (yaml_utf8.empty() || yaml_utf8.size() > kSchemaDescriptorMaxBytes) {
    return fail("hare-settings.yaml is empty or exceeds 64 KiB limit");
  }

  weasel::SkinYamlLimits limits;
  limits.max_bytes = kSchemaDescriptorMaxBytes;
  limits.max_depth = kSchemaDescriptorMaxDepth;
  limits.max_scalars = kSchemaDescriptorMaxScalars;
  limits.reject_duplicate_keys = true;
  limits.reject_aliases = true;
  limits.reject_tags = true;
  limits.reject_merge_keys = true;
  limits.require_single_document = true;

  weasel::SkinYamlNode root;
  weasel::SkinYamlError yerr = weasel::SkinYamlError::kOk;
  std::string err_detail;
  if (!weasel::ParseSkinYamlDocument(std::string(yaml_utf8), limits, &root,
                                     &yerr, &err_detail)) {
    return fail("YAML rejected: " + err_detail);
  }
  if (root.kind != weasel::SkinYamlNode::Kind::kMapping) {
    return fail("Top-level document must be a YAML mapping");
  }

  // Strict top-level key allowlist.
  for (const auto& kv : root.map) {
    if (kv.first != "schema_version" && kv.first != "schema_id" &&
        kv.first != "settings") {
      return fail("Unknown top-level field: " + kv.first);
    }
  }

  const auto* ver_node = root.Find("schema_version");
  int ver = 0;
  if (!ver_node || ver_node->kind != weasel::SkinYamlNode::Kind::kScalar ||
      !ParseStrictInt32(ver_node->scalar, &ver) || ver != 1) {
    return fail("schema_version must be integer 1");
  }

  const auto* sid_node = root.Find("schema_id");
  if (!sid_node || sid_node->kind != weasel::SkinYamlNode::Kind::kScalar ||
      sid_node->scalar.empty() ||
      !IsAllowedConfigTarget({ConfigTargetKind::kSchema, sid_node->scalar})) {
    return fail("Missing or invalid schema_id");
  }
  if (!expected_schema_id.empty() && sid_node->scalar != expected_schema_id) {
    res.found = false;  // Validly belongs to a different schema
    res.ok = true;
    res.code = "schema_mismatch";
    return res;
  }
  const std::string effective_schema_id =
      expected_schema_id.empty() ? sid_node->scalar : expected_schema_id;

  const auto* settings_node = root.Find("settings");
  if (!settings_node ||
      settings_node->kind != weasel::SkinYamlNode::Kind::kSequence) {
    return fail("settings must be a YAML sequence");
  }
  if (settings_node->seq.size() > kSchemaDescriptorMaxItems) {
    return fail("settings exceeds maximum 32 descriptors");
  }

  static const std::set<std::string> kAllowedItemKeys = {
      "id",    "path", "type", "label",      "help", "group",
      "keywords", "min", "max", "choices", "max_length"};

  std::set<std::string> seen_ids;
  std::set<std::string> seen_paths;
  const ConfigTarget schema_target{ConfigTargetKind::kSchema,
                                   effective_schema_id};

  for (size_t i = 0; i < settings_node->seq.size(); ++i) {
    const auto& item = settings_node->seq[i];
    if (item.kind != weasel::SkinYamlNode::Kind::kMapping) {
      return fail("Setting entry must be a mapping");
    }
    for (const auto& kv : item.map) {
      if (kAllowedItemKeys.count(kv.first) == 0) {
        return fail("Unknown setting field: " + kv.first);
      }
    }

    const auto* id_n = item.Find("id");
    const auto* path_n = item.Find("path");
    const auto* type_n = item.Find("type");
    const auto* label_n = item.Find("label");
    if (!id_n || id_n->kind != weasel::SkinYamlNode::Kind::kScalar ||
        !IsValidAsciiDescriptorId(id_n->scalar)) {
      return fail("Invalid or missing descriptor id");
    }
    if (!seen_ids.insert(id_n->scalar).second) {
      return fail("Duplicate descriptor id: " + id_n->scalar);
    }

    std::string path_err;
    if (!path_n || path_n->kind != weasel::SkinYamlNode::Kind::kScalar ||
        !IsSafeContributedSchemaPath(path_n->scalar, &path_err)) {
      return fail("Unsafe descriptor path: " + path_err);
    }
    if (!seen_paths.insert(path_n->scalar).second) {
      return fail("Duplicate descriptor path: " + path_n->scalar);
    }

    if (!type_n || type_n->kind != weasel::SkinYamlNode::Kind::kScalar) {
      return fail("Missing descriptor type");
    }
    DescriptorValueType dtype = DescriptorValueType::kBool;
    if (type_n->scalar == "bool") {
      dtype = DescriptorValueType::kBool;
    } else if (type_n->scalar == "int") {
      dtype = DescriptorValueType::kInt;
    } else if (type_n->scalar == "enum") {
      dtype = DescriptorValueType::kEnum;
    } else if (type_n->scalar == "string") {
      dtype = DescriptorValueType::kString;
    } else {
      return fail("Unsupported contributed type: " + type_n->scalar);
    }

    if (!label_n || label_n->kind != weasel::SkinYamlNode::Kind::kScalar ||
        !ValidateUtf8NoControl(label_n->scalar, 1u, 64u)) {
      return fail("Invalid descriptor label");
    }

    SettingDescriptor desc;
    desc.id = "schema:" + effective_schema_id + ":" + id_n->scalar;
    desc.source = DescriptorSource::kSchema;
    desc.target = schema_target;
    desc.path = path_n->scalar;
    desc.type = dtype;
    desc.label = label_n->scalar;
    desc.group = "方案扩展";
    desc.owner = "general";
    desc.previewable = false;

    if (const auto* help_n = item.Find("help")) {
      if (help_n->kind != weasel::SkinYamlNode::Kind::kScalar ||
          !ValidateUtf8NoControl(help_n->scalar, 0u, 256u)) {
        return fail("Invalid descriptor help text");
      }
      desc.help = help_n->scalar;
    }
    if (const auto* grp_n = item.Find("group")) {
      if (grp_n->kind != weasel::SkinYamlNode::Kind::kScalar ||
          !ValidateUtf8NoControl(grp_n->scalar, 1u, 32u)) {
        return fail("Invalid descriptor group");
      }
      desc.group = grp_n->scalar;
    }
    if (const auto* kw_n = item.Find("keywords")) {
      if (kw_n->kind != weasel::SkinYamlNode::Kind::kSequence ||
          kw_n->seq.size() > 8u) {
        return fail("keywords must be a sequence of <= 8 strings");
      }
      for (const auto& kw : kw_n->seq) {
        if (kw.kind != weasel::SkinYamlNode::Kind::kScalar ||
            !ValidateUtf8NoControl(kw.scalar, 1u, 32u)) {
          return fail("Invalid keyword entry");
        }
        desc.keywords.push_back(kw.scalar);
      }
    }

    if (dtype == DescriptorValueType::kInt) {
      const auto* min_n = item.Find("min");
      const auto* max_n = item.Find("max");
      int lo = 0, hi = 0;
      if (!min_n || !max_n ||
          min_n->kind != weasel::SkinYamlNode::Kind::kScalar ||
          max_n->kind != weasel::SkinYamlNode::Kind::kScalar ||
          !ParseStrictInt32(min_n->scalar, &lo) ||
          !ParseStrictInt32(max_n->scalar, &hi) || lo > hi) {
        return fail("int descriptor requires ordered 32-bit min and max");
      }
      desc.min_int = lo;
      desc.max_int = hi;
    } else if (dtype == DescriptorValueType::kEnum) {
      const auto* ch_n = item.Find("choices");
      if (!ch_n || ch_n->kind != weasel::SkinYamlNode::Kind::kSequence ||
          ch_n->seq.size() < 2u || ch_n->seq.size() > 16u) {
        return fail("enum descriptor requires 2..16 choices");
      }
      std::set<std::string> seen_ch;
      for (const auto& ch : ch_n->seq) {
        if (ch.kind != weasel::SkinYamlNode::Kind::kScalar ||
            !ValidateUtf8NoControl(ch.scalar, 1u, 64u) ||
            !seen_ch.insert(ch.scalar).second) {
          return fail("Invalid or duplicate enum choice");
        }
        desc.choices.push_back(ch.scalar);
        desc.choice_labels.push_back(ch.scalar);
      }
    } else if (dtype == DescriptorValueType::kString) {
      const auto* ml_n = item.Find("max_length");
      int ml = 0;
      if (!ml_n || ml_n->kind != weasel::SkinYamlNode::Kind::kScalar ||
          !ParseStrictInt32(ml_n->scalar, &ml) || ml < 1 || ml > 256) {
        return fail("string descriptor requires max_length in 1..256");
      }
      desc.max_length = static_cast<size_t>(ml);
    }

    if (rime && schema_config) {
      std::string cur_val;
      if (!CheckEffectiveSchemaScalarCompatible(rime, schema_config, desc,
                                                &cur_val)) {
        return fail("Contributed path does not address an existing compatible "
                    "scalar in effective schema: " +
                    desc.path);
      }
      desc.value = std::move(cur_val);
    }

    res.descriptors.push_back(std::move(desc));
  }

  res.ok = true;
  res.code = "ok";
  return res;
}

ContributedDescriptorParseResult DiscoverContributedSettings(
    const std::filesystem::path& user_dir,
    const std::filesystem::path& shared_dir,
    const std::string& schema_id,
    RimeApi* rime,
    RimeConfig* schema_config) {
  ContributedDescriptorParseResult none;
  none.found = false;
  none.ok = true;
  none.code = "ok";

  if (schema_id.empty() || !IsAllowedConfigTarget({ConfigTargetKind::kSchema,
                                                   schema_id})) {
    return none;
  }

  const std::wstring wsid = ConfigurationCoordinator::AsciiToWide(schema_id);
  struct Candidate {
    std::filesystem::path path;
    bool namespaced = false;
  };
  const Candidate candidates[] = {
      {user_dir / L"hare-settings" / wsid / L"hare-settings.yaml", true},
      {user_dir / L"hare-settings.yaml", false},
      {shared_dir / L"hare-settings" / wsid / L"hare-settings.yaml", true},
      {shared_dir / L"hare-settings.yaml", false},
  };

  for (const auto& cand : candidates) {
    bool exists = false;
    std::string bytes;
    std::string io_err;
    if (!ReadSafeBoundedFile(cand.path, kSchemaDescriptorMaxBytes, &exists,
                             &bytes, &io_err)) {
      ContributedDescriptorParseResult bad;
      bad.found = true;
      bad.ok = false;
      bad.code = "descriptor_invalid";
      bad.source_path = cand.path;
      bad.diagnostic = io_err;
      return bad;
    }
    if (!exists)
      continue;

    auto parsed =
        ParseContributedSettingsYaml(bytes, schema_id, rime, schema_config);
    parsed.source_path = cand.path;
    if (!parsed.found && parsed.code == "schema_mismatch") {
      if (cand.namespaced) {
        // A namespaced descriptor under hare-settings/<schema_id>/ MUST match
        // <schema_id>; treat mismatch as invalid rather than falling back!
        parsed.found = true;
        parsed.ok = false;
        parsed.code = "descriptor_invalid";
        parsed.diagnostic =
            "Namespaced hare-settings.yaml schema_id does not match folder";
        return parsed;
      }
      // Root hare-settings.yaml belongs to another schema -> ignore and check
      // next precedence level!
      continue;
    }
    // Either valid match OR malformed matching descriptor (do NOT fall back to
    // lower precedence!).
    return parsed;
  }

  return none;
}

DescriptorCatalogSnapshot ReadDescriptorCatalog(
    RimeApi* rime,
    const std::filesystem::path& user_dir,
    const std::filesystem::path& shared_dir,
    const std::string& schema_id_override) {
  DescriptorCatalogSnapshot snap;
  snap.user_dir = user_dir;
  if (!rime || !RIME_PROVIDED(rime, config_open) ||
      !RIME_PROVIDED(rime, config_close)) {
    snap.code = "rime_api_unavailable";
    snap.diagnostic = "RimeApi unavailable";
    return snap;
  }

  // Resolve target schema via Stage 8/9 shared selector & verify membership (H8).
  std::string schema_id = schema_id_override;
  std::string schema_name;
  const SchemaCatalogResult sc = ReadSchemaCatalog(rime, user_dir, shared_dir);
  if (sc.ok) {
    if (schema_id.empty()) {
      schema_id = sc.selected_schema_id;
    } else {
      bool member = false;
      for (const auto& s : sc.schemas) {
        if (s.schema_id == schema_id) {
          member = true;
          schema_name = s.display_name;
          break;
        }
      }
      if (!member ||
          !IsAllowedConfigTarget({ConfigTargetKind::kSchema, schema_id})) {
        snap.code = "validation_failed";
        snap.diagnostic = "Requested schema is not an enumerated schema member";
        return snap;
      }
    }
    if (schema_name.empty()) {
      for (const auto& s : sc.schemas) {
        if (s.schema_id == schema_id) {
          schema_name = s.display_name;
          break;
        }
      }
    }
  } else {
    // H8: NEVER fall back to format-only schema ID validation when schema
    // catalog enumeration fails!
    if (!schema_id.empty()) {
      snap.code =
          sc.error_code.empty() ? "schema_list_failed" : sc.error_code;
      snap.diagnostic =
          "Failed to enumerate enabled schemas; cannot authorize schema target";
      return snap;
    }
  }
  snap.schema_id = schema_id;
  snap.schema_name = schema_name.empty() ? schema_id : schema_name;

  // Read custom YAML snapshots for default, weasel, and selected schema.
  std::string default_bytes;
  snap.default_custom_snapshot = ReadTargetFileSnapshot(
      ResolveConfigTargetPath(user_dir, {ConfigTargetKind::kDefault, ""}),
      &default_bytes, &snap.default_custom_sha256);
  std::set<std::string> default_explicit;
  InspectCustomPatchKeys(default_bytes, ConfigTargetKind::kDefault,
                         &default_explicit, &snap.default_unsupported_yaml);

  std::string weasel_bytes;
  snap.weasel_custom_snapshot = ReadTargetFileSnapshot(
      ResolveConfigTargetPath(user_dir, {ConfigTargetKind::kWeasel, ""}),
      &weasel_bytes, &snap.weasel_custom_sha256);
  std::set<std::string> weasel_explicit;
  InspectCustomPatchKeys(weasel_bytes, ConfigTargetKind::kWeasel,
                         &weasel_explicit, &snap.weasel_unsupported_yaml);

  std::set<std::string> schema_explicit;
  if (!schema_id.empty()) {
    std::string schema_bytes;
    snap.schema_custom_snapshot = ReadTargetFileSnapshot(
        ResolveConfigTargetPath(user_dir,
                                {ConfigTargetKind::kSchema, schema_id}),
        &schema_bytes, &snap.schema_custom_sha256);
    InspectCustomPatchKeys(schema_bytes, ConfigTargetKind::kSchema,
                           &schema_explicit, &snap.schema_unsupported_yaml);
  }

  ScopedRimeConfig weasel_cfg;
  weasel_cfg.rime = rime;
  weasel_cfg.open = rime->config_open("weasel", &weasel_cfg.cfg) != False;

  ScopedRimeConfig default_cfg;
  default_cfg.rime = rime;
  default_cfg.open = rime->config_open("default", &default_cfg.cfg) != False;

  // 1. Built-in editable descriptors
  std::vector<SettingDescriptor> builtins = BuildBuiltinEditableDescriptors();
  for (auto& d : builtins) {
    if (d.target.kind == ConfigTargetKind::kWeasel) {
      PopulateBuiltinCurrentValue(rime, weasel_cfg.open ? &weasel_cfg.cfg : nullptr,
                                  weasel_explicit, snap.weasel_unsupported_yaml,
                                  &d);
    } else {
      PopulateBuiltinCurrentValue(rime,
                                  default_cfg.open ? &default_cfg.cfg : nullptr,
                                  default_explicit,
                                  snap.default_unsupported_yaml, &d);
    }
    snap.descriptors.push_back(std::move(d));
  }

  // 2. Valid schema-contributed hare-settings.yaml v1 descriptors
  if (!schema_id.empty() && RIME_PROVIDED(rime, schema_open)) {
    ScopedRimeConfig scfg;
    scfg.rime = rime;
    scfg.open = rime->schema_open(schema_id.c_str(), &scfg.cfg) != False;
    if (scfg.open) {
      const auto contrib = DiscoverContributedSettings(
          user_dir, shared_dir, schema_id, rime, &scfg.cfg);
      if (contrib.found && !contrib.ok) {
        snap.contributed_invalid = true;
        snap.contributed_diagnostic = contrib.diagnostic;
        snap.contributed_source_path = contrib.source_path;
      } else if (contrib.found && contrib.ok) {
        snap.contributed_source_path = contrib.source_path;
        for (auto d : contrib.descriptors) {
          if (schema_explicit.count(d.path)) {
            d.override_state = DescriptorOverrideState::kExplicit;
          }
          if (snap.schema_unsupported_yaml) {
            d.writable = false;
            d.override_state = DescriptorOverrideState::kUnsupported;
            d.readonly_reason = "方案 custom.yaml 包含不支持自动改写的结构";
          }
          snap.descriptors.push_back(std::move(d));
        }
      }
    }
  }

  // 3. Specialized workspace navigation entries
  for (auto& nav : BuildSpecializedNavDescriptors()) {
    snap.descriptors.push_back(std::move(nav));
  }

  // 4. Current schema switches & Lua occurrences (from Phase 9.1 PluginSettings)
  if (!schema_id.empty()) {
    const PluginSnapshot plugins =
        ReadPluginSettings(rime, user_dir, shared_dir, schema_id);
    if (plugins.ok) {
      for (const auto& sw : plugins.switches) {
        SettingDescriptor d;
        d.id = "switch:" + schema_id + ":" + sw.item_id;
        d.source = DescriptorSource::kSwitch;
        d.target = ConfigTarget{ConfigTargetKind::kSchema, schema_id};
        d.path = (sw.kind == SwitchKind::kRadioOptions)
                     ? ("switches/@" + std::to_string(sw.index))
                     : ("switches/" + sw.name);
        d.type = DescriptorValueType::kSwitch;
        std::string label = sw.name.empty() ? "方案选项组" : sw.name;
        if (!sw.states.empty()) {
          label += "（" + sw.states.front();
          if (sw.states.size() > 1u)
            label += " / " + sw.states[1];
          label += "）";
        }
        d.label = label;
        d.help = "当前方案「" + snap.schema_name +
                 "」的方案开关；前往「插件与开关」修改默认 reset 状态。";
        d.group = "方案与插件";
        d.owner = "plugins";
        d.focus_item = sw.item_id;
        d.writable = false;
        d.keywords.push_back("开关");
        if (!sw.name.empty())
          d.keywords.push_back(sw.name);
        for (const auto& st : sw.states)
          d.keywords.push_back(st);
        for (const auto& ab : sw.abbrev)
          d.keywords.push_back(ab);
        for (const auto& opt : sw.options)
          d.keywords.push_back(opt);
        if (sw.name.find("simplif") != std::string::npos ||
            sw.name.find("zh_hant") != std::string::npos ||
            sw.name.find("traditional") != std::string::npos) {
          d.keywords.push_back("简繁");
          d.keywords.push_back("繁体");
          d.keywords.push_back("简体");
        }
        snap.descriptors.push_back(std::move(d));
      }

      for (const auto& comp : plugins.lua_components) {
        SettingDescriptor d;
        d.id = "plugin:" + schema_id + ":" + comp.item_id;
        d.source = DescriptorSource::kPlugin;
        d.target = ConfigTarget{ConfigTargetKind::kSchema, schema_id};
        d.path = comp.prescription;
        d.type = DescriptorValueType::kPlugin;
        d.label = comp.module_name.empty() ? comp.prescription : comp.module_name;
        d.help = "Lua 组件（" + comp.prescription +
                 "）；前往「插件与开关」启用或停用。";
        d.group = "方案与插件";
        d.owner = "plugins";
        d.focus_item = comp.item_id;
        d.writable = false;
        d.keywords.push_back("Lua");
        d.keywords.push_back("插件");
        d.keywords.push_back(comp.prescription);
        if (!comp.module_name.empty())
          d.keywords.push_back(comp.module_name);
        if (comp.module_name.find("symbol") != std::string::npos ||
            comp.prescription.find("symbol") != std::string::npos) {
          d.keywords.push_back("符号");
        }
        snap.descriptors.push_back(std::move(d));
      }
    }
  }

  snap.ok = true;
  snap.code = "ok";
  return snap;
}

std::vector<DescriptorSearchHit> SearchSettingDescriptors(
    const std::vector<SettingDescriptor>& catalog,
    std::string_view query_utf8,
    std::string_view group_filter) {
  std::vector<DescriptorSearchHit> hits;
  const std::wstring q_low = ToLowerUnicodeW(
      TrimW(ConfigurationCoordinator::Utf8ToWide(std::string(query_utf8))));

  for (const auto& d : catalog) {
    if (!group_filter.empty() && group_filter != "all" &&
        d.group != group_filter) {
      continue;
    }
    if (q_low.empty()) {
      hits.push_back({&d, 100});
      continue;
    }

    // M11: Exact label > label prefix > exact alias > alias prefix >
    // label substring > alias substring > path > help (SPEC-STAGE9 §10.4).
    int best = 0;
    const std::wstring lbl =
        ToLowerUnicodeW(ConfigurationCoordinator::Utf8ToWide(d.label));
    if (lbl == q_low) {
      best = 1000;
    } else if (lbl.size() >= q_low.size() &&
               lbl.compare(0, q_low.size(), q_low) == 0) {
      best = 850;
    } else if (lbl.find(q_low) != std::wstring::npos) {
      best = 550;
    }

    if (best < 750) {
      for (const auto& kw : d.keywords) {
        const std::wstring kw_low =
            ToLowerUnicodeW(ConfigurationCoordinator::Utf8ToWide(kw));
        if (kw_low == q_low) {
          best = (std::max)(best, 750);
          break;
        }
        if (kw_low.size() >= q_low.size() &&
            kw_low.compare(0, q_low.size(), q_low) == 0) {
          best = (std::max)(best, 650);
        } else if (kw_low.find(q_low) != std::wstring::npos) {
          best = (std::max)(best, 450);
        }
      }
    }

    if (best < 300) {
      const std::wstring path_low =
          ToLowerUnicodeW(ConfigurationCoordinator::Utf8ToWide(d.path));
      if (path_low.find(q_low) != std::wstring::npos) {
        best = (std::max)(best, 300);
      }
    }

    if (best < 200) {
      const std::wstring help_low =
          ToLowerUnicodeW(ConfigurationCoordinator::Utf8ToWide(d.help));
      if (help_low.find(q_low) != std::wstring::npos) {
        best = (std::max)(best, 200);
      }
    }

    if (best > 0) {
      hits.push_back({&d, best});
    }
  }

  std::stable_sort(hits.begin(), hits.end(),
                   [](const DescriptorSearchHit& a,
                      const DescriptorSearchHit& b) {
                     return a.score > b.score;
                   });
  return hits;
}

GeneralValidationResult ValidateDescriptorValue(
    const SettingDescriptor& descriptor,
    std::string_view raw_value) {
  GeneralValidationResult res;
  res.item_id = descriptor.id;
  if (!descriptor.writable ||
      descriptor.type == DescriptorValueType::kAction ||
      descriptor.type == DescriptorValueType::kSwitch ||
      descriptor.type == DescriptorValueType::kPlugin) {
    res.code = "validation_failed";
    res.diagnostic = descriptor.readonly_reason.empty()
                         ? "Descriptor is read-only"
                         : descriptor.readonly_reason;
    return res;
  }

  if (descriptor.type == DescriptorValueType::kBool) {
    if (raw_value == "1" || raw_value == "true") {
      res.ok = true;
      res.code = "ok";
      res.normalized_value = "true";
      return res;
    }
    if (raw_value == "0" || raw_value == "false") {
      res.ok = true;
      res.code = "ok";
      res.normalized_value = "false";
      return res;
    }
    res.code = "validation_failed";
    res.diagnostic = "Expected boolean value";
    return res;
  }

  if (descriptor.type == DescriptorValueType::kInt) {
    int iv = 0;
    if (!ParseStrictInt32(raw_value, &iv) || iv < descriptor.min_int ||
        iv > descriptor.max_int) {
      res.code = "validation_failed";
      res.diagnostic = "Integer out of range [" +
                       std::to_string(descriptor.min_int) + ".." +
                       std::to_string(descriptor.max_int) + "]";
      return res;
    }
    res.ok = true;
    res.code = "ok";
    res.normalized_value = std::to_string(iv);
    return res;
  }

  if (descriptor.type == DescriptorValueType::kEnum) {
    const bool found =
        std::find(descriptor.choices.begin(), descriptor.choices.end(),
                  std::string(raw_value)) != descriptor.choices.end();
    if (!found) {
      res.code = "validation_failed";
      res.diagnostic = "Value is not an allowed choice";
      return res;
    }
    res.ok = true;
    res.code = "ok";
    res.normalized_value = std::string(raw_value);
    return res;
  }

  if (descriptor.type == DescriptorValueType::kString) {
    if (!ValidateUtf8NoControl(raw_value, 0u, descriptor.max_length)) {
      res.code = "validation_failed";
      res.diagnostic = "String exceeds maximum length or contains control chars";
      return res;
    }
    res.ok = true;
    res.code = "ok";
    res.normalized_value = std::string(raw_value);
    return res;
  }

  res.code = "validation_failed";
  res.diagnostic = "Unsupported descriptor type";
  return res;
}

GeneralApplyResult ExecuteGeneralApplyTransaction(
    const GeneralApplyRequest& request,
    RimeApi* rime,
    const SettingsDeploymentHooks& hooks) {
  GeneralApplyResult res;
  if (!rime || !RIME_PROVIDED(rime, config_open)) {
    res.code = ConfigTransactionCode::kDeployFailed;
    res.phase = "validate";
    res.diagnostic = "RimeApi unavailable";
    return res;
  }
  if (!IsAllowedConfigTarget(request.target)) {
    res.code = ConfigTransactionCode::kValidationFailed;
    res.phase = "validate";
    res.diagnostic = "Disallowed config target";
    return res;
  }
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
  if (request.overrides.empty() && request.removals.empty()) {
    res.code = ConfigTransactionCode::kUnchanged;
    res.phase = "validate";
    return res;
  }
  for (const auto& id : request.removals) {
    if (request.overrides.count(id) > 0) {
      res.code = ConfigTransactionCode::kValidationFailed;
      res.phase = "validate";
      res.diagnostic = "Descriptor cannot be both overridden and removed: " + id;
      return res;
    }
  }

  const std::string schema_id =
      (request.target.kind == ConfigTargetKind::kSchema)
          ? request.target.schema_id
          : std::string();
  const DescriptorCatalogSnapshot catalog = ReadDescriptorCatalog(
      rime, request.user_dir, request.shared_dir, schema_id);
  if (!catalog.ok) {
    res.code = ConfigTransactionCode::kDeployFailed;
    res.phase = "read";
    res.diagnostic = catalog.diagnostic;
    return res;
  }

  std::map<std::string, const SettingDescriptor*> by_id;
  for (const auto& d : catalog.descriptors) {
    by_id[d.id] = &d;
  }

  PatchPlan plan;
  plan.target_kind = request.target.kind;
  struct ExpectedCheck {
    std::string path;
    DescriptorValueType type;
    std::string value;
  };
  std::vector<ExpectedCheck> checks;

  for (const auto& [id, raw_val] : request.overrides) {
    const auto it = by_id.find(id);
    if (it == by_id.end()) {
      res.code = ConfigTransactionCode::kValidationFailed;
      res.phase = "validate";
      res.diagnostic = "Unknown descriptor ID: " + id;
      return res;
    }
    const SettingDescriptor& desc = *it->second;
    if (!(desc.target == request.target)) {
      res.code = ConfigTransactionCode::kValidationFailed;
      res.phase = "validate";
      res.diagnostic = "Descriptor target mismatch: " + id;
      return res;
    }
    const auto vres = ValidateDescriptorValue(desc, raw_val);
    if (!vres.ok) {
      res.code = ConfigTransactionCode::kValidationFailed;
      res.phase = "validate";
      res.diagnostic = vres.diagnostic;
      return res;
    }

    if (desc.type == DescriptorValueType::kBool) {
      plan.ops.push_back(
          PatchOp::SetPatchBool(desc.path, vres.normalized_value == "true"));
    } else if (desc.type == DescriptorValueType::kInt) {
      int iv = 0;
      ParseStrictInt32(vres.normalized_value, &iv);
      plan.ops.push_back(PatchOp::SetPatchInt(desc.path, iv));
    } else {
      plan.ops.push_back(
          PatchOp::SetPatchString(desc.path, vres.normalized_value));
    }
    checks.push_back({desc.path, desc.type, vres.normalized_value});
  }

  for (const auto& id : request.removals) {
    const auto it = by_id.find(id);
    if (it == by_id.end()) {
      res.code = ConfigTransactionCode::kValidationFailed;
      res.phase = "validate";
      res.diagnostic = "Unknown descriptor ID for removal: " + id;
      return res;
    }
    const SettingDescriptor& desc = *it->second;
    if (!(desc.target == request.target)) {
      res.code = ConfigTransactionCode::kValidationFailed;
      res.phase = "validate";
      res.diagnostic = "Descriptor target mismatch for removal: " + id;
      return res;
    }
    if (!desc.writable || desc.type == DescriptorValueType::kAction ||
        desc.type == DescriptorValueType::kSwitch ||
        desc.type == DescriptorValueType::kPlugin) {
      res.code = ConfigTransactionCode::kValidationFailed;
      res.phase = "validate";
      res.diagnostic = desc.readonly_reason.empty()
                           ? "Descriptor is read-only"
                           : desc.readonly_reason;
      return res;
    }
    plan.ops.push_back(PatchOp::RemovePatchKey(desc.path));
  }

  const std::filesystem::path target_path =
      ResolveConfigTargetPath(request.user_dir, request.target);
  std::string orig_bytes;
  std::string orig_sha;
  const weasel::FileHashSnapshot live_snap =
      ReadTargetFileSnapshot(target_path, &orig_bytes, &orig_sha);
  if (live_snap.state == weasel::FileHashState::kReadError ||
      !FileHashSnapshotsEqual(live_snap, request.expected_snapshot) ||
      (!request.expected_sha256.empty() &&
       orig_sha != request.expected_sha256)) {
    res.code = ConfigTransactionCode::kConflict;
    res.phase = "validate";
    res.diagnostic = "Target custom YAML changed externally";
    res.final_snapshot = live_snap;
    res.final_sha256 = orig_sha;
    return res;
  }

  const PatchResult patched = PatchCustomYaml(orig_bytes, plan, rime);
  if (patched.status == PatchStatus::kUnchanged) {
    res.code = ConfigTransactionCode::kUnchanged;
    res.phase = "patch";
    res.final_snapshot = live_snap;
    res.final_sha256 = orig_sha;
    return res;
  }
  if (patched.status != PatchStatus::kOk) {
    res.code = (patched.status == PatchStatus::kUnsupportedYaml)
                   ? ConfigTransactionCode::kUnsupportedYaml
                   : ConfigTransactionCode::kValidationFailed;
    res.phase = "patch";
    res.diagnostic = patched.diagnostic;
    return res;
  }

  // H9: Capture source & contributed-descriptor dependency snapshots before
  // acquiring lock so in-lock pre_publish_verify rejects any drift.
  const std::filesystem::path expected_contrib_path =
      catalog.contributed_source_path;
  weasel::FileHashSnapshot expected_contrib_snap;
  std::string expected_contrib_sha;
  if (!expected_contrib_path.empty()) {
    expected_contrib_snap = ReadTargetFileSnapshot(
        expected_contrib_path, nullptr, &expected_contrib_sha,
        kSchemaDescriptorMaxBytes);
  }
  std::filesystem::path expected_src_schema_path;
  weasel::FileHashSnapshot expected_src_schema_snap;
  std::string expected_src_schema_sha;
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
  }

  SettingsTransactionRequest tx;
  tx.user_dir = request.user_dir;
  tx.shared_dir = request.shared_dir;
  tx.target = request.target;
  tx.expected_snapshot = request.expected_snapshot;
  tx.expected_sha256 = request.expected_sha256;
  tx.proposed_bytes = patched.patched_yaml;
  const ConfigTarget target_copy = request.target;
  tx.pre_publish_verify = [&request, schema_id, rime, expected_contrib_path,
                           expected_contrib_snap, expected_contrib_sha,
                           expected_src_schema_path, expected_src_schema_snap,
                           expected_src_schema_sha](
                              std::string* out_err) -> bool {
    if (!IsSafeDirectoryNoReparse(request.user_dir)) {
      if (out_err)
        *out_err = "User directory failed no-reparse check inside lock";
      return false;
    }
    if (request.target.kind == ConfigTargetKind::kSchema) {
      if (!IsEnumeratedEnabledSchema(rime, request.target.schema_id)) {
        if (out_err)
          *out_err = "Schema is no longer an enumerated enabled member";
        return false;
      }
      std::filesystem::path cur_src;
      if (!LocateVerifiedSourceSchemaFile(request.user_dir, request.shared_dir,
                                          request.target.schema_id, &cur_src) ||
          cur_src != expected_src_schema_path) {
        if (out_err)
          *out_err = "Source schema file changed inside lock";
        return false;
      }
      std::string cur_src_sha;
      const auto cur_src_snap =
          ReadTargetFileSnapshot(cur_src, nullptr, &cur_src_sha, 1024u * 1024u);
      if (!FileHashSnapshotsEqual(cur_src_snap, expected_src_schema_snap) ||
          cur_src_sha != expected_src_schema_sha) {
        if (out_err)
          *out_err = "Source schema content drifted inside lock";
        return false;
      }
    }
    const DescriptorCatalogSnapshot locked_cat = ReadDescriptorCatalog(
        rime, request.user_dir, request.shared_dir, schema_id);
    if (!locked_cat.ok) {
      if (out_err)
        *out_err = "Descriptor catalog could not be re-verified inside lock";
      return false;
    }
    if (locked_cat.contributed_source_path != expected_contrib_path) {
      if (out_err)
        *out_err = "Contributed hare-settings.yaml source changed inside lock";
      return false;
    }
    if (!expected_contrib_path.empty()) {
      std::string cur_csha;
      const auto cur_csnap = ReadTargetFileSnapshot(
          expected_contrib_path, nullptr, &cur_csha, kSchemaDescriptorMaxBytes);
      if (!FileHashSnapshotsEqual(cur_csnap, expected_contrib_snap) ||
          cur_csha != expected_contrib_sha) {
        if (out_err)
          *out_err = "Contributed hare-settings.yaml content drifted in lock";
        return false;
      }
    }
    std::map<std::string, const SettingDescriptor*> locked_by_id;
    for (const auto& d : locked_cat.descriptors) {
      locked_by_id[d.id] = &d;
    }
    for (const auto& [id, raw_val] : request.overrides) {
      const auto it = locked_by_id.find(id);
      if (it == locked_by_id.end() || !(it->second->target == request.target) ||
          !ValidateDescriptorValue(*it->second, raw_val).ok) {
        if (out_err)
          *out_err = "Descriptor definition drifted inside lock for " + id;
        return false;
      }
    }
    for (const auto& id : request.removals) {
      const auto it = locked_by_id.find(id);
      if (it == locked_by_id.end() || !(it->second->target == request.target) ||
          !it->second->writable ||
          it->second->type == DescriptorValueType::kAction ||
          it->second->type == DescriptorValueType::kSwitch ||
          it->second->type == DescriptorValueType::kPlugin) {
        if (out_err)
          *out_err = "Descriptor removal target drifted inside lock for " + id;
        return false;
      }
    }
    return true;
  };
  tx.verify_deployed = [target_copy, checks](RimeApi* api,
                                             std::string* out_err) -> bool {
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
        *out_err = "Failed to reopen deployed config for verification";
      return false;
    }
    for (const auto& ck : checks) {
      if (ck.type == DescriptorValueType::kBool) {
        Bool b = False;
        if (!api->config_get_bool(&cfg.cfg, ck.path.c_str(), &b) ||
            (b ? "true" : "false") != ck.value) {
          if (out_err)
            *out_err = "Deployed bool mismatch at " + ck.path;
          return false;
        }
      } else if (ck.type == DescriptorValueType::kInt) {
        int iv = 0;
        if (!api->config_get_int(&cfg.cfg, ck.path.c_str(), &iv) ||
            std::to_string(iv) != ck.value) {
          if (out_err)
            *out_err = "Deployed int mismatch at " + ck.path;
          return false;
        }
      } else {
        char buf[1024] = {};
        if (!api->config_get_string(&cfg.cfg, ck.path.c_str(), buf,
                                    sizeof(buf) - 1) ||
            std::string(buf) != ck.value) {
          if (out_err)
            *out_err = "Deployed string mismatch at " + ck.path;
          return false;
        }
      }
    }
    return true;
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

}  // namespace hare
