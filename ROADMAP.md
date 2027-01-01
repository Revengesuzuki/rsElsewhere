# Roadmap

| Version | Plan |
|---|---|
| 0.1 | Java, JavaScript, TypeScript, Python, C and C++ on Linux. Done. |
| 0.2 | C#, Kotlin, Go, Rust, PHP and Ruby, each with a planted bug the tool catches and a clean test it leaves alone. Done. |
| 0.3 | macOS tried on real machines. A Linux download that also runs on older systems. JSON output. Done. |
| 0.4 | GitHub Action. Parallel runs, each in its own copy of the project. Done. |
| 1.0 | A field test on 30 known projects, with every finding checked by hand. Done. |
| 1.1 | Swift, Dart, Scala, R, Elixir, Lua and Perl, each measured first and with a planted bug and a clean test. Done. |
| 2.0 | Dates: leap day, the end of the year, and days when midnight does not exist. Done on Linux, and for Go on macOS. |
| 2.1 | The field test again for the seven languages of 1.1, and what a first-time user stumbles over. Done. |
| 2.2 | Other things that change on somebody else's computer, but only those that found real bugs when measured first: a space in the temporary folder, and a single processor. Done. |
| 2.3 | The hour that comes twice when the clocks go back, and dates with an hour of their own. Done. |
| 2.4 | `rselsewhere check`: finds the test command, leaves the project alone, and tells new differences from known ones. Done. |
| 2.5 | Looks for a `TZ` or `LC_ALL` that the project sets itself, in scripts, task files and the programs that start the tests, so that the report does not say `passed` for a setting that never arrived. Done. |
| 3.0 | `--explain`: from "fails in these countries" to "fails where the decimal mark is not a dot", with the lines to look at. |
| 3.1 | `--explain` compares countries in which the tests stop before the end, and not only those in which every test ran. A failure that comes and goes is told apart before the search and not after it. `--logs` and `--summary` get the same care as `--json`: today `--logs` replaces a file with the name of a log, and `--summary` adds to any file. |

## Why 3.0 is about the reason

In the field tests the report named a test and a country, and I had to find out by hand whether it was the decimal mark, the calendar, the letter i or a clock behind UTC. Everyone who gets such a report has to do the same. The program can do this better, because it knows how 250 countries differ and can choose the next one to try. I also thought about a version for Windows, which has the problem below, and about a search in the code without running tests, which linters already do.

## Measured and left out

For 2.2 each of these ran by hand on 45 to 53 open-source projects.

| Change | What came out |
|---|---|
| The project in a folder with a space | One bug in a program, four tests that assumed too much. But a copy can keep running the original: a virtual environment, an absolute link or a built Rust program remembers the old path, and then everything passes without being tested. |
| Letters outside ASCII in that folder | Nothing that a space did not show, apart from two tests. |
| An empty home folder, or one with a space | One test. The bugs with such a home turned up in `temp-with-space`, where tests make their own. |
| A temporary folder behind a link | Two tests, no program. |
| 64 processors on a small computer | Only false alarms: tests ran out of time or memory. |
| Tests in another order | Four tests in 48 projects, never the program, and many test tools take the order only from the command line. |

For 2.3 the first five ran on 57 open-source projects and the rest on about 60 that deal with dates.

| Change | What came out |
|---|---|
| Folders listed in another order, forwards and backwards | Nothing. Go programs could not be shown another order this way. |
| A strict `umask`, or a user without a name | Three tests that expect certain permissions, one that asks for the name. No program. |
| File times in whole seconds | Seven projects, nearly always a test that writes a file twice within one second. |
| At most 256 open files | Two test runs that need more themselves. |
| Forced or forbidden colours, or a terminal 40 columns wide | Five projects whose tests compare help texts or drawn output. |
| Nine in the evening or seven in the morning, where UTC has another date | Nothing. |
| The nights on which the clocks go forward | Six projects, all of which also fail when the clocks go back. Mostly tests that set a clock to 2:00, which is missing that night. |
| After January 2038 | One helper in a test that counts in 32 bits. |

Windows has no version yet because most runtimes there read the language from system settings instead of the environment. Changing those would affect your whole computer, which rsElsewhere will not do.

## Bugs found in other projects

If rsElsewhere finds a bug in a library, tell its maintainers first and give them a small example. We will not list a project here before they have answered.
