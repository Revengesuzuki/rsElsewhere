// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

// Programs that only start another one: "timeout 60 make", "env A=1 npm test".
#pragma once

#include <string>
#include <vector>

namespace rse {

// Words that can stand before the tool, as in "cross-env A=1 npx jest" and "python -m tox".
bool in_front(const std::string& word);

bool is_shell(const std::string& word);

// Leaves out what only says how the command runs: "timeout -k 5 60 make" is "make", "env -u A make" is "env make",
// and "bash -o pipefail t a" is "bash t a".
std::vector<std::string> plainly(const std::vector<std::string>& words);

}  // namespace rse
