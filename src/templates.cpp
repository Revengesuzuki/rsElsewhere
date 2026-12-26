// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "templates.hpp"

#include <algorithm>
#include <cctype>
#include <map>

#include "task_tools.hpp"

namespace rse {
namespace {

constexpr size_t kMost = 200000;

Json truth_value(bool is) {
    Json out = json_text(is ? "true" : "false");
    out.null = !is;
    return out;
}
Json number(long n) {
    Json out = json_text(std::to_string(n));
    out.null = n == 0;
    return out;
}
Json list_of(const Words& all) {
    Json out;
    out.null = false;
    for (const auto& one : all) out.inside.push_back({"", json_text(one)});
    return out;
}
bool unknown(const Json& j) { return j.text.find('\1') != std::string::npos; }
// Nothing if nobody knows
std::optional<bool> holds(const Json& j) {
    if (unknown(j) && j.text.find_first_not_of('\1') == std::string::npos) return std::nullopt;
    return !j.null && (!j.text.empty() || !j.inside.empty());
}
std::string shown(const Json& j) {
    if (j.inside.empty()) return j.text;
    std::string out = "[";
    for (const auto& [name, one] : j.inside) out += (out.size() > 1 ? " " : "") + (name.empty() ? "" : name + ":") + shown(one);
    return out + "]";
}
bool in_name(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

std::string replaced(std::string s, const std::string& what, const std::string& with) {
    for (size_t at = 0; !what.empty() && s.size() < kMost && (at = s.find(what, at)) != std::string::npos; at += with.size()) s.replace(at, what.size(), with);
    return s;
}
Words split_at(const std::string& s, const std::string& sign) {
    Words out;
    size_t at = 0;
    for (size_t next; !sign.empty() && (next = s.find(sign, at)) != std::string::npos; at = next + sign.size()) out.push_back(s.substr(at, next - at));
    out.push_back(s.substr(at));
    return out;
}
std::string glued(const Json& list, const std::string& sign) {
    if (list.inside.empty()) return list.text;
    std::string out;
    for (size_t i = 0; i < list.inside.size(); ++i) out += (i ? sign : "") + shown(list.inside[i].second);
    return out;
}
std::string cased(std::string s, bool upper) {
    std::transform(s.begin(), s.end(), s.begin(), [&](unsigned char c) { return static_cast<char>(upper ? std::toupper(c) : std::tolower(c)); });
    return s;
}

// What both languages have. `a` is as Go writes it, with the value that a pipe gives at the end.
std::optional<Json> common(const std::string& name, const std::vector<Json>& a) {
    auto text = [&](size_t n) { return n < a.size() ? shown(a[n]) : ""; };
    if (a.empty()) return std::nullopt;
    const std::string last = shown(a.back());
    if (name == "default" || name == "coalesce") {
        if (name == "default" && a.size() == 2) {
            const auto is = holds(a[1]);
            return !is ? json_text(kUnknown) : *is ? a[1] : a[0];
        }
        for (const auto& one : a)
            if (const auto is = holds(one); !is || *is) return one;
        return a.back();
    }
    if (std::any_of(a.begin(), a.end(), unknown)) return json_text(kUnknown);
    if (name == "lower" || name == "upper") return json_text(cased(last, name == "upper"));
    if (name == "trim") return json_text(trimmed(last));
    if (name == "replace" && a.size() == 3) return json_text(replaced(text(2), text(0), text(1)));
    if (name == "trimPrefix") return json_text(last.rfind(text(0), 0) == 0 ? last.substr(text(0).size()) : last);
    if (name == "trimSuffix") return json_text(last.size() >= text(0).size() && last.compare(last.size() - text(0).size(), std::string::npos, text(0)) == 0 ? last.substr(0, last.size() - text(0).size()) : last);
    if (name == "join") return json_text(glued(a.back(), a.size() > 1 ? text(0) : ""));
    if (name == "quote") return json_text("\"" + last + "\"");
    if (name == "squote") return json_text("'" + last + "'");
    if (name == "length" || name == "len") return number(static_cast<long>(a.back().inside.empty() ? last.size() : a.back().inside.size()));
    if ((name == "first" || name == "last") && !a.back().inside.empty()) return name == "first" ? a.back().inside.front().second : a.back().inside.back().second;
    if (name == "base" || name == "basename" || name == "osBase") return json_text(fs::path(last).filename().string());
    if (name == "dir" || name == "dirname" || name == "osDir") {
        const size_t slash = last.find_last_of('/');
        return json_text(slash == std::string::npos ? "." : slash == 0 ? "/" : last.substr(0, slash));
    }
    if (name == "contains") return truth_value(last.find(text(0)) != std::string::npos);
    if (name == "toString" || name == "string" || name == "as_str") return json_text(last);
    return std::nullopt;
}

// ---- Go

class Go {
public:
    Go(const std::string& text, const TemplateNames& names) : names_(names), text_(text) {
        for (size_t i = 0; i < text.size();) {
            const size_t open = text.find("{{", i);
            if (open == std::string::npos) {
                parts_.push_back({false, text.substr(i)});
                break;
            }
            std::string before = text.substr(i, open - i);
            size_t from = open + 2, end = from;
            char quote = 0;
            for (; end < text.size() && (quote || text.compare(end, 2, "}}") != 0); ++end) {
                if (quote) {
                    if (text[end] == '\\' && quote == '"') ++end;
                    else if (text[end] == quote) quote = 0;
                } else if (text[end] == '"' || text[end] == '`') quote = text[end];
            }
            end = std::min(end, text.size());
            std::string code = text.substr(from, end - from);
            if (code.size() > 1 && code[0] == '-' && std::isspace(static_cast<unsigned char>(code[1]))) before.erase(before.find_last_not_of(" \t\r\n") + 1), code.erase(0, 1);
            i = std::min(end + 2, text.size());
            if (code.size() > 1 && code.back() == '-' && std::isspace(static_cast<unsigned char>(code[code.size() - 2]))) code.pop_back(), i = std::min(text.find_first_not_of(" \t\r\n", i), text.size());
            parts_.push_back({false, before});
            parts_.push_back({true, trimmed(code)});
        }
    }

    std::string all() {
        std::string out;
        run(0, parts_.size(), out, 0);
        return out;
    }
    Json value(const std::string& code) {
        size_t i = 0;
        return pipeline(code, i, 0);
    }

private:
    struct Part {
        bool code;
        std::string text;
    };
    static bool starts(const std::string& s, const std::string& word) { return s.rfind(word, 0) == 0 && (s.size() == word.size() || !in_name(s[word.size()])); }

    // The "else" or "end" that belongs to the block that starts before `i`
    size_t next(size_t i, size_t to) const {
        int depth = 0;
        for (; i < to; ++i) {
            if (!parts_[i].code) continue;
            const std::string& t = parts_[i].text;
            if (starts(t, "if") || starts(t, "range") || starts(t, "with") || starts(t, "define") || starts(t, "block")) ++depth;
            else if (starts(t, "end") && depth-- == 0) return i;
            else if (starts(t, "else") && depth == 0) return i;
        }
        return to;
    }
    size_t end_of(size_t i, size_t to) const {
        while ((i = next(i, to)) < to && !starts(parts_[i].text, "end")) ++i;
        return i;
    }

    void run(size_t from, size_t to, std::string& out, int depth) {
        if (depth > 40) return;
        for (size_t i = from; i < to && out.size() < kMost && ++steps_ < 100000; ++i) {
            const std::string& t = parts_[i].text;
            if (!parts_[i].code) {
                out += t;
                continue;
            }
            if (t.empty() || t.compare(0, 2, "/*") == 0) continue;
            if (starts(t, "if") || starts(t, "with")) {
                const size_t end = end_of(i + 1, to);
                const bool with = t[0] == 'w';
                std::string condition = t.substr(with ? 4 : 2);
                for (size_t at = i;;) {
                    const size_t other = next(at + 1, to);
                    const Json is = declared(condition);
                    auto yes = holds(is);
                    if (!yes) yes = names_.pick(text_ + std::to_string(at));
                    if (*yes) {
                        const Json before = dot_;
                        const bool set = dotted_;
                        if (with) dot_ = is, dotted_ = true;
                        run(at + 1, other, out, depth + 1);
                        dot_ = before, dotted_ = set;
                        break;
                    }
                    if (other >= end) break;
                    const std::string rest = trimmed(parts_[other].text.substr(4));
                    if (rest.empty()) {
                        run(other + 1, end, out, depth + 1);
                        break;
                    }
                    condition = rest.substr(std::min(rest.find_first_of(" \t("), rest.size()));
                    at = other;
                }
                i = end;
            } else if (starts(t, "range")) {
                const size_t end = end_of(i + 1, to), other = next(i + 1, to);
                std::string what = trimmed(t.substr(5));
                Words variables;
                if (const size_t set = what.find(":="); set != std::string::npos && what[0] == '$') {
                    for (const auto& v : split_at(what.substr(0, set), ",")) variables.push_back(trimmed(v));
                    what = what.substr(set + 2);
                }
                Json all = value(what);
                if (all.inside.empty() && unknown(all)) all = list_of({kUnknown});
                const Json before = dot_;
                const bool set = dotted_;
                size_t n = 0;
                for (const auto& [name, one] : all.inside) {
                    if (n >= 1000) break;
                    dot_ = one, dotted_ = true;
                    if (!variables.empty()) own_[variables.back()] = one;
                    if (variables.size() > 1) own_[variables[0]] = name.empty() ? number(static_cast<long>(n)) : json_text(name);
                    run(i + 1, other, out, depth + 1);
                    ++n;
                }
                dot_ = before, dotted_ = set;
                if (n == 0 && other < end) run(other + 1, end, out, depth + 1);
                i = end;
            } else if (starts(t, "define") || starts(t, "block")) i = end_of(i + 1, to);
            else if (starts(t, "template")) out += kUnknown;
            else if (const size_t set = t.find('='); t[0] == '$' && set != std::string::npos && t.find_first_of("\"`(|") > set) declared(t);
            else out += shown(value(t));
        }
    }

    // "$a := .B", or only the value
    Json declared(const std::string& text) {
        const std::string t = trimmed(text);
        const size_t set = t.find('=');
        if (t.empty() || t[0] != '$' || set == std::string::npos || t.find_first_of("\"`(| ") < set - (set > 0 && t[set - 1] == ':') - 1) return value(t);
        const std::string name = trimmed(t.substr(0, set - (t[set - 1] == ':')));
        return own_[name] = value(t.substr(set + 1));
    }

    static void space(const std::string& s, size_t& i) {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    }

    Json pipeline(const std::string& s, size_t& i, int depth) {
        std::optional<Json> piped;
        while (i <= s.size() && depth < 40 && ++steps_ < 100000) {
            std::vector<Json> all;
            std::string function;
            for (space(s, i); i < s.size() && s[i] != '|' && s[i] != ')'; space(s, i)) {
                if (all.empty() && function.empty() && std::isalpha(static_cast<unsigned char>(s[i]))) {
                    const std::string name = word(s, i);
                    if (name == "true" || name == "false") all.push_back(truth_value(name == "true"));
                    else if (name == "nil") all.emplace_back();
                    else function = name;
                } else all.push_back(operand(s, i, depth));
            }
            if (piped) all.push_back(*piped);
            piped = function.empty() ? (all.empty() ? Json() : all[0]) : call(function, all);
            if (i >= s.size() || s[i] != '|') break;
            ++i;
        }
        return piped.value_or(Json());
    }
    static std::string word(const std::string& s, size_t& i) {
        const size_t from = i;
        while (i < s.size() && in_name(s[i])) ++i;
        return s.substr(from, i - from);
    }

    Json operand(const std::string& s, size_t& i, int depth) {
        Json is;
        if (s[i] == '(') {
            ++i;
            is = pipeline(s, i, depth + 1);
            if (i < s.size()) ++i;
        } else if (s[i] == '"' || s[i] == '`') {
            const char quote = s[i++];
            std::string text;
            for (; i < s.size() && s[i] != quote; ++i) {
                if (s[i] == '\\' && quote == '"' && i + 1 < s.size()) text += s[++i] == 'n' ? '\n' : s[i] == 't' ? '\t' : s[i];
                else text += s[i];
            }
            i = std::min(i + 1, s.size());
            return json_text(text);
        } else if (s[i] == '$') {
            const size_t from = i++;
            word(s, i);
            const std::string name = s.substr(from, i - from);
            if (name == "$") return top(s, i);
            is = own_[name];
        } else if (s[i] == '.') {
            if (!dotted_) return top(s, i);
            is = dot_;
            if (i + 1 >= s.size() || !in_name(s[i + 1])) return ++i, is;
        } else if (std::isdigit(static_cast<unsigned char>(s[i])) || s[i] == '-') {
            const size_t from = i++;
            while (i < s.size() && (in_name(s[i]) || s[i] == '.')) ++i;
            is = json_text(s.substr(from, i - from));
            is.null = is.text == "0";
            return is;
        } else {
            const std::string name = word(s, i);
            if (name.empty()) return ++i, Json();
            return name == "true" || name == "false" ? truth_value(name == "true") : call(name, {});
        }
        return fields(s, i, is);
    }
    Json fields(const std::string& s, size_t& i, Json is) {
        while (i + 1 < s.size() && s[i] == '.' && in_name(s[i + 1])) {
            ++i;
            const std::string name = word(s, i);
            is = unknown(is) ? json_text(kUnknown) : Json(is[name]);
        }
        return is;
    }
    // .NAME from outside
    Json top(const std::string& s, size_t& i) {
        if (i + 1 >= s.size() || s[i] != '.' || !in_name(s[i + 1])) return i = std::min(i + 1, s.size()), json_text(kUnknown);
        ++i;
        const std::string name = word(s, i);
        return fields(s, i, names_.variable(name).value_or(Json()));
    }

    Json call(const std::string& name, const std::vector<Json>& a) {
        Arguments named;
        for (const auto& one : a) named.emplace_back("", one);
        if (const auto is = names_.function(name, named)) return *is;
        const auto each = [&](auto&& fits) { return std::any_of(a.begin(), a.end(), fits); };
        const bool open = each(unknown);
        if (name == "and" || name == "or") {
            for (const auto& one : a) {
                const auto is = holds(one);
                if (!is) return json_text(kUnknown);
                if (*is == (name == "or")) return one;
            }
            return a.empty() ? Json() : a.back();
        }
        if (name == "not" && a.size() == 1) {
            const auto is = holds(a[0]);
            return is ? truth_value(!*is) : json_text(kUnknown);
        }
        if (name == "empty" && a.size() == 1) {
            const auto is = holds(a[0]);
            return is ? truth_value(!*is) : json_text(kUnknown);
        }
        if (name == "ternary" && a.size() == 3) {
            const auto is = holds(a[2]);
            return is ? (*is ? a[0] : a[1]) : json_text(kUnknown);
        }
        if (name == "list" || name == "tuple") {
            Json out;
            out.null = false;
            for (const auto& one : a) out.inside.push_back({"", one});
            return out;
        }
        if (name == "dict") {
            Json out;
            out.null = false;
            for (size_t n = 0; n + 1 < a.size(); n += 2) out.inside.push_back({shown(a[n]), a[n + 1]});
            return out;
        }
        if ((name == "index" || name == "get") && !a.empty()) {
            Json is = a[0];
            for (size_t n = 1; n < a.size(); ++n) {
                const std::string key = shown(a[n]);
                if (unknown(is) || unknown(a[n])) return json_text(kUnknown);
                if (is_list(is)) {
                    const size_t at = static_cast<size_t>(std::strtoul(key.c_str(), nullptr, 10));
                    is = at < is.inside.size() ? Json(is.inside[at].second) : Json();
                } else is = Json(is[key]);
            }
            return is;
        }
        if (name == "hasKey" && a.size() == 2) return truth_value(std::any_of(a[0].inside.begin(), a[0].inside.end(), [&](const JsonEntry& e) { return e.first == shown(a[1]); }));
        if (const auto is = common(name, a)) return *is;
        if (open) return json_text(kUnknown);
        auto text = [&](size_t n) { return n < a.size() ? shown(a[n]) : ""; };
        if (name == "eq") {
            for (size_t n = 1; n < a.size(); ++n)
                if (text(0) == text(n)) return truth_value(true);
            return truth_value(false);
        }
        if (name == "ne") return truth_value(text(0) != text(1));
        if (name == "lt" || name == "le" || name == "gt" || name == "ge") {
            const double x = std::strtod(text(0).c_str(), nullptr), y = std::strtod(text(1).c_str(), nullptr);
            return truth_value(name == "lt" ? x < y : name == "le" ? x <= y : name == "gt" ? x > y : x >= y);
        }
        if (name == "printf" && !a.empty()) {
            std::string out;
            const std::string form = text(0);
            size_t n = 1;
            for (size_t i = 0; i < form.size(); ++i) {
                if (form[i] != '%' || i + 1 == form.size()) {
                    out += form[i];
                    continue;
                }
                if (form[++i] == '%') out += '%';
                else if (form[i] == 's' || form[i] == 'v' || form[i] == 'd') out += text(n++);
                else if (form[i] == 'q') out += "\"" + text(n++) + "\"";
                else return json_text(kUnknown);
            }
            return json_text(out);
        }
        if (name == "print" || name == "println" || name == "cat") {
            std::string out;
            for (size_t n = 0; n < a.size(); ++n) out += (n && name != "print" ? " " : "") + text(n);
            return json_text(out);
        }
        if (name == "OS" || name == "ARCH") return json_text(name == "OS" ? kSystem : kProcessor);
        if (name == "exeExt") return json_text("");
        if (name == "joinPath" || name == "osJoin") {
            fs::path out;
            for (size_t n = 0; n < a.size(); ++n) out /= n ? fs::path(text(n)).relative_path() : fs::path(text(n));
            return json_text(out.lexically_normal().string());
        }
        if (name == "clean" || name == "osClean") return json_text(fs::path(text(0)).lexically_normal().string());
        if (name == "toSlash" || name == "fromSlash" || name == "trimAll") return json_text(name == "trimAll" && a.size() > 1 ? replaced(text(1), text(0), "") : text(a.size() - 1));
        if (name == "hasPrefix") return truth_value(text(1).rfind(text(0), 0) == 0);
        if (name == "hasSuffix") return truth_value(text(1).size() >= text(0).size() && text(1).compare(text(1).size() - text(0).size(), std::string::npos, text(0)) == 0);
        if (name == "shellQuote" || name == "q") return json_text(in_quotes({text(0)}));
        if (name == "splitArgs") return list_of(split_words(text(0)));
        if (name == "splitList" && a.size() == 2) return list_of(split_at(text(1), text(0)));
        if (name == "splitLines") return list_of(split_at(text(0), "\n"));
        if (name == "catLines") return json_text(replaced(text(0), "\n", " "));
        if (name == "int" || name == "atoi" || name == "int64") return number(std::strtol(text(0).c_str(), nullptr, 10));
        if ((name == "add" || name == "sub") && a.size() == 2) return number(std::strtol(text(0).c_str(), nullptr, 10) + (name == "add" ? 1 : -1) * std::strtol(text(1).c_str(), nullptr, 10));
        return json_text(kUnknown);
    }

#ifdef __APPLE__
    static constexpr const char* kSystem = "darwin";
#else
    static constexpr const char* kSystem = "linux";
#endif
#if defined(__aarch64__) || defined(__arm64__)
    static constexpr const char* kProcessor = "arm64";
#elif defined(__x86_64__)
    static constexpr const char* kProcessor = "amd64";
#else
    static constexpr const char* kProcessor = "\1";
#endif
    const TemplateNames& names_;
    std::string text_;
    std::vector<Part> parts_;
    std::map<std::string, Json> own_;  // $name
    Json dot_;                         // what "." is in "range" and "with"
    bool dotted_ = false;
    size_t steps_ = 0;
};

// ---- Jinja

class Jinja {
public:
    Jinja(const std::string& text, const TemplateNames& names) : names_(names), text_(text) {
        for (size_t i = 0; i < text.size();) {
            size_t open = i;
            while ((open = text.find('{', open)) != std::string::npos && (open + 1 >= text.size() || (text[open + 1] != '{' && text[open + 1] != '%' && text[open + 1] != '#'))) ++open;
            if (open == std::string::npos) {
                parts_.push_back({0, text.substr(i)});
                break;
            }
            const char kind = text[open + 1];
            const std::string close = kind == '{' ? "}}" : kind == '%' ? "%}" : "#}";
            size_t end = open + 2;
            char quote = 0;
            for (; end < text.size() && (quote || text.compare(end, 2, close) != 0); ++end) {
                if (kind == '#') continue;
                if (quote) {
                    if (text[end] == quote) quote = 0;
                } else if (text[end] == '"' || text[end] == '\'') quote = text[end];
            }
            if (end >= text.size()) {
                parts_.push_back({0, text.substr(i)});
                break;
            }
            std::string before = text.substr(i, open - i), code = text.substr(open + 2, end - open - 2);
            i = end + 2;
            if (!code.empty() && code[0] == '-') before.erase(before.find_last_not_of(" \t\r\n") + 1), code.erase(0, 1);
            if (!code.empty() && code.back() == '-') code.pop_back(), i = std::min(text.find_first_not_of(" \t\r\n", i), text.size());
            parts_.push_back({0, before});
            parts_.push_back({kind, trimmed(code)});
        }
    }
    std::string all() {
        std::string out;
        run(0, parts_.size(), out, 0);
        return out;
    }

private:
    struct Part {
        char kind;  // { for a value, % for a statement, 0 for text
        std::string text;
    };
    static std::string first(const std::string& s) {
        size_t n = 0;
        while (n < s.size() && in_name(s[n])) ++n;
        return s.substr(0, n);
    }
    // The part that ends or continues the block before `i`
    size_t next(size_t i, size_t to) const {
        int depth = 0;
        for (; i < to; ++i) {
            if (parts_[i].kind != '%') continue;
            const std::string word = first(parts_[i].text);
            if (word == "if" || word == "for") ++depth;
            else if ((word == "endif" || word == "endfor") && depth-- == 0) return i;
            else if ((word == "else" || word == "elif") && depth == 0) return i;
        }
        return to;
    }

    void run(size_t from, size_t to, std::string& out, int depth) {
        if (depth > 40) return;
        for (size_t i = from; i < to && out.size() < kMost && ++steps_ < 100000; ++i) {
            const std::string& t = parts_[i].text;
            if (parts_[i].kind == 0) out += t;
            else if (parts_[i].kind == '{') out += shown(whole(t));
            else if (parts_[i].kind == '%') {
                const std::string word = first(t);
                if (word == "set") {
                    if (const size_t set = t.find('='); set != std::string::npos) own_[trimmed(t.substr(3, set - 3))] = whole(t.substr(set + 1));
                } else if (word == "if") {
                    size_t end = i + 1;
                    while ((end = next(end, to)) < to && first(parts_[end].text) != "endif") ++end;
                    for (size_t at = i; at < end;) {
                        const std::string kind = first(parts_[at].text);
                        const size_t other = next(at + 1, to);
                        std::optional<bool> yes = kind == "else" ? std::optional(true) : holds(whole(parts_[at].text.substr(kind.size())));
                        if (!yes) yes = names_.pick(text_ + std::to_string(at));
                        if (*yes) {
                            run(at + 1, other, out, depth + 1);
                            break;
                        }
                        at = other;
                    }
                    i = end;
                } else if (word == "for") {
                    const size_t end = next(i + 1, to), in = t.find(" in ");
                    if (in != std::string::npos) {
                        const Words variables = split_at(t.substr(3, in - 3), ",");
                        Json all = whole(t.substr(in + 4));
                        if (all.inside.empty() && unknown(all)) all = list_of({kUnknown});
                        size_t n = 0;
                        for (const auto& [name, one] : all.inside) {
                            if (++n > 1000) break;
                            own_[trimmed(variables.back())] = one;
                            if (variables.size() > 1) own_[trimmed(variables[0])] = json_text(name);
                            run(i + 1, end, out, depth + 1);
                        }
                    }
                    i = end;
                }
            }
        }
    }

    Json whole(const std::string& s) {
        size_t i = 0;
        return either(s, i, 0);
    }
    static void space(const std::string& s, size_t& i) {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    }
    static bool take(const std::string& s, size_t& i, const std::string& what) {
        space(s, i);
        if (i >= s.size() || s.compare(i, what.size(), what) != 0 || (in_name(what.back()) && i + what.size() < s.size() && in_name(s[i + what.size()]))) return false;
        i += what.size();
        return true;
    }

    // a if b else c
    Json either(const std::string& s, size_t& i, int depth) {
        if (depth > 40 || ++steps_ > 100000) return i = s.size(), json_text(kUnknown);
        const Json yes = any(s, i, depth);
        if (!take(s, i, "if")) return yes;
        auto is = holds(any(s, i, depth));
        const Json no = take(s, i, "else") ? either(s, i, depth + 1) : json_text("");
        if (!is) is = names_.pick(text_ + s + std::to_string(i));
        return *is ? yes : no;
    }
    Json any(const std::string& s, size_t& i, int depth) {
        Json is = every(s, i, depth);
        while (take(s, i, "or")) {
            const Json other = every(s, i, depth);
            const auto known = holds(is);
            is = !known ? json_text(kUnknown) : *known ? is : other;
        }
        return is;
    }
    Json every(const std::string& s, size_t& i, int depth) {
        Json is = negated(s, i, depth);
        while (take(s, i, "and")) {
            const Json other = negated(s, i, depth);
            const auto known = holds(is);
            is = !known ? json_text(kUnknown) : *known ? other : is;
        }
        return is;
    }
    Json negated(const std::string& s, size_t& i, int depth) {
        if (!take(s, i, "not")) return compared(s, i, depth);
        const auto is = holds(depth > 40 ? Json() : negated(s, i, depth + 1));
        return is ? truth_value(!*is) : json_text(kUnknown);
    }
    Json compared(const std::string& s, size_t& i, int depth) {
        const Json a = sum(s, i, depth);
        if (take(s, i, "is")) {
            const bool no = take(s, i, "not");
            space(s, i);
            const std::string test = first(s.substr(std::min(i, s.size())));
            i += test.size();
            if (test == "defined" || test == "undefined") {
                if (unknown(a)) return json_text(kUnknown);
                const bool defined = !(a.null && a.text.empty());
                return truth_value((defined == (test == "defined")) != no);
            }
            return json_text(kUnknown);
        }
        const bool no = take(s, i, "not");
        if (take(s, i, "in")) {
            const Json b = sum(s, i, depth);
            if (unknown(a) || unknown(b)) return json_text(kUnknown);
            const bool in = b.inside.empty() ? b.text.find(shown(a)) != std::string::npos : std::any_of(b.inside.begin(), b.inside.end(), [&](const JsonEntry& e) { return shown(e.second) == shown(a); });
            return truth_value(in != no);
        }
        for (const std::string sign : {"==", "!=", "<=", ">=", "<", ">"})
            if (take(s, i, sign)) {
                const Json b = sum(s, i, depth);
                if (unknown(a) || unknown(b)) return json_text(kUnknown);
                if (sign == "==" || sign == "!=") return truth_value((shown(a) == shown(b)) == (sign == "=="));
                const double x = std::strtod(shown(a).c_str(), nullptr), y = std::strtod(shown(b).c_str(), nullptr);
                return truth_value(sign == "<=" ? x <= y : sign == ">=" ? x >= y : sign == "<" ? x < y : x > y);
            }
        return a;
    }
    Json sum(const std::string& s, size_t& i, int depth) {
        Json is = filtered(s, i, depth);
        for (;;) {
            if (take(s, i, "~")) is = json_text(shown(is) + shown(filtered(s, i, depth)));
            else if (take(s, i, "+")) {
                const std::string a = shown(is), b = shown(filtered(s, i, depth));
                const bool numbers = !a.empty() && !b.empty() && (a + b).find_first_not_of("0123456789") == std::string::npos && a.size() + b.size() < 18;
                is = numbers ? number(std::atol(a.c_str()) + std::atol(b.c_str())) : json_text(a + b);
            } else return is;
        }
    }
    Json filtered(const std::string& s, size_t& i, int depth) {
        Json is = value(s, i, depth);
        while (take(s, i, "|")) {
            space(s, i);
            const std::string name = first(s.substr(std::min(i, s.size())));
            i += name.size();
            Arguments a;
            if (i < s.size() && s[i] == '(') a = arguments(s, i, depth);
            is = filter(name, is, a);
        }
        return is;
    }
    Arguments arguments(const std::string& s, size_t& i, int depth) {
        Arguments out;
        for (++i; space(s, i), i < s.size() && s[i] != ')';) {
            const size_t before = i;
            const std::string name = first(s.substr(i));
            size_t behind = i + name.size();
            space(s, behind);
            const bool named = !name.empty() && behind + 1 < s.size() && s[behind] == '=' && s[behind + 1] != '=';
            if (named) i = behind + 1;
            out.emplace_back(named ? name : "", either(s, i, depth + 1));
            take(s, i, ",");
            if (i == before) ++i;
        }
        i = std::min(i + 1, s.size());
        return out;
    }
    static Json filter(const std::string& name, const Json& is, const Arguments& a) {
        auto given = [&](const char* named, size_t n) -> Json {
            for (const auto& [k, v] : a)
                if (k == named) return v;
            return n < a.size() && a[n].first.empty() ? a[n].second : Json();
        };
        if (name == "default" || name == "d") {
            if (unknown(is)) return json_text(kUnknown);
            return is.null && is.text.empty() ? given("value", 0) : is;
        }
        if (unknown(is)) return json_text(kUnknown);
        if (name == "replace") {
            const Json from = given("from", 0), to = given("to", 1);
            return unknown(from) || unknown(to) ? json_text(kUnknown) : json_text(replaced(shown(is), shown(from), shown(to)));
        }
        if (name == "join") return json_text(glued(is, shown(given("sep", 0))));
        if (name == "split") return list_of(split_at(shown(is), shown(given("pat", 0))));
        if (name == "trim_start_matches") return *common("trimPrefix", {given("pat", 0), is});
        if (name == "trim_end_matches") return *common("trimSuffix", {given("pat", 0), is});
        if (name == "quote") return json_text(in_quotes({shown(is)}));
        if (name == "absolute" || name == "canonicalize") return is;
        const auto known = common(name, {is});
        return known ? *known : json_text(kUnknown);
    }
    Json value(const std::string& s, size_t& i, int depth) {
        space(s, i);
        if (i >= s.size() || depth > 40) return Json();
        Json is;
        if (s[i] == '(') {
            ++i;
            is = either(s, i, depth + 1);
            take(s, i, ")");
        } else if (s[i] == '"' || s[i] == '\'' || s[i] == '`') {
            const char quote = s[i++];
            std::string text;
            for (; i < s.size() && s[i] != quote; ++i) text += s[i] == '\\' && i + 1 < s.size() ? s[++i] : s[i];
            i = std::min(i + 1, s.size());
            is = json_text(text);
        } else if (s[i] == '[') {
            is.null = false;
            for (++i; space(s, i), i < s.size() && s[i] != ']';) {
                const size_t before = i;
                is.inside.push_back({"", either(s, i, depth + 1)});
                take(s, i, ",");
                if (i == before) ++i;
            }
            i = std::min(i + 1, s.size());
        } else if (std::isdigit(static_cast<unsigned char>(s[i])) || s[i] == '-') {
            const size_t from = i++;
            while (i < s.size() && (std::isdigit(static_cast<unsigned char>(s[i])) || s[i] == '.')) ++i;
            is = json_text(s.substr(from, i - from));
            is.null = is.text == "0";
        } else {
            std::string name = first(s.substr(i));
            if (name.empty()) return ++i, Json();
            i += name.size();
            if (name == "true" || name == "false") return truth_value(name == "true");
            if (name == "none" || name == "None") return Json();
            if (i < s.size() && s[i] == '(') {
                const auto known = names_.function(name, arguments(s, i, depth));
                is = known ? *known : json_text(kUnknown);
            } else {
                std::string longest = name;
                while (i + 1 < s.size() && s[i] == '.' && in_name(s[i + 1])) {
                    const std::string field = first(s.substr(i + 1));
                    longest += "." + field, i += field.size() + 1;
                }
                if (const auto own = own_.find(name); own != own_.end()) {
                    is = own->second;
                    const Words path = split_at(longest, ".");
                    for (size_t n = 1; n < path.size(); ++n) is = Json(is[path[n]]);
                } else is = names_.variable(longest).value_or(json_text(kUnknown));
            }
        }
        while (i < s.size() && s[i] == '[') {
            ++i;
            const Json key = either(s, i, depth + 1);
            take(s, i, "]");
            if (unknown(is) || unknown(key)) is = json_text(kUnknown);
            else if (is_list(is)) {
                const size_t at = static_cast<size_t>(std::strtoul(shown(key).c_str(), nullptr, 10));
                is = at < is.inside.size() ? Json(is.inside[at].second) : Json();
            } else is = Json(is[shown(key)]);
        }
        return is;
    }

    const TemplateNames& names_;
    std::string text_;
    std::vector<Part> parts_;
    std::map<std::string, Json> own_;
    size_t steps_ = 0;
};

}  // namespace

std::string go_template(const std::string& text, const TemplateNames& names) {
    return text.find("{{") == std::string::npos ? text : Go(text, names).all();
}
Json go_value(const std::string& expression, const TemplateNames& names) { return Go("", names).value(expression); }
std::string jinja(const std::string& text, const TemplateNames& names) {
    return text.find("{{") == std::string::npos && text.find("{%") == std::string::npos && text.find("{#") == std::string::npos ? text : Jinja(text, names).all();
}

}  // namespace rse
