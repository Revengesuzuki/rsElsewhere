// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "tasks.hpp"

#include <algorithm>
#include <cctype>
#include <regex>
#include <sstream>

#include "json.hpp"
#include "paths.hpp"
#include "task_tools.hpp"
#include "templates.hpp"

namespace rse {
namespace {


// ---- pdm

class Pdm {
public:
    Pdm(fs::path root, fs::path folder, const Outside& outside) : root_(std::move(root)), here_(std::move(folder)), outside_(outside), file_((root_ / "pyproject.toml").string()) {
        scripts_ = parse_toml(text_of_file(file_))["tool"]["pdm"]["scripts"];
    }

    struct Options {
        std::vector<std::pair<std::string, std::string>> variables;
        std::string env_file, folder;
        bool over = false;
    };
    Options command;  // --env, --env-file and --working-dir
    std::set<std::string> skipped;
    std::vector<Task> tasks;

    void start(const std::string& name, const Words& words) {
        hook("pre_run");
        run(name, words, {}, false, 0);
        hook("post_run");
    }

private:
    bool skips(const std::string& name) const {
        return skipped.count(name) || skipped.count(":all") || (skipped.count(":pre") && name.rfind("pre_", 0) == 0) || (skipped.count(":post") && name.rfind("post_", 0) == 0);
    }
    void hook(const std::string& name) {
        if (!scripts_[name].null && !skips(name)) task(name, {}, {}, 0);
    }
    static Options merged(Options a, const Options& b) {
        a.variables.insert(a.variables.end(), b.variables.begin(), b.variables.end());
        if (!b.env_file.empty()) a.env_file = b.env_file, a.over = b.over;
        if (!b.folder.empty()) a.folder = b.folder;
        return a;
    }
    static Options options(const Json& script) {
        Options out;
        for (const auto& [name, value] : script["env"].inside) out.variables.emplace_back(name, value.text);
        out.env_file = script["env_file"].text;
        if (out.env_file.empty()) out.env_file = script["env_file"]["override"].text, out.over = true;
        out.folder = script["working_dir"].text;
        return out;
    }

    void run(const std::string& name, const Words& words, const Options& above, bool in_root, int depth) {
        if (depth > 20 || skips(name)) return;
        const Options with = merged(above, command);
        if (scripts_[name].null || name == "_") return process(in_quotes(joined({name}, words)), {name}, in_root, merged(options(scripts_["_"]), with));
        if (!scripts_["pre_" + name].null && !skips("pre_" + name)) task("pre_" + name, {}, with, depth);
        task(name, words, with, depth);
        if (!scripts_["post_" + name].null && !skips("post_" + name)) task("post_" + name, {}, with, depth);
    }

    // Puts in {args}, {args:default}, {pdm} and {run_cwd}.
    std::string filled_in(const std::string& text, const Words& words, bool& used) const {
        std::string out;
        size_t at = 0;
        for (size_t open; (open = text.find('{', at)) != std::string::npos;) {
            const size_t end = text.find('}', open);
            if (end == std::string::npos) break;
            const std::string inside = text.substr(open + 1, end - open - 1), name = inside.substr(0, inside.find(':'));
            out += text.substr(at, open - at);
            at = end + 1;
            if (name == "args") used = true, out += words.empty() ? inside.substr(std::min(name.size() + 1, inside.size())) : in_quotes(words);
            else if (name == "pdm") out += "pdm";
            else if (name == "run_cwd") out += in_quotes({here_.string()});
            else out += '{', at = open + 1;
        }
        return out + text.substr(at);
    }

    void task(const std::string& name, const Words& words, const Options& above, int depth) {
        const Json& script = scripts_[name];
        const Options own = merged(options(script), above), all = merged(options(scripts_["_"]), own);
        bool used = false;
        if (const Json& list = script["composite"]; !list.null) {
            Words filled;
            for (const auto& one : texts(list)) filled.push_back(filled_in(one, words, used));
            for (const auto& one : filled) {
                const Words parts = split_words(one);
                if (!parts.empty()) run(parts[0], used ? from(parts, 1) : joined(from(parts, 1), words), own, true, depth + 1);
            }
            return;
        }
        if (const std::string text = script["shell"].text; !text.empty()) {
            std::string whole = filled_in(text, words, used);
            if (!used && !words.empty()) whole += " " + in_quotes(words);
            return process(whole, {}, true, all);
        }
        if (const std::string call = script["call"].text; !call.empty()) {
            process("", {}, true, all);
            if (!tasks.empty()) put_call(tasks.back(), call, root_), tasks.back().arguments = words;
            return;
        }
        const Json& cmd = script["cmd"].null ? script : script["cmd"];
        Words parts;
        if (!cmd.text.empty()) parts = split_words(filled_in(cmd.text, words, used));
        else
            for (const auto& one : texts(cmd)) {
                const std::string now = filled_in(one, words, used);
                if (now == one) parts.push_back(one);
                else parts = joined(parts, split_words(now));
            }
        process("", used ? parts : joined(parts, words), true, all);
    }

