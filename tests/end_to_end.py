#!/usr/bin/env python3
# Copyright (C) 2026 Revengesuzuki
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms: see NOTICE

"""Runs the real program on small projects with known bugs."""
import datetime
import json
import os
import pathlib
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time

exe = os.path.abspath(sys.argv[1])
which = sys.argv[2]
fixtures = pathlib.Path(__file__).resolve().parent / "fixtures"
env = {k: v for k, v in os.environ.items() if not k.startswith("LC_") and k != "LANGUAGE"}
env.update(LANG="C.UTF-8", TZ="UTC")


def run(cwd, *args, code):
    p = subprocess.Popen([exe, *args], cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, encoding="utf-8")
    try:
        out, err = p.communicate(timeout=280)
    except subprocess.TimeoutExpired:
        # Asked to stop, it stops the tests as well. Killed, it would leave them running next to the following ones.
        p.terminate()
        out, err = p.communicate()
        print(out + err)
        sys.exit("no end after 280 seconds")
    print(out + err, flush=True)
    assert p.returncode == code, f"exit code {p.returncode}, wanted {code}"
    return out


def leaves_nothing(cwd, *args):
    """Runs it with a temporary folder of its own, because other tests can use the usual one at the same time."""
    with tempfile.TemporaryDirectory() as own:
        env["TMPDIR"] = own
        run(cwd, *args, code=0)
        del env["TMPDIR"]
        assert not list(pathlib.Path(own).glob("rselsewhere-*"))


# macOS has no Nepali locale for programs that use the C library.
mac = sys.platform == "darwin"


def nepal(cwd, out, *cmd):
    """The Nepal part of a report. macOS can only show the time zone there."""
    if not mac:
        return block(out, "Nepal")
    assert "NOT APPLIED" in block(out, "Nepal")
    return block(run(cwd, "--only", "NP:zone", "--", *cmd, code=1), "Nepal")


def block(out, country):
    """The part of the report that belongs to one country."""
    lines = out.splitlines()
    start = next(i for i, l in enumerate(lines) if l.startswith(country))
    end = start + 1
    while end < len(lines) and lines[end].startswith("  "):
        end += 1
    return "\n".join(lines[start:end])


def need(program):
    if not shutil.which(program):
        # CI sets this, so a missing runtime cannot pass for a tested one.
        known = program in os.environ.get("RSELSEWHERE_TEST_WITHOUT", "").split()
        assert known or not os.environ.get("RSELSEWHERE_TEST_ALL"), f"{program} is missing"
        print(f"{program} is missing, skipping")
        sys.exit(77)


def copied(name):
    """Compilers write next to the source, so build in a throwaway copy."""
    parent = tempfile.TemporaryDirectory()
    shutil.copytree(fixtures / name, pathlib.Path(parent.name) / name)
    return parent, pathlib.Path(parent.name) / name


def built(cwd, *cmd):
    """A project with its build folders still gives the same answers in a copy, mounted or not."""
    out = run(cwd, "check", "--countries", "NP,US", "--only", "zone", "--no-cause", "--", *cmd, code=1)
    assert "1 failed only here" in block(out, "Nepal") or "2 failed only here" in block(out, "Nepal")
    assert "passed" in block(out, "United States") and "No file in your project was changed" in out


def dates(cwd, *cmd, clean=None, names=("next.?year", "tomorrow", "start.?of.?today"), lang=()):
    """Every planted bug shows up on its own day and nowhere else."""
    today = datetime.date.today()
    if (today.month, today.day) in ((2, 29), (12, 31)):
        print("the planted bugs are real today, skipping")
        sys.exit(77)
    days = "leap day", "year end", "no midnight"
    wanted = ["--dates", ",".join(d.replace(" ", "-") for d in days), *lang, "--"]
    if sys.platform != "linux" and which != "dates-go":
        out = run(cwd, *wanted, *cmd, code=3)
        assert out.count("NOT APPLIED") == 3 and "failed" not in out
        return
    out = run(cwd, *wanted, *cmd, code=1)
    for day in days:
        for other, name in zip(days, names):
            assert bool(re.search(name, block(out, day), re.I)) == (day == other), f"{name} on the {day}"
    assert "cause: this date" in block(out, "leap day") and "lean" not in out
    run(cwd, "--dates", "2028-02-15", *lang, "--", *cmd, code=0)
    if clean:
        run(cwd, "--dates", "all", *lang, "--", *clean, code=0)


def fetch_scala():
    """Everything sbt needs, before anything is measured.

    A package server that is busy makes sbt wait for minutes without a word. So the download has its own
    time limit and more than one try, and the tests themselves run without the network.
    """
    keep, cwd = copied("scala")
    offline = {**env, "COURSIER_MODE": "offline"}
    for attempt, settings in enumerate([offline, env, env, env, env]):
        p = subprocess.Popen(["sbt", "test"], cwd=cwd, env=settings, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True, encoding="utf-8", start_new_session=True)
        try:
            out = p.communicate(timeout=180)[0]
        except subprocess.TimeoutExpired:
            os.killpg(p.pid, signal.SIGKILL)  # its lock on the cache goes with it
            out = p.communicate()[0] + "\nno end after 180 seconds"
        if p.returncode == 0:
            print("downloaded" if attempt else "nothing to download")
            return
        print(f"try {attempt}:", "\n".join(out.splitlines()[-15:]), flush=True)
        time.sleep(20 * attempt)
    sys.exit("sbt cannot get what it needs")


if which == "fetch-scala":
    if not shutil.which("sbt"):
        print("sbt is missing")
    else:
        fetch_scala()
elif which == "python":
    out = run(fixtures / "python", "--countries", "US,TR,NP", "--", sys.executable, "test_report.py", code=1)
    assert "test_price" in block(out, "Türkiye") and "cause: language" in block(out, "Türkiye")
    assert "test_epoch_day" in block(out, "United States") and "cause: time zone" in block(out, "United States")
    assert ("NOT APPLIED" if mac else "passed") in block(out, "Nepal") and "test_clean" not in out
    with tempfile.TemporaryDirectory() as tmp:
        # A test that skips itself abroad has not passed there.
        (pathlib.Path(tmp) / "t.py").write_text(
            "import time, unittest\n"
            "class T(unittest.TestCase):\n"
            "    def test_a(self):\n"
            "        if time.timezone: self.skipTest('zone')\n"
            "    def test_b(self): pass\n"
            "unittest.main()\n")
        cmd = ["--only", "NP:zone", "--json"]
        out = run(tmp, *cmd, "r.json", "--", sys.executable, "t.py", code=3)
        assert "1 of 2 tests did not run here" in block(out, "Nepal") and "passed" not in block(out, "Nepal")
        r = json.loads((pathlib.Path(tmp) / "r.json").read_text(encoding="utf-8"))
        assert r["schema_version"] == 1 and r["exit_code"] == 3 and r["home"]["tests_run"] == 2
        assert r["countries"][0]["result"] == "incomplete" and r["countries"][0]["tests_run"] == 1
        # It fails everywhere, under another name each time.
        (pathlib.Path(tmp) / "n.py").write_text(
            "import random, unittest\n"
            "class T(unittest.TestCase): pass\n"
            "setattr(T, f'test_{random.randrange(10**9)}', lambda self: self.fail())\n"
            "unittest.main()\n")
        run(tmp, "--only", "NP:zone", "--", sys.executable, "n.py", code=0)
        # "-" leaves nothing but JSON on stdout.
        json.loads(subprocess.run([exe, *cmd, "-", "--", sys.executable, "t.py"], cwd=tmp, env=env,
                                  stdout=subprocess.PIPE).stdout)
        # The command puts its own time zone over ours.
        (pathlib.Path(tmp) / "z.py").write_text(
            "import time, unittest\n"
            "class T(unittest.TestCase):\n"
            "    def test_z(self): self.assertEqual(time.localtime(0).tm_min, 0)\n"
            "unittest.main()\n")
        out = run(tmp, "--only", "NP:zone", "--", "env", "TZ=UTC", sys.executable, "z.py", code=3)
        assert "the command fixes the time zone" in out and "NOT APPLIED" in block(out, "Nepal")
        if not mac:
            out = run(tmp, "--dates", "2027-07-15@Asia/Kathmandu", "--", "env", "TZ=UTC", sys.executable, "z.py", code=3)
            assert "NOT APPLIED" in block(out, "2027-07-15")
        # Next to a test that always fails, others that fail only there. The exit code is the same.
        (pathlib.Path(tmp) / "k.py").write_text(
            "import time, unittest\n"
            "class T(unittest.TestCase):\n"
            "    def test_known(self): self.fail()\n"
            "    @unittest.expectedFailure\n"
            "    def test_x(self): self.assertTrue(time.localtime(0).tm_min)\n"
            "unittest.main()\n")
        out = run(tmp, "--only", "NP:zone", "--", sys.executable, "k.py", code=1)
        assert "1 failed only here" in block(out, "Nepal")
        # So does a file that is loaded before the tests.
        (pathlib.Path(tmp) / "own/tests").mkdir(parents=True)
        (pathlib.Path(tmp) / "own/tests/test_z.py").write_text(
            "import time, unittest\n"
            "class T(unittest.TestCase):\n"
            "    def test_z(self): self.assertEqual(time.localtime(0).tm_min, 0)\n")
        first = pathlib.Path(tmp) / "own/tests/__init__.py"
        for text, code in (("", 1), ("import os, time\nos.environ['TZ'] = 'UTC'\ntime.tzset()\n", 3)):
            first.write_text(text)
            out = run(first.parent.parent, "--only", "NP:zone", "--", sys.executable, "-m", "unittest", code=code)
            assert ("tests/__init__.py fixes the time zone" in out) == (code == 3)
        # tox lets nothing through that it was not told to, and every section has to be told. This one stands in for it.
        tools = pathlib.Path(tmp) / "own/bin"
        tools.mkdir()
        (tools.parent / "tox.toml").write_text('env_list = ["one"]\n')
        first.write_text("")
        for version, code in (("4.30.0", 1), ("4.11.0", 3)):
            (tools / "tox").write_text(
                f"#!{sys.executable}\nimport os, sys\n"
                f"if sys.argv[1:] == ['--version']: sys.exit(print('{version} from here'))\n"
                "told = os.environ['TOX_OVERRIDE'].split(';')\n"
                "for name in 'testenv', 'env_run_base', 'tool.tox.env_run_base', 'testenv:one', 'env.one', 'tool.tox.env.one':\n"
                "    assert any(t.startswith(name + '.pass_env+=TZ,') for t in told), name\n"
                "assert os.environ['TOX_TESTENV_PASSENV'].startswith('TZ ')\n"
                f"if '{version}' == '4.11.0': os.environ['TZ'] = 'UTC'\n"
                "os.execv(sys.executable, [sys.executable, '-m', 'unittest'])\n")
            (tools / "tox").chmod(0o755)
            path = env["PATH"]
            env["PATH"] = f"{tools}:{path}"
            out = run(tools.parent, "--only", "NP:zone", "--lang", "python", "--", "tox", code=code)
            env["PATH"] = path
            assert ("tox 4.11.0, which is older than 4.11.1, fixes the time zone" in out) == (code == 3)
        # A Makefile does so too, but only for what the command makes.
        if shutil.which("make"):
            (pathlib.Path(tmp) / "Makefile").write_text(f"test: export TZ = UTC\ntest:\n\t{sys.executable} z.py\nfree:\n\t{sys.executable} z.py\n")
            out = run(tmp, "--only", "NP:zone", "--lang", "python", "--", "make", "test", code=3)
            assert "Makefile fixes the time zone" in out and "NOT APPLIED" in block(out, "Nepal")
            run(tmp, "--only", "NP:zone", "--lang", "python", "--", "make", "free", code=1)
            (pathlib.Path(tmp) / "Makefile").write_text(f"test-%: export TZ = UTC\ntest-%:\n\t{sys.executable} $*.py\nfree-%:\n\t{sys.executable} $*.py\n")
            out = run(tmp, "--only", "NP:zone", "--lang", "python", "--", "make", "test-z", code=3)
            assert "Makefile fixes the time zone" in out and "NOT APPLIED" in block(out, "Nepal")
            run(tmp, "--only", "NP:zone", "--lang", "python", "--", "make", "free-z", code=1)
            (pathlib.Path(tmp) / "Makefile").write_text(f"define RULE\n$(1)-z:\n\t$(2) {sys.executable} z.py\nendef\n$(eval $(call RULE,test,TZ=UTC))\n$(eval $(call RULE,free,A=1))\n")
            out = run(tmp, "--only", "NP:zone", "--lang", "python", "--", "make", "test-z", code=3)
            assert "Makefile fixes the time zone" in out and "NOT APPLIED" in block(out, "Nepal")
            run(tmp, "--only", "NP:zone", "--lang", "python", "--", "make", "free-z", code=1)
        if shutil.which("rake"):
            (pathlib.Path(tmp) / "Rakefile").write_text(
                f"task(:zone) {{ ENV['TZ'] = 'UTC' }}\ntask(:free) {{ sh '{sys.executable}', 'z.py' }}\ntask(test: :zone) {{ sh '{sys.executable}', 'z.py' }}\n")
            out = run(tmp, "--only", "NP:zone", "--lang", "python", "--", "rake", "test", code=3)
            assert "Rakefile fixes the time zone" in out and "NOT APPLIED" in block(out, "Nepal")
            run(tmp, "--only", "NP:zone", "--lang", "python", "--", "rake", "free", code=1)
        if subprocess.run([sys.executable, "-m", "pytest", "--version"], capture_output=True).returncode == 0:
            (pathlib.Path(tmp) / "test_a.py").write_text("import time\ndef test_z(): assert time.localtime(0).tm_min == 0\n")
            (pathlib.Path(tmp) / "test_b.py").write_text("def test_known(): assert 0\n")
            twice = f"'{sys.executable}' -m pytest -q test_a.py; '{sys.executable}' -m pytest -q test_b.py"
            out = run(tmp, "--only", "NP:zone", "--lang", "python", "--", "sh", "-c", twice, code=1)
            assert "more failed tests than at home" in block(out, "Nepal")
            # The names come from the report of pytest. The other tool has one more failure.
            other = "echo 1..2; echo not ok 1 - a; [ $(date +%z) = +0545 ] && echo not ok 2 - b || echo ok 2 - b; "
            out = run(tmp, "--only", "NP:zone", "--lang", "python", "--", "sh", "-c", other + f"'{sys.executable}' -m pytest -q test_b.py", code=1)
            assert "\n    b\n" in block(out, "Nepal")
    # A locale we build must not hide the ones the system already has.
    have = subprocess.run(["locale", "-a"], stdout=subprocess.PIPE, text=True).stdout.split()
    named = next((n for n in have if n.lower() == "en_us.utf8"), None)
    if named and not any(n.lower() == "tr_tr.utf8" for n in have):
        code = f"import locale; locale.setlocale(locale.LC_ALL, '{named}')"
        run(fixtures, "--only", "TR:language", "--lang", "python", "--", sys.executable, "-c", code, code=0)
