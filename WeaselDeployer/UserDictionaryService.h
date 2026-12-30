// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Yatsuki Renka

#pragma once

#include <rime_levers_api.h>

#include <filesystem>
#include <string>
#include <vector>

namespace hare {

bool ListUserDicts(RimeLeversApi* api,
                   std::vector<std::string>* out_dicts,
                   std::string* out_diag = nullptr);

bool BackupUserDict(RimeLeversApi* api,
                    const std::string& dict_name,
                    std::string* out_diag = nullptr);

bool RestoreUserDict(RimeLeversApi* api,
                     const std::filesystem::path& snapshot_path,
                     std::string* out_diag = nullptr);

bool ExportUserDict(RimeLeversApi* api,
                    const std::string& dict_name,
                    const std::filesystem::path& dest_path,
                    int* out_count,
                    std::string* out_diag = nullptr);

bool ImportUserDict(RimeLeversApi* api,
                    const std::string& dict_name,
                    const std::filesystem::path& src_path,
                    int* out_count,
                    std::string* out_diag = nullptr);

}  // namespace hare
