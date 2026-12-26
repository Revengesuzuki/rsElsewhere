// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "js_zone.hpp"
#include "paths.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <set>
#include <utility>

namespace fs = std::filesystem;

namespace rse {
namespace {

using When = JsZone::When;
using What = JsZone::What;

struct Token {
    char kind;         // n for a name, s for a text, r for a regular expression, or . for anything else
    std::string text;  // without its quotes
    bool line;         // the first one of its line
    size_t match;      // the other bracket
};

bool in_name(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$' || static_cast<unsigned char>(c) > 127; }

bool one_of(const std::string& word, std::initializer_list<const char*> list) {
    return std::any_of(list.begin(), list.end(), [&](const char* w) { return word == w; });
}

std::string last_part(const std::string& chain) { return chain.substr(chain.find_last_of('.') + 1); }

std::vector<Token> tokens_of(const std::string& code) {
    std::vector<Token> out;
    std::vector<size_t> open;
    bool line = true;
    auto add = [&](char kind, std::string text) {
        out.push_back({kind, std::move(text), line, 0});
        line = false;
    };
    auto divides = [&] {  // whether a / here can only divide
        if (out.empty()) return false;
        const Token& t = out.back();
        if (t.kind == 'n') return !one_of(t.text, {"return", "typeof", "case", "in", "of", "delete", "void", "throw", "new", "else", "do", "await", "yield"});
        return t.kind != '.' || t.text == ")" || t.text == "]" || t.text == "}";
    };
    for (size_t i = code.compare(0, 2, "#!") == 0 ? std::min(code.find('\n'), code.size()) : 0; i < code.size();) {
        const char c = code[i];
        if (c == '\n') line = true, ++i;
        else if (std::isspace(static_cast<unsigned char>(c))) ++i;
        else if (code.compare(i, 2, "//") == 0) i = std::min(code.find('\n', i), code.size());
        else if (code.compare(i, 2, "/*") == 0) {
            const size_t end = code.find("*/", i + 2);
            i = end == std::string::npos ? code.size() : end + 2;
        } else if (in_name(c)) {
            const size_t from = i;
            while (i < code.size() && in_name(code[i])) ++i;
            add('n', code.substr(from, i - from));
        } else if (c == '"' || c == '\'') {
            const size_t from = ++i;
            while (i < code.size() && code[i] != c && code[i] != '\n') i += code[i] == '\\' ? 2 : 1;
            add('s', code.substr(from, std::min(i, code.size()) - from));
            if (i < code.size() && code[i] == c) ++i;
        } else if (c == '`') {
            const size_t from = ++i;
            int depth = 0;  // of ${ }, which can have a text of its own
            for (; i < code.size() && (depth > 0 || code[i] != '`'); ++i) {
                if (code[i] == '\\') ++i;
                else if (code.compare(i, 2, "${") == 0) ++depth, ++i;
                else if (depth > 0 && code[i] == '{') ++depth;
                else if (depth > 0 && code[i] == '}') --depth;
            }
            add('s', code.substr(from, std::min(i, code.size()) - from));
            ++i;
        } else if (c == '/' && !divides()) {
            bool set = false;
            for (++i; i < code.size() && code[i] != '\n' && (set || code[i] != '/'); ++i) {
                if (code[i] == '\\') ++i;
                else if (code[i] == '[') set = true;
                else if (code[i] == ']') set = false;
            }
            add('r', ""), ++i;
        } else {
            std::string sign(1, c);
            for (const char* longer : {"===", "!==", "&&=", "||=", "?\?=", "...", "=>", "==", "!=", "&&", "||", "??", "?.", "<=", ">=", "+=", "-="})
                if (code.compare(i, std::string(longer).size(), longer) == 0) {
                    sign = longer;
                    break;
                }
            i += sign.size();
            add('.', sign);
            if (c == '(' || c == '[' || c == '{') open.push_back(out.size() - 1);
            else if (c == ')' || c == ']' || c == '}') {
                const char* other = c == ')' ? "(" : c == ']' ? "[" : "{";
                // An apostrophe in the text of JSX can hide a bracket.
                size_t at = open.size();
                while (at > 0 && out[open[at - 1]].text != other) --at;
                if (at == 0) continue;
                out[open[at - 1]].match = out.size() - 1, out.back().match = open[at - 1];
                open.resize(at - 1);
            }
        }
    }
    for (auto& t : out)
        if (t.match == 0 && t.kind == '.' && one_of(t.text, {"(", "[", "{"})) t.text = "?";  // never closed
    return out;
}

// Where a piece of code belongs
struct Region {
    std::string function;
    When when = When::now;
    bool nested = false;
    bool ignored = false;  // a single test, or something that runs later or never
    size_t from = 0, to = 0;  // the describe() around it
    bool unsure = false;   // handed to a function that nobody knows, so it can run later
};

enum class Answer { no, yes, unknown };

// Names of variables that have to do with TZ
struct Known {
    std::set<std::string> envs;    // process.env
    std::set<std::string> saved;   // the TZ from before
    std::set<std::string> copies;  // the whole environment from before
    std::set<std::string> keys;    // the text "TZ"
    std::set<std::string> tables;  // an object with a new TZ

    std::set<std::string>& of(char kind) { return kind == 'e' ? envs : kind == 'o' ? saved : kind == 'c' ? copies : kind == 'k' ? keys : tables; }
};

}  // namespace

using Kinds = std::vector<std::string>;

// Reads one file. What a call hands over is a text such as "0e 2o": the first argument is process.env and
// the third the TZ from before. The letters are those of Known::of(), and in "0e.env" it is { env: process.env }.
// The number 99 stands for "this", so "99e.env" is what z.set() gets if process.env is in z.env.
// The parts of a list are "e.0" and "e.1", and what a Map has under "a" is "e.@a", or "e.@?" if nobody knows the key.
class JsReader {
public:
    // What another file hands out under a name, or what a call of it gives
    struct Asked {
        std::string module, name, given;
        bool call, makes;  // makes: with "new"
    };
    using Outside = std::function<Kinds(const Asked&)>;

    explicit JsReader(const std::string& code, Outside outside = {}) : t_(tokens_of(code)), outside_(std::move(outside)) {
        minified_ = code.size() > 20000 && code.size() / 200 > static_cast<size_t>(std::count(code.begin(), code.end(), '\n'));
    }

    JsZone read() {
        for (size_t i = 0; i + 1 < t_.size(); ++i)
            if (is(i, "class") && name(i + 1)) {
                size_t open = i + 2;
                while (open < t_.size() && open < i + 60 && !is(open, "{")) ++open;
                if (is(open, "{")) classes_[open] = t_[i + 1].text;
                if (is(i + 2, "extends") && name(i + 3)) parents_[t_[i + 1].text] = t_[i + 3].text;
            }
        learn_names(0, t_.size());
        if (!minified_ && (std::any_of(t_.begin(), t_.end(), [](const Token& t) { return t.kind == 'n' && (t.text == "process" || t.text == "import"); }) || !out_.names.empty())) {
            // Now that the functions are known, also what they return
            find_functions();
            learn_outside();
            learn_names(0, t_.size());
        }
        for (size_t i = 0; i < t_.size(); ++i)
            if (size_t end = i; name(i) && (i == 0 || !is(i - 1, ".")) && in_test(chain(end)) && is(end, "(")) tests_.push_back(i);
        walk(0, t_.size(), {});
        // An import runs before everything else, wherever it stands.
        auto& steps = out_.steps[""];
        steps.insert(steps.begin(), imported_.begin(), imported_.end());
        read_ = true;
        names_ = out_.names, handed_on_ = out_.handed_on;
        return std::move(out_);
    }

    // The steps of one function, and of those inside of it, when it is given this
    JsZone read(const std::string& function, const std::string& given) {
        out_ = {};
        if (const auto known = functions_.find(function); known != functions_.end())
            for (const auto& f : known->second) {
                Region region;
                region.function = function, out_.steps[function];
                run(f, region, given);
            }
        return std::move(out_);
    }

    // What this file hands out under a name
    Kinds exported(const std::string& name, const std::string& given, bool call, bool makes, int depth = 0) {
        if (depth > 4) return {};
        if (const auto other = names_.find(name); other != names_.end()) {
            if (other->second.first.empty()) {
                Kinds same = other->second.second == name ? Kinds() : exported(other->second.second, given, call, makes, depth + 1);
                return !same.empty() || call || !known_.envs.count(name) ? same : Kinds{"e"};
            }
            if (const Kinds own = of_node(other->second.first, other->second.second); !own.empty()) return own;
            return outside_ ? outside_({other->second.first, other->second.second, given, call, makes}) : Kinds();
        }
        if (call) return functions_.count(name) ? made(name, given, makes) : Kinds();
        Kinds out;
        const bool all = name == "*" || name == "default";
        for (const std::string& front : all ? Kinds{"module.exports", "default", "exports"} : Kinds{name, "exports." + name, "module.exports." + name, "default." + name}) {
            if (known_.envs.count(front)) out.push_back("e");
            for (auto e = known_.envs.lower_bound(front + "."); e != known_.envs.end() && e->rfind(front + ".", 0) == 0; ++e) out.push_back("e" + e->substr(front.size()));
        }
        if (name == "*")
            for (const auto& e : known_.envs)
                if (e.find('.') == std::string::npos) out.push_back("e." + e);
        for (const auto& module : handed_on_)
            if (out.empty() && outside_ && name != "default") out = outside_({module, name, given, false, false});
        return out;
    }

private:
    bool is(size_t i, const char* text) const { return i < t_.size() && t_[i].kind != 's' && t_[i].text == text; }
    bool name(size_t i) const { return i < t_.size() && t_[i].kind == 'n'; }

    // ---- names

    // process.env['TZ'] is read as "process.env.TZ", and `i` stands behind it afterwards.
    std::string chain(size_t& i) const {
        std::string out = t_[i++].text;
        for (;;) {
            size_t next = i;
            if (is(next, "!") && (is(next + 1, ".") || is(next + 1, "["))) ++next;  // a!.b in TypeScript
            const bool may = is(next, "?.");
            if (may || is(next, ".")) ++next;
            const bool own = next > i && is(next, "#") && name(next + 1);  // this.#env
            if (next > i && (name(next) || own) && (may || is(next - 1, "."))) {
                next += own;
                out += (own ? ".#" : ".") + t_[next].text, i = next + 1;
            } else if (is(next, "[") && t_[next].match == next + 2 && (t_[next + 1].kind == 's' || (name(next + 1) && (is_env(out) || known_.keys.count(t_[next + 1].text) || std::isdigit(static_cast<unsigned char>(t_[next + 1].text[0])))))) {
                const Token& key = t_[next + 1];
                out += "." + (key.kind == 's' || (!is_env(out) && !known_.keys.count(key.text)) ? key.text : known_.keys.count(key.text) ? "TZ" : "[" + key.text + "]"), i = next + 3;
            } else return out;
        }
    }

    bool is_env(const std::string& c) const { return c == "process.env" || c == "globalThis.process.env" || c == "global.process.env" || known_.envs.count(c) > 0; }
    bool is_tz(const std::string& c) const { return c.size() > 3 && c.compare(c.size() - 3, 3, ".TZ") == 0 && is_env(c.substr(0, c.size() - 3)); }

