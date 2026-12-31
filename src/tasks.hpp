// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#pragma once
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace rse {

// What pdm, poetry, poe, pixi, just, Task, mise and others start. A part that only running it could tell is the character '\1'.
struct Task {
    std::string text;                              // for a shell
    std::string folder;                            // where it starts
    std::vector<std::string> arguments;            // $1 and so on
    std::map<std::string, std::string> variables;  // that it gets
    std::map<std::string, std::string> from;       // and the file that says so
    std::set<std::string> without;                 // variables that it does not get
    std::string file;                              // where it is written
    std::string python;                            // a file with a function that it calls, instead of a text
    std::string call, modules;                     // "function" or "function(1)" of that file, and where its modules are
};

struct Outside {
    std::function<std::optional<std::string>(const std::string& name)> variable;
    std::function<std::string(const std::string& command, const std::string& folder)> output;  // what a program prints
};

// Nothing if the command does not run tasks.
using Tasks = std::optional<std::vector<Task>>;
Tasks pdm_tasks(const std::vector<std::string>& words, const std::string& folder, const Outside& outside);
Tasks poetry_tasks(const std::vector<std::string>& words, const std::string& folder, const Outside& outside);
Tasks poe_tasks(const std::vector<std::string>& words, const std::string& folder, const Outside& outside);
Tasks pixi_tasks(const std::vector<std::string>& words, const std::string& folder, const Outside& outside);
Tasks taskfile_tasks(const std::vector<std::string>& words, const std::string& folder, const Outside& outside);
Tasks mise_tasks(const std::vector<std::string>& words, const std::string& folder, const Outside& outside);
Tasks just_tasks(const std::vector<std::string>& words, const std::string& folder, const Outside& outside);
Tasks deno_tasks(const std::vector<std::string>& words, const std::string& folder, const Outside& outside);
Tasks ninja_tasks(const std::vector<std::string>& words, const std::string& folder, const Outside& outside);
Tasks taskipy_tasks(const std::vector<std::string>& words, const std::string& folder, const Outside& outside);
Tasks wireit_tasks(const std::vector<std::string>& words, const std::string& folder, const Outside& outside);      // the name of a script comes first
Tasks cargo_make_tasks(const std::vector<std::string>& words, const std::string& folder, const Outside& outside);  // without "cargo make"

// For the files above
std::string text_of_file(const std::string& path);
std::string in_quotes(const std::vector<std::string>& words);
// NAME=value, one in each line
std::vector<std::pair<std::string, std::string>> env_file(const std::string& path, const std::function<std::optional<std::string>(const std::string&)>& variable);

}  // namespace rse
