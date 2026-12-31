// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "ruby_syntax.hpp"

#include <algorithm>
#include <cstring>
#include <set>
#include <utility>

namespace rse {

using Node = RubyNode;
using Kids = std::vector<const Node*>;

class RubyParser {
public:
    RubyParser(RubyProgram& into, std::string code, std::set<std::string> known = {}, int inside = 0) : into_(into), s_(std::move(code)), known_(std::move(known)), inside_(inside) {
        s_ += '\n';
        if (s_.rfind("=begin", 0) == 0) comment_block();
    }

    const Node* program() {
        Kids all;
        try {
            for (lines(); p_ < s_.size(); lines()) {
                all.push_back(statement());
                end_of_statement();
            }
        } catch (const Lost&) {
            into_.whole_ = false, into_.read_ = p_;
        }
        return make(Node::body, "", std::move(all));
    }

private:
    struct Lost {};
    struct Deeper {
        explicit Deeper(int& depth) : depth_(depth) {
            if (++depth_ > 250) {
                --depth_;
                throw Lost();
            }
        }
        ~Deeper() { --depth_; }
        int& depth_;
    };

    const Node* make(Node::Kind kind, std::string is = "", Kids kids = {}, std::string more = "") {
        into_.nodes_.emplace_back();
        Node& n = into_.nodes_.back();
        n.kind = kind, n.is = std::move(is), n.kids = std::move(kids), n.more = std::move(more);
        return &n;
    }

    // ---- characters

    char at(size_t i) const { return i < s_.size() ? s_[i] : '\0'; }
    char now() const { return at(p_); }
    static bool letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || static_cast<unsigned char>(c) >= 0x80; }
    static bool digit(char c) { return c >= '0' && c <= '9'; }
    static bool in_word(char c) { return letter(c) || digit(c); }
    static bool blank(char c) { return c == ' ' || c == '\t' || c == '\r'; }
    static bool space(char c) { return blank(c) || c == '\n'; }
    bool sees(const char* what) const { return s_.compare(p_, std::strlen(what), what) == 0; }

    void comment_block() {
        const size_t end = s_.find("\n=end", p_);
        const size_t line = end == std::string::npos ? end : s_.find('\n', end + 1);
        p_ = line == std::string::npos ? s_.size() : line + 1;
    }
    void new_line() {
        ++p_;
        if (after_texts_ > p_) p_ = after_texts_;
        while (sees("=begin") && space(at(p_ + 6))) comment_block();
    }
    void blanks() {
        for (;;) {
            if (blank(now())) ++p_;
            else if (now() == '\\' && (at(p_ + 1) == '\n' || (at(p_ + 1) == '\r' && at(p_ + 2) == '\n'))) p_ += at(p_ + 1) == '\r' ? 2 : 1, new_line();
            else if (now() == '#') while (p_ < s_.size() && now() != '\n') ++p_;
            else return;
        }
    }
    void spaces() {
        for (blanks(); now() == '\n'; blanks()) new_line();
    }
    void lines() {
        for (blanks(); now() == '\n' || now() == ';'; blanks()) now() == ';' ? static_cast<void>(++p_) : new_line();
    }
    bool word_here(const char* word) const { return sees(word) && !in_word(at(p_ + std::strlen(word))) && !(at(p_ + std::strlen(word)) == ':' && at(p_ + std::strlen(word) + 1) != ':') && at(p_ + std::strlen(word)) != '?'; }
    bool take(const char* what) {
        if (!sees(what)) return false;
        p_ += std::strlen(what);
        return true;
    }
    bool take_word(const char* word) {
        if (!word_here(word)) return false;
        p_ += std::strlen(word);
        return true;
    }
    void need(const char* what) {
        spaces();
        if (!take(what)) throw Lost();
    }
    void need_word(const char* word) {
        lines();
        if (!take_word(word)) throw Lost();
    }
    std::string word() {
        const size_t from = p_;
        while (in_word(now())) ++p_;
        return s_.substr(from, p_ - from);
    }
    // A name of a method can end in ? or !
    std::string name() {
        std::string is = word();
        if (!is.empty() && (now() == '?' || now() == '!') && (at(p_ + 1) != '=' || at(p_ + 2) == '=' || at(p_ + 2) == '~' || at(p_ + 2) == '>') && !(now() == '?' && at(p_ + 1) == ':' && at(p_ + 2) == ':')) is += s_[p_++];
        return is;
    }
    static bool keyword(const std::string& w) {
        static const std::set<std::string> all = {"alias", "and", "begin", "break", "case", "class", "def", "do", "else", "elsif", "end", "ensure", "for", "if", "in", "module", "next", "not", "or",
                                                  "redo", "rescue", "retry", "return", "then", "undef", "unless", "until", "when", "while", "yield", "super", "self", "nil", "true", "false", "defined?", "BEGIN", "END", "__FILE__", "__LINE__"};
        return all.count(w) > 0;
    }
    static bool ends_expression(const std::string& w) {
        static const std::set<std::string> all = {"and", "do", "else", "elsif", "end", "ensure", "if", "in", "or", "rescue", "then", "unless", "until", "when", "while"};
        return all.count(w) > 0;
    }

    // ---- texts

    static char closing(char open) { return open == '(' ? ')' : open == '[' ? ']' : open == '{' ? '}' : open == '<' ? '>' : open; }

