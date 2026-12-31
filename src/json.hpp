// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#pragma once
#include <string>
#include <string_view>
#include <vector>

#include "check.hpp"

namespace rse {

// Goes up when a field changes its meaning or disappears. New fields do not count.
constexpr int kJsonSchema = 1;

// A JSON string with its quotes. Bytes that are not UTF-8 become U+FFFD.
std::string json_string(std::string_view text);

struct JsonEntry;
// A value that was read. Text, numbers, true and false are all in `text`.
struct Json {
    std::string text;
    bool null = true;
    std::vector<JsonEntry> inside;  // an object, or an array with empty names

    const Json& operator[](std::string_view name) const;
};
struct JsonEntry {  // not std::pair, which clang refuses for a type that is not complete yet
    std::string first;
    Json second;
};
// An empty value if the text is not JSON. Comments and a comma at the end are fine.
Json parse_json(std::string_view text);
Json parse_toml(std::string_view text);

std::string json_report(const Options& options, Language language, Parts checked, const Baseline& base,
                        const std::vector<CountryReport>& countries, const std::vector<std::string>& hidden_locales,
                        int exit_code, std::string_view version, const std::vector<Explanation>& why = {});

}  // namespace rse
