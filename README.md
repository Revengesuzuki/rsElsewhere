<picture><source media="(prefers-color-scheme: light)" srcset="docs/images/art/banner-light.webp"><img width="100%" src="docs/images/art/banner-dark.webp" alt="rsElsewhere. A suitcase with a power cord and a two-pin plug."></picture>

Set a computer to another language or time zone, and a program that worked a minute ago can give a wrong answer. Test suites rarely notice, because CI machines speak English and live in UTC.

rsElsewhere runs the test command you already have as if your computer were in another country, and lists the tests that fail only there. It knows 250 countries and territories. With `--dates` it also moves your tests to a leap day, the end of a year, or an hour that comes twice.

<picture><source media="(prefers-color-scheme: light)" srcset="docs/images/art/how-light.webp"><img width="100%" src="docs/images/art/how-dark.webp" alt="Three steps. Your tests pass at home. They travel to other countries. You see what fails only there."></picture>

## Same code, different answer

| | | At home | Elsewhere |
|:---:|---|---|---|
| <img src="docs/images/letters.webp" width="72" alt="Letters"> | Java<br>`"TITLE".toLowerCase()` | `title` | `tıtle` |
| <img src="docs/images/numbers.webp" width="72" alt="Numbers"> | C#<br>`double.Parse("1.5")` | `1.5` | `15` |
| <img src="docs/images/dates.webp" width="72" alt="Dates"> | C#<br>`new DateTime(2027, 3, 4).ToString("d")` | `3/4/2027` | `1405/12/13` |
| <img src="docs/images/clock.webp" width="72" alt="Time zones"> | JavaScript<br>`new Date(0).getMinutes()` | `0` | `30` |

None of these throws an error.

## Try it

<picture><source media="(prefers-color-scheme: light)" srcset="docs/images/art/use-light.webp"><img align="right" width="110" src="docs/images/art/use-dark.webp" alt=""></picture>

