// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

// Goes through a Python program to find the commands that it starts. Nothing is run: what only a run could tell
// is an unknown value, and where the way depends on one, both ways are taken, one after the other.
#include "python_script.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

#include "python_syntax.hpp"
#include "task_tools.hpp"

namespace rse {

namespace {

using Node = PythonNode;
constexpr size_t kMostWays = 200;
constexpr long kMostSteps = 400000;

struct Box;
struct Value {
    enum Kind { unknown, none, boolean, number, text, list, dict, function, type, object, module, builtin, bound, partial, foreign, rest } kind = unknown;
    long long n = 0;
    std::string is;  // the text, or the name of a module or a builtin
    std::shared_ptr<Box> box;

    Value() = default;
    explicit Value(Kind k, std::string s = "") : kind(k), is(std::move(s)) {}
};
using Values = std::vector<Value>;
using Named = std::vector<std::pair<std::string, Value>>;

struct Frame {
    std::map<std::string, Value> names;
    std::shared_ptr<Frame> outer;  // the function around it
    Frame* file = nullptr;
    std::set<std::string> global;
};
using FramePtr = std::shared_ptr<Frame>;

struct Box {
    Values items;                                // of a list, and what a partial or a bound method holds
    std::vector<std::pair<Value, Value>> pairs;  // of a dict
    std::map<std::string, Value> names;          // attributes
    Named named;                                 // of a partial
    bool environment = false;                    // a dict with everything that is outside
    std::set<std::string> without;               // but not these
    const Node* code = nullptr;
    FramePtr around;
    std::string place;  // the file of a function
    Values commands;    // functions that a decorator gave to this one, as click does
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

std::shared_ptr<Box> new_box(const Box& like = Box()) {
    auto box = std::make_shared<Box>(like);
    if (made) made->boxes.push_back(box);
    return box;
}
FramePtr new_frame(const FramePtr& outer = nullptr) {
    auto frame = std::make_shared<Frame>();
    frame->outer = outer, frame->file = outer ? outer->file : frame.get();
    if (made) made->frames.push_back(frame);
    return frame;
}

Value of_text(std::string s) { return Value(Value::text, std::move(s)); }
Value of_number(long long n) {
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
    Value v(Value::list);
    v.box = new_box();
    v.box->items = std::move(items);
    return v;
}
Value new_dict() {
    Value v(Value::dict);
    v.box = new_box();
    return v;
}
Value new_object(Value::Kind kind, std::string name = "") {
    Value v(kind, std::move(name));
    v.box = new_box();
    return v;
}
const Value kNone(Value::none);

struct Raised {
    std::string what;
};
struct Ended {};     // sys.exit()
struct TooLong {};

std::string lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return s;
}
bool starts_with(const std::string& s, const std::string& with) { return s.compare(0, with.size(), with) == 0; }
bool ends_with(const std::string& s, const std::string& with) { return s.size() >= with.size() && s.compare(s.size() - with.size(), with.size(), with) == 0; }

class Runner {
public:
    Runner(const PythonStart& start, const Outside& outside) : start_(start), outside_(outside) {}

    PythonRun all() {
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
            environment_ = arguments_ = given_ = yielded_ = {}, modules_.clear(), at_the_end_.clear(), on_yield_ = {};
            everything.clear(), made = before;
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
        at_ = start_.folder, modules_.clear(), zone_ = language_ = false, tests_ = false, ways_steps_ = steps_;
        at_the_end_.clear();
        environment_ = new_dict();
        environment_.box->environment = true;
        arguments_ = of_list({of_text(start_.file.empty() ? "-c" : start_.file)});
        for (const auto& a : start_.arguments) arguments_.box->items.push_back(of_text(a));
        folders_ = {start_.modules.empty() ? start_.file.empty() ? start_.folder : fs::path(start_.file).remove_filename().string() : start_.modules};
        try {
            const std::string code = start_.file.empty() ? start_.code : text_of_file(start_.file);
            const FramePtr file = new_file(start_.call.empty() ? "__main__" : "module", start_.file);
            run_file(code, start_.file.empty() ? "-c" : start_.file, file);
            if (!start_.call.empty()) {
                const PythonProgram& program = parsed(start_.call.find('(') == std::string::npos ? start_.call + "()" : start_.call, "call\n" + start_.call);
                block(program.all(), file);
            }
        } catch (const Ended&) {
        } catch (const Raised&) {
        } catch (const TooLong&) {
            out_.whole = false;
        }
        try {
            for (auto& [f, given] : std::exchange(at_the_end_, {})) call(f, given, {});
        } catch (const Ended&) {
        } catch (const Raised&) {
        } catch (const TooLong&) {
        }
        // A program that starts nothing holds its tests itself.
        if (tests_ || tasks_.empty()) out_.zone |= zone_, out_.language |= language_;
    }

    const PythonProgram& parsed(const std::string& code, const std::string& key) {
        auto& program = programs_[key];
        if (!program) program = std::make_unique<PythonProgram>(code.size() > 600000 ? "" : code);
        return *program;
    }
    static FramePtr new_file(const std::string& name, const std::string& path) {
        const FramePtr file = new_frame();
        file->names["__name__"] = of_text(name);
        file->names["__file__"] = of_text(path);
        return file;
    }
    void run_file(const std::string& code, const std::string& path, const FramePtr& file) {
        const std::string before = std::exchange(file_, path);
        if (path[0] != '\n') user_file_ = path;
        try {
            block(parsed(code, path).all(), file);
        } catch (...) {
            file_ = before;
            throw;
        }
        file_ = before;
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
            case Value::none: return false;
            case Value::boolean:
            case Value::number: return v.n != 0;
            case Value::text:
                if (v.is == kUnknown) return std::nullopt;
                return !v.is.empty();
            case Value::list:
                if (v.box->items.empty()) return false;
                if (std::all_of(v.box->items.begin(), v.box->items.end(), [](const Value& x) { return x.kind == Value::unknown; })) return std::nullopt;
                return true;
            case Value::dict: return v.box->environment || !v.box->pairs.empty();
            case Value::unknown:
            case Value::foreign:
            case Value::rest: return std::nullopt;
            default: return true;
        }
    }
    bool truth(const Value& v, const Node* place) {
        const auto is = answer(v);
        return is ? *is : pick(place);
    }

    static std::string text_of(const Value& v) {
        switch (v.kind) {
            case Value::text: return v.is;
            case Value::number: return std::to_string(v.n);
            case Value::boolean: return v.n ? "True" : "False";
            case Value::none: return "None";
            default: return kUnknown;
        }
    }
    static bool known(const Value& v) {
        if (v.kind == Value::text) return v.is.find('\1') == std::string::npos;
        if (v.kind == Value::list) return std::all_of(v.box->items.begin(), v.box->items.end(), known);
        return v.kind == Value::none || v.kind == Value::boolean || v.kind == Value::number;
    }
    static bool same(const Value& a, const Value& b) {
        const bool numbers = (a.kind == Value::number || a.kind == Value::boolean) && (b.kind == Value::number || b.kind == Value::boolean);
        if (numbers) return a.n == b.n;
        if (a.kind != b.kind) return false;
        if (a.kind == Value::list) return std::equal(a.box->items.begin(), a.box->items.end(), b.box->items.begin(), b.box->items.end(), same);
        return a.is == b.is && a.box == b.box;
    }

    // ---- lists and dicts

    // What a loop goes through. Nothing if that cannot be told.
    std::optional<Values> items_of(const Value& v) {
        if (v.kind == Value::list) return v.box->items;
        if (v.kind == Value::text) {
            if (!known(v)) return std::nullopt;
            Values out;
            for (char c : v.is) out.push_back(of_text(std::string(1, c)));
            return out;
        }
        if (v.kind == Value::dict) {
            Values out;
            for (const auto& [key, value] : pairs_of(v)) out.push_back(key);
            return out;
        }
        if (v.kind == Value::object && v.is == "file") return items_of(text_in(v.box->names["name"].is, "readlines"));
        if (v.kind == Value::type || v.kind == Value::object) {
            if (v.box->names.count("__iter__")) return items_of(call(attribute(v, "__iter__"), {}, {}));
            if (v.kind == Value::type) {  // Enum
                Values out;
                for (const auto& [name, value] : v.box->names)
                    if (value.kind == Value::text || value.kind == Value::number) out.push_back(value);
                return out;
            }
        }
        return std::nullopt;
    }
    std::vector<std::pair<Value, Value>> pairs_of(const Value& dict) const {
        std::vector<std::pair<Value, Value>> out;
        if (dict.box->environment) {
            for (const std::string name : {"TZ", "LC_ALL"})
                if (!dict.box->without.count(name) && !find(dict, name))
                    if (const auto is = outside_.variable(name)) out.push_back({of_text(name), of_text(*is)});
            out.push_back({Value(Value::rest), Value(Value::rest)});
        }
        out.insert(out.end(), dict.box->pairs.begin(), dict.box->pairs.end());
        return out;
    }
    static const Value* find(const Value& dict, const std::string& name) {
        for (const auto& [key, value] : dict.box->pairs)
            if (key.kind == Value::text && key.is == name) return &value;
        return nullptr;
    }
    static void put(const Value& dict, const Value& key, const Value& value) {
        if (key.kind == Value::rest) {
            // What the loop left out is no longer there.
            if (!dict.box->environment)
                for (const std::string name : {"TZ", "LC_ALL"})
                    if (!find(dict, name)) dict.box->without.insert(name);
            dict.box->environment = true;
            return;
        }
        if (key.kind == Value::text) dict.box->without.erase(key.is);
        for (auto& [is, now] : dict.box->pairs)
            if (same(is, key)) {
                now = value;
                return;
            }
        if (dict.box->pairs.size() < 3000) dict.box->pairs.push_back({key, value});
    }
    void remove(const Value& dict, const Value& key) const {
        auto& pairs = dict.box->pairs;
        pairs.erase(std::remove_if(pairs.begin(), pairs.end(), [&](const auto& p) { return same(p.first, key); }), pairs.end());
        if (dict.box->environment && key.kind == Value::text) dict.box->without.insert(key.is);
    }
    // One dict into another
    void add(const Value& to, const Value& more) const {
        if (more.kind == Value::dict) {
            if (more.box->environment) {
                to.box->environment = true;
                for (const std::string name : {"TZ", "LC_ALL"})
                    if (more.box->without.count(name)) {
                        if (!find(to, name)) to.box->without.insert(name);
                    } else if (!find(more, name)) {
                        // The one outside comes over what was there.
                        auto& pairs = to.box->pairs;
                        pairs.erase(std::remove_if(pairs.begin(), pairs.end(), [&, of = name](const auto& p) { return p.first.is == of; }), pairs.end());
                        to.box->without.erase(name);
                    }
            }
            for (const auto& [key, value] : more.box->pairs) put(to, key, value);
        } else if (more.kind == Value::list) {
            for (const auto& pair : more.box->items)
                if (pair.kind == Value::list && pair.box->items.size() == 2) put(to, pair.box->items[0], pair.box->items[1]);
                else if (pair.kind == Value::rest) put(to, pair, pair);
        }
    }
    Value value_in(const Value& dict, const Value& key) const {
        if (key.kind == Value::text) {
            if (const Value* is = find(dict, key.is)) return *is;
            if (dict.box->environment && !dict.box->without.count(key.is)) {
                if (key.is.find('\1') != std::string::npos) return {};
                const auto outside = outside_.variable(key.is);
                return outside ? of_text(*outside) : kNone;
            }
            return key.is.find('\1') != std::string::npos ? Value() : kNone;
        }
        for (const auto& [is, value] : dict.box->pairs)
            if (same(is, key)) return value;
        return known(key) ? kNone : Value();
    }
    Value copy(const Value& v) const {
        Value out = v;
        if (v.box) out.box = new_box(*v.box);
        return out;
    }

    // ---- names

    static Value* find_name(const std::string& name, Frame* frame) {
        for (Frame* f = frame; f; f = f->outer.get())
            if (const auto is = f->names.find(name); is != f->names.end() && !f->global.count(name)) return &is->second;
        if (frame->file)
            if (const auto is = frame->file->names.find(name); is != frame->file->names.end()) return &is->second;
        return nullptr;
    }
    void set_name(const std::string& name, const Value& value, const FramePtr& frame) {
        if (!frame->global.count(name)) {
            frame->names[name] = value;
            return;
        }
        for (Frame* f = frame->outer.get(); f; f = f->outer.get())
            if (f->names.count(name)) {
                f->names[name] = value;
                return;
            }
        frame->file->names[name] = value;
    }
    void assign(const Node& target, const Value& value, const FramePtr& frame) {
        switch (target.kind) {
            case Node::name: set_name(target.is, value, frame); break;
            case Node::star: assign(*target.kids[0], value, frame); break;
            case Node::attribute: {
                const Value of = evaluate(*target.kids[0], frame);
                if (of.kind == Value::module && of.is == "os" && target.is == "environ") environment_ = value;
                else if (of.box && (of.kind == Value::object || of.kind == Value::type || of.kind == Value::function || of.kind == Value::foreign || of.kind == Value::module)) of.box->names[target.is] = value;
                break;
            }
            case Node::index: {
                const Value of = evaluate(*target.kids[0], frame), key = evaluate(*target.kids[1], frame);
                if (of.kind == Value::dict) put(of, key, value);
                else if (of.kind == Value::list && target.kids[1]->kind == Node::slice) {
                    const auto [from, to, step] = slice(*target.kids[1], of.box->items.size(), frame);
                    if (value.kind == Value::list && step == 1 && from >= 0) {
                        const Values more = value.box->items;
                        auto& items = of.box->items;
                        items.erase(items.begin() + from, items.begin() + std::max(from, to));
                        items.insert(items.begin() + from, more.begin(), more.end());
                    }
                } else if (of.kind == Value::list && key.kind == Value::number) {
                    const long long i = key.n < 0 ? key.n + static_cast<long long>(of.box->items.size()) : key.n;
                    if (i >= 0 && i < static_cast<long long>(of.box->items.size())) of.box->items[static_cast<size_t>(i)] = value;
                }
                break;
            }
            case Node::tuple:
            case Node::list: {
                const auto items = items_of(value);
                size_t star = target.kids.size();
                for (size_t i = 0; i < target.kids.size(); ++i)
                    if (target.kids[i]->kind == Node::star) star = i;
                for (size_t i = 0; i < target.kids.size(); ++i) {
                    if (!items || (star == target.kids.size() && items->size() != target.kids.size())) assign(*target.kids[i], {}, frame);
                    else if (i < star) assign(*target.kids[i], i < items->size() ? (*items)[i] : Value(), frame);
                    else {
                        const size_t behind = target.kids.size() - star - 1, end = items->size() >= star + behind ? items->size() - behind : star;
                        if (i == star) assign(*target.kids[i], of_list(star <= end && end <= items->size() ? Values(items->begin() + static_cast<long>(star), items->begin() + static_cast<long>(end)) : Values()), frame);
                        else assign(*target.kids[i], end + i - star - 1 < items->size() ? (*items)[end + i - star - 1] : Value(), frame);
                    }
                }
                break;
            }
            default: break;
        }
    }

