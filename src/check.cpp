#include "check.hpp"

#include <algorithm>
#include <ctime>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace rse {
namespace {

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

template <class Cause>
CountryReport add_differences(CountryReport& report, const std::map<std::string, std::string>& found, Cause cause) {
    for (const auto& [test, detail] : found) report.differences.push_back({test, detail, cause(test)});
    return report;
}

}  // namespace

std::string cause_of(bool with_language, bool with_zone) {
    if (with_language && with_zone) return "language or time zone, each on its own";
    if (with_language) return "language";
    if (with_zone) return "time zone";
    return "only with language and time zone together, or flaky";
}

std::string without_numbers(const std::string& name) {
    std::string out;
    for (char c : name) {
        const bool digit = c >= '0' && c <= '9';
        if (!digit) out += c;
        else if (out.empty() || out.back() != '#') out += '#';
    }
    return out;
}

std::map<std::string, std::string> new_failures(const Baseline& base, const TestResults& run, int exit_code) {
    std::map<std::string, std::string> out;
    for (const auto& [name, detail] : run.failures)
        if (!base.failures.count(name) && !base.flaky.count(name) && !base.renamed.count(without_numbers(name))) out.emplace(name, detail);

    // The command broke without naming a test, for example at build time.
    if (exit_code != 0 && run.failures.empty())
        out.emplace("(the command itself)", "exit code " + std::to_string(exit_code));
    return out;
}

std::string missing_tests(const Baseline& base, const TestResults& run) {
    if (base.named && !run.named) return "no test results were found here";
    if (base.skipped >= 0 && run.skipped > base.skipped)
        return std::to_string(run.skipped - base.skipped) + " tests were skipped only here";
    if (base.ran < 0 || run.ran < 0 || run.ran >= base.ran) return {};
    return std::to_string(base.ran - run.ran) + " of " + std::to_string(base.ran) + " tests did not run here";
}

Parts Checker::checked() const {
    const Follows seen = follows();
    Parts p{options_.parts.language && seen.language, options_.parts.zone && seen.zone};
    // Nothing tells us whether a C++ program without the helper calls setlocale().
    if (lua_unsure() || (cpp_helper_missing() && !options_.sets_locale)) p.language = false;
    return p;
}

Checker::Checker(const Options& options)
    : options_(options),
      dir_(fs::current_path()),
      language_(options.language.value_or(detect_language(options.command, dir_))),
      locales_(scratch_.path()) {
    if (options_.logs) fs::create_directories(*options_.logs);
}

Checker::Run Checker::run(EnvChanges env, std::chrono::milliseconds timeout, const std::string& log_name, int copy) {
    env["RSELSEWHERE"] = marker().string();  // cpp/rselsewhere.hpp creates this file
    auto append = [&](const char* name, const std::string& text, const char* between = " ") {
        const auto set = env.find(name);
        const std::string before = set != env.end() && set->second ? *set->second : env_or_empty(name);
        env[name] = before + (before.empty() ? "" : between) + text;
    };
    auto reports = options_.junit;
    if (language_ == Language::python) {
        // pytest reads this variable; other Python test runners ignore it.
        fs::path xml = scratch_.path() / ("pytest-" + std::to_string(++runs_) + ".xml");
        append("PYTEST_ADDOPTS", "--junitxml=" + xml.string());
        reports.push_back(xml);
        // tox drops every variable it does not know, TZ and LC_ALL included.
        append("TOX_OVERRIDE", "testenv.pass_env+=TZ,LC_ALL,LANG,LOCPATH,PYTEST_ADDOPTS,RSELSEWHERE,TMPDIR,LD_PRELOAD,RSELSEWHERE_CLOCK,"
               "RSELSEWHERE_CLOCK_SEEN,ASAN_OPTIONS", ";");
    }
    if (language_ == Language::csharp) {
        // MSBuild reads these as properties. The console output is translated, the report is not.
        fs::path dir = scratch_.path() / ("trx-" + std::to_string(++runs_));
        fs::create_directories(dir);
        append("VSTestLogger", "trx", ";");
        env["VSTestResultsDirectory"] = dir.string();
        reports.push_back(dir);
    }

    if (copy >= 0 || env.count("RSELSEWHERE_CLOCK")) {
        // Servers of build tools live on after the run and would keep its folder or its date.
        if (runs_on_jvm(language_)) append("GRADLE_OPTS", "-Dorg.gradle.daemon=false");
        if (language_ == Language::csharp) {
            env["MSBUILDDISABLENODEREUSE"] = "1";
            env["DOTNET_CLI_USE_MSBUILD_SERVER"] = "0";
            env["UseSharedCompilation"] = "false";
        }
    }

    auto command = options_.command;
    fs::path dir = dir_;
    const Place* place = nullptr;
    if (copy >= 0) {
        const auto i = static_cast<size_t>(copy);
        env = copies_->env(i, env);
        if (runs_on_jvm(language_)) {
            append("JAVA_TOOL_OPTIONS", "-Djava.io.tmpdir=" + *env["TMPDIR"]);  // Java ignores TMPDIR
        }
        command = copies_->command(i, command);
        dir = copies_->inside(i, dir_);
        for (auto& r : reports) r = copies_->inside(i, r);
        place = &copies_->place(i);
    }

    const auto since = fs::file_time_type::clock::now();  // files keep the real time, also on another date
    Run r;
    r.process = run_process(command, env, timeout, place);
    r.tests = collect_results(dir, since, reports, r.process.output);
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
        base.problem = "the second run reused old test results. " +
                       std::string(language_ == Language::go      ? "Add -count=1"
                                   : language_ == Language::scala ? "Use testFull (sbt) or add --rerun-tasks (Gradle)"
                                                                  : "Add --rerun-tasks (Gradle) or -count=1 (Go)");
        return base;
    }
    if (language_ == Language::scala && sbt_server_running(dir_)) {
        base.problem = "an sbt server is running here and keeps the settings of its first run. "
                       "Stop it with sbt shutdown and use sbt --server";
        return base;
    }

    base.named = a.tests.named && b.tests.named;
    base.ran = std::min(a.tests.ran, b.tests.ran);
    base.skipped = std::max(a.tests.skipped, b.tests.skipped);
    std::set<std::string> only_first;
    for (const auto& [name, detail] : a.tests.failures)
        if (!b.tests.failures.count(name)) only_first.insert(without_numbers(name));
    for (const auto& [name, detail] : b.tests.failures)
        if (!a.tests.failures.count(name) && only_first.count(without_numbers(name))) base.renamed.insert(without_numbers(name));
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

