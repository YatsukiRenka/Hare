// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "SkinStore.h"

#include <cstdint>
#include <functional>
#include <string>

// The cloud sync and skin settings panel.
//
// It exists to take the master password off the command line: passing it as
// `HareDeployer.exe /cloudkey:<password>` put it where every other process on
// the machine could read it. The panel also replaces hand-editing the registry
// as the way to choose a backend and enter its credentials, and hosts the
// embedded image-skin manager and live Direct2D preview editor.
//
// The page is HTML rendered by WebView2 and compiled into the executable as
// RCDATA resources. WebView2 belongs here and nowhere near the candidate
// window: the deployer is a one-shot process, so its startup cost is invisible,
// while the candidate window redraws on every keystroke.

namespace hare {

using DeploySkinCallback = std::function<weasel::SkinDeployResult(
    const std::string& target_skin_id,
    const weasel::FileHashSnapshot& expected_custom_yaml)>;

// Runs the panel until the user closes it. `run_sync` performs one
// synchronisation run and returns what Configurator::SyncUserData does - 0 for
// success, kCloudSyncFailed when only the cloud half failed - so the panel can
// say which half went wrong. `run_deploy_skin` runs the checked in-process skin
// deployment transaction without colliding with HareDeployerExclusiveMutex.
//
// Returns 0 once the panel has been shown and closed, 1 if it could not be
// shown at all - which on a machine without the WebView2 runtime is the
// expected outcome, and is reported to the user before returning.
int ShowSettingsPanel(const std::function<int()>& run_sync,
                      const DeploySkinCallback& run_deploy_skin = {});

}  // namespace hare
