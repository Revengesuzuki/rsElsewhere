// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include <algorithm>
#include <cctype>

#include "paths.hpp"
#include "task_tools.hpp"
#include "templates.hpp"

namespace rse {
namespace {

class Mise {
public:
    Mise(const fs::path& folder, const std::string& environment, const Outside& outside, Ways& ways) : here_(folder.lexically_normal()), outside_(outside), ways_(ways) {
        std::vector<fs::path> folders;
        for (fs::path at = here_;; at = folder_of(at)) {
            folders.insert(folders.begin(), at);
            if (at == folder_of(at)) break;
        }
        if (const auto home = outside_.variable("HOME")) read(fs::path(*home) / ".config/mise/config.toml", *home);
        // The last one wins.
        Words names = {".config/mise/config", ".config/mise", ".mise/config", "mise/config", ".mise", "mise"};
        for (const auto& at : folders) {
            const size_t before = configs_.size();
            for (const auto& name : names) read(at / (name + ".toml"), at);
            for (const auto& one : split_words(commas(environment)))
                for (const auto& name : names) read(at / (name + "." + one + ".toml"), at);
            for (const auto& name : names) read(at / (name + ".local.toml"), at);
            for (const auto& one : split_words(commas(environment)))
                for (const auto& name : names) read(at / (name + "." + one + ".local.toml"), at);
            Words own;
            for (size_t c = before; c < configs_.size(); ++c)
                if (const Words is = texts(configs_[c].all["task_config"]["includes"]); !is.empty()) own = is;
            if (own.empty()) own = {"mise-tasks", ".mise-tasks", "mise/tasks", ".mise/tasks", ".config/mise/tasks"};
            for (const auto& name : own) included(at / name, at);
            for (size_t c = before; c < configs_.size(); ++c) {
                const std::string dir = configs_[c].all["task_config"]["dir"].text;
                for (const auto& [name, task] : configs_[c].all["tasks"].inside) all_[name] = {task, configs_[c].file, at, dir, ""};
            }
        }
        for (const auto& c : configs_) {
            if (c.all["env"].null && c.all["vars"].null) continue;
            environment_of(c.all["env"], around_, scripts_, c.root, c.file);
            for (const auto& [name, value] : c.all["vars"].inside) vars_[name] = rendered(value.text.empty() ? value["value"].text : value.text, around_, c.root, {});
        }
        if (const auto file = outside_.variable("MISE_ENV_FILE")) load(folder_with(*file, here_) / *file, around_);
        const std::string root = configs_.empty() ? here_.string() : configs_.back().root.string();
        around_.set("MISE_ORIGINAL_CWD", here_.string(), ""), around_.set("MISE_PROJECT_ROOT", root, "");
    }

    std::vector<Task> tasks;
    bool skip_needs = false;
    std::string shell;  // -s "bash -c"

    bool has(const std::string& name) const { return !matching(name).empty(); }
    void start(const std::string& name, const Words& words) {
        for (const auto& one : matching(name)) run(one, words, {}, 0);
    }
    void plain(const std::string& text) { put(text, here_.string(), around_, scripts_, ""); }

private:
    struct Config {
        Json all;
        std::string file;
        fs::path root;
    };
    struct One {
        Json task;
        std::string file;
        fs::path root;
        std::string dir;     // task_config.dir
        std::string script;  // a file that is the task
    };
    struct Given {  // what the arguments of a task are, by "usage" or by the functions in its text
        std::map<std::string, std::string> values;
        Words free;
    };

    static std::string commas(std::string s) { return std::replace(s.begin(), s.end(), ',', ' '), s; }

    void read(const fs::path& file, const fs::path& root) {
        if (!is_file(file) || std::any_of(configs_.begin(), configs_.end(), [&](const Config& c) { return c.file == file.string(); })) return;
        configs_.push_back({parse_toml(text_of_file(file.string())), file.string(), root});
    }

