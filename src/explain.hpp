// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

// What the countries in which a test fails have in common
#pragma once
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "settings.hpp"

namespace rse {

// One thing that sets some countries apart, such as a comma as the decimal mark.
struct Trait {
    std::string id;     // "decimal_mark_not_dot", for programs
    std::string where;  // "the decimal mark is not a dot"
    std::string topic;  // numbers, dates, letters, words or zone
    double weight = 1;  // how likely it is, compared with the others, before anything was tried
    std::vector<bool> has;  // in the order of all_countries()
};

// `offsets` of a country are minutes ahead of UTC.
struct ZoneFacts {
    int now = 0, january = 0, july = 0, in_1970 = 0;
};
ZoneFacts zone_facts(const std::string& zone);
std::vector<Trait> zone_traits(const std::vector<ZoneFacts>& countries, const ZoneFacts& home);
// C, Python, PHP, R, Perl and Lua go by the locales of the system, which write some numbers differently.
std::vector<Trait> language_traits(Language language);

// Finds the trait by trying further countries, each time the one that tells the most.
class Search {
public:
    explicit Search(std::vector<Trait> traits) : traits_(std::move(traits)) {}

    // A test failed or passed in a country, given by its place in all_countries().
    void saw(const std::string& test, size_t country, bool failed) { seen_[test][country] = failed; }
    // The next country worth a run, or nothing if no other would tell more.
    std::optional<size_t> next() const;
    void leave_out(size_t country) { out_[country] = true; }

    struct Answer {
        std::vector<const Trait*> traits;  // more than one if they could not be told apart, none if nothing fits
        std::vector<size_t> fails, passes;
        bool sure() const { return traits.size() == 1 && fails.size() > 1 && passes.size() > 1; }
    };
    Answer answer(const std::string& test) const;

private:
    std::vector<const Trait*> fitting(const std::map<size_t, bool>& seen) const;

    std::vector<Trait> traits_;
    std::map<std::string, std::map<size_t, bool>> seen_;
    std::map<size_t, bool> out_;
};

struct CodeLine {
    std::string file, text;
    size_t line = 0;
    bool test = false;
};
// Lines whose result depends on such a trait. Files that `said` names come first, and those with tests last.
std::vector<CodeLine> places_for(Language language, const std::string& topic, const std::filesystem::path& dir, const std::string& said);

struct Explanation {
    std::string part;  // "language" or "time_zone"
    std::vector<std::string> tests;
    std::vector<std::string> ids, where;  // of the traits
    bool sure = false;
    bool by_chance = false;  // it passed in the same country on another try
    std::vector<std::string> fails_in, passes_in;  // codes
    std::string example;
    std::vector<CodeLine> places;
};
std::string example_of(const std::string& trait, size_t country, Language language);

}  // namespace rse