    // Names for process.env, and names that keep the TZ or the whole environment from before
    void learn_names(size_t first, size_t to) {
        for (size_t i = first; i < to; ++i) {
            if (!minified_) learn_kept(i, to);
            if (is(i, "{") && t_[i].match > i) {
                // const { env } = process, const { TZ: old } = process.env, import { env } from 'node:process'
                const size_t end = t_[i].match;
                size_t from = end + 2;
                std::string source;
                if (is(end + 1, "from") && from < t_.size()) source = t_[from].text;
                else if (is(end + 1, "=") && name(from)) source = is(from, "require") && from + 2 < t_.size() ? t_[from + 2].text : chain(from);
                if (source.rfind("node:", 0) == 0) source.erase(0, 5);
                const bool process = source == "process", env = is_env(source);
                for (size_t k = i + 1; (process || env) && k < end; ++k) {
                    if (!is(k, process ? "env" : "TZ") || is(k - 1, ":") || is(k - 1, "as")) continue;
                    const std::string own = (is(k + 1, ":") || is(k + 1, "as")) && name(k + 2) ? t_[k + 2].text : t_[k].text;
                    (process ? known_.envs : known_.saved).insert(own);
                }
            }
            if (!is(i, "=") || i == 0) continue;
            const std::string own = assigned_name(i);
            if (const size_t from = is(i + 1, "await") ? i + 2 : i + 1; (is(from, "require") || is(from, "import")) && is(from + 1, "(") && from + 2 < t_.size() && t_[from + 2].kind == 's') {
                // const { a: b } = require('m'), const c = require('m').d
                const std::string& module = t_[from + 2].text;
                const size_t close = t_[from + 1].match;
                if (!own.empty() && !quiet_) out_.names[own] = {module, is(close + 1, ".") && name(close + 2) ? t_[close + 2].text : is(from, "import") ? "*" : "default"};
                else if (is(i - 1, "}"))
                    for (size_t k = t_[i - 1].match + 1; k < i - 1; ++k) {
                        const std::string theirs = t_[k].text;
                        if (is(k + 1, ":")) k += 2;
                        if (name(k) && !quiet_) out_.names[t_[k].text] = {module, theirs};
                        while (k < i - 1 && !is(k, ",")) ++k;
                    }
            }
            if (is(i - 1, "}") && name(i + 1) && !quiet_) {  // const { set, undo: back } = zone(process.env)
                size_t end = i + 1;
                const std::string made = chain(end);
                for (size_t k = t_[i - 1].match + 1; is(end, "(") && made != "require" && k < i - 1; k = argument_end(k, i - 1) + 1)
                    if (const size_t at = is(k + 1, ":") ? k + 2 : k; name(at)) out_.results[t_[at].text] = {made + "()." + t_[k].text, given(end)};
            }
            if (own.empty() || i + 1 >= t_.size()) continue;
            if (is(i + 1, "{"))  // const zone = { TZ: 'UTC' }
                for (size_t k = i + 2; k < t_[i + 1].match; k = std::max(k, t_[k].match) + 1)
                    if (t_[k].text == "TZ" && is(k + 1, ":") && value(k + 2, expression_end(k + 2, t_[i + 1].match)) == What::set) known_.tables.insert(own);
            if (t_[i + 1].kind == 's' && t_[i + 1].text == "TZ") known_.keys.insert(own);
            size_t from = i + 1;
            const bool copies = is(from, "{") && is(from + 1, "...");
            if (copies) from += 2;
            else if (is(from, "Object") && is(from + 2, "assign") && is(from + 3, "(") && is(from + 4, "{") && t_[from + 4].match == from + 5) from += 7;
            else if (is(from, "structuredClone")) from += 2;
            if (!name(from)) continue;
            if (size_t end = from; !quiet_ && from == i + 1 && !one_of(chain(end), {"require", "import", "function", "async", "new"}) && is(end, "(")) out_.results[own] = {chain(from) + "()", given(end)};
            if (!quiet_ && is(from, "new") && name(from + 1) && from == i + 1) {
                size_t end = from + 1;
                out_.instances[own] = chain(end);
            }
            const bool copy = from > i + 1;
            const std::string value = chain(from);
            if (is_tz(value)) known_.saved.insert(own);
            else if (is_env(value) && copy) known_.copies.insert(own);
        }
    }

    void keep(const std::string& own, const Kinds& kinds) {
        for (const auto& kind : kinds)
            if (kind.size() < 200 && known_.of(kind[0]).size() < 5000 && (one_of(kind.substr(0, 1), {"e", "k", "o"}) || kind.size() == 1)) known_.of(kind[0]).insert(own + kind.substr(1));
    }

    // The kinds behind a path such as ".env"
    static Kinds inside(const Kinds& kinds, const std::string& path) {
        Kinds out;
        for (const auto& kind : kinds)
            if (kind.compare(1, path.size(), path) == 0 && (kind.size() == path.size() + 1 || kind[path.size() + 1] == '.')) out.push_back(kind[0] + kind.substr(path.size() + 1));
        return out;
    }

    // The same for any part of a list
    static Kinds elements(const Kinds& kinds) {
        Kinds out;
        for (const auto& kind : kinds)
            if (kind.size() > 2 && kind[1] == '.' && std::isdigit(static_cast<unsigned char>(kind[2]))) out.push_back(kind[0] + kind.substr(std::min(kind.find('.', 2), kind.size())));
        return out;
    }

    // ---- lists, Map and Set

    // The key of a Map in an argument, as it stands in a path
    std::string key_at(size_t i, size_t to) const {
        if (i < to && argument_end(i, to) == i + 1) {
            if (name(i) && known_.keys.count(t_[i].text)) return "TZ";
            if (t_[i].kind == 's' || std::isdigit(static_cast<unsigned char>(t_[i].text[0]))) {
                std::string out = t_[i].text.substr(0, 50);
                for (char& c : out)
                    if (!std::isalnum(static_cast<unsigned char>(c))) c = '_';
                return out;
            }
        }
        return "?";
    }

    // What a Map has under any key. The number of a part of a list says nothing then.
    static Kinds values_of(const Kinds& all, const std::string& front) {
        Kinds out;
        for (const auto& kind : all)
            if (kind.compare(1, 2, ".@") == 0) out.push_back(kind[0] + front + kind.substr(std::min(kind.find('.', 2), kind.size())));
        return out;
    }

    // [...map] is a list of pairs
    static Kinds pairs_of(const Kinds& all) {
        Kinds out = values_of(all, ".0.1");
        for (const auto& kind : all)
            if (kind == "t" || kind.compare(1, 5, ".@TZ") == 0) out.push_back("k.0.0");
            else if (kind.compare(1, 2, ".@") != 0) out.push_back(kind);
        return out;
    }

    // What stands under this key, and the value from token `from` to `to`
    Kinds pair_at(const std::string& key, size_t from, size_t to) {
        Kinds out;
        for (const auto& kind : kinds(from, to)) out.push_back(kind[0] + (".@" + key) + kind.substr(1));
        if (key == "TZ" && value(from, to) == What::set) out.emplace_back("t");
        return out;
    }

    // new Map([['a', b]]), new Set([a]), new WeakRef(a)
    Kinds made_map(const std::string& type, size_t open) {
        const size_t first = open + 1, to = t_[open].match;
        if (first >= to) return {};
        if (type == "Set" || type == "WeakSet") return kinds(first, to);
        if (type == "WeakRef") return pair_at("?", first, to);
        Kinds out;
        if (is(first, "[") && t_[first].match + 1 == to) {
            for (size_t i = first + 1, end = to - 1; i < end; i = argument_end(i, end) + 1)
                if (is(i, "[")) {
                    const size_t close = t_[i].match, comma = argument_end(i + 1, close);
                    if (comma < close) out = both(out, pair_at(key_at(i + 1, close), comma + 1, argument_end(comma + 1, close)));
                } else if (is(i, "...")) out = both(out, as_map(kinds(i + 1, argument_end(i, end))));
            return out;
        }
        return as_map(kinds(first, to));
    }

    // A list of pairs as a Map
    static Kinds as_map(const Kinds& all) {
        Kinds out;
        for (const auto& kind : all) {
            const size_t second = kind.find('.', 2);
            if (kind.size() < 3 || kind[1] != '.' || !std::isdigit(static_cast<unsigned char>(kind[2]))) out.push_back(kind);
            else if (kind[0] == 'k' && second != std::string::npos && kind.substr(second) == ".0") out.emplace_back("t");
            else if (second != std::string::npos && kind.compare(second, 2, ".1") == 0) out.push_back(kind[0] + std::string(".@?") + kind.substr(second + 2));
        }
        return out;
    }

    // What map.get('a') and other methods of lists, Map and Set give
    Kinds method(const Kinds& all, const std::string& last, size_t open) {
        const size_t first = open + 1, to = t_[open].match;
        if (last == "set" && argument_end(first, to) < to) return both(all, pair_at(key_at(first, to), argument_end(first, to) + 1, to));
        if (all.empty() && last != "add") return {};
        if (last == "get") {
            const std::string key = key_at(first, to);
            return key == "?" ? values_of(all, "") : both(inside(all, ".@" + key), inside(all, ".@?"));
        }
        if (last == "deref") return values_of(all, "");
        if (last == "values") return both(values_of(all, ".0"), elements_in(all));
        if (last == "entries" || last == "sort" || last == "reverse" || last == "slice" || last == "filter" || last == "concat" || last == "flat") return all;
        if (last == "add") {
            Kinds out = all;
            for (const auto& kind : lasting(kinds(first, to))) out.push_back(kind[0] + std::string(".0") + kind.substr(1));
            return out;
        }
        return {};
    }

    static Kinds elements_in(const Kinds& all) {
        Kinds out;
        std::copy_if(all.begin(), all.end(), std::back_inserter(out), [](const std::string& kind) { return kind.size() > 2 && std::isdigit(static_cast<unsigned char>(kind[2])); });
        return out;
    }

    // Object.entries(a) and its kind
    std::optional<Kinds> of_object(const std::string& what, size_t open) {
        if (!one_of(what, {"Object.entries", "Object.keys", "Object.values", "Object.fromEntries", "Array.from"})) return std::nullopt;
        const Kinds all = kinds(open + 1, argument_end(open + 1, t_[open].match));
        if (what == "Array.from") return pairs_of(all);
        Kinds out;
        if (what == "Object.fromEntries") {
            for (const auto& kind : as_map(all))
                if (kind.compare(1, 2, ".@") == 0) out.push_back(kind[0] + ("." + kind.substr(3)));
                else out.push_back(kind);
            return out;
        }
        const bool keys = what == "Object.keys", entries = what == "Object.entries";
        for (const auto& kind : all) {
            const size_t second = std::min(kind.find('.', 2), kind.size());
            if (!entries && !keys && kind.size() > 1) out.push_back(kind[0] + std::string(".0") + kind.substr(second));
            if (entries && kind.size() > 1) out.push_back(kind[0] + std::string(".0.1") + kind.substr(second));
            if ((entries || keys) && (kind == "t" || kind.compare(1, std::string::npos, ".TZ") == 0)) out.emplace_back(keys ? "k.0" : "k.0.0");
        }
        return out;
    }

    // for (const k of ['TZ']), for (const [k, v] of map): what the names in front of "of" are
    void learn_loop(size_t open) {
        if (!is(open, "(") || t_[open].match <= open) return;
        size_t i = open + 1;
        if (is(i, "const") || is(i, "let") || is(i, "var")) ++i;
        const size_t of = is(i, "[") || is(i, "{") ? t_[i].match + 1 : i + 1;
        if (!is(of, "of") || of > t_[open].match) return;
        const Kinds all = kinds(of + 1, t_[open].match);
        if (name(i)) {
            known_.keys.erase(t_[i].text), known_.saved.erase(t_[i].text);
            return keep(t_[i].text, elements(all));
        }
        if (is(i, "{")) return;
        const Kinds pair = elements(pairs_of(all));
        size_t number = 0;
        for (size_t k = i + 1, end = t_[i].match; k < end; k = argument_end(k, end) + 1, ++number)
            if (name(k)) {
                known_.keys.erase(t_[k].text), known_.saved.erase(t_[k].text);
                keep(t_[k].text, inside(pair, "." + std::to_string(number)));
            }
    }

