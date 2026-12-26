// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include <algorithm>

#include "paths.hpp"
#include "task_tools.hpp"
#include "templates.hpp"

namespace rse {
namespace {

using Values = std::map<std::string, Json>;

class Taskfile {
public:
    Taskfile(const fs::path& file, fs::path root, fs::path here, const Outside& outside, Ways& ways) : root_(std::move(root)), here_(std::move(here)), outside_(outside), ways_(ways) {
        read(file, "", Include{}, 0);
        // ENV_PRECEDENCE is an experiment. Without it, "env:" sets only what has no value yet.
        const Json settings = parse_yaml(text_of_file((root_ / ".taskrc.yml").string()));
        over_ = outside_.variable("TASK_X_ENV_PRECEDENCE").value_or(settings["experiments"]["ENV_PRECEDENCE"].text) == "1";
    }

    std::vector<Task> tasks;
    std::vector<std::pair<std::string, Json>> given;  // A=1 in the command
    Words behind;                                     // what stands behind "--"

    void start(const std::string& name) {
        load_env();
        run(name, {}, 0);
    }

private:
    struct Include {
        std::string dir;
        const Json* vars = nullptr;
        bool advanced = false, flat = false;
        Words without;
    };
    struct One {
        Json task;
        std::string file, dir, space;
        Json include_vars, file_vars;
        Words aliases;
    };
    struct Set {
        std::string name;
        Json value;
        std::string file;
    };

    static void put(std::vector<Set>& all, const Json& from, const std::string& file) {
        for (const auto& [name, value] : from.inside) {
            const auto is = std::find_if(all.begin(), all.end(), [&, n = name](const Set& s) { return s.name == n; });
            if (is == all.end()) all.push_back({name, value, file});
            else *is = {name, value, file};
        }
    }

    static fs::path taskfile_in(const fs::path& folder) {
        for (const char* name : {"Taskfile.yml", "taskfile.yml", "Taskfile.yaml", "taskfile.yaml", "Taskfile.dist.yml", "taskfile.dist.yml", "Taskfile.dist.yaml", "taskfile.dist.yaml"})
            if (is_file(folder / name)) return folder / name;
        return {};
    }

    void read(const fs::path& file, const std::string& space, const Include& include, int depth) {
        if (depth > 8 || !is_file(file) || ++files_ > 100) return;
        const Json all = parse_yaml(text_of_file(file.string()));
        put(vars_, all["vars"], file.string());
        put(env_, all["env"], file.string());
        if (depth == 0) dotenv_ = texts(all["dotenv"]);
        for (const auto& [name, task] : all["tasks"].inside) {
            if (std::find(include.without.begin(), include.without.end(), name) != include.without.end()) continue;
            One one{task, file.string(), include.dir, space, include.vars ? *include.vars : Json(), include.advanced ? all["vars"] : Json(), {}};
            for (const auto& alias : texts(task["aliases"])) one.aliases.push_back(space + alias);
            all_.emplace(space + name, one);
        }
        for (const auto& [name, is] : all["includes"].inside) {
            Include next;
            next.advanced = is.text.empty();
            next.flat = is["flatten"].text == "true";
            next.without = texts(is["excludes"]);
            Json vars = include.vars ? *include.vars : Json();
            for (const auto& v : is["vars"].inside) vars.inside.insert(vars.inside.begin(), v);
            next.vars = &vars;
            Values values;
            const std::string where = filled_in(is.text.empty() ? is["taskfile"].text : is.text, base_values(values, folder_of(file).string()));
            if (where.empty() || where.find("://") != std::string::npos || where.find('\1') != std::string::npos) continue;
            fs::path at = (folder_of(file) / where).lexically_normal();
            std::error_code ec;
            if (fs::is_directory(at, ec)) at = taskfile_in(at);
            const std::string dir = filled_in(is["dir"].text, base_values(values, folder_of(file).string()));
            next.dir = dir.empty() ? include.dir : (depth ? folder_of(file) / dir : fs::path(dir)).string();
            const std::string inside = next.flat ? space : space + name + ":";
            read(at, inside, next, depth + 1);
            // "task a" is "task a:default", and the names of an include have others too.
            if (next.flat) continue;
            if (const auto usual = all_.find(inside + "default"); usual != all_.end()) usual->second.aliases.push_back(space + name);
            for (const auto& alias : texts(is["aliases"]))
                for (auto& [full, one] : all_)
                    if (full.rfind(inside, 0) == 0) {
                        one.aliases.push_back(space + alias + ":" + full.substr(inside.size()));
                        if (full == inside + "default") one.aliases.push_back(space + alias);
                    }
        }
    }

    // ---- variables

