// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

// Small stand-ins for packages that call functions of a script. js_script.cpp goes through them like through any other file.
#include "js_script.hpp"

#include <map>

namespace rse {

namespace {

constexpr const char* kCommander = R"js(
const camel = s => s.replace(/-(\w)/g, (m, c) => c.toUpperCase());
class Command {
  constructor(name) {
    this._name = name; this._names = [name]; this.commands = []; this._options = []; this._arguments = []; this._values = {}; this._hooks = []; this.args = []; this.processedArgs = [];
  }
  name(n) { if (n === undefined) return this._name; this._name = n; this._names.push(n); return this; }
  alias(n) { this._names.push(n); return this; }
  aliases(all) { this._names.push(...all); return this; }
  createCommand(n) { return new Command(n); }
  command(spec, about) {
    const [name, ...more] = spec.split(' ');
    const c = new Command(name);
    more.forEach(m => c.argument(m));
    this.addCommand(c);
    return typeof about === 'string' ? this : c;
  }
  addCommand(c) { c.parent = this; this.commands.push(c); return this; }
  argument(spec, about, make, otherwise) {
    this._arguments.push({ many: spec.includes('...'), otherwise: typeof make === 'function' ? otherwise : make });
    return this;
  }
  arguments(all) { all.split(' ').forEach(a => this.argument(a)); return this; }
  addArgument(a) { return this.argument(a.spec, '', a.value); }
  option(flags, about, make, otherwise) {
    const words = flags.split(/[ ,|]+/);
    const long = words.find(w => w.startsWith('--')) || words[0];
    const off = long.startsWith('--no-');
    const o = { flags: words.filter(w => w.startsWith('-')), name: camel(long.replace(/^--no-|^--?/, '')), off, value: flags.includes('<') || flags.includes('['), maybe: flags.includes('['), many: flags.includes('...') };
    if (typeof make === 'function') o.make = make; else otherwise = make;
    this._options.push(o);
    if (off && this._values[o.name] === undefined) otherwise = otherwise ?? true;
    if (otherwise !== undefined) this._values[o.name] = otherwise;
    return this;
  }
  requiredOption(...a) { return this.option(...a); }
  addOption(o) { return this.option(o.spec, '', o.value); }
  action(f) { this._action = f; return this; }
  hook(when, f) { this._hooks.push(f); return this; }
  opts() { return this._values; }
  optsWithGlobals() { return { ...(this.parent ? this.parent.optsWithGlobals() : {}), ...this._values }; }
  getOptionValue(n) { return this._values[n]; }
  setOptionValue(n, v) { this._values[n] = v; return this; }
  parse(all, how) { this._run(all ? how && how.from === 'user' ? all.slice() : all.slice(2) : process.argv.slice(2)); return this; }
  async parseAsync(all, how) { await this._run(all ? how && how.from === 'user' ? all.slice() : all.slice(2) : process.argv.slice(2)); return this; }
  _run(words) {
    const rest = [];
    while (words.length) {
      const w = words.shift();
      if (w === '--') { rest.push(...words); break; }
      const o = w.startsWith('-') && this._options.find(o => o.flags.some(f => w === f || (o.value && (w.startsWith(f + '=') || (f.length === 2 && w.startsWith(f))))));
      if (o) {
        let is = !o.off;
        if (o.value) {
          if (o.flags.includes(w)) is = o.maybe && (!words.length || words[0].startsWith('-')) ? true : words.shift();
          else is = w.startsWith('--') ? w.slice(w.indexOf('=') + 1) : w.slice(2).replace(/^=/, '');
          if (o.make) is = o.make(is, this._values[o.name]);
          if (o.many) { is = [is]; while (words.length && !words[0].startsWith('-')) is.push(words.shift()); }
        }
        this._values[o.name] = is;
        if (this[o.name] === undefined) this[o.name] = is;
        continue;
      }
      if (!rest.length && !w.startsWith('-')) {
        const c = this.commands.find(c => c._names.includes(w));
        if (c) return c._run(words);
      }
      rest.push(w);
    }
    this.args = rest;
    const given = this._arguments.map((a, i) => a.many ? rest.slice(i) : rest[i] ?? a.otherwise);
    this.processedArgs = given;
    if (!this._action) return;
    for (let c = this; c; c = c.parent) c._hooks.forEach(f => f(this, this));
    return this._action.call(this, ...given, this._values, this);
  }
}
for (const n of ['description', 'summary', 'usage', 'version', 'helpOption', 'addHelpText', 'addHelpCommand', 'helpCommand', 'allowUnknownOption', 'allowExcessArguments', 'enablePositionalOptions', 'passThroughOptions', 'showHelpAfterError',
  'showSuggestionAfterError', 'exitOverride', 'configureOutput', 'configureHelp', 'storeOptionsAsProperties', 'combineFlagAndOptionalValue', 'on', 'copyInheritedSettings', 'executableDir', 'outputHelp'])
  Command.prototype[n] = function () { return this; };
class Option {
  constructor(spec) { this.spec = spec; }
  default(v) { this.value = v; return this; }
  choices() { return this; }
  env() { return this; }
  hideHelp() { return this; }
  makeOptionMandatory() { return this; }
  argParser() { return this; }
  conflicts() { return this; }
}
const program = new Command();
module.exports = program;
Object.assign(program, { program, Command, Option, Argument: Option, createCommand: n => new Command(n) });
)js";

constexpr const char* kYargs = R"js(
const parse = require('minimist');
const camel = s => s.replace(/-(\w)/g, (m, c) => c.toUpperCase());
const list = v => Array.isArray(v) ? v : [v];
function make(words) {
  const o = { boolean: [], string: [], alias: {}, default: {} }, commands = [], before = [];
  const y = {};
  y.option = (name, how) => {
    if (typeof name === 'object') { for (const k of Object.keys(name)) y.option(k, name[k]); return y; }
    how = how || {};
    if (how.type === 'boolean' || how.boolean) o.boolean.push(name);
    if (how.type === 'string' || how.string) o.string.push(name);
    if (how.alias) o.alias[name] = list(how.alias);
    if (how.default !== undefined) o.default[name] = how.default;
    return y;
  };
  y.options = y.positional = y.option;
  y.boolean = n => { o.boolean.push(...list(n)); return y; };
  y.string = n => { o.string.push(...list(n)); return y; };
  y.alias = (a, b) => { if (typeof a === 'object') Object.assign(o.alias, a); else o.alias[a] = list(b); return y; };
  y.default = (n, v) => { if (typeof n === 'object') Object.assign(o.default, n); else o.default[n] = v; return y; };
  y.middleware = f => { before.push(...list(f)); return y; };
  y.command = (spec, about, builder, handler) => {
    if (typeof spec === 'object' && !Array.isArray(spec)) { builder = spec.builder; handler = spec.handler; spec = [spec.command, ...list(spec.aliases || [])]; }
    else if (typeof about === 'object' && about) { builder = about.builder; handler = about.handler; }
    if (typeof builder === 'object' && builder && builder.handler) { handler = builder.handler; builder = builder.builder; }
    commands.push({ names: list(spec), builder, handler });
    return y;
  };
  for (const n of ['usage', 'help', 'version', 'example', 'epilog', 'epilogue', 'demandCommand', 'demandOption', 'strict', 'strictCommands', 'strictOptions', 'wrap', 'scriptName', 'parserConfiguration', 'describe', 'group', 'number', 'array', 'count',
    'choices', 'coerce', 'conflicts', 'implies', 'requiresArg', 'nargs', 'recommendCommands', 'showHelpOnFail', 'fail', 'completion', 'locale', 'env', 'exitProcess', 'check', 'config', 'hide', 'showHidden', 'updateStrings', 'normalize', 'global', 'detectLocale'])
    y[n] = () => y;
  y.terminalWidth = () => 80;
  const read = all => {
    const a = parse(all, o);
    for (const k of Object.keys(a)) if (k.includes('-')) a[camel(k)] = a[k];
    for (const k of o.boolean) if (o.default[k] === undefined && a[k] === false && !all.includes('--no-' + k)) delete a[k];
    return a;
  };
  let done;
  y.parse = y.parseSync = all => {
    all = all || words || process.argv.slice(2);
    if (done) return done;
    const first = read(all);
    const c = commands.find(c => c.names.some(n => n.split(' ')[0] === first._[0])) || commands.find(c => c.names.some(n => n[0] === '$' || n[0] === '*' || n[0] === '<' || n[0] === '['));
    if (!c) return done = first;
    if (typeof c.builder === 'function') c.builder(y); else if (c.builder) y.option(c.builder);
    const a = read(all);
    const parts = c.names[0].split(' ');
    const own = c.names.some(n => n.split(' ')[0] === a._[0]);
    const given = own ? a._.slice(1) : a._;
    const inner = parts[0][0] === '<' || parts[0][0] === '[' ? parts : parts.slice(1);
    inner.forEach((p, i) => { const n = p.replace(/[<>[\].]/g, '').split('|')[0]; const v = p.includes('..') ? given.slice(i) : given[i]; if (v !== undefined) a[n] = v; });
    if (own) a._ = [a._[0], ...given.slice(inner.length)]; else a._ = given.slice(inner.length);
    done = a;
    before.forEach(f => f(a));
    const out = c.handler && c.handler(a);
    y.running = out;
    return a;
  };
  y.parseAsync = async all => { const a = y.parse(all); await y.running; return a; };
  Object.defineProperty(y, 'argv', { get: () => y.parse() });
  return y;
}
const yargs = words => make(words);
const one = make();
for (const k of Object.keys(one)) if (k !== 'argv') yargs[k] = one[k];
Object.defineProperty(yargs, 'argv', { get: () => one.argv });
module.exports = yargs;
)js";