    // From behind the "{" of #{ to behind its "}"
    static size_t behind_braces(const std::string& s, size_t i) {
        for (int depth = 1; i < s.size(); ++i) {
            const char c = s[i];
            if (c == '\\') ++i;
            else if (c == '{') ++depth;
            else if (c == '}') {
                if (--depth == 0) return i + 1;
            } else if (c == '"' || c == '`' || c == '\'') {
                for (++i; i < s.size() && s[i] != c; ++i) {
                    if (s[i] == '\\') ++i;
                    else if (c != '\'' && s[i] == '#' && i + 1 < s.size() && s[i + 1] == '{') i = behind_braces(s, i + 2) - 1;
                }
            }
        }
        throw Lost();
    }
    // What stands between `open` and its end. p_ is behind the first.
    std::string raw(char open, bool fills) {
        const char close = closing(open);
        const size_t from = p_;
        for (int depth = 1; p_ < s_.size(); ++p_) {
            const char c = s_[p_];
            if (c == '\\') ++p_;
            else if (c == close && --depth == 0) return s_.substr(from, p_++ - from);
            else if (c == open && open != close) ++depth;
            else if (fills && c == '#' && at(p_ + 1) == '{') p_ = behind_braces(s_, p_ + 2) - 1;
        }
        throw Lost();
    }
    static void put_character(std::string& to, unsigned long code) {
        if (code < 0x80) to += static_cast<char>(code);
        else if (code < 0x800) to += static_cast<char>(0xC0 | (code >> 6)), to += static_cast<char>(0x80 | (code & 63));
        else to += static_cast<char>(0xE0 | ((code >> 12) & 15)), to += static_cast<char>(0x80 | ((code >> 6) & 63)), to += static_cast<char>(0x80 | (code & 63));
    }
    // A text with what #{} puts in. `pattern` keeps the backslashes.
    const Node* filled(const std::string& raw, bool fills, bool pattern = false, const std::string& ends = "") {
        Kids parts;
        std::string text;
        const auto keep = [&] {
            if (!text.empty() || parts.empty()) parts.push_back(make(Node::text, std::exchange(text, "")));
        };
        for (size_t i = 0; i < raw.size(); ++i) {
            const char c = raw[i], d = i + 1 < raw.size() ? raw[i + 1] : '\0';
            if (c == '\\' && !fills) {
                if (d == '\\' || (!ends.empty() && ends.find(d) != std::string::npos)) text += d, ++i;
                else text += c;
            } else if (c == '\\' && pattern) {
                if (d != '/') text += c;
                text += d, ++i;
            } else if (c == '\\') {
                ++i;
                static const std::string from = "ntsre0ab", to("\n\t \r\033\0\a\b", 8);
                if (const size_t k = from.find(d); k != std::string::npos && d) text += to[k];
                else if (d == '\n') continue;
                else if (d == 'u' || d == 'x') {
                    const bool braces = i + 1 < raw.size() && raw[i + 1] == '{';
                    const std::string digits = raw.substr(i + (braces ? 2 : 1), d == 'x' ? 2 : braces ? 6 : 4);
                    char* end = nullptr;
                    const unsigned long code = std::strtoul(digits.c_str(), &end, 16);
                    put_character(text, code);
                    i += static_cast<size_t>(end - digits.c_str()) + (braces ? 2 : 0);
                } else text += d;
            } else if (fills && c == '#' && d == '{') {
                const size_t end = behind_braces(raw, i + 2);
                if (!text.empty()) keep();
                RubyParser inside(into_, raw.substr(i + 2, end - i - 3), known_, inside_ + 1);
                if (inside_ > 20) throw Lost();
                parts.push_back(inside.program());
                i = end - 1;
            } else if (fills && c == '#' && (d == '$' || d == '@') && i + 2 < raw.size() && (letter(raw[i + 2]) || raw[i + 2] == '@')) {
                size_t end = i + 2;
                while (end < raw.size() && (in_word(raw[end]) || raw[end] == '@')) ++end;
                if (!text.empty()) keep();
                parts.push_back(make(Node::variable, raw.substr(i + 1, end - i - 1)));
                i = end - 1;
            } else text += c;
        }
        if (!text.empty() || parts.empty()) keep();
        if (parts.size() == 1 && parts[0]->kind == Node::text) return parts[0];
        return make(Node::filled, "", std::move(parts));
    }
    const Node* command_of(const Node* text) { return make(Node::filled, "`", {text}); }

    // <<~NAME. Its lines are behind this one.
    const Node* here_text() {
        p_ += 2;
        const char kind = now() == '~' || now() == '-' ? s_[p_++] : '\0', quote = now() == '"' || now() == '\'' || now() == '`' ? s_[p_++] : '\0';
        std::string name;
        if (quote) {
            while (p_ < s_.size() && now() != quote) name += s_[p_++];
            ++p_;
        } else name = word();
        size_t line = after_texts_ > p_ ? after_texts_ : s_.find('\n', p_) + 1;
        std::vector<std::string> all;
        for (;;) {
            if (line >= s_.size()) throw Lost();
            const size_t end = s_.find('\n', line);
            std::string one = s_.substr(line, end - line);
            line = end + 1;
            if (!one.empty() && one.back() == '\r') one.pop_back();
            const size_t first = one.find_first_not_of(" \t");
            if (one == name || (kind && first != std::string::npos && one.substr(first) == name)) break;
            all.push_back(std::move(one));
        }
        after_texts_ = line;
        size_t indent = std::string::npos;
        if (kind == '~')
            for (const auto& one : all)
                if (const size_t first = one.find_first_not_of(" \t"); first != std::string::npos) indent = std::min(indent, first);
        std::string text;
        for (const auto& one : all) text += (kind == '~' && indent != std::string::npos ? one.substr(std::min(indent, one.size())) : one) + "\n";
        const Node* is = quote == '\'' ? make(Node::text, text) : filled(text, true);
        return quote == '`' ? command_of(is) : is;
    }

    const Node* percent() {
        const char kind = letter(at(p_ + 1)) ? at(p_ + 1) : 'Q', open = at(p_ + (letter(at(p_ + 1)) ? 2 : 1));
        p_ += letter(at(p_ + 1)) ? 3 : 2;
        const bool fills = kind == 'Q' || kind == 'W' || kind == 'I' || kind == 'x' || kind == 'r';
        const std::string is = raw(open, fills), ends = {open, closing(open)};
        if (kind == 'w' || kind == 'W' || kind == 'i' || kind == 'I') {
            Kids all;
            std::string one;
            const auto keep = [&] {
                if (one.empty()) return;
                const Node* n = filled(std::exchange(one, ""), fills, false, ends);
                all.push_back(kind == 'w' || kind == 'W' ? n : n->kind == Node::text ? make(Node::symbol, n->is) : make(Node::filled, ":", {n}));
            };
            for (size_t i = 0; i < is.size(); ++i) {
                if (is[i] == '\\' && i + 1 < is.size() && space(is[i + 1])) one += is[++i];
                else if (fills && is[i] == '#' && i + 1 < is.size() && is[i + 1] == '{') {
                    const size_t end = behind_braces(is, i + 2);
                    one += is.substr(i, end - i), i = end - 1;
                } else if (space(is[i])) keep();
                else one += is[i];
            }
            keep();
            return make(Node::list, "", std::move(all));
        }
        if (kind == 'r') return pattern(is);
        const Node* n = filled(is, fills, false, ends);
        return kind == 'x' ? command_of(n) : kind == 's' ? make(Node::symbol, n->is) : n;
    }
    const Node* pattern(const std::string& is) { return make(Node::filled, "/", {filled(is, true, true)}, word()); }
    bool percent_here() const {
        const char a = at(p_ + 1), b = at(p_ + 2);
        return now() == '%' && ((std::strchr("wWiIqQxrs", a) && a && !in_word(b) && !space(b) && b != '=' && b) || a == '(' || a == '[' || a == '{' || a == '|' || a == '<' || a == '!' || a == '/');
    }