    TemplateNames names(const Values& values) const {
        TemplateNames out;
        out.variable = [this, &values](const std::string& name) -> std::optional<Json> {
            if (const auto is = values.find(name); is != values.end()) return is->second;
            const auto is = outside_.variable(name);
            return is ? std::optional(json_text(*is)) : std::nullopt;
        };
        out.function = [this](const std::string& name, const Arguments& a) -> std::optional<Json> {
            if ((name == "env" || name == "expandenv") && a.size() == 1) return json_text(name == "env" ? outside_.variable(a[0].second.text).value_or("") : filled(a[0].second.text, outside_.variable, true));
            return std::nullopt;
        };
        out.pick = [this](const std::string& id) { return ways_.pick(id); };
        return out;
    }
    std::string filled_in(const std::string& text, const Values& values) const { return go_template(text, names(values)); }
    const Values& base_values(Values& values, const std::string& folder) const {
        values = {{"ROOT_DIR", json_text(root_.string())}, {"USER_WORKING_DIR", json_text(here_.string())}, {"TASKFILE_DIR", json_text(folder)}, {"TASK_EXE", json_text("task")}};
        return values;
    }

    Json every_text(const Json& is, const Values& values, int depth = 0) const {
        Json out = is;
        out.text = filled_in(is.text, values);
        if (is.text == "false" || is.text == "0") out.null = true;
        if (depth < 20)
            for (auto& [name, one] : out.inside) one = every_text(one, values, depth + 1);
        return out;
    }
    // "a", {sh: echo a}, {ref: .B} or {map: ...}
    Json worth(const Json& is, const Values& values, const std::string& folder) const {
        if (is_list(is)) return every_text(is, values);
        if (const Json& sh = is["sh"]; !sh.null) return json_text(trimmed(outside_.output(filled_in(sh.text, values), folder)));
        if (const Json& ref = is["ref"]; !ref.null) return go_value(ref.text, names(values));
        if (const Json& map = is["map"]; !map.null) return every_text(map, values);
        return is["value"].null ? every_text(is, values) : every_text(is["value"], values);
    }

    // As Task does it: the env and vars of the files, of the include, of the one that calls, and its own
    Values values_of(const std::string& name, const One& one, const Json& call, const Words& matches) const {
        Values out;
        base_values(out, folder_of(one.file).string());
        out["TASKFILE"] = json_text(one.file), out["ROOT_TASKFILE"] = json_text(one.file), out["TASK"] = json_text(name), out["ALIAS"] = json_text(name);
        out["TASK_VERSION"] = json_text("3.0.0");
        const std::string root = root_.string();
        Json rest;
        rest.null = false;
        for (const auto& w : behind) rest.inside.push_back({"", json_text(w)});
        out["CLI_ARGS"] = json_text(in_quotes(behind)), out["CLI_ARGS_LIST"] = rest;
        for (const auto& s : env_) out[s.name] = worth(s.value, out, root);
        for (const auto& s : vars_)
            if (std::none_of(given.begin(), given.end(), [&](const auto& g) { return g.first == s.name; })) out[s.name] = worth(s.value, out, root);
        for (const auto& [n, value] : given) out[n] = value;
        if (!matches.empty()) {
            Json list;
            list.null = false;
            for (const auto& m : matches) list.inside.push_back({"", json_text(m)});
            out["MATCH"] = list;
        }
        const std::string dir = (root_ / one.dir / filled_in(one.task["dir"].text, out)).lexically_normal().string();
        for (const Json* more : {&one.include_vars, &one.file_vars, &call, &one.task["vars"]})
            for (const auto& [n, value] : more->inside) out[n] = more == &call ? value : worth(value, out, dir);
        return out;
    }

    void load_env() {
        Values values;
        base_values(values, root_.string());
        for (const auto& s : vars_) values[s.name] = worth(s.value, values, root_.string());
        for (const auto& name : dotenv_) {
            const std::string file = (root_ / filled_in(name, values)).lexically_normal().string();
            for (const auto& [n, value] : env_file(file, outside_.variable))
                if (std::none_of(env_.begin(), env_.end(), [&, k = n](const Set& s) { return s.name == k; })) env_.push_back({n, json_text(value), file});
        }
    }

    // ---- running

    static bool fits(const std::string& name, const std::string& pattern, Words& matches) {
        const size_t star = pattern.find('*');
        if (star == std::string::npos) return name == pattern;
        if (name.size() + 1 < star || name.compare(0, star, pattern, 0, star) != 0) return false;
        const std::string rest = pattern.substr(star + 1);
        for (size_t end = name.size() + 1; end-- > star;) {
            Words more;
            if (fits(name.substr(end), rest, more)) return matches.push_back(name.substr(star, end - star)), matches.insert(matches.end(), more.begin(), more.end()), true;
        }
        return false;
    }

