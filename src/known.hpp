// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#pragma once
#include <map>
#include <set>
#include <string>
#include <vector>

#include "check.hpp"

namespace rse {

// Differences somebody has looked at and lives with for now: where, and which tests.
// "Where" is what the user types: XX, XX:fr, clock-back, 2028-02-29 or one-cpu.
using Known = std::map<std::string, std::set<std::string>>;

std::string where_of(const CountryReport& r);

// Throws std::runtime_error when the file is not one of ours.
Known read_known(const std::string& file);
void write_known(const std::string& file, const Known& known);

// Marks the differences of a report that are known. Returns how many of the known ones did not come back.
size_t mark_known(CountryReport& r, const Known& known);

// Replaces what is known about the places of these reports. What has no test name is left out,
// because it would hide any other failure of that kind.
void learn(Known& known, const std::vector<CountryReport>& reports);

}  // namespace rse
