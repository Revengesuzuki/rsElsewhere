// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE
#pragma once

#include <deque>
#include <string>
#include <vector>

namespace rse {

// A piece of a Ruby program. What stands in `is` and `kids` is said at each kind.
struct RubyNode {
    enum Kind {
        // Values
        none, nil, yes, no, self, number, text, symbol,  // `is`
        filled,                                          // "#{...}": kids. With `is` "`" a command, ":" a symbol, "/" a regular expression with its flags in `more`
        variable,                                        // a name that was given a value, @a, @@a or $a
        constant,                                        // `is`, and kids[0] in front of ::
        call,                                            // `is` of kids[0] (none without one) with kids[1...], and `block`. `more` is "&" for "a&.b", "(" with parentheses.
        splat, pair, double_splat, pass,                 // *a, "a: b" (`more` is "=>" for "a => b"), **a, &a
        list, hash, range,
        assign,                                          // target, value; `is` is "+" for "+="
        many,                                            // targets of "a, b = ..."
        negated, both, either, defined,
        // Statements
        body, when /* condition, then, else */, loop /* condition, body; `is` is "until", `more` is "do" if the body comes first */, each /* target, source, body */,
        choose /* case: value, arms, else */, arm /* values..., body */, fits /* in: pattern, condition, body */,
        attempt /* body, `handler`s, else, ensure; `none` where there is none */, handler /* types as a list, target, body */,
        define /* `is`, kids: parameters, body, and the object in front of the name */, parameters, parameter /* `is`; `more` is "", "=", "*", "**", "&", ":" or "(" */,
        code /* a block: parameters, body */, type /* class or module: name, class above, body */, own /* class << self: body */,
        give /* return */, stop /* break */, next, again /* redo, retry */, yield, super /* `more` is "(" with arguments of its own */, at_end /* END */
    } kind = none;
    std::string is, more;
    std::vector<const RubyNode*> kids;
    const RubyNode* block = nullptr;  // of the kind `code`
};

class RubyProgram {
public:
    explicit RubyProgram(const std::string& code);
    const RubyNode& all() const { return *all_; }
    bool whole() const { return whole_; }  // false if it could not be read to the end
    size_t read() const { return read_; }  // and how far it was

private:
    friend class RubyParser;
    std::deque<RubyNode> nodes_;
    const RubyNode* all_;
    bool whole_ = true;
    size_t read_ = 0;
};

}  // namespace rse
