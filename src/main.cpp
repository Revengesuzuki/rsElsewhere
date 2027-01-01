// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include <algorithm>
#include <charconv>
#include <climits>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <tuple>
#include <unistd.h>
#include <utility>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#include "check.hpp"
#include "find_command.hpp"
#include "json.hpp"
#include "logs.hpp"
#include "paths.hpp"
#include "known.hpp"
#include "summary.hpp"

#ifndef RSE_VERSION
#define RSE_VERSION "dev"
#endif

namespace fs = std::filesystem;
using namespace rse;

namespace {

constexpr int kSame = 0, kDiffers = 1, kUsage = 2, kIncomplete = 3, kNoBaseline = 4, kInternal = 5, kStopped = 130;

constexpr const char* kHelp = R"(Usage:
  rselsewhere check [options] [-- <test command>]   run in a copy, so that the
                                                    project is not touched
  rselsewhere [options] -- <test command>           run in the project itself
  rselsewhere list [--tier NAME]                    print the countries
  rselsewhere doctor                                what this computer supports

Runs your tests with other countries' language, number, date and time zone
settings, or on another date, and lists the tests that only fail there.

  rselsewhere check
  rselsewhere check --dates all -- cargo test
  rselsewhere -- npm test
  rselsewhere --countries TR,EG,CH:fr -- mvn test
  rselsewhere --only EG:language -- pytest

Without a command, check looks for one in files like package.json, says which it
found and asks you to choose if there are several.

Options:
  --countries A,B    country codes, with an optional language (CH:fr)
  --tier NAME        quick (12, default), standard (35) or world (250)
  --only PART        change only the "language" or only the "zone";
                     EG:language does that for one country
  --dates A,B        special days: leap-day, year-end, new-year, month-end,
                     no-midnight, clock-back, all of them (all), or a date like
                     2028-02-29. 2028-02-29T23 starts at 23:00 and not at noon.
                     Without --countries or --tier, only these are tried
  --places A,B       another computer: temp-with-space, one-cpu, or all.
                     Alone, like --dates, it leaves the countries out
  --lang NAME        java, kotlin, scala, js, python, cpp, csharp, go, rust, php,
                     ruby, swift, dart, r, elixir, lua, perl or other;
                     detected by default
  --jobs N           try N countries at a time, each in its own copy of the project
  --junit PATH       also read JUnit XML or TRX from this file or folder
  --logs DIR         keep the full output of every run
  --json FILE        write the results as JSON; "-" prints them instead of the report
  --summary FILE     add a Markdown report to the end of this file
  --save-known FILE  write the differences of this run to a file
  --known FILE       differences in this file are shown as known and do not count
                     for the exit code
  --copy             the tests run in a copy of the project. "check" does that
                     unless you add --here
  --sets-locale      C, C++ and Lua: the tests call setlocale(LC_ALL, "") or
                     os.setlocale("") themselves
  --timeout SECONDS  per run; default is ten times the normal run
  --explain          say what the countries have in common in which a test fails,
                     such as a comma as the decimal mark, and where to look in
                     the code. Tries up to 10 more countries for the language
                     and 10 for the time zone
  --no-cause         skip the two extra runs that name the cause
  --list, --doctor, --version, --help

Exit codes: 0 no difference, 1 differences found, 2 wrong usage, 3 some countries
could not be checked fully, 4 the tests already fail at home, 5 internal error,
130 stopped. With both 1 and 3 it is 1. Dates and places count like countries.
)";

struct UsageError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

std::string self_path(const char* argv0) {
#ifdef __APPLE__
    char buf[PATH_MAX];
    uint32_t size = sizeof buf;
    if (_NSGetExecutablePath(buf, &size) == 0) return buf;
#else
    std::error_code ec;
    if (auto p = fs::read_symlink("/proc/self/exe", ec); !ec) return p.string();
#endif
    return argv0;
}

Country parse_country(const std::string& spec) {
    if (auto c = find_country(spec)) return *c;
    auto lower = [](std::string s) {
        for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        return s;
    };
    for (const auto& c : all_countries())
        if (lower(std::string(c.name)) == lower(spec))
            throw UsageError("countries go by their two-letter codes. " + std::string(c.name) + " is " + std::string(c.code));
    throw UsageError("unknown country \"" + spec + "\", see rselsewhere list --tier world");
}

int positive(const std::string& s, const char* problem) {
    int n = 0;
    auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), n);
    if (ec != std::errc() || end != s.data() + s.size() || n <= 0) throw UsageError(problem);
    return n;
}

const std::vector<std::string> kOptions = {"--countries", "--tier", "--only", "--dates", "--places", "--lang", "--jobs", "--junit", "--logs", "--json",
                                           "--summary", "--known", "--save-known", "--copy", "--here", "--sets-locale", "--timeout", "--explain", "--no-cause", "--list", "--doctor",
                                           "--version", "--help"};

// "--country" -> "--countries". Empty when nothing is close.
std::string similar_option(const std::string& wrong) {
    std::string best;
    size_t closest = 4;
    for (const auto& option : kOptions) {
        std::vector<size_t> row(option.size() + 1);
        for (size_t j = 0; j < row.size(); ++j) row[j] = j;
        for (size_t i = 1; i <= wrong.size(); ++i) {
            size_t corner = row[0];
            row[0] = i;
            for (size_t j = 1; j < row.size(); ++j) {
                const size_t changed = corner + (wrong[i - 1] != option[j - 1]);
                corner = row[j];
                row[j] = std::min({row[j] + 1, row[j - 1] + 1, changed});
            }
        }
        if (row.back() < closest) closest = row.back(), best = option;
    }
    return best;
}

