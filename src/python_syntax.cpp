// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "python_syntax.hpp"

#include <cctype>
#include <initializer_list>
#include <set>
#include <stdexcept>
#include <utility>

namespace rse {

using Node = PythonNode;

namespace {

struct Token {
    enum Kind { word, number, text, filled, sign, line, in, out, end } kind = end;
    std::string is;
};

bool letter(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || static_cast<unsigned char>(c) > 127; }
bool digit(char c) { return c >= '0' && c <= '9'; }

void add_letter(std::string& out, unsigned long c) {
    if (c < 0x80) out += static_cast<char>(c);
    else if (c < 0x800) out += static_cast<char>(0xC0 | (c >> 6)), out += static_cast<char>(0x80 | (c & 63));
    else if (c < 0x10000) out += static_cast<char>(0xE0 | (c >> 12)), out += static_cast<char>(0x80 | ((c >> 6) & 63)), out += static_cast<char>(0x80 | (c & 63));
    else out += static_cast<char>(0xF0 | ((c >> 18) & 7)), out += static_cast<char>(0x80 | ((c >> 12) & 63)), out += static_cast<char>(0x80 | ((c >> 6) & 63)), out += static_cast<char>(0x80 | (c & 63));
}

// The escape behind the "\" at `i`, which ends on its last letter
void add_escape(std::string& out, const std::string& s, size_t& i, size_t end) {
    const char c = i + 1 < end ? s[++i] : '\\';
    const size_t digits = c == 'x' ? 2 : c == 'u' ? 4 : c == 'U' ? 8 : 0;
    if (c == '\n') return;
    if (digits) {
        size_t n = 0;
        while (n < digits && i + 1 + n < end && std::isxdigit(static_cast<unsigned char>(s[i + 1 + n]))) ++n;
        if (n) add_letter(out, std::stoul(s.substr(i + 1, n), nullptr, 16)), i += n;
        return;
    }
    if (c >= '0' && c <= '7') {
        size_t n = 1;
        while (n < 3 && i + n < end && s[i + n] >= '0' && s[i + n] <= '7') ++n;
        add_letter(out, std::stoul(s.substr(i, n), nullptr, 8)), i += n - 1;
        return;
    }
    const std::string from = "ntrabfv", to = "\n\t\r\a\b\f\v";
    if (const size_t at = from.find(c); at != std::string::npos) out += to[at];
    else if (c == '\\' || c == '"' || c == '\'') out += c;
    else out += '\\', out += c;
}

// Where the text that starts with the quotes at `i` ends, behind them
size_t behind_quotes(const std::string& s, size_t i) {
    const size_t signs = s.compare(i, 3, std::string(3, s[i])) == 0 ? 3 : 1;
    const std::string sign(signs, s[i]);
    for (size_t at = i + signs; at < s.size(); ++at) {
        if (s[at] == '\\') ++at;
        else if (signs == 1 && s[at] == '\n') return at;
        else if (s.compare(at, signs, sign) == 0) return at + signs;
    }
    return s.size();
}

// The same for f"...", where Python 3.12 takes the same quotes again between { and }
size_t behind_filled(const std::string& s, size_t i) {
    const size_t signs = s.compare(i, 3, std::string(3, s[i])) == 0 ? 3 : 1;
    const std::string sign(signs, s[i]);
    int depth = 0;
    for (size_t at = i + signs; at < s.size(); ++at) {
        if (s[at] == '\\') ++at;
        else if (depth == 0 && s.compare(at, signs, sign) == 0) return at + signs;
        else if (depth == 0 && s.compare(at, 2, "{{") == 0) ++at;
        else if (depth > 0 && (s[at] == '"' || s[at] == '\'')) at = behind_quotes(s, at) - 1;
        else if (s[at] == '{') ++depth;
        else if (s[at] == '}' && depth > 0) --depth;
        else if (signs == 1 && s[at] == '\n' && depth == 0) return at;
    }
    return behind_quotes(s, i);
}

std::vector<Token> tokens_of(const std::string& code) {
    std::vector<Token> out;
    std::vector<size_t> indents = {0};
    int depth = 0;
    bool fresh = true;
    for (size_t i = 0; i < code.size();) {
        if (fresh && depth == 0) {
            size_t in = 0;
            for (; i < code.size() && (code[i] == ' ' || code[i] == '\t' || code[i] == '\f'); ++i) in = code[i] == '\t' ? (in / 8 + 1) * 8 : in + 1;
            if (i >= code.size()) break;
            if (code[i] == '\n' || code[i] == '\r' || code[i] == '#') {
                while (i < code.size() && code[i] != '\n') ++i;
                ++i;
                continue;
            }
            if (in > indents.back()) indents.push_back(in), out.push_back({Token::in, ""});
            while (in < indents.back()) indents.pop_back(), out.push_back({Token::out, ""});
            fresh = false;
        }
        const char c = code[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f') {
            ++i;
        } else if (c == '#') {
            while (i < code.size() && code[i] != '\n') ++i;
        } else if (c == '\\' && i + 1 < code.size() && (code[i + 1] == '\n' || code[i + 1] == '\r')) {
            i += code[i + 1] == '\r' ? 3 : 2;
        } else if (c == '\n') {
            if (depth == 0) out.push_back({Token::line, ""}), fresh = true;
            ++i;
        } else if (letter(c) && !digit(c)) {
            size_t end = i;
            while (end < code.size() && letter(code[end])) ++end;
            const std::string word = code.substr(i, end - i);
            if (end < code.size() && (code[end] == '"' || code[end] == '\'') && word.size() < 3 && word.find_first_not_of("rRbBuUfFtT") == std::string::npos) {
                const bool raw = word.find_first_of("rR") != std::string::npos, filled = word.find_first_of("fFtT") != std::string::npos;
                const size_t behind = filled ? behind_filled(code, end) : behind_quotes(code, end), signs = code.compare(end, 3, std::string(3, code[end])) == 0 ? 3 : 1;
                const size_t from = end + signs, to = behind >= from + signs ? behind - signs : behind;
                std::string is;
                if (filled) is = (raw ? "r" : "-") + code.substr(from, to - from);
                else
                    for (size_t at = from; at < to; ++at)
                        if (code[at] == '\\' && !raw) add_escape(is, code, at, to);
                        else is += code[at];
                out.push_back({filled ? Token::filled : Token::text, is});
                i = behind;
            } else out.push_back({Token::word, word}), i = end;
        } else if (c == '"' || c == '\'') {
            const size_t behind = behind_quotes(code, i), signs = code.compare(i, 3, std::string(3, c)) == 0 ? 3 : 1;
            const size_t from = i + signs, to = behind >= from + signs ? behind - signs : behind;
            std::string is;
            for (size_t at = from; at < to; ++at)
                if (code[at] == '\\') add_escape(is, code, at, to);
                else is += code[at];
            out.push_back({Token::text, is});
            i = behind;
        } else if (digit(c) || (c == '.' && i + 1 < code.size() && digit(code[i + 1]))) {
            size_t end = i;
            while (end < code.size() && (letter(code[end]) || code[end] == '.' || ((code[end] == '-' || code[end] == '+') && (code[end - 1] == 'e' || code[end - 1] == 'E') && code.compare(i, 2, "0x") != 0))) ++end;
            out.push_back({Token::number, code.substr(i, end - i)}), i = end;
        } else {
            std::string sign(1, c);
            for (const char* longer : {"**=", "//=", ">>=", "<<=", "...", "!=", "==", "<=", ">=", "->", ":=", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "@=", "**", "//", "<<", ">>", "<>"})
                if (const std::string s = longer; code.compare(i, s.size(), s) == 0) {
                    sign = s;
                    break;
                }
            if (sign == "(" || sign == "[" || sign == "{") ++depth;
            if ((sign == ")" || sign == "]" || sign == "}") && depth > 0) --depth;
            out.push_back({Token::sign, sign}), i += sign.size();
        }
    }
    if (!out.empty() && out.back().kind != Token::line) out.push_back({Token::line, ""});
    for (; indents.size() > 1; indents.pop_back()) out.push_back({Token::out, ""});
    out.push_back({Token::end, ""});
    return out;
}

struct Wrong : std::runtime_error {
    Wrong() : std::runtime_error("syntax") {}
};

}  // namespace

class PythonParser {
public:
    PythonParser(PythonProgram& program, const std::string& code, int depth = 0) : program_(program), tokens_(tokens_of(code)), depth_(depth) {}

