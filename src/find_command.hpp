// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#pragma once
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace rse {

struct FoundCommand {
    std::vector<std::string> command;
    std::string file;  // that gave it away
};

// The test commands the files of a folder speak for. More than one means that the user has to choose.
std::vector<FoundCommand> find_commands(const std::filesystem::path& dir);

// The "scripts" of a package.json, by name.
std::map<std::string, std::string> package_scripts(const std::string& package);

}  // namespace rse
