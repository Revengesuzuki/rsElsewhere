// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

// Goes through a Ruby program or a Rakefile to find the commands that it starts. Nothing is run: what only a run could
// tell is an unknown value, and where the way depends on one, both ways are taken, one after the other.
#include "ruby_script.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <regex>
#include <utility>

#include "json.hpp"
#include "paths.hpp"
#include "ruby_syntax.hpp"
#include "task_tools.hpp"

namespace rse {

namespace {

using Node = RubyNode;
constexpr size_t kMostWays = 200;
constexpr long kMostSteps = 400000;

struct Box;
struct Frame;
using FramePtr = std::shared_ptr<Frame>;

struct Value {
    enum Kind { unknown, nil, boolean, number, text, symbol, list, hash, regex, object, type, code, method, task, foreign } kind = unknown;
    long long n = 0;  // of a text: 1 for a Pathname
    std::string is;   // the text, or the name of a class
    std::shared_ptr<Box> box;

    Value() = default;
    explicit Value(Kind k, std::string s = "") : kind(k), is(std::move(s)) {}
};
using Values = std::vector<Value>;
using Pairs = std::vector<std::pair<Value, Value>>;

struct Method {
    const Node* node = nullptr;  // `define`, or the `code` of define_method
    FramePtr around;
    std::string place;  // the file
    std::shared_ptr<Box> owner;
};
struct Frame {
    std::map<std::string, Value> names;
    FramePtr outer;  // around a block
    Value self;
    std::vector<Value> nesting;  // the classes around, the innermost last
    Method method;               // for super
    std::string name;
    Values given;
    Pairs named;
    Value block{Value::nil};
    Frame* home = nullptr;  // what `return` ends
    const Box* code = nullptr;
    int loops = 0;
    bool functions = false;  // module_function
    bool own = false;        // in class << self
};
struct Box {
    Values items;                         // of a list. What a method belongs to.
    Pairs pairs;                          // of a hash
    bool environment = false;             // a hash with everything that is outside
    std::map<std::string, Value> names;   // @a of an object, and the constants of a class
    std::map<std::string, Method> methods, own;
    std::vector<std::shared_ptr<Box>> with, own_with;  // include and extend
    std::shared_ptr<Box> above;
    Value type;                           // of an object
    std::set<std::string> fields;         // attr_accessor
    Words order;                          // the fields of a Struct
    const Node* node = nullptr;           // of a block
    FramePtr around;
    std::string place, called;
    bool lambda = false;
    Value other{Value::nil};              // the default of a hash
};

// Everything of one way, to take it apart at the end: a block holds the names around it, and these hold the block.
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
                const Frame old = std::exchange(*frame, Frame());
                (void)old;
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
FramePtr new_frame() {
    auto frame = std::make_shared<Frame>();
    frame->home = frame.get();
    if (made) made->frames.push_back(frame);
    return frame;
}
Value of_text(std::string s) { return Value(Value::text, std::move(s)); }
Value of_symbol(std::string s) { return Value(Value::symbol, std::move(s)); }
Value of_path(std::string s) {
    Value v(Value::text, std::move(s));
    v.n = 1;
    return v;
}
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
Value boxed(Value::Kind kind, std::string is = "") {
    Value v(kind, std::move(is));
    v.box = new_box();
    return v;
}
Value of_list(Values items) {
    Value v = boxed(Value::list);
    v.box->items = std::move(items);
    return v;
}
Value of_words(const Words& words) {
    Values all;
    for (const auto& w : words) all.push_back(of_text(w));
    return of_list(std::move(all));
}
Value of_hash(Pairs pairs) {
    Value v = boxed(Value::hash);
    v.box->pairs = std::move(pairs);
    return v;
}
const Value kNil(Value::nil);

struct Raised {
    std::string type, message;
    Value value;
};
struct Ended {};  // exit
struct TooLong {};
struct Returned {
    Frame* home;
    Value value;
};
struct BlockLeft {  // break in a block
    const Box* code;
    Value value;
};
struct NextBlock {
    Value value;
};
struct LoopLeft {};
struct NextTurn {};
struct Again {};
struct Thrown {
    Value tag, value;
};

bool starts_with(const std::string& s, const std::string& with) { return s.compare(0, with.size(), with) == 0; }
bool ends_with(const std::string& s, const std::string& with) { return s.size() >= with.size() && s.compare(s.size() - with.size(), with.size(), with) == 0; }
std::string changed(std::string s, const std::string& from, const std::string& to) {
    if (from.empty()) return s;
    for (size_t i = 0; (i = s.find(from, i)) != std::string::npos; i += to.size()) s.replace(i, from.size(), to);
    return s;
}
std::string base_of(const std::string& path) { return path.substr(path.find_last_of('/') + 1); }
std::string folder_name(const std::string& path) {
    const size_t i = path.find_last_of('/');
    return i == std::string::npos ? "." : i == 0 ? "/" : path.substr(0, i);
}

struct Given {
    Values plain;
    Pairs named;
    Value block{Value::nil};

    const Value* option(const std::string& name) const {
        for (const auto& [key, value] : named)
            if ((key.kind == Value::symbol || key.kind == Value::text) && key.is == name) return &value;
        return nullptr;
    }
    Value at(size_t i) const { return i < plain.size() ? plain[i] : kNil; }
};

class Runner {
public:
    Runner(const RubyStart& start, const Outside& outside) : start_(start), outside_(outside) {}

    RubyRun all() {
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
            forget();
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
    struct RakeTask {
        std::string name;
        std::vector<std::pair<std::string, std::string>> needs;  // and the namespace it is looked for in
        std::vector<std::pair<Value, std::string>> does;         // and its file
        Words given;                                             // the names of its arguments
        std::string source;
        bool file = false, done = false, tests = false;  // `tests`: its code is not here
    };
    struct Environment {
        std::map<std::string, std::string> is, from;
        std::set<std::string> without;
        bool empty = false;  // nothing from outside is left
    };

    // ---- the program

    void forget() {
        object_ = main_ = argv_ = load_path_ = last_match_ = Value();
        globals_.clear(), at_the_end_.clear(), rake_.clear(), rules_.clear(), imports_.clear(), loaded_.clear(), scope_.clear(), raised_ = Value();
    }
    void one_way() {
        at_ = start_.folder, environment_ = {}, tests_ = false, depth_ = 0, file_.clear();
        forget();
        object_ = boxed(Value::type, "Object");
        main_ = boxed(Value::object, "main");
        main_.box->type = object_;
        argv_ = of_words(start_.rake ? Words() : start_.arguments);
        load_path_ = of_words({});
        for (const auto& p : start_.paths) load_path_.box->items.push_back(of_text(place(p)));
        const auto guarded = [&](const auto& does) {
            try {
                does();
            } catch (const Ended&) {
                return false;
            } catch (const Raised&) {
                return false;
            } catch (const TooLong&) {
                out_.whole = false;
                return false;
            } catch (const Returned&) {
            } catch (const BlockLeft&) {
            } catch (const NextBlock&) {
            } catch (const LoopLeft&) {
            } catch (const NextTurn&) {
            } catch (const Again&) {
            } catch (const Thrown&) {
            }
            return true;
        };
        guarded([&] {
            for (const auto& f : start_.first) load(f, true, nullptr);
            if (start_.rake) rake();
            else if (!start_.file.empty()) run_file(start_.file);
            else run_code(start_.code, "-e");
        });
        while (!at_the_end_.empty()) {
            const Value last = at_the_end_.back();
            at_the_end_.pop_back();
            guarded([&] { yield_to(last, {}); });
        }
        if (tests_ || tasks_.empty()) tests_here();
    }
    // Tests that run inside of this program see the time zone that it has now.
    void tests_here() {
        for (const std::string name : {"TZ", "LC_ALL"})
            if (const auto from = environment_.from.find(name); from != environment_.from.end()) (name == "TZ" ? out_.zone : out_.language) = from->second.empty() ? "-e" : from->second;
    }

    const RubyProgram& parsed(const std::string& code, const std::string& key) {
        auto& program = programs_[key];
        if (!program) program = std::make_unique<RubyProgram>(code.size() > 600000 ? "" : code);
        if (!program->whole()) out_.whole = false;
        return *program;
    }
    void run_file(const std::string& path) { run_code(text_of_file(path), path); }
    void run_code(const std::string& code, const std::string& path) {
        const std::string before = std::exchange(file_, path);
        const FramePtr frame = new_frame();
        frame->self = main_;
        try {
            eval(&parsed(code, path == "-e" ? "-e" + code : path).all(), frame);
        } catch (const Returned&) {
        } catch (...) {
            file_ = before;
            throw;
        }
        file_ = before;
    }

    // require, load and require_relative
    Value load(const std::string& name, bool required, const Node* place_of, const std::string& folder = "") {
        if (name.find('\1') != std::string::npos) return {};
        Words folders;
        if (!folder.empty()) folders = {folder};
        else if (name[0] == '/') folders = {""};
        else if (starts_with(name, "./") || starts_with(name, "../")) folders = {at_};
        else {
            for (const auto& p : load_path_.box->items)
                if (p.kind == Value::text && known(p)) folders.push_back(p.is);
            if (!required) folders.push_back(at_);
        }
        for (const auto& f : folders)
            for (const char* end : {"", ".rb"}) {
                const std::string path = (f.empty() ? fs::path(name + end) : fs::path(f) / (name + end)).lexically_normal().string();
                if ((required && !ends_with(path, ".rb")) || !is_file(path)) continue;
                if (required && !loaded_.insert(path).second) return of_answer(false);
                if (++depth_ > 60) return {};
                run_file(path);
                --depth_;
                return of_answer(true);
            }
        if (name == "minitest/autorun" || name == "test/unit" || name == "rspec/autorun" || name == "test-unit" || name == "minitest/spec") tests_ = tests_ || !start_.rake;
        if (name == "English") globals_["$PROGRAM_NAME"] = of_text(start_.file);
        static const std::set<std::string> own = {"abbrev", "base64", "benchmark", "bigdecimal", "bundler", "cgi", "csv", "date", "delegate", "digest", "drb", "English", "erb", "etc", "expect", "fcntl", "fiddle", "fileutils", "find", "forwardable", "io", "ipaddr", "irb", "json", "logger", "matrix",
                                                  "minitest", "monitor", "mutex_m", "net", "objspace", "observer", "open-uri", "open3", "openssl", "optparse", "ostruct", "pathname", "pp", "prettyprint", "pstore", "psych", "pty", "racc", "rake", "rbconfig", "readline", "resolv", "rexml", "ripper", "securerandom", "set", "shellwords",
                                                  "singleton", "socket", "stringio", "strscan", "syslog", "tempfile", "test", "time", "timeout", "tmpdir", "tsort", "un", "uri", "weakref", "yaml", "zlib", "test-unit", "rubygems"};
        if (guards_ > 0 && place_of && !own.count(name.substr(0, name.find('/'))) && !pick(place_of)) throw Raised{"LoadError", "cannot load such file -- " + name, {}};
        return of_answer(true);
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
        if (v.kind == Value::unknown || v.kind == Value::foreign || (v.kind == Value::text && v.is == kUnknown)) return std::nullopt;
        return v.kind != Value::nil && !(v.kind == Value::boolean && !v.n);
    }
    bool truth(const Value& v, const Node* place) {
        const auto is = answer(v);
        return is ? *is : pick(place);
    }
    static std::string text_of(const Value& v, int deep = 0) {  // a list can hold itself
        if (deep > 20) return kUnknown;
        switch (v.kind) {
            case Value::text:
            case Value::symbol: return v.is;
            case Value::number: return std::to_string(v.n);
            case Value::boolean: return v.n ? "true" : "false";
            case Value::nil: return "";
            case Value::type:
            case Value::task: return v.is;
            case Value::object:
                if (const auto m = v.box->names.find("@message"); m != v.box->names.end()) return text_of(m->second, deep + 1);
                return kUnknown;
            case Value::list: {
                std::string all = "[";
                for (const auto& x : v.box->items) all += (all.size() > 1 ? ", " : "") + (x.kind == Value::text ? "\"" + x.is + "\"" : x.kind == Value::symbol ? ":" + x.is : text_of(x, deep + 1));
                return all + "]";
            }
            default: return kUnknown;
        }
    }
    static bool known_to(const Value& v, int deep) {
        if (deep > 20) return false;
        if (v.kind == Value::text || v.kind == Value::symbol) return v.is.find('\1') == std::string::npos;
        if (v.kind == Value::list) return std::all_of(v.box->items.begin(), v.box->items.end(), [&](const Value& x) { return known_to(x, deep + 1); });
        return v.kind == Value::nil || v.kind == Value::boolean || v.kind == Value::number;
    }
    static bool known(const Value& v) { return known_to(v, 0); }
    static bool same(const Value& a, const Value& b) { return same_to(a, b, 0); }
    static bool same_to(const Value& a, const Value& b, int deep) {
        if (a.kind != b.kind || deep > 20) return false;
        const auto alike = [&](const Value& x, const Value& y) { return same_to(x, y, deep + 1); };
        if (a.kind == Value::list) return std::equal(a.box->items.begin(), a.box->items.end(), b.box->items.begin(), b.box->items.end(), alike);
        if (a.kind == Value::hash) return a.box == b.box || (a.box->pairs.size() == b.box->pairs.size() && std::equal(a.box->pairs.begin(), a.box->pairs.end(), b.box->pairs.begin(), [&](const auto& x, const auto& y) { return alike(x.first, y.first) && alike(x.second, y.second); }));
        return a.is == b.is && a.box == b.box && (a.kind == Value::text || a.n == b.n);
    }
    static Value* find(const Value& hash, const Value& key) {
        for (auto& [k, v] : hash.box->pairs)
            if (same(k, key)) return &v;
        return nullptr;
    }
    static void put(const Value& hash, const Value& key, const Value& value) {
        if (Value* there = find(hash, key)) *there = value;
        else hash.box->pairs.emplace_back(key, value);
    }
    static Value copy(const Value& v) {
        Value n = v;
        if (v.box && (v.kind == Value::list || v.kind == Value::hash || v.kind == Value::object)) n.box = new_box(*v.box);
        return n;
    }

    // ---- files

    std::string place(const std::string& path, const std::string& from = "") const {
        if (path.empty()) return from.empty() ? at_ : from;
        std::string is = (fs::path(from.empty() ? at_ : from) / path).lexically_normal().string();
        if (is.size() > 1 && is.back() == '/') is.pop_back();
        return is;
    }
    static std::string pattern_of(const std::string& glob) {
        std::string out;
        int braces = 0;
        for (size_t i = 0; i < glob.size(); ++i) {
            const char c = glob[i];
            if (starts_with(glob.substr(i, 3), "**/")) out += "(?:[^/]+/)*", i += 2;
            else if (c == '*') out += "[^/]*";
            else if (c == '?') out += "[^/]";
            else if (c == '{') out += "(?:", ++braces;
            else if (c == '}' && braces) out += ")", --braces;
            else if (c == ',' && braces) out += "|";
            else if (c == '[' || c == ']') out += c;
            else {
                if (std::string("\\^$.|+()").find(c) != std::string::npos) out += '\\';
                out += c;
            }
        }
        return out;
    }
    std::optional<Values> glob(const std::string& pattern, const std::string& from = "") const {
        if (pattern.find('\1') != std::string::npos) return std::nullopt;
        const std::string base = from.empty() ? at_ : from;
        const size_t magic = pattern.find_first_of("*?{[");
        Values all;
        std::error_code ec;
        if (magic == std::string::npos) {
            if (fs::exists(place(pattern, base), ec)) all.push_back(of_text(pattern));
            return all;
        }
        const size_t cut = pattern.find_last_of('/', magic);
        const std::string fixed = cut == std::string::npos ? "" : pattern.substr(0, cut + 1);
        const fs::path root = place(fixed, base);
        std::optional<std::regex> is;
        try {
            is.emplace(pattern_of(pattern.substr(fixed.size())));
        } catch (const std::regex_error&) {
            return std::nullopt;
        }
        const long deepest = pattern.find("**") != std::string::npos ? 12 : std::count(pattern.begin() + static_cast<long>(fixed.size()), pattern.end(), '/');
        size_t seen = 0;
        Words found;
        for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (++seen > 20000) return std::nullopt;
            const std::string name = it->path().filename().string();
            if (it->is_directory(ec) && (it.depth() >= deepest || name[0] == '.' || name == "node_modules")) it.disable_recursion_pending();
            if (name[0] == '.') continue;
            const std::string path = it->path().lexically_relative(root).string();
            if (path.size() < 1000 && std::regex_match(path, *is)) found.push_back(fixed + path);
        }
        std::sort(found.begin(), found.end());
        for (const auto& f : found) all.push_back(of_text(f));
        return all;
    }

    // ---- ENV

    Value variable(const std::string& name) const {
        if (name.find('\1') != std::string::npos) return {};
        if (const auto is = environment_.is.find(name); is != environment_.is.end()) return of_text(is->second);
        if (environment_.empty || environment_.without.count(name)) return kNil;
        const auto is = outside_.variable(name);
        return is ? of_text(*is) : kNil;
    }
    void set_variable(const Value& key, const Value& value) {
        if (!known(key)) return;
        const std::string& name = key.is;
        const std::string is = text_of(value);
        const auto before = outside_.variable(name);
        environment_.is.erase(name), environment_.from.erase(name), environment_.without.erase(name);
        if (value.kind == Value::nil) {
            environment_.without.insert(name), environment_.from[name] = file_;
        } else if (!before || *before != is) {
            if (value.kind == Value::unknown && (name == "TZ" || name == "LC_ALL")) return;  // most likely what it was before
            environment_.is[name] = is, environment_.from[name] = file_;
        }
    }
    void set_variables(const Value& all) {
        if (all.kind != Value::hash) return;
        for (const auto& [key, value] : Pairs(all.box->pairs)) set_variable(key, value);
    }
    Value all_variables() const {
        Value all = of_hash({});
        for (const auto& [name, is] : environment_.is) all.box->pairs.emplace_back(of_text(name), of_text(is));
        for (const auto& name : environment_.without) all.box->pairs.emplace_back(of_text(name), kNil);
        all.box->environment = !environment_.empty;
        for (const std::string name : {"TZ", "LC_ALL"})
            if (const Value is = variable(name); is.kind == Value::text && !find(all, of_text(name))) put(all, of_text(name), is);
        return all;
    }

    // ---- starting a command