    // Where "a.b(c)[0]" starts, of which the last token is in front of `end`
    size_t start_of(size_t end) const {
        size_t i = end;
        while (i > 0) {
            if ((is(i - 1, ")") || is(i - 1, "]")) && t_[i - 1].match < i - 1) {
                i = t_[i - 1].match;
                if (i > 0 && (name(i - 1) || is(i - 1, ")") || is(i - 1, "]")) && !one_of(t_[i - 1].text, {"return", "of", "in", "await", "case"})) continue;
            } else if (name(i - 1)) --i;
            else break;
            if (i == 0 || !is(i - 1, ".")) break;
            --i;
        }
        return i > 0 && is(i - 1, "new") ? i - 1 : i;
    }

    // Fields of objects, parts of lists and what functions give, if process.env is in there
    void learn_kept(size_t i, size_t to) {
        if (is(i, "for")) return learn_loop(is(i + 1, "await") ? i + 2 : i + 1);
        if ((is(i, "set") || is(i, "add")) && is(i + 1, "(") && i > 1 && is(i - 1, ".") && name(i - 2)) return keep(left_of(i - 1), method({}, t_[i].text, i + 1));
        if (is(i, "push") && is(i + 1, "(") && i > 1 && is(i - 1, ".") && name(i - 2)) {
            for (const auto& kind : lasting(kinds(i + 2, t_[i + 1].match))) keep(left_of(i - 1), {kind[0] + std::string(".0") + kind.substr(1)});
            return;
        }
        if (is(i, "default") && i > 0 && is(i - 1, "export")) return keep("default", kinds(i + 1, expression_end(i + 1, to)));
        if (!is(i, "=") || i == 0 || i + 1 >= to) return;
        const Kinds all = kinds(i + 1, expression_end(i + 1, to));
        if (all.empty()) return;
        if (is(i - 1, "}") && t_[i - 1].match < i && (t_[i - 1].match == 0 || !is(t_[i - 1].match - 1, ":"))) {
            for (size_t k = t_[i - 1].match + 1; k < i - 1; k = argument_end(k, i - 1) + 1)
                if (const size_t own = is(k + 1, ":") ? k + 2 : k; name(own)) keep(t_[own].text, inside(all, "." + t_[k].text));
        } else if (is(i - 1, "]") && t_[i - 1].match > 0 && (is(t_[i - 1].match - 1, "const") || is(t_[i - 1].match - 1, "let") || is(t_[i - 1].match - 1, "var"))) {
            size_t number = 0;
            for (size_t k = t_[i - 1].match + 1; k < i - 1; k = argument_end(k, i - 1) + 1, ++number)
                if (name(k)) keep(t_[k].text, inside(all, "." + std::to_string(number)));
        } else if (const std::string field = field_at(i); !field.empty()) {
            keep("this." + field, all);
            if (field[0] != '#')
                for (const auto& [at, own] : classes_)
                    if (at < i && i < t_[at].match) keep(own + "." + field, all);
        } else if (is(i - 1, "]") && t_[i - 1].match + 2 == i - 1 && t_[i - 1].match > 0 && (t_[i - 2].text == "TZ" || known_.keys.count(t_[i - 2].text))) {
            if (const std::string own = left_of(t_[i - 1].match); !own.empty()) keep(own + ".TZ", all);  // saved[k] = process.env[k]
        } else if (const std::string own = left_of(i); !own.empty()) {
            keep(own, all);
        }
    }

    // The name of a field of a class that gets its value from the = at `sign`: "private readonly env: Env = process.env"
    std::string field_at(size_t sign) const {
        if (std::none_of(classes_.begin(), classes_.end(), [&](const auto& c) { return c.first < sign && sign < t_[c.first].match; })) return {};
        size_t start = sign;
        while (start > 0 && start + 30 > sign && !t_[start].line && !is(start - 1, "{") && !is(start - 1, ";")) --start;
        while (one_of(t_[start].text, {"public", "private", "protected", "readonly", "static", "declare", "override", "accessor"}) && start < sign) ++start;
        const bool own = is(start, "#");
        if (!name(start + own) || one_of(t_[start].text, {"const", "let", "var", "return", "this"})) return {};
        const size_t behind = start + own + 1;
        return behind == sign || is(behind, ":") || (is(behind, "!") && is(behind + 1, ":")) ? (own ? "#" : "") + t_[start + own].text : "";
    }

    // "this.a.b" in front of token i, or the name in "const a: T ="
    std::string left_of(size_t i) const {
        const std::string last = assigned_name(i);
        std::string out;
        size_t k = i;
        while (k > 0 && name(k - 1)) {
            out = t_[k - 1].text + (out.empty() ? "" : "." + out), --k;
            if (k > 0 && is(k - 1, "#")) out.insert(0, "#"), --k;
            if (k == 0 || !is(k - 1, ".")) break;
            --k;
        }
        return out.empty() || (out.find('.') == std::string::npos && last != "default" && !last.empty()) ? last : out;
    }

    // Where the functions are, before anything else is read
    void find_functions() {
        const JsZone kept = out_;
        const auto imported = imported_;
        walk(0, t_.size(), {});
        const auto names = out_.names;  // with those of "import"
        out_ = kept, imported_ = imported, out_.names = names;
        for (size_t i = 0; i + 2 < t_.size(); ++i)  // get env() { return process.env }
            if (is(i, "get") && name(i + 1) && is(i + 2, "(") && functions_.count(t_[i + 1].text)) getters_.insert(t_[i + 1].text);
        found_ = true;
    }

    // import { env } from 'node:process'
    static Kinds of_node(const std::string& module, const std::string& name) {
        if (module != "process" && module != "node:process") return {};
        return name == "env" ? Kinds{"e"} : name == "default" || name == "*" ? Kinds{"e.env"} : Kinds();
    }

    void learn_outside() {
        for (const auto& getter : getters_) keep("this." + getter, made(getter, "", false));
        for (const auto& [own, from] : out_.names)
            keep(own, of_node(from.first, from.second));
        if (outside_)
            for (const auto& [own, from] : out_.names)
                if (!from.first.empty()) keep(own, outside_({from.first, from.second, "", false, false}));
    }

    // What a function gives when it is called with this, or with "new" what is in the object
    Kinds made(const std::string& function, const std::string& given, bool makes) {
        const auto known = functions_.find(function);
        if (making_ > 3 || made_ > 2000000) return {};
        Kinds out;
        ++making_;
        if (known == functions_.end()) {
            if (const auto parent = parents_.find(function); makes && parent != parents_.end()) out = result_of(parent->second, given, true);
        } else {
            const auto functions = known->second;
            for (const auto& f : functions) {
                Known before = known_;
                if (makes)
                    for (auto* names : {&known_.envs, &known_.tables, &known_.keys}) std::erase_if(*names, [](const std::string& n) { return n.rfind("this.", 0) == 0; });
                made_ += 100 + f.end - f.body;  // in tokens
                const bool outer = std::exchange(quiet_, true);  // its names were learned already
                take(f, given);
                if (makes)
                    if (const auto parent = parents_.find(function); parent != parents_.end())
                        for (size_t i = f.body; i < f.end; ++i)
                            if (is(i, "super") && is(i + 1, "(")) keep("this", result_of(parent->second, this->given(i + 1), true));
                learn_names(f.body, f.end);
                if (makes) {
                    for (const auto& e : known_.envs)
                        if (e.rfind("this.", 0) == 0) out.push_back("e" + e.substr(4));
                } else if (!is(f.body, "{")) {
                    out = both(out, kinds(f.body, f.end));
                } else
                    for (size_t i = f.body + 1; i < t_[f.body].match; ++i) {
                        if (is(i, "return")) out = both(out, kinds(i + 1, expression_end(i + 1, t_[f.body].match)));
                        else if (const Function inner = is(i, "(") || is(i, "function") || is(i, "async") || name(i) ? function_at(i, t_[f.body].match) : Function(); inner.body) i = inner.end - 1;
                    }
                known_ = std::move(before), quiet_ = outer;
            }
        }
        --making_;
        return out;
    }

    static Kinds both(Kinds a, const Kinds& b) {
        for (const auto& kind : b)
            if (a.size() < 20 && !std::count(a.begin(), a.end(), kind)) a.push_back(kind);
        return a;
    }

    // The same for a function of this or another file
    Kinds result_of(const std::string& callee, const std::string& given, bool makes) {
        if (!found_) return {};
        const std::string first = callee.substr(0, callee.find('.')), last = last_part(callee);
        if (const auto from = out_.names.find(first); from != out_.names.end() && !from->second.first.empty())
            return outside_ ? outside_({from->second.first, first == callee ? from->second.second : last, given, true, makes}) : Kinds();
        if (const auto from = names_.find(first); read_ && from != names_.end() && !from->second.first.empty())
            return outside_ ? outside_({from->second.first, first == callee ? from->second.second : last, given, true, makes}) : Kinds();
        return made(last, given, makes);
    }

    // What the call with its ( at `open` gives. `receiver` is what stands in front of the last dot.
    Kinds result_at(const std::string& callee, size_t open, bool makes, const Kinds& receiver = {}) {
        if (makes && one_of(callee, {"Map", "Set", "WeakMap", "WeakSet", "WeakRef"}) && !functions_.count(callee)) return made_map(callee, open);
        if (const auto all = of_object(callee, open)) return *all;
        if (const size_t dot = callee.rfind('.'); dot != std::string::npos && one_of(callee.substr(dot + 1), {"get", "set", "add", "values", "entries", "deref", "sort", "reverse", "slice", "filter", "concat", "flat"}))
            if (const Kinds own = method(both(receiver, whole(callee.substr(0, dot))), callee.substr(dot + 1), open); !own.empty()) return both(own, result_of(callee, with_this(given(open), callee, receiver), makes));
        return callee == "require" ? Kinds() : result_of(callee, with_this(given(open), callee, receiver), makes);
    }

    std::string with_this(std::string given, const std::string& callee, const Kinds& receiver) {
        Kinds all = receiver;
        if (const size_t dot = callee.rfind('.'); dot != std::string::npos) all = both(all, held(callee.substr(0, dot)));
        for (const auto& kind : all)
            if (kind.size() > 1 && kind[1] == '.') given += (given.empty() ? "99" : " 99") + kind;
        return given;
    }

    // The objects and lists behind a name in which process.env is
    Kinds held(const std::string& what) const {
        Kinds out;
        if (minified_) return out;  // where every name stands for a hundred things
        for (const auto& [kind, names] : {std::pair("e", &known_.envs), {"k", &known_.keys}, {"o", &known_.saved}})
            for (auto e = names->lower_bound(what + "."); e != names->end() && e->rfind(what + ".", 0) == 0 && out.size() < 20; ++e) out.push_back(kind + e->substr(what.size()));
        return out;
    }

    // The same, and whether it is an object with a new TZ
    Kinds whole(const std::string& what) const {
        Kinds out = held(what);
        if (known_.tables.count(what)) out.emplace_back("t");
        return out;
    }

