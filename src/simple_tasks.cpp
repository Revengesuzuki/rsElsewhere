// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

// The tasks of Deno, Wireit, taskipy, cargo-make and a build.ninja written by hand
#include <algorithm>
#include <filesystem>
#include <regex>

#include "json.hpp"
#include "paths.hpp"
#include "tasks.hpp"

namespace fs = std::filesystem;

namespace rse {
namespace {

using Words = std::vector<std::string>;
constexpr size_t most = 3000;

bool is_file(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

// The nearest folder from here on up that has one of these files
fs::path folder_with(const Words& names, fs::path at) {
    for (at = at.lexically_normal();; at = folder_of(at)) {
        for (const auto& name : names)
            if (is_file(at / name)) return at;
        if (at == folder_of(at)) return {};
    }
}

Words texts(const Json& value) {  // "a" or ["a", "b"]
    Words all;
    if (!value.text.empty()) all.push_back(value.text);
    for (const auto& [name, one] : value.inside)
        if (name.empty() && !one.text.empty()) all.push_back(one.text);
    return all;
}

bool fits(const std::string& name, const std::string& glob) {
    const size_t star = glob.find('*');
    if (star == std::string::npos) return name == glob;
    const std::string end = glob.substr(star + 1);
    return name.size() + 1 >= glob.size() && name.rfind(glob.substr(0, star), 0) == 0 && name.compare(name.size() - end.size(), end.size(), end) == 0;
}

// The folders below this one that have such a file, at most three levels down
std::vector<fs::path> below(const fs::path& root, const Words& names) {
    std::vector<fs::path> all;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end && all.size() < most; it.increment(ec)) {
        std::error_code none;
        if (!it->is_directory(none)) continue;
        const std::string name = it->path().filename().string();
        if (it.depth() >= 3 || name == "node_modules" || name == "target" || name[0] == '.') it.disable_recursion_pending();
        if (std::any_of(names.begin(), names.end(), [&](const auto& n) { return is_file(it->path() / n); })) all.push_back(it->path());
    }
    std::sort(all.begin(), all.end());
    return all;
}

// ---- deno task

struct Deno {
    std::vector<Task> tasks;
    std::set<std::string> done;

    bool start(const fs::path& folder, const Words& configs, const std::string& name, const std::string& more, const std::string& at) {
        bool any = false;
        for (const auto& config : configs) {
            const fs::path file = folder / config;
            const Json all = parse_json(text_of_file(file.string()));
            for (const auto& [key, task] : all[config == "package.json" ? "scripts" : "tasks"].inside) {
                if (!fits(key, name)) continue;
                any = true;
                if (tasks.size() > most || !done.insert(file.string() + "\n" + key + "\n" + more).second) continue;
                for (const auto& needed : texts(task["dependencies"])) start(folder, configs, needed, "", at);
                Task one;
                one.text = (task.text.empty() ? task["command"].text : task.text) + more;
                one.folder = at.empty() ? folder.string() : at, one.file = file.string();
                tasks.push_back(one);
            }
            if (any) break;  // deno.json goes before package.json
        }
        return any;
    }
};

// ---- Ninja

struct Ninja {
    using Values = std::map<std::string, std::string>;
    struct Edge {
        std::string rule;
        Words out, in, all;  // `all` has the implicit ones too
        Values own;
    };
    Values variables;
    std::map<std::string, Values> rules;
    std::vector<Edge> edges;
    std::map<std::string, size_t> makes;
    Words defaults;
    std::set<size_t> done;
    std::vector<Task> tasks;
    std::string folder, file;