elif which == "javascript":
    need("node")
    out = run(fixtures / "javascript", "--countries", "TR,NP", "--", "node", "--test", code=1)
    assert "price" in block(out, "Türkiye") and "epoch hour" not in block(out, "Türkiye")
    assert "epoch hour" in block(out, "Nepal") and "clean" not in out
    # What the countries have in common, from one country alone. The rest it finds itself.
    with tempfile.TemporaryDirectory() as tmp:
        report = pathlib.Path(tmp) / "report.json"
        out = run(fixtures / "javascript", "--countries", "TR,NP", "--explain", "--json", report, "--", "node", "--test", code=1)
        assert "1 test fails where a number is not written as 1,234.5." in out
        assert "1 test fails where the clock was not a whole number of hours from UTC in 1970." in out
        assert "report.test.js:4" in out and "report.test.js:5" in out
        why = json.loads(report.read_text())["explanations"]
        assert [w["traits"] for w in why] == [["numbers_differ"], ["not_whole_hours_1970"]] and all(w["sure"] for w in why)
        assert {"TR"} <= set(why[0]["fails_in"]) and {"US"} & set(why[0]["passes_in"]) | {"CN"} & set(why[0]["passes_in"]) and len(json.loads(report.read_text())["countries"]) == 2
        out = run(fixtures / "javascript", "--countries", "US", "--explain", "--", "node", "--test", code=0)
        assert "fails where" not in out
    # A failure by chance is no pattern. The first test fails in the first two runs in one country, and with the
    # second the tests there stop before they have a result.
    with tempfile.TemporaryDirectory() as tmp:
        there = "const fs = require('fs'), nepal = new Date(0).getMinutes() == 30 && new Date(1.7e12).getTimezoneOffset() == -345\n"
        twice = f"(nepal && (fs.appendFileSync('{tmp}/n', 'x'), fs.statSync('{tmp}/n').size <= 2))"
        (pathlib.Path(tmp) / "a.test.js").write_text(there + f"require('node:test')('chance', () => require('assert').ok(!{twice}))\n")
        out = run(tmp, "--countries", "NP", "--explain", "--json", tmp + "/out.json", "--", "node", "--test", code=1)
        why = json.loads((pathlib.Path(tmp) / "out.json").read_text())["explanations"]
        assert "fails where" not in out and "passed there on another try" in out, out
        assert [(w["traits"], w["sure"], w["fails_in"], w["lines"]) for w in why] == [([], False, ["NP"], [])], why
        (pathlib.Path(tmp) / "a.test.js").write_text(there + "if (nepal) process.kill(process.ppid, 'SIGKILL')\nrequire('node:test')('b', () => {})\n")
        out = run(tmp, "--countries", "NP,US", "--explain", "--", "node", "--test", code=1)
        # It fails there each time, and that is enough to go by. Countries where tests are missing never count as passed.
        assert "1 test fails where the clock is UTC+5:45" in out and "  Fails in 1: NP" in out, out
    # A script of package.json puts its own time zone over ours, here two scripts away.
    with tempfile.TemporaryDirectory() as tmp:
        shutil.copy(fixtures / "javascript/report.test.js", tmp)
        (pathlib.Path(tmp) / "package.json").write_text('{"scripts": {"test": "npm run inner", "inner": "TZ=UTC node --test", "free": "node --test"}}')
        out = run(tmp, "--only", "NP:zone", "--", "npm", "test", code=3)
        assert "package.json fixes the time zone" in out and "NOT APPLIED" in block(out, "Nepal")
        assert "epoch hour" in block(run(tmp, "--only", "NP:zone", "--", "npm", "run", "free", code=1), "Nepal")
    # A test that sets the time zone itself does not see ours. The one next to it does.
    with tempfile.TemporaryDirectory() as tmp:
        shutil.copy(fixtures / "javascript/report.test.js", tmp)
        (pathlib.Path(tmp) / "own.test.js").write_text("require('./zone.js')\nrequire('node:test')('own', () => require('assert').equal(new Date(0).getMinutes(), 0))\n")
        (pathlib.Path(tmp) / "zone.js").write_text("process.env.TZ = 'UTC'\n")
        out = run(tmp, "--only", "NP:zone", "--json", tmp + "/out.json", "--", "node", "--test", code=1)
        assert "1 of 2 test files sets a time zone" in out and "own.test.js" in out and "epoch hour" in block(out, "Nepal")
        assert json.loads((pathlib.Path(tmp) / "out.json").read_text())["home"]["own_time_zone"] == ["own.test.js"]
        out = run(tmp, "--only", "NP:zone", "--", "node", "--test", "own.test.js", code=3)
        assert "zone.js fixes the time zone" in out and "NOT APPLIED" in block(out, "Nepal")
    # Turborepo prints what the test said the last time.
    with tempfile.TemporaryDirectory() as tmp:
        (pathlib.Path(tmp) / "fake.sh").write_text(
            "[ -e said ] && { echo 'a:test: cache hit, replaying logs 10eb7aac0eeb6d77'; exit 0; }\n"
            "echo 'a:test: cache miss, executing 10eb7aac0eeb6d77'; : > said\n")
        out = run(tmp, "--only", "NP:zone", "--lang", "js", "--", "sh", "fake.sh", code=4)
        assert "TURBO_FORCE=true" in out
