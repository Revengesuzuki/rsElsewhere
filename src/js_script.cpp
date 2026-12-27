// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

// Goes through a program in JavaScript or TypeScript to find the commands that it starts, as python_script.cpp does it
// for Python. Nothing is run: what only a run could tell is an unknown value, and where the way depends on one, both
// ways are taken, one after the other. A command that it starts counts as one that worked.
#include "js_script.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <regex>
#include <utility>

#include "js_syntax.hpp"
#include "task_tools.hpp"

namespace rse {

namespace {

using Node = JsNode;
constexpr size_t kMostWays = 200;
constexpr long kMostSteps = 400000;
constexpr size_t kMostTurns = 300;  // of a loop
constexpr size_t kLongestSearched = 2000;  // with a regular expression: the one of the C++ library calls itself for every character

struct Box;
struct Value {
    enum Kind { unknown, undefined, null, boolean, number, text, object, rest /* every variable but TZ and LC_ALL */, link /* what another file hands out under this name */ } kind = unknown;
    double n = 0;
    std::string is;
    std::shared_ptr<Box> box;

    Value() = default;
    explicit Value(Kind k, std::string s = "") : kind(k), is(std::move(s)) {}
};
using Values = std::vector<Value>;

struct Frame {
    std::map<std::string, Value> names;
    std::shared_ptr<Frame> outer;
    bool whole = false;  // of a function or file, where var goes
};
using FramePtr = std::shared_ptr<Frame>;

struct Box {
    enum Sort { plain, list, function, builtin, type, promise, map, set, regex, url, child, method } sort = plain;
    std::string is;                                // the name of a builtin or method, the file of a function, a pattern, a path
    std::vector<std::pair<std::string, Value>> names;
    std::map<std::string, Value> getters, setters;
    Values items;                                  // of a list or set, keys and values of a map, what a method belongs to, the class above
    std::shared_ptr<Box> above;                    // the prototype
    bool environment = false;                      // it has everything that is outside
    std::set<std::string> without;                 // but not these
    bool open = false;                             // it can have more than anybody knows
    const Node* code = nullptr;
    FramePtr around;
    int state = 0;                                 // of a promise: 0 waits, 1 is there, 2 failed
    std::vector<std::function<void()>> then;
};

// Everything of one way, to take it apart at the end: a function holds the names around it, and these hold the function.
struct Made {
    std::vector<std::weak_ptr<Box>> boxes;
    std::vector<std::weak_ptr<Frame>> frames;
    ~Made() { clear(); }
    void clear() {
        for (const auto& weak : boxes)
            if (const auto box = weak.lock()) {
                const Box old = std::exchange(*box, Box());
                (void)old;
            }
        for (const auto& weak : frames)
            if (const auto frame = weak.lock()) {
                const auto names = std::exchange(frame->names, {});
                const auto outer = std::exchange(frame->outer, nullptr);
            }
        boxes.clear(), frames.clear();
    }
};
thread_local Made* made = nullptr;

Value new_value(Box::Sort sort, std::string is = "") {
    Value v(Value::object);
    v.box = std::make_shared<Box>();
    v.box->sort = sort, v.box->is = std::move(is);
    if (made) made->boxes.push_back(v.box);
    return v;
}
FramePtr new_frame(const FramePtr& outer, bool whole = false) {
    auto frame = std::make_shared<Frame>();
    frame->outer = outer, frame->whole = whole;
    if (made) made->frames.push_back(frame);
    return frame;
}
Value of_text(std::string s) { return Value(Value::text, std::move(s)); }
Value of_number(double n) {
    Value v(Value::number);
    v.n = n;
    return v;
}
Value of_answer(bool b) {
    Value v(Value::boolean);
    v.n = b;
    return v;
}
Value of_list(Values items) {
    Value v = new_value(Box::list);
    v.box->items = std::move(items);
    return v;
}
Value of_builtin(const std::string& name) { return new_value(Box::builtin, name); }
const Value kUndefined(Value::undefined), kNull(Value::null);

struct Thrown {
    Value what;
};
struct Ended {};  // process.exit()
struct TooLong {};

bool starts_with(const std::string& s, const std::string& with) { return s.compare(0, with.size(), with) == 0; }
bool ends_with(const std::string& s, const std::string& with) { return s.size() >= with.size() && s.compare(s.size() - with.size(), with.size(), with) == 0; }
bool has_unknown(const std::string& s) { return s.find('\1') != std::string::npos; }

std::string folder_of(std::string p) {
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    const size_t slash = p.rfind('/');
    return slash == std::string::npos ? "." : slash == 0 ? "/" : p.substr(0, slash);
}
std::string name_of(std::string p) {
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    return p.substr(p.rfind('/') + 1);
}
std::string extension_of(const std::string& p) {
    const std::string name = name_of(p);
    const size_t dot = name.rfind('.');
    return dot == std::string::npos || dot == 0 ? "" : name.substr(dot);
}
std::string normal(const std::string& p) {
    std::string out = fs::path(p).lexically_normal().string();
    if (out.size() > 1 && out.back() == '/' && p.back() != '/') out.pop_back();
    return out.empty() ? "." : out;
}
bool is_folder(const std::string& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}

std::string file_behind(const std::string& p) {
    static const char* const ends[] = {"", ".js", ".mjs", ".cjs", ".ts", ".mts", ".cts", ".json"};
    for (const char* end : ends)
        if (is_file(p + end)) return p + end;
    // import "./a.js" for a.ts
    for (const auto& [now, other] : {std::pair(".js", ".ts"), {".mjs", ".mts"}, {".cjs", ".cts"}, {".js", ".tsx"}})
        if (ends_with(p, now) && is_file(p.substr(0, p.size() - std::string(now).size()) + other)) return p.substr(0, p.size() - std::string(now).size()) + other;
    if (!is_folder(p)) return "";
    if (const Json package = parse_json(text_of_file(p + "/package.json")); !package["main"].text.empty())
        if (const std::string main = normal(p + "/" + package["main"].text); main != p)
            if (const std::string file = is_folder(main) ? file_behind(main + "/index") : file_behind(main); !file.empty()) return file;
    return file_behind(p + "/index");
}
// "exports": { ".": { "import": "./a.js" } }, and "imports"
std::string named_file(const Json& of, int depth = 0) {
    if (!of.text.empty()) return of.text;
    if (depth > 6) return "";
    for (const auto& [key, value] : of.inside)
        if (key.empty() || one_of(key, {"node", "import", "require", "default", "module", "development"}))
            if (const std::string is = named_file(value, depth + 1); !is.empty()) return is;
    return "";
}

class Runner {
public:
    Runner(const JsStart& start, const Outside& outside) : start_(start), outside_(outside) {}

    JsRun all() {
        std::vector<std::vector<bool>> ways = {{}};
        std::set<std::string> seen;
        std::set<std::pair<const Node*, bool>> covered;
        for (size_t way = 0; way < ways.size(); ++way) {
            if (way >= kMostWays || steps_ > kMostSteps) {
                out_.whole = false;
                break;
            }
            choices_ = ways[way], asked_.clear(), tasks_.clear();
            const size_t given = choices_.size();
            Made everything;
            Made* const before = std::exchange(made, &everything);
            one_way();
            environment_ = arguments_ = zx_ = given_ = {}, modules_.clear(), jobs_.clear(), later_.clear(), at_the_end_.clear(), yielded_ = {};
            globals_.clear(), everything.clear(), made = before;
            add_new(out_.tasks, seen, tasks_);
            for (size_t i = 0; i < asked_.size(); ++i) covered.insert({asked_[i], choices_[i]});
            for (size_t i = given; i < asked_.size(); ++i)
                if (covered.insert({asked_[i], !choices_[i]}).second) {
                    std::vector<bool> other(choices_.begin(), choices_.begin() + static_cast<long>(i));
                    other.push_back(!choices_[i]);
                    ways.push_back(std::move(other));
                }
        }
        return std::move(out_);
    }

private:
    // ---- the program

    void one_way() {
        at_ = start_.folder, ways_steps_ = steps_, calls_ = depth_ = awaits_ = 0, alone_ = loose_ = in_jobs_ = false, late_.clear();
        environment_ = new_value(Box::plain, "env");
        environment_.box->environment = true;
        zx_ = new_value(Box::plain);
        if (!start_.prefix.empty()) set(zx_, "prefix", of_text(start_.prefix));
        arguments_ = of_list({of_text("node")});
        if (!start_.file.empty()) arguments_.box->items.push_back(of_text(start_.file));
        for (const auto& a : start_.arguments) arguments_.box->items.push_back(of_text(a));
        all_names_ = start_.zx ? "zx" : start_.file.empty() ? "node -e" : "";
        try {
            for (const auto& file : start_.first) load(file);
            if (!start_.file.empty()) load(start_.file);
            else run_code(start_.code, "[eval]", false, new_file(at_ + "/[eval]", new_value(Box::plain)));
            start_late(), in_jobs_ = true;
            while (one_job()) {}
        } catch (const Ended&) {
        } catch (const Thrown&) {
        } catch (const TooLong&) {
            out_.whole = false;
        }
        in_jobs_ = false;
        try {
            for (auto& f : std::exchange(at_the_end_, {})) call(f, kUndefined, {of_number(0)});
        } catch (const Ended&) {
        } catch (const Thrown&) {
        } catch (const TooLong&) {
        }
    }
    // What waits for its turn: first what a promise started, then timers
    bool one_job() {
        auto& from = jobs_.empty() ? later_ : jobs_;
        if (from.empty()) return false;
        const auto job = std::move(from.front());
        from.pop_front();
        step(), job();
        return true;
    }

    struct Module {
        Value own;    // module
        Value hands;  // what import gives, if it has an export
        bool exports = false, ready = false;
        std::vector<std::pair<std::string, std::string>> later;  // names to hand out at the end, and what they are called in the file
        FramePtr frame;
    };
    FramePtr new_file(const std::string& path, const Value& module) {
        const FramePtr file = new_frame(nullptr, true);
        file->names["__filename"] = of_text(path);
        file->names["__dirname"] = of_text(folder_of(path));
        file->names["module"] = module;
        if (!find(module, "exports")) set(module, "exports", new_value(Box::plain));
        file->names["exports"] = *find(module, "exports");
        file->names["require"] = of_builtin("require");
        file->names["import.meta"] = Value(Value::object, "");
        return file;
    }
    Module& load(const std::string& path) {
        if (const auto known = modules_.find(path); known != modules_.end()) return known->second;
        if (modules_.size() > 400) throw TooLong();
        Module& m = modules_[path];
        m.own = new_value(Box::plain, "module"), m.hands = new_value(Box::plain);
        set(m.own, "filename", of_text(path));
        m.frame = new_file(path, m.own);
        if (ends_with(path, ".json")) {
            set(m.own, "exports", value_of(parse_json(text_of_file(path))));
            m.ready = true;
            return m;
        }
        const char* const package = path[0] == '\n' ? js_package(path.substr(1)) : nullptr;
        std::string code = package ? package : text_of_file(path);
        if (ends_with(path, ".md")) code = code_in_markdown(code);
        Module* const before = std::exchange(module_, &m);
        const std::string all_names = path == start_.file ? all_names_ : std::exchange(all_names_, all_names_ == "zx" ? "zx" : "");
        try {
            run_code(code, path, starts_with(extension_of(path), ".t") || starts_with(extension_of(path), ".mt") || starts_with(extension_of(path), ".ct"), m.frame);
        } catch (...) {
            module_ = before;
            throw;
        }
        hand_out_names(m);
        m.ready = true, module_ = before;
        return m;
    }
    static std::string code_in_markdown(const std::string& text) {
        std::string out;
        static const std::regex fence(R"((?:^|\n)```(js|javascript|mjs|ts|typescript|sh|bash)[^\n]*\n([\s\S]*?)\n```)");
        if (text.size() > 60000) return "";
        for (std::sregex_iterator it(text.begin(), text.end(), fence), end; it != end; ++it)
            out += (*it)[1].str().back() == 'h' ? "await $`" + (*it)[2].str() + "`;\n" : (*it)[2].str() + "\n";
        return out;
    }
    void hand_out_names(Module& m) {
        for (const auto& [name, own] : m.later)
            if (const Value* is = find_name(own, m.frame)) set(m.hands, name, *is);
    }
    void run_code(const std::string& code, const std::string& path, bool types, const FramePtr& frame) {
        auto& program = programs_[path];
        if (!program) program = std::make_unique<JsProgram>(code.size() > 900000 ? "" : code, types);
        if (!program->whole()) out_.whole = false;
        const std::string before = std::exchange(file_, path);
        try {
            // Everything that is imported runs first.
            for (const Node* s : program->all().kids)
                if (s->kind == Node::import || ((s->kind == Node::hand_out || s->kind == Node::hand_out_all) && !s->is.empty())) from_module(*s, frame);
            statements(program->all(), 0, frame);
        } catch (...) {
            file_ = before;
            throw;
        }
        file_ = before;
    }

    static Value value_of(const Json& is, int depth = 0) {
        if (!is.inside.empty() && depth < 60) {
            const bool list = is_list(is);
            const Value out = new_value(list ? Box::list : Box::plain);
            for (const auto& [name, one] : is.inside)
                if (list) out.box->items.push_back(value_of(one, depth + 1));
                else out.box->names.push_back({name, value_of(one, depth + 1)});
            return out;
        }
        if (is.text == "true" || is.text == "false") return of_answer(is.text == "true");
        if (is.null) return kNull;
        if (!is.text.empty() && is.text.size() < 12 && is.text.find_first_not_of("0123456789.-") == std::string::npos && std::count(is.text.begin(), is.text.end(), '.') < 2 && (is.text[0] != '0' || is.text.size() == 1)) return of_number(std::strtod(is.text.c_str(), nullptr));
        return of_text(is.text);
    }

    // ---- both ways of what nobody knows

    bool pick(const Node* place) {
        const size_t i = asked_.size();
        if (i > 3000) return true;
        asked_.push_back(place);
        if (i >= choices_.size()) choices_.push_back(true);
        return choices_[i];
    }
    static std::optional<bool> answer(const Value& v) {
        switch (v.kind) {
            case Value::undefined:
            case Value::null: return false;
            case Value::boolean: return v.n != 0;
            case Value::number: return v.n != 0 && !std::isnan(v.n);
            case Value::text:
                if (v.is == kUnknown) return std::nullopt;
                return !v.is.empty();
            case Value::object: return true;
            default: return std::nullopt;
        }
    }
    bool truth(const Value& v, const Node* place) {
        const auto is = answer(v);
        return is ? *is : pick(place);
    }
    static bool nullish(const Value& v) { return v.kind == Value::undefined || v.kind == Value::null; }
    static bool is_sort(const Value& v, Box::Sort sort) { return v.kind == Value::object && v.box && v.box->sort == sort; }
    static bool callable(const Value& v) { return is_sort(v, Box::function) || is_sort(v, Box::builtin) || is_sort(v, Box::method) || is_sort(v, Box::type); }
    static bool known(const Value& v, int depth = 0) {
        if (v.kind == Value::text) return !has_unknown(v.is);
        if (is_sort(v, Box::list)) return depth < 20 && std::all_of(v.box->items.begin(), v.box->items.end(), [&](const Value& one) { return known(one, depth + 1); });
        return v.kind != Value::unknown && v.kind != Value::rest;
    }
    static std::string number_text(double n) {
        if (std::isnan(n)) return "NaN";
        if (n == std::floor(n) && std::fabs(n) < 1e15) return std::to_string(static_cast<long long>(n));
        std::string s = std::to_string(n);
        while (s.back() == '0') s.pop_back();
        return s;
    }
    static std::string text_of(const Value& v, int depth = 0) {
        if (depth > 20) return kUnknown;
        switch (v.kind) {
            case Value::text: return v.is;
            case Value::number: return number_text(v.n);
            case Value::boolean: return v.n != 0 ? "true" : "false";
            case Value::undefined: return "undefined";
            case Value::null: return "null";
            case Value::object:
                if (is_sort(v, Box::list)) {
                    std::string out;
                    for (size_t i = 0; i < v.box->items.size(); ++i) out += (i ? "," : "") + (nullish(v.box->items[i]) ? "" : text_of(v.box->items[i], depth + 1));
                    return cut(out);
                }
                if (is_sort(v, Box::url)) return "file://" + v.box->is;
                if (is_sort(v, Box::child) || is_sort(v, Box::promise))
                    if (const Value* out = find(v, "stdout")) return trimmed(text_of(*out, depth + 1));
                return is_sort(v, Box::plain) && !v.box->environment ? "[object Object]" : kUnknown;
            default: return kUnknown;
        }
    }
    static std::optional<double> number_of(const Value& v) {
        if (v.kind == Value::number || v.kind == Value::boolean) return v.n;
        if (v.kind == Value::null) return 0;
        if (v.kind == Value::undefined) return std::nan("");
        if (v.kind != Value::text || has_unknown(v.is)) return std::nullopt;
        const std::string s = trimmed(v.is);
        char* end = nullptr;
        const double n = std::strtod(s.c_str(), &end);
        return *end ? std::nan("") : n;
    }

    // ---- objects

