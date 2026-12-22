#pragma once
#include <chrono>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "results.hpp"
#include "settings.hpp"

namespace rse {

struct Options {
    std::vector<std::string> command;
    std::vector<Country> countries;
    Parts parts;
    std::optional<Language> language;
    std::vector<std::filesystem::path> junit;
    std::optional<std::filesystem::path> logs;
    std::chrono::seconds timeout{0};  // 0: ten times the normal run, at least a minute
    bool find_cause = true;
};

enum class Outcome { same, differs, not_applied };

struct Difference {
    std::string test, detail, cause;
};

struct CountryReport {
    Country country;
    Outcome outcome = Outcome::same;
    std::string reason;  // why a setting was not applied
    std::string only;    // "time zone" when that is all this language can show
    std::vector<Difference> differences;
};

struct Baseline {
    bool usable = false;
    std::string problem;
    bool named = false;
    std::map<std::string, std::string> failures;
    std::set<std::string> flaky;
    std::chrono::milliseconds elapsed{0};
};

// New failures in `run`: absent from the baseline and not flaky.
std::map<std::string, std::string> new_failures(const Baseline& base, const TestResults& run, int exit_code);

std::string cause_of(bool with_language, bool with_zone);

class Checker {
public:
    explicit Checker(const Options& options);

    Language language() const { return language_; }
    // Ask after the baseline: cargo may only write Cargo.lock then.
    Follows follows() const { return rse::follows(language_, dir_); }
    Baseline baseline();
    CountryReport check(const Country& country, const Baseline& base);

    // True when a C++ test program ran without cpp/rselsewhere.hpp.
    bool cpp_helper_missing() const {
        return language_ == Language::cpp && !std::filesystem::exists(marker());
    }

private:
    struct Run {
        RunResult process;
        TestResults tests;
    };
    Run run(const EnvChanges& env, std::chrono::milliseconds timeout, const std::string& log_name);
    std::filesystem::path marker() const { return scratch_.path() / "cpp-helper-used"; }
    std::chrono::milliseconds limit(const Baseline& base) const;

    const Options& options_;
    std::filesystem::path dir_;
    Language language_;
    TempDir scratch_;
    LocaleStore locales_;
    int runs_ = 0;
};

}  // namespace rse
