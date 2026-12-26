// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#pragma once
#include <atomic>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "countries.hpp"
#include "process.hpp"

namespace rse {

enum class Language {
    java, kotlin, javascript, python, cpp, csharp, go, rust, php, ruby,
    swift, dart, scala, r, elixir, lua, perl, other
};

std::string_view language_name(Language l);
std::optional<Language> parse_language(std::string_view s);

bool runs_on_jvm(Language l);
bool zone_exists(const std::string& zone);

// Looks at the command first, then at the files next to it.
Language detect_language(const std::vector<std::string>& command, const std::filesystem::path& dir);

// Which half of a country to apply. Running the halves apart names the cause.
struct Parts {
    bool language = true;
    bool zone = true;
};

// Which settings the language's runtime reads at all. Go, for one, has no idea
// of a system language, so "passed" there would only speak for the time zone.
struct Follows {
    bool language = true;
    bool zone = true;
    std::string note;  // shown to the user when one of them is missing
};
Follows follows(Language lang, const std::filesystem::path& dir, const std::vector<std::string>& command = {});

// True when the language settings stay as they are, because nothing in this runtime would read them.
bool keeps_language(Language lang);

// Finds system locales and builds missing ones in the temporary folder.
class LocaleStore {
public:
    explicit LocaleStore(std::filesystem::path scratch) : dir_(std::move(scratch)) {}

    struct Entry {
        bool available = false;
        std::string locpath;  // set when we had to build it
        std::string problem;  // set when it is not available
    };
    const Entry& get(const std::string& posix_name);
    // Builds what is missing, several at a time. May run next to the first test runs, but not next to get().
    void prepare(const std::vector<std::string>& posix_names, const std::atomic<bool>& stop);
    const std::filesystem::path& scratch() const { return dir_; }

    // System locales that the tests cannot see while a built one is in use.
    const std::vector<std::string>& hidden() const { return hidden_; }

private:
    void copy_system_locales();
    static void build(const std::string& source, const std::string& charmap, const std::filesystem::path& target);

    std::filesystem::path dir_;
    std::map<std::string, Entry> known_;
    std::vector<std::string> hidden_;
    bool copied_ = false;
};

EnvChanges settings_env(Language lang, const Country& country, Parts parts, LocaleStore& locales);

// Starts a small program in the same runtime and asks it what it sees.
// Returns an empty string when the setting took effect, otherwise the reason.
std::string probe(Language lang, const std::vector<std::string>& command, const Country& country, Parts parts,
                  const EnvChanges& env, LocaleStore& locales);

// A .NET test project built with InvariantGlobalization ignores every language.
std::string invariant_dotnet_project(const std::filesystem::path& dir);

// Commands that would quietly skip the tests on the second run.
std::string caching_problem(const std::vector<std::string>& command);

// Commands that start the tests somewhere our settings do not reach.
std::string container_problem(const std::vector<std::string>& command);

// Bazel starts the tests with variables of its own and shows old results.
std::string bazel_problem(const std::vector<std::string>& command, const std::filesystem::path& dir);

// sbt can hand the tests to a server that still has the settings of its first run.
std::string sbt_problem(const std::vector<std::string>& command, const std::filesystem::path& dir);
// The same for a command that hides sbt. Ask after the tests ran.
bool sbt_server_running(const std::filesystem::path& dir);

// The build file that fixes the language or the time zone of a JVM, or empty.
struct Pinned {
    std::string language, zone;
    bool bun = false;  // for pinned_by_files(): "bun test" runs the tests, and not Node.js
    std::vector<std::string> tox = {};  // for pinned_by_files(): the environments that tox runs
    // for pinned_by_files(): the files with JavaScript tests that set a time zone for themselves alone, and how many files there are
    std::vector<std::string> own_zone = {};
    size_t test_files = 0;
};
Pinned pinned_by_build(const std::filesystem::path& dir);
// The same for "TZ=UTC npm test" and, if the tests run in Java, for -Duser.timezone in the command.
Pinned pinned_by_command(const std::vector<std::string>& command, bool jvm);

// The same for the files the command leads to: scripts of package.json, also in the packages of a workspace,
// Makefiles, tox.ini, what configures Jest and Vitest, and tests that set process.env.TZ. Names the file. What it cannot read for sure it leaves out.
Pinned pinned_by_files(const std::vector<std::string>& command, const std::filesystem::path& dir);

// The version of tox if it is one of those that keep our settings from the tests, whatever we ask. Else empty.
std::string tox_without_override();
bool tox_too_old(const std::string& version);

// sudo hands on TZ, LC_ALL and LANG, but not the other variables some languages need. Says which one is lost, or empty.
std::string lost_to_sudo(const std::vector<std::string>& command, const EnvChanges& env);

// Commands whose server would build in the original folder for every copy.
std::string server_problem(const std::vector<std::string>& command);

// The same for the date alone. `offset` is what the time zone must be ahead of UTC then.
std::string probe_date(Language lang, const std::vector<std::string>& command, const std::string& date,
                       std::optional<int> offset, const EnvChanges& env, const std::filesystem::path& scratch);

// Body of the hidden --self-probe option.
int self_probe();
void set_self_path(std::string path);
const std::string& self_path();

}  // namespace rse