elif which == "java":
    need("javac")
    cmd = ["--", "java", "Report.java"]
    out = run(fixtures / "java", "--countries", "TR,EG,FR", *cmd, code=1)
    assert "lower case" in block(out, "Türkiye") and "digits" in block(out, "Egypt")
    assert "passed" in block(out, "France")
    out = run(fixtures / "java", "--only", "EG:zone", *cmd, code=0)
    run(fixtures / "java", "--countries", "BV", *cmd, code=0)
    # Options in the build file win over ours, so that half was not checked.
    keep, cwd = copied("java")
    (cwd / "pom.xml").write_text("<argLine>-Duser.timezone=UTC</argLine>")
    out = run(cwd, "--countries", "FR", *cmd, code=0)
    assert "pom.xml fixes the time zone" in out and "language passed" in block(out, "France")
    (cwd / "pom.xml").write_text("<argLine>-Duser.timezone=UTC -Duser.language=en</argLine>")
    assert "NOT APPLIED" in block(run(cwd, "--countries", "FR", *cmd, code=3), "France")
    # Mill keeps its reports and its options in places of its own.
    with tempfile.TemporaryDirectory() as tmp:
        mill = pathlib.Path(tmp) / "mill"
        mill.write_text("#!/bin/sh\nd=out/foo/test/testForked.dest; mkdir -p $d; f=; s=0\n"
                        "[ $(date +%z) = +0545 ] && f='<failure message=\"45\"/>' && s=1\n"
                        "echo \"<testsuite><testcase classname='A' name='hour'>$f</testcase></testsuite>\" > $d/test-report.xml\nexit $s\n")
        mill.chmod(0o755)
        build = pathlib.Path(tmp) / "build.mill"
        build.write_text("def scalaVersion = \"3.3.6\"\n")
        out = run(tmp, "--only", "NP:zone", "--", "./mill", "foo.test", code=1)
        assert "passed (Scala)" in out and "A.hour" in block(out, "Nepal")
        build.write_text("def forkArgs = Seq(\"-Duser.timezone=UTC\")\n")
        assert "build.mill fixes the time zone" in run(tmp, "--only", "NP:zone", "--", "./mill", "foo.test", code=1)
        mill.write_text("#!/bin/sh\n")
        assert "NOT APPLIED" in block(run(tmp, "--only", "NP:zone", "--", "./mill", "foo.test", code=3), "Nepal")
elif which == "cpp":
    with tempfile.TemporaryDirectory() as build:
        subprocess.run(["cmake", "-S", fixtures / "cpp", "-B", build], check=True, capture_output=True)
        subprocess.run(["cmake", "--build", build], check=True, capture_output=True)
        out = run(build, "--countries", "TR,NP", "--", "ctest", code=1)
        assert "reads_decimal" in block(out, "Türkiye") and "epoch_minute" in nepal(build, out, "ctest")
        assert "rselsewhere.hpp" not in out
    # A folder of its own: the make on macOS misses changes within one second.
    with tempfile.TemporaryDirectory() as build:
        subprocess.run(["cmake", "-DWITHOUT_HELPER=ON", "-S", fixtures / "cpp", "-B", build], check=True, capture_output=True)
        subprocess.run(["cmake", "--build", build], check=True, capture_output=True)
        out = run(build, "--countries", "TR", "--", "ctest", code=0)
        assert "did not load rselsewhere.hpp" in out and "time zone passed" in block(out, "Türkiye")
        run(build, "--only", "TR:language", "--", "ctest", code=3)
    # CTest can set a time zone for a test.
    with tempfile.TemporaryDirectory() as tmp:
        for value, code in (("OTHER=1", 1), ("TZ=UTC", 3)):
            (pathlib.Path(tmp) / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.20)\nproject(z NONE)\nenable_testing()\n"
                f"add_test(NAME z COMMAND \"{sys.executable}\" -c \"import time; assert time.localtime(0).tm_min == 0\")\n"
                f"set_tests_properties(z PROPERTIES ENVIRONMENT \"A=1;{value}\")\n")
            subprocess.run(["cmake", "-B", "build"], cwd=tmp, check=True, capture_output=True)
            out = run(tmp, "--only", "NP:zone", "--lang", "python", "--", "ctest", "--test-dir", "build", code=code)
            assert ("build/CTestTestfile.cmake fixes the time zone" in out) == (code == 3)
    # So can a preset.
    with tempfile.TemporaryDirectory() as tmp:
        (pathlib.Path(tmp) / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.20)\nproject(z NONE)\nenable_testing()\n"
            f"add_test(NAME z COMMAND \"{sys.executable}\" -c \"import time; assert time.localtime(0).tm_min == 0\")\n")
        for value, code in ((None, 1), ("UTC", 3)):
            (pathlib.Path(tmp) / "CMakePresets.json").write_text(json.dumps({
                "version": 2,
                "configurePresets": [{"name": "d", "generator": "Unix Makefiles", "binaryDir": "${sourceDir}/build"}],
                "testPresets": [{"name": "t", "configurePreset": "d", "environment": {"TZ": value}}]}))
            subprocess.run(["cmake", "--preset", "d"], cwd=tmp, check=True, capture_output=True)
            out = run(tmp, "--only", "NP:zone", "--lang", "python", "--", "ctest", "--preset", "t", code=code)
            assert ("CMakePresets.json fixes the time zone" in out) == (code == 3)
    # A project in C only, already built. ctest builds nothing, so a plain copy needs CMake in the command.
    with tempfile.TemporaryDirectory() as tmp:
        project = pathlib.Path(tmp).resolve() / "c"
        project.mkdir()
        (project / "t.c").write_text("#include <locale.h>\n#include <string.h>\n"
                                     "int main(void) { return !strcmp(localeconv()->decimal_point, \",\"); }\n")
        (project / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.20)\nproject(c C)\nenable_testing()\nadd_executable(t t.c)\n"
            f'include("{(fixtures.parent.parent / "cpp/rselsewhere.cmake").as_posix()}")\n'
            "rselsewhere_test(t)\nadd_test(NAME comma COMMAND t)\n")
        subprocess.run(["cmake", "-B", "build"], cwd=project, check=True, capture_output=True)
        subprocess.run(["cmake", "--build", "build"], cwd=project, check=True, capture_output=True)
        found = subprocess.run([exe, "check", "--countries", "FR,US"], cwd=project, env=env, capture_output=True, text=True, encoding="utf-8")
        print(found.stdout + found.stderr)
        assert found.returncode == 1 or found.returncode == 2 and "sh -c 'cmake -B build && cmake --build build && ctest" in found.stderr
        assert not mac or found.returncode == 2
        out = run(project, "check", "--countries", "FR,US", "--", "sh", "-c",
                  "cmake -B build && cmake --build build && ctest --test-dir build", code=1)
        assert "comma" in block(out, "France") and "passed" in block(out, "United States")
        assert "No file in your project was changed" in out and (project / "build/CMakeCache.txt").exists()
        assert ("again: build" in out) == (found.returncode == 2)
elif which == "csharp":
    need("dotnet")
    keep, cwd = copied("csharp")
    out = run(cwd, "--countries", "TR,NP,US", "--", "dotnet", "test", code=1)
    assert "Report.ReadsPrice" in block(out, "Türkiye") and "Report.EpochMinute" not in block(out, "Türkiye")
    assert "Report.EpochMinute" in block(out, "Nepal") and "passed" in block(out, "United States")
    assert "Report.Clean" not in out
    run(cwd, "--", "dotnet", "test", "--no-build", "--filter", "Clean", code=0)
    built(cwd, "dotnet", "test")
    out = run(cwd, "--countries", "TR", "--", "dotnet", "test", "-p:InvariantGlobalization=true", code=3)
    assert "NOT APPLIED" in out and "passed" not in block(out, "Türkiye")
elif which == "kotlin":
    need("kotlinc")
    keep, cwd = copied("kotlin")
    subprocess.run(["kotlinc", "Report.kt", "-include-runtime", "-d", "report.jar"], cwd=cwd, check=True)
    cmd = ["--lang", "kotlin", "--", "java", "-jar", "report.jar"]
    out = run(cwd, "--countries", "TR,EG,NP,US", *cmd, code=1)
    assert "price" in block(out, "Türkiye") and "price" in block(out, "Egypt")
    assert "epoch minute" in block(out, "Nepal") and "passed" in block(out, "United States")
    assert "clean" not in out and "(Kotlin)" in out
    run(cwd, *cmd, "clean", code=0)
elif which == "go":
    need("go")
    keep, cwd = copied("go")
    cmd = ["go", "test", "-count=1"]
    out = run(cwd, "--countries", "TR,NP", "--", *cmd, code=1)
    assert "report TestEpochMinute" in block(out, "Nepal") and "minute is 30" in block(out, "Nepal")
    assert "time zone passed" in block(out, "Türkiye") and "TestClean" not in out
    run(cwd, "--", *cmd, "-run", "Clean", code=0)
    assert "NOT APPLIED" in run(cwd, "--only", "TR:language", "--", *cmd, code=3)
    # Fails only in the third run, so neither setting is the cause.
    (cwd / "chance_test.go").write_text(
        'package report\nimport ("os"; "testing")\nfunc TestChance(t *testing.T) {\n'
        '\tb, _ := os.ReadFile("runs")\n\tos.WriteFile("runs", append(b, 120), 0o644)\n'
        '\tif len(b) == 2 || len(b) == 4 {\n\t\tt.Fatal("chance")\n\t}\n}\n')
    out = run(cwd, "--countries", "TR", "--", *cmd, "-run", "Clean|Chance", code=0)
    assert "TestChance" not in out
    # A program that ends in the middle says nothing about the tests it left out.
    (cwd / "chance_test.go").write_text(
        'package report\nimport ("log"; "testing"; "time")\nfunc TestAlways(t *testing.T) { t.Fatal("x") }\n'
        'func TestLog(t *testing.T) {\n\tif time.Unix(0, 0).Minute() != 0 {\n\t\tlog.Fatal("no such zone")\n\t}\n}\n')
    out = run(cwd, "--countries", "NP", "--", *cmd, "-run", "Always|Log", code=1)
    assert "ended before all tests ran" in block(out, "Nepal")
    (cwd / "chance_test.go").unlink()
    (cwd / "runs").unlink()
    # Hidden behind another command, Go reuses its results and nothing is tested.
    (cwd / "Makefile").write_text("test:\n\tgo test .\n")
    assert "reused old test results" in run(cwd, "--countries", "NP", "--", "make", "test", code=4)