    const Node* file() {
        Node* all = make(Node::block);
        while (now().kind != Token::end) statement(*all);
        return all;
    }
    // For f"{...}". The rest behind the expression is "!r", ":>10" or "=".
    const Node* only_expression() { return expressions(); }

private:
    Node* make(Node::Kind kind, std::string text = "", std::vector<const Node*> kids = {}) {
        program_.nodes_.push_back({kind, std::move(text), "", std::move(kids), false});
        return &program_.nodes_.back();
    }
    const Token& now() const { return tokens_[at_]; }
    const Token& then(size_t n = 1) const { return tokens_[std::min(at_ + n, tokens_.size() - 1)]; }
    bool is(const char* sign) const { return now().kind == Token::sign && now().is == sign; }
    bool word(const char* w) const { return now().kind == Token::word && now().is == w; }
    void go() {
        if (at_ + 1 < tokens_.size()) ++at_;
    }
    bool take(const char* sign) { return is(sign) && (go(), true); }
    bool take_word(const char* w) { return word(w) && (go(), true); }
    void need(const char* sign) {
        if (!take(sign)) throw Wrong();
    }
    std::string need_name() {
        if (now().kind != Token::word) throw Wrong();
        const std::string name = now().is;
        go();
        return name;
    }
    struct Deeper {
        int& n;
        explicit Deeper(int& of) : n(of) {
            if (++n > 150) --n, throw Wrong();
        }
        ~Deeper() { --n; }
    };