    // ---- statements

    enum class Flow { on, stop, next, give };

    void step() {
        if (++steps_ > kMostSteps || steps_ - ways_steps_ > kMostSteps / 4) throw TooLong();
    }
    struct Deeper {
        int& n;
        explicit Deeper(int& of) : n(of) {
            if (++n > 400) --n, throw TooLong();
        }
        ~Deeper() { --n; }
    };

    Flow block(const Node& all, const FramePtr& frame) {
        for (const Node* one : all.kids)
            if (const Flow flow = statement(*one, frame); flow != Flow::on) return flow;
        return Flow::on;
    }

    Flow statement(const Node& s, const FramePtr& frame) {
        step();
        const Deeper deeper(deep_);
        switch (s.kind) {
            case Node::block: return block(s, frame);
            case Node::expression: evaluate(*s.kids[0], frame); break;
            case Node::assign: {
                if (s.kids.size() < 2) {
                    if (s.kids[0]->kind == Node::name) declared_.push_back(s.kids[0]->is);
                    break;
                }
                const Value value = evaluate(*s.kids.back(), frame);
                for (size_t i = 0; i + 1 < s.kids.size(); ++i) assign(*s.kids[i], value, frame);
                if (s.kids[0]->kind == Node::name) declared_.push_back(s.kids[0]->is);
                break;
            }
            case Node::change: {
                const Value now = evaluate(*s.kids[0], frame), more = evaluate(*s.kids[1], frame);
                if (s.is == "+" && now.kind == Value::list) {
                    if (const auto items = items_of(more)) append(now, *items);
                    else append(now, {Value()});
                } else if (s.is == "|" && now.kind == Value::dict) add(now, more);
                else assign(*s.kids[0], operation(s.is, now, more), frame);
                break;
            }
            case Node::give: given_ = evaluate(*s.kids[0], frame); return Flow::give;
            case Node::raise: {
                std::string what = "Exception";
                if (!s.kids.empty()) {
                    const Node& n = s.kids[0]->kind == Node::call ? *s.kids[0]->kids[0] : *s.kids[0];
                    if (s.kids[0]->kind == Node::call)
                        for (size_t i = 1; i < s.kids[0]->kids.size(); ++i) evaluate(*s.kids[0]->kids[i]->kids[0], frame);
                    what = n.is;
                } else what = caught_;
                if (what == "SystemExit") throw Ended();
                throw Raised{what};
            }
            case Node::when: {
                if (truth(evaluate(*s.kids[0], frame), &s)) return statement(*s.kids[1], frame);
                return s.kids.size() > 2 ? statement(*s.kids[2], frame) : Flow::on;
            }
            case Node::each: {
                const Value source = evaluate(*s.kids[1], frame);
                const auto items = items_of(source);
                const Values all = items ? *items : Values{Value()};
                for (size_t i = 0; i < all.size() && i < 300; ++i) {
                    assign(*s.kids[0], all[i], frame);
                    const Flow flow = block(*s.kids[2], frame);
                    if (flow == Flow::give) return flow;
                    if (flow == Flow::stop) return Flow::on;
                }
                if (s.kids.size() > 3) return block(*s.kids[3], frame);
                break;
            }
            case Node::loop: {
                for (int i = 0; i < 300; ++i) {
                    const auto is = answer(evaluate(*s.kids[0], frame));
                    if (is ? !*is : i > 0 || !pick(&s)) break;
                    const Flow flow = block(*s.kids[1], frame);
                    if (flow == Flow::give) return flow;
                    if (flow == Flow::stop) break;
                    if (i > 3 && is && s.kids[0]->kind != Node::compared && s.kids[0]->kind != Node::name) break;  // while True:
                }
                break;
            }
            case Node::attempt: return attempt(s, frame);
            case Node::with: return with(s, 0, frame);
            case Node::function: define(s, frame); break;
            case Node::type: define_type(s, frame); break;
            case Node::import: {
                const Value module = import(s.is);
                if (s.kids.empty()) {
                    // "import a.b" gives the name a
                    set_name(s.more, s.is.find('.') == std::string::npos ? module : import(s.is.substr(0, s.is.find('.'))), frame);
                } else set_name(s.more, module, frame);
                break;
            }
            case Node::from: {
                const Value module = import(s.is);
                for (const Node* one : s.kids) {
                    if (one->is != "*") {
                        Value is = attribute(module, one->is);
                        if (is.kind == Value::unknown || (module.box && !module.box->names.count(one->is)))
                            if (const Value inner = import((s.is.back() == '.' ? s.is : s.is + ".") + one->is); inner.box) is = inner;
                        set_name(one->more, is, frame);
                    } else if (module.box) {
                        for (const auto& [name, value] : module.box->around->names)
                            if (name[0] != '_') set_name(name, value, frame);
                    } else if (module.is == "subprocess") {
                        for (const char* name : {"run", "call", "check_call", "check_output", "Popen", "getoutput", "getstatusoutput", "PIPE", "STDOUT", "DEVNULL"}) set_name(name, attribute(module, name), frame);
                    } else if (module.is == "os") {
                        for (const char* name : {"system", "popen", "environ", "getenv", "putenv", "chdir", "getcwd", "path", "listdir"}) set_name(name, attribute(module, name), frame);
                    }
                }
                break;
            }
            case Node::remove: {
                const std::vector<const Node*> targets = s.kids[0]->kind == Node::tuple ? s.kids[0]->kids : std::vector<const Node*>{s.kids[0]};
                for (const Node* t : targets)
                    if (t->kind == Node::index) {
                        const Value of = evaluate(*t->kids[0], frame);
                        if (of.kind == Value::dict) remove(of, evaluate(*t->kids[1], frame));
                        else if (const Value i = evaluate(*t->kids[1], frame); of.kind == Value::list && i.kind == Value::number && t->kids[1]->kind != Node::slice) {
                            const long long at = i.n < 0 ? i.n + static_cast<long long>(of.box->items.size()) : i.n;
                            if (at >= 0 && at < static_cast<long long>(of.box->items.size())) of.box->items.erase(of.box->items.begin() + at);
                        }
                    }
                break;
            }
            case Node::global:
                for (const Node* n : s.kids) frame->global.insert(n->is);
                break;
            case Node::stop: return Flow::stop;
            case Node::next: return Flow::next;
            case Node::match: {
                const Value of = evaluate(*s.kids[0], frame);
                for (size_t i = 1; i < s.kids.size(); ++i) {
                    const Node& one = *s.kids[i];
                    const auto is = fits(*one.kids[0], of, frame);
                    if (is ? !*is : !pick(&one)) continue;
                    if (one.kids[1]->kind != Node::none && !truth(evaluate(*one.kids[1], frame), one.kids[1])) continue;
                    return block(*one.kids[2], frame);
                }
                break;
            }
            default: break;
        }
        return Flow::on;
    }

    // case "a" | "b":
    std::optional<bool> fits(const Node& pattern, const Value& of, const FramePtr& frame) {
        if (pattern.kind == Node::name) {
            if (pattern.is != "_") set_name(pattern.is, of, frame);
            return true;
        }
        if (pattern.kind == Node::operation && pattern.is == "|") {
            const auto a = fits(*pattern.kids[0], of, frame), b = fits(*pattern.kids[1], of, frame);
            if ((a && *a) || (b && *b)) return true;
            return a && b ? std::optional<bool>(false) : std::nullopt;
        }
        if ((pattern.kind == Node::list || pattern.kind == Node::tuple) && of.kind == Value::list) {
            const bool star = !pattern.kids.empty() && pattern.kids.back()->kind == Node::star;
            const size_t n = pattern.kids.size() - star;
            if (star ? of.box->items.size() < n : of.box->items.size() != n) return false;
            std::optional<bool> all = true;
            for (size_t i = 0; i < n; ++i) {
                const auto one = fits(*pattern.kids[i], of.box->items[i], frame);
                if (one && !*one) return false;
                if (!one) all = std::nullopt;
            }
            if (star) assign(*pattern.kids.back(), of_list(Values(of.box->items.begin() + static_cast<long>(n), of.box->items.end())), frame);
            return all;
        }
        if (pattern.kind == Node::call || pattern.kind == Node::dict) {
            for (const Node* k : pattern.kids)
                if (k->kind == Node::argument && k->kids[0]->kind == Node::name) set_name(k->kids[0]->is, {}, frame);
            return std::nullopt;
        }
        const Value is = evaluate(pattern, frame);
        if (!known(is) || !known(of)) return std::nullopt;
        return same(is, of);
    }

    // Something that Python does not take. Without a "try" around it, what we know is more likely to be wrong.
    void wrong(const std::string& what) const {
        if (tries_ > 0) throw Raised{what};
    }

    Flow attempt(const Node& s, const FramePtr& frame) {
        Flow flow = Flow::on;
        const Node *otherwise = nullptr, *finally = nullptr;
        std::vector<const Node*> handlers;
        for (size_t i = 1; i < s.kids.size(); ++i)
            if (s.kids[i]->kind == Node::handler) handlers.push_back(s.kids[i]);
            else (s.kids[i]->is == "else" ? otherwise : finally) = s.kids[i]->kids[0];
        std::optional<Raised> raised;
        const auto handle = [&](const std::string& what) {
            const auto takes = [&](const Node& types) {
                const std::vector<const Node*> each = types.kind == Node::tuple ? types.kids : std::vector<const Node*>{&types};
                return std::any_of(each.begin(), each.end(), [&](const Node* t) { return t->kind == Node::none || t->is == what || t->is == "Exception" || t->is == "BaseException" || what.empty(); });
            };
            for (const Node* h : handlers)
                if (takes(*h->kids[0])) {
                    if (!h->is.empty()) set_name(h->is, {}, frame);
                    const std::string before = std::exchange(caught_, what);
                    flow = block(*h->kids[1], frame);
                    caught_ = before;
                    return true;
                }
            return false;
        };
        const auto last = [&] {
            if (!finally) return true;
            const Value given = given_;
            const Flow f = block(*finally, frame);
            if (f != Flow::on) flow = f;
            else given_ = given;
            return true;
        };
        const size_t commands = tasks_.size(), questions = asked_.size();
        try {
            try {
                struct Trying {
                    int &n, by;
                    Trying(int& of, bool any) : n(of), by(any) { n += by; }
                    ~Trying() { n -= by; }
                };
                {
                    const Trying trying(tries_, !handlers.empty());
                    flow = block(*s.kids[0], frame);
                }
                // Something in it could have gone wrong.
                if (!handlers.empty() && (tasks_.size() > commands || asked_.size() > questions || only_import(*s.kids[0])) && !pick(&s)) handle("");
                else if (flow == Flow::on && otherwise) flow = block(*otherwise, frame);
            } catch (const Raised& r) {
                if (!handle(r.what)) throw;
            }
        } catch (const TooLong&) {
            throw;
        } catch (...) {
            last();
            throw;
        }
        last();
        return flow;
    }
    static bool only_import(const Node& body) {
        return std::any_of(body.kids.begin(), body.kids.end(), [](const Node* n) { return n->kind == Node::from || (n->kind == Node::block && !n->kids.empty() && n->kids[0]->kind == Node::import); });
    }

    Flow with(const Node& s, size_t part, const FramePtr& frame) {
        if (part + 1 >= s.kids.size()) return block(*s.kids.back(), frame);
        const Node& one = *s.kids[part];
        const Node& opened = *one.kids[0];
        Flow flow = Flow::on;
        bool done = false;
        const auto inside = [&](const Value& value) {
            done = true;
            if (one.kids.size() > 1) assign(*one.kids[1], value, frame);
            flow = with(s, part + 1, frame);
        };
        if (opened.kind == Node::call) {
            const Value what = evaluate(*opened.kids[0], frame);
            Values given;
            Named named;
            arguments(opened, given, named, frame);
            const std::string name = what.kind == Value::builtin ? what.is : "";
            if (name == "contextlib.chdir" || name == "os.chdir" || ends_with(name, ".working_directory") || ends_with(name, ".cwd")) {
                const std::string before = at_;
                if (!given.empty()) at_ = place(given[0]);
                inside(kNone);
                at_ = before;
                return flow;
            }
            if (ends_with(name, "patch.dict") || ends_with(name, "patch.dict.object")) {
                const Value of = given.empty() ? Value() : given[0].kind == Value::text && given[0].is == "os.environ" ? environment_ : given[0];
                if (of.kind == Value::dict) {
                    const Box before = *of.box;
                    const auto clear = std::find_if(named.begin(), named.end(), [](const auto& n) { return n.first == "clear"; });
                    if (clear != named.end() && answer(clear->second).value_or(false)) *of.box = Box();
                    if (given.size() > 1) add(of, given[1]);
                    for (const auto& [key, value] : named)
                        if (key != "clear") put(of, of_text(key), value);
                    inside(of);
                    *of.box = before;
                    return flow;
                }
            }
            if (what.kind == Value::function && what.box->code->yields) {
                call_function(what, given, named, [&](const Value& value) {
                    if (!done) inside(value);
                });
                if (!done) inside({});
                return flow;
            }
            const Value value = call(what, given, named);
            enter(value, inside);
            return flow;
        }
        enter(evaluate(opened, frame), inside);
        return flow;
    }
    void enter(const Value& value, const std::function<void(const Value&)>& inside) {
        if (value.kind != Value::object || !find_member(value, "__enter__")) return inside(value);
        inside(call(attribute(value, "__enter__"), {}, {}));
        if (find_member(value, "__exit__")) call(attribute(value, "__exit__"), {kNone, kNone, kNone}, {});
    }