elif which == "rust":
    need("cargo")
    keep, cwd = copied("rust")
    out = run(cwd, "--countries", "TR,NP,US", "--", "cargo", "test", code=1)
    if mac:  # sys-locale asks macOS, not the environment
        assert "time zone passed" in block(out, "Türkiye")
    else:
        assert "report tests::decimal_mark" in block(out, "Türkiye")
    assert "epoch_minute" not in block(out, "Türkiye")
    assert "report tests::epoch_minute" in block(out, "Nepal") and "passed" in block(out, "United States")
    assert "tests::clean" not in out
    run(cwd, "--", "cargo", "test", "clean", code=0)
    built(cwd, "cargo", "test")
    # Cargo itself sets this one, and only "force" wins over the country.
    (cwd / ".cargo").mkdir()
    for force, code in (("false", 1), ("true", 3)):
        (cwd / ".cargo/config.toml").write_text('[env]\nTZ = { value = "UTC", force = %s }\n' % force)
        out = run(cwd, "--only", "NP:zone", "--", "cargo", "test", code=code)
        assert (".cargo/config.toml fixes the time zone" in out) == (code == 3)
    shutil.rmtree(cwd / ".cargo")
    # The standard library reads neither setting, so there is nothing to pass.
    (cwd / "Cargo.toml").write_text('[package]\nname = "report"\nversion = "0.0.0"\nedition = "2021"\n')
    (cwd / "src/lib.rs").write_text("#[test]\nfn clean() {}\n")
    assert "NOT APPLIED to any country" in run(cwd, "--", "cargo", "test", code=3)
elif which == "php":
    need("php")
    cmd = ["--", "php", "report.php"]
    out = run(fixtures / "php", "--countries", "TR,NP,US", *cmd, code=1)
    assert "price" in block(out, "Türkiye") and "epoch minute" not in block(out, "Türkiye")
    assert "epoch minute" in nepal(fixtures / "php", out, "php", "report.php")
    assert "passed" in block(out, "United States") and "clean" not in out
    run(fixtures / "php", *cmd, "clean", code=3 if mac else 0)  # not every locale exists there
elif which == "ruby":
    need("ruby")
    cmd = ["--", "ruby", "test_report.rb"]
    out = run(fixtures / "ruby", "--countries", "TR,NP", *cmd, code=1)
    assert "ReportTest#test_epoch_minute" in block(out, "Nepal") and "time zone passed" in block(out, "Türkiye")
    assert "test_clean" not in out
    run(fixtures / "ruby", *cmd, "-n", "test_clean", code=0)
    # A locale that is not there must not turn text into ASCII.
    code = "exit(Encoding.default_external == Encoding::UTF_8)"
    assert "only the time zone checked" in run(fixtures, "--countries", "TR:fr", "--", "ruby", "-e", code, code=0)
elif which == "swift":
    need("swift")
    keep, cwd = copied("swift")
    out = run(cwd, "--countries", "TR,NP", "--", "swift", "test", code=1)
    assert "ReportTests" in block(out, "Nepal") and "ReportTests.swift: modernEpochMinute()" in block(out, "Nepal")
    assert "time zone passed" in block(out, "Türkiye") and "lean" not in out
    assert "testEpochMinute" in run(cwd, "--only", "NP:zone", "--", "swift", "test", "--parallel", code=1)
    run(cwd, "--countries", "NP,TR,US", "--", "swift", "test", "--filter", "[cC]lean", code=0)
    assert "NOT APPLIED" in run(cwd, "--only", "TR:language", "--", "swift", "test", "--filter", "[cC]lean", code=3)
    run(cwd, "--", "xcodebuild", "test", code=2)
    built(cwd, "swift", "test")
elif which == "dart":
    need("dart")
    keep, cwd = copied("dart")
    subprocess.run(["dart", "pub", "get"], cwd=cwd, check=True, stdout=subprocess.DEVNULL)
    out = run(cwd, "--countries", "TR,NP,US", "--", "dart", "test", code=1)
    if mac:  # Dart asks macOS, not the environment
        assert "time zone passed" in block(out, "Türkiye")
    else:
        assert "price" in block(out, "Türkiye") and "epoch minute" not in block(out, "Türkiye")
    assert "epoch minute" in block(out, "Nepal") and "passed" in block(out, "United States")
    assert "clean" not in out
    run(cwd, "--", "dart", "test", "-n", "clean", code=0)
elif which == "scala":
    need("sbt")
    env["COURSIER_MODE"] = "offline"  # see fetch_scala()
    keep, cwd = copied("scala")
    out = run(cwd, "--countries", "TR,NP", "--", "sbt", "test", code=1)
    assert "Report.price" in block(out, "Türkiye") and "epoch minute" not in block(out, "Türkiye")
    assert "Report.epoch minute" in block(out, "Nepal") and "clean" not in out
    run(cwd, "--countries", "TR,NP", "--", "sbt", "testOnly *Report -- -z clean", code=0)
    built(cwd, "sbt", "test")
    # A server would answer every country with the settings of its first run.
    run(cwd, "--", "sbt", "--client", "test", code=2)
    run(cwd, "--", "sbt", "testQuick", code=2)
    (cwd / "project/build.properties").write_text("sbt.version = 2.1.4\n")
    run(cwd, "--", "sbt", "testFull", code=2)
    run(cwd, "--", "sbt", "--server", "core/test", code=2)
    (cwd / "project/target/active.json").write_text("{}")
    assert "sbt server is running" in run(cwd, "--", "true", code=4)
    # Left behind by an sbt that is gone.
    (cwd / "project/target/active.json").write_text('{"uri":"local:///nowhere/sock"}')
    run(cwd, "--countries", "TR", "--", "true", code=0)
elif which == "r":
    need("Rscript")
    keep, cwd = copied("r")
    cmd = ["--", "Rscript", "report.R"]
    out = run(cwd, "--countries", "TR,NP,US", *cmd, code=1)
    assert "month name" in block(out, "Türkiye") and "epoch minute" not in block(out, "Türkiye")
    assert "epoch minute" in nepal(cwd, out, "Rscript", "report.R")
    assert "passed" in block(out, "United States") and "clean" not in out
    run(cwd, *cmd, "clean", code=3 if mac else 0)
    # R reads this file at start-up, and it wins over the environment.
    (cwd / ".Renviron").write_text("TZ=UTC\n")
    out = run(cwd, "--only", "NP:zone", *cmd, code=3)
    assert "NOT APPLIED" in block(out, "Nepal") and "passed" not in block(out, "Nepal")
elif which == "elixir":
    need("mix")
    keep, cwd = copied("elixir")
    out = run(cwd, "--countries", "TR,NP", "--", "mix", "test", code=1)
    assert "ReportTest test epoch minute" in block(out, "Nepal") and "time zone passed" in block(out, "Türkiye")
    assert "clean" not in out
    run(cwd, "--", "mix", "test", "--only", "clean", code=0)
    built(cwd, "mix", "test")
    run(cwd, "--", "mix", "test", "--stale", code=2)
    code = "if :file.native_name_encoding() != :utf8, do: System.halt(1)"
    assert "only the time zone checked" in run(cwd, "--countries", "TR:fr", "--", "elixir", "-e", code, code=0)
    # "slow" fails at random. Seen to fail at home as well, it is not the fault of a country, and of no later one.
    with tempfile.TemporaryDirectory() as tmp:
        (pathlib.Path(tmp) / "fake.sh").write_text(
            "n=$(($(cat n 2>/dev/null || echo 0) + 1)); echo $n > n\n"
            "t() { printf '\\n  1) test %s (DemoTest)\\n     test/demo_test.exs:5\\n     no reply\\n     stacktrace:\\n' $1; }\n"
            "bad=0; [ $n -lt 3 ] || { t slow; bad=1; }\n"
            "[ $(date +%z) != +0545 ] || { t clock; bad=$((bad + 1)); }\n"
            "printf '\\nResult: %s/2 passed\\n' $((2 - bad)); [ $bad = 0 ]\n")
        out = run(tmp, "--countries", "NP,US", "--lang", "elixir", "--", "sh", "fake.sh", code=1)
        assert "clock" in block(out, "Nepal") and "slow" not in out and "time zone passed" in block(out, "United States")
elif which == "lua":
    lua = next((n for n in ("lua", "lua5.4", "luajit") if shutil.which(n)), "lua")
    need(lua)
    cmd = ["--", lua, "report.lua"]
    out = run(fixtures / "lua", "--sets-locale", "--countries", "TR,NP,US", *cmd, code=1)
    assert "price" in block(out, "Türkiye") and "epoch minute" not in block(out, "Türkiye")
    assert "epoch minute" in nepal(fixtures / "lua", out, lua, "report.lua")
    assert "passed" in block(out, "United States") and "clean" not in out
    run(fixtures / "lua", "--sets-locale", *cmd, "clean", code=3 if mac else 0)
    # Without the option nobody has said that the language was asked for.
    out = run(fixtures / "lua", "--countries", "TR", *cmd, "clean", code=0)
    assert "time zone passed" in block(out, "Türkiye")
    run(fixtures / "lua", "--only", "TR:language", *cmd, "clean", code=3)
elif which == "perl":
    need("prove")
    cmd = ["--", "prove", "t"]
    for verbose in [], ["-v"]:
        out = run(fixtures / "perl", "--countries", "TR,NP,US", *cmd, *verbose, code=1)
        assert "1 failed only here" in block(out, "Türkiye") and "t/report.t: month name" in block(out, "Türkiye")
        assert "t/report.t: epoch minute" in nepal(fixtures / "perl", out, "prove", "t", *verbose)
        assert "passed" in block(out, "United States") and "clean" not in out
    run(fixtures / "perl", "--", "prove", "t/clean.t", code=3 if mac else 0)
    with tempfile.TemporaryDirectory() as tmp:
        t = pathlib.Path(tmp) / "t"
        t.mkdir()
        zone = ["--only", "NP:zone", "--", "prove", "t"]
        # Two tests of one name. The first always fails and must not hide the other.
        (t / "a.t").write_text("use Test::More; my $m = (localtime 0)[1];\n"
                               "ok(!($_ == 1 || $m && $_ == 3), 'value') for 1..3;\ndone_testing;\n")
        assert "more failed tests than at home" in block(run(tmp, *zone, code=1), "Nepal")
        # Nothing ran at home, so nothing was compared.
        (t / "a.t").write_text("die 'no such module';\n")
        assert "no such module" in run(tmp, *zone, code=4)
        # What fails at home must not hide that the file dies elsewhere.
        (t / "a.t").write_text("use Test::More; ok 0, 'known'; ok 1;\ndie 'no clock' if (localtime 0)[1];\ndone_testing;\n")
        nepal_part = block(run(tmp, *zone, code=1), "Nepal")
        assert "died with wait status" in nepal_part and "known" not in nepal_part
        # A TODO test that passes is no failure.
        (t / "a.t").write_text("use Test::More; ok 1;\nTODO: { local $TODO = 'later'; ok((localtime 0)[1], 'b') }\ndone_testing;\n")
        run(tmp, *zone, code=0)
        # prove starts what the first line of a test says.
        (t / "a.t").write_text("#!/usr/bin/env sh\necho 1..1\necho ok 1 - a\n")
        assert "(other)" in run(tmp, *zone, code=0)
