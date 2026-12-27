// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "js_syntax.hpp"

#include <algorithm>
#include <initializer_list>
#include <map>
#include <set>
#include <utility>

namespace rse {

namespace {

struct Token {
    enum Kind { word, hidden /* #a */, number, text, start /* the text of `a${ */, piece /* the text of }a${ or }a` */, regex, sign, end } kind;
    std::string is, more;
    bool line = false;   // the first one on its line
    bool last = false;   // the text of a template goes no further
    size_t match = 0;    // of a bracket
};

struct Wrong {};

bool in_word(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '$' || static_cast<unsigned char>(c) >= 128; }
bool is_digit(char c) { return c >= '0' && c <= '9'; }

void put_utf8(std::string& out, unsigned long c) {
    if (c < 0x80) out += static_cast<char>(c);
    else if (c < 0x800) out += static_cast<char>(0xC0 | (c >> 6)), out += static_cast<char>(0x80 | (c & 63));
    else if (c < 0x10000) out += static_cast<char>(0xE0 | (c >> 12)), out += static_cast<char>(0x80 | ((c >> 6) & 63)), out += static_cast<char>(0x80 | (c & 63));
    else if (c < 0x110000) out += static_cast<char>(0xF0 | (c >> 18)), out += static_cast<char>(0x80 | ((c >> 12) & 63)), out += static_cast<char>(0x80 | ((c >> 6) & 63)), out += static_cast<char>(0x80 | (c & 63));
}

class Tokens {
public:
    explicit Tokens(const std::string& code) : code_(code) {
        if (code_.compare(0, 3, "\xEF\xBB\xBF") == 0) i_ = 3;
        if (code_.compare(i_, 2, "#!") == 0) to_line_end();
        while (i_ < code_.size()) one();
        add(Token::end, "");
        for (const size_t at : open_) out_[at].match = out_.size() - 1;
    }
    std::vector<Token> take() { return std::move(out_); }

private:
    void add(Token::Kind kind, std::string is, std::string more = "") {
        Token t;
        t.kind = kind, t.is = std::move(is), t.more = std::move(more), t.line = line_;
        out_.push_back(std::move(t));
        line_ = false;
    }
    void to_line_end() { i_ = std::min(code_.find('\n', i_), code_.size()); }

    void one() {
        const char c = code_[i_];
        if (c == '\n') line_ = true, ++i_;
        else if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') ++i_;
        else if (code_.compare(i_, 2, "\xC2\xA0") == 0) i_ += 2;
        else if (code_.compare(i_, 2, "//") == 0) to_line_end();
        else if (code_.compare(i_, 2, "/*") == 0) {
            const size_t end = std::min(code_.find("*/", i_ + 2), code_.size());
            line_ |= code_.substr(i_, end - i_).find('\n') != std::string::npos;
            i_ = std::min(end + 2, code_.size());
        } else if (is_digit(c) || (c == '.' && i_ + 1 < code_.size() && is_digit(code_[i_ + 1]))) number();
        else if (in_word(c) || c == '\\' || (c == '#' && i_ + 1 < code_.size() && in_word(code_[i_ + 1]))) {
            const size_t from = c == '#' ? ++i_ : i_;
            while (i_ < code_.size() && (in_word(code_[i_]) || code_[i_] == '\\')) ++i_;
            add(c == '#' ? Token::hidden : Token::word, code_.substr(from, i_ - from));
        } else if (c == '"' || c == '\'') {
            std::string s;
            for (++i_; i_ < code_.size() && code_[i_] != c && code_[i_] != '\n';) character(s);
            if (i_ < code_.size() && code_[i_] == c) ++i_;
            add(Token::text, std::move(s));
        } else if (c == '`') ++i_, filling(Token::start);
        else if (c == '/' && !divides()) expression();
        else sign();
    }

    void number() {
        const size_t from = i_;
        std::string s;
        const bool other = code_[i_] == '0' && i_ + 1 < code_.size() && std::string("xXoObB").find(code_[i_ + 1]) != std::string::npos;
        for (; i_ < code_.size(); ++i_) {
            const char c = code_[i_];
            if (in_word(c) || (c == '.' && !other)) {
                if (c != '_') s += c;
            } else if ((c == '+' || c == '-') && !other && i_ > from && (code_[i_ - 1] == 'e' || code_[i_ - 1] == 'E')) s += c;
            else break;
        }
        if (!s.empty() && s.back() == 'n') s.pop_back();
        add(Token::number, std::move(s));
    }

    // One character of a text, with what stands behind a backslash
    void character(std::string& s) {
        if (code_[i_] != '\\') {
            if (code_[i_] != '\r') s += code_[i_];
            ++i_;
            return;
        }
        if (++i_ >= code_.size()) return;
        const char c = code_[i_++];
        const auto hex = [&](size_t n) {
            unsigned long value = 0;
            for (size_t k = 0; k < n && i_ < code_.size(); ++k, ++i_) {
                const char h = code_[i_];
                const int digit = is_digit(h) ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
                if (digit < 0) break;
                value = value * 16 + static_cast<unsigned long>(digit);
            }
            return value;
        };
        switch (c) {
            case 'n': s += '\n'; break;
            case 't': s += '\t'; break;
            case 'r': s += '\r'; break;
            case 'b': s += '\b'; break;
            case 'f': s += '\f'; break;
            case 'v': s += '\v'; break;
            case '0': s += '\0'; break;
            case '\r':
                if (i_ < code_.size() && code_[i_] == '\n') ++i_;
                break;
            case '\n': break;
            case 'x': put_utf8(s, hex(2)); break;
            case 'u':
                if (i_ < code_.size() && code_[i_] == '{') {
                    ++i_, put_utf8(s, hex(8));
                    if (i_ < code_.size() && code_[i_] == '}') ++i_;
                } else {
                    unsigned long first = hex(4);
                    if (first >= 0xD800 && first < 0xDC00 && code_.compare(i_, 2, "\\u") == 0) i_ += 2, first = 0x10000 + ((first - 0xD800) << 10) + (hex(4) - 0xDC00);
                    put_utf8(s, first);
                }
                break;
            default: s += c;
        }
    }

