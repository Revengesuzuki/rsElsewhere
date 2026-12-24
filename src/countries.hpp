// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#pragma once
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rse {

enum class Tier { quick, standard, world };

struct Country {
    std::string code;      // ISO 3166, "TR"
    std::string name;      // "Türkiye"
    std::string language;  // "tr"
    std::string zone;      // "Europe/Istanbul"
    Tier tier = Tier::world;

    std::string posix_locale() const { return language + "_" + code; }
};

const std::vector<Country>& all_countries();

// Every country in the tier, including the smaller tiers below it.
std::vector<Country> countries_in(Tier tier);

// Accepts "TR", "tr" or "CH:fr". Empty when the code is unknown or malformed.
std::optional<Country> find_country(std::string_view spec);

}  // namespace rse