    // The name in front of a = or :, also of "const a: () => void ="
    std::string assigned_name(size_t sign) const {
        if (sign == 0) return {};
        size_t i = sign - 1;
        for (size_t back = i, seen = 0; is(sign, "=") && seen < 40; --back, ++seen) {
            if (is(back, "}") && t_[back].match > 0 && t_[back].match < back) {  // const a: { b: c } =
                back = t_[back].match;
                if (back == 0) break;
                continue;
            }
            if (is(back, ";") || is(back, "{") || is(back, "}") || (is(back, "=") && back != sign)) break;
            if ((is(back, "const") || is(back, "let") || is(back, "var")) && name(back + 1)) {
                if (is(back + 2, ":")) return t_[back + 1].text;
                break;
            }
            if (back == 0) break;
        }
        if (t_[i].kind == 's') return is(sign, ":") ? t_[i].text : "";
        if (!name(i)) return {};
        return t_[i].text == "exports" && i > 0 && is(i - 1, ".") ? "default" : t_[i].text;
    }

    // ---- the ends of things

    // Whether the line break in front of token i ends what came before
    bool breaks(size_t i) const {
        if (!t_[i].line || i == 0) return false;
        auto goes_on = [&](const Token& t, bool behind) {
            if (t.kind == 'n') return one_of(t.text, {"instanceof", "in", "as", "satisfies"}) || (behind && one_of(t.text, {"typeof", "await", "new", "void", "delete", "async"}));
            return t.kind == '.' && !one_of(t.text, {")", "]", "}", "{", "!", "[", "(", "...", ";"}) ;
        };
        return !goes_on(t_[i], false) && !goes_on(t_[i - 1], true) && !is(i - 1, "(") && !is(i - 1, "[") && !is(i - 1, "{");
    }

    size_t expression_end(size_t i, size_t to) const {
        for (const size_t from = i; i < to; ++i) {
            if (t_[i].kind == '.' && one_of(t_[i].text, {",", ";", ")", "]", "}"})) return i;
            if (i > from && breaks(i)) return i;
            if (is(i, "new") && name(i + 1) && is(i + 2, "<")) i = std::max(i + 1, behind_generic(i + 2, to));
            if (t_[i].kind == '.' && t_[i].match > i) i = t_[i].match;
        }
        return to;
    }

    size_t statement_end(size_t i, size_t to) const {
        if (is(i, "{")) return t_[i].match + 1;
        if (one_of(t_[i].text, {"if", "for", "while"}) && is(i + 1, "(")) {
            size_t end = statement_end(std::min(t_[i + 1].match + 1, to - 1), to);
            if (is(i, "if") && is(end, "else") && end + 1 < to) end = statement_end(end + 1, to);
            return end;
        }
        while ((i = expression_end(i, to)) < to && is(i, ",")) ++i;
        return is(i, ";") ? i + 1 : i;
    }

    // ---- functions

    // A function that starts at i, as an expression
    struct Function {
        size_t body = 0, end = 0;  // body is 0 if there is none
        std::string name = {};
        size_t arguments = 0;  // the ( in front of them, or the only one
    };

    // Behind the arguments, "): string | void" in TypeScript
    size_t behind_type(size_t i, const char* sign) const {
        if (!is(i, ":")) return i;
        for (size_t k = i + 1, seen = 0; k < t_.size() && seen < 60; ++k, ++seen) {
            if (is(k, sign) && !(is(k, "{") && one_of(t_[k - 1].text, {":", "|", "&", "<", ","}))) return k;
            if (t_[k].kind == '.' && one_of(t_[k].text, {";", ")", "]", "}", "=", "?", ","})) return i;
            if (t_[k].kind == '.' && t_[k].match > k) k = t_[k].match;
        }
        return i;
    }

    Function function_at(size_t i, size_t to) const {
        Function f;
        if (is(i, "async") && i + 1 < to && !t_[i + 1].line) ++i;
        if (is(i, "function")) {
            if (is(++i, "*")) ++i;
            if (name(i)) f.name = t_[i++].text;
            while (i < to && !is(i, "(") && !is(i, "{")) ++i;  // <T>
            if (!is(i, "(") || i >= to) return f;
            const size_t open = behind_type(t_[i].match + 1, "{");
            if (is(open, "{")) f.body = open, f.end = t_[open].match + 1, f.arguments = i;
            return f;
        }
        size_t arrow = i + 1;
        if (is(i, "<"))  // <T>(a: T) => ...
            while (i < to && !is(i, "(")) ++i;
        if (is(i, "(") && t_[i].match > i) arrow = behind_type(t_[i].match + 1, "=>");
        else if (!name(i)) return f;
        if (!is(arrow, "=>") || arrow + 1 >= to) return f;
        f.body = arrow + 1, f.arguments = i;
        f.end = is(f.body, "{") ? t_[f.body].match + 1 : expression_end(f.body, to);
        return f;
    }

    void run(const Function& f, const Region& region, const std::string& given = "") {
        Known before;
        const bool changes = !given.empty() || std::any_of(known_.envs.begin(), known_.envs.end(), [&](const std::string& e) { return names_argument(f, e); }) || std::any_of(known_.keys.begin(), known_.keys.end(), [&](const std::string& e) { return names_argument(f, e); });
        if (changes) before = known_, take(f, given);
        if (!given.empty()) learn_names(f.body, f.end);
        if (is(f.body, "{")) walk(f.body + 1, t_[f.body].match, region);
        else walk(f.body, f.end, region);
        if (changes) known_ = std::move(before);
    }

    // Reads a function that has a name now, and remembers where it is
    void run_named(const Function& f, const Region& region) {
        if (!region.function.empty()) out_.steps[region.function];  // also if it does nothing to TZ
        if (!found_ && !read_ && !region.function.empty()) functions_[region.function].push_back(f);
        run(f, region);
    }

    bool names_argument(const Function& f, const std::string& what) const {
        const size_t to = is(f.arguments, "(") ? t_[f.arguments].match : f.arguments + 1;
        for (size_t i = f.arguments; i < to; ++i)
            if (name(i) && t_[i].text == what) return true;
        return false;
    }

    // Where the , behind an argument stands, or the end
    size_t argument_end(size_t i, size_t to) const {
        for (; i < to && !is(i, ","); ++i) {
            if (is(i, "new") && name(i + 1) && is(i + 2, "<")) i = std::max(i + 1, behind_generic(i + 2, to));  // new Map<string, string>()
            if (t_[i].kind == '.' && t_[i].match > i) i = t_[i].match;
        }
        return std::min(i, to);
    }

    // What a value has to do with TZ: the letter for Known::of(), with ".a" behind it if it is in the a of an object
    Kinds kinds(size_t from, size_t to) {
        if (is(from, "await")) ++from;
        while (is(from, "(") && t_[from].match + 1 == to) ++from, --to;
        if (from >= to) return {};
        if (t_[from].kind == 's') return to == from + 1 && t_[from].text == "TZ" ? Kinds{"k"} : Kinds();
        if (function_at(from, to).body) return {};
        size_t question = 0;
        for (size_t i = from; i < to; ++i) {
            if (is(i, "as") || is(i, "satisfies")) to = i;
            else if (is(i, "?")) question = i;
            else if (is(i, ":") && question > 0) return envs_in(both(kinds(question + 1, i), kinds(i + 1, to)));
            else if (is(i, "||") || is(i, "??")) {
                const Kinds left = envs_in(kinds(from, i));
                return std::count(left.begin(), left.end(), "e") ? left : both(left, envs_in(kinds(i + 1, to)));
            } else if (is(i, "&&") || is(i, "=")) return kinds(i + 1, to);
            else if (t_[i].kind == '.' && t_[i].match > i) i = t_[i].match;
        }
        if (from >= to) return {};
        Kinds out;
        if (is(from, "[") && t_[from].match < to) {
            size_t number = 0;
            for (size_t i = from + 1, end = t_[from].match; i < end && number < 100; i = argument_end(i, end) + 1, ++number)
                if (is(i, "...")) {
                    for (const auto& kind : elements_in(pairs_of(kinds(i + 1, argument_end(i, end))))) out.push_back(kind);
                } else
                    for (const auto& kind : kinds(i, argument_end(i, end))) out.push_back(kind[0] + ("." + std::to_string(number)) + kind.substr(1));
            return behind(lasting(out), "", t_[from].match + 1, to);
        }
        if (is(from, "{") && t_[from].match < to) {
            for (size_t i = from + 1, end = t_[from].match; i < end; ++i) {
                const size_t next = argument_end(i, end);
                size_t at = i + 1;
                auto part = [&](const Kinds& value) {
                    for (const auto& kind : value)
                        if (std::count(kind.begin(), kind.end(), '.') < 4) out.push_back(kind[0] + ("." + t_[i].text) + kind.substr(1));
                };
                if (is(i, "...") && name(at)) {
                    if (const std::string whole = chain(at); is_env(whole)) out.push_back("c");
                    else out = both(out, held(whole));
                } else if (is(i + 1, ":")) {
                    const What w = t_[i].text == "TZ" ? value(i + 2, next) : What::call;
                    if (w != What::call) out.push_back(w == What::set ? "t" : "c");
                    else part(kinds(i + 2, next));
                } else if (next == i + 1 && name(i)) {
                    if (t_[i].text == "TZ") out.push_back("t");
                    part(kinds(i, next));
                }
                i = next;
            }
            // { ...process.env, TZ: 'UTC' }
            if (std::count(out.begin(), out.end(), "t")) out.erase(std::remove(out.begin(), out.end(), "c"), out.end());
            return out;
        }
        const bool makes = is(from, "new");
        if (makes) ++from;
        if (!name(from)) return {};
        const std::string what = chain(from);
        if (is(from, "!")) ++from;
        from = behind_generic(from, to);
        if (is(from, "(") && what == "Object.freeze" && t_[from].match + 1 == to) return kinds(from + 1, t_[from].match);
        if (is(from, "(") && from < to) {
            // get(), get().env and new Zone(process.env).use(b)
            out = result_at(what, from, makes);
            return behind(out, what, t_[from].match + 1, to);
        }
        if (from < to || makes) return {};
        if (is_env(what)) out.push_back("e");
        else if (is_tz(what) || is_old(what)) out.push_back("o");
        else if (known_.copies.count(what)) out.push_back("c");
        else if (known_.tables.count(what)) out.push_back("t");
        else if (known_.keys.count(what)) out.push_back("k");
        else if (what == "process" || what == "globalThis.process") out.push_back("e.env");
        return both(out, held(what));
    }

    // The same after .a, [0] and .get() behind it
    Kinds behind(Kinds out, std::string callee, size_t from, size_t to) {
        while (from < to) {
            if (is(from, "!")) ++from;
            if (from >= to) break;
            if (!is(from, ".") && !is(from, "?.") && !is(from, "[")) return {};
            size_t at = is(from, "[") ? from : from + 1;
            if (is(at, "[")) {
                if (t_[at].match != at + 2) return {};
                out = inside(out, "." + t_[at + 1].text), from = at + 3;
                continue;
            }
            if (!name(at)) return {};
            callee += "." + t_[at].text;
            from = behind_generic(at + 1, to);
            if (is(from, "(") && from < to) out = result_at(callee, from, false, out), from = t_[from].match + 1;
            else out = inside(out, "." + t_[at].text);
        }
        return out;
    }

    // Those that can be in a list
    static Kinds lasting(const Kinds& all) {
        Kinds out;
        std::copy_if(all.begin(), all.end(), std::back_inserter(out), [](const std::string& kind) { return one_of(kind.substr(0, 1), {"e", "k", "o"}); });
        return out;
    }

