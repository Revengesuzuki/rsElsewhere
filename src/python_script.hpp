// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#pragma once
#include <string>
#include <vector>

#include "tasks.hpp"

namespace rse {

struct PythonStart {
    std::string file;                    // the script, or empty
    std::string code;                    // for "python -c"
    std::string call;                    // "function" or "function(1)" of the file, as in the scripts of pdm and poe
    std::string folder;                  // where it starts
    std::string modules;                 // the folder of its own modules, if that is not the one of the file
    std::vector<std::string> arguments;  // sys.argv[1:]
};

struct PythonRun {
    std::vector<Task> tasks;                // the commands that it starts
    bool zone = false, language = false;    // it changes them for tests that run inside of it
    bool whole = true;                      // false if it has too many ways to go through all of them
};

PythonRun python_commands(const PythonStart& start, const Outside& outside);

// What stands in for a package that is known, or nothing
const char* python_package(const std::string& name);

}  // namespace rse
