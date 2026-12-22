# Changelog

## 1.0.0

- The options, exit codes, JSON fields and action inputs now stay the same until 2.0.
- The JSON report is [documented](docs/json.md).
- Fixed: Java printed `Picked up JAVA_TOOL_OPTIONS` in other countries, and tests that expect an empty error output failed because of it. The variable is now set only where the system lacks the locale.
- Fixed: Jest tests outside `describe()` were not named, only the exit code was reported.
- Fixed: Jest tests of the same name in different files were treated as one test. Names now start with the file.

## 0.4.0

- Added `--jobs N`, which tries several countries at a time, each in its own copy of the project. What goes wrong in a copy is tried again alone before it is reported.
- Added a GitHub Action.
- Added `--summary FILE`, a short report in Markdown.
- Closing the terminal now stops the tests and cleans up, as Ctrl-C does.

## 0.3.0

- macOS is supported and tested on macOS 15 and 26.
- The Linux download now runs on glibc 2.17 and newer. It used to need 2.38.
- Fixed: on Alpine and other musl systems, Python, PHP, C and C++ were reported as `passed` although musl has no other languages. If you built rsElsewhere there, run it again.
- Fixed: the same false `passed` for a Node or .NET that has only English data.
- Fixed: one territory in the `world` tier ran in UTC instead of its own time zone.
- Fixed: tests that were skipped only in another country went unnoticed. The country is now `INCOMPLETE`.
- Fixed: two test names that agree in their first 200 bytes were treated as one test.
- Fixed: while rsElsewhere used a locale it had built, tests that ask for another installed locale by name failed for no reason of their own.
- C and C++ tests without the helper now say `time zone passed`, not `passed`. If they call `setlocale(LC_ALL, "")` themselves, add `--sets-locale`.
- Fixed: commands like `python3.12` were not recognised as Python.
- Added `--json FILE`.
- Changed exit codes: 4 when the tests already fail at home (it was 2), 5 for an internal error.
- `--countries`, `--tier` and `--only` can no longer be combined, and two runs in one folder are refused.
- When a Linux system lacks the files to build a locale, the report names the package to install.

## 0.2.0

- Added C#, Kotlin, Go, Rust, PHP and Ruby.
- Fixed: under tox, 0.1 reported `passed` although tox had removed the settings. If you ran 0.1 with tox, run it again.
- Fixed: a build that broke only in one country went unnoticed if some test already failed at home.
- Go and Gradle results reused from an earlier run no longer count as a pass when the command is hidden behind `make` or a script.
- Commands that start with `docker`, `podman` and similar tools are refused, because the settings stop at the container.

## 0.1.0

- First version: Java, JavaScript, TypeScript, Python, C and C++ on Linux.
