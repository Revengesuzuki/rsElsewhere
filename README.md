# rsElsewhere

**Your tests pass. Do they pass in Turkey?**

I live in Turkey. On a computer set to Turkish, Java's `"TITLE".toLowerCase()` gives you `tıtle`, without the dot. In Egypt, `String.format("%d", 2)` gives `٢`. A C++ program on a German desktop can read `1.5` as `1`. Test suites rarely catch any of this, because CI machines speak English and live in UTC.

rsElsewhere runs the test command you already have with another country's settings and shows which tests fail only there.

```console
$ rselsewhere --countries TR,EG,NP -- gradle test --rerun-tasks
Your settings             passed (Java)
Türkiye                   1 failed only here
  cause: language
    ATest.lower
      org.junit.ComparisonFailure: expected:<t[i]tle> but was:<t[ı]tle>
    reproduce: rselsewhere --only TR:language -- gradle test --rerun-tasks
Egypt                     1 failed only here
  cause: language
    ATest.digits
      org.junit.ComparisonFailure: expected:<[2]> but was:<[٢]>
    reproduce: rselsewhere --only EG:language -- gradle test --rerun-tasks
Nepal                     2 failed only here
  cause: language
    ATest.digits
      org.junit.ComparisonFailure: expected:<[2]> but was:<[२]>
    reproduce: rselsewhere --only NP:language -- gradle test --rerun-tasks
  cause: time zone
    ATest.zone
      java.lang.AssertionError: expected:<0> but was:<1800000>
    reproduce: rselsewhere --only NP:zone -- gradle test --rerun-tasks

3 checked, 3 with differences
```

This is version 0.1. It works on Linux and covers Java, JavaScript and TypeScript, Python, and C and C++.

## Install

You need CMake 3.20 and a C++20 compiler.

```sh
git clone https://github.com/Revengesuzuki/rsElsewhere
cd rsElsewhere
cmake -B build -DBUILD_TESTING=OFF
cmake --build build
sudo cmake --install build
```

Without the last line, run it as `build/rselsewhere`.

## Use

Put your own test command after `--`:

```sh
rselsewhere -- npm test
rselsewhere -- mvn test
rselsewhere -- python -m pytest
rselsewhere --countries TR,EG,CH:fr -- ctest --test-dir build
rselsewhere --only NP:zone -- npm test
```

`rselsewhere --doctor` tells you which languages it can check on your machine. `--help` has the remaining options, and `--logs DIR` keeps the output of every run.

The exit code is 0 when nothing differs, 1 when something does, 2 when your tests fail before any setting is changed, and 3 when some countries could not be checked.

## Which countries

The default is 12: United States, Türkiye, Egypt, Iran, Bangladesh, Nepal, Myanmar, Bhutan, Thailand, France, Switzerland and Kyrgyzstan.

I compared 250 countries and territories by decimal mark, digits, thousands separator, calendar, date order, clock, letter case and text direction, using the most likely language of each. Those 12 contain every value that appears anywhere in the list. `--tier standard` runs 35 countries, one for each distinct combination. `--tier world` runs all 250 and is best left for the night.

The full table is in [data/countries.csv](data/countries.csv).

## What a result means

A listed test behaves differently in that country. The fault may be in your code or in the test, and you have to look to know which.

Your command first runs twice with your own settings. Tests that already fail, or that change their mind between the two runs, are left out of the report.

Before each country, rsElsewhere starts a small program in the same runtime and asks what language and time zone it sees. If the answer is wrong you get `NOT APPLIED`, never `passed`. A build file that forces its own locale on the tests can still hide a problem, because that happens after this check.

When something fails, two more runs change only the language and only the time zone, which is where the `cause` line comes from.

## C and C++

A C++ test program starts in the neutral "C" locale and ignores the system language. Desktop programs behave differently: GTK calls `setlocale()` at start-up, and from then on `strtod("1.5")` stops at the dot in every country that writes a decimal comma.

To test under those conditions, add the helper to your test target:

```cmake
include(path/to/rsElsewhere/cpp/rselsewhere.cmake)
rselsewhere_test(my_tests)
```

Without CMake, include [cpp/rselsewhere.hpp](cpp/rselsewhere.hpp) in one source file of the test program. It does nothing unless rsElsewhere is running. Add `STREAMS` after the target name to change `std::cout` and `std::stringstream` as well.

If the helper is missing, rsElsewhere tells you that only the time zone changed.

## What it does to your machine

It sets environment variables for the test command and for nothing else. Your system language, clock and shell files are never touched.

If Linux lacks a locale, `localedef` builds it in a temporary folder, without root. That folder is deleted at the end and is the only thing rsElsewhere deletes. While such a locale is in use, the test command cannot see the other system locales.

rsElsewhere makes no network requests. Your tests still do whatever they normally do.

## Limits

- Expect at least 14 test runs with the default countries. Start with `--countries TR,EG,NP` if your suite is slow.
- Gradle and Go skip tests they have already run. rsElsewhere stops and asks for `--rerun-tasks` or `-count=1`.
- It reads JUnit XML, Jest, Vitest, `node:test`, TAP, CTest, GoogleTest and `unittest` output. With anything else it compares exit codes and says so.
- The macOS code is written but nobody has tried it yet. There is no Windows version.
- It does not change the date, so leap day and New Year bugs stay hidden.

Plans for later versions are in [ROADMAP.md](ROADMAP.md).

## License

MIT. The country table is derived from Unicode CLDR data, whose license is in [data/UNICODE-LICENSE.txt](data/UNICODE-LICENSE.txt), and from the public domain tz database.