    // The text of a template up to the next ${ or its end
    void filling(Token::Kind kind) {
        std::string s;
        const size_t from = i_;
        while (i_ < code_.size() && code_[i_] != '`' && code_.compare(i_, 2, "${") != 0) character(s);
        const std::string raw = code_.substr(from, i_ - from);
        add(kind, std::move(s), raw);
        if (i_ >= code_.size() || code_[i_] == '`') out_.back().last = true, ++i_;
        else i_ += 2, fillings_.push_back(open_.size());
        i_ = std::min(i_, code_.size());
    }

    bool divides() const {  // whether a / here can only divide
        if (out_.empty()) return false;
        const Token& t = out_.back();
        static const std::set<std::string> before = {"return", "typeof", "case", "in", "of", "delete", "void", "throw", "new", "else", "do", "await", "yield", "instanceof"};
        if (t.kind == Token::word) return !before.count(t.is) || (out_.size() > 1 && out_[out_.size() - 2].is == ".");
        if (t.kind == Token::sign) {
            if (t.is == "!" && out_.size() > 1) {  // a! / b in TypeScript
                const Token& front = out_[out_.size() - 2];
                return !t.line && ((front.kind == Token::word && !before.count(front.is)) || front.is == ")" || front.is == "]");
            }
            if (t.is == ")") {  // if (a) /b/.test(c)
                const size_t open = t.match;
                return !(open > 0 && out_[open - 1].kind == Token::word && (out_[open - 1].is == "if" || out_[open - 1].is == "while" || out_[open - 1].is == "for"));
            }
            return t.is == "]" || (t.is == "}" && !line_) || t.is == "++" || t.is == "--";
        }
        return t.kind != Token::start && t.kind != Token::piece ? true : t.last;
    }
    void expression() {
        const size_t from = ++i_;
        for (bool set = false; i_ < code_.size() && code_[i_] != '\n' && (set || code_[i_] != '/'); ++i_) {
            if (code_[i_] == '\\') ++i_;
            else if (code_[i_] == '[') set = true;
            else if (code_[i_] == ']') set = false;
        }
        i_ = std::min(i_, code_.size());
        std::string is = code_.substr(from, i_ - from);
        const size_t flags = i_ < code_.size() && code_[i_] == '/' ? ++i_ : i_;
        while (i_ < code_.size() && in_word(code_[i_])) ++i_;
        add(Token::regex, std::move(is), code_.substr(flags, i_ - flags));
    }

    void sign() {
        const char c = code_[i_];
        if (c == '}' && !fillings_.empty() && fillings_.back() == open_.size()) {
            fillings_.pop_back(), ++i_;
            return filling(Token::piece);
        }
        std::string is(1, c);
        for (const char* longer : {">>>=", "===", "!==", "**=", "<<=", ">>=", ">>>", "&&=", "||=", "?\?=", "...", "=>", "==", "!=", "<=", ">=", "&&", "||", "??", "?.", "++", "--", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<", ">>", "**"})
            if (code_.compare(i_, std::string(longer).size(), longer) == 0) {
                is = longer;
                break;
            }
        if (is == "?." && i_ + 2 < code_.size() && is_digit(code_[i_ + 2])) is = "?";
        i_ += is.size();
        add(Token::sign, is);
        if (c == '(' || c == '[' || c == '{') open_.push_back(out_.size() - 1);
        else if (c == ')' || c == ']' || c == '}') {
            const char* other = c == ')' ? "(" : c == ']' ? "[" : "{";
            size_t at = open_.size();
            const size_t least = fillings_.empty() ? 0 : fillings_.back();
            while (at > least && out_[open_[at - 1]].is != other) --at;
            if (at <= least) return;
            out_[open_[at - 1]].match = out_.size() - 1, out_.back().match = open_[at - 1];
            open_.resize(at - 1);
        }
    }

    const std::string& code_;
    size_t i_ = 0;
    bool line_ = true;
    std::vector<Token> out_;
    std::vector<size_t> open_, fillings_;  // brackets, and how many were open at each ${
};

const std::map<std::string, int>& strength() {
    static const std::map<std::string, int> of = {{"??", 1}, {"||", 1}, {"&&", 2}, {"|", 3}, {"^", 4}, {"&", 5}, {"==", 6}, {"!=", 6}, {"===", 6}, {"!==", 6}, {"<", 7}, {">", 7}, {"<=", 7}, {">=", 7},
                                                 {"instanceof", 7}, {"in", 7}, {"<<", 8}, {">>", 8}, {">>>", 8}, {"+", 9}, {"-", 9}, {"*", 10}, {"/", 10}, {"%", 10}, {"**", 11}};
    return of;
}

}  // namespace

class JsParser {
public:
    JsParser(const std::string& code, bool types, JsProgram& to) : t_(Tokens(code).take()), types_(types), to_(to) {}

