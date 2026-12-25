// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "json.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <utility>

namespace rse {
namespace {

// Length of the valid UTF-8 sequence at i, or 0.
size_t sequence(std::string_view s, size_t i) {
    auto at = [&](size_t k) { return k < s.size() ? static_cast<unsigned char>(s[k]) : 0u; };
    const unsigned a = at(i), b = at(i + 1);
    auto tail = [&](size_t k) { return (at(k) & 0xC0) == 0x80; };
    if (a < 0x80) return 1;
    if (a >= 0xC2 && a <= 0xDF && tail(i + 1)) return 2;
    if (a >= 0xE0 && a <= 0xEF && tail(i + 1) && tail(i + 2) && !(a == 0xE0 && b < 0xA0) && !(a == 0xED && b > 0x9F))
        return 3;
    if (a >= 0xF0 && a <= 0xF4 && tail(i + 1) && tail(i + 2) && tail(i + 3) && !(a == 0xF0 && b < 0x90) &&
        !(a == 0xF4 && b > 0x8F))
        return 4;
    return 0;
}

template <class List, class Print>
std::string array(const List& items, Print print) {
    std::string out = "[";
    for (const auto& item : items) out += (out.size() > 1 ? ", " : "") + print(item);
    return out + "]";
}

std::string number(long n) { return n < 0 ? "null" : std::to_string(n); }
std::string boolean(bool b) { return b ? "true" : "false"; }
std::string text(const std::string& s) { return s.empty() ? "null" : json_string(s); }

std::string parts(bool language, bool zone) {
    std::string out = language ? "\"language\"" : "";
    if (zone) out += out.empty() ? "\"time_zone\"" : ", \"time_zone\"";
    return "[" + out + "]";
}

const char* result(Outcome o) {
    switch (o) {
        case Outcome::same: return "same";
        case Outcome::differs: return "differs";
        case Outcome::incomplete: return "incomplete";
        case Outcome::not_applied: break;
    }
    return "not_applied";
}

std::string cause(const std::string& c) {
    if (c.empty()) return "null";
    if (c.rfind("this date", 0) == 0) return "\"this_date_or_flaky\"";
    if (c.rfind("any other date", 0) == 0) return "\"any_date\"";
    if (c.rfind("the space", 0) == 0) return "\"space\"";
    if (c.rfind("any other temporary", 0) == 0) return "\"any_temp_folder\"";
    if (c == "one processor") return "\"one_cpu\"";
    if (c == cause_of(true, false)) return "\"language\"";
    if (c == cause_of(false, true)) return "\"time_zone\"";
    return c == cause_of(true, true) ? "\"either\"" : "\"together_or_flaky\"";
}

}  // namespace

std::string json_string(std::string_view s) {
    std::string out = "\"";
    for (size_t i = 0; i < s.size();) {
        const size_t n = sequence(s, i);
        const auto c = static_cast<unsigned char>(s[i]);
        if (n == 0) {
            out += "\xEF\xBF\xBD";
            ++i;
            continue;
        }
        if (c == '"' || c == '\\') {
            out += '\\';
            out += s[i];
        } else if (c < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(c));
            out += buf;
        } else {
            out += s.substr(i, n);
        }
        i += n;
    }
    return out + '"';
}

namespace {

class Reader {
public:
    explicit Reader(std::string_view text) : s_(text) {}

    Json all() {
        Json v = value(0);
        space();
        return ok_ && at_ == s_.size() ? v : Json();
    }

private:
    void space() {
        while (at_ < s_.size() && (s_[at_] == ' ' || s_[at_] == '\t' || s_[at_] == '\n' || s_[at_] == '\r')) ++at_;
    }
    bool take(char c) {
        space();
        if (at_ >= s_.size() || s_[at_] != c) return false;
        ++at_;
        return true;
    }

    std::string string() {
        std::string out;
        if (!take('"')) ok_ = false;
        while (ok_) {
            if (at_ >= s_.size()) ok_ = false;
            else if (s_[at_] == '"') return ++at_, out;
            else if (s_[at_] != '\\') out += s_[at_++];
            else if (at_ + 1 >= s_.size()) ok_ = false;
            else {
                const char c = s_[at_ + 1];
                at_ += 2;
                if (c == 'u') out += '?', at_ = std::min(at_ + 4, s_.size());  // no name we look for has one
                else out += c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == 'b' ? '\b' : c == 'f' ? '\f' : c;
            }
        }
        return out;
    }

    Json value(int depth) {
        Json v;
        space();
        if (depth > 100 || at_ >= s_.size()) return ok_ = false, v;
        const char open = s_[at_];
        if (open == '"') return v.null = false, v.text = string(), v;
        if (open == '{' || open == '[') {
            const char close = open == '{' ? '}' : ']';
            v.null = false;
            ++at_;
            if (take(close)) return v;
            do {
                std::string name;
                if (open == '{') {
                    name = string();
                    if (!take(':')) ok_ = false;
                }
                if (!ok_) return v;
                v.inside.push_back({std::move(name), value(depth + 1)});
            } while (ok_ && take(','));
            if (!take(close)) ok_ = false;
            return v;
        }
        while (at_ < s_.size() && (std::isalnum(static_cast<unsigned char>(s_[at_])) || s_[at_] == '-' || s_[at_] == '+' || s_[at_] == '.')) v.text += s_[at_++];
        if (v.text.empty()) ok_ = false;
        v.null = v.text == "null";
        return v;
    }

    std::string_view s_;
    size_t at_ = 0;
    bool ok_ = true;
};

}  // namespace

