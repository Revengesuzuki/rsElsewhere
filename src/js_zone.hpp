// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#pragma once
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace rse {

// What a file of JavaScript or TypeScript does to process.env.TZ, without running it
struct JsZone {
    enum class When { now, before, after };  // as soon as the code runs, in beforeEach() and the like, or in afterEach()
    enum class What { set, restore, call, load };
    struct Step {
        When when;
        What what;
        bool nested;       // inside of describe()
        bool some;         // of a describe() next to other tests
        std::string name;  // the function for call, "a.b" for a method of a, "a()" for what a() returns, and the module for load
        std::string given = {};  // what a call hands over that has to do with TZ, see JsReader
    };
    // The steps of each function by its name. "" is the file itself. What only a single test does is left out.
    std::map<std::string, std::vector<Step>> steps;
    // Names from other files: { a as b } from 'm' is b -> (m, a). The name of a whole module is "*", what it exports by default "default".
    std::map<std::string, std::pair<std::string, std::string>> names;
    // back = useZone(env) is back -> ("useZone()", what it is given), and { back } = useZone(env) is back -> "useZone().back".
    std::map<std::string, std::pair<std::string, std::string>> results;
    std::map<std::string, std::string> instances;  // z = new Zone() is z -> Zone
    std::vector<std::string> handed_on;  // export * from 'm', export { a } from 'm'
};

JsZone read_js_zone(const std::string& code);

// What a file and all it imports do to TZ
struct JsEffect {
    bool now = false;        // set as soon as the file is loaded
    bool hook = false;       // set in front of its tests
    bool root_hook = false;  // and outside of describe(), so Mocha does it for every file
    bool some = false;       // the hook is for some of the tests in the file only
    bool back = false;       // put back after its tests
    bool gone = false;       // set or deleted after the tests of a describe()
    bool root_gone = false;  // the same after all tests of the file
    bool restores = false;   // for a function that only puts it back
    std::filesystem::path file;  // where TZ is set
};

class JsReader;

class JsFiles {
public:
    // Reads these files and all they import. Ask for the effect of one afterwards.
    void look_at(const std::vector<std::filesystem::path>& files);
    // Of the file itself, or of a function that it hands out
    JsEffect of(const std::filesystem::path& file, const std::string& function = "");

private:
    struct Config {
        std::vector<std::pair<std::string, std::vector<std::string>>> paths;
        std::string base, extends;
    };
    static std::string text_of(const std::filesystem::path& file);
    // Functions that are given process.env are read once more for that. What is inside of them belongs to such a scope.
    struct Scope {
        std::string name, given;  // no name: the whole file
    };
    struct Function {
        std::filesystem::path file;
        std::string name, given;
        Scope scope;
    };
    JsReader& reader_of(const std::filesystem::path& file);
    const JsZone& read(const std::filesystem::path& file, const Scope& scope);
    JsEffect of_function(const Function& f);
    Function find(const Function& called, int depth);
    // The file behind the name of a module, or empty for a package from elsewhere
    std::filesystem::path resolve(const std::string& module, const std::filesystem::path& from);
    std::filesystem::path resolve_package(const std::string& module, const std::filesystem::path& from);

    std::map<std::string, std::vector<std::string>> importers_;  // the files that name this one
    std::set<std::string> seen_;     // files that were read
    std::set<std::string> touched_;  // those where TZ is set, there or in a file they import
    std::map<std::string, std::shared_ptr<JsReader>> readers_;
    std::map<std::string, bool> mentions_;  // whether "process" stands in a file
    std::map<std::string, size_t> ways_;    // how often a function of a file was read again
    int asking_ = 0;
    std::map<std::string, JsZone> zones_;
    std::map<std::string, JsEffect> effects_;
    std::map<std::string, std::filesystem::path> found_, scopes_;
    std::map<std::string, Config> configs_;
};

}  // namespace rse