    const JsNode* all() {
        JsNode* out = node(JsNode::block);
        statements(*out, t_.size() - 1);
        return out;
    }

private:
    using Node = JsNode;

    // ---- tokens

    Node* node(Node::Kind kind, std::string is = "") {
        to_.nodes_.emplace_back();
        Node& n = to_.nodes_.back();
        n.kind = kind, n.is = std::move(is);
        return &n;
    }
    const Node* none() {
        static const Node nothing;
        return &nothing;
    }
    const Token& at(size_t more = 0) const { return t_[std::min(i_ + more, t_.size() - 1)]; }
    bool sign(const char* s, size_t more = 0) const { return at(more).kind == Token::sign && at(more).is == s; }
    bool word(const char* s, size_t more = 0) const { return at(more).kind == Token::word && at(more).is == s; }
    bool any_word(size_t more = 0) const { return at(more).kind == Token::word; }
    bool take(const char* s) {
        if (!sign(s)) return false;
        ++i_;
        return true;
    }
    bool take_word(const char* s) {
        if (!word(s)) return false;
        ++i_;
        return true;
    }
    void need(const char* s) {
        if (!take(s)) throw Wrong();
    }
    std::string name() {
        if (!any_word()) throw Wrong();
        return t_[i_++].is;
    }
    void line_end() {
        if (take(";") || at().line || sign("}") || at().kind == Token::end) return;
        throw Wrong();
    }
    struct Deeper {
        explicit Deeper(int& of) : n(of) {
            if (++n > 400) {
                --n;
                throw Wrong();
            }
        }
        ~Deeper() { --n; }
        int& n;
    };

    // ---- types of TypeScript, which are left out

    void skip_type() {
        // A type ends where no sign connects it with what follows.
        for (bool first = true;; first = false) {
            while (sign("|") || sign("&") || word("keyof") || word("readonly") || word("unique") || word("typeof") || word("infer") || word("asserts") || word("abstract") || word("new")) ++i_;
            if (first && any_word() && word("is", 1) && !at(1).line) {
                i_ += 2;
                continue;
            }
            if (sign("<")) skip_angles();
            if (sign("(") || sign("[") || sign("{")) {
                const bool round = sign("(");
                i_ = at().match + 1;
                if (round && take("=>")) {
                    skip_type();
                    return;
                }
            } else if (at().kind == Token::start) {
                while (!at().last) {
                    ++i_;
                    if (at().kind != Token::piece) skip_type();
                    if (at().kind != Token::piece) throw Wrong();
                }
                ++i_;
            } else if (sign("-") || sign("+")) ++i_, ++i_;
            else if (at().kind == Token::word || at().kind == Token::text || at().kind == Token::number) {
                const bool loads = word("import");
                ++i_;
                if (loads && sign("(")) i_ = at().match + 1;
            } else throw Wrong();
            for (;;) {
                if (sign(".")) i_ += 2;
                else if (sign("<") && !at().line) skip_angles();
                else if (sign("[") && !at().line) i_ = at().match + 1;
                else break;
            }
            if (word("is") && !at().line) {
                ++i_;
                continue;
            }
            if (word("extends") && !at().line) {
                ++i_, skip_type();
                if (take("?")) {
                    skip_type(), need(":");
                    continue;
                }
                return;
            }
            if (!sign("|") && !sign("&")) return;
        }
    }
    // <A, B<C>>, of which the last sign can be a longer one
    void skip_angles() {
        int depth = 0;
        for (; at().kind != Token::end; ++i_) {
            if (sign("(") || sign("[") || sign("{")) {
                i_ = at().match;
                continue;
            }
            if (at().kind != Token::sign) continue;
            if (sign("<")) ++depth;
            else if (sign(">")) --depth;
            else if (sign(">>")) depth -= 2;
            else if (sign(">>>")) depth -= 3;
            else if (sign(";") || sign(")") || sign("}") || sign("]") || sign("&&") || sign("||") || sign("+") || sign("==") || sign("===")) throw Wrong();
            if (depth == 0) {
                ++i_;
                return;
            }
            if (depth < 0) throw Wrong();
        }
        throw Wrong();
    }
    void maybe_type() {
        if (types_ && sign(":")) ++i_, skip_type();
    }
    void maybe_angles() {
        if (types_ && sign("<")) skip_angles();
    }
    template <class F>
    bool attempt(F f) {
        const size_t before = i_, nodes = to_.nodes_.size();
        try {
            if (f()) return true;
        } catch (const Wrong&) {
        }
        while (to_.nodes_.size() > nodes) to_.nodes_.pop_back();
        i_ = before;
        return false;
    }

    // ---- statements

    void statements(Node& into, size_t to) {
        while (i_ < to) {
            const size_t from = i_;
            try {
                into.kids.push_back(statement());
                if (i_ == from) throw Wrong();
            } catch (const Wrong&) {
                // Goes on with the next line that is not inside of brackets
                ++to_.wrong_;
                i_ = from;
                do {
                    if (at().match > i_ && at().kind == Token::sign) i_ = at().match;
                    ++i_;
                } while (i_ < to && !at().line);
            }
        }
    }
    const Node* block() {
        Node* out = node(Node::block);
        if (!sign("{")) throw Wrong();
        const size_t end = at().match;
        if (end <= i_) throw Wrong();
        ++i_;
        statements(*out, end);
        i_ = end + 1;
        return out;
    }