elif which == "check":
    # The tests run in a copy, and what is known does not fail the run.
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp).resolve()
        project = tmp / "a project"
        project.mkdir()
        (project / "old.txt").write_text("old")
        (project / "test_a.py").write_text(
            "import os, pathlib, time, unittest\n"
            "class T(unittest.TestCase):\n"
            "    def test_zone(self): self.assertEqual(time.timezone, 0)\n"
            "    def test_write(self):\n"
            "        pathlib.Path('made.txt').write_text('x'); pathlib.Path('old.txt').write_text('new'); os.remove('test_a.py')\n"
            "        pathlib.Path('test_a.py').write_text(open(__file__).read() if os.path.exists(__file__) else SOURCE)\n"
            "SOURCE = open(__file__).read()\n"
            "unittest.main()\n")
        cmd = ["--", sys.executable, "test_a.py"]
        out = run(project, "check", "--only", "NP:zone", *cmd, code=1)
        assert "test_zone" in out and "No file in your project was changed" in out
        assert sorted(p.name for p in project.iterdir()) == ["old.txt", "test_a.py"] and (project / "old.txt").read_text() == "old"
        # A test that knows another way in is noticed.
        way = tmp / "way.py"
        way.write_text(f"import pathlib; pathlib.Path({str(tmp)!r}, 'a pro' + 'ject', 'late.txt').write_text('x'); print('ok 1 - a')\n")
        if mac:
            assert "1 file in your project changed" in run(project, "check", "--only", "NP:zone", "--lang", "python", "--", sys.executable, str(way), code=0)
            (project / "late.txt").unlink()
        # Known differences.
        known = tmp / "known.txt"
        assert "reproduce: rselsewhere check --only NP:zone" in out
        run(project, "check", "--only", "NP:zone", "--save-known", str(known), *cmd, code=0)
        assert "NP\ttest_zone" in known.read_text()
        out = run(project, "check", "--countries", "NP,US", "--known", str(known), "--json", str(tmp / "r.json"), "--only", "zone", *cmd, code=1)
        assert "1 failed only here, known" in block(out, "Nepal") and "test_zone" in block(out, "United States")
        found = json.loads((tmp / "r.json").read_text(encoding="utf-8"))["countries"]
        assert [c["differences"][0]["known"] for c in found] == [True, False]
        known.write_text(known.read_text() + "NP\ttest_fixed\n")
        assert "1 known difference did not come back" in run(project, "check", "--only", "NP:zone", "--known", str(known), *cmd, code=0)
        # That test may need the language, which was not tried here. So its line stays.
        assert "only the time zone was checked" in run(project, "check", "--only", "NP:zone", "--save-known", str(known), "--known", str(known), *cmd, code=0)
        assert "NP\ttest_fixed\n" in known.read_text() and "NP\ttest_zone" in known.read_text()
        # A full run knows. git may have changed the ends of the lines.
        known.write_bytes(known.read_bytes().replace(b"NP\ttest_fixed\n", b"US\ttest_fixed\n").replace(b"\n", b"\r\n"))
        musl = bool(list(pathlib.Path("/lib").glob("ld-musl-*")))  # has no languages, so nothing is known there
        run(project, "check", "--countries", "US", "--save-known", str(known), "--known", str(known), *cmd, code=3 if musl else 0)
        assert ("test_fixed" in known.read_text()) == musl and "NP\ttest_zone" in known.read_text()
        # A failure without a name would hide all others, so it is not saved.
        run(project, "check", "--only", "NP:zone", "--save-known", str(known), "--lang", "python", "--",
            sys.executable, "-c", "import sys, time; sys.exit(time.timezone != 0)", code=1)
        run(project, "check", "--save-known", str(project / "old.txt"), *cmd, code=2)
        assert (project / "old.txt").read_text() == "old"
        # A virtual environment writes down where it is. The one in the copy must not lead back, mounted or not.
        subprocess.run([sys.executable, "-m", "venv", "--without-pip", project / "v"], check=True)
        packages = next((project / "v").rglob("site-packages"))
        # Our own check of the runtime writes nothing either. Python compiles what a .pth file imports.
        (packages / "hook.pth").write_text(f"import hook\n{project}/src\n")
        (packages / "hook.py").write_text("")
        (project / "src").mkdir()
        (project / "src/mine.py").write_text("import pathlib; pathlib.Path(__file__).with_name('ran').write_text('x')\n")
        tool = project / "v/bin/tool"
        tool.write_text(f"#!{'/usr/bin/env ' if ' ' in str(project) else ''}{project}/v/bin/python\nimport mine\n")
        python = str(project / "v/bin/python")
        out = run(project, "check", "--only", "NP:zone", "--", python, str(tool), code=0)
        assert "No file in your project was changed" in out
        assert not list(packages.rglob("hook*.pyc")) and not (project / "src/ran").exists()
        # The same environment outside the project cannot be copied. Then the report says so.
        # Only rselsewhere itself can tell whether it may mount: the system can allow that for one program alone.
        (tmp / "knows").mkdir()
        (tmp / "knows/path").write_text(str(tmp / "knows"))
        allowed = subprocess.run([exe, "check", "--only", "NP:zone", "--", sys.executable, "-c", "pass"],
                                 cwd=tmp / "knows", env=env, capture_output=True).returncode == 0
        assert not (mac and allowed)
        shutil.move(project / "v", tmp / "v")
        out = run(project, "check", "--only", "NP:zone", "--", str(tmp / "v/bin/python"), "-c", "pass", code=0)
        assert ("with a link to its folder" in out) != allowed
        # What the build tool makes again is left out, and other files that know the path stop it.
        (project / "Cargo.toml").write_text("")
        (project / "target").mkdir()
        (project / "target/CACHEDIR.TAG").write_text(str(project))
        out = run(project, "check", "--only", "NP:zone", "--", sys.executable, "-c", "pass", code=0)
        assert ("again: target" in out) != allowed and (project / "target/CACHEDIR.TAG").exists()
        (project / "where").write_text(str(project))
        run(project, "check", "--only", "NP:zone", "--", sys.executable, "-c", "pass", code=0 if allowed else 2)
        for name in "Cargo.toml", "where":
            (project / name).unlink()
        shutil.rmtree(project / "target")
        # Files that cannot be written are noticed before the tests run.
        for option in "--json", "--summary", "--save-known":
            out = subprocess.run([exe, "check", option, "no-such-folder/x", *cmd], cwd=project, env=env, capture_output=True, text=True)
            assert out.returncode == 2 and "cannot write" in out.stderr and "Your settings" not in out.stdout
        # --json replaces only what it wrote itself.
        (project / "price.py").write_text("PRICE = 1\n")
        out = subprocess.run([exe, "check", "--json", "price.py", *cmd], cwd=project, env=env, capture_output=True, text=True)
        assert (project / "price.py").read_text() == "PRICE = 1\n", "--json wrote over a file of the project"
        assert out.returncode == 2 and "price.py was not written by --json" in out.stderr and "Your settings" not in out.stdout
        (project / "price.py").unlink()
        mine = tmp / "mine.json"
        mine.write_text("")  # as mktemp makes it
        for _ in range(2):
            run(project, "check", "--only", "NP:zone", "--json", str(mine), *cmd, code=1)
            assert json.loads(mine.read_text(encoding="utf-8"))["schema_version"] == 1
        run(project, "check", "--only", "NP:zone", "--json", "/dev/null", *cmd, code=1)
        # Nor does it replace a file that came while the tests ran.
        late = tmp / "late.json"
        makes = f"import pathlib; pathlib.Path({str(late)!r}).write_text('late'); print('ok 1 - a')"
        run(project, "check", "--only", "NP:zone", "--lang", "python", "--json", str(late), "--", sys.executable, "-c", makes, code=5)
        assert late.read_text() == "late"
        # The temporary folder can be written in many ways.
        (tmp / "other").mkdir()
        (project / "in").mkdir()
        (tmp / "link").symlink_to(project / "in")
        for folder, code in (f"{project}/../other", 1), ("../other", 1), ("in", 2), (f"{project}/../link", 2), (str(tmp / "link"), 2):
            env["TMPDIR"] = folder
            out = subprocess.run([exe, "check", "--only", "NP:zone", *cmd], cwd=project, env=env, capture_output=True, text=True)
            assert out.returncode == code and ("the temporary folder is inside the project" in out.stderr) == (code == 2), (folder, out)
            assert not list((tmp / "other").iterdir()) and not list((project / "in").iterdir()), folder
        del env["TMPDIR"]
        (tmp / "link").unlink()
        (project / "in").rmdir()
        # --logs and --summary leave the files of somebody else alone, and a log that was changed since.
        quick = ["--only", "NP:zone", "--lang", "python"]
        says = ["--", sys.executable, "-c", "print('ok 1 - a')"]
        logs = tmp / "logs"
        for name in "NP.log", "baseline-1.log", "FR-explain-zone.log", ".rselsewhere-logs":
            logs.mkdir()
            (logs / name).write_text("mine")
            out = subprocess.run([exe, "check", *quick, "--logs", str(logs), *says], cwd=project, env=env, capture_output=True, text=True)
            assert {p.name: p.read_text() for p in logs.iterdir()} == {name: "mine"}, f"--logs wrote over {name}"
            assert out.returncode == 2 and f"{name} was not written by --logs" in out.stderr and "Your settings" not in out.stdout
            shutil.rmtree(logs)
        logs.mkdir()
        (logs / "np.txt").write_text("mine")
        (logs / "app.log").write_text("mine")
        for _ in range(2):
            run(project, "check", *quick, "--logs", str(logs), *says, code=0)
            assert (logs / "NP.log").read_text().startswith("ok 1") and (logs / "app.log").read_text() == (logs / "np.txt").read_text() == "mine"
        (logs / "NP.log").write_text("noted")
        run(project, "check", *quick, "--logs", str(logs), *says, code=2)
        assert (logs / "NP.log").read_text() == "noted"
        (logs / "NP.log").unlink()
        (tmp / "far.txt").write_text("far")
        (logs / "NP.log").symlink_to(tmp / "far.txt")
        run(project, "check", *quick, "--logs", str(logs), *says, code=2)
        assert (tmp / "far.txt").read_text() == "far"
        (logs / "NP.log").unlink()
        makes = f"import pathlib; pathlib.Path({str(logs / 'NP.log')!r}).write_text('late'); print('ok 1 - a')"
        out = run(project, "check", *quick, "--logs", str(logs), "--", sys.executable, "-c", makes, code=0)
        assert "NP.log was not saved" in out and (logs / "NP.log").read_text() == "late"
        shutil.rmtree(logs)
        (project / "price.py").write_text("PRICE = 1\n")
        out = subprocess.run([exe, "check", *quick, "--summary", "price.py", *says], cwd=project, env=env, capture_output=True, text=True)
        assert (project / "price.py").read_text() == "PRICE = 1\n", "--summary added to a file of the project"
        assert out.returncode == 2 and "price.py was not written by --summary" in out.stderr and "Your settings" not in out.stdout
        (project / "price.py").unlink()
        page = tmp / "page.md"
        for start, reports in ("", 1), (None, 2):
            if start is not None: page.write_text(start)
            run(project, "check", *quick, "--summary", str(page), *says, code=0)
            assert page.read_text().count("### rsElsewhere") == reports
        page.write_text("# My page\n")  # an earlier command of the same step wrote this
        env["GITHUB_STEP_SUMMARY"] = str(page)
        run(project, "check", *quick, "--summary", str(page), *says, code=0)
        assert page.read_text().startswith("# My page\n### rsElsewhere")
        del env["GITHUB_STEP_SUMMARY"]
        # Wrong places for a report are noticed before the tests run.
        for args, text in ((["--json", str(tmp / "one"), "--summary", str(tmp / "one")], "--json and --summary name the same file"),
                           (["--json", f"{project}/new", "--save-known", f"{project}/x/../new"], "--json and --save-known name the same file"),
                           (["--json", "test_a.py/x"], "cannot write")):
            out = subprocess.run([exe, "check", *quick, *args, *says], cwd=project, env=env, capture_output=True, text=True)
            assert out.returncode == 2 and text in out.stderr and "Your settings" not in out.stdout, out
        # Every run has a log of its own.
        run(project, "check", "--countries", "CH:fr,CH:it,CH", "--only", "zone", "--lang", "python", "--logs", str(logs), *says, code=0)
        assert {"CH.log", "CH-fr.log", "CH-it.log"} <= {p.name for p in logs.iterdir()}
        if not mac:
            run(project, "check", "--lang", "other", "--dates", "2030-06-15,2030-06-15@Asia/Tokyo", "--logs", str(logs), *says, code=0)
            assert {"2030-06-15.log", "2030-06-15@Asia_Tokyo.log"} <= {p.name for p in logs.iterdir()}
        shutil.rmtree(logs)
        # GitHub Actions takes a line that starts with two colons for a command, also behind spaces.
        loud = "import time; print('1..1'); print('not ok 1 - ::error::evil' if time.timezone else 'ok 1 - ::error::evil')"
        env["GITHUB_ACTIONS"] = "true"
        out = run(project, "check", *quick, "--", sys.executable, "-c", loud, code=1)
        del env["GITHUB_ACTIONS"]
        assert "::error::evil" in out and not any(line.strip().startswith("::") for line in out.splitlines()), out
        # Our own logs are no change to the project.
        (tmp / "clean.py").write_text("print('ok 1 - a')\n")
        clean = ["--only", "NP:zone", "--", sys.executable, str(tmp / "clean.py")]
        assert "No file in your project was changed" in run(project, "check", "--logs", "logs/", *clean, code=0)
        assert (project / "logs/NP.log").exists()
        shutil.rmtree(project / "logs")
        # When the command breaks, nobody knows whether the known tests still fail.
        breaks = tmp / "breaks.py"
        breaks.write_text("import os, sys, time\nif time.timezone and os.environ.get('BROKEN'): sys.exit(3)\n"
                          "print('1..1\\n' + ('not ' if time.timezone else '') + 'ok 1 - zone')\nsys.exit(time.timezone != 0)\n")
        known.unlink()
        args = ["check", "--only", "NP:zone", "--known", str(known), "--save-known", str(known), "--", sys.executable, str(breaks)]
        run(project, *args[:3], *args[5:], code=0)
        env["BROKEN"] = "1"
        assert "did not come back" not in run(project, *args, code=1)
        del env["BROKEN"]
        assert "NP\tzone" in known.read_text()
        # Whoever reads the output can stop early. Then nothing goes on and nothing stays behind.
        spaced = tmp / "a temporary folder"
        spaced.mkdir()
        env["TMPDIR"] = str(spaced)
        p = subprocess.Popen([exe, "check", "--countries", "US,GB,NP", "--only", "zone", "--", "sh", "-c", "sleep 1; echo ok 1 - a"],
                             cwd=project, env=env, stdout=subprocess.PIPE)
        p.stdout.readline()
        p.stdout.close()
        assert p.wait(timeout=60) == 130 and list(spaced.iterdir()) == []
        # A space in that folder. pytest and others split their variables there.
        if subprocess.run([sys.executable, "-c", "import pytest"], capture_output=True).returncode == 0:
            (project / "test_b.py").write_text("import time\ndef test_b(): assert time.timezone == 0\n")
            assert "test_b.test_b" in run(project, "check", "--only", "NP:zone", "--", sys.executable, "-m", "pytest", "test_b.py", code=1)
            (project / "test_b.py").unlink()
        if not mac:
            assert "Set TMPDIR to one without" in run(project, "check", "--dates", "2028-02-29", *clean[2:], code=3)
        del env["TMPDIR"]
        # Finding the command.
        run(project, "check", code=2)
        (project / "package.json").write_text('{"name": "x", "scripts": {"build": "x", "test": "node --test"}}')
        (project / "go.mod").write_text("module x\n")
        out = subprocess.run([exe, "check"], cwd=project, env=env, capture_output=True, text=True).stderr
        assert "check -- npm test" in out and "check -- go test -count=1 -v ./..." in out
        assert list(project.rglob("*.xml")) == []
        for word in "list", "help", "version":
            run(project, word, code=0)
        assert run(project, "list", "--tier", "standard", code=0) == run(project, "--tier", "standard", "--list", code=0)
