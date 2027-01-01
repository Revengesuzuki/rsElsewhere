// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace rse {

// The folder of --logs. A list in there says which files are ours, so that no other is replaced.
// The list, or a file with the name that a log of this run could get, if it is not ours. Else empty.
// A log is called like one of `names`, with or without a dash and more behind it.
std::string foreign_log(const std::filesystem::path& folder, const std::vector<std::string>& names);

// False if there is a file of that name that is not ours. It stays as it is.
bool write_log(const std::filesystem::path& folder, const std::string& name, const std::string& text);

}  // namespace rse