constexpr const char* kYargsHelpers = R"js(
exports.hideBin = all => all.slice(2);
exports.Parser = require('minimist');
)js";

constexpr const char* kMeow = R"js(
const camel = s => s.replace(/-(\w)/g, (m, c) => c.toUpperCase());
module.exports = (help, how) => {
  if (typeof help === 'object') how = help;
  const flags = how && how.flags || {}, o = { boolean: [], string: [], alias: {}, default: {} };
  for (const [name, f] of Object.entries(flags)) {
    const long = name.replace(/([A-Z])/g, (m, c) => '-' + c.toLowerCase());
    if (f.type === 'boolean') o.boolean.push(long); if (f.type === 'string') o.string.push(long);
    if (f.shortFlag || f.alias) o.alias[long] = [f.shortFlag || f.alias];
    if (f.default !== undefined) o.default[long] = f.default;
  }
  const { _, ...all } = require('minimist')(how && how.argv || process.argv.slice(2), o);
  const out = {};
  for (const k of Object.keys(all)) if (k.length > 1) out[camel(k)] = all[k];
  return { input: _.map(String), flags: out, pkg: {}, help: '', showHelp() { process.exit(2); }, showVersion() { process.exit(0); } };
};
)js";

constexpr const char* kCac = R"js(
const { Command } = require('commander');
const cac = name => {
  const p = new Command(name);
  p.help = p.version = () => p;
  p.command = spec => {
    const [n, ...more] = spec.split(' ').filter(Boolean);
    const c = new Command(n && /^[<[]/.test(n) ? '' : n);
    (n && /^[<[]/.test(n) ? [n, ...more] : more).forEach(m => c.argument(m));
    c.example = c.help = c.usage = c.allowUnknownOptions = c.ignoreOptionDefaultValue = () => c;
    if (c._names[0]) p.addCommand(c); else p._other = c;
    return c;
  };
  p.option = (flags, about, how) => { Command.prototype.option.call(p, flags, about, how && how.default); return p; };
  p.usage = p.example = () => p;
  p.parse = (all, how) => {
    const words = (all || process.argv).slice(2);
    if (!how || how.run !== false) {
      if (p._other) { p._other._options.push(...p._options); p._action = undefined; }
      for (const c of p.commands) c._options.push(...p._options);
      if (p._other && !p.commands.some(c => c._names.includes(words[0]))) { p._other._run(words); return { args: p._other.args, options: p._other._values }; }
    }
    p._run(words);
    return { args: p.args, options: p._values };
  };
  p.runMatchedCommand = () => undefined;
  return p;
};
module.exports = cac;
module.exports.cac = cac;
module.exports.default = cac;
)js";

constexpr const char* kEvents = R"js(
class EventEmitter {
  #all = [];
  on(name, f) { this.#all.push({ name, f }); return this; }
  addListener(name, f) { return this.on(name, f); }
  prependListener(name, f) { return this.on(name, f); }
  once(name, f) { this.#all.push({ name, f, once: true }); return this; }
  off(name, f) { this.#all = this.#all.filter(l => l.name !== name || l.f !== f); return this; }
  removeListener(name, f) { return this.off(name, f); }
  removeAllListeners(name) { this.#all = name ? this.#all.filter(l => l.name !== name) : []; return this; }
  setMaxListeners() { return this; }
  listenerCount(name) { return this.#all.filter(l => l.name === name).length; }
  emit(name, ...given) {
    const now = this.#all.filter(l => l.name === name);
    this.#all = this.#all.filter(l => l.name !== name || !l.once);
    now.forEach(l => l.f.apply(this, given));
    return now.length > 0;
  }
}
module.exports = EventEmitter;
EventEmitter.EventEmitter = EventEmitter;
EventEmitter.once = (from, name) => new Promise(ok => from.once(name, (...given) => ok(given)));
)js";

constexpr const char* kListr = R"js(
const is = (v, context) => typeof v === 'function' ? v(context) : v;
class Listr {
  constructor(tasks, how) { this.tasks = [].concat(tasks || []); this.how = how || {}; }
  add(t) { this.tasks.push(...[].concat(t)); return this; }
  async run(context) {
    context = context || this.how.ctx || {};
    for (const t of this.tasks) {
      if (t.enabled !== undefined && !(await is(t.enabled, context))) continue;
      if (t.skip !== undefined && await is(t.skip, context)) continue;
      const own = { title: t.title, output: '', newListr: (all, how) => new Listr(typeof all === 'function' ? all(own) : all, how), skip() {}, report() {}, stdout() {} };
      const out = await t.task(context, own);
      if (out instanceof Listr || (out && out.tasks && out.run)) await out.run(context);
    }
    return context;
  }
}
module.exports = Listr;
Listr.Listr = Listr;
Listr.default = Listr;
)js";

}  // namespace

const char* js_package(const std::string& name) {
    static const std::map<std::string, const char*> all = {{"commander", kCommander}, {"@commander-js/extra-typings", kCommander}, {"yargs", kYargs}, {"yargs/yargs", kYargs}, {"yargs/helpers", kYargsHelpers},
                                                           {"meow", kMeow}, {"cac", kCac}, {"events", kEvents}, {"listr", kListr}, {"listr2", kListr}};
    const auto is = all.find(name);
    return is == all.end() ? nullptr : is->second;
}

}  // namespace rse