struct Arguments {
    Options options;
    bool list = false, doctor = false, check = false;
};

Arguments parse(int argc, char** argv) {
    Arguments a;
    Tier tier = Tier::quick;
    std::string chosen;  // the option that picked the countries
    auto choose = [&](const std::string& option) {
        if (!chosen.empty() && chosen != option) throw UsageError(chosen + " and " + option + " cannot be combined");
        chosen = option;
    };
    int i = 1;
    if (argc > 1) {
        const std::string word = argv[1];
        a.check = word == "check", a.list = word == "list", a.doctor = word == "doctor";
        if (a.check || a.list || a.doctor) ++i;
        a.options.in_copy = a.check;
    }
    std::optional<std::string> joined;  // the 2 of --jobs=2
    auto value = [&](const std::string& name) -> std::string {
        if (joined) return *std::exchange(joined, std::nullopt);
        if (i + 1 >= argc) throw UsageError(name + " needs a value");
        return argv[++i];
    };
    for (; i < argc; ++i) {
        std::string arg = argv[i];
        if (const size_t equals = arg.find('='); arg.rfind("--", 0) == 0 && equals != std::string::npos) {
            joined = arg.substr(equals + 1);
            arg.erase(equals);
        }
        if (arg == "--") {
            a.options.command.assign(argv + i + 1, argv + argc);
            break;
        }
        if (arg == "--countries") {
            choose(arg);
            std::string all = value(arg) + ",";
            for (size_t p = 0, c; (c = all.find(',', p)) != std::string::npos; p = c + 1)
                if (c > p) a.options.countries.push_back(parse_country(all.substr(p, c - p)));
        } else if (arg == "--tier") {
            choose(arg);
            std::string t = value(arg);
            if (t == "quick") tier = Tier::quick;
            else if (t == "standard") tier = Tier::standard;
            else if (t == "world") tier = Tier::world;
            else throw UsageError("--tier takes quick, standard or world");
        } else if (arg == "--only") {
            std::string spec = value(arg);
            if (spec == "language" || spec == "zone") {
                a.options.parts = {spec == "language", spec == "zone"};
                continue;
            }
            choose(arg);
            size_t colon = spec.rfind(':');
            std::string part = colon == std::string::npos ? "" : spec.substr(colon + 1);
            if (part != "language" && part != "zone") throw UsageError("--only takes zone, language, or one country with a part: NP:zone");
            a.options.countries = {parse_country(spec.substr(0, colon))};
            a.options.parts = {part == "language", part == "zone"};
        } else if (arg == "--dates") {
            try {
                a.options.days = parse_days(value(arg), std::time(nullptr));
            } catch (const std::invalid_argument& e) {
                throw UsageError(e.what());
            }
        } else if (arg == "--places") {
            const auto& known = place_names();
            std::string all = value(arg) + ",";
            for (size_t p = 0, c; (c = all.find(',', p)) != std::string::npos; p = c + 1) {
                const std::string name = all.substr(p, c - p);
                if (name == "all") a.options.places = known;
                else if (std::find(known.begin(), known.end(), name) != known.end()) a.options.places.push_back(name);
                else if (!name.empty()) throw UsageError("--places takes temp-with-space, one-cpu or all");
            }
            if (a.options.places.empty()) throw UsageError("--places takes temp-with-space, one-cpu or all");
        } else if (arg == "--lang") {
            std::string name = value(arg);
            a.options.language = parse_language(name);
            a.options.lang_given = name;
            if (!a.options.language) throw UsageError("--lang takes java, kotlin, scala, js, python, cpp, csharp, go, rust, php, ruby, "
                                                          "swift, dart, r, elixir, lua, perl or other");
        } else if (arg == "--junit") {
            a.options.junit.push_back(fs::absolute(value(arg)));
        } else if (arg == "--logs") {
            a.options.logs = fs::absolute(value(arg));
        } else if (arg == "--json") {
            const std::string file = value(arg);
            a.options.json = file == "-" ? file : fs::absolute(file).string();
        } else if (arg == "--summary") {
            a.options.summary = fs::absolute(value(arg)).string();
        } else if (arg == "--known") {
            a.options.known = fs::absolute(value(arg)).string();
        } else if (arg == "--save-known") {
            a.options.save_known = fs::absolute(value(arg)).string();
        } else if (arg == "--copy") {
            a.options.in_copy = true;
        } else if (arg == "--here") {
            a.options.in_copy = false;
        } else if (arg == "--sets-locale") {
            a.options.sets_locale = true;
        } else if (arg == "--jobs") {
            a.options.jobs = positive(value(arg), "--jobs takes a whole number");
        } else if (arg == "--timeout") {
            a.options.timeout = std::chrono::seconds(positive(value(arg), "--timeout takes a whole number of seconds"));
        } else if (arg == "--no-cause") {
            a.options.find_cause = false;
        } else if (arg == "--explain") {
            a.options.explain = true;
        } else if (arg == "--list") {
            a.list = true;
        } else if (arg == "--doctor") {
            a.doctor = true;
        } else if (arg.rfind('-', 0) != 0) {
            throw UsageError("put -- before your test command: rselsewhere " + std::string(a.check ? "check " : "") + "-- " + arg + " ...");
        } else {
            const std::string similar = similar_option(arg);
            throw UsageError("unknown option " + arg + (similar.empty() ? ", see rselsewhere --help" : ", did you mean " + similar + "?"));
        }
        if (joined) throw UsageError(arg + " takes no value");
    }
    if (a.options.countries.empty() && ((a.options.days.empty() && a.options.places.empty()) || !chosen.empty() || !(a.options.parts.language && a.options.parts.zone))) a.options.countries = countries_in(tier);
    return a;
}