    const Node* statement() {
        const Deeper deeper(depth_);
        if (sign("{")) return block();
        if (take(";")) return none();
        if (at().kind == Token::word && !sign(":", 1)) {
            const std::string& w = at().is;
            if (w == "var" || w == "const" || (w == "let" && (any_word(1) || sign("[", 1) || sign("{", 1))) || (w == "using" && any_word(1) && !at(1).line)) {
                if (types_ && w == "const" && word("enum", 1)) return ++i_, enumeration();
                const Node* out = declaration();
                line_end();
                return out;
            }
            if (w == "function" || (w == "async" && word("function", 1) && !at(1).line)) return function(true);
            if (w == "class") return type(true);
            if (w == "if") return when();
            if (w == "for") return loop();
            if (w == "while" || w == "do") return repeated();
            if (w == "return" || w == "throw") {
                Node* out = node(w == "return" ? Node::give : Node::raise);
                ++i_;
                if (!at().line && !sign(";") && !sign("}") && at().kind != Token::end) out->kids.push_back(expression());
                line_end();
                return out;
            }
            if (w == "break" || w == "continue") {
                Node* out = node(w == "break" ? Node::stop : Node::next);
                ++i_;
                if (any_word() && !at().line) out->is = name();
                line_end();
                return out;
            }
            if (w == "switch") return choose();
            if (w == "try") return attempt_statement();
            if (w == "debugger") return ++i_, line_end(), none();
            if (w == "import" && !sign("(", 1) && !sign(".", 1)) return import();
            if (w == "export") return hand_out();
            if (types_ && !at(1).line) {
                if ((w == "interface" && any_word(1)) || (w == "type" && any_word(1) && (sign("=", 2) || sign("<", 2)))) return skip_declaration();
                if (w == "enum" && any_word(1)) return enumeration();
                if (w == "abstract" && word("class", 1)) return ++i_, type(true);
                if (w == "declare" && (any_word(1))) return skip_declaration();
                if ((w == "namespace" || w == "module") && (any_word(1) || at(1).kind == Token::text)) return skip_declaration();
            }
        }
        if (sign("@")) {
            skip_decorators();
            return statement();
        }
        if (any_word() && sign(":", 1)) {
            Node* out = node(Node::labelled, name());
            ++i_;
            out->kids = {statement()};
            return out;
        }
        Node* out = node(Node::expression);
        out->kids = {expression()};
        line_end();
        return out;
    }
    void skip_decorators() {
        while (take("@")) {
            if (sign("(")) i_ = at().match + 1;
            else unary_with_calls();
        }
    }
    const Node* skip_declaration() {
        const bool alias = word("type"), interface = word("interface");
        ++i_;
        if (interface) {
            for (++i_, maybe_angles(); !sign("{"); ++i_)
                if (sign("<")) skip_angles(), --i_;
                else if (at().kind == Token::end) throw Wrong();
            i_ = at().match + 1;
            return none();
        }
        if (alias) {
            ++i_, maybe_angles(), need("="), skip_type(), line_end();
            return none();
        }
        while (at().kind != Token::end && !sign("{") && !sign(";")) {
            if (at().match > i_ && at().kind == Token::sign) i_ = at().match;
            ++i_;
            if (at().line && !sign("{")) return none();  // declare const a: b
        }
        if (sign("{")) i_ = at().match + 1;
        else take(";");
        return none();
    }
    // enum A { B = "b", C }
    const Node* enumeration() {
        ++i_;
        Node* out = node(Node::declare);
        Node* one = node(Node::assign, "=");
        Node* all = node(Node::dict);
        one->kids = {node(Node::name, name()), all};
        out->kids = {one};
        need("{");
        for (long long next = 0; !take("}");) {
            Node* field = node(Node::field, any_word() || at().kind == Token::text ? at().is : throw Wrong());
            ++i_;
            if (take("=")) {
                field->kids = {assignment()};
                if (field->kids[0]->kind == Node::number) next = std::atoll(field->kids[0]->is.c_str()) + 1;
            } else field->kids = {node(Node::number, std::to_string(next++))};
            all->kids.push_back(field);
            if (!take(",") && !sign("}")) throw Wrong();
        }
        return out;
    }