    // ---- expressions

    bool label_here() const {  // "a:" and "a?:", and not "a::b"
        size_t i = p_;
        if (!letter(at(i))) return false;
        while (in_word(at(i))) ++i;
        if (at(i) == '?' || at(i) == '!') ++i;
        return at(i) == ':' && at(i + 1) != ':';
    }

    // One argument, or one part of a list or a hash
    const Node* argument() {
        const Deeper deeper(depth_);
        if (sees("...") && !in_word(at(p_ + 3)) && at(p_ + 3) != '(') return p_ += 3, make(Node::splat, "...");
        const auto end = [&] { return now() == ',' || now() == ')' || now() == ']' || now() == '}' || now() == '|' || space(now()); };
        if (take("**")) return end() ? make(Node::double_splat, "**") : make(Node::double_splat, "", {expression()});
        if (now() == '*') return ++p_, end() ? make(Node::splat, "*") : make(Node::splat, "", {expression()});
        if (now() == '&' && at(p_ + 1) != '&') return ++p_, end() ? make(Node::pass, "&") : make(Node::pass, "", {expression()});
        if (label_here()) {
            const std::string key = name();
            ++p_;
            blanks();
            const Node* n = make(Node::symbol, key);
            if (now() == ',' || now() == ')' || now() == '}' || now() == ']' || now() == '\n' || now() == '|' || word_here("then") || (word_here("if") && in_pattern_)) {
                if (now() == '\n' && !in_pattern_) {  // "a:" with its value in the next line, or "a:" alone
                    const size_t before = p_;
                    spaces();
                    if (now() != ')' && now() != '}' && !label_here() && !closed_) return make(Node::pair, "", {n, expression()});
                    p_ = before;
                }
                return make(Node::pair, "", {n, make(Node::none, key)});
            }
            spaces();
            return make(Node::pair, "", {n, expression()});
        }
        const Node* a = expression();
        if (now() == ':' && at(p_ + 1) != ':' && (a->kind == Node::text || (a->kind == Node::filled && a->is.empty())) && s_[p_ - 1] == '"') {
            ++p_;
            spaces();
            return make(Node::pair, "", {a->kind == Node::text ? make(Node::symbol, a->is) : make(Node::filled, ":", {a}), expression()});
        }
        blanks();
        if (take("=>")) {
            spaces();
            return make(Node::pair, "", {a, expression()}, "=>");
        }
        return a;
    }
    Kids arguments_until(char close) {
        const int no_do = std::exchange(no_do_, 0), no_pipe = std::exchange(no_pipe_, 0);
        const bool closed = std::exchange(closed_, false), lists = std::exchange(lists_, false);
        Kids all;
        for (spaces(); now() != close; spaces()) {
            if (p_ >= s_.size()) throw Lost();
            all.push_back(argument());
            spaces();
            if (now() == ',') ++p_;
            else if (now() != close) {
                // puts((a; b))
                if (all.size() == 1 && close == ')' && (word_here("if") || word_here("unless") || word_here("rescue") || word_here("and") || word_here("or"))) {
                    all[0] = modified(low(all[0]));
                    continue;
                }
                throw Lost();
            }
        }
        ++p_;
        no_do_ = no_do, no_pipe_ = no_pipe, closed_ = closed, lists_ = lists;
        return all;
    }
    // Of a call without parentheses
    Kids arguments_here() {
        Kids all;
        ++no_do_;
        const bool closed = std::exchange(closed_, true), lists = std::exchange(lists_, false);
        for (;;) {
            all.push_back(argument());
            blanks();
            if (now() != ',') break;
            ++p_;
            spaces();
        }
        closed_ = closed, lists_ = lists;
        --no_do_;
        return all;
    }

    // "puts -1" and "puts *a", and not "a - 1" or "a * b"
    bool argument_follows() const {
        if (!blank(now())) return false;
        size_t i = p_;
        while (blank(at(i)) || (at(i) == '\\' && at(i + 1) == '\n')) i += blank(at(i)) ? 1 : 2;
        const char c = at(i), d = at(i + 1);
        const bool close = !space(d);
        if (letter(c)) {
            size_t end = i;
            while (in_word(at(end))) ++end;
            const std::string w = s_.substr(i, end - i);
            return !ends_expression(w) || (at(end) == ':' && at(end + 1) != ':');
        }
        if (digit(c) || c == '"' || c == '\'' || c == '`' || c == '@' || c == '$' || c == '~') return true;
        if (c == ':') return close && (d != ':' || letter(at(i + 2)));
        if (c == '-' && d == '>') return true;
        if (c == '!') return d != '=' && d != '~';
        if (c == '[') return true;
        if (c == '(') return true;
        if (c == '*' || c == '&') return close && d != '=' && !(c == '&' && (d == '&' || d == '.')) && !(c == '*' && d == '*' && space(at(i + 2)));
        if (c == '-' || c == '/') return close && d != '=';
        if (c == '%') return close && d != '=' && (std::strchr("wWiIqQxrs", d) ? !in_word(at(i + 2)) : !in_word(d));
        if (c == '<' && d == '<') return at(i + 2) == '~' || at(i + 2) == '-' || at(i + 2) == '"' || at(i + 2) == '\'' || at(i + 2) == '`' || (at(i + 2) >= 'A' && at(i + 2) <= 'Z');
        if (c == '?') return close && !in_word(at(i + 2));
        if (c == '.') return d == '.' && at(i + 2) == '.' && space(at(i + 3));
        return false;
    }

    // A block behind a call
    const Node* with_block(const Node* n) {
        Node& call = const_cast<Node&>(*n);
        if (call.block) return n;
        const size_t before = p_;
        blanks();
        if (now() == '{') {
            ++p_;
            call.block = code('}');
        } else if (no_do_ == 0 && take_word("do")) call.block = code('e');
        else p_ = before;
        return n;
    }
    const Node* code(char close) {
        const auto known = known_;
        const int no_do = std::exchange(no_do_, 0), no_pipe = std::exchange(no_pipe_, 0);
        const bool closed = std::exchange(closed_, false);
        const Node* given = make(Node::parameters);
        spaces();
        if (sees("||")) p_ += 2;
        else if (now() == '|') ++p_, given = parameters('|');
        const Node* does = close == '}' ? until_brace() : guarded();
        no_do_ = no_do, no_pipe_ = no_pipe, closed_ = closed;
        known_ = known;
        return make(Node::code, "", {given, does});
    }
    const Node* until_brace() {
        Kids all;
        for (lines(); now() != '}'; lines()) {
            if (p_ >= s_.size()) throw Lost();
            all.push_back(statement());
            end_of_statement();
        }
        ++p_;
        return make(Node::body, "", std::move(all));
    }