const Json& Json::operator[](std::string_view name) const {
    static const Json none;
    for (const auto& [key, value] : inside)
        if (key == name) return value;
    return none;
}

Json parse_json(std::string_view text) { return Reader(text).all(); }

std::string json_report(const Options& options, Language language, Parts checked, const Baseline& base,
                        const std::vector<CountryReport>& reports, const std::vector<std::string>& hidden_locales,
                        int exit_code, std::string_view version) {
    auto name = [](const auto& s) { return json_string(s); };
    std::vector<std::string> failing;
    for (const auto& [test, detail] : base.failures) failing.push_back(test);
    std::vector<CountryReport> countries, dates, places;
    for (const auto& r : reports) (r.day ? dates : r.place.empty() ? countries : places).push_back(r);
    auto differences = [](const CountryReport& r) {
        return array(r.differences, [](const Difference& d) {
            return "\n        {\"test\": " + json_string(d.test) + ", \"cause\": " + cause(d.cause) +
                   ", \"known\": " + (d.known ? "true" : "false") + ", \"detail\": " + text(d.detail) + "}";
        });
    };
    auto totals = [](const std::vector<CountryReport>& list) {
        std::string line;
        for (Outcome o : {Outcome::same, Outcome::differs, Outcome::incomplete, Outcome::not_applied})
            line += (line.empty() ? "{" : ", ") + json_string(result(o)) + ": " +
                    std::to_string(std::count_if(list.begin(), list.end(), [&](const auto& r) { return r.outcome == o; }));
        return line + "}";
    };

    std::string out = "{\n  \"schema_version\": " + std::to_string(kJsonSchema) + ",\n";
    out += "  \"rselsewhere\": " + json_string(version) + ",\n";
    out += "  \"command\": " + array(options.command, name) + ",\n";
    out += "  \"language\": " + json_string(language_name(language)) + ",\n";
    out += "  \"home\": {\n";
    out += "    \"usable\": " + boolean(base.usable) + ",\n";
    out += "    \"problem\": " + text(base.problem) + ",\n";
    out += "    \"test_names\": " + boolean(base.named) + ",\n";
    out += "    \"tests_run\": " + number(base.ran) + ",\n";
    out += "    \"already_failing\": " + array(failing, name) + ",\n";
    out += "    \"flaky\": " + array(base.flaky, name) + ",\n";
    out += "    \"milliseconds\": " + std::to_string(base.elapsed.count()) + "\n  },\n";
    out += "  \"countries\": [";
    for (size_t i = 0; i < countries.size(); ++i) {
        const CountryReport& r = countries[i];
        const bool applied = r.outcome != Outcome::not_applied;
        out += i ? ",\n    {\n" : "\n    {\n";
        out += "      \"code\": " + json_string(r.country.code) + ",\n";
        out += "      \"name\": " + json_string(r.country.name) + ",\n";
        out += "      \"locale\": " + json_string(r.country.posix_locale()) + ",\n";
        out += "      \"time_zone\": " + json_string(r.country.zone) + ",\n";
        out += std::string("      \"result\": \"") + result(r.outcome) + "\",\n";
        out += "      \"checked\": " + parts(applied && checked.language, applied && checked.zone) + ",\n";
        out += "      \"reason\": " + text(r.reason.empty() ? r.missing : r.reason) + ",\n";
        out += "      \"tests_run\": " + number(applied ? r.ran : -1) + ",\n";
        out += "      \"differences\": " + differences(r) + "\n    }";
    }
    out += countries.empty() ? "],\n" : "\n  ],\n";
    out += "  \"dates\": [";
    for (size_t i = 0; i < dates.size(); ++i) {
        const CountryReport& r = dates[i];
        out += i ? ",\n    {\n" : "\n    {\n";
        out += "      \"name\": " + text(r.day->name) + ",\n";
        out += "      \"date\": " + json_string(r.day->date()) + ",\n";
        out += "      \"hour\": " + std::to_string(r.day->hour) + ",\n";
        out += "      \"time_zone\": " + text(r.day->zone) + ",\n";
        out += std::string("      \"result\": \"") + result(r.outcome) + "\",\n";
        out += "      \"reason\": " + text(r.reason.empty() ? r.missing : r.reason) + ",\n";
        out += "      \"tests_run\": " + number(r.outcome != Outcome::not_applied ? r.ran : -1) + ",\n";
        out += "      \"differences\": " + differences(r) + "\n    }";
    }
    out += dates.empty() ? "],\n" : "\n  ],\n";
    out += "  \"places\": [";
    for (size_t i = 0; i < places.size(); ++i) {
        const CountryReport& r = places[i];
        out += i ? ",\n    {\n" : "\n    {\n";
        out += "      \"name\": " + json_string(r.place) + ",\n";
        out += std::string("      \"result\": \"") + result(r.outcome) + "\",\n";
        out += "      \"reason\": " + text(r.reason.empty() ? r.missing : r.reason) + ",\n";
        out += "      \"tests_run\": " + number(r.outcome != Outcome::not_applied ? r.ran : -1) + ",\n";
        out += "      \"failed_once\": " + array(r.once, name) + ",\n";
        out += "      \"differences\": " + differences(r) + "\n    }";
    }
    out += places.empty() ? "],\n" : "\n  ],\n";
    out += "  \"hidden_locales\": " + array(hidden_locales, name) + ",\n";
    out += "  \"summary\": " + totals(countries) + ",\n";
    out += "  \"dates_summary\": " + totals(dates) + ",\n";
    out += "  \"places_summary\": " + totals(places) + ",\n";
    return out + "  \"exit_code\": " + std::to_string(exit_code) + "\n}\n";
}

}  // namespace rse