struct Style {
    bool on = isatty(STDOUT_FILENO) && env_or_empty("NO_COLOR").empty();
    std::string red(const std::string& s) const { return on ? "\033[31m" + s + "\033[0m" : s; }
    std::string dim(const std::string& s) const { return on ? "\033[2m" + s + "\033[0m" : s; }
};

size_t width(const std::string& s) {
    return static_cast<size_t>(std::count_if(s.begin(), s.end(), [](char c) { return (c & 0xC0) != 0x80; }));
}

std::string pad(const std::string& s, size_t to) { return s + std::string(to > width(s) ? to - width(s) : 1, ' '); }

std::string quoted(const std::vector<std::string>& command) {
    std::string out;
    for (const auto& arg : command) {
        if (!out.empty()) out += ' ';
        bool plain = !arg.empty() && arg.find_first_of(" \t\n\"'\\$`&|;<>()*?[]#~!{}") == std::string::npos;
        if (plain) {
            out += arg;
            continue;
        }
        out += '\'';
        for (char c : arg) out += c == '\'' ? std::string("'\\''") : std::string(1, c);
        out += '\'';
    }
    return out;
}

std::string label(const Country& c) {
    auto standard = find_country(c.code);
    return standard && standard->language != c.language ? c.name + " (" + c.language + ")" : c.name;
}

std::string spec(const Country& c) {
    auto standard = find_country(c.code);
    return standard && standard->language != c.language ? c.code + ":" + c.language : c.code;
}

std::string listed(const std::vector<std::string>& codes) {
    std::string out;
    for (size_t i = 0; i < codes.size() && i < 12; ++i) out += (i ? " " : "") + codes[i];
    return out + (codes.size() > 12 ? " and " + std::to_string(codes.size() - 12) + " more" : "");
}

// GitHub Actions takes a line that starts with two colons for a command, also behind spaces. Names come from the project.
std::string harmless(const std::string& line) {
    return line.rfind("::", 0) == 0 && !env_or_empty("GITHUB_ACTIONS").empty() ? "\\" + line : line;
}

void print_explanations(const std::vector<Explanation>& all, const Style& style) {
    for (const Explanation& e : all) {
        std::cout << "\n" << (e.tests.size() == 1 ? "1 test fails" : std::to_string(e.tests.size()) + " tests fail");
        const std::string part = e.part == "language" ? "language" : "time zone";
        if (e.by_chance) {
            std::cout << " in one country only, and passed there on another try. That looks like chance, not like the " << part << ".\n";
        } else if (e.fails_in.empty()) {
            std::cout << " because of the " << part << ", but it could not be compared with other countries.\n";
        } else if (e.where.empty()) {
            std::cout << " because of the " << part << ", but nothing that I know of sets these countries apart.\n";
        } else if (e.where.size() > 4) {
            std::cout << " because of the " << part << ". " << e.where.size() << " explanations are left, and no other country could be tried.\n";
        } else {
            for (size_t i = 0; i < e.where.size(); ++i) std::cout << (i ? "\n  or " : " where ") << e.where[i];
            std::cout << ".\n";
        }
        if (!e.fails_in.empty()) std::cout << style.dim("  Fails in " + std::to_string(e.fails_in.size()) + ": " + listed(e.fails_in) + "\n  Passes in " + std::to_string(e.passes_in.size()) + (e.passes_in.empty() ? "" : ": " + listed(e.passes_in))) << "\n";
        if (!e.example.empty()) std::cout << "  " << e.example << ".\n";
        for (size_t i = 0; i < std::min<size_t>(e.tests.size(), 10); ++i) std::cout << "    " << harmless(one_line(e.tests[i])) << "\n";
        if (e.tests.size() > 10) std::cout << "    and " << e.tests.size() - 10 << " more\n";
        if (e.places.empty()) continue;
        std::cout << "  Lines that depend on it" << (e.places[0].test ? ", all in tests" : "") << ":\n";
        for (size_t i = 0; i < std::min<size_t>(e.places.size(), 6); ++i)
            std::cout << "    " << harmless(one_line(e.places[i].file)) << ":" << e.places[i].line << "  " << style.dim(one_line(e.places[i].text).substr(0, 100)) << "\n";
        if (e.places.size() > 6) std::cout << "    and " << (e.places.size() >= 200 ? "many" : std::to_string(e.places.size() - 6)) << " more\n";
    }
}

