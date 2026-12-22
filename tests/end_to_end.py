#!/usr/bin/env python3
"""Runs the real program on small projects with known bugs."""
import json
import os
import pathlib
import shutil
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
    p = subprocess.run([exe, *args], cwd=cwd, env=env, capture_output=True, text=True, encoding="utf-8")
    print(p.stdout + p.stderr)
    assert p.returncode == code, f"exit code {p.returncode}, wanted {code}"
    return p.stdout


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
        assert not os.environ.get("RSELSEWHERE_TEST_ALL"), f"{program} is missing"
        print(f"{program} is missing, skipping")
        sys.exit(77)


def copied(name):
    """Compilers write next to the source, so build in a throwaway copy."""
    parent = tempfile.TemporaryDirectory()
    shutil.copytree(fixtures / name, pathlib.Path(parent.name) / name)
    return parent, pathlib.Path(parent.name) / name


if which == "python":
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
        # "-" leaves nothing but JSON on stdout.
        json.loads(subprocess.run([exe, *cmd, "-", "--", sys.executable, "t.py"], cwd=tmp, env=env,
                                  stdout=subprocess.PIPE).stdout)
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
elif which == "java":
    need("javac")
    cmd = ["--", "java", "Report.java"]
    out = run(fixtures / "java", "--countries", "TR,EG,FR", *cmd, code=1)
    assert "lower case" in block(out, "Türkiye") and "digits" in block(out, "Egypt")
    assert "passed" in block(out, "France")
    out = run(fixtures / "java", "--only", "EG:zone", *cmd, code=0)
    run(fixtures / "java", "--countries", "BV", *cmd, code=0)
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
elif which == "csharp":
    need("dotnet")
    keep, cwd = copied("csharp")
    out = run(cwd, "--countries", "TR,NP,US", "--", "dotnet", "test", code=1)
    assert "Report.ReadsPrice" in block(out, "Türkiye") and "Report.EpochMinute" not in block(out, "Türkiye")
    assert "Report.EpochMinute" in block(out, "Nepal") and "passed" in block(out, "United States")
    assert "Report.Clean" not in out
    run(cwd, "--", "dotnet", "test", "--no-build", "--filter", "Clean", code=0)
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
elif which == "musl":  # started by hand and in CI, on Alpine
    for lang, tool in ("python", "python3"), ("cpp", None), ("php", "php"):
        if tool:
            need(tool)
        out = run(fixtures, "--countries", "TR", "--lang", lang, "--", "true", code=3)
        assert "NOT APPLIED" in out and "passed" not in block(out, "Türkiye")
    if shutil.which("node"):  # Alpine's own package has English data only
        out = run(fixtures, "--countries", "TR,US", "--lang", "js", "--", "true", code=3)
        assert "NOT APPLIED" in block(out, "Türkiye") and "passed" in block(out, "United States")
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
        cmd = ["--countries", "US,TR,NP", "--", sys.executable]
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

        # This project knows where it is. A copy at another path would test the original.
        (cwd / "where").write_text(str(cwd))
        (cwd / "t.py").write_text("open(open('where').read() + '/there', 'a').write('x')\n")
        out = run(cwd, "--jobs", "3", *cmd, "t.py", code=0)
        copies = "each in its own copy" in out
        assert copies or "where contains the path of this folder" in out
        assert (cwd / "there").read_text() == ("xx" if copies else "xxxxx")
        assert "One country at a time" in run(cwd, "--jobs", "2", "--lang", "python", *cmd[:-1], "sh", "-c", "true # mvnd", code=0)

        os.chmod(cwd, 0o555)  # copies of read-only folders are deleted too
        before = set(pathlib.Path(tempfile.gettempdir()).glob("rselsewhere-*"))
        run(cwd, "--jobs", "2", *cmd, "-c", "pass", code=0)
        assert set(pathlib.Path(tempfile.gettempdir()).glob("rselsewhere-*")) == before
        os.chmod(cwd, 0o755)
    run(fixtures, "--jobs", "0", "--", "true", code=2)
elif which == "usage":
    run(fixtures, "--countries", "XX", "--", "true", code=2)
    run(fixtures, "--nope", code=2)
    run(fixtures, code=2)
    run(fixtures, "--", "false", code=4)
    run(fixtures, "--", "no-such-program-here", code=4)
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
    out = run(fixtures, "--countries", "TR:fr", "--lang", "python", "--", "true", code=3)
    assert "NOT APPLIED" in out and "passed" not in block(out, "Türkiye")
    before = set(pathlib.Path(tempfile.gettempdir()).glob("rselsewhere-*"))
    run(fixtures, "--countries", "TR", "--", "true", code=0)
    assert set(pathlib.Path(tempfile.gettempdir()).glob("rselsewhere-*")) == before
else:
    sys.exit(f"unknown test {which}")
