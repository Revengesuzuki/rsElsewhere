// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <memory>
#include <regex>

#include "paths.hpp"
#include "tasks.hpp"

namespace fs = std::filesystem;

namespace rse {
namespace {

using Words = std::vector<std::string>;
const std::string kUnknown(1, '\1');

bool in_name(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-'; }
bool unknown(const std::string& s) { return s.find('\1') != std::string::npos; }

bool stands(const std::string& s, size_t at, const std::string& what) { return at < s.size() && s.compare(at, what.size(), what) == 0; }

std::string trimmed(const std::string& s, const char* what = " \t\r\n") {
    const size_t from = s.find_first_not_of(what);
    return from == std::string::npos ? "" : s.substr(from, s.find_last_not_of(what) + 1 - from);
}

bool is_file(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

struct Parameter {
    std::string name, usual;
    bool exported = false, has_usual = false;
    char several = 0;  // * or +
    Words options;     // of [arg("name", long="name")]
    std::optional<std::string> with_option;  // of [arg("name", long, value="a")], where the option takes no word
};
struct Call {
    Words path;
    Words arguments;  // expressions
};
struct Recipe {
    std::string name, file;
    std::vector<Parameter> parameters;
    std::vector<Call> before, after;
    Words lines;
    std::map<std::string, Words> attributes;  // with their expressions
    std::vector<std::pair<std::string, std::string>> env;
};
struct Setting {
    std::string value, file;
};
struct Module {
    fs::path file, folder;
    std::map<std::string, Setting> variables;  // name := expression
    std::set<std::string> exported, unexported;
    std::map<std::string, std::string> aliases, settings;
    std::map<std::string, std::pair<Words, std::string>> functions;
    std::map<std::string, Recipe> recipes;
    std::map<std::string, std::unique_ptr<Module>> modules;
    std::string first;
    Module* above = nullptr;
    std::map<std::string, std::string> given;  // d=1 in the command
    std::map<std::string, std::string> worth;  // values that are known already
    std::set<std::string> open;
};

// The end of a text in quotes that starts at `i`: 'a', """a""" or `a`
size_t behind_text(const std::string& s, size_t i) {
    const char quote = s[i];
    const std::string sign(stands(s, i, std::string(3, quote)) ? 3 : 1, quote);
    for (i += sign.size(); i < s.size(); ++i) {
        if (s[i] == '\\' && quote == '"') ++i;
        else if (stands(s, i, sign)) return i + sign.size();
    }
    return s.size();
}

// The end of an expression, which is a line outside of brackets. `stop` ends it too.
size_t behind_expression(const std::string& s, size_t i, const std::string& stop = "") {
    int depth = 0;
    for (; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '"' || c == '\'' || c == '`') {
            i = behind_text(s, i) - 1;
            continue;
        }
        if (depth == 0 && (c == '\n' || stop.find(c) != std::string::npos)) break;
        if (c == '#') {
            i = std::min(s.find('\n', i), s.size()) - 1;
            continue;
        }
        if (c == '(' || c == '{' || c == '[') ++depth;
        else if ((c == ')' || c == '}' || c == ']') && --depth < 0) break;
        else if (c == '\\' && i + 1 < s.size() && s[i + 1] == '\n') ++i;
    }
    return i;
}

// The parts between commas, each one an expression
Words parts(const std::string& s, char between = ',') {
    Words out;
    for (size_t i = 0; i < s.size();) {
        const size_t end = behind_expression(s, i, std::string(1, between));
        if (const std::string one = trimmed(s.substr(i, end - i)); !one.empty()) out.push_back(one);
        i = end + 1;
    }
    return out;
}

class Justfile {
public:
    Justfile(fs::path here, const Outside& outside) : here_(std::move(here)), outside_(outside) {}

    std::vector<Task> tasks;
    bool only_this = false;  // --no-deps
    std::map<std::string, std::string> dotenv_options;
    Words shell;  // --shell and --shell-arg

    std::unique_ptr<Module> read(const fs::path& file, const fs::path& folder, Module* above, int depth) {
        auto out = std::make_unique<Module>();
        out->file = file, out->folder = folder, out->above = above;
        read_into(file, *out, depth, true);
        return out;
    }

    // The recipes that are named in the command, or the first one
    void start(Module& top, Words words) {
        top_ = &top;
        load_all(top);
        if (words.empty()) {
            std::string first = top.first;
            for (const auto& [name, recipe] : top.recipes)
                if (recipe.attributes.count("default")) first = name;
            words = {first};
        }
        for (size_t i = 0; i < words.size();) {
            Words path;
            Module* in = &top;
            const Recipe* recipe = nullptr;
            while (i < words.size() && !recipe && in) {
                size_t colons;
                std::string word = words[i++];
                if (const auto alias = top.aliases.find(word); path.empty() && alias != top.aliases.end()) word = alias->second;  // alias a := m::t
                while ((colons = word.find("::")) != std::string::npos) path.push_back(word.substr(0, colons)), word.erase(0, colons + 2);
                path.push_back(word);
                in = &top, recipe = nullptr;
                for (const auto& p : path) {
                    const auto module = in->modules.find(p);
                    if (module != in->modules.end()) in = module->second.get();
                    else if (!(recipe = find(*in, p))) in = nullptr;
                    if (!in || recipe) break;
                }
            }
            if (!in) return;
            if (!recipe) {  // the first of a module
                if (!(recipe = find(*in, in->first))) return;
                run(*in, *recipe, {}, 0);
                return;
            }
            size_t most = 0;
            for (const auto& p : recipe->parameters) most += p.options.empty() ? (p.several ? words.size() : 1) : 0;
            Words arguments;
            std::map<std::string, std::string> options;
            while (i < words.size()) {
                const auto named = std::find_if(recipe->parameters.begin(), recipe->parameters.end(), [&](const Parameter& p) { return std::find(p.options.begin(), p.options.end(), words[i].substr(0, words[i].find('='))) != p.options.end(); });
                if (words[i][0] == '-' && named != recipe->parameters.end()) {
                    if (const size_t equals = words[i].find('='); equals != std::string::npos) options[named->name] = words[i].substr(equals + 1);
                    else if (named->with_option) options[named->name] = *named->with_option;
                    else options[named->name] = i + 1 < words.size() ? words[++i] : "";
                    ++i;
                } else if (arguments.size() < most) arguments.push_back(words[i++]);
                else break;
            }
            run(*in, *recipe, arguments, 0, options);
        }
    }

private:
    // ---- reading

    void read_into(const fs::path& file, Module& into, int depth, bool main) {
        if (depth > 8 || !is_file(file)) return;
        std::string s = text_of_file(file.string());
        s.erase(std::remove(s.begin(), s.end(), '\r'), s.end());
        const std::string shown = file.string();
        static const std::regex assigned(R"re(^(export\s+|alias\s+|set\s+|eager\s+|lazy\s+|private\s+)*([A-Za-z_][\w-]*)\s*:=)re"), function(R"re(^([A-Za-z_][\w-]*)\(([\w\s,-]*)\)\s*:=)re"), flag(R"re(^(set|unexport)\s+([\w-]+)\s*(#.*)?$)re");
        static const std::regex module(R"re(^mod(\??)\s+([\w-]+)\s*(.*)$)re"), import(R"re(^import\??\s+(.*)$)re");
        std::map<std::string, Words> attributes;
        std::vector<std::pair<std::string, std::string>> env;
        std::map<std::string, Words> options;
        std::map<std::string, std::string> with_option;
        Recipe* current = nullptr;
        std::set<std::string> own;
        for (size_t i = 0; i < s.size();) {
            size_t end = std::min(s.find('\n', i), s.size());
            std::string line = s.substr(i, end - i);
            std::string t = trimmed(line);
            if (t.empty() || line[0] == ' ' || line[0] == '\t') {
                if (current) current->lines.push_back(line);
                i = end + 1;
                continue;
            }
            if (t[0] == '#') {
                i = end + 1;
                continue;
            }
            current = nullptr;
            // The start is enough, and a regular expression cannot take a very long line.
            if (t.size() > 2000) t.resize(2000);
            if (line.size() > 2000) line.resize(2000);
            std::smatch m;
            if (t[0] == '[') {
                const size_t close = behind_expression(s, i + 1, "]");
                for (const auto& one : parts(s.substr(i + 1, close - i - 1))) {
                    const size_t sign = one.find_first_of("(:");
                    const std::string name = trimmed(one.substr(0, sign));
                    const Words with = sign == std::string::npos ? Words() : parts(one[sign] == '(' ? one.substr(sign + 1, one.rfind(')') - sign - 1) : one.substr(sign + 1));
                    if (name == "env" && with.size() == 2) env.emplace_back(with[0], with[1]);
                    else if (name == "arg" && !with.empty()) {
                        Words& to = options[plain(with[0])];
                        for (size_t w = 1; w < with.size(); ++w) {
                            const size_t equals = with[w].find('=');
                            const std::string kind = trimmed(with[w].substr(0, equals)), is = equals == std::string::npos ? plain(with[0]) : plain(trimmed(with[w].substr(equals + 1)));
                            if (kind == "long") to.push_back("--" + is);
                            if (kind == "short") to.push_back("-" + is);
                            if (kind == "value") with_option[plain(with[0])] = is;
                        }
                    } else attributes[name] = with;
                }
                i = std::min(s.find('\n', close), s.size()) + 1;
                continue;
            }
            if (std::regex_match(t, m, flag)) {
                if (m[1] == "set") into.settings[m[2].str()] = "true";
                else into.unexported.insert(m[2].str());
            } else if (std::regex_search(line, m, assigned)) {
                const std::string kind = m[0].str(), name = m[2].str();
                const size_t from = i + kind.size();
                end = behind_expression(s, from);
                std::string value = s.substr(from, end - from);
                if (const size_t comment = value.find('#'); comment != std::string::npos && value.find_first_of("\"'`") == std::string::npos) value.erase(comment);
                value = trimmed(value);
                if (kind.rfind("alias", 0) == 0) into.aliases[name] = value;
                else if (kind.rfind("set ", 0) == 0) into.settings[name] = value;
                else if (main || !into.variables.count(name)) {
                    into.variables[name] = {value, shown};
                    if (kind.rfind("export", 0) == 0) into.exported.insert(name);
                }
                if (attributes.count("export")) into.exported.insert(name);
            } else if (std::regex_search(line, m, function)) {
                const size_t from = i + static_cast<size_t>(m.length());
                end = behind_expression(s, from);
                into.functions[m[1].str()] = {parts(m[2].str()), trimmed(s.substr(from, end - from))};
            } else if (std::regex_match(t, m, module)) {
                const std::string name = m[2].str(), path = trimmed(m[3].str());
                const fs::path at = folder_of(file);
                std::vector<fs::path> places = {at / (name + ".just"), at / name};
                if (!path.empty() && path[0] != '#') places = {at / plain(path.substr(0, behind_text(path, path[0] == 'x' ? 1 : 0)))};
                for (fs::path source : places) {
                    std::error_code ec;
                    if (fs::is_directory(source, ec)) source = is_file(source / "mod.just") ? source / "mod.just" : justfile_in(source, "");
                    if (!is_file(source) || depth > 5) continue;
                    into.modules[name] = read(source, folder_of(source), &into, depth + 1);
                    break;
                }
            } else if (std::regex_match(t, m, import) && t.find(':') == std::string::npos) {
                const std::string path = trimmed(m[1].str());
                if (!path.empty()) read_into((folder_of(file) / plain(path.substr(0, behind_text(path, path[0] == 'x' ? 1 : 0)))).lexically_normal(), into, depth + 1, false);
            } else if (const size_t colon = behind_expression(s, i, ":"); colon < s.size() && s[colon] == ':') {
                end = behind_expression(s, colon + 1);
                Recipe recipe;
                head(s.substr(i, colon - i), recipe);
                recipe.file = shown, recipe.attributes = attributes, recipe.env = env;
                for (auto& p : recipe.parameters) {
                    p.options = options[p.name];
                    if (const auto is = with_option.find(p.name); is != with_option.end()) p.with_option = is->second;
                }
                calls(s.substr(colon + 1, end - colon - 1), recipe);
                const bool here = runs_here(recipe);
                if (into.first.empty() && main && here && !recipe.name.empty()) into.first = recipe.name;
                if (here && !recipe.name.empty() && (main || !into.recipes.count(recipe.name)) && (!own.count(recipe.name) || !into.settings["allow-duplicate-recipes"].empty())) {
                    own.insert(recipe.name);
                    current = &(into.recipes[recipe.name] = recipe);
                }
            }
            attributes.clear(), env.clear(), options.clear(), with_option.clear();
            i = end + 1;
        }
    }

    static bool runs_here(const Recipe& recipe) {
        bool any = false;
        for (const char* system : {"linux", "macos", "windows", "unix", "openbsd", "freebsd", "netbsd", "dragonfly", "android"}) any |= recipe.attributes.count(system) > 0;
#ifdef __APPLE__
        const char* own = "macos";
#else
        const char* own = "linux";
#endif
        return !any || recipe.attributes.count(own) || recipe.attributes.count("unix");
    }

    // A text in quotes, without a look at what its signs mean
    static std::string plain(const std::string& s) {
        const size_t from = s.find_first_of("\"'");
        if (from == std::string::npos) return s;
        const size_t n = stands(s, from, std::string(3, s[from])) ? 3 : 1;
        return s.size() < from + 2 * n ? "" : s.substr(from + n, s.size() - from - 2 * n);
    }

    // "@test $dir='a' *rest"
    static void head(const std::string& s, Recipe& into) {
        size_t i = 0;
        auto space = [&] {
            while (i < s.size() && (std::isspace(static_cast<unsigned char>(s[i])) || s[i] == '\\')) ++i;
        };
        space();
        if (i < s.size() && s[i] == '@') ++i;
        size_t from = i;
        while (i < s.size() && in_name(s[i])) ++i;
        into.name = s.substr(from, i - from);
        for (space(); i < s.size(); space()) {
            Parameter p;
            for (; i < s.size() && (s[i] == '*' || s[i] == '+' || s[i] == '$'); ++i) (s[i] == '$' ? p.exported = true : (p.several = s[i], false));
            from = i;
            while (i < s.size() && in_name(s[i])) ++i;
            if (i == from) return;
            p.name = s.substr(from, i - from);
            if (i < s.size() && s[i] == '=') {
                from = ++i;
                i = behind_value(s, i);
                p.usual = s.substr(from, i - from), p.has_usual = true;
            }
            into.parameters.push_back(p);
        }
    }
    static size_t behind_value(const std::string& s, size_t i) {
        while (i < s.size() && in_name(s[i])) ++i;
        if (i < s.size() && (s[i] == '"' || s[i] == '\'' || s[i] == '`')) return behind_text(s, i);
        if (i < s.size() && s[i] == '(') return std::min(behind_expression(s, i + 1, ")") + 1, s.size());
        return i;
    }

    // "build (unit 'a' b) && clean"
    static void calls(const std::string& s, Recipe& into) {
        bool after = false;
        for (size_t i = 0; i < s.size();) {
            if (s[i] == '#') return;
            if (stands(s, i, "&&")) {
                after = true, i += 2;
                continue;
            }
            Call one;
            std::string inside;
            if (s[i] == '(') {
                const size_t end = behind_expression(s, i + 1, ")");
                inside = s.substr(i + 1, end - i - 1), i = end + 1;
            } else if (in_name(s[i])) {
                const size_t from = i;
                while (i < s.size() && (in_name(s[i]) || s[i] == ':')) ++i;
                inside = s.substr(from, i - from);
            } else {
                ++i;
                continue;
            }
            size_t end = 0;
            inside = trimmed(inside);
            while (end < inside.size() && (in_name(inside[end]) || inside[end] == ':')) ++end;
            for (size_t at = 0; at < end;) {
                const size_t colon = std::min(inside.find("::", at), end);
                one.path.push_back(inside.substr(at, colon - at)), at = colon + 2;
            }
            // Each argument is an expression, and "a + b" is one.
            for (size_t at = end; at < inside.size();) {
                if (std::isspace(static_cast<unsigned char>(inside[at])) || inside[at] == '\\') {
                    ++at;
                    continue;
                }
                const size_t start = at;
                for (bool more = true; more;) {
                    size_t next = behind_value(inside, at);
                    while (next < inside.size() && (inside[next] == '(' || (inside[next] == '/' && next + 1 < inside.size()))) next = behind_value(inside, next + (inside[next] == '/'));
                    if (next == at) ++next;
                    at = next;
                    const size_t sign = inside.find_first_not_of(" \t\n", at);
                    more = sign != std::string::npos && (inside[sign] == '+' || inside[sign] == '/');
                    if (more) at = std::min(inside.find_first_not_of(" \t\n", sign + 1), inside.size());
                }
                one.arguments.push_back(inside.substr(start, at - start));
            }
            if (!one.path.empty()) (after ? into.after : into.before).push_back(one);
        }
    }

public:
    static fs::path justfile_in(const fs::path& folder, const std::string& name) {
        std::error_code ec;
        for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
            std::string is = it->path().filename().string();
            if (is == name && is_file(it->path())) return it->path();
            std::transform(is.begin(), is.end(), is.begin(), [](unsigned char c) { return std::tolower(c); });
            if (name.empty() && (is == "justfile" || is == ".justfile") && is_file(it->path())) return it->path();
        }
        return {};
    }

private:
    // ---- expressions

    struct Scope {
        Module& in;
        const std::map<std::string, std::string>* names;
        std::string file;
        int depth;
    };

    std::string value_of(const std::string& name, Module& in, int depth) {
        if (const auto given = in.given.find(name); given != in.given.end()) return given->second;
        if (const auto known = in.worth.find(name); known != in.worth.end()) return known->second;
        const auto set = in.variables.find(name);
        if (set == in.variables.end()) {
            static const std::map<std::string, std::string> constants = {{"HEX", "0123456789abcdef"}, {"HEXLOWER", "0123456789abcdef"}, {"HEXUPPER", "0123456789ABCDEF"}, {"PATH_SEP", "/"}, {"PATH_VAR_SEP", ":"}};
            const auto constant = constants.find(name);
            return constant != constants.end() ? constant->second : "";  // the others are colors
        }
        if (depth > 40 || !in.open.insert(name).second) return "";
        const std::string is = evaluate(set->second.value, {in, nullptr, set->second.file, depth + 1});
        in.open.erase(name);
        return in.worth[name] = is;
    }

    std::string evaluate(const std::string& text, const Scope& scope) {
        size_t i = 0;
        return scope.depth > 40 ? kUnknown : either(text, i, scope);
    }

    static void space(const std::string& s, size_t& i) {
        for (; i < s.size(); ++i) {
            if (s[i] == '#') i = std::min(s.find('\n', i), s.size() - 1);
            else if (!std::isspace(static_cast<unsigned char>(s[i])) && s[i] != '\\') return;
        }
    }
    static bool take(const std::string& s, size_t& i, const std::string& what) {
        space(s, i);
        if (!stands(s, i, what) || (in_name(what.back()) && i + what.size() < s.size() && in_name(s[i + what.size()]))) return false;
        i += what.size();
        return true;
    }

    std::string either(const std::string& s, size_t& i, const Scope& scope) {
        std::string is = sum(s, i, scope);
        for (;;) {
            if (take(s, i, "||")) {
                const std::string other = sum(s, i, scope);
                is = unknown(is) ? kUnknown : is.empty() ? other : is;
            } else if (take(s, i, "&&")) {
                const std::string other = sum(s, i, scope);
                is = unknown(is) ? kUnknown : is.empty() ? "" : other;
            } else return is;
        }
    }
    std::string sum(const std::string& s, size_t& i, const Scope& scope) {
        std::string is = take(s, i, "/") ? "/" + value(s, i, scope) : value(s, i, scope);
        for (;;) {
            if (take(s, i, "+")) is += value(s, i, scope);
            else if (space(s, i); i < s.size() && s[i] == '/') {
                ++i;
                is = (!is.empty() && is.back() == '/' ? is : is + "/") + value(s, i, scope);
            } else return is.size() > 200000 ? kUnknown : is;
        }
    }

    // True, false, or nobody knows
    std::optional<bool> condition(const std::string& s, size_t& i, const Scope& scope) {
        const std::string a = sum(s, i, scope);
        space(s, i);
        const std::string sign = s.substr(i, 2);
        if (sign != "==" && sign != "!=" && sign != "=~" && sign != "!~") return unknown(a) ? std::nullopt : std::optional(!a.empty());
        i += 2;
        const std::string b = sum(s, i, scope);
        if (unknown(a) || unknown(b)) return std::nullopt;
        if (sign[1] == '=') return (a == b) == (sign[0] == '=');
        try {
            return a.size() + b.size() < 2000 ? std::optional(std::regex_search(a, std::regex(b)) == (sign[0] == '=')) : std::nullopt;
        } catch (const std::regex_error&) {
            return std::nullopt;
        }
    }

    std::string value(const std::string& s, size_t& i, const Scope& scope) {
        space(s, i);
        if (i >= s.size() || ++steps_ > 200000 || scope.depth > 60) return "";
        const Scope deeper{scope.in, scope.names, scope.file, scope.depth + 1};
        if (s[i] == '(') {
            ++i;
            const std::string is = either(s, i, deeper);
            take(s, i, ")");
            return is;
        }
        if (s[i] == '`') {
            const size_t from = i;
            i = behind_text(s, i);
            const size_t n = stands(s, from, "```") ? 3 : 1;
            return printed(i < from + 2 * n ? "" : without_indent(s.substr(from + n, i - from - 2 * n), n), scope.in);
        }
        if (s[i] == '"' || s[i] == '\'') return text(s, i, deeper, 0);
        if (i + 1 < s.size() && (s[i] == 'x' || s[i] == 'f') && (s[i + 1] == '"' || s[i + 1] == '\'')) {
            const char kind = s[i++];
            return text(s, i, deeper, kind);
        }
        if (take(s, i, "if")) {
            const auto holds = condition(s, i, deeper);
            take(s, i, "{");
            const std::string yes = either(s, i, deeper);
            take(s, i, "}"), take(s, i, "else");
            std::string no;
            if (space(s, i); i < s.size() && s[i] == '{') {
                ++i;
                no = either(s, i, deeper);
                take(s, i, "}");
            } else no = value(s, i, deeper);
            if (holds) return *holds ? yes : no;
            if (yes == no) return yes;
            // Nobody knows which one, so each of them gets a turn.
            const std::string which = scope.file + std::to_string(i) + s;
            const auto [chosen, isNew] = chosen_.try_emplace(which, false);
            if (isNew) asked_.push_back(which);
            return chosen->second ? yes : no;
        }
        const size_t from = i;
        while (i < s.size() && in_name(s[i])) ++i;
        if (i == from) return ++i, "";
        const std::string name = s.substr(from, i - from);
        if (i < s.size() && s[i] == '(') {
            ++i;
            if (name == "assert") {
                condition(s, i, deeper);
                i = std::min(behind_expression(s, i, ")") + 1, s.size());
                return "";
            }
            Words arguments;
            while (space(s, i), i < s.size() && s[i] != ')') {
                const size_t before = i;
                arguments.push_back(either(s, i, deeper));
                take(s, i, ",");
                if (i == before) ++i;
            }
            i = std::min(i + 1, s.size());
            return function(name, arguments, deeper);
        }
        if (scope.names)
            if (const auto is = scope.names->find(name); is != scope.names->end()) return is->second;
        return value_of(name, scope.in, scope.depth);
    }

    static std::string without_indent(const std::string& s, size_t quotes) {
        if (quotes < 3 || s.empty() || s[0] != '\n') return s;
        size_t least = std::string::npos;
        for (size_t i = 0; i != std::string::npos && i + 1 < s.size(); i = s.find('\n', i + 1)) {
            const size_t first = s.find_first_not_of(" \t", i + 1);
            if (first != std::string::npos && s[first] != '\n') least = std::min(least, first - i - 1);
        }
        std::string out;
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '\n' && least != std::string::npos) {
                if (i) out += '\n';
                for (size_t n = 0; n < least && i + 1 < s.size() && (s[i + 1] == ' ' || s[i + 1] == '\t'); ++n) ++i;
            } else out += s[i];
        }
        return out;
    }