void print_differences(const CountryReport& r, const Options& options, const Style& style) {
    std::map<std::string, std::vector<const Difference*>> by_cause;
    for (const auto& d : r.differences)
        if (!d.known) by_cause[d.cause].push_back(&d);
    for (const auto& [cause, tests] : by_cause) {
        // These say something about the time zone and not about the day.
        const size_t shown = r.day && cause == "time zone" ? 3 : 10;
        if (!cause.empty()) std::cout << "  cause: " << cause << "\n";
        for (size_t i = 0; i < std::min(tests.size(), shown); ++i) {
            std::cout << "    " << harmless(one_line(tests[i]->test)) << "\n";
            if (!tests[i]->detail.empty()) std::cout << "      " << style.dim(harmless(tests[i]->detail)) << "\n";
        }
        if (tests.size() > shown) std::cout << "    and " << tests.size() - shown << " more\n";

        std::string which = r.day ? "--dates " + r.day->spec() : !r.place.empty() ? "--places " + r.place : "--countries " + spec(r.country);
        if (cause == "language") which = "--only " + spec(r.country) + ":language";
        if (cause == "time zone" && !r.day) which = "--only " + spec(r.country) + ":zone";
        if (options.sets_locale) which += " --sets-locale";
        if (!options.lang_given.empty()) which += " --lang " + options.lang_given;
        for (const auto& path : options.junit) which += " --junit " + quoted({path.string()});
        std::cout << "    reproduce: rselsewhere " << (options.in_copy ? "check " : "") << which << " -- " << quoted(options.command) << "\n";
    }
}

std::string failed_once(const CountryReport& r, const Style& style) {
    if (r.once.empty()) return "";
    return style.dim(", " + std::to_string(r.once.size()) + " failed once and passed when tried again");
}

std::string duration(std::chrono::milliseconds time) {
    const long seconds = std::chrono::duration_cast<std::chrono::seconds>(time + std::chrono::milliseconds(500)).count();
    return seconds < 120 ? std::to_string(seconds) + " s" : std::to_string((seconds + 30) / 60) + " minutes";
}

// Reasons often differ in nothing but the name of the locale.
std::string without_locale(std::string reason, const Country& c) {
    const std::string name = c.posix_locale();
    if (const size_t at = reason.find(name); at != std::string::npos) reason.erase(at, name.size());
    return reason;
}

// Tries a leap day in the runtime of a language. Returns why that fails, or empty.
std::string no_other_date(Language lang, const fs::path& scratch) {
    if (std::string why = dates_unsupported(lang); !why.empty()) return why;
    const Day day = parse_days("leap-day", std::time(nullptr)).front();
    const auto at = start_of(day);
    if (!at) return "cannot work out when noon is";
    std::string problem;
    const EnvChanges env = clock_env(lang, {}, clock_offset(*at, true), scratch / "seen", scratch, problem);
    return problem.empty() ? probe_date(lang, {}, day.date(), std::nullopt, env, scratch) : problem;
}

int doctor() {
    TempDir scratch;
    LocaleStore locales(scratch.path());
    std::cout << "rselsewhere " << RSE_VERSION << "\n\n";
    const auto countries = countries_in(Tier::quick);
    for (Language lang : {Language::java, Language::javascript, Language::python, Language::cpp, Language::csharp, Language::go,
                          Language::php, Language::ruby, Language::swift, Language::dart, Language::r, Language::elixir,
                          Language::lua, Language::perl}) {
        std::vector<std::string> failed;
        std::string reason;
        for (const auto& c : countries) {
            if (interrupted()) return kStopped;
            std::string why = probe(lang, {}, c, {}, settings_env(lang, c, {}, locales), locales);
            if (!why.empty()) failed.push_back(c.code), reason = why;
            if (why.rfind("could not run", 0) == 0) break;  // not installed
        }
        if (reason.rfind("could not run", 0) == 0) {
            std::cout << pad(std::string(language_name(lang)), 12) << reason << std::endl;
            continue;
        }
        std::cout << pad(std::string(language_name(lang)), 12) << countries.size() - failed.size() << " of "
                  << countries.size() << " quick countries";
        if (!follows(lang, {}).language) std::cout << ", time zone only";
        if (!failed.empty()) {
            std::cout << ", not:";
            for (const auto& f : failed) std::cout << " " << f;
            std::cout << "\n            " << reason;
        }
        const std::string why = no_other_date(lang, scratch.path());
        std::cout << "\n            " << (why.empty() ? "other dates too" : "no other dates: " + why) << std::endl;
    }
    std::cout << pad("Scala", 12) << "the same as Java\n";
    std::cout << pad("Rust", 12) << "depends on the crates in your Cargo.lock\n            other dates too, unless the tests are linked statically\n";
    return kSame;
}

// Never over a file of somebody else. Devices, pipes and empty files have nothing to lose.
bool can_replace(const std::string& file) {
    std::error_code ec;
    if (!fs::is_regular_file(file, ec) || fs::file_size(file, ec) == 0) return true;
    std::string start(200, '\0');
    std::ifstream in(file, std::ios::binary);
    in.read(start.data(), static_cast<std::streamsize>(start.size()));
    return start.find("\"schema_version\"") != std::string::npos && start.find("\"rselsewhere\"") != std::string::npos;
}

// --summary adds to the end, but only of an earlier report or of the page that GitHub shows.
bool can_add(const std::string& file) {
    std::error_code ec;
    if (!fs::is_regular_file(file, ec) || fs::file_size(file, ec) == 0) return true;
    if (const char* page = std::getenv("GITHUB_STEP_SUMMARY"); page && *page && fs::equivalent(file, page, ec)) return true;
    constexpr std::string_view title = "### rsElsewhere";
    std::string start(title.size(), '\0');
    std::ifstream(file, std::ios::binary).read(start.data(), static_cast<std::streamsize>(start.size()));
    return start == title;
}