std::string Checker::unreached(const Country& country, const EnvChanges& env) {
    std::string why = probe(language_, options_.command, country, options_.parts, env, locales_);
    if (why.empty() && language_ == Language::csharp && options_.parts.language)
        if (std::string project = invariant_dotnet_project(dir_); !project.empty())
            why = project + " is built with InvariantGlobalization, so no language reaches it";
    return why;
}

void Checker::judge_clean(CountryReport& report, bool reused) const {
    const auto [language, zone] = checked();
    if (reused) report.reason = "old test results were reused";
    else if (!language && !zone)
        report.reason = cpp_helper_missing() ? "these tests did not load rselsewhere.hpp"
                        : lua_unsure()       ? "Lua ignores the system language unless the tests call os.setlocale(\"\")"
                                             : follows().note;
    else if (language != options_.parts.language) report.only = "time zone";
    else if (zone != options_.parts.zone) report.only = "language";
    if (!report.reason.empty()) report.outcome = Outcome::not_applied;
    else if (!report.missing.empty()) report.outcome = Outcome::incomplete;
}

std::string Checker::prepare_copies() {
    if (std::string why = server_problem(options_.command); !why.empty()) return why;
    const int jobs = std::min(options_.jobs, static_cast<int>(options_.countries.size()));
    copies_.emplace(dir_, scratch_.path(), jobs);
    std::string why = copies_->problem();
    for (const auto& report : options_.junit)
        if (why.empty() && !copies_->covers(report)) why = "all copies would write the same " + report.string();
    if (!why.empty()) copies_.reset();
    return why;
}

std::vector<std::optional<CountryReport>> Checker::check_in_copies(const Baseline& base,
                                                                   const std::function<void(size_t)>& finished) {
    const auto& countries = options_.countries;
    std::vector<std::optional<CountryReport>> reports(countries.size());
    std::vector<EnvChanges> envs;
    for (const auto& country : countries) {
        if (interrupted()) return reports;
        envs.push_back(settings_env(language_, country, options_.parts, locales_));
        if (std::string why = unreached(country, envs.back()); !why.empty()) {
            CountryReport& r = reports[envs.size() - 1].emplace();
            r.country = country;
            r.outcome = Outcome::not_applied;
            r.reason = why;
        }
    }

    std::vector<std::optional<Run>> runs(countries.size());
    std::atomic<size_t> next = 0;
    std::mutex progress;
    size_t done = 0;
    auto work = [&](int copy) {
        for (size_t i; (i = next++) < countries.size() && !interrupted();) {
            if (!reports[i]) {
                try {
                    runs[i] = run(envs[i], limit(base), countries[i].code, copy);
                } catch (const std::exception&) {
                    // Left empty, so it runs again alone.
                }
            }
            const std::lock_guard lock(progress);
            finished(++done);
        }
    };
    std::vector<std::thread> workers;
    for (size_t copy = 0; copy < copies(); ++copy) workers.emplace_back(work, static_cast<int>(copy));
    for (auto& w : workers) w.join();
    if (interrupted()) return reports;

    for (size_t i = 0; i < countries.size(); ++i) {
        if (!runs[i]) continue;
        const Run& r = *runs[i];
        if (r.process.timed_out || reused_results(r.process.output) || !missing_tests(base, r.tests).empty() ||
            !new_failures(base, r.tests, r.process.exit_code).empty())
            continue;
        CountryReport& report = reports[i].emplace();
        report.country = countries[i];
        report.ran = r.tests.ran;
        judge_clean(report, false);
    }
    return reports;
}