    static const Value* find(const Value& of, const std::string& name) {
        for (const auto& [is, value] : of.box->names)
            if (is == name) return &value;
        return nullptr;
    }
    static void set(const Value& of, const std::string& name, const Value& value) {
        of.box->without.erase(name);
        for (auto& [is, now] : of.box->names)
            if (is == name) {
                now = value;
                return;
            }
        if (of.box->names.size() < 5000) of.box->names.push_back({name, value});
    }
    static void remove(const Value& of, const std::string& name) {
        auto& names = of.box->names;
        names.erase(std::remove_if(names.begin(), names.end(), [&](const auto& n) { return n.first == name; }), names.end());
        if (of.box->environment) of.box->without.insert(name);
    }
    // An object that got every other variable has none of those that it did not get.
    static void take_rest(const Value& to) {
        if (!to.box->environment)
            for (const std::string name : {"TZ", "LC_ALL"})
                if (!find(to, name)) to.box->without.insert(name);
        to.box->environment = true;
    }
    void set_at(const Value& of, const Value& key, const Value& value) {
        if (of.kind != Value::object || !of.box) return;
        if (key.kind == Value::rest) return take_rest(of);
        if (is_sort(of, Box::list) && key.kind == Value::number) {
            const auto i = static_cast<size_t>(std::max(0.0, key.n));
            if (i < 5000) {
                if (i >= of.box->items.size()) of.box->items.resize(i + 1, kUndefined);
                of.box->items[i] = value;
            }
            return;
        }
        const std::string name = text_of(key);
        if (is_sort(of, Box::list) && name == "length") {
            if (const auto n = number_of(value); n && *n >= 0 && *n < 5000) of.box->items.resize(static_cast<size_t>(*n), kUndefined);
            return;
        }
        if (is_sort(of, Box::builtin) && of.box->is == "$") return set(zx_, name, name == "cwd" || name == "env" || name == "prefix" || name == "postfix" ? value : Value());
        for (const Box* b = of.box.get(); b; b = b->above.get())
            if (const auto setter = b->setters.find(name); setter != b->setters.end()) {
                call(setter->second, of, {value});
                return;
            }
        if (is_sort(of, Box::builtin) && of.box->is == "process") {
            if (name == "env") environment_ = value;
            if (name == "argv") arguments_ = value;
            return;
        }
        if (is_sort(of, Box::builtin) && one_of(of.box->is, {"shelljs", "globalThis"}) && name != "env") {
            if (of.box->is == "globalThis") globals_[name] = value;
            return;
        }
        if (of.box->is == "env" && is_sort(of, Box::plain) && value.kind != Value::text) return set(of, name, of_text(text_of(value)));
        if (has_unknown(name)) return;
        set(of, name, value);
    }
    // ...a in an object, and Object.assign
    void add(const Value& to, const Value& more) {
        if (more.kind == Value::unknown && to.box) to.box->open = true;
        if (more.kind != Value::object || !more.box || !to.box) return;
        to.box->open |= more.box->open;
        if (is_sort(more, Box::list)) {
            for (size_t i = 0; i < more.box->items.size(); ++i) set(to, std::to_string(i), more.box->items[i]);
            return;
        }
        if (more.box->environment) {
            to.box->environment = true;
            for (const std::string name : {"TZ", "LC_ALL"})
                if (more.box->without.count(name)) {
                    if (!find(to, name)) to.box->without.insert(name);
                } else if (!find(more, name)) {
                    // The one outside comes over what was there.
                    auto& names = to.box->names;
                    names.erase(std::remove_if(names.begin(), names.end(), [&, of = name](const auto& n) { return n.first == of; }), names.end());
                    to.box->without.erase(name);
                }
        }
        for (const auto& [name, value] : std::vector(more.box->names)) set_at(to, of_text(name), value);
        for (const auto& [name, getter] : std::map(more.box->getters)) set(to, name, call(getter, more, {}));
    }
    std::vector<std::pair<Value, Value>> entries_of(const Value& of) {
        std::vector<std::pair<Value, Value>> out;
        if (of.kind != Value::object || !of.box) return out;
        if (is_sort(of, Box::list)) {
            for (size_t i = 0; i < of.box->items.size(); ++i) out.push_back({of_text(std::to_string(i)), of.box->items[i]});
            return out;
        }
        if (of.box->environment)
            for (const std::string name : {"TZ", "LC_ALL"})
                if (!of.box->without.count(name) && !find(of, name))
                    if (const auto is = outside_.variable(name)) out.push_back({of_text(name), of_text(*is)});
        for (const auto& [name, value] : of.box->names)
            if (name[0] != '#') out.push_back({of_text(name), value});
        for (const auto& [name, getter] : std::map(of.box->getters)) out.push_back({of_text(name), call(getter, of, {})});
        if (of.box->environment) out.push_back({Value(Value::rest), Value(Value::rest)});
        return out;
    }
    // What for (a of b) goes through. Nothing if that cannot be told.
    std::optional<Values> items_of(const Value& of, int depth = 0) {
        if (of.kind == Value::text) {
            if (has_unknown(of.is)) return std::nullopt;
            Values out;
            for (const char c : of.is) out.push_back(of_text(std::string(1, c)));
            return out;
        }
        if (is_sort(of, Box::list) || is_sort(of, Box::set)) return of.box->items;
        if (is_sort(of, Box::map)) {
            Values out;
            for (size_t i = 0; i + 1 < of.box->items.size(); i += 2) out.push_back(of_list({of.box->items[i], of.box->items[i + 1]}));
            return out;
        }
        if (!is_sort(of, Box::plain) ) return std::nullopt;
        if (const Value f = attribute(of, "Symbol.iterator"); depth == 0 && is_sort(f, Box::function)) return items_of(call(f, of, {}), depth + 1);
        const Value next = attribute(of, "next");
        if (!is_sort(next, Box::function)) return std::nullopt;
        Values out;
        while (out.size() < kMostTurns) {
            const Value one = waited(call(next, of, {}));
            if (!is_sort(one, Box::plain) || answer(attribute(one, "done")).value_or(true)) break;
            out.push_back(attribute(one, "value"));
        }
        return out;
    }

    // What of.name is, without the methods that every object has
    Value attribute(const Value& of, const std::string& name) {
        if (of.kind == Value::text) {
            if (name == "length") return known(of) ? of_number(static_cast<double>(of.is.size())) : Value();
            if (!name.empty() && name.find_first_not_of("0123456789") == std::string::npos && known(of)) {
                const size_t i = std::strtoul(name.c_str(), nullptr, 10);
                return i < of.is.size() ? of_text(of.is.substr(i, 1)) : kUndefined;
            }
            return method_of(of, name);
        }
        if (of.kind != Value::object || !of.box) return of.kind == Value::number ? method_of(of, name) : Value();
        for (const Box* b = of.box.get(); b; b = b->above.get()) {
            for (const auto& [is, value] : b->names)
                if (is == name) return value;
            if (const auto getter = b->getters.find(name); getter != b->getters.end()) return call(getter->second, of, {});
        }
        const Box& box = *of.box;
        if (box.environment) {
            if (has_unknown(name)) return {};
            if (box.without.count(name)) return kUndefined;
            const auto is = outside_.variable(name);
            if (!is && name == "npm_execpath") return of_text(at_ + "/node_modules/.bin/npm");
            if (!is && starts_with(name, "npm_")) return {};
            return is ? of_text(*is) : kUndefined;
        }
        switch (box.sort) {
            case Box::plain: return has_unknown(name) || box.open ? Value() : name == "hasOwnProperty" || name == "toString" ? method_of(of, name) : kUndefined;
            case Box::list:
                if (name == "length") return of_number(static_cast<double>(box.items.size()));
                if (!name.empty() && name.find_first_not_of("0123456789") == std::string::npos) {
                    const size_t i = std::strtoul(name.c_str(), nullptr, 10);
                    return i < box.items.size() ? box.items[i] : kUndefined;
                }
                return has_unknown(name) ? Value() : method_of(of, name);
            case Box::map:
            case Box::set:
                if (name == "size") return of_number(static_cast<double>(box.items.size() / (box.sort == Box::map ? 2 : 1)));
                return method_of(of, name);
            case Box::url:
                if (name == "pathname") return of_text(box.is);
                if (name == "href") return of_text("file://" + box.is);
                if (name == "protocol") return of_text("file:");
                return method_of(of, name);
            case Box::type:
                for (Value up = box.items.empty() ? Value() : box.items[0]; is_sort(up, Box::type); up = up.box->items.empty() ? Value() : up.box->items[0]) {
                    if (const Value* is = find(up, name)) return *is;
                    if (const auto getter = up.box->getters.find(name); getter != up.box->getters.end()) return call(getter->second, of, {});
                }
                if (name == "name") return of_text(box.code ? box.code->is : "");
                return kUndefined;
            case Box::function:
                if (name == "prototype") {
                    const Value made_for = new_value(Box::plain);
                    set(of, name, made_for);
                    return made_for;
                }
                if (name == "name") return of_text(box.code->is);
                if (name == "length") return of_number(static_cast<double>(box.code->kids.size() - 1));
                return one_of(name, {"call", "apply", "bind", "toString"}) ? method_of(of, name) : kUndefined;
            case Box::builtin: return part_of(box.is, name, of);
            case Box::child: return name == "stdin" || name == "stdout" || name == "stderr" ? of : one_of(name, {"exitCode", "status", "code"}) ? of_number(0) : name == "killed" || name == "failed" ? of_answer(false) : method_of(of, name);
            default: return method_of(of, name);
        }
    }
    static Value method_of(const Value& of, const std::string& name) {
        Value v = new_value(Box::method, name);
        v.box->items = {of};
        return v;
    }

    // ---- names

    Value* find_name(const std::string& name, const FramePtr& frame) {
        for (Frame* f = frame.get(); f; f = f->outer.get())
            if (const auto is = f->names.find(name); is != f->names.end()) return &is->second;
        return nullptr;
    }
    Value named(const std::string& name, const FramePtr& frame) {
        if (const Value* is = find_name(name, frame)) return is->kind == Value::link ? behind(*is) : *is;
        if (name == "undefined") return kUndefined;
        if (name == "null") return kNull;
        if (name == "true" || name == "false") return of_answer(name == "true");
        if (name == "NaN") return of_number(std::nan(""));
        if (name == "Infinity") return of_number(1e300);
        if (starts_with(name, "import.meta") || name == "new.target") return of_builtin(name);
        if (const auto is = globals_.find(name); is != globals_.end()) return is->second;
        static const std::set<std::string> known = {"process", "console", "JSON", "Math", "Object", "Array", "String", "Number", "Boolean", "Promise", "Map", "Set", "WeakMap", "WeakSet", "Date", "RegExp", "Error", "TypeError", "RangeError", "Symbol", "Reflect", "URL", "Buffer",
                                                    "setTimeout", "setImmediate", "setInterval", "clearTimeout", "clearInterval", "queueMicrotask", "parseInt", "parseFloat", "isNaN", "structuredClone", "globalThis", "global", "encodeURIComponent", "decodeURIComponent"};
        if (one_of(name, {"describe", "it", "test", "suite"})) out_.tests = true;
        if (known.count(name)) return of_builtin(name == "global" ? "globalThis" : name == "WeakMap" ? "Map" : name == "WeakSet" ? "Set" : name);
        if (all_names_ == "node -e" && one_of(name, {"child_process", "fs", "path", "os", "util", "url"})) return of_builtin(name);
        if (all_names_ == "zx" || all_names_ == "shelljs") return part_of(all_names_, name, {});
        return {};
    }
    // What an import stands for
    Value behind(const Value& link) {
        const auto known = modules_.find(link.is);
        if (known == modules_.end()) return {};
        Module& m = known->second;
        const std::string name = text_of(link.box->items[0]);
        const Value* own = find(m.own, "exports");
        if (m.exports) {
            if (!m.ready) hand_out_names(m);
            if (name == "*") return m.hands;
            if (const Value* is = find(m.hands, name)) return is->kind == Value::link ? behind(*is) : *is;
            return name == "default" && !m.ready ? Value() : m.ready ? kUndefined : Value();
        }
        if (name == "default") return *own;
        if (name == "*") {
            const Value all = new_value(Box::plain);
            add(all, *own);
            set(all, "default", *own);
            return all;
        }
        return own->kind == Value::object ? attribute(*own, name) : Value();
    }
    static Value new_link(const std::string& path, const std::string& name) {
        Value v = new_value(Box::plain);
        v.kind = Value::link, v.is = path, v.box->items = {of_text(name)};
        return v;
    }

    enum class How { change, here, whole };
    void assign_name(const std::string& name, const Value& value, const FramePtr& frame, How how) {
        if (how == How::here) {
            frame->names[name] = value;
            return;
        }
        if (how == How::change)
            if (Value* is = find_name(name, frame)) {
                *is = value;
                return;
            }
        Frame* f = frame.get();
        while (f->outer && !f->whole) f = f->outer.get();
        f->names[name] = value;
    }
    void assign(const Node& target, const Value& value, const FramePtr& frame, How how) {
        switch (target.kind) {
            case Node::name: return assign_name(target.is, value, frame, how);
            case Node::member: return set_at(evaluate(*target.kids[0], frame), of_text(target.is), value);
            case Node::index: {
                const Value of = evaluate(*target.kids[0], frame);
                return set_at(of, evaluate(*target.kids[1], frame), value);
            }
            case Node::assign: return assign(*target.kids[0], value.kind == Value::undefined ? evaluate_named(*target.kids[1], target.kids[0]->is, frame) : value, frame, how);
            case Node::many: return assign(*target.kids[0], value, frame, how);
            case Node::list: {
                const auto items = items_of(value);
                for (size_t i = 0; i < target.kids.size(); ++i) {
                    const Node& one = *target.kids[i];
                    if (one.kind == Node::nothing) continue;
                    if (one.kind == Node::spread) assign(*one.kids[0], items ? of_list(Values(items->begin() + static_cast<long>(std::min(i, items->size())), items->end())) : Value(), frame, how);
                    else assign(one, items ? i < items->size() ? (*items)[i] : kUndefined : Value(), frame, how);
                }
                return;
            }
            case Node::dict: {
                std::vector<std::string> taken;
                for (const Node* one : target.kids) {
                    if (one->kind == Node::spread) {
                        Value rest;
                        if (value.kind == Value::object && value.box) {
                            rest = new_value(Box::plain);
                            add(rest, value);
                            for (const auto& name : taken) remove(rest, name);
                        }
                        assign(*one->kids[0], rest, frame, how);
                        continue;
                    }
                    const std::string name = one->computed ? text_of(evaluate(*one->kids[1], frame)) : one->is;
                    taken.push_back(name);
                    assign(*one->kids[0], nullish(value) ? Value() : attribute(value, name), frame, how);
                }
                return;
            }
            default: return;
        }
    }

    // ---- statements

    enum class Flow { on, stop, next, give };

    void step() {
        if (++steps_ - ways_steps_ > kMostSteps / 4 || steps_ > kMostSteps) throw TooLong();
    }
    struct Deeper {
        Deeper(int& of, int most) : n(of) {
            if (++n > most) {
                --n;
                throw TooLong();
            }
        }
        ~Deeper() { --n; }
        int& n;
    };

    // Functions are there before the first statement runs, and so are the names of var.
    void statements_first(const Node& all, size_t from, const FramePtr& frame) {
        for (size_t i = from; i < all.kids.size(); ++i) {
            const Node* s = all.kids[i];
            if ((s->kind == Node::hand_out_own || s->kind == Node::hand_out_default) && !s->kids.empty()) s = s->kids[0];
            if (s->kind == Node::function && s->declared && !s->is.empty()) frame->names[s->is] = new_function(*s, frame);
        }
    }
    Flow statements(const Node& all, size_t from, const FramePtr& frame) {
        statements_first(all, from, frame);
        for (size_t i = from; i < all.kids.size(); ++i)
            if (const Flow flow = statement(*all.kids[i], frame); flow != Flow::on) return flow;
        return Flow::on;
    }
    Flow block(const Node& b, const FramePtr& frame) {
        if (b.kind != Node::block) return statement(b, frame);
        const bool own = std::any_of(b.kids.begin(), b.kids.end(), [](const Node* s) { return (s->kind == Node::declare && s->is != "var") || s->kind == Node::function || s->kind == Node::type; });
        return statements(b, 0, own ? new_frame(frame) : frame);
    }

    Flow statement(const Node& s, const FramePtr& frame) {
        step();
        const Deeper deeper(depth_, 900);
        switch (s.kind) {
            case Node::block: return block(s, frame);
            case Node::expression: evaluate(*s.kids[0], frame); return Flow::on;
            case Node::declare:
                for (const Node* one : s.kids) {
                    const How how = s.is == "var" ? How::whole : How::here;
                    if (one->kind == Node::assign) assign(*one->kids[0], evaluate_named(*one->kids[1], one->kids[0]->is, frame), frame, how);
                    else if (one->kind == Node::name && (how == How::here || !find_name(one->is, frame))) assign_name(one->is, kUndefined, frame, how);
                }
                return Flow::on;
            case Node::function: return Flow::on;
            case Node::type: frame->names[s.is] = new_type(s, frame); return Flow::on;
            case Node::give:
                given_ = s.kids.empty() ? kUndefined : evaluate(*s.kids[0], frame);
                return Flow::give;
            case Node::raise: throw Thrown{s.kids.empty() ? kUndefined : evaluate(*s.kids[0], frame)};
            case Node::when:
                if (truth(evaluate(*s.kids[0], frame), &s)) return block(*s.kids[1], frame);
                return s.kids.size() > 2 ? block(*s.kids[2], frame) : Flow::on;
            case Node::loop: return loop(s, frame, "");
            case Node::each: return each(s, frame, "");
            case Node::labelled:
                if (s.kids[0]->kind == Node::loop) return loop(*s.kids[0], frame, s.is);
                if (s.kids[0]->kind == Node::each) return each(*s.kids[0], frame, s.is);
                if (const Flow flow = statement(*s.kids[0], frame); flow != Flow::stop || label_ != s.is) return flow;
                return Flow::on;
            case Node::stop: label_ = s.is; return Flow::stop;
            case Node::next: label_ = s.is; return Flow::next;
            case Node::choose: return choose(s, frame);
            case Node::attempt: return attempt(s, frame);
            case Node::hand_out_own: {
                const Flow flow = statement(*s.kids[0], frame);
                if (!module_) return flow;
                module_->exports = true;
                if (s.kids[0]->kind == Node::declare)
                    for (const Node* one : s.kids[0]->kids) names_in(*one, [&](const std::string& name) { hand_out(name, name, frame); });
                else hand_out(s.kids[0]->is, s.kids[0]->is, frame);
                return flow;
            }
            case Node::hand_out_default:
                if (!module_) return Flow::on;
                module_->exports = true;
                if (s.kids[0]->declared && !s.kids[0]->is.empty()) {
                    if (s.kids[0]->kind == Node::type) statement(*s.kids[0], frame);
                    set(module_->hands, "default", named(s.kids[0]->is, frame));
                } else set(module_->hands, "default", evaluate(*s.kids[0], frame));
                return Flow::on;
            case Node::hand_out:
                if (!module_ || !s.is.empty()) return Flow::on;
                module_->exports = true;
                for (const Node* one : s.kids) module_->later.push_back({one->more, one->is});
                return Flow::on;
            default: return Flow::on;
        }
    }
    void hand_out(const std::string& name, const std::string& own, const FramePtr& frame) {
        module_->later.push_back({name, own});
        if (const Value* is = find_name(own, frame)) set(module_->hands, name, *is);
    }
    static void names_in(const Node& target, const std::function<void(const std::string&)>& f) {
        if (target.kind == Node::name) f(target.is);
        else if (target.kind == Node::assign || target.kind == Node::spread || target.kind == Node::field) names_in(*target.kids[0], f);
        else if (target.kind == Node::list || target.kind == Node::dict)
            for (const Node* one : target.kids) names_in(*one, f);
    }