    static std::string expand(const std::string& text, const std::function<std::string(const std::string&)>& is) {
        std::string out;
        for (size_t i = 0; i < text.size(); ++i) {
            if (text[i] != '$' || i + 1 == text.size()) {
                out += text[i];
                continue;
            }
            const char next = text[++i];
            std::string name;
            if (next == '{') {
                const size_t end = std::min(text.find('}', i), text.size());
                name = text.substr(i + 1, end - i - 1), i = end;
            } else if (std::isalnum(static_cast<unsigned char>(next)) || next == '_' || next == '-') {
                while (i < text.size() && (std::isalnum(static_cast<unsigned char>(text[i])) || text[i] == '_' || text[i] == '-')) name += text[i++];
                --i;
            } else {
                out += next;  // "$$", "$ " and "$:"
                continue;
            }
            out += is(name);
        }
        return out;
    }
    std::string global(const std::string& text) const {
        size_t total = 0;
        return expand(text, [&](const std::string& name) {
            const auto it = variables.find(name);
            if (it != variables.end()) total += it->second.size();
            return it == variables.end() || total > 20000 ? std::string() : it->second;
        });
    }
    // Words with "$ " and "$:" in them. ":" and "|" stand alone.
    Words path_words(const std::string& text) const {
        Words out(1);
        for (size_t i = 0; i < text.size(); ++i) {
            const char c = text[i];
            if (c == '$' && i + 1 < text.size()) out.back() += c, out.back() += text[++i];
            else if (c == ' ') out.emplace_back();
            else if (c == ':' || c == '|') {
                if (!out.back().empty() && out.back() != "|") out.emplace_back();
                out.back() += c;
                if (c == ':') out.emplace_back();
            } else {
                if (!out.back().empty() && out.back()[0] == '|') out.emplace_back();
                out.back() += c;
            }
        }
        std::erase(out, "");
        for (auto& w : out)
            if (w != ":" && w[0] != '|') w = global(w);
        return out;
    }

    size_t files = 0, size = 0;
    void read(const std::string& path, int depth) {
        if (depth > 5 || ++files > 1000 || size > 20000000) return;
        std::string text = text_of_file(path);
        size += text.size();
        for (size_t at = 0; (at = text.find("$\n", at)) != std::string::npos;) {
            if (at > 0 && text[at - 1] == '$') {  // "$$" at the end of a line
                at += 2;
                continue;
            }
            size_t end = at + 2;
            while (end < text.size() && text[end] == ' ') ++end;
            text.erase(at, end - at);
        }
        Values* into = nullptr;
        bool raw = false, own = false;
        for (size_t from = 0; from < text.size();) {
            const size_t end = std::min(text.find('\n', from), text.size());
            std::string line = text.substr(from, end - from);
            from = end + 1;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const size_t indent = line.find_first_not_of(' ');
            if (indent == std::string::npos || line[indent] == '#') continue;
            line.erase(0, indent);
            const size_t equals = line.find('=');
            const std::string key = equals == std::string::npos ? "" : line.substr(0, line.find_last_not_of(' ', equals - (equals > 0)) + 1);
            std::string value = equals == std::string::npos ? "" : line.substr(equals + 1);
            value.erase(0, std::min(value.find_first_not_of(' '), value.size()));
            if (indent > 0) {
                if (into) (*into)[key] = raw ? value : global(value);
                else if (own && !edges.empty()) edges.back().own[key] = global(value);
                continue;
            }
            into = nullptr, raw = own = false;
            const std::string word = line.substr(0, line.find(' '));
            const std::string rest = word.size() < line.size() ? line.substr(word.size() + 1) : "";
            if (word == "rule") into = &rules[rest.substr(0, rest.find(' '))], raw = true;
            else if (word == "pool") continue;
            else if (word == "build") {
                Edge edge;
                own = true;
                int part = 0;  // outputs, implicit ones, rule, inputs, the others
                for (const auto& w : path_words(rest)) {
                    if (w == ":" && part < 2) part = 2;
                    else if (w[0] == '|') part = part < 2 ? 1 : 4;
                    else if (part < 2) edge.out.push_back(w);
                    else if (part == 2) edge.rule = w, part = 3;
                    else {
                        if (part == 3) edge.in.push_back(w);
                        edge.all.push_back(w);
                    }
                }
                for (const auto& w : edge.out) makes.emplace(w, edges.size());
                edges.push_back(edge);
            } else if (word == "default") {
                for (const auto& w : path_words(rest)) defaults.push_back(w);
            } else if (word == "include" || word == "subninja") {
                read((fs::path(folder) / global(rest)).string(), depth + 1);
            } else if (equals != std::string::npos) variables[key] = global(value);
        }
    }