    // ---- expressions

    const Node* expression() {
        const Deeper deeper(depth_);
        if (take_word("lambda")) {
            const Node* takes = parameters(":");
            need(":");
            return make(Node::lambda, "", {takes, expression()});
        }
        if (now().kind == Token::word && then().kind == Token::sign && then().is == ":=") {
            const std::string name = need_name();
            go();
            return make(Node::assigned_in, name, {expression()});
        }
        const Node* a = any_of();
        if (!word("if")) return a;
        go();
        const Node* condition = any_of();
        if (!take_word("else")) throw Wrong();
        return make(Node::choice, "", {condition, a, expression()});
    }
    const Node* any_of() {
        const Node* a = all_of();
        while (take_word("or")) a = make(Node::either, "", {a, all_of()});
        return a;
    }
    const Node* all_of() {
        const Node* a = not_this();
        while (take_word("and")) a = make(Node::both, "", {a, not_this()});
        return a;
    }
    const Node* not_this() {
        const Deeper deeper(depth_);
        if (take_word("not")) return make(Node::negated, "", {not_this()});
        const Node* a = operations(0);
        Node* all = nullptr;
        for (;;) {
            std::string how;
            if (now().kind == Token::sign && (is("==") || is("!=") || is("<") || is(">") || is("<=") || is(">="))) how = now().is, go();
            else if (take_word("in")) how = "in";
            else if (word("not") && then().kind == Token::word && then().is == "in") go(), go(), how = "not in";
            else if (take_word("is")) how = take_word("not") ? "is not" : "is";
            else break;
            if (!all) all = make(Node::compared, "", {a});
            all->kids.push_back(make(Node::text, how));
            all->kids.push_back(operations(0));
        }
        return all ? all : a;
    }
    const Node* operations(size_t level) {
        static const std::vector<std::vector<std::string>> levels = {{"|"}, {"^"}, {"&"}, {"<<", ">>"}, {"+", "-"}, {"*", "/", "//", "%", "@"}};
        if (level == levels.size()) return one();
        const Node* a = operations(level + 1);
        while (now().kind == Token::sign) {
            const std::string sign = now().is;
            bool any = false;
            for (const auto& s : levels[level]) any |= s == sign;
            if (!any) break;
            go();
            a = make(Node::operation, sign, {a, operations(level + 1)});
        }
        return a;
    }
    const Node* one() {
        const Deeper deeper(depth_);
        if (take("-")) return make(Node::minus, "", {one()});
        if (take("+") || take("~")) return one();
        if (take_word("await")) return one();
        const Node* a = primary();
        if (take("**")) return make(Node::operation, "**", {a, one()});
        return a;
    }
    const Node* primary() {
        const Node* a = atom();
        for (;;) {
            if (take(".")) a = make(Node::attribute, need_name(), {a});
            else if (is("(")) a = call_of(a);
            else if (take("[")) {
                const Node* at = subscript();
                if (is(",")) {
                    Node* many = make(Node::tuple, "", {at});
                    while (take(","))
                        if (!is("]")) many->kids.push_back(subscript());
                    at = many;
                }
                need("]");
                a = make(Node::index, "", {a, at});
            } else return a;
        }
    }
    const Node* subscript() {
        const Node* parts[3] = {nullptr, nullptr, nullptr};
        size_t n = 0;
        bool colon = false;
        for (; n < 3; ++n) {
            if (!is(":") && !is("]") && !is(",")) parts[n] = starred();
            if (!take(":")) break;
            colon = true;
        }
        if (!colon) {
            if (!parts[0]) throw Wrong();
            return parts[0];
        }
        const Node* missing = make(Node::none);
        return make(Node::slice, "", {parts[0] ? parts[0] : missing, parts[1] ? parts[1] : missing, parts[2] ? parts[2] : missing});
    }
    void arguments(Node& out, const char* close) {
        while (!take(close)) {
            if (take("*")) out.kids.push_back(make(Node::argument, "*", {expression()}));
            else if (take("**")) out.kids.push_back(make(Node::argument, "**", {expression()}));
            else if (now().kind == Token::word && then().kind == Token::sign && then().is == "=") {
                const std::string name = need_name();
                go();
                out.kids.push_back(make(Node::argument, name, {expression()}));
            } else {
                const Node* a = expression();
                if (word("for") || word("async")) a = comprehension("list", {a});
                out.kids.push_back(make(Node::argument, "", {a}));
            }
            if (!take(",") && !is(close)) throw Wrong();
        }
    }
    const Node* call_of(const Node* what) {
        go();
        Node* out = make(Node::call, "", {what});
        arguments(*out, ")");
        return out;
    }
    const Node* comprehension(const char* kind, std::vector<const Node*> gives) {
        Node* out = make(Node::comprehension, kind, {make(Node::tuple, "", std::move(gives))});
        while (word("for") || word("async")) {
            take_word("async");
            go();
            Node* part = make(Node::part, "", {targets()});
            if (!take_word("in")) throw Wrong();
            part->kids.push_back(any_of());
            while (take_word("if")) part->kids.push_back(any_of());
            out->kids.push_back(part);
        }
        return out;
    }
    // "a, b" in front of "in" or "="
    const Node* targets() {
        const Node* a = take("*") ? make(Node::star, "", {primary()}) : operations(0);
        if (!is(",")) return a;
        Node* all = make(Node::tuple, "", {a});
        while (take(",")) {
            if (word("in") || is("=")) break;
            all->kids.push_back(take("*") ? make(Node::star, "", {primary()}) : operations(0));
        }
        return all;
    }
    const Node* starred() { return take("*") ? make(Node::star, "", {operations(0)}) : expression(); }
    // "a, b" as a value
    const Node* expressions() {
        if (take_word("yield")) {
            yields_ = true;
            const char* from = take_word("from") ? "from" : "";
            const bool alone = now().kind == Token::line || is(")") || is("=");
            return make(Node::yield, from, {alone ? make(Node::none) : expressions()});
        }
        const Node* a = starred();
        if (!is(",")) return a;
        Node* all = make(Node::tuple, "", {a});
        while (take(",")) {
            if (now().kind == Token::line || is("=") || is(")") || is("]") || is("}") || is(":") || is(";") || now().kind == Token::end) break;
            all->kids.push_back(starred());
        }
        return all;
    }
    const Node* atom() {
        const Deeper deeper(depth_);
        const Token token = now();
        if (token.kind == Token::word) {
            static const std::set<std::string> others = {"if", "else", "for", "in", "is", "and", "or", "import", "from", "def", "class", "while", "with", "as", "return", "del", "try", "except", "finally", "raise", "pass"};
            if (others.count(token.is)) throw Wrong();
            go();
            if (token.is == "None") return make(Node::none);
            if (token.is == "True") return make(Node::yes);
            if (token.is == "False") return make(Node::no);
            return make(Node::name, token.is);
        }
        if (token.kind == Token::number) return go(), make(Node::number, token.is);
        if (token.kind == Token::text || token.kind == Token::filled) {
            Node* all = nullptr;
            const Node* first = nullptr;
            for (; now().kind == Token::text || now().kind == Token::filled; go()) {
                const Node* part = now().kind == Token::text ? make(Node::text, now().is) : filled(now().is);
                if (!first) first = part;
                else {
                    if (!all) all = make(Node::filled, "", {first});
                    all->kids.push_back(part);
                }
            }
            return all ? all : first;
        }
        if (take("(")) {
            if (take(")")) return make(Node::tuple);
            const Node* a = expressions();
            if (word("for") || word("async")) a = comprehension("list", {a});
            need(")");
            return a;
        }
        if (take("[")) {
            Node* all = make(Node::list);
            while (!take("]")) {
                const Node* a = starred();
                if (word("for") || word("async")) {
                    a = comprehension("list", {a});
                    need("]");
                    return a;
                }
                all->kids.push_back(a);
                if (!take(",") && !is("]")) throw Wrong();
            }
            return all;
        }
        if (take("{")) {
            Node* all = make(Node::dict);
            bool set = false;
            while (!take("}")) {
                if (take("**")) {
                    all->kids.push_back(make(Node::none, "**"));
                    all->kids.push_back(operations(0));
                } else {
                    const Node* a = starred();
                    if (take(":")) {
                        const Node* b = expression();
                        if (word("for") || word("async")) {
                            a = comprehension("dict", {a, b});
                            need("}");
                            return a;
                        }
                        all->kids.push_back(a), all->kids.push_back(b);
                    } else {
                        if (word("for") || word("async")) {
                            a = comprehension("list", {a});
                            need("}");
                            return a;
                        }
                        set = true;
                        all->kids.push_back(a);
                    }
                }
                if (!take(",") && !is("}")) throw Wrong();
            }
            if (set) all->kind = Node::list;
            return all;
        }
        if (take("...")) return make(Node::none);
        throw Wrong();
    }
    const Node* filled(const std::string& marked) {
        const bool raw = marked[0] == 'r';
        const std::string s = marked.substr(1);
        Node* all = make(Node::filled);
        std::string plain;
        for (size_t i = 0; i < s.size(); ++i) {
            if ((s[i] == '{' || s[i] == '}') && i + 1 < s.size() && s[i + 1] == s[i]) plain += s[i++];
            else if (s[i] == '{') {
                int depth = 0;
                size_t end = i, shape = std::string::npos;
                for (; end < s.size(); ++end) {
                    if (s[end] == '"' || s[end] == '\'') {
                        end = behind_quotes(s, end) - 1;
                        continue;
                    }
                    if (s[end] == '{' || s[end] == '(' || s[end] == '[') ++depth;
                    else if ((s[end] == '}' || s[end] == ')' || s[end] == ']') && --depth == 0) break;
                    else if (depth == 1 && shape == std::string::npos && (s[end] == ':' || (s[end] == '!' && s.compare(end, 2, "!=") != 0))) shape = end;
                }
                if (!plain.empty()) all->kids.push_back(make(Node::text, std::exchange(plain, "")));
                std::string inside = s.substr(i + 1, std::min(shape, std::min(end, s.size())) - i - 1);
                while (!inside.empty() && (inside.back() == ' ' || inside.back() == '=')) inside.pop_back();
                try {
                    const Deeper deeper(depth_);
                    all->kids.push_back(PythonParser(program_, "(" + inside + ")", depth_).only_expression());
                } catch (const Wrong&) {
                    all->kids.push_back(make(Node::name, "?"));
                }
                i = end;
            } else if (s[i] == '\\' && !raw) add_escape(plain, s, i, s.size());
            else plain += s[i];
        }
        if (!plain.empty() || all->kids.empty()) all->kids.push_back(make(Node::text, plain));
        return all;
    }