// A relative TMPDIR, or one with "..", does not show whether it is inside the project.
void settle_temp_folder() {
    for (const char* name : {"TMPDIR", "TMP", "TEMP", "TEMPDIR"}) {
        const char* value = std::getenv(name);
        if (!value || !*value) continue;
        const fs::path folder = value;
        if (folder.is_absolute() && std::find(folder.begin(), folder.end(), "..") == folder.end()) continue;
        std::error_code ec;
        if (const fs::path real = fs::canonical(folder, ec); !ec) setenv(name, real.c_str(), 1);
    }
}

// With "-" the report has moved to stderr, see main().
void write_json(const std::string& file, const std::string& text) {
    if (file == "-") {
        std::fwrite(text.data(), 1, text.size(), stdout);
        return;
    }
    if (!can_replace(file)) throw std::runtime_error(file + " appeared while the tests ran and was not written by --json, so it stays as it is");
    std::ofstream out(file, std::ios::binary);
    if (!(out << text) || !out.flush()) throw std::runtime_error("cannot write " + file);
}

int check(const Options& options) {
    const Style style;
    if (std::string problem = caching_problem(options.command); !problem.empty()) throw UsageError(problem);
    if (std::string problem = sbt_problem(options.command, fs::current_path()); !problem.empty()) throw UsageError(problem);
    if (std::string problem = bazel_problem(options.command, fs::current_path()); !problem.empty()) throw UsageError(problem);
    if (std::string problem = container_problem(options.command); !problem.empty()) throw UsageError(problem);

    // Now, and not after the last test.
    const std::pair<const char*, std::string> written[] = {{"--json", options.json}, {"--summary", options.summary}, {"--save-known", options.save_known}};
    for (size_t i = 0; i < 3; ++i)
        for (size_t k = i + 1; k < 3; ++k)
            if (const auto &a = written[i].second, &b = written[k].second; !a.empty() && a != "-" && !b.empty() && fs::path(a).lexically_normal() == fs::path(b).lexically_normal())
                throw UsageError(std::string(written[i].first) + " and " + written[k].first + " name the same file");
    for (const std::string& file : {options.json, options.summary, options.save_known}) {
        if (file.empty() || file == "-") continue;
        std::error_code ec;
        const bool there = fs::exists(file, ec);
        if (fs::is_directory(file, ec) || (!there && !fs::is_directory(folder_of(fs::path(file)), ec)) || access((there ? fs::path(file) : folder_of(fs::path(file))).c_str(), W_OK) != 0)
            throw UsageError("cannot write " + file);
    }
    if (!options.json.empty() && options.json != "-" && !can_replace(options.json))
        throw UsageError(options.json + " was not written by --json, so it stays as it is. Delete it or choose another name");
    if (!options.summary.empty() && !can_add(options.summary))
        throw UsageError(options.summary + " was not written by --summary, so nothing is added to it. Choose another name");
    if (options.logs) {
        if (std::error_code ec; fs::create_directories(*options.logs, ec), ec || access(options.logs->c_str(), W_OK) != 0)
            throw UsageError("cannot write to " + options.logs->string());
        std::vector<std::string> names = {"baseline"};
        for (const Country& c : all_countries()) names.push_back(c.code);
        for (const Day& day : options.days) names.push_back(log_name(day));
        names.insert(names.end(), options.places.begin(), options.places.end());
        if (const std::string file = foreign_log(*options.logs, names); !file.empty())
            throw UsageError(file + " was not written by --logs or was changed since, so it stays as it is. Delete it or choose another folder");
    }

    const FolderLock lock(fs::current_path());
    if (lock.taken())
        throw UsageError("another rselsewhere is running in this folder. Their test reports would get mixed up");
    Checker checker(options);
    Known known;
    try {
        if (!options.known.empty()) known = read_known(options.known);
        if (!options.save_known.empty() && fs::exists(options.save_known)) read_known(options.save_known);
    } catch (const std::runtime_error& e) {
        throw UsageError(e.what());
    }
    auto project_files = [&] {
        TreeState files = tree_state(checker.project());
        if (!options.logs) return files;
        const fs::path logs = folder_of((*options.logs / "").lexically_normal());
        const std::string ours = logs.lexically_relative(checker.project()).string();
        std::erase_if(files, [&](const auto& f) { return f.first == ours || f.first.rfind(ours + "/", 0) == 0; });
        return files;
    };
    TreeState before;
    if (options.in_copy) {
        if (std::string why = checker.isolate(); !why.empty())
            throw UsageError(
                "the tests cannot run in a copy: " + why + "." +
                (why.find("contains the path") != std::string::npos && mounts_need_profile()
                     ? "\nThis system stops rselsewhere from putting the copy at that path. To allow it, see\n"
                       "https://github.com/Revengesuzuki/rsElsewhere#allow-mounts-on-ubuntu"
                     : "") +
                (checker.cmake_build().empty()
                     ? ""
                     : "\nCMake has to build again in the copy. Put that into the command, with the options you use:\n  rselsewhere check -- " +
                           quoted({"sh", "-c", "cmake -B " + checker.cmake_build() + " && cmake --build " + checker.cmake_build() +
                                                   " && ctest --test-dir " + checker.cmake_build() + " --output-on-failure"})) +
                "\nAdd --here to run them in this folder itself. In a fresh clone of the project that does no harm");
        if (interrupted()) return kStopped;
        before = project_files();
        std::cout << style.dim("The tests run in a copy of " + checker.project().string()) << "\n";
        if (const auto names = checker.left_out(); !names.empty())
            std::cout << style.dim("Not copied, because your build tool makes " + std::string(names.size() == 1 ? "it" : "them") +
                                   " again: " + full_name(names[0]) + (names.size() == 1 ? "" : " and " + std::to_string(names.size() - 1) + " more")) << "\n";
        if (const std::string env = checker.way_back(); !env.empty())
            std::cout << "The project is installed in " << full_name(env) << " with a link to its folder,\nso the tests may use the original files and not the copy.\n";
    }
    auto untouched = [&] {
        if (!options.in_copy) return;
        const auto [count, name] = changed_files(before, project_files());
        if (count)
            std::cout << style.red((count == 1 ? "1 file in your project changed meanwhile: " + full_name(name) + "."
                                               : std::to_string(count) + " files in your project changed meanwhile, " + full_name(name) + " among them."))
                      << style.dim(" If that was not you, a test wrote there by another way.") << "\n";
        else std::cout << style.dim("No file in your project was changed.") << "\n";
    };
    size_t column = 26;
    for (const Day& day : options.days) column = std::max(column, day.label().size() + 2);
    std::cout << pad("Your settings", column) << std::flush;
    if (style.on) std::cout << style.dim("running the tests twice") << std::flush;
    Baseline base = checker.baseline();
    if (options.parts.zone && checker.pinned().zone.empty()) base.own_zone = checker.pinned().own_zone, base.test_files = checker.pinned().test_files;
    if (style.on) std::cout << "\r\033[K" << pad("Your settings", column) << std::flush;
    auto show_output = [&] {
        if (!base.output.empty()) std::cout << "\nThe end of its output:\n\n" << style.dim(base.output) << "\n";
    };
    if (interrupted()) {
        std::cout << "stopped\n";
        show_output();
        untouched();
        return kStopped;
    }
    std::vector<CountryReport> reports;
    std::vector<Explanation> why;
    auto finish = [&](int code) {
        if (!options.json.empty())
            write_json(options.json, json_report(options, checker.language(), checker.checked(), base, reports,
                                                 checker.hidden_locales(), code, RSE_VERSION, why));
        for (const auto& log : checker.unsaved_logs())
            std::cout << log << " was not saved, because another file of that name is in the folder of --logs.\n";
        if (!options.summary.empty()) {
            if (!can_add(options.summary)) throw std::runtime_error(options.summary + " appeared while the tests ran and was not written by --summary, so nothing is added to it");
            std::ofstream out(options.summary, std::ios::binary | std::ios::app);
            if (!(out << markdown_report(checker.language(), base, reports, why)) || !out.flush())
                throw std::runtime_error("cannot write " + options.summary);
        }
        return code;
    };
    if (!base.usable) {
        std::cout << "cannot start: " << base.problem << "\n";
        show_output();
        if (options.in_copy) std::cout << style.dim("If they pass in the project itself, add --here.") << "\n";
        untouched();
        return finish(kNoBaseline);
    }
    if (base.failures.empty()) std::cout << "passed";
    else std::cout << base.failures.size() << " already failing, ignored below";
    if (!base.flaky.empty()) std::cout << ", " << base.flaky.size() << " flaky and ignored";
    std::cout << " (" << language_name(checker.language()) << ")\n";
    size_t shown = 0;
    for (const auto& [test, detail] : base.failures) {
        if (shown++ == 5) break;
        std::cout << style.dim("    " + harmless(one_line(test))) << "\n";
    }
    if (base.failures.size() > 5) std::cout << style.dim("    and " + std::to_string(base.failures.size() - 5) + " more") << "\n";
    if (!base.named) std::cout << style.dim("  No test names found in the output, so only exit codes are compared.") << "\n";

    const bool abroad = !options.countries.empty();
    if (abroad && options.parts.language && checker.cpp_helper_missing() && !options.sets_locale)
        std::cout << style.dim("  These tests did not load rselsewhere.hpp, so only the time zone counts as checked.\n"
                               "  If they call setlocale(LC_ALL, \"\") themselves, add --sets-locale.") << "\n";
    if (abroad && options.parts.language && checker.lua_unsure())
        std::cout << style.dim("  Lua ignores the system language unless the tests call os.setlocale(\"\"), so only the time zone\n"
                               "  counts as checked. If they do, add --sets-locale.") << "\n";
    for (const auto& [file, part, wanted] : {std::tuple(checker.pinned().language, "language", abroad && options.parts.language),
                                             std::tuple(checker.pinned().zone, "time zone", options.parts.zone)})
        if (wanted && !file.empty())
            std::cout << style.dim("  " + full_name(file) + " fixes the " + part + ", so it does not count as checked.") << "\n";
    if (!base.own_zone.empty()) {
        std::cout << style.dim("  " + std::to_string(base.own_zone.size()) + " of " + std::to_string(base.test_files) + " test files " + (base.own_zone.size() == 1 ? "sets" : "set") +
                               " a time zone, so tests in there did not see ours:") << "\n";
        const size_t most = base.own_zone.size() > 6 ? 5 : base.own_zone.size();
        for (size_t i = 0; i < most; ++i) std::cout << style.dim("    " + harmless(full_name(base.own_zone[i]))) << "\n";
        if (most < base.own_zone.size()) std::cout << style.dim("    and " + std::to_string(base.own_zone.size() - most) + " more") << "\n";
    }
    if (checker.language() == Language::other)
        std::cout << style.dim("  Unknown language, so nothing confirms that the tests see the settings. Try --lang.") << "\n";

    const auto expected = base.elapsed * static_cast<long>(options.countries.size() + options.days.size());
    if (expected > std::chrono::minutes(2) && options.jobs == 1)
        std::cout << style.dim("  One run takes " + duration(base.elapsed) + ", so expect at least " + duration(expected) +
                               ".\n  Fewer countries: --countries XX,YY. Two runs less for each country with differences: --no-cause") << "\n";

    const Follows follows = checker.follows();
    const bool everything = abroad && options.parts.language && options.parts.zone;
    const bool unreachable = everything && !follows.language && !follows.zone;
    if (unreachable) {
        std::cout << "NOT APPLIED to any country: " << follows.note << "\n";
        if (options.days.empty() && options.places.empty()) return finish(kIncomplete);
    }
    if (everything && !follows.note.empty())
        std::cout << style.dim("  Only the " + std::string(follows.zone ? "time zone" : "language") + " is checked: " +
                               follows.note + ".") << "\n";

    std::vector<std::optional<CountryReport>> early(options.countries.size());
    if (options.jobs > 1 && early.size() > 1 && !unreachable) {
        const std::string problem = checker.prepare_copies();
        if (interrupted()) return std::cout << "stopped\n", kStopped;
        if (problem.empty()) {
            std::cout << style.dim("  " + std::to_string(checker.copies()) + " countries at a time, each in its own copy.") << std::endl;
            early = checker.check_in_copies(base, [&](size_t done) {
                if (style.on) std::cout << "\r  " << done << " of " << early.size() << " tried" << std::flush;
            });
            if (style.on) std::cout << "\r\033[K";
        } else {
            std::cout << style.dim("  One country at a time: " + problem + ".") << "\n";
        }
    }

    // "--only zone" says nothing about a difference that the language made.
    const Parts part = checker.checked();
    const bool partly = (follows.language && !part.language) || (follows.zone && !part.zone);
    size_t gone = 0, unsure = 0;
    int all_known = 0, differs = 0, skipped = 0, incomplete = 0, only_crowded = 0, no_locale = 0;
    std::string last_reason;
    const size_t countries = unreachable ? 0 : options.countries.size();
    if (unreachable) skipped = static_cast<int>(options.countries.size());
    const size_t dates = countries + options.days.size();
    for (size_t i = 0; i < dates + options.places.size(); ++i) {
        const Day* day = i < countries || i >= dates ? nullptr : &options.days[i - countries];
        const std::string* place = i < dates ? nullptr : &options.places[i - dates];
        std::string shown = place ? *place : day ? day->label() : label(options.countries[i]);
        if (place) std::replace(shown.begin(), shown.end(), '-', ' ');
        std::cout << pad(shown, column) << std::flush;
        // What went wrong in a copy may be the crowd's fault, so it is tried again alone.
        const bool tried = !day && !place && early[i];
        CountryReport r = place ? checker.check_place(*place, base) : day ? checker.check(*day, base) : tried ? *early[i] : checker.check(options.countries[i], base);
        only_crowded += !day && !place && checker.copies() && !tried && r.outcome == Outcome::same;
        if (interrupted()) return std::cout << "stopped\n", kStopped;
        r.partly = !day && !place && partly;
        (r.partly ? unsure : gone) += mark_known(r, known);
        reports.push_back(r);
        const auto news = std::count_if(r.differences.begin(), r.differences.end(), [](const auto& d) { return !d.known; });
        switch (r.outcome) {
            case Outcome::same:
                if (checker.language() == Language::other) std::cout << "no difference seen\n";
                else if (!base.named) std::cout << "same exit code" << (r.only.empty() ? "" : ", only the " + r.only + " checked") << failed_once(r, style) << "\n";
                else std::cout << (r.only.empty() ? "" : r.only + " ") << "passed" << failed_once(r, style) << "\n";
                break;
            case Outcome::incomplete:
                ++incomplete;
                std::cout << "INCOMPLETE  " << style.dim(r.missing) << "\n";
                break;
            case Outcome::not_applied:
                ++skipped;
                no_locale += r.reason.rfind("this system has no", 0) == 0;
                if (const std::string reason = without_locale(r.reason, r.country); reason != last_reason) {
                    std::cout << "NOT APPLIED  " << style.dim(full_name(r.reason)) << "\n";
                    last_reason = reason;
                } else {
                    std::cout << "NOT APPLIED  " << style.dim("for the same reason") << "\n";
                }
                break;
            case Outcome::differs:
                if (news == 0) {
                    ++all_known;
                    std::cout << r.differences.size() << " failed only here, " << (r.differences.size() == 1 ? "known" : "all known")
                              << style.dim(r.missing.empty() ? "" : ", " + r.missing) << "\n";
                    break;
                }
                ++differs;
                std::cout << style.red(std::to_string(r.differences.size()) + " failed only here")
                          << style.dim(news == static_cast<long>(r.differences.size()) ? "" : ", " + std::to_string(r.differences.size() - news) + " of them known")
                          << style.dim(r.missing.empty() ? "" : ", " + r.missing) << failed_once(r, style) << "\n";
                print_differences(r, options, style);
                break;
        }
        std::cout << std::flush;
    }
    if (options.explain && differs) {
        why = checker.explain(reports, base, 10, [&](const Country& c) {
            if (style.on) std::cout << "\r\033[K" << style.dim("  looking for the reason: " + label(c)) << std::flush;
        });
        if (style.on) std::cout << "\r\033[K";
        if (interrupted()) return std::cout << "stopped\n", kStopped;
        print_explanations(why, style);
    }
    std::cout << "\n" << options.countries.size() + options.days.size() + options.places.size() - skipped << " checked, " << differs << " with differences";
    if (all_known) std::cout << ", " << all_known << " with known ones only";
    if (incomplete) std::cout << ", " << incomplete << " incomplete";
    if (skipped) std::cout << ", " << skipped << " not applied";
    std::cout << "\n";
    if (no_locale && options.parts.zone)
        std::cout << style.dim("Without those locales you can still check the time zones: add --only zone.") << "\n";
    if (only_crowded)
        std::cout << style.dim(std::to_string(only_crowded) + " went wrong in a copy and passed alone, so --jobs may not suit these tests.") << "\n";
    if (const auto& hidden = checker.hidden_locales(); !hidden.empty())
        std::cout << style.dim("The tests could not see " + std::to_string(hidden.size()) + " installed locales, " + hidden[0] +
                               " among them. A test that asks for one of those by name fails because of that.") << "\n";
    if (gone)
        std::cout << style.dim(std::to_string(gone) + (gone == 1 ? " known difference" : " known differences") + " did not come back. --save-known with the same file cleans up.") << "\n";
    if (unsure)
        std::cout << style.dim(std::to_string(unsure) + (unsure == 1 ? " known difference" : " known differences") +
                               " did not come back, but only the " + (part.zone ? "time zone" : "language") + " was checked. The file keeps " +
                               (unsure == 1 ? "it" : "them") + ".") << "\n";
    untouched();
    if (!options.save_known.empty()) {
        if (!options.known.empty() && options.known != options.save_known) known.clear();
        std::error_code ec;
        if (fs::exists(options.save_known, ec)) known = read_known(options.save_known);
        learn(known, reports);
        write_known(options.save_known, known);
        size_t count = 0, unnamed = 0;
        for (const auto& [where, tests] : known) count += tests.size();
        for (auto& r : reports) {
            mark_known(r, known);
            for (const auto& d : r.differences) unnamed += !d.known;
        }
        std::cout << "Saved " << count << (count == 1 ? " known difference to " : " known differences to ") << options.save_known << "\n";
        if (unnamed) std::cout << style.dim(std::to_string(unnamed) + " have no test name and cannot be saved. They still count.") << "\n";
        else differs = 0;
    }
    return finish(differs ? kDiffers : skipped || incomplete ? kIncomplete : kSame);
}

}  // namespace