    // `words` are those of a command that no shell reads. pdm knows only ${NAME} in them.
    void process(const std::string& text, Words words, bool in_root, const Options& options) {
        if (tasks.size() > kMostTasks) return;
        Around around;
        const Variable variable = around.over(outside_);
        if (!options.env_file.empty())
            for (const auto& [name, value] : env_file((root_ / options.env_file).string(), variable))
                if (options.over || !variable(name)) around.set(name, value, (root_ / options.env_file).string());
        for (const auto& [name, value] : options.variables) around.set(name, filled(value, variable, false), file_);
        around.set("PDM_RUN_CWD", here_.string(), file_);
        Task one;
        one.text = text;
        if (text.empty()) {
            for (auto& w : words)
                for (size_t open = 0, end; (open = w.find("${", open)) != std::string::npos && (end = w.find('}', open)) != std::string::npos;) {
                    const std::string is = variable(w.substr(open + 2, end - open - 2)).value_or("");
                    w.replace(open, end + 1 - open, is);
                    open += is.size();
                }
            one.text = in_quotes(words);
        }
        one.folder = (!options.folder.empty() ? root_ / options.folder : in_root ? root_ : here_).lexically_normal().string();
        one.file = file_;
        around.put_into(one);
        tasks.push_back(one);
    }

    fs::path root_, here_;
    const Outside& outside_;
    std::string file_;
    Json scripts_;
};

// ---- poe

class Poe {
public:
    struct Part {
        Json all;
        std::string file;
        fs::path folder, start;  // that of the file, and where its tasks start
    };

    Poe(const fs::path& folder, const Outside& outside) : here_(folder), outside_(outside) {
        for (root_ = folder.lexically_normal();; root_ = folder_of(root_)) {
            for (const char* name : {"pyproject.toml", "poe_tasks.toml", "poe_tasks.yaml", "poe_tasks.yml", "poe_tasks.json"})
                if (Json all = read(root_ / name); !all.null) {
                    parts_.push_back({std::move(all), (root_ / name).string(), root_, root_});
                    break;
                }
            if (!parts_.empty() || root_ == folder_of(root_)) break;
        }
        if (parts_.empty()) return;
        parts_.reserve(64);
        for (size_t p = 0; p < parts_.size() && parts_.size() < 60; ++p) include(p);
        around_.set("POE_ROOT", root_.string(), parts_[0].file);
        if (!outside_.variable("POE_PWD")) around_.set("POE_PWD", here_.string(), parts_[0].file), around_.set("POE_CWD", here_.string(), parts_[0].file);
        for (size_t p = parts_.size(); p-- > 0;) add(around_, parts_[p].all, parts_[p]);
    }

    std::vector<Task> tasks;

    bool found() const { return !parts_.empty(); }
    const Json& settings() const { return parts_[0].all; }
    bool has(const std::string& name) const { return find(name).first != nullptr; }
    void start(const Words& words) {
        const auto [task, part] = find(words[0]);
        if (task) needs(*task, *part, words, around_, 0), run(*task, *part, words, around_, part->start.string(), "", 0);
    }

private:
    static Json read(const fs::path& file) {
        if (!is_file(file)) return {};
        const std::string text = text_of_file(file.string()), end = file.extension().string();
        const Json all = end == ".json" ? parse_json(text) : end == ".toml" ? parse_toml(text) : parse_yaml(text);
        if (const Json& own = all["tool"]["poe"]; !own.null) return own;
        return file.filename() == "pyproject.toml" ? Json() : all;
    }

    void include(size_t p) {
        const Json& list = parts_[p].all["include"];
        std::vector<std::pair<std::string, std::string>> files;
        auto one = [&](const Json& is) { files.emplace_back(is.text.empty() ? is["path"].text : is.text, is["cwd"].text); };
        if (is_list(list)) for (const auto& [name, is] : list.inside) one(is);
        else if (!list.null) one(list);
        const fs::path folder = parts_[p].folder;
        const Variable variable = around_.over(outside_);
        for (const auto& [name, start] : files) {
            const fs::path file = (folder / filled(name, [&](const std::string& n) { return n == "POE_ROOT" ? std::optional(root_.string()) : variable(n); }, false)).lexically_normal();
            if (std::any_of(parts_.begin(), parts_.end(), [&](const Part& is) { return is.file == file.string(); }) || parts_.size() > 60) continue;
            if (Json all = read(file); !all.null) parts_.push_back({std::move(all), file.string(), folder_of(file), start.empty() ? parts_[p].start : (folder / start).lexically_normal()});
        }
    }