    // Whether a loop goes on after this
    bool goes_on(Flow& flow, const std::string& label) const {
        if (flow == Flow::on) return true;
        if (flow == Flow::give || (!label_.empty() && label_ != label)) return false;
        const bool on = flow == Flow::next;
        flow = Flow::on;
        return on;
    }
    Flow loop(const Node& s, const FramePtr& frame, const std::string& label) {
        FramePtr inside = new_frame(frame);
        if (s.kids[0]->kind != Node::nothing) s.kids[0]->kind == Node::declare ? (void)statement(*s.kids[0], inside) : (void)evaluate(*s.kids[0], inside);
        for (size_t turn = 0; turn < kMostTurns; ++turn) {
            if (!(s.first && turn == 0) && s.kids[1]->kind != Node::nothing) {
                const Value is = evaluate(*s.kids[1], inside);
                const auto sure = answer(is);
                // Nobody knows how often: once, or not at all
                if (sure ? !*sure : turn > 0 || !pick(&s)) break;
            }
            Flow flow = block(*s.kids[3], inside);
            if (!goes_on(flow, label)) return flow;
            // Each turn has names of its own.
            const FramePtr next = new_frame(frame);
            next->names = inside->names, inside = next;
            if (s.kids[2]->kind != Node::nothing) evaluate(*s.kids[2], inside);
        }
        return Flow::on;
    }
    Flow each(const Node& s, const FramePtr& frame, const std::string& label) {
        const Value of = evaluate(*s.kids[1], frame);
        Values all;
        if (s.is == "in") {
            if (of.kind == Value::object)
                for (const auto& [key, value] : entries_of(of)) all.push_back(key);
            else if (!nullish(of)) all = {Value()};
        } else if (const auto items = items_of(of)) all = *items;
        else all = {Value()};
        for (size_t i = 0; i < all.size() && i < kMostTurns; ++i) {
            const FramePtr inside = new_frame(frame);
            const Value one = waited(all[i]);
            if (s.kids[0]->kind == Node::declare) assign(*s.kids[0]->kids[0], one, inside, s.kids[0]->is == "var" ? How::whole : How::here);
            else assign(*s.kids[0], one, inside, How::change);
            Flow flow = block(*s.kids[2], inside);
            if (!goes_on(flow, label)) return flow;
        }
        return Flow::on;
    }
    Flow choose(const Node& s, const FramePtr& outer) {
        const Value of = evaluate(*s.kids[0], outer);
        const FramePtr frame = new_frame(outer);
        size_t from = 0;
        for (size_t i = 1; i < s.kids.size() && from == 0; ++i) {
            const Node& test = *s.kids[i]->kids[0];
            if (test.kind == Node::nothing) continue;
            const auto is = same(of, evaluate(test, frame));
            if (is ? *is : pick(s.kids[i])) from = i;
        }
        for (size_t i = 1; i < s.kids.size() && from == 0; ++i)
            if (s.kids[i]->kids[0]->kind == Node::nothing) from = i;
        for (size_t i = from; from > 0 && i < s.kids.size(); ++i) {
            const Flow flow = statements(*s.kids[i], 1, frame);
            if (flow == Flow::stop && label_.empty()) return Flow::on;
            if (flow != Flow::on) return flow;
        }
        return Flow::on;
    }
    Flow attempt(const Node& s, const FramePtr& frame) {
        Flow flow = Flow::on;
        const size_t before = perhaps_;
        const auto handle = [&](const Value& what) {
            const FramePtr inside = new_frame(frame);
            if (s.kids[1]->kind != Node::nothing) assign(*s.kids[1], what, inside, How::here);
            flow = block(*s.kids[2], inside);
        };
        const auto finally = [&] {
            if (s.kids[3]->kind == Node::nothing) return;
            const Value kept = given_;
            if (const Flow last = block(*s.kids[3], frame); last != Flow::on) flow = last;
            else given_ = kept;
        };
        try {
            try {
                flow = block(*s.kids[0], frame);
                // A program or a package may not be there.
                if (perhaps_ != before && s.kids[2]->kind != Node::nothing && !pick(&s)) handle(Value());
            } catch (const Thrown& t) {
                if (s.kids[2]->kind == Node::nothing) throw;
                handle(t.what);
            }
        } catch (const Thrown&) {
            finally();
            if (flow != Flow::on) return flow;
            throw;
        }
        finally();
        return flow;
    }

    // ---- modules

    void from_module(const Node& s, const FramePtr& frame) {
        const std::string path = js_module(s.is, folder_of(file_ == "[eval]" ? at_ + "/a" : file_));
        const bool own = !path.empty();
        if (own) load(path);
        if (s.kind == Node::import) {
            if (!own && ends_with(s.is, "/globals")) all_names_ = "zx";
            for (const Node* one : s.kids) frame->names[one->more] = own ? new_link(path, one->is) : from_package(s.is, one->is);
            if (!own && s.kids.empty()) from_package(s.is, "*");
            return;
        }
        if (!module_) return;
        module_->exports = true;
        if (s.kind == Node::hand_out)
            for (const Node* one : s.kids) set(module_->hands, one->more, own ? new_link(path, one->is) : from_package(s.is, one->is));
        else if (!s.more.empty()) set(module_->hands, s.more, own ? new_link(path, "*") : from_package(s.is, "*"));
        else if (own) {
            Module& from = modules_[path];
            const Value all = from.exports ? from.hands : *find(from.own, "exports");
            if (all.kind == Value::object)
                for (const auto& [name, value] : std::vector(all.box->names))
                    if (name != "default") set(module_->hands, name, value);
        }
    }
    // A package from elsewhere. Only some of them are known.
    Value from_package(std::string name, const std::string& part) {
        if (starts_with(name, "node:")) name.erase(0, 5);
        else if (name == "test") return {};
        if (name == "zx/core") name = "zx";
        if (name == "shelljs/global" || name == "shelljs/make") {
            // target.test = function () { ... } for "node make.js test"
            if (name == "shelljs/make") {
                const Value target = globals_["target"] = new_value(Box::plain);
                later_.push_back([this, target] {
                    Values names;
                    for (const auto& w : own_arguments())
                        if (w.kind != Value::text || w.is != "--") names.push_back(w);
                        else break;
                    if (names.empty()) names.push_back(of_text("all"));
                    for (const auto& n : names)
                        if (const Value f = attribute(target, text_of(n)); callable(f)) call(f, target, {});
                });
            }
            all_names_ = "shelljs", name = "shelljs";
        }
        if (one_of(name, {"jest/bin/jest", "jest/bin/jest.js", "jest-cli/bin/jest", "jest-cli/bin/jest.js"})) {
            Values words = {of_text("jest")};
            words.insert(words.end(), arguments_.box->items.begin() + std::min<long>(2, static_cast<long>(arguments_.box->items.size())), arguments_.box->items.end());
            start(words, {}, false);
        }
        if (one_of(name, {"assert", "assert/strict", "test", "tape", "tap", "uvu", "uvu/assert", "chai", "expect", "zora", "should", "@hapi/lab", "power-assert", "baretest", "supertest"})) out_.tests = true;
        if (js_package(name)) {
            load("\n" + name);
            return behind(new_link("\n" + name, part));
        }
        static const std::set<std::string> modules = {"child_process", "fs", "fs/promises", "path", "path/posix", "os", "util", "url", "process", "timers/promises", "timers", "module", "assert", "worker_threads",
                                                      "execa", "zx", "cross-spawn", "shelljs", "tinyexec", "minimist", "mri", "yargs-parser", "fs-extra", "graceful-fs", "concurrently", "npm-run-all", "npm-run-all2", "jest", "jest-cli", "@jest/core", "vitest/node", "dotenv", "child-process-promise", "nano-spawn", "@actions/exec"};
        if (!modules.count(name)) {
            ++perhaps_;
            return {};
        }
        if (name == "path/posix") name = "path";
        if (name == "fs-extra" || name == "graceful-fs") name = "fs";
        if (name == "npm-run-all2") name = "npm-run-all";
        if (name == "mri" || name == "yargs-parser") name = "minimist";
        if (part == "*" || part == "default") return of_builtin(name);
        return part_of(name, part, {});
    }
    Value require(const std::string& name) {
        if (has_unknown(name)) return {};
        const std::string path = js_module(name, folder_of(file_ == "[eval]" ? at_ + "/a" : file_));
        const std::string plain = starts_with(name, "node:") ? name.substr(5) : name;
        if (path.empty() && !js_package(plain)) return from_package(name, "*");
        Module& m = load(path.empty() ? "\n" + plain : path);
        return m.exports ? m.hands : *find(m.own, "exports");
    }

    // ---- functions and classes

    Value new_function(const Node& f, const FramePtr& frame) {
        Value v = new_value(Box::function, file_);
        v.box->code = &f, v.box->around = frame;
        return v;
    }
    Value new_type(const Node& c, const FramePtr& outer) {
        const FramePtr frame = new_frame(outer);
        const Value type = new_value(Box::type, file_), prototype = new_value(Box::plain);
        type.box->code = &c, type.box->around = frame;
        type.box->items = {c.kids[0]->kind == Node::nothing ? kUndefined : evaluate(*c.kids[0], outer)};
        if (is_sort(type.box->items[0], Box::type) || is_sort(type.box->items[0], Box::function))
            if (const Value up = attribute(type.box->items[0], "prototype"); up.kind == Value::object) prototype.box->above = up.box;
        set(type, "prototype", prototype);
        set(prototype, "constructor", type);
        if (!c.is.empty()) frame->names[c.is] = type;
        frame->names["\nclass"] = type;
        for (size_t i = 1; i < c.kids.size(); ++i) {
            const Node& field = *c.kids[i];
            const Value& to = field.fixed ? type : prototype;
            const std::string name = field.computed ? text_of(evaluate(*field.kids[1], frame)) : field.is;
            if (name == "static {}") call(new_function(*field.kids[0], frame), type, {});
            else if (!field.more.empty()) (field.more == "get" ? to.box->getters : to.box->setters)[name] = new_function(*field.kids[0], frame);
            else if (field.first) set(to, name, new_function(*field.kids[0], frame));
            else if (field.fixed) set(type, name, field.kids[0]->kind == Node::nothing ? kUndefined : field_value(*field.kids[0], name, type, frame));
        }
        return type;
    }
    Value field_value(const Node& e, const std::string& name, const Value& self, const FramePtr& around) {
        const FramePtr frame = new_frame(around, true);
        frame->names["this"] = self;
        return evaluate_named(e, name, frame);
    }
    // Everything that "new" does after the object is there
    void construct(const Value& type, const Value& self, const Values& given) {
        if (is_sort(type, Box::function)) {
            call(type, self, given);
            return;
        }
        if (!is_sort(type, Box::type)) return;
        const Value& up = type.box->items[0];
        const Value* own = find(attribute(type, "prototype"), "constructor");
        if (own && is_sort(*own, Box::function)) {
            if (up.kind == Value::undefined) fields(type, self);
            call(*own, self, given);
        } else construct(up, self, given), fields(type, self);
    }
    void fields(const Value& type, const Value& self) {
        const Node& c = *type.box->code;
        for (size_t i = 1; i < c.kids.size(); ++i) {
            const Node& field = *c.kids[i];
            if (field.fixed || field.first || !field.more.empty()) continue;
            const std::string name = field.computed ? text_of(evaluate(*field.kids[1], type.box->around)) : field.is;
            set(self, name, field.kids[0]->kind == Node::nothing ? kUndefined : field_value(*field.kids[0], name, self, type.box->around));
        }
    }
    Value make(const Value& what, const Values& given, const Node* place) {
        if (is_sort(what, Box::builtin)) return make_builtin(what.box->is, given);
        if (is_sort(what, Box::type) || is_sort(what, Box::function)) {
            const Value self = new_value(Box::plain);
            if (const Value prototype = attribute(what, "prototype"); prototype.kind == Value::object) self.box->above = prototype.box;
            if (is_sort(what, Box::type)) construct(what, self, given);
            else if (const Value own = call(what, self, given); own.kind == Value::object) return own;
            return self;
        }
        return hands_on(given, place);
    }

    Value call(const Value& what, const Value& self, const Values& given, const Node* place = nullptr) {
        step();
        if (what.kind != Value::object || !what.box) return hands_on(given, place);
        switch (what.box->sort) {
            case Box::function: return call_function(what, self, given);
            case Box::method: return call_method(what.box->items[0], what.box->is, given, place);
            case Box::builtin: return call_builtin(what, given, place);
            default: return hands_on(given, place);
        }
    }
    Value call_function(const Value& f, const Value& self, const Values& given) {
        if (calls_ >= 60) {  // One that calls itself, and nobody knows when it stops
            out_.whole = false;
            return {};
        }
        const Deeper deeper(calls_, 60);
        const Node& code = *f.box->code;
        // main(); process.env.TZ = "UTC"; What stands behind the first await of main() comes later than that.
        const bool root = code.async && !alone_ && awaits_ == 0 && !in_jobs_;
        struct Alone {
            Runner& of;
            const bool root;
            ~Alone() {
                if (root) of.alone_ = of.loose_ = false;
            }
        } const alone{*this, root};
        if (root) alone_ = true;
        const FramePtr frame = new_frame(f.box->around, true);
        if (!code.arrow) {
            frame->names["this"] = self;
            frame->names["arguments"] = of_list(given);
            if (!code.declared && !code.is.empty() && !find_name(code.is, f.box->around)) frame->names[code.is] = f;
        }
        const std::string file = std::exchange(file_, f.box->is);
        const Value yielded = std::exchange(yielded_, code.yields ? of_list({}) : Value());
        const Value before = std::exchange(given_, kUndefined);
        Value out;
        std::optional<Value> failed;
        const auto back = [&] { file_ = file, given_ = before; };
        try {
            for (size_t i = 1; i < code.kids.size(); ++i) {
                const Node* to = code.kids[i];
                const bool own = to->kind == Node::one;
                if (own) to = to->kids[0];
                if (to->kind == Node::spread) assign(*to->kids[0], of_list(i - 1 < given.size() ? Values(given.begin() + static_cast<long>(i) - 1, given.end()) : Values()), frame, How::here);
                else assign(*to, i - 1 < given.size() ? given[i - 1] : kUndefined, frame, How::here);
                if (own) names_in(*to, [&](const std::string& name) { set_at(self, of_text(name), frame->names[name]); });
            }
            const Node& body = *code.kids[0];
            if ((body.kind == Node::block ? statements(body, 0, frame) : statement(body, frame)) == Flow::give) out = given_;
            else out = kUndefined;
        } catch (const Thrown& t) {
            if (!code.async) {
                back(), yielded_ = yielded;
                throw;
            }
            failed = t.what;
        } catch (...) {
            back(), yielded_ = yielded;
            throw;
        }
        back();
        if (code.yields) out = std::exchange(yielded_, yielded);
        else yielded_ = yielded;
        if (!code.async || code.yields) return out;
        const Value promise = new_value(Box::promise);
        settle(promise, failed ? 2 : 1, failed ? *failed : out);
        return promise;
    }
    // Nobody knows what this function does. It may well call those that it gets.
    Value hands_on(const Values& given, const Node* place) {
        (void)place;
        for (const auto& one : given)
            if (is_sort(one, Box::function) || (is_sort(one, Box::method) && callable(one.box->items[0]))) {
                const Value out = call(one, kUndefined, {Value(), Value(), Value()});
                if (is_sort(out, Box::promise)) waited(out);
            }
        return {};
    }

    // ---- promises

    void settle(const Value& promise, int state, const Value& value) {
        if (promise.box->state != 0) return;
        if (state == 1 && is_sort(value, Box::promise)) {
            when_settled(value, [this, promise, value] { settle(promise, value.box->state, value.box->items[0]); });
            return;
        }
        if (state == 1 && value.kind == Value::object && value.box && !is_sort(value, Box::child))
            if (const Value then = attribute(value, "then"); is_sort(then, Box::function)) {
                call(then, value, {settler(promise, 1), settler(promise, 2)});
                return;
            }
        promise.box->state = state, promise.box->items = {value};
        for (auto& job : std::exchange(promise.box->then, {})) jobs_.push_back(std::move(job));
    }
    void when_settled(const Value& promise, std::function<void()> job) {
        if (promise.box->state) jobs_.push_back(std::move(job));
        else promise.box->then.push_back(std::move(job));
    }
    static Value settler(const Value& promise, int state) {
        Value v = new_value(Box::builtin, state == 1 ? "\nresolve" : "\nreject");
        v.box->items = {promise};
        return v;
    }
    static Value ready(const Value& value) {
        Value promise = new_value(Box::promise);
        promise.box->state = 1, promise.box->items = {value};
        return promise;
    }
    // What "await" gives
    Value waited(const Value& v) {
        if (alone_ && !loose_) loose_ = true;
        if (v.kind == Value::object && v.box && !is_sort(v, Box::promise))
            if (const Value then = attribute(v, "then"); is_sort(then, Box::function)) {
                const Value promise = new_value(Box::promise);
                settle(promise, 1, v);
                return waited(promise);
            }
        if (!is_sort(v, Box::promise)) return v;
        while (v.box->state == 0)
            if (!one_job()) return {};
        if (v.box->state == 2) throw Thrown{v.box->items[0]};
        return waited(v.box->items[0]);
    }
    Value then(const Value& promise, const Value& good, const Value& bad, bool always = false) {
        const Value out = new_value(Box::promise);
        when_settled(promise, [this, promise, good, bad, out, always] {
            const Value& f = promise.box->state == 1 ? good : bad;
            const Value is = promise.box->items[0];
            if (!callable(f)) return settle(out, promise.box->state, is);
            try {
                const Value value = call(f, kUndefined, always ? Values() : Values{is});
                always ? settle(out, promise.box->state, is) : settle(out, 1, value);
            } catch (const Thrown& t) {
                settle(out, 2, t.what);
            }
        });
        return out;
    }

    // ---- expressions

    // A function without a name takes the one of the variable.
    Value evaluate_named(const Node& e, const std::string&, const FramePtr& frame) { return evaluate(e, frame); }

    void arguments(const Node& of, Values& given, const FramePtr& frame) {
        for (size_t i = 1; i < of.kids.size(); ++i) {
            if (of.kids[i]->kind != Node::spread) {
                given.push_back(evaluate(*of.kids[i], frame));
                continue;
            }
            const Value more = evaluate(*of.kids[i]->kids[0], frame);
            if (const auto items = items_of(more)) given.insert(given.end(), items->begin(), items->end());
            else if (!nullish(more)) given.emplace_back();
        }
    }

