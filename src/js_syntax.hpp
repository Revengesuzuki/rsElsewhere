// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#pragma once
#include <deque>
#include <string>
#include <vector>

namespace rse {

// A piece of a program in JavaScript or TypeScript. What stands in `is` and `kids` is said at each kind.
struct JsNode {
    enum Kind {
        // Expressions
        number, text,      // `is`
        filled,            // `a${b}`: text and expressions
        tagged,            // tag, filled
        regex,             // `is` and its flags in `more`
        name,              // also this, super, null, true and import.meta
        member, index,     // a.is, a[b]
        call, make,        // what, arguments... (make is new)
        list, dict, spread,
        field,             // of a dict or class: value (or `nothing`), and the name if it is computed. `more` is get or set.
        function,          // `is` its name, kids: block, targets...
        type,              // class: the one above it (or `nothing`), `field`s
        one, change,       // -a, and a++ or ++a (then `first`)
        two,               // a + b, and also && || ??
        choice, assign,    // a ? b : c, and target, value with the sign in `is`
        many,              // a, b
        yield, await, load,  // import(a)
        // Statements
        block, expression,
        declare,           // targets: `assign` or only the target
        give, raise, when, // return, throw, if
        loop,              // start, condition, step, block. `first`: do { } while
        each,              // `is` is "of" or "in", kids: target, source, block
        choose,            // switch: value, `way`s
        way,               // condition or `nothing`, statements...
        attempt,           // block, target or `nothing`, block or `nothing`, finally or `nothing`
        stop, next,        // break and continue, with a label in `is`
        labelled,
        import,            // `is` the module, kids: `alias` with what it is there and `more` its name here
        alias,
        hand_out,          // export { a as b } from `is`, export * as `more` from `is`
        hand_out_all,
        hand_out_default,  // export default a
        hand_out_own,      // export const a = 1
        nothing
    } kind = nothing;
    std::string is, more;
    std::vector<const JsNode*> kids;
    bool first = false;
    bool maybe = false;    // a?.b
    bool computed = false; // a field with [a] as its name, or a name in brackets
    bool fixed = false;    // static
    bool arrow = false, async = false, yields = false, declared = false;  // a function
};

class JsProgram {
public:
    // `types`: TypeScript
    JsProgram(const std::string& code, bool types);
    const JsNode& all() const { return *all_; }
    bool whole() const { return wrong_ == 0; }  // false if something in it could not be read

private:
    friend class JsParser;
    std::deque<JsNode> nodes_;
    const JsNode* all_;
    int wrong_ = 0;
};

}  // namespace rse