    std::string text(const std::string& s, size_t& i, const Scope& scope, char kind) {
        const size_t from = i;
        i = behind_text(s, i);
        const char quote = s[from];
        const size_t n = stands(s, from, std::string(3, quote)) ? 3 : 1;
        if (i < from + 2 * n) return "";
        const std::string raw = without_indent(s.substr(from + n, i - from - 2 * n), n);
        std::string out;
        for (size_t c = 0; c < raw.size(); ++c) {
            if (raw[c] != '\\' || quote != '"' || c + 1 == raw.size()) {
                out += raw[c];
                continue;
            }
            const char sign = raw[++c];
            if (sign == 'n') out += '\n';
            else if (sign == 't') out += '\t';
            else if (sign == 'r') out += '\r';
            else if (sign == '\n') continue;
            else if (sign == 'u' && c + 1 < raw.size() && raw[c + 1] == '{') {
                const long code = std::strtol(raw.c_str() + c + 2, nullptr, 16);
                out += code > 0 && code < 128 ? std::string(1, static_cast<char>(code)) : kUnknown;
                c = std::min(raw.find('}', c), raw.size() - 1);
            } else out += sign;
        }
        if (kind == 'f') return inserted(out, scope);
        if (kind != 'x') return out;
        if (out.size() > 4000) return kUnknown;
        static const std::regex variable(R"re(\$(?:\{(\w+)(?::-([^}]*))?\}|(\w+)))re");
        std::string is;
        std::smatch m;
        for (int most = 0; most < 100 && std::regex_search(out, m, variable); ++most) {
            const auto set = around(m[1].str() + m[3].str(), scope.in);
            is += m.prefix().str() + (set && !(set->empty() && m[2].matched) ? *set : m[2].str());
            out = m.suffix().str();
        }
        is += out;
        return is.rfind("~/", 0) == 0 ? outside_.variable("HOME").value_or("") + is.substr(1) : is;
    }