    std::pair<const Json*, const Part*> find(const std::string& name) const {
        for (const auto& part : parts_) {
            if (const Json& is = part.all["tasks"][name]; !is.null) return {&is, &part};
            for (const auto& [group, all] : part.all["groups"].inside)
                if (const Json& is = all["tasks"][name]; !is.null) return {&is, &part};
        }
        return {nullptr, nullptr};
    }

    // envfile and env
    void add(Around& around, const Json& from, const Part& part) const {
        const Variable variable = around.over(outside_);
        around.set("POE_CONF_DIR", part.folder.string(), part.file);
        const Json& files = from["envfile"];
        for (const Json* list : {&files, &files["expected"], &files["optional"]})
            if (list->text.size() || is_list(*list))
                for (const auto& name : texts(*list)) {
                    const std::string file = (part.start / filled(name, variable, false)).lexically_normal().string();
                    for (const auto& [n, value] : env_file(file, variable)) around.set(n, value, file);
                }
        for (const auto& [name, value] : from["env"].inside) {
            const Json& usual = value["default"];
            if (usual.null || !variable(name)) around.set(name, filled(usual.null ? value.text : usual.text, variable, false), part.file);
        }
    }

    static std::string snake(std::string name) {
        std::replace(name.begin(), name.end(), '-', '_');
        return name;
    }

    // Gives the variables of the `args` their values. What is left goes behind the command.
    Words arguments(const Json& task, const Words& words, Around& around, const Part& part) const {
        const Json& args = task["args"];
        Words more = from(words, 1);
        if (args.inside.empty()) {
            if (!more.empty()) around.set("POE_EXTRA_ARGS", in_quotes(more), part.file);
            return more;
        }
        struct Arg {
            std::string name;
            const Json* is;
            Words options;
            bool given = false;
            std::string value;
        };
        std::vector<Arg> all;
        for (const auto& [name, is] : args.inside) {
            Arg one{!name.empty() ? name : is.text.empty() ? is["name"].text : is.text, &is, texts(is["options"]), false, ""};
            if (one.options.empty()) one.options = {(one.name.size() == 1 ? "-" : "--") + one.name, "--" + one.name};
            all.push_back(one);
        }
        const auto sign = std::find(more.begin(), more.end(), "--");
        const Words given(more.begin(), sign);
        more.erase(more.begin(), sign == more.end() ? sign : sign + 1);
        const auto positional = [](const Arg& a) { return !(*a.is)["positional"].null && (*a.is)["positional"].text != "false"; };
        const auto several = [](const Arg& a) { return !(*a.is)["multiple"].null && (*a.is)["multiple"].text != "false"; };
        for (size_t i = 0; i < given.size(); ++i) {
            const size_t equals = given[i][0] == '-' ? given[i].find('=') : std::string::npos;
            const std::string option = given[i].substr(0, equals);
            const auto named = std::find_if(all.begin(), all.end(), [&](const Arg& a) { return !positional(a) && std::find(a.options.begin(), a.options.end(), option) != a.options.end(); });
            if (given[i][0] == '-' && named != all.end()) {
                named->given = true;
                if ((*named->is)["type"].text == "boolean") {
                    named->value = (*named->is)["default"].text == "true" ? "" : "True";
                    continue;
                }
                std::string value = equals != std::string::npos ? given[i].substr(equals + 1) : i + 1 < given.size() ? given[++i] : "";
                if (several(*named))
                    while (i + 1 < given.size() && given[i + 1][0] != '-') value += " " + given[++i];
                named->value += (named->value.empty() ? "" : " ") + value;
                continue;
            }
            const auto free = std::find_if(all.begin(), all.end(), [&](const Arg& a) { return positional(a) && (!a.given || several(a)); });
            if (free != all.end()) free->value += (free->given ? " " : "") + given[i], free->given = true;
        }
        const Variable variable = around.over(outside_);
        std::vector<std::pair<std::string, std::optional<std::string>>> now;
        for (auto& a : all) {
            const Json& usual = (*a.is)["default"];
            std::optional<std::string> value;
            if (a.given) value = a.value;
            else if (is_list(usual)) {
                std::string list;
                for (const auto& one : texts(usual)) list += (list.empty() ? "" : " ") + one;
                value = list;
            } else if (!usual.null) value = filled(usual.text, variable, true);
            if ((*a.is)["type"].text == "boolean" && value) {
                const bool on = one_of(*value, {"True", "true", "1", "yes", "on"});
                const Json& word = (*a.is)[on ? "true_string" : "false_string"];
                value = word.null ? (on ? std::optional<std::string>("True") : std::nullopt) : std::optional(word.text);
            }
            now.emplace_back(snake(a.name), value);
        }
        for (const auto& [name, value] : now) {
            if (value) around.set(name, *value, part.file);
            else around.is.erase(name), around.from.erase(name), around.without.insert(name);
        }
        if (!more.empty()) around.set("POE_EXTRA_ARGS", in_quotes(more), part.file);
        return more;
    }