    const Node* parameters(char close) {
        Kids all;
        const int no_pipe = std::exchange(no_pipe_, close == '|' ? 1 : 0);
        const auto here = [&] { return close == '\n' ? blanks() : spaces(); };
        for (here(); now() != close; here()) {
            if (p_ >= s_.size() || (close == '\n' && now() == ';')) break;
            if (now() == ';') {  // |a; b|
                ++p_;
                continue;
            }
            std::string kind;
            if (take("...")) {
                all.push_back(make(Node::parameter, "...", {}, "*"));
            } else if (now() == '(') {
                ++p_;
                all.push_back(make(Node::parameter, "", {parameters(')')}, "("));
            } else {
                if (take("**")) kind = "**";
                else if (now() == '*' || now() == '&') kind = std::string(1, s_[p_++]);
                const std::string is = word();
                if (is.empty() && kind.empty()) throw Lost();
                known_.insert(is);
                Kids value;
                if (now() == ':' && kind.empty()) {
                    ++p_, kind = ":";
                    blanks();
                    if (now() != ',' && now() != close && now() != '\n') value.push_back(expression());
                } else {
                    blanks();
                    if (now() == '=' && kind.empty()) {
                        ++p_, kind = "=";
                        spaces();
                        value.push_back(expression());
                    }
                }
                all.push_back(make(Node::parameter, is, std::move(value), kind));
            }
            here();
            if (now() == ',') {
                ++p_;
                spaces();
            } else if (now() != close && now() != ';') throw Lost();
        }
        if (now() == close && close != '\n') ++p_;
        no_pipe_ = no_pipe;
        return make(Node::parameters, "", std::move(all));
    }

    const Node* named(const std::string& is) {
        bool local = known_.count(is) > 0;
        if (local && blank(now()) && argument_follows()) {  // a method with the name of a variable
            const size_t next = s_.find_first_not_of(" \t", p_);
            if (at(next) == '"' || at(next) == '\'' || (letter(at(next)) && !in_pattern_)) local = false;
        }
        if (now() == '(') {
            ++p_;
            return with_block(make(Node::call, is, joined(make(Node::none), arguments_until(')')), "("));
        }
        if (local) return make(Node::variable, is);
        if (argument_follows()) {
            blanks();
            const Node* n = make(Node::call, is, joined(make(Node::none), arguments_here()));
            return with_block(n);
        }
        return with_block(make(Node::call, is, {make(Node::none)}));
    }
    static Kids joined(const Node* first, Kids rest) {
        rest.insert(rest.begin(), first);
        return rest;
    }

    const Node* primary() {
        const Deeper deeper(depth_);
        const char c = now(), d = at(p_ + 1);
        if (letter(c)) return from_word();
        if (digit(c)) {
            const size_t from = p_;
            while (in_word(now()) || (now() == '.' && digit(at(p_ + 1)))) ++p_;
            std::string is = s_.substr(from, p_ - from);
            is.erase(std::remove(is.begin(), is.end(), '_'), is.end());
            return make(Node::number, is);
        }
        if (c == '"' || c == '`') {
            ++p_;
            const Node* n = filled(raw(c, true), true);
            if (c == '`') return command_of(n);
            return beside(n);
        }
        if (c == '\'') {
            ++p_;
            return beside(filled(raw(c, false), false, false, "'"));
        }
        if (c == ':') {
            if (d == ':') return p_ += 2, make(Node::constant, word());
            ++p_;
            if (d == '"') return ++p_, make(Node::filled, ":", {filled(raw('"', true), true)});
            if (d == '\'') return ++p_, make(Node::symbol, raw('\'', false));
            if (letter(d) || d == '@' || d == '$') {
                const size_t from = p_;
                while (now() == '@' || now() == '$') ++p_;
                name();
                if (now() == '=' && at(p_ + 1) != '=' && at(p_ + 1) != '~' && at(p_ + 1) != '>') ++p_;
                return make(Node::symbol, s_.substr(from, p_ - from));
            }
            for (const char* sign : {"[]=", "[]", "<=>", "===", "==", "=~", "!=", "!~", "**", "<<", ">>", "<=", ">=", "+@", "-@", "+", "-", "*", "/", "%", "<", ">", "!", "&", "|", "^", "~"})
                if (take(sign)) return make(Node::symbol, sign);
            throw Lost();
        }
        if (c == '@' || c == '$') {
            const size_t from = p_++;
            while (now() == '@') ++p_;
            if (in_word(now()) || (c == '$' && now() == '-')) ++p_, word();
            else ++p_;
            return make(Node::variable, s_.substr(from, p_ - from));
        }
        if (c == '[') return ++p_, make(Node::list, "", arguments_until(']'));
        if (c == '{') return ++p_, make(Node::hash, "", arguments_until('}'));
        if (c == '(') {
            ++p_;
            const int no_do = std::exchange(no_do_, 0), no_pipe = std::exchange(no_pipe_, 0);
            const bool closed = std::exchange(closed_, false);
            Kids all;
            for (lines(); now() != ')'; lines()) {
                if (p_ >= s_.size()) throw Lost();
                all.push_back(statement());
                end_of_statement();
            }
            ++p_;
            no_do_ = no_do, no_pipe_ = no_pipe, closed_ = closed;
            return all.size() == 1 ? all[0] : make(Node::body, "", std::move(all));
        }
        if (c == '-' && d == '>') {
            p_ += 2;
            const auto known = known_;
            blanks();
            const Node* given = make(Node::parameters);
            if (now() == '(') ++p_, given = parameters(')');
            else if (letter(now()) && !word_here("do")) {
                Kids all;
                for (;;) {
                    all.push_back(make(Node::parameter, word()));
                    known_.insert(all.back()->is);
                    blanks();
                    if (now() != ',') break;
                    ++p_;
                    blanks();
                }
                given = make(Node::parameters, "", std::move(all));
            }
            spaces();
            const bool brace = now() == '{';
            if (!brace && !word_here("do")) throw Lost();
            p_ += brace ? 1 : 2;
            const Node* does = code(brace ? '}' : 'e');
            const_cast<Node&>(*does).kids[0] = given;
            known_ = known;
            Node& n = const_cast<Node&>(*make(Node::call, "lambda", {make(Node::none)}));
            n.block = does;
            return &n;
        }
        if (c == '/') return ++p_, pattern(raw('/', true));
        if (percent_here()) return percent();
        if (c == '<' && d == '<') return here_text();
        if (c == '?' && d == '\\') return p_ += 3, make(Node::text, std::string(1, at(p_ - 1)));
        if (c == '?' && d && !space(d)) return p_ += 2, make(Node::text, std::string(1, d));
        if (c == '.' && d == '.') {
            p_ += at(p_ + 2) == '.' ? 3 : 2;
            return make(Node::range, "", {make(Node::nil), binary(2)});
        }
        throw Lost();
    }
    // "a" "b"
    const Node* beside(const Node* n) {
        for (;;) {
            const size_t before = p_;
            blanks();
            const char c = now();
            if (c != '"' && c != '\'') {
                p_ = before;
                return n;
            }
            ++p_;
            n = make(Node::filled, "", {n, c == '"' ? filled(raw(c, true), true) : filled(raw(c, false), false, false, "'")});
        }
    }

