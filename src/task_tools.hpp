// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

// Shared by the files that read tasks
#pragma once
#include <filesystem>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "json.hpp"
#include "tasks.hpp"

namespace rse {

namespace fs = std::filesystem;
using Words = std::vector<std::string>;
using Variables = std::map<std::string, std::string>;
using Variable = std::function<std::optional<std::string>(const std::string&)>;
inline const std::string kUnknown(1, '\1');
constexpr size_t kMostTasks = 2000;

std::string trimmed(const std::string& s);
bool is_file(const fs::path& p);
bool one_of(const std::string& word, std::initializer_list<const char*> list);
Words texts(const Json& value);  // of a list, or the one text
bool is_list(const Json& value);
// ${NAME}, ${NAME:-a} and ${NAME:+a}, and $NAME if `bare`
std::string filled(const std::string& text, const Variable& variable, bool bare, int depth = 0);
// Words the way shlex of Python makes them. With `variable` also $NAME, and "#" starts a comment, as in a cmd of poe.
Words split_words(const std::string& text, const Variable& variable = {});
Words joined(Words a, const Words& b);
Words from(const Words& words, size_t i);
void put_call(Task& task, const std::string& call, const fs::path& folder);  // "module.name:function(a)"
fs::path folder_with(const std::string& name, fs::path folder);
bool option(const Words& words, size_t& i, std::initializer_list<const char*> names, std::string& value);
Json parse_yaml(const std::string& text);
Json json_text(std::string text);

// The variables on the way from one task to the next
struct Around {
    Variables is, from;
    std::set<std::string> without;

    void set(const std::string& name, const std::string& value, const std::string& file) {
        is[name] = value, from[name] = file;
        without.erase(name);
    }
    Variable over(const Outside& outside) const {
        return [this, &outside](const std::string& name) -> std::optional<std::string> {
            if (const auto found = is.find(name); found != is.end()) return found->second;
            return without.count(name) ? std::nullopt : outside.variable(name);
        };
    }
    void put_into(Task& task) const { task.variables = is, task.from = from, task.without = without; }
};

// Ways through a file where nobody can tell what a condition gives: do { ... if (ways.pick("line 3")) ... } while (ways.next());
class Ways {
public:
    bool pick(const std::string& id) {
        size_t n = 0;
        while (n < asked_.size() && asked_[n] != id) ++n;
        if (n == asked_.size()) asked_.push_back(id);
        return (now_ >> (n < 4 ? n : 0)) & 1;
    }
    bool next() { return ++now_ < (size_t{1} << (asked_.size() < 4 ? asked_.size() : 4)); }

private:
    Words asked_;
    size_t now_ = 0;
};
// Leaves out what an earlier way gave already
void add_new(std::vector<Task>& all, std::set<std::string>& seen, const std::vector<Task>& more);

}  // namespace rse
