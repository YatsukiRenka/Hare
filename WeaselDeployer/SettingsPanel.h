// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include "SettingsHandoff.h"

// The Hare settings panel.
//
// It exists to take the master password off the command line: passing it as
// `HareDeployer.exe /cloudkey:<password>` put it where every other process on
// the machine could read it. The panel also hosts cloud sync, image-skin
// management, schemas/deployment/maintenance, plugins/switches, and user data
// import.
//
// The page is HTML rendered by WebView2 and compiled into the executable as
// RCDATA resources. WebView2 belongs here and nowhere near the candidate
// window: the deployer is a one-shot process, so its startup cost is invisible,
// while the candidate window redraws on every keystroke.

namespace hare {

// Runs the settings panel until the user closes it. The panel owns its
// serialized worker and lazy librime session, so opening the default Cloud Sync
// view performs no librime initialization.
//
// If the user requested a post-shutdown handoff (e.g. legacy `/dict` manager),
// `*out_exit_action` receives that action so the caller can execute it strictly
// after releasing `HareDeployerExclusiveMutex`.
//
// Returns 0 once the panel has been shown and closed, 1 if it could not be
// shown at all - which on a machine without the WebView2 runtime is the
// expected outcome, and is reported to the user before returning.
int ShowSettingsPanel(SettingsExitAction* out_exit_action = nullptr);

}  // namespace hare