    // a?.b.c: if a is not there, nothing behind it is looked at
    Value chain(const Node& e, const FramePtr& frame, bool& cut, Value* self = nullptr) {
        const Deeper deeper(depth_, 900);
        const Node& front = *e.kids[0];
        const bool deep = front.kind == Node::member || front.kind == Node::index || front.kind == Node::call;
        Value receiver;
        const Value of = deep ? chain(front, frame, cut, &receiver) : evaluate(front, frame);
        if (cut) return kUndefined;
        if (e.maybe && nullish(of)) {
            cut = true;
            return kUndefined;
        }
        if (e.kind == Node::call) {
            if (front.kind == Node::name && front.is == "super") {
                if (const Value* type = find_name("\nclass", frame))
                    if (Value* own = find_name("this", frame)) {
                        Values given;
                        arguments(e, given, frame);
                        construct(type->box->items[0], *own, given);
                        fields(*type, *own);
                    }
                return kUndefined;
            }
            Values given;
            arguments(e, given, frame);
            if (front.kind == Node::name && front.is == "eval" && !given.empty() && given[0].kind == Value::text) return {};
            if (front.kind == Node::name && given.size() > 1 && given[0].kind == Value::text && callable(given.back()) && one_of(front.is, {"test", "it", "describe", "suite"})) out_.tests = true;
            // What compilers put around a module
            if ((front.kind == Node::name || front.kind == Node::member) && !given.empty() && is_sort(given[0], Box::builtin) && one_of(front.is, {"__importStar", "__importDefault", "__toESM", "_interopRequireWildcard", "_interopRequireDefault", "_interop_require_wildcard", "_interop_require_default", "_interopNamespace", "_interopDefault"})) return given[0];
            if (of.kind == Value::unknown && front.kind == Node::member) return call_method(receiver, front.is, given, &e);
            return call(of, receiver, given, &e);
        }
        if (self) *self = of;
        if (front.kind == Node::name && front.is == "super") {
            const Value* type = find_name("\nclass", frame);
            const Value* own = find_name("this", frame);
            if (self && own) *self = *own;
            if (!type || !own) return {};
            const Value up = own->box == type->box ? type->box->items[0] : attribute(type->box->items[0], "prototype");
            return up.kind == Value::object ? attribute(up, e.is) : Value();
        }
        if (e.kind == Node::member) return attribute(of, e.is);
        const Value key = evaluate(*e.kids[1], frame);
        return value_at(of, key);
    }
    Value value_at(const Value& of, const Value& key) {
        if (key.kind == Value::rest) return Value(Value::rest);
        if (key.kind == Value::number && (of.kind == Value::text || is_sort(of, Box::list)) && (key.n < 0 || key.n != std::floor(key.n))) return kUndefined;
        if (!known(key)) return {};
        return attribute(of, text_of(key));
    }

    Value evaluate(const Node& e, const FramePtr& frame) {
        step();
        const Deeper deeper(depth_, 900);
        switch (e.kind) {
            case Node::number: return of_number(e.is.size() > 1 && e.is[0] == '0' && std::string("bBoO").find(e.is[1]) != std::string::npos ? static_cast<double>(std::strtoll(e.is.c_str() + 2, nullptr, e.is[1] == 'b' || e.is[1] == 'B' ? 2 : 8)) : std::strtod(e.is.c_str(), nullptr));
            case Node::text: return of_text(e.is);
            case Node::filled: {
                std::string out;
                for (size_t i = 0; i < e.kids.size(); ++i) out += i % 2 ? text_of(evaluate(*e.kids[i], frame)) : e.kids[i]->is;
                return of_text(out);
            }
            case Node::tagged: {
                Value self;
                bool cut = false;
                const Node& front = *e.kids[0];
                const Value f = front.kind == Node::member || front.kind == Node::index || front.kind == Node::call ? chain(front, frame, cut, &self) : evaluate(front, frame);
                Values texts, raw, given = {Value()};
                for (size_t i = 0; i < e.kids[1]->kids.size(); ++i)
                    if (i % 2) given.push_back(evaluate(*e.kids[1]->kids[i], frame));
                    else texts.push_back(of_text(e.kids[1]->kids[i]->is)), raw.push_back(of_text(e.kids[1]->kids[i]->more));
                given[0] = of_list(texts);
                set(given[0], "raw", of_list(raw));
                return call(f, self, given, &e);
            }
            case Node::regex: {
                Value v = new_value(Box::regex, e.is);
                set(v, "flags", of_text(e.more)), set(v, "source", of_text(e.is)), set(v, "lastIndex", of_number(0));
                return v;
            }
            case Node::name:
                if (e.is == "import.meta") return of_builtin("import.meta");
                if (starts_with(e.is, "import.meta")) return part_of("import.meta", e.is.substr(12), {});
                if (e.is == "this") {
                    const Value* own = find_name("this", frame);
                    return own ? *own : kUndefined;
                }
                return named(e.is, frame);
            case Node::member:
            case Node::index:
            case Node::call: {
                bool cut = false;
                return chain(e, frame, cut);
            }
            case Node::make: {
                const Value what = evaluate(*e.kids[0], frame);
                Values given;
                arguments(e, given, frame);
                return make(what, given, &e);
            }
            case Node::load: {
                const std::string name = e.kids.empty() ? kUnknown : text_of(evaluate(*e.kids[0], frame));
                if (has_unknown(name)) return ready({});
                const std::string path = js_module(starts_with(name, "file://") ? name.substr(7) : name, folder_of(file_ == "[eval]" ? at_ + "/a" : file_));
                if (path.empty()) return ready(from_package(name, "*"));
                load(path);
                return ready(behind(new_link(path, "*")));
            }
            case Node::list: {
                const Value out = new_value(Box::list);
                for (const Node* one : e.kids)
                    if (one->kind == Node::spread) {
                        const Value more = evaluate(*one->kids[0], frame);
                        if (const auto items = items_of(more)) out.box->items.insert(out.box->items.end(), items->begin(), items->end());
                        else out.box->items.emplace_back();
                        if (out.box->items.size() > 20000) throw TooLong();
                    } else out.box->items.push_back(one->kind == Node::nothing ? kUndefined : evaluate(*one, frame));
                return out;
            }
            case Node::dict: {
                const Value out = new_value(Box::plain);
                for (const Node* one : e.kids) {
                    if (one->kind == Node::spread) {
                        add(out, evaluate(*one->kids[0], frame));
                        continue;
                    }
                    const Value key = one->computed ? evaluate(*one->kids[1], frame) : of_text(one->is);
                    if (!one->more.empty()) (one->more == "get" ? out.box->getters : out.box->setters)[text_of(key)] = new_function(*one->kids[0], frame);
                    else set_at(out, key, evaluate_named(*one->kids[0], one->is, frame));
                }
                return out;
            }
            case Node::function: return new_function(e, frame);
            case Node::type: return new_type(e, frame);
            case Node::one: return one(e, frame);
            case Node::change: {
                const auto n = number_of(evaluate(*e.kids[0], frame));
                const Value now = n ? of_number(*n + (e.is == "++" ? 1 : -1)) : Value();
                assign(*e.kids[0], now, frame, How::change);
                return e.first || !n ? now : of_number(*n);
            }
            case Node::two: {
                if (e.is == "&&" || e.is == "||" || e.is == "?\?") {
                    const Value left = evaluate(*e.kids[0], frame);
                    if (e.is == "?\?" ? !nullish(left) && (left.kind != Value::unknown || pick(&e)) : truth(left, &e) == (e.is == "||")) return left;
                    return evaluate(*e.kids[1], frame);
                }
                // "a" + "b" + "c" can be long.
                std::vector<const Node*> all = {&e};
                while (all.back()->kids[0]->kind == Node::two && !one_of(all.back()->kids[0]->is, {"&&", "||", "?\?"})) all.push_back(all.back()->kids[0]);
                Value left = evaluate(*all.back()->kids[0], frame);
                for (; !all.empty(); all.pop_back()) left = operation(all.back()->is, left, evaluate(*all.back()->kids[1], frame));
                return left;
            }
            case Node::choice: return evaluate(*e.kids[truth(evaluate(*e.kids[0], frame), &e) ? 1 : 2], frame);
            case Node::assign: {
                const std::string sign = e.is.substr(0, e.is.size() - 1);
                if (sign.empty()) {
                    const Value value = evaluate_named(*e.kids[1], e.kids[0]->is, frame);
                    assign(*e.kids[0], value, frame, How::change);
                    return value;
                }
                const Value now = evaluate(*e.kids[0], frame);
                if (sign == "&&" || sign == "||" || sign == "?\?") {
                    if (sign == "?\?" ? !nullish(now) && (now.kind != Value::unknown || pick(&e)) : truth(now, &e) == (sign == "||")) return now;
                    const Value value = evaluate(*e.kids[1], frame);
                    assign(*e.kids[0], value, frame, How::change);
                    return value;
                }
                const Value value = operation(sign, now, evaluate(*e.kids[1], frame));
                assign(*e.kids[0], value, frame, How::change);
                return value;
            }
            case Node::many: {
                Value last;
                for (const Node* one : e.kids) last = evaluate(*one, frame);
                return last;
            }
            case Node::yield: {
                const Value value = e.kids.empty() ? kUndefined : evaluate(*e.kids[0], frame);
                if (!is_sort(yielded_, Box::list)) return {};
                auto& all = yielded_.box->items;
                if (!e.first) all.push_back(value);
                else if (const auto items = items_of(value)) all.insert(all.end(), items->begin(), items->end());
                if (all.size() > 1000) throw TooLong();
                return {};
            }
            case Node::await: {
                ++awaits_;
                Value is;
                try {
                    is = evaluate(*e.kids[0], frame);
                } catch (...) {
                    --awaits_;
                    throw;
                }
                --awaits_;
                return waited(is);
            }
            default: return {};
        }
    }

    Value one(const Node& e, const FramePtr& frame) {
        if (e.is == "delete") {
            const Node& what = *e.kids[0];
            if (what.kind == Node::member || what.kind == Node::index) {
                const Value of = evaluate(*what.kids[0], frame);
                const Value key = what.kind == Node::member ? of_text(what.is) : evaluate(*what.kids[1], frame);
                if (of.kind == Value::object && of.box && known(key)) remove(of, text_of(key));
            }
            return of_answer(true);
        }
        const Value is = evaluate(*e.kids[0], frame);
        if (e.is == "!") {
            const auto a = answer(is);
            return a ? of_answer(!*a) : Value();
        }
        if (e.is == "typeof") {
            switch (is.kind) {
                case Value::undefined: return of_text("undefined");
                case Value::null: return of_text("object");
                case Value::boolean: return of_text("boolean");
                case Value::number: return of_text("number");
                case Value::text: return of_text("string");
                case Value::object: return of_text(callable(is) ? "function" : "object");
                default: return {};
            }
        }
        if (e.is == "void") return kUndefined;
        const auto n = number_of(is);
        if (!n) return {};
        return of_number(e.is == "-" ? -*n : e.is == "~" ? -*n - 1 : *n);
    }

    static std::optional<bool> same(const Value& a, const Value& b) {
        // Every other variable is not TZ.
        if (a.kind == Value::rest || b.kind == Value::rest) {
            const Value& other = a.kind == Value::rest ? b : a;
            if (other.kind == Value::text && (other.is == "TZ" || other.is == "LC_ALL")) return false;
            return std::nullopt;
        }
        if (a.kind == Value::unknown || b.kind == Value::unknown) return std::nullopt;
        if (a.kind != b.kind) return false;
        if (a.kind == Value::text) {
            if (has_unknown(a.is) || has_unknown(b.is)) return std::nullopt;
            // What we set can be anything.
            if (a.is != b.is && (a.is == "$TZ" || b.is == "$TZ" || a.is == "$LC_ALL" || b.is == "$LC_ALL")) return std::nullopt;
            return a.is == b.is;
        }
        if (a.kind == Value::object) return a.box == b.box || (is_sort(a, Box::builtin) && is_sort(b, Box::builtin) && a.box->is == b.box->is);
        return a.kind == Value::undefined || a.kind == Value::null || a.n == b.n;
    }
    Value operation(const std::string& sign, const Value& a, const Value& b) {
        const auto say = [](std::optional<bool> is, bool turned) { return is ? of_answer(*is != turned) : Value(); };
        if (sign == "===" || sign == "!==") return say(same(a, b), sign == "!==");
        if (sign == "==" || sign == "!=") {
            if (nullish(a) || nullish(b)) {
                const Value& other = nullish(a) ? b : a;
                return say(other.kind == Value::unknown ? std::nullopt : std::optional(nullish(other)), sign == "!=");
            }
            if (a.kind != b.kind && known(a) && known(b))
                if (const auto x = number_of(a), y = number_of(b); x && y) return of_answer((*x == *y) != (sign == "!="));
            return say(same(a, b), sign == "!=");
        }
        if (sign == "in") {
            if (b.kind != Value::object || !b.box || !known(a)) return {};
            const std::string name = text_of(a);
            if (b.box->environment) return b.box->without.count(name) ? of_answer(false) : find(b, name) || outside_.variable(name) ? of_answer(true) : of_answer(false);
            for (const Box* box = b.box.get(); box; box = box->above.get()) {
                if (box->getters.count(name)) return of_answer(true);
                for (const auto& [is, value] : box->names)
                    if (is == name) return of_answer(true);
            }
            if (is_sort(b, Box::list)) return of_answer(attribute(b, name).kind != Value::undefined);
            return is_sort(b, Box::plain) || is_sort(b, Box::type) ? of_answer(false) : Value();
        }
        if (sign == "instanceof") return {};
        if (sign == "+" && (a.kind == Value::text || b.kind == Value::text || (a.kind == Value::object && a.box) || (b.kind == Value::object && b.box))) return of_text(cut(text_of(a) + text_of(b)));
        if ((sign == "<" || sign == ">" || sign == "<=" || sign == ">=") && a.kind == Value::text && b.kind == Value::text) {
            if (!known(a) || !known(b)) return {};
            const int c = a.is.compare(b.is);
            return of_answer(sign == "<" ? c < 0 : sign == ">" ? c > 0 : sign == "<=" ? c <= 0 : c >= 0);
        }
        const auto x = number_of(a), y = number_of(b);
        if (!x || !y) return {};
        if (sign == "+") return of_number(*x + *y);
        if (sign == "-") return of_number(*x - *y);
        if (sign == "*") return of_number(*x * *y);
        if (sign == "/") return of_number(*y == 0 ? std::nan("") : *x / *y);
        if (sign == "%") return of_number(*y == 0 ? std::nan("") : std::fmod(*x, *y));
        if (sign == "**") return of_number(std::pow(*x, *y));
        if (sign == "<") return of_answer(*x < *y);
        if (sign == ">") return of_answer(*x > *y);
        if (sign == "<=") return of_answer(*x <= *y);
        if (sign == ">=") return of_answer(*x >= *y);
        if (std::isnan(*x) || std::isnan(*y) || std::fabs(*x) > 2e9 || std::fabs(*y) > 2e9) return {};
        const auto i = static_cast<long long>(*x), j = static_cast<long long>(*y);
        if (sign == "|") return of_number(static_cast<double>(i | j));
        if (sign == "&") return of_number(static_cast<double>(i & j));
        if (sign == "^") return of_number(static_cast<double>(i ^ j));
        return {};
    }
    static std::string cut(std::string s) {
        if (s.size() > 200000) throw TooLong();
        return s;
    }

    // ---- starting a command

    struct Options {
        std::string folder;
        Value environment;
        bool shell = false;
        Value input;
    };
    // The folder or file that a path names
    std::string place(const Value& v) const {
        if (is_sort(v, Box::url)) return v.box->is;
        std::string p = text_of(v);
        if (starts_with(p, "file://")) p.erase(0, 7);
        if (p == kUnknown || (!p.empty() && p[0] == '\1')) return p;
        return normal(!p.empty() && p[0] == '/' ? p : at_ + "/" + p);
    }
    Options options_of(const Value& given, bool extends = false) {
        Options out{at_, environment_, false, {}};
        if (given.kind != Value::object || !given.box) return out;
        if (const Value cwd = attribute(given, "cwd"); !nullish(cwd)) out.folder = place(cwd);
        if (const Value shell = attribute(given, "shell"); !nullish(shell)) out.shell = answer(shell).value_or(true);
        out.input = attribute(given, "input");
        Value env = attribute(given, "env");
        if (env.kind != Value::object || !env.box) return out;
        if (env.box->above) {  // Object.create(process.env)
            Value up(Value::object);
            up.box = env.box->above;
            const Value all = new_value(Box::plain);
            add(all, up), add(all, env), env = all;
        }
        // execa adds the variables to those that are there.
        const Value extend = attribute(given, "extendEnv");
        if (extends && (extend.kind == Value::undefined || answer(extend).value_or(true))) {
            const Value all = new_value(Box::plain);
            add(all, environment_), add(all, env), env = all;
        }
        out.environment = env;
        return out;
    }
    static Value options_in(const Values& given, size_t from) {
        for (size_t i = from; i < given.size(); ++i)
            if (is_sort(given[i], Box::plain)) return given[i];
        return kUndefined;
    }

