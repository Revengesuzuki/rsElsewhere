// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#pragma once
#include <filesystem>
#include <fstream>
#include <string>

namespace rse {

// Use this and not path.parent_path(). The release is built with GCC 10.2, where a path that was made from a string of
// its own, as in "dir / (a + b)", can give itself as its parent (libstdc++ bug 99805). A fresh copy is right.
inline std::filesystem::path folder_of(const std::filesystem::path& path) { return std::filesystem::path(path.c_str()).parent_path(); }

// What a file holds, or as much of it as can be read. An iterator over the stream throws for a folder and for some files in /proc.
inline std::string read_all(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::string text;
    char part[16384];
    while (in.read(part, sizeof part) || in.gcount() > 0) text.append(part, static_cast<size_t>(in.gcount()));
    return text;
}

}  // namespace rse