    // var, let and const, without the end of the line
    const Node* declaration(bool in_loop = false) {
        Node* out = node(Node::declare, name());
        do {
            const Node* target = this->target();
            if (types_) take("!");
            maybe_type();
            if (sign("=")) {
                ++i_;
                Node* one = node(Node::assign, "=");
                one->kids = {target, assignment(!in_loop)};
                target = one;
            }
            out->kids.push_back(target);
        } while (take(","));
        return out;
    }
    const Node* target() {
        if (sign("[") || sign("{")) return primary();
        return node(Node::name, name());
    }
    const Node* when() {
        Node* out = node(Node::when);
        ++i_, need("(");
        out->kids = {expression()};
        need(")");
        out->kids.push_back(statement());
        if (take_word("else")) out->kids.push_back(statement());
        return out;
    }
    const Node* repeated() {
        Node* out = node(Node::loop);
        const Node* condition;
        const Node* body;
        if (take_word("do")) {
            out->first = true;
            body = statement();
            if (!take_word("while")) throw Wrong();
            need("("), condition = expression(), need(")"), take(";");
        } else {
            ++i_, need("("), condition = expression(), need(")");
            body = statement();
        }
        out->kids = {none(), condition, none(), body};
        return out;
    }
    const Node* loop() {
        ++i_, take_word("await"), need("(");
        const Node* start = none();
        if (word("var") || word("const") || (word("let") && !word("in", 1) && !word("of", 1))) start = declaration(true);
        else if (!sign(";")) {
            // for (a.b of c)
            const bool before = std::exchange(no_in_, true);
            start = expression();
            no_in_ = before;
        }
        if (word("of") || word("in")) {
            Node* out = node(Node::each, name());
            out->kids = {start, expression()};
            need(")");
            out->kids.push_back(statement());
            return out;
        }
        Node* out = node(Node::loop);
        need(";");
        const Node* condition = sign(";") ? none() : expression();
        need(";");
        const Node* step = sign(")") ? none() : expression();
        need(")");
        out->kids = {start, condition, step, statement()};
        return out;
    }
    const Node* choose() {
        Node* out = node(Node::choose);
        ++i_, need("("), out->kids = {expression()}, need(")");
        const size_t end = at().match;
        need("{");
        while (i_ < end) {
            Node* way = node(Node::way);
            if (take_word("default")) way->kids = {none()};
            else if (take_word("case")) way->kids = {expression()};
            else throw Wrong();
            need(":");
            while (i_ < end && !word("case") && !(word("default") && sign(":", 1))) way->kids.push_back(statement());
            out->kids.push_back(way);
        }
        i_ = end + 1;
        return out;
    }
    const Node* attempt_statement() {
        Node* out = node(Node::attempt);
        ++i_;
        out->kids = {block(), none(), none(), none()};
        if (take_word("catch")) {
            if (take("(")) out->kids[1] = target(), maybe_type(), need(")");
            out->kids[2] = block();
        }
        if (take_word("finally")) out->kids[3] = block();
        return out;
    }

    // ---- modules

    void module_name(Node& into) {
        if (at().kind != Token::text) throw Wrong();
        into.is = t_[i_++].is;
        if ((word("with") || word("assert")) && sign("{", 1) && !at().line) i_ = at(1).match + 1;
        line_end();
    }
    void aliases(Node& into) {
        need("{");
        while (!take("}")) {
            const bool type = types_ && word("type") && (any_word(1) || sign("{", 1)) && !(word("as", 1) && !any_word(2));
            if (type) ++i_;
            Node* one = node(Node::alias, any_word() || at().kind == Token::text ? at().is : throw Wrong());
            ++i_;
            one->more = one->is;
            if (take_word("as")) one->more = at().is, ++i_;
            if (!type) into.kids.push_back(one);
            if (!take(",") && !sign("}")) throw Wrong();
        }
    }
    const Node* import() {
        ++i_;
        Node* out = node(Node::import);
        if (at().kind == Token::text) return module_name(*out), out;
        if (types_ && word("type") && ((any_word(1) && !word("from", 1)) || sign("{", 1) || sign("*", 1) || (word("from", 1) && word("from", 2)))) {
            while (!word("from") || at(1).kind != Token::text) {
                if (at().kind == Token::end) throw Wrong();
                ++i_;
            }
            ++i_, module_name(*out);
            return none();
        }
        if (word("defer") && sign("*", 1)) ++i_;
        if (any_word()) {
            Node* one = node(Node::alias, "default");
            one->more = name();
            out->kids.push_back(one);
            if (types_ && take("=")) {  // import a = require("b")
                Node* declared = node(Node::declare);
                Node* sets = node(Node::assign, "=");
                sets->kids = {node(Node::name, one->more), assignment()};
                declared->kids = {sets};
                line_end();
                return declared;
            }
            if (!word("from")) need(",");
        }
        if (take("*")) {
            if (!take_word("as")) throw Wrong();
            Node* one = node(Node::alias, "*");
            one->more = name();
            out->kids.push_back(one);
        } else if (sign("{")) aliases(*out);
        if (!take_word("from")) throw Wrong();
        module_name(*out);
        return out;
    }
    const Node* hand_out() {
        ++i_;
        if (take_word("default")) {
            Node* out = node(Node::hand_out_default);
            if (word("function") || (word("async") && word("function", 1))) out->kids = {function(true)};
            else if (word("class") || (types_ && word("abstract") && word("class", 1))) take_word("abstract"), out->kids = {type(true)};
            else if (types_ && word("interface")) return skip_declaration();
            else out->kids = {assignment()}, line_end();
            return out;
        }
        if (take("*")) {
            Node* out = node(Node::hand_out_all);
            if (take_word("as")) out->more = at().is, ++i_;
            if (!take_word("from")) throw Wrong();
            module_name(*out);
            return out;
        }
        if (types_ && take("=")) {  // export = a
            Node* out = node(Node::expression);
            Node* sets = node(Node::assign, "=");
            Node* to = node(Node::member, "exports");
            to->kids = {node(Node::name, "module")};
            sets->kids = {to, assignment()};
            out->kids = {sets};
            line_end();
            return out;
        }
        if (types_ && word("type") && (sign("{", 1) || sign("*", 1))) {
            for (++i_; !at().line && at().kind != Token::end && !sign(";"); ++i_)
                if (sign("{")) i_ = at().match;
            take(";");
            return none();
        }
        if (sign("{")) {
            Node* out = node(Node::hand_out);
            aliases(*out);
            if (take_word("from")) module_name(*out);
            else line_end();
            return out;
        }
        Node* out = node(Node::hand_out_own);
        out->kids = {statement()};
        return out;
    }

    // ---- functions and classes

