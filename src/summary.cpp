// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "summary.hpp"

#include <algorithm>
#include <cctype>
#include <map>

namespace rse {
namespace {

constexpr size_t kTests = 20;         // per country and cause
constexpr size_t kMost = 256 * 1024;  // GitHub drops a summary above 1 MB as a whole

std::string code(std::string_view s) { return "<code>" + markdown_text(s) + "</code>"; }

std::string result(const CountryReport& r, Language language, bool named) {
    switch (r.outcome) {
        case Outcome::same:
            if (language == Language::other) return "no difference seen";
            if (!named) return r.only.empty() ? "same exit code" : "same exit code, only the " + r.only + " checked";
            return r.only.empty() ? "passed" : r.only + " passed";
        case Outcome::incomplete: return "**INCOMPLETE**: " + markdown_text(r.missing);
        case Outcome::not_applied: return "**NOT APPLIED**: " + markdown_text(r.reason);
        case Outcome::differs: break;
    }
    const auto known = static_cast<size_t>(std::count_if(r.differences.begin(), r.differences.end(), [](const auto& d) { return d.known; }));
    if (known == r.differences.size()) return std::to_string(known) + " failed only here, all of them known";
    return "**" + std::to_string(r.differences.size()) + " failed only here**" + (known ? ", " + std::to_string(known) + " of them known" : "") +
           (r.missing.empty() ? "" : ", " + markdown_text(r.missing));
}

std::string failures(const CountryReport& r) {
    std::map<std::string, std::vector<const Difference*>> by_cause;
    for (const auto& d : r.differences)
        if (!d.known) by_cause[d.cause].push_back(&d);
    if (by_cause.empty()) return {};
    std::string out = "\n<details><summary>" + markdown_text(r.country.name) + "</summary>\n";
    for (const auto& [cause, tests] : by_cause) {
        out += cause.empty() ? "\n" : "\nCause: " + cause + "\n\n";
        for (size_t i = 0; i < tests.size() && i < kTests; ++i) {
            out += "- " + code(one_line(tests[i]->test));
            if (!tests[i]->detail.empty()) out += "<br>" + markdown_text(tests[i]->detail);
            out += "\n";
        }
        if (tests.size() > kTests) out += "- and " + std::to_string(tests.size() - kTests) + " more\n";
    }
    return out + "\n</details>\n";
}

}  // namespace

std::string markdown_text(std::string_view s) {
    std::string out;
    for (char c : s) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7F) out += ' ';
        else if (u < 0x80 && std::ispunct(u)) out += "&#" + std::to_string(u) + ";";
        else out += c;
    }
    return out;
}

std::string markdown_report(Language language, const Baseline& base,
                            const std::vector<CountryReport>& countries, const std::vector<Explanation>& why) {
    if (!base.usable) return "### rsElsewhere could not start\n\n" + markdown_text(base.problem) + "\n";
    size_t differs = 0, known = 0, unclear = 0;
    for (const auto& r : countries) {
        const bool all_known = std::all_of(r.differences.begin(), r.differences.end(), [](const auto& d) { return d.known; });
        if (r.outcome == Outcome::differs) ++(all_known ? known : differs);
        unclear += r.outcome == Outcome::incomplete || r.outcome == Outcome::not_applied;
    }
    const std::string of = " of " + std::to_string(countries.size());
    std::string out = "### rsElsewhere: ";
    if (differs) out += std::to_string(differs) + of + " differ";
    else if (known) out += "no new differences";
    if (known) out += ", " + std::to_string(known) + of + " with known ones only";
    if ((differs || known) && unclear) out += ", ";
    if (unclear) out += std::to_string(unclear) + of + " not fully checked";
    if (countries.empty()) out += "nothing could be checked";
    else if (!differs && !known && !unclear) out += "no differences";
    out += "\n\n";
    if (!base.failures.empty())
        out += std::to_string(base.failures.size()) + " tests already fail at home and are left out.\n\n";
    if (!base.flaky.empty()) out += std::to_string(base.flaky.size()) + " flaky tests are left out.\n\n";
    if (!base.named) out += "No test names were found in the output, so only exit codes are compared.\n\n";
    if (!base.own_zone.empty())
        out += std::to_string(base.own_zone.size()) + " of " + std::to_string(base.test_files) + " test files " + (base.own_zone.size() == 1 ? "sets" : "set") + " a time zone, so tests in there did not see that of the country, such as " + markdown_text(base.own_zone[0]) + ".\n\n";
    if (countries.empty()) return out + "**NOT APPLIED** anywhere.\n";
    out += "| | Result |\n|---|---|\n";
    for (const auto& r : countries) out += "| " + markdown_text(r.country.name) + " | " + result(r, language, base.named) + " |\n";
    for (const Explanation& w : why) {
        if (w.where.empty() || w.where.size() > 4) continue;
        std::string part = "\n**" + std::to_string(w.tests.size()) + (w.tests.size() == 1 ? " test fails" : " tests fail") + "** where ";
        for (size_t i = 0; i < w.where.size(); ++i) part += (i ? ", or " : "") + markdown_text(w.where[i]);
        part += " (fails in " + std::to_string(w.fails_in.size()) + " countries, " + "passes in " + std::to_string(w.passes_in.size()) + ").\n";
        for (size_t i = 0; i < w.places.size() && i < 6; ++i) part += "- " + code(one_line(w.places[i].file) + ":" + std::to_string(w.places[i].line)) + " " + code(one_line(w.places[i].text)) + "\n";
        if (out.size() + part.size() < kMost) out += part;
    }
    for (const auto& r : countries) {
        if (r.outcome != Outcome::differs) continue;
        const std::string part = failures(r);
        if (out.size() + part.size() > kMost) return out + "\nThe rest is in the log.\n";
        out += part;
    }
    return out;
}

}  // namespace rse
