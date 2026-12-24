# Contributing

A bug report helps most when it has the command you ran, the full output, and what `rselsewhere doctor` prints. If a country shows `passed` although a setting never reached the tests, please report it even if you are not sure. That is the kind of bug this project cares about most.

To build and test:

```sh
cmake -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

Tests for a language you have not installed are skipped. CI runs all of them.

After a change in how results are read, also run `python3 tests/planted/run.py build/rselsewhere`. It puts about 400 mistakes through the real tools, and none of them may read `passed`. All of it takes about half an hour, so you can name a group, such as `javascript`.

To add a language or a test tool, include a small project under `tests/fixtures` with one planted bug that must be found and one clean test that must not be reported. Copy console output for `tests/unit.cpp` from a real run.

What you send in comes under the license of the file it changes, which is written at its top. Code from somewhere else needs a license that is compatible with GPL-3.0.

Please do not name a bug in someone else's project here before its maintainers have answered.
