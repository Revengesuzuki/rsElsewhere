#!/usr/bin/env python3
# Copyright (C) 2026 Revengesuzuki
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms: see NOTICE

"""Plants mistakes that show up only elsewhere, most of them next to a test that fails everywhere.

    python3 tests/planted/run.py build/rselsewhere [group ...]

Every case runs a real test tool. "ok" has to read passed, and nothing else may, apart from what the
tool itself does not count as a failure. A tool that is not installed is skipped and named at the end.
"""
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

projects = {}
for part in re.split(r"^=== ", (pathlib.Path(__file__).resolve().parent / "projects.txt").read_text(encoding="utf-8"), flags=re.M)[1:]:
    name, text = part.split("\n", 1)
    projects[name] = text
exe = os.path.abspath(sys.argv[1])
python = sys.executable
env = {k: v for k, v in os.environ.items() if not k.startswith("LC_") and k not in ("LANGUAGE", "GITHUB_STEP_SUMMARY")}
env.update(LANG="C.UTF-8", TZ="UTC", COMPOSER_ALLOW_SUPERUSER="1", DOTNET_NOLOGO="1", DOTNET_CLI_TELEMETRY_OPTOUT="1")
lua = next((n for n in ("lua", "lua5.4", "luajit") if shutil.which(n)), "lua")
GO = "exit0 exit3 fatal fail panic gopanic sub cleanup example fuzz same main"
PROVE = "exit0 fail sub die bail dup few end segv bexit"