    // A folder of scripts, or a file with [name] tables
    void included(const fs::path& at, const fs::path& root) {
        if (at.extension() == ".toml") {
            const Json all = parse_toml(text_of_file(at.string()));
            for (const auto& [name, task] : all.inside) all_[name] = {task, at.string(), root, "", ""};
            return;
        }
        std::error_code ec;
        size_t looked = 0;
        for (fs::recursive_directory_iterator it(at, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end && ++looked < 2000; it.increment(ec)) {
            if (!is_file(it->path()) || it->path().filename().string()[0] == '.' || (fs::status(it->path(), ec).permissions() & fs::perms::owner_exec) == fs::perms::none) continue;
            std::string name = it->path().lexically_relative(at).string();
            std::replace(name.begin(), name.end(), '/', ':');
            if (const size_t dot = name.rfind('.'); dot != std::string::npos && dot > 0) name.erase(dot);
            if (name.size() > 9 && name.compare(name.size() - 9, 9, ":_default") == 0) name.erase(name.size() - 9);
            const Json task = parse_toml(header(text_of_file(it->path().string())));
            all_[name] = {task, it->path().string(), root, "", it->path().string()};
        }
    }
    // #MISE dir="a" and #USAGE arg "<b>" at the top of a script
    static std::string header(const std::string& text) {
        std::string toml, usage;
        for (size_t at = 0; at < text.size() && at < 20000;) {
            const size_t end = std::min(text.find('\n', at), text.size());
            const std::string line = trimmed(text.substr(at, end - at));
            at = end + 1;
            const size_t sign = line.find_first_not_of("#/- ");
            if (sign == 0 || sign == std::string::npos) continue;
            for (const std::string word : {"MISE ", "[MISE] ", "USAGE ", "[USAGE] "})
                if (line.compare(sign, word.size(), word) == 0) (word.find('U') == std::string::npos ? toml : usage) += line.substr(sign + word.size()) + "\n";
        }
        return toml + (usage.empty() ? "" : "\nusage='''\n" + usage + "'''\n");
    }

    std::vector<std::string> matching(const std::string& name) const {
        Words out;
        if (all_.count(name)) return {name};
        for (const auto& [n, one] : all_) {
            const Words aliases = joined(texts(one.task["alias"]), texts(one.task["aliases"]));
            if (std::find(aliases.begin(), aliases.end(), name) != aliases.end() || (name.find('*') != std::string::npos && fits(n, name))) out.push_back(n);
        }
        return out;
    }
    // "*" stands for one part of a name and "**" for any number
    static bool fits(const std::string& name, const std::string& pattern) {
        const size_t star = pattern.find('*');
        if (star == std::string::npos) return name == pattern;
        if (name.compare(0, star, pattern, 0, star) != 0 || name.size() < star) return false;
        const bool all = pattern.compare(star, 2, "**") == 0;
        const std::string rest = pattern.substr(star + (all ? 2 : 1));
        for (size_t end = star; end <= name.size(); ++end) {
            if (fits(name.substr(end), rest)) return true;
            if (!all && end < name.size() && name[end] == ':') return false;
        }
        return false;
    }

    // ---- variables

    void load(const fs::path& file, Around& around) const {
        if (file.extension() == ".json" || file.extension() == ".toml" || file.extension() == ".yaml" || file.extension() == ".yml") {
            const std::string text = text_of_file(file.string()), end = file.extension().string();
            const Json all = end == ".json" ? parse_json(text) : end == ".toml" ? parse_toml(text) : parse_yaml(text);
            for (const auto& [name, value] : all.inside)
                if (value.inside.empty()) around.set(name, value.text, file.string());
            return;
        }
        for (const auto& [name, value] : env_file(file.string(), around.over(outside_))) around.set(name, value, file.string());
    }

    // [env], in its order. _.file and _.source name files.
    void environment_of(const Json& env, Around& around, Words& scripts, const fs::path& root, const std::string& file) {
        if (is_list(env)) {
            for (const auto& [none, one] : env.inside) environment_of(one, around, scripts, root, file);
            return;
        }
        for (const auto& [name, value] : env.inside) {
            if (name == "_" || name == "mise") {
                for (const auto& [kind, what] : value.inside) {
                    Words files;
                    for (const auto& [none, one] : what.inside)
                        if (!one["path"].text.empty()) files.push_back(one["path"].text);
                    if (!what["path"].text.empty()) files.push_back(what["path"].text);
                    else if (files.empty()) files = texts(what);
                    for (const auto& one : files) {
                        const std::string path = (root / filled(rendered(one, around, root, {}), around.over(outside_), true)).lexically_normal().string();
                        if (kind == "file") load(path, around);
                        if (kind == "source") scripts.push_back(path);
                    }
                }
                continue;
            }
            if (value.text == "false" && value.inside.empty()) {
                around.is.erase(name), around.without.insert(name), around.from[name] = file;
                continue;
            }
            const Json& usual = value["default"];
            if (!usual.null && around.over(outside_)(name)) continue;
            const std::string text = !usual.null ? usual.text : value["value"].null ? value.text : value["value"].text;
            if (value.inside.empty() || !text.empty()) around.set(name, rendered(text, around, root, {}), file);
        }
    }

    using Functions = std::function<std::optional<Json>(const std::string&, const Arguments&)>;
    std::string rendered(const std::string& text, const Around& around, const fs::path& root, const std::map<std::string, std::string>& usage, const Functions& own = {}) const {
        TemplateNames names;
        names.variable = [&](const std::string& name) -> std::optional<Json> {
            if (name.rfind("env.", 0) == 0) {
                const auto is = around.over(outside_)(name.substr(4));
                return is ? json_text(*is) : Json();
            }
            if (name.rfind("vars.", 0) == 0) {
                const auto is = vars_.find(name.substr(5));
                return is == vars_.end() ? Json() : json_text(is->second);
            }
            if (name.rfind("usage.", 0) == 0) {
                const auto is = usage.find(name.substr(6));
                return is == usage.end() ? Json() : json_text(is->second);
            }
            if (name == "config_root") return json_text(root.string());
            if (name == "cwd") return json_text(here_.string());
            if (name == "mise_bin") return json_text("mise");
            return std::nullopt;
        };
        names.function = [&](const std::string& name, const Arguments& a) -> std::optional<Json> {
            auto given = [&](const char* named, size_t n) {
                for (const auto& [k, v] : a)
                    if (k == named) return v;
                return n < a.size() && a[n].first.empty() ? a[n].second : Json();
            };
            if (own)
                if (const auto is = own(name, a)) return is;
            if (name == "get_env") {
                const auto is = around.over(outside_)(given("name", 0).text);
                return is ? json_text(*is) : given("default", 1);
            }
            if (name == "exec") return json_text(trimmed(outside_.output(given("command", 0).text, root.string())));
#ifdef __APPLE__
            if (name == "os") return json_text("macos");
#else
            if (name == "os") return json_text("linux");
#endif
            if (name == "os_family") return json_text("unix");
            return std::nullopt;
        };
        names.pick = [&](const std::string& id) { return ways_.pick(id); };
        return jinja(text, names);
    }

    // ---- arguments

    static std::string snake(std::string name) {
        for (char& c : name) c = std::isalnum(static_cast<unsigned char>(c)) ? static_cast<char>(std::tolower(static_cast<unsigned char>(c))) : '_';
        return name;
    }

    struct Flag {
        Words options;
        std::string name, usual;
        bool value = false;
    };
    // usage = 'arg "<file>" default="a"' and 'flag "-d --dir <dir>"'
    static Given by_usage(const std::string& usage, const Words& words) {
        std::vector<Flag> flags;
        std::vector<Flag> places;
        for (size_t at = 0; at < usage.size();) {
            const size_t end = std::min(usage.find('\n', at), usage.size());
            const Words line = split_words(usage.substr(at, end - at));
            at = end + 1;
            if (line.size() < 2 || (line[0] != "arg" && line[0] != "flag")) continue;
            Flag one;
            for (size_t i = 2; i < line.size(); ++i)
                if (line[i].rfind("default=", 0) == 0) one.usual = line[i].substr(8);
            if (line[0] == "arg") {
                one.name = snake(trimmed(line[1].substr(0, line[1].find_first_of(">]") == std::string::npos ? line[1].size() : line[1].find_first_of(">]"))).substr(line[1].find_first_not_of("<[ ") == std::string::npos ? 0 : line[1].find_first_not_of("<[ ")));
                one.value = line[1].find("...") != std::string::npos || line[1].find("…") != std::string::npos;
                places.push_back(one);
                continue;
            }
            for (const auto& part : split_words(line[1])) {
                if (part[0] == '-') one.options.push_back(part);
                else one.value = true;
            }
            for (const auto& o : one.options)
                if (one.name.empty() || o.size() > 2) one.name = snake(o.substr(std::min(o.find_first_not_of('-'), o.size())));
            flags.push_back(one);
        }
        Given out;
        for (const auto* all : {&flags, &places})
            for (const auto& f : *all)
                if (!f.usual.empty()) out.values[f.name] = f.usual;
        size_t place = 0;
        bool more = true;
        for (size_t i = 0; i < words.size(); ++i) {
            if (words[i] == "--" && more) {
                more = false;
                continue;
            }
            const std::string option = words[i].substr(0, words[i].find('='));
            const auto flag = std::find_if(flags.begin(), flags.end(), [&](const Flag& f) { return more && std::find(f.options.begin(), f.options.end(), option) != f.options.end(); });
            if (flag != flags.end()) out.values[flag->name] = !flag->value ? "true" : option != words[i] ? words[i].substr(option.size() + 1) : i + 1 < words.size() ? words[++i] : "";
            else if (place < places.size()) {
                std::string& is = out.values[places[place].name];
                is = places[place].value && std::find(out.free.begin(), out.free.end(), places[place].name) != out.free.end() ? is + " " + words[i] : words[i];
                if (places[place].value) out.free.push_back(places[place].name);
                else ++place;
            }
        }
        return out;
    }

    // ---- running

    void needs(const Json& list, const Around& around, const fs::path& root, const std::map<std::string, std::string>& usage, int depth) {
        auto one = [&](const Json& is) {
            const std::string text = rendered(is.text.empty() ? is["task"].text : is.text, around, root, usage);
            Words words = split_words(text);
            if (words.empty()) return;
            for (const auto& a : texts(is["args"])) words.push_back(rendered(a, around, root, usage));
            Variables env;
            for (const auto& [name, value] : is["env"].inside) env[name] = rendered(value.text, around, root, usage);
            for (const auto& name : matching(words[0])) run(name, from(words, 1), env, depth + 1);
        };
        if (is_list(list)) for (const auto& [none, is] : list.inside) one(is);
        else if (!list.null) one(list);
    }

    void run(const std::string& name, const Words& all_words, const Variables& env, int depth) {
        if (depth > 20 || tasks.size() > kMostTasks || ++runs_ > 5000) return;
        const One& one = all_.at(name);
        const Json& task = one.task;
        Words words = all_words;
        if (!words.empty() && words[0] == "--") words.erase(words.begin());
        Around around = around_;
        Words scripts = scripts_;
        environment_of(task["env"], around, scripts, one.root, one.file);
        for (const auto& [n, value] : env) around.set(n, value, one.file);
        around.set("MISE_TASK_NAME", name, one.file), around.set("MISE_CONFIG_ROOT", one.root.string(), one.file);
        const auto before = vars_;
        for (const auto& [n, value] : task["vars"].inside) vars_[n] = rendered(value.text, around, one.root, {});

        Given given;
        bool takes = !task["usage"].text.empty();
        if (takes) given = by_usage(task["usage"].text, words);
        for (const auto& [n, value] : given.values) around.set("usage_" + n, value, one.file);

        // {{arg(name="a")}}, {{option(name="b")}} and {{flag(name="c")}}. The options have to be known before the arguments.
        std::vector<Flag> flags;
        size_t place = 0;
        std::map<std::string, size_t> places;
        bool looking = true;
        const Functions own = [&](const std::string& function, const Arguments& a) -> std::optional<Json> {
            if (function != "arg" && function != "option" && function != "flag") return std::nullopt;
            auto of = [&](const char* named) -> Json {
                for (const auto& [k, v] : a)
                    if (k == named) return v;
                return Json();
            };
            takes = true;
            const std::string n = of("name").text.empty() && !a.empty() && a[0].first.empty() ? a[0].second.text : of("name").text;
            if (function == "arg") {
                size_t at = 0;
                if (const Json i = of("i"); !i.text.empty()) at = static_cast<size_t>(std::strtoul(i.text.c_str(), nullptr, 10));
                else at = places.try_emplace(n, place).first->second, place = std::max(place, at + 1);
                if (looking) return json_text("");
                size_t free = 0;
                for (size_t w = 0; w < words.size(); ++w) {
                    const auto flag = std::find_if(flags.begin(), flags.end(), [&](const Flag& f) { return std::find(f.options.begin(), f.options.end(), words[w].substr(0, words[w].find('='))) != f.options.end(); });
                    if (flag != flags.end()) w += flag->value && words[w].find('=') == std::string::npos;
                    else if (free++ == at) return json_text(words[w]);
                }
                return of("default");
            }
            Flag f{{"--" + n}, n, "", function == "option"};
            if (const std::string s = of("short").text; !s.empty()) f.options.push_back("-" + s);
            if (const std::string l = of("long").text; !l.empty()) f.options.push_back("--" + l);
            if (looking) return flags.push_back(f), json_text("");
            for (size_t w = 0; w < words.size(); ++w)
                for (const auto& o : f.options) {
                    if (words[w] == o) return f.value ? json_text(w + 1 < words.size() ? words[w + 1] : "") : json_text("true");
                    if (f.value && words[w].rfind(o + "=", 0) == 0) return json_text(words[w].substr(o.size() + 1));
                }
            return f.value ? of("default") : Json();
        };
        auto text_of = [&](const std::string& text) {
            looking = true;
            rendered(text, around, one.root, given.values, own);
            looking = false;
            return rendered(text, around, one.root, given.values, own);
        };

        if (!skip_needs) needs(task["depends"], around, one.root, given.values, depth);
        std::string dir = task["dir"].text.empty() ? one.dir : task["dir"].text;
        dir = (one.root / rendered(dir, around, one.root, given.values)).lexically_normal().string();
        const Json& runs = !task.text.empty() || is_list(task) ? task : task["run"];
        const std::string by = shell.empty() ? task["shell"].text : shell;
        if (const std::string file = one.script.empty() ? task["file"].text : one.script; !file.empty()) {
            put(in_quotes(joined({(one.root / rendered(file, around, one.root, given.values)).lexically_normal().string()}, words)), dir, around, scripts, one.file);
        } else {
            std::vector<const Json*> steps;
            if (is_list(runs)) for (const auto& [none, is] : runs.inside) steps.push_back(&is);
            else if (!runs.null) steps.push_back(&runs);
            Words filled_in;
            for (const Json* step : steps) filled_in.push_back(step->text.empty() ? "" : text_of(step->text));
            for (size_t s = 0; s < steps.size(); ++s) {
                if (steps[s]->text.empty()) {
                    needs((*steps[s])["tasks"].null ? *steps[s] : (*steps[s])["tasks"], around, one.root, given.values, depth);
                    continue;
                }
                std::string text = filled_in[s];
                const bool script = trimmed(text).rfind("#!", 0) == 0;
                // What stands behind the task goes to its last command.
                if (!takes && !script && s + 1 == steps.size() && !words.empty()) text = text.substr(0, text.find_last_not_of("\r\n") + 1) + " " + in_quotes(words);
                if (!script && text.rfind("export ", 0) == 0 && text.find_first_of(";&\n") == std::string::npos) continue;  // each has a shell of its own
                const Words program = split_words(by);
                if (!script && !program.empty() && !one_of(fs::path(program[0]).filename().string(), {"sh", "bash", "zsh", "dash", "ksh"})) text = in_quotes(joined(program, {text}));
                put(text, dir, around, scripts, one.file, script ? words : Words());
            }
        }
        if (!skip_needs) needs(task["depends_post"], around, one.root, given.values, depth);
        vars_ = before;
    }

    void put(const std::string& text, const std::string& folder, const Around& around, const Words& scripts, const std::string& file, const Words& words = {}) {
        Task one;
        for (const auto& script : scripts) one.text += ". " + in_quotes({script}) + "\n";
        one.text += text;
        one.folder = folder, one.file = file.empty() && !configs_.empty() ? configs_.back().file : file;
        one.arguments = words;
        around.put_into(one);
        tasks.push_back(one);
    }

    fs::path here_;
    const Outside& outside_;
    Ways& ways_;
    std::vector<Config> configs_;
    std::map<std::string, One> all_;
    Around around_;
    Words scripts_;  // of _.source
    Variables vars_;
    size_t runs_ = 0;
};

}  // namespace

Tasks mise_tasks(const Words& words, const std::string& folder, const Outside& outside) {
    static const std::set<std::string> own = {"activate", "alias", "backends", "bin-paths", "bootstrap", "cache", "completion", "config", "cfg", "c", "deactivate", "doctor", "dr", "edit", "en", "env", "e", "fmt", "generate", "gen", "g", "help", "implode", "install", "i", "install-into", "latest", "link", "ln", "lock", "ls", "list", "ls-remote", "lsp", "mcp", "oci", "outdated", "plugins", "p", "prepare", "prune", "registry", "reshim", "search", "self-update", "set", "settings", "shell", "sh", "shell-alias", "sync", "test-tool", "token", "tool", "tool-stub", "trust", "uninstall", "unset", "untrust", "unuse", "upgrade", "up", "use", "u", "version", "v", "watch", "w", "where", "which"};
    fs::path here = folder;
    std::string value, environment = outside.variable("MISE_ENV").value_or(""), shell, command;
    size_t i = 0;
    auto global = [&] {  // also behind "run"
        if (option(words, i, {"--cd", "-C"}, value)) return here = (here / value).lexically_normal(), true;
        return option(words, i, {"--env", "-E", "--profile", "-P"}, environment) || option(words, i, {"--jobs", "-j", "--output", "--log-level"}, value);
    };
    for (; i < words.size() && words[i][0] == '-'; ++i) global();
    if (i >= words.size()) return std::nullopt;
    std::string what = words[i++];
    if ((what == "tasks" || what == "t" || what == "task") && i < words.size() && (words[i] == "run" || words[i] == "r")) what = "run", ++i;
    else if (what == "tasks" || what == "t" || what == "task" || own.count(what)) return std::nullopt;
    const bool plain = what == "exec" || what == "x", run = what == "run" || what == "r";
    bool skip = false;
    if (plain) {
        // mise exec node@22 -- npm test
        for (; i < words.size() && words[i] != "--"; ++i) {
            if (option(words, i, {"--command", "-c"}, command)) {
                for (++i; i < words.size() && words[i] != "--"; ++i) command += " " + words[i];  // its quotes are gone
                break;
            }
            if (words[i][0] == '-') global();
        }
        if (command.empty()) command = in_quotes(from(words, i + 1));
        if (command.rfind("cd ", 0) == 0) return std::nullopt;  // the shell has to see that
    } else if (run)
        for (; i < words.size() && words[i][0] == '-' && words[i] != "--"; ++i) {
            if (one_of(words[i], {"-n", "--dry-run", "-h", "--help", "--affected-json", "--matrix-json"})) return std::vector<Task>();
            if (words[i] == "--skip-deps") skip = true;
            else if (!option(words, i, {"--shell", "-s"}, shell) && !global()) option(words, i, {"-t", "--tool", "--output", "-o", "--report-file", "--secrets", "--timeout", "--at", "--on", "--matrix", "--allow-env", "--allow-net", "--allow-read", "--allow-write"}, value);
        }

    std::vector<Task> out;
    std::set<std::string> seen;
    Ways ways;
    do {
        Mise mise(here, environment, outside, ways);
        mise.skip_needs = skip, mise.shell = shell;
        if (plain) mise.plain(command);
        else {
            // mise run a 1 ::: b 2
            Words all = run ? from(words, i) : from(words, i - 1);
            if (all.empty()) all = {"default"};
            if (!run && !mise.has(all[0])) return std::nullopt;
            for (size_t at = 0; at < all.size();) {
                const size_t end = static_cast<size_t>(std::find(all.begin() + static_cast<long>(at), all.end(), ":::") - all.begin());
                if (end > at) mise.start(all[at], Words(all.begin() + static_cast<long>(at) + 1, all.begin() + static_cast<long>(end)));
                at = end + 1;
            }
        }
        add_new(out, seen, mise.tasks);
    } while (ways.next());
    return out;
}

}  // namespace rse