    static Kinds envs_in(const Kinds& all) {
        Kinds out;
        std::copy_if(all.begin(), all.end(), std::back_inserter(out), [](const std::string& kind) { return kind[0] == 'e'; });
        return out;
    }

    // What the call with its ( at `open` hands over. `skip` arguments in front do not count.
    std::string given(size_t open, size_t skip = 0) {
        std::string out;
        size_t number = 0;
        for (size_t i = open + 1, to = t_[open].match; i < to; ++i, ++number) {
            const size_t end = argument_end(i, to);
            if (is(i, "...")) {  // set(...[process.env, 'UTC'])
                for (const auto& kind : envs_in(kinds(i + 1, end)))
                    if (kind.size() > 2 && std::isdigit(static_cast<unsigned char>(kind[2]))) out += (out.empty() ? "" : " ") + kind.substr(2, kind.find('.', 2) - 2) + kind[0] + kind.substr(std::min(kind.find('.', 2), kind.size()));
            } else if (number >= skip)
                for (const auto& kind : kinds(i, end)) out += (out.empty() ? "" : " ") + std::to_string(number - skip) + kind;
            i = end;
        }
        return out;
    }

    // Makes the arguments of a function known as what it is given
    void take(const Function& f, const std::string& given) {
        std::map<std::string, std::vector<std::string>> by_number;
        for (size_t i = 0; i < given.size();) {
            const size_t end = std::min(given.find(' ', i), given.size()), letter = given.find_first_not_of("0123456789", i);
            by_number[given.substr(i, letter - i)].push_back(given.substr(letter, end - letter));
            i = end + 1;
        }
        if (const auto self = by_number.find("99"); self != by_number.end()) keep("this", self->second);
        const bool list = is(f.arguments, "(");
        size_t number = 0;
        for (size_t i = f.arguments + list, to = list ? t_[f.arguments].match : i + 1; i < to; ++i, ++number) {
            const size_t end = argument_end(i, to);
            bool field = false;  // constructor(private env: Env)
            while (i + 1 < end && one_of(t_[i].text, {"public", "private", "protected", "readonly"}) && name(i + 1)) ++i, field = true;
            const auto handed = by_number.find(std::to_string(number));
            // `path` is ".a" for what { a } takes out of an object.
            auto call_it = [&](size_t at, size_t stop, const std::string& path) {
                const std::string& own = t_[at].text;
                size_t sign = at + 1;
                while (sign < stop && !is(sign, "=")) sign = is(sign, "{") || is(sign, "(") ? t_[sign].match + 1 : sign + 1;
                const auto usual = sign < stop ? kinds(sign + 1, stop) : std::vector<std::string>();
                for (char kind : {'e', 'k', 't'})
                    if (!std::count(usual.begin(), usual.end(), std::string(1, kind))) known_.of(kind).erase(own);
                for (auto* names : {&known_.keys, &known_.saved}) std::erase_if(*names, [&](const std::string& n) { return n.rfind(own + ".", 0) == 0; });
                if (handed == by_number.end()) return;
                for (const auto& kind : handed->second)
                    if (path.empty()) {
                        known_.of(kind[0]).insert(own + kind.substr(1));
                        if (field) known_.of(kind[0]).insert("this." + own + kind.substr(1));
                    } else if (kind.compare(1, path.size(), path) == 0 && (kind.size() == path.size() + 1 || kind[path.size() + 1] == '.')) known_.of(kind[0]).insert(own + kind.substr(path.size() + 1));
            };
            if (is(i, "...") && name(i + 1)) {  // (...keys)
                for (const auto& [n, all] : by_number)
                    if (const size_t at = static_cast<size_t>(std::atoi(n.c_str())); at >= number && at < 99)
                        for (const auto& kind : lasting(all)) keep(t_[i + 1].text, {kind[0] + ("." + std::to_string(at - number)) + kind.substr(1)});
            } else if (name(i)) call_it(i, end, "");
            else if (is(i, "[")) {
                size_t part = 0;
                for (size_t k = i + 1, close = t_[i].match; k < close; k = argument_end(k, close) + 1, ++part)
                    if (name(k)) call_it(k, argument_end(k, close), "." + std::to_string(part));
            }
            else if (is(i, "{"))
                for (size_t k = i + 1, close = t_[i].match; k < close; ++k) {
                    const size_t next = argument_end(k, close);
                    if (const size_t own = is(k + 1, ":") ? k + 2 : k; name(own) && own < next) call_it(own, next, "." + t_[k].text);
                    k = next;
                }
            i = end;
        }
    }

    static Region function_named(const std::string& name, const Region& outer) {
        Region region;
        region.function = name;
        region.ignored = outer.ignored || name.empty();
        return region;
    }

    static bool in_test(const std::string& callee) {
        const std::string first = callee.substr(0, callee.find('.'));
        const auto test = [](const std::string& w) { return one_of(w, {"it", "test", "specify", "fit", "xit", "xtest", "ftest", "bench"}); };
        return test(last_part(callee)) || (test(first) && !one_of(last_part(callee), {"describe", "suite", "extend"}));
    }

    // Where a function runs that is handed to `callee`
    static Region region_of(const std::string& callee, Region outer) {
        const std::string first = callee.substr(0, callee.find('.')), last = last_part(callee);
        if (one_of(last, {"before", "beforeAll", "beforeEach", "setup", "suiteSetup"})) {
            if (outer.when == When::now) outer.when = When::before;
        } else if (one_of(last, {"after", "afterAll", "afterEach", "teardown", "suiteTeardown", "onTestFinished"})) {
            outer.when = When::after;
        } else if (in_test(callee)) {
            outer.ignored = true;
        } else if (one_of(last, {"describe", "context", "suite", "fdescribe"}) || one_of(first, {"describe", "context", "suite", "fdescribe"})) {
            outer.nested = true;
            if (last == "skip" || last == "todo") outer.ignored = true;
        } else if (one_of(last, {"xdescribe", "xcontext", "on", "once", "setTimeout", "setInterval", "setImmediate", "nextTick", "fn", "callsFake", "mockImplementation", "mockImplementationOnce", "addEventListener", "throws", "rejects", "doesNotThrow", "expect", "mock", "doMock"})) {
            outer.ignored = true;
        } else if (!one_of(last, {"forEach", "map", "then", "Promise"})) {
            outer.unsure = true;
        }
        return outer;
    }

    // ---- the walk

    void add(const Region& r, What what, const std::string& name = "", const std::string& given = "") {
        if (r.ignored || (r.unsure && what == What::restore)) return;
        const bool some = r.nested && std::any_of(tests_.begin(), tests_.end(), [&](size_t t) { return t < r.from || t > r.to; });
        out_.steps[r.function].push_back({r.when, what, r.nested, some, name, given});
    }

    // `callee` is what the tokens are the arguments of, or null.
    void walk(size_t i, size_t to, const Region& region, const std::string* callee = nullptr) {
        size_t last = i;
        while (i < to) {
            i = std::max(i, last), last = i + 1;  // never stand still
            const Token& t = t_[i];
            if (t.kind == 's' || t.kind == 'r') {
                ++i;
                continue;
            }
            if (t.kind == '.') {
                if (is(i, "(") || is(i, "<") || is(i, "async"))
                    if (const Function f = function_at(i, to); f.body) {
                        literal(f, i, region, callee), i = f.end;
                        continue;
                    }
                if (is(i, "(") && t.match > i) {
                    if (const size_t end = cast(i); end > 0) i = zone(i, end, to, region);
                    else group(i, region), i = t.match + 1;
                    continue;
                }
                // [...set][0].TZ = 'UTC'
                if (is(i, "[") && t.match > i && is(t.match + 1, "[") && t_[t.match + 1].match == t.match + 3 && is(t.match + 4, ".") && is(t.match + 5, "TZ"))
                    if (const Kinds of = kinds(i, t.match + 4); std::count(of.begin(), of.end(), "e")) zone(i, t.match + 6, to, region);
                ++i;  // The inside of { and [ belongs to the same region.
                continue;
            }
            if (t.text == "import" && !is(i + 1, "(") && !is(i + 1, ".")) {
                i = imports(i, to, false);
                continue;
            }
            if (t.text == "export") {
                i = imports(i, to, true);
                continue;
            }
            if (t.text == "if" && is(i + 1, "(") && t_[i + 1].match + 1 < to) {
                i = condition(i, to, region);
                continue;
            }
            if (one_of(t.text, {"interface", "declare"}) && name(i + 1)) {
                while (i < to && !is(i, "{") && !is(i, ";")) ++i;
                if (i < to && is(i, "{")) i = t_[i].match + 1;
                continue;
            }
            if (t.text == "for") learn_loop(is(i + 1, "await") ? i + 2 : i + 1);
            if (t.text == "for" && is(i + 1, "(")) {
                // for (const k in process.env) delete process.env[k]
                const size_t close = t_[i + 1].match, body = is(close + 1, "{") ? close + 2 : close + 1;
                size_t at = i + 2;
                while (at < close && !is(at, "in") && !is(at, "of")) ++at;
                size_t all = is(at, "of") && is(at + 1, "Object") && is(at + 3, "keys") ? at + 5 : at + 1, gone = body + 1;
                if (at + 1 < close && (is(at, "in") || all == at + 5) && name(all) && is_env(chain(all)) && is(body, "delete") && name(gone) && chain(gone) == "process.env.[" + t_[at - 1].text + "]") add(region, What::set);
            }
            if (one_of(t.text, {"for", "while", "switch", "catch", "with", "return", "await", "new", "typeof", "void", "else", "do", "try", "finally", "const", "let", "var", "class", "extends", "static", "public", "private", "protected", "readonly", "default"}) && !is(i + 1, "=>")) {
                ++i;
                continue;
            }
            if (one_of(t.text, {"get", "set"}) && name(i + 1) && !t_[i + 1].line) {
                ++i;
                continue;
            }
            if (t.text == "delete") {
                size_t at = i + 1;
                if (name(at) && is_tz(chain(at))) add(region, What::set);  // The country is gone then.
                else if (const size_t end = expression_end(i + 1, to); is(at, "(") && end > i + 3) {  // delete map.get('env').TZ
                    const bool brackets = is(end - 1, "]") && t_[end - 1].match + 2 == end - 1;
                    const size_t last = brackets ? end - 3 : end - 2;
                    if ((t_[end - 1 - brackets].text == "TZ" || (brackets && known_.keys.count(t_[end - 2].text))) && (brackets || is(last, ".")))
                        if (const Kinds of = kinds(i + 1, last); std::count(of.begin(), of.end(), "e")) add(region, What::set);
                }
                i = at;
                continue;
            }
            if (const Function f = function_at(i, to); f.body) {
                literal(f, i, region, callee), i = f.end;
                continue;
            }
            i = names(i, to, region, callee);
        }
    }

    // Where "(process.env as any).TZ" ends, or 0
    size_t cast(size_t open) {
        const size_t close = t_[open].match;
        if (!(is(close + 1, ".") && is(close + 2, "TZ")) && !is(close + 1, "[")) return 0;
        const Kinds all = kinds(open + 1, close);
        if (!std::count(all.begin(), all.end(), "e")) return 0;
        if (is(close + 1, ".") && is(close + 2, "TZ")) return close + 3;
        return is(close + 1, "[") && t_[close + 1].match == close + 3 && (t_[close + 2].text == "TZ" || known_.keys.count(t_[close + 2].text)) ? close + 4 : 0;
    }

