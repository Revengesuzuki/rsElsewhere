// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#pragma once
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "process.hpp"

namespace rse {

// The folder to copy: the repository around `dir`, because tests often read
// files next to the package they are in. Without one, `dir` itself.
std::filesystem::path project_root(const std::filesystem::path& dir);

struct TreeSize {
    std::uintmax_t bytes = 0, files = 0;
};
TreeSize tree_size(const std::filesystem::path& root);

// Copies files, links, modes and times. Build tools compare the times, so a copy
// without them would be compiled again. Sockets and pipes are left out.
void copy_tree(const std::filesystem::path& from, const std::filesystem::path& to);

// The first file or link that mentions one of these paths, or empty. CMake, venv
// and others write down where they are, and a moved copy then runs the original.
std::string file_mentioning(const std::filesystem::path& root, const std::vector<std::string>& paths);

// Separates a copy that has another path from the original. Links and the files of virtual
// environments get the new path. Build folders that contain the old one are deleted and noted in
// `left_out`, because the build tool makes them again. That goes for CMake only if `cmake_again`, since
// ctest builds nothing. Returns a file that still points back, or empty.
std::string detach(const std::filesystem::path& copy, const std::vector<std::string>& paths, std::vector<std::string>& left_out,
                   bool cmake_again = false);

// The file with which a Python environment outside the project takes in the project ("pip install -e"), or empty.
std::string pointing_environment(const std::filesystem::path& env, const std::vector<std::string>& paths);

// Size, time and mode of every file below a folder, apart from .git. Tells whether somebody touched them.
using TreeState = std::map<std::string, std::string>;
TreeState tree_state(const std::filesystem::path& root);
// How many files differ, and the name of one of them.
std::pair<size_t, std::string> changed_files(const TreeState& before, const TreeState& after);

// Ubuntu 24.04 and later let ordinary users mount something only with an AppArmor profile for the program.
bool mounts_need_profile();

// One copy of the project per job.
class Copies {
public:
    // Fills problem() instead of throwing when the project cannot be run in copies.
    Copies(const std::filesystem::path& dir, const std::filesystem::path& scratch, int count, bool cmake_again = false);

    const std::string& problem() const { return problem_; }
    size_t size() const { return places_.size(); }
    // Build folders the copies do not have, see detach().
    const std::vector<std::string>& left_out() const { return left_out_; }
    // The build folder of CMake that is the problem(), seen from the current folder, or empty.
    const std::string& cmake_build() const { return cmake_build_; }

    const Place& place(size_t i) const { return places_[i]; }
    // Where a file of the project is in copy i, seen from outside.
    std::filesystem::path inside(size_t i, const std::filesystem::path& original) const;
    bool covers(const std::filesystem::path& original) const;
    // The command and variables for copy i.
    std::vector<std::string> command(size_t i, std::vector<std::string> command) const;
    // Several at a time also need a temporary folder each.
    EnvChanges env(size_t i, EnvChanges changes, bool own_temp) const;
    const std::filesystem::path& root() const { return root_; }
    const std::vector<std::string>& spellings() const { return spellings_; }

private:
    std::string moved(size_t i, std::string text) const;

    std::filesystem::path root_;
    std::vector<std::string> spellings_;  // of root_, which may be reached through a link
    std::vector<Place> places_;
    std::vector<std::filesystem::path> folders_, temps_;
    std::vector<std::string> left_out_;
    std::string cmake_build_;
    std::string problem_;
};

}  // namespace rse