    void parameters(Node& f) {
        need("(");
        while (!take(")")) {
            skip_decorators();
            // constructor(private readonly a: string)
            bool own = false;
            while (types_ && (word("private") || word("public") || word("protected") || word("readonly") || word("override")) && (any_word(1) || sign("{", 1) || sign("[", 1))) ++i_, own = true;
            const bool rest = take("...");
            const Node* to = target();
            const bool receiver = types_ && to->is == "this";
            if (types_) take("?");
            maybe_type();
            if (take("=")) {
                Node* one = node(Node::assign, "=");
                one->kids = {to, assignment()};
                to = one;
            }
            if (rest) {
                Node* one = node(Node::spread);
                one->kids = {to};
                to = one;
            }
            if (own) {
                Node* one = node(Node::one, "own");
                one->kids = {to};
                to = one;
            }
            if (!receiver) f.kids.push_back(to);
            if (!take(",") && !sign(")")) throw Wrong();
        }
    }
    // What follows the name of a function. Without a body it only says a type.
    const Node* function_rest(Node* f) {
        maybe_angles();
        f->kids = {none()};
        const bool before = std::exchange(no_in_, false);
        parameters(*f);
        maybe_type();
        if (types_ && !sign("{")) {
            take(";");
            no_in_ = before;
            return none();
        }
        f->kids[0] = block();
        no_in_ = before;
        return f;
    }
    const Node* function(bool declared) {
        Node* f = node(Node::function);
        f->declared = declared;
        f->async = take_word("async");
        ++i_, f->yields = take("*");
        if (any_word() && !sign("(")) f->is = name();
        return function_rest(f);
    }
    const Node* arrow(bool async) {
        Node* f = node(Node::function);
        f->arrow = true, f->async = async, f->kids = {none()};
        if (any_word()) f->kids.push_back(node(Node::name, name()));
        else maybe_angles(), parameters(*f), maybe_type();
        need("=>");
        const bool before = no_in_;
        if (sign("{")) no_in_ = false, f->kids[0] = block();
        else {
            Node* give = node(Node::give);
            give->kids = {assignment()};
            f->kids[0] = give;
        }
        no_in_ = before;
        return f;
    }
    // Whether an arrow function starts here
    bool is_arrow() {
        size_t i = i_;
        if (t_[i].kind == Token::word) return t_[i + 1].kind == Token::sign && t_[i + 1].is == "=>" && !t_[i + 1].line;
        if (t_[i].is != "(" || t_[i].kind != Token::sign || t_[i].match <= i) return false;
        i = t_[i].match + 1;
        if (i < t_.size() && t_[i].kind == Token::sign && t_[i].is == "=>") return true;
        return types_ && i < t_.size() && t_[i].kind == Token::sign && t_[i].is == ":" && arrow_with_type(i);
    }
    bool arrow_with_type(size_t i) {
        const size_t before = std::exchange(i_, i + 1);
        bool is = false;
        try {
            skip_type();
            is = sign("=>");
        } catch (const Wrong&) {
        }
        i_ = before;
        return is;
    }

    const Node* key(Node& field) {
        if (take("[")) {
            field.computed = true;
            const bool before = std::exchange(no_in_, false);
            const Node* name = assignment();
            no_in_ = before;
            need("]");
            return name;
        }
        if (at().kind == Token::hidden) field.is = "#" + at().is;
        else if (any_word() || at().kind == Token::text || at().kind == Token::number) field.is = at().is;
        else throw Wrong();
        ++i_;
        return none();
    }
    const Node* type(bool declared) {
        Node* c = node(Node::type);
        c->declared = declared;
        ++i_;
        if (any_word() && !word("extends") && !(types_ && word("implements"))) c->is = name();
        maybe_angles();
        c->kids = {none()};
        if (take_word("extends")) c->kids[0] = unary_with_calls(), maybe_angles();
        if (types_ && word("implements"))
            while (!sign("{") && at().kind != Token::end) ++i_;
        const size_t end = at().match;
        need("{");
        const auto ends_name = [&](size_t more) { return sign("(", more) || sign("=", more) || sign(";", more) || sign("}", more) || sign(":", more) || sign("?", more) || sign("!", more) || sign("<", more); };
        while (i_ < end) {
            if (take(";")) continue;
            skip_decorators();
            Node* field = node(Node::field);
            bool only_type = false;
            for (;;) {
                if (word("static") && !ends_name(1)) {
                    field->fixed = true, ++i_;
                    if (sign("{")) break;
                } else if (types_ && !ends_name(1) && !at(1).line && (word("private") || word("public") || word("protected") || word("readonly") || word("override") || word("abstract") || word("declare") || word("accessor"))) only_type |= word("abstract") || word("declare"), ++i_;
                else break;
            }
            if (field->fixed && sign("{")) {  // static { }
                Node* f = node(Node::function);
                f->kids = {block()};
                field->is = "static {}", field->kids = {f, none()};
                c->kids.push_back(field);
                continue;
            }
            bool async = false, yields = false;
            if (word("async") && !ends_name(1) && !at(1).line) ++i_, async = true;
            if (take("*")) yields = true;
            if ((word("get") || word("set")) && !ends_name(1)) field->more = name();
            const Node* computed = key(*field);
            if (types_ && (sign("?") || sign("!"))) ++i_;
            if (sign("(") || (types_ && sign("<"))) {
                Node* f = node(Node::function, field->is);
                f->async = async, f->yields = yields;
                const Node* is = function_rest(f);
                field->kids = {is, computed}, field->first = true;
                if (is->kind == Node::nothing) only_type = true;
            } else {
                maybe_type();
                field->kids = {none(), computed};
                if (take("=")) {
                    const bool before = std::exchange(no_in_, false);
                    field->kids[0] = assignment();
                    no_in_ = before;
                }
                line_end();
            }
            if (!only_type) c->kids.push_back(field);
        }
        i_ = end + 1;
        return c;
    }