    // The tasks in `deps` and `uses`. They do not see the variables of this one.
    void needs(const Json& task, const Part& part, const Words& words, const Around& above, int depth) {
        if (task["deps"].null && task["uses"].null && task["uses_env"].null) return;
        Around own = above;
        add(own, task, part);
        arguments(task, words, own, part);
        const Variable variable = own.over(outside_);
        auto go = [&](const std::string& text) { named(split_words(filled(text, variable, true)), around_, "", depth + 1); };
        for (const auto& one : texts(task["deps"])) go(one);
        for (const auto& [name, one] : task["uses"].inside) go(one.text);
        for (const auto& one : texts(task["uses_env"])) go(one);
    }

    void named(const Words& words, const Around& above, const std::string& folder, int depth) {
        if (words.empty() || depth > 20) return;
        const auto [task, part] = find(words[0]);
        if (!task || tasks.size() > kMostTasks) return;
        needs(*task, *part, words, above, depth);
        run(*task, *part, words, above, folder.empty() ? part->start.string() : folder, "", depth + 1);
    }

    // What a task prints that sets a variable or chooses in a switch
    std::string printed(const Json& task, const Part& part, const Around& above, const std::string& folder, int depth) {
        if (const Json& expr = task["expr"]; !expr.null) {
            const std::string text = trimmed(filled(expr.text, above.over(outside_), true));
            if (text.size() > 2000) return kUnknown;
            static const std::regex plain(R"re(^(?:(-?[\w.]+)|"([^"\\]*)"|'([^'\\]*)')$)re");
            std::smatch m;
            // A bare word is a variable of poe, or of Python.
            if (expr.text.find("${") != std::string::npos && std::regex_match(text, m, plain)) return m[1].str() + m[2].str() + m[3].str();
            if (std::regex_match(text, m, plain) && (!m[1].matched || std::isdigit(static_cast<unsigned char>(text[0])))) return m[1].str() + m[2].str() + m[3].str();
            const auto is = above.over(outside_)(text);
            return is ? *is : kUnknown;
        }
        const size_t before = tasks.size();
        run(task, part, {""}, above, folder, "", depth + 1);
        if (tasks.size() != before + 1 || !tasks.back().python.empty()) return kUnknown;
        const std::string is = trimmed(outside_.output(tasks.back().text, tasks.back().folder));
        return is;
    }

    void run(const Json& task, const Part& part, const Words& words, const Around& above, std::string folder, const std::string& usual, int depth) {
        if (depth > 20 || tasks.size() > kMostTasks) return;
        const auto setting = [&](const char* name, const char* or_this) { return parts_[0].all[name].text.empty() ? std::string(or_this) : parts_[0].all[name].text; };
        // A plain text or list has the kind that the settings say.
        if (!task.text.empty() || is_list(task)) {
            Json whole;
            whole.null = false;
            const std::string kind = is_list(task) ? setting("default_array_task_type", "sequence") : usual.empty() ? setting("default_task_type", "cmd") : usual;
            whole.inside.push_back({kind, task});
            return run(whole, part, words, above, folder, "", depth + 1);
        }
        Around around = above;
        auto result = [&](const std::string& text) {
            const Words by = split_words(filled(text, around.over(outside_), true));
            const auto [other, of] = by.empty() ? std::pair<const Json*, const Part*>() : find(by[0]);
            if (!other) return kUnknown;
            const size_t before = tasks.size();
            const std::string is = printed(*other, *of, around_, of->start.string(), depth + 1);
            tasks.resize(std::min(before, tasks.size()));
            return is;
        };
        for (const auto& [name, one] : task["uses"].inside) around.set(name, result(one.text), part.file);
        for (const auto& one : texts(task["uses_env"])) {  // it prints NAME=value
            std::istringstream lines(result(one));
            for (std::string line; std::getline(lines, line);)
                for (const auto& w : split_words(line))
                    if (const size_t equals = w.find('='); equals != std::string::npos) around.set(w.substr(0, equals), w.substr(equals + 1), part.file);
        }
        add(around, task, part);
        Words more = arguments(task, words, around, part);
        const Variable variable = around.over(outside_);
        if (const std::string at = task["cwd"].text; !at.empty()) folder = (root_ / filled(at, variable, true)).lexically_normal().string();

        auto put = [&](const std::string& text) {
            Task one;
            one.text = text, one.folder = folder, one.file = part.file;
            around.put_into(one);
            tasks.push_back(one);
        };
        if (const Json& cmd = task["cmd"]; !cmd.null) {
            Words parts = split_words(cmd.text, variable);
            if (cmd.text.find("POE_EXTRA_ARGS") == std::string::npos) parts = joined(parts, more);
            put(in_quotes(parts));
        } else if (const Json& shell = task["shell"]; !shell.null) {
            Words by = texts(task["interpreter"]);
            if (by.empty()) by = texts(parts_[0].all["shell_interpreter"]);
            if (by.empty() || !one_of(by[0], {"python", "fish", "pwsh", "powershell"})) put(shell.text);
            else if (by[0] == "python") put("#!python\n" + shell.text), tasks.back().arguments = more;
        } else if (const Json& script = task["script"]; !script.null) {
            put("");
            put_call(tasks.back(), script.text, root_);
        } else if (const Json& ref = task["ref"]; !ref.null) {
            Words by = split_words(filled(ref.text, variable, true));
            if (ref.text.find("POE_EXTRA_ARGS") == std::string::npos) by = joined(by, more);
            named(by, around, folder, depth + 1);
        } else if (!task["sequence"].null || !task["parallel"].null) {
            const std::string item = task["default_item_type"].text.empty() ? setting("default_array_item_task_type", "ref") : task["default_item_type"].text;
            for (const char* kind : {"sequence", "parallel"})
                for (const auto& [name, one] : task[kind].inside) inline_task(one, part, around, folder, item, depth);
        } else if (!task["switch"].null) {
            const Json& control = task["control"];
            Json text;
            if (!control.text.empty()) text.null = false, text.inside.push_back({"cmd", control});
            const std::string is = printed(control.text.empty() ? control : text, part, around, folder, depth + 1);
            const bool open = is.empty() || is.find('\1') != std::string::npos;
            const Json* otherwise = nullptr;
            bool any = false;
            for (const auto& [name, one] : task["switch"].inside) {
                if (one["case"].null) {
                    otherwise = &one;
                    continue;
                }
                const Words cases = texts(one["case"]);
                if (!open && std::find(cases.begin(), cases.end(), is) == cases.end()) continue;
                any = true;
                inline_task(one, part, around, folder, item_, depth);
            }
            if (otherwise && (open || !any)) inline_task(*otherwise, part, around, folder, item_, depth);
        }
    }

    void inline_task(const Json& one, const Part& part, const Around& around, const std::string& folder, const std::string& item, int depth) {
        needs(one, part, {""}, around, depth);
        run(one, part, {""}, around, folder, item, depth + 1);
    }

    fs::path here_, root_;
    const Outside& outside_;
    std::vector<Part> parts_;
    Around around_;
    const std::string item_ = "cmd";
};

// ---- pixi

class Pixi {
public:
    Pixi(fs::path file, fs::path folder, const Outside& outside, Ways& ways) : here_(std::move(folder)), file_(file.string()), root_(folder_of(file)), outside_(outside), ways_(ways) {
        all_ = parse_toml(text_of_file(file_));
        if (file.filename() == "pyproject.toml") all_ = Json(all_["tool"]["pixi"]);
    }