    void start(const std::string& text, const std::string& folder, const Value& more = kNil, bool only = false) {
        if (tasks_.size() > kMostTasks || trimmed(text).empty() || text == kUnknown) return;
        // system "export LANG=C" is over before anything else starts.
        static const std::regex nothing(R"re((?:\s*export\s+[\w=.@:/"'-]+\s*;?)+)re");
        if (text.size() < 500 && std::regex_match(text, nothing)) return;
        Task task;
        task.text = text, task.folder = folder, task.file = file_ == "-e" ? "" : file_;
        if (!only) {
            for (const auto& [name, is] : environment_.is) task.variables[name] = is, task.from[name] = environment_.from.at(name) == "-e" ? "" : environment_.from.at(name);
            task.without = environment_.without;
        }
        if (more.kind == Value::hash)
            for (const auto& [key, value] : more.box->pairs) {
                if (!known(key) || key.kind != Value::text || key.is.empty()) continue;
                const auto outside = outside_.variable(key.is);
                task.variables.erase(key.is), task.without.erase(key.is);
                if (value.kind == Value::nil) task.without.insert(key.is);
                else if (value.kind == Value::unknown && (key.is == "TZ" || key.is == "LC_ALL")) continue;
                else if (!outside || *outside != text_of(value)) task.variables[key.is] = text_of(value), task.from[key.is] = task.file;
            }
        for (const std::string name : {"TZ", "LC_ALL"})
            if ((only || environment_.empty) && !(more.kind == Value::hash && find(more, of_text(name))) && !(!only && environment_.is.count(name))) task.without.insert(name);
        tasks_.push_back(std::move(task));
    }
    // system, spawn, exec and what else has the same arguments. Gives the text of the command.
    std::string start(Given given) {
        Value more = kNil;
        if (!given.plain.empty() && given.plain[0].kind == Value::hash) more = given.plain[0], given.plain.erase(given.plain.begin());
        if (given.plain.size() == 1 && given.plain[0].kind == Value::list && given.plain[0].box->items.size() > 2) {  // IO.popen(["make", "test"])
            given.plain = given.plain[0].box->items;
            if (given.plain[0].kind == Value::hash) more = given.plain[0], given.plain.erase(given.plain.begin());
        }
        for (size_t i = 0; i < given.plain.size(); ++i)
            if (given.plain[i].kind == Value::hash) {
                given.named.insert(given.named.end(), given.plain[i].box->pairs.begin(), given.plain[i].box->pairs.end());
                given.plain.resize(i);
            }
        if (given.plain.empty()) {  // { "A" => "b" } without the braces
            return "";
        }
        const Value* folder = given.option("chdir");
        const Value* only = given.option("unsetenv_others");
        std::string text;
        Value first = given.plain[0];
        const bool words = given.plain.size() > 1 || first.kind == Value::list;
        if (first.kind == Value::list) {
            if (first.box->items.empty()) return "";
            if (first.box->items.size() == 2 && given.plain.size() == 1 && first.box->items[0].is.find(' ') == std::string::npos) given.plain = first.box->items;
            first = first.box->items[0], given.plain[0] = first;
        }
        if (words) {
            Words all;
            for (const auto& v : given.plain) all.push_back(text_of(v));
            text = in_quotes(all);
        } else text = text_of(first);
        start(text, folder ? place(text_of(*folder)) : at_, more, only && answer(*only).value_or(false));
        return text;
    }
    Value printed(const std::string& text) const {
        if (text.size() > 2000 || text.find('\1') != std::string::npos || at_.find('\1') != std::string::npos) return {};
        const std::string out = outside_.output(text, at_);
        return out.find_first_of(std::string("\1\2\3\4")) == std::string::npos ? of_text(out) : Value();
    }

    // ---- values

    void step() {
        if (++steps_ > kMostSteps + 200000) throw TooLong();
    }
    struct Deeper {
        explicit Deeper(int& depth) : depth_(depth) {
            if (++depth_ > 160) {
                --depth_;
                throw TooLong();
            }
        }
        ~Deeper() { --depth_; }
        int& depth_;
    };

    static Value* find_name(const FramePtr& frame, const std::string& name) {
        for (Frame* f = frame.get(); f; f = f->outer.get())
            if (const auto is = f->names.find(name); is != f->names.end()) return &is->second;
        return nullptr;
    }
    std::map<std::string, Value>& holder(const FramePtr& f, const std::string& name) {
        if (name[0] == '$') return globals_;
        if (starts_with(name, "@@")) return f->nesting.empty() ? object_.box->names : f->nesting.back().box->names;
        if (name[0] == '@' && f->self.box) return f->self.box->names;
        return f->names;
    }
    Value get(const FramePtr& f, const std::string& name) {
        if (name == "__FILE__") return of_text(file_);
        if (name == "$0" || name == "$PROGRAM_NAME") return of_text(start_.rake ? "rake" : start_.file.empty() ? "-e" : start_.file);
        if (name == "$:" || name == "$LOAD_PATH") return load_path_;
        if (name == "$~") return last_match_;
        if (name == "$!") return raised_;
        if (name[0] == '$' && name[1] >= '1' && name[1] <= '9') return last_match_.kind == Value::list ? item(last_match_, name[1] - '0') : last_match_;
        if (name[0] == '$' || name[0] == '@') {
            if (starts_with(name, "@@"))
                for (auto box = f->nesting.empty() ? nullptr : f->nesting.back().box; box; box = box->above)
                    if (box->names.count(name)) return box->names[name];
            const auto& all = holder(f, name);
            const auto is = all.find(name);
            return is != all.end() ? is->second : name[0] == '$' ? Value() : kNil;
        }
        if (const Value* is = find_name(f, name)) return *is;
        return kNil;
    }
    void set(const FramePtr& f, const std::string& name, const Value& value) {
        if (name[0] != '$' && name[0] != '@')
            if (Value* there = find_name(f, name)) {
                *there = value;
                return;
            }
        holder(f, name)[name] = value;
    }
    static Value item(const Value& list, long long i) {
        const auto& all = list.box->items;
        if (i < 0) i += static_cast<long long>(all.size());
        return i >= 0 && i < static_cast<long long>(all.size()) ? all[static_cast<size_t>(i)] : kNil;
    }

    // a = 1, a.b = 1, a[0] = 1, and "a, (b, *c) = ..."
    void assign(const Node* to, const Value& value, const FramePtr& f) {
        if (to->kind == Node::variable) return set(f, to->is, value);
        if (to->kind == Node::constant) {
            Value v = value;
            if (v.kind == Value::type && v.is.empty()) v.is = to->is;
            const Value in = to->kids.empty() ? f->nesting.empty() ? object_ : f->nesting.back() : eval(to->kids[0], f);
            if (in.box) in.box->names[to->is] = v;
            return;
        }
        if (to->kind == Node::splat) return to->kids.empty() ? void() : assign(to->kids[0], value, f);
        if (to->kind == Node::many) {
            const Values all = value.kind == Value::list ? value.box->items : Values{value};
            const bool lost = value.kind == Value::unknown || value.kind == Value::foreign;
            const size_t n = to->kids.size();
            const auto star = std::find_if(to->kids.begin(), to->kids.end(), [](const Node* k) { return k->kind == Node::splat; });
            const size_t before = static_cast<size_t>(star - to->kids.begin()), after = star == to->kids.end() ? 0 : n - before - 1;
            for (size_t i = 0; i < n; ++i) {
                Value one;
                if (lost) one = Value();
                else if (i < before) one = i < all.size() ? all[i] : kNil;
                else if (i == before) one = of_list(all.size() > before + after ? Values(all.begin() + static_cast<long>(before), all.end() - static_cast<long>(after)) : Values());
                else one = all.size() >= n - i ? all[all.size() - (n - i)] : kNil;
                assign(to->kids[i], one, f);
            }
            return;
        }
        if (to->kind == Node::call) {
            const Value of = to->kids[0]->kind == Node::none ? f->self : eval(to->kids[0], f);
            Given given = arguments(to, f);
            given.plain.push_back(value);
            call(of, to->is == "[]" ? "[]=" : to->is + "=", given, f, to);
        }
    }

    Given arguments(const Node* call, const FramePtr& f, size_t from = 1) {
        Given all;
        for (size_t i = from; i < call->kids.size(); ++i) {
            const Node* a = call->kids[i];
            if (a->kind == Node::splat) {
                const Value v = a->is == "..." || a->is == "*" ? get(f, a->is) : eval(a->kids[0], f);
                if (v.kind == Value::list) all.plain.insert(all.plain.end(), v.box->items.begin(), v.box->items.end());
                else if (v.kind == Value::hash) for (const auto& [k, x] : v.box->pairs) all.plain.push_back(of_list({k, x}));
                else if (v.kind != Value::nil) all.plain.push_back(v);
                if (a->is == "...") {
                    if (const Value named = get(f, "**..."); named.kind == Value::hash) all.named = named.box->pairs;
                    all.block = get(f, "&...");
                }
            } else if (a->kind == Node::pair) {
                Value key = eval(a->kids[0], f);
                const Node* v = a->kids[1];
                all.named.emplace_back(key, v->kind == Node::none ? named_value(v->is, f) : eval(v, f));
            } else if (a->kind == Node::double_splat) {
                const Value v = a->is == "**" ? get(f, "**") : eval(a->kids[0], f);
                if (v.kind == Value::hash) for (const auto& [k, x] : v.box->pairs) {
                    all.named.erase(std::remove_if(all.named.begin(), all.named.end(), [&, key = k](const auto& p) { return same(p.first, key); }), all.named.end());
                    all.named.emplace_back(k, x);
                }
            } else if (a->kind == Node::pass) all.block = a->is == "&" ? get(f, "&") : eval(a->kids[0], f);
            else all.plain.push_back(eval(a, f));
        }
        if (call->block) all.block = code_of(call->block, f);
        return all;
    }
    Value named_value(const std::string& name, const FramePtr& f) {
        if (const Value* is = find_name(f, name)) return *is;
        return call(f->self, name, {}, f, nullptr, true);
    }
    Value code_of(const Node* node, const FramePtr& f, bool lambda = false) {
        Value v = boxed(Value::code);
        v.box->node = node, v.box->around = f, v.box->place = file_, v.box->lambda = lambda;
        return v;
    }

    void bind(const Node* parameters, const FramePtr& f, const Given& given, bool strict) {
        Values all = given.plain;
        Pairs named = given.named;
        size_t plain = 0;
        bool keys = false, star = false;
        for (const Node* p : parameters->kids) {
            if (p->more.empty() || p->more == "(" || p->more == "=") ++plain;
            else if (p->more == ":" || p->more == "**") keys = true;
            else if (p->more == "*") star = true;
        }
        if (!keys && !named.empty() && !(star && !parameters->kids.empty() && parameters->kids.back()->is == "...")) all.push_back(of_hash(std::exchange(named, {})));
        if (!strict && all.size() == 1 && all[0].kind == Value::list && (plain > 1 || (plain == 1 && star))) all = Values(all[0].box->items);
        const bool lost = !strict && all.size() == 1 && plain > 1 && all[0].kind == Value::unknown;
        // What stands behind a "*" comes from the end.
        size_t required = 0, i = 0, behind = 0;
        for (const Node* p : parameters->kids) {
            if (p->more == "*") behind = 0;
            if (p->more.empty() || p->more == "(") ++required, ++behind;
        }
        if (!star) behind = 0;
        size_t spare = all.size() > required ? all.size() - required : 0;
        std::set<std::string> taken;
        for (const Node* p : parameters->kids) {
            if (p->more.empty() || p->more == "(") {
                const Value v = lost ? Value() : i < all.size() ? all[i] : kNil;
                ++i;
                if (p->more == "(") bind(p->kids[0], f, {{v}, {}, kNil}, false);
                else f->names[p->is] = v;
            } else if (p->more == "=") {
                if (spare > 0 && i < all.size()) f->names[p->is] = all[i++], --spare;
                else f->names[p->is] = eval(p->kids[0], f);
            } else if (p->more == "*") {
                const size_t end = std::max(i, all.size() - std::min(all.size(), behind));
                f->names[p->is.empty() ? "*" : p->is] = of_list(i < end ? Values(all.begin() + static_cast<long>(i), all.begin() + static_cast<long>(end)) : Values());
                i = end;
                if (p->is == "...") f->names["**..."] = of_hash(std::exchange(named, {})), f->names["&..."] = given.block;
            } else if (p->more == ":") {
                const auto is = std::find_if(named.begin(), named.end(), [&](const auto& n) { return n.first.kind == Value::symbol && n.first.is == p->is; });
                if (is != named.end()) f->names[p->is] = is->second, named.erase(is);
                else f->names[p->is] = p->kids.empty() ? Value() : eval(p->kids[0], f);
            } else if (p->more == "**") f->names[p->is.empty() ? "**" : p->is] = of_hash(std::exchange(named, {}));
            else if (p->more == "&") f->names[p->is.empty() ? "&" : p->is] = given.block;
        }
    }

    Value run(const Method& m, const std::string& name, const Value& self, const Given& given) {
        const Deeper deeper(depth_);
        const FramePtr f = new_frame();
        f->self = self, f->method = m, f->name = name, f->given = given.plain, f->named = given.named, f->block = given.block;
        const bool block = m.node->kind == Node::code;
        if (block) f->outer = m.around;
        if (m.around) f->nesting = m.around->nesting;
        const std::string before = std::exchange(file_, m.place);
        Value out;
        try {
            bind(m.node->kids[0], f, given, true);
            out = eval(m.node->kids[1], f);
        } catch (Returned& r) {
            file_ = before;
            if (r.home != f.get()) throw;
            return std::move(r.value);
        } catch (NextBlock& n) {
            file_ = before;
            if (!block) throw;
            return std::move(n.value);
        } catch (...) {
            file_ = before;
            throw;
        }
        file_ = before;
        return out;
    }
    Value yield_to(const Value& code, const Given& given, const Value* self = nullptr) {
        if (code.kind == Value::symbol) {
            Given rest{Values(given.plain.begin() + (given.plain.empty() ? 0 : 1), given.plain.end()), given.named, given.block};
            return given.plain.empty() ? Value() : call(given.plain[0], code.is, rest, nullptr, nullptr);
        }
        if (code.kind == Value::method) return call(code.box->items[0], code.is, given, nullptr, nullptr, true);
        if (code.kind == Value::hash) return index(code, given.at(0));
        if (code.kind != Value::code) return {};
        const Deeper deeper(depth_);
        const FramePtr f = new_frame();
        const FramePtr& around = code.box->around;
        f->outer = around, f->self = self ? *self : around->self, f->nesting = around->nesting, f->block = around->block, f->method = around->method, f->name = around->name, f->given = around->given, f->named = around->named, f->code = code.box.get();
        if (!code.box->lambda) f->home = around->home;
        if (self && self->kind == Value::type) f->nesting.push_back(*self);
        const std::string before = std::exchange(file_, code.box->place);
        const auto keep = code.box;
        Value out;
        try {
            const Node* parameters = keep->node->kids[0];
            bind(parameters, f, given, keep->lambda);
            if (parameters->kids.empty()) f->names["_1"] = f->names["it"] = given.at(0), f->names["_2"] = given.at(1);
            out = eval(keep->node->kids[1], f);
        } catch (NextBlock& n) {
            out = std::move(n.value);
        } catch (Returned& r) {
            file_ = before;
            if (!keep->lambda || r.home != f.get()) throw;
            return std::move(r.value);
        } catch (...) {
            file_ = before;
            throw;
        }
        file_ = before;
        return out;
    }
    Value yield_to(const Value& code, std::initializer_list<Value> plain) { return yield_to(code, Given{Values(plain), {}, kNil}); }

    // ---- classes

    static const Method* method_in(const std::shared_ptr<Box>& box, const std::string& name, int depth = 0) {
        if (!box || depth > 40) return nullptr;
        if (const auto m = box->methods.find(name); m != box->methods.end()) return &m->second;
        for (auto it = box->with.rbegin(); it != box->with.rend(); ++it)
            if (const Method* m = method_in(*it, name, depth + 1)) return m;
        return method_in(box->above, name, depth + 1);
    }
    const Method* method_of(const Value& self, const std::string& name) const {
        if (self.box && (self.kind == Value::object || self.kind == Value::type)) {
            for (auto box = self.box; box; box = self.kind == Value::type ? box->above : nullptr) {
                if (const auto m = box->own.find(name); m != box->own.end()) return &m->second;
                for (auto it = box->own_with.rbegin(); it != box->own_with.rend(); ++it)
                    if (const Method* m = method_in(*it, name)) return m;
            }
            if (self.kind == Value::object)
                if (const Method* m = method_in(self.box->type.box, name)) return m;
        } else {
            static const std::map<Value::Kind, const char*> names = {{Value::text, "String"}, {Value::list, "Array"}, {Value::hash, "Hash"}, {Value::symbol, "Symbol"}, {Value::number, "Integer"}, {Value::nil, "NilClass"}};
            if (const auto n = names.find(self.kind); n != names.end())
                if (const auto type = object_.box->names.find(n->second); type != object_.box->names.end())
                    if (const Method* m = method_in(type->second.box, name)) return m;
        }
        return method_in(object_.box, name);
    }
    static bool field_in(const std::shared_ptr<Box>& box, const std::string& name) {
        for (auto b = box; b; b = b->above) {
            if (b->fields.count(name)) return true;
            for (const auto& w : b->with)
                if (w->fields.count(name)) return true;
        }
        return false;
    }
    Value constant(const Node* node, const FramePtr& f) {
        if (!node->kids.empty()) {
            const Value in = eval(node->kids[0], f);
            if (in.kind == Value::type)
                for (auto box = in.box; box; box = box->above)
                    if (const auto is = box->names.find(node->is); is != box->names.end()) return is->second;
            if (in.kind == Value::foreign || in.kind == Value::type) return builtin_constant(in.is + "::" + node->is);
            return {};
        }
        for (auto it = f->nesting.rbegin(); it != f->nesting.rend(); ++it)
            for (auto box = it->box; box; box = box->above) {
                if (const auto is = box->names.find(node->is); is != box->names.end()) return is->second;
                for (const auto& w : box->with)
                    if (const auto is = w->names.find(node->is); is != w->names.end()) return is->second;
            }
        if (const auto is = object_.box->names.find(node->is); is != object_.box->names.end()) return is->second;
        return builtin_constant(node->is);
    }
    Value builtin_constant(const std::string& name) const {
        if (name == "ARGV") return argv_;
        if (name == "RUBY_VERSION") return of_text("3.3.0");
        if (name == "RUBY_PLATFORM") return of_text("x86_64-linux");
        if (name == "RUBY_ENGINE") return of_text("ruby");
        if (name == "File::SEPARATOR" || name == "File::Separator") return of_text("/");
        if (name == "File::PATH_SEPARATOR") return of_text(":");
        if (name == "File::NULL") return of_text("/dev/null");
        return Value(Value::foreign, name);
    }

    Value new_object(const Value& type, const Given& given) {
        Value v = boxed(Value::object, type.is);
        v.box->type = type;
        if (const Method* m = method_in(type.box, "initialize")) {
            run(Method(*m), "initialize", v, given);
            return v;
        }
        for (auto box = type.box; box; box = box->above)
            if (!box->order.empty()) {
                for (size_t i = 0; i < box->order.size(); ++i) {
                    const Value* named = given.option(box->order[i]);
                    v.box->names["@" + box->order[i]] = named ? *named : given.at(i);
                }
                break;
            }
        if (!given.plain.empty()) v.box->names["@message"] = given.plain[0];
        return v;
    }

    // ---- everything else that a piece can be

    Value eval(const Node* n, const FramePtr& f) {
        step();
        switch (n->kind) {
            case Node::none:
            case Node::nil: return kNil;
            case Node::yes: return of_answer(true);
            case Node::no: return of_answer(false);
            case Node::self: return f->self;
            case Node::number: return n->is.find('.') != std::string::npos ? Value() : of_number(std::strtoll(n->is.c_str(), nullptr, 0));
            case Node::text: return of_text(n->is);
            case Node::symbol: return of_symbol(n->is);
            case Node::filled: return filled_text(n, f);
            case Node::variable: return get(f, n->is);
            case Node::constant: return constant(n, f);
            case Node::list: return of_list(arguments_of_list(n, f));
            case Node::hash: {
                Value all = of_hash({});
                for (const auto& [k, v] : arguments(n, f, 0).named) put(all, k, v);
                return all;
            }
            case Node::range: {
                const Value a = eval(n->kids[0], f), b = eval(n->kids[1], f);
                if (a.kind == Value::number && b.kind == Value::number && b.n - a.n < 1000) {
                    Values all;
                    for (long long i = a.n; i < b.n + (n->is == "..." ? 0 : 1); ++i) all.push_back(of_number(i));
                    return of_list(std::move(all));
                }
                return {};
            }
            case Node::assign: return assigned(n, f);
            case Node::negated: {
                const auto is = answer(eval(n->kids[0], f));
                return is ? of_answer(!*is) : of_answer(!pick(n));
            }
            case Node::both: {
                const Value a = eval(n->kids[0], f);
                return truth(a, n) ? eval(n->kids[1], f) : answer(a) ? a : of_answer(false);
            }
            case Node::either: {
                const Value a = eval(n->kids[0], f);
                return truth(a, n) ? a : eval(n->kids[1], f);
            }
            case Node::defined: {
                const Node* what = n->kids[0];
                if (what->kind == Node::constant) return object_.box->names.count(what->is) || builtin(what) ? of_text("constant") : kNil;
                if (what->kind == Node::variable) return get(f, what->is).kind == Value::nil ? kNil : of_text("expression");
                return {};
            }
            case Node::body: {
                Value last = kNil;
                for (const Node* kid : n->kids) last = eval(kid, f);
                return last;
            }
            case Node::when: return truth(eval(n->kids[0], f), n) ? eval(n->kids[1], f) : eval(n->kids[2], f);
            case Node::loop: return loop(n, f);
            case Node::each: {
                const Value source = eval(n->kids[1], f);
                ++f->loops;
                try {
                    for (const auto& one : items_of(source).value_or(Values{Value()})) {
                        assign(n->kids[0], one, f);
                        try {
                            eval(n->kids[2], f);
                        } catch (const NextTurn&) {
                        }
                    }
                } catch (const LoopLeft&) {
                } catch (...) {
                    --f->loops;
                    throw;
                }
                --f->loops;
                return source;
            }
            case Node::choose: return choice(n, f);
            case Node::attempt: return attempt(n, f);
            case Node::define: {
                const Method m{n, f, file_, nullptr};
                Box* to = n->kids.size() > 2 ? eval(n->kids[2], f).box.get() : nullptr;
                if (n->kids.size() > 2) {
                    if (to) to->own[n->is] = m;
                } else if (f->self.kind == Value::type) {
                    if (!f->own) f->self.box->methods[n->is] = m;
                    if (f->own || f->functions) f->self.box->own[n->is] = m;
                } else if (!f->nesting.empty()) f->nesting.back().box->methods[n->is] = m;
                else object_.box->methods[n->is] = m;
                return of_symbol(n->is);
            }
            case Node::type: return class_here(n, f);
            case Node::own: {
                const bool own = std::exchange(f->own, true);
                eval(n->kids[0], f);
                f->own = own;
                return kNil;
            }
            case Node::give: throw Returned{f->home, one_of_many(n, f)};
            case Node::next:
                if (f->loops > 0) throw NextTurn();
                throw NextBlock{one_of_many(n, f)};
            case Node::stop:
                if (f->loops > 0) throw LoopLeft();
                throw BlockLeft{f->code, one_of_many(n, f)};
            case Node::again: throw Again();
            case Node::yield: return yield_to(f->block, arguments(n, f, 0));
            case Node::super: {
                Given given = n->more == "(" ? arguments(n, f, 0) : Given{f->given, f->named, f->block};
                if (n->block) given.block = code_of(n->block, f);
                const auto next = above(f);
                return next ? run(*next, f->name, f->self, given) : kNil;
            }
            case Node::at_end: at_the_end_.push_back(code_of(new_code(n->kids[0]), f)); return kNil;
            case Node::call: return called(n, f);
            default: return {};
        }
    }
    static bool builtin(const Node* n) { return one_of(n->is, {"ENV", "ARGV", "File", "Dir", "Open3", "Rake", "FileUtils", "Kernel", "Process"}); }
    const Node* new_code(const Node* body) {
        own_nodes_.emplace_back();
        Node& none = own_nodes_.back();
        none.kind = Node::parameters;
        own_nodes_.emplace_back();
        Node& code = own_nodes_.back();
        code.kind = Node::code, code.kids = {&none, body};
        return &code;
    }
    Value one_of_many(const Node* n, const FramePtr& f) {
        if (n->kids.empty()) return kNil;
        const Values all = arguments_of_list(n, f);
        return all.size() == 1 ? all[0] : of_list(all);
    }
    Values arguments_of_list(const Node* n, const FramePtr& f) {
        Given given = arguments(n, f, 0);
        if (!given.named.empty()) given.plain.push_back(of_hash(std::move(given.named)));
        return std::move(given.plain);
    }
    // The method that `super` means
    std::optional<Method> above(const FramePtr& f) const {
        const Value& self = f->self;
        bool past = false;
        std::optional<Method> found;
        const std::function<void(const std::shared_ptr<Box>&, bool)> look = [&](const std::shared_ptr<Box>& box, bool own) {
            if (!box || found) return;
            const auto& all = own ? box->own : box->methods;
            if (const auto m = all.find(f->name); m != all.end()) {
                if (past) found = m->second;
                else if (m->second.node == f->method.node) past = true;
            }
            for (auto it = (own ? box->own_with : box->with).rbegin(); it != (own ? box->own_with : box->with).rend(); ++it) look(*it, false);
            look(box->above, own);
        };
        if (self.kind == Value::type) look(self.box, true);
        else if (self.kind == Value::object) look(self.box->type.box, false);
        return found;
    }

    Value filled_text(const Node* n, const FramePtr& f) {
        std::string text;
        for (const Node* kid : n->kids) text += text_of(eval(kid, f));
        if (n->is == "`") {
            Given given;
            given.plain = {of_text(text)};
            start(given);
            return printed(text);
        }
        if (n->is == ":") return of_symbol(text);
        if (n->is == "/") {
            Value v(Value::regex, text);
            v.n = n->more.find('i') != std::string::npos;
            return v;
        }
        return of_text(text);
    }
    Value assigned(const Node* n, const FramePtr& f) {
        const Node* to = n->kids[0];
        if (n->is.empty()) {
            const Value v = eval(n->kids[1], f);
            assign(to, v, f);
            return v;
        }
        const Value before = to->kind == Node::constant && !object_.box->names.count(to->is) && f->nesting.empty() ? kNil : eval(to, f);
        if (n->is == "||" && truth(before, n)) return before;
        if (n->is == "&&" && !truth(before, n)) return before;
        Value v = eval(n->kids[1], f);
        if (n->is != "||" && n->is != "&&") {
            Given given;
            given.plain = {v};
            v = call(n->is == "<<" ? before : copy(before), n->is, given, f, n);
        }
        assign(to, v, f);
        return v;
    }
    Value loop(const Node* n, const FramePtr& f) {
        ++f->loops;
        long turns = 0;
        try {
            for (bool first = n->more == "do";; first = false) {
                if (!first) {
                    const auto is = answer(eval(n->kids[0], f));
                    // Once is enough if nobody knows for how long.
                    if (is ? *is == (n->is == "until") : turns > 0 || !pick(n)) break;
                }
                if (++turns > 2000) break;
                try {
                    eval(n->kids[1], f);
                } catch (const NextTurn&) {
                }
            }
        } catch (const LoopLeft&) {
        } catch (...) {
            --f->loops;
            throw;
        }
        --f->loops;
        return kNil;
    }
    Value choice(const Node* n, const FramePtr& f) {
        const bool plain = n->kids[0]->kind == Node::none;
        const Value v = plain ? Value() : eval(n->kids[0], f);
        for (size_t i = 1; i + 1 < n->kids.size(); ++i) {
            const Node* arm = n->kids[i];
            if (arm->kind == Node::fits) {
                const auto is = matches(arm->kids[0], v, f);
                const bool fine = is.has_value() ? is.value() : pick(arm);
                if (fine && truth(eval(arm->kids[1], f), arm->kids[1])) return eval(arm->kids[2], f);
                continue;
            }
            for (size_t k = 0; k + 1 < arm->kids.size(); ++k) {
                const Node* one = arm->kids[k];
                Values all = one->kind == Node::splat ? items_of(eval(one->kids[0], f)).value_or(Values{Value()}) : Values{eval(one, f)};
                for (const auto& w : all) {
                    const auto is = plain ? answer(w) : fits(w, v);
                    if (is.has_value() ? is.value() : pick(one)) return eval(arm->kids.back(), f);
                }
            }
        }
        return eval(n->kids.back(), f);
    }
    // when w
    std::optional<bool> fits(const Value& w, const Value& v) {
        if (w.kind == Value::unknown || v.kind == Value::unknown || v.kind == Value::foreign) return std::nullopt;
        if (w.kind == Value::regex) return v.kind == Value::text || v.kind == Value::symbol ? answer(match(w, v.is)) : std::optional<bool>(false);
        if (w.kind == Value::code) return answer(yield_to(w, {v}));
        if (w.kind == Value::list && v.kind == Value::number) return std::any_of(w.box->items.begin(), w.box->items.end(), [&](const Value& x) { return same(x, v); });
        if (w.kind == Value::foreign || w.kind == Value::type) return is_a(v, w);
        if (!known(w) || !known(v)) return w.kind == v.kind ? std::nullopt : std::optional<bool>(false);
        return same(w, v);
    }
    static std::optional<bool> is_a(const Value& v, const Value& type) {
        if (v.kind == Value::object) {
            for (auto box = v.box->type.box; box; box = box->above)
                if (box == type.box || std::find(box->with.begin(), box->with.end(), type.box) != box->with.end()) return true;
            return v.is == type.is || type.is == "Object";
        }
        static const std::map<Value::Kind, std::vector<std::string>> names = {{Value::text, {"String"}}, {Value::list, {"Array", "Enumerable"}}, {Value::hash, {"Hash", "Enumerable"}}, {Value::symbol, {"Symbol"}}, {Value::number, {"Integer", "Numeric"}}, {Value::nil, {"NilClass"}}, {Value::code, {"Proc"}}, {Value::regex, {"Regexp"}}, {Value::boolean, {v.n ? "TrueClass" : "FalseClass"}}};
        const auto is = names.find(v.kind);
        if (is == names.end()) return std::nullopt;
        if (v.kind == Value::text && v.n == 1) return type.is == "Pathname";
        if (v.kind == Value::boolean) return type.is == (v.n ? "TrueClass" : "FalseClass");
        return std::find(is->second.begin(), is->second.end(), type.is) != is->second.end();
    }
    std::optional<bool> matches(const Node* p, const Value& v, const FramePtr& f) {
        if (p->kind == Node::variable && p->is[0] != '@' && p->is[0] != '$') return set(f, p->is, v), true;
        if (p->kind == Node::pair && p->more == "=>") {
            const auto is = matches(p->kids[0], v, f);
            if (!is || *is) assign(p->kids[1], v, f);
            return is;
        }
        if (p->kind == Node::call && p->is == "|") {
            const auto a = matches(p->kids[0], v, f);
            return a && *a ? a : matches(p->kids[1], v, f);
        }
        if (v.kind == Value::unknown || v.kind == Value::foreign) return std::nullopt;
        if (p->kind == Node::hash) {
            if (v.kind != Value::hash) return false;
            for (const Node* kid : p->kids) {
                if (kid->kind != Node::pair) continue;
                const Value* there = find(v, eval(kid->kids[0], f));
                if (!there) return false;
                if (kid->kids[1]->kind == Node::none) set(f, kid->kids[1]->is, *there);
                else if (const auto is = matches(kid->kids[1], *there, f); !is || !*is) return is;
            }
            return true;
        }
        if (p->kind == Node::list) {
            if (v.kind != Value::list) return false;
            const bool star = std::any_of(p->kids.begin(), p->kids.end(), [](const Node* k) { return k->kind == Node::splat; });
            if (star ? v.box->items.size() + 1 < p->kids.size() : v.box->items.size() != p->kids.size()) return false;
            size_t i = 0;
            for (const Node* kid : p->kids) {
                if (kid->kind == Node::splat) {
                    const size_t n = v.box->items.size() + 1 - p->kids.size();
                    if (!kid->kids.empty()) assign(kid->kids[0], of_list(Values(v.box->items.begin() + static_cast<long>(i), v.box->items.begin() + static_cast<long>(i + n))), f);
                    i += n;
                } else if (const auto is = matches(kid, v.box->items[i++], f); !is || !*is) return is;
            }
            return true;
        }
        return fits(eval(p, f), v);
    }

    static bool catches(const Value& type, const Raised& what) {
        static const std::map<std::string, std::string> above = {{"LoadError", "ScriptError"}, {"NotImplementedError", "ScriptError"}, {"ScriptError", "Exception"}, {"StandardError", "Exception"}, {"Interrupt", "SignalException"}, {"SignalException", "Exception"}, {"SystemExit", "Exception"}, {"Exception", ""},
                                                                 {"KeyError", "IndexError"}, {"NoMethodError", "NameError"}, {"FrozenError", "RuntimeError"}};
        if (type.kind == Value::list) return std::any_of(type.box->items.begin(), type.box->items.end(), [&](const Value& t) { return catches(t, what); });
        if (what.value.kind == Value::object)
            for (auto box = what.value.box->type.box; box; box = box->above)
                if (type.box && box == type.box) return true;
        if (type.kind == Value::type) return false;
        for (std::string name = what.type; !name.empty();) {
            if (name == type.is) return true;
            const auto next = above.find(name);
            name = next == above.end() ? "StandardError" : next->second;
        }
        return false;
    }
    Value attempt(const Node* n, const FramePtr& f) {
        const size_t last = n->kids.size() - 1;
        const Node* finally = n->kids[last];
        const bool guards = n->kids[1]->kind == Node::handler;
        const auto finish = [&] {
            if (finally->kind != Node::none) eval(finally, f);
        };
        Value out;
        for (int turn = 0;; ++turn) {
            const int before = guards_;
            const int loops = f->loops, depth = depth_;
            try {
                try {
                    guards_ += guards;
                    out = eval(n->kids[0], f);
                    guards_ = before;
                    if (n->kids[last - 1]->kind != Node::none) out = eval(n->kids[last - 1], f);
                } catch (const Raised& what) {
                    guards_ = before, f->loops = loops, depth_ = depth;
                    const Node* handler = nullptr;
                    for (size_t i = 1; i + 1 < last && !handler; ++i) {
                        const Value types = eval(n->kids[i]->kids[0], f);
                        if (types.box->items.empty() ? catches(Value(Value::foreign, "StandardError"), what) : catches(types, what)) handler = n->kids[i];
                    }
                    if (!handler) throw;
                    Value error = what.value;
                    if (error.kind != Value::object) error = boxed(Value::object, what.type), error.box->names["@message"] = of_text(what.message);
                    raised_ = error;
                    if (handler->kids[1]->kind != Node::none) assign(handler->kids[1], error, f);
                    out = eval(handler->kids[2], f);
                }
            } catch (const Again&) {
                guards_ = before;
                if (turn < 5) continue;
            } catch (const TooLong&) {
                throw;
            } catch (...) {
                guards_ = before;
                finish();
                throw;
            }
            break;
        }
        finish();
        return out;
    }
    Value class_here(const Node* n, const FramePtr& f) {
        const Node* path = n->kids[0];
        const Value in = path->kids.empty() ? f->nesting.empty() ? object_ : f->nesting.back() : eval(path->kids[0], f);
        Value above = eval(n->kids[1], f);
        Value type;
        auto& names = in.box ? in.box->names : object_.box->names;
        if (const auto there = names.find(path->is); there != names.end() && there->second.kind == Value::type) type = there->second;
        else {
            type = boxed(Value::type, in.kind == Value::type && in.box != object_.box ? in.is + "::" + path->is : path->is);
            names[path->is] = type;
        }
        if (above.kind == Value::type) type.box->above = above.box;
        else if (above.kind == Value::foreign) type.box->called = above.is;
        if (above.kind == Value::type && above.box->called.size() && type.box->called.empty()) type.box->called = above.box->called;
        const FramePtr inside = new_frame();
        inside->self = type, inside->nesting = f->nesting;
        inside->nesting.push_back(type);
        eval(n->kids[2], inside);
        return kNil;
    }

    // What a loop goes through. Nothing if that cannot be told.
    static std::optional<Values> items_of(const Value& v) {
        if (v.kind == Value::list) return v.box->items;
        if (v.kind == Value::nil) return Values();
        if (v.kind == Value::hash) {
            Values all;
            for (const auto& [k, x] : v.box->pairs) all.push_back(of_list({k, x}));
            return all;
        }
        return std::nullopt;
    }

    // ---- texts

    std::optional<std::regex> regex_of(const Value& r) const {
        std::string p = r.is;
        if (p.find('\1') != std::string::npos || p.size() > 2000) return std::nullopt;
        for (const auto& [from, to] : std::initializer_list<std::pair<const char*, const char*>>{{"\\A", "^"}, {"\\z", "$"}, {"\\Z", "$"}, {"\\h", "[0-9a-fA-F]"}}) p = changed(p, from, to);
        for (size_t i = 0; (i = p.find("(?<", i)) != std::string::npos && i + 3 < p.size() && p[i + 3] != '=' && p[i + 3] != '!';) p.erase(i + 1, p.find('>', i) - i);
        try {
            return std::regex(p, r.n ? std::regex::ECMAScript | std::regex::icase : std::regex::ECMAScript);
        } catch (const std::regex_error&) {
            return std::nullopt;
        }
    }
    // The list with the parts, nil, or unknown
    Value match(const Value& r, const std::string& text) {
        last_match_ = Value();
        const auto is = r.kind == Value::regex ? regex_of(r) : std::nullopt;
        if (!is || text.find('\1') != std::string::npos || text.size() > 4000) return {};
        std::smatch m;
        if (!std::regex_search(text, m, *is)) return last_match_ = kNil;
        Values all;
        for (const auto& part : m) all.push_back(part.matched ? of_text(part.str()) : kNil);
        return last_match_ = of_list(all);
    }
    static std::string formatted(const std::string& how, const Values& given) {
        std::string out;
        size_t next = 0;
        for (size_t i = 0; i < how.size(); ++i) {
            if (how[i] != '%' || i + 1 >= how.size()) {
                out += how[i];
                continue;
            }
            if (how[i + 1] == '%') {
                out += '%', ++i;
                continue;
            }
            if (how[i + 1] == '{' || how[i + 1] == '<') {
                const size_t end = how.find(how[i + 1] == '{' ? '}' : '>', i);
                if (end == std::string::npos) break;
                const std::string name = how.substr(i + 2, end - i - 2);
                const Value* is = given.empty() || given[0].kind != Value::hash ? nullptr : find(given[0], of_symbol(name));
                out += is ? text_of(*is) : kUnknown;
                i = how[i + 1] == '{' ? end : how.find_first_of("sdifx", end);
                if (i == std::string::npos) break;
                continue;
            }
            const size_t end = how.find_first_of("sdifxpXeg", i + 1);
            if (end == std::string::npos) break;
            out += next < given.size() ? end > i + 1 && how[end] != 's' ? kUnknown : text_of(given[next]) : kUnknown;
            ++next, i = end;
        }
        return out;
    }
    static std::string escaped(const std::string& word) { return word == kUnknown ? word : in_quotes({word}); }

    // ---- calls

    Value called(const Node* n, const FramePtr& f) {
        const bool plain = n->kids[0]->kind == Node::none;
        const std::string& name = n->is;
        if (plain) {
            if (name == "lambda" || name == "proc") return n->block ? code_of(n->block, f, name == "lambda") : arguments(n, f).block;
            if (name == "block_given?") return of_answer(f->block.kind != Value::nil);
            if (name == "binding") return {};
            if (n->kids.size() == 1 && !n->block)
                if (const Value* is = find_name(f, name)) return *is;
        }
        const Value of = plain ? f->self : eval(n->kids[0], f);
        if (n->more == "&" && !truth(of, n)) return kNil;
        const Given given = arguments(n, f);
        const int loops = f->loops;
        try {
            const Value out = call(of, name, given, f, n, plain);
            // Texts change in place.
            if (!plain && of.kind == Value::text && out.kind == Value::text && (name == "<<" || name == "concat" || name == "replace" || name == "prepend" || (name.size() > 1 && name.back() == '!')) && (n->kids[0]->kind == Node::variable || (n->kids[0]->kind == Node::call && n->kids[0]->is == "[]"))) assign(n->kids[0], out, f);
            return out;
        } catch (BlockLeft& left) {
            if (given.block.kind != Value::code || left.code != given.block.box.get() || !n->block) throw;
            f->loops = loops;
            return std::move(left.value);
        }
    }
    Value call(const Value& of, const std::string& name, const Given& given, const FramePtr& f, const Node* node, bool plain = false) {
        step();
        const Deeper deeper(depth_);
        if (const Method* m = method_of(of, name)) return run(Method(*m), name, of, given);
        if (of.kind == Value::object && of.box->type.box) {
            const bool sets = name.size() > 1 && name.back() == '=' && name != "==";
            if (field_in(of.box->type.box, sets ? name.substr(0, name.size() - 1) : name)) {
                if (sets) return of.box->names["@" + name.substr(0, name.size() - 1)] = given.at(0);
                const auto is = of.box->names.find("@" + name);
                return is == of.box->names.end() ? kNil : is->second;
            }
        }
        if (of.kind == Value::type && field_in(of.box, "self." + (name.back() == '=' ? name.substr(0, name.size() - 1) : name))) {
            if (name.back() == '=') return of.box->names["@" + name.substr(0, name.size() - 1)] = given.at(0);
            const auto is = of.box->names.find("@" + name);
            return is == of.box->names.end() ? kNil : is->second;
        }
        if (auto is = of_all(of, name, given, f, node)) return *is;
        if (plain || (of.kind == Value::foreign && one_of(of.is, {"Kernel", "Process", "FileUtils", "Open3", "Rake", "Rake::FileUtilsExt", "FileUtils::Verbose"})) || of.kind == Value::object)
            if (auto is = of_kernel(of, name, given, f, node)) return *is;
        std::optional<Value> is;
        switch (of.kind) {
            case Value::text:
            case Value::symbol: is = of.n == 1 ? path_method(of, name, given) : text_method(of, name, given, node); break;
            case Value::list: is = list_method(of, name, given, node); break;
            case Value::hash: is = hash_method(of, name, given, node); break;
            case Value::number: is = number_method(of, name, given); break;
            case Value::regex:
                if (name == "match" || name == "=~") is = match(of, text_of(given.at(0)));
                else if (name == "match?" || name == "===") is = fits(of, given.at(0)) ? of_answer(*fits(of, given.at(0))) : Value();
                break;
            case Value::code:
            case Value::method:
                if (one_of(name, {"call", "()", "[]", "yield", "==="})) return yield_to(of, given);
                if (one_of(name, {"to_proc", "unbind", "bind", "curry"})) return of;
                break;
            case Value::nil:
                if (name == "to_a") return of_list({});
                if (name == "to_h") return of_hash({});
                if (name == "to_i") return of_number(0);
                if (name == "&" || name == "|") return of_answer(name == "|" && answer(given.at(0)).value_or(false));
                if (starts_with(name, "each")) return kNil;
                break;
            case Value::type: is = type_method(of, name, given, f); break;
            case Value::object: is = object_method(of, name, given, node); break;
            case Value::task: is = task_method(of, name, given); break;
            case Value::foreign: is = foreign_method(of, name, given, f, node); break;
            default: break;
        }
        if (is) return *is;
        if (of.kind == Value::object || of.kind == Value::type)
            if (const Method* m = method_of(of, "method_missing")) {
                Given all = given;
                all.plain.insert(all.plain.begin(), of_symbol(name));
                return run(Method(*m), "method_missing", of, all);
            }
        // Whoever gets a block most likely calls it.
        if (given.block.kind == Value::code) {
            const Value out = yield_to(given.block, Given{});
            if (one_of(name, {"synchronize", "measure", "realtime", "with_unbundled_env", "with_clean_env", "with_original_env", "unbundled_env", "timeout"})) return out;
        }
        return {};
    }

    std::optional<Value> of_all(const Value& of, const std::string& name, const Given& given, const FramePtr& f, const Node* node) {
        const bool lost = of.kind == Value::unknown || of.kind == Value::foreign;
        if (one_of(name, {"send", "public_send", "__send__", "try"}) && !given.plain.empty() && known(given.plain[0])) {
            const Given rest{Values(given.plain.begin() + 1, given.plain.end()), given.named, given.block};
            return call(of, given.plain[0].is, rest, f, node, name != "public_send");
        }
        if (name == "then" || name == "yield_self") return yield_to(given.block, {of});
        if (name == "tap") return yield_to(given.block, {of}), of;
        if (one_of(name, {"freeze", "itself", "force_encoding", "encode", "unicode_normalize", "untaint", "taint", "to_str", "scrub"})) return of;
        if (name == "dup" || name == "clone") return copy(of);
        if (name == "nil?") return lost ? Value() : of_answer(of.kind == Value::nil);
        if (name == "!") return answer(of) ? of_answer(!*answer(of)) : Value();
        if (name == "==" || name == "eql?" || name == "equal?" || (name == "===" && of.kind != Value::foreign && of.kind != Value::type && of.kind != Value::regex && of.kind != Value::code)) {
            const Value other = given.at(0);
            if (of.kind == Value::nil || other.kind == Value::nil) return lost || other.kind == Value::unknown ? Value() : of_answer(of.kind == other.kind);
            if (lost || other.kind == Value::unknown || other.kind == Value::foreign) return of.kind == Value::foreign && other.kind == Value::foreign && !of.is.empty() ? of_answer(of.is == other.is) : Value();
            if ((of.kind == Value::text && !known(of)) || (other.kind == Value::text && !known(other))) return Value();
            return of_answer(same(of, other));
        }
        if (name == "equal?") return Value();
        if (one_of(name, {"is_a?", "kind_of?", "instance_of?"}) || (name == "===" && (of.kind == Value::type || of.kind == Value::foreign))) {
            const auto is = name == "===" ? is_a(given.at(0), of) : lost ? std::nullopt : is_a(of, given.at(0));
            return is ? of_answer(*is) : Value();
        }
        if (name == "respond_to?") return lost ? Value() : method_of(of, text_of(given.at(0))) || (of.kind == Value::object && field_in(of.box->type.box, text_of(given.at(0)))) ? of_answer(true) : Value();
        if (name == "instance_variable_get" && of.box) return of.box->names.count(text_of(given.at(0))) ? of.box->names[text_of(given.at(0))] : kNil;
        if (name == "instance_variable_set" && of.box) return of.box->names[text_of(given.at(0))] = given.at(1);
        if (one_of(name, {"instance_eval", "instance_exec", "class_eval", "module_eval", "class_exec", "module_exec"})) {
            if (given.block.kind == Value::code) return yield_to(given.block, name.find("exec") != std::string::npos ? given : Given{{of}, {}, kNil}, &of);
            if (given.at(0).kind == Value::text && known(given.at(0))) {
                const FramePtr inside = new_frame();
                inside->self = of;
                if (of.kind == Value::type) inside->nesting.push_back(of);
                return eval(&parsed(given.at(0).is, "eval\n" + given.at(0).is).all(), inside);
            }
            return Value();
        }
        if (name == "method" && known(given.at(0))) {
            Value m = boxed(Value::method, text_of(given.at(0)));
            m.box->items = {of};
            return m;
        }
        if (name == "extend" && of.box) {
            for (const auto& m : given.plain)
                if (m.kind == Value::type) of.box->own_with.push_back(m.box);
            return of;
        }
        if (name == "define_singleton_method" && of.box) {
            if (given.block.kind == Value::code) of.box->own[text_of(given.at(0))] = {given.block.box->node, given.block.box->around, given.block.box->place, nullptr};
            return given.at(0);
        }
        if (name == "class" && of.kind == Value::object) return of.box->type;
        if (name == "singleton_class") return of;
        if (name == "inspect" && of.kind != Value::object) return of_text(of.kind == Value::text ? "\"" + of.is + "\"" : of.kind == Value::nil ? "nil" : of.kind == Value::symbol ? ":" + of.is : text_of(of));
        if (name == "to_s" && of.kind != Value::object && of.kind != Value::foreign) return of_text(text_of(of));
        return std::nullopt;
    }

    // ---- Kernel, and what stands in for FileUtils, Open3 and Rake

    std::optional<Value> of_kernel(const Value& self, const std::string& name, const Given& given, const FramePtr& f, const Node* node) {
        const Value first = given.at(0);
        const bool rake = start_.rake || loaded_.count("rake") || (self.kind == Value::foreign && self.is != "Kernel" && self.is != "Process" && self.is != "Open3");
        if (name == "system" || name == "sh" || name == "spawn" || name == "exec") {
            if (name == "sh" && !rake) return std::nullopt;
            start(given);
            if (name == "exec") throw Ended();
            if (name == "sh") return given.block.kind == Value::code ? yield_to(given.block, {of_answer(true), Value()}) : of_answer(true);
            return Value();
        }
        if (name == "ruby" && rake) {
            Given all = given;
            const bool one = all.plain.size() == 1;
            all.plain.insert(all.plain.begin(), of_text("ruby"));
            if (one) all.plain = {of_text("ruby " + text_of(first))};
            start(all);
            return of_answer(true);
        }
        if (one_of(name, {"capture2", "capture2e", "capture3", "popen2", "popen2e", "popen3"})) {
            const std::string text = start(given);
            const Value out = starts_with(name, "capture") ? printed(text) : Value(), status;
            if (given.block.kind == Value::code) return yield_to(given.block, Given{{Value(), Value(), Value(), Value()}, {}, kNil});
            return name == "capture3" ? of_list({out, Value(), status}) : of_list({out, status, Value(), Value()});
        }
        if (starts_with(name, "pipeline") && (self.is == "Open3" || start_.rake == false)) {
            for (const auto& one : given.plain) {
                Given each{{one}, given.named, kNil};
                if (one.kind == Value::list) each.plain = one.box->items;
                start(each);
            }
            return Value();
        }
        if (name == "fork") {
            if (given.block.kind != Value::code) return Value();
            const auto environment = environment_;
            const std::string at = at_;
            try {
                yield_to(given.block, {});
            } catch (const Ended&) {
            }
            environment_ = environment, at_ = at;
            return Value();
        }
        if (name == "exit" || name == "abort" || name == "exit!") throw Ended();
        if (name == "at_exit") return at_the_end_.push_back(given.block), kNil;
        if (name == "raise" || name == "fail") {
            Value what = first;
            std::string message = text_of(given.at(1));
            if (what.kind == Value::type && !given.plain.empty()) what = new_object(what, Given{Values(given.plain.begin() + 1, given.plain.end()), given.named, kNil});
            if (what.kind == Value::text) message = what.is;
            throw Raised{what.kind == Value::foreign ? what.is : what.kind == Value::object ? what.is : "RuntimeError", message, what};
        }
        if (name == "require" || name == "load" || name == "require_relative" || name == "gem") {
            if (name == "gem") return of_answer(true);
            if (first.kind != Value::text) return Value();
            if (first.is == "rake") loaded_.insert("rake");
            return load(first.is, name != "load", node, name == "require_relative" ? folder_name(file_) : "");
        }
        if (name == "autoload") return load(text_of(given.at(1)), true, nullptr), kNil;
        if (name == "loop") {
            for (int i = 0; i < 100; ++i) yield_to(given.block, {});
            return kNil;
        }
        if (name == "catch") {
            const Value tag = first.kind == Value::nil ? of_symbol("catch") : first;
            try {
                return yield_to(given.block, {tag});
            } catch (Thrown& t) {
                if (!same(t.tag, tag)) throw;
                return std::move(t.value);
            }
        }
        if (name == "throw") throw Thrown{first, given.at(1)};
        if (name == "__dir__") return of_text(file_ == "-e" ? at_ : folder_name(file_));
        if (name == "__method__") return of_symbol(f ? f->name : "");
        if (one_of(name, {"puts", "print", "p", "pp", "warn", "printf", "sleep", "putc", "srand", "trap", "desc", "private", "public", "protected", "private_constant", "private_class_method", "verbose", "nowrite", "using", "set_trace_func", "trace"}) || name == "attr_accessible") {
            if (given.block.kind == Value::code && (name == "verbose" || name == "nowrite")) return yield_to(given.block, {});
            return name == "p" || name == "private" ? first : kNil;
        }
        if (name == "format" || name == "sprintf") {
            Values rest(given.plain.begin() + (given.plain.empty() ? 0 : 1), given.plain.end());
            if (!given.named.empty()) rest.push_back(of_hash(given.named));
            return known(first) ? of_text(formatted(first.is, rest)) : Value();
        }
        if (name == "Array") return first.kind == Value::list ? first : first.kind == Value::nil ? of_list({}) : first.kind == Value::hash ? hash_method(first, "to_a", {}, nullptr) : of_list({first});
        if (name == "String") return of_text(text_of(first));
        if (name == "Integer" || name == "Float") return known(first) ? of_number(std::atoll(text_of(first).c_str())) : Value();
        if (name == "Pathname") return first.kind == Value::text ? of_path(first.is) : Value();
        if (name == "Hash") return first.kind == Value::hash ? first : of_hash(given.named);
        if (name == "open") return foreign_method(Value(Value::foreign, "File"), first.kind == Value::text && first.is[0] == '|' ? "popen" : "open", first.kind == Value::text && first.is[0] == '|' ? Given{{of_text(first.is.substr(1))}, {}, given.block} : given, f, node);
        if (name == "eval" && first.kind == Value::text && known(first)) return eval(&parsed(first.is, "eval\n" + first.is).all(), f ? f : new_frame());
        if (name == "include" && self.box) {
            for (const auto& m : given.plain) {
                if (m.kind == Value::type) (self.box == main_.box ? object_ : self).box->with.push_back(m.box);
                else if (m.is == "Open3" || m.is == "Rake::DSL" || m.is == "FileUtils") loaded_.insert("rake");
            }
            return self;
        }
        if (name == "define_method" && self.box) {
            if (given.block.kind == Value::code || given.at(1).kind == Value::code) {
                const Value& code = given.block.kind == Value::code ? given.block : given.plain[1];
                (self.box == main_.box ? object_ : self).box->methods[text_of(first)] = {code.box->node, code.box->around, code.box->place, nullptr};
            }
            return first;
        }
        if ((name == "cd" || name == "chdir") && (rake || self.kind == Value::foreign)) return change_folder(first, given);
        if (rake)
            if (auto is = rake_word(name, given, node)) return is;
        if (self.kind == Value::foreign && (self.is == "FileUtils" || self.is == "Process")) return Value();
        return std::nullopt;
    }
    Value change_folder(const Value& to, const Given& given) {
        const std::string before = at_;
        at_ = to.kind == Value::nil ? "\1" : place(text_of(to));
        if (given.block.kind != Value::code) return of_number(0);
        const Value out = [&] {
            try {
                return yield_to(given.block, {to});
            } catch (...) {
                at_ = before;
                throw;
            }
        }();
        at_ = before;
        return out;
    }

    // ---- the methods of texts, lists and hashes

    std::optional<Value> number_method(const Value& a, const std::string& name, const Given& given) {
        const Value b = given.at(0);
        if (name == "times" || name == "upto" || name == "downto" || name == "step") {
            if (given.block.kind == Value::nil) return name == "times" ? of_list([&] { Values all; for (long long i = 0; i < std::min(a.n, 1000LL); ++i) all.push_back(of_number(i)); return all; }()) : Value();
            if (name != "times" && b.kind != Value::number) return yield_to(given.block, {a}), a;
            const long long first = name == "times" ? 0 : a.n, last = name == "times" ? a.n - 1 : b.n;
            for (long long i = first, k = 0; (name == "downto" ? i >= last : i <= last) && k < 1000; i += name == "downto" ? -1 : 1, ++k) yield_to(given.block, {of_number(i)});
            return a;
        }
        if (name == "to_i" || name == "to_int" || name == "abs" || name == "floor" || name == "ceil" || name == "round") return of_number(name == "abs" ? std::llabs(a.n) : a.n);
        if (name == "zero?") return of_answer(a.n == 0);
        if (name == "positive?") return of_answer(a.n > 0);
        if (name == "even?" || name == "odd?") return of_answer((a.n % 2 == 0) == (name == "even?"));
        if (name == "succ") return of_number(a.n + 1);
        if (name == "-@") return of_number(-a.n);
        if (b.kind != Value::number) return Value();
        if (name == "+") return of_number(a.n + b.n);
        if (name == "-") return of_number(a.n - b.n);
        if (name == "*") return of_number(a.n * b.n);
        if (name == "/" || name == "div") return b.n ? of_number(a.n / b.n) : Value();
        if (name == "%") return b.n ? of_number(((a.n % b.n) + b.n) % b.n) : Value();
        if (name == "<") return of_answer(a.n < b.n);
        if (name == ">") return of_answer(a.n > b.n);
        if (name == "<=") return of_answer(a.n <= b.n);
        if (name == ">=") return of_answer(a.n >= b.n);
        if (name == "<=>") return of_number(a.n < b.n ? -1 : a.n > b.n);
        return std::nullopt;
    }
    Value replaced(const Value& in, const Value& what, const Given& given, bool all) {
        const std::string& s = in.is;
        if (what.kind == Value::text) {
            const Value to = given.plain.size() > 1 ? given.plain[1] : yield_to(given.block, {what});
            if (to.kind == Value::hash) return {};
            if (all) return of_text(changed(s, what.is, text_of(to)));
            const size_t i = s.find(what.is);
            return i == std::string::npos ? in : of_text(s.substr(0, i) + text_of(to) + s.substr(i + what.is.size()));
        }
        const auto is = regex_of(what);
        if (!is || what.kind != Value::regex || s.size() > 4000 || !known(in)) return {};
        std::string out;
        auto from = s.cbegin();
        std::smatch m;
        for (int turns = 0; turns < 2000 && std::regex_search(from, s.cend(), m, *is, from == s.cbegin() ? std::regex_constants::match_default : std::regex_constants::match_prev_avail); ++turns) {
            out.append(from, m[0].first);
            if (given.plain.size() > 1) {
                const std::string to = text_of(given.plain[1]);
                if (given.plain[1].kind == Value::hash) return {};
                for (size_t i = 0; i < to.size(); ++i)
                    if (to[i] == '\\' && i + 1 < to.size() && to[i + 1] >= '0' && to[i + 1] <= '9') out += m[static_cast<size_t>(to[++i] - '0')].str();
                    else out += to[i];
            } else {
                Values parts;
                for (const auto& p : m) parts.push_back(p.matched ? of_text(p.str()) : kNil);
                last_match_ = of_list(parts);
                out += text_of(yield_to(given.block, {of_text(m[0].str())}));
            }
            from = m[0].second;
            if (m[0].length() == 0) {
                if (from == s.cend()) break;
                out += *from++;
            }
            if (!all) break;
        }
        out.append(from, s.cend());
        return of_text(out);
    }
    std::optional<Value> text_method(const Value& of, const std::string& name, const Given& given, const Node* node = nullptr) {
        const std::string& s = of.is;
        const Value a = given.at(0);
        const auto keep = [&](std::string t) { return Value(of.kind, std::move(t)); };
        if (name == "to_sym" || name == "intern") return of_symbol(s);
        if (name == "+" || name == "concat" || name == "<<") {
            std::string all = s;
            for (const auto& v : given.plain) all += text_of(v);
            return of_text(all);
        }
        if (name == "prepend") return of_text(text_of(a) + s);
        if (name == "replace") return a;
        if (name == "%") return known(of) ? of_text(formatted(s, a.kind == Value::list ? a.box->items : !given.named.empty() ? Values{of_hash(given.named)} : Values{a})) : Value();
        if (name == "*") {
            std::string all;
            for (long long i = 0; i < std::min(a.n, 200LL); ++i) all += s;
            return of_text(all);
        }
        if (name == "shellescape") return of_text(escaped(s));
        if (name == "shellsplit") return of_words(split_words(s));
        if (name == "=~" || name == "match") return match(a, s);
        if (name == "match?") return fits(a, of) ? of_answer(*fits(a, of)) : Value();
        if (name == "to_proc") return of;
        const std::string base = name.back() == '!' ? name.substr(0, name.size() - 1) : name;
        if (base == "sub" || base == "gsub") return replaced(of, a, given, base == "gsub");
        if (base == "strip" || base == "chomp" || base == "lstrip" || base == "rstrip" || base == "chop" || base == "squeeze" || base == "strip_heredoc" || base == "squish") {
            if (!given.plain.empty()) return ends_with(s, text_of(a)) ? of_text(s.substr(0, s.size() - text_of(a).size())) : of;
            if (base == "squeeze" || base == "strip_heredoc") return of;
            size_t from = 0, to = s.size();
            while (base != "chomp" && base != "rstrip" && base != "chop" && from < to && std::isspace(static_cast<unsigned char>(s[from]))) ++from;
            while (base != "lstrip" && base != "chop" && to > from && (base == "chomp" ? s[to - 1] == '\n' : std::isspace(static_cast<unsigned char>(s[to - 1])) != 0)) --to;
            if (base == "chop" && to) --to;
            return of_text(s.substr(from, to - from));
        }
        if (!known(of)) return base == "split" || base == "lines" || base == "chars" ? std::optional<Value>(Value()) : std::nullopt;
        if (base == "upcase" || base == "downcase" || base == "capitalize" || base == "swapcase") {
            std::string t = s;
            for (size_t i = 0; i < t.size(); ++i) {
                const unsigned char c = static_cast<unsigned char>(t[i]);
                t[i] = static_cast<char>(base == "upcase" || (base == "capitalize" && i == 0) ? std::toupper(c) : std::tolower(c));
            }
            return keep(t);
        }
        if (name == "empty?") return of_answer(s.empty());
        if (name == "blank?") return of_answer(trimmed(s).empty());
        if (name == "present?") return of_answer(!trimmed(s).empty());
        if (name == "presence") return trimmed(s).empty() ? kNil : of;
        if (name == "size" || name == "length" || name == "bytesize") return of_number(static_cast<long long>(s.size()));
        if (name == "to_i") return of_number(std::atoll(s.c_str()));
        if (name == "include?") return known(a) ? of_answer(s.find(text_of(a)) != std::string::npos) : Value();
        if (name == "start_with?" || name == "end_with?") {
            for (const auto& v : given.plain) {
                if (v.kind == Value::regex) {
                    const Value m = match(v, s);
                    if (m.kind == Value::unknown) return Value();
                    if (m.kind == Value::list && starts_with(s, m.box->items[0].is)) return of_answer(true);
                } else if (!known(v)) return Value();
                else if (name[0] == 's' ? starts_with(s, v.is) : ends_with(s, v.is)) return of_answer(true);
            }
            return of_answer(false);
        }
        if (name == "ext" && s.find('/') != s.size() - 1) return of_text(fs::path(s).replace_extension(text_of(a)).string());  // Rake adds it
        if (name == "delete_prefix" || name == "delete_suffix") {
            const std::string t = text_of(a);
            return name == "delete_prefix" ? starts_with(s, t) ? of_text(s.substr(t.size())) : of : ends_with(s, t) ? of_text(s.substr(0, s.size() - t.size())) : of;
        }
        if (name == "split" || name == "lines" || name == "each_line" || name == "chars" || name == "partition" || name == "rpartition") {
            Values all;
            if (name == "chars") for (char c : s) all.push_back(of_text(std::string(1, c)));
            else if (ends_with(name, "partition")) {
                if (a.kind != Value::text) return Value();
                const size_t i = name[0] == 'r' ? s.rfind(a.is) : s.find(a.is);
                return i == std::string::npos ? of_list({of, of_text(""), of_text("")}) : of_list({of_text(s.substr(0, i)), a, of_text(s.substr(i + a.is.size()))});
            } else if (name != "split" || (a.kind == Value::text && a.is == "\n")) {
                const Value* chomp = given.option("chomp");
                const bool cut = name == "split" || (chomp && chomp->n);
                for (size_t i = 0; i < s.size();) {
                    const size_t end = std::min(s.find('\n', i), s.size());
                    all.push_back(of_text(s.substr(i, end - i + (cut ? 0 : 1)))), i = end + 1;
                }
            } else if (given.plain.empty() || (a.kind == Value::text && a.is == " ")) {
                std::string word;
                for (const char c : s + " ")
                    if (!std::isspace(static_cast<unsigned char>(c))) word += c;
                    else if (!word.empty()) all.push_back(of_text(std::exchange(word, "")));
            } else {
                const auto is = a.kind == Value::regex ? regex_of(a) : regex_of(Value(Value::regex, std::regex_replace(text_of(a), std::regex(R"([.^$|()\[\]{}*+?\\])"), "\\$&")));
                if (!is) return Value();
                const long most = given.plain.size() > 1 ? static_cast<long>(given.plain[1].n) : 0;
                auto from = s.cbegin();
                std::smatch m;
                while ((most <= 0 || static_cast<long>(all.size()) + 1 < most) && from != s.cend() && std::regex_search(from, s.cend(), m, *is) && m[0].length() > 0) all.push_back(of_text(std::string(from, m[0].first))), from = m[0].second;
                all.push_back(of_text(std::string(from, s.cend())));
                while (most == 0 && !all.empty() && all.back().is.empty()) all.pop_back();
            }
            const Value list = of_list(all);
            if (given.block.kind != Value::nil) for (const auto& v : all) yield_to(given.block, {v});
            return list;
        }
        if (name == "scan") {
            const auto is = regex_of(a.kind == Value::regex ? a : Value(Value::regex, text_of(a)));
            if (!is || s.size() > 4000) return Value();
            Values all;
            for (std::sregex_iterator it(s.begin(), s.end(), *is), end; it != end; ++it) {
                Values parts;
                for (size_t i = 1; i < it->size(); ++i) parts.push_back(of_text((*it)[i].str()));
                all.push_back(parts.empty() ? of_text(it->str()) : of_list(parts));
            }
            if (given.block.kind != Value::nil) for (const auto& v : all) yield_to(given.block, {v});
            return of_list(all);
        }
        if (name == "tr" || name == "delete") {
            const std::string from = text_of(a), to = name == "tr" ? text_of(given.at(1)) : "";
            if (from.size() > 1 && (from[0] == '^' || from.find('-', 1) < from.size() - 1)) return Value();
            std::string t;
            for (char c : s)
                if (const size_t i = from.find(c); i == std::string::npos) t += c;
                else if (!to.empty()) t += to[std::min(i, to.size() - 1)];
            return of_text(t);
        }
        if (name == "[]" || name == "slice") {
            if (a.kind == Value::regex) {
                const Value m = match(a, s);
                return m.kind == Value::list ? item(m, given.plain.size() > 1 ? given.plain[1].n : 0) : m;
            }
            if (a.kind == Value::text) return s.find(a.is) != std::string::npos ? a : kNil;
            Values all;
            for (char c : s) all.push_back(of_text(std::string(1, c)));
            const Value list = of_list(all);
            const bool range = node && node->kids.size() == 2 && node->kids[1]->kind == Node::range;
            const std::optional<Value> cut = range ? part(list, node->kids[1]) : std::nullopt;
            const Value piece = cut ? *cut : index(list, a, given.plain.size() > 1 ? &given.plain[1] : nullptr);
            if (piece.kind != Value::list) return piece;
            std::string t;
            for (const auto& v : piece.box->items) t += v.is;
            return of_text(t);
        }
        if (name == "<=>" || name == "<" || name == ">" || name == "<=" || name == ">=") {
            if (!known(a)) return Value();
            const int c = s.compare(a.is);
            return name == "<=>" ? of_number(c < 0 ? -1 : c > 0) : of_answer(name[0] == '<' ? c < 0 || (name == "<=" && !c) : c > 0 || (name == ">=" && !c));
        }
        if (name == "index") return s.find(text_of(a)) == std::string::npos ? kNil : of_number(static_cast<long long>(s.find(text_of(a))));
        if (name == "reverse") return of_text({s.rbegin(), s.rend()});
        if (name == "ljust" || name == "rjust" || name == "center" || name == "indent") return Value();
        return std::nullopt;
    }
    std::optional<Value> path_method(const Value& of, const std::string& name, const Given& given) {
        if (name == "+" || name == "/" || name == "join") {
            std::string all = of.is;
            for (const auto& p : given.plain) all = text_of(p).empty() ? all : text_of(p)[0] == '/' ? text_of(p) : (fs::path(all) / text_of(p)).lexically_normal().string();
            return of_path(all);
        }
        if (name == "to_path") return of_text(of.is);
        if (one_of(name, {"dirname", "parent", "basename", "extname", "expand_path", "realpath", "exist?", "file?", "directory?", "read", "readlines", "glob", "chdir", "sub_ext", "children", "absolute?", "cleanpath"})) {
            if (name == "cleanpath") return of;
            Given all = given;
            all.plain.insert(all.plain.begin(), of_text(of.is));
            if (name == "glob" && !given.plain.empty()) all.plain = {of_text((fs::path(of.is) / text_of(given.plain[0])).string())};
            const bool folder = name == "glob" || name == "chdir" || name == "children";
            Value v = foreign_method(Value(Value::foreign, folder ? "Dir" : "File"), name == "parent" ? "dirname" : name, all, nullptr, nullptr).value_or(Value());
            if (v.kind == Value::text && name != "read" && name != "extname") v.n = 1;
            if (v.kind == Value::list && folder) for (auto& p : v.box->items) p.n = 1;
            return v;
        }
        return text_method(of_text(of.is), name, given);
    }
    static bool less(const Value& a, const Value& b) {
        if (a.kind == Value::number && b.kind == Value::number) return a.n < b.n;
        if (a.kind == Value::list && b.kind == Value::list) return !a.box->items.empty() && !b.box->items.empty() && a.box->items[0].kind != Value::list && less(a.box->items[0], b.box->items[0]);
        return a.is < b.is;
    }
    static void flat(const Values& from, Values& to, int deep = 0) {
        for (const auto& v : from) v.kind == Value::list && deep < 20 && to.size() < 5000 ? flat(v.box->items, to, deep + 1) : to.push_back(v);
    }
    Value index(const Value& of, const Value& i, const Value* n = nullptr) {
        if (of.kind == Value::hash) {
            if (const Value* v = find(of, i)) return *v;
            if (of.box->environment && i.kind == Value::text) return variable(i.is);
            if (!known(i)) return {};
            return of.box->other.kind == Value::code ? yield_to(of.box->other, {of, i}) : of.box->other;
        }
        if (of.kind != Value::list) return {};
        const auto& all = of.box->items;
        const long long size = static_cast<long long>(all.size());
        if (n || i.kind == Value::list || i.kind == Value::unknown) {
            long long from, count;
            if (n) from = i.n < 0 ? i.n + size : i.n, count = n->n;
            else if (i.kind == Value::list) {
                if (i.box->items.empty()) return of_list({});
                from = i.box->items[0].n, count = static_cast<long long>(i.box->items.size());
                if (from < 0) from += size;
            } else return {};
            Values part;
            for (long long k = from; k < from + count && k >= 0 && k < size; ++k) part.push_back(all[static_cast<size_t>(k)]);
            return of_list(part);
        }
        return i.kind == Value::number ? item(of, i.n) : Value();
    }
    std::optional<Value> list_method(const Value& of, const std::string& name, const Given& given, const Node* node) {
        auto& all = of.box->items;
        const Value a = given.at(0);
        const Value& block = given.block;
        const bool has = block.kind != Value::nil;
        const std::string base = name.size() > 1 && name.back() == '!' ? name.substr(0, name.size() - 1) : name;
        const auto give = [&](Values v) -> Value {
            if (name.back() != '!') return of_list(std::move(v));
            all = std::move(v);
            return of;
        };
        const Values items = all;
        if (name == "each" || name == "each_entry" || name == "reverse_each") {
            if (!has) return of;
            Values turn = items;
            if (name[0] == 'r') std::reverse(turn.begin(), turn.end());
            for (const auto& v : turn) yield_to(block, {v});
            return of;
        }
        if (name == "each_with_index" || name == "each_index" || ((name == "with_index" || name == "each_with_index") && has)) {
            Values both;
            for (size_t i = 0; i < items.size(); ++i) {
                const Value n = of_number(static_cast<long long>(i) + (name == "with_index" ? a.n : 0));
                both.push_back(of_list({items[i], n}));
                if (has) yield_to(block, name == "each_index" ? Given{{n}, {}, kNil} : Given{{items[i], n}, {}, kNil});
            }
            return has ? of : of_list(both);
        }
        if (base == "map" || base == "collect" || base == "flat_map" || base == "filter_map" || name == "collect_concat") {
            if (!has) return of;
            Values out;
            for (const auto& v : items) {
                const Value one = yield_to(block, {v});
                if (base == "filter_map" && answer(one) == std::optional<bool>(false)) continue;
                if (base == "flat_map" && one.kind == Value::list) out.insert(out.end(), one.box->items.begin(), one.box->items.end());
                else out.push_back(one);
            }
            return give(out);
        }
        if (one_of(base, {"select", "filter", "reject", "delete_if", "keep_if", "partition", "take_while", "drop_while", "grep", "grep_v"}) || name == "find_all") {
            Values yes, no;
            bool open = true;
            for (const auto& v : items) {
                const auto is = starts_with(base, "grep") ? fits(a, v) : answer(yield_to(block, {v}));
                const bool in = is ? *is : pick(node);
                if (ends_with(base, "_while")) (open = open && in) ? yes.push_back(v) : no.push_back(v);
                else in ? yes.push_back(v) : no.push_back(v);
            }
            if (base == "grep" && has) for (auto& v : yes) v = yield_to(block, {v});
            if (base == "partition") return of_list({of_list(yes), of_list(no)});
            if (base == "delete_if") return all = no, of;
            return give(one_of(base, {"reject", "drop_while", "grep_v"}) ? no : yes);
        }
        if (one_of(name, {"find", "detect", "any?", "all?", "none?", "find_index", "index", "count", "one?"})) {
            long long n = 0, at = -1, i = 0;
            bool unsure = false;
            for (const auto& v : items) {
                std::optional<bool> is;
                if (has) is = answer(yield_to(block, {v}));
                else if (given.plain.empty()) is = answer(v);
                else if (a.kind == Value::regex) is = fits(a, v);
                else if (known(a) && known(v)) is = same(a, v);
                unsure |= !is;
                if (is.has_value() ? is.value() : name == "all?") {
                    if (at < 0) at = i;
                    ++n;
                    if (name == "find" || name == "detect" || name == "any?") break;
                } else if (name == "all?") break;
                ++i;
            }
            const long long size = static_cast<long long>(items.size());
            if (name == "count") return given.plain.empty() && !has ? of_number(size) : unsure ? Value() : of_number(n);
            if (name == "all?") return n < size ? of_answer(false) : unsure ? Value() : of_answer(true);
            if (at < 0 && unsure) return Value();
            if (name == "any?") return of_answer(at >= 0);
            if (name == "none?") return of_answer(at < 0);
            if (name == "one?") return of_answer(n == 1);
            if (name == "find" || name == "detect") return at < 0 ? kNil : items[static_cast<size_t>(at)];
            return at < 0 ? kNil : of_number(at);
        }
        if (name == "inject" || name == "reduce" || name == "sum") {
            Values rest = items;
            Value out = a.kind == Value::symbol && given.plain.size() == 1 ? Value(Value::nil) : a;
            const std::string by = name == "sum" ? "+" : given.plain.size() == 2 ? given.plain[1].is : a.kind == Value::symbol ? a.is : "";
            if (name == "sum") {
                if (out.kind == Value::nil) out = of_number(0);
            } else if (out.kind == Value::nil && !rest.empty()) out = rest[0], rest.erase(rest.begin());
            for (const auto& v : rest) out = by.empty() ? yield_to(block, {out, v}) : call(out, by, Given{{has ? yield_to(block, {v}) : v}, {}, kNil}, nullptr, node);
            return out;
        }
        if (name == "each_with_object") {
            for (const auto& v : items) yield_to(block, {v, a});
            return a;
        }
        if (name == "to_h" || name == "group_by" || name == "index_by" || name == "to_set" || name == "index_with") {
            if (name == "to_set") return of;
            Value h = of_hash({});
            for (const auto& v : items) {
                const Value one = has ? yield_to(block, {v}) : v;
                if (name == "group_by") {
                    if (!find(h, one)) put(h, one, of_list({}));
                    find(h, one)->box->items.push_back(v);
                } else if (name == "index_by") put(h, one, v);
                else if (name == "index_with") put(h, v, one);
                else if (one.kind == Value::list) put(h, item(one, 0), item(one, 1));
            }
            return h;
        }
        if (name == "each_slice" || name == "each_cons" || name == "in_groups_of") {
            Values out;
            const size_t n = static_cast<size_t>(std::max(1LL, a.n));
            for (size_t i = 0; i < items.size(); i += name == "each_cons" ? 1 : n) {
                if (name == "each_cons" && i + n > items.size()) break;
                out.push_back(of_list(Values(items.begin() + static_cast<long>(i), items.begin() + static_cast<long>(std::min(i + n, items.size())))));
            }
            if (has) for (const auto& v : out) yield_to(block, {v});
            return of_list(out);
        }
        if (name == "each_pair") return list_method(of, "each", given, node);
        if (name == "<<" || name == "push" || name == "append" || name == "add") return all.insert(all.end(), given.plain.begin(), given.plain.end()), of;
        if (name == "unshift" || name == "prepend") return all.insert(all.begin(), given.plain.begin(), given.plain.end()), of;
        if (name == "concat") {
            for (const auto& v : given.plain) if (v.kind == Value::list) { const Values more = v.box->items; all.insert(all.end(), more.begin(), more.end()); }
            return of;
        }
        if (name == "insert" && !given.plain.empty()) return all.insert(all.begin() + std::clamp<long>(static_cast<long>(a.n), 0, static_cast<long>(all.size())), given.plain.begin() + 1, given.plain.end()), of;
        if (name == "shift" || name == "pop") {
            if (!given.plain.empty()) {
                const size_t n = std::min(all.size(), static_cast<size_t>(std::max(0LL, a.n)));
                Values out(name == "shift" ? all.begin() : all.end() - static_cast<long>(n), name == "shift" ? all.begin() + static_cast<long>(n) : all.end());
                name == "shift" ? all.erase(all.begin(), all.begin() + static_cast<long>(n)) : all.erase(all.end() - static_cast<long>(n), all.end());
                return of_list(out);
            }
            if (all.empty()) return kNil;
            const Value v = name == "shift" ? all.front() : all.back();
            name == "shift" ? all.erase(all.begin()) : all.erase(all.end() - 1);
            return v;
        }
        if (name == "clear") return all.clear(), of;
        if (name == "replace" && a.kind == Value::list) return all = a.box->items, of;
        if (name == "delete") {
            const auto end = std::remove_if(all.begin(), all.end(), [&](const Value& v) { return same(v, a); });
            const bool there = end != all.end();
            all.erase(end, all.end());
            return there ? a : kNil;
        }
        if (name == "delete_at") {
            const Value v = item(of, a.n);
            if (a.n >= 0 && a.n < static_cast<long long>(all.size())) all.erase(all.begin() + static_cast<long>(a.n));
            return v;
        }
        if (name == "[]" || name == "slice" || name == "at" || name == "fetch" || name == "dig") {
            if (name == "dig" && given.plain.size() > 1) return call(item(of, a.n), "dig", Given{Values(given.plain.begin() + 1, given.plain.end()), {}, kNil}, nullptr, node);
            if (node && node->kids.size() == 2 && node->kids[1]->kind == Node::range)
                if (const auto is = part(of, node->kids[1])) return *is;
            const Value v = index(of, a, name == "fetch" || given.plain.size() < 2 ? nullptr : &given.plain[1]);
            return name == "fetch" && v.kind == Value::nil ? given.plain.size() > 1 ? given.plain[1] : yield_to(block, {a}) : v;
        }
        if (name == "[]=") {
            const long long i = a.n < 0 ? a.n + static_cast<long long>(all.size()) : a.n;
            if (a.kind != Value::number || i < 0 || i > 1000) return given.at(1);
            if (static_cast<size_t>(i) >= all.size()) all.resize(static_cast<size_t>(i) + 1, kNil);
            return all[static_cast<size_t>(i)] = given.at(1);
        }
        if (name == "first" || name == "last" || name == "take" || name == "drop" || name == "min" || name == "max" || name == "sample") {
            if (given.plain.empty()) {
                if (items.empty()) return kNil;
                if (name == "min" || name == "max") return name == "min" ? *std::min_element(items.begin(), items.end(), less) : *std::max_element(items.begin(), items.end(), less);
                return name == "sample" ? Value() : name == "last" ? items.back() : items.front();
            }
            const long n = std::min(static_cast<long>(items.size()), static_cast<long>(std::max(0LL, a.n)));
            return of_list(name == "last" ? Values(items.end() - n, items.end()) : name == "drop" ? Values(items.begin() + n, items.end()) : Values(items.begin(), items.begin() + n));
        }
        if (name == "size" || name == "length") return of_number(static_cast<long long>(items.size()));
        if (name == "empty?" || name == "blank?") return of_answer(items.empty());
        if (name == "present?") return of_answer(!items.empty());
        if (name == "include?" || name == "member?" || name == "===") {
            if (std::any_of(items.begin(), items.end(), [&](const Value& v) { return same(v, a); })) return of_answer(true);
            return known(of) && known(a) ? of_answer(false) : Value();
        }
        if (name == "join" || name == "shelljoin" || name == "*") {
            Values flatly;
            flat(items, flatly);
            std::string text;
            for (size_t i = 0; i < flatly.size(); ++i) text += (i ? name == "shelljoin" ? " " : text_of(a) : "") + (name == "shelljoin" ? escaped(text_of(flatly[i])) : text_of(flatly[i]));
            return of_text(text);
        }
        if (base == "compact" || base == "compact_blank") {
            Values out;
            for (const auto& v : items)
                if (v.kind != Value::nil && !(base != "compact" && v.kind == Value::text && v.is.empty())) out.push_back(v);
            return give(out);
        }
        if (base == "flatten") {
            Values out;
            flat(items, out);
            return give(out);
        }
        if (base == "uniq") {
            Values out;
            for (const auto& v : items)
                if (std::none_of(out.begin(), out.end(), [&](const Value& o) { return same(o, v); })) out.push_back(v);
            return give(out);
        }
        if (base == "reverse") return give({items.rbegin(), items.rend()});
        if (base == "sort" || base == "sort_by" || base == "shuffle" || base == "rotate") {
            Values out = items;
            if (!has && base == "sort") std::stable_sort(out.begin(), out.end(), less);
            if (base == "sort_by" && has) {
                std::vector<std::pair<Value, Value>> by;
                for (const auto& v : items) by.emplace_back(yield_to(block, {v}), v);
                std::stable_sort(by.begin(), by.end(), [](const auto& x, const auto& y) { return less(x.first, y.first); });
                for (size_t i = 0; i < by.size(); ++i) out[i] = by[i].second;
            }
            return give(out);
        }
        if ((name == "+" || name == "-" || name == "&" || name == "|" || name == "union" || name == "difference" || name == "intersection") && a.kind == Value::list) {
            Values out = items;
            const auto in = [](const Values& l, const Value& v) { return std::any_of(l.begin(), l.end(), [&](const Value& o) { return same(o, v); }); };
            if (name == "+" || name == "|" || name == "union") {
                for (const auto& v : a.box->items)
                    if (name == "+" || !in(out, v)) out.push_back(v);
            } else out.erase(std::remove_if(out.begin(), out.end(), [&](const Value& v) { return in(a.box->items, v) == (name == "-" || name == "difference"); }), out.end());
            return of_list(out);
        }
        if (name == "zip" || name == "product") {
            Values out;
            for (size_t i = 0; i < items.size(); ++i) {
                if (name == "zip") {
                    Values row = {items[i]};
                    for (const auto& l : given.plain) row.push_back(l.kind == Value::list ? item(l, static_cast<long long>(i)) : Value());
                    out.push_back(of_list(row));
                } else if (a.kind == Value::list) for (const auto& v : a.box->items) out.push_back(of_list({items[i], v}));
            }
            if (has) for (const auto& v : out) yield_to(block, {v});
            return of_list(out);
        }
        if (one_of(name, {"to_a", "entries", "lazy", "force", "each_entry", "to_ary", "exclude", "existing", "resolve"})) {
            if (name == "exclude") {
                Values out;
                for (const auto& v : items) {
                    bool drop = false;
                    for (const auto& x : given.plain) drop |= x.kind == Value::regex ? fits(x, v).value_or(false) : fits_glob(text_of(x), v.is);
                    if (!drop) out.push_back(v);
                }
                return all = out, of;
            }
            return of;
        }
        if (name == "include") {
            for (const auto& x : given.plain)
                for (const auto& p : x.kind == Value::list ? x.box->items : Values{x})
                    if (const auto found = glob(text_of(p))) all.insert(all.end(), found->begin(), found->end());
            return of;
        }
        if (name == "ext" || name == "pathmap" || name == "gsub" || name == "sub") {
            Values out;
            for (const auto& v : items) out.push_back(name == "ext" ? of_text(fs::path(v.is).replace_extension(text_of(a)).string()) : name == "pathmap" ? Value() : replaced(v, a, given, name == "gsub"));
            return of_list(out);
        }
        if (name == "transpose") {
            Values out;
            for (size_t i = 0; !items.empty() && items[0].kind == Value::list && i < items[0].box->items.size(); ++i) {
                Values row;
                for (const auto& l : items) row.push_back(l.kind == Value::list ? item(l, static_cast<long long>(i)) : Value());
                out.push_back(of_list(row));
            }
            return of_list(out);
        }
        return std::nullopt;
    }
    static bool fits_glob(const std::string& glob, const std::string& path) {
        try {
            return std::regex_match(path, std::regex(pattern_of(glob)));
        } catch (const std::regex_error&) {
            return false;
        }
    }
    // a[1..] and a[1..-1]
    static std::optional<Value> part(const Value& of, const Node* range) {
        const auto end_of = [&](const Node* n) -> std::optional<long long> {
            if (n->kind == Node::nil) return 0;
            return n->kind == Node::number ? std::optional<long long>(std::strtoll(n->is.c_str(), nullptr, 10)) : std::nullopt;
        };
        const auto a = end_of(range->kids[0]), b = range->kids[1]->kind == Node::nil ? std::optional<long long>(-1) : end_of(range->kids[1]);
        if (!a || !b) return std::nullopt;
        const long long size = static_cast<long long>(of.box->items.size()), from = *a < 0 ? *a + size : *a;
        long long to = *b < 0 ? *b + size : *b;
        if (range->is != "..." || range->kids[1]->kind == Node::nil) ++to;
        if (from < 0 || from > size) return kNil;
        to = std::clamp(to, from, size);
        return of_list(Values(of.box->items.begin() + static_cast<long>(from), of.box->items.begin() + static_cast<long>(to)));
    }
    std::optional<Value> hash_method(const Value& of, const std::string& name, const Given& given, const Node* node) {
        auto& pairs = of.box->pairs;
        const Value a = given.at(0);
        const Pairs all = pairs;
        const Value& block = given.block;
        if (name == "[]") return index(of, a);
        if (name == "[]=" || name == "store") return put(of, a, given.at(1)), given.at(1);
        if (name == "fetch") {
            if (const Value* v = find(of, a)) return *v;
            if (of.box->environment || !known(a)) return Value();
            return given.plain.size() > 1 ? given.plain[1] : block.kind != Value::nil ? yield_to(block, {a}) : throw Raised{"KeyError", "key not found", {}};
        }
        if (name == "dig") {
            const Value v = index(of, a);
            return given.plain.size() < 2 || v.kind == Value::nil ? v : call(v, "dig", Given{Values(given.plain.begin() + 1, given.plain.end()), {}, kNil}, nullptr, node);
        }
        if (one_of(name, {"key?", "has_key?", "include?", "member?"})) return find(of, a) ? of_answer(true) : of.box->environment || !known(a) ? Value() : of_answer(false);
        if (name == "each" || name == "each_pair") {
            for (const auto& [k, v] : all) yield_to(block, {of_list({k, v})});
            return of;
        }
        if (name == "each_value" || name == "each_key") {
            for (const auto& [k, v] : all) yield_to(block, {name == "each_key" ? k : v});
            return of;
        }
        if (name == "keys" || name == "values" || name == "to_a" || name == "values_at") {
            Values out;
            if (name == "values_at") for (const auto& k : given.plain) out.push_back(index(of, k));
            else for (const auto& [k, v] : all) out.push_back(name == "keys" ? k : name == "values" ? v : of_list({k, v}));
            return of_list(out);
        }
        const std::string base = name.back() == '!' ? name.substr(0, name.size() - 1) : name;
        const Value to = name.back() == '!' || name == "update" ? of : copy(of);
        if (base == "merge" || base == "update" || base == "reverse_merge" || base == "deep_merge") {
            Values more = given.plain;
            if (!given.named.empty()) more.push_back(of_hash(given.named));
            for (const auto& m : more)
                if (m.kind == Value::hash) for (const auto& [k, v] : Pairs(m.box->pairs)) {
                    const Value* there = find(to, k);
                    if (there && base == "reverse_merge") continue;
                    put(to, k, there && block.kind != Value::nil ? yield_to(block, {k, *there, v}) : v);
                }
            return to;
        }
        if (one_of(base, {"select", "filter", "reject", "slice", "except", "compact", "delete_if"})) {
            Pairs keep;
            for (const auto& [k, v] : all) {
                bool in;
                if (base == "slice" || base == "except") in = std::any_of(given.plain.begin(), given.plain.end(), [&, key = k](const Value& g) { return same(g, key); }) == (base == "slice");
                else if (base == "compact") in = v.kind != Value::nil;
                else {
                    const auto is = answer(yield_to(block, {k, v}));
                    in = (is ? *is : pick(node)) == (base != "reject" && base != "delete_if");
                }
                if (in) keep.emplace_back(k, v);
            }
            (base == "delete_if" ? of : to).box->pairs = keep;
            if (base == "slice") to.box->environment = false;
            return base == "delete_if" ? of : to;
        }
        if (one_of(base, {"transform_keys", "transform_values", "stringify_keys", "symbolize_keys"})) {
            Pairs out;
            for (const auto& [k, v] : all) {
                if (base == "stringify_keys") out.emplace_back(of_text(text_of(k)), v);
                else if (base == "symbolize_keys") out.emplace_back(of_symbol(text_of(k)), v);
                else if (base == "transform_keys") out.emplace_back(yield_to(block, {k}), v);
                else out.emplace_back(k, yield_to(block, {v}));
            }
            to.box->pairs = out;
            return to;
        }
        if (name == "to_h" && block.kind == Value::nil) return of;
        if (name == "delete") {
            const Value* v = find(of, a);
            const Value out = v ? *v : kNil;
            pairs.erase(std::remove_if(pairs.begin(), pairs.end(), [&](const auto& p) { return same(p.first, a); }), pairs.end());
            if (of.box->environment) pairs.emplace_back(a, kNil);
            return out;
        }
        if (name == "clear") return pairs.clear(), of.box->environment = false, of;
        if (name == "replace" && a.kind == Value::hash) return pairs = Pairs(a.box->pairs), of;
        if (name == "empty?") return of.box->environment ? Value() : of_answer(all.empty());
        if (name == "size" || name == "length") return of.box->environment ? Value() : of_number(static_cast<long long>(all.size()));
        if (name == "default=") return of.box->other = a;
        if (name == "to_json" || name == "to_yaml") return Value();
        if (name == "with_defaults") return hash_method(of, "reverse_merge", given, node);
        if (name == "with_indifferent_access") return of;
        Values list;
        for (const auto& [k, v] : all) list.push_back(of_list({k, v}));
        return list_method(of_list(list), name, given, node);
    }

    // ---- classes and objects

    std::optional<Value> type_method(const Value& of, const std::string& name, const Given& given, const FramePtr& f) {
        if (name == "new" || (name == "[]" && !of.box->order.empty())) {
            // class Mine < Rake::TaskLib is one of ours, and class Mine < RSpec::Core::RakeTask is not.
            if (ends_with(of.box->called, "RakeTask") || ends_with(of.box->called, "TestTask"))
                if (!method_in(of.box, "initialize")) return foreign_method(Value(Value::foreign, of.box->called), "new", given, f, nullptr);
            return new_object(of, given);
        }
        if (name == "allocate") return new_object(of, {});
        if (starts_with(name, "attr_") || starts_with(name, "cattr_") || starts_with(name, "mattr_") || name == "class_attribute") {
            for (const auto& a : given.plain) of.box->fields.insert((f && f->own) || name[0] != 'a' ? "self." + a.is : a.is);
            return kNil;
        }
        if (name == "module_function" || name == "extend") {
            if (given.plain.empty() && f) f->functions = true;
            for (const auto& a : given.plain)
                if (const auto m = of.box->methods.find(a.is); m != of.box->methods.end()) of.box->own[a.is] = m->second;
            return kNil;
        }
        if (name == "include" || name == "prepend") {
            for (const auto& m : given.plain)
                if (m.kind == Value::type) of.box->with.push_back(m.box);
                else if (m.is == "Rake::DSL" || m.is == "FileUtils" || m.is == "Open3") loaded_.insert("rake");
            return of;
        }
        if (name == "alias_method") {
            if (const Method* m = method_in(of.box, text_of(given.at(1)))) of.box->methods[text_of(given.at(0))] = Method(*m);
            return kNil;
        }
        if (name == "define_method") return of_kernel(of, name, given, f, nullptr);
        if (name == "const_get" && known(given.at(0))) {
            for (auto box = of.box; box; box = box->above)
                if (const auto is = box->names.find(text_of(given.at(0))); is != box->names.end()) return is->second;
            return builtin_constant(text_of(given.at(0)));
        }
        if (name == "const_set") return of.box->names[text_of(given.at(0))] = given.at(1);
        if (name == "name") return of_text(of.is);
        if (name == "instance") {
            if (!of.box->names.count("instance")) of.box->names["instance"] = new_object(of, {});
            return of.box->names["instance"];
        }
        if (name == "instance_methods" || name == "public_instance_methods") {
            Values all;
            for (const auto& [n, m] : of.box->methods) all.push_back(of_symbol(n));
            return of_list(all);
        }
        return std::nullopt;
    }
    std::optional<Value> object_method(const Value& of, const std::string& name, const Given& given, const Node* node) {
        if (of.is == "OptionParser" || of.is == "Slop") return options(of, name, given);
        if (of.is == "rake arguments") return arguments_method(of, name, given, node);
        if (of.is == "OpenStruct") {
            if (name == "[]") return of.box->names["@" + text_of(given.at(0))];
            if (name == "[]=") return of.box->names["@" + text_of(given.at(0))] = given.at(1);
            if (name.back() == '=') return of.box->names["@" + name.substr(0, name.size() - 1)] = given.at(0);
            const auto is = of.box->names.find("@" + name);
            return is == of.box->names.end() ? kNil : is->second;
        }
        if (of.is == "test task") {  // Rake::TestTask.new { |t| t.pattern = "..." }
            if (name.back() == '=') return of.box->names[name.substr(0, name.size() - 1)] = given.at(0);
            if (!of.box->names.count(name)) of.box->names[name] = of_list({});
            return of.box->names[name];
        }
        if (name == "message" || name == "to_s" || name == "full_message") {
            const auto m = of.box->names.find("@message");
            return m == of.box->names.end() ? of_text(name == "to_s" ? kUnknown : of.is) : m->second;
        }
        if (of.box->type.box) {
            const auto& order = of.box->type.box->order;
            if (name == "to_h" || name == "to_a" || name == "deconstruct") {
                Value h = of_hash({});
                for (const auto& o : order) h.box->pairs.emplace_back(of_symbol(o), of.box->names["@" + o]);
                return name == "to_h" ? h : hash_method(h, "values", {}, node);
            }
            if (name == "with") {
                const Value other = copy(of);
                for (const auto& [k, v] : given.named) other.box->names["@" + k.is] = v;
                return other;
            }
            if (name == "[]" && !order.empty()) return of.box->names["@" + (given.at(0).kind == Value::number && given.at(0).n < static_cast<long long>(order.size()) ? order[static_cast<size_t>(given.at(0).n)] : text_of(given.at(0)))];
        }
        return std::nullopt;
    }
    // OptionParser
    std::optional<Value> options(const Value& of, const std::string& name, const Given& given) {
        if (name == "on" || name == "on_tail" || name == "on_head") {
            Values one = given.plain;
            one.push_back(given.block);
            of.box->items.push_back(of_list(one));
            return of;
        }
        if (!starts_with(name, "parse") && !starts_with(name, "order") && !starts_with(name, "permute")) return name == "to_s" || name == "help" ? of_text("") : kNil;
        const bool own = given.plain.empty() || given.plain[0].kind != Value::list;
        const Value list = own ? argv_ : given.plain[0];
        const Value* into = given.option("into");
        Values rest;
        const Values words = list.box->items;
        for (size_t i = 0; i < words.size(); ++i) {
            const std::string w = text_of(words[i]);
            if (w == "--") {
                rest.insert(rest.end(), words.begin() + static_cast<long>(i) + 1, words.end());
                break;
            }
            if (w.size() < 2 || w[0] != '-') {
                rest.push_back(words[i]);
                if (starts_with(name, "order")) {
                    rest.insert(rest.end(), words.begin() + static_cast<long>(i) + 1, words.end());
                    break;
                }
                continue;
            }
            const bool lengthy = w[1] == '-';
            const size_t equal = lengthy ? w.find('=') : std::string::npos;
            const std::string key = lengthy ? w.substr(0, equal) : w.substr(0, 2);
            for (const auto& spec : of.box->items) {
                bool found = false, takes = false, maybe = false, yes = true;
                std::string called, kind;
                for (const auto& s : spec.box->items) {
                    if (s.kind == Value::foreign) kind = s.is;
                    if (s.kind != Value::text || s.is[0] != '-') continue;
                    const std::string head = s.is.substr(0, s.is.find_first_of(" ="));
                    const bool long_one = starts_with(head, "--");
                    std::string plain = long_one ? head : head.substr(0, 2);
                    if (plain.size() > 3 && plain.find('[', 2) != std::string::npos && !starts_with(plain, "--[no-]")) plain = plain.substr(0, plain.find('['));
                    if (head.size() < s.is.size() || (!long_one && head.size() > 2)) takes = true, maybe |= s.is.find('[', plain.size()) != std::string::npos;
                    const bool either = starts_with(plain, "--[no-]");
                    const std::string is = either ? "--" + plain.substr(7) : plain;
                    if (long_one) called = is.substr(2);
                    if (key == is || (either && key == "--no-" + is.substr(2))) found = true, yes = key == is;
                    else if (lengthy && key.size() > 3 && starts_with(is, key)) found = true;
                }
                if (!found) continue;
                Value v = of_answer(yes);
                if (takes) {
                    if (equal != std::string::npos) v = of_text(w.substr(equal + 1));
                    else if (!lengthy && w.size() > 2) v = of_text(w.substr(2));
                    else if (i + 1 < words.size() && !(maybe && text_of(words[i + 1])[0] == '-')) v = words[++i];
                    else v = kNil;
                    if (kind == "Integer" && v.kind == Value::text) v = of_number(std::atoll(v.is.c_str()));
                    if (kind == "Array" && v.kind == Value::text) v = *text_method(v, "split", Given{{of_text(",")}, {}, kNil});
                }
                if (into) put(*into, of_symbol(called.empty() ? key.substr(1) : called), v);
                if (const Value block = spec.box->items.back(); block.kind != Value::nil) yield_to(block, {v});
                break;
            }
        }
        if (name.back() == '!') list.box->items = rest;
        return of_list(rest);
    }

    // ---- ENV, File, Dir and the rest of the library

    std::optional<Value> env_method(const std::string& name, const Given& given, const Node* node) {
        const Value a = given.at(0);
        if (name == "[]") return variable(text_of(a));
        if (name == "fetch") {
            const Value v = variable(text_of(a));
            return v.kind != Value::nil ? v : given.plain.size() > 1 ? given.plain[1] : given.block.kind != Value::nil ? yield_to(given.block, {a}) : Value();
        }
        if (name == "[]=" || name == "store") return set_variable(a, given.at(1)), given.at(1);
        if (name == "delete") {
            const Value v = variable(text_of(a));
            set_variable(a, kNil);
            return v;
        }
        if (one_of(name, {"key?", "has_key?", "include?", "member?"})) return variable(text_of(a)).kind == Value::unknown ? Value() : of_answer(variable(text_of(a)).kind != Value::nil);
        if (name == "update" || name == "merge!") {
            for (const auto& h : given.plain) set_variables(h);
            set_variables(of_hash(given.named));
            return Value(Value::foreign, "ENV");
        }
        if (name == "clear" || name == "replace") {
            environment_ = {}, environment_.empty = true;
            for (const std::string n : {"TZ", "LC_ALL"}) environment_.without.insert(n), environment_.from[n] = file_;
            if (name == "replace") {
                const Value h = given.named.empty() ? a : of_hash(given.named);
                if (h.kind != Value::hash) environment_ = {};
                else {
                    if (h.box->environment) environment_ = {};
                    set_variables(h);
                }
            }
            return Value(Value::foreign, "ENV");
        }
        if (one_of(name, {"reject!", "delete_if", "select!", "keep_if", "each", "each_pair", "each_key"}) && given.block.kind == Value::code) {
            for (const std::string n : {"TZ", "LC_ALL"}) {
                const Value v = variable(n);
                if (v.kind == Value::nil) continue;
                const auto is = answer(yield_to(given.block, {of_text(n), v}));
                if (name[0] == 'e' || !is) continue;
                if (*is == (name == "reject!" || name == "delete_if")) set_variable(of_text(n), kNil);
            }
            return Value(Value::foreign, "ENV");
        }
        return hash_method(all_variables(), name, given, node);
    }
    Value of_json(const Json& j, bool symbols) const {
        if (is_list(j)) {
            Values all;
            for (const auto& x : j.inside) all.push_back(of_json(x.second, symbols));
            return of_list(all);
        }
        if (!j.inside.empty()) {
            Value h = of_hash({});
            for (const auto& x : j.inside) h.box->pairs.emplace_back(symbols || x.first[0] == ':' ? of_symbol(x.first[0] == ':' ? x.first.substr(1) : x.first) : of_text(x.first), of_json(x.second, symbols));
            return h;
        }
        return j.null ? kNil : of_text(j.text);
    }
    std::optional<Value> foreign_method(const Value& of, const std::string& name, const Given& given, const FramePtr& f, const Node* node) {
        const std::string& is = of.is;
        const Value a = given.at(0);
        const std::string path = text_of(a);
        const bool sure = a.kind == Value::text && known(a);
        std::error_code ec;
        if (is == "ENV") return env_method(name, given, node);
        if (is == "Dir" || is == "FileList" || is == "Rake::FileList") {
            if (name == "chdir") return change_folder(a, given);
            if (name == "pwd" || name == "getwd") return of_text(at_);
            if (name == "exist?") return sure ? of_answer(fs::is_directory(place(path), ec)) : Value();
            if (name == "glob" || name == "[]" || name == "new") {
                Values all;
                const Value* base = given.option("base");
                for (const auto& p : given.plain)
                    for (const auto& one : p.kind == Value::list ? p.box->items : Values{p}) {
                        if (one.kind != Value::text) continue;
                        const auto found = glob(one.is, base ? place(text_of(*base)) : "");
                        if (!found) return Value();
                        all.insert(all.end(), found->begin(), found->end());
                    }
                const Value list = of_list(all);
                if (given.block.kind != Value::nil && is == "Dir") for (const auto& v : all) yield_to(given.block, {v});
                else if (given.block.kind != Value::nil) yield_to(given.block, {list});
                return list;
            }
            if (name == "children" || name == "entries" || name == "each_child") {
                const auto found = sure ? glob("*", place(path)) : std::nullopt;
                if (found && given.block.kind != Value::nil) for (const auto& v : *found) yield_to(given.block, {v});
                return found ? of_list(*found) : Value();
            }
            return std::nullopt;
        }
        if (is == "File" || is == "IO" || is == "Pathname") {
            if (name == "popen") {
                Given command = given;  // without the "r+"
                const size_t first = !command.plain.empty() && command.plain[0].kind == Value::hash ? 1 : 0;
                command.plain.resize(std::min(command.plain.size(), first + 1));
                const std::string text = start(command);
                return given.block.kind != Value::nil ? yield_to(given.block, {Value()}) : printed(text).kind == Value::text ? printed(text) : Value();
            }
            if (is == "Pathname" && name == "new") return a.kind == Value::text ? of_path(path) : Value();
            if (is == "Pathname" && (name == "pwd" || name == "getwd")) return of_path(at_);
            if (name == "join") {
                std::string all;
                for (const auto& p : given.plain) {
                    const std::string one = p.kind == Value::list ? text_of(*list_method(p, "join", Given{{of_text("/")}, {}, kNil}, nullptr)) : text_of(p);
                    if (&p != &given.plain[0]) {
                        while (!all.empty() && all.back() == '/') all.pop_back();
                        all += one.empty() || one[0] != '/' ? "/" : "";
                    }
                    all += one;
                }
                return of_text(all);
            }
            if (name == "expand_path" || name == "absolute_path" || name == "realpath") {
                std::string from = given.plain.size() > 1 && given.plain[1].kind != Value::nil ? place(text_of(given.plain[1])) : at_;
                // File.expand_path("..", __FILE__): the file counts as a folder
                return starts_with(path, "~") ? Value() : of_text(place(path, from));
            }
            if (name == "dirname") return of_text(folder_name(path));
            if (name == "basename") {
                std::string b = base_of(path);
                const std::string end = text_of(given.at(1));
                if (end == ".*") b = b.substr(0, b.find_last_of('.') == 0 ? b.size() : b.find_last_of('.'));
                else if (!end.empty() && ends_with(b, end)) b.resize(b.size() - end.size());
                return of_text(b);
            }
            if (name == "extname") return of_text(fs::path(path).extension().string());
            if (one_of(name, {"exist?", "exists?", "file?", "directory?", "readable?", "executable?", "symlink?", "zero?"})) {
                if (!sure) return Value();
                const std::string at = place(path);
                if (at.find('\1') != std::string::npos) return Value();
                return of_answer(name == "directory?" ? fs::is_directory(at, ec) : name == "file?" ? fs::is_regular_file(at, ec) : name == "symlink?" ? fs::is_symlink(at, ec) : fs::exists(at, ec));
            }
            if (name == "read" || name == "readlines" || name == "foreach" || name == "binread" || name == "open" || name == "new") {
                const std::string at = sure ? place(path) : "";
                const bool reads = name[0] != 'o' && name != "new";
                const Value text = !at.empty() && at.find('\1') == std::string::npos && is_file(at) ? of_text(text_of_file(at)) : Value();
                if (!reads) return given.block.kind != Value::nil ? yield_to(given.block, {Value()}) : Value();
                if (name == "read" || name == "binread" || text.kind != Value::text) return text;
                return text_method(text, name == "foreach" ? "each_line" : "lines", given);
            }
            return std::nullopt;
        }
        if (is == "Shellwords" || is == "Shell") {
            if (name == "escape" || name == "shellescape") return of_text(escaped(path));
            if (name == "join" || name == "shelljoin") return a.kind == Value::list ? list_method(a, "shelljoin", {}, node) : Value();
            if (name == "split" || name == "shellsplit" || name == "shellwords") return sure ? of_words(split_words(path)) : Value();
        }
        if (is == "RbConfig" && name == "ruby") return of_text("ruby");
        if (is == "Gem" && name == "ruby") return of_text("ruby");
        if (is == "RbConfig::CONFIG" && name == "[]") return path == "host_os" ? of_text("linux-gnu") : path == "ruby_install_name" || path == "RUBY_INSTALL_NAME" ? of_text("ruby") : path == "EXEEXT" ? of_text("") : path == "bindir" ? of_text("/usr/bin") : Value();
        if (is == "Gem" && name == "win_platform?") return of_answer(false);
        if (is == "Gem::Version" && (name == "new" || name == "create")) return Value();
        if (is == "OptionParser" && name == "new") {
            const Value o = boxed(Value::object, "OptionParser");
            if (given.block.kind != Value::nil) yield_to(given.block, {o});
            return o;
        }
        if (is == "OpenStruct" && name == "new") {
            const Value o = boxed(Value::object, "OpenStruct");
            for (const auto& [k, v] : a.kind == Value::hash ? a.box->pairs : given.named) o.box->names["@" + text_of(k)] = v;
            return o;
        }
        if ((is == "Struct" && name == "new") || (is == "Data" && name == "define")) {
            const Value type = boxed(Value::type);
            for (const auto& v : given.plain)
                if (v.kind == Value::symbol) type.box->order.push_back(v.is), type.box->fields.insert(v.is);
            if (given.block.kind == Value::code) define_in(type, given.block);
            return type;
        }
        if ((is == "Class" || is == "Module") && name == "new") {
            const Value type = boxed(Value::type);
            if (a.kind == Value::type) type.box->above = a.box;
            if (given.block.kind == Value::code) define_in(type, given.block);
            return type;
        }
        if (is == "Hash" && name == "new") {
            Value h = of_hash({});
            h.box->other = given.block.kind != Value::nil ? given.block : a;
            return h;
        }
        if (is == "Hash" && name == "[]") return a.kind == Value::list ? list_method(a, "to_h", {}, node) : a.kind == Value::hash ? a : of_hash(given.named);
        if ((is == "Array" || is == "Set") && (name == "new" || name == "[]")) {
            if (name == "[]") return of_list(given.plain);
            if (a.kind == Value::list) return copy(a);
            Values all;
            for (long long i = 0; a.kind == Value::number && i < std::min(a.n, 1000LL); ++i) all.push_back(given.block.kind != Value::nil ? yield_to(given.block, {of_number(i)}) : given.at(1));
            return of_list(all);
        }
        if (is == "String" && name == "new") return of_text(path);
        if (is == "Regexp") {
            if (name == "new") return a.kind == Value::regex ? a : Value(Value::regex, path);
            if (name == "escape") return of_text(std::regex_replace(path, std::regex(R"([.^$|()\[\]{}*+?\\])"), "\\$&"));
            return Value();
        }
        if (is == "YAML" || is == "JSON" || is == "Psych" || is == "Oj" || is == "MultiJson") {
            const bool file = ends_with(name, "_file") || ends_with(name, "_file!");
            if (starts_with(name, "load") || starts_with(name, "safe_load") || starts_with(name, "unsafe_load") || starts_with(name, "parse")) {
                std::string text = path;
                if (file) {
                    if (!sure || !is_file(place(path))) return Value();
                    text = text_of_file(place(path));
                }
                if (text.find('\1') != std::string::npos) return Value();
                const Value* symbols = given.option("symbolize_names");
                return of_json(is == "YAML" || is == "Psych" ? parse_yaml(text) : parse_json(text), symbols && symbols->n);
            }
            return Value();
        }
        if ((is == "Thread" || is == "Ractor" || is == "Fiber" || is == "Concurrent::Future" || is == "Enumerator") && one_of(name, {"new", "start", "fork", "execute"})) return given.block.kind != Value::nil ? yield_to(given.block, given) : Value();
        if (is == "Proc" && name == "new") return given.block;
        if (is == "Kernel" || is == "Process" || is == "Open3") return Value();
        if (is == "Dir" && name == "mktmpdir") return given.block.kind != Value::nil ? yield_to(given.block, {Value()}) : Value();
        if (starts_with(is, "Rake") || ends_with(is, "RakeTask") || ends_with(is, "TestTask") || ends_with(is, "::Task")) {
            if (auto v = rake_object(is, name, given, f, node)) return v;
        }
        if (name == "load_tasks" && start_.rake) return load_tasks(), Value();
        if (name == "new" && given.block.kind == Value::nil && is.find("Error") != std::string::npos) {
            const Value e = boxed(Value::object, is);
            e.box->names["@message"] = a;
            return e;
        }
        return std::nullopt;
    }
    void define_in(const Value& type, const Value& block) {
        const FramePtr inside = new_frame();
        inside->outer = block.box->around, inside->self = type, inside->nesting = block.box->around->nesting;
        inside->nesting.push_back(type);
        const std::string before = std::exchange(file_, block.box->place);
        eval(block.box->node->kids[1], inside);
        file_ = before;
    }

    // ---- Rake

    void load_tasks() {
        if (const auto found = glob("lib/tasks/**/*.rake"))
            for (const auto& f : *found) run_file(place(f.is));
    }
    // "a", :a, [:a, "b"]
    void needs_of(const Value& v, RakeTask& task) {
        if (v.kind == Value::list) for (const auto& x : v.box->items) needs_of(x, task);
        else if (v.kind == Value::task) task.needs.emplace_back("rake:" + v.is, "");
        else if (v.kind == Value::text || v.kind == Value::symbol) task.needs.emplace_back(v.is, scope_);
    }
    RakeTask& new_task(const Given& given, bool file) {
        Value head = given.at(0), needs = kNil;
        Words names;
        if (given.plain.empty() && !given.named.empty()) head = given.named[0].first, needs = given.named[0].second;
        else {
            // task :a, [:b] => [:c]   and   task :a, :b, needs: ...
            for (size_t i = 1; i < given.plain.size(); ++i)
                for (const auto& n : items_of(given.plain[i]).value_or(Values{given.plain[i]}))
                    if (n.kind == Value::symbol || n.kind == Value::text) names.push_back(n.is);
            for (const auto& [k, v] : given.named) {
                if (k.kind == Value::list) for (const auto& n : k.box->items) names.push_back(text_of(n));
                else if (k.kind == Value::symbol && k.is != "needs") names.push_back(k.is);
                needs = v;
            }
        }
        const std::string name = (file ? "" : scope_) + text_of(head);
        RakeTask& task = rake_[name];
        task.name = name, task.file |= file;
        if (!names.empty()) task.given = names;
        needs_of(needs, task);
        if (given.block.kind != Value::nil) task.does.emplace_back(given.block, file_);
        return task;
    }
    std::optional<Value> rake_word(const std::string& name, const Given& given, const Node* node) {
        if (name == "task" || name == "multitask") return Value(Value::task, new_task(given, false).name);
        if (name == "file" || name == "file_create") return Value(Value::task, new_task(given, true).name);
        if (name == "directory") return new_task(given, true), kNil;
        if (name == "namespace") {
            const std::string before = scope_;
            scope_ += text_of(given.at(0)) + ":";
            yield_to(given.block, {});
            scope_ = before;
            return Value();
        }
        if (name == "import") {
            for (const auto& v : given.plain)
                for (const auto& p : items_of(v).value_or(Values{v}))
                    if (known(p)) imports_.push_back(place(text_of(p)));
            return kNil;
        }
        if (name == "rule") {
            const Value head = given.named.empty() ? given.at(0) : given.named[0].first;
            const Value from = given.named.empty() ? kNil : given.named[0].second;
            rules_.push_back({head, {items_of(from).value_or(Values{from}), given.block}});
            return kNil;
        }
        if (name == "load_tasks" || (name == "load_tasks_from")) return load_tasks(), kNil;
        (void)node;
        return std::nullopt;
    }
    std::optional<Value> rake_object(const std::string& is, const std::string& name, const Given& given, const FramePtr& f, const Node* node) {
        const Value a = given.at(0);
        if (is == "Rake" || is == "Rake.application") {
            if (name == "application") return Value(Value::foreign, "Rake.application");
            if (name == "original_dir") return of_text(start_.folder);
            if (name == "[]" || name == "lookup") return known(a) ? Value(Value::task, text_of(a)) : Value();
            if (name == "invoke_task") return known(a) ? (top_level(text_of(a)), kNil) : Value();
            if (name == "load_rakefile" || name == "init" || name == "top_level" || name == "run") return Value();
            if (name == "add_import") return rake_word("import", given, node);
            if (name == "tasks") return Value();
            return std::nullopt;
        }
        if (is == "Rake::Task" || is == "Rake::FileTask") {
            if (name == "[]") return known(a) ? Value(Value::task, text_of(a)) : Value();
            if (name == "task_defined?") return known(a) ? rake_.count(text_of(a)) ? of_answer(true) : Value() : Value();
            if (name == "tasks") {
                Values all;
                for (const auto& [n, t] : rake_) all.push_back(Value(Value::task, n));
                return of_list(all);
            }
            if (name == "define_task") return rake_word("task", given, node);
            return Value();
        }
        if (is == "Rake::DSL" || is == "Rake::FileUtilsExt") return std::nullopt;
        if (name == "new" || name == "create") {
            // Rake::TestTask.new(:test) { |t| ... }, RSpec::Core::RakeTask.new(:spec) and the like
            Given head = given;
            head.block = kNil;
            const bool ruby = is == "Rake::TestTask" || is == "Minitest::TestTask", rspec = is.find("RSpec") != std::string::npos;
            if (head.plain.empty() && head.named.empty()) head.plain = {of_symbol(rspec ? "spec" : ends_with(is, "TestTask") ? "test" : is.substr(0, is.find(':')))};
            RakeTask& task = new_task(head, false);
            const std::string called = task.name;
            const Value t = boxed(Value::object, "test task");
            if (given.block.kind == Value::code) {
                yield_to(given.block, {t});
            }
            if (!ruby && !rspec) {
                rake_[called].tests = is.find("Test") != std::string::npos || is.find("Spec") != std::string::npos || is.find("Cucumber") != std::string::npos;
                return Value();
            }
            Value tests = boxed(Value::object, ruby ? "ruby tests" : "rspec");
            tests.box->items = {t};
            rake_[called].does.emplace_back(tests, file_);
            (void)f;
            return Value();
        }
        return std::nullopt;
    }
    // What Rake::TestTask and RSpec::Core::RakeTask start
    void start_tests(const Value& what) {
        const auto& names = what.box->items[0].box->names;
        const auto get_text = [&](const char* name) {
            const auto is = names.find(name);
            return is == names.end() || is->second.kind == Value::nil || (is->second.kind == Value::list && is->second.box->items.empty()) ? kNil : is->second;
        };
        const auto words_of = [&](const Value& v) {
            Words all;
            for (const auto& x : items_of(v).value_or(Values{v})) all.push_back(text_of(x));
            return v.kind == Value::nil ? Words() : all;
        };
        if (what.is == "rspec") {
            std::string text = "rspec";
            for (const auto& w : words_of(get_text("rspec_opts"))) text += " " + w;
            const Value p = get_text("pattern");
            for (const auto& w : words_of(p)) text += " " + in_quotes({w});
            return start(text, at_);
        }
        Words words = {"ruby"};
        const Words libs = words_of(get_text("libs"));
        for (const auto& l : libs) words.push_back("-I" + l);
        if (libs.empty()) words.push_back("-Ilib");
        words.push_back("-Itest");
        Value files = get_text("test_files");
        if (files.kind != Value::list) {
            Values all;
            Value patterns = get_text("pattern");
            if (patterns.kind == Value::nil) patterns = get_text("test_globs");
            if (patterns.kind == Value::nil) patterns = of_words({"test/test*.rb", "test/**/*_test.rb", "test/**/test_*.rb"});
            for (const auto& p : items_of(patterns).value_or(Values{patterns}))
                if (const auto found = glob(text_of(p))) all.insert(all.end(), found->begin(), found->end());
            files = of_list(all);
        }
        std::set<std::string> seen;
        for (const auto& one : files.box->items)
            if (seen.size() < 200 && known(one) && seen.insert(text_of(one)).second) words.push_back("-r./" + fs::path(place(text_of(one))).lexically_relative(at_).string());
        words.push_back("-e"), words.push_back("1");
        start(in_quotes(words), at_);
    }

    RakeTask* task_named(const std::string& name, std::string scope) {
        if (starts_with(name, "rake:")) return rake_.count(name.substr(5)) ? &rake_[name.substr(5)] : nullptr;
        if (starts_with(name, "^")) return task_named(name.substr(1), "");
        for (;;) {
            if (const auto is = rake_.find(scope + name); is != rake_.end()) return &is->second;
            if (scope.empty()) return nullptr;
            scope.pop_back();
            const size_t i = scope.rfind(':');
            scope = i == std::string::npos ? "" : scope.substr(0, i + 1);
        }
    }
    static std::string scope_of(const std::string& name) { return name.find(':') == std::string::npos ? "" : name.substr(0, name.rfind(':') + 1); }

    void run_task(const std::string& name, const std::string& scope, const Values& given, const std::string& of = "", bool again = false) {
        const Deeper deeper(depth_);
        if (name.find('\1') != std::string::npos) {
            // Rake::Task["test:#{name}"]: every one that it could be
            const auto parts = name.find('\1');
            Words all;
            for (const auto& [n, t] : rake_)
                if (starts_with(n, name.substr(0, parts)) && ends_with(n, name.substr(name.rfind('\1') + 1)) && n.size() + 2 > name.size()) all.push_back(n);
            for (const auto& n : all) run_task(n, "", given);
            return;
        }
        RakeTask* task = task_named(name, scope);
        if (task && task->name == of && !again) task = task_named(name, "");  // "task x: :x" in a namespace means the one outside
        if (!task) {
            if (from_rule(name)) return;
            std::error_code ec;
            // A task of a gem, which can run tests with what ENV has now
            if (!fs::exists(place(name), ec) && (name.find("test") != std::string::npos || name.find("spec") != std::string::npos)) tests_here();
            return;
        }
        if (task->done && !again) return;
        task->done = true;
        const RakeTask is = *task;
        std::error_code ec;
        const bool there = is.file && fs::exists(place(is.name), ec);
        for (const auto& [need, in] : is.needs) {
            // Arguments go on to the tasks with the same names.
            Values more;
            if (const RakeTask* next = task_named(need, in))
                for (const auto& n : next->given) {
                    const auto i = std::find(is.given.begin(), is.given.end(), n);
                    more.push_back(i == is.given.end() || static_cast<size_t>(i - is.given.begin()) >= given.size() ? kNil : given[static_cast<size_t>(i - is.given.begin())]);
                }
            run_task(need, in, more, is.name);
        }
        if (there && is.needs.empty()) return;
        if (is.tests) tests_here();
        run_actions(is, given);
    }
    void run_actions(const RakeTask& task, const Values& given) {
        const Value self(Value::task, task.name);
        Value args = boxed(Value::object, "rake arguments");
        args.box->type = arguments_type(task, given);
        for (size_t i = 0; i < task.given.size(); ++i)
            if (i < given.size() && given[i].kind != Value::nil) args.box->names["@" + task.given[i]] = given[i];
        args.box->items = given;
        const std::string scope = std::exchange(scope_, "");
        for (const auto& [does, file] : task.does) {
            const std::string before = std::exchange(file_, file);
            if (does.kind == Value::object) start_tests(does);
            else
                try {
                    yield_to(does, {self, args});
                } catch (const BlockLeft&) {
                }
            file_ = before;
        }
        scope_ = scope;
    }
    // A class for `args`, whose methods are the names of the arguments
    Value arguments_type(const RakeTask& task, const Values&) const {
        const Value type = boxed(Value::type, "Rake::TaskArguments");
        for (const auto& n : task.given) type.box->fields.insert(n);
        return type;
    }
    std::optional<Value> arguments_method(const Value& of, const std::string& name, const Given& given, const Node* node) {
        auto& names = of.box->names;
        if (name == "[]" || name == "fetch") {
            const auto is = names.find("@" + text_of(given.at(0)));
            return is != names.end() ? is->second : name == "fetch" ? given.plain.size() > 1 ? given.plain[1] : yield_to(given.block, {given.at(0)}) : kNil;
        }
        if (name == "with_defaults") {
            for (const auto& [k, v] : given.at(0).kind == Value::hash ? given.at(0).box->pairs : given.named) names.emplace("@" + text_of(k), v), of.box->type.box->fields.insert(text_of(k));
            return of;
        }
        if (name == "extras") return of_list(of.box->items.size() > of.box->type.box->fields.size() ? Values(of.box->items.begin() + static_cast<long>(of.box->type.box->fields.size()), of.box->items.end()) : Values());
        if (name == "to_a") return of_list(of.box->items);
        Value h = of_hash({});
        for (const auto& [k, v] : names) h.box->pairs.emplace_back(of_symbol(k.substr(1)), v);
        if (name == "to_h" || name == "to_hash") return h;
        if (one_of(name, {"key?", "has_key?", "each", "values_at", "slice", "empty?"})) return hash_method(h, name, given, node);
        return kNil;
    }
    bool from_rule(const std::string& name) {
        for (const auto& [head, rest] : rules_) {
            const bool is = head.kind == Value::regex ? fits(head, of_text(name)).value_or(false) : head.kind == Value::text && (head.is.find('*') != std::string::npos || head.is.find('%') != std::string::npos ? fits_glob(changed(head.is, "%", "*"), name) : ends_with(name, head.is));
            if (!is) continue;
            RakeTask task;
            task.name = name, task.file = true;
            bool all = true;
            for (const auto& from : rest.first) {
                std::string source;
                if (from.kind == Value::nil) continue;
                if (from.kind == Value::code) source = text_of(yield_to(from, {of_text(name)}));
                else source = from.is[0] == '.' ? fs::path(name).replace_extension(from.is).string() : changed(from.is, "%n", fs::path(name).stem().string());
                std::error_code ec;
                if (!fs::exists(place(source), ec) && !rake_.count(source)) all = false;
                if (task.source.empty()) task.source = source;
                task.needs.emplace_back(source, "");
            }
            if (!all) continue;
            task.does.emplace_back(rest.second, file_);
            rake_[name] = task;
            run_task(name, "", {});
            return true;
        }
        return false;
    }
    std::optional<Value> task_method(const Value& of, const std::string& name, const Given& given) {
        if (name == "invoke" || name == "execute" || name == "invoke_with_call_chain") {
            Values all = given.plain;
            if (name == "execute" && given.at(0).kind == Value::object) all = given.plain[0].box->items;
            const auto is = task_named(of.is, "");
            if (name == "execute" && is) run_actions(RakeTask(*is), all);
            else run_task(of.is, "", all);
            return Value();
        }
        if (name == "name" || name == "to_s") return of_text(of.is);
        RakeTask* task = task_named(of.is, "");
        if (name == "reenable") return task ? (task->done = false, kNil) : kNil;
        if (name == "enhance") {
            if (!task) task = &rake_[of.is], task->name = of.is;
            for (const auto& v : given.plain) needs_of(v, *task);
            for (const auto& [k, v] : given.named) needs_of(v, *task);
            if (given.block.kind != Value::nil) task->does.emplace_back(given.block, file_);
            return of;
        }
        if (name == "clear" || name == "clear_actions" || name == "clear_prerequisites") {
            if (task && name != "clear_prerequisites") task->does.clear(), task->tests = false;
            if (task && name != "clear_actions") task->needs.clear();
            return of;
        }
        if (name == "prerequisites" || name == "sources" || name == "prereqs" || name == "source") {
            Words all;
            if (task) for (const auto& [n, s] : task->needs) all.push_back(n);
            if (name == "source") return all.empty() ? kNil : of_text(all[0]);
            return of_words(all);
        }
        if (name == "application") return Value(Value::foreign, "Rake.application");
        if (one_of(name, {"already_invoked", "needed?"})) return Value();
        return Value();
    }
    // "name[a,b]"
    void top_level(const std::string& text) {
        const size_t open = text.find('[');
        Values given;
        if (open != std::string::npos && text.back() == ']') {
            std::string one;
            for (const char c : text.substr(open + 1, text.size() - open - 2) + ",")
                if (c != ',') one += c;
                else given.push_back(trimmed(one).empty() ? kNil : of_text(trimmed(one))), one.clear();
        }
        run_task(text.substr(0, open), "", given);
    }
    void rake() {
        Words names, first;
        std::string file, library = "rakelib";
        std::vector<std::pair<std::string, std::string>> set;
        const Words& words = start_.arguments;
        for (size_t i = 0; i < words.size(); ++i) {
            const std::string& w = words[i];
            std::string value;
            if (option(words, i, {"-f", "--rakefile"}, value)) file = value;
            else if (option(words, i, {"-C", "--directory"}, value)) at_ = place(value);
            else if (option(words, i, {"-r", "--require"}, value)) first.push_back(value);
            else if (option(words, i, {"-I", "--libdir"}, value)) load_path_.box->items.push_back(of_text(place(value)));
            else if (option(words, i, {"-R", "--rakelibdir", "--rakelib"}, value)) library = value;
            else if (option(words, i, {"-e", "--execute", "-E", "--execute-continue", "-p", "--execute-print"}, value)) return run_code(value, "-e");
            else if (w == "-T" || w == "-P" || w == "-n" || w == "--tasks" || w == "--prereqs" || w == "--dry-run" || w == "-D" || w == "-W" || w == "-h" || w == "--help" || w == "-V" || w == "--version") return;
            else if (w == "-j" && i + 1 < words.size() && words[i + 1].find_first_not_of("0123456789") == std::string::npos) ++i;
            else if (w[0] == '-') continue;
            else if (const size_t equal = w.find('='); equal != std::string::npos && equal > 0 && w.find('[') > equal) set.emplace_back(w.substr(0, equal), w.substr(equal + 1));
            else names.push_back(w);
        }
        if (file.empty())
            for (std::string folder = at_;; folder = folder_name(folder)) {
                std::set<std::string> there;  // macOS finds a Rakefile as "rakefile" too
                std::error_code ec;
                for (auto it = fs::directory_iterator(folder, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) there.insert(it->path().filename().string());
                for (const char* name : {"rakefile", "Rakefile", "rakefile.rb", "Rakefile.rb"})
                    if (file.empty() && there.count(name) && is_file(fs::path(folder) / name)) file = name, at_ = folder;
                if (!file.empty() || folder == "/" || folder == "." || folder.empty()) break;
            }
        if (file.empty()) return;
        file_ = place(file);
        for (const auto& [name, value] : set) set_variable(of_text(name), of_text(value));
        for (const auto& f : first) load(f, true, nullptr);
        run_file(place(file));
        for (std::string at = library; !at.empty();) {
            const size_t colon = at.find(':');
            if (const auto found = glob(at.substr(0, colon) + "/*.rake"))
                for (const auto& f : *found) run_file(place(f.is));
            at = colon == std::string::npos ? "" : at.substr(colon + 1);
        }
        for (size_t i = 0; i < imports_.size(); ++i)
            if (is_file(imports_[i]) && loaded_.insert(imports_[i]).second) {
                const std::string one = imports_[i];
                run_file(one);
            }
        if (names.empty()) names = {"default"};
        for (const auto& n : names) top_level(n);
    }

    const RubyStart& start_;
    const Outside& outside_;
    RubyRun out_;
    std::map<std::string, std::unique_ptr<RubyProgram>> programs_;
    std::deque<Node> own_nodes_;
    std::vector<bool> choices_;
    std::vector<const Node*> asked_;
    std::vector<Task> tasks_;
    long steps_ = 0;

    // Of one way
    Value object_, main_, argv_, load_path_, last_match_, raised_;
    std::map<std::string, Value> globals_;
    Environment environment_;
    std::string at_, file_;
    std::set<std::string> loaded_;
    Values at_the_end_;
    int depth_ = 0, guards_ = 0;
    bool tests_ = false;
    std::map<std::string, RakeTask> rake_;
    std::vector<std::pair<Value, std::pair<Values, Value>>> rules_;
    Words imports_;
    std::string scope_;  // the namespace, "a:b:"
};

}  // namespace

RubyRun ruby_commands(const RubyStart& start, const Outside& outside) { return Runner(start, outside).all(); }

}  // namespace rse
