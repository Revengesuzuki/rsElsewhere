// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE
#pragma once

#include <string>
#include <vector>

#include "tasks.hpp"

namespace rse {

struct RubyStart {
    std::string file;                    // the script, or empty
    std::string code;                    // for "ruby -e"
    std::string folder;                  // where it starts
    std::vector<std::string> first;      // of "ruby -r"
    std::vector<std::string> paths;      // of "ruby -I"
    std::vector<std::string> arguments;  // ARGV, or everything behind "rake"
    bool rake = false;                   // it runs tasks of a Rakefile
};
struct RubyRun {
    std::vector<Task> tasks;     // the commands that it starts
    std::string zone, language;  // the file that changes them for tests that run inside of it
    bool whole = true;           // false if it has too many ways to go through all of them, or a file could not be read
};
RubyRun ruby_commands(const RubyStart& start, const Outside& outside);

}  // namespace rse