    // A function that is written down here
    void literal(const Function& f, size_t i, const Region& region, const std::string* callee) {
        if (i > 0 && is(i - 1, "async")) --i;
        const bool direct = callee && (is(i - 1, "(") || is(i - 1, ","));
        if (direct) {
            Region given = region_of(*callee, region);
            if (given.nested && !region.nested) given.from = f.body, given.to = f.end;
            else if (given.nested && given.when == region.when && !given.ignored && !given.unsure) given.from = f.body, given.to = f.end;
            std::string handed;
            if (is(i - 1, "(") && one_of(last_part(*callee), {"forEach", "map", "filter", "every", "some", "flatMap"})) {
                // [process.env].forEach((e) => ...)
                const size_t dot = i > 3 ? i - 3 : 0;
                Kinds list = callee->find('.') == std::string::npos ? Kinds() : whole(callee->substr(0, callee->rfind('.')));
                if (is(dot, ".") && dot > 0 && (is(dot - 1, "]") || is(dot - 1, ")"))) list = kinds(start_of(dot), dot);
                for (const auto& kind : values_of(list, "")) handed += (handed.empty() ? "0" : " 0") + kind;
                if (std::any_of(list.begin(), list.end(), [](const std::string& kind) { return kind == "t" || kind.compare(1, 5, ".@TZ") == 0; })) handed += handed.empty() ? "1k" : " 1k";
                for (const auto& kind : elements(list)) handed += (handed.empty() ? "0" : " 0") + kind;
            }
            return run(f, given, handed);
        }
        if (is(f.end, ")") && is(f.end + 1, "(") && is(i - 1, "(")) return run(f, region, given(f.end + 1));  // (() => { ... })()
        if (is(f.end, "(") && is(f.body, "{") && t_[f.body].match + 1 == f.end && f.name.empty() && i > 0 && one_of(t_[i - 1].text, {"!", "void", "await", "+", "("})) return run(f, region, given(f.end));
        if (is(f.end, ".") && is(f.end + 1, "call") && is(f.end + 2, "(")) return run(f, region, given(f.end + 2, 1));
        std::string own = f.name;
        if (i > 0 && (is(i - 1, "return") || is(i - 1, "=>"))) own = region.function.empty() ? "" : region.function + "()";
        else if (i > 0 && (is(i - 1, "=") || is(i - 1, ":"))) own = assigned_name(i - 1);
        else if (i > 0 && is(i - 1, "default")) {
            if (own.empty()) own = "default";
            else out_.names["default"] = {"", own};
        }
        run_named(f, function_named(own, region));
    }

    // ( ... ) that belongs to no call
    void group(size_t open, const Region& region) { walk(open + 1, t_[open].match, region); }

    size_t condition(size_t i, size_t to, const Region& region) {
        const size_t open = i + 1, then = t_[open].match + 1;
        walk(open + 1, t_[open].match, region);
        const Answer a = answer(open + 1, t_[open].match);
        const size_t end = std::min(statement_end(then, to), to);
        if (a != Answer::no) walk(then, end, region);
        if (!is(end, "else") || end + 1 >= to) return end;
        const size_t other = std::min(statement_end(end + 1, to), to);
        if (a != Answer::yes) walk(end + 1, other, region);
        return other;
    }

    // What a condition gives while TZ is set, on Linux or macOS
    Answer answer(size_t from, size_t to) const {
        while (is(from, "(") && t_[from].match + 1 == to) ++from, --to;
        for (const auto& [sign, first] : {std::pair<const char*, Answer>("||", Answer::yes), {"&&", Answer::no}})
            for (size_t i = from; i < to; ++i) {
                if (is(i, sign)) {
                    const Answer a = answer(from, i), b = answer(i + 1, to);
                    return a == first || b == first ? first : a == b ? a : Answer::unknown;
                }
                if (t_[i].kind == '.' && t_[i].match > i) i = t_[i].match;
            }
        auto other = [](Answer a) { return a == Answer::yes ? Answer::no : a == Answer::no ? Answer::yes : a; };
        if (is(from, "!")) return other(answer(from + 1, to));
        const bool type = is(from, "typeof");
        if (type) ++from;
        if (from >= to) return Answer::unknown;
        if (t_[from].kind == 's' && t_[from].text == "TZ" && is(from + 1, "in") && name(from + 2)) {
            size_t at = from + 2;
            return is_env(chain(at)) ? Answer::yes : Answer::unknown;
        }
        if (!name(from)) return Answer::unknown;
        const std::string what = chain(from);
        const bool ours = is_tz(what) || is_old(what);
        if (from == to) return ours ? Answer::yes : Answer::unknown;
        const bool equal = is(from, "==") || is(from, "===");
        if ((!equal && !is(from, "!=") && !is(from, "!==")) || from + 2 != to) return Answer::unknown;
        const std::string& value = t_[from + 1].text;
        if (ours && (type ? value == "undefined" : one_of(value, {"undefined", "null", ""}))) return equal ? Answer::no : Answer::yes;
        if (one_of(what, {"process.platform", "platform", "os.platform"}) && value == "win32") return equal ? Answer::no : Answer::yes;
        return Answer::unknown;
    }

    // Whether this holds the TZ from before
    bool is_old(const std::string& c) const {
        return known_.saved.count(c) > 0 || known_.saved.count(last_part(c)) > 0 || (last_part(c) == "TZ" && c.size() > 3 && known_.copies.count(last_part(c.substr(0, c.size() - 3))) > 0);
    }

    // A name, what belongs to it, and what is done with it
    size_t names(size_t i, size_t to, const Region& region, const std::string* callee) {
        const size_t from = i;
        std::string what = chain(i);
        if (is_tz(what)) return zone(from, i, to, region);
        if (what.size() > 2 && what.back() == ']' && is(i, "=") && !known_.tables.empty() && is_env(what.substr(0, what.rfind(".[")))) {
            // for (const [k, v] of Object.entries(zone)) process.env[k] = v
            for (size_t back = from, seen = 0; back > 1 && seen < 40; ++seen)
                if (name(--back) && known_.tables.count(t_[back].text) && (is(back - 1, "(") || is(back - 1, "of") || is(back - 1, "in"))) {
                    add(region, What::set);
                    break;
                }
        }
        i = behind_generic(i, to);
        // before(useUtc), and beforeEach(useUtc, 1000)
        if (callee && (is(from - 1, "(") || is(from - 1, ",")) && (i == to || is(i, ","))) {
            const Region then = region_of(*callee, region);
            if (then.when != region.when) add(then, What::call, what);
        }
        // before(useUtc.bind(null, process.env)), and before(utc(process.env)) if utc() returns a function
        if (callee && (is(from - 1, "(") || is(from - 1, ",")) && is(i, "(") && i < to && (t_[i].match + 1 == to || is(t_[i].match + 1, ","))) {
            const Region then = region_of(*callee, region);
            const bool bound = last_part(what) == "bind" && what.size() > 5;
            if (then.when != region.when) add(then, What::call, bound ? what.substr(0, what.size() - 5) : what + "()", given(i, bound));
        }
        if (i < to && t_[i].kind == 's' && !t_[i].line) ++i;  // describe.each`...`
        if (!is(i, "(") || i >= to) return i;
        // a() { ... } in a class or an object
        if (const size_t open = behind_type(t_[i].match + 1, "{"); is(open, "{") && open < to && !breaks(open) && what.find('.') == std::string::npos) {
            std::string own = what;
            if (own == "constructor")  // runs for "new Zone()"
                for (const auto& [at, name] : classes_)
                    if (at < from && from < t_[at].match) own = name;
            run_named({open, t_[open].match + 1, own, i}, function_named(own, region));
            return t_[open].match + 1;
        }
        Kinds receiver;
        const bool makes = from > 0 && is(from - 1, "new");
        called(what, i, region);
        const size_t start = i + 1;
        if (what == "require" && t_[i + 1].kind == 's' && is(t_[i].match + 1, "(")) add(region, What::call, "require:" + t_[i + 1].text, given(t_[i].match + 1));
        while (i < to && is(i, "(")) {
            const size_t before = i;
            receiver = result_at(what, i, makes && before + 1 == start, receiver);
            walk(i + 1, t_[i].match, region, &what);
            i = t_[i].match + 1;
            if (i < to && breaks(i)) break;
            if (i < to && is(i, "(") && what != "require") {  // zone(process.env)()
                add(region, What::call, what + "()", given(before));
                continue;
            }
            if (is(i, "!") && is(i + 1, ".")) ++i;
            if (is(i, "[") && t_[i].match == i + 2 && (t_[i + 1].text == "TZ" || known_.keys.count(t_[i + 1].text)) && std::count(receiver.begin(), receiver.end(), "e")) return zone(from, i + 3, to, region);
            // it.skipIf(a).each([b])('name', () => {})
            while (i + 1 < to && (is(i, ".") || is(i, "?.")) && name(i + 1)) {
                if (t_[i + 1].text == "TZ" && std::count(receiver.begin(), receiver.end(), "e")) return zone(from, i + 2, to, region);  // get().TZ = 'UTC'
                what += "." + t_[i + 1].text, i = behind_generic(i + 2, to);
                if (!is(i, "(")) receiver = inside(receiver, "." + t_[i - 1].text);
            }
            if (i < to && t_[i].kind == 's' && !t_[i].line) ++i;
            if (i >= to || !is(i, "(")) break;
            // new Zone().utc(), require('./zone').utc()
            called(what.rfind("require.", 0) == 0 ? "require:" + t_[start].text + "#" + last_part(what) : what, i, region, receiver);
        }
        return i;
    }

    // a<T>(b)
    size_t behind_generic(size_t i, size_t to) const {
        if (i >= to || !is(i, "<")) return i;
        size_t end = i + 1;
        while (end < to && end < i + 20 && !is(end, ">") && !is(end, ";") && !is(end, "(")) ++end;
        return end + 1 < to && is(end, ">") && is(end + 1, "(") ? end + 1 : i;
    }

    // process.env.TZ stands at `from`, and `i` behind it.
    size_t zone(size_t from, size_t i, size_t to, const Region& region) {
        if (!is(i, "=") && !is(i, "&&=")) return i;  // ||= and ??= keep what is there.
        // process.env.TZ || (process.env.TZ = 'UTC')
        for (size_t back = from, seen = 0; back > 0 && seen < 12; ++seen) {
            const Token& t = t_[--back];
            if (is(back, "||") || is(back, "??") || is(back, "&&")) {
                size_t start = back;
                while (start > 0 && (name(start - 1) || is(start - 1, ".") || is(start - 1, "!"))) --start;
                const Answer a = answer(start, back);
                if (a == (is(back, "&&") ? Answer::no : Answer::yes)) return expression_end(i, to);
            }
            if (t.line || is(back, ";") || is(back, "{")) break;
        }
        const size_t end = expression_end(i + 1, to);
        if (const What w = value(i + 1, end); w != What::call) add(region, w);
        return i;
    }

    // Whether this value is a new time zone, the one from before, or (call) the country
    What value(size_t from, size_t end) {
        while (is(from, "(")) ++from;
        if (from < end && name(from)) {
            size_t i = from;
            if (is_old(chain(i))) return What::restore;
            if (is(i, "(") && !quiet_)
                if (const Kinds of = kinds(from, end); std::count(of.begin(), of.end(), "o")) return What::restore;  // saved.get('TZ')
        }
        for (size_t i = from; i < end; ++i)
            if (name(i)) {
                const std::string c = chain(i);
                if (is_tz(c) && !is(i, "=")) return What::call;  // process.env.TZ || 'UTC'
                --i;
            }
        return What::set;
    }