int main(int argc, char** argv) {
    try {
        for (int i = 1; i < argc && std::string_view(argv[i]) != "--"; ++i) {
            const std::string_view arg = argv[i];
            if (arg == "--self-probe") return self_probe();
            if (arg == "--self-start" && i + 2 < argc) return self_start(argv[i + 1], argv[i + 2]);
            if (arg == "--self-no-midnight") return self_no_midnight();
            if (arg == "--self-clock-back") return self_clock_back();
            if (arg == "--help" || arg == "-h" || (i == 1 && arg == "help")) return std::cout << kHelp, 0;
            if (arg == "--version" || (i == 1 && arg == "version")) return std::cout << "rselsewhere " << RSE_VERSION << "\n", 0;
        }
        set_self_path(self_path(argv[0]));
        install_signal_handlers();
        settle_temp_folder();

        Arguments a = parse(argc, argv);
        if (a.list) {
            for (const auto& c : a.options.countries)
                std::cout << c.code << "  " << pad(c.name, 34) << pad(c.posix_locale(), 10) << c.zone << "\n";
            return 0;
        }
        if (a.doctor) return doctor();
        if (a.check && a.options.command.empty()) {
            const auto found = find_commands(fs::current_path());
            if (found.empty()) throw UsageError("found no test command here. Name it: rselsewhere check -- npm test");
            if (found.size() > 1) {
                std::string text = "several test commands are possible here. Choose one:";
                for (const auto& f : found) text += "\n  rselsewhere check -- " + quoted(f.command) + "    (" + f.file + ")";
                throw UsageError(text);
            }
            a.options.command = found[0].command;
            (a.options.json == "-" ? std::cerr : std::cout) << "Test command: " << quoted(found[0].command) << " (from " << found[0].file << ")\n";
        }
        if (a.options.command.empty()) throw UsageError("no test command given. Name one, as in: rselsewhere -- npm test\nOr let \"rselsewhere check\" find it and run it in a copy");
        if (a.options.json == "-") std::cout.rdbuf(std::cerr.rdbuf());
        return check(a.options);
    } catch (const UsageError& e) {
        std::cerr << "rselsewhere: " << e.what() << "\n";
        return kUsage;
    } catch (const std::exception& e) {
        std::cerr << "rselsewhere: " << e.what() << "\n";
    }
    return kInternal;
}