    std::vector<Task> tasks;
    bool skip_needs = false, clean = false;

    void start(const Words& words, std::string environment) {
        std::string at;
        if (environment.empty()) environment = outside_.variable("PIXI_ENVIRONMENT_NAME").value_or("");
        const Json* task = find(words[0], environment);
        if (!task && environment.empty())
            for (const auto& [name, one] : all_["environments"].inside)
                if ((task = find(words[0], name))) {
                    at = name;
                    break;
                }
        if (task) return run(*task, from(words, 1), environment.empty() && at.empty() ? (*task)["default-environment"].text : environment + at, 0);
        put(words.size() == 1 ? words[0] : in_quotes(words), here_.string(), activated(environment), clean, environment);
    }

private:
    // The features of an environment. The last one is what stands outside of them all.
    std::vector<const Json*> features(const std::string& environment) const {
        std::vector<const Json*> out;
        const Json& is = all_["environments"][environment.empty() ? "default" : environment];
        for (const auto& name : texts(is_list(is) ? is : is["features"])) out.push_back(&all_["feature"][name]);
        if (is["no-default-feature"].text != "true") out.push_back(&all_);
        return out;
    }
    // What holds on this computer, the closest first
    static const Words& platforms() {
#ifdef __APPLE__
        static const Words all = {"osx-arm64", "osx-64", "osx", "unix", ""};
#else
        static const Words all = {"linux-64", "linux-aarch64", "linux", "unix", ""};
#endif
        return all;
    }
    const Json* find(const std::string& name, const std::string& environment) const {
        for (const Json* feature : features(environment))
            for (const auto& platform : platforms())
                if (const Json& is = (platform.empty() ? *feature : (*feature)["target"][platform])["tasks"][name]; !is.null) return &is;
        return nullptr;
    }