    // {{ expression }}, and {{{{ for {{
    std::string inserted(const std::string& s, const Scope& scope) {
        std::string out;
        for (size_t i = 0; i < s.size();) {
            if (stands(s, i, "{{{{")) out += "{{", i += 4;
            else if (stands(s, i, "{{")) {
                i += 2;
                out += either(s, i, scope);
                i = std::min(s.find("}}", i), s.size() - 2) + 2;
            } else out += s[i++];
        }
        return out;
    }

    std::optional<std::string> around(const std::string& name, const Module& in) const {
        for (const Module* m = &in; m; m = m->above)
            if (const auto is = env_.find(m); is != env_.end())
                if (const auto one = is->second.find(name); one != is->second.end()) return one->second.value;
        return outside_.variable(name);
    }

    std::string printed(const std::string& command, Module& in) {
        const std::string out = outside_.output(command, folder(in).string());
        return out.empty() ? out : out.back() == '\n' ? out.substr(0, out.size() - 1) : out;
    }

    std::string function(const std::string& name, const Words& a, const Scope& scope) {
        if (const auto own = scope.in.functions.find(name); own != scope.in.functions.end()) {
            std::map<std::string, std::string> names;
            for (size_t n = 0; n < own->second.first.size() && n < a.size(); ++n) names[own->second.first[n]] = a[n];
            return evaluate(own->second.second, {scope.in, &names, scope.file, scope.depth + 1});
        }
        const std::string one = a.empty() ? "" : a[0], two = a.size() > 1 ? a[1] : "", three = a.size() > 2 ? a[2] : "";
        if (name == "env" || name == "env_var" || name == "env_var_or_default") {
            const auto is = around(one, scope.in);
            return is ? *is : two;
        }
        if (name == "justfile") return top_->file.string();
        if (name == "justfile_directory" || name == "justfile_dir") return folder_of(top_->file).string();
        if (name == "module_file") return scope.in.file.string();
        if (name == "module_directory" || name == "module_dir") return folder_of(scope.in.file).string();
        if (name == "source_file") return scope.file;
        if (name == "source_directory" || name == "source_dir") return folder_of(scope.file).string();
        if (name == "invocation_directory" || name == "invocation_dir" || name == "invocation_directory_native" || name == "invocation_dir_native") return here_.string();
        if (name == "just_executable") return "just";
        if (name == "home_directory" || name == "home_dir") return outside_.variable("HOME").value_or(kUnknown);
#ifdef __APPLE__
        if (name == "os") return "macos";
#else
        if (name == "os") return "linux";
#endif
        if (name == "os_family") return "unix";
        if (name == "error" || name == "style") return "";
        if (name == "is_dependency") return kUnknown;
        if (name == "quote") return unknown(one) ? one : in_quotes({one});
        if (name == "require" || name == "which") return one;
        if (name == "shell") {
            std::string command = one;
            for (size_t n = a.size(); n-- > 1;)
                for (size_t at = 0; (at = command.find("$" + std::to_string(n), at)) != std::string::npos; at += a[n].size()) command.replace(at, 1 + std::to_string(n).size(), a[n]);
            return printed(command, scope.in);
        }
        if (name == "path_exists") {
            std::error_code ec;
            return unknown(one) ? kUnknown : fs::exists(folder(scope.in) / one, ec) ? "true" : "false";
        }
        if (name == "join") {
            fs::path all = one;
            for (size_t n = 1; n < a.size(); ++n) all /= a[n];
            return all.string();
        }
        if (unknown(one + two + three)) return kUnknown;
        if (name == "clean") return fs::path(one).lexically_normal().string();
        if (name == "absolute_path" || name == "canonicalize") return (folder(scope.in) / one).lexically_normal().string();
        if (name == "parent_directory" || name == "parent_dir") return folder_of(one).string();
        if (name == "file_name") return fs::path(one).filename().string();
        if (name == "file_stem") return fs::path(one).stem().string();
        if (name == "extension") return one.find('.') == std::string::npos ? "" : fs::path(one).extension().string().substr(1);
        if (name == "without_extension") return (folder_of(one) / fs::path(one).stem()).string();
        if (name == "trim") return trimmed(one);
        if (name == "trim_start") return one.substr(std::min(one.find_first_not_of(" \t\r\n"), one.size()));
        if (name == "trim_end") return one.substr(0, one.find_last_not_of(" \t\r\n") + 1);
        if (name == "trim_start_match") return one.rfind(two, 0) == 0 ? one.substr(two.size()) : one;
        if (name == "trim_end_match") return one.size() >= two.size() && one.compare(one.size() - two.size(), two.size(), two) == 0 ? one.substr(0, one.size() - two.size()) : one;
        if (name == "replace") {
            std::string is = one;
            for (size_t at = 0; !two.empty() && is.size() < 100000 && (at = is.find(two, at)) != std::string::npos; at += three.size()) is.replace(at, two.size(), three);
            return is;
        }
        if (name == "replace_regex") {
            try {
                return one.size() + two.size() < 2000 ? std::regex_replace(one, std::regex(two), three) : kUnknown;
            } catch (const std::regex_error&) {
                return kUnknown;
            }
        }
        if (name == "lowercase" || name == "uppercase") {
            std::string is = one;
            std::transform(is.begin(), is.end(), is.begin(), [&](unsigned char c) { return name[0] == 'l' ? std::tolower(c) : std::toupper(c); });
            return is;
        }
        if (name == "snakecase" || name == "kebabcase") {
            std::string is;
            for (char c : one) {
                const unsigned char u = static_cast<unsigned char>(c);
                if (std::isupper(u) && !is.empty() && std::islower(static_cast<unsigned char>(is.back()))) is += ' ';
                is += std::isalnum(u) ? static_cast<char>(std::tolower(u)) : ' ';
            }
            is = trimmed(is);
            std::replace(is.begin(), is.end(), ' ', name[0] == 's' ? '_' : '-');
            return is;
        }
        if (name == "append" || name == "prepend") {
            std::string is;
            for (const auto& w : parts(two, ' ')) is += (is.empty() ? "" : " ") + (name == "append" ? w + one : one + w);
            return is;
        }
        return kUnknown;
    }