# group: name, folder, programs, commands that prepare the folder, mistakes, options, test command, passes for the tool too
cases = {
    "scripts": [
        ("busted", "lua", ["busted"], [], "exit0 exit1 skip fail teardown load same", [], ["busted"], ""),
        ("busted, TAP", "lua", ["busted"], [], "exit0 fail teardown load same", [], ["busted", "-o", "TAP"], ""),
        ("busted, plain", "lua", ["busted"], [], "fail load same", [], ["busted", "-o", "plainTerminal"], ""),
        ("LuaUnit", "lua", [lua, "module:luaunit"], [], "exit0 skip fail error load", [], [lua, "lu.lua"], ""),
        ("LuaUnit, TAP", "lua", [lua, "module:luaunit"], [], "exit0 skip fail error", [], [lua, "lu.lua", "-o", "tap"], ""),
        ("PHPUnit", "phpunit", ["php", "composer"], [["composer", "require", "--dev", "-q", "-n", "phpunit/phpunit:^11"]],
         "exit0 fatal fail skip inc risky warn arg setup teardown same", [], ["vendor/bin/phpunit"], "risky warn"),
        ("PHPUnit, testdox", "phpunit", ["php", "composer"], [["composer", "require", "--dev", "-q", "-n", "phpunit/phpunit:^11"]],
         "fail skip arg setup same", [], ["vendor/bin/phpunit", "--testdox"], ""),
        ("minitest", "ruby", ["ruby", "gem:minitest"], [], "exit0 exitb fail skip err thread teardown same after spec", [], ["ruby", "m.rb"], ""),
        ("test-unit", "ruby", ["ruby", "gem:test-unit"], [], "exitb fail skip pend err arg setup teardown same", [], ["ruby", "t.rb"], ""),
        ("RSpec", "rspec", ["rspec"], [], "exitb fail skip fixed arg setup teardown same load suite", [], ["rspec"], ""),
        ("prove", "perl", ["prove"], [], PROVE + " skip", [], ["prove", "t"], "skip"),
        ("prove -v", "perl", ["prove"], [], PROVE + " skip", [], ["prove", "-v", "t"], ""),
        ("pytest", "python", ["pytest"], [], "exit0 exit1 pexit fail skip xfail fixed arg load setup teardown", [], [python, "-m", "pytest"], ""),
        ("unittest", "python", [], [], "exit0 exit1 fail skip arg msg setup skipc teardown module same", [], [python, "u.py"], ""),
    ],
    "javascript": [
        ("Jest", "jest", ["npx"], [["npm", "init", "-y"], ["npm", "install", "--silent", "jest"]],
         "exit0 fail skip late reject fixed load setup teardown same snap", [], ["npx", "jest", "--ci"], ""),
        ("Vitest", "vitest", ["npx"], [["npm", "init", "-y"], ["npm", "install", "--silent", "vitest"]],
         "exit0 fail skip late reject fixed load setup teardown same snap", [], ["npx", "vitest", "run"], ""),
        ("node:test", "node", ["node"], [], "exit0 fail skip todo late load setup teardown same", [], ["node", "--test"], "todo late"),
        ("node:test, spec", "node", ["node"], [], "exit0 fail skip load setup teardown same", [], ["node", "--test", "--test-reporter=spec"], ""),
        ("node and pytest", "several", ["node", "pytest"], [], "fail skip", ["--lang", "python"], ["sh", "-c", f"node --test n.test.js; '{python}' -m pytest -q test_p.py"], ""),
        ("TAP and pytest", "several", ["node", "pytest"], [], "tape samename", ["--lang", "python"], ["sh", "-c", f"node tape.js; '{python}' -m pytest -q test_p.py"], ""),
        ("node and unittest", "several", ["node"], [], "fail skip", [], ["sh", "-c", f"node --test n.test.js; '{python}' k.py"], ""),
        ("node and TAP", "several", ["node"], [], "tape fail skip samename", [], ["sh", "-c", "node --test n.test.js; node tape.js"], ""),
        ("node and Go", "several", ["node", "go"], [], "fail skip go", ["--lang", "js"], ["sh", "-c", "node --test n.test.js; go test -count=1 -v ."], ""),
        ("Go and node", "several", ["node", "go"], [], "fail skip go", ["--lang", "js"], ["sh", "-c", "go test -count=1 .; node --test n.test.js"], ""),
    ],
    "compiled": [
        ("Go", "go", ["go"], [], GO, [], ["go", "test", "-count=1", "./..."], ""),
        ("Go -v", "go", ["go"], [], GO + " skip", [], ["go", "test", "-count=1", "-v", "./..."], ""),
        ("Go -json", "go", ["go"], [], GO + " skip", [], ["go", "test", "-count=1", "-json", "./..."], ""),
        ("Cargo", "rust", ["cargo"], [["cargo", "test", "--no-run"]], "exit0 exit101 abort fail nopanic doc same itabort", [], ["cargo", "test", "--no-fail-fast"], ""),
        ("Cargo, first failure", "rust", ["cargo"], [["cargo", "test", "--no-run"]], "exit0 abort fail", [], ["cargo", "test"], ""),
        ("GoogleTest", "gtest", ["cmake"], [["cmake", "-B", "build"], ["cmake", "--build", "build", "-j3"]], "exit0 exit1 abort fail skip env setup teardown arg",
         ["--lang", "cpp"], ["build/t"], ""),
        ("CTest", "ctest", ["ctest"], [["cmake", "."]], "fail segv skip slow fixture fixed", [], ["ctest"], ""),
        ("Swift", "swift", ["swift"], [["swift", "build", "--build-tests"]],
         "exit0 exit1 trap fail skip err tear teardown same mfail mexit0 mtrap mfixed mskip marg", [], ["swift", "test"], "teardown"),
        ("Dart", "dart", ["dart"], [["dart", "pub", "get"]], "exit0 fail skip late setup teardown same load", [], ["dart", "test"], ""),
    ],
    "jvm": [
        ("Maven", "maven", ["mvn"], [["mvn", "-q", "test-compile"]], "exit0 halt fail skip arg few setup teardown same", [], ["mvn", "test"], ""),
        ("Gradle, Kotlin", "kotlin", ["gradle"], [["gradle", "testClasses"]], "exit0 fail skip arg teardown setup same", [], ["gradle", "test", "--rerun-tasks"], ""),
        ("ScalaTest", "scalatest", ["sbt"], [["sbt", "Test/compile"]], "exit0 fail cancel pend teardown setup ctor same", [], ["sbt", "test"], ""),
        ("ScalaTest, forked", "scalatest", ["sbt"], [["sh", "-c", "echo 'Test / fork := true' >> build.sbt"], ["sbt", "Test/compile"]],
         "exit0 fail teardown ctor same", [], ["sbt", "test"], ""),
        ("MUnit", "munit", ["sbt"], [["sbt", "Test/compile"]], "exit0 fail cancel fixed teardown setup ctor same", [], ["sbt", "test"], ""),
    ],
    "dotnet": [
        ("xUnit", "xunit", ["dotnet"], [["dotnet", "build"]], "exit0 fail crash setup teardown arg same", [], ["dotnet", "test", "--no-build"], ""),
        ("NUnit", "nunit", ["dotnet"], [["dotnet", "build"]], "exit0 fail skip inconc warn setup teardown same", [], ["dotnet", "test", "--no-build"], "teardown"),
        ("MSTest", "mstest", ["dotnet"], [["dotnet", "build"]], "exit0 fail inconc setup teardown arg same", [], ["dotnet", "test", "--no-build"], ""),
    ],
    "r-elixir": [
        ("ExUnit", "elixir", ["mix"], [], "halt0 halt2 fail kill onexit spawn setup teardown same load", [], ["mix", "test"], ""),
        ("testthat", "testthat", ["Rscript", "r:testthat", "r:pkgload"], [], "quit0 quit1 skip fail error warn empty outside same", [],
         ["Rscript", "-e", "pkgload::load_all(quiet=TRUE);testthat::test_dir('tests/testthat')"], "warn"),
        ("R CMD check", "testthat", ["R", "r:testthat"], [], "quit0 fail outside same", [],
         ["sh", "-c", "rm -rf chk; mkdir chk; cd chk; R CMD build .. >/dev/null; R CMD check --no-manual --no-build-vignettes xx_0.1.tar.gz"], ""),
        ("tinytest", "r", ["Rscript", "r:tinytest"], [], "fail quit0 outside exitfile", [], ["Rscript", "run.R"], ""),
        ("RUnit", "r", ["Rscript", "r:RUnit"], [], "fail quit0 deact", [], ["Rscript", "ru.R"], ""),
    ],
}