    struct Active {
        Around around;
        Words scripts;
    };
    Active activated(const std::string& environment) const {
        Active out;
        auto all = features(environment);
        for (size_t n = all.size(); n-- > 0;)
            for (size_t p = platforms().size(); p-- > 0;) {
                const Json& is = (platforms()[p].empty() ? *all[n] : (*all[n])["target"][platforms()[p]])["activation"];
                for (const auto& [name, value] : is["env"].inside) out.around.set(name, filled(value.text, out.around.over(outside_), true), file_);
                for (const auto& script : texts(is["scripts"])) out.scripts.push_back((root_ / script).lexically_normal().string());
            }
        return out;
    }

    using Values = std::map<std::string, std::string>;

    std::string rendered(const std::string& text, const Values& values) const {
        TemplateNames names;
        names.variable = [&](const std::string& name) -> std::optional<Json> {
            if (name == "pixi.platform") return json_text(platforms()[0]);
            const auto is = values.find(name);
            return is == values.end() ? std::nullopt : std::optional(json_text(is->second));
        };
        names.function = [](const std::string&, const Arguments&) { return std::nullopt; };
        names.pick = [&](const std::string& id) { return ways_.pick(id); };
        return jinja(text, names);
    }

    void run(const Json& task, const Words& words, const std::string& environment, int depth) {
        if (depth > 20 || tasks.size() > kMostTasks) return;
        const Json& args = task["args"];
        Values values;
        size_t n = 0;
        for (const auto& [none, one] : args.inside) {
            const std::string name = one.text.empty() ? one["arg"].text : one.text;
            std::string is = one["default"].text;
            const auto named = std::find_if(words.begin(), words.end(), [&](const std::string& w) { return w.rfind('\2' + name + "=", 0) == 0; });
            if (named != words.end()) is = named->substr(name.size() + 2);
            else if (n < words.size() && words[n][0] != '\2') is = words[n++];
            values[name] = is;
        }
        const Words more = args.inside.empty() ? words : Words();
        if (!skip_needs) {
            auto need = [&](const Json& list) {
                auto one = [&](const Json& is) {
                    const std::string name = is.text.empty() ? is["task"].text : is.text, at = is["environment"].text.empty() ? environment : is["environment"].text;
                    Words given;
                    for (const auto& [n2, a] : is["args"].inside) {
                        if (!a.text.empty() || a.inside.empty()) given.push_back(rendered(a.text, values));
                        else given.push_back('\2' + a.inside[0].first + "=" + rendered(a.inside[0].second.text, values));
                    }
                    if (const Json* other = find(name, at)) run(*other, given, at, depth + 1);
                };
                if (is_list(list)) for (const auto& [n2, is] : list.inside) one(is);
                else if (!list.null) one(list);
            };
            if (is_list(task)) return need(task);
            need(task["depends-on"]);
            need(task["depends_on"]);
        }
        const Json& cmd = task.text.empty() ? task["cmd"] : task;
        if (cmd.null) return;
        std::string text = is_list(cmd) ? in_quotes(texts(cmd)) : cmd.text;
        if (args.inside.empty() || text.find('{') == std::string::npos) text = trimmed(text);
        else text = rendered(text, values);
        if (!more.empty()) text += " " + in_quotes(more);
        Active active = activated(environment);
        for (const auto& [name, value] : task["env"].inside) active.around.set(name, filled(rendered(value.text, values), active.around.over(outside_), true), file_);
        const std::string at = task["cwd"].text;
        put(text, (at.empty() ? root_ : root_ / at).lexically_normal().string(), active, clean || task["clean-env"].text == "true", environment);
    }