    // ---- running

    static const Recipe* find(const Module& in, const std::string& name) {
        const auto alias = in.aliases.find(name);
        const auto is = in.recipes.find(alias == in.aliases.end() ? name : alias->second);
        return is == in.recipes.end() ? nullptr : &is->second;
    }

    std::string setting(Module& in, const std::string& name) {
        const auto is = in.settings.find(name);
        if (is == in.settings.end()) return "";
        if (is->second == "true" || is->second == "false") return is->second == "true" ? "true" : "";
        return evaluate(is->second, {in, nullptr, in.file.string(), 1});
    }

    fs::path folder(Module& in) {
        const auto is = in.settings.find("working-directory");
        return is == in.settings.end() || in.open.count("\2folder") ? in.folder : [&] {
            in.open.insert("\2folder");
            const std::string at = setting(in, "working-directory");
            in.open.erase("\2folder");
            return (in.folder / at).lexically_normal();
        }();
    }

    void load_all(Module& in) {
        load_env(in);
        for (const auto& [name, module] : in.modules) load_all(*module);
    }

    void load_env(Module& in) {
        auto asked = [&](const char* option, const char* name) { return dotenv_options.count(option) ? dotenv_options[option] : setting(in, name); };
        const std::string path = asked("path", "dotenv-path"), name = asked("name", "dotenv-filename");
        const bool over = !setting(in, "dotenv-override").empty();
        if (path.empty() && name.empty() && setting(in, "dotenv-load").empty() && !over) return;
        fs::path file = in.folder / path;
        if (path.empty())
            for (fs::path at = in.folder.lexically_normal();; at = folder_of(at)) {
                file = at / (name.empty() ? ".env" : name);
                if (is_file(file) || at == folder_of(at)) break;
            }
        for (const auto& [n, value] : env_file(file.string(), outside_.variable))
            if (over || !outside_.variable(n)) env_[&in][n] = {value, file.string()};
    }

