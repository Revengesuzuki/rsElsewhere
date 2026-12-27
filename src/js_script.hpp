// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#pragma once
#include <string>
#include <vector>

#include "tasks.hpp"

namespace rse {

struct JsStart {
    std::string file;                    // the script, or empty
    std::string code;                    // for "node -e"
    std::string folder;                  // where it starts
    std::vector<std::string> first;      // files that are loaded before it, as with "node -r"
    std::vector<std::string> arguments;  // process.argv.slice(2)
    bool zx = false;                     // "zx script.mjs", which has $ and the like without an import
    std::string prefix = {};             // of zx --prefix
};

struct JsRun {
    std::vector<Task> tasks;  // the commands that it starts
    bool tests = false;       // it has tests of its own
    bool whole = true;        // false if it has too many ways to go through all of them
};

JsRun js_commands(const JsStart& start, const Outside& outside);

// The file behind a name in require() or import, or empty for a package from elsewhere
std::string js_module(const std::string& name, const std::string& folder);

// What stands in for a package that is known, or nothing
const char* js_package(const std::string& name);

}  // namespace rse