    void make(size_t first) {
        std::vector<size_t> todo = {first};
        while (!todo.empty() && tasks.size() < most) {
            const size_t e = todo.back();
            todo.pop_back();
            if (!done.insert(e).second) continue;
            const Edge& edge = edges[e];
            for (const auto& needed : edge.all)
                if (const auto it = makes.find(needed); it != makes.end()) todo.push_back(it->second);
            const auto rule = rules.find(edge.rule);
            if (rule == rules.end()) continue;
            int depth = 0;
            size_t total = 0;  // characters so far, for a variable that holds itself
            std::function<std::string(const std::string&)> is = [&](const std::string& name) -> std::string {
                if (name == "in" || name == "in_newline") return in_quotes(edge.in);
                if (name == "out") return in_quotes(edge.out);
                if (const auto it = edge.own.find(name); it != edge.own.end()) return it->second;
                if (const auto it = rule->second.find(name); it != rule->second.end() && depth < 10) {
                    if (++total; total > 200000) return "";
                    ++depth;
                    const std::string value = expand(it->second, is);
                    --depth;
                    total += value.size();
                    return value;
                }
                const auto it = variables.find(name);
                return it == variables.end() ? "" : it->second;
            };
            Task task;
            task.text = is("command");
            task.folder = folder, task.file = file;
            if (!task.text.empty()) tasks.push_back(task);
        }
    }
};

// ---- cargo-make

struct CargoMake {
    const Outside& outside;
    std::vector<Task> tasks;
    std::set<std::string> done;

    struct File {
        fs::path path;
        Json all;
    };
    std::vector<File> files;  // the one that is nearest first

    void read(const fs::path& path, int depth) {
        if (depth > 5 || files.size() > 50 || !is_file(path)) return;
        files.push_back({path, parse_toml(text_of_file(path.string()))});
        const Json extends = files.back().all["extend"];
        Words names = texts(extends);
        if (!extends["path"].text.empty()) names.push_back(extends["path"].text);
        for (const auto& [none, one] : extends.inside)
            if (!one["path"].text.empty()) names.push_back(one["path"].text);
        for (const auto& name : names) read(folder_of(path) / name, depth + 1);
    }

    std::string filled(const std::string& text, const std::map<std::string, std::string>& set) const {
        static const std::regex name(R"(\$\{(\w+)\})");
        std::string out;
        size_t from = 0;
        for (std::sregex_iterator it(text.begin(), text.end(), name), end; it != end; ++it) {
            out += text.substr(from, static_cast<size_t>(it->position()) - from);
            const auto is = set.find((*it)[1].str());
            out += is != set.end() ? is->second : outside.variable((*it)[1].str()).value_or("");
            from = static_cast<size_t>(it->position() + it->length());
            if (out.size() > 20000) return {};  // a variable that holds itself twice
        }
        return out + text.substr(from);
    }

    void variables(const Json& env, const fs::path& file, Task& into) const {
        for (const auto& [name, value] : env.inside) {
            if (name.empty()) continue;
            const Words unless = texts(value["condition"]["env_not_set"]);
            if (std::find(unless.begin(), unless.end(), name) != unless.end()) continue;
            if (value["unset"].text == "true") {
                into.without.insert(name);
                continue;
            }
            const bool plain = value.inside.empty(), script = !value["script"].null;
            if (!plain && !script && value["value"].null && value["source"].null) continue;  // the variables of a profile
            into.variables[name] = plain ? filled(value.text, into.variables) : script ? "\1" : filled(value["value"].text, into.variables);
            into.from[name] = file.string();
        }
    }

    const Json& task_of(const std::string& name, fs::path& file) const {
        static const Json none;
        for (const auto& f : files)
            if (const Json& task = f.all["tasks"][name]; !task.null || !task.inside.empty()) return file = f.path, task;
        return none;
    }