    bool ends_here(std::initializer_list<const char*> words) const {
        return std::any_of(words.begin(), words.end(), [&](const char* w) { return word_here(w); });
    }
    const Node* until(std::initializer_list<const char*> words) {
        Kids all;
        for (lines(); !ends_here(words); lines()) {
            if (p_ >= s_.size()) throw Lost();
            all.push_back(statement());
            end_of_statement();
        }
        return make(Node::body, "", std::move(all));
    }
    // To the `end` of begin, def and do, with rescue and ensure
    const Node* guarded() {
        const Node* first = until({"end", "rescue", "else", "ensure"});
        if (take_word("end")) return first;
        Kids all = {first};
        while (take_word("rescue")) {
            Kids types;
            const Node* target = make(Node::none);
            blanks();
            while (now() != '\n' && now() != ';' && !word_here("then") && !sees("=>")) {
                types.push_back(now() == '*' ? (++p_, make(Node::splat, "", {ternary()})) : ternary());
                blanks();
                if (now() != ',') break;
                ++p_;
                spaces();
            }
            if (take("=>")) {
                blanks();
                target = postfix(primary());
                if (target->kind == Node::call && target->kids.size() == 1 && target->kids[0]->kind == Node::none) target = make(Node::variable, target->is);
                known_.insert(target->is);
            }
            blanks();
            take_word("then");
            const Node* does = until({"end", "rescue", "else", "ensure"});
            all.push_back(make(Node::handler, "", {make(Node::list, "", std::move(types)), target, does}));
        }
        all.push_back(take_word("else") ? until({"end", "ensure"}) : make(Node::none));
        all.push_back(take_word("ensure") ? until({"end"}) : make(Node::none));
        need_word("end");
        return make(Node::attempt, "", std::move(all));
    }
    const Node* condition() {
        ++no_do_;
        blanks();
        const Node* n = low(nullptr);
        --no_do_;
        blanks();
        return n;
    }
    const Node* rest_of_if(bool turned) {
        spaces();
        const Node* is = condition();
        if (turned) is = make(Node::negated, "", {is});
        lines();
        take_word("then");
        const Node* then = until({"end", "else", "elsif"});
        const Node* other = make(Node::none);
        if (take_word("elsif")) return make(Node::when, "", {is, then, rest_of_if(false)});
        if (take_word("else")) other = until({"end"});
        need_word("end");
        return make(Node::when, "", {is, then, other});
    }

    const Node* give(Node::Kind kind, const std::string& is = "") {
        Kids all;
        if (now() == '(' && kind != Node::give && kind != Node::next && kind != Node::stop) return ++p_, make(kind, is, arguments_until(')'), "(");
        const bool follows = argument_follows();
        blanks();
        const bool ends = now() == '\n' || now() == ';' || now() == '}' || now() == ')' || now() == ']' || now() == ':' || now() == '.' || now() == ',' || now() == '?' || now() == '&' || now() == '|' || now() == '=' || now() == '+' || (letter(now()) && [&] {
            size_t end = p_;
            while (in_word(at(end))) ++end;
            return ends_expression(s_.substr(p_, end - p_)) && at(end) != ':';
        }());
        const bool with = kind == Node::super ? follows : !(ends && !(now() == ':' && !space(at(p_ + 1))));
        if (with) all = arguments_here();
        // return each_one(list) do |one|
        if (with && kind != Node::super && kind != Node::yield && all.size() == 1 && all[0]->kind == Node::call) all[0] = with_block(all[0]);
        return make(kind, is, std::move(all), with ? "(" : "");
    }

    const Node* from_word() {
        const size_t from = p_;
        std::string is = name();
        const char c = is[0];
        if (is == "defined" && now() == '?') ++p_, is = "defined?";
        if (!keyword(is)) {
            if (c >= 'A' && c <= 'Z') {
                if (now() == '(') return ++p_, with_block(make(Node::call, is, joined(make(Node::none), arguments_until(')')), "("));
                size_t i = p_;
                while (blank(at(i))) ++i;
                if (i > p_ && (at(i) == '"' || at(i) == '\'' || at(i) == '_' || digit(at(i)) || (at(i) >= 'a' && at(i) <= 'z')) && argument_follows() && !in_pattern_) return blanks(), make(Node::call, is, joined(make(Node::none), arguments_here()));
                if (i > p_ && !in_pattern_ && (at(i) == '{' || (no_do_ == 0 && s_.compare(i, 2, "do") == 0 && !in_word(at(i + 2))))) return with_block(make(Node::call, is, {make(Node::none)}));
                return make(Node::constant, is);
            }
            return named(is);
        }
        if (is == "nil") return make(Node::nil);
        if (is == "true") return make(Node::yes);
        if (is == "false") return make(Node::no);
        if (is == "self") return make(Node::self);
        if (is == "__FILE__") return make(Node::variable, is);
        if (is == "__LINE__") return make(Node::number, "1");
        if (is == "if" || is == "unless") return rest_of_if(is == "unless");
        if (is == "while" || is == "until") {
            const Node* until_what = condition();
            lines();
            take_word("do");
            const Node* does = until({"end"});
            need_word("end");
            return make(Node::loop, is == "until" ? "until" : "", {until_what, does});
        }
        if (is == "for") {
            Kids targets;
            for (;;) {
                blanks();
                targets.push_back(make(Node::variable, word()));
                known_.insert(targets.back()->is);
                blanks();
                if (now() != ',') break;
                ++p_;
            }
            need_word("in");
            blanks();
            const Node* source = condition();
            lines();
            take_word("do");
            const Node* does = until({"end"});
            need_word("end");
            return make(Node::each, "", {targets.size() == 1 ? targets[0] : make(Node::many, "", std::move(targets)), source, does});
        }
        if (is == "case") return choice();
        if (is == "begin") {
            const int no_do = std::exchange(no_do_, 0);
            const bool closed = std::exchange(closed_, false);
            const Node* n = guarded();
            no_do_ = no_do, closed_ = closed;
            return n->kind == Node::body ? make(Node::attempt, "begin", {n, make(Node::none), make(Node::none)}) : n;
        }
        if (is == "def") return definition();
        if (is == "class" || is == "module") return type(is);
        if (is == "return") return give(Node::give);
        if (is == "break") return give(Node::stop);
        if (is == "next") return give(Node::next);
        if (is == "redo" || is == "retry") return make(Node::again, is);
        if (is == "yield") return give(Node::yield);
        if (is == "super") return with_block(give(Node::super));
        if (is == "not") {
            blanks();
            return make(Node::negated, "", {expression()});
        }
        if (is == "defined?") {
            blanks();
            return make(Node::defined, "", {unary()});
        }
        if (is == "alias") {
            blanks();
            const auto one = [&] {
                take(":");
                const size_t begin = p_;
                while (p_ < s_.size() && !space(now()) && now() != ';') ++p_;
                return make(Node::symbol, s_.substr(begin, p_ - begin));
            };
            const Node* a = one();
            blanks();
            return make(Node::call, "alias_method", {make(Node::none), a, one()});
        }
        if (is == "undef") {
            while (now() != '\n') ++p_;
            return make(Node::nil);
        }
        if (is == "BEGIN" || is == "END") {
            blanks();
            if (!take("{")) throw Lost();
            const Node* does = until_brace();
            return is == "BEGIN" ? does : make(Node::at_end, "", {does});
        }
        p_ = from;
        throw Lost();
    }

