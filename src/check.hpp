// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#pragma once
#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "copies.hpp"
#include "dates.hpp"
#include "explain.hpp"
#include "results.hpp"
#include "settings.hpp"

namespace rse {

struct Options {
    std::vector<std::string> command;
    std::vector<Country> countries;
    std::vector<Day> days;
    std::vector<std::string> places;  // out of place_names()
    Parts parts;
    std::optional<Language> language;
    std::string lang_given;    // as typed after --lang
    std::vector<std::filesystem::path> junit;
    std::optional<std::filesystem::path> logs;
    std::chrono::seconds timeout{0};  // 0: ten times the normal run, at least a minute
    bool find_cause = true;
    bool explain = false;      // look for what the countries with a difference have in common
    bool in_copy = false;      // never run in the project itself
    std::string known, save_known;  // files with differences that are known
    bool sets_locale = false;  // the user vouches for setlocale() in the tests
    int jobs = 1;              // countries at a time, each in its own copy
    std::string summary;       // file that gets a Markdown report at its end
    std::string json;          // file for the JSON report, "-" for stdout
};

// incomplete: nothing failed, but fewer tests ran than at home.
enum class Outcome { same, differs, incomplete, not_applied };

struct Difference {
    std::string test, detail, cause;
    bool known = false;
};

struct CountryReport {
    Country country;
    std::optional<Day> day;  // set when a date was tried and not a country
    std::string place;       // the same for a place
    std::vector<std::string> once;  // failed at first, but not when tried again
    Outcome outcome = Outcome::same;
    std::string reason;  // why a setting was not applied
    std::string only;    // "time zone" when that is all this language can show
    long ran = -1;       // tests that ran here, -1 when unknown
    std::string missing; // set when fewer tests ran than at home
    std::vector<Difference> differences;
    bool partly = false;  // the language or the time zone was not checked, so a known difference can be there still
};

struct Baseline {
    bool usable = false;
    std::string problem;
    std::string output;  // the last lines of a command that failed
    bool named = false;
    std::map<std::string, std::string> failures;
    std::set<std::string> flaky;
    // Failures whose name has another number in every run, with "#" for the numbers.
    std::set<std::string> renamed;
    std::chrono::milliseconds elapsed{0};
    long ran = -1;
    long skipped = -1;
    long failed = -1;              // as the test tool counts them
    std::map<std::string, std::set<std::string>> numbers;
    std::map<std::string, long> ran_by, failed_by;  // see TestResults
    std::set<std::string> beside;        // with "#" for the numbers
    std::vector<std::string> own_zone;  // files with tests that set a time zone for themselves
    size_t test_files = 0;              // and how many files there are
    int exit_codes[2] = {0, 0};
};

// "a/12/b7" -> "a/#/b#"
// How the log of a run is called, without the ending. Two runs never share one.
std::string log_name(const Country& country);
std::string log_name(const Day& day);

std::string without_numbers(const std::string& name);

// New failures in `run`: absent from the baseline and not flaky.
extern const std::string kCommandItself, kMoreFailed;
std::map<std::string, std::string> new_failures(const Baseline& base, const TestResults& run, int exit_code);

// "3 of 120 tests did not run here", or empty.
std::string missing_tests(const Baseline& base, const TestResults& run);

// "exit code 134, at home 1" when tests fail at home too and the number of failures does not explain the other code, or empty.
std::string other_exit_code(const Baseline& base, const TestResults& run, int exit_code);
// Other things that change when the tests run on another computer.
const std::vector<std::string>& place_names();

std::string last_lines(const std::string& text, size_t count);
std::string cause_of(bool with_language, bool with_zone);

class Checker {
public:
    explicit Checker(const Options& options);
    ~Checker() { set_usual_place(nullptr); }
    Checker(const Checker&) = delete;
    Checker& operator=(const Checker&) = delete;

    Language language() const { return language_; }
    // Ask after the baseline: cargo may only write Cargo.lock then.
    Follows follows() const { return rse::follows(language_, work_, options_.command); }
    Baseline baseline();
    CountryReport check(const Country& country, const Baseline& base);
    CountryReport check(const Day& day, const Baseline& base);
    CountryReport check_place(const std::string& place, const Baseline& base);