    void start(const std::string& name, const Words& more, const fs::path& dir, int depth) {
        if (depth > 40 || tasks.size() > most || !done.insert(dir.string() + "\n" + name).second) return;
        fs::path file;
        const Json* own = &task_of(name, file);
        Task task;
        task.folder = dir.string();
        for (auto f = files.rbegin(); f != files.rend(); ++f) {
            variables(f->all["env"], f->path, task);
            variables(f->all["env"]["development"], f->path, task);
        }
        if (own->null && own->inside.empty()) {  // the ones that come with cargo-make
            static const std::map<std::string, std::string> known = {{"test", "cargo test --all-features"}, {"test-flow", "cargo test --all-features"}, {"nextest", "cargo nextest run"}};
            if (const auto is = known.find(name); is != known.end()) {
                task.text = is->second, task.file = files.empty() ? "" : files[0].path.string();
                tasks.push_back(task);
            }
            return;
        }
        // What stands in a task goes before the task that it extends.
        std::vector<const Json*> line;
        for (int up = 0; own && up < 10; ++up) {
            line.push_back(&(*own)[mac() ? "mac" : "linux"]), line.push_back(own);
            const std::string next = !(*own)["extend"].text.empty() ? (*own)["extend"].text : (*own)["alias"].text;
            fs::path none;
            own = next.empty() ? nullptr : &task_of(next, none);
        }
        auto value = [&](const char* key) -> const Json& {
            static const Json none;
            for (const Json* one : line)
                if (const Json& v = (*one)[key]; !v.text.empty() || !v.inside.empty()) return v;
            return none;
        };
        for (const Json& needed : {value("dependencies")})
            for (const auto& [none, one] : needed.inside) start(one.text.empty() ? one["name"].text : one.text, {}, dir, depth + 1);
        for (auto one = line.rbegin(); one != line.rend(); ++one) variables((**one)["env"], file, task);
        if (const std::string cwd = value("cwd").text; !cwd.empty()) task.folder = (dir / filled(cwd, task.variables)).string();
        task.file = file.string();
        const Json& script = value("script");
        if (!value("command").text.empty()) {
            Words words = {filled(value("command").text, task.variables)};
            for (const auto& [none, one] : value("args").inside) {
                if (one.text == "${@}") words.insert(words.end(), more.begin(), more.end());
                else words.push_back(filled(one.text, task.variables));
            }
            task.text = in_quotes(words);
        } else if (!script["file"].text.empty()) task.text = text_of_file((dir / script["file"].text).string());
        else if (!script.null || !script.inside.empty()) {
            for (const auto& one : texts(script)) task.text += one + "\n";
            for (const auto& [none, one] : script["content"].inside) task.text += one.text + "\n";
            task.text += script["content"].text;
        }
        const std::string runner = value("script_runner").text;
        if (!task.text.empty() && (runner.empty() || runner == "@shell" || runner.find("sh") != std::string::npos)) tasks.push_back(task);
        const Json& next = value("run_task");
        Words then = texts(next);
        for (const auto& w : texts(next["name"])) then.push_back(w);
        for (const auto& [none, one] : next.inside)
            for (const auto& w : texts(one["name"])) then.push_back(w);
        for (const auto& w : then) start(w, {}, dir, depth + 1);
    }

