#include "check.hpp"

#include <algorithm>
#include <fstream>

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace rse {

std::string cause_of(bool with_language, bool with_zone) {
    if (with_language && with_zone) return "language or time zone, each on its own";
    if (with_language) return "language";
    if (with_zone) return "time zone";
    return "only with language and time zone together, or flaky";
}

std::map<std::string, std::string> new_failures(const Baseline& base, const TestResults& run, int exit_code) {
    std::map<std::string, std::string> out;
    for (const auto& [name, detail] : run.failures)
        if (!base.failures.count(name) && !base.flaky.count(name)) out.emplace(name, detail);

    // The command broke without naming a test, for example at build time.
    if (exit_code != 0 && run.failures.empty())
        out.emplace("(the command itself)", "exit code " + std::to_string(exit_code));
    return out;
}

std::string missing_tests(const Baseline& base, const TestResults& run) {
    if (base.named && !run.named) return "no test results were found here";
    if (base.ran < 0 || run.ran < 0 || run.ran >= base.ran) return {};
    return std::to_string(base.ran - run.ran) + " of " + std::to_string(base.ran) + " tests did not run here";
}

Parts Checker::checked() const {
    const Follows seen = follows();
    Parts p{options_.parts.language && seen.language, options_.parts.zone && seen.zone};
    // Nothing tells us whether a C++ program without the helper calls setlocale().
    if (cpp_helper_missing() && !options_.sets_locale) p.language = false;
    return p;
}

Checker::Checker(const Options& options)
    : options_(options),
      dir_(fs::current_path()),
      language_(options.language.value_or(detect_language(options.command, dir_))),
      locales_(scratch_.path()) {
    if (options_.logs) fs::create_directories(*options_.logs);
}

Checker::Run Checker::run(const EnvChanges& changes, std::chrono::milliseconds timeout, const std::string& log_name) {
    EnvChanges env = changes;
    env["RSELSEWHERE"] = marker().string();  // cpp/rselsewhere.hpp creates this file
    auto reports = options_.junit;
    if (language_ == Language::python) {
        // pytest reads this variable; other Python test runners ignore it.
        fs::path xml = scratch_.path() / ("pytest-" + std::to_string(++runs_) + ".xml");
        std::string addopts = env_or_empty("PYTEST_ADDOPTS");
        env["PYTEST_ADDOPTS"] = addopts + (addopts.empty() ? "" : " ") + "--junitxml=" + xml.string();
        reports.push_back(xml);
        // tox drops every variable it does not know, TZ and LC_ALL included.
        std::string tox = env_or_empty("TOX_OVERRIDE");
        env["TOX_OVERRIDE"] = tox + (tox.empty() ? "" : ";") +
                              "testenv.pass_env+=TZ,LC_ALL,LANG,LOCPATH,PYTEST_ADDOPTS,RSELSEWHERE";
    }
    if (language_ == Language::csharp) {
        // MSBuild reads these as properties. The console output is translated, the report is not.
        fs::path dir = scratch_.path() / ("trx-" + std::to_string(++runs_));
        fs::create_directories(dir);
        std::string logger = env_or_empty("VSTestLogger");
        env["VSTestLogger"] = logger + (logger.empty() ? "" : ";") + "trx";
        env["VSTestResultsDirectory"] = dir.string();
        reports.push_back(dir);
    }

    const auto since = fs::file_time_type::clock::now();
    Run r;
    r.process = run_process(options_.command, env, timeout);
    r.tests = collect_results(dir_, since, reports, r.process.output);
    if (options_.logs) std::ofstream(*options_.logs / (log_name + ".log"), std::ios::binary) << r.process.output;
    return r;
}

std::chrono::milliseconds Checker::limit(const Baseline& base) const {
    if (options_.timeout > 0s) return options_.timeout;
    return std::max<std::chrono::milliseconds>(60s, base.elapsed * 10);
}

Baseline Checker::baseline() {
    Baseline base;
    const std::chrono::milliseconds first_limit = options_.timeout > 0s ? options_.timeout : 1h;
    Run a = run({}, first_limit, "baseline-1");
    if (!a.process.started) {
        base.problem = "cannot run " + options_.command[0];
        return base;
    }
    base.elapsed = a.process.elapsed;
    if (interrupted()) return base;
    if (a.process.timed_out) {
        base.problem = "the command timed out before any setting was changed";
        return base;
    }

    Run b = run({}, limit(base), "baseline-2");
    if (interrupted()) return base;

    if (reused_results(b.process.output)) {
        base.problem = "the second run reused old test results. Add " +
                       std::string(language_ == Language::go ? "-count=1" : "--rerun-tasks (Gradle) or -count=1 (Go)");
        return base;
    }

    base.named = a.tests.named && b.tests.named;
    base.ran = std::min(a.tests.ran, b.tests.ran);
    for (const auto& [name, detail] : a.tests.failures)
        (b.tests.failures.count(name) ? (void)base.failures.emplace(name, detail) : (void)base.flaky.insert(name));
    for (const auto& [name, detail] : b.tests.failures)
        if (!a.tests.failures.count(name)) base.flaky.insert(name);

    const bool listed = !base.failures.empty() || !base.flaky.empty();
    if ((a.process.exit_code != 0 || b.process.exit_code != 0) && !listed)
        base.problem = "the command fails here already (exit code " +
                       std::to_string(a.process.exit_code ? a.process.exit_code : b.process.exit_code) + ")";
    else
        base.usable = true;
    return base;
}

CountryReport Checker::check(const Country& country, const Baseline& base) {
    CountryReport report;
    report.country = country;

    const EnvChanges env = settings_env(language_, country, options_.parts, locales_);
    report.reason = probe(language_, options_.command, country, options_.parts, env, locales_);
    if (report.reason.empty() && language_ == Language::csharp && options_.parts.language)
        if (std::string project = invariant_dotnet_project(dir_); !project.empty())
            report.reason = project + " is built with InvariantGlobalization, so no language reaches it";
    if (!report.reason.empty()) {
        report.outcome = Outcome::not_applied;
        return report;
    }

    bool reused = false;
    auto failures = [&](Parts parts, const std::string& suffix) {
        Run r = run(settings_env(language_, country, parts, locales_), limit(base), country.code + suffix);
        reused |= reused_results(r.process.output);
        if (suffix.empty()) {
            report.ran = r.tests.ran;
            if (r.process.exit_code == 0 || r.tests.named) report.missing = missing_tests(base, r.tests);
        }
        auto found = new_failures(base, r.tests, r.process.exit_code);
        if (r.process.timed_out) found.emplace("(the command itself)", "timed out");
        return found;
    };

    const auto found = failures(options_.parts, "");
    if (interrupted()) return report;
    if (found.empty()) {
        const auto [language, zone] = checked();
        if (reused) report.reason = "old test results were reused";
        else if (!language && !zone)
            report.reason = cpp_helper_missing() ? "these tests did not load rselsewhere.hpp" : follows().note;
        else if (language != options_.parts.language) report.only = "time zone";
        else if (zone != options_.parts.zone) report.only = "language";
        if (!report.reason.empty()) report.outcome = Outcome::not_applied;
        else if (!report.missing.empty()) report.outcome = Outcome::incomplete;
        return report;
    }
    report.outcome = Outcome::differs;

    std::map<std::string, std::string> with_language, with_zone;
    const bool both = options_.parts.language && options_.parts.zone;
    if (both && options_.find_cause) {
        with_language = failures({true, false}, "-language");
        if (!interrupted()) with_zone = failures({false, true}, "-zone");
    }
    for (const auto& [test, detail] : found) {
        std::string cause;
        if (!both) cause = options_.parts.language ? "language" : "time zone";
        else if (options_.find_cause && !interrupted()) cause = cause_of(with_language.count(test), with_zone.count(test));
        report.differences.push_back({test, detail, cause});
    }
    return report;
}

}  // namespace rse
