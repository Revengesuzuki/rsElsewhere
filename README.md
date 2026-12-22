# rsElsewhere

![Your tests pass. Do they pass in Turkey? A round-pin plug in front of a wall socket with three flat slots.](docs/images/banner.webp)

I live in Turkey, where setting a computer to the local language can break a program that works fine in English. Test suites rarely notice, because CI machines speak English and live in UTC.

rsElsewhere runs the test command you already have with another country's settings and shows which tests fail only there.

<table>
<tr>
<td align="center" width="25%"><img src="docs/images/letters.webp" width="120" alt="A printing block with the letter i, its dot fallen off"></td>
<td align="center" width="25%"><img src="docs/images/numbers.webp" width="120" alt="A price tag that says 1,5"></td>
<td align="center" width="25%"><img src="docs/images/dates.webp" width="120" alt="A tear-off calendar"></td>
<td align="center" width="25%"><img src="docs/images/clock.webp" width="120" alt="A clock at a quarter to six"></td>
</tr>
<tr>
<td valign="top">In Turkey, Java's <code>"TITLE".toLowerCase()</code> is <code>tıtle</code>, without the dot.</td>
<td valign="top">In Turkey, C#'s <code>double.Parse("1.5")</code> returns 15. There is no error.</td>
<td valign="top">In Iran, C# prints 4 March 2027 as <code>1405/12/13</code>.</td>
<td valign="top">Nepal is 5 hours and 45 minutes ahead of UTC.</td>
</tr>
</table>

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

## Languages

| | Language settings | Time zone | Tried with |
|---|:---:|:---:|---|
| Java | yes | yes | Maven, Gradle |
| Kotlin on the JVM | yes | yes | Gradle |
| JavaScript, TypeScript | yes | yes | Jest, `node:test` |
| Python | yes | yes | pytest, unittest, tox |
| C, C++ | [with a helper](#c-and-c) | yes | CTest |
| C# | yes | yes | xUnit, NUnit, MSTest |
| PHP | through `setlocale()` and `intl` | yes | PHPUnit, Pest |
| Rust | with `sys-locale` | with `chrono`, `jiff` or `time` | `cargo test` |
| Go | no | yes | `go test` |
| Ruby | no | yes | minitest, test-unit, RSpec |

Go, Ruby and Rust's standard library never look at the system language. For Go and Ruby the report says `time zone passed`, so you know what was checked. For Rust, rsElsewhere reads your `Cargo.lock`, and if nothing in it follows either setting it says `NOT APPLIED`.

It runs on Linux.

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
rselsewhere -- dotnet test
rselsewhere -- cargo test --no-fail-fast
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

Before each country, rsElsewhere starts a small program in the same runtime and asks what language and time zone it sees. If the answer is wrong you get `NOT APPLIED`, never `passed`. Rust is the exception: there it goes by the crates in `Cargo.lock`. A build file that forces its own locale on the tests can still hide a problem, because that happens after this check.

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

## Notes for some languages

**C#.** Test names come from the TRX report, which `dotnet test` is asked for through the environment. Projects on Microsoft.Testing.Platform need `dotnet test -- --report-trx`, otherwise only exit codes are compared. A test project built with `InvariantGlobalization` ignores every language, so it is reported as `NOT APPLIED`.

**PHP.** PHP ignores the `TZ` variable. rsElsewhere sets `date.timezone` through an extra ini folder that exists only during the run. A framework that sets its own time zone at start-up still wins.

**tox.** tox hides `TZ` and `LC_ALL` from the tests. rsElsewhere tells it to let them through.

## What it does to your machine

It sets environment variables for the test command and for nothing else. Your system language, clock and shell files are never touched.

If Linux lacks a locale, `localedef` builds it in a temporary folder, without root. That folder is deleted at the end and is the only thing rsElsewhere deletes. While such a locale is in use, the test command cannot see the other system locales.

rsElsewhere makes no network requests. Your tests still do whatever they normally do.

## Limits

- Expect at least 14 test runs with the default countries. Start with `--countries TR,EG,NP` if your suite is slow.
- Gradle and Go skip tests they have already run. rsElsewhere stops and asks for `--rerun-tasks` or `-count=1`, also when it sees old results in the output of `make test`.
- Settings do not reach into containers. Run rsElsewhere inside the container, not in front of `docker` or `podman`.
- It reads JUnit XML, TRX, TAP and the output of the test tools in the table, and also of Vitest and GoogleTest. With anything else it compares exit codes and says so.
- The macOS code is written but nobody has tried it yet. There is no Windows version.
- It does not change the date, so leap day and New Year bugs stay hidden.

Plans for later versions are in [ROADMAP.md](ROADMAP.md).

## License

MIT. The country table is derived from Unicode CLDR data, whose license is in [data/UNICODE-LICENSE.txt](data/UNICODE-LICENSE.txt), and from the public domain tz database.
