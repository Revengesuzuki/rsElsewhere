// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "nox_sessions.hpp"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <utility>

namespace rse {
namespace {

using Words = std::vector<std::string>;
const std::string kUnknown(1, '\1');

bool in_name(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

std::string trimmed(const std::string& s) {
    const size_t from = s.find_first_not_of(" \t\r\n");
    return from == std::string::npos ? "" : s.substr(from, s.find_last_not_of(" \t\r\n") + 1 - from);
}

// Where the text in quotes ends that starts at `i`, or `i` if there is none
size_t behind_quotes(const std::string& s, size_t i) {
    if (s[i] != '"' && s[i] != '\'') return i;
    const std::string sign = s.compare(i, 3, std::string(3, s[i])) == 0 ? std::string(3, s[i]) : std::string(1, s[i]);
    for (size_t at = i + sign.size(); at < s.size(); ++at) {
        if (s[at] == '\\') ++at;
        else if (s.compare(at, sign.size(), sign) == 0) return at + sign.size();
    }
    return s.size();
}

// The first place of `what` that is in no brackets and no quotes. A word has to stand alone.
size_t find_top(const std::string& s, const std::string& what, size_t from = 0) {
    int depth = 0;
    for (size_t i = from; i < s.size(); ++i) {
        if (depth == 0 && s.compare(i, what.size(), what) == 0) return i;
        if (const size_t end = behind_quotes(s, i); end > i) {
            i = end - 1;
            continue;
        }
        if (s[i] == '(' || s[i] == '[' || s[i] == '{') ++depth;
        if (s[i] == ')' || s[i] == ']' || s[i] == '}') --depth;
    }
    return std::string::npos;
}

Words split_top(const std::string& s, const std::string& sign) {
    Words out;
    size_t from = 0;
    for (size_t at; (at = find_top(s, sign, from)) != std::string::npos; from = at + sign.size()) out.push_back(trimmed(s.substr(from, at - from)));
    if (const std::string last = trimmed(s.substr(from)); !last.empty()) out.push_back(last);
    return out;
}

// Where the bracket at `open` closes
size_t closing(const std::string& s, size_t open) {
    int depth = 0;
    for (size_t i = open; i < s.size(); ++i) {
        if (const size_t end = behind_quotes(s, i); end > i) {
            i = end - 1;
            continue;
        }
        depth += s[i] == '(' || s[i] == '[' || s[i] == '{' ? 1 : s[i] == ')' || s[i] == ']' || s[i] == '}' ? -1 : 0;
        if (depth == 0) return i;
    }
    return std::string::npos;
}

struct Line {
    size_t indent;
    std::string text;
};

// One line for each statement, without comments
std::vector<Line> statements(const std::string& code) {
    std::vector<Line> out;
    std::string now;
    int depth = 0;
    size_t indent = 0;
    bool fresh = true;
    auto end = [&] {
        if (const std::string t = trimmed(now); !t.empty()) out.push_back({indent, t});
        now.clear(), indent = 0, fresh = true;
    };
    for (size_t i = 0; i < code.size(); ++i) {
        const char c = code[i];
        if (fresh && (c == ' ' || c == '\t')) {
            indent += c == '\t' ? 8 : 1;
            continue;
        }
        if (c != '\n') fresh = false;
        if (const size_t behind = behind_quotes(code, i); behind > i) {
            now += code.substr(i, behind - i), i = behind - 1;
        } else if (c == '#') {
            while (i + 1 < code.size() && code[i + 1] != '\n') ++i;
        } else if (c == '\\' && i + 1 < code.size() && code[i + 1] == '\n') {
            ++i, now += ' ';
        } else if (c == '\n') {
            if (depth > 0) now += ' ';
            else end();
        } else {
            depth += c == '(' || c == '[' || c == '{' ? 1 : (c == ')' || c == ']' || c == '}') && depth > 0 ? -1 : 0;
            now += c;
        }
    }
    end();
    return out;
}

struct Value {
    bool list = false;
    Words items;  // the text is the only item
    bool unknown() const { return !list && items.size() == 1 && items[0] == kUnknown; }
    std::string text() const { return items.empty() ? "" : items[0]; }
    bool operator==(const Value& o) const { return list == o.list && items == o.items; }
};
enum class Answer { no, yes, perhaps };
using Names = std::map<std::string, Value>;

struct Function {
    std::string name, decorators, called;  // `called`: the name of the session
    Words arguments;
    size_t from = 0, to = 0;
    bool session = false, seen = false;
};

class Sessions {
public:
    Sessions(const std::string& code, std::string folder, Words given) : lines_(statements(code)), folder_(std::move(folder)), given_(std::move(given)) {}

    std::vector<NoxCommand> run(const std::function<bool(const std::string&, const std::string&)>& starts) {
        static const std::regex named(R"re(\bname\s*=\s*['"]([^'"]+)['"])re");
        std::string decorators;
        for (size_t i = 0; i < lines_.size(); ++i) {
            const std::string& t = lines_[i].text;
            if (lines_[i].indent > 0) continue;
            if (t[0] == '@') {
                decorators += t + "\n";
                continue;
            }
            if (t.rfind("def ", 0) == 0) {
                const size_t open = t.find('('), close = open == std::string::npos ? open : closing(t, open);
                if (close == std::string::npos) continue;
                Function f;
                f.name = f.called = trimmed(t.substr(4, open - 4)), f.decorators = decorators;
                f.arguments = split_top(t.substr(open + 1, close - open - 1), ",");
                f.session = decorators.find("session") != std::string::npos;
                if (std::smatch m; std::regex_search(decorators, m, named)) f.called = m[1].str();
                f.from = i + 1, f.to = block_end(i);
                functions_.push_back(f);
                i = f.to - 1;
            } else if (find_top(t, "=") != std::string::npos) {
                Names none;
                statement(t, none, "");
                for (auto& [name, value] : none) globals_[name] = value;
            }
            decorators.clear();
        }
        for (size_t f = 0; f < functions_.size(); ++f)
            if (functions_[f].session && starts(functions_[f].called, functions_[f].decorators)) session(f, given_);
        for (size_t f = 0; f < functions_.size(); ++f)  // Nobody knows who calls them.
            if (!functions_[f].session && !functions_[f].seen) call(f, {}, true);
        return std::move(out_);
    }

private:
    size_t block_end(size_t i) const {
        size_t end = i + 1;
        while (end < lines_.size() && lines_[end].indent > lines_[i].indent) ++end;
        return end;
    }

    // A session once for each value of @nox.parametrize
    void session(size_t f, const Words& given) {
        if (depth_ > 8) return;
        const Words before = std::exchange(posargs_, given);
        std::vector<Names> ways(1);
        for (const auto& line : split_top(functions_[f].decorators, "\n")) {
            const size_t open = line.find("parametrize(");
            if (open == std::string::npos) continue;
            const size_t close = closing(line, open + 11);
            if (close == std::string::npos) continue;
            const Words parts = split_top(line.substr(open + 12, close - open - 12), ",");
            if (parts.size() < 2) continue;
            Names none;
            const Words names = split_top(value(parts[0], none).text(), ",");
            const std::string inside = parts[1].size() > 1 && (parts[1][0] == '[' || parts[1][0] == '(') ? parts[1].substr(1, parts[1].size() - 2) : "";
            Words values = split_top(inside, ",");
            if (values.empty()) {
                const Value all = value(parts[1], none);
                for (const auto& item : all.items) values.push_back(item == kUnknown ? "" : "'" + item + "'");
            }
            std::vector<Names> next;
            for (const auto& way : ways)
                for (std::string v : values) {
                    if (next.size() > 40) break;
                    if (v.rfind("nox.param(", 0) == 0) v = "(" + v.substr(10);
                    const Value one = value(v, none);
                    Names more = way;
                    for (size_t n = 0; n < names.size(); ++n) more[names[n]] = names.size() == 1 && one.list && !one.items.empty() && v[0] == '(' ? Value{false, {one.items[0]}} : names.size() == 1 ? one : one.list && n < one.items.size() ? Value{false, {one.items[n]}} : Value{false, {kUnknown}};
                    next.push_back(more);
                }
            if (!next.empty()) ways = next;
        }
        for (auto& way : ways) {
            const std::string folder = std::exchange(at_, "");
            call(f, std::move(way), true);
            at_ = folder;
        }
        posargs_ = before;
    }

    void call(size_t f, Names names, bool unknown) {
        functions_[f].seen = true;
        if (depth_ > 8 || ++steps_ > 20000) return;
        std::string session;
        for (size_t i = 0; i < functions_[f].arguments.size(); ++i) {
            const std::string& a = functions_[f].arguments[i];
            const size_t stars = a.find_first_not_of('*'), end = std::min(a.find_first_of(":= ", stars), a.size());
            if (stars == std::string::npos) continue;
            const std::string name = a.substr(stars, end - stars);
            if (session.empty() && (i == 0 || a.find("Session") != std::string::npos) && !names.count(name)) session = name;
            else if (!names.count(name)) {
                const size_t usual = find_top(a, "=");
                names[name] = usual != std::string::npos ? value(a.substr(usual + 1), globals_) : unknown ? Value{stars == 1, {kUnknown}} : Value{stars == 1, stars == 1 ? Words() : Words{kUnknown}};
            }
        }
        ++depth_;
        block(functions_[f].from, functions_[f].to, names, session);
        --depth_;
    }

    static Value either(const Value& a, const Value& b) {
        if (a == b) return a;
        return {a.list || b.list, {kUnknown}};
    }

    // False if it always returns
    bool block(size_t from, size_t to, Names& names, const std::string& session) {
        for (size_t i = from; i < to; ++i) {
            if (++steps_ > 20000) return false;
            const std::string& t = lines_[i].text;
            const size_t end = std::min(block_end(i), to);
            const size_t colon = find_top(t, ":");
            auto body = [&](Names& with) {
                const std::string own = colon == std::string::npos ? "" : trimmed(t.substr(colon + 1));
                return own.empty() ? block(i + 1, end, with, session) : statement(own, with, session);
            };
            const auto starts = [&](const char* word) { return t.rfind(word, 0) == 0 && !in_name(t[std::string(word).size()]); };
            if (starts("if") || starts("elif")) {
                const Answer a = truth(t.substr(starts("if") ? 2 : 4, colon - (starts("if") ? 2 : 4)), names);
                const bool other = end < to && lines_[end].indent == lines_[i].indent && (lines_[end].text.rfind("else", 0) == 0 || lines_[end].text.rfind("elif", 0) == 0);
                size_t behind = end;
                while (behind < to && lines_[behind].indent == lines_[i].indent && (lines_[behind].text.rfind("else", 0) == 0 || lines_[behind].text.rfind("elif", 0) == 0)) behind = std::min(block_end(behind), to);
                Names with = names, without = names;
                const std::string folder = at_;
                const bool goes = a != Answer::no && body(with);
                const std::string then = std::exchange(at_, a == Answer::yes ? at_ : folder);
                bool other_goes = a != Answer::yes;
                if (other_goes && other) {
                    // "elif" is an "if" of its own here.
                    const std::string& next = lines_[end].text;
                    if (next.rfind("elif", 0) == 0) other_goes = block(end, behind, without, session);
                    else if (const std::string own = trimmed(next.substr(std::min(next.size(), next.find(':') + 1))); !own.empty()) other_goes = statement(own, without, session);
                    else other_goes = block(end + 1, behind, without, session);
                }
                if (!goes && !other_goes) return false;
                if (goes && other_goes) {
                    for (const auto& [name, v] : without) {
                        const auto is = with.find(name);
                        names[name] = is == with.end() ? v : either(is->second, v);
                    }
                    for (const auto& [name, v] : with) names.try_emplace(name, v);
                } else names = goes ? with : without;
                if (goes && !other_goes) at_ = then;
                i = behind - 1;
            } else if (starts("for")) {
                const size_t in = find_top(t, " in ");
                if (in == std::string::npos) continue;
                const Words own = split_top(t.substr(4, in - 4), ",");
                const Value all = value(t.substr(in + 4, colon - in - 4), names);
                const Words items = all.list ? all.items : Words{kUnknown};
                for (size_t n = 0; n < items.size() && n < 50; ++n) {
                    for (const auto& name : own) names[name] = {false, {own.size() == 1 ? items[n] : kUnknown}};
                    body(names);
                }
                i = end - 1;
            } else if (starts("with") || starts("try") || starts("except") || starts("finally") || starts("else") || starts("while")) {
                const std::string folder = at_;
                if (starts("with")) calls(t.substr(4, colon - 4), names, session);
                const bool goes = body(names);
                if (starts("with")) at_ = folder;
                if (!goes && starts("with")) return false;
                i = end - 1;
            } else if (starts("def") || starts("class") || t[0] == '@') {
                i = end - 1;
            } else if (!statement(t, names, session)) return false;
        }
        return true;
    }

    // False if it returns
    bool statement(const std::string& t, Names& names, const std::string& session) {
        calls(t, names, session);
        if (t.rfind("return", 0) == 0 && (t.size() == 6 || !in_name(t[6]))) return false;
        if (t.rfind("raise ", 0) == 0 || (!session.empty() && (t.rfind(session + ".error(", 0) == 0 || t.rfind(session + ".skip(", 0) == 0))) return false;
        static const std::regex assigned(R"re(^([A-Za-z_]\w*)\s*(?::[^=]{1,200})?(\+?=)(?!=)\s*)re"), changed(R"re(^([A-Za-z_]\w*)\.(append|extend|insert)\()re");
        const std::string front = t.substr(0, 400);
        std::smatch m;
        if (std::regex_search(front, m, assigned)) {
            const Value v = value(t.substr(static_cast<size_t>(m.length())), names);
            names[m[1].str()] = m[2] == "=" ? v : plus(get(m[1].str(), names), v);
        } else if (std::regex_search(front, m, changed)) {
            const size_t open = static_cast<size_t>(m.length()) - 1, close = closing(t, open);
            if (close == std::string::npos) return true;
            const std::string how = m[2].str(), arguments = t.substr(open + 1, close - open - 1);
            const Words parts = split_top(arguments, ",");
            Value now = get(m[1].str(), names);
            now.list = true;
            if (how == "insert") now.items.insert(now.items.begin(), parts.size() > 1 ? value(parts[1], names).text() : kUnknown);
            else now = plus(now, how == "append" ? Value{true, {value(arguments, names).text()}} : value(arguments, names));
            names[m[1].str()] = now;
        }
        return true;
    }

    // session.run(...) and functions of the file, wherever they stand in a statement
    void calls(const std::string& t, Names& names, const std::string& session) {
        for (size_t i = 0; i < t.size(); ++i) {
            if (const size_t end = behind_quotes(t, i); end > i) {
                i = end - 1;
                continue;
            }
            if (!in_name(t[i]) || (i > 0 && (in_name(t[i - 1]) || t[i - 1] == '.'))) continue;
            size_t end = i;
            while (end < t.size() && (in_name(t[end]) || t[end] == '.')) ++end;
            const std::string what = t.substr(i, end - i);
            i = end - 1;
            if (end >= t.size() || t[end] != '(') continue;
            const size_t close = closing(t, end);
            if (close == std::string::npos) return;
            const Words arguments = split_top(t.substr(end + 1, close - end - 1), ",");
            const std::string last = !session.empty() && what.rfind(session + ".", 0) == 0 ? what.substr(session.size() + 1) : "";
            if (last == "run" || last == "run_always" || last == "run_install") {
                out_.push_back({handed(arguments, names).first.items, at_});
            } else if (last == "chdir" || last == "cd") {
                if (const std::string to = arguments.empty() ? "" : value(arguments[0], names).text(); !to.empty()) at_ = to[0] == '/' || at_.empty() ? to : at_ + "/" + to;
            } else if (last == "notify" && !arguments.empty()) {
                const std::string name = value(arguments[0], names).text();
                Words given = given_;
                for (size_t a = 1; a < arguments.size(); ++a) given = value(arguments[a].rfind("posargs", 0) == 0 ? arguments[a].substr(arguments[a].find('=') + 1) : arguments[a], names).items;
                if (asked_.insert(name + "\n" + (given.empty() ? "" : given[0]) + std::to_string(given.size())).second)
                    for (size_t f = 0; f < functions_.size(); ++f)
                        if (functions_[f].session && (functions_[f].called == name || name.rfind(functions_[f].called + "-", 0) == 0 || name.rfind(functions_[f].called + "(", 0) == 0 || name == kUnknown)) session_in(f, given);
            } else if (const auto f = std::find_if(functions_.begin(), functions_.end(), [&](const Function& g) { return g.name == what; }); f != functions_.end()) {
                const auto [given, by_name] = handed(arguments, names);
                Names own = by_name;
                bool stars = false;
                size_t number = 0;
                for (size_t a = 0; a < f->arguments.size(); ++a) {
                    const std::string& argument = f->arguments[a];
                    const std::string name = argument.substr(0, std::min(argument.find_first_of(":= "), argument.size()));
                    if (name.rfind("**", 0) == 0 || name == "*") continue;
                    if (name[0] == '*') {
                        own[name.substr(1)] = {true, Words(given.items.begin() + static_cast<long>(std::min(number, given.items.size())), given.items.end())};
                        stars = true;
                    } else if (!stars && number < arguments.size() && number < given.items.size()) {
                        const std::string& written = arguments[number];
                        if (written != session && written[0] != '*' && !by_name.count(name)) own[name] = value(written, names);
                        else if (written != session && written[0] == '*') own[name] = {false, {given.items[number]}};
                        ++number;
                    }
                }
                call(static_cast<size_t>(f - functions_.begin()), own, false);
            }
        }
    }

    void session_in(size_t f, const Words& given) {
        ++depth_;
        session(f, given);
        --depth_;
    }

    // The arguments of a call: "a", *b and c=d
    std::pair<Value, Names> handed(const Words& arguments, const Names& names) {
        std::pair<Value, Names> out;
        out.first.list = true;
        static const std::regex named(R"re(^([A-Za-z_]\w*)\s*=(?!=))re");
        for (const auto& a : arguments) {
            std::smatch m;
            const std::string front = a.substr(0, 200);
            if (a.rfind("**", 0) == 0) continue;
            if (std::regex_search(front, m, named)) out.second[m[1].str()] = value(a.substr(static_cast<size_t>(m.length())), names);
            else if (a[0] == '*') out.first = plus(out.first, value(a.substr(1), names));
            else out.first.items.push_back(value(a, names).text());
        }
        return out;
    }

    static Value plus(const Value& a, const Value& b) {
        if (a.list || b.list) {
            Value out{true, a.items};
            out.items.insert(out.items.end(), b.items.begin(), b.items.end());
            if (out.items.size() > 2000) out.items.resize(2000);
            return out;
        }
        return {false, {(a.text() + b.text()).substr(0, 5000)}};
    }

    Value get(const std::string& name, const Names& names) const {
        if (const auto is = names.find(name); is != names.end()) return is->second;
        if (const auto is = globals_.find(name); is != globals_.end()) return is->second;
        return {false, {kUnknown}};
    }

    Answer truth(std::string e, const Names& names) {
        e = trimmed(e);
        const auto other = [](Answer a) { return a == Answer::yes ? Answer::no : a == Answer::no ? Answer::yes : a; };
        while (e.size() > 1 && e[0] == '(' && closing(e, 0) == e.size() - 1) e = trimmed(e.substr(1, e.size() - 2));
        for (const auto& [sign, first] : {std::pair<std::string, Answer>(" or ", Answer::yes), {" and ", Answer::no}})
            if (const size_t at = find_top(e, sign); at != std::string::npos) {
                const Answer a = truth(e.substr(0, at), names), b = truth(e.substr(at + sign.size()), names);
                return a == first || b == first ? first : a == b ? a : Answer::perhaps;
            }
        if (e.rfind("not ", 0) == 0) return other(truth(e.substr(4), names));
        static const std::regex length(R"re(^len\((.*)\)(?:\s*(?:>\s*0|>=\s*1|!=\s*0))?$)re"), empty(R"re(^len\((.*)\)\s*(?:==\s*0|<\s*1)$)re");
        std::smatch m;
        if (e.size() < 500 && std::regex_match(e, m, length)) return truth(m[1].str(), names);
        if (e.size() < 500 && std::regex_match(e, m, empty)) return other(truth(m[1].str(), names));
        for (const std::string sign : {" == ", " != ", " not in ", " in "})
            if (const size_t at = find_top(e, sign); at != std::string::npos) {
                const Value a = value(e.substr(0, at), names), b = value(e.substr(at + sign.size()), names);
                if (a.unknown() || b.unknown() || std::count(b.items.begin(), b.items.end(), kUnknown) || a.text().find('\1') != std::string::npos) return Answer::perhaps;
                const bool is = sign.find("in") == std::string::npos ? a == b : b.list ? std::count(b.items.begin(), b.items.end(), a.text()) > 0 : b.text().find(a.text()) != std::string::npos;
                return is == (sign == " == " || sign == " in ") ? Answer::yes : Answer::no;
            }
        for (const std::string sign : {"<", ">", " is "})
            if (find_top(e, sign) != std::string::npos) return Answer::perhaps;
        if (e == "True") return Answer::yes;
        const Value v = value(e, names);
        if (v.unknown() || (!v.list && v.text().find('\1') != std::string::npos)) return Answer::perhaps;
        return (v.list ? v.items.empty() : v.text().empty()) ? Answer::no : Answer::yes;
    }

    // One text in quotes at `i`, which goes behind it
    std::string quoted(const std::string& e, size_t& i, const Names& names) {
        bool raw = false, filled = false;
        for (; i < e.size() && e[i] != '"' && e[i] != '\''; ++i) raw |= e[i] == 'r' || e[i] == 'R', filled |= e[i] == 'f' || e[i] == 'F';
        const size_t end = behind_quotes(e, i), sign = e.compare(i, 3, std::string(3, e[i])) == 0 && end >= i + 6 ? 3 : 1;
        std::string out;
        for (size_t at = i + sign; at + sign < end; ++at) {
            if (e[at] == '\\' && !raw && at + 1 < end) out += e[++at] == 'n' ? '\n' : e[at];
            else if (filled && e[at] == '{' && at + 1 < end && e[at + 1] != '{') {
                const size_t close = closing(e, at);
                if (close == std::string::npos || close > end) break;
                const std::string inside = e.substr(at + 1, close - at - 1);
                const size_t shape = std::min(find_top(inside, "!"), find_top(inside, ":"));
                const Value v = value(inside.substr(0, shape), names);
                out += v.list ? kUnknown : v.text();
                at = close;
            } else {
                out += e[at];
                if (filled && (e[at] == '{' || e[at] == '}')) ++at;
            }
        }
        i = end;
        return out;
    }

    static bool is_quote(const std::string& e, size_t i) {
        size_t at = i;
        while (at < e.size() && at < i + 2 && std::string("rbfuRBFU").find(e[at]) != std::string::npos) ++at;
        return at < e.size() && (e[at] == '"' || e[at] == '\'');
    }

    Value value(std::string e, const Names& names) {
        const Value nothing{false, {kUnknown}};
        e = trimmed(e);
        if (e.empty() || ++steps_ > 20000 || deep_ > 40) return nothing;
        struct Deep {
            int& n;
            explicit Deep(int& of) : n(of) { ++n; }
            ~Deep() { --n; }
        } deep(deep_);
        if (const size_t then = find_top(e, " if "); then != std::string::npos)
            if (const size_t other = find_top(e, " else ", then + 4); other != std::string::npos) {
                const Answer a = truth(e.substr(then + 4, other - then - 4), names);
                if (a != Answer::perhaps) return value(a == Answer::yes ? e.substr(0, then) : e.substr(other + 6), names);
                return either(value(e.substr(0, then), names), value(e.substr(other + 6), names));
            }
        for (const std::string sign : {" or ", " and "})
            if (const size_t at = find_top(e, sign); at != std::string::npos) {
                const std::string left = e.substr(0, at), right = e.substr(at + sign.size());
                const Answer a = truth(left, names);
                if (a == Answer::perhaps) return either(value(left, names), value(right, names));
                return value((a == Answer::yes) == (sign == " or ") ? left : right, names);
            }
        if (const Words parts = split_top(e, "+"); parts.size() > 1) {
            Value out = value(parts[0], names);
            for (size_t i = 1; i < parts.size() && i < 50; ++i) out = plus(out, value(parts[i], names));
            return out;
        }
        if (const Words parts = split_top(e, " / "); parts.size() > 1) {
            std::string out;
            for (const auto& p : parts) {
                const std::string one = value(p, names).text();
                out = out.empty() || (!one.empty() && one[0] == '/') ? one : out + "/" + one;
            }
            return {false, {out}};
        }
        if (find_top(e, " % ") != std::string::npos) return nothing;
        if (is_quote(e, 0)) {
            std::string out;
            size_t i = 0;
            while (i < e.size() && is_quote(e, i)) {
                out += quoted(e, i, names);
                while (i < e.size() && e[i] == ' ') ++i;
            }
            if (i >= e.size()) return {false, {out}};
        }
        if ((e[0] == '[' || e[0] == '(') && closing(e, 0) == e.size() - 1) {
            const std::string inside = trimmed(e.substr(1, e.size() - 2));
            if (find_top(inside, " for ") != std::string::npos) return {true, {kUnknown}};
            if (e[0] == '(' && !inside.empty() && find_top(inside, ",") == std::string::npos) return value(inside, names);
            return handed(split_top(inside, ","), names).first;
        }
        if (e.back() == ')' || e.back() == ']') return called(e, names);
        if (e == "None" || e == "False") return {true, {}};
        if (e.size() > 8 && e.compare(e.size() - 8, 8, ".posargs") == 0) return {true, posargs_};
        if (e == "__file__") return {false, {folder_ + "/noxfile.py"}};
        if (e.size() > 7 && e.compare(e.size() - 7, 7, ".parent") == 0) {
            const std::string of = value(e.substr(0, e.size() - 7), names).text();
            return of.find('/') == std::string::npos ? nothing : Value{false, {of.substr(0, of.rfind('/'))}};
        }
        if (std::all_of(e.begin(), e.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); })) return {false, {e}};
        return std::all_of(e.begin(), e.end(), in_name) ? get(e, names) : nothing;
    }

    // a[0], a[1:], list(a), "a b".split()
    Value called(const std::string& e, const Names& names) {
        const Value nothing{false, {kUnknown}};
        size_t open = std::string::npos;
        for (size_t i = 0; i < e.size(); ++i) {
            if (const size_t end = behind_quotes(e, i); end > i) {
                i = end - 1;
                continue;
            }
            if (e[i] != '(' && e[i] != '[' && e[i] != '{') continue;
            const size_t close = closing(e, i);
            if (close == std::string::npos) return nothing;
            if (close == e.size() - 1) open = i;
            i = close;
        }
        if (open == std::string::npos || open == 0) return nothing;
        const std::string head = trimmed(e.substr(0, open)), inside = trimmed(e.substr(open + 1, e.size() - open - 2));
        if (e[open] == '[') {
            const Value of = value(head, names);
            static const std::regex number(R"re(^(\d{1,4})?(:)?$)re");
            std::smatch m;
            if (!of.list || std::count(of.items.begin(), of.items.end(), kUnknown) || inside.empty() || !std::regex_match(inside, m, number)) return nothing;
            const size_t from = m[1].matched ? static_cast<size_t>(std::atoi(m[1].str().c_str())) : 0;
            if (m[2].matched) return {true, Words(of.items.begin() + static_cast<long>(std::min(from, of.items.size())), of.items.end())};
            return from < of.items.size() ? Value{false, {of.items[from]}} : nothing;
        }
        const Words arguments = split_top(inside, ",");
        const size_t dot = head.rfind('.');
        const std::string last = dot == std::string::npos ? head : head.substr(dot + 1), of = dot == std::string::npos ? "" : head.substr(0, dot);
        auto parts = [](const std::string& text) {
            Value out{true, {}};
            std::string word;
            for (const char c : text + " ")
                if (c != ' ' && c != '\n' && c != '\t') word += c;
                else if (!word.empty()) out.items.push_back(std::exchange(word, ""));
            return out;
        };
        if (last == "environ" || head == "os.environ.get" || head == "environ.get" || head == "os.getenv" || head == "getenv") {
            if (arguments.empty()) return nothing;
            const char* is = std::getenv(value(arguments[0], names).text().c_str());
            return is ? Value{false, {is}} : arguments.size() > 1 ? value(arguments[1], names) : Value{true, {}};
        }
        if (head == "shlex.split" && !arguments.empty()) return parts(value(arguments[0], names).text());
        if (head == "os.path.join") {
            std::string out;
            for (const auto& item : handed(arguments, names).first.items) out = out.empty() || item[0] == '/' ? item : out + "/" + item;
            return {false, {out}};
        }
        if (head == "list" || head == "tuple" || head == "sorted" || head == "str" || last == "Path" || head == "os.fspath" || last == "dirname") {
            if (arguments.empty()) return {true, {}};
            const Value v = value(arguments[0], names);
            if (last != "dirname") return v;
            return v.text().find('/') == std::string::npos ? nothing : Value{false, {v.text().substr(0, v.text().rfind('/'))}};
        }
        if (of.empty()) return nothing;
        if (last == "split" && arguments.empty()) return parts(value(of, names).text());
        if (last == "join" && arguments.size() == 1) {
            const Value all = value(arguments[0], names);
            const std::string sign = value(of, names).text();
            std::string out;
            for (const auto& item : all.items) out += (out.empty() ? "" : sign) + item;
            return all.list ? Value{false, {out}} : nothing;
        }
        if (last == "copy" || last == "resolve" || last == "absolute" || last == "as_posix" || last == "strip") return value(of, names);
        return nothing;
    }

    const std::vector<Line> lines_;
    const std::string folder_;
    const Words given_;
    Words posargs_;
    std::string at_;
    std::vector<Function> functions_;
    Names globals_;
    std::set<std::string> asked_;
    std::vector<NoxCommand> out_;
    size_t steps_ = 0;
    int depth_ = 0, deep_ = 0;
};

}  // namespace

std::vector<NoxCommand> nox_commands(const std::string& code, const std::string& folder, const std::vector<std::string>& given, const std::function<bool(const std::string&, const std::string&)>& starts) {
    if (code.size() > 500000) return {};
    return Sessions(code, folder, given).run(starts);
}

}  // namespace rse