    void run(Module& in, const Recipe& recipe, const Words& words, int depth, const std::map<std::string, std::string>& options = {}) {
        if (depth > 40 || tasks.size() > 2000 || !done_.insert(in.file.string() + "\n" + recipe.name + "\n" + in_quotes(words) + (options.empty() ? "" : "\n" + options.begin()->second)).second) return;
        std::map<std::string, std::string> names;
        const Scope scope{in, &names, recipe.file, depth};
        size_t n = 0;
        for (const auto& p : recipe.parameters) {
            if (const auto option = options.find(p.name); option != options.end()) names[p.name] = option->second;
            else if (p.options.empty() && n < words.size()) {
                std::string is = words[n++];
                while (p.several && n < words.size()) is += " " + words[n++];
                names[p.name] = is;
            } else names[p.name] = p.has_usual ? evaluate(p.usual, scope) : "";
        }
        auto go = [&](const std::vector<Call>& all) {
            if (only_this) return;
            for (const auto& call : all) {
                Module* at = &in;
                for (size_t p = 0; at && p + 1 < call.path.size(); ++p) {
                    const auto next = at->modules.find(call.path[p]);
                    at = next == at->modules.end() ? nullptr : next->second.get();
                }
                const Recipe* other = at ? find(*at, call.path.back()) : nullptr;
                Words given;
                for (const auto& a : call.arguments) given.push_back(evaluate(a, scope));
                if (other) run(*at, *other, given, depth + 1);
            }
        };
        go(recipe.before);
        start_lines(in, recipe, names, words, scope);
        go(recipe.after);
    }