std::map<std::string, std::string> Checker::failures(const Run& r, const Baseline& base, CountryReport* first) const {
    if (first) {
        first->ran = r.tests.ran;
        if (r.process.exit_code == 0 || r.tests.named) first->missing = missing_tests(base, r.tests);
    }
    auto found = new_failures(base, r.tests, r.process.exit_code);
    if (r.process.timed_out) found.emplace("(the command itself)", "timed out");
    return found;
}

Checker::Run Checker::run_on(const Day& day, const Baseline& base, const std::string& log_name, std::string& why) {
    const auto at = noon(day);
    if (!at) {
        why = "cannot work out when noon is on " + day.spec();
        return {};
    }
    const fs::path seen = scratch_.path() / ("seen-" + std::to_string(++runs_));
    EnvChanges env = clock_env(language_, options_.command, clock_offset(*at), seen, scratch_.path(), why);
    if (!why.empty()) return {};
    if (!day.zone.empty()) env.merge(settings_env(language_, Country{"date", "", "", day.zone}, {false, true}, locales_));
    why = probe_date(language_, options_.command, day.date(), day.zone.empty() ? std::nullopt : std::optional(at->offset),
                     env, scratch_.path());
    if (!why.empty()) return {};
    std::error_code ec;
    fs::remove(seen, ec);  // the check above wrote to it
    Run r = run(env, limit(base), log_name);
    if (reused_results(r.process.output)) why = "old test results were reused";
    else why = date_missed(language_, read_file(seen));
    return r;
}

CountryReport Checker::check(const Day& day, const Baseline& base) {
    CountryReport report;
    report.country.name = day.label();
    report.country.zone = day.zone;
    report.day = day;
    report.reason = dates_unsupported(language_);
    std::map<std::string, std::string> found;
    if (report.reason.empty()) found = failures(run_on(day, base, day.date(), report.reason), base, &report);
    if (interrupted()) return report;
    if (!report.reason.empty()) {
        report.outcome = Outcome::not_applied;
        return report;
    }
    if (found.empty()) {
        if (!report.missing.empty()) report.outcome = Outcome::incomplete;
        return report;
    }
    report.outcome = Outcome::differs;

    // The same tests in the same zone today, then on an ordinary day.
    std::map<std::string, std::string> with_zone, on_ordinary;
    const Day ordinary = ordinary_day(day);
    if (options_.find_cause) {
        std::string why;
        if (!day.zone.empty())
            with_zone = failures(run(settings_env(language_, Country{"date", "", "", day.zone}, {false, true}, locales_),
                                     limit(base), day.date() + "-zone"), base, nullptr);
        if (!interrupted()) {
            const Run r = run_on(ordinary, base, day.date() + "-ordinary", why);
            if (why.empty()) on_ordinary = failures(r, base, nullptr);
        }
        if (interrupted() || !why.empty()) return add_differences(report, found, [](const std::string&) { return ""; });
    }
    return add_differences(report, found, [&](const std::string& test) -> std::string {
        if (!options_.find_cause) return "";
        if (with_zone.count(test)) return "time zone";
        return on_ordinary.count(test) ? "any other date, such as " + ordinary.date() : "this date, or flaky";
    });
}

CountryReport Checker::check(const Country& country, const Baseline& base) {
    CountryReport report;
    report.country = country;

    const EnvChanges env = settings_env(language_, country, options_.parts, locales_);
    report.reason = unreached(country, env);
    if (!report.reason.empty()) {
        report.outcome = Outcome::not_applied;
        return report;
    }

    bool reused = false;
    auto fails_with = [&](Parts parts, const std::string& suffix) {
        const Run r = run(settings_env(language_, country, parts, locales_), limit(base), country.code + suffix);
        reused |= reused_results(r.process.output);
        return failures(r, base, suffix.empty() ? &report : nullptr);
    };

    const auto found = fails_with(options_.parts, "");
    if (interrupted()) return report;
    if (found.empty()) {
        judge_clean(report, reused);
        return report;
    }
    report.outcome = Outcome::differs;

    std::map<std::string, std::string> with_language, with_zone;
    const bool both = options_.parts.language && options_.parts.zone;
    if (both && options_.find_cause) {
        with_language = fails_with({true, false}, "-language");
        if (!interrupted()) with_zone = fails_with({false, true}, "-zone");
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