    static bool runs_here(const Json& platforms) {
        const Words all = texts(platforms);
#ifdef __APPLE__
        const std::string own = "darwin";
#else
        const std::string own = "linux";
#endif
        return all.empty() || std::any_of(all.begin(), all.end(), [&](const std::string& p) { return p == own || p.rfind(own + "/", 0) == 0 || p == "amd64" || p == "arm64"; });
    }

    void run(const std::string& asked, const Json& call, int depth) {
        if (depth > 25 || tasks.size() > kMostTasks || ++runs_ > 5000) return;
        const One* one = nullptr;
        std::string name = asked;
        Words matches;
        if (const auto is = all_.find(asked); is != all_.end()) one = &is->second;
        for (const auto& [n, o] : all_)
            if (!one && std::find(o.aliases.begin(), o.aliases.end(), asked) != o.aliases.end()) one = &o, name = n;
        for (const auto& [n, o] : all_)
            if (!one && n.find('*') != std::string::npos && fits(asked, n, matches)) one = &o, name = n;
        if (!one || !runs_here(one->task["platforms"])) return;
        const Json& task = one->task;
        const Values values = values_of(name, *one, call, matches);
        const std::string at = filled(filled_in(task["dir"].text, values), outside_.variable, true);
        const fs::path folder = (root_ / one->dir / at).lexically_normal();

        // The variables of the shell. What has a value already keeps it.
        Around around;
        std::map<std::string, std::string> set, from;
        auto add = [&](const std::string& n, const Json& value, const std::string& file) {
            const Json is = worth(value, values, folder.string());
            if (is.inside.empty()) set[n] = is.text, from[n] = file;
        };
        for (const auto& s : env_) add(s.name, s.value, s.file);
        std::set<std::string> loaded;
        for (const auto& file : texts(task["dotenv"])) {
            const std::string path = (folder / filled_in(file, values)).lexically_normal().string();
            for (const auto& [n, value] : env_file(path, outside_.variable))
                if (loaded.insert(n).second) set[n] = value, from[n] = path;
        }
        for (const auto& [n, value] : task["env"].inside) add(n, value, one->file);
        for (const auto& [n, value] : set)
            if (over_ || !outside_.variable(n)) around.set(n, value, from[n]);

        const std::string guard = filled_in(task["if"].text, values);
        auto put_text = [&](const std::string& text, const std::string& condition) {
            if (trimmed(condition) == "false" || trimmed(guard) == "false") return;
            // Each command has a shell of its own.
            if (text.rfind("export ", 0) == 0 && text.find_first_of(";&\n") == std::string::npos) return;
            Task out;
            out.text = text;
            for (const auto& c : {condition, guard})
                if (!c.empty()) out.text = "if " + c + "; then\n" + out.text + "\nfi";
            out.folder = folder.string(), out.file = one->file;
            around.put_into(out);
            tasks.push_back(out);
        };
        // A task that is named inside of an include belongs to it. ":a" is one of the first file.
        auto full = [&](const std::string& n) { return !n.empty() && n[0] == ':' ? n.substr(1) : one->space + n; };
        auto step = [&](const Json& is, const Values& now) {
            if (!runs_here(is["platforms"])) return;
            const std::string other = filled_in(is["task"].text, now);
            if (!other.empty()) {
                Json with;
                for (const auto& [n, value] : is["vars"].inside) with.inside.push_back({n, worth(value, now, folder.string())});
                return run(full(other), with, depth + 1);
            }
            const std::string text = filled_in(is.text.empty() ? is["cmd"].text : is.text, now);
            if (!trimmed(text).empty()) put_text(text, filled_in(is["if"].text, now));
        };
        auto each = [&](const Json& is) {
            const Json& loop = is["for"];
            if (loop.null) return step(is, values);
            const std::string item = loop["as"].text.empty() ? "ITEM" : loop["as"].text;
            for (const auto& [key, value] : items(loop, task, values).inside) {
                if (tasks.size() > kMostTasks) return;
                Values now = values;
                now[item] = value;
                if (!key.empty()) now["KEY"] = json_text(key);
                step(is, now);
            }
        };
        const Json& deps = task["deps"];
        for (const auto& [none, dep] : deps.inside) {
            if (!dep.text.empty()) run(full(filled_in(dep.text, values)), {}, depth + 1);
            else each(dep);
        }
        const Json& cmds = !task.text.empty() || is_list(task) ? task : task["cmds"].null ? task["cmd"] : task["cmds"];
        std::vector<const Json*> later;
        if (!is_list(cmds)) {
            if (!cmds.null) each(cmds);
            return;
        }
        for (const auto& [none, cmd] : cmds.inside) {
            if (cmd["defer"].null) each(cmd);
            else later.push_back(&cmd["defer"]);
        }
        for (const Json* cmd : later) each(*cmd);
    }

