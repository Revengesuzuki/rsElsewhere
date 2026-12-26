// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "js_zone.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <set>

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

class Reader {
public:
    explicit Reader(const std::string& code) : t_(tokens_of(code)) {}

    JsZone read() {
        learn_names();
        for (size_t i = 0; i < t_.size(); ++i)
            if (size_t end = i; name(i) && (i == 0 || !is(i - 1, ".")) && in_test(chain(end)) && is(end, "(")) tests_.push_back(i);
        for (size_t i = 0; i + 1 < t_.size(); ++i)
            if (is(i, "class") && name(i + 1)) {
                size_t open = i + 2;
                while (open < t_.size() && open < i + 60 && !is(open, "{")) ++open;
                if (is(open, "{")) classes_[open] = t_[i + 1].text;
            }
        walk(0, t_.size(), {});
        // An import runs before everything else, wherever it stands.
        auto& steps = out_.steps[""];
        steps.insert(steps.begin(), imported_.begin(), imported_.end());
        return std::move(out_);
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
            if (next > i && name(next) && (may || is(next - 1, "."))) {
                out += "." + t_[next].text, i = next + 1;
            } else if (is(next, "[") && t_[next].match == next + 2 && (t_[next + 1].kind == 's' || (name(next + 1) && is_env(out)))) {
                const Token& key = t_[next + 1];
                out += "." + (key.kind == 's' ? key.text : keys_.count(key.text) ? "TZ" : "[" + key.text + "]"), i = next + 3;
            } else return out;
        }
    }

    bool is_env(const std::string& c) const { return c == "process.env" || c == "globalThis.process.env" || c == "global.process.env" || envs_.count(c) > 0; }
    bool is_tz(const std::string& c) const { return c.size() > 3 && c.compare(c.size() - 3, 3, ".TZ") == 0 && is_env(c.substr(0, c.size() - 3)); }

    // Names for process.env, and names that keep the TZ or the whole environment from before
    void learn_names() {
        for (size_t i = 0; i < t_.size(); ++i) {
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
                    (process ? envs_ : saved_).insert(own);
                }
            }
            if (!is(i, "=") || i == 0) continue;
            const std::string own = assigned_name(i);
            if (const size_t from = is(i + 1, "await") ? i + 2 : i + 1; (is(from, "require") || is(from, "import")) && is(from + 1, "(") && from + 2 < t_.size() && t_[from + 2].kind == 's') {
                // const { a: b } = require('m'), const c = require('m').d
                const std::string& module = t_[from + 2].text;
                const size_t close = t_[from + 1].match;
                if (!own.empty()) out_.names[own] = {module, is(close + 1, ".") && name(close + 2) ? t_[close + 2].text : is(from, "import") ? "*" : "default"};
                else if (is(i - 1, "}"))
                    for (size_t k = t_[i - 1].match + 1; k < i - 1; ++k) {
                        const std::string theirs = t_[k].text;
                        if (is(k + 1, ":")) k += 2;
                        if (name(k)) out_.names[t_[k].text] = {module, theirs};
                        while (k < i - 1 && !is(k, ",")) ++k;
                    }
            }
            if (own.empty() || i + 1 >= t_.size()) continue;
            if (is(i + 1, "{"))  // const zone = { TZ: 'UTC' }
                for (size_t k = i + 2; k < t_[i + 1].match; k = std::max(k, t_[k].match) + 1)
                    if (t_[k].text == "TZ" && is(k + 1, ":") && value(k + 2, expression_end(k + 2, t_[i + 1].match)) == What::set) tables_.insert(own);
            if (t_[i + 1].kind == 's' && t_[i + 1].text == "TZ") keys_.insert(own);
            size_t from = i + 1;
            const bool copies = is(from, "{") && is(from + 1, "...");
            if (copies) from += 2;
            else if (is(from, "Object") && is(from + 2, "assign") && is(from + 3, "(") && is(from + 4, "{") && t_[from + 4].match == from + 5) from += 7;
            else if (is(from, "structuredClone")) from += 2;
            if (!name(from)) continue;
            if (size_t end = from; from == i + 1 && !one_of(chain(end), {"require", "import", "function", "async", "new"}) && is(end, "(")) out_.results[own] = chain(from);
            const bool copy = from > i + 1;
            const std::string value = chain(from);
            if (is_tz(value)) saved_.insert(own);
            else if (is_env(value) && copy) copies_.insert(own);
            else if (is_env(value) && !is(from, "(") && !is(from, "[")) envs_.insert(own);
        }
    }

    // The name in front of a = or :, also of "const a: () => void ="
    std::string assigned_name(size_t sign) const {
        if (sign == 0) return {};
        size_t i = sign - 1;
        for (size_t back = i, seen = 0; is(sign, "=") && seen < 40; --back, ++seen) {
            if (is(back, ";") || is(back, "{") || is(back, "}")) break;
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
        std::string name;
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
            if (is(open, "{")) f.body = open, f.end = t_[open].match + 1;
            return f;
        }
        size_t arrow = i + 1;
        if (is(i, "<"))  // <T>(a: T) => ...
            while (i < to && !is(i, "(")) ++i;
        if (is(i, "(") && t_[i].match > i) arrow = behind_type(t_[i].match + 1, "=>");
        else if (!name(i)) return f;
        if (!is(arrow, "=>") || arrow + 1 >= to) return f;
        f.body = arrow + 1;
        f.end = is(f.body, "{") ? t_[f.body].match + 1 : expression_end(f.body, to);
        return f;
    }

    void run(const Function& f, const Region& region) {
        if (is(f.body, "{")) walk(f.body + 1, t_[f.body].match, region);
        else walk(f.body, f.end, region);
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

    void add(const Region& r, What what, const std::string& name = "") {
        if (r.ignored || (r.unsure && what == What::restore)) return;
        const bool some = r.nested && std::any_of(tests_.begin(), tests_.end(), [&](size_t t) { return t < r.from || t > r.to; });
        out_.steps[r.function].push_back({r.when, what, r.nested, some, name});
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
                    group(i, region), i = t.match + 1;
                    continue;
                }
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
            if (one_of(t.text, {"for", "while", "switch", "catch", "with", "return", "await", "new", "typeof", "void", "else", "do", "try", "finally", "const", "let", "var", "class", "extends", "static", "public", "private", "protected", "readonly", "get", "set", "default"}) && !is(i + 1, "=>")) {
                ++i;
                continue;
            }
            if (t.text == "delete") {
                size_t at = i + 1;
                if (name(at) && is_tz(chain(at))) add(region, What::set);  // The country is gone then.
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

    // A function that is written down here
    void literal(const Function& f, size_t i, const Region& region, const std::string* callee) {
        if (i > 0 && is(i - 1, "async")) --i;
        const bool direct = callee && (is(i - 1, "(") || is(i - 1, ","));
        if (direct) {
            Region given = region_of(*callee, region);
            if (given.nested && !region.nested) given.from = f.body, given.to = f.end;
            else if (given.nested && given.when == region.when && !given.ignored && !given.unsure) given.from = f.body, given.to = f.end;
            return run(f, given);
        }
        if (is(f.end, ")") && is(f.end + 1, "(") && is(i - 1, "(")) return run(f, region);  // (() => { ... })()
        if (is(f.end, "(") && is(f.body, "{") && t_[f.body].match + 1 == f.end && f.name.empty() && i > 0 && one_of(t_[i - 1].text, {"!", "void", "await", "+"})) return run(f, region);
        if (is(f.end, ".") && is(f.end + 1, "call")) return run(f, region);
        std::string own = f.name;
        if (i > 0 && is(i - 1, "return")) own = region.function + "()";
        else if (i > 0 && (is(i - 1, "=") || is(i - 1, ":"))) own = assigned_name(i - 1);
        else if (i > 0 && is(i - 1, "default")) {
            if (own.empty()) own = "default";
            else out_.names["default"] = {"", own};
        }
        run(f, function_named(own, region));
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
        return saved_.count(c) > 0 || saved_.count(last_part(c)) > 0 || (last_part(c) == "TZ" && c.size() > 3 && copies_.count(last_part(c.substr(0, c.size() - 3))) > 0);
    }

    // A name, what belongs to it, and what is done with it
    size_t names(size_t i, size_t to, const Region& region, const std::string* callee) {
        const size_t from = i;
        std::string what = chain(i);
        if (is_tz(what)) return zone(from, i, to, region);
        if (what.size() > 2 && what.back() == ']' && is(i, "=") && !tables_.empty() && is_env(what.substr(0, what.rfind(".[")))) {
            // for (const [k, v] of Object.entries(zone)) process.env[k] = v
            for (size_t back = from, seen = 0; back > 1 && seen < 40; ++seen)
                if (name(--back) && tables_.count(t_[back].text) && (is(back - 1, "(") || is(back - 1, "of") || is(back - 1, "in"))) {
                    add(region, What::set);
                    break;
                }
        }
        i = behind_generic(i, to);
        // before(useUtc), and beforeEach(useUtc, 1000)
        if (callee && (is(from - 1, "(") || is(from - 1, ",")) && (i == to || is(i, ","))) {
            const Region given = region_of(*callee, region);
            if (given.when != region.when) add(given, What::call, what);
        }
        if (i < to && t_[i].kind == 's' && !t_[i].line) ++i;  // describe.each`...`
        if (!is(i, "(") || i >= to) return i;
        // a() { ... } in a class or an object
        if (const size_t open = behind_type(t_[i].match + 1, "{"); is(open, "{") && open < to && !breaks(open) && what.find('.') == std::string::npos) {
            std::string own = what;
            if (own == "constructor")  // runs for "new Zone()"
                for (const auto& [at, name] : classes_)
                    if (at < from && from < t_[at].match) own = name;
            walk(open + 1, t_[open].match, function_named(own, region));
            return t_[open].match + 1;
        }
        called(what, i, region);
        const size_t start = i + 1;
        if (what == "require" && t_[i + 1].kind == 's' && is(t_[i].match + 1, "(")) add(region, What::call, "require:" + t_[i + 1].text);
        while (i < to && is(i, "(")) {
            walk(i + 1, t_[i].match, region, &what);
            i = t_[i].match + 1;
            if (i < to && breaks(i)) break;
            // it.skipIf(a).each([b])('name', () => {})
            while (i + 1 < to && (is(i, ".") || is(i, "?.")) && name(i + 1)) what += "." + t_[i + 1].text, i = behind_generic(i + 2, to);
            if (i < to && t_[i].kind == 's' && !t_[i].line) ++i;
            if (i >= to || !is(i, "(")) break;
            // new Zone().utc(), require('./zone').utc()
            called(what.rfind("require.", 0) == 0 ? "require:" + t_[start].text + "#" + last_part(what) : what, i, region);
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
    What value(size_t from, size_t end) const {
        while (is(from, "(")) ++from;
        if (from < end && name(from)) {
            size_t i = from;
            if (is_old(chain(i))) return What::restore;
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

    void called(const std::string& callee, size_t open, const Region& region) {
        const size_t first = open + 1, end = t_[open].match;
        const std::string last = last_part(callee);
        if (callee == "require" || callee == "import") {
            if (t_[first].kind == 's') add(region, What::load, t_[first].text);
        } else if (last == "stubEnv") {
            if (t_[first].text == "TZ") add(region, What::set);
        } else if (last == "unstubAllEnvs") {
            add(region, What::restore);
        } else if (one_of(callee, {"Object.assign", "Object.defineProperty", "Reflect.set"})) {
            size_t i = first;
            if (!name(i) || !is_env(chain(i)) || !is(i, ",")) return;
            ++i;
            if (callee != "Object.assign") {
                if (t_[i].text == "TZ") add(region, What::set);
            } else if (name(i) && copies_.count(t_[i].text)) {
                add(region, What::restore);
            } else if (name(i) && tables_.count(t_[i].text)) {
                add(region, What::set);
            } else {
                for (; i < end; ++i)
                    if (t_[i].text == "TZ" && is(i + 1, ":")) {
                        if (const What w = value(i + 2, expression_end(i + 2, end)); w != What::call) add(region, w);
                    } else if (is(i, "TZ") && (is(i + 1, ",") || is(i + 1, "}")) && (is(i - 1, ",") || is(i - 1, "{"))) {
                        add(region, What::set);
                    }
            }
        } else if (!one_of(last, {"describe", "it", "test", "expect", "log"})) {
            add(region, What::call, callee);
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
    std::set<std::string> envs_, saved_, copies_, keys_, tables_;
};

}  // namespace

JsZone read_js_zone(const std::string& code) { return Reader(code).read(); }

// ---- several files together

const JsZone& JsFiles::read(const fs::path& file) {
    const auto [at, isNew] = zones_.try_emplace(file.string());
    if (isNew) at->second = read_js_zone(text_of(file));
    return at->second;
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
        if (code.find("TZ") != std::string::npos && code.find("nv") != std::string::npos) sets.push_back(file.string());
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

JsEffect JsFiles::of(const fs::path& file) {
    const fs::path at = file.lexically_normal();
    if (!touched_.count(at.string())) return {};
    return of_function(at, "");
}

JsEffect JsFiles::of_function(const fs::path& file, const std::string& name) {
    const std::string key = file.string() + "\n" + name;
    if (const auto known = effects_.find(key); known != effects_.end()) return known->second;
    effects_[key] = {};  // Two files can import each other, and a function can call itself.
    JsEffect e;
    const auto& all = read(file).steps;
    const auto steps = all.find(name);
    if (steps == all.end()) return e;
    for (const auto& step : steps->second) {
        JsEffect inner;
        if (step.what == JsZone::What::set) inner.now = true, inner.file = file;
        else if (step.what == JsZone::What::restore) inner.restores = true;
        else if (step.what == JsZone::What::load) {
            if (const fs::path other = resolve(step.name, file); !other.empty()) inner = of(other);
        } else if (const auto [other, function] = find(file, step.name, 0); touched_.count(other.string())) inner = of_function(other, function);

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

// The file and the name of a function that is called as `name` in this one
std::pair<fs::path, std::string> JsFiles::find(const fs::path& file, const std::string& name, int depth) {
    if (depth > 8) return {};
    if (name.rfind("require:", 0) == 0) {
        const size_t method = name.find('#');
        const fs::path other = resolve(name.substr(8, method - 8), file);
        return other.empty() ? std::pair<fs::path, std::string>() : find(other, method == std::string::npos ? "default" : name.substr(method + 1), depth + 1);
    }
    const JsZone& here = read(file);
    const std::string first = name.substr(0, name.find('.')), last = last_part(name);
    if (const auto bound = here.names.find(first); bound != here.names.end()) {
        const auto& [module, theirs] = bound->second;
        if (module.empty()) return theirs == first ? std::pair<fs::path, std::string>() : find(file, theirs, depth + 1);
        const fs::path other = resolve(module, file);
        if (other.empty()) return {};
        return find(other, name != first ? last : theirs == "*" ? "default" : theirs, depth + 1);
    }
    if (const auto result = here.results.find(name); result != here.results.end() && result->second != name) {
        auto [other, function] = find(file, result->second, depth + 1);
        return {other, function + "()"};
    }
    if (here.steps.count(last)) return {file, last};
    for (const auto& module : here.handed_on)
        if (const fs::path other = resolve(module, file); !other.empty())
            if (auto found = find(other, name, depth + 1); !found.first.empty()) return found;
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
            if (fs::path file = path; fs::is_regular_file(file.replace_extension(ending), ec)) return file.lexically_normal();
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
    fs::path dir = from.parent_path();
    const bool relative = module[0] == '.' || module[0] == '/';
    if (!relative) {
        // All folders below the same package.json or tsconfig.json find the same.
        const auto [scope, unknown] = scopes_.try_emplace(dir.string());
        if (unknown) {
            fs::path up = dir;
            while (up != up.parent_path() && !fs::exists(up / "package.json", ec) && !fs::exists(up / "tsconfig.json", ec) && !fs::exists(up / "jsconfig.json", ec) && !fs::exists(up / "node_modules", ec)) up = up.parent_path();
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
    for (fs::path up = dir;; up = up.parent_path()) {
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
                    if (fs::path file = fitting(pattern, targets, config.parent_path() / c.base); !file.empty()) return out = file;
                if (!c.base.empty())
                    if (fs::path file = code_at(config.parent_path() / c.base / module); !file.empty()) return out = file;
                if (c.extends.empty() || c.extends[0] != '.') break;
                config = config.parent_path() / c.extends;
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
        if (up == up.parent_path() || fs::exists(up / ".git", ec)) break;
    }
    return out;
}

}  // namespace rse