    // With options.in_copy: makes the copy all tests run in. Returns why it cannot, or empty.
    std::string isolate();
    // What the countries have in common in which a test fails. Tries up to `most` further countries for the language and as many for the time zone.
    std::vector<Explanation> explain(const std::vector<CountryReport>& reports, const Baseline& base, int most, const std::function<void(const Country&)>& trying);
    struct Half {
        std::map<std::string, std::string> failures;
        bool complete;  // as many tests ran as at home
    };
    // What happens when only one half of a country is set, or nothing if it does not reach the tests.
    std::optional<Half> try_half(const Country& country, Parts half, const Baseline& base);
    const std::filesystem::path& project() const { return copies_->root(); }
    // Build folders that are missing in the copies.
    std::vector<std::string> left_out() const { return copies_ ? copies_->left_out() : std::vector<std::string>(); }
    std::string cmake_build() const { return copies_ ? copies_->cmake_build() : ""; }
    // A Python environment outside the project that leads from the copy back to the project, or empty.
    std::string way_back() const;

    // Copies the project for options.jobs runs at a time. Returns why it cannot, or empty.
    std::string prepare_copies();
    // Tries every country in the copies. Only a clean result counts. The countries
    // left empty need check(), alone in the original folder.
    std::vector<std::optional<CountryReport>> check_in_copies(const Baseline& base,
                                                              const std::function<void(size_t)>& finished);
    size_t copies() const { return copies_ && options_.jobs > 1 ? copies_->size() : 0; }

    const std::vector<std::string>& hidden_locales() const { return locales_.hidden(); }

    // What a difference could show in this run. Set after the baseline.
    Parts checked() const;

    // True when a C++ test program ran without cpp/rselsewhere.hpp.
    bool cpp_helper_missing() const {
        return language_ == Language::cpp && !std::filesystem::exists(marker());
    }

    // Lua, like C++, ignores the system language until the program asks for it.
    bool lua_unsure() const { return language_ == Language::lua && !options_.sets_locale; }

    // What the build of a JVM project does not let through.
    const Pinned& pinned() const { return pinned_; }

    // Logs that were not written, because a file of that name belongs to somebody else.
    const std::set<std::string>& unsaved_logs() const { return unsaved_logs_; }

private:
    std::mutex unsaved_;
    std::set<std::string> unsaved_logs_;
    struct Run {
        RunResult process;
        TestResults tests;
    };
    // `copy` is the number of a copy, or -1 for the original folder.
    Run run(EnvChanges env, std::chrono::milliseconds timeout, const std::string& log_name, int copy = -1, bool one_cpu = false);
    // One run with a temporary folder of this name. Fills in `why` when nothing was written there.
    Run run_with_temp(const std::string& name, const Baseline& base, const std::string& log_name, std::string& why);
    Baseline home_runs();
    // One run on another date. Fills in `why` when the tests did not see it.
    Run run_on(const Day& day, const Baseline& base, const std::string& log_name, std::string& why);
    // Remembers in the report what the first run said about the tests that ran.
    std::map<std::string, std::string> failures(const Run& r, const Baseline& base, CountryReport* first) const;
    // The command and the variables as the tests get them, which in a copy can have other paths.
    std::vector<std::string> command_here() const;
    EnvChanges env_here(const EnvChanges& env) const;
    // Why the settings do not reach the tests, or empty.
    std::string unreached(const Country& country, const EnvChanges& env, Parts parts);
    // Fills in the result of a run without new failures.
    void judge_clean(CountryReport& report, bool reused) const;
    std::filesystem::path marker() const { return scratch_.path() / "cpp-helper-used"; }
    std::chrono::milliseconds limit(const Baseline& base) const;

    const Options& options_;
    std::filesystem::path dir_;
    std::filesystem::path work_;  // where the tests leave their files: dir_ or the same folder in the copy
    bool isolated_ = false;
    Language language_;
    std::vector<std::string> tox_;  // the environments that tox runs
    Pinned pinned_;
    std::vector<std::string> runtime_;  // what a script starts the tests with, if the command does not say it
    TempDir scratch_;
    LocaleStore locales_;
    std::optional<Copies> copies_;  // inside scratch_
    std::atomic<int> runs_ = 0;
    // What a run at home between the countries showed: tests that failed there too, and tests that did not.
    std::set<std::string> chance_, steady_;
};

}  // namespace rse