    static bool mac() {
#ifdef __APPLE__
        return true;
#else
        return false;
#endif
    }
};

}  // namespace

Tasks deno_tasks(const Words& words, const std::string& folder, const Outside&) {
    if (words.empty() || words[0] != "task") return std::nullopt;
    std::string config, at, filter;
    bool everywhere = false;
    size_t i = 1;
    for (; i < words.size() && words[i][0] == '-'; ++i) {
        const size_t equals = words[i].find('=');
        const std::string option = words[i].substr(0, equals);
        auto value = [&] { return equals != std::string::npos ? words[i].substr(equals + 1) : i + 1 < words.size() ? words[++i] : std::string(); };
        if (option == "-c" || option == "--config") config = value();
        else if (option == "--cwd") at = (fs::path(folder) / value()).lexically_normal().string();
        else if (option == "-f" || option == "--filter") filter = value(), everywhere = true;
        else if (option == "-r" || option == "--recursive") everywhere = true;
        else if (option == "--eval") {
            Task one;
            one.text = value(), one.folder = folder;
            return std::vector<Task>{one};
        }
    }
    if (i >= words.size()) return std::vector<Task>();
    const std::string more = i + 1 < words.size() ? " " + in_quotes(Words(words.begin() + static_cast<long>(i) + 1, words.end())) : "";
    const Words configs = {"deno.json", "deno.jsonc", "package.json"};
    Deno deno;
    if (!config.empty()) {
        const fs::path file = fs::path(folder) / config;
        deno.start(folder_of(file), {file.filename().string()}, words[i], more, at);
        return deno.tasks;
    }
    if (everywhere)
        for (const auto& member : below(folder, configs)) deno.start(member, configs, words[i], more, at);
    // A package without such a task takes the one of the workspace.
    for (fs::path root = folder_with(configs, at.empty() ? folder : at); !root.empty(); root = root == folder_of(root) ? fs::path() : folder_with(configs, folder_of(root)))
        if (deno.start(root, configs, words[i], more, at)) break;
    return deno.tasks;
}

Tasks taskipy_tasks(const Words& words, const std::string& folder, const Outside&) {
    const fs::path root = folder_with({"pyproject.toml"}, folder);
    if (root.empty()) return std::nullopt;
    const fs::path file = root / "pyproject.toml";
    const Json all = parse_toml(text_of_file(file.string()));
    const Json &own = all["tool"]["taskipy"], &tasks = own["tasks"];
    size_t i = 0;
    while (i < words.size() && words[i][0] == '-') ++i;
    if (tasks.inside.empty() || i >= words.size()) return std::nullopt;
    std::vector<Task> out;
    const std::string& name = words[i];
    for (const std::string& key : {"pre_" + name, name, "post_" + name}) {
        const Json& task = tasks[key];
        Task one;
        one.text = task.text.empty() ? task["cmd"].text : task.text;
        if (one.text.empty()) continue;
        if (task["use_vars"].text == "true" || (task["use_vars"].null && own["settings"]["use_vars"].text == "true"))
            for (int round = 0; round < 5 && one.text.size() < 20000; ++round) {  // a variable can have others in it
                std::string filled;
                size_t from = 0;
                for (size_t open; (open = one.text.find('{', from)) != std::string::npos;) {
                    const size_t close = one.text.find('}', open);
                    if (close == std::string::npos) break;
                    const Json& value = own["variables"][one.text.substr(open + 1, close - open - 1)];
                    filled += one.text.substr(from, open - from) + (value.text.empty() ? value["var"].text : value.text);
                    from = close + 1;
                }
                one.text = filled + one.text.substr(from);
            }
        if (const std::string runner = own["settings"]["runner"].text; !runner.empty()) one.text = runner + " " + one.text;
        if (key == name && i + 1 < words.size()) one.text += " " + in_quotes(Words(words.begin() + static_cast<long>(i) + 1, words.end()));
        one.folder = task["cwd"].text.empty() ? root.string() : (root / task["cwd"].text).string(), one.file = file.string();
        out.push_back(one);
    }
    return out;
}

// `words` is the name of the script that is "wireit".
Tasks wireit_tasks(const Words& words, const std::string& folder, const Outside&) {
    std::vector<Task> out;
    std::set<std::string> done;
    std::vector<std::pair<fs::path, std::string>> todo = {{folder, words.at(0)}};
    while (!todo.empty() && out.size() < most) {
        const auto [dir, name] = todo.back();
        todo.pop_back();
        const fs::path file = (dir / "package.json").lexically_normal();
        if (!done.insert(file.string() + "\n" + name).second) continue;
        const Json all = parse_json(text_of_file(file.string()));
        const Json& own = all["wireit"][name];
        for (const auto& [none, needed] : own["dependencies"].inside) {
            const std::string text = needed.text.empty() ? needed["script"].text : needed.text;
            const size_t colon = text[0] == '.' ? text.find(':') : std::string::npos;  // "../other:build"
            if (colon != std::string::npos) todo.emplace_back(dir / text.substr(0, colon), text.substr(colon + 1));
            else if (text.rfind("<workspaces>#", 0) == 0) {
                for (const auto& member : below(dir, {"package.json"})) todo.emplace_back(member, text.substr(13));
            } else if (text.rfind("<this>#", 0) == 0) todo.emplace_back(dir, text.substr(7));
            else todo.emplace_back(dir, text);
        }
        Task task;
        task.text = own.null && own.inside.empty() ? all["scripts"][name].text : own["command"].text;
        if (task.text.empty() || task.text.rfind("wireit", 0) == 0) continue;
        task.folder = dir.lexically_normal().string(), task.file = file.string();
        for (const auto& [variable, value] : own["env"].inside)
            if (!value.text.empty()) task.variables[variable] = value.text, task.from[variable] = file.string();  // and not {"external": true}
        if (words.size() > 1 && name == words[0] && out.empty()) task.text += " " + in_quotes(Words(words.begin() + 1, words.end()));
        out.push_back(task);
    }
    return out;
}

Tasks ninja_tasks(const Words& words, const std::string& folder, const Outside&) {
    static const std::set<std::string> with_value = {"-j", "-k", "-l", "-d", "-w", "-t"};
    Ninja ninja;
    ninja.folder = folder;
    std::string file = "build.ninja";
    Words targets;
    for (size_t i = 0; i < words.size(); ++i) {
        const std::string option = words[i].substr(0, 2), rest = words[i].size() > 2 ? words[i].substr(2) : "";
        if (option == "-t" || words[i] == "--version") return std::vector<Task>();
        if (option == "-C" || option == "-f") {
            const std::string value = !rest.empty() ? rest : i + 1 < words.size() ? words[++i] : "";
            if (option == "-C") ninja.folder = (fs::path(folder) / value).lexically_normal().string();
            else file = value;
        } else if (with_value.count(words[i])) ++i;
        else if (words[i][0] != '-') targets.push_back(words[i]);
    }
    ninja.file = (fs::path(ninja.folder) / file).string();
    ninja.read(ninja.file, 0);
    if (ninja.edges.empty()) return std::nullopt;
    if (targets.empty()) targets = ninja.defaults;
    for (const auto& target : targets)
        if (const auto it = ninja.makes.find(target); it != ninja.makes.end()) ninja.make(it->second);
    if (targets.empty())
        for (size_t e = 0; e < ninja.edges.size(); ++e) ninja.make(e);
    return ninja.tasks;
}

// `words` is what stands behind "cargo make".
Tasks cargo_make_tasks(const Words& words, const std::string& folder, const Outside& outside) {
    static const std::set<std::string> with_value = {"-p", "--profile", "-l", "--loglevel", "--env-file", "--output-format", "--output-file", "--skip-tasks", "--skip-tasks-pattern", "--print-steps"};
    std::string name, file;
    fs::path dir = folder;
    Task given;
    Words more;
    size_t i = 0;
    for (; i < words.size() && name.empty(); ++i) {
        const size_t equals = words[i].find('=');
        const std::string option = words[i].substr(0, equals);
        auto value = [&] { return equals != std::string::npos ? words[i].substr(equals + 1) : i + 1 < words.size() ? words[++i] : std::string(); };
        if (option == "--makefile") file = value();
        else if (option == "--cwd") dir = (dir / value()).lexically_normal();
        else if (option == "-t" || option == "--task") name = value();
        else if (option == "-e" || option == "--env") {
            const std::string set = value();
            if (const size_t at = set.find('='); at != std::string::npos) given.variables[set.substr(0, at)] = set.substr(at + 1);
        } else if (with_value.count(option)) value();
        else if (words[i][0] != '-') name = words[i];
    }
    if (i < words.size()) more.assign(words.begin() + static_cast<long>(i), words.end());
    std::vector<Task> out;
    std::vector<fs::path> folders = {dir};
    const bool workspace = text_of_file((dir / "Cargo.toml").string()).find("[workspace]") != std::string::npos;
    if (workspace)
        for (const auto& member : below(dir, {"Makefile.toml"})) folders.push_back(member);
    for (const auto& at : folders) {
        CargoMake make{outside, {}, {}, {}};
        make.read(at / (file.empty() || at != dir ? "Makefile.toml" : file), 0);
        make.start(name.empty() ? "default" : name, more, at, 0);
        for (Task& task : make.tasks) {
            for (const auto& [variable, value] : given.variables) task.variables[variable] = value, task.from[variable] = task.file;
            out.push_back(task);
        }
    }
    return out;
}

}  // namespace rse