    const Node* choice() {
        blanks();
        const Node* value = make(Node::none);
        if (now() != '\n') value = low(nullptr);
        Kids all = {value};
        for (lines(); word_here("when") || word_here("in"); lines()) {
            Kids kids;
            if (take_word("in")) {
                blanks();
                const bool pattern = std::exchange(in_pattern_, true);
                const auto known = known_;
                Kids parts = arguments_here();
                in_pattern_ = pattern;
                const bool pairs = std::all_of(parts.begin(), parts.end(), [](const Node* n) { return n->kind == Node::pair && n->more.empty(); });
                kids.push_back(parts.size() == 1 && !pairs ? parts[0] : make(pairs ? Node::hash : Node::list, "", parts));
                bind(kids[0]);
                blanks();
                const bool turned = word_here("unless");
                if (take_word("if") || take_word("unless")) blanks(), kids.push_back(turned ? make(Node::negated, "", {expression()}) : expression());
                else kids.push_back(make(Node::yes));
                lines();
                take_word("then");
                kids.push_back(until({"when", "in", "else", "end"}));
                all.push_back(make(Node::fits, "", std::move(kids)));
                continue;
            }
            take_word("when");
            blanks();
            for (;;) {
                if (now() == '*') ++p_, kids.push_back(make(Node::splat, "", {ternary()}));
                else kids.push_back(expression());
                blanks();
                if (now() != ',') break;
                ++p_;
                spaces();
            }
            lines();
            take_word("then");
            kids.push_back(until({"when", "else", "end"}));
            all.push_back(make(Node::arm, "", std::move(kids)));
        }
        all.push_back(take_word("else") ? until({"end"}) : make(Node::none));
        need_word("end");
        return make(Node::choose, "", std::move(all));
    }
    // The names in a pattern are variables from here on.
    void bind(const Node* n) {
        if (n->kind == Node::call && n->kids.size() == 1 && n->kids[0]->kind == Node::none) const_cast<Node*>(n)->kind = Node::variable, known_.insert(n->is);
        if (n->kind == Node::pair && n->kids[1]->kind == Node::none) known_.insert(n->kids[1]->is);
        for (const Node* kid : n->kids) bind(kid);
    }

    const Node* definition() {
        blanks();
        const Node* of = nullptr;
        std::string is;
        const auto one = [&] {
            for (const char* sign : {"[]=", "[]", "<=>", "===", "==", "=~", "!=", "**", "<<", ">>", "<=", ">=", "+@", "-@", "+", "-", "*", "/", "%", "<", ">", "!", "&", "|", "^", "~", "`"})
                if (take(sign)) return std::string(sign);
            return name();
        };
        is = one();
        if (now() == '.' || sees("::")) {
            p_ += now() == '.' ? 1 : 2;
            of = is == "self" ? make(Node::self) : make(is[0] >= 'A' && is[0] <= 'Z' ? Node::constant : Node::variable, is);
            is = one();
        }
        if (is.empty()) throw Lost();
        if (now() == '=' && letter(is[0]) && at(p_ + 1) != '=') ++p_, is += '=';
        const auto known = std::exchange(known_, {});
        const int no_do = std::exchange(no_do_, 0), no_pipe = std::exchange(no_pipe_, 0);
        const bool closed = std::exchange(closed_, false);
        const Node* given = make(Node::parameters);
        blanks();
        if (now() == '(') ++p_, given = parameters(')');
        else if (now() != '\n' && now() != ';' && now() != '=') given = parameters('\n');
        blanks();
        const Node* does;
        if (now() == '=' && at(p_ + 1) != '=') {
            ++p_;
            spaces();
            does = statement();
        } else does = guarded();
        known_ = known, no_do_ = no_do, no_pipe_ = no_pipe, closed_ = closed;
        Kids kids = {given, does};
        if (of) kids.push_back(of);
        return make(Node::define, is, std::move(kids));
    }

    const Node* type(const std::string& kind) {
        blanks();
        const auto known = std::exchange(known_, {});
        const int no_do = std::exchange(no_do_, 0);
        const Node* n;
        if (kind == "class" && take("<<")) {
            blanks();
            expression();
            const Node* does = until({"end"});
            need_word("end");
            n = make(Node::own, "", {does});
        } else {
            const Node* path = postfix(primary(), true);
            const Node* above = make(Node::none);
            blanks();
            if (now() == '<') {
                ++p_;
                blanks();
                above = expression();
            }
            n = make(Node::type, kind, {path, above, guarded()});
        }
        known_ = known, no_do_ = no_do;
        return n;
    }

