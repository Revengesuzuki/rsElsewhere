// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "dates.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>

#include "countries.hpp"
#include "go_clock.hpp"

namespace fs = std::filesystem;

namespace rse {
namespace {

#ifdef RSE_CLOCK
constexpr unsigned char kClock[] = {
#include "clock_bytes.inc"
};
#endif

// Days since 1970. The calendar of C++20 is missing in the compiler that builds the download.
long serial(const Day& d) {
    std::tm t{};
    t.tm_year = d.year - 1900, t.tm_mon = d.month - 1, t.tm_mday = d.day;
    return static_cast<long>(timegm(&t) / 86400);
}

void set_date(Day& d, long to) {
    const std::time_t at = static_cast<std::time_t>(to) * 86400;
    std::tm t{};
    gmtime_r(&at, &t);
    d.year = t.tm_year + 1900, d.month = t.tm_mon + 1, d.day = t.tm_mday;
}

std::optional<Day> read_date(const std::string& s) {
    Day d;
    auto part = [&](size_t at, size_t length, int& out) {
        const char* end = s.data() + at + length;
        const auto r = std::from_chars(s.data() + at, end, out);
        return r.ec == std::errc() && r.ptr == end;
    };
    if (s.size() != 10 || s[4] != '-' || s[7] != '-') return std::nullopt;
    if (!part(0, 4, d.year) || !part(5, 2, d.month) || !part(8, 2, d.day) || d.month < 1 || d.day < 1) return std::nullopt;
    // Some runtimes still count in 32 bits, and that ends in January 2038.
    if (d.year < 1971 || d.year > 2037) return std::nullopt;
    Day same = d;
    set_date(same, serial(d));
    if (same.day != d.day || same.month != d.month) return std::nullopt;  // 30 February
    return d;
}

// The next such day after today. The 1 January that still belongs to the last ISO week of
// the old year, and the 31 December that already belongs to the first week of the new one,
// show more mistakes than others.
std::optional<Day> named_day(const std::string& name, std::time_t now) {
    Day d{name, 0, 0, 0};
    const long today = static_cast<long>(now / 86400);
    if (name == "no-midnight" || name == "clock-back") {
        const RunResult r = run_process({self_path(), "--self-" + name}, {}, std::chrono::seconds(60));
        std::istringstream words(r.output);
        std::string date, zone;
        if (!(words >> date >> d.hour >> zone)) return std::nullopt;
        const auto found = read_date(date);
        if (!found) return std::nullopt;
        d.year = found->year, d.month = found->month, d.day = found->day, d.zone = zone;
        return d;
    }
    for (long t = today + 1; t < today + 366 * 13; ++t) {
        set_date(d, t);
        const long w = (t + 3) % 7 + 1;  // Monday is 1, and 1 January 1970 was a Thursday
        if (name == "leap-day" ? d.month == 2 && d.day == 29
            : name == "month-end" ? d.month == 1 && d.day == 31
            : name == "year-end" ? d.month == 12 && d.day == 31 && w <= 3
                                 : d.month == 1 && d.day == 1 && w >= 5)
            return d;
    }
    return std::nullopt;
}

constexpr const char* kNames[] = {"leap-day", "year-end", "new-year", "month-end", "no-midnight", "clock-back"};

std::string base_name(const std::string& path) { return path.substr(path.find_last_of('/') + 1); }

bool starts_with_one_of(const std::string& s, std::initializer_list<const char*> starts) {
    return std::any_of(starts.begin(), starts.end(), [&](const char* p) { return s.rfind(p, 0) == 0; });
}

}  // namespace

std::string Day::date() const {
    char text[40];
    std::snprintf(text, sizeof text, "%04d-%02d-%02d", year, month, day);
    return text;
}

std::string Day::when() const {
    return hour == 12 ? date() : date() + (hour < 10 ? "T0" : "T") + std::to_string(hour);
}

std::string Day::spec() const { return when() + (zone.empty() ? "" : "@" + zone); }

std::string Day::label() const {
    std::string words = name;
    std::replace(words.begin(), words.end(), '-', ' ');
    return (words.empty() ? "" : words + ", ") + date() + (hour == 12 ? "" : " " + std::to_string(hour) + ":00") + (zone.empty() ? "" : " in " + zone);
}

Day ordinary_day(const Day& day) {
    Day out = day;
    out.name.clear();
    // Away from the nearest end of a month.
    set_date(out, serial(day) + (day.day <= 14 ? 14 : -14));
    return out;
}

std::vector<Day> parse_days(const std::string& list, std::time_t now) {
    std::vector<Day> out;
    std::istringstream parts(list);
    for (std::string part; std::getline(parts, part, ',');) {
        if (part.empty()) continue;
        std::vector<std::string> names;
        if (part == "all") names.assign(std::begin(kNames), std::end(kNames));
        else if (std::find(std::begin(kNames), std::end(kNames), part) != std::end(kNames)) names = {part};
        for (const auto& name : names) {
            const auto day = named_day(name, now);
            if (!day) throw std::invalid_argument("cannot find the next " + name + " here" + (name == "no-midnight" || name == "clock-back" ? ". That needs the time zone data, often in a package called tzdata" : ""));
            out.push_back(*day);
        }
        if (!names.empty()) continue;
        const size_t at = part.find('@');
        std::string date = part.substr(0, at);
        int hour = 12;
        if (date.size() == 13 && date[10] == 'T') {
            const char* end = date.data() + 13;
            const auto r = std::from_chars(date.data() + 11, end, hour);
            if (r.ec == std::errc() && r.ptr == end && hour >= 0 && hour < 24) date.resize(10);
        }
        auto day = read_date(date);
        if (!day)
            throw std::invalid_argument("--dates takes all, leap-day, year-end, new-year, month-end, no-midnight, clock-back, "
                                        "or a date from 1971 to 2037 like 2028-02-29 or 2028-02-29T23");
        day->hour = hour;
        if (at != std::string::npos) {
            day->zone = part.substr(at + 1);
            if (day->zone.empty() || day->zone[0] == '/' || day->zone.find("..") != std::string::npos || !zone_exists(day->zone))
                throw std::invalid_argument("there is no time zone \"" + day->zone + "\" here");
        }
        out.push_back(*day);
    }
    if (out.empty()) throw std::invalid_argument("--dates needs a date or all");
    return out;
}

std::string dates_unsupported(Language lang) {
#ifdef RSE_CLOCK
    (void)lang;
    return {};
#else
    if (lang == Language::go) return {};
    return "only Go tests can be shown another date on this system. For the others use Linux on x86_64 or ARM64";
#endif
}

std::optional<Start> start_of(const Day& day) {
    EnvChanges env;
    if (!day.zone.empty()) env["TZ"] = day.zone;
    const RunResult r = run_process({self_path(), "--self-start", day.date(), std::to_string(day.hour)}, env, std::chrono::seconds(10));
    std::istringstream words(r.output);
    words.imbue(std::locale::classic());
    Start s;
    if (r.exit_code != 0 || !(words >> s.seconds >> s.offset)) return std::nullopt;
    return s;
}

long long clock_offset(const Start& start, bool noon) {
    // Whole or half hours. Python and others keep compiled files under the time of the source, to
    // the second. With just any offset an edited file could look as old as before.
    const long long exact = start.seconds - static_cast<long long>(std::time(nullptr));
    const long long step = noon ? 3600 : 1800;
    const long long rest = ((exact % step) + step) % step;
    return rest ? exact - rest + step : exact;
}

EnvChanges clock_env(Language lang, const std::vector<std::string>& command, long long offset, const fs::path& seen,
                     const fs::path& scratch, std::string& problem) {
    EnvChanges env;
    env["RSELSEWHERE_CLOCK"] = std::to_string(offset);
    env["RSELSEWHERE_CLOCK_SEEN"] = seen.string();
#ifdef RSE_CLOCK
    const fs::path library = scratch / "clock.so";
    if (!fs::exists(library))
        std::ofstream(library, std::ios::binary).write(reinterpret_cast<const char*>(kClock), sizeof kClock);
    const std::string own = env_or_empty("LD_PRELOAD");
    if (library.string().find_first_of(" :") == std::string::npos) env["LD_PRELOAD"] = library.string() + (own.empty() ? "" : ":" + own);
    else if (lang != Language::go) problem = "the temporary folder has a space or a colon in its name. Set TMPDIR to one without";
    // AddressSanitizer refuses to start behind another library.
    const std::string asan = env_or_empty("ASAN_OPTIONS");
    env["ASAN_OPTIONS"] = asan + (asan.empty() ? "" : ":") + "verify_asan_link_order=0";
#endif
    if (lang == Language::javascript) env["UV_USE_IO_URING"] = "0";  // some Node 20 and 21 read file times through it
    if (lang == Language::go) problem = go_clock(command, scratch, env);
    return env;
}

std::string date_missed(Language lang, const std::string& seen) {
    std::istringstream lines(seen);
    for (std::string path; std::getline(lines, path);) {
        const std::string name = base_name(path);
        bool found = false;
        switch (lang) {
            case Language::java: case Language::kotlin: case Language::scala: found = name == "java"; break;
            case Language::javascript: found = starts_with_one_of(name, {"node", "bun", "deno"}); break;
            case Language::python: found = starts_with_one_of(name, {"python", "pypy"}); break;
            case Language::php: found = starts_with_one_of(name, {"php"}); break;
            case Language::ruby: found = starts_with_one_of(name, {"ruby", "java", "truffleruby"}); break;
            case Language::dart: found = starts_with_one_of(name, {"dart", "flutter_tester"}); break;
            case Language::r: found = name == "R"; break;
            case Language::elixir: found = starts_with_one_of(name, {"beam"}); break;
            case Language::lua: found = starts_with_one_of(name, {"lua"}); break;
            case Language::perl: found = starts_with_one_of(name, {"perl"}); break;
            case Language::go: found = path.rfind("go ", 0) == 0; break;
            case Language::csharp:
                found = starts_with_one_of(name, {"dotnet", "testhost"}) || !starts_with_one_of(path, {"/usr/", "/bin/"});
                break;
            // The test program is one of their own, not a tool of the system. A project can be
            // called rust-something or live in /opt, so go by where the tools put it.
            case Language::swift: found = path.find("/.build/") != std::string::npos || name.ends_with(".xctest"); break;
            case Language::rust:
                found = path.find("/deps/") != std::string::npos || path.find("/rustdoctest") != std::string::npos;
                [[fallthrough]];
            case Language::cpp:
                found = found || (!starts_with_one_of(path, {"/usr/bin/", "/usr/lib", "/usr/local/bin/", "/bin/", "/lib", "/nix/"}) &&
                                  name != "ctest" && name != "cmake" && !(lang == Language::rust && starts_with_one_of(name, {"cargo", "rust"})));
                break;
            case Language::other: found = true; break;
        }
        if (found) return {};
    }
    return "no " + (lang == Language::other ? std::string("program") : std::string(language_name(lang)) + " program") +
           " saw the new date. Statically linked programs never do" +
           (runs_on_jvm(lang) ? ", and tests that run inside Maven do not either" : "");
}

int self_start(const std::string& date, const std::string& hour) {
    const auto d = read_date(date);
    if (!d) return 1;
    std::tm t{};
    t.tm_year = d->year - 1900, t.tm_mon = d->month - 1, t.tm_mday = d->day, t.tm_hour = std::atoi(hour.c_str()), t.tm_isdst = -1;
    const int wanted = t.tm_hour;
    std::time_t at = std::mktime(&t);
    // An hour that comes twice: the first time.
    std::tm before{};
    const std::time_t earlier = at - 3600;
    if (localtime_r(&earlier, &before); before.tm_hour == wanted) at = earlier, t = before;
    std::printf("%lld %ld\n", static_cast<long long>(at), t.tm_gmtoff / 60);
    return 0;
}

// Prints the next day that starts at one o'clock somewhere, because the clocks go forward at midnight.
int self_no_midnight() {
    std::set<std::string> zones;
    for (const auto& c : all_countries())
        if (zone_exists(c.zone)) zones.insert(c.zone);
    const long today = static_cast<long>(std::time(nullptr) / 86400);
    std::string best_zone;
    Day best;
    long end = today + 800;
    for (const auto& zone : zones) {
        setenv("TZ", zone.c_str(), 1);
        tzset();
        for (long day = today + 2; day < end; ++day) {
            Day d;
            set_date(d, day);
            std::tm t{};
            t.tm_year = d.year - 1900, t.tm_mon = d.month - 1, t.tm_mday = d.day, t.tm_isdst = -1;
            std::mktime(&t);
            if (t.tm_hour == 0) continue;
            end = day, best = d, best_zone = zone;
            break;
        }
    }
    if (best_zone.empty()) return 1;
    std::printf("%s 12 %s\n", best.date().c_str(), best_zone.c_str());
    return 0;
}

// Prints the next night in which the clocks somewhere go from 2:00 back to 1:00.
int self_clock_back() {
    // The first is where this was measured. The others are for the day its clocks stop changing.
    std::vector<std::string> zones = {"America/New_York"};
    for (const auto& c : all_countries()) zones.push_back(c.zone);
    const std::time_t first = (std::time(nullptr) / 86400 + 2) * 86400;
    auto local = [](std::time_t at) {
        std::tm t{};
        localtime_r(&at, &t);
        return t;
    };
    for (const auto& zone : zones) {
        if (!zone_exists(zone)) continue;
        setenv("TZ", zone.c_str(), 1);
        tzset();
        std::tm last = local(first);
        for (std::time_t at = first + 3600; at < first + 400L * 86400; at += 3600) {
            const std::tm now = local(at);
            if (now.tm_gmtoff == last.tm_gmtoff - 3600 && now.tm_hour == 1 && now.tm_min == 0) {
                const Day d{"", now.tm_year + 1900, now.tm_mon + 1, now.tm_mday};
                std::printf("%s 1 %s\n", d.date().c_str(), zone.c_str());
                return 0;
            }
            last = now;
        }
    }
    return 1;
}

}  // namespace rse