elif which == "dates":
    # What one test does on another date, whatever the language.
    with tempfile.TemporaryDirectory() as tmp:
        code = (
            "import datetime, os, tempfile, threading, time, unittest\n"
            "class T(unittest.TestCase):\n"
            "    def test_expired(self): self.assertLess(datetime.date.today().year, 2030)\n"
            "    def test_zone(self): self.assertEqual(time.timezone, 0)\n"
            "    def test_new_file(self):\n"
            "        with tempfile.NamedTemporaryFile() as f: self.assertLess(abs(time.time() - os.stat(f.name).st_mtime), 5)\n"
            "    def test_file_time(self):\n"
            "        with tempfile.NamedTemporaryFile() as f:\n"
            "            os.utime(f.name, (1e9, 1e9)); self.assertEqual(os.stat(f.name).st_mtime, 1e9)\n"
            "    def test_wait(self):\n"
            "        start = time.monotonic(); threading.Event().wait(0.2)\n"
            "        self.assertTrue(0.19 < time.monotonic() - start < 5)\n"
            "unittest.main()\n")
        (pathlib.Path(tmp) / "t.py").write_text(code)
        cmd = ["--", sys.executable, "t.py"]
        if sys.platform != "linux":
            assert "NOT APPLIED" in run(tmp, "--dates", "all", *cmd, code=3)
            sys.exit(0)
        out = run(tmp, "--dates", "2030-06-15,2029-06-15@Asia/Tokyo", "--json", "r.json", *cmd, code=1)
        assert "cause: any other date, such as 2030-06-01" in out and "cause: time zone" in out
        found = json.loads((pathlib.Path(tmp) / "r.json").read_text(encoding="utf-8"))
        assert found["dates_summary"]["differs"] == 2 and found["countries"] == [] and [d["date"] for d in found["dates"]] == ["2030-06-15", "2029-06-15"]
        assert [[x["cause"] for x in d["differences"]] for d in found["dates"]] == [["any_date"], ["time_zone"]]
        # Countries and dates in one go.
        out = run(tmp, "--only", "NP:zone", "--dates", "2027-06-15", *cmd, code=1)
        assert "test_zone" in block(out, "Nepal") and "passed" in block(out, "2027-06-15")
        # The hour that comes twice, the first time. An hour later on the clock is two hours later there.
        (pathlib.Path(tmp) / "h.py").write_text(
            "import datetime, time, unittest\n"
            "class T(unittest.TestCase):\n"
            "    def test_in_an_hour(self): self.assertLess((datetime.datetime.now() + datetime.timedelta(hours=1)).timestamp() - time.time(), 3601)\n"
            "    def test_clean(self): self.assertEqual(datetime.datetime.fromtimestamp(time.time() + 3600).minute, datetime.datetime.now().minute)\n"
            "    def test_late(self): self.assertTrue(datetime.date.today().year != 2029 or datetime.datetime.now().hour == 23)\n"
            "unittest.main()\n")
        cmd = ["--", sys.executable, "h.py"]
        out = run(tmp, "--dates", "clock-back", "--json", "r.json", *cmd, code=1)
        assert "test_in_an_hour" in out and "test_clean" not in out and "cause: this date" in out
        day = json.loads((pathlib.Path(tmp) / "r.json").read_text(encoding="utf-8"))["dates"][0]
        assert day["name"] == "clock-back" and day["hour"] == 1 and len(day["differences"]) == 1
        again = re.search(r"reproduce: rselsewhere (--dates \S+T01@\S+) --", out)[1].split()
        assert "test_in_an_hour" in run(tmp, *again, *cmd, code=1)
        run(tmp, "--dates", "2029-06-15T23", *cmd, code=0)
        assert "test_late" in run(tmp, "--dates", "2029-06-15T22", *cmd, code=1)
        # No test program saw the date, so this is not a pass.
        for lang in "python", "java", "cpp", "rust":
            assert "NOT APPLIED" in run(tmp, "--dates", "leap-day", "--lang", lang, "--", "/bin/true", code=3)
    for wrong in "2027-02-29", "2027-13-01", "1960-01-01", "someday", "2027-01-01@No/Where", "2027-01-01@../x", "2027-01-01T24", "2027-01-01T1:30", "":
        run(fixtures, "--dates", wrong, "--", "true", code=2)