    void start_text(const std::string& text, const Options& options) {
        if (tasks_.size() > kMostTasks || trimmed(text).empty() || text == kUnknown) return;
        Task task;
        task.folder = options.folder.empty() ? at_ : options.folder, task.file = file_ == "[eval]" ? "" : file_;
        const Value& env = options.environment;
        if (env.kind == Value::object && env.box) {
            for (const auto& [name, value] : env.box->names) {
                if (name.empty() || value.kind == Value::undefined) continue;
                task.variables[name] = text_of(value), task.from[name] = task.file;
            }
            for (const std::string name : {"TZ", "LC_ALL"}) {
                const Value* own = find(env, name);
                if (own ? own->kind == Value::undefined : (!env.box->environment && !env.box->open) || env.box->without.count(name) > 0) task.without.insert(name);
            }
        }
        task.text = text;
        if (loose_ && env.box == environment_.box) late_.push_back(tasks_.size());
        tasks_.push_back(std::move(task));
    }
    // Commands of an async function that nobody waited for see what the program changed in the meantime.
    void start_late() {
        const std::vector<size_t> late = std::exchange(late_, {});
        for (const size_t i : late) {
            const Task task = tasks_[i];
            const size_t before = tasks_.size();
            start_text(task.text, {task.folder, environment_, false, {}});
            if (tasks_.size() == before) continue;
            Task& again = tasks_.back();
            again.file = task.file;
            if (again.variables == task.variables && again.without == task.without) tasks_.pop_back();
            else
                for (auto& [name, file] : again.from) file = task.file;
        }
    }
    static bool is_shell(const std::string& name) { return one_of(name_of(name), {"sh", "bash", "zsh", "dash", "ksh"}); }
    // A program with its arguments. Gives the text of the command.
    std::string start(const Values& words, const Options& options, bool shell) {
        Words all;
        for (const auto& w : words) all.push_back(is_sort(w, Box::url) ? w.box->is : text_of(w));
        if (all.empty()) return "";
        // [node, "script.js"]
        static const std::regex script(R"(\.[cm]?[jt]s$)");
        if (all[0] == kUnknown && all.size() > 1 && std::regex_search(all[1].substr(all[1].size() > 200 ? all[1].size() - 200 : 0), script)) all[0] = "node";
        std::string text;
        if (shell || options.shell)
            for (const auto& w : all) text += (text.empty() ? "" : " ") + w;
        else text = in_quotes(all);
        start_text(text, options);
        if (options.input.kind == Value::text && all.size() < 3 && is_shell(all[0])) start_text(options.input.is, options);
        return text;
    }
    std::string start(const std::string& text, const Options& options) {
        start_text(text, options);
        return text;
    }
    // What a command prints
    Value printed(const std::string& text, const std::string& folder) const {
        if (text.empty() || text.size() > 2000 || has_unknown(text) || has_unknown(folder)) return {};
        if (starts_with(text, "echo ") && text.find_first_of("$|;&<>`(*?\n") == std::string::npos) {
            std::string out;
            for (const auto& w : from(split_words(text), 1)) out += (out.empty() ? "" : " ") + w;
            return of_text(out + "\n");
        }
        const std::string out = outside_.output(text, folder);
        return out.find_first_of(std::string("\1\2\3\4")) == std::string::npos ? of_text(out) : Value();
    }
    Value result(const std::string& text, const std::string& folder, bool trims) const {
        const Value out = new_value(Box::plain);
        Value stdout_ = printed(text, folder);
        if (trims && stdout_.kind == Value::text) stdout_.is = stdout_.is.substr(0, stdout_.is.find_last_not_of('\n') + 1);
        for (const char* name : {"stdout", "all", "output"}) set(out, name, stdout_);
        for (const char* name : {"exitCode", "status", "code"}) set(out, name, of_number(0));
        for (const char* name : {"failed", "timedOut", "isCanceled"}) set(out, name, of_answer(false));
        set(out, "stderr", of_text("")), set(out, "signal", kNull), set(out, "error", kUndefined);
        set(out, "\ntext", of_text(text));
        set(out, "\nfolder", of_text(folder));
        out.box->is = "result";
        return out;
    }
    static Value child(const std::string& text, const std::string& folder) {
        const Value out = new_value(Box::child);
        set(out, "\ntext", of_text(text)), set(out, "\nfolder", of_text(folder));
        return out;
    }

    // `make ${args}` of execa: words are separated by spaces, and a value stays one word
    static Values words_of_template(const Values& given) {
        Values words;
        const Value* raw = find(given[0], "raw");
        std::string word;
        bool open = false;
        const auto end = [&] {
            if (open) words.push_back(of_text(std::exchange(word, "")));
            open = false;
        };
        for (size_t i = 0; i < given[0].box->items.size(); ++i) {
            const std::string& text = raw && i < raw->box->items.size() ? raw->box->items[i].is : given[0].box->items[i].is;
            for (size_t c = 0; c < text.size(); ++c) {
                if (text[c] == ' ' || text[c] == '\n' || text[c] == '\t') end();
                else word += text[c] == '\\' && c + 1 < text.size() ? text[++c] : text[c], open = true;
            }
            if (i + 1 >= given.size()) continue;
            if (!is_sort(given[i + 1], Box::list)) {
                word += value_of_result(given[i + 1]), open = true;
                continue;
            }
            const Values& items = given[i + 1].box->items;
            for (size_t k = 0; k < items.size(); ++k) {
                word += value_of_result(items[k]), open = true;
                if (k + 1 < items.size()) end();
            }
        }
        end();
        return words;
    }
    static std::string value_of_result(const Value& v) {
        if (is_sort(v, Box::plain))
            if (const Value* out = find(v, "stdout")) return trimmed(text_of(*out));
        return text_of(v);
    }
    // `make ${args}` of zx: a text for a shell, in which each value is quoted
    static std::string text_of_template(const Values& given) {
        std::string out;
        const auto quoted = [](const Value& v) {
            const std::string s = value_of_result(v);
            return s == kUnknown ? s : in_quotes({s});
        };
        for (size_t i = 0; i < given[0].box->items.size(); ++i) {
            out += given[0].box->items[i].is;
            if (i + 1 >= given.size()) continue;
            if (!is_sort(given[i + 1], Box::list)) out += quoted(given[i + 1]);
            else
                for (size_t k = 0; k < given[i + 1].box->items.size(); ++k) out += (k ? " " : "") + quoted(given[i + 1].box->items[k]);
        }
        return out;
    }
    static bool is_template(const Values& given) { return !given.empty() && is_sort(given[0], Box::list) && find(given[0], "raw"); }

    Value ready_child(const Value& result) {
        const Value out = ready(result);
        set(out, "\ntext", *find(result, "\ntext")), set(out, "\nfolder", *find(result, "\nfolder"));
        return out;
    }

    Value call_execa(const Value& what, const Values& given) {
        const std::string name = what.box->is;
        const Value bound = what.box->items.empty() ? kUndefined : what.box->items[0];
        // $({ cwd }) and execa({ cwd }) keep the options for later.
        if (given.size() == 1 && is_sort(given[0], Box::plain)) {
            const Value options = new_value(Box::plain);
            add(options, bound), add(options, given[0]);
            const Value out = of_builtin(name);
            out.box->items = {options};
            return out;
        }
        Value own = new_value(Box::plain);
        add(own, bound);
        const bool now = ends_with(name, "ync");
        Options options;
        std::string text;
        if (is_template(given)) {
            options = options_of(own, true);
            text = start(words_of_template(given), options, false);
        } else if (!given.empty()) {
            add(own, options_in(given, 1)), options = options_of(own, true);
            if (starts_with(name, "execa.command")) text = options.shell ? start(text_of(given[0]), options) : start(words_of_text(text_of(given[0])), options, false);
            else if (starts_with(name, "execa.shell")) text = start(text_of(given[0]), options);
            else {
                Values words = {name == "execa.node" ? of_text(place(given[0])) : given[0]};
                if (name == "execa.node") words.insert(words.begin(), of_text("node"));
                if (given.size() > 1 && is_sort(given[1], Box::list)) words.insert(words.end(), given[1].box->items.begin(), given[1].box->items.end());
                else if (given.size() > 1 && given[1].kind == Value::unknown) words.emplace_back();
                text = start(words, options, false);
            }
        }
        const Value is = result(text, options.folder, true);
        ++perhaps_;
        return now ? is : ready_child(is);
    }
    static Values words_of_text(const std::string& text) {
        Values out;
        std::string word;
        for (const char c : text + " ")
            if (c != ' ') word += c;
            else if (!word.empty()) out.push_back(of_text(std::exchange(word, "")));
        return out;
    }

    Value call_zx(const Value& what, const Values& given) {
        const Value bound = what.box->items.empty() ? kUndefined : what.box->items[0];
        if (!is_template(given)) {
            const Value options = new_value(Box::plain), out = of_builtin(what.box->is);
            add(options, bound);
            if (!given.empty()) add(options, given[0]);
            out.box->items = {options};
            return out;
        }
        const Value own = new_value(Box::plain);
        for (const char* name : {"cwd", "env"})
            if (const Value* is = find(zx_, name)) set(own, name, *is);
        add(own, bound);
        const Options options = options_of(own);
        std::string text = text_of_template(given);
        Value prefix = is_sort(bound, Box::plain) ? attribute(bound, "prefix") : kUndefined;
        if (const Value* is = find(zx_, "prefix"); is && prefix.kind != Value::text) prefix = *is;
        if (prefix.kind == Value::text) text = prefix.is + " " + text;
        start_text(text, options);
        if (options.input.kind == Value::text && is_shell(trimmed(text))) start_text(options.input.is, options);
        const Value is = result(text, options.folder, false);
        ++perhaps_;
        return ends_with(what.box->is, "sync") || (is_sort(bound, Box::plain) && answer(attribute(bound, "sync")).value_or(false)) ? is : ready_child(is);
    }

    Value call_child_process(const std::string& name, const Values& given) {
        if (given.empty()) return {};
        const bool now = ends_with(name, "Sync"), text_only = starts_with(name, "exec") && !starts_with(name, "execFile");
        const Value given_options = options_in(given, 1);
        const Options options = options_of(given_options);
        Values words = {given[0]};
        if (given.size() > 1 && is_sort(given[1], Box::list)) words.insert(words.end(), given[1].box->items.begin(), given[1].box->items.end());
        else if (given.size() > 1 && given[1].kind == Value::unknown && !text_only) words.emplace_back();
        if (name == "fork") words[0] = of_text(place(words[0])), words.insert(words.begin(), of_text("node"));
        const std::string text = text_only ? start(text_of(given[0]), options) : start(words, options, false);
        ++perhaps_;
        if (now) {
            const Value is = result(text, options.folder, false);
            return name == "spawnSync" ? is : *find(is, "stdout");
        }
        if (callable(given.back()) && !starts_with(name, "spawn")) {
            const Value back = given.back(), out = printed(text, options.folder);
            jobs_.push_back([this, back, out] { call(back, kUndefined, {kNull, out, of_text("")}); });
        }
        return child(text, options.folder);
    }

    // ---- files

    Value call_fs(std::string name, const Values& given, bool promises) {
        const std::string sync = "Sync";
        const bool now = !promises && ends_with(name, sync);
        if (now) name.resize(name.size() - sync.size());
        const Value value = file_value(name, given);
        if (now || name == "exists") return value;
        if (!promises && !given.empty() && callable(given.back())) {
            const Value back = given.back();
            jobs_.push_back([this, back, value] { call(back, kUndefined, {kNull, value}); });
            return kUndefined;
        }
        return ready(value);
    }
    Value file_value(const std::string& name, const Values& given) {
        if (given.empty()) return {};
        const std::string p = place(given[0]);
        const bool sure = !has_unknown(p);
        std::error_code ec;
        if (name == "exists" || name == "pathExists") return sure ? of_answer(fs::exists(p, ec)) : Value();
        if (name == "readFile" || starts_with(name, "readJ")) {
            if (!sure || !is_file(p)) return ++perhaps_, Value();
            const std::string text = text_of_file(p);
            return name == "readFile" ? of_text(text.size() < 200000 ? text : kUnknown) : value_of(parse_json(text));
        }
        if (name == "readdir") {
            if (!sure || !is_folder(p)) return ++perhaps_, Value();
            const bool types = is_sort(given.back(), Box::plain) && answer(attribute(given.back(), "withFileTypes")).value_or(false);
            Words names;
            for (fs::directory_iterator it(p, ec), end; !ec && it != end && names.size() < 1000; it.increment(ec)) names.push_back(name_of(it->path().string()));
            std::sort(names.begin(), names.end());
            const Value out = new_value(Box::list);
            for (const auto& one : names) {
                if (!types) {
                    out.box->items.push_back(of_text(one));
                    continue;
                }
                const Value entry = file_type(p + "/" + one);
                set(entry, "name", of_text(one)), set(entry, "path", of_text(p)), set(entry, "parentPath", of_text(p));
                out.box->items.push_back(entry);
            }
            return out;
        }
        if (name == "stat" || name == "lstat") {
            if (!sure || !fs::exists(p, ec)) return ++perhaps_, Value();
            return file_type(p);
        }
        if (name == "access") {
            if (sure && !fs::exists(p, ec)) throw Thrown{Value()};
            return kUndefined;
        }
        if (name == "realpath") return of_text(p);
        if (name == "mkdtemp") return {};
        return one_of(name, {"writeFile", "mkdir", "rm", "unlink", "copyFile", "cp", "rename", "appendFile", "chmod", "copy", "remove", "ensureDir", "outputFile", "writeJson", "symlink", "utimes", "rmdir", "emptyDir", "move"}) ? kUndefined : Value();
    }
    static Value file_type(const std::string& p) {
        const Value out = new_value(Box::plain);
        const bool folder = is_folder(p);
        for (const auto& [name, is] : {std::pair("isDirectory", folder), {"isFile", !folder}, {"isSymbolicLink", false}}) {
            const Value f = of_builtin("\nvalue");
            f.box->items = {of_answer(is)};
            set(out, name, f);
        }
        return out;
    }

    Value call_path(const std::string& name, const Values& given) const {
        Words words;
        for (const auto& one : given) words.push_back(is_sort(one, Box::url) ? one.box->is : text_of(one));
        const std::string first = words.empty() ? "" : words[0];
        if (name == "join") {
            std::string out;
            for (const auto& w : words)
                if (!w.empty()) out += (out.empty() ? "" : "/") + w;
            return of_text(out.empty() ? "." : out == kUnknown ? out : normal(out));
        }
        if (name == "resolve") {
            std::string out = at_;
            for (const auto& w : words) out = !w.empty() && (w[0] == '/' || w[0] == '\1') ? w : out + "/" + w;
            out = normal(out);
            if (out.size() > 1 && out.back() == '/') out.pop_back();
            return of_text(out);
        }
        if (first == kUnknown) return {};
        if (name == "dirname") return of_text(folder_of(first));
        if (name == "basename") {
            std::string out = name_of(first);
            if (words.size() > 1 && ends_with(out, words[1]) && out != words[1]) out.resize(out.size() - words[1].size());
            return of_text(out);
        }
        if (name == "extname") return of_text(extension_of(first));
        if (name == "normalize") return of_text(normal(first));
        if (name == "isAbsolute") return of_answer(!first.empty() && first[0] == '/');
        if (name == "toNamespacedPath") return of_text(first);
        if (name == "relative" && words.size() > 1) {
            if (has_unknown(first) || has_unknown(words[1])) return {};
            const std::string out = fs::path(place(given[1])).lexically_relative(place(given[0])).string();
            return of_text(out == "." ? "" : out);
        }
        if (name == "parse") {
            const Value out = new_value(Box::plain);
            const std::string base = name_of(first), end = extension_of(first);
            set(out, "base", of_text(base)), set(out, "ext", of_text(end)), set(out, "name", of_text(base.substr(0, base.size() - end.size()))), set(out, "dir", of_text(first.find('/') == std::string::npos ? "" : folder_of(first)));
            return out;
        }
        return {};
    }

    // ---- arguments of the program

    static Value plain_value(const std::string& s) {
        if (!s.empty() && s.size() < 10 && s.find_first_not_of("0123456789") == std::string::npos && (s[0] != '0' || s.size() == 1)) return of_number(std::strtod(s.c_str(), nullptr));
        return of_text(s);
    }
    static bool named_in(const Value& of, const std::string& name) {
        if (of.kind == Value::text) return of.is == name;
        return is_sort(of, Box::list) && std::any_of(of.box->items.begin(), of.box->items.end(), [&](const Value& v) { return v.kind == Value::text && v.is == name; });
    }
    // As minimist does it
    Value parsed_arguments(const Values& words, const Value& options) {
        const auto option = [&](const char* name) { return is_sort(options, Box::plain) ? attribute(options, name) : kUndefined; };
        const Value flags = option("boolean"), texts = option("string"), aliases = option("alias"), defaults = option("default");
        const Value out = new_value(Box::plain), rest = new_value(Box::list);
        std::vector<Words> same_names;
        if (is_sort(aliases, Box::plain))
            for (const auto& [name, more] : aliases.box->names) {
                Words all = {name};
                if (is_sort(more, Box::list))
                    for (const auto& v : more.box->items) all.push_back(text_of(v));
                else all.push_back(text_of(more));
                same_names.push_back(all);
            }
        const auto names_of = [&](const std::string& name) {
            for (const auto& all : same_names)
                if (std::find(all.begin(), all.end(), name) != all.end()) return all;
            return Words{name};
        };
        const auto put = [&](const std::string& name, const Value& value) {
            for (const auto& n : names_of(name)) {
                const Value* is = find(out, n);
                const bool more = is && is->kind != Value::boolean && value.kind != Value::boolean;
                if (more && is_sort(*is, Box::list)) is->box->items.push_back(value);
                else set(out, n, more ? of_list({*is, value}) : value);
            }
        };
        const auto is_flag = [&](const std::string& name) {
            const Words all = names_of(name);
            return std::any_of(all.begin(), all.end(), [&](const std::string& n) { return named_in(flags, n); });
        };
        for (size_t i = 0; i < words.size(); ++i) {
            const std::string w = text_of(words[i]);
            const auto next = [&](const std::string& name) {
                const std::string more = i + 1 < words.size() ? text_of(words[i + 1]) : "-";
                if (is_flag(name) || (!more.empty() && more[0] == '-')) put(name, of_answer(true));
                else put(name, named_in(texts, name) ? of_text(more) : plain_value(more)), ++i;
            };
            if (w == "--") {
                for (++i; i < words.size(); ++i) rest.box->items.push_back(words[i]);
            } else if (starts_with(w, "--no-") && w.find('=') == std::string::npos) put(w.substr(5), of_answer(false));
            else if (starts_with(w, "--")) {
                const size_t equals = w.find('=');
                if (equals != std::string::npos) put(w.substr(2, equals - 2), named_in(texts, w.substr(2, equals - 2)) ? of_text(w.substr(equals + 1)) : is_flag(w.substr(2, equals - 2)) ? of_answer(w.substr(equals + 1) != "false") : plain_value(w.substr(equals + 1)));
                else next(w.substr(2));
            } else if (w.size() > 1 && w[0] == '-') {
                for (size_t c = 1; c + 1 < w.size(); ++c) put(w.substr(c, 1), of_answer(true));
                next(w.substr(w.size() - 1));
            } else rest.box->items.push_back(plain_value(w));
        }
        if (is_sort(defaults, Box::plain))
            for (const auto& [name, value] : std::vector(defaults.box->names))
                if (!find(out, name)) put(name, value);
        const auto flag = [&](const Value& v) {
            if (v.kind == Value::text && !find(out, v.is)) put(v.is, of_answer(false));
        };
        if (is_sort(flags, Box::list)) std::for_each(flags.box->items.begin(), flags.box->items.end(), flag);
        else flag(flags);
        set(out, "_", rest);
        return out;
    }
    // parseArgs of node:util
    Value parse_args(const Value& config) {
        const auto option = [&](const char* name) { return is_sort(config, Box::plain) ? attribute(config, name) : kUndefined; };
        const Value given = option("args"), options = option("options"), values = new_value(Box::plain), rest = new_value(Box::list), out = new_value(Box::plain);
        set(out, "values", values), set(out, "positionals", rest);
        const Values words = is_sort(given, Box::list) ? given.box->items : nullish(given) ? own_arguments() : Values{Value()};
        const auto about = [&](const std::string& name, const char* what) {
            const Value one = is_sort(options, Box::plain) ? attribute(options, name) : kUndefined;
            return is_sort(one, Box::plain) ? attribute(one, what) : kUndefined;
        };
        const auto put = [&](const std::string& name, const Value& value) {
            if (!answer(about(name, "multiple")).value_or(false)) return set(values, name, value);
            if (const Value* is = find(values, name)) is->box->items.push_back(value);
            else set(values, name, of_list({value}));
        };
        for (size_t i = 0; i < words.size(); ++i) {
            const std::string w = text_of(words[i]);
            if (w == "--") {
                rest.box->items.insert(rest.box->items.end(), words.begin() + static_cast<long>(i) + 1, words.end());
                break;
            }
            if (w.size() < 2 || w[0] != '-') {
                rest.box->items.push_back(words[i]);
                continue;
            }
            const size_t equals = w.find('=');
            std::string name = w[1] == '-' ? w.substr(2, equals == std::string::npos ? equals : equals - 2) : w.substr(1, 1);
            if (w[1] != '-' && is_sort(options, Box::plain))
                for (const auto& [is, one] : options.box->names)
                    if (text_of(about(is, "short")) == name) {
                        name = is;
                        break;
                    }
            if (text_of(about(name, "type")) != "string") put(starts_with(name, "no-") ? name.substr(3) : name, of_answer(!starts_with(name, "no-")));
            else if (w[1] == '-' && equals != std::string::npos) put(name, of_text(w.substr(equals + 1)));
            else if (w[1] != '-' && w.size() > 2) put(name, of_text(w.substr(2)));
            else if (i + 1 < words.size()) put(name, words[++i]);
        }
        if (is_sort(options, Box::plain))
            for (const auto& [name, one] : std::vector(options.box->names))
                if (const Value is = about(name, "default"); !find(values, name) && !nullish(is)) set(values, name, is);
        return out;
    }
    Values own_arguments() const {
        if (!is_sort(arguments_, Box::list)) return {Value()};
        const Values& all = arguments_.box->items;
        return Values(all.begin() + static_cast<long>(std::min<size_t>(start_.file.empty() ? 1 : 2, all.size())), all.end());
    }