    // ---- calls and imports

    void called(const std::string& callee, size_t open, const Region& region, const Kinds& receiver = {}) {
        const size_t first = open + 1, end = t_[open].match;
        const std::string last = last_part(callee);
        if (callee == "require" || callee == "import") {
            if (t_[first].kind == 's') add(region, What::load, t_[first].text);
        } else if (last == "stubEnv") {
            if (t_[first].text == "TZ") add(region, What::set);
        } else if (last == "unstubAllEnvs") {
            add(region, What::restore);
        } else if (one_of(callee, {"Object.assign", "Object.defineProperty", "Reflect.set"})) {
            size_t i = argument_end(first, end);
            if (const Kinds into = kinds(first, i); i >= end || !std::count(into.begin(), into.end(), "e")) return;
            ++i;
            if (callee != "Object.assign") {
                if (t_[i].text == "TZ") add(region, What::set);
            } else if (name(i) && known_.copies.count(t_[i].text)) {
                add(region, What::restore);
            } else if (name(i) && known_.tables.count(t_[i].text)) {
                add(region, What::set);
            } else if (const Kinds from = name(i) ? kinds(i, argument_end(i, end)) : Kinds(); std::count(from.begin(), from.end(), "t") || std::count(from.begin(), from.end(), "o.TZ")) {
                add(region, std::count(from.begin(), from.end(), "t") ? What::set : What::restore);
            } else {
                for (; i < end; ++i)
                    if (t_[i].text == "TZ" && is(i + 1, ":")) {
                        if (const What w = value(i + 2, expression_end(i + 2, end)); w != What::call) add(region, w);
                    } else if (is(i, "TZ") && (is(i + 1, ",") || is(i + 1, "}")) && (is(i - 1, ",") || is(i - 1, "{"))) {
                        add(region, What::set);
                    }
            }
        } else if (!one_of(last, {"describe", "it", "test", "expect", "log"})) {
            const bool call = last == "call" && callee.size() > 5;
            if (last == "apply" && callee.size() > 6) {
                // set.apply(null, [process.env]) and Reflect.apply(set, null, [process.env])
                const size_t one = argument_end(first, end), two = std::min(argument_end(std::min(one + 1, end), end), end), three = argument_end(std::min(two + 1, end), end);
                const bool reflect = callee == "Reflect.apply";
                std::string all;
                for (const auto& kind : envs_in(reflect ? kinds(two + 1, three) : kinds(one + 1, two)))
                    if (kind.size() > 2) all += (all.empty() ? "" : " ") + kind.substr(2, kind.find('.', 2) - 2) + kind[0] + kind.substr(std::min(kind.find('.', 2), kind.size()));
                size_t at = first;
                return add(region, What::call, reflect && name(first) ? chain(at) : callee.substr(0, callee.size() - 6), all);
            }
            add(region, What::call, call ? callee.substr(0, callee.size() - 5) : callee, with_this(given(open, call), callee, receiver));
        }
    }

    // import a, { b as c } from 'm'. Also what a file only hands on, as in export { a } from 'm'.
    size_t imports(size_t i, size_t to, bool exports) {
        ++i;
        if (exports && is(i, "default")) {
            if (name(i + 1) && !one_of(t_[i + 1].text, {"async", "function", "class", "new"}) && !is(i + 2, "=>") && !is(i + 2, "(")) out_.names["default"] = {"", t_[i + 1].text};
            return i;
        }
        const size_t start = i;
        const bool types = is(i, "type") && !is(i + 1, "from") && !is(i + 1, ",");
        if (types) ++i;
        std::map<std::string, std::string> own;
        bool all = false, real = false;
        for (; i < to && t_[i].kind != 's' && !is(i, "from"); ++i) {
            if (is(i, "*")) {
                all = !is(i + 1, "as"), real = true;
                if (!all) own[t_[i + 2].text] = "*", i += 2;
            } else if (is(i, "{") && t_[i].match > i) {
                const size_t end = t_[i].match;
                real = real || end == i + 1;
                for (++i; i < end; ++i) {
                    if (is(i, ",")) continue;
                    if (is(i, "type") && name(i + 1) && !is(i + 1, "as")) {
                        while (i < end && !is(i, ",")) ++i;
                        continue;
                    }
                    const std::string theirs = t_[i].text;
                    if (is(i + 1, "as")) i += 2;
                    own[t_[i].text] = theirs, real = true;
                }
            } else if (name(i) && !exports) {
                own[t_[i].text] = "default", real = true;
            } else if (!is(i, ",")) {
                return start;  // export const a = ...
            }
        }
        if (is(i, "from")) ++i;
        else if (exports) {
            // export { useUtc as setUp }
            for (const auto& [a, b] : own)
                if (a != b) out_.names[a] = {"", b};
            return i;
        }
        if (i >= to || t_[i].kind != 's') return i;
        const std::string module = t_[i].text;
        if (types || (!real && i > start)) return i + 1;
        for (const auto& [a, b] : own) out_.names[a] = {module, b};
        if (exports && all) out_.handed_on.push_back(module);
        imported_.push_back({When::now, What::load, false, false, module});
        return i + 1;
    }