    void start_lines(Module& in, const Recipe& recipe, const std::map<std::string, std::string>& names, const Words& words, const Scope& scope) {
        Task task;
        task.file = recipe.file;
        auto set = [&](const std::string& name, const std::string& value, const std::string& file) { task.variables[name] = value, task.from[name] = file, task.without.erase(name); };
        std::vector<Module*> line;
        for (Module* m = &in; m; m = m->above) line.insert(line.begin(), m);
        for (Module* m : line) {
            if (const auto env = env_.find(m); env != env_.end())
                for (const auto& [name, is] : env->second) set(name, is.value, is.file);
            const bool all = !setting(*m, "export").empty();
            if (m == &in)
                for (const auto& name : m->unexported) task.without.insert(name), task.variables.erase(name);
            for (const auto& [name, is] : m->variables)
                if (all || m->exported.count(name)) set(name, value_of(name, *m, 1), is.file);
        }
        for (const auto& [name, value] : recipe.env) set(evaluate(name, scope), evaluate(value, scope), recipe.file);
        const bool all = !setting(in, "export").empty();
        for (const auto& p : recipe.parameters)
            if (p.exported || all) set(p.name, names.at(p.name), recipe.file);

        fs::path at = folder(in);
        const auto place = recipe.attributes.find("working-directory");
        if (recipe.attributes.count("no-cd") || (!setting(in, "no-cd").empty() && place == recipe.attributes.end())) at = here_;
        if (place != recipe.attributes.end() && !place->second.empty()) at = (at / evaluate(place->second[0], scope)).lexically_normal();
        task.folder = at.string();
        if (!setting(in, "positional-arguments").empty() || recipe.attributes.count("positional-arguments")) {
            task.arguments = words;
            for (size_t p = words.size(); p < recipe.parameters.size(); ++p)
                if (const std::string is = names.at(recipe.parameters[p].name); !recipe.parameters[p].several || !is.empty()) task.arguments.push_back(is);
        }

        Words lines = recipe.lines;
        while (!lines.empty() && trimmed(lines.back()).empty()) lines.pop_back();
        size_t first = 0;
        while (first < lines.size() && trimmed(lines[first]).empty()) ++first;
        if (first == lines.size()) return;
        const size_t indent = std::min(lines[first].find_first_not_of(" \t"), lines[first].size());
        auto script = recipe.attributes.find("script");
        if (script != recipe.attributes.end() || trimmed(lines[first]).rfind("#!", 0) == 0) {
            std::string text;
            if (script != recipe.attributes.end() && !script->second.empty() && script->second[0].find("python") != std::string::npos) text = "#!python\n";
            for (const auto& l : lines) text += inserted(l.substr(std::min(indent, l.size())), scope) + "\n";
            task.text = text;
            tasks.push_back(task);
            return;
        }
        // Each line has a shell of its own.
        Words by = shell;
        if (by.empty())
            if (const auto own = in.settings.find("shell"); own != in.settings.end())
                for (const auto& one : parts(own->second.substr(std::min<size_t>(1, own->second.size()), own->second.rfind(']') - 1))) by.push_back(evaluate(one, scope));
        const std::string program = by.empty() ? "sh" : fs::path(by[0]).filename().string();
        const bool usual = program == "sh" || program == "bash" || program == "zsh" || program == "dash" || program == "ksh";
        for (size_t l = first; l < lines.size(); ++l) {
            std::string text = lines[l].substr(std::min(indent, lines[l].size()));
            while (l + 1 < lines.size() && !text.empty() && text.back() == '\\') text = text.substr(0, text.size() - 1) + trimmed(lines[++l], " \t");
            text = inserted(text, scope);
            text = trimmed(text.substr(std::min(text.find_first_not_of("@-? \t"), text.size())));
            if (text.empty() || text[0] == '#' || (text.rfind("export ", 0) == 0 && text.find_first_of(";&") == std::string::npos)) continue;
            Task one = task;
            if (usual) one.text = text;
            else {
                Words whole = by;
                whole.push_back(text);
                one.text = in_quotes(whole);
            }
            tasks.push_back(one);
        }
    }