    // ---- expressions

    const Node* expression() {
        const Node* first = assignment();
        if (!sign(",")) return first;
        Node* all = node(Node::many);
        all->kids = {first};
        while (take(",")) all->kids.push_back(assignment());
        return all;
    }

    const Node* assignment(bool in = false) {
        const Deeper deeper(depth_);
        const bool before = in ? std::exchange(no_in_, false) : no_in_;
        const Node* out = assignment_here();
        no_in_ = before;
        return out;
    }
    const Node* assignment_here() {
        if (word("async") && !at(1).line && (any_word(1) || sign("(", 1) || (types_ && sign("<", 1))) && !word("function", 1)) {
            ++i_;
            if (is_arrow() || (types_ && sign("<"))) return arrow(true);
            --i_;
        }
        if (is_arrow()) return arrow(false);
        if (types_ && sign("<")) {
            const Node* f = nullptr;
            if (attempt([&] { return f = arrow(false), true; })) return f;
        }
        if (word("yield") && !sign("=", 1)) {
            Node* out = node(Node::yield);
            ++i_, out->first = take("*");
            if (!at().line && !sign(")") && !sign("]") && !sign("}") && !sign(",") && !sign(";") && !sign(":") && at().kind != Token::end && at().kind != Token::piece) out->kids = {assignment()};
            return out;
        }
        const Node* left = condition();
        static const std::set<std::string> signs = {"=", "+=", "-=", "*=", "/=", "%=", "**=", "<<=", ">>=", ">>>=", "&=", "|=", "^=", "&&=", "||=", "?\?="};
        if (at().kind == Token::sign && signs.count(at().is)) {
            Node* out = node(Node::assign, at().is);
            ++i_;
            out->kids = {left, assignment()};
            return out;
        }
        return left;
    }
    const Node* condition() {
        const Node* first = operation(0);
        if (!sign("?")) return first;
        ++i_;
        Node* out = node(Node::choice);
        const Node* yes = nullptr;
        // a ? (b) : c => d
        if (!types_ || !attempt([&] { return yes = assignment(true), sign(":"); })) {
            const bool types = std::exchange(types_, false);
            yes = assignment(true);
            types_ = types;
        }
        need(":");
        out->kids = {first, yes, assignment()};
        return out;
    }
    const Node* operation(int least) {
        const Node* left = unary();
        for (;;) {
            while (types_ && !at().line && (word("as") || word("satisfies"))) {
                ++i_;
                if (!take_word("const")) skip_type();
            }
            if (at().kind != Token::sign && !word("in") && !word("instanceof")) return left;
            if (word("in") && no_in_) return left;
            const auto known = strength().find(at().is);
            if (known == strength().end() || known->second <= least) return left;
            Node* out = node(Node::two, at().is);
            ++i_;
            out->kids = {left, operation(known->first == "**" ? known->second - 1 : known->second)};
            left = out;
        }
    }
    const Node* unary() {
        const Deeper deeper(depth_);
        if (at().kind == Token::sign) {
            for (const char* s : {"!", "-", "+", "~"})
                if (sign(s)) {
                    Node* out = node(Node::one, s);
                    ++i_, out->kids = {unary()};
                    return out;
                }
            if (sign("++") || sign("--")) {
                Node* out = node(Node::change, at().is);
                ++i_, out->first = true, out->kids = {unary()};
                return out;
            }
        }
        if (types_ && sign("<")) return skip_angles(), unary();  // <A>b
        if ((word("typeof") || word("void") || word("delete")) && !sign("=>", 1)) {
            Node* out = node(Node::one, name());
            out->kids = {unary()};
            return out;
        }
        if (word("await") && !sign(")", 1) && !sign("=", 1) && !sign(",", 1) && !sign(";", 1) && !sign(".", 1) && !sign("=>", 1)) {
            Node* out = node(Node::await);
            ++i_, out->kids = {unary()};
            return out;
        }
        const Node* is = unary_with_calls();
        if ((sign("++") || sign("--")) && !at().line) {
            Node* out = node(Node::change, at().is);
            ++i_, out->kids = {is};
            return out;
        }
        return is;
    }