elif which in ("places-python", "places-javascript"):
    if which == "places-python":
        cmd = [sys.executable, "test_places.py"]
        clean = [*cmd, "Places.test_clean"]
    else:
        need("node")
        cmd = ["node", "--test"]
        clean = [*cmd, "--test-name-pattern=clean"]
    cpus = len(os.sched_getaffinity(0)) if sys.platform == "linux" else 0
    assert cpus != 1, "this needs a computer with two processors"
    out = run(fixtures / "places", "--places", "all", *(["--lang", "python"] if "python" in which else []), "--", *cmd, code=1)
    space, one = block(out, "temp with space"), block(out, "one cpu")
    assert "copy" in space and "pool" not in space and "cause: the space" in space
    assert "copy" not in one and ("pool" in one and "cause: one processor" in one if cpus else "NOT APPLIED" in one)
    assert "clean" not in out.lower().replace(which, "")
    run(fixtures / "places", "--places", "all", "--", *clean, code=0 if cpus else 3)
elif which == "places":
    with tempfile.TemporaryDirectory() as tmp:
        t = pathlib.Path(tmp) / "t.py"

        def unittests(body):
            t.write_text("import os, pathlib, tempfile, unittest\nclass T(unittest.TestCase):\n" + body + "unittest.main()\n")

        cmd = ["--places", "temp-with-space", "--json", "r.json", "--", sys.executable, "t.py"]
        # Not the space but the author's own folder.
        unittests("    def test_home(self):\n"
                  "        with tempfile.TemporaryDirectory() as f: self.assertFalse('rselsewhere-' in f)\n")
        assert "cause: any other temporary folder" in run(tmp, *cmd, code=1)
        r = json.loads((pathlib.Path(tmp) / "r.json").read_text(encoding="utf-8"))
        assert r["countries"] == r["dates"] == [] and r["places_summary"]["differs"] == 1
        assert r["places"][0]["differences"][0]["cause"] == "any_temp_folder"
        # Fails the first time only.
        unittests("    def test_once(self):\n"
                  "        with tempfile.TemporaryDirectory() as f:\n"
                  "            seen = pathlib.Path('seen'); first = ' ' in f and not seen.exists()\n"
                  "            if first: seen.touch()\n"
                  "            self.assertFalse(first)\n")
        assert "passed, 1 failed once and passed when tried again" in run(tmp, *cmd, code=0)
        r = json.loads((pathlib.Path(tmp) / "r.json").read_text(encoding="utf-8"))
        assert r["places"][0]["result"] == "same" and len(r["places"][0]["failed_once"]) == 1
        # Tests that write no temporary file show nothing.
        unittests("    def test_a(self): pass\n")
        out = run(tmp, *cmd, code=3)
        assert "NOT APPLIED" in out and "passed" not in block(out, "temp with space")
        # What a script without quotes writes next to the folder goes away with it.
        leaves_nothing(tmp, "--places", "temp-with-space", "--", "sh", "-c", "echo x > $TMPDIR/x; mktemp -p \"$TMPDIR\" >/dev/null")
    assert "NOT APPLIED" in run(fixtures, "--places", "temp-with-space", "--lang", "java", "--", "true", code=3)
    if sys.platform == "linux" and shutil.which("taskset"):
        out = subprocess.run(["taskset", "-c", str(min(os.sched_getaffinity(0))), exe, "--places", "one-cpu", "--", "true"],
                             cwd=fixtures, env=env, capture_output=True, text=True)
        assert out.returncode == 3 and "only one processor here anyway" in out.stdout
    # The other options go together with it, and nothing changes without it.
    out = run(fixtures / "places", "--only", "NP:zone", "--dates", "2027-06-15", "--places", "temp-with-space", "--", sys.executable,
              "test_places.py", "Places.test_clean", code=0 if not mac else 3)
    assert "3 checked" in out or mac
    for wrong in "space", "", ",":
        run(fixtures, "--places", wrong, "--", "true", code=2)
elif which == "dates-python":
    f = fixtures / "dates/python"
    dates(f, sys.executable, "test_dates.py", clean=[sys.executable, "test_dates.py", "Dates.test_clean"])
elif which == "dates-javascript":
    need("node")
    dates(fixtures / "dates/javascript", "node", "--test", clean=["node", "--test", "--test-name-pattern=clean"])
elif which == "dates-php":
    need("php")
    dates(fixtures / "dates/php", "php", "dates.php", clean=["php", "dates.php", "clean"])
elif which == "dates-ruby":
    need("ruby")
    dates(fixtures / "dates/ruby", "ruby", "test_dates.rb", clean=["ruby", "test_dates.rb", "-n", "test_clean"])
elif which == "dates-perl":
    need("prove")
    dates(fixtures / "dates/perl", "prove", "t", clean=["prove", "t/clean.t"])
elif which == "dates-lua":
    lua = next((n for n in ("lua", "lua5.4", "luajit") if shutil.which(n)), "lua")
    need(lua)
    dates(fixtures / "dates/lua", lua, "dates.lua", clean=[lua, "dates.lua", "clean"])
elif which == "dates-r":
    need("Rscript")
    dates(fixtures / "dates/r", "Rscript", "dates.R", clean=["Rscript", "dates.R", "clean"])
elif which == "dates-java":
    need("javac")
    dates(fixtures / "dates/java", "java", "Report.java")
elif which == "dates-kotlin":
    need("kotlinc")
    keep, cwd = copied("dates/kotlin")
    subprocess.run(["kotlinc", "Report.kt", "-include-runtime", "-d", "report.jar"], cwd=cwd, check=True)
    cmd = ["java", "-jar", "report.jar"]
    dates(cwd, *cmd, clean=[*cmd, "clean"], lang=["--lang", "kotlin"])
elif which == "dates-scala":
    need("sbt")
    env["COURSIER_MODE"] = "offline"  # see fetch_scala()
    keep, cwd = copied("dates/scala")
    dates(cwd, "sbt", "test")
elif which == "dates-csharp":
    need("dotnet")
    keep, cwd = copied("dates/csharp")
    dates(cwd, "dotnet", "test", clean=["dotnet", "test", "--no-build", "--filter", "Clean"])
elif which == "dates-go":
    need("go")
    keep, cwd = copied("dates/go")
    cmd = ["go", "test", "-count=1"]
    dates(cwd, *cmd, clean=[*cmd, "-run", "Clean"])
    # The hour it is now somewhere: nothing to add to the clock, and still the date that was asked for.
    now = datetime.datetime.now(datetime.timezone.utc)
    zone, ahead = ("Asia/Tokyo", 540) if now.minute < 28 else ("Asia/Kolkata", 330)
    if not 28 <= now.minute < 30 and now.minute < 58:
        there = now + datetime.timedelta(minutes=ahead)
        assert "passed" in run(cwd, "--dates", f"{there:%Y-%m-%dT%H}@{zone}", "--", *cmd, "-run", "Clean", code=0)
elif which == "dates-rust":
    need("cargo")
    keep, cwd = copied("dates/rust")
    dates(cwd, "cargo", "test", clean=["cargo", "test", "clean"])
elif which == "dates-cpp":
    with tempfile.TemporaryDirectory() as build:
        subprocess.run(["cmake", "-S", fixtures / "dates/cpp", "-B", build], check=True, capture_output=True)
        subprocess.run(["cmake", "--build", build], check=True, capture_output=True)
        dates(build, "ctest", clean=["ctest", "-R", "clean"])
    if sys.platform == "linux":
        with tempfile.TemporaryDirectory() as build:
            subprocess.run(["c++", "-static", fixtures / "dates/cpp/report.cpp", "-o", build + "/report"], check=True)
            out = run(build, "--dates", "leap-day", "--lang", "cpp", "--", "./report", "clean", code=3)
            assert "NOT APPLIED" in block(out, "leap day")
elif which == "dates-swift":
    need("swift")
    keep, cwd = copied("dates/swift")
    dates(cwd, "swift", "test", clean=["swift", "test", "--filter", "clean"])
elif which == "dates-dart":
    need("dart")
    keep, cwd = copied("dates/dart")
    subprocess.run(["dart", "pub", "get"], cwd=cwd, check=True, stdout=subprocess.DEVNULL)
    dates(cwd, "dart", "test", clean=["dart", "test", "-n", "clean"])
elif which == "dates-elixir":
    need("mix")
    keep, cwd = copied("dates/elixir")
    dates(cwd, "mix", "test", clean=["mix", "test", "--only", "clean"])
elif which == "stable":
    # What 1.0 and 2.0 promised to keep until 3.0. Add to these lists, never take away.
    with tempfile.TemporaryDirectory() as tmp:
        (pathlib.Path(tmp) / "t.py").write_text(
            "import time, unittest\n"
            "class T(unittest.TestCase):\n"
            "    def test_a(self): self.assertEqual(time.timezone, 0)\n"
            "unittest.main()\n")
        cmd = ["--", sys.executable, "t.py"]
        run(tmp, "--only", "NP:zone", "--lang", "python", "--jobs", "2", "--junit", "none", "--logs", "logs", "--json", "r.json",
            "--summary", "s.md", "--sets-locale", "--timeout", "60", "--no-cause", *cmd, code=1)
        r = json.loads((pathlib.Path(tmp) / "r.json").read_text(encoding="utf-8"))
        assert r["schema_version"] == 1 and r["language"] == "Python"
        assert {"schema_version", "rselsewhere", "command", "language", "home", "countries", "hidden_locales", "summary",
                "exit_code"} <= r.keys()
        assert {"usable", "problem", "test_names", "tests_run", "already_failing", "flaky", "milliseconds"} <= r["home"].keys()
        country = r["countries"][0]
        assert {"code", "name", "locale", "time_zone", "result", "checked", "reason", "tests_run", "differences"} <= country.keys()
        assert country["result"] == "differs" and country["checked"] == ["time_zone"]
        assert country["differences"][0].keys() >= {"test", "cause", "detail"}
        assert r["summary"].keys() == {"same", "differs", "incomplete", "not_applied"}
        assert r["dates"] == r["places"] == []
        run(tmp, "--dates", "leap-day,2027-06-15@Asia/Tokyo", "--json", "r.json", *cmd, code=1 if not mac else 3)
        found = json.loads((pathlib.Path(tmp) / "r.json").read_text(encoding="utf-8"))["dates"]
        assert found[0].keys() >= {"name", "date", "hour", "time_zone", "result", "reason", "tests_run", "differences"}
        assert [d["name"] for d in found] == ["leap-day", None] and found[1]["time_zone"] == "Asia/Tokyo"
        assert "Nepal" in (pathlib.Path(tmp) / "s.md").read_text(encoding="utf-8")
    for tier, size in ("quick", 12), ("standard", 35), ("world", 250):
        assert run(fixtures, "--tier", tier, "--list", code=0).count("\n") == size
    for lang in "java kotlin js python cpp csharp go rust php ruby other".split():
        run(fixtures, "--lang", lang, "--countries", "CH:fr", "--list", code=0)
    for flag in "--version", "--help":
        run(fixtures, flag, code=0)
    action = (fixtures.parent.parent / "action.yml").read_text()
    for name in "command", "countries", "dates", "places", "jobs", "options", "working-directory":
        assert f"\n  {name}:\n" in action
    helper = (fixtures.parent.parent / "cpp/rselsewhere.cmake").read_text()
    assert "function(rselsewhere_test" in helper and "STREAMS" in helper