    // ---- statements

    const Node* parameters(const char* close) {
        Node* all = make(Node::parameters);
        while (!is(close)) {
            if (take("/")) {
            } else {
                const std::string stars = take("**") ? "**" : take("*") ? "*" : "";
                std::string name = stars;
                if (now().kind == Token::word) name += need_name();
                else if (stars != "*") throw Wrong();
                if (close[0] == ')' && take(":")) expression();
                Node* one = make(Node::parameter, name);
                if (take("=")) one->kids.push_back(expression());
                all->kids.push_back(one);
            }
            if (!take(",") && !is(close)) throw Wrong();
        }
        return all;
    }

    // What stands behind ":"
    const Node* body() {
        const Deeper deeper(depth_);
        need(":");
        Node* all = make(Node::block);
        if (now().kind != Token::line) {
            simple(*all);
            return all;
        }
        go();
        if (now().kind != Token::in) return all;
        go();
        while (now().kind != Token::out && now().kind != Token::end) statement(*all);
        if (now().kind == Token::out) go();
        return all;
    }

    // One statement, or what can be read of it
    void statement(Node& into) {
        const size_t from = at_;
        const int depth = depth_;
        try {
            const Deeper deeper(depth_);
            compound(into);
        } catch (const Wrong&) {
            depth_ = depth;
            at_ = std::max(at_, from);
            while (now().kind != Token::line && now().kind != Token::end) go();
            if (now().kind == Token::line) go();
            if (depth_ > 140 && now().kind != Token::end) {
                at_ = tokens_.size() - 1;
                return;
            }
            // "else:" of something that could not be read
            if (now().kind == Token::in) {
                go();
                while (now().kind != Token::out && now().kind != Token::end) statement(into);
                if (now().kind == Token::out) go();
            } else if (now().kind == Token::out && at_ == from) go();
        }
        if (at_ == from) go();
    }

