// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#pragma once
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "check.hpp"

namespace rse {

// Goes up when a field changes its meaning or disappears. New fields do not count.
constexpr int kJsonSchema = 1;

// A JSON string with its quotes. Bytes that are not UTF-8 become U+FFFD.
std::string json_string(std::string_view text);

// A value that was read. Text, numbers, true and false are all in `text`.
struct Json {
    std::string text;
    bool null = true;
    std::vector<std::pair<std::string, Json>> inside;  // an object, or an array with empty names

    const Json& operator[](std::string_view name) const;
};
// An empty value if the text is not JSON.
Json parse_json(std::string_view text);

std::string json_report(const Options& options, Language language, Parts checked, const Baseline& base,
                        const std::vector<CountryReport>& countries, const std::vector<std::string>& hidden_locales,
                        int exit_code, std::string_view version);

}  // namespace rse
