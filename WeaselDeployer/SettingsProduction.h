// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <HareUserDirectory.h>
#include <rime_api.h>
#include <rime_levers_api.h>

#include "CloudSettingsController.h"
#include "SettingsRime.h"

namespace hare {

bool HasRequiredRimeApis(RimeApi* rime);
RimeLeversApi* CheckedLeversApi(RimeApi* rime);
bool HasSessionUserDirDrifted(const UserDirectoryResolution& bound_user_dir);

// Shared production SettingsRime backend. Every callback runs strictly on the
// SettingsWorker thread and binds to one session UserDirectoryResolution.
SettingsRimeOps MakeProductionSettingsRimeOps(
    const UserDirectoryResolution& bound_user_dir);

// Shared production Cloud Sync operations adapter bound to one session
// UserDirectoryResolution and lazy SettingsRime handle.
CloudSettingsOps MakeProductionCloudSettingsOps(
    const UserDirectoryResolution& bound_user_dir,
    SettingsRime* settings_rime);

}  // namespace hare