    void compound(Node& into) {
        std::vector<const Node*> decorators;
        while (is("@")) {
            go();
            decorators.push_back(expression());
            if (now().kind == Token::line) go();
        }
        if (now().kind == Token::in) return go();  // where nothing asks for it
        if (word("async")) go();
        if (take_word("if")) return into.kids.push_back(condition());
        if (take_word("while")) {
            const Node* test = expression();
            Node* out = make(Node::loop, "", {test, body()});
            if (take_word("else")) body();
            return into.kids.push_back(out);
        }
        if (take_word("for")) {
            const Node* target = targets();
            if (!take_word("in")) throw Wrong();
            const Node* source = expressions();
            Node* out = make(Node::each, "", {target, source, body()});
            if (take_word("else")) out->kids.push_back(body());
            return into.kids.push_back(out);
        }
        if (take_word("try")) {
            Node* out = make(Node::attempt, "", {body()});
            while (word("except") || word("else") || word("finally")) {
                const std::string kind = need_name();
                if (kind == "except") {
                    take("*");
                    Node* handler = make(Node::handler, "", {is(":") ? make(Node::none) : expressions()});
                    if (take_word("as")) handler->is = need_name();
                    handler->kids.push_back(body());
                    out->kids.push_back(handler);
                } else {
                    Node* more = make(Node::block, kind);
                    more->kids.push_back(body());
                    out->kids.push_back(more);
                }
            }
            return into.kids.push_back(out);
        }
        if (take_word("with")) {
            Node* out = make(Node::with);
            // "with (a as b, c as d):"
            size_t behind = 0;
            if (is("(")) {
                int depth = 0;
                for (size_t i = at_; i < tokens_.size() && tokens_[i].kind != Token::line; ++i)
                    if (tokens_[i].kind == Token::sign) {
                        depth += tokens_[i].is == "(" || tokens_[i].is == "[" || tokens_[i].is == "{" ? 1 : tokens_[i].is == ")" || tokens_[i].is == "]" || tokens_[i].is == "}" ? -1 : 0;
                        if (depth == 0) {
                            if (i + 1 < tokens_.size() && tokens_[i + 1].kind == Token::sign && tokens_[i + 1].is == ":") behind = i;
                            break;
                        }
                    }
            }
            if (behind) go();
            do {
                if (behind && is(")")) break;
                Node* part = make(Node::part, "", {expression()});
                if (take_word("as")) part->kids.push_back(primary());
                out->kids.push_back(part);
            } while (take(","));
            if (behind) need(")");
            out->kids.push_back(body());
            return into.kids.push_back(out);
        }
        if (take_word("def")) {
            const std::string name = need_name();
            if (take("[")) {  // def a[T](b)
                while (!is("]") && now().kind != Token::line) go();
                need("]");
            }
            need("(");
            const Node* takes = parameters(")");
            need(")");
            if (take("->")) expression();
            const bool outer = std::exchange(yields_, false);
            Node* out = make(Node::function, name, {takes, body()});
            out->yields = std::exchange(yields_, outer);
            out->kids.insert(out->kids.end(), decorators.begin(), decorators.end());
            return into.kids.push_back(out);
        }
        if (take_word("class")) {
            const std::string name = need_name();
            if (take("[")) {
                while (!is("]") && now().kind != Token::line) go();
                need("]");
            }
            Node* bases = make(Node::call, "", {make(Node::none)});
            if (take("(")) arguments(*bases, ")");
            Node* out = make(Node::type, name, {bases, body()});
            out->kids.insert(out->kids.end(), decorators.begin(), decorators.end());
            return into.kids.push_back(out);
        }
        if (word("match") && then().kind != Token::line && !(then().kind == Token::sign && then().is != "(" && then().is != "[" && then().is != "-" && then().is != "*")) {
            const size_t from = at_;
            try {
                go();
                const Node* value = expressions();
                if (is(":") && then().kind == Token::line && then(2).kind == Token::in) {
                    go(), go(), go();
                    Node* out = make(Node::match, "", {value});
                    while (take_word("case")) {
                        const Node* pattern = expressions();
                        while (take_word("as")) need_name();
                        const Node* test = take_word("if") ? expression() : make(Node::none);
                        out->kids.push_back(make(Node::handler, "", {pattern, test, body()}));
                    }
                    if (now().kind != Token::out) throw Wrong();
                    go();
                    return into.kids.push_back(out);
                }
            } catch (const Wrong&) {
            }
            at_ = from;
        }
        simple(into);
    }
    const Node* condition() {
        const Deeper deeper(depth_);
        const Node* test = expression();
        Node* out = make(Node::when, "", {test, body()});
        if (take_word("elif")) out->kids.push_back(condition());
        else if (word("else") && then().kind == Token::sign && then().is == ":") go(), out->kids.push_back(body());
        return out;
    }

