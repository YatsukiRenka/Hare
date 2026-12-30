// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <filesystem>
#include <string>

#pragma warning(push)
#pragma warning(disable : 4005)
#include <rime_api.h>
#pragma warning(pop)

namespace hare {

struct WorkspaceDeploymentResult {
  bool ok = false;
  bool weasel_config_no_change_accepted = false;
  std::string diagnostic;
};

// Executes a checked workspace deployment against real or stubbed RimeApi:
// 1. Validates YAML syntax of user custom files (if present) before deploy.
// 2. Runs rime->deploy() and verifies compiled default.yaml has schema_list.
// 3. Runs rime->deploy_config_file("weasel.yaml", "config_version") and
//    always verifies that source weasel.yaml (and optional weasel.custom.yaml)
//    parse cleanly, the compiled staging weasel.yaml exists and is non-empty,
//    config_open("weasel") succeeds, __build_info/timestamps matches all
//    current source mtimes, and compiled values reflect every patch/style entry
//    (catching both False returns and silent write failures, as well as
//    same-second edits). Sets weasel_config_no_change_accepted when
//    deploy_config_file returned False on a verified up-to-date workspace.
WorkspaceDeploymentResult ExecuteWorkspaceDeployment(
    RimeApi* rime,
    const std::filesystem::path& user_dir,
    const std::filesystem::path& shared_dir);

}  // namespace hare