    fs::path here_;
    const Outside& outside_;
    Module* top_ = nullptr;
    std::map<const Module*, std::map<std::string, Setting>> env_;
    std::set<std::string> done_;
    size_t steps_ = 0;

public:
    std::map<std::string, bool> chosen_;  // for an "if" that nobody can tell
    Words asked_;
};

}  // namespace

Tasks just_tasks(const Words& words, const std::string& folder, const Outside& outside) {
    static const std::set<std::string> with_value = {"--alias-style", "--ceiling", "--chooser", "--color", "--command-color", "--cygpath", "--dotenv-command", "--dump-format", "--evaluate-format", "--global-fallback-justfile", "--group", "--indentation", "--jobs", "--list-heading", "--list-prefix", "--tempdir", "--timestamp-format", "-s", "--show", "--usage", "--completions", "--request"};
    static const std::set<std::string> nothing = {"-l", "--list", "-n", "--dry-run", "--evaluate", "--dump", "--summary", "--variables", "-s", "--show", "--init", "--fmt", "-e", "--edit", "--groups", "--man", "--help", "-h", "-V", "--version", "--completions", "--usage", "--changelog", "--json", "--check"};
    fs::path here = folder, file, at;
    Words rest, shell, shell_args;
    std::string name;
    std::map<std::string, std::string> given, dotenv;
    bool only_this = false;
    size_t i = 0;
    auto variable = [&](const char* n) { return outside.variable(n).value_or(""); };
    if (const std::string is = variable("JUST_JUSTFILE"); !is.empty()) file = here / is;
    if (const std::string is = variable("JUST_WORKING_DIRECTORY"); !is.empty()) at = here / is;
    for (; i < words.size() && words[i][0] == '-' && words[i] != "--"; ++i) {
        std::string w = words[i], value;
        if (nothing.count(w.substr(0, w.find('=')))) return std::vector<Task>();
        const auto takes = [&](const std::string& a, const std::string& b) {
            if (w == a || w == b) return value = i + 1 < words.size() ? words[++i] : "", true;
            if (!b.empty() && w.rfind(b + "=", 0) == 0) return value = w.substr(b.size() + 1), true;
            return false;
        };
        if (takes("-f", "--justfile")) file = here / value;
        else if (takes("-d", "--working-directory")) at = here / value;
        else if (takes("-E", "--dotenv-path")) dotenv["path"] = value;
        else if (takes("-F", "--dotenv-filename")) dotenv["name"] = value;
        else if (takes("--justfile-name", "--justfile-name")) name = value;
        else if (takes("--shell", "--shell")) shell = {value};
        else if (takes("--shell-arg", "--shell-arg")) shell_args.push_back(value);
        else if (w == "--set" && i + 2 < words.size()) given[words[i + 1]] = words[i + 2], i += 2;
        else if (w == "--no-deps") only_this = true;
        else if (w == "-g" || w == "--global-justfile") return std::vector<Task>();
        else if (w == "-c" || w == "--command") {  // a command with the variables of the file
            Task one;
            one.text = in_quotes(Words(words.begin() + static_cast<long>(i) + 1, words.end())), one.folder = folder;
            return std::vector<Task>{one};
        } else if (with_value.count(w)) ++i;
    }
    if (!shell.empty()) shell.insert(shell.end(), shell_args.begin(), shell_args.end());
    if (i < words.size() && words[i] == "--") ++i;
    for (; i < words.size() && words[i].find('=') != std::string::npos && words[i].find('=') > 0 && words[i].find_first_of(" /\"'") > words[i].find('='); ++i) given[words[i].substr(0, words[i].find('='))] = words[i].substr(words[i].find('=') + 1);
    rest.assign(words.begin() + static_cast<long>(std::min(i, words.size())), words.end());

    // "just app/test" takes the file from there.
    fs::path from = here;
    if (!rest.empty() && file.empty())
        if (const size_t slash = rest[0].rfind('/'); slash != std::string::npos) {
            from = (here / rest[0].substr(0, slash + 1)).lexically_normal();
            rest[0].erase(0, slash + 1);
            if (rest[0].empty()) rest.erase(rest.begin());
        }
    std::vector<fs::path> files;
    if (!file.empty()) files.push_back(file.lexically_normal());
    else
        // It looks in the folders above too, and starts the recipes where the file is.
        for (fs::path up = from.lexically_normal();; up = folder_of(up)) {
            if (const fs::path is = Justfile::justfile_in(up, name); !is.empty()) files.push_back(is);
            if (up == folder_of(up)) break;
        }

    std::vector<Task> out;
    std::set<std::string> seen;
    for (const auto& is : files) {
        std::map<std::string, bool> chosen;
        Words asked;
        bool found = false, falls_back = false;
        for (size_t way = 0; way < (size_t{1} << std::min<size_t>(asked.size(), 4)); ++way) {
            for (size_t n = 0; n < asked.size(); ++n) chosen[asked[n]] = n < 4 ? (way >> n) & 1 : way & 1;
            Justfile just(here, outside);
            just.only_this = only_this, just.dotenv_options = dotenv, just.shell = shell;
            just.chosen_ = chosen, just.asked_ = asked;
            const fs::path start = !at.empty() ? at.lexically_normal() : folder_of(is);
            const auto top = just.read(is, start, nullptr, 0);
            falls_back = top->settings.count("fallback") > 0;
            for (const auto& [key, value] : given) {
                Module* in = top.get();
                std::string last = key;
                for (size_t colons; in && (colons = last.find("::")) != std::string::npos; last.erase(0, colons + 2)) {
                    const auto next = in->modules.find(last.substr(0, colons));
                    in = next == in->modules.end() ? nullptr : next->second.get();
                }
                if (in) in->given[last] = value;
            }
            found = rest.empty() || top->recipes.count(rest[0]) || top->aliases.count(rest[0]) || top->modules.count(rest[0].substr(0, rest[0].find("::")));
            if (!found) break;
            just.start(*top, rest);
            for (const auto& t : just.tasks) {
                std::string key = t.text + "\n" + t.folder + "\n" + t.file + in_quotes(t.arguments);
                for (const auto& [n, v] : t.variables) key += "\n" + n + "=" + v;
                for (const auto& n : t.without) key += "\n-" + n;
                if (seen.insert(key).second) out.push_back(t);
            }
            asked = just.asked_, chosen = just.chosen_;
        }
        if (found || !falls_back) break;
    }
    return out;
}

}  // namespace rse