    // Statements of one line, with ";" between them
    void simple(Node& into) {
        do {
            if (now().kind == Token::line) break;
            into.kids.push_back(small());
        } while (take(";"));
        if (now().kind != Token::line && now().kind != Token::end) throw Wrong();
        if (now().kind == Token::line) go();
    }
    const Node* small() {
        const auto behind = [&] { return now().kind == Token::line || now().kind == Token::end || is(";"); };
        if (take_word("return")) return make(Node::give, "", {behind() ? make(Node::none) : expressions()});
        if (take_word("raise")) {
            Node* out = make(Node::raise);
            if (!behind()) out->kids.push_back(expression());
            if (take_word("from")) expression();
            while (take(",")) expression();
            return out;
        }
        if (take_word("pass")) return make(Node::nothing);
        if (take_word("break")) return make(Node::stop);
        if (take_word("continue")) return make(Node::next);
        if (take_word("import")) {
            Node* all = make(Node::block);
            do {
                Node* one = make(Node::import, need_name());
                one->more = one->is;
                while (take(".")) one->is += "." + need_name();
                if (take_word("as")) one->more = need_name(), one->kids.push_back(make(Node::none));
                all->kids.push_back(one);
            } while (take(","));
            return all;
        }
        if (take_word("from")) {
            Node* all = make(Node::from);
            while (is(".") || is("...")) all->is += now().is, go();
            if (!word("import")) {
                all->is += need_name();
                while (take(".")) all->is += "." + need_name();
            }
            if (!take_word("import")) throw Wrong();
            const bool brackets = take("(");
            do {
                if (brackets && is(")")) break;
                Node* one = make(Node::import, take("*") ? "*" : need_name());
                one->more = take_word("as") ? need_name() : one->is;
                all->kids.push_back(one);
            } while (take(","));
            if (brackets) need(")");
            return all;
        }
        if (take_word("global") || take_word("nonlocal")) {
            Node* all = make(Node::global);
            do all->kids.push_back(make(Node::name, need_name()));
            while (take(","));
            return all;
        }
        if (word("del") && then().kind == Token::word) return go(), make(Node::remove, "", {expressions()});
        if (take_word("assert")) {
            const Node* test = expression();
            if (take(",")) expression();
            return make(Node::expression, "", {test});
        }
        const Node* a = expressions();
        if (is("=")) {
            Node* all = make(Node::assign, "", {a});
            while (take("=")) all->kids.push_back(expressions());
            return all;
        }
        if (take(":")) {
            expression();
            if (take("=")) return make(Node::assign, "", {a, expressions()});
            return make(Node::assign, "", {a});
        }
        if (now().kind == Token::sign && now().is.size() > 1 && now().is.back() == '=' && now().is != "==" && now().is != "!=" && now().is != "<=" && now().is != ">=") {
            const std::string sign = now().is.substr(0, now().is.size() - 1);
            go();
            return make(Node::change, sign, {a, expressions()});
        }
        return make(Node::expression, "", {a});
    }

    PythonProgram& program_;
    std::vector<Token> tokens_;
    size_t at_ = 0;
    int depth_ = 0;
    bool yields_ = false;
};

PythonProgram::PythonProgram(const std::string& code) : all_(nullptr) { all_ = PythonParser(*this, code).file(); }

}  // namespace rse
