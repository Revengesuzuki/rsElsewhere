// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#pragma once
#include <functional>
#include <string>
#include <vector>

namespace rse {

// What a noxfile.py starts. A part that only running it could tell is the character '\1'.
struct NoxCommand {
    std::vector<std::string> words;
    std::string folder;  // from session.chdir(), empty for that of the file
};

// `starts` says whether a session is chosen, by its name and the text of its decorators. `given` is what stands behind "--".
std::vector<NoxCommand> nox_commands(const std::string& code, const std::string& folder, const std::vector<std::string>& given, const std::function<bool(const std::string&, const std::string&)>& starts);

}  // namespace rse
