// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <string>

namespace hare {

enum class SettingsSection {
  kCloudSync = 0,
  kAppearance = 1,
  kSchemas = 2,
  kPlugins = 3,
  kShortcuts = 4,
  kGeneral = 5,
  kImport = 6,
};

enum class SettingsSubview {
  kNone = 0,
  kSchemasDictManagement = 1,
  kAppearanceSkinsCatalog = 2,
  kAppearanceSkinEditor = 3,
  kGeneralAdvanced = 4,
};

struct SettingsRoute {
  SettingsSection section = SettingsSection::kCloudSync;
  SettingsSubview subview = SettingsSubview::kNone;
  std::string target_schema_id;
  std::string focus_item;

  bool SameView(const SettingsRoute& other) const {
    return section == other.section && subview == other.subview;
  }
  bool operator==(const SettingsRoute& other) const {
    return section == other.section && subview == other.subview &&
           target_schema_id == other.target_schema_id &&
           focus_item == other.focus_item;
  }
  bool operator!=(const SettingsRoute& other) const {
    return !(*this == other);
  }
};

}  // namespace hare
