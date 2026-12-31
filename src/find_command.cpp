// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "find_command.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <regex>

#include "process.hpp"

namespace fs = std::filesystem;

namespace rse {
namespace {

std::string read_text(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

std::vector<fs::path> files_in(const fs::path& dir) {
    std::vector<fs::path> out;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) out.push_back(it->path());
    std::sort(out.begin(), out.end());
    return out;
}

// The first file below `dir`, three levels deep, whose name fits.
bool has_test(const fs::path& dir, const char* pattern) {
    const std::regex wanted(pattern);
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        if (it.depth() >= 3) it.disable_recursion_pending();
        if (std::regex_search(it->path().filename().string(), wanted)) return true;
    }
    return false;
}

}  // namespace

std::map<std::string, std::string> package_scripts(const std::string& package) {
    std::map<std::string, std::string> out;
    static const std::regex scripts(R"re("scripts"\s*:\s*\{)re");
    std::smatch found;
    if (!std::regex_search(package, found, scripts)) return out;
    std::string key;
    bool value = false;
    for (size_t i = static_cast<size_t>(found.position() + found.length()); i < package.size() && package[i] != '}'; ++i) {
        if (package[i] == ':') value = true;
        if (package[i] == ',') value = false;
        if (package[i] != '"') continue;
        std::string text;
        for (++i; i < package.size() && package[i] != '"'; ++i) {
            if (package[i] != '\\' || i + 1 >= package.size()) {
                text += package[i];
                continue;
            }
            const char sign = package[++i];
            const long code = sign == 'u' && i + 4 < package.size() ? std::strtol(package.substr(i + 1, 4).c_str(), nullptr, 16) : 0;
            if (code >= ' ' && code < 127) text += static_cast<char>(code), i += 4;
            else text += sign == 'n' ? '\n' : sign == 't' ? '\t' : sign;
        }
        if (!value) key = text;
        else out.emplace(key, text);
    }
    return out;
}

std::vector<FoundCommand> find_commands(const fs::path& dir) {
    std::vector<FoundCommand> out;
    auto has = [&](const std::string& f) { std::error_code ec; return fs::exists(dir / f, ec); };
    auto add = [&](std::vector<std::string> command, std::string file) { out.push_back({std::move(command), std::move(file)}); };
    auto own = [&](const char* wrapper, const char* tool) { return has(wrapper) ? std::string("./") + wrapper : std::string(tool); };
    const auto files = files_in(dir);
    auto ending = [&](std::initializer_list<const char*> endings) {
        for (const auto& f : files)
            for (const char* e : endings)
                if (f.extension() == e) return f.filename().string();
        return std::string();
    };

    if (has("pom.xml")) add({own("mvnw", "mvn"), "test"}, "pom.xml");
    for (const char* f : {"build.gradle", "build.gradle.kts"})
        if (has(f)) add({own("gradlew", "gradle"), "test", "--rerun-tasks"}, f);
    if (has("build.sbt")) {
        const bool second = std::regex_search(read_text(dir / "project/build.properties"), std::regex(R"(sbt\.version\s*=\s*2)"));
        add(second ? std::vector<std::string>{"sbt", "--server", "testFull"} : std::vector<std::string>{"sbt", "test"}, "build.sbt");
    }
    if (const std::string f = ending({".sln", ".slnx"}); !f.empty()) add({"dotnet", "test"}, f);
    else if (const std::string p = ending({".csproj", ".fsproj"}); !p.empty()) add({"dotnet", "test"}, p);
    if (has("go.mod")) add({"go", "test", "-count=1", "-v", "./..."}, "go.mod");
    if (has("Cargo.toml")) {
        const bool workspace = read_text(dir / "Cargo.toml").find("[workspace]") != std::string::npos;
        add(workspace ? std::vector<std::string>{"cargo", "test", "--workspace", "--no-fail-fast"}
                      : std::vector<std::string>{"cargo", "test", "--no-fail-fast"}, "Cargo.toml");
    }
    if (has("composer.json"))
        for (const char* tool : {"vendor/bin/pest", "vendor/bin/phpunit", "vendor/bin/simple-phpunit"})
            if (has(tool) && (has("phpunit.xml") || has("phpunit.xml.dist") || has("phpunit.dist.xml"))) {
                add({tool}, "composer.json");
                break;
            }
    if (has("Gemfile")) {
        if (has_test(dir / "spec", R"(_spec\.rb$)")) add({"bundle", "exec", "rspec"}, "Gemfile");
        else if (has("Rakefile") && has_test(dir / "test", R"(\.rb$)")) add({"bundle", "exec", "rake", "test"}, "Gemfile");
    }
    if (has("package.json")) {
        const std::string script = package_scripts(read_text(dir / "package.json"))["test"];
        if (!script.empty() && script.find("no test specified") == std::string::npos) {
            const char* tool = has("pnpm-lock.yaml") ? "pnpm" : has("yarn.lock") ? "yarn" : "npm";
            add({tool, "test"}, "package.json");
        }
    }
    if (has("pubspec.yaml"))
        add({std::regex_search(read_text(dir / "pubspec.yaml"), std::regex(R"(\n\s+sdk:\s*flutter)")) ? "flutter" : "dart", "test"}, "pubspec.yaml");
    if (has("Package.swift")) add({"swift", "test"}, "Package.swift");
    if (has("mix.exs")) add({"mix", "test"}, "mix.exs");
    if (has("DESCRIPTION") && has("tests/testthat")) add({"Rscript", "-e", "devtools::test()"}, "DESCRIPTION");
    if (has(".busted") || (!ending({".rockspec"}).empty() && has_test(dir / "spec", R"(_spec\.lua$)"))) add({"busted"}, has(".busted") ? ".busted" : "spec");
    for (const char* f : {"Makefile.PL", "Build.PL", "dist.ini", "cpanfile"})
        if (has(f) && has_test(dir / "t", R"(\.t$)")) {
            add({"prove", "-lr", "t"}, f);
            break;
        }
    for (const char* f : {"pyproject.toml", "setup.py", "setup.cfg", "tox.ini", "pytest.ini"}) {
        if (!has(f)) continue;
        const bool pytest = has("pytest.ini") || has("conftest.py") || read_text(dir / f).find("pytest") != std::string::npos ||
                            has_test(dir / "tests", R"(^(test_.*|.*_test|conftest)\.py$)") || has_test(dir / "test", R"(^(test_.*|.*_test|conftest)\.py$)");
        if (!pytest) continue;
        std::string python = "python3";
        for (const char* v : {".venv", "venv"})
            if (env_or_empty("VIRTUAL_ENV").empty() && has(std::string(v) + "/bin/python")) {
                python = std::string(v) + "/bin/python";
                break;
            }
        add({python, "-m", "pytest"}, f);
        break;
    }
    if (out.empty() && has("CTestTestfile.cmake")) add({"ctest", "--output-on-failure"}, "CTestTestfile.cmake");
    if (out.empty())
        for (const auto& f : files) {
            const std::string name = f.filename().string();
            if (has(name + "/CTestTestfile.cmake")) add({"ctest", "--test-dir", name, "--output-on-failure"}, name + "/CTestTestfile.cmake");
        }
    return out;
}

}  // namespace rse
