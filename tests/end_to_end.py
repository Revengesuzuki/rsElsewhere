#!/usr/bin/env python3
"""Runs the real program on small projects with known bugs."""
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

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
        print(f"{program} is missing, skipping")
        sys.exit(77)


if which == "python":
    out = run(fixtures / "python", "--countries", "US,TR,NP", "--", sys.executable, "test_report.py", code=1)
    assert "test_price" in block(out, "Türkiye") and "cause: language" in block(out, "Türkiye")
    assert "test_epoch_day" in block(out, "United States") and "cause: time zone" in block(out, "United States")
    assert "passed" in block(out, "Nepal") and "test_clean" not in out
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
        assert "reads_decimal" in block(out, "Türkiye") and "epoch_minute" in block(out, "Nepal")
        assert "rselsewhere.hpp" not in out
        subprocess.run(["cmake", "-DWITHOUT_HELPER=ON", build], check=True, capture_output=True)
        subprocess.run(["cmake", "--build", build], check=True, capture_output=True)
        out = run(build, "--countries", "TR", "--", "ctest", code=0)
        assert "did not load rselsewhere.hpp" in out
elif which == "usage":
    run(fixtures, "--countries", "XX", "--", "true", code=2)
    run(fixtures, "--nope", code=2)
    run(fixtures, code=2)
    run(fixtures, "--", "false", code=2)
    run(fixtures, "--", "no-such-program-here", code=2)
    run(fixtures, "--", "gradle", "test", code=2)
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