    // ---- functions and classes

    void define(const Node& s, const FramePtr& frame) {
        Value f = new_object(Value::function, s.is);
        f.box->code = &s, f.box->around = frame, f.box->place = file_;
        // What the parameters are without an argument is told here.
        for (const Node* p : s.kids[0]->kids)
            if (!p->kids.empty()) f.box->names["=" + p->is] = evaluate(*p->kids[0], frame);
        Value is = f;
        for (size_t i = s.kids.size(); i-- > 2;) {
            const Node& d = *s.kids[i];
            const Node& name = d.kind == Node::call ? *d.kids[0] : d;
            if (name.is == "staticmethod" || name.is == "classmethod" || name.is == "property" || name.is == "cached_property") {
                f.box->names["@" + (name.is == "cached_property" ? "property" : name.is)] = of_answer(true);
                continue;
            }
            const Value decorator = evaluate(d, frame);
            if (decorator.kind == Value::function || decorator.kind == Value::object || decorator.kind == Value::partial) {
                const Value now = call(decorator, {is}, {});
                if (now.kind != Value::unknown && now.kind != Value::none && now.kind != Value::foreign) is = now;
            } else if (decorator.kind == Value::foreign && decorator.box && !decorator.box->items.empty()) {
                // @cli.command()
                f.box->names["@name"] = decorator.box->names.count("name") ? decorator.box->names["name"] : Value();
                decorator.box->items[0].box->commands.push_back(f);
            }
        }
        set_name(s.is, is, frame);
    }
    void define_type(const Node& s, const FramePtr& frame) {
        Value c = new_object(Value::type, s.is);
        for (size_t i = 1; i < s.kids[0]->kids.size(); ++i)
            if (s.kids[0]->kids[i]->is.empty())
                if (const Value base = evaluate(*s.kids[0]->kids[i]->kids[0], frame); base.kind == Value::type) c.box->items.push_back(base);
        const FramePtr inside = new_frame(frame);
        const auto declared = std::exchange(declared_, {});
        block(*s.kids[1], inside);
        for (const auto& name : declared_)  // the fields of a dataclass
            c.box->pairs.push_back({of_text(name), kNone});
        declared_ = declared;
        // A method does not see the names of its class.
        for (auto& [name, value] : inside->names) {
            if (value.kind == Value::function && value.box->around == inside) value.box->around = frame, value.box->names["@class"] = c;
            c.box->names[name] = value;
        }
        inside->names.clear();
        set_name(s.is, c, frame);
    }

    static const Value* member(const Value& type, const std::string& name, int depth = 0) {
        if (const auto is = type.box->names.find(name); is != type.box->names.end()) return &is->second;
        for (const auto& base : type.box->items)
            if (depth < 20)
                if (const Value* is = member(base, name, depth + 1)) return is;
        return nullptr;
    }
    static const Value* find_member(const Value& object, const std::string& name) { return object.box && !object.box->items.empty() ? member(object.box->items[0], name) : nullptr; }

    Value call_function(const Value& f, const Values& given, const Named& named, const std::function<void(const Value&)>& on_yield = {}) {
        if (++calls_ > 60) {
            --calls_;
            return {};
        }
        struct Back {
            int& n;
            ~Back() { --n; }
        } back{calls_};
        const Node& code = *f.box->code;
        const FramePtr frame = new_frame(f.box->around);
        if (const auto in = f.box->names.find("@class"); in != f.box->names.end()) frame->names["__class__"] = in->second;
        const auto& parameters = code.kids[0]->kids;
        size_t next = 0;
        std::set<std::string> taken;
        bool unknown = false;
        for (const auto& [name, value] : named) unknown |= name == "**";
        for (size_t i = 0; i < parameters.size(); ++i) {
            const Node& p = *parameters[i];
            if (p.is == "*") {
                next = given.size();
                continue;
            }
            if (p.is[0] == '*' && p.is[1] != '*') {
                frame->names[p.is.substr(1)] = of_list(Values(given.begin() + static_cast<long>(std::min(next, given.size())), given.end()));
                next = given.size();
                continue;
            }
            if (starts_with(p.is, "**")) {
                const Value more = new_dict();
                for (const auto& [name, value] : named)
                    if (name != "**" && !taken.count(name) && std::none_of(parameters.begin(), parameters.end(), [&, of = name](const Node* o) { return o->is == of; })) put(more, of_text(name), value);
                frame->names[p.is.substr(2)] = more;
                continue;
            }
            const auto by_name = std::find_if(named.begin(), named.end(), [&](const auto& n) { return n.first == p.is; });
            if (by_name != named.end()) frame->names[p.is] = by_name->second, taken.insert(p.is);
            else if (next < given.size()) frame->names[p.is] = given[next++];
            else if (const auto usual = f.box->names.find("=" + p.is); usual != f.box->names.end() && !unknown) frame->names[p.is] = usual->second;
            else frame->names[p.is] = {};
        }
        const std::string before = std::exchange(file_, f.box->place);
        if (!file_.empty() && file_[0] != '\n') user_file_ = file_;
        const auto yielding = std::exchange(on_yield_, on_yield);
        const Value yielded = std::exchange(yielded_, code.yields && !on_yield ? of_list({}) : Value());
        const auto restore = [&] { file_ = before, on_yield_ = yielding; };
        Value out = kNone;
        try {
            if (code.kind == Node::lambda) out = evaluate(*code.kids[1], frame);
            else if (block(*code.kids[1], frame) == Flow::give) out = std::exchange(given_, Value());
        } catch (...) {
            restore(), yielded_ = yielded;
            throw;
        }
        restore();
        const Value all = std::exchange(yielded_, yielded);
        return code.yields && !on_yield ? all : out;
    }

    // ---- expressions

    void arguments(const Node& of, Values& given, Named& named, const FramePtr& frame) {
        for (size_t i = 1; i < of.kids.size(); ++i) {
            const Node& a = *of.kids[i];
            const Value value = evaluate(*a.kids[0], frame);
            if (a.is.empty()) given.push_back(value);
            else if (a.is == "*") {
                if (const auto items = items_of(value)) given.insert(given.end(), items->begin(), items->end());
                else given.push_back({});
            } else if (a.is == "**") {
                if (value.kind == Value::dict && !value.box->environment) {
                    for (const auto& [key, v] : value.box->pairs)
                        if (key.kind == Value::text) named.push_back({key.is, v});
                } else named.push_back({"**", value});
            } else named.push_back({a.is, value});
        }
    }

    static void append(const Value& list, const Values& more) {
        auto& items = list.box->items;
        for (const auto& v : more)
            if (items.size() < 3000) items.push_back(v);
    }

    std::tuple<long, long, long> slice(const Node& s, size_t size, const FramePtr& frame) {
        const Value a = evaluate(*s.kids[0], frame), b = evaluate(*s.kids[1], frame), c = evaluate(*s.kids[2], frame);
        const long n = static_cast<long>(size), step = c.kind == Value::number ? static_cast<long>(c.n) : 1;
        if (a.kind == Value::unknown || b.kind == Value::unknown || c.kind == Value::unknown || step == 0) return {-1, 0, 1};
        const auto at = [&](const Value& v, long usual) { return v.kind != Value::number ? usual : std::clamp(static_cast<long>(v.n < 0 ? v.n + n : v.n), step < 0 ? -1L : 0L, n); };
        return {at(a, step < 0 ? n - 1 : 0), at(b, step < 0 ? -1 : n), step};
    }

    static std::string path(const std::string& a, const std::string& b) { return a.empty() || (!b.empty() && b[0] == '/') ? b : b.empty() ? a : a.back() == '/' ? a + b : a + "/" + b; }