    // ---- what is there without a file of the project

    // a.b of something from Node.js or a package
    Value part_of(const std::string& of, const std::string& name, const Value& self) {
        if (name == "default" && of != "$") return of_builtin(of);
        if (of == "process") {
            if (name == "env") return environment_;
            if (name == "argv") return arguments_;
#ifdef __APPLE__
            if (name == "platform") return of_text("darwin");
#else
            if (name == "platform") return of_text("linux");
#endif
            if (name == "execPath" || name == "argv0") return of_text("node");
            if (name == "execArgv") return of_list({});
            if (name == "exitCode") return kUndefined;
            return one_of(name, {"cwd", "chdir", "exit", "on", "once", "nextTick", "abort", "addListener"}) ? of_builtin("process." + name) : Value();
        }
        if (of == "import.meta") {
            if (name == "url") return of_text("file://" + file_);
            if (name == "filename") return of_text(file_);
            if (name == "dirname") return of_text(rse::folder_of(file_));
            if (name == "main") return of_answer(file_ == start_.file);
            return name == "resolve" ? of_builtin("import.meta.resolve") : Value();
        }
        if (of == "execa" || of == "execa.$") {
            if (of == "execa.$") {
                Value out = name == "sync" || name == "s" ? of_builtin("execa.$.sync") : Value();
                if (out.kind == Value::object && self.box) out.box->items = self.box->items;
                return out;
            }
            for (const auto& [part, is] : {std::pair("execa", "execa"), {"sync", "execa.sync"}, {"execaSync", "execa.sync"}, {"command", "execa.command"}, {"execaCommand", "execa.command"}, {"commandSync", "execa.commandSync"}, {"shell", "execa.shell"}, {"shellSync", "execa.shellSync"},
                                           {"execaCommandSync", "execa.commandSync"}, {"node", "execa.node"}, {"execaNode", "execa.node"}, {"$", "execa.$"}})
                if (name == part) return of_builtin(is);
            return {};
        }
        if (of == "zx") {
            if (name == "$") return of_builtin("$");
            if (name == "argv") return parsed_arguments(own_arguments(), {});
            if (one_of(name, {"fs", "path", "os", "minimist"})) return of_builtin(name);
            return one_of(name, {"cd", "within", "sleep", "echo", "quote", "which", "retry", "spinner"}) ? of_builtin("zx." + name) : Value();
        }
        if (of == "$") {
            if (name == "sync") {
                const Value out = of_builtin("$.sync");
                if (self.box) out.box->items = self.box->items;
                return out;
            }
            if (const Value* is = find(zx_, name)) return *is;
            return name == "env" ? environment_ : name == "prefix" || name == "postfix" ? of_text("") : kUndefined;
        }
        if (of == "shelljs") {
            if (name == "env") return environment_;
            return one_of(name, {"exec", "cd", "exit", "which", "echo", "pwd", "ls", "test", "cat"}) ? of_builtin("shelljs." + name) : Value();
        }
        if (of == "cross-spawn") return of_builtin(name == "sync" ? "child_process.spawnSync" : "child_process.spawn");
        if (of == "child-process-promise") return of_builtin("child-process-promise." + name);
        if (of == "tinyexec") return name == "x" || name == "exec" ? of_builtin("tinyexec") : Value();
        if (of == "fs" && name == "promises") return of_builtin("fs/promises");
        if (of == "fs" && name == "constants") return {};
        if (of == "path") {
            if (name == "sep") return of_text("/");
            if (name == "delimiter") return of_text(":");
            if (name == "posix") return of_builtin("path");
        }
        if (of == "os" && name == "EOL") return of_text("\n");
        if (of == "url" && name == "URL") return of_builtin("URL");
        if (of == "util" && name == "promisify") return of_builtin("util.promisify");
        if (of == "Symbol") return name == "asyncIterator" ? of_text("Symbol.iterator") : of_text("Symbol." + name);
        if (of == "globalThis") return named(name, nullptr);
        if (of == "require") return name == "main" ? modules_.count(start_.file) ? modules_[start_.file].own : Value() : name == "cache" ? new_value(Box::plain) : of_builtin("require." + name);
        if (of == "timers" && one_of(name, {"setTimeout", "setImmediate", "setInterval"})) return of_builtin(name);
        if (of == "process.stdout") return {};
        if (one_of(name, {"call", "apply", "bind"}) && self.box) return method_of(self, name);
        return of_builtin(of + "." + name);
    }

    Value make_builtin(const std::string& name, const Values& given) {
        if (name == "Promise") {
            const Value promise = new_value(Box::promise);
            if (given.empty()) return promise;
            try {
                call(given[0], kUndefined, {settler(promise, 1), settler(promise, 2)});
            } catch (const Thrown& t) {
                settle(promise, 2, t.what);
            }
            return promise;
        }
        if (name == "Map" || name == "Set") {
            const Value out = new_value(name == "Map" ? Box::map : Box::set);
            const auto items = given.empty() || nullish(given[0]) ? Values() : items_of(given[0]).value_or(Values{Value()});
            for (const auto& one : items)
                if (name == "Set") put_once(out, one);
                else if (is_sort(one, Box::list) && one.box->items.size() > 1) put_pair(out, one.box->items[0], one.box->items[1]);
            return out;
        }
        if (name == "URL") {
            const std::string is = given.empty() ? kUnknown : is_sort(given[0], Box::url) ? "file://" + given[0].box->is : text_of(given[0]);
            std::string base = given.size() > 1 ? is_sort(given[1], Box::url) ? "file://" + given[1].box->is : text_of(given[1]) : "";
            if (starts_with(is, "file://")) return new_value(Box::url, normal(is.substr(7)));
            if (!starts_with(base, "file://") || has_unknown(base) || is.find("://") != std::string::npos) return {};
            base.erase(0, 7);
            if (base.back() != '/') base = rse::folder_of(base) + "/";
            std::string path = normal(is[0] == '/' ? is : base + is);
            if ((is.empty() || is == "." || is == ".." || is.back() == '/' || ends_with(is, "/..") || ends_with(is, "/.")) && path.back() != '/') path += "/";
            return new_value(Box::url, path);
        }
        if (name == "Array") {
            if (given.size() == 1 && given[0].kind == Value::number && given[0].n >= 0 && given[0].n < 5000) return of_list(Values(static_cast<size_t>(given[0].n), kUndefined));
            return of_list(given);
        }
        if (name == "RegExp" && !given.empty()) {
            const Value v = new_value(Box::regex, is_sort(given[0], Box::regex) ? given[0].box->is : text_of(given[0]));
            set(v, "flags", of_text(given.size() > 1 ? text_of(given[1]) : "")), set(v, "source", of_text(v.box->is));
            return v;
        }
        if (name.size() >= 5 && ends_with(name, "Error")) {
            const Value v = new_value(Box::plain);
            set(v, "message", given.empty() ? of_text("") : given[0]);
            return v;
        }
        if (name == "Object") return new_value(Box::plain);
        if (name == "worker_threads.Worker" && !given.empty()) {
            const Value options = options_in(given, 1);
            Values words = {of_text("node"), of_text(place(given[0]))};
            if (is_sort(options, Box::plain))
                if (const auto more = items_of(attribute(options, "argv"))) words.insert(words.end(), more->begin(), more->end());
            start(words, options_of(options), false);
            return child("", at_);
        }
        return hands_on(given, nullptr);
    }
    static void put_once(const Value& set, const Value& value) {
        for (const auto& one : set.box->items)
            if (same(one, value).value_or(false)) return;
        if (set.box->items.size() < 5000) set.box->items.push_back(value);
    }
    static void put_pair(const Value& map, const Value& key, const Value& value) {
        auto& items = map.box->items;
        for (size_t i = 0; i + 1 < items.size(); i += 2)
            if (same(items[i], key).value_or(false)) {
                items[i + 1] = value;
                return;
            }
        if (items.size() < 5000) items.push_back(key), items.push_back(value);
    }

    // Promise.all and the like
    Value all_of(const std::string& how, const Values& given) {
        const auto items = given.empty() ? std::nullopt : items_of(given[0]);
        if (!items) return ready({});
        const Value out = new_value(Box::promise), values = of_list(Values(items->size()));
        if (items->empty()) settle(out, 1, values);
        const auto left = std::make_shared<size_t>(items->size());
        for (size_t i = 0; i < items->size(); ++i) {
            Value one = (*items)[i];
            if (!is_sort(one, Box::promise)) one = ready(one);
            when_settled(one, [this, one, out, values, left, i, how] {
                const Value& is = one.box->items[0];
                const int state = one.box->state;
                if (how == "race" || (how == "any" && state == 1)) return settle(out, state, is);
                if (how == "all" && state == 2) return settle(out, 2, is);
                Value value = is;
                if (how == "allSettled") {
                    value = new_value(Box::plain);
                    set(value, "status", of_text(state == 1 ? "fulfilled" : "rejected")), set(value, state == 1 ? "value" : "reason", is);
                }
                values.box->items[i] = value;
                if (--*left == 0) settle(out, 1, values);
            });
        }
        return out;
    }

    Value call_object(const std::string& name, const Values& given, const Node* place) {
        const Value first = given.empty() ? kUndefined : given[0];
        const Value second = given.size() > 1 ? given[1] : kUndefined;
        if (name == "assign") {
            if (first.kind != Value::object) return first;
            for (size_t i = 1; i < given.size(); ++i) add(first, given[i]);
            return first;
        }
        if (one_of(name, {"keys", "values", "entries", "getOwnPropertyNames"})) {
            if (first.kind != Value::object || is_sort(first, Box::builtin)) return {};
            const Value out = new_value(Box::list);
            for (const auto& [key, value] : entries_of(first)) out.box->items.push_back(name == "values" ? value : name == "entries" ? of_list({key, value}) : key);
            return out;
        }
        if (name == "fromEntries") {
            const auto items = items_of(first);
            if (!items) return {};
            const Value out = new_value(Box::plain);
            for (const auto& one : *items)
                if (is_sort(one, Box::list) && one.box->items.size() > 1) set_at(out, one.box->items[0], one.box->items[1]);
            return out;
        }
        if (name == "create") {
            const Value out = new_value(Box::plain);
            if (first.kind == Value::object) out.box->above = first.box;
            return out;
        }
        if (one_of(name, {"freeze", "seal", "preventExtensions", "setPrototypeOf"})) return first;
        if (name == "defineProperty" && given.size() > 2 && first.kind == Value::object && first.box && given[2].kind == Value::object) {
            if (const Value get = attribute(given[2], "get"); callable(get)) first.box->getters[text_of(second)] = get;
            else set(first, text_of(second), attribute(given[2], "value"));
            return first;
        }
        if (name == "hasOwn") return operation("in", second, first);
        if (name == "is") {
            const auto is = same(first, second);
            return is ? of_answer(*is) : Value();
        }
        return hands_on(given, place);
    }