    void put(const std::string& text, const std::string& folder, Active active, bool bare, const std::string& environment) {
        active.around.set("INIT_CWD", here_.string(), file_);
        active.around.set("PIXI_PROJECT_ROOT", root_.string(), file_);
        active.around.set("PIXI_ENVIRONMENT_NAME", environment.empty() ? "default" : environment, file_);
        if (bare && !active.around.is.count("TZ")) active.around.without.insert("TZ");  // it keeps LC_ALL
        Task one;
        for (const auto& script : active.scripts) one.text += ". " + in_quotes({script}) + "\n";
        one.text += text;
        one.folder = folder;
        one.file = file_;
        active.around.put_into(one);
        tasks.push_back(one);
    }

    fs::path here_;
    std::string file_;
    fs::path root_;
    const Outside& outside_;
    Ways& ways_;
    Json all_;
};

}  // namespace

Tasks pdm_tasks(const Words& words, const std::string& folder, const Outside& outside) {
    static const std::set<std::string> own = {"add", "build", "cache", "completion", "config", "export", "fix", "import", "info", "init", "install", "list", "lock", "new", "outdated", "plugin", "publish", "python", "py", "remove", "search", "self", "show", "sync", "uninstall", "update", "use", "venv"};
    size_t i = 0;
    std::string value;
    for (; i < words.size() && words[i][0] == '-'; ++i) option(words, i, {"-c", "--config"}, value);
    if (i >= words.size() || own.count(words[i])) return std::nullopt;
    Pdm::Options options;
    std::string project = outside.variable("PDM_PROJECT").value_or(""), skip = outside.variable("PDM_SKIP_HOOKS").value_or("");
    if (words[i] == "run") {
        for (++i; i < words.size() && words[i][0] == '-'; ++i) {
            if (option(words, i, {"-p", "--project"}, project) || option(words, i, {"--venv"}, value)) continue;
            if (option(words, i, {"-k", "--skip"}, value)) skip += "," + value;
            else if (option(words, i, {"--env-file"}, options.env_file) || option(words, i, {"--working-dir"}, options.folder)) continue;
            else if (option(words, i, {"--env"}, value)) options.variables.emplace_back(value.substr(0, value.find('=')), value.find('=') == std::string::npos ? "" : value.substr(value.find('=') + 1));
            else if (one_of(words[i], {"-l", "--list", "-j", "--json", "-h", "--help"})) return std::vector<Task>();
        }
    }
    if (i >= words.size()) return std::nullopt;
    fs::path root = project.empty() ? folder_with("pyproject.toml", folder) : (fs::path(folder) / project).lexically_normal();
    if (root.empty()) root = folder;
    Pdm pdm(root, folder, outside);
    pdm.command = options;
    for (size_t at = 0; at < skip.size();) {
        const size_t end = std::min(skip.find(',', at), skip.size());
        pdm.skipped.insert(trimmed(skip.substr(at, end - at)));
        at = end + 1;
    }
    Words more = from(words, i + 1);
    if (!more.empty() && more[0] == "--") more.erase(more.begin());
    pdm.start(words[i], more);
    return pdm.tasks;
}

Tasks poe_tasks(const Words& all, const std::string& folder, const Outside& outside) {
    Words words = all;
    fs::path at = folder;
    size_t i = 0;
    std::string value;
    for (; i < words.size() && words[i][0] == '-'; ++i) {
        if (option(words, i, {"-C", "--directory", "--root"}, value)) at = (at / value).lexically_normal();
        else if (one_of(words[i], {"-d", "--dry-run", "-h", "--help", "--version"})) return std::vector<Task>();
        else option(words, i, {"-e", "--executor", "-X", "--executor-opt"}, value);
    }
    Poe poe(at, outside);
    if (!poe.found() || i >= words.size()) return std::vector<Task>();
    if (words[i] == "poe" && !poe.has("poe")) ++i;  // uvx --from poethepoet poe test
    if (i < words.size()) poe.start(from(words, i));
    return poe.tasks;
}

Tasks poetry_tasks(const Words& words, const std::string& folder, const Outside& outside) {
    fs::path here = folder, project = folder;
    size_t i = 0;
    std::string value;
    for (; i < words.size() && words[i][0] == '-'; ++i) {
        if (option(words, i, {"-C", "--directory"}, value)) here = project = (here / value).lexically_normal();
        else if (option(words, i, {"-P", "--project"}, value)) project = (fs::path(folder) / value).lexically_normal();
    }
    if (i >= words.size()) return std::nullopt;
    if (const fs::path at = folder_with("pyproject.toml", project); !at.empty()) project = at;
    const std::string file = (project / "pyproject.toml").string();
    const Json all = parse_toml(text_of_file(file));
    if (words[i] == "run") {
        for (++i; i < words.size() && words[i][0] == '-'; ++i) {}
        if (i >= words.size()) return std::nullopt;
        Task one;
        one.folder = here.string();
        const Json& script = all["project"]["scripts"][words[i]].null ? all["tool"]["poetry"]["scripts"][words[i]] : all["project"]["scripts"][words[i]];
        const std::string call = script.text.empty() ? script["reference"].text : script.text;
        if (!call.empty()) put_call(one, call, project), one.file = file;
        else one.text = in_quotes(from(words, i));
        return std::vector<Task>{one};
    }
    // The plugin of poe
    const Json& name = all["tool"]["poe"]["poetry_command"];
    const Words more = joined({"-C", project.string()}, from(words, i + (name.null || !name.text.empty())));
    if (words[i] == (name.null ? "poe" : name.text)) return poe_tasks(more, here.string(), outside);
    if (!name.null && name.text.empty() && Poe(project, outside).has(words[i])) return poe_tasks(more, here.string(), outside);
    return std::nullopt;
}

Tasks pixi_tasks(const Words& words, const std::string& folder, const Outside& outside) {
    size_t i = 0;
    std::string value, manifest = outside.variable("PIXI_PROJECT_MANIFEST").value_or(""), environment;
    for (; i < words.size() && words[i][0] == '-'; ++i) option(words, i, {"--color"}, value);
    if (i >= words.size()) return std::nullopt;
    const std::string what = words[i++];
    if (what == "exec" || what == "x") {
        for (; i < words.size() && words[i][0] == '-'; ++i) option(words, i, {"-s", "--spec", "-w", "--with", "-c", "--channel", "-p", "--platform", "--color"}, value);
        if (i >= words.size()) return std::vector<Task>();
        Task one;
        one.text = in_quotes(from(words, i)), one.folder = folder;
        return std::vector<Task>{one};
    }
    if (what != "run" && what != "r") return std::nullopt;
    bool skip = false, clean = false;
    for (; i < words.size() && words[i][0] == '-'; ++i) {
        if (words[i] == "--") {
            ++i;
            break;
        }
        if (one_of(words[i], {"-n", "--dry-run", "-h", "--help"})) return std::vector<Task>();
        if (words[i] == "--skip-deps") skip = true;
        else if (words[i] == "--clean-env") clean = true;
        else if (option(words, i, {"-e", "--environment"}, environment) || option(words, i, {"-m", "--manifest-path"}, manifest)) continue;
        else option(words, i, {"-p", "--platform", "-w", "--workspace", "-s", "--script", "--color", "--config-file", "--auth-file", "--concurrent-downloads", "--concurrent-solves", "--pinning-strategy", "--pypi-keyring-provider", "--tls-root-certs"}, value);
    }
    if (i >= words.size()) return std::vector<Task>();
    auto manifest_in = [](const fs::path& at) -> fs::path {
        for (const char* name : {"pixi.toml", "mojoproject.toml", "pyproject.toml"})
            if (is_file(at / name) && (name[0] != 'p' || name[1] != 'y' || !parse_toml(text_of_file((at / name).string()))["tool"]["pixi"].null)) return at / name;
        return {};
    };
    fs::path file;
    if (!manifest.empty()) {
        file = (fs::path(folder) / manifest).lexically_normal();
        if (!is_file(file)) file = manifest_in(file);
    } else {
        for (fs::path at = fs::path(folder).lexically_normal(); file.empty(); at = folder_of(at)) {
            file = manifest_in(at);
            if (at == folder_of(at)) break;
        }
    }
    if (file.empty()) return std::nullopt;
    std::vector<Task> out;
    std::set<std::string> seen;
    Ways ways;
    do {
        Pixi pixi(file, folder, outside, ways);
        pixi.skip_needs = skip, pixi.clean = clean;
        pixi.start(from(words, i), environment);
        add_new(out, seen, pixi.tasks);
    } while (ways.next());
    // pixi run "cd a && make" arrives here without its quotes, and the shell has to see the "cd".
    if (words[i] == "cd" && out.size() == 1) return std::nullopt;
    return out;
}

}  // namespace rse