    Value operation(const std::string& sign, const Value& a, const Value& b) {
        if (sign == "/" && (a.kind == Value::text || b.kind == Value::text)) return of_text(path(text_of(a), text_of(b)));
        if (sign == "+") {
            if (a.kind == Value::list || b.kind == Value::list) {
                Value out = of_list({});
                for (const Value* one : {&a, &b})
                    if (one->kind == Value::list) append(out, one->box->items);
                    else append(out, {Value()});
                return out;
            }
            if (a.kind == Value::text || b.kind == Value::text) return of_text(cut(text_of(a) + text_of(b)));
        }
        if (sign == "%" && a.kind == Value::text) return percent(a.is, b);
        if (sign == "|") {
            if (a.kind == Value::dict && (b.kind == Value::dict || b.kind == Value::unknown)) {
                const Value out = copy(a);
                add(out, b);
                return out;
            }
            if (a.kind == Value::list && b.kind == Value::list) {
                const Value out = copy(a);
                append(out, b.box->items);
                return out;
            }
        }
        if (sign == "*" && b.kind == Value::number && b.n >= 0 && b.n < 200) {
            if (a.kind == Value::list) {
                const Value out = of_list({});
                for (long long i = 0; i < b.n; ++i) append(out, a.box->items);
                return out;
            }
            if (a.kind == Value::text && a.is.size() < 200) {
                std::string out;
                for (long long i = 0; i < b.n; ++i) out += a.is;
                return of_text(out);
            }
        }
        if (a.kind == Value::number && b.kind == Value::number && std::llabs(a.n) < 1000000000 && std::llabs(b.n) < 1000000000) {
            if (sign == "+") return of_number(a.n + b.n);
            if (sign == "-") return of_number(a.n - b.n);
            if (sign == "*") return of_number(a.n * b.n);
            if (sign == "//" && b.n > 0 && a.n >= 0) return of_number(a.n / b.n);
            if (sign == "%" && b.n > 0 && a.n >= 0) return of_number(a.n % b.n);
            if (sign == "|") return of_number(a.n | b.n);
            if (sign == "&") return of_number(a.n & b.n);
        }
        return {};
    }
    static std::string cut(std::string s) {
        if (s.size() > 100000) s.resize(100000);
        return s;
    }
    // "%s and %(name)s" % b
    Value percent(const std::string& s, const Value& with) const {
        std::string out;
        size_t next = 0;
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] != '%') {
                out += s[i];
                continue;
            }
            if (i + 1 < s.size() && s[i + 1] == '%') {
                out += s[++i];
                continue;
            }
            Value value;
            if (i + 1 < s.size() && s[i + 1] == '(') {
                const size_t close = s.find(')', i);
                if (close == std::string::npos) return {};
                if (with.kind == Value::dict) value = value_in(with, of_text(s.substr(i + 2, close - i - 2)));
                i = close;
            } else if (with.kind == Value::list) value = next < with.box->items.size() ? with.box->items[next++] : Value();
            else value = with;
            while (i + 1 < s.size() && std::string("0123456789.-+ #").find(s[i + 1]) != std::string::npos) ++i;
            if (i + 1 < s.size()) ++i;
            out += text_of(value);
        }
        return of_text(cut(out));
    }
    // "{} {0} {a.b}".format()
    Value format(const std::string& s, const Values& given, const Named& named) {
        std::string out;
        size_t next = 0;
        for (size_t i = 0; i < s.size(); ++i) {
            if ((s[i] == '{' || s[i] == '}') && i + 1 < s.size() && s[i + 1] == s[i]) {
                out += s[i++];
                continue;
            }
            if (s[i] != '{') {
                out += s[i];
                continue;
            }
            const size_t close = s.find('}', i);
            if (close == std::string::npos) return {};
            std::string name = s.substr(i + 1, close - i - 1);
            name = name.substr(0, name.find_first_of(":!"));
            const size_t end = std::min(name.find_first_of(".["), name.size());
            const std::string first = name.substr(0, end);
            Value value;
            if (first.empty()) value = next < given.size() ? given[next++] : Value();
            else if (first.find_first_not_of("0123456789") == std::string::npos) value = first.size() < 4 && std::stoul(first) < given.size() ? given[std::stoul(first)] : Value();
            else
                for (const auto& [key, v] : named)
                    if (key == first) value = v;
                    else if (key == "**" && v.kind == Value::dict) value = value_in(v, of_text(first));
            if (end < name.size()) value = name[end] == '.' ? attribute(value, name.substr(end + 1)) : value.kind == Value::dict ? value_in(value, of_text(name.substr(end + 1, name.find(']') - end - 1))) : Value();
            out += text_of(value);
            i = close;
        }
        return of_text(cut(out));
    }

    Value evaluate(const Node& e, const FramePtr& frame) {
        step();
        const Deeper deeper(deep_);
        switch (e.kind) {
            case Node::none: return kNone;
            case Node::yes: return of_answer(true);
            case Node::no: return of_answer(false);
            case Node::number: return e.is.size() < 10 && e.is.find_first_not_of("0123456789") == std::string::npos ? of_number(std::stoll(e.is)) : Value();
            case Node::text: return of_text(e.is);
            case Node::filled: {
                std::string out;
                for (const Node* k : e.kids) out += text_of(evaluate(*k, frame));
                return of_text(cut(out));
            }
            case Node::name: {
                if (const Value* is = find_name(e.is, frame.get())) return *is;
                return Value(Value::builtin, e.is);
            }
            case Node::attribute:
                if (const Node& of = *e.kids[0]; of.kind == Node::call && of.kids[0]->kind == Node::name && of.kids[0]->is == "super") return above(e.is, frame);
                return attribute(evaluate(*e.kids[0], frame), e.is);
            case Node::call: {
                const Value what = evaluate(*e.kids[0], frame);
                Values given;
                Named named;
                arguments(e, given, named, frame);
                if (what.kind == Value::builtin && (what.is == "globals" || what.is == "locals" || what.is == "vars") && given.empty()) {
                    const Value all = new_dict();
                    for (const auto& [name, value] : (what.is == "globals" ? *frame->file : *frame).names) put(all, of_text(name), value);
                    return all;
                }
                return call(what, given, named);
            }
            case Node::index: {
                const Value of = evaluate(*e.kids[0], frame);
                if (e.kids[1]->kind == Node::slice) {
                    if (of.kind != Value::list && (of.kind != Value::text || !known(of))) return of.kind == Value::text ? of_text(kUnknown) : Value();
                    const auto [from, to, step] = slice(*e.kids[1], of.kind == Value::list ? of.box->items.size() : of.is.size(), frame);
                    if (from < 0 && step > 0) return of.kind == Value::list ? of_list({Value()}) : Value();
                    Values some;
                    std::string text;
                    for (long i = from; step > 0 ? i < to : i > to; i += step)
                        if (of.kind == Value::list) some.push_back(of.box->items[static_cast<size_t>(i)]);
                        else text += of.is[static_cast<size_t>(i)];
                    return of.kind == Value::list ? of_list(some) : of_text(text);
                }
                const Value at = evaluate(*e.kids[1], frame);
                if (of.kind == Value::object && of.is == "settings" && at.kind == Value::text) return attribute(of, at.is);
                if (of.kind == Value::dict) {
                    const Value is = value_in(of, at);
                    if (is.kind != Value::none || (at.kind == Value::text && find(of, at.is))) return is;
                    wrong("KeyError");
                    return {};
                }
                if ((of.kind == Value::list || (of.kind == Value::text && known(of))) && at.kind == Value::number) {
                    const long long size = static_cast<long long>(of.kind == Value::list ? of.box->items.size() : of.is.size()), i = at.n < 0 ? at.n + size : at.n;
                    if (i < 0 || i >= size) {
                        if (of.kind == Value::text || known_length(of)) wrong("IndexError");
                        return {};
                    }
                    return of.kind == Value::list ? of.box->items[static_cast<size_t>(i)] : of_text(std::string(1, of.is[static_cast<size_t>(i)]));
                }
                if (of.kind == Value::type && at.kind == Value::text)  // Enum["name"]
                    if (const Value* is = member(of, at.is)) return *is;
                return {};
            }
            case Node::list:
            case Node::tuple: {
                Values items;
                for (const Node* k : e.kids) {
                    if (k->kind != Node::star) {
                        items.push_back(evaluate(*k, frame));
                        continue;
                    }
                    if (const auto more = items_of(evaluate(*k->kids[0], frame))) items.insert(items.end(), more->begin(), more->end());
                    else items.push_back({});
                }
                return of_list(std::move(items));
            }
            case Node::dict: {
                const Value out = new_dict();
                for (size_t i = 0; i + 1 < e.kids.size(); i += 2) {
                    const Value value = evaluate(*e.kids[i + 1], frame);
                    if (e.kids[i]->kind == Node::none && e.kids[i]->is == "**") {
                        add(out, value);
                        if (value.kind != Value::dict) out.box->named.push_back({"**", value});  // Who knows what is in it?
                    } else put(out, evaluate(*e.kids[i], frame), value);
                }
                return out;
            }
            case Node::comprehension: {
                const FramePtr inside = new_frame(frame);
                const Value out = e.is == "dict" ? new_dict() : of_list({});
                comprehend(e, 1, out, inside);
                return out;
            }
            case Node::lambda: {
                Value f = new_object(Value::function, "lambda");
                f.box->code = &e, f.box->around = frame, f.box->place = file_;
                for (const Node* p : e.kids[0]->kids)
                    if (!p->kids.empty()) f.box->names["=" + p->is] = evaluate(*p->kids[0], frame);
                return f;
            }
            case Node::choice: return evaluate(*e.kids[truth(evaluate(*e.kids[0], frame), &e) ? 1 : 2], frame);
            case Node::either:
            case Node::both: {
                const Value a = evaluate(*e.kids[0], frame);
                const auto is = answer(a);
                if (!is) {
                    const Value b = evaluate(*e.kids[1], frame);
                    // What a condition gives is asked for once, where it is used.
                    const auto other = answer(b);
                    if (other && *other == (e.kind == Node::either) && b.kind == Value::boolean) return b;
                    if (b.kind == Value::boolean || b.kind == Value::unknown) return {};
                    return pick(&e) == (e.kind == Node::either) ? a : b;
                }
                return *is == (e.kind == Node::either) ? a : evaluate(*e.kids[1], frame);
            }
            case Node::negated: {
                const auto is = answer(evaluate(*e.kids[0], frame));
                return is ? of_answer(!*is) : Value();
            }
            case Node::compared: return compared(e, frame);
            case Node::operation: return operation(e.is, evaluate(*e.kids[0], frame), evaluate(*e.kids[1], frame));
            case Node::minus: {
                const Value v = evaluate(*e.kids[0], frame);
                return v.kind == Value::number ? of_number(-v.n) : Value();
            }
            case Node::star: return evaluate(*e.kids[0], frame);
            case Node::assigned_in: {
                const Value v = evaluate(*e.kids[0], frame);
                set_name(e.is, v, frame);
                return v;
            }
            case Node::yield: {
                const Value v = evaluate(*e.kids[0], frame);
                if (on_yield_) {
                    const auto then = on_yield_;
                    const std::string file = file_;
                    const Value yielded = yielded_;
                    on_yield_ = {};
                    then(v);
                    on_yield_ = then, file_ = file, yielded_ = yielded;
                } else if (yielded_.kind == Value::list) {
                    const auto items = e.is == "from" ? items_of(v) : std::nullopt;
                    append(yielded_, items ? *items : Values{v});
                }
                return {};
            }
            default: return {};
        }
    }

    void comprehend(const Node& e, size_t part, const Value& out, const FramePtr& frame) {
        if (part >= e.kids.size()) {
            const auto& gives = e.kids[0]->kids;
            const Value a = gives[0]->kind == Node::star ? Value() : evaluate(*gives[0], frame);
            if (gives.size() > 1) put(out, a, evaluate(*gives[1], frame));
            else append(out, {a});
            return;
        }
        const Node& p = *e.kids[part];
        const auto items = items_of(evaluate(*p.kids[1], frame));
        const Values all = items ? *items : Values{Value()};
        for (size_t i = 0; i < all.size() && i < 300; ++i) {
            const bool rest = all[i].kind == Value::rest || (all[i].kind == Value::list && !all[i].box->items.empty() && all[i].box->items[0].kind == Value::rest);
            assign(*p.kids[0], all[i], frame);
            bool goes = true;
            for (size_t c = 2; goes && c < p.kids.size(); ++c) goes = answer(evaluate(*p.kids[c], frame)).value_or(true);
            if (rest && part + 1 == e.kids.size() && e.kids[0]->kids.size() == 1) goes = false;
            if (goes) comprehend(e, part + 1, out, frame);
        }
    }

    Value compared(const Node& e, const FramePtr& frame) {
        Value a = evaluate(*e.kids[0], frame);
        bool perhaps = false;
        for (size_t i = 1; i + 1 < e.kids.size(); i += 2) {
            const Value b = evaluate(*e.kids[i + 1], frame);
            const auto is = compare(a, e.kids[i]->is, b);
            if (is && !*is) return of_answer(false);
            perhaps |= !is;
            a = b;
        }
        return perhaps ? Value() : of_answer(true);
    }
    std::optional<bool> compare(const Value& a, const std::string& how, const Value& b) const {
        if (how == "not in" || how == "!=" || how == "is not") {
            const auto is = compare(a, how == "not in" ? "in" : how == "!=" ? "==" : "is", b);
            return is ? std::optional<bool>(!*is) : std::nullopt;
        }
        if (how == "in") {
            if (a.kind == Value::unknown || a.kind == Value::rest || a.kind == Value::foreign) return std::nullopt;
            if (b.kind == Value::list) {
                bool perhaps = !known(a);
                for (const auto& item : b.box->items) {
                    if (same(item, a) && known(a)) return true;
                    perhaps |= !known(item);
                }
                return perhaps ? std::nullopt : std::optional<bool>(false);
            }
            if (b.kind == Value::text && a.kind == Value::text) {
                if (!known(a)) return std::nullopt;
                if (b.is.find(a.is) != std::string::npos) return true;
                return known(b) ? std::optional<bool>(false) : std::nullopt;
            }
            if (b.kind == Value::dict && known(a)) {
                if (a.kind == Value::text && b.box->environment && !find(b, a.is)) return !b.box->without.count(a.is) && outside_.variable(a.is).has_value();
                return std::any_of(b.box->pairs.begin(), b.box->pairs.end(), [&](const auto& p) { return same(p.first, a); });
            }
            return std::nullopt;
        }
        if (a.kind == Value::none || b.kind == Value::none) {
            const Value& other = a.kind == Value::none ? b : a;
            if (other.kind == Value::unknown || other.kind == Value::rest || other.is == kUnknown) return std::nullopt;
            return a.kind == b.kind;
        }
        if (how == "==" || how == "is") {
            // The variable that we set has a value, and nobody knows which.
            if (!known(a) || !known(b) || (a.kind == Value::text && a.is[0] == '$') || (b.kind == Value::text && b.is[0] == '$')) return std::nullopt;
            return same(a, b);
        }
        if (a.kind == Value::number && b.kind == Value::number) return how == "<" ? a.n < b.n : how == ">" ? a.n > b.n : how == "<=" ? a.n <= b.n : a.n >= b.n;
        return std::nullopt;
    }

    // ---- what an attribute is

    Value attribute(const Value& of, const std::string& name) {
        switch (of.kind) {
            case Value::module:
                if (of.box) {
                    if (const auto is = of.box->names.find(name); is != of.box->names.end()) return is->second;
                    if (of.box->around)
                        if (const auto is = of.box->around->names.find(name); is != of.box->around->names.end()) return is->second;
                }
                return builtin_value(of.is + "." + name);
            case Value::builtin: return builtin_value(of.is + "." + name);
            case Value::type:
                if (const Value* is = member(of, name)) {
                    if (is->kind == Value::function && is->box->names.count("@classmethod")) return bound(of, *is);
                    return *is;
                }
                return name == "__name__" ? of_text(of.is) : Value();
            case Value::object: {
                if (const auto is = of.box->names.find(name); is != of.box->names.end()) return is->second;
                if (const Value* is = find_member(of, name)) {
                    if (is->kind != Value::function) return *is;
                    if (is->box->names.count("@staticmethod")) return *is;
                    if (is->box->names.count("@classmethod")) return bound(of.box->items[0], *is);
                    if (is->box->names.count("@property")) return call_function(*is, {of}, {});
                    return bound(of, *is);
                }
                return is_parser(of) || of.is == "file" ? method(of, name) : Value();
            }
            case Value::function:
                if (const auto is = of.box->names.find(name); is != of.box->names.end()) return is->second;
                return name == "__name__" ? of_text(of.is) : method(of, name);
            case Value::text:
                if (name == "parent") return of_text(folder_of(of.is));
                if (name == "name") return of_text(of.is.substr(of.is.rfind('/') + 1));
                if (name == "suffix" || name == "stem") {
                    const std::string last = of.is.substr(of.is.rfind('/') + 1);
                    const size_t dot = last.rfind('.');
                    return of_text(name == "stem" ? last.substr(0, dot) : dot == std::string::npos ? "" : last.substr(dot));
                }
                if (name == "parents") {
                    Value out = of_list({});
                    for (std::string f = folder_of(of.is), before; f != before && out.box->items.size() < 40; f = folder_of(f)) append(out, {of_text(f)}), before = f;
                    return out;
                }
                if (name == "value") return of;  // of an Enum
                return method(of, name);
            case Value::number: return name == "value" ? of : Value();
            case Value::list:
            case Value::dict:
            case Value::partial: return method(of, name);
            case Value::foreign: {
                if (const auto is = of.box->names.find(name); is != of.box->names.end()) return is->second;
                return method(of, name);
            }
            case Value::unknown:
                if (one_of(name, {"map", "imap", "imap_unordered", "starmap"})) return Value(Value::builtin, "?." + name);  // of a pool
                return {};
            default: return {};
        }
    }
    static Value bound(const Value& to, const Value& f) {
        Value v = new_object(Value::bound);
        v.box->items = {f, to};
        return v;
    }
    static Value method(const Value& of, const std::string& name) {
        Value v = new_object(Value::bound, name);
        v.box->items = {of};
        return v;
    }
    static bool is_parser(const Value& v) { return v.kind == Value::object && v.is == "argparse"; }
    // super().name
    Value above(const std::string& name, const FramePtr& frame) {
        const Value* type = find_name("__class__", frame.get());
        const Value* self = find_name("self", frame.get());
        if (!self) self = find_name("cls", frame.get());
        if (!type || !self || type->kind != Value::type) return {};
        for (const auto& base : type->box->items)
            if (const Value* is = member(base, name)) return is->kind == Value::function && !is->box->names.count("@staticmethod") ? bound(*self, *is) : *is;
        return {};
    }

    static std::string folder_of(const std::string& p) {
        std::string s = p;
        while (s.size() > 1 && s.back() == '/') s.pop_back();
        const size_t slash = s.rfind('/');
        if (slash == std::string::npos) return s == "." || s.empty() ? ".." : ".";
        return slash == 0 ? "/" : s.substr(0, slash);
    }
    // A folder, seen from the one where the program is now
    std::string place(const Value& v) const {
        if (v.kind == Value::none) return at_;
        const std::string s = text_of(v);
        return s == kUnknown ? kUnknown : fs::path(path(at_, s)).lexically_normal().string();
    }

    Value builtin_value(const std::string& name) {
        if (name == "os.environ" || name == "os.environb") return environment_;
        if (name == "sys.argv") return arguments_;
        if (name == "sys.executable") return of_text("python3");
#if defined(__APPLE__)
        if (name == "sys.platform") return of_text("darwin");
#else
        if (name == "sys.platform") return of_text("linux");
#endif
        if (name == "os.name") return of_text("posix");
        if (name == "os.sep" || name == "os.path.sep") return of_text("/");
        if (name == "os.pathsep") return of_text(":");
        if (name == "os.linesep") return of_text("\n");
        if (name == "os.curdir") return of_text(".");
        if (name == "os.pardir") return of_text("..");
        return Value(Value::builtin, name);
    }

    // ---- modules of the project

    Value import(const std::string& name) {
        static const std::set<std::string> own = {"os", "sys", "subprocess", "shlex", "pathlib", "argparse", "platform", "functools", "contextlib", "asyncio", "shutil", "time", "locale", "unittest", "pytest", "runpy", "tempfile"};
        const std::string first = name.substr(0, name.find('.'));
        if (own.count(first)) return Value(Value::module, name);
        if (const char* const code = python_package(name)) {
            // Its name is one word more than any file has: "\ninvoke"
            if (const auto is = modules_.find("\n" + first); is != modules_.end()) return is->second;
            Value module = new_object(Value::module, first);
            module.box->around = new_file(first, "");
            modules_["\n" + first] = module;
            const std::string outside = user_file_;
            run_file(code, "\n" + first, module.box->around);
            user_file_ = outside;
            return module;
        }
        std::vector<std::string> from = folders_;
        std::string rest = name;
        if (name[0] == '.') {
            std::string folder = file_.empty() ? start_.folder : folder_of(file_);
            size_t dots = 0;
            while (dots < name.size() && name[dots] == '.') ++dots;
            for (size_t i = 1; i < dots; ++i) folder = folder_of(folder);
            from = {folder}, rest = name.substr(dots);
        }
        std::replace(rest.begin(), rest.end(), '.', '/');
        for (const auto& folder : from) {
            const std::string at = path(folder, rest);
            for (const std::string& file : {at + ".py", path(at, "__init__.py")}) {
                if (!is_file(file)) continue;
                return load(name, file);
            }
        }
        return Value(Value::module, name);
    }
    Value load(const std::string& name, const std::string& file) {
        if (const auto is = modules_.find(file); is != modules_.end()) return is->second;
        Value module = new_object(Value::module, name);
        module.box->around = new_file(name, file);
        if (modules_.size() > 60) return module;
        modules_[file] = module;
        const auto declared = std::exchange(declared_, {});
        try {
            run_file(text_of_file(file), file, module.box->around);
        } catch (const Raised&) {
        }
        declared_ = declared;
        return module;
    }

    // ---- calls

    Value call(const Value& what, const Values& given, const Named& named) {
        step();
        const Deeper deeper(deep_);
        switch (what.kind) {
            case Value::function: {
                const Value out = call_function(what, given, named);
                if (!what.box->commands.empty()) return chosen_command(what);
                return out;
            }
            case Value::partial: {
                Values all(what.box->items.begin() + 1, what.box->items.end());
                all.insert(all.end(), given.begin(), given.end());
                Named names = named;
                for (const auto& n : what.box->named)
                    if (std::none_of(named.begin(), named.end(), [&](const auto& o) { return o.first == n.first; })) names.push_back(n);
                return call(what.box->items[0], all, names);
            }
            case Value::bound:
                if (what.is.empty()) {
                    Values all = {what.box->items[1]};
                    all.insert(all.end(), given.begin(), given.end());
                    return call(what.box->items[0], all, named);
                }
                return call_method(what.box->items[0], what.is, given, named);
            case Value::type: {
                Value object = new_object(Value::object, what.is);
                object.box->items = {what};
                if (const Value* init = member(what, "__init__")) {
                    Values all = {object};
                    all.insert(all.end(), given.begin(), given.end());
                    call(*init, all, named);
                } else {
                    size_t i = 0;
                    for (const auto& [name, value] : what.box->pairs)
                        if (i < given.size()) object.box->names[name.is] = given[i++];
                    for (const auto& [name, value] : named) object.box->names[name] = value;
                    // Enum("value")
                    if (what.box->pairs.size() && given.size() == 1 && given[0].kind == Value::text)
                        for (const auto& [name, value] : what.box->names)
                            if (same(value, given[0])) return value;
                }
                return object;
            }
            case Value::object:
                if (const Value* f = find_member(what, "__call__")) {
                    Values all = {what};
                    all.insert(all.end(), given.begin(), given.end());
                    return call(*f, all, named);
                }
                return {};
            case Value::builtin: return call_builtin(what.is, given, named);
            case Value::foreign:
                if (!what.box->commands.empty()) return chosen_command(what);
                return hands_on(given, named);
            default: return hands_on(given, named);
        }
    }

    // cli() of click or typer goes on with the function of its first argument.
    Value chosen_command(const Value& what) {
        const Values all = what.box->commands;
        if (chosen_ > 5) return {};
        const auto name_of = [](const Value& f) {
            std::string name = f.box->names.count("@name") && f.box->names.at("@name").kind == Value::text ? f.box->names.at("@name").is : f.is;
            std::replace(name.begin(), name.end(), '_', '-');
            return name;
        };
        const Values words(arguments_.box->items.begin() + 1, arguments_.box->items.end());
        ++chosen_;
        Value out;
        for (const auto& f : all)
            if ((all.size() == 1 && what.kind == Value::foreign) || std::any_of(words.begin(), words.end(), [&](const Value& w) { return text_of(w) == name_of(f) || text_of(w) == f.is; })) out = call(f, {}, {});
        --chosen_;
        return out;
    }

    // An unknown function that gets one of ours calls it: pool.submit(go, 1), Thread(target=go), click.command()(main)
    Value hands_on(const Values& given, const Named& named) {
        const auto callable = [](const Value& v) { return v.kind == Value::function || v.kind == Value::partial || (v.kind == Value::bound && v.is.empty()) || (v.kind == Value::builtin && starts_command(v.is)); };
        for (size_t i = 0; i < given.size(); ++i)
            if (callable(given[i])) {
                Named rest;
                for (const auto& n : named)
                    if (n.first != "**") rest.push_back(n);
                call(given[i], Values(given.begin() + static_cast<long>(i) + 1, given.end()), rest);
                return given[i];
            }
        for (const auto& [name, f] : named)
            if (callable(f)) {
                Values more;
                Named names;
                for (const auto& [other, v] : named)
                    if (other == "args" && v.kind == Value::list) more = v.box->items;
                    else if (other == "kwargs" && v.kind == Value::dict)
                        for (const auto& [key, is] : v.box->pairs) names.push_back({text_of(key), is});
                call(f, more, names);
            }
        return {};
    }
    static bool starts_command(const std::string& name) {
        static const std::set<std::string> all = {"subprocess.run", "subprocess.call", "subprocess.check_call", "subprocess.check_output", "subprocess.Popen", "os.system"};
        return all.count(name) > 0;
    }

    static const Value* option_of(const Named& named, const std::string& name) {
        for (const auto& [is, value] : named)
            if (is == name) return &value;
        return nullptr;
    }

    // ---- starting a command

    void start(std::string text, const std::string& folder, const Value& environment) {
        if (tasks_.size() > kMostTasks || trimmed(text).empty()) return;
        Task task;
        const std::string& from = file_[0] == '\n' ? user_file_ : file_;
        task.folder = folder.empty() ? start_.folder : folder, task.file = from == "-c" ? "" : from;
        if (environment.kind == Value::dict) {
            for (const auto& [key, value] : environment.box->pairs) {
                if (key.kind != Value::text || key.is.empty() || key.is.find('\1') != std::string::npos) continue;
                const std::string is = value.kind == Value::none ? "" : text_of(value);
                task.variables[key.is] = is, task.from[key.is] = task.file;
            }
            for (const std::string name : {"TZ", "LC_ALL"}) {
                const bool there = find(environment, name) != nullptr;
                if (!there && (environment.box->environment ? environment.box->without.count(name) > 0 : environment.box->named.empty())) task.without.insert(name);
            }
        }
        task.text = std::move(text);
        tasks_.push_back(std::move(task));
    }

    void start(const Value& command, const Named& named, bool shell) {
        if (const Value* s = option_of(named, "shell"); s && answer(*s).value_or(true)) shell = true;
        const Value* cwd = option_of(named, "cwd");
        const std::string folder = cwd ? place(*cwd) : at_;
        const Value* env = option_of(named, "env");
        const Value environment = env && env->kind == Value::dict ? *env : env && env->kind == Value::unknown ? copy(environment_) : environment_;
        std::string text;
        Words words;
        if (command.kind == Value::list) {
            for (const auto& item : command.box->items) words.push_back(item.kind == Value::none ? "" : text_of(item));
            if (words.empty()) return;
            if (shell) text = words[0];
            else {
                // [python, "-m", "pytest"]
                if (words[0] == kUnknown && words.size() > 1 && (ends_with(words[1], ".py") || (words[1].size() > 1 && words[1].size() < 5 && words[1][0] == '-' && (words[1].back() == 'm' || words[1].back() == 'c')))) words[0] = "python3";
                text = in_quotes(words);
            }
        } else {
            text = text_of(command);
            if (text == kUnknown) return;
            if (!shell) words = {text}, text = in_quotes(words);
        }
        start(text, folder, environment);
        // subprocess.run(["bash"], input="make")
        if (const Value* input = option_of(named, "input"); input && input->kind == Value::text && words.size() < 3 && !words.empty() && one_of(words[0].substr(words[0].rfind('/') + 1), {"sh", "bash", "zsh", "dash", "ksh"})) start(input->is, folder, environment);
    }

    // subprocess.check_output(["git", "rev-parse", "--show-toplevel"])
    Value printed(const Task& task) const {
        if (task.text.size() > 2000 || task.text.find('\1') != std::string::npos || task.folder.find('\1') != std::string::npos) return {};
        const std::string out = outside_.output(task.text, task.folder);
        return out.find_first_of(std::string("\1\2\3\4")) == std::string::npos ? of_text(out) : Value();
    }

    void tests_inside(const std::string& tool, const Values& given) {
        tests_ = true;
        if (tool.empty()) return;
        Words words = {tool};
        if (!given.empty() && given[0].kind == Value::text) words = joined(words, split_words(given[0].is));
        if (!given.empty() && given[0].kind == Value::list)
            for (const auto& v : given[0].box->items) words.push_back(text_of(v));
        // Without tzset() a change counts only for what the tests start.
        start(in_quotes(words), at_, new_environment());
    }
    static Value new_environment() {
        Value all = new_dict();
        all.box->environment = true;
        return all;
    }

    Value call_builtin(const std::string& name, const Values& given, const Named& named) {
        const auto arg = [&](size_t i, const char* by = "") -> Value {
            if (i < given.size()) return given[i];
            const Value* is = by[0] ? option_of(named, by) : nullptr;
            return is ? *is : Value();
        };
        const auto has = [&](size_t i) { return i < given.size(); };
        if (starts_with(name, "subprocess.")) {
            const std::string what = name.substr(11);
            if (one_of(what, {"run", "call", "check_call", "check_output", "Popen"})) {
                const size_t before = tasks_.size();
                start(arg(0, "args"), named, false);
                if (what.find("call") != std::string::npos || tasks_.size() == before) return {};
                const Value out = printed(tasks_[before]);
                if (what == "check_output") return out;
                Value done = new_object(Value::object, what);
                done.box->names["stdout"] = out;
                if (what == "run") return done;
                done.box->names["wait"] = done.box->names["poll"] = Value(Value::builtin, "?.wait");
                return done;
            }
            if (what == "getoutput" || what == "getstatusoutput") {
                const size_t before = tasks_.size();
                start(arg(0, "cmd"), named, true);
                const Value out = tasks_.size() == before ? Value() : printed(tasks_[before]);
                return what == "getoutput" ? out : of_list({Value(), out});
            }
            return {};
        }
        if (starts_with(name, "os.")) return call_os(name.substr(3), given, named);
        if (starts_with(name, "sys.")) {
            if (name == "sys.exit") throw Ended();
            if ((name == "sys.path.insert" || name == "sys.path.append") && !given.empty() && known(given.back())) folders_.push_back(place(given.back()));
            return {};
        }
        if (name == "exit" || name == "quit") throw Ended();
        if (starts_with(name, "asyncio.")) {
            if (name == "asyncio.create_subprocess_exec") return start(of_list(given), named, false), Value();
            if (name == "asyncio.create_subprocess_shell") return start(arg(0, "cmd"), named, true), Value();
            if (name == "asyncio.run" && has(0)) return given[0];
            return hands_on(given, named);
        }
        if (starts_with(name, "pathlib.") || name == "Path") {
            const std::string what = name.substr(name.rfind('.') + 1);
            if (what == "cwd") return of_text(at_);
            if (what == "home") return of_text(outside_.variable("HOME").value_or(kUnknown));
            if (!has(0)) return of_text(".");
            std::string all;
            for (const auto& v : given) all = path(all, text_of(v));
            return of_text(all);
        }
        if (starts_with(name, "shlex.")) {
            if (name == "shlex.split" && has(0)) {
                if (given[0].kind != Value::text || given[0].is == kUnknown) return {};
                Value out = of_list({});
                for (const auto& w : split_words(given[0].is)) append(out, {of_text(w)});
                return out;
            }
            if (name == "shlex.quote" && has(0)) return of_text(in_quotes({text_of(given[0])}));
            if (name == "shlex.join" && has(0) && given[0].kind == Value::list) {
                Words words;
                for (const auto& v : given[0].box->items) words.push_back(text_of(v));
                return of_text(in_quotes(words));
            }
            return {};
        }
        if (name == "shutil.which") return arg(0, "cmd");
        if (const std::string of = name.substr(0, name.find('.')); (of == "json" || of == "tomllib" || of == "tomli" || of == "toml" || of == "yaml") && name.find("load") != std::string::npos && has(0)) {
            const Value text = given[0].kind == Value::object && given[0].is == "file" ? text_in(given[0].box->names["name"].is, "read") : given[0];
            if (text.kind != Value::text || !known(text)) return {};
            return value_of(of == "json" ? parse_json(text.is) : of == "yaml" ? parse_yaml(text.is) : parse_toml(text.is));
        }
        if (name == "platform.system") {
#if defined(__APPLE__)
            return of_text("Darwin");
#else
            return of_text("Linux");
#endif
        }
        if (name == "time.tzset") {
            const Value* tz = find(environment_, "TZ");
            zone_ = environment_.box->without.count("TZ") || (tz && !starts_with(text_of(*tz), "$TZ"));
            return kNone;
        }
        if (name == "locale.setlocale") {
            if (has(1) && given[1].kind == Value::text && !given[1].is.empty() && given[0].is == "locale.LC_ALL") language_ = true;
            return {};
        }
        if (name == "pytest.main" || name == "pytest.console_main" || name == "py.test.cmdline.main") return tests_inside("pytest", has(0) || !option_of(named, "args") ? given : Values{*option_of(named, "args")}), Value();
        if (name == "unittest.main" || ends_with(name, "TestRunner") || starts_with(name, "nose")) return tests_inside("", given), Value();
        if (name == "runpy.run_path" || name == "runpy.run_module") {
            const std::string file = name == "runpy.run_path" ? place(arg(0)) : module_file(text_of(arg(0)));
            if (!is_file(file)) return {};
            const Value* as = option_of(named, "run_name");
            run_file(text_of_file(file), file, new_file(as ? text_of(*as) : "__main__", file));
            return {};
        }
        if (name == "argparse.ArgumentParser") {
            Value parser = new_object(Value::object, "argparse");
            return parser;
        }
        if (name == "functools.partial" && has(0)) {
            Value v = new_object(Value::partial);
            v.box->items = given, v.box->named = named;
            return v;
        }
        if (name == "?.map" || name == "?.imap" || name == "?.imap_unordered" || name == "?.starmap") return call_plain(name == "?.starmap" ? "starmap" : "map", given, named);
        if (starts_with(name, "functools.") || starts_with(name, "inspect.")) return {};
        if (name == "importlib.import_module" && has(0) && known(given[0])) return import(text_of(given[0]));
        if (name == "textwrap.dedent" && has(0)) return of_text(dedented(text_of(given[0])));
        if (name == "collections.namedtuple" && given.size() > 1) {
            Value type = new_object(Value::type, text_of(given[0]));
            const std::string names = given[1].kind == Value::text ? given[1].is : "";
            for (const auto& n : given[1].kind == Value::text ? words_of(names) : items_of(given[1]).value_or(Values())) type.box->pairs.push_back({n, kNone});
            return type;
        }
        if (name == "atexit.register" && has(0)) return at_the_end_.push_back({given[0], Values(given.begin() + 1, given.end())}), given[0];
        if (name == "copy.copy" || name == "copy.deepcopy") return copy(arg(0));
        if (ends_with(name, ".setup") && (starts_with(name, "setuptools") || starts_with(name, "distutils"))) return setup(named);
        if (name.find('.') == std::string::npos) return call_plain(name, given, named);
        if (starts_with(name, "typing.") || starts_with(name, "dataclasses.")) return arg(0);
        hands_on(given, named);
        // app = typer.Typer(), cli = click.Group(): functions can be given to it later.
        Value v = new_object(Value::foreign, name);
        if (starts_with(name, "click.") || starts_with(name, "typer.") || starts_with(name, "cyclopts.")) return v;
        return {};
    }

    // {"a": {"b": 1}} as an object with x.a.b
    static Value settings_of(const Value& v, int depth = 0) {
        if (v.kind != Value::dict || depth > 20) return v;
        const Value out = new_object(Value::object, "settings");
        for (const auto& [key, value] : v.box->pairs) out.box->names[text_of(key)] = text_of(key) == "env" ? value : settings_of(value, depth + 1);
        return out;
    }
    static Value value_of(const Json& is, int depth = 0) {
        if (!is.inside.empty() && depth < 60) {
            const bool list = is_list(is);
            const Value out = list ? of_list({}) : new_dict();
            for (const auto& [name, one] : is.inside)
                if (list) append(out, {value_of(one, depth + 1)});
                else put(out, of_text(name), value_of(one, depth + 1));
            return out;
        }
        if (is.text == "true" || is.text == "false") return of_answer(is.text == "true");
        if (is.null && (is.text.empty() || is.text == "null")) return kNone;
        if (!is.text.empty() && is.text.size() < 10 && is.text.find_first_not_of("0123456789") == std::string::npos && (is.text[0] != '0' || is.text.size() == 1)) return of_number(std::stoll(is.text));
        return of_text(is.text);
    }
    static Values words_of(const std::string& text) {
        Values out;
        std::string word;
        for (const char c : text + " ")
            if (c != ' ' && c != ',' && c != '\n') word += c;
            else if (!word.empty()) out.push_back(of_text(std::exchange(word, "")));
        return out;
    }
    static std::string dedented(const std::string& text) {
        size_t least = std::string::npos;
        std::string out;
        for (const bool last : {false, true})
            for (size_t from = 0; from < text.size();) {
                const size_t end = std::min(text.find('\n', from), text.size());
                const std::string line = text.substr(from, end - from);
                const size_t in = line.find_first_not_of(" \t");
                if (last) out += (in == std::string::npos ? "" : line.substr(least)) + (end < text.size() ? "\n" : "");
                else if (in != std::string::npos) least = std::min(least, in);
                from = end + 1;
            }
        return out;
    }

    // setup.py test
    Value setup(const Named& named) {
        if (const Value* classes = option_of(named, "cmdclass"); classes && classes->kind == Value::dict)
            for (const auto& [key, type] : classes->box->pairs)
                if (type.kind == Value::type)
                    for (const auto& a : arguments_.box->items)
                        if (key.kind == Value::text && text_of(a) == key.is && member(type, "run")) {
                            Value object = new_object(Value::object, type.is);
                            object.box->items = {type};
                            call(attribute(object, "run"), {}, {});
                            break;
                        }
        return {};
    }

    std::string module_file(std::string name) const {
        std::replace(name.begin(), name.end(), '.', '/');
        for (const auto& folder : folders_)
            for (const std::string& file : {path(folder, name + ".py"), path(folder, name + "/__main__.py")})
                if (is_file(file)) return file;
        return "";
    }

    Value call_os(const std::string& name, const Values& given, const Named& named) {
        const auto arg = [&](size_t i) { return i < given.size() ? given[i] : Value(); };
        if (name == "system" || name == "popen") return start(given.empty() && !named.empty() ? named[0].second : arg(0), {}, true), Value();
        if (starts_with(name, "exec") || starts_with(name, "spawn") || starts_with(name, "posix_spawn")) {
            const bool list = name.find("spawn") != 0 && !starts_with(name, "exec") ? true : name.find('l', 4) == std::string::npos || starts_with(name, "posix");
            const size_t skip = starts_with(name, "spawn") ? 1 : 0;
            Values words;
            Named how;
            const bool environment = name.back() == 'e' || (starts_with(name, "posix") && given.size() > 2) || ends_with(name, "pe") || ends_with(name, "ve") || ends_with(name, "le");
            if (list) {
                if (const Value all = arg(skip + 1); all.kind == Value::list) words = all.box->items;
                if (environment) how.push_back({"env", arg(skip + 2)});
            } else {
                words.assign(given.begin() + static_cast<long>(std::min(given.size(), skip + 1)), given.end());
                if (environment && !words.empty()) how.push_back({"env", words.back()}), words.pop_back();
            }
            // The first one is only a name. What runs is the file.
            if (words.empty()) words.push_back({});
            words[0] = arg(skip);
            start(of_list(words), how, false);
            if (starts_with(name, "exec")) throw Ended();
            return {};
        }
        if (name == "chdir" || name == "fchdir") return at_ = place(arg(0)), kNone;
        if (name == "getcwd" || name == "getcwdb") return of_text(at_);
        if (name == "getenv" || name == "environ.get") {
            const Value is = value_in(environment_, arg(0));
            return is.kind == Value::none && given.size() > 1 ? given[1] : is;
        }
        if (name == "putenv") return put(environment_, arg(0), arg(1)), kNone;
        if (name == "unsetenv") return remove(environment_, arg(0)), kNone;
        if (name == "_exit" || name == "abort") throw Ended();
        if (name == "fspath" || name == "fsdecode" || name == "fsencode") return arg(0);
        if (starts_with(name, "path.")) {
            const std::string what = name.substr(5), s = text_of(arg(0));
            if (what == "join") {
                std::string all;
                for (const auto& v : given) all = path(all, text_of(v));
                return of_text(all);
            }
            if (what == "dirname") return s == kUnknown ? Value() : s.find('/') == std::string::npos ? of_text("") : of_text(folder_of(s));
            if (what == "basename") return s == kUnknown ? Value() : of_text(s.substr(s.rfind('/') + 1));
            if (what == "abspath" || what == "realpath") return of_text(place(arg(0)));
            if (what == "normpath") return of_text(fs::path(s).lexically_normal().string());
            if (what == "expanduser" || what == "expandvars" || what == "normcase") return s.find('~') == 0 ? of_text(outside_.variable("HOME").value_or(kUnknown) + s.substr(1)) : what == "expandvars" ? of_text(filled(s, [&](const std::string& n) -> std::optional<std::string> {
                const Value v = value_in(environment_, of_text(n));
                return v.kind == Value::none ? std::nullopt : std::optional<std::string>(text_of(v));
            }, true)) : of_text(s);
            if (what == "exists" || what == "isfile" || what == "isdir" || what == "lexists") return there(s, what == "isfile" ? 'f' : what == "isdir" ? 'd' : 'e');
            if (what == "splitext" && s != kUnknown) {
                const size_t dot = s.rfind('.');
                if (dot == std::string::npos || dot < s.rfind('/') + 1) return of_list({of_text(s), of_text("")});
                return of_list({of_text(s.substr(0, dot)), of_text(s.substr(dot))});
            }
            if (what == "relpath") {
                const std::string to = given.size() > 1 ? place(given[1]) : at_, from = place(arg(0));
                return s == kUnknown || !known(of_text(to + from)) ? Value() : of_text(fs::path(from).lexically_relative(to).string());
            }
            return {};
        }
        return {};
    }
    Value there(const std::string& s, char what) const {
        if (s.find('\1') != std::string::npos || s.find('$') != std::string::npos) return {};
        std::error_code ec;
        const fs::path p = path(at_, s);
        // What is not there now can be there by then.
        return (what == 'f' ? fs::is_regular_file(p, ec) : what == 'd' ? fs::is_directory(p, ec) : fs::exists(p, ec)) ? of_answer(true) : Value();
    }

    static Value text_in(const std::string& file, const std::string& how) {
        if (file.find('\1') != std::string::npos || !is_file(file)) return {};
        std::string text = text_of_file(file);
        if (text.size() > 100000 || text.find('\0') != std::string::npos) return {};
        if (how == "read") return of_text(std::move(text));
        if (how == "readline") return of_text(text.substr(0, text.find('\n')));
        Value out = of_list({});
        for (size_t from = 0; from < text.size();) {
            const size_t end = std::min(text.find('\n', from), text.size() - 1) + 1;
            append(out, {of_text(text.substr(from, end - from))});
            from = end;
        }
        return out;
    }

    // The functions that need no import
    Value call_plain(const std::string& name, const Values& given, const Named& named) {
        const Value a = given.empty() ? Value() : given[0];
        if (name == "str" || name == "repr" || name == "ascii") return given.empty() ? of_text("") : a.kind == Value::object && find_member(a, "__str__") ? call(attribute(a, "__str__"), {}, {}) : of_text(text_of(a));
        if (name == "int") {
            if (a.kind == Value::text && known(a) && a.is.find_first_not_of("0123456789 -+_") != std::string::npos) wrong("ValueError");
            if (a.kind == Value::number || a.kind == Value::boolean) return of_number(a.n);
            if (a.kind == Value::text && !a.is.empty() && a.is.size() < 10 && a.is.find_first_not_of("0123456789") == std::string::npos) return of_number(std::stoll(a.is));
            return {};
        }
        if (name == "bool") {
            const auto is = answer(a);
            return given.empty() ? of_answer(false) : is ? of_answer(*is) : Value();
        }
        if (name == "len") {
            if (a.kind == Value::list && known_length(a)) return of_number(static_cast<long long>(a.box->items.size()));
            if (a.kind == Value::text && known(a)) return of_number(static_cast<long long>(a.is.size()));
            if (a.kind == Value::dict && !a.box->environment) return of_number(static_cast<long long>(a.box->pairs.size()));
            return {};
        }
        if (name == "list" || name == "tuple" || name == "set" || name == "frozenset" || name == "sorted" || name == "iter" || name == "reversed") {
            if (given.empty()) return of_list({});
            auto items = items_of(a);
            if (!items) return {};
            if (name == "reversed") std::reverse(items->begin(), items->end());
            if (name == "set" || name == "frozenset") {
                Values some;
                for (const auto& v : *items)
                    if (std::none_of(some.begin(), some.end(), [&](const Value& o) { return known(v) && same(o, v); })) some.push_back(v);
                return of_list(some);
            }
            return of_list(*items);
        }
        if (name == "dict") {
            const Value out = new_dict();
            if (!given.empty()) add(out, a);
            if (!given.empty() && a.kind != Value::dict && a.kind != Value::list) out.box->named.push_back({"**", a});
            for (const auto& [key, value] : named)
                if (key == "**") {
                    add(out, value);
                    if (value.kind != Value::dict) out.box->named.push_back({"**", value});
                } else put(out, of_text(key), value);
            return out;
        }
        if (name == "range") {
            const auto n = [&](size_t i, long long usual) { return i < given.size() ? given[i].kind == Value::number ? given[i].n : -1 : usual; };
            const long long from = given.size() > 1 ? n(0, 0) : 0, to = given.size() > 1 ? n(1, 0) : n(0, 0);
            if (std::any_of(given.begin(), given.end(), [](const Value& v) { return v.kind != Value::number; }) || given.size() > 2) return {};
            Value out = of_list({});
            for (long long i = from; i < to && i - from < 300; ++i) append(out, {of_number(i)});
            return out;
        }
        if (name == "enumerate" || name == "zip") {
            std::vector<Values> all;
            size_t most = 300;
            for (const auto& g : given) {
                if (name == "enumerate" && !all.empty()) break;
                const auto items = items_of(g);
                all.push_back(items ? *items : Values{Value()});
                most = std::min(most, all.back().size());
            }
            Value out = of_list({});
            for (size_t i = 0; i < most && !all.empty(); ++i) {
                Values one;
                if (name == "enumerate") one.push_back(of_number(static_cast<long long>(i)));
                for (const auto& items : all) one.push_back(items[i]);
                append(out, {of_list(one)});
            }
            return out;
        }
        if (name == "map" || name == "filter" || name == "starmap") {
            if (given.size() < 2) return {};
            const auto items = items_of(given[1]);
            Value out = of_list({});
            for (const auto& item : items ? *items : Values{Value()}) {
                const Value is = a.kind == Value::none ? item : call(a, name == "starmap" ? items_of(item).value_or(Values{Value()}) : Values{item}, {});
                if (name != "filter") append(out, {is});
                else if (answer(is).value_or(true)) append(out, {item});
            }
            return out;
        }
        if (name == "next") {
            const auto items = items_of(a);
            return items && !items->empty() ? (*items)[0] : given.size() > 1 && items ? given[1] : Value();
        }
        if (name == "any" || name == "all") {
            const auto items = items_of(a);
            if (!items) return {};
            bool perhaps = false;
            for (const auto& v : *items) {
                const auto is = answer(v);
                if (is && *is == (name == "any")) return of_answer(name == "any");
                perhaps |= !is;
            }
            return perhaps ? Value() : of_answer(name == "all");
        }
        if (name == "isinstance" && given.size() > 1) {
            if (a.kind == Value::unknown || a.kind == Value::foreign) return {};
            const Values types = given[1].kind == Value::list ? given[1].box->items : Values{given[1]};
            bool perhaps = false;
            for (const auto& t : types) {
                if (t.kind == Value::type && a.kind == Value::object && !a.box->items.empty() && a.box->items[0].box == t.box) return of_answer(true);
                if (t.kind != Value::builtin) perhaps |= a.kind == Value::object;
                else if ((t.is == "str" && a.kind == Value::text) || ((t.is == "list" || t.is == "tuple") && a.kind == Value::list) || (t.is == "dict" && a.kind == Value::dict) || (t.is == "int" && a.kind == Value::number) || (t.is == "bool" && a.kind == Value::boolean)) return of_answer(true);
                else if (!one_of(t.is, {"str", "list", "tuple", "dict", "int", "bool", "bytes", "float", "set"})) perhaps = true;
            }
            return perhaps ? Value() : of_answer(false);
        }
        if (name == "fnmatch.fnmatch" && given.size() > 1) {
            if (!known(a) || !known(given[1])) return {};
            const std::string text = text_of(a), glob = text_of(given[1]);
            const std::function<bool(size_t, size_t)> fits = [&](size_t i, size_t k) {
                if (k == glob.size()) return i == text.size();
                if (glob[k] == '*') return fits(i, k + 1) || (i < text.size() && fits(i + 1, k));
                return i < text.size() && (glob[k] == '?' || glob[k] == text[i]) && fits(i + 1, k + 1);
            };
            return text.size() < 200 && glob.size() < 60 && std::count(glob.begin(), glob.end(), '*') < 4 ? of_answer(fits(0, 0)) : Value();
        }
        // For python_packages.cpp
        if (name == "_parameters" && !given.empty()) {
            const Value out = of_list({});
            const Value& f = a.kind == Value::bound && !a.box->items.empty() ? a.box->items.back() : a;
            if (f.kind != Value::function) return out;
            for (const Node* p : f.box->code->kids[0]->kids) {
                if (p->is[0] == '*') continue;
                const auto usual = f.box->names.find("=" + p->is);
                append(out, {of_list({of_text(p->is), of_answer(usual != f.box->names.end()), usual != f.box->names.end() ? usual->second : kNone})});
            }
            return out;
        }
        if (name == "_names" && !given.empty()) {
            const Value out = of_list({});
            if (a.kind == Value::module && a.box && a.box->around)
                for (const auto& [is, value] : std::map(a.box->around->names)) append(out, {of_list({of_text(is), value})});
            return out;
        }
        if (name == "_load" && !given.empty() && known(a)) {
            const std::string file = place(a), folder = folder_of(ends_with(file, "/__init__.py") ? folder_of(file) : file);
            folders_.insert(folders_.begin(), folder);
            std::string module = ends_with(file, "/__init__.py") ? folder_of(file) : file.substr(0, file.size() - 3);
            return load(module.substr(module.rfind('/') + 1), file);
        }
        if (name == "_is_file" && !given.empty()) return of_answer(is_file(place(a)));
        if (name == "_settings" && !given.empty()) return settings_of(a);
        if (name == "getattr" && given.size() > 1) {
            const Value is = given[1].kind == Value::text && known(given[1]) ? attribute(a, given[1].is) : Value();
            return is.kind == Value::unknown && given.size() > 2 && a.kind == Value::object ? given[2] : is;
        }
        if (name == "hasattr" && given.size() > 1) return a.kind == Value::object && given[1].kind == Value::text ? of_answer(a.box->names.count(given[1].is) || find_member(a, given[1].is)) : Value();
        if (name == "setattr" && given.size() > 2) {
            if (a.box && given[1].kind == Value::text) a.box->names[given[1].is] = given[2];
            return kNone;
        }
        if (name == "vars" && a.kind == Value::object) {
            const Value all = new_dict();
            for (const auto& [key, value] : a.box->names) put(all, of_text(key), value);
            return all;
        }
        if (name == "callable") return a.kind == Value::unknown ? Value() : of_answer(a.kind == Value::function || a.kind == Value::builtin || a.kind == Value::bound || a.kind == Value::partial);
        if (name == "open" && !given.empty()) {
            Value file = new_object(Value::object, "file");
            file.box->names["name"] = of_text(place(a));
            return file;
        }
        if (name == "print" || name == "super" || name == "input" || name == "hash" || name == "id") return {};
        if ((name == "min" || name == "max" || name == "sum" || name == "abs") && !given.empty()) return {};
        if (name == "exec") {
            if (a.kind == Value::text && known(a)) run_file(a.is, file_, new_file("__main__", file_));
            return {};
        }
        if (name == "compile") return a;
        return hands_on(given, named);
    }
    static bool known_length(const Value& list) {
        return std::none_of(list.box->items.begin(), list.box->items.end(), [](const Value& v) { return v.kind == Value::unknown || v.kind == Value::rest; });
    }

    // ---- methods of texts, lists and dicts

    Value call_method(const Value& of, const std::string& name, const Values& given, const Named& named) {
        const auto arg = [&](size_t i) { return i < given.size() ? given[i] : Value(); };
        if (of.kind == Value::text) return call_text(of, name, given, named);
        if (of.kind == Value::list) {
            auto& items = of.box->items;
            if (name == "append" || name == "add") return append(of, {arg(0)}), kNone;
            if (name == "extend" || name == "update" || name == "union") {
                const Value to = name == "union" ? copy(of) : of;
                const auto more = items_of(arg(0));
                append(to, more ? *more : Values{Value()});
                return name == "union" ? to : kNone;
            }
            if (name == "insert") {
                const long long at = arg(0).kind == Value::number ? arg(0).n < 0 ? arg(0).n + static_cast<long long>(items.size()) : arg(0).n : 0;
                items.insert(items.begin() + std::clamp<long long>(at, 0, static_cast<long long>(items.size())), arg(1));
                return kNone;
            }
            if (name == "pop") {
                const long long at = arg(0).kind == Value::number ? arg(0).n < 0 ? arg(0).n + static_cast<long long>(items.size()) : arg(0).n : static_cast<long long>(items.size()) - 1;
                if (at < 0 || at >= static_cast<long long>(items.size())) return {};
                const Value is = items[static_cast<size_t>(at)];
                items.erase(items.begin() + at);
                return is;
            }
            if (name == "remove" || name == "discard") {
                const auto is = std::find_if(items.begin(), items.end(), [&](const Value& v) { return same(v, arg(0)); });
                if (is != items.end()) items.erase(is);
                else if (name == "remove" && known(of)) wrong("ValueError");
                return kNone;
            }
            if (name == "clear") return items.clear(), kNone;
            if (name == "copy") return copy(of);
            if (name == "reverse") return std::reverse(items.begin(), items.end()), kNone;
            if (name == "index" && known(of) && known(arg(0))) {
                for (size_t i = 0; i < items.size(); ++i)
                    if (same(items[i], arg(0))) return of_number(static_cast<long long>(i));
                wrong("ValueError");
            }
            return {};
        }
        if (of.kind == Value::dict) {
            if (name == "get" || name == "pop" || name == "setdefault") {
                const Value is = value_in(of, arg(0));
                if (name == "pop") remove(of, arg(0));
                if (is.kind != Value::none) return is;
                if (name == "setdefault") put(of, arg(0), arg(1));
                return given.size() > 1 ? given[1] : name == "get" ? is : Value();
            }
            if (name == "update") {
                if (!given.empty()) add(of, given[0]);
                if (!given.empty() && given[0].kind == Value::unknown) of.box->named.push_back({"**", given[0]});
                for (const auto& [key, value] : named)
                    if (key != "**") put(of, of_text(key), value);
                    else add(of, value);
                return kNone;
            }
            if (name == "copy") return copy(of);
            if (name == "clear") {
                const bool ours = of.box->environment;
                of.box->pairs.clear(), of.box->environment = false;
                if (ours) of.box->without.clear();
                return kNone;
            }
            if (name == "items" || name == "keys" || name == "values") {
                Value out = of_list({});
                for (const auto& [key, value] : pairs_of(of)) append(out, {name == "items" ? key.kind == Value::rest ? of_list({key, value}) : of_list({key, value}) : name == "keys" ? key : value});
                return out;
            }
            return {};
        }
        if (is_parser(of)) return call_parser(of, name, given, named);
        if (of.kind == Value::object && of.is == "file") return one_of(name, {"read", "readline", "readlines"}) ? text_in(of.box->names["name"].is, name) : Value();
        if (of.kind == Value::function || of.kind == Value::foreign) {
            // @cli.command("name"), also @cli.command without brackets
            if (one_of(name, {"command", "group", "callback", "default"})) {
                if (!given.empty() && given[0].kind == Value::function) {
                    of.box->commands.push_back(given[0]);
                    return given[0];
                }
                Value v = new_object(Value::foreign, name);
                v.box->items = {of};
                if (!given.empty()) v.box->names["name"] = given[0];
                else if (const Value* is = option_of(named, "name")) v.box->names["name"] = *is;
                return v;
            }
            if (name == "add_command" || name == "add_typer") {
                if (!given.empty() && given[0].box) {
                    if (const Value as = given.size() > 1 ? given[1] : option_of(named, "name") ? *option_of(named, "name") : Value(); as.kind == Value::text) given[0].box->names["@name"] = as;
                    of.box->commands.push_back(given[0]);
                }
                return {};
            }
            if (name == "main" || name == "callback" || name == "__call__" || name == "invoke") return call(of, {}, {});
        }
        return hands_on(given, named);
    }

    Value call_text(const Value& of, const std::string& name, const Values& given, const Named& named) {
        const std::string& s = of.is;
        const std::string a = given.empty() ? "" : text_of(given[0]);
        const bool sure = known(of) && std::all_of(given.begin(), given.end(), known);
        if (name == "format") return format(s, given, named);
        if (name == "format_map" && !given.empty()) return format(s, {}, {{"**", given[0]}});
        if (name == "join") {
            if (given.empty()) return {};
            const auto items = items_of(given[0]);
            if (!items) return of_text(kUnknown);
            std::string out;
            for (size_t i = 0; i < items->size(); ++i) out += (i ? s : "") + text_of((*items)[i]);
            return of_text(cut(out));
        }
        if (name == "joinpath") {
            std::string all = s;
            for (const auto& v : given) all = path(all, text_of(v));
            return of_text(all);
        }
        if (one_of(name, {"encode", "decode", "as_posix", "__str__", "expandtabs", "casefold", "absolute", "resolve", "expanduser", "__fspath__"})) {
            if (name == "absolute" || name == "resolve") return of_text(place(of));
            return of;
        }
        if (name == "open") return call_plain(name, {of}, {});
        if (name == "read_text" || name == "read_bytes") return text_in(place(of), "read");
        if (one_of(name, {"exists", "is_file", "is_dir"})) return there(s, name == "is_file" ? 'f' : name == "is_dir" ? 'd' : 'e');
        if (name == "strip" || name == "lstrip" || name == "rstrip") {
            const std::string signs = given.empty() || given[0].kind != Value::text ? " \t\n\r" : a;
            std::string out = s;
            if (name != "lstrip")
                while (!out.empty() && signs.find(out.back()) != std::string::npos) out.pop_back();
            if (name != "rstrip") out.erase(0, std::min(out.find_first_not_of(signs), out.size()));
            return of_text(out);
        }
        if (name == "split" || name == "rsplit" || name == "splitlines" || name == "partition" || name == "rpartition") {
            if (s == kUnknown) return {};
            Value out = of_list({});
            if (name == "splitlines" || (name == "split" && (given.empty() || given[0].kind == Value::none))) {
                const std::string signs = name == "split" ? " \t\n\r" : "\n";
                std::string word;
                for (const char c : s + signs.substr(0, 1))
                    if (signs.find(c) == std::string::npos) word += c;
                    else if (!word.empty() || name != "split") append(out, {of_text(std::exchange(word, ""))});
                if (name != "split" && !out.box->items.empty() && !s.empty() && s.back() == '\n') out.box->items.pop_back();
                return out;
            }
            if (!sure || a.empty()) return {};
            long long most = arg_number(given, named, 1, "maxsplit");
            if (name.find("partition") != std::string::npos) most = 1;
            if (name[0] == 'r' && most >= 0) {
                std::string rest = s;
                Values parts;
                for (size_t at; most-- > 0 && (at = rest.rfind(a)) != std::string::npos;) parts.push_back(of_text(rest.substr(at + a.size()))), rest = rest.substr(0, at);
                parts.push_back(of_text(rest));
                std::reverse(parts.begin(), parts.end());
                if (name == "rpartition" && parts.size() == 2) parts.insert(parts.begin() + 1, of_text(a));
                return of_list(parts);
            }
            size_t from = 0;
            for (size_t at; most-- != 0 && (at = s.find(a, from)) != std::string::npos; from = at + a.size()) append(out, {of_text(s.substr(from, at - from))});
            append(out, {of_text(s.substr(from))});
            if (name == "partition") out.box->items.size() == 2 ? out.box->items.insert(out.box->items.begin() + 1, of_text(a)) : out.box->items.insert(out.box->items.end(), {of_text(""), of_text("")});
            return out;
        }
        if (name == "startswith" || name == "endswith") {
            if (given.empty()) return {};
            const Values all = given[0].kind == Value::list ? given[0].box->items : Values{given[0]};
            bool perhaps = !known(of);
            for (const auto& v : all) {
                const std::string is = text_of(v);
                if (known(v) && (name == "startswith" ? starts_with(s, is) : ends_with(s, is))) return of_answer(true);
                perhaps |= !known(v);
            }
            return perhaps ? Value() : of_answer(false);
        }
        if (name == "replace" && given.size() > 1) {
            if (a.empty() || a == kUnknown) return of;
            std::string out = s;
            const std::string b = text_of(given[1]);
            for (size_t at = 0; (at = out.find(a, at)) != std::string::npos && out.size() < 100000; at += b.size()) out.replace(at, a.size(), b);
            return of_text(out);
        }
        if (name == "lower") return of_text(lower(s));
        if (name == "upper") {
            std::string out = s;
            for (char& c : out)
                if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
            return of_text(out);
        }
        if (name == "removeprefix") return of_text(starts_with(s, a) ? s.substr(a.size()) : s);
        if (name == "removesuffix") return of_text(ends_with(s, a) ? s.substr(0, s.size() - a.size()) : s);
        if (name == "with_suffix") {
            const size_t dot = s.rfind('.'), slash = s.rfind('/');
            return of_text((dot == std::string::npos || (slash != std::string::npos && dot < slash) ? s : s.substr(0, dot)) + a);
        }
        if (name == "with_name") return of_text(path(s.find('/') == std::string::npos ? "" : folder_of(s), a));
        if (name == "relative_to" && sure) return of_text(fs::path(place(of)).lexically_relative(place(given[0])).string());
        if (name == "isdigit" && sure) return of_answer(!s.empty() && s.find_first_not_of("0123456789") == std::string::npos);
        if (name == "cwd") return of_text(at_);
        return {};
    }
    static long long arg_number(const Values& given, const Named& named, size_t i, const char* name) {
        const Value* is = i < given.size() ? &given[i] : option_of(named, name);
        return is && is->kind == Value::number ? is->n : -1;
    }

    // ---- argparse

    Value call_parser(const Value& of, const std::string& name, const Values& given, const Named& named) {
        if (name == "add_argument") {
            const Value one = new_dict();
            put(one, of_text("names"), of_list(given));
            for (const auto& [key, value] : named) put(one, of_text(key), value);
            append(of, {one});
            return {};
        }
        if (name == "add_argument_group" || name == "add_mutually_exclusive_group") return of;
        if (name == "add_subparsers") {
            if (const Value* to = option_of(named, "dest")) of.box->names["dest"] = *to;
            return of;
        }
        if (name == "add_parser") {
            Value inner = new_object(Value::object, "argparse");
            of.box->pairs.push_back({given.empty() ? Value() : given[0], inner});
            return inner;
        }
        if (name == "set_defaults") {
            const Value all = new_dict();
            for (const auto& [key, value] : named) put(all, of_text(key), value);
            of.box->named.push_back({"defaults", all});
            return {};
        }
        if (name == "parse_args" || name == "parse_known_args" || name == "parse_intermixed_args") {
            Value space = new_object(Value::object, "Namespace");
            Values words(arguments_.box->items.begin() + 1, arguments_.box->items.end());
            const Value* own = given.empty() ? option_of(named, "args") : &given[0];
            if (own && own->kind == Value::list) words = own->box->items;
            else if (own && own->kind != Value::none) words = {Value()};
            const Value rest = of_list({});
            parse(of, words, space, rest);
            return name == "parse_known_args" ? of_list({space, rest}) : space;
        }
        if (name == "error" || name == "exit") throw Ended();
        return {};
    }

    void parse(const Value& parser, const Values& words, const Value& space, const Value& rest) {
        struct One {
            Value how;
            Words names;
            std::string to, action;
            bool given = false;
            const Value* operator[](const char* key) const { return find(how, key); }
        };
        std::vector<One> all;
        for (const auto& item : parser.box->items) {
            One one{item, {}, "", "", false};
            for (const auto& n : find(item, "names")->box->items) one.names.push_back(text_of(n));
            if (one.names.empty()) continue;
            one.to = one.names[0];
            for (const auto& n : one.names)
                if (starts_with(n, "--")) {
                    one.to = n;
                    break;
                }
            one.to.erase(0, std::min(one.to.find_first_not_of('-'), one.to.size()));
            std::replace(one.to.begin(), one.to.end(), '-', '_');
            if (const Value* to = one["dest"]) one.to = text_of(*to);
            if (const Value* action = one["action"]) one.action = action->kind == Value::text ? action->is : action->is.substr(action->is.rfind('.') + 1);
            Value usual = one.action == "store_true" ? of_answer(false) : one.action == "store_false" ? of_answer(true) : kNone;
            if (const Value* is = one["default"]) usual = *is;
            space.box->names[one.to] = usual;
            all.push_back(std::move(one));
        }
        for (const auto& [name, defaults] : parser.box->named)
            for (const auto& [key, value] : defaults.box->pairs) space.box->names[key.is] = value;
        const auto plain = [&](const Value& v) {
            const std::string s = text_of(v);
            return s.empty() || s[0] != '-' || s == "-" || (s.size() > 1 && s[1] >= '0' && s[1] <= '9');
        };
        const auto typed = [&](const One& one, const Value& v) { return one["type"] && one["type"]->kind == Value::builtin && one["type"]->is == "int" ? call_plain("int", {v}, {}) : v; };
        // How many values it takes: a number, or as many as there are
        const auto count = [](const One& one) -> long {
            const Value* n = one["nargs"];
            if (!n) return 1;
            if (n->kind == Value::number) return static_cast<long>(n->n);
            const std::string s = n->kind == Value::text ? n->is : text_of(*n);
            return s == "?" ? -1 : s == "*" ? -2 : s == "+" ? -3 : -4;  // argparse.REMAINDER
        };
        bool options = true;
        for (size_t i = 0; i < words.size(); ++i) {
            const std::string s = text_of(words[i]);
            if (words[i].kind == Value::unknown) {
                append(rest, {words[i]});
                continue;
            }
            if (options && s == "--") {
                options = false;
                continue;
            }
            if (options && !plain(words[i])) {
                const size_t equals = s.find('=');
                const std::string name = s.substr(0, equals);
                One* one = nullptr;
                std::string attached;
                bool has_attached = false;
                for (auto& o : all)
                    for (const auto& n : o.names)
                        if (n[0] == '-' && n == name) one = &o, has_attached = equals != std::string::npos, attached = has_attached ? s.substr(equals + 1) : "";
                if (!one && starts_with(name, "--"))
                    for (auto& o : all)
                        for (const auto& n : o.names)
                            if (starts_with(n, name)) one = &o, has_attached = equals != std::string::npos, attached = has_attached ? s.substr(equals + 1) : "";
                if (!one)
                    for (auto& o : all)
                        for (const auto& n : o.names)
                            if (n.size() == 2 && n[0] == '-' && n[1] != '-' && starts_with(s, n)) one = &o, has_attached = true, attached = s.substr(2);
                if (!one) {
                    append(rest, {words[i]});
                    continue;
                }
                if (one->action == "store_true" || one->action == "store_false" || one->action == "BooleanOptionalAction") space.box->names[one->to] = of_answer(one->action != "store_false" && !starts_with(name, "--no-"));
                else if (one->action == "store_const") space.box->names[one->to] = (*one)["const"] ? *(*one)["const"] : Value();
                else if (one->action == "count" || one->action == "help" || one->action == "version") space.box->names[one->to] = of_number(1);
                else {
                    const long n = count(*one);
                    Values got;
                    if (has_attached) got.push_back(of_text(attached));
                    else
                        while (i + 1 < words.size() && (n < 0 ? n == -4 || plain(words[i + 1]) : static_cast<long>(got.size()) < n) && !(n == -1 && !got.empty())) got.push_back(words[++i]);
                    for (auto& v : got) v = typed(*one, v);
                    Value is = n == 1 || n == -1 ? got.empty() ? ((*one)["const"] ? *(*one)["const"] : Value()) : got[0] : of_list(got);
                    Value& now = space.box->names[one->to];
                    if (one->action == "append" || one->action == "extend") {
                        const Value before = now.kind == Value::list ? copy(now) : of_list({});
                        append(before, one->action == "extend" && is.kind == Value::list ? is.box->items : Values{is});
                        is = before;
                    }
                    now = is;
                }
                continue;
            }
            // Arguments without a name, one after the other
            One* one = nullptr;
            for (auto& o : all)
                if (o.names[0][0] != '-' && !o.given) {
                    one = &o;
                    break;
                }
            if (!one) {
                const auto inner = std::find_if(parser.box->pairs.begin(), parser.box->pairs.end(), [&](const auto& p) { return text_of(p.first) == s; });
                if (inner != parser.box->pairs.end()) {
                    if (const auto to = parser.box->names.find("dest"); to != parser.box->names.end()) space.box->names[text_of(to->second)] = words[i];
                    parse(inner->second, Values(words.begin() + static_cast<long>(i) + 1, words.end()), space, rest);
                    return;
                }
                append(rest, {words[i]});
                continue;
            }
            const long n = count(*one);
            if (n == 1 || n == -1) space.box->names[one->to] = typed(*one, words[i]);
            else {
                // Leaves one for each that comes behind it
                size_t behind = 0;
                for (const auto& o : all) behind += &o > one && o.names[0][0] != '-' && count(o) == 1;
                Values got;
                size_t left = 0;
                for (size_t j = i; j < words.size() && (n == -4 || !options || plain(words[j])); ++j) ++left;
                const size_t most = n > 0 ? static_cast<size_t>(n) : left > behind ? left - behind : left;
                while (got.size() < most && i < words.size()) got.push_back(typed(*one, words[i++]));
                --i;
                space.box->names[one->to] = of_list(got);
            }
            one->given = true;
        }
        for (const auto& one : all)
            if (one.names[0][0] != '-' && !one.given && !one["default"]) space.box->names[one.to] = one["nargs"] && one["nargs"]->is == "*" ? of_list({}) : kNone;
        if (const auto to = parser.box->names.find("dest"); to != parser.box->names.end() && !space.box->names.count(text_of(to->second))) space.box->names[text_of(to->second)] = kNone;
    }

    const PythonStart& start_;
    const Outside& outside_;
    PythonRun out_;
    std::map<std::string, std::unique_ptr<PythonProgram>> programs_;
    std::vector<bool> choices_;
    std::vector<const Node*> asked_;
    // One way
    std::vector<Task> tasks_;
    std::string at_, file_, caught_;
    std::string user_file_;             // the last file that is none of ours
    std::vector<std::string> folders_;  // sys.path
    std::map<std::string, Value> modules_;
    Value environment_, arguments_, given_, yielded_;
    std::function<void(const Value&)> on_yield_;
    std::vector<std::pair<Value, Values>> at_the_end_;
    Words declared_;
    bool zone_ = false, language_ = false, tests_ = false;
    long steps_ = 0, ways_steps_ = 0;
    int calls_ = 0, deep_ = 0, chosen_ = 0, tries_ = 0;
};

}  // namespace

PythonRun python_commands(const PythonStart& start, const Outside& outside) { return Runner(start, outside).all(); }

}  // namespace rse