    void arguments(Node& into) {
        need("(");
        const bool before = std::exchange(no_in_, false);
        while (!take(")")) {
            into.kids.push_back(element());
            if (!take(",") && !sign(")")) throw Wrong();
        }
        no_in_ = before;
    }
    const Node* element() {
        if (!take("...")) return assignment();
        Node* out = node(Node::spread);
        out->kids = {assignment()};
        return out;
    }
    const Node* unary_with_calls() {
        const Node* is = word("new") && !sign(".", 1) ? made() : primary();
        return behind(is, true);
    }
    const Node* made() {
        ++i_;
        Node* out = node(Node::make);
        out->kids = {behind(word("new") && !sign(".", 1) ? made() : primary(), false)};
        maybe_angles();
        if (sign("(")) arguments(*out);
        return out;
    }
    const Node* behind(const Node* is, bool calls) {
        for (;;) {
            const bool maybe = calls && take("?.");
            if ((maybe && (any_word() || at().kind == Token::hidden)) || (!maybe && sign(".") && ++i_)) {
                Node* out = node(Node::member, (at().kind == Token::hidden ? "#" : "") + (any_word() || at().kind == Token::hidden ? at().is : throw Wrong()));
                ++i_, out->kids = {is}, out->maybe = maybe, is = out;
            } else if (sign("[")) {
                Node* out = node(Node::index);
                ++i_;
                const bool before = std::exchange(no_in_, false);
                out->kids = {is, expression()}, out->maybe = maybe, is = out;
                no_in_ = before;
                need("]");
            } else if (calls && sign("(")) {
                Node* out = node(Node::call);
                out->kids = {is}, out->maybe = maybe;
                arguments(*out);
                is = out;
            } else if (at().kind == Token::start) {
                Node* out = node(Node::tagged);
                out->kids = {is, filling()}, is = out;
            } else if (types_ && sign("!") && !at().line && !sign("=", 1)) ++i_;
            else if (types_ && sign("<") && calls && attempt([&] { return skip_angles(), sign("(") || sign(")") || sign(",") || sign(";") || at().kind == Token::start; })) continue;
            else if (maybe) throw Wrong();
            else return is;
        }
    }
    const Node* filling() {
        Node* out = node(Node::filled);
        const bool before = std::exchange(no_in_, false);
        for (;;) {
            Node* text = node(Node::text, at().is);
            text->more = at().more;
            out->kids.push_back(text);
            const bool last = at().last;
            ++i_;
            if (last) break;
            out->kids.push_back(expression());
            if (at().kind != Token::piece) throw Wrong();
        }
        no_in_ = before;
        return out;
    }

    const Node* primary() {
        const Deeper deeper(depth_);
        const Token& t = at();
        switch (t.kind) {
            case Token::number: return ++i_, node(Node::number, t.is);
            case Token::text: return ++i_, node(Node::text, t.is);
            case Token::regex: {
                Node* out = node(Node::regex, t.is);
                out->more = t.more, ++i_;
                return out;
            }
            case Token::start: return filling();
            case Token::hidden: return ++i_, node(Node::text, "#" + t.is);  // #a in b
            case Token::word: break;
            case Token::sign: {
                const bool before = std::exchange(no_in_, false);
                const Node* out = in_brackets();
                no_in_ = before;
                return out;
            }
            default: throw Wrong();
        }
        if (word("function") || (word("async") && word("function", 1) && !at(1).line)) return function(false);
        if (word("class")) return type(false);
        if (word("import")) {
            ++i_;
            if (take(".")) return node(Node::name, "import." + name());
            Node* out = node(Node::load);
            arguments(*out);
            return out;
        }
        if (word("new")) return i_ += 2, node(Node::name, "new." + name());
        static const std::set<std::string> no_names = {"if", "else", "for", "while", "do", "return", "case", "default", "switch", "try", "catch", "finally", "throw", "break", "continue", "var", "const", "in", "instanceof", "export", "extends"};
        if (no_names.count(t.is)) throw Wrong();
        return ++i_, node(Node::name, t.is);
    }
    const Node* in_brackets() {
        if (take("(")) {
            const Node* out = expression();
            need(")");
            // (a?.b).c does not stop at a.
            if (out->kind != Node::member && out->kind != Node::index && out->kind != Node::call) return out;
            Node* own = node(Node::many);
            own->kids = {out};
            return own;
        }
        if (take("[")) {
            Node* out = node(Node::list);
            while (!take("]")) {
                if (take(",")) {
                    out->kids.push_back(none());
                    continue;
                }
                out->kids.push_back(element());
                if (!take(",") && !sign("]")) throw Wrong();
            }
            return out;
        }
        if (!sign("{")) throw Wrong();
        ++i_;
        Node* out = node(Node::dict);
        while (!take("}")) {
            if (sign("...")) out->kids.push_back(element());
            else out->kids.push_back(own_field());
            if (!take(",") && !sign("}")) throw Wrong();
        }
        return out;
    }
    const Node* own_field() {
        Node* field = node(Node::field);
        const auto ends_name = [&](size_t more) { return sign("(", more) || sign(":", more) || sign(",", more) || sign("}", more) || sign("=", more) || (types_ && sign("<", more)); };
        bool async = false, yields = false;
        if (word("async") && !ends_name(1)) ++i_, async = true;
        if (take("*")) yields = true;
        if ((word("get") || word("set")) && !ends_name(1)) field->more = name();
        const bool plain = any_word();
        const Node* computed = key(*field);
        if (take(":")) field->kids = {assignment(), computed};
        else if (sign("(") || (types_ && sign("<"))) {
            Node* f = node(Node::function, field->is);
            f->async = async, f->yields = yields;
            field->kids = {function_rest(f), computed}, field->first = true;
        } else if (plain) {
            const Node* is = node(Node::name, field->is);
            if (take("=")) {  // { a = 1 } on the left
                Node* one = node(Node::assign, "=");
                one->kids = {is, assignment()};
                is = one;
            }
            field->kids = {is, computed};
        } else throw Wrong();
        return field;
    }

    std::vector<Token> t_;
    bool types_;
    JsProgram& to_;
    size_t i_ = 0;
    int depth_ = 0;
    bool no_in_ = false;  // in the first part of a for
};

JsProgram::JsProgram(const std::string& code, bool types) { all_ = JsParser(code, types, *this).all(); }

}  // namespace rse