def works(*cmd):
    return subprocess.run(cmd, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0


def there(need):
    kind, _, name = need.rpartition(":")
    if name == "pytest":
        return works(python, "-c", "import pytest")
    if kind == "module":
        return works(lua, "-e", f"require('{name}')")
    if kind == "gem":
        return works("gem", "list", "-i", f"^{name}$")
    if kind == "r":
        return works("Rscript", "-e", f"library({name})")
    return shutil.which(name) is not None


count, wrong, skipped = 0, [], []
for group in sys.argv[2:] or cases:
    for tool, folder, needs, prepare, mistakes, options, command, may_pass in cases[group]:
        if missing := [n for n in needs if not there(n)]:
            skipped.append(f"{tool} ({missing[0].rpartition(':')[2]} is missing)")
            continue
        with tempfile.TemporaryDirectory() as tmp:
            cwd = pathlib.Path(tmp).resolve() / folder
            for name, text in projects.items():
                if name.startswith(folder + "/"):
                    file = cwd.parent / name
                    file.parent.mkdir(parents=True, exist_ok=True)
                    file.write_text(text, encoding="utf-8")
            ready = True
            for step in prepare:
                for attempt in range(4):  # package servers are busy at times
                    p = subprocess.run(step, cwd=cwd, env=env, stdin=subprocess.DEVNULL, capture_output=True, text=True, encoding="utf-8", errors="replace")
                    if p.returncode == 0:
                        break
                else:
                    ready = False
                    wrong.append(f"{tool}: {' '.join(step)} failed")
                    print(wrong[-1], (p.stdout + p.stderr)[-3000:], sep="\n")
                    break
            for mistake in ["ok"] + mistakes.split() if ready else []:
                p = subprocess.run([exe, "--only", "NP:zone", "--no-cause", *options, "--", *command], cwd=cwd, env={**env, "XMODE": mistake},
                                   stdin=subprocess.DEVNULL, capture_output=True, text=True, encoding="utf-8", errors="replace")
                out = p.stdout + p.stderr
                line = next((l for l in out.splitlines() if l.startswith("Nepal")), "")
                passed = bool(re.match(r"Nepal\s+((time zone )?passed|no difference|same exit)", line))
                fine = bool(line) and (passed if mistake == "ok" else not passed or mistake in may_pass.split())
                # A setting that did not arrive says nothing about the mistake.
                fine &= "NOT APPLIED" not in line
                count += 1
                print(f"{' ' if fine else '!'} {tool:22}{mistake:10}{line[6:].strip()[:90]}", flush=True)
                if not fine:
                    wrong.append(f"{tool}: {mistake}")
                    print(out)
summary = f"{count} cases, {len(wrong)} wrong" + "".join(f"\n- {w}" for w in wrong) + "".join(f"\n- skipped: {s}" for s in skipped)
print("\n" + summary)
if "GITHUB_STEP_SUMMARY" in os.environ:
    with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as f:
        f.write(summary + "\n")
sys.exit(1 if wrong else 0)
