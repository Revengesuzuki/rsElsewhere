// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "check.hpp"
#include "logs.hpp"
#include "paths.hpp"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <regex>
#include <set>
#include <sstream>
#include <thread>
#include <tuple>

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace rse {
namespace {

std::string read_file(const fs::path& p) {
    return read_all(p);
}

// Maven and sbt name the cause and then go on with advice.
std::string build_error(const std::string& output) {
    static const std::regex cause(R"(^\[ERROR\] Failed to execute goal .*$|^\[error\] \(.* / .*\) .*$)");
    std::istringstream lines(last_lines(output, 60));
    for (std::string line; std::getline(lines, line);)
        if (line.size() < 2000 && std::regex_match(line, cause)) {
            // "goal ... on project core: what happened -> [Help 1]", with the reason often at the end of a long line.
            constexpr std::string_view project = " on project ";
            if (const size_t at = line.find(project); at != std::string::npos) line.erase(0, at + project.size());
            if (const size_t at = line.rfind(" -> [Help"); at != std::string::npos) line.resize(at);
            const size_t name = line.find(": ");
            if (line.size() <= 180 || name == std::string::npos || name > 60) return line;
            size_t end = line.size() - 110;
            while ((static_cast<unsigned char>(line[end]) & 0xC0) == 0x80) ++end;
            return line.substr(0, name) + ": ..." + line.substr(end);
        }
    return last_lines(output, 3);
}

// "cmake -B build && ..." makes its build folder itself, "ctest" and "cmake --build" need one.
bool configures_cmake(const std::vector<std::string>& command) {
    std::string all;
    for (const auto& arg : command) all += arg + " ";
    static const std::regex configure(R"re((^|[\s/;&(])cmake\s+(-[BSGD]|--preset|--fresh|\.\.))re");
    return std::regex_search(all, configure);
}

// For variables that pytest and Java split at spaces.
std::string one_word(const std::string& s) {
    if (s.find_first_of(" \t'\"\\") == std::string::npos) return s;
    std::string out = "\"";
    for (char c : s) out += c == '"' || c == '\\' ? std::string("\\") + c : std::string(1, c);
    return out + '"';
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

const std::string kCommandItself = "(the command itself)", kMoreFailed = "(more failed tests than at home)";

std::string log_name(const Country& country) {
    const auto standard = find_country(country.code);
    return standard && standard->language != country.language ? country.code + "-" + country.language : country.code;
}

std::string log_name(const Day& day) {
    std::string name = day.spec();
    std::replace(name.begin(), name.end(), '/', '_');
    return name;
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
    if (exit_code != 0 && run.failures.empty()) out.emplace(kCommandItself, "exit code " + std::to_string(exit_code));
    // Two tests can share a name, and some failures have none. The tool still counts them.
    const long known = base.failed + static_cast<long>(base.flaky.size());
    if (out.empty() && base.failed >= 0 && run.failed > known)
        out.emplace(kMoreFailed, std::to_string(run.failed) + " here, " + std::to_string(base.failed) + " at home");
    // The same names and as many failures, but other tests: two can share a name.
    if (out.empty() && base.flaky.empty())
        for (const auto& [file, failed] : run.numbers) {
            const auto home = base.numbers.find(file);
            if (home == base.numbers.end()) continue;
            for (const auto& which : failed)
                if (!home->second.count(which))
                    out.emplace(file.substr(0, file.rfind(' ')) + ": test " + which, "at home test " + *home->second.begin());
        }
    // Another tool of the same command, whose report is not the one the names above come from.
    if (out.empty() && exit_code != 0)
        for (const auto& [name, detail] : run.beside)
            if (!base.beside.count(without_numbers(name))) out.emplace(name, detail);
    if (out.empty() && exit_code != 0)
        for (const auto& [tool, failed] : run.failed_by) {
            const auto home = base.failed_by.find(tool);
            const long before = home == base.failed_by.end() ? 0 : home->second;
            if (failed > before + static_cast<long>(base.flaky.size()))
                out.emplace(kMoreFailed, tool + ": " + std::to_string(failed) + " here, " + std::to_string(before) + " at home");
        }
    // A test that is known to fail did not make the command fail at home, so something else does here.
    if (out.empty() && exit_code != 0 && base.exit_codes[0] == 0 && base.exit_codes[1] == 0)
        out.emplace(kCommandItself, "exit code " + std::to_string(exit_code));
    return out;
}

std::string missing_tests(const Baseline& base, const TestResults& run) {
    if (base.named && !run.named) return "no test results were found here";
    if (base.skipped >= 0 && run.skipped > base.skipped)
        return std::to_string(run.skipped - base.skipped) + " tests were skipped only here";
    // The line with the totals comes last. A test that ends the whole program leaves it out.
    if ((base.ran >= 0 && run.ran < 0) || (base.skipped >= 0 && run.skipped < 0)) return "the totals at the end of the test output are missing here";
    if (base.ran >= 0 && run.ran < base.ran) return std::to_string(base.ran - run.ran) + " of " + std::to_string(base.ran) + " tests did not run here";
    // The number above can be that of one tool alone.
    for (const auto& [tool, ran] : base.ran_by) {
        const auto here = run.ran_by.find(tool);
        const long n = here == run.ran_by.end() ? 0 : here->second;
        if (n < ran) return std::to_string(ran - n) + " of " + std::to_string(ran) + " tests did not run here (" + tool + ")";
    }
    return {};
}

std::string other_exit_code(const Baseline& base, const TestResults& run, int exit_code) {
    if (exit_code == 0 || base.exit_codes[0] == 0 || exit_code == base.exit_codes[0] || exit_code == base.exit_codes[1]) return {};
    // Some tools exit with the number of failures, and that is lower when fewer tests fail.
    if (run.failures.size() < base.failures.size() && exit_code < std::max(base.exit_codes[0], base.exit_codes[1])) return {};
    return "exit code " + std::to_string(exit_code) + ", at home " + std::to_string(base.exit_codes[0]);
}

std::string last_lines(const std::string& text, size_t count) {
    std::string clean = strip_ansi(text);
    while (!clean.empty() && std::isspace(static_cast<unsigned char>(clean.back()))) clean.pop_back();
    size_t at = clean.size();
    while (count-- && at != std::string::npos && at > 0) at = clean.rfind('\n', at - 1);
    return at == std::string::npos || at == 0 ? clean : clean.substr(at + 1);
}

Parts Checker::checked() const {
    const Follows seen = follows();
    Parts p{options_.parts.language && seen.language, options_.parts.zone && seen.zone};
    // Nothing tells us whether a C++ program without the helper calls setlocale().
    if (!pinned_.language.empty()) p.language = false;
    if (!pinned_.zone.empty()) p.zone = false;
    if (lua_unsure() || (cpp_helper_missing() && !options_.sets_locale)) p.language = false;
    return p;
}

Checker::Checker(const Options& options)
    : options_(options),
      dir_(fs::current_path()),
      work_(dir_),
      language_(options.language.value_or(detect_language(options.command, dir_))),
      locales_(scratch_.path()) {
    if (options_.logs) fs::create_directories(*options_.logs);
    if (runs_on_jvm(language_)) pinned_ = pinned_by_build(dir_);
    const Pinned files = pinned_by_files(options_.command, dir_);
    if (language_ == Language::javascript && files.bun) runtime_ = {"bun"};
    tox_ = files.tox;
    pinned_.own_zone = files.own_zone, pinned_.test_files = files.test_files;
    if (!tox_.empty())
        if (const std::string version = tox_without_override(); !version.empty()) pinned_.language = pinned_.zone = "tox " + version + ", which is older than 4.11.1,";
    for (const Pinned& by : {files, pinned_by_command(options_.command, runs_on_jvm(language_))}) {
        if (!by.language.empty()) pinned_.language = by.language;
        if (!by.zone.empty()) pinned_.zone = by.zone;
    }
}

Checker::Run Checker::run(EnvChanges env, std::chrono::milliseconds timeout, const std::string& log_name, int copy, bool one_cpu) {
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
        append("PYTEST_ADDOPTS", one_word("--junitxml=" + xml.string()));
        reports.push_back(xml);
        // tox drops every variable it does not know, TZ and LC_ALL included.
        // tox.ini, tox.toml and pyproject.toml have other names for the same section, and an environment can have a list of its own.
        std::string sections = "testenv env_run_base tool.tox.env_run_base";
        for (const auto& name : tox_) sections += " testenv:" + name + " env." + name + " tool.tox.env." + name;
        std::string names = "TZ,LC_ALL,LANG,LOCPATH,PYTEST_ADDOPTS,RSELSEWHERE,TMPDIR,LD_PRELOAD,RSELSEWHERE_CLOCK,RSELSEWHERE_CLOCK_SEEN,ASAN_OPTIONS";
        std::istringstream each(sections);
        for (std::string section; each >> section;) append("TOX_OVERRIDE", section + ".pass_env+=" + names, ";");
        std::replace(names.begin(), names.end(), ',', ' ');
        append("TOX_TESTENV_PASSENV", names);  // for tox 3
    }
    if (language_ == Language::r && env_or_empty("TESTTHAT_MAX_FAILS").empty())
        env["TESTTHAT_MAX_FAILS"] = "Inf";  // testthat stops at 10 failures, and the rest would go unnoticed
    if (language_ == Language::csharp) {
        // MSBuild reads these as properties. The console output is translated, the report is not.
        fs::path dir = scratch_.path() / ("trx-" + std::to_string(++runs_));
        fs::create_directories(dir);
        append("VSTestLogger", "trx", ";");
        env["VSTestResultsDirectory"] = dir.string();
        reports.push_back(dir);
    }

    const bool crowd = copy >= 0;  // several at a time
    if (isolated_ && !crowd) copy = 0;
    if (copy >= 0 || one_cpu || env.count("RSELSEWHERE_CLOCK") || env.count("TMPDIR")) {
        // Servers of build tools live on after the run and would keep its folder, its date or its processor.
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
        env = copies_->env(i, env, crowd);
        if (crowd && runs_on_jvm(language_)) {
            append("JAVA_TOOL_OPTIONS", one_word("-Djava.io.tmpdir=" + *env["TMPDIR"]));  // Java ignores TMPDIR
        }
        command = copies_->command(i, command);
        dir = copies_->inside(i, dir_);
        for (auto& r : reports) r = copies_->inside(i, r);
        place = &copies_->place(i);
    }

    const auto since = fs::file_time_type::clock::now();  // files keep the real time, also on another date
    Run r;
    r.process = run_process(command, env, timeout, place, one_cpu);
    r.tests = collect_results(dir, since, reports, r.process.output);
    if (options_.logs && !write_log(*options_.logs, log_name + ".log", r.process.output)) {
        const std::lock_guard<std::mutex> guard(unsaved_);
        unsaved_logs_.insert(log_name + ".log");
    }
    return r;
}

std::chrono::milliseconds Checker::limit(const Baseline& base) const {
    if (options_.timeout > 0s) return options_.timeout;
    return std::max<std::chrono::milliseconds>(60s, base.elapsed * 10);
}

Baseline Checker::baseline() {
    // Each takes a second or more, so they are built while the tests run at home.
    std::vector<std::string> names;
    if (options_.parts.language && !keeps_language(language_))
        for (const auto& c : options_.countries) names.push_back(c.posix_locale());
    std::atomic<bool> stop = false;
    std::thread builder([&] { locales_.prepare(names, stop); });
    Baseline base;
    try {
        base = home_runs();
    } catch (...) {
        stop = true;
        builder.join();
        throw;
    }
    stop = !base.usable;
    builder.join();
    return base;
}

Baseline Checker::home_runs() {
    Baseline base;
    // sbt itself, as sbt_problem() allows it, starts afresh even if a shell is open elsewhere.
    const bool direct = std::any_of(options_.command.begin(), options_.command.end(), [](const std::string& arg) {
        return fs::path(arg).filename() == "sbt";
    }) && fs::exists(dir_ / "project/build.properties");
    const std::chrono::milliseconds first_limit = options_.timeout > 0s ? options_.timeout : 1h;
    Run a = run({}, first_limit, "baseline-1");
    if (!a.process.started) {
        base.problem = "cannot run " + options_.command[0];
        base.problem += options_.command.size() == 1 && options_.command[0].find(' ') != std::string::npos
                            ? ". Leave out the quotes, or use: sh -c '" + options_.command[0] + "'"
                            : ", is it installed and on your PATH?";
        return base;
    }
    base.elapsed = a.process.elapsed;
    if (interrupted() || a.process.timed_out) base.output = last_lines(a.process.output, 15);  // may say what it waits for
    if (interrupted()) return base;
    if (a.process.timed_out) {
        base.problem = "the command timed out before any setting was changed";
        return base;
    }

    Run b = run({}, limit(base), "baseline-2");
    if (interrupted() || b.process.timed_out) base.output = last_lines(b.process.output, 15);
    if (interrupted()) return base;
    if (b.process.timed_out) {
        base.problem = "the second run took more than " + std::to_string(limit(base).count() / 1000) + " seconds, the first only " +
                       std::to_string(base.elapsed.count() / 1000);
        return base;
    }

    if (reused_results(b.process.output)) {
        base.problem = "the second run reused old test results. " +
                       std::string(language_ == Language::go      ? "Add -count=1"
                                   : language_ == Language::javascript
                                       ? "Set TURBO_FORCE=true (Turborepo) or NX_SKIP_NX_CACHE=true (Nx) in front of rselsewhere. With "
                                         "Wireit, name the test tool itself"
                                   : language_ == Language::scala ? "Use testFull (sbt) or add --rerun-tasks (Gradle)"
                                                                  : "Add --rerun-tasks (Gradle) or -count=1 (Go), or set TURBO_FORCE=true (Turborepo) or "
                                                                    "NX_SKIP_NX_CACHE=true (Nx)");
        return base;
    }
    if (language_ == Language::scala && !direct && sbt_server_running(work_)) {
        base.problem = "an sbt server is running here and keeps the settings of its first run. "
                       "Stop it with sbt shutdown and use sbt --server";
        return base;
    }

    base.named = a.tests.named && b.tests.named;
    base.ran = std::min(a.tests.ran, b.tests.ran);
    base.skipped = std::max(a.tests.skipped, b.tests.skipped);
    base.failed = std::max(a.tests.failed, b.tests.failed);
    for (const auto& [file, failed] : a.tests.numbers)
        if (const auto same = b.tests.numbers.find(file); same != b.tests.numbers.end() && same->second == failed)
            base.numbers.emplace(file, failed);
    for (const auto& [tool, ran] : a.tests.ran_by)
        if (const auto same = b.tests.ran_by.find(tool); same != b.tests.ran_by.end() && same->second == ran) base.ran_by.emplace(tool, ran);
    for (const auto* run : {&a, &b}) {
        for (const auto& [tool, failed] : run->tests.failed_by) base.failed_by[tool] = std::max(base.failed_by[tool], failed);
        for (const auto& [name, detail] : run->tests.beside) base.beside.insert(without_numbers(name));
    }
    base.exit_codes[0] = a.process.exit_code;
    base.exit_codes[1] = b.process.exit_code;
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
    const bool nothing_ran = base.ran == 0 && listed;  // every test file broke before its first test
    if (((a.process.exit_code != 0 || b.process.exit_code != 0) && !listed) || nothing_ran) {
        base.output = last_lines(a.process.exit_code ? a.process.output : b.process.output, 15);
        base.problem = "the command fails here already (exit code " +
                       std::to_string(a.process.exit_code ? a.process.exit_code : b.process.exit_code) + ")";
    } else
        base.usable = true;
    return base;
}

std::string Checker::unreached(const Country& country, const EnvChanges& env, Parts parts) {
    std::string why = probe(language_, runtime_.empty() ? command_here() : runtime_, country, parts, env_here(env), locales_);
    if (why.empty()) why = lost_to_sudo(options_.command, env);
    if (why.empty() && language_ == Language::csharp && parts.language)
        if (std::string project = invariant_dotnet_project(work_); !project.empty())
            why = project + " is built with InvariantGlobalization, so no language reaches it";
    return why;
}

void Checker::judge_clean(CountryReport& report, bool reused) const {
    const auto [language, zone] = checked();
    if (reused) report.reason = "old test results were reused";
    else if (!language && !zone)
        report.reason = !pinned_.language.empty() || !pinned_.zone.empty()
                            ? (pinned_.zone.empty() ? pinned_.language : pinned_.zone) + " fixes the settings of the tests"
                        : cpp_helper_missing() ? "these tests did not load rselsewhere.hpp"
                        : lua_unsure()       ? "Lua ignores the system language unless the tests call os.setlocale(\"\")"
                                             : follows().note;
    else if (language != options_.parts.language) report.only = "time zone";
    else if (zone != options_.parts.zone) report.only = "language";
    if (!report.reason.empty()) report.outcome = Outcome::not_applied;
    else if (!report.missing.empty()) report.outcome = Outcome::incomplete;
}

std::vector<std::string> Checker::command_here() const {
    return isolated_ ? copies_->command(0, options_.command) : options_.command;
}

EnvChanges Checker::env_here(const EnvChanges& env) const { return isolated_ ? copies_->env(0, env, false) : env; }

std::string Checker::isolate() {
    if (std::string why = server_problem(options_.command); !why.empty()) return why;
    copies_.emplace(dir_, scratch_.path(), std::max(1, std::min(options_.jobs, static_cast<int>(options_.countries.size()))),
                    configures_cmake(options_.command));
    if (!copies_->problem().empty()) return copies_->problem();
    if (interrupted()) return {};
    if (fs::is_regular_file(copies_->root() / ".git")) return "this is a linked git worktree, and its history is kept in another folder";
    work_ = copies_->inside(0, dir_);
    isolated_ = true;
    set_usual_place(&copies_->place(0));
    return {};
}

std::string Checker::way_back() const {
    if (language_ != Language::python || copies_->place(0).mounted) return {};
    std::vector<fs::path> environments{env_or_empty("VIRTUAL_ENV"), env_or_empty("CONDA_PREFIX")};
    if (const fs::path program = options_.command.at(0); program.has_parent_path())
        environments.push_back(folder_of(folder_of(fs::absolute(program))));
    for (const auto& env : environments)
        if (!env.empty() && !copies_->covers(env.lexically_normal()) && !pointing_environment(env, copies_->spellings()).empty())
            return env.lexically_normal().string();
    return {};
}

std::string Checker::prepare_copies() {
    if (isolated_) {
        for (const auto& report : options_.junit)
            if (!copies_->covers(report)) return "all copies would write the same " + report.string();
        return {};
    }
    if (std::string why = server_problem(options_.command); !why.empty()) return why;
    const int jobs = std::min(options_.jobs, static_cast<int>(options_.countries.size()));
    copies_.emplace(dir_, scratch_.path(), jobs, configures_cmake(options_.command));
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
        if (std::string why = unreached(country, envs.back(), options_.parts); !why.empty()) {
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
                    runs[i] = run(envs[i], limit(base), log_name(countries[i]), copy);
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
        if (r.process.timed_out || r.process.cut || reused_results(r.process.output) || !missing_tests(base, r.tests).empty() ||
            !other_exit_code(base, r.tests, r.process.exit_code).empty() || !new_failures(base, r.tests, r.process.exit_code).empty())
            continue;
        CountryReport& report = reports[i].emplace();
        report.country = countries[i];
        report.ran = r.tests.ran;
        if (base.named && base.ran == 0) report.missing = "no tests ran, here or at home";
        judge_clean(report, false);
    }
    return reports;
}

std::map<std::string, std::string> Checker::failures(const Run& r, const Baseline& base, CountryReport* first) const {
    const int code = r.process.exit_code;
    if (first) {
        first->ran = r.tests.ran;
        first->missing = missing_tests(base, r.tests);
        if (first->missing.empty() && r.process.cut) first->missing = "more than 256 MB of output, and not all of it was read";
        if (base.named && base.ran == 0 && r.tests.ran <= 0) first->missing = "no tests ran, here or at home";
        if (first->missing.empty()) first->missing = other_exit_code(base, r.tests, code);
    }
    auto found = new_failures(base, r.tests, code);
    std::erase_if(found, [&](const auto& f) { return chance_.count(f.first) > 0; });
    if (auto it = found.find(kCommandItself); it != found.end()) it->second += ": " + one_line(build_error(r.process.output));
    if (r.process.timed_out) found[kCommandItself] = "timed out";
    return found;
}

Checker::Run Checker::run_on(const Day& day, const Baseline& base, const std::string& log_name, std::string& why) {
    const auto at = start_of(day);
    if (!at) {
        why = "cannot work out when " + day.spec() + " is";
        return {};
    }
    const fs::path seen = scratch_.path() / ("seen-" + std::to_string(++runs_));
    EnvChanges env = clock_env(language_, options_.command, clock_offset(*at, day.hour == 12), seen, scratch_.path(), why);
    if (!why.empty()) return {};
    if (!day.zone.empty()) env.merge(settings_env(language_, Country{"date", "", "", day.zone}, {false, true}, locales_));
    why = probe_date(language_, command_here(), day.date(), day.zone.empty() ? std::nullopt : std::optional(at->offset),
                     env_here(env), scratch_.path());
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
    if (report.reason.empty() && !day.zone.empty() && !pinned_.zone.empty()) report.reason = pinned_.zone + " fixes the time zone of the tests";
    std::map<std::string, std::string> found;
    if (report.reason.empty()) found = failures(run_on(day, base, log_name(day), report.reason), base, &report);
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
                                     limit(base), log_name(day) + "-zone"), base, nullptr);
        if (!interrupted()) {
            const Run r = run_on(ordinary, base, log_name(day) + "-ordinary", why);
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

const std::vector<std::string>& place_names() {
    static const std::vector<std::string> names = {"temp-with-space", "one-cpu"};
    return names;
}

Checker::Run Checker::run_with_temp(const std::string& name, const Baseline& base, const std::string& log_name, std::string& why) {
    // A script without quotes writes next to the folder, so nothing else may be there.
    const fs::path folder = scratch_.path() / ("temp-" + std::to_string(++runs_)) / name;
    fs::create_directories(folder);
    const auto long_ago = fs::file_time_type::clock::now() - std::chrono::hours(1);
    fs::last_write_time(folder, long_ago);
    EnvChanges env;
    for (const char* v : {"TMPDIR", "TMP", "TEMP"}) env[v] = folder.string();
    Run r = run(env, limit(base), log_name);
    std::error_code ec;
    if (reused_results(r.process.output)) why = "old test results were reused";
    else if (fs::last_write_time(folder, ec) <= long_ago + std::chrono::seconds(1) && !ec)
        why = "nothing was written to the temporary folder, so there is nothing to see";
    return r;
}

CountryReport Checker::check_place(const std::string& place, const Baseline& base) {
    CountryReport report;
    report.place = place;
    report.country.name = place;
    std::replace(report.country.name.begin(), report.country.name.end(), '-', ' ');
    const bool one_cpu = place == "one-cpu";

    if (one_cpu && usable_cpus() == 0) report.reason = "only Linux can keep the tests on one processor";
    else if (one_cpu && usable_cpus() == 1) report.reason = "the tests have only one processor here anyway";
    else if (!one_cpu && runs_on_jvm(language_)) report.reason = "Java does not take its temporary folder from the environment";
    auto attempt = [&](const std::string& suffix, CountryReport* first) {
        const Run r = one_cpu ? run({}, limit(base), place + suffix, -1, true)
                              : run_with_temp("with space", base, place + suffix, report.reason);
        if (one_cpu && reused_results(r.process.output)) report.reason = "old test results were reused";
        return failures(r, base, first);
    };
    std::map<std::string, std::string> found;
    if (report.reason.empty()) found = attempt("", &report);
    if (interrupted()) return report;
    if (!report.reason.empty()) {
        report.outcome = Outcome::not_applied;
        return report;
    }

    std::map<std::string, std::string> plain;
    if (!found.empty() && options_.find_cause) {
        // One processor and a busy computer both upset tests that watch the time.
        const auto again = attempt("-again", nullptr);
        report.reason.clear();  // the first run did count
        if (interrupted()) return report;
        std::erase_if(found, [&](const auto& f) {
            if (again.count(f.first)) return false;
            report.once.push_back(f.first);
            return true;
        });
        std::string ignored;
        if (!found.empty() && !one_cpu)
            plain = failures(run_with_temp("with-space", base, place + "-plain", ignored), base, nullptr);
    }
    if (found.empty()) {
        if (!report.missing.empty()) report.outcome = Outcome::incomplete;
        return report;
    }
    report.outcome = Outcome::differs;
    return add_differences(report, found, [&](const std::string& test) -> std::string {
        if (!options_.find_cause || interrupted()) return "";
        if (one_cpu) return "one processor";
        return plain.count(test) ? "any other temporary folder" : "the space in the name of the temporary folder";
    });
}

CountryReport Checker::check(const Country& country, const Baseline& base) {
    CountryReport report;
    report.country = country;

    const EnvChanges env = settings_env(language_, country, options_.parts, locales_);
    report.reason = unreached(country, env, options_.parts);
    if (!report.reason.empty()) {
        report.outcome = Outcome::not_applied;
        return report;
    }

    bool reused = false;
    auto fails_with = [&](Parts parts, const std::string& suffix) {
        const Run r = run(settings_env(language_, country, parts, locales_), limit(base), log_name(country) + suffix);
        reused |= reused_results(r.process.output);
        return failures(r, base, suffix.empty() ? &report : nullptr);
    };

    auto found = fails_with(options_.parts, "");
    // All tests passed and yet the command failed. Some tools do that at random, so try once more.
    if (found.size() == 1 && found.count(kCommandItself) && report.ran > 0 && report.missing.empty() && !interrupted())
        found = fails_with(options_.parts, "");
    if (interrupted()) return report;
    if (found.empty()) {
        judge_clean(report, reused);
        return report;
    }
    report.outcome = Outcome::differs;

    std::map<std::string, std::string> with_language, with_zone;
    const bool both = options_.parts.language && options_.parts.zone;
    if (both && options_.find_cause) {
        with_zone = fails_with({false, true}, "-zone");
        if (interrupted()) {
        } else if (follows().language) {
            with_language = fails_with({true, false}, "-language");
        } else if (!std::all_of(found.begin(), found.end(), [&](const auto& f) { return with_zone.count(f.first) && steady_.count(f.first); })) {
            // The runtime ignores the language, so the zone run repeated the first one. A test can fail
            // twice by chance. One that now fails at home as well has nothing to do with the country.
            const auto at_home = fails_with({false, false}, "-home");
            for (const auto& [test, detail] : at_home) {
                found.erase(test);
                if (test[0] != '(') chance_.insert(test);
            }
            if (!interrupted())
                for (const auto& [test, detail] : found) steady_.insert(test);
            if (found.empty()) {
                report.outcome = Outcome::same;
                judge_clean(report, reused);
                return report;
            }
        }
    }
    for (const auto& [test, detail] : found) {
        std::string cause;
        if (!both) cause = options_.parts.language ? "language" : "time zone";
        else if (options_.find_cause && !interrupted()) cause = cause_of(with_language.count(test), with_zone.count(test));
        report.differences.push_back({test, detail, cause});
    }
    return report;
}

std::optional<Checker::Half> Checker::try_half(const Country& country, Parts half, const Baseline& base) {
    const EnvChanges env = settings_env(language_, country, half, locales_);
    if (!unreached(country, env, half).empty()) return std::nullopt;
    const Run r = run(env, limit(base), log_name(country) + (half.language ? "-explain-language" : "-explain-zone"));
    if (interrupted() || reused_results(r.process.output) || r.process.cut) return std::nullopt;
    CountryReport report;
    auto found = failures(r, base, &report);
    return Half{std::move(found), report.missing.empty()};
}

std::vector<Explanation> Checker::explain(const std::vector<CountryReport>& reports, const Baseline& base, int most, const std::function<void(const Country&)>& trying) {
    std::vector<Explanation> out;
    const auto& countries = all_countries();
    const Parts could = checked();
    for (const bool language : {true, false}) {
        if (language ? !could.language : !could.zone) continue;
        const std::string cause = language ? "language" : "time zone", either = cause_of(true, true);
        // The full name of a test, and what it said
        std::map<std::string, std::string> tests;
        for (const auto& r : reports)
            for (const auto& d : r.differences)
                if (!r.day && r.place.empty() && !d.known && (d.cause == cause || d.cause == either)) tests.emplace(d.test, d.detail);
        if (tests.empty()) continue;

        std::vector<ZoneFacts> zones;
        if (!language)
            for (const auto& c : countries) zones.push_back(zone_facts(c.zone));
        Search search(language ? language_traits(language_) : zone_traits(zones, zone_facts("")));
        std::map<std::string, size_t> places;
        for (size_t i = 0; i < countries.size(); ++i) places[countries[i].code] = i;
        for (const auto& r : reports) {
            if (r.day || !r.place.empty() || (r.outcome != Outcome::same && r.outcome != Outcome::differs)) continue;
            const size_t at = places.at(r.country.code);
            if (language && countries[at].language != r.country.language) continue;  // one of the other languages of a country
            search.leave_out(at);
            for (const auto& [test, detail] : tests) {
                const auto d = std::find_if(r.differences.begin(), r.differences.end(), [&, name = test](const auto& one) { return one.test == name; });
                // Fewer tests than at home: those that are missing neither failed nor passed.
                if (d == r.differences.end()) { if (r.missing.empty()) search.saw(test, at, false); }
                else if (d->cause == cause || d->cause == either) search.saw(test, at, true);
                else if (d->cause == cause_of(!language, language)) search.saw(test, at, false);  // the other half did it
            }
        }
        for (int runs = 0, missed = 0; runs < most && missed < 10 && !interrupted();) {
            const auto next = search.next();
            if (!next) break;
            search.leave_out(*next);
            trying(countries[*next]);
            const auto found = try_half(countries[*next], {language, !language}, base);
            if (!found || (!found->complete && found->failures.empty())) {
                ++missed;
                continue;
            }
            ++runs;
            for (const auto& [test, detail] : tests) 
                if (const bool failed = found->failures.count(test) > 0; failed || found->complete) search.saw(test, *next, failed);
        }
        if (interrupted()) return out;

        // If no other country agrees, it may have been chance.
        std::map<size_t, std::vector<std::string>> alone;
        for (const auto& [test, detail] : tests)
            if (const auto answer = search.answer(test); answer.fails.size() == 1) alone[answer.fails[0]].push_back(test);
        std::set<std::string> chance;
        for (const auto& [country, names] : alone) {
            trying(countries[country]);
            const auto found = try_half(countries[country], {language, !language}, base);
            if (interrupted()) return out;
            for (const auto& name : names)
                if (found && found->complete && !found->failures.count(name)) chance.insert(name);
        }
        const auto answer_for = [&](const std::string& test) {
            auto answer = search.answer(test);
            // Nothing can be said about a test that was not seen to fail.
            if (answer.fails.empty() || chance.count(test)) answer.traits.clear();
            return answer;
        };

        // Tests with the same answer from the same countries stand together.
        std::map<std::tuple<std::vector<std::string>, std::vector<size_t>, bool>, std::vector<std::string>> groups;
        for (const auto& [test, detail] : tests) {
            const auto answer = answer_for(test);
            std::vector<std::string> where;
            for (const Trait* t : answer.traits) where.push_back(t->where);
            groups[{where, answer.traits.empty() ? answer.fails : std::vector<size_t>(), chance.count(test) > 0}].push_back(test);
        }
        for (const auto& [key, names] : groups) {
            // The one that was seen least decides how sure this is.
            auto answer = answer_for(names[0]);
            for (const auto& name : names)
                if (auto other = answer_for(name); other.fails.size() + other.passes.size() < answer.fails.size() + answer.passes.size()) answer = other;
            Explanation e;
            e.part = language ? "language" : "time_zone";
            e.tests = names, e.where = std::get<0>(key), e.sure = answer.sure(), e.by_chance = std::get<2>(key);
            for (const Trait* t : answer.traits) e.ids.push_back(t->id);
            for (const size_t c : answer.fails) e.fails_in.push_back(countries[c].code);
            for (const size_t c : answer.passes) e.passes_in.push_back(countries[c].code);
            std::string said;
            for (const auto& name : names) said += name + "\n" + tests[name] + "\n";
            const std::string topic = answer.traits.empty() ? "" : answer.traits[0]->topic;
            if (!answer.fails.empty() && !topic.empty()) e.example = example_of(topic, answer.fails[0], language_);
            if (!topic.empty()) e.places = places_for(language_, topic, dir_, said);
            out.push_back(std::move(e));
        }
    }
    return out;
}

}  // namespace rse