    Value call_builtin(const Value& what, const Values& given, const Node* place_of) {
        const std::string& name = what.box->is;
        const Values& own = what.box->items;
        const Value first = given.empty() ? kUndefined : given[0];
        const Value second = given.size() > 1 ? given[1] : kUndefined;
        const std::string of = name.substr(0, name.find('.')), part = name.find('.') == std::string::npos ? "" : name.substr(name.find('.') + 1);

        if (name[0] == '\n') {
            if (name == "\nresolve") return settle(own[0], 1, first), kUndefined;
            if (name == "\nreject") return settle(own[0], 2, first), kUndefined;
            if (name == "\nback") return nullish(first) || first.kind == Value::unknown ? settle(own[0], 1, second) : settle(own[0], 2, first), kUndefined;
            if (name == "\nvalue") return own[0];
            if (name == "\nbound") {
                Values all(own.begin() + 2, own.end());
                all.insert(all.end(), given.begin(), given.end());
                return call(own[0], own[1], all, place_of);
            }
            if (name == "\npromise") {
                if (is_sort(own[0], Box::builtin) && starts_with(own[0].box->is, "child_process.")) return ready(result(text_of(attribute(call(own[0], kUndefined, given), "\ntext")), options_of(options_in(given, 1)).folder, false));
                const Value promise = new_value(Box::promise), back = of_builtin("\nback");
                back.box->items = {promise};
                Values all = given;
                all.push_back(back);
                call(own[0], kUndefined, all);
                return promise;
            }
        }
        if (of == "child_process") return call_child_process(part, given);
        if (of == "cross-spawn") return call_child_process("spawn", given);
        if (of == "child-process-promise") {  // the same, but it gives a promise
            const Value is = call_child_process(part, given);
            return is_sort(is, Box::child) ? ready_child(result(text_of(*find(is, "\ntext")), text_of(*find(is, "\nfolder")), false)) : is;
        }
        if (name == "nano-spawn" || of == "@actions/exec") {
            Values words = name == "nano-spawn" ? Values{first} : words_of_text(text_of(first));
            if (const auto more = given.size() > 1 && second.kind == Value::object ? items_of(second) : std::nullopt) words.insert(words.end(), more->begin(), more->end());
            const Options options = options_of(options_in(given, 1), name == "nano-spawn");
            return ready_child(result(start(words, options, false), options.folder, true));
        }
        if (of == "execa") return call_execa(what, given);
        if (name == "$" || name == "$.sync") return call_zx(what, given);
        if (of == "zx" || of == "shelljs") return call_shell(of, part, given);
        if (name == "tinyexec") {
            Values words = {first};
            if (const auto more = items_of(second)) words.insert(words.end(), more->begin(), more->end());
            const Value outer = options_in(given, 2), inner = is_sort(outer, Box::plain) ? attribute(outer, "nodeOptions") : kUndefined;
            const Options options = options_of(inner, true);
            return ready_child(result(start(words, options, false), options.folder, false));
        }
        if (name == "concurrently") {
            const Value outer = second;
            if (const auto all = items_of(first))
                for (const auto& one : *all) {
                    const Value more = new_value(Box::plain);
                    if (is_sort(outer, Box::plain)) set(more, "cwd", attribute(outer, "cwd"));
                    if (is_sort(one, Box::plain)) add(more, one);
                    start_text(text_of(is_sort(one, Box::plain) ? attribute(one, "command") : one), options_of(more, true));
                }
            const Value out = new_value(Box::plain);
            set(out, "result", ready({}));
            return out;
        }
        if (name == "npm-run-all") {
            Values words = {of_text("npm-run-all")};
            if (const auto more = items_of(first); more && first.kind == Value::object) words.insert(words.end(), more->begin(), more->end());
            else words.push_back(first);
            start(words, options_of({}), false);
            return ready({});
        }
        if (of == "jest" || of == "jest-cli" || of == "@jest/core" || of == "vitest/node") {
            Values words = {of_text(of == "vitest/node" ? "vitest" : "jest")};
            const Value list = of == "vitest/node" ? second : first;
            if (of == "vitest/node") words.push_back(of_text("run"));
            if (const auto more = items_of(list); more && list.kind == Value::object) words.insert(words.end(), more->begin(), more->end());
            if (const Value options = of == "vitest/node" ? given.size() > 2 ? given[2] : kUndefined : first; is_sort(options, Box::plain))
                if (const Value config = attribute(options, "config"); config.kind == Value::text) words.push_back(of_text("--config")), words.push_back(config);
            if (one_of(part, {"run", "runCLI", "startVitest"})) start(words, options_of({}), false);
            return ready({});
        }
        if (name == "require") return first.kind == Value::text ? require(first.is) : Value();
        if (name == "require.resolve" || name == "import.meta.resolve") {
            const std::string is = text_of(first), path = js_module(is, rse::folder_of(file_));
            const std::string out = !path.empty() ? path : has_unknown(is) || is.empty() || is[0] == '.' ? kUnknown : at_ + "/node_modules/" + is;
            return of_text(name[0] == 'i' ? "file://" + out : out);
        }
        if (name == "module.createRequire") return of_builtin("require");
        if (of == "path") return call_path(part, given);
        if (of == "fs" || of == "fs/promises") return call_fs(part, given, of != "fs");
        if (of == "console") return kUndefined;
        if (of == "process") return call_process(part, given);
        if (of == "Object") return part.empty() ? first : call_object(part, given, place_of);
        if (of == "Promise") {
            if (part == "resolve") {
                const Value out = new_value(Box::promise);
                settle(out, 1, first);
                return out;
            }
            if (part == "reject") {
                const Value out = new_value(Box::promise);
                settle(out, 2, first);
                return out;
            }
            if (part == "withResolvers") {
                const Value out = new_value(Box::plain), promise = new_value(Box::promise);
                set(out, "promise", promise), set(out, "resolve", settler(promise, 1)), set(out, "reject", settler(promise, 2));
                return out;
            }
            return all_of(part, given);
        }
        if (name == "JSON.parse") {
            if (first.kind == Value::text && first.box) {  // of JSON.stringify
                const Value from = first.box->items[0];
                if (is_sort(from, Box::list)) return of_list(from.box->items);
                if (!is_sort(from, Box::plain)) return from;
                const Value out = new_value(Box::plain);
                add(out, from);
                return out;
            }
            return known(first) ? value_of(parse_json(text_of(first))) : Value();
        }
        if (name == "JSON.stringify") {
            Value out = first.kind == Value::text ? of_text("\"" + first.is + "\"") : Value(Value::text, kUnknown);
            out.box = new_value(Box::plain).box, out.box->items = {first};
            return out;
        }
        if (of == "Array") {
            if (part == "isArray") return first.kind == Value::unknown ? Value() : of_answer(is_sort(first, Box::list));
            if (part == "of") return of_list(given);
            if (part == "from") {
                auto items = items_of(first);
                if (!items && is_sort(first, Box::plain))
                    if (const auto n = number_of(attribute(first, "length")); n && *n >= 0 && *n < 1000) items = Values(static_cast<size_t>(*n), kUndefined);
                if (!items) return callable(second) ? hands_on({second}, place_of) : Value();
                const Value out = of_list(*items);
                return callable(second) ? call_method(out, "map", {second}, place_of) : out;
            }
            return make_builtin("Array", given);
        }
        if (name == "String") return given.empty() ? of_text("") : first.kind == Value::unknown ? Value() : of_text(text_of(first));
        if (name == "String.raw") {
            std::string out;
            const Value raw = is_sort(first, Box::list) ? *find(first, "raw") : Value();
            if (!is_sort(raw, Box::list)) return {};
            for (size_t i = 0; i < raw.box->items.size(); ++i) out += raw.box->items[i].is + (i + 1 < given.size() && i + 1 < raw.box->items.size() ? text_of(given[i + 1]) : "");
            return of_text(out);
        }
        if (name == "Boolean") {
            const auto is = answer(first);
            return is ? of_answer(*is) : Value();
        }
        if (one_of(name, {"Number", "parseInt", "parseFloat", "Number.parseInt", "Number.parseFloat"})) {
            if (name != "Number" && first.kind == Value::text && known(first)) {
                char* end = nullptr;
                const double n = ends_with(name, "Int") ? static_cast<double>(std::strtoll(first.is.c_str(), &end, 10)) : std::strtod(first.is.c_str(), &end);
                return of_number(end == first.is.c_str() ? std::nan("") : n);
            }
            const auto n = number_of(first);
            return n ? of_number(*n) : Value();
        }
        if (one_of(name, {"isNaN", "Number.isNaN", "Number.isInteger"})) {
            const auto n = number_of(first);
            return n ? of_answer(ends_with(name, "NaN") ? std::isnan(*n) : *n == std::floor(*n)) : Value();
        }
        if (of == "Math" && !given.empty()) {
            std::vector<double> all;
            for (const auto& one : given)
                if (const auto n = number_of(one)) all.push_back(*n);
                else return {};
            if (part == "max") return of_number(*std::max_element(all.begin(), all.end()));
            if (part == "min") return of_number(*std::min_element(all.begin(), all.end()));
            if (part == "floor") return of_number(std::floor(all[0]));
            if (part == "ceil") return of_number(std::ceil(all[0]));
            if (part == "round") return of_number(std::floor(all[0] + 0.5));
            if (part == "abs") return of_number(std::fabs(all[0]));
            if (part == "trunc") return of_number(std::trunc(all[0]));
            return {};
        }
        if (of == "Reflect") {
            if (part == "set" && given.size() > 2) return set_at(first, second, given[2]), of_answer(true);
            if (part == "get") return value_at(first, second);
            if (part == "has") return operation("in", second, first);
            if (part == "ownKeys") return call_object("keys", given, place_of);
            if (part == "deleteProperty") return first.box && known(second) ? remove(first, text_of(second)) : void(), of_answer(true);
            if (part == "apply" && given.size() > 2) return call(first, second, items_of(given[2]).value_or(Values{Value()}), place_of);
            return hands_on(given, place_of);
        }
        if (name == "structuredClone") {
            if (!is_sort(first, Box::plain)) return first;
            const Value out = new_value(Box::plain);
            add(out, first);
            return out;
        }
        if (one_of(name, {"setTimeout", "setImmediate", "setInterval", "queueMicrotask"})) {
            const Values more(given.begin() + std::min<long>(name == "setImmediate" ? 1 : 2, static_cast<long>(given.size())), given.end());
            (name == "queueMicrotask" ? jobs_ : later_).push_back([this, first, more] { call(first, kUndefined, more); });
            return {};
        }
        if (of == "timers/promises") {
            const Value out = new_value(Box::promise), value = part == "setImmediate" ? first : second;
            later_.push_back([this, out, value] { settle(out, 1, value); });
            return out;
        }
        if (one_of(name, {"clearTimeout", "clearInterval", "assert", "dotenv.config"}) || of == "assert") return kUndefined;
        if (name == "util.promisify") {
            const Value out = of_builtin("\npromise");
            out.box->items = {first};
            return out;
        }
        if (name == "util.parseArgs") return parse_args(first);
        if (name == "minimist") return parsed_arguments(items_of(first).value_or(Values{Value()}), second);
        if (name == "url.fileURLToPath") {
            const std::string p = is_sort(first, Box::url) ? first.box->is : text_of(first);
            return p == kUnknown ? Value() : of_text(starts_with(p, "file://") ? p.substr(7) : p);
        }
        if (name == "url.pathToFileURL") return known(first) ? new_value(Box::url, place(first)) : Value();
        if (name == "util.format") {
            std::string out = text_of(first);
            for (size_t i = 1, at = 0; i < given.size(); ++i) {
                at = out.find('%', at);
                if (at == std::string::npos || at + 1 >= out.size()) out += " " + text_of(given[i]), at = std::string::npos;
                else out.replace(at, 2, text_of(given[i])), at += text_of(given[i]).size();
            }
            return of_text(out);
        }
        if (name == "os.platform") return part_of("process", "platform", {});
        if (name == "os.homedir") {
            const auto home = outside_.variable("HOME");
            return home ? of_text(*home) : Value();
        }
        if (name == "Buffer.from") return first;
        if (name == "Buffer.concat") {
            const auto items = items_of(first);
            std::string out;
            if (!items) return {};
            for (const auto& one : *items) out += text_of(one);
            return of_text(out);
        }
        return hands_on(given, place_of);
    }

    // Functions of zx and shelljs
    Value call_shell(const std::string& of, const std::string& name, const Values& given) {
        const Value first = given.empty() ? kUndefined : given[0];
        if (name == "cd") {
            if (!given.empty()) at_ = place(is_sort(first, Box::plain) ? of_text(value_of_result(first)) : first);
            return {};
        }
        if (name == "exit") throw Ended();
        if (name == "pwd") return of_text(at_);
        if (name == "which") return of == "zx" ? ready(first) : first;
        if (name == "echo") return kUndefined;
        if (name == "quote") return known(first) ? of_text(in_quotes({text_of(first)})) : Value();
        if (name == "sleep") {
            const Value out = new_value(Box::promise);
            later_.push_back([this, out] { settle(out, 1, kUndefined); });
            return out;
        }
        if (name == "within" && callable(first)) {
            const std::string at = at_;
            const Value before = std::exchange(zx_, new_value(Box::plain));
            add(zx_, before);
            const Value out = waited(call(first, kUndefined, {}));
            zx_ = before, at_ = at;
            return ready(out);
        }
        if ((name == "retry" || name == "spinner") && !given.empty()) return ready(waited(call(given.back(), kUndefined, {})));
        if (of == "shelljs" && name == "exec") {
            const Options options = options_of(options_in(given, 1));
            start_text(text_of(first), options);
            ++perhaps_;
            const Value out = result(text_of(first), options.folder, false);
            if (given.size() > 1 && callable(given.back())) {
                const Value back = given.back();
                jobs_.push_back([this, back, out] { call(back, kUndefined, {of_number(0), *find(out, "stdout"), of_text("")}); });
            }
            return out;
        }
        if (of == "shelljs" && name == "test" && given.size() > 1) return file_value("exists", {given[1]});
        return hands_on(given, nullptr);
    }

    Value call_process(const std::string& name, const Values& given) {
        const Value first = given.empty() ? kUndefined : given[0];
        if (name == "cwd") return of_text(at_);
        if (name == "chdir") return at_ = place(first), kUndefined;
        if (name == "exit" || name == "abort") throw Ended();
        if (name == "nextTick") {
            const Values more(given.begin() + std::min<long>(1, static_cast<long>(given.size())), given.end());
            jobs_.push_back([this, first, more] { call(first, kUndefined, more); });
            return kUndefined;
        }
        if (given.size() > 1 && one_of(text_of(first), {"exit", "beforeExit"}) && at_the_end_.size() < 100) at_the_end_.push_back(given[1]);
        return {};
    }

    // ---- methods

    struct Pattern {
        std::regex is;
        Words names;  // of its groups
        bool all = false;
    };
    std::shared_ptr<const Pattern> pattern_of(const Value& v) {
        const std::string flags = text_of(*find(v, "flags")), key = flags + "/" + v.box->is;
        if (const auto known = patterns_.find(key); known != patterns_.end()) return known->second;
        const auto out = new_pattern(v.box->is, flags);
        return patterns_[key] = out ? std::make_shared<const Pattern>(*out) : nullptr;
    }
    static std::optional<Pattern> new_pattern(const std::string& from, const std::string& flags) {
        Pattern out;
        std::string text;
        if (has_unknown(from) || from.size() > 1000) return std::nullopt;
        for (size_t i = 0; i < from.size(); ++i) {
            if (from.compare(i, 3, "(?<") == 0 && i + 3 < from.size() && from[i + 3] != '=' && from[i + 3] != '!') {
                const size_t end = from.find('>', i);
                if (end == std::string::npos) return std::nullopt;
                out.names.push_back(from.substr(i + 3, end - i - 3));
                text += '(', i = end;
                continue;
            }
            if (from[i] == '\\' && i + 1 < from.size()) {
                if (from[i + 1] == '/') text += '/';
                else text += from.substr(i, 2);
                ++i;
                continue;
            }
            if (from[i] == '(' && from.compare(i, 2, "(?") != 0) out.names.emplace_back();
            text += from[i];
        }
        out.all = flags.find('g') != std::string::npos;
        try {
            out.is = std::regex(text, flags.find('i') != std::string::npos ? std::regex::ECMAScript | std::regex::icase : std::regex::ECMAScript);
        } catch (const std::regex_error&) {
            return std::nullopt;
        }
        return out;
    }
    static Value match_value(const std::smatch& m, const Words& names) {
        const Value out = new_value(Box::list), groups = new_value(Box::plain);
        for (size_t i = 0; i < m.size(); ++i) {
            const Value one = m[i].matched ? of_text(m[i].str()) : kUndefined;
            out.box->items.push_back(one);
            if (i > 0 && i - 1 < names.size() && !names[i - 1].empty()) set(groups, names[i - 1], one);
        }
        set(out, "index", of_number(static_cast<double>(m.position(0)))), set(out, "groups", groups);
        return out;
    }
    Value replaced(const Value& in, const Value& what, const Value& with, bool all) {
        const std::string& s = in.is;
        if (!known(in) || s.size() > kLongestSearched || (what.kind != Value::text && !is_sort(what, Box::regex))) return callable(with) ? hands_on({with}, nullptr) : Value();
        const auto put_in = [&](const std::smatch* m, const std::string& found, const Words& names) {
            if (callable(with)) {
                Values given = {of_text(found)};
                for (size_t i = 1; m && i < m->size(); ++i) given.push_back((*m)[i].matched ? of_text((*m)[i].str()) : kUndefined);
                return text_of(call(with, kUndefined, given));
            }
            const std::string text = text_of(with);
            std::string out;
            for (size_t i = 0; i < text.size(); ++i) {
                if (text[i] != '$' || i + 1 >= text.size()) out += text[i];
                else if (text[i + 1] == '&') out += found, ++i;
                else if (text[i + 1] == '$') out += '$', ++i;
                else if (m && text[i + 1] >= '1' && text[i + 1] <= '9' && static_cast<size_t>(text[i + 1] - '0') < m->size()) out += (*m)[static_cast<size_t>(text[i + 1] - '0')].str(), ++i;
                else if (const size_t end = text.find('>', i); m && text[i + 1] == '<' && end != std::string::npos) {
                    for (size_t n = 0; n < names.size(); ++n)
                        if (names[n] == text.substr(i + 2, end - i - 2)) out += (*m)[n + 1].str();
                    i = end;
                } else out += '$';
            }
            return out;
        };
        std::string out;
        size_t at = 0;
        if (what.kind == Value::text) {
            if (has_unknown(what.is)) return {};
            for (size_t found; !what.is.empty() && (found = s.find(what.is, at)) != std::string::npos;) {
                out += s.substr(at, found - at) + put_in(nullptr, what.is, {});
                at = found + what.is.size();
                if (!all) break;
            }
            return of_text(out + s.substr(at));
        }
        const auto pattern = pattern_of(what);
        if (!pattern) return callable(with) ? hands_on({with}, nullptr) : Value();
        for (std::sregex_iterator it(s.begin(), s.end(), pattern->is), end; it != end; ++it) {
            const auto from = static_cast<size_t>(it->position(0));
            out += s.substr(at, from - at) + put_in(&*it, it->str(0), pattern->names);
            at = from + static_cast<size_t>(it->length(0));
            if (!pattern->all) break;
        }
        return of_text(out + s.substr(at));
    }

    Value text_method(const Value& of, const std::string& name, const Values& given) {
        const std::string& s = of.is;
        const Value first = given.empty() ? kUndefined : given[0];
        const Value second = given.size() > 1 ? given[1] : kUndefined;
        if (one_of(name, {"toString", "valueOf", "normalize", "toLocaleString"})) return of;
        if (one_of(name, {"trim", "trimEnd", "trimStart"})) {
            const size_t from = name == "trimEnd" ? 0 : std::min(s.find_first_not_of(" \t\r\n"), s.size());
            const size_t to = name == "trimStart" ? s.size() : s.find_last_not_of(" \t\r\n") + 1;
            return of_text(to > from ? s.substr(from, to - from) : "");
        }
        if (name == "concat") {
            std::string out = s;
            for (const auto& one : given) out += text_of(one);
            return of_text(cut(out));
        }
        if (name == "startsWith" && known(first) && first.kind == Value::text && s.compare(0, first.is.size(), first.is) == 0) return of_answer(true);
        if (name == "split" && !known(of) && first.kind == Value::text && !first.is.empty()) {  // "make -C \1".split(" ")
            Values out;
            size_t at = 0;
            for (size_t found; (found = s.find(first.is, at)) != std::string::npos; at = found + first.is.size()) out.push_back(of_text(s.substr(at, found - at)));
            out.push_back(of_text(s.substr(at)));
            return s == kUnknown ? Value() : of_list(out);
        }
        if (name == "replace" || name == "replaceAll") return replaced(of, first, second, name == "replaceAll");
        if (!known(of) || (first.kind == Value::text && !known(first))) return hands_on(given, nullptr);
        const auto index = [&](const Value& v, long otherwise) {
            const auto n = number_of(v);
            return v.kind == Value::undefined || !n || std::isnan(*n) ? otherwise : static_cast<long>(std::max(-1e9, std::min(1e9, *n)));
        };
        const long size = static_cast<long>(s.size());
        if (name == "split") {
            if (first.kind == Value::undefined) return of_list({of});
            Values out;
            if (is_sort(first, Box::regex)) {
                const auto pattern = pattern_of(first);
                if (!pattern || s.size() > kLongestSearched) return {};
                size_t at = 0;
                for (std::sregex_iterator it(s.begin(), s.end(), pattern->is), end; it != end; ++it) {
                    if (it->length(0) == 0) return {};
                    out.push_back(of_text(s.substr(at, static_cast<size_t>(it->position(0)) - at)));
                    at = static_cast<size_t>(it->position(0) + it->length(0));
                }
                out.push_back(of_text(s.substr(at)));
            } else if (first.is.empty()) out = *items_of(of);
            else {
                size_t at = 0;
                for (size_t found; (found = s.find(first.is, at)) != std::string::npos && out.size() < 5000; at = found + first.is.size()) out.push_back(of_text(s.substr(at, found - at)));
                out.push_back(of_text(s.substr(at)));
            }
            if (const long most = index(second, -1); most >= 0 && static_cast<size_t>(most) < out.size()) out.resize(static_cast<size_t>(most));
            return of_list(out);
        }
        if (one_of(name, {"slice", "substring", "substr"})) {
            long from = index(first, 0), to = index(second, size);
            if (name == "substr") from = from < 0 ? std::max(0L, size + from) : from, to = second.kind == Value::undefined ? size : from + to;
            else if (name == "slice") from = from < 0 ? size + from : from, to = to < 0 ? size + to : to;
            else if (from > to) std::swap(from, to);
            from = std::max(0L, std::min(from, size)), to = std::max(from, std::min(to, size));
            return of_text(s.substr(static_cast<size_t>(from), static_cast<size_t>(to - from)));
        }
        if (name == "charAt" || name == "at") {
            const long i = index(first, 0), at = i < 0 && name == "at" ? size + i : i;
            return at >= 0 && at < size ? of_text(s.substr(static_cast<size_t>(at), 1)) : name == "at" ? kUndefined : of_text("");
        }
        if (name == "toLowerCase" || name == "toUpperCase" || name == "toLocaleLowerCase" || name == "toLocaleUpperCase") {
            std::string out = s;
            const bool up = name.find("Upper") != std::string::npos;
            for (char& c : out)
                if (up ? c >= 'a' && c <= 'z' : c >= 'A' && c <= 'Z') c = static_cast<char>(up ? c - 32 : c + 32);
            return of_text(out);
        }
        if (first.kind == Value::text) {
            const size_t found = name == "lastIndexOf" ? s.rfind(first.is) : s.find(first.is);
            if (name == "includes") return of_answer(found != std::string::npos);
            if (name == "indexOf" || name == "lastIndexOf") return of_number(found == std::string::npos ? -1 : static_cast<double>(found));
            if (name == "startsWith") return of_answer(starts_with(s, first.is));
            if (name == "endsWith") return of_answer(ends_with(s, first.is));
            if (name == "localeCompare") return of_number(s.compare(first.is));
        }
        if (name == "repeat")
            if (const long n = index(first, 0); n >= 0 && n * size < 100000) {
                std::string out;
                for (long i = 0; i < n; ++i) out += s;
                return of_text(out);
            }
        if (name == "padStart" || name == "padEnd") {
            const long n = index(first, 0);
            const std::string with = second.kind == Value::text && !second.is.empty() ? second.is : " ";
            std::string pad;
            while (static_cast<long>(pad.size()) < n - size && pad.size() < 10000) pad += with;
            if (n > size) pad.resize(static_cast<size_t>(n - size));
            return of_text(name == "padStart" ? pad + s : s + pad);
        }
        if ((name == "match" || name == "matchAll" || name == "search") && s.size() <= kLongestSearched && (is_sort(first, Box::regex) || first.kind == Value::text)) {
            const auto pattern = pattern_of(is_sort(first, Box::regex) ? first : make_builtin("RegExp", {first}));
            if (!pattern) return {};
            Values all;
            for (std::sregex_iterator it(s.begin(), s.end(), pattern->is), end; it != end && all.size() < 1000; ++it) {
                if (name == "search") return of_number(static_cast<double>(it->position(0)));
                if (name == "match" && !pattern->all) return match_value(*it, pattern->names);
                all.push_back(name == "match" ? of_text(it->str(0)) : match_value(*it, pattern->names));
            }
            return name == "search" ? of_number(-1) : name == "match" && all.empty() ? kNull : of_list(all);
        }
        return hands_on(given, nullptr);
    }