elif which == "musl":  # started by hand and in CI, on Alpine
    for lang, tool in ("python", "python3"), ("cpp", None), ("php", "php"), ("perl", "perl"), ("lua", "lua5.4"), ("r", "Rscript"):
        if tool:
            need(tool)
        out = run(fixtures, "--countries", "TR", "--lang", lang, "--", "true", code=3)
        assert "NOT APPLIED" in out and "passed" not in block(out, "Türkiye")
    if shutil.which("node"):  # Alpine's own package has English data only
        out = run(fixtures, "--countries", "TR,US", "--lang", "js", "--", "true", code=3)
        assert "NOT APPLIED" in block(out, "Türkiye") and "same exit code" in block(out, "United States")
    run(fixtures, "--only", "NP:zone", "--lang", "python", "--", "true", code=0)
elif which == "jobs":
    def both(cwd, *args, code):
        """The same report one by one and in copies."""
        found = []
        for jobs in "1", "3":
            out = run(cwd, "--jobs", jobs, "--json", f"{parent}/{jobs}.json", *args, code=code)
            found.append(json.loads(pathlib.Path(f"{parent}/{jobs}.json").read_text(encoding="utf-8")))
            found[-1]["home"].pop("milliseconds")
        assert found[0] == found[1]
        return out

    with tempfile.TemporaryDirectory() as parent:
        cwd = pathlib.Path(parent) / "p"
        shutil.copytree(fixtures / "python", cwd)
        cmd = ["--countries", "US,TR,FR", "--", sys.executable]
        out = both(cwd, *cmd, "test_report.py", code=1)
        assert "each in its own copy" in out

        # Every run leaves a line behind. Those from the copies must not reach the original.
        (cwd / "t.py").write_text("open('runs', 'a').write('x')\n")
        run(cwd, "--jobs", "3", *cmd, "t.py", code=0)
        assert (cwd / "runs").read_text() == "xx"

        # Two of these cannot run together. That is not the fault of a country.
        (cwd / "t.py").write_text(
            "import os, sys, time\n"
            f"try: os.mkdir('{parent}/lock')\n"
            "except FileExistsError: sys.exit('busy')\n"
            f"time.sleep(1); os.rmdir('{parent}/lock')\n")
        out = run(cwd, "--jobs", "3", *cmd, "t.py", code=0)
        assert "went wrong in a copy and passed alone" in out

        # A crash after the last test, next to a test that always fails.
        (cwd / "t.sh").write_text("echo 1..2; echo 'not ok 1 - a'; echo 'ok 2 - b'; [ $(date +%z) = +0545 ] && exit 134; exit 1\n")
        both(cwd, "--countries", "NP,US", "--only", "zone", "--lang", "python", "--", "sh", "t.sh", code=3)

        # This project knows where it is. A copy at another path would test the original.
        (cwd / "where").write_text(str(cwd))
        (cwd / "t.py").write_text("open(open('where').read() + '/there', 'a').write('x')\n")
        out = run(cwd, "--jobs", "3", *cmd, "t.py", code=0)
        copies = "each in its own copy" in out
        assert copies or "where contains the path of this folder" in out
        assert (cwd / "there").read_text() == ("xx" if copies else "xxxxx")
        assert "One country at a time" in run(cwd, "--jobs", "2", "--lang", "python", *cmd[:-1], "sh", "-c", "true # mvnd", code=0)

        os.chmod(cwd, 0o555)  # copies of read-only folders are deleted too
        own = pathlib.Path(parent) / "tmp"  # other tests may run at the same time
        own.mkdir()
        env["TMPDIR"] = str(own)
        run(cwd, "--jobs", "2", *cmd, "-c", "pass", code=0)
        assert list(own.iterdir()) == []
        del env["TMPDIR"]
        os.chmod(cwd, 0o755)
    run(fixtures, "--jobs", "0", "--", "true", code=2)
elif which == "threads":  # also on Alpine, where a thread has a small stack
    with tempfile.TemporaryDirectory() as tmp:
        (pathlib.Path(tmp) / "t.py").write_text("print('1..1\\nok 1 - a\\nTests: ' + 'x' * 1900 + '\\nok  \\t' + 'y' * 3800)\n")
        run(tmp, "--jobs", "2", "--only", "zone", "--countries", "US,GB", "--", sys.executable, "t.py", code=0)
elif which == "usage":
    run(fixtures, "--countries", "XX", "--", "true", code=2)
    run(fixtures, "--nope", code=2)
    run(fixtures, code=2)
    run(fixtures, "--", "false", code=4)
    run(fixtures, "--", "no-such-program-here", code=4)
    def error(*args, code=2):
        p = subprocess.run([exe, *args], cwd=fixtures, env=env, capture_output=True, text=True, encoding="utf-8")
        assert p.returncode == code, p
        return p.stdout + p.stderr
    assert "put -- before" in error("npm", "test")
    assert "did you mean --countries?" in error("--country", "NP", "--", "true")
    assert "Nepal is NP" in error("--countries", "nepal", "--", "true")
    assert "takes no value" in error("--list=1") and "whole number" in error("--jobs=x", "--", "true")
    assert "Leave out -i" in error("--", "env", "-i", "true") and "Run all of them" in error("--", "pytest", "--lf")
    assert "Leave out the quotes" in error("--", "npm test", code=4)
    assert "the reason" in error("--", "sh", "-c", "echo the reason; exit 3", code=4)
    # A command that hangs says why, if anybody shows it.
    assert "waiting for the network" in error("--timeout", "1", "--", "sh", "-c", "echo waiting for the network; sleep 30", code=4)
    p = subprocess.Popen([exe, "--", "sh", "-c", "echo waiting for the network; sleep 30"], cwd=fixtures, env=env,
                         stdout=subprocess.PIPE, text=True, encoding="utf-8")
    time.sleep(1)
    p.terminate()
    assert "waiting for the network" in p.communicate()[0] and p.returncode == 130
    # Of a long build log, the line that names the cause.
    log = ("echo '[ERROR] Failed to execute goal org.example:resources (default) on project core: filtering " + "folder/" * 40 +
           " failed: no such letter -> [Help 1]'; echo '[ERROR] a'; echo '[ERROR] b'; echo '[ERROR] c'; exit 1")
    assert re.search(r"exit code 1: core: .*folder/ failed: no such letter$", run(fixtures, "--only", "NP:zone", "--", "sh", "-c", f"[ $(date +%z) != +0545 ] || {{ {log}; }}", code=1), re.M)
    if sys.platform == "linux" and shutil.which("localedef"):
        # A locale that is only half built is none.
        with tempfile.TemporaryDirectory() as tmp:
            fake = pathlib.Path(tmp) / "localedef"
            fake.write_text("#!/bin/sh\nfor a; do t=$a; done\ncase $t in /*) mkdir -p $t; : > $t/LC_CTYPE;; esac\n")
            fake.chmod(0o755)
            p = subprocess.run([exe, "--only", "KG:language", "--lang", "python", "--", "true"], cwd=fixtures, capture_output=True,
                               env={**env, "PATH": tmp + ":" + env["PATH"]}, text=True, encoding="utf-8")
            assert "locale" in block(p.stdout, "Kyrgyzstan") and p.returncode == 3, p.stdout
    # Nor may it leave behind what it started in a session of its own.
    with tempfile.TemporaryDirectory() as tmp:
        (pathlib.Path(tmp) / "own.py").write_text(
            "import subprocess\nopen('started', 'w').close()\n"
            "subprocess.Popen(['sh', '-c', 'sleep 9; echo > survived'], start_new_session=True).wait()\n")
        run(tmp, "--timeout", "3", "--", sys.executable, "own.py", code=4)
        time.sleep(9)
        assert sorted(os.listdir(tmp)) == ["own.py", "started"]
    out = run(fixtures, "--only=zone", "--countries=NP,US", "--lang=python", "--", "true", code=0)
    assert "Nepal" in out and "NOT APPLIED" not in out
    run(fixtures, "--countries", "TR", "--tier", "quick", "--", "true", code=2)
    run(fixtures, "--only", "TR:zone", "--countries", "NP", "--", "true", code=2)
    # Two at once in one folder would read each other's test reports.
    first = subprocess.Popen([exe, "--only", "NP:zone", "--", "sleep", "2"], cwd=fixtures, env=env, stdout=subprocess.DEVNULL)
    time.sleep(1)
    run(fixtures, "--only", "NP:zone", "--", "true", code=2)
    assert first.wait() == 0
    run(fixtures, "--", "gradle", "test", code=2)
    run(fixtures, "--", "docker", "compose", "run", "app", "phpunit", code=2)
    assert run(fixtures, "--tier", "world", "--list", code=0).count("\n") == 250
    assert "exit codes are compared" in run(fixtures, "--countries", "TR", "--", "true", code=0)
    # No system ships a French locale for Turkey, so this must never read as a pass.
    out = run(fixtures, "--countries", "TR:fr,US:fr", "--lang", "python", "--", "true", code=3)
    assert "NOT APPLIED" in out and "passed" not in block(out, "Türkiye")
    assert "for the same reason" in block(out, "United States") and "--only zone" in out
    leaves_nothing(fixtures, "--countries", "TR", "--", "true")
else:
    sys.exit(f"unknown test {which}")
