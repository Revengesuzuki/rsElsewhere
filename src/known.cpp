// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "known.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace rse {
namespace {

constexpr const char* kFirstLine = "# Differences rselsewhere knows about, version 1";

std::string escaped(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out += c;
    }
    return out;
}

std::string unescaped(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '\\' || i + 1 == s.size()) {
            out += s[i];
            continue;
        }
        const char c = s[++i];
        out += c == 'n' ? '\n' : c == 'r' ? '\r' : c == 't' ? '\t' : c;
    }
    return out;
}

bool nameless(const std::string& test) { return test == kCommandItself || test == kMoreFailed; }

// A known test that is not among the failures has passed. Not so when the command broke or tests were left out.
bool complete(const CountryReport& r) {
    return r.outcome != Outcome::not_applied && r.missing.empty() &&
           std::none_of(r.differences.begin(), r.differences.end(), [](const auto& d) { return nameless(d.test); });
}

}  // namespace

std::string where_of(const CountryReport& r) {
    if (r.day) return r.day->name.empty() ? r.day->spec() : r.day->name;
    if (!r.place.empty()) return r.place;
    const auto standard = find_country(r.country.code);
    return standard && standard->language != r.country.language ? r.country.code + ":" + r.country.language : r.country.code;
}

Known read_known(const std::string& file) {
    std::ifstream in(file, std::ios::binary);
    std::string line;
    auto next = [&] {  // git can be told to end lines with \r\n
        const bool more = static_cast<bool>(std::getline(in, line));
        if (more && !line.empty() && line.back() == '\r') line.pop_back();
        return more;
    };
    if (!in || !next()) throw std::runtime_error("cannot read " + file);
    if (line != kFirstLine) throw std::runtime_error(file + " was not written by --save-known");
    Known known;
    while (next()) {
        const size_t tab = line.find('\t');
        if (!line.empty() && line[0] != '#' && tab != std::string::npos) known[line.substr(0, tab)].insert(unescaped(line.substr(tab + 1)));
    }
    return known;
}

void write_known(const std::string& file, const Known& known) {
    if (std::error_code ec; std::filesystem::exists(file, ec)) read_known(file);  // never over a file of somebody else
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << kFirstLine << "\n# Where, a tab, the test. Lines can be deleted.\n";
    for (const auto& [where, tests] : known)
        for (const auto& test : tests) out << where << '\t' << escaped(test) << '\n';
    if (!out.flush()) throw std::runtime_error("cannot write " + file);
}

size_t mark_known(CountryReport& r, const Known& known) {
    const auto here = known.find(where_of(r));
    if (here == known.end() || r.outcome == Outcome::not_applied) return 0;
    size_t back = 0;
    for (auto& d : r.differences) back += d.known = here->second.count(d.test) > 0;
    return complete(r) ? here->second.size() - back : 0;
}

void learn(Known& known, const std::vector<CountryReport>& reports) {
    for (const auto& r : reports) {
        if (r.outcome == Outcome::not_applied || r.outcome == Outcome::incomplete) continue;
        if (complete(r) && !r.partly) known.erase(where_of(r));
        for (const auto& d : r.differences)
            if (!nameless(d.test)) known[where_of(r)].insert(d.test);
    }
}

}  // namespace rse