    const std::vector<Token> t_;
    JsZone out_;
    std::vector<JsZone::Step> imported_;
    std::map<size_t, std::string> classes_;  // where the body of each starts
    std::vector<size_t> tests_;  // where it() and test() stand
    Known known_;
    std::map<std::string, std::vector<Function>> functions_;
    std::map<std::string, std::string> parents_;  // class a extends b
    std::set<std::string> getters_;
    std::map<std::string, std::pair<std::string, std::string>> names_;
    std::vector<std::string> handed_on_;
    Outside outside_;
    bool read_ = false, found_ = false, quiet_ = false, minified_ = false;
    size_t making_ = 0, made_ = 0;
};

JsZone read_js_zone(const std::string& code) { return JsReader(code).read(); }

// ---- several files together

JsReader& JsFiles::reader_of(const fs::path& file) {
    const auto [whole, isNew] = zones_.try_emplace(file.string());
    auto& reader = readers_[file.string()];
    if (isNew) {
        // Other files are only looked at if they could have process.env in them.
        reader = std::make_shared<JsReader>(text_of(file), [this, file](const JsReader::Asked& asked) -> Kinds {
            const fs::path other = resolve(asked.module, file);
            if (other.empty() || asking_ > 6) return {};
            const auto known = mentions_.try_emplace(other.string());
            if (known.second) {
                const std::string text = text_of(other);
                known.first->second = text.find("process") != std::string::npos || (text.size() < 10000 && text.find("export * from") != std::string::npos);
            }
            if (!known.first->second && asked.given.empty()) return {};
            ++asking_;
            Kinds out = reader_of(other).exported(asked.name, asked.given, asked.call, asked.makes);
            --asking_;
            return out;
        });
        const auto kept = reader;
        whole->second = kept->read();
        return *kept;
    }
    return *reader;
}

const JsZone& JsFiles::read(const fs::path& file, const Scope& scope) {
    JsReader& reader = reader_of(file);
    if (scope.name.empty()) return zones_[file.string()];
    const auto [part, isNew] = zones_.try_emplace(file.string() + "\n" + scope.name + "\n" + scope.given);
    if (isNew) part->second = reader.read(scope.name, scope.given);
    return part->second;
}

namespace {

// The names of modules in a file: from 'a', import 'a', import('a') and require('a'). Also some that stand in a comment.
std::vector<std::string> modules_in(const std::string& code) {
    std::vector<std::string> out;
    for (const std::string& word : {std::string("from"), std::string("import"), std::string("require")})
        for (size_t at = 0; (at = code.find(word, at)) != std::string::npos;) {
            const size_t start = at;
            at += word.size();
            if (start > 0 && in_name(code[start - 1])) continue;
            auto skip = [&] {
                while (at < code.size() && std::isspace(static_cast<unsigned char>(code[at]))) ++at;
            };
            skip();
            if (at < code.size() && code[at] == '(') ++at, skip();
            if (code.compare(at, 2, "/*") == 0) at = std::min(code.find("*/", at), code.size() - 2) + 2, skip();
            if (at >= code.size() || (code[at] != '\'' && code[at] != '"' && code[at] != '`')) continue;
            const size_t end = code.find_first_of(std::string(1, code[at]) + "\n", at + 1);
            if (end != std::string::npos && code[end] == code[at]) out.push_back(code.substr(at + 1, end - at - 1)), at = end;
        }
    return out;
}

}  // namespace

void JsFiles::look_at(const std::vector<fs::path>& files) {
    std::vector<fs::path> todo;
    for (const auto& file : files) todo.push_back(file.lexically_normal());
    std::vector<std::string> sets;
    while (!todo.empty()) {
        const fs::path file = todo.back();
        todo.pop_back();
        if (!seen_.insert(file.string()).second) {
            if (touched_.count(file.string())) sets.push_back(file.string());  // for files that are new now
            continue;
        }
        const std::string code = text_of(file);
        if (code.find("delete process.env[") != std::string::npos) sets.push_back(file.string());  // all of them
        for (size_t at = 0; (at = code.find("TZ", at)) != std::string::npos; at += 2)
            if ((at == 0 || !in_name(code[at - 1])) && (at + 2 >= code.size() || !in_name(code[at + 2]))) {
                sets.push_back(file.string());
                break;
            }
        for (const auto& module : modules_in(code))
            if (const fs::path other = resolve(module, file); !other.empty()) importers_[other.string()].push_back(file.string()), todo.push_back(other);
    }
    for (std::set<std::string> done; !sets.empty();) {
        const std::string file = sets.back();
        sets.pop_back();
        if (!done.insert(file).second) continue;
        touched_.insert(file);
        for (const auto& other : importers_[file])
            if (!done.count(other)) sets.push_back(other);
    }
}

JsEffect JsFiles::of(const fs::path& file, const std::string& function) {
    const fs::path at = file.lexically_normal();
    if (!touched_.count(at.string())) return {};
    const Function f = function.empty() ? Function{at, "", "", {}} : find({at, function, "", {}}, 0);
    return f.file.empty() ? JsEffect() : of_function(f);
}

JsEffect JsFiles::of_function(const Function& f) {
    const std::string key = f.file.string() + "\n" + f.name + "\n" + f.given + "\n" + f.scope.name + "\n" + f.scope.given;
    if (const auto known = effects_.find(key); known != effects_.end()) return known->second;
    effects_[key] = {};  // Two files can import each other, and a function can call itself.
    JsEffect e;
    Scope scope = f.scope;
    // A file that calls its functions in so many ways was made by a program.
    if (!f.given.empty() && ++ways_[f.file.string()] < 500 && read(f.file, {f.name, f.given}).steps.count(f.name)) scope = {f.name, f.given};
    const auto& all = read(f.file, scope).steps;
    const auto steps = all.find(f.name);
    if (steps == all.end()) return e;
    for (const auto& step : steps->second) {
        JsEffect inner;
        if (step.what == JsZone::What::set) inner.now = true, inner.file = f.file;
        else if (step.what == JsZone::What::restore) inner.restores = true;
        else if (step.what == JsZone::What::load) {
            if (const fs::path other = resolve(step.name, f.file); !other.empty()) inner = of(other);
        } else if (const Function other = find({f.file, step.name, step.given, scope}, 0); touched_.count(other.file.string()) || !other.given.empty() || !other.scope.given.empty()) {
            if (!other.file.empty()) inner = of_function(other);
        }

        if (inner.now || inner.hook) e.file = e.file.empty() || inner.now ? inner.file : e.file;
        if (step.when == JsZone::When::now) {
            e.now = inner.now || (e.now && !inner.restores);
            e.restores = inner.restores || (e.restores && !inner.now);
        } else if (step.when == JsZone::When::before) {
            if (inner.now) e.some = (e.some || !e.hook) && step.some, e.root_hook = e.root_hook || !step.nested;
            e.hook = inner.now || (e.hook && !inner.restores);
        } else {
            e.back = e.back || inner.restores;
            if (inner.now) (step.nested ? e.gone : e.root_gone) = true;
        }
        // Hooks that a function or another file adds
        if (inner.hook) e.some = (e.some || !e.hook) && (inner.some || step.some), e.hook = true, e.root_hook = e.root_hook || (inner.root_hook && !step.nested);
        e.back = e.back || inner.back;
        e.gone = e.gone || inner.gone || (step.nested && inner.root_gone), e.root_gone = e.root_gone || (!step.nested && inner.root_gone);
    }
    return effects_[key] = e;
}

// Where the function is that is called like this in a file or a scope of it. Without a file, nobody knows.
JsFiles::Function JsFiles::find(const Function& called, int depth) {
    const auto& [file, name, given, scope] = called;
    if (depth > 8) return {};
    if (const size_t made = name.rfind("()"); made != std::string::npos && made > 0) {
        // What a function returns, or a part of it, belongs to the scope that this call makes.
        const Function f = find({file, name.substr(0, made), given, scope}, depth + 1);
        return {f.file, made + 2 == name.size() ? f.name + "()" : last_part(name), "", f.given.empty() ? f.scope : Scope{f.name, f.given}};
    }
    if (name.rfind("require:", 0) == 0) {
        const size_t method = name.find('#');
        const fs::path other = resolve(name.substr(8, method - 8), file);
        return other.empty() ? Function() : find({other, method == std::string::npos ? "default" : name.substr(method + 1), given, {}}, depth + 1);
    }
    const std::string first = name.substr(0, name.find('.')), last = last_part(name);
    if (!scope.name.empty()) {
        const JsZone& inner = read(file, scope);
        if (const auto result = inner.results.find(name); result != inner.results.end() && result->second.first != name + "()") return find({file, result->second.first, result->second.second, scope}, depth + 1);
        if (inner.steps.count(last) && last != scope.name) return {file, last, given, scope};
    }
    const JsZone& here = read(file, {});
    if (const auto bound = here.names.find(first); bound != here.names.end()) {
        const auto& [module, theirs] = bound->second;
        if (module.empty()) return theirs == first ? Function() : find({file, theirs, given, {}}, depth + 1);
        const fs::path other = resolve(module, file);
        if (other.empty()) return {};
        return find({other, name != first ? last : theirs == "*" ? "default" : theirs, given, {}}, depth + 1);
    }
    if (const auto result = here.results.find(name); result != here.results.end() && result->second.first != name + "()") return find({file, result->second.first, result->second.second, {}}, depth + 1);
    if (const auto made = here.results.find(first); name != first && made != here.results.end() && made->second.first != first + "()") return find({file, made->second.first + "." + last, made->second.second, {}}, depth + 1);
    if (const auto made = here.instances.find(first); name != first && made != here.instances.end() && !here.steps.count(last)) return find({file, made->second + "." + last, given, {}}, depth + 1);
    if (here.steps.count(last)) return {file, last, given, {}};
    for (const auto& module : here.handed_on)
        if (const fs::path other = resolve(module, file); !other.empty())
            if (auto found = find({other, name, given, {}}, depth + 1); !found.file.empty()) return found;
    return {};
}

std::string JsFiles::text_of(const fs::path& file) {
    std::error_code ec;
    if (!fs::is_regular_file(file, ec) || fs::file_size(file, ec) > (4u << 20)) return {};
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

namespace {

// ./a stands for a.js, a.ts or a/index.js, and in TypeScript ./a.js for a.ts.
fs::path code_at(const fs::path& path) {
    std::error_code ec;
    const std::string end = path.extension().string();
    const bool code = one_of(end, {".js", ".ts", ".mjs", ".cjs", ".mts", ".cts", ".jsx", ".tsx"});
    if (code && fs::is_regular_file(path, ec)) return path.lexically_normal();
    for (const char* ending : {".ts", ".js", ".tsx", ".jsx", ".mts", ".mjs", ".cts", ".cjs"})
        if (const fs::path file = path.string() + ending; fs::is_regular_file(file, ec)) return file.lexically_normal();
    if (code && end.find('j') != std::string::npos)
        for (const std::string& ending : {std::string(end).replace(end.find('j'), 1, "t"), std::string(".tsx")})
            if (const fs::path file = path.string().substr(0, path.string().size() - end.size()) + ending; fs::is_regular_file(file, ec)) return file.lexically_normal();
    if (fs::is_directory(path, ec))
        for (const char* index : {"index.ts", "index.js", "index.tsx", "index.jsx", "index.mts", "index.mjs", "index.cts", "index.cjs"})
            if (fs::is_regular_file(path / index, ec)) return (path / index).lexically_normal();
    return {};
}

// The keys of an object such as "paths" with the texts that belong to each
std::vector<std::pair<std::string, std::vector<std::string>>> table(const std::string& json, const char* key) {
    std::vector<std::pair<std::string, std::vector<std::string>>> out;
    const auto t = tokens_of(json);
    for (size_t i = 0; i + 2 < t.size(); ++i) {
        if (t[i].kind != 's' || t[i].text != key || t[i + 1].text != ":" || t[i + 2].text != "{" || t[i + 2].match < i) continue;
        int depth = 0;
        for (size_t k = i + 3; k < t[i + 2].match; ++k) {
            if (t[k].kind == '.') depth += one_of(t[k].text, {"{", "["}) ? 1 : one_of(t[k].text, {"}", "]"}) ? -1 : 0;
            else if (t[k].kind == 's' && depth == 0 && t[k + 1].text == ":") out.push_back({t[k].text, {}});
            else if (t[k].kind == 's' && t[k + 1].text != ":" && !out.empty()) out.back().second.push_back(t[k].text);
        }
        break;
    }
    return out;
}

std::string text_at(const std::string& json, const char* key) {
    const auto t = tokens_of(json);
    for (size_t i = 0; i + 2 < t.size(); ++i)
        if (t[i].kind == 's' && t[i].text == key && t[i + 1].text == ":" && t[i + 2].kind == 's') return t[i + 2].text;
    return {};
}

}  // namespace

fs::path JsFiles::resolve(const std::string& module, const fs::path& from) {
    if (module.empty() || module.rfind("node:", 0) == 0) return {};
    std::error_code ec;
    fs::path dir = folder_of(from);
    const bool relative = module[0] == '.' || module[0] == '/';
    if (!relative) {
        // All folders below the same package.json or tsconfig.json find the same.
        const auto [scope, unknown] = scopes_.try_emplace(dir.string());
        if (unknown) {
            fs::path up = dir;
            while (up != folder_of(up) && !fs::exists(up / "package.json", ec) && !fs::exists(up / "tsconfig.json", ec) && !fs::exists(up / "jsconfig.json", ec) && !fs::exists(up / "node_modules", ec)) up = folder_of(up);
            scope->second = up;
        }
        dir = scope->second;
    }
    const auto [at, isNew] = found_.try_emplace(dir.string() + "\n" + module);
    if (isNew) at->second = relative ? code_at(dir / module) : resolve_package(module, dir);
    return at->second;
}

// A name that is no path: from tsconfig.json, or another package of the same workspace
fs::path JsFiles::resolve_package(const std::string& module, const fs::path& dir) {
    fs::path out;

    const auto fitting = [&](const std::string& pattern, const std::vector<std::string>& targets, const fs::path& base) {
        const size_t star = pattern.find('*');
        if (star == std::string::npos ? module != pattern : module.size() + 1 < pattern.size() || module.rfind(pattern.substr(0, star), 0) != 0) return fs::path();
        for (std::string target : targets) {
            if (const size_t s = target.find('*'); s != std::string::npos && star != std::string::npos) target.replace(s, 1, module.substr(star, module.size() + 1 - pattern.size()));
            if (const fs::path file = code_at(base / target); !file.empty()) return file;
        }
        return fs::path();
    };
    std::error_code ec;
    const size_t slash = module.find('/', module[0] == '@' ? module.find('/') + 1 : 0);
    const std::string package = module.substr(0, slash), rest = slash == std::string::npos ? "" : module.substr(slash + 1);
    bool own = false;  // whether the package.json closest to the file was there already
    for (fs::path up = dir;; up = folder_of(up)) {
        // "paths" of tsconfig.json, also of the one it extends
        for (const char* name : {"tsconfig.json", "jsconfig.json"}) {
            fs::path config = up / name;
            for (int depth = 0; depth < 4 && fs::is_regular_file(config, ec); ++depth) {
                const auto [known, unread] = configs_.try_emplace(config.string());
                if (unread) {
                    const std::string text = text_of(config);
                    known->second.paths = table(text, "paths"), known->second.base = text_at(text, "baseUrl"), known->second.extends = text_at(text, "extends");
                }
                const Config& c = known->second;
                for (const auto& [pattern, targets] : c.paths)
                    if (fs::path file = fitting(pattern, targets, folder_of(config) / c.base); !file.empty()) return out = file;
                if (!c.base.empty())
                    if (fs::path file = code_at(folder_of(config) / c.base / module); !file.empty()) return out = file;
                if (c.extends.empty() || c.extends[0] != '.') break;
                config = folder_of(config) / c.extends;
                if (config.extension() != ".json") config += ".json";
            }
        }
        if (!own && fs::is_regular_file(up / "package.json", ec)) {
            own = true;
            if (module[0] == '#')
                for (const auto& [pattern, targets] : table(text_of(up / "package.json"), "imports"))
                    if (fs::path file = fitting(pattern, targets, up); !file.empty()) return out = file;
            // The usual short names that a configuration of Vite gives to folders
            if (const size_t cut = module.find('/'); cut != std::string::npos && one_of(module.substr(0, cut), {"@", "~", "#", "src", "test", "tests"}))
                for (const fs::path& file : {code_at(up / "src" / module.substr(cut + 1)), code_at(up / module.substr(cut + 1)), code_at(up / module)})
                    if (!file.empty()) return out = file;
        }
        // Another package of the same workspace, which is a link
        if (const fs::path linked = up / "node_modules" / package; fs::is_symlink(linked, ec)) {
            const fs::path real = fs::canonical(linked, ec);
            if (ec || real.string().find("node_modules") != std::string::npos) return out;
            const std::string text = text_of(real / "package.json");
            if (rest.empty()) {
                for (const char* key : {"source", "module", "main"})
                    if (const std::string main = text_at(text, key); !main.empty())
                        if (fs::path file = code_at(real / main); !file.empty()) return out = file;
            } else if (fs::path file = code_at(real / rest); !file.empty()) return out = file;
            for (const auto& [pattern, targets] : table(text, "exports"))
                if (fs::path file; pattern.rfind(rest.empty() ? "." : "./" + rest, 0) == 0 && pattern.size() == (rest.empty() ? 1 : rest.size() + 2))
                    for (const auto& target : targets)
                        if (file = code_at(real / target); !file.empty()) return out = file;
            return out = code_at(rest.empty() ? real / "src" : real / "src" / rest);
        }
        if (up == folder_of(up) || fs::exists(up / ".git", ec)) break;
    }
    return out;
}

}  // namespace rse