    // What "for:" goes through
    Json items(const Json& loop, const Json& task, const Values& values) const {
        Json out;
        out.null = false;
        if (is_list(loop)) return every_text(loop, values);
        if (loop.text == "sources" || loop.text == "generates") {
            for (const auto& glob : texts(task[loop.text])) {
                const std::string is = filled_in(glob, values);
                out.inside.push_back({"", json_text(is.find_first_of("*?{[") == std::string::npos ? is : kUnknown)});
            }
            return out;
        }
        if (const std::string name = loop["var"].text; !name.empty()) {
            const auto is = names(values).variable(name);
            if (!is) return out;
            if (!is->inside.empty()) return *is;
            const std::string split = loop["split"].text;
            size_t at = 0;
            if (split.empty())
                for (const auto& w : split_words(is->text)) out.inside.push_back({"", json_text(w)});
            else
                for (size_t next = 0; next != std::string::npos; at = next + split.size()) {
                    next = is->text.find(split, at);
                    out.inside.push_back({"", json_text(is->text.substr(at, next == std::string::npos ? next : next - at))});
                }
            return out;
        }
        // Every row of the matrix with every other
        out.inside.push_back({"", Json()});
        for (const auto& [name, raw] : loop["matrix"].inside) {
            const Json column = raw["ref"].null ? every_text(raw, values) : go_value(raw["ref"].text, names(values));
            std::vector<JsonEntry> more;
            for (const auto& [none, row] : out.inside)
                for (const auto& [none2, value] : column.inside) {
                    if (more.size() > 500) break;
                    more.push_back({"", row});
                    more.back().second.null = false;
                    more.back().second.inside.push_back({name, value});
                }
            out.inside = more;
        }
        return out;
    }

    fs::path root_, here_;
    const Outside& outside_;
    Ways& ways_;
    std::map<std::string, One> all_;
    std::vector<Set> vars_, env_;
    Words dotenv_;
    bool over_ = false;
    size_t files_ = 0, runs_ = 0;

public:
    static fs::path in(const fs::path& folder) { return taskfile_in(folder); }
};

}  // namespace

Tasks taskfile_tasks(const Words& words, const std::string& folder, const Outside& outside) {
    std::string dir, file, value;
    Words names, behind;
    std::vector<std::pair<std::string, Json>> given;
    for (size_t i = 0; i < words.size(); ++i) {
        const std::string& w = words[i];
        if (w == "--") {
            behind = from(words, i + 1);
            break;
        }
        if (w[0] != '-') {
            if (const size_t equals = w.find('='); equals != std::string::npos && equals > 0) given.emplace_back(w.substr(0, equals), json_text(w.substr(equals + 1)));
            else names.push_back(w);
            continue;
        }
        if (one_of(w, {"-n", "--dry", "-l", "--list", "-a", "--list-all", "--summary", "--version", "-h", "--help", "-i", "--init", "--status", "-g", "--global", "--experiments", "--clear-cache"})) return std::vector<Task>();
        if (option(words, i, {"--dir", "-d"}, dir) || option(words, i, {"--taskfile", "-t"}, file)) continue;
        option(words, i, {"--cacert", "--cert", "--cert-key", "--completion", "--concurrency", "-C", "--expiry", "--interval", "-I", "--output", "-o", "--output-group-begin", "--output-group-end", "--remote-cache-dir", "--sort", "--temp-dir", "--timeout", "--trusted-hosts"}, value);
    }
    fs::path at = (fs::path(folder) / dir).lexically_normal(), found;
    if (!file.empty()) {
        found = (fs::path(folder) / file).lexically_normal();
        std::error_code ec;
        if (fs::is_directory(found, ec)) found = Taskfile::in(found);
        if (dir.empty()) at = folder_of(found);
    } else
        for (fs::path up = at;; up = folder_of(up)) {
            if (found = Taskfile::in(up); !found.empty()) at = up;
            if (!found.empty() || !dir.empty() || up == folder_of(up)) break;
        }
    if (!is_file(found)) return std::nullopt;
    if (names.empty()) names = {"default"};
    std::vector<Task> out;
    std::set<std::string> seen;
    Ways ways;
    do {
        Taskfile all(found, at, folder, outside, ways);
        all.given = given, all.behind = behind;
        for (const auto& name : names) all.start(name);
        add_new(out, seen, all.tasks);
    } while (ways.next());
    return out;
}

}  // namespace rse