    Value list_method(const Value& of, const std::string& name, const Values& given, const Node* place) {
        Values& items = of.box->items;
        const Value first = given.empty() ? kUndefined : given[0];
        const Value second = given.size() > 1 ? given[1] : kUndefined;
        const long size = static_cast<long>(items.size());
        const auto index = [&](const Value& v, long otherwise) {
            const auto n = number_of(v);
            const long i = v.kind == Value::undefined || !n || std::isnan(*n) ? otherwise : static_cast<long>(std::max(-1e6, std::min(1e6, *n)));
            return std::max(0L, std::min(i < 0 ? size + i : i, size));
        };
        const auto each = [&](const Value& f, const std::function<bool(const Value& item, const Value& is, size_t i)>& then) {
            const Values all = items;
            for (size_t i = 0; i < all.size() && i < 2000; ++i)
                if (!then(all[i], call(f, second, {all[i], of_number(static_cast<double>(i)), of}), i)) return;
        };
        if (name == "push" || name == "unshift") {
            if (items.size() < 20000) items.insert(name == "push" ? items.end() : items.begin(), given.begin(), given.end());
            return of_number(static_cast<double>(items.size()));
        }
        if (name == "pop" || name == "shift") {
            if (items.empty()) return kUndefined;
            const Value out = name == "pop" ? items.back() : items.front();
            items.erase(name == "pop" ? items.end() - 1 : items.begin());
            return out;
        }
        if (name == "concat") {
            Values out = items;
            for (const auto& one : given)
                if (is_sort(one, Box::list)) out.insert(out.end(), one.box->items.begin(), one.box->items.end());
                else out.push_back(one);
            return of_list(out);
        }
        if (name == "slice") {
            const long from = index(first, 0), to = index(second, size);
            return of_list(to > from ? Values(items.begin() + from, items.begin() + to) : Values());
        }
        if (name == "splice" || name == "toSpliced") {
            const long from = index(first, 0), n = given.size() > 1 ? std::max(0L, std::min(static_cast<long>(number_of(second).value_or(0)), size - from)) : size - from;
            Values all = items;
            const Values gone(all.begin() + from, all.begin() + from + n);
            all.erase(all.begin() + from, all.begin() + from + n);
            if (given.size() > 2) all.insert(all.begin() + from, given.begin() + 2, given.end());
            if (name == "toSpliced") return of_list(all);
            items = all;
            return of_list(gone);
        }
        if (name == "map" || name == "flatMap") {
            Values out;
            each(first, [&](const Value&, const Value& is, size_t) {
                if (name == "flatMap" && is_sort(is, Box::list)) out.insert(out.end(), is.box->items.begin(), is.box->items.end());
                else out.push_back(is);
                return out.size() < 20000;
            });
            return of_list(out);
        }
        if (name == "forEach") return each(first, [](const Value&, const Value&, size_t) { return true; }), kUndefined;
        if (name == "filter") {
            Values out;
            each(first, [&](const Value& item, const Value& is, size_t) {
                if (truth(is, place)) out.push_back(item);
                return true;
            });
            return of_list(out);
        }
        if (one_of(name, {"find", "findIndex", "some", "every"})) {
            Value out = name == "find" ? kUndefined : name == "findIndex" ? of_number(-1) : of_answer(name == "every");
            each(first, [&](const Value& item, const Value& is, size_t i) {
                if (truth(is, place) == (name == "every")) return true;
                out = name == "find" ? item : name == "findIndex" ? of_number(static_cast<double>(i)) : of_answer(name != "every");
                return false;
            });
            return out;
        }
        if (name == "findLast" || name == "findLastIndex") {
            for (long i = size; i-- > 0;)
                if (truth(call(first, second, {items[static_cast<size_t>(i)]}), place)) return name == "findLast" ? items[static_cast<size_t>(i)] : of_number(static_cast<double>(i));
            return name == "findLast" ? kUndefined : of_number(-1);
        }
        if (name == "reduce" || name == "reduceRight") {
            Values all = items;
            if (name == "reduceRight") std::reverse(all.begin(), all.end());
            size_t i = 0;
            Value now = second;
            if (given.size() < 2) now = all.empty() ? kUndefined : all[i++];
            for (; i < all.size() && i < 2000; ++i) now = call(first, kUndefined, {now, all[i], of_number(static_cast<double>(i)), of});
            return now;
        }
        if (name == "includes" || name == "indexOf" || name == "lastIndexOf") {
            bool sure = true;
            for (size_t i = 0; i < items.size(); ++i) {
                const auto is = same(items[i], first);
                if (is.value_or(false)) return name == "includes" ? of_answer(true) : of_number(static_cast<double>(i));
                sure &= is.has_value();
            }
            return !sure ? Value() : name == "includes" ? of_answer(false) : of_number(-1);
        }
        if (name == "join") {
            std::string out;
            const std::string between = given.empty() || first.kind == Value::undefined ? "," : text_of(first);
            for (size_t i = 0; i < items.size(); ++i) out += (i ? between : "") + (nullish(items[i]) ? "" : text_of(items[i]));
            return of_text(cut(out));
        }
        if (name == "toString") return of_text(text_of(of));
        if (name == "flat") {
            Values out;
            const std::function<void(const Values&, int)> flat = [&](const Values& all, int depth) {
                for (const auto& one : all)
                    if (is_sort(one, Box::list) && depth > 0) flat(one.box->items, depth - 1);
                    else out.push_back(one);
            };
            flat(items, first.kind == Value::undefined ? 1 : static_cast<int>(std::min(20.0, number_of(first).value_or(1))));
            return of_list(out);
        }
        if (name == "reverse" || name == "toReversed") {
            Values all = items;
            std::reverse(all.begin(), all.end());
            if (name == "toReversed") return of_list(all);
            items = all;
            return of;
        }
        if (name == "sort" || name == "toSorted") {
            Values all = items;
            if (callable(first)) {
                for (size_t i = 1; i < all.size() && i < 300; ++i)
                    for (size_t k = i; k > 0; --k) {
                        const auto n = number_of(call(first, kUndefined, {all[k - 1], all[k]}));
                        if (!n || !(*n > 0)) break;
                        std::swap(all[k - 1], all[k]);
                    }
            } else std::stable_sort(all.begin(), all.end(), [](const Value& a, const Value& b) { return text_of(a) < text_of(b); });
            if (name == "toSorted") return of_list(all);
            items = all;
            return of;
        }
        if (name == "fill") {
            for (auto& one : items) one = first;
            return of;
        }
        if (name == "at") {
            const auto n = number_of(first);
            if (!n) return {};
            const long i = *n < 0 ? size + static_cast<long>(*n) : static_cast<long>(*n);
            return i >= 0 && i < size ? items[static_cast<size_t>(i)] : kUndefined;
        }
        if (name == "keys" || name == "entries") {
            Values out;
            for (size_t i = 0; i < items.size(); ++i) out.push_back(name == "keys" ? of_number(static_cast<double>(i)) : of_list({of_number(static_cast<double>(i)), items[i]}));
            return of_list(out);
        }
        if (name == "values") return of;
        if (name == "next") {  // of a generator
            const Value out = new_value(Box::plain);
            set(out, "done", of_answer(items.empty())), set(out, "value", items.empty() ? kUndefined : items.front());
            if (!items.empty()) items.erase(items.begin());
            return out;
        }
        return hands_on(given, place);
    }

    Value map_method(const Value& of, const std::string& name, const Values& given, const Node* place) {
        Values& items = of.box->items;
        const bool map = of.box->sort == Box::map;
        const size_t wide = map ? 2 : 1;
        const Value first = given.empty() ? kUndefined : given[0];
        if (name == "set" && map) return put_pair(of, first, given.size() > 1 ? given[1] : kUndefined), of;
        if (name == "add") return put_once(of, first), of;
        if (name == "clear") return items.clear(), kUndefined;
        if (name == "get" || name == "has" || name == "delete") {
            bool sure = true;
            for (size_t i = 0; i + wide <= items.size(); i += wide) {
                const auto is = same(items[i], first);
                sure &= is.has_value();
                if (!is.value_or(false)) continue;
                const Value out = name == "get" ? items[i + 1] : of_answer(true);
                if (name == "delete") items.erase(items.begin() + static_cast<long>(i), items.begin() + static_cast<long>(i + wide));
                return out;
            }
            return !sure ? Value() : name == "get" ? kUndefined : of_answer(false);
        }
        Values keys, values;
        for (size_t i = 0; i + wide <= items.size(); i += wide) keys.push_back(items[i]), values.push_back(items[i + wide - 1]);
        if (name == "keys") return of_list(keys);
        if (name == "values") return of_list(values);
        if (name == "entries") {
            Values out;
            for (size_t i = 0; i < keys.size(); ++i) out.push_back(of_list({keys[i], values[i]}));
            return of_list(out);
        }
        if (name == "forEach") {
            for (size_t i = 0; i < keys.size() && i < 2000; ++i) call(first, kUndefined, {values[i], keys[i], of});
            return kUndefined;
        }
        return hands_on(given, place);
    }

    // child.on("exit", f), and the same of anything that nobody knows
    Value event_method(const Value& of, const Values& given) {
        const std::string event = given.empty() ? "" : text_of(given[0]);
        if (given.size() > 1 && callable(given[1]) && !one_of(event, {"error", "uncaughtException", "unhandledRejection", "SIGINT", "SIGTERM", "SIGHUP"})) {
            const Value f = given[1];
            const bool ends = one_of(event, {"exit", "close"});
            const Values more = ends && is_sort(of, Box::child) ? Values{of_number(0), kNull} : Values{Value(), Value()};
            (ends ? later_ : jobs_).push_back([this, f, more] { call(f, kUndefined, more); });
        }
        return of;
    }

    Value call_method(const Value& of, const std::string& name, const Values& given, const Node* place) {
        const Value first = given.empty() ? kUndefined : given[0];
        const Value second = given.size() > 1 ? given[1] : kUndefined;
        if (of.kind == Value::text) return text_method(of, name, given);
        if (of.kind == Value::number || of.kind == Value::boolean) return name == "toString" || name == "toFixed" ? of_text(text_of(of)) : Value();
        if (is_sort(of, Box::list)) return list_method(of, name, given, place);
        if (is_sort(of, Box::map) || is_sort(of, Box::set)) return map_method(of, name, given, place);
        if (is_sort(of, Box::promise)) {
            if (name == "then") return then(of, first, second);
            if (name == "catch") return then(of, kUndefined, first);
            if (name == "finally") return then(of, first, first, true);
            const Value* text = find(of, "\ntext");
            if (name == "text" || name == "json" || name == "lines") {
                const Value out = is_sort(of.box->items[0], Box::plain) ? attribute(of.box->items[0], "stdout") : Value();
                return ready(name == "text" ? out : name == "json" && known(out) ? value_of(parse_json(text_of(out))) : name == "lines" && known(out) ? text_method(of_text(trimmed(text_of(out))), "split", {of_text("\n")}) : Value());
            }
            if (name == "pipe" && text) {
                // The last command gets what the first one prints.
                std::string other = text_of(first), folder = text_of(*find(of, "\nfolder"));
                if (is_template(given)) other = text_of_template(given);
                if (is_sort(first, Box::promise) && find(first, "\ntext")) other = text_of(*find(first, "\ntext"));
                if (is_sort(second, Box::list))
                    for (const auto& one : second.box->items) other += " " + in_quotes({text_of(one)});
                if (other == kUnknown) return of;
                const Options options{folder, environment_, false, {}};
                const Value input = printed(text->is, folder);
                start_text(is_shell(trimmed(other)) && input.kind == Value::text ? input.is : text->is + " | " + other, options);
                return ready_child(result(text->is + " | " + other, folder, true));
            }
            if (name == "on" || name == "once") return event_method(new_value(Box::child), given), of;
            return of;  // .quiet(), .nothrow()
        }
        if (is_sort(of, Box::child)) {
            if (one_of(name, {"on", "once", "addListener"})) return event_method(of, given);
            const Value* text = find(of, "\ntext");
            if ((name == "write" || name == "end") && first.kind == Value::text && text) {
                const Words words = split_words(text->is);
                if (!words.empty() && words.size() < 3 && is_shell(words[0])) start_text(first.is, {text_of(*find(of, "\nfolder")), environment_, false, {}});
            }
            return name == "kill" ? of_answer(true) : of;
        }
        if (is_sort(of, Box::regex) && (name == "test" || name == "exec")) {
            const auto pattern = pattern_of(of);
            const std::string s = text_of(first);
            if (!pattern || has_unknown(s) || s.size() > kLongestSearched) return {};
            std::smatch m;
            // One with "g" goes on behind the last place.
            const Value* last = find(of, "lastIndex");
            size_t from = pattern->all && last && last->kind == Value::number ? static_cast<size_t>(std::max(0.0, last->n)) : 0;
            if (from > s.size()) from = 0;
            const std::string rest = s.substr(from);
            const bool is = std::regex_search(rest, m, pattern->is);
            if (pattern->all) set(of, "lastIndex", of_number(is ? static_cast<double>(from + static_cast<size_t>(m.position(0) + std::max<long>(1, m.length(0)))) : 0));
            return name == "test" ? of_answer(is) : is ? match_value(m, pattern->names) : kNull;
        }
        if (is_sort(of, Box::url)) return name == "toString" ? of_text("file://" + of.box->is) : Value();
        if (callable(of)) {
            if (name == "call") return call(of, first, Values(given.begin() + std::min<long>(1, static_cast<long>(given.size())), given.end()), place);
            if (name == "apply") return call(of, first, nullish(second) ? Values() : items_of(second).value_or(Values{Value()}), place);
            if (name == "bind") {
                const Value out = of_builtin("\nbound");
                out.box->items = {of, first};
                out.box->items.insert(out.box->items.end(), given.begin() + std::min<long>(1, static_cast<long>(given.size())), given.end());
                return out;
            }
            return {};
        }
        if (is_sort(of, Box::plain)) {
            if (name == "hasOwnProperty") return operation("in", first, of);
            if (name == "toString") return of_text(value_of_result(of));
            return hands_on(given, place);
        }
        // Nobody knows what this belongs to.
        if (name == "then") return then(ready({}), first, second);
        if (name == "catch") return of;
        if (one_of(name, {"on", "once", "addListener"})) return event_method(of, given);
        return hands_on(given, place);
    }

    const JsStart& start_;
    const Outside& outside_;
    JsRun out_;
    std::map<std::string, std::unique_ptr<JsProgram>> programs_;
    std::vector<bool> choices_;
    std::vector<const Node*> asked_;
    std::vector<Task> tasks_;
    long steps_ = 0, ways_steps_ = 0;
    int calls_ = 0, depth_ = 0, awaits_ = 0;
    bool alone_ = false, loose_ = false, in_jobs_ = false;  // in an async function that nobody waits for, and there behind an await
    std::vector<size_t> late_;                              // the commands that it started
    size_t perhaps_ = 0;  // how often something was used that may not be there
    std::string at_, file_, label_, all_names_;
    Value environment_, arguments_, zx_, given_, yielded_;
    std::map<std::string, Value> globals_;
    std::map<std::string, Module> modules_;
    Module* module_ = nullptr;
    std::deque<std::function<void()>> jobs_, later_;
    std::map<std::string, std::shared_ptr<const Pattern>> patterns_;
    Values at_the_end_;
};

}  // namespace

std::string js_module(const std::string& name, const std::string& folder) {
    if (name.empty() || has_unknown(name) || has_unknown(folder)) return "";
    if (name[0] == '/' || starts_with(name, "./") || starts_with(name, "../") || name == "." || name == "..") return file_behind(normal(name[0] == '/' ? name : folder + "/" + name));
    for (std::string at = folder;; at = folder_of(at)) {
        if (name[0] == '#') {
            if (is_file(at + "/package.json")) {
                const Json package = parse_json(text_of_file(at + "/package.json"));
                const std::string file = named_file(package["imports"][name]);
                return file.empty() ? "" : file_behind(normal(at + "/" + file));
            }
        } else {
            // Another package of the workspace is a link in node_modules.
            const size_t slash = name.find('/', name[0] == '@' ? name.find('/') + 1 : 0);
            const std::string package = at + "/node_modules/" + name.substr(0, slash);
            std::error_code ec;
            if (fs::is_symlink(package, ec)) {
                const std::string real = fs::canonical(package, ec).string();
                if (ec || real.find("/node_modules/") != std::string::npos) return "";
                const std::string part = slash == std::string::npos ? "" : name.substr(slash);
                const Json is = parse_json(text_of_file(real + "/package.json"));
                const Json& exports = is["exports"];
                const std::string file = named_file(part.empty() && exports["."].null ? exports : exports["." + part]);
                if (!file.empty() && file.find('*') == std::string::npos)
                    if (const std::string found = file_behind(normal(real + "/" + file)); !found.empty()) return found;
                return file_behind(normal(real + part));
            }
            if (is_folder(package)) return "";
        }
        if (at == "/" || at == "." || at.empty()) return "";
    }
}

JsRun js_commands(const JsStart& start, const Outside& outside) { return Runner(start, outside).all(); }

}  // namespace rse