[Install it](#install), go to your project and run:

```sh
rselsewhere check
```

It finds your test command, copies the project and runs the tests in the copy. Your files stay as they are.

![Report: your settings passed. One country has 2 tests that failed only there, one because of the language and one because of the time zone. Each comes with a command that reproduces it.](docs/images/report.webp)

<sub>Shortened from a real run. `<country>` and `XX` stand for the country's name and code.</sub>

To choose the command yourself, put it after `--`: `rselsewhere check -- npm test`. `mvn test`, `python -m pytest`, `dotnet test`, `cargo test --no-fail-fast`, `swift test`, `mix test`, `prove -l`, `Rscript -e 'devtools::test()'` and the others work the same way. In a repository with several packages, run it once in each of them.

| To do this | Add |
|---|---|
| Choose the countries by their two-letter codes | `--countries XX,YY` |
| Choose the language too, where a country has several | `--countries XX:fr` |
| Check 35 countries, or all 250 | `--tier standard`, `--tier world` |
| Check only the time zones, or only the languages | `--only zone`, `--only language` |
| Try [special days](#special-days) and no countries | `--dates all` |
| Try [another computer](#another-computer) and no countries | `--places all` |
| Try three countries at a time | `--jobs 3` |
| Find out [why a test fails there](#why-it-fails) | `--explain` |
| Accept the differences in a file | `--known FILE` |
| Get the results as [JSON](docs/json.md) | `--json FILE` |
| Keep the output of every run | `--logs DIR` |

The exit code is 0 when nothing differs, 1 when something does, 3 when some countries could not be checked fully, and 4 when your tests fail before any setting is changed. `rselsewhere help` lists the rest.

## Command line

| Command | What it does |
|---|---|
| `rselsewhere check` | Runs the tests in a copy of the project |
| `rselsewhere -- npm test` | Runs them in the project itself, as every version before 2.4 did |
| `rselsewhere list` | Prints the countries. Add `--tier world` for all of them |
| `rselsewhere doctor` | Shows what your machine can check |
| `rselsewhere help` | Lists every option |

**Your project is not touched.** `check` copies the whole repository to the temporary folder, runs everything there and deletes the copy at the end. Then it compares your files with the state before the run and tells you if any changed. If a copy is not possible, it says why and stops. `--here` runs the tests in the project after all.

`--json`, `--save-known` and `--logs` refuse to replace a file that they did not write themselves, and `--summary` adds only to an earlier report or to the summary page of GitHub Actions. Empty files are fine for `--json` and `--summary`. `--logs` keeps a list of its files in `.rselsewhere-logs`, next to them.

Some files write down where the project is, and in a copy they would lead back to it. On most Linux systems the copy therefore takes the place of the original, for your tests only. macOS cannot do that, and [Ubuntu needs a profile](#allow-mounts-on-ubuntu) for it. There, `check` corrects the paths in Python's virtual environments. It leaves out the build folders of Cargo, Maven, Gradle, sbt, .NET, Swift and Mix if they contain the path, so your build tool makes them again. Reports and logs of earlier runs may contain it. If any other file does, `check` stops. For CMake, [put the build into the command](#cmake-in-a-copy).

Before 2.4 I ran 108 open-source projects both ways, in one country. In the copy, 107 of them gave the same number of tests and the same result, and no project had a changed file afterwards. That was on Linux with [mounts allowed](#good-to-know). The last one ran out of time outside the copy.

The copy protects the project folder only. A test that writes to your home folder or to a database still does so, just as when you run your tests yourself.

**Your test command is found** from files such as `package.json`, `Cargo.toml` or `pom.xml`, and printed before it runs. If there are several candidates, `check` lists them and runs none. If your project needs special options, name the command.

**Known differences need not stop your build.** The first run on an older project often finds things you cannot fix today. Save them, commit the file, and from then on only new ones count:

```sh
rselsewhere check --save-known known-elsewhere.txt
rselsewhere check --known known-elsewhere.txt
```

The file has one test per line. Known differences are still counted in the report, and it says when one is gone. The next `--save-known` then takes it out of the file, but not after `--only zone` or `--only language`, because the other half was not checked. A failure without a test name is never saved, because it would hide others.

<picture><source media="(prefers-color-scheme: light)" srcset="docs/images/art/divider-light.webp"><img width="100%" src="docs/images/art/divider-dark.webp" alt=""></picture>

## Why it fails

```sh
rselsewhere check --explain
```

A test that fails in four countries leaves you with the question what those four have in common. `--explain` looks for the answer. It tries further countries, each time the one that tells the most, until one explanation is left:

```text
1 test fails where the decimal mark is not a dot.
  Fails in 4: <codes of the countries>
  Passes in 4: <codes>
    test_price
  Lines that depend on it:
    src/price.py:3  def f(x): return locale.str(x)
```

| Part | What it tells apart |
|---|---|
| Language | Decimal mark, thousands mark, digits, calendar, order of a date, 12 or 24 hours, the letter i, writing direction, and whether the language is English |
| Time zone | Behind or ahead of UTC or of your own clock, not a whole number of hours, clocks that change in summer, and an offset from which on it fails, today, in January, in July or in 1970 |

It needs up to 10 more test runs for the language and 10 for the time zone, however many tests fail, and one more for each country that is the only one in which a test fails. If the test passes there now, the report calls it chance. After the 12 default countries it was 2 and 4 on average. The lines come from a search in your code for calls that depend on such a thing, so they are places to look and no proof. Lines that already name a language or a time zone are left out.

If nothing on the list fits, or too few tests ran where it failed, it says so. If the cause is a mix of two things, it can name one that fits every country it tried and is still not the whole truth. The countries stand below each answer, so you can judge.

I checked the search with every entry of the list as the hidden cause, and it found all that show up in the 12 default countries. Then I ran it on 22 small test programs in 7 languages whose cause I knew, 6 of them with well-known libraries for dates. It named the right one each time.

Then came 13 open-source projects in Python and JavaScript, and in 7 of them something failed only elsewhere. In two of those it was chance, which `--explain` did not notice at first and now says. For four of the other answers I ran the tests in further time zones that it had not tried, and all four held.

## Special days

```sh
rselsewhere check --dates all
```

| Name | The next such day | A mistake it shows |
|---|---|---|
| `leap-day` | 29 February | The same day next year does not exist. |
| `year-end` | 31 December, in a year that gives this day to week 1 of the next | `YYYY` in a Java date pattern prints the wrong year. |
| `new-year` | 1 January, in a year that leaves this day in the last week of the old one | The week number and the year do not belong together. |
| `month-end` | 31 January | One month later it is March. |
| `no-midnight` | A day on which the clocks somewhere go from 0:00 to 1:00, in that time zone | "Today at 0:00" does not exist. |
| `clock-back` | The night on which the clocks go from 2:00 back to 1:00, in a time zone that does so. The tests start at 1:00. | A time without its offset from UTC can mean two moments, an hour apart. |

You can also name a day yourself, with a time zone if you like: `--dates 2028-12-31,2027-03-14@Area/City`. Dates from 1971 to 2037 work, and `2028-12-31T23` starts in the hour from 23:00. With `--countries` or `--tier` in the same command, both are checked.

The tests start shortly after noon of that day unless an hour is given, and the clock runs on from there. The clock of your computer is never set: a small library inside the test process adds the difference whenever a program asks for the date. File times move along, so a file written a moment ago is not years old, and timers keep their speed. Go does not use the C library, so there the tests are built with a changed copy of Go's own clock.

If a test fails, it runs again two weeks away, on an ordinary day. That separates `this date` from `any other date`, which is usually a certificate or a fixed date that has run out by then.

Changing the date needs Linux on x86_64 or ARM64. On macOS only Go tests can do it, and the others are reported as `NOT APPLIED`.

## Another computer

```sh
rselsewhere check --places all
```

| Name | What changes | A mistake it shows |
|---|---|---|
| `temp-with-space` | The temporary folder has a space in its name. Tests often build their home folders and projects in there. | A path goes into a command without quotes, or a pattern ends at the first space. |
| `one-cpu` | The tests and everything they start get a single processor (Linux). | `cpus - 1` workers are none at all. |

A failure counts only if it comes back on a second try. For the folder, one more run in a temporary folder without a space shows whether the space is to blame.

Before adding these I tried eight such changes by hand on about 50 open-source projects. The space found three bugs in programs and eleven tests that assumed too much, the single processor one of each, and neither raised a false alarm. The other six found too little or misled, and the [roadmap](ROADMAP.md) says why they are not here.

## In GitHub Actions

<picture><source media="(prefers-color-scheme: light)" srcset="docs/images/art/action-light.webp"><img align="right" width="110" src="docs/images/art/action-dark.webp" alt=""></picture>

```yaml
- uses: actions/checkout@v6
# set up your language and install what the tests need, as usual
- uses: Revengesuzuki/rsElsewhere@v3.1.0
  with:
    command: npm test
```

The step fails when the exit code is not 0, and the result of every country goes into the job summary. It builds rsElsewhere first, on Linux and macOS runners. `countries`, `dates`, `places`, `known`, `jobs`, `working-directory` and `options` are optional.

## Install

<picture><source media="(prefers-color-scheme: light)" srcset="docs/images/art/install-light.webp"><img align="right" width="110" src="docs/images/art/install-dark.webp" alt=""></picture>

It runs on Linux and macOS. For x86_64 Linux with glibc 2.17 or newer (tried on Ubuntu 18.04, Debian 10, CentOS 7 and later ones), take the archive from the [latest release](https://github.com/Revengesuzuki/rsElsewhere/releases/latest):

```sh
url=https://github.com/Revengesuzuki/rsElsewhere/releases/latest/download
curl -fLO $url/rselsewhere-3.1.0-linux-x86_64.tar.gz -O $url/SHA256SUMS.txt
sha256sum -c SHA256SUMS.txt
tar xzf rselsewhere-3.1.0-linux-x86_64.tar.gz
sudo install rselsewhere-3.1.0-linux-x86_64/rselsewhere /usr/local/bin/
```

GitHub Actions builds the archive from the tagged commit and signs a record of that. With the GitHub CLI you can check it:

```sh
gh attestation verify rselsewhere-3.1.0-linux-x86_64.tar.gz --repo Revengesuzuki/rsElsewhere
```

On macOS, Alpine and other processors, build it. You need CMake 3.20 and a C++20 compiler.

```sh
git clone https://github.com/Revengesuzuki/rsElsewhere
cd rsElsewhere
cmake -B build -DBUILD_TESTING=OFF
cmake --build build
sudo cmake --install build
```

Without the last line, run it as `build/rselsewhere`.

### Allow mounts on Ubuntu

Since 24.04, Ubuntu does not let a program of an ordinary user mount anything unless it has an AppArmor profile. `check` works without one, but your build tool has to start from scratch, and with CMake you have to [put the build into the command](#cmake-in-a-copy). If that is in your way and rsElsewhere is in `/usr/local/bin`, add this profile:

```sh
sudo tee /etc/apparmor.d/rselsewhere <<'END'
abi <abi/4.0>,
profile rselsewhere /usr/local/bin/rselsewhere flags=(unconfined) {
  userns,
}
END
sudo apparmor_parser -r /etc/apparmor.d/rselsewhere
```

The rule protects against programs that attack the kernel this way. With the profile it no longer holds for rsElsewhere and whatever it starts, and another program could start it for that purpose. To undo it, run `sudo apparmor_parser -R /etc/apparmor.d/rselsewhere` and delete the file.

<picture><source media="(prefers-color-scheme: light)" srcset="docs/images/art/divider-light.webp"><img width="100%" src="docs/images/art/divider-dark.webp" alt=""></picture>

## What it can check

| Your tests are in | What changes |
|---|---|
| Java, Kotlin, Scala, JavaScript, TypeScript, Python, C#, R, Perl | Language and time zone |
| PHP | Time zone. Language, for code that uses `setlocale()` or `intl` |
| C, C++ | Time zone. Language, with [a small helper](#c-and-c) |
| Rust | Time zone with `chrono`, `jiff` or `time`. Language with `sys-locale` |
| Dart | Time zone. Language, for code that asks `Platform.localeName`. Flutter tests always see `en_US` |
| Lua | Time zone. Language, for code that calls `os.setlocale("")`. Add `--sets-locale` if yours does |
| Go, Ruby, Elixir, Swift | Time zone. These four do not take the language from the environment |

<details>
<summary>Test tools it was tried with</summary>
<br>

JUnit through Maven and Gradle, Jest, `node:test`, pytest, unittest, tox, CTest, xUnit, NUnit, MSTest, PHPUnit, Pest, `cargo test`, `go test`, minitest, test-unit, RSpec, ScalaTest, MUnit, specs2, ZIO Test, uTest and weaver through sbt, uTest through Mill, XCTest, Swift Testing, `dart test`, `flutter test`, testthat, `R CMD check`, ExUnit, busted, LuaUnit, Test::More and `prove`. It also reads JUnit XML, TRX, TAP, Vitest and GoogleTest output. With anything else it compares exit codes and says so.

</details>

## Reading the report

| It says | It means |
|---|---|
| `passed` | The same tests pass there. |
| `same exit code` | Nothing failed that did not fail at home, but the output of your test tool was not understood. |
| `time zone passed` | They pass, but this language ignores the system language, so only the time zone was checked. |
| `INCOMPLETE` | Nothing failed, but fewer tests ran there than at home. |
| `2 failed only here` | Two tests behave differently there. The fault may be in your code or in the test. |
| `NOT APPLIED` | The setting did not reach your tests, so there is no result. This is never shown as a pass. |

<img align="right" width="130" src="docs/images/not-applied.webp" alt="A desk lamp that is not plugged in">

Before each country, rsElsewhere starts a small program in the same runtime and asks what language and time zone it sees. A wrong answer means `NOT APPLIED`. Rust is the exception: there it goes by the crates in your `Cargo.lock`.

Your command first runs twice with your own settings. Tests that already fail, or that change their mind between the two runs, are left out. If a known name hides another failure, because two tests share it, the report says `more failed tests than at home`. When something fails elsewhere, two more runs change only the language and only the time zone, and that gives the `cause` line.

For Java, Kotlin and Scala it also looks for `user.timezone` and `user.language` in the build files. Whatever they fix does not count as checked, and neither does what your command fixes itself, as in `TZ=UTC npm test`, or a file it leads to: a script of `package.json`, also in the packages of a workspace, a `Makefile`, `justfile`, `noxfile.py`, `Pipfile` or shell script, the settings of tox and Hatch, the scripts and tasks of pdm, poe, pixi, taskipy, Task, mise, Invoke, doit, Deno, Wireit and cargo-make, a `build.ninja`, what `foreman`, `honcho` and `direnv` read, a program in Python or JavaScript that starts other commands, as with `subprocess`, `child_process`, execa or zx, `project.json` of Nx, what CTest, Meson, Cargo, Surefire, Gradle, sbt or a `.runsettings` file set for the tests, or what the test tool loads before the tests, such as `globalSetup` of Jest and Playwright, the setup files of Vitest and Mocha, the configuration of Karma, `preload` of Bun, `conftest.py`, the `__init__.py` of a package with tests, `phpunit.xml` with its bootstrap file, `.rspec` with what it requires, the configuration of Rails, `setup` in Bats, or `TestMain` in Go. Playwright opens its pages in American English unless its configuration names another `locale`, so there the language does not count as checked. Django and Laravel take the time zone from their own settings, so there it counts as checked only with `TIME_ZONE = None`, or when the setting comes from `TZ`. In other languages, a build file or a test that sets its own locale can still hide a problem, because that happens after the check.

## Tried on real projects

<picture><source media="(prefers-color-scheme: light)" srcset="docs/images/art/measured-light.webp"><img align="right" width="110" src="docs/images/art/measured-dark.webp" alt=""></picture>

Before 1.0 I ran it on 30 open-source projects in the languages it knew then (all of the above except Scala, R, Perl, Dart, Lua, Elixir and Swift), with the 12 default countries and no network. In 20 of them some tests failed only elsewhere. Sorted by cause:

- In 10 projects the program itself was wrong: a date off by an hour or by centuries, a number cut at the decimal mark, a name that no longer matched, a crash. Three of these bugs were already fixed in a later version.
- In the other cases the test assumed the settings of its author, or the behaviour is documented.

Every cause was reproduced without rsElsewhere, with repeated runs at home and abroad. For 2.1 I did the same with 50 projects in those seven languages, some of them in only two to six countries. Five of them failed only elsewhere, and in four of those the program was wrong. In Lua, more came up once the system language was [switched on](#good-to-know).

I picked projects whose code deals with dates, numbers or text, so this says nothing about software in general. Their names stay out until their maintainers have answered.

For 2.0 I ran `--dates all` on 38 projects that deal with dates, tokens, caches or schedules. In 7 of them some tests failed only there. Three of the programs gave a wrong result on such a day: a week number that was not accepted, a leap day that got lost, a day that did not start at midnight. The other tests took their own time zone, or a year, for granted. In one more project two tests were reported by mistake, because their names had a random number in them. That is fixed.

For 2.3 I ran 61 such projects in that repeated hour. In 12 of them some tests failed only there, and six of the programs were wrong: an hour off after a change of time zone, "now" an hour ahead, 25 hours counted as 24, a job planned for the wrong hour, a valid time refused. In most of the other six the tests expected every day to have 24 hours, or every hour to come once.

## Which countries

<img align="right" width="130" src="docs/images/countries.webp" alt="A suitcase with blank travel stickers">

I compared 250 countries and territories by decimal mark, digits, thousands separator, calendar, date order, clock, letter case and text direction, using the most likely language of each. The 12 that run by default contain every value that appears anywhere in the list. `rselsewhere list` prints them.

`--tier standard` has one country for each distinct combination. `--tier world` is best left for the night. The full table is in [data/countries.csv](data/countries.csv).

## C and C++

<img align="right" width="130" src="docs/images/adapter.webp" alt="A travel plug adapter">

A C++ test program starts in the neutral "C" locale and ignores the system language. Desktop programs behave differently: GTK calls `setlocale()` at start-up, and from then on `strtod("1.5")` stops at the dot in every country that writes a decimal comma.

To test under those conditions, add the helper to your test target. It is in the `cpp` folder of this repository and of the download:

```cmake
include(path/to/cpp/rselsewhere.cmake)
rselsewhere_test(my_tests)
```

Without CMake, include [cpp/rselsewhere.hpp](cpp/rselsewhere.hpp) in one C++17 source file of the test program. If your command is a program or `make test`, add `--lang cpp`, because nothing in it names the language. The helper does nothing unless rsElsewhere is running. Add `STREAMS` after the target name to change `std::cout` and `std::stringstream` as well.

Without the helper, rsElsewhere reports `time zone passed`. If your tests already call `setlocale(LC_ALL, "")`, you do not need it: add `--sets-locale` instead.

### CMake in a copy

A build folder of CMake cannot be moved, and `ctest` does not build. On macOS, and on Ubuntu without [the profile](#allow-mounts-on-ubuntu), `check` therefore stops when it finds one. Let the command build, with the options you use:

```sh
rselsewhere check -- sh -c 'cmake -B build && cmake --build build && ctest --test-dir build'
```

The copy then starts without the old build folder and is compiled once, before the first test run. A folder you build in the root of the project itself cannot be left out that way.

## Good to know

<details>
<summary><b>What it does to your machine</b></summary>
<br>

Without `check`, the tests run in your project folder, and whatever they write stays there, as when you run them yourself. rsElsewhere sets environment variables for the test command and for nothing else. Your system language, clock and shell files are never touched. With `--dates`, a test that runs as root and tries to set the clock gets an error instead.

If Linux lacks a locale, `localedef` builds it in a temporary folder, without root. That folder is deleted at the end and is the only thing rsElsewhere deletes. If the files for building a locale are missing, which is common in containers, the report names the package to install. With `--jobs`, the copies of your project are in that folder too.

Besides your tests it starts that `localedef`, through `nice`, a small program in the language of your tests that reports the settings, and `true`, which shows whether mounts are allowed. `rselsewhere doctor` does this for every language it finds on your machine, and Go then writes to its usual folders in your home.

rsElsewhere makes no network requests. Your tests still do whatever they normally do.

</details>

<details>
<summary><b>More than one country at a time</b></summary>
<br>

`--jobs 3` makes three full copies of your repository and tries three countries at once. A country counts as passed there only if nothing went wrong. Every other country runs again alone, in the original folder, and only that result is reported.

The copies are made [as for `check`](#command-line). Where that would stop because a file contains the path of the project, rsElsewhere says so and goes on with one country at a time.

Copies do not separate ports, databases or anything else outside the project. Tests that share those fail together, run again alone and cost you time.

This helps only if one test run leaves processor cores idle and few countries fail. On a machine with two cores it saved no time in the three projects I timed. Start with 2 or 3 and compare.

</details>

<details>
<summary><b>C#, Lua, PHP, R, sbt and tox</b></summary>
<br>

In C#, test names come from the TRX report, which `dotnet test` is asked for through the environment. Projects on Microsoft.Testing.Platform need `dotnet test -- --report-trx`, otherwise only exit codes are compared. A test project built with `InvariantGlobalization` ignores every language, so it is reported as `NOT APPLIED`.

PHP ignores the `TZ` variable. rsElsewhere sets `date.timezone` through an extra ini folder that exists only during the run. A framework that sets its own time zone at start-up still wins.

Lua starts like C++ and ignores the system language until something calls `os.setlocale("")`. To test your library the way a desktop program would run it, let Lua run that line first, with `export LUA_INIT='os.setlocale("")'` and then `rselsewhere check --sets-locale`. This also reaches Lua programs that your tests start.

R reads `TZ` from a `.Renviron` file if there is one, and that wins. The report then says `NOT APPLIED`. testthat counts expectations and not tests, so for R only skipped tests are compared. It also sorts in the C locale and keeps messages in English, so wrong sort orders and translations stay hidden.

sbt 2 sends the tests to a server in the background. That server keeps the language and time zone of its first run, and it answers `test` from a cache. In both cases every country would look fine, so rsElsewhere asks for `sbt --server testFull`. With sbt 1, `sbt test` is enough. Mill needs nothing special, except that `testCached` is refused.

tox hides `TZ` and `LC_ALL` from the tests. rsElsewhere tells it to let them through. Versions 4.0 to 4.11.0 do not listen, so there the report says `NOT APPLIED`. Update tox. `check` would start pytest directly, so name tox if you want it: `rselsewhere check -- tox`.

</details>

<details>
<summary><b>What you can build on</b></summary>
<br>

Until 4.0, these keep working the way they do now: the options, the exit codes, the [JSON fields](docs/json.md), the `XX:fr` way to choose a language, the names of the special days and of the places, the inputs of the GitHub Action, `--explain` with the names of what it finds, `check` with the format of the `--known` file, and `rselsewhere_test()` with `STREAMS`.

`--dates all` and `--places all` take in whatever a later version adds. Name the days if new ones must not appear.

The text on the screen, the Markdown summary, the output of `rselsewhere doctor` and the countries in each tier can change in any version. The 12 default countries follow the Unicode data, so name yours with `--countries` if they must not change.

</details>

<details>
<summary><b>Limits</b></summary>
<br>

<picture><source media="(prefers-color-scheme: light)" srcset="docs/images/art/limits-light.webp"><img align="right" width="110" src="docs/images/art/limits-dark.webp" alt=""></picture>

- `check` cannot copy linked git worktrees, folders it may not read, or projects tested by a server such as `mvnd`, Bazel or Mill.
- On macOS, and on Ubuntu without [the profile](#allow-mounts-on-ubuntu), `check` stops when a file it cannot correct contains the path of the project. I tried 29 built projects on Linux without mounts, 4 of them [with CMake in the command](#cmake-in-a-copy). One was stopped, and the other 28 gave the same result as in their own folder. Version 2.4.0 had stopped 20. If yours is stopped, use a fresh clone and add `--here`.
- There, a virtual environment outside the project that has it installed with `pip install -e` still leads to the original files. `check` says so.
- Expect at least 14 test runs with the default countries. If your suite is slow, start with two or three countries.
- Gradle and Go skip tests they have already run. rsElsewhere stops and asks for `--rerun-tasks` or `-count=1`, also when it sees old results in the output of `make test`.
- Turborepo, Nx and Wireit do the same. rsElsewhere stops when a test task came from their cache. Put `TURBO_FORCE=true` or `NX_SKIP_NX_CACHE=true` in front of `rselsewhere`. With Wireit, name the test tool itself.
- Bazel gives the tests variables of its own. Add `--test_env=TZ --test_env=LC_ALL`, or rsElsewhere refuses the command.
- If one command starts several test tools, all of those [it was tried with](#what-it-can-check) are compared. Of any other, only the exit code of the whole command tells, so a new failure there goes unnoticed when that code is the same at home.
- A `TZ` or `LC_ALL` of your own is looked for only where it can be read without running anything. These places are not read, and the report can say `passed` although every country ran with the same setting: `process.env.TZ` changed in only one test, in a package that the test uses, in a file that is imported under a name only Vite knows, or by code that takes `process.env` out of a `WeakMap` with an object as its key, as in `fields.get(this)`; `projects` of Jest and Vitest outside of the folder of their configuration, if only code knows the path; targets of Nx that a plugin of your own makes; in the shell, a folder that stands in a variable that you set before you start rsElsewhere, a command behind a program that rsElsewhere does not know, such as `parallel` or `script -c`, and a `TZ` that is set through an alias, `declare -n`, `mapfile`, `env -S`, or a name that `eval` puts together; scripts in `node_modules/.bin`; options such as `npm test --dir=a` that a script reads as `$npm_config_dir`; in a `noxfile.py`, words that a function of another module gives; tasks that `include_script` of poe adds; a `Taskfile.yml` that another one includes from a URL, and tasks of other projects in a monorepo of mise, as in `mise //app:test`; in a program in Python, JavaScript or Ruby, commands that it starts through a package that rsElsewhere does not know, such as sh or plumbum, whole commands that it gets from another program or from the network, and what it starts late if it is so long that rsElsewhere stops looking; commands that a script starts with `Bun.spawn`, `Bun.$` or `Deno.Command`, and the tasks of Gulp, Grunt and Jake; the configuration of Cypress, WebdriverIO and Web Test Runner; `nix develop` and devbox; `rush` with its own commands; shellspec; commands that a program in another language than Python, JavaScript, Ruby or the shell starts, such as a `test.pl` with `system('make test')`; in Ruby, commands that a gem starts, such as tty-command, and those of a command line tool built with Thor; tasks of Rake that come from a gem; an `include` in `CMakePresets.json` with a `$penv{}` that a Makefile or a script sets; a `.env` file that wins through a library other than dotenv for Node.js and Ruby, python-dotenv, environs, django-environ, godotenv and dotenvy, or through one that is loaded outside of the folder where the tests start; a time zone that a single test, a file with tests in another language than JavaScript, a base class or a file further down the line sets.
- If code puts together the `projects` of Jest or Vitest, as in `names.map(...)`, every configuration below that folder counts, also one that is not in the list. For `^target` in Nx every other project counts if `nx.json` has a plugin that is not one of Nx's own for JavaScript. So the report can say `NOT APPLIED` although your tests saw the setting. Then start the test tool itself in the package you want to check.
- If `$(shell ...)` in a Makefile gives names that only running it could tell, every target counts that such a name would fit. If a `.env` file sets `TZ`, it counts as soon as any file below the folder where the tests start lets it win, also one that no test uses. There too, the report can say `NOT APPLIED` although your tests saw the setting. Name the target you want to check, or take `TZ` out of the `.env` file for the run.
- If a file with JavaScript tests sets `process.env.TZ` for all tests in it, itself or through what it imports, those tests never see the time zone of a country. With Mocha, tape, uvu and Jasmine all files share one process, so that can go for every file, and the time zone counts as not checked. With `node --test`, Vitest, tap, borp and AVA it goes for that file only. The report then names it and still says `passed` for the others. In Jest it changes nothing, and neither does it in AVA, unless it runs with `--no-worker-threads` or is older than version 4. If Mocha runs such tests last, the ones before them did see the setting, and the report is too careful.
- If only running a program could tell which folder `make -C` or `cd` goes to, as in `$(MAKE) -C $(shell ./next.sh)`, or if a script reads or counts the name, as in `ls | while read d` or `${dirs[$((n + 1))]}`, every folder of the project counts that would fit. There, the report can say `NOT APPLIED` although your tests saw the setting. Then start `make` in the folder you want to check.
- `pnpm test -- a` hands the `--` on to the script since version 10. If nothing in the project tells the version, both ways count, so the report can be too careful. Without the `--` there is only one way.
- A shell script that goes through more than 60,000 commands, functions and loops included, is followed in less detail from there on. Each function then counts once, with what it gets the first time.
- If only some of the packages of a workspace, or of a Go module, set `TZ`, the time zone counts as not checked for all of them. Run rsElsewhere in the other packages. The same goes for the tests of CTest and Meson. There you can name the tests to run, or leave out the ones that set it with `ctest -E name`.
- NUnit reports a failure in `OneTimeTearDown` as a warning, and `swift test` on Linux says nothing about one in a `tearDown` of the whole class. Neither command counts it as a failure, so rsElsewhere shows `passed`.
- `mix test --stale`, sbt's `testQuick`, `pytest --lf` and `--testmon`, `rspec --only-failures`, `jest --onlyFailures` and `ctest --rerun-failed` leave out tests on the second run, so they are refused.
- If a run prints more than 256 MB, the middle of it is not read, and the country counts as `INCOMPLETE`.
- `prove` mentions skipped tests only with `-v`, and `swift test --parallel` never does. There, a test that is skipped in one country goes unnoticed.
- `xcodebuild` does not hand its environment to the tests. Use `swift test`.
- Settings do not reach into containers. Run rsElsewhere inside the container, not in front of `docker` or `podman`.
- `sudo` hands on `TZ`, `LC_ALL` and `LANG` and drops the other variables that some languages need. The report then says `NOT APPLIED`. Use `sudo -E`.
- macOS has fewer locales than Linux and no files to build more. Python, PHP, R, Perl, Lua, C and C++ can check the language of 6 of the 12 default countries there. Java, Kotlin, Scala, JavaScript, TypeScript and C# can check all 12. For Rust and Dart, only the time zone changes.
- On Macs with an Intel processor, Scala, R, Dart and Elixir are untested.
- On macOS, Java prints `Picked up JAVA_TOOL_OPTIONS` in every other country. A test that expects an empty error output fails over it.
- Alpine's C library has no other languages. Python, PHP, R, Perl, Lua, C and C++ tests can only check time zones there, with `--only XX:zone`.
- Tests are recognised by name. If a name contains a date or a number that is printed differently abroad, the `cause` can be wrong, and a test that already fails at home shows up again.
- Go says how many tests ran only with `-v` or `-json`. Without them, a test that is skipped in one country goes unnoticed.
- There is no Windows version.
- `--explain` takes a failure that comes and goes for one of the country until it has looked for the reason, so such a test can cost up to 20 test runs.
- If a file of your project is nested some 10,000 levels deep, which only a generated file is, looking for a `TZ` in it can take a long time.
- Java does not take its temporary folder from the environment, so `temp-with-space` is `NOT APPLIED` to Java, Kotlin and Scala. The same goes for tests that write no temporary files.
- A statically linked test program does not see another date. The report then says `NOT APPLIED`.
- In C, `nftw()` and `fts_read()` still report the real time of a file on another date.
- Databases and other servers that were already running keep the real date.
- `clock-back` starts in the first half of the hour. Tests that run for longer than half an hour can get into the second 1:00.
- The first `--dates` run of Go tests builds Go's standard library once more. That took 12 to 26 seconds here, and Go's build cache grew by about 90 MB.
- Build tools keep the real date too. In a later year some of them would throw away downloads that look old. Tests that run inside Maven (`forkCount=0`) therefore do not see another date, and the report says `NOT APPLIED`.
- On another date, tests that download something can fail because certificates have run out by then. Install what they need first.

</details>

No new features are planned. What was measured and left out is in the [roadmap](ROADMAP.md), and past changes in the [changelog](CHANGELOG.md).

## License

<picture><source media="(prefers-color-scheme: light)" srcset="docs/images/art/license-light.webp"><img align="right" width="110" src="docs/images/art/license-dark.webp" alt=""></picture>

Since version 2.5.0, rsElsewhere is under the [GNU General Public License](LICENSE), version 3 or later, with the additional terms in [NOTICE](NOTICE): keep the author's name and the project link, and mark changed versions as changed. Versions up to 2.4.7 stay under the MIT license they came out with.

The files that go into your own test programs are an exception, under the [Apache License 2.0](LICENSES/Apache-2.0.txt): the C and C++ helper in `cpp`, and `src/clock.c` with `src/clock.map`, the library that `--dates` loads.

The country table is derived from Unicode CLDR data, whose license is in [data/UNICODE-LICENSE.txt](data/UNICODE-LICENSE.txt), and from the public domain tz database.
