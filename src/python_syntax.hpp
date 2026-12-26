// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#pragma once
#include <deque>
#include <string>
#include <vector>

namespace rse {

// A piece of a Python program. What stands in `is` and `kids` is said at each kind.
struct PythonNode {
    enum Kind {
        // Expressions
        none, yes, no, number, text,  // `is`
        filled,                       // f"...": text and expressions
        name, attribute,              // of kids[0]
        call,                         // kids[0] with kids[1...] of the kind `argument`: `is` is its name, "*", "**" or empty
        argument, index, slice, list, tuple,
        dict,                         // key, value, key, value... The key of "**a" is `none` with the text "**".
        comprehension,                // `is` is list or dict, kids: `tuple` with what it gives, then `part`s
        part,                         // target, source, conditions...
        lambda,                       // parameters, expression
        choice,                       // condition, then, else
        either, both, negated,        // or, and, not
        compared,                     // a, operation, b, operation, c...
        operation, minus, star, yield, assigned_in,  // := is `is` and kids[0]
        // Statements
        block, expression, assign /* targets..., value */, change /* `is` is the sign */, give /* return */, raise, when /* if */,
        each /* for: target, source, block, else */, loop /* while */, attempt /* try: block, `handler`s or blocks named else and finally */,
        handler /* `is` is the variable, kids: types, block */, with /* `part`s: source, target; block */,
        function /* parameters, block, decorators... */, parameters, parameter /* `is`, kids: default. "*a" and "**a" keep their stars. */,
        type /* class: `argument`s as a call, block, decorators... */, import /* `is` a.b, `more` its name here */, from /* `is` ..a.b, kids: import */,
        remove /* del */, global, stop /* break */, next /* continue */, match /* value, `handler`s with pattern, condition or `none`, block */, nothing
    } kind = nothing;
    std::string is, more;
    std::vector<const PythonNode*> kids;
    bool yields = false;  // a function
};

class PythonProgram {
public:
    explicit PythonProgram(const std::string& code);
    const PythonNode& all() const { return *all_; }

private:
    friend class PythonParser;
    std::deque<PythonNode> nodes_;
    const PythonNode* all_;
};

}  // namespace rse