    const Node* postfix(const Node* n, bool only_names = false) {
        for (;;) {
            const Deeper deeper(depth_);
            if (now() == ':' && at(p_ + 1) == ':' && letter(at(p_ + 2))) {
                p_ += 2;
                const std::string is = name();
                if (is[0] >= 'A' && is[0] <= 'Z' && now() != '(' && !(argument_follows() && !only_names && !in_pattern_ && (now() == ' ' && ((at(p_ + 1) >= 'a' && at(p_ + 1) <= 'z') || at(p_ + 1) == '"')))) n = make(Node::constant, is, {n});
                else n = method(n, is, "");
                continue;
            }
            if (only_names) return n;
            if (now() == '[' && s_[p_ - 1] != ' ') {
                ++p_;
                n = make(Node::call, "[]", joined(n, arguments_until(']')), "(");
                continue;
            }
            if (now() == '[' && n->kind == Node::variable) {  // a [0]
                ++p_;
                n = make(Node::call, "[]", joined(n, arguments_until(']')), "(");
                continue;
            }
            // The next line can start with the dot.
            const size_t before = p_;
            const size_t texts = after_texts_;
            blanks();
            if (now() == '\n') spaces();
            const bool safe = now() == '&' && at(p_ + 1) == '.' && at(p_ + 2) != '.';
            if (!safe && (now() != '.' || at(p_ + 1) == '.')) {
                p_ = before, after_texts_ = texts;
                return n;
            }
            p_ += safe ? 2 : 1;
            spaces();
            if (now() == '(') n = method(n, "call", safe ? "&" : "");
            else {
                std::string is;
                if (letter(now())) is = name();
                else
                    for (const char* sign : {"[]", "<=>", "==", "=~", "!=", "<<", ">>", "<=", ">=", "+", "-", "*", "/", "%", "<", ">", "!", "&", "|", "`"})
                        if (is.empty() && take(sign)) is = sign;
                if (is.empty()) throw Lost();
                n = method(n, is, safe ? "&" : "");
            }
        }
    }
    const Node* method(const Node* of, const std::string& is, const std::string& more) {
        if (now() == '(') return ++p_, with_block(make(Node::call, is, joined(of, arguments_until(')')), more.empty() ? "(" : more));
        if (argument_follows()) {
            blanks();
            return with_block(make(Node::call, is, joined(of, arguments_here()), more));
        }
        return with_block(make(Node::call, is, {of}, more));
    }

    const Node* unary() {
        const Deeper deeper(depth_);
        const char c = now(), d = at(p_ + 1);
        if (c == '!' && d != '=') return ++p_, blanks(), make(Node::negated, "", {unary()});
        if (c == '-' && d != '>') {
            ++p_;
            if (digit(now())) {
                const Node* n = primary();
                return power(postfix(make(Node::number, "-" + n->is)));
            }
            blanks();
            return make(Node::call, "-@", {unary()});
        }
        if ((c == '+' || c == '~') && !space(d)) return ++p_, unary();
        if (c == '&' && d != '&') return ++p_, unary();
        return power(postfix(primary()));
    }
    const Node* power(const Node* n) {
        const size_t before = p_;
        blanks();
        if (take("**")) {
            spaces();
            return make(Node::call, "**", {n, unary()});
        }
        p_ = before;
        return n;
    }

    // The sign between two values here, and how tight it binds
    std::pair<std::string, int> sign() const {
        static const std::pair<const char*, int> all[] = {{"||", 1}, {"&&", 2}, {"<=>", 4}, {"===", 4}, {"==", 4}, {"=~", 4}, {"!=", 4}, {"!~", 4}, {"<<", 8}, {">>", 8}, {"<=", 5}, {">=", 5}, {"<", 5}, {">", 5},
                                                          {"|", 6}, {"^", 6}, {"&", 7}, {"+", 9}, {"-", 9}, {"*", 10}, {"/", 10}, {"%", 10}};
        for (const auto& [is, tight] : all) {
            if (!sees(is)) continue;
            const char behind = at(p_ + std::strlen(is));
            if (behind == '=' && tight != 4 && tight != 5) return {"", 0};                                 // a += 1
            if (std::string(is) == "|" && no_pipe_ > 0) return {"", 0};
            if (std::string(is) == "&" && behind == '.') return {"", 0};
            return {is, tight};
        }
        return {"", 0};
    }
    const Node* binary(int least) {
        const Deeper deeper(depth_);
        const Node* n = unary();
        for (;;) {
            const size_t before = p_;
            blanks();
            const auto [is, tight] = sign();
            if (is.empty() || tight < least) {
                // "a" in one line, and "&& b" in the next
                if (now() == '\n') {
                    const size_t texts = after_texts_;
                    spaces();
                    if ((sees("&&") || sees("||")) && at(p_ + 2) != '=' && (sees("&&") ? 2 : 1) >= least && no_pipe_ == 0 && at(p_ + 2) == ' ') continue;
                    after_texts_ = texts;
                }
                p_ = before;
                return n;
            }
            p_ += is.size();
            spaces();
            const Node* b = binary(tight + 1);
            if (tight < 9) b = assigned(b);  // a && b = 1
            if (is == "||" || is == "&&") n = make(is == "||" ? Node::either : Node::both, "", {n, b});
            else if (is == "!=") n = make(Node::negated, "", {make(Node::call, "==", {n, b})});
            else if (is == "!~") n = make(Node::negated, "", {make(Node::call, "=~", {n, b})});
            else n = make(Node::call, is, {n, b});
        }
    }
    const Node* ternary() {
        const Node* n = binary(1);
        const size_t before = p_;
        blanks();
        if (now() == '.' && at(p_ + 1) == '.') {
            const std::string is = at(p_ + 2) == '.' ? "..." : "..";
            p_ += is.size();
            blanks();
            const bool open = now() == ')' || now() == ']' || now() == '\n' || now() == ',' || word_here("then");
            return make(Node::range, is, {n, open ? make(Node::nil) : binary(1)});
        }
        if (now() == '?') {
            ++p_;
            spaces();
            const Node* a = expression();
            spaces();
            if (now() != ':') throw Lost();
            ++p_;
            spaces();
            return make(Node::when, "", {n, a, expression()});
        }
        p_ = before;
        return n;
    }

    bool target(const Node* n) {
        if (n->kind == Node::variable) return n->is != "__FILE__";
        if (n->kind == Node::constant) return true;
        return n->kind == Node::call && !n->block && (n->is == "[]" || (n->kids.size() == 1 && n->more != "(" && letter(n->is[0]) && n->is.back() != '?' && n->is.back() != '!'));
    }
    // "a" in "a = 1" is no call.
    const Node* as_target(const Node* n) {
        if (n->kind == Node::call && n->kids.size() == 1 && n->kids[0]->kind == Node::none) {
            known_.insert(n->is);
            return make(Node::variable, n->is);
        }
        return n;
    }
    const Node* expression() {
        const Deeper deeper(depth_);
        return assigned(ternary());
    }
    const Node* assigned(const Node* n) {
        if (!target(n)) return n;
        const size_t before = p_;
        blanks();
        {
            std::string is;
            bool found = false;
            if (now() == '=' && at(p_ + 1) != '=' && at(p_ + 1) != '~' && at(p_ + 1) != '>') found = true, ++p_;
            else
                for (const char* sign : {"||=", "&&=", "<<=", ">>=", "**=", "+=", "-=", "*=", "/=", "%=", "|=", "&=", "^="})
                    if (!found && take(sign)) found = true, is = std::string(sign, std::strlen(sign) - 1);
            if (found) {
                n = as_target(n);
                spaces();
                const Node* value;
                if (now() == '*' && at(p_ + 1) != '*') value = make(Node::list, "", {argument()});
                else value = expression();
                const size_t behind = p_;
                blanks();
                if (now() == ',' && lists_ && is.empty()) {
                    Kids all = {value};
                    while (now() == ',') {
                        ++p_;
                        spaces();
                        all.push_back(argument());
                        blanks();
                    }
                    value = make(Node::list, "", std::move(all));
                } else if (take_word("rescue")) {
                    blanks();
                    value = make(Node::attempt, "", {value, make(Node::handler, "", {make(Node::list), make(Node::none), expression()}), make(Node::none), make(Node::none)});
                } else p_ = behind;
                return make(Node::assign, is, {n, value});
            }
        }
        p_ = before;
        return n;
    }

