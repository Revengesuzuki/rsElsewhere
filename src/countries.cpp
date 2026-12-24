// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "countries.hpp"

#include <algorithm>

namespace rse {
namespace {

// The std:: versions follow the locale, which is the bug this tool looks for.
char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
char upper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c; }
bool letter(char c) { return lower(c) >= 'a' && lower(c) <= 'z'; }

}  // namespace

const std::vector<Country>& all_countries() {
    static const std::vector<Country> list = {
#include "countries_data.inc"
    };
    return list;
}

std::vector<Country> countries_in(Tier tier) {
    std::vector<Country> out;
    for (const auto& c : all_countries())
        if (c.tier <= tier) out.push_back(c);
    return out;
}

std::optional<Country> find_country(std::string_view spec) {
    std::string code(spec.substr(0, spec.find(':')));
    std::transform(code.begin(), code.end(), code.begin(), upper);

    const auto& list = all_countries();
    auto it = std::find_if(list.begin(), list.end(), [&](const Country& c) { return c.code == code; });
    if (it == list.end()) return std::nullopt;

    Country found = *it;
    if (auto colon = spec.find(':'); colon != std::string_view::npos) {
        std::string lang(spec.substr(colon + 1));
        std::transform(lang.begin(), lang.end(), lang.begin(), lower);
        if (lang.size() < 2 || lang.size() > 3 || !std::all_of(lang.begin(), lang.end(), letter))
            return std::nullopt;
        found.language = lang;
    }
    return found;
}

}  // namespace rse
