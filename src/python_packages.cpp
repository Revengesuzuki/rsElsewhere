// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

// Small stand-ins for Invoke and doit, which run the functions of tasks.py and dodo.py. python_script.cpp goes through
// them like through any other file. It adds _parameters(function), _names(module), _is_file(path), _load(file) and _settings(dict).
#include "python_script.hpp"

#include <map>
#include <set>

namespace rse {

namespace {

constexpr const char* kInvoke = R"py(
import os, sys, subprocess, json, yaml

class Result:
    ok = True
    failed = False
    exited = 0
    return_code = 0
    stderr = ""
    def __init__(self, out):
        self.stdout = out

class Exit(Exception):
    pass

def _merged(a, b):
    out = dict(a)
    for k, v in b.items():
        if isinstance(v, dict) and isinstance(out.get(k), dict):
            out[k] = _merged(out[k], v)
        else:
            out[k] = v
    return out

class _Inside:
    def __init__(self, all, one):
        self.all = all
        self.one = one
    def __enter__(self):
        self.all.append(self.one)
    def __exit__(self, *rest):
        self.all.pop()

class Context:
    def __init__(self, config=None):
        self._dirs = []
        self._before = []
        everything = _merged({"run": {"env": {}}}, config or {})
        self.config = _settings(everything)
        for k in everything:
            if k not in ("run", "sudo"):
                setattr(self, k, getattr(self.config, k))
    def run(self, command, env=None, replace_env=False, **more):
        parts = []
        if self._dirs:
            at = self._dirs[0]
            for d in self._dirs[1:]:
                at = d if d.startswith("/") else at + "/" + d
            parts.append("cd " + at)
        parts += self._before
        parts.append(command)
        own = env if env is not None else self.config.run.env
        return Result(subprocess.run(" && ".join(parts), shell=True, env=own if replace_env and own else {**os.environ, **own}, capture_output=True, text=True).stdout)
    def sudo(self, command, **more):
        return self.run("sudo " + command, **more)
    def cd(self, path):
        return _Inside(self._dirs, str(path))
    def prefix(self, command):
        return _Inside(self._before, command)

def run(command, **more):
    return Context().run(command, **more)

class Task:
    def __init__(self, body, name=None, aliases=(), pre=(), post=(), default=False, positional=None, optional=(), iterable=(), **more):
        self.body = body
        self.name = name or body.__name__
        self.aliases = list(aliases or ())
        self.pre = list(pre or ())
        self.post = list(post or ())
        self.default = default
        self.positional = positional
        self.optional = list(optional or ())
        self.iterable = list(iterable or ())
        self.ran = False
    def __call__(self, *given, **named):
        return self.body(*given, **named)

def task(*given, **named):
    if len(given) == 1 and not isinstance(given[0], Task) and not isinstance(given[0], Call):
        return Task(given[0], **named)
    if given:
        named["pre"] = list(given)
    return lambda body: Task(body, **named)

class Call:
    def __init__(self, task, given, named):
        self.task = task
        self.given = given
        self.named = named

def call(task, *given, **named):
    return Call(task, given, named)

class Collection:
    def __init__(self, *given, **named):
        self.name = None
        self.tasks = {}
        self.inner = {}
        self.first = None
        self.settings = {}
        given = list(given)
        if given and isinstance(given[0], str):
            self.name = given.pop(0)
        for one in given:
            self._add(one, None)
        for name, one in named.items():
            self._add(one, name)
    def _add(self, one, name):
        if isinstance(one, Task):
            self.add_task(one, name)
        else:
            self.add_collection(one, name)
    def add_task(self, task, name=None, aliases=None, default=None):
        name = (name or task.name).replace("_", "-")
        self.tasks[name] = task
        for other in task.aliases + list(aliases or ()):
            self.tasks[other.replace("_", "-")] = task
        if default or (default is None and task.default):
            self.first = name
    def add_collection(self, one, name=None, default=None):
        if not isinstance(one, Collection):
            one = Collection.from_module(one)
        name = (name or one.name).replace("_", "-")
        self.inner[name] = one
        if default:
            self.first = name
    def configure(self, settings):
        self.settings = _merged(self.settings, settings)
    @classmethod
    def from_module(cls, module, name=None, config=None, **more):
        names = dict(_names(module))
        own = names.get("ns") or names.get("namespace")
        name = name or module.__name__.split(".")[-1]
        if own is not None and isinstance(own, Collection):
            out = Collection(own.name or name)
            out.tasks, out.inner, out.first, out.settings = own.tasks, own.inner, own.first, own.settings
        else:
            out = Collection(name)
            for one in names.values():
                if isinstance(one, Task):
                    out.add_task(one)
        if config:
            out.configure(config)
        return out
    def find(self, name):
        if not name:
            return self.find(self.first) if self.first else (None, {})
        if name in self.tasks:
            return self.tasks[name], self.settings
        front, _, rest = name.partition(".")
        if front in self.inner:
            found, settings = self.inner[front].find(rest)
            return found, _merged(settings, self.settings)
        return None, {}

def _file(folder, name):
    for end in (name + ".py", name + "/__init__.py"):
        if _is_file(os.path.join(folder, end)):
            return os.path.join(folder, end)
    return None

def _config(folder):
    for end in ("yaml", "yml", "json", "py"):
        file = os.path.join(folder, "invoke." + end)
        if _is_file(file):
            if end == "py":
                return {k: v for k, v in _names(_load(file)) if not k.startswith("__")}
            return (json if end == "json" else yaml).load(open(file).read()) or {}
    return {}

def _parsed(task, words):
    parameters = _parameters(task.body)[1:]
    names = [p[0] for p in parameters]
    taken = [n for n in names if len(n) == 1]
    flags = {}
    given = {}
    for name in names:
        if len(name) == 1:
            flags["-" + name] = name
            continue
        flags["--" + name.replace("_", "-")] = name
        for c in name:
            if c != "_" and c not in taken:
                taken.append(c)
                flags["-" + c] = name
                break
    usual = {p[0]: p[2] for p in parameters if p[1]}
    waiting = list(task.positional) if task.positional is not None else [n for n in names if n not in usual and n not in task.iterable]
    for name in task.iterable:
        given[name] = []
    def put(name, value):
        if name in task.iterable:
            given[name].append(value)
        elif isinstance(usual.get(name), int):
            given[name] = int(value)
        else:
            given[name] = value
    while words:
        w = words[0]
        if not w.startswith("-"):
            if not waiting:
                break
            put(waiting.pop(0), words.pop(0))
            continue
        words.pop(0)
        front, equals, value = w.partition("=")
        if front.startswith("--no-") and front not in flags and "--" + front[5:] in flags:
            given[flags["--" + front[5:]]] = False
            continue
        if front not in flags and not w.startswith("--") and w[:2] in flags:
            front, equals, value = w[:2], "=", w[2:]
        if front not in flags:
            continue
        name = flags[front]
        if name in waiting:
            waiting.remove(name)
        if usual.get(name) is True or usual.get(name) is False:
            given[name] = True
        elif equals:
            put(name, value)
        elif name in task.optional and (not words or words[0].startswith("-")):
            given[name] = True
        elif words:
            put(name, words.pop(0))
    return given

def _run(task, given, named, config):
    if task.ran and not given and not named:
        return
    task.ran = True
    for one in task.pre:
        _run_call(one, config)
    task.body(Context(config), *given, **named)
    for one in task.post:
        _run_call(one, config)

def _run_call(one, config):
    if isinstance(one, Call):
        _run(one.task, one.given, one.named, config)
    else:
        _run(one, [], {}, config)

def _main():
    words = sys.argv[1:]
    name = "tasks"
    folder = os.getcwd()
    while words and words[0].startswith("-"):
        w = words.pop(0)
        front, _, value = w.partition("=")
        if front in ("-l", "--list", "-h", "--help", "-V", "--version", "--print-completion-script", "--complete"):
            return
        if front in ("-c", "--collection", "-r", "--search-root", "-f", "--config", "-F", "--list-format", "-D", "--list-depth", "-T", "--command-timeout"):
            if not value and words:
                value = words.pop(0)
            if front in ("-c", "--collection"):
                name = value
            if front in ("-r", "--search-root"):
                folder = os.path.abspath(value)
    while not _file(folder, name):
        if folder == os.path.dirname(folder):
            return
        folder = os.path.dirname(folder)
    module = _load(_file(folder, name))
    all = Collection.from_module(module)
    config = _config(folder)
    calls = []
    while words:
        task, settings = all.find(words.pop(0))
        if task is None:
            continue
        calls.append((task, _parsed(task, words), _merged(settings, config)))
    if not calls:
        task, settings = all.find(None)
        if task is not None:
            calls.append((task, {}, _merged(settings, config)))
    for task, given, settings in calls:
        _run(task, [], given, settings)
)py";

constexpr const char* kDoit = R"py(
import os, sys, subprocess, fnmatch

_variables = {}

def get_var(name, otherwise=None):
    return _variables.get(name, otherwise)

def create_after(*given, **named):
    return lambda f: f

def get_initial_workdir():
    return os.getcwd()

class CmdAction:
    def __init__(self, action, task=None, save_out=None, shell=True, **more):
        self.action = action
        self.shell = shell
        self.more = {k: v for k, v in more.items() if k in ("cwd", "env")}

class Interactive(CmdAction):
    pass

class LongRunning(CmdAction):
    pass

def _all_tasks(names):
    out = {}
    def add(name, one):
        out[name] = one
        for target in one.get("targets") or ():
            _made[str(target)] = name
    for name, f in names.items():
        if not name.startswith("task_"):
            continue
        base = name[5:]
        made = f()
        if isinstance(made, dict):
            add(made.get("basename") or base, made)
            continue
        for one in made or ():
            if not isinstance(one, dict):
                continue
            own = one.get("basename") or base
            if one.get("name") is None:
                add(own, one)
                continue
            out.setdefault(own, {"actions": [], "task_dep": []})
            add(own + ":" + str(one["name"]), one)
            out[own]["task_dep"].append(own + ":" + str(one["name"]))
    return out

_made = {}

def _shell(text, values, how, **more):
    if how != "new" and "%(" in text:
        text = text % values
    if how in ("new", "both"):
        text = text.format(**values)
    subprocess.run(text, shell=True, **more)

def _act(action, task, values, how):
    if isinstance(action, CmdAction):
        text = action.action
        if callable(text):
            text = _called(text, [], {}, values)
        if isinstance(text, str) and action.shell:
            _shell(text, values, how, **action.more)
        else:
            subprocess.run(text, shell=action.shell, **action.more)
    elif isinstance(action, str):
        _shell(action, values, how)
    elif callable(action):
        _called(action, [], {}, values)
    elif action and callable(action[0]):
        _called(action[0], list(action[1]) if len(action) > 1 else [], dict(action[2]) if len(action) > 2 else {}, values)
    elif action:
        subprocess.run([str(a) for a in action])

def _called(f, given, named, values):
    names = [p[0] for p in _parameters(f)]
    for n in names[len(given):]:
        if n in values and n not in named:
            named[n] = values[n]
    return f(*given, **named)

def _go(names, words, how="old"):
    config = names.get("DOIT_CONFIG") or {}
    how = config.get("action_string_formatting", "old")
    tasks = _all_tasks(names)
    done = []
    late = []
    single = "-s" in words or "--single" in words
    def go(name, given):
        if name in done or name not in tasks:
            return
        done.append(name)
        task = tasks[name]
        if not single:
            for other in task.get("task_dep") or ():
                for n in [n for n in tasks if fnmatch.fnmatch(n, other)] if "*" in other else [other]:
                    go(n, {})
            for file in task.get("file_dep") or ():
                if str(file) in _made:
                    go(_made[str(file)], {})
        for other in task.get("setup") or ():
            go(other, {})
        values = {p["name"]: p.get("default") for p in task.get("params") or ()}
        values.update(given)
        values["targets"] = [str(t) for t in task.get("targets") or ()]
        values["dependencies"] = [str(t) for t in task.get("file_dep") or ()]
        values["changed"] = values["dependencies"]
        if task.get("pos_arg") and task["pos_arg"] not in values:
            values[task["pos_arg"]] = []
        for_text = {k: " ".join(v) if isinstance(v, list) else v for k, v in values.items()}
        actions = task.get("actions") or ()
        for action in [actions] if isinstance(actions, str) else actions:
            _act(action, task, values if not isinstance(action, str) and not isinstance(action, CmdAction) else for_text, how)
        for action in task.get("teardown") or ():
            late.append((action, task, values))
    calls = []
    while words:
        w = words.pop(0)
        if w in ("-n", "--process", "-v", "--verbosity", "-o", "--output-file", "-r", "--reporter", "-P", "--parallel-type", "--db-file", "--backend", "--check_file_uptodate", "-k", "--seek-file") and w != "-k":
            if words:
                words.pop(0)
            continue
        if w.startswith("-"):
            continue
        chosen = [n for n in tasks if fnmatch.fnmatch(n, w)] if "*" in w else [w]
        if not chosen or chosen[0] not in tasks:
            if w in _made:
                calls.append((_made[w], {}))
            continue
        task = tasks[chosen[0]]
        given = {}
        while words and words[0].startswith("-") and task.get("params"):
            front, equals, value = words.pop(0).partition("=")
            for p in task["params"]:
                short = "-" + p["short"] if p.get("short") else None
                if front == "--" + str(p.get("long")) or front == short:
                    if isinstance(p.get("default"), bool):
                        given[p["name"]] = not p["default"]
                    else:
                        value = value if equals else words.pop(0) if words else ""
                        given[p["name"]] = [value] if isinstance(p.get("default"), list) else value
                elif short and front.startswith(short) and not front.startswith("--"):
                    given[p["name"]] = front[2:]
        if task.get("pos_arg"):
            given[task["pos_arg"]] = list(words)
            words.clear()
        for name in chosen:
            calls.append((name, given))
    if not calls:
        calls = [(n, {}) for n in config.get("default_tasks") or list(tasks)]
    for name, given in calls:
        go(name, given)
    for action, task, values in late:
        _act(action, task, values, how)

def run(names):
    _go(names if isinstance(names, dict) else dict(_names(names)), _words(sys.argv[1:]))

def _words(words):
    if words and words[0] == "run":
        words = words[1:]
    for w in words:
        if "=" in w and not w.startswith("-"):
            front, _, value = w.partition("=")
            _variables[front] = value
    return [w for w in words if "=" not in w or w.startswith("-")]

def _main():
    words = sys.argv[1:]
    if words and words[0] in ("list", "clean", "forget", "help", "ignore", "auto", "dumpdb", "strace", "info", "reset-dep", "tabcompletion", "--version", "--help"):
        return
    words = _words(words)
    file = "dodo.py"
    folder = None
    rest = []
    while words and words[0].startswith("-"):
        w = words.pop(0)
        front, equals, value = w.partition("=")
        if front in ("-f", "--file", "-d", "--dir"):
            value = value if equals else words.pop(0) if words else ""
            if front in ("-f", "--file"):
                file = value
            else:
                folder = value
        else:
            rest.append(w)
    if folder:
        os.chdir(folder)
    file = os.path.abspath(file)
    if not _is_file(file):
        return
    if not folder:
        os.chdir(os.path.dirname(file))
    _go(dict(_names(_load(file))), rest + words)
)py";

}  // namespace

const char* python_package(const std::string& name) {
    static const std::map<std::string, const char*> all = {{"invoke", kInvoke}, {"doit", kDoit}};
    static const std::set<std::string> parts = {"doit.action", "doit.tools", "doit.task", "invoke.tasks", "invoke.collection", "invoke.context", "invoke.exceptions"};
    const auto is = all.find(parts.count(name) ? name.substr(0, name.find('.')) : name);
    return is == all.end() ? nullptr : is->second;
}

}  // namespace rse