    // not, and, or
    const Node* low(const Node* first) {
        const auto one = [&] { return take_word("not") ? (blanks(), make(Node::negated, "", {expression()})) : expression(); };
        const Node* n = first ? first : one();
        for (;;) {
            const size_t before = p_;
            blanks();
            const bool both = word_here("and");
            if (!take_word("and") && !take_word("or")) {
                p_ = before;
                return n;
            }
            spaces();
            n = make(both ? Node::both : Node::either, "", {n, one()});
        }
    }

    // "a, b = 1, 2"
    bool many_here() const {
        bool comma = false;
        int depth = 0;
        for (size_t i = p_; i < s_.size(); ++i) {
            const char c = s_[i];
            if (c == '(' || c == '[') ++depth;
            else if (c == ')' || c == ']') {
                if (--depth < 0) return false;
            } else if (c == ',' && (depth == 0 || (depth == 1 && now() == '('))) comma = true;
            else if (c == '=' && depth == 0) return comma && at(i + 1) != '=' && at(i + 1) != '~' && at(i + 1) != '>' && std::strchr("+-*/|&<>!%^", s_[i - 1]) == nullptr;
            else if (c == ' ' && depth == 0 && i > p_ && in_word(s_[i - 1]) && (in_word(at(i + 1)) || at(i + 1) == ':' || at(i + 1) == '"' || at(i + 1) == '\'')) return false;
            else if (c == '\n' && comma && depth == 0 && s_.find_last_not_of(" \t\r\n", i) != std::string::npos && s_[s_.find_last_not_of(" \t\r\n", i)] == ',') continue;
            else if (!in_word(c) && !blank(c) && !std::strchr("@$.*:'\",", c)) return false;
        }
        return false;
    }
    Kids targets(char close) {
        Kids all;
        for (;;) {
            blanks();
            if (now() == close) break;
            if (now() == '(') ++p_, all.push_back(make(Node::many, "", targets(')'))), ++p_;
            else {
                const bool star = now() == '*';
                if (star) ++p_;
                if (star && !in_word(now()) && now() != '@') all.push_back(make(Node::splat));
                else {
                    const Node* n = as_target(postfix(primary()));
                    all.push_back(star ? make(Node::splat, "", {n}) : n);
                }
            }
            blanks();
            if (now() != ',') break;
            ++p_;
            spaces();
        }
        return all;
    }

    const Node* modified(const Node* n) {
        for (;;) {
            blanks();
            if (take_word("if")) spaces(), n = make(Node::when, "", {low(nullptr), n, make(Node::none)});
            else if (take_word("unless")) spaces(), n = make(Node::when, "", {make(Node::negated, "", {low(nullptr)}), n, make(Node::none)});
            else if (word_here("while") || word_here("until")) {
                const bool turned = take_word("until");
                if (!turned) take_word("while");
                blanks();
                n = make(Node::loop, turned ? "until" : "", {low(nullptr), n}, n->kind == Node::attempt && n->is == "begin" ? "do" : "");
            } else if (take_word("rescue")) {
                blanks();
                n = make(Node::attempt, "", {n, make(Node::handler, "", {make(Node::list), make(Node::none), expression()}), make(Node::none), make(Node::none)});
            } else return n;
        }
    }
    const Node* statement() {
        const Deeper deeper(depth_);
        const bool lists = std::exchange(lists_, true);
        const Node* n;
        if (now() == '*' || ((letter(now()) || now() == '@' || now() == '$' || now() == '(') && many_here())) {
            Kids all = targets('=');
            if (!take("=")) throw Lost();
            spaces();
            Kids values;
            for (;;) {
                values.push_back(argument());
                blanks();
                if (now() != ',') break;
                ++p_;
                spaces();
            }
            n = make(Node::assign, "", {make(Node::many, "", std::move(all)), values.size() == 1 && values[0]->kind != Node::splat ? values[0] : make(Node::list, "", std::move(values))});
        } else n = low(nullptr);
        // {a: 1} => {a:} and a in [1]
        blanks();
        if (take("=>")) {
            spaces();
            const bool pattern = std::exchange(in_pattern_, true);
            Kids parts = arguments_here();
            in_pattern_ = pattern;
            const Node* what = parts[0];
            bind(what);
            n = make(Node::choose, "", {n, make(Node::fits, "", {what, make(Node::yes), make(Node::body)}), make(Node::none)});
        }
        n = modified(n);
        lists_ = lists;
        return n;
    }
    void end_of_statement() {
        blanks();
        if (now() != '\n' && now() != ';' && now() != '}' && now() != ')' && p_ < s_.size() && !ends_here({"end", "else", "elsif", "when", "in", "rescue", "ensure", "then"})) throw Lost();
    }

    RubyProgram& into_;
    std::string s_;
    size_t p_ = 0, after_texts_ = 0;  // where the lines of << end that this line has
    std::set<std::string> known_;     // variables
    int no_do_ = 0, no_pipe_ = 0;     // "do" and "|" belong to something further out
    bool closed_ = false, lists_ = false, in_pattern_ = false;
    int depth_ = 0;
    const int inside_;  // of how many #{}
};

RubyProgram::RubyProgram(const std::string& code) {
    std::string text = code.compare(0, 3, "\xEF\xBB\xBF") == 0 ? code.substr(3) : code;
    if (text.rfind("__END__\n", 0) == 0) text.clear();
    if (const size_t end = text.find("\n__END__\n"); end != std::string::npos) text.resize(end + 1);
    else if (text.size() > 8 && text.compare(text.size() - 8, 8, "\n__END__") == 0) text.resize(text.size() - 7);
    all_ = RubyParser(*this, std::move(text)).program();
}

}  // namespace rse
