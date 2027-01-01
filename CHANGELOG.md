# Changelog

## 3.1.0

This version only fixes defects.

- Fixed: `--explain` said that too few tests ran to compare a country, although the test had failed there, if other tests were missing. A failure now always counts. Only a test that is missing is left out.
- Fixed: two runs could share one log in the folder of `--logs`, and the second replaced the first. This happened with two languages of one country, as in `CH:fr,CH:it`, and with one date in two time zones. Those logs are now called `CH-fr.log` and `2030-06-15@Asia_Tokyo.log`.
- Fixed: `--json`, `--summary` and `--save-known` with the same file, or with a file as their folder, were noticed only after all tests had run. Now they are refused at the start.
- Fixed: in a step of GitHub Actions that runs `rselsewhere` itself, a test name that starts with `::` was taken for a command. The report now puts a backslash in front of it. The action was not affected.
- Fixed: rsElsewhere could crash on a file of the project whose code is nested thousands of levels deep.

## 3.0.2

- Fixed: `--logs DIR` replaced a file in that folder if it had the name of a log, such as `NP.log`. It now stops before the tests start and leaves the file alone. To know its own logs, it writes their names to `.rselsewhere-logs` in the same folder. Logs of earlier versions are not on that list, so delete them once or choose another folder.
- Fixed: `--summary FILE` added its report to any file, such as a source file of your project. It now takes only a new or empty file, an earlier report, or the summary page of GitHub Actions.

## 3.0.1

- Fixed: `--json FILE` wrote over any file of that name, such as a source file of your project, and the report still said that no file was changed. It now replaces only an empty file or an earlier report and refuses any other before the tests start. `--save-known` already did so. Please update if you use `--json`.
- Fixed: `check` refused to run if `TMPDIR` led out of the project with `..`. If `TMPDIR` was inside the project but written as a relative path or a link, it copied its own copies until the path was too long. It now says at once that the folder is inside the project.

## 3.0.0

- New: `--explain` says what the countries have in common in which a test fails, such as a decimal mark that is not a dot, a clock behind UTC, or an offset that is not a whole number of hours. It tries further countries until one explanation is left, at most 10 for the language and 10 for the time zone, and lists the lines of your code that depend on such a thing. The answer is also in the [JSON report](docs/json.md) and in the job summary of GitHub Actions. Until now the report said only `language` or `time zone`, and finding the rest was up to you. [More about it](README.md#why-it-fails).
- Fixed: a `conftest.py`, `spec_helper.rb`, `.npmrc` or `composer.json` with a line of some 100,000 characters could crash 2.5.18.
- If you use the GitHub Action, please update to this version.
- Everything you can [build on](README.md#good-to-know) works as in 2.5: options, exit codes, JSON fields, the `--known` file and the inputs of the GitHub Action.

## 2.5.18

- Fixed: the report could say `passed` although every country ran with one time zone, because rsElsewhere did not look at what these load or set before the tests:
  - RSpec: `.rspec`, `.rspec-local`, `--options` and `--require`, the files that `spec_helper.rb` requires, and the configuration of Rails
  - Python: the packages that unittest, nose2, green, trial and stestr import, `environment.py` of behave, and `-p` and `pytest_plugins` of pytest
  - JavaScript: `.mocharc.js`, the configuration of Playwright, Karma and Craco, the `jest` part of `package.json` with `react-scripts`, `preload` of Bun and Deno, `NODE_OPTIONS`, and `node-options` in `.npmrc`
  - .NET: `<EnvironmentVariables>` of a `.runsettings` file, named in the command, a project or `Directory.Build.props`
  - Java and Scala: the variables that Surefire, Gradle and sbt give the tests
  - Bats: what stands in `setup` and `setup_file`, and what `load` brings in
  - Go: `var _ = os.Setenv("TZ", ...)` outside of a function
- Fixed: the same for tasks of Deno, Wireit, taskipy, cargo-make and `rushx`, for a `build.ninja`, `@putenv` of Composer, and commands behind `foreman run`, `honcho run` and `direnv exec`.
- Changed: with Playwright the language no longer counts as checked, unless the configuration sets `locale` from outside. Playwright opens its pages in American English, whatever the system says.
- nose2, green, trial, stestr, behave, Karma, Playwright and `rushx` no longer need `--lang`.
- Fixed: a Meson test with a `TZ` of its own was missed when the build folder did not exist yet.
- Fixed: a script that names a file in `/proc` could crash rsElsewhere or keep it waiting, and `pytest` with a very long row of slashes took all memory. I gave the new readers about two million commands with broken files.
- I ran 207 small projects with the real tools and wrote down which time zone each test saw. 2.5.17 said `passed` wrongly for 99 of them, and now it is 4. In those a file with tests sets the zone for itself, in Python, Perl or Deno, which the [README](README.md#good-to-know) lists as not read. Five get a warning they do not need.
- I went through 14,644 commands of npm packages, Go projects, gems, Python packages and crates, without running them. The only new warnings are for the language of Playwright.

## 2.5.17

- Fixed: rsElsewhere skipped what stands behind `timeout 60`, `nohup`, `setsid`, `stdbuf`, `ionice`, `chrt`, `taskset`, `flock`, `strace` or `unshare`, and behind `nice -n 5`, `env -u A` or `sudo -u a`. The report could say `passed` for `timeout 60 npm test` although the script had set the time zone. It also missed `docker` behind some of them.
- Fixed: the same for options that take a word, as in `coverage run --source app -m pytest`, `python -X dev -m pytest`, `uv run --with a pytest`, `uv run --directory app pytest`, `c8 -r text mocha` and `nyc --reporter lcov ava`.
- Fixed: a shell script counted only if its name ended in `.sh` or its first line named a shell. Now `sh go`, `bash -e ci/test`, `dash x`, `sh < go`, `cat go | sh`, `./go` without a first line and a script in a folder that you put in `PATH` count too, also with options such as `-o pipefail`.
- Fixed: in a script, `for TZ in`, `read TZ`, `printf -v TZ`, `TZ+=`, `export "$name=UTC"`, `export $(cat FILE)` with any name of a file, `source <(...)` and a loop that exports the lines of a file were not read. Neither were the arguments of `. ./script a`.
- Fixed: the commands of `pnpm exec`, `npm exec -c`, `pnpm -r exec`, `npx -p a`, `pnpm run "/^test:/"`, `npm rum`, `npm --loglevel error test` and `pnpm make`, and scripts that use `$npm_execpath`, `$npm_lifecycle_event`, `$npm_package_config_...` or `$INIT_CWD`.
- Fixed: the second of several `ruby -e`, `ruby -S rake`, `rake "test[a, b]"` with a space, aliases of just for a recipe in a module, `[arg("a", long, value="b")]`, and files that start with `#!/usr/bin/env -S just --justfile`.
- Fixed: a control character in a script could crash rsElsewhere, and a script or a package script that starts itself with more and more arguments could take all memory or ten seconds. I gave the reader about 600,000 broken commands, scripts, `package.json` files and justfiles.
- Fixed: when a Rust test ended the whole program with `exit(0)` in only one country, the report could still say `passed`, because `cargo test` then runs the next test programs and as many tests as at home had run. In my example that was 10 of 40 runs, and now it is none of 80.
- Fixed: a test that prints without end took all memory, and the system stopped rsElsewhere. It now keeps at most 256 MB of the output of a run and calls the country `INCOMPLETE` if there was more.
- I compared 963 more commands with what the shells, npm, Yarn, pnpm, Bun, just, Rake, uv, coverage.py, c8 and nyc do. 2.5.16 got 230 of them wrong as `passed`, and now it is 12. Eleven of these are in the list of what is [not read](README.md#good-to-know), and one has quotes inside of the same quotes in an `f'...'` of just. 16 get a warning they do not need.
- I went through 11335 commands of npm packages, Go projects, gems, Python packages and crates, without running them. Three get a new warning, all in one project, for files that do set `LC_ALL`.

## 2.5.16

- New: rsElsewhere looks for the commands that a program in Ruby starts, as in `ruby test.rb` with `system "make test"`. It reads `system`, backticks, `%x`, `exec`, `spawn`, `IO.popen` and `Open3`. It goes through the program without running it, and follows its methods, blocks, classes and modules, the files it requires from your project, `ARGV` (with `OptionParser`), changes to `ENV`, and `Dir.chdir`. That also goes for `ruby -e`, `ruby -r` and scripts that start with `#!/usr/bin/env ruby`. Until now it skipped them, so the report could say `passed` although a script had set the time zone.
- New: it works out a `Rakefile` the same way, with the arguments, namespaces and rules of its tasks, `invoke` and `enhance`, and the files that `Rake::TestTask` runs.
- I compared 840 commands with what Ruby 3.3 and Rake 13 do. 2.5.15 got 359 of them wrong as `passed`, and now it is one, a second `ruby -e` in one command. Four get a warning they do not need.
- I went through 7206 commands of 1295 gems. None of them gets a new warning.
- I repeated the comparisons of 2.5.10 to 2.5.14 with this version: about 5000 commands of the shell, npm, Yarn, pnpm, Bun, AVA, Vitest, tox, nox, Hatch, pdm, poetry, poe, pixi, just, Task, mise and Python. The report says `passed` wrongly only for the two that the [README](README.md#good-to-know) lists as not read.

## 2.5.15

- New: rsElsewhere looks for the commands that a program in JavaScript or TypeScript starts, as in `node scripts/test.js` with `execSync("make test")`. It reads `child_process`, execa and zx, and also cross-spawn, ShellJS, tinyexec, nano-spawn, child-process-promise, concurrently, npm-run-all and `@actions/exec`. It goes through the program without running it, and follows its functions, classes, promises and modules, `process.argv` (with `parseArgs`, minimist, Commander, yargs, cac and meow), changes to `process.env` and `env:`. That also goes for `node -e`, `tsx`, `ts-node`, the `zx` command and scripts that start with `#!/usr/bin/env node`. Until now the report could say `passed` although such a script had set the time zone. I compared 1042 commands with what Node.js 22 does. 2.5.14 got 494 of them wrong as `passed`, and now it is none.
- New: the same for the tasks of Invoke (`tasks.py`) and doit (`dodo.py`), with their arguments, the tasks they depend on, `c.cd()`, `env=` and `invoke.yaml`. I compared 266 commands with what Invoke 3.0 and doit 0.37 do. 2.5.14 got 131 of them wrong as `passed`, and now it is none.
- Fixed: a script that sets `process.env.TZ` only after it has started the tests no longer gets `NOT APPLIED`.
- I went through about 13200 commands of npm packages and 64 tasks of Python packages. One of them gets a new warning. It starts programs with an environment that has no `TZ` in it, but those are for a single test.
- The [README](README.md#good-to-know) lists what is not read. It also has new drawings.

## 2.5.14

- New: rsElsewhere reads the tasks of Task (`Taskfile.yml`) and mise, with their variables, templates, arguments, included files, loops and what they depend on, and also `mise exec`. Until now it skipped them, so the report could say `passed` although a task had set the time zone. I compared 584 commands with what Task 3.55 and mise 2026.12 do. 2.5.13 got 284 of them wrong as `passed`, and now it is none.
- New: rsElsewhere looks for the commands that a program in Python starts, as in `python run_tests.py` with `subprocess.run(["make", "test"])`. It goes through the program without running it, and follows its functions, classes, loops, `argparse`, changes to `os.environ` and `env=`, and the modules it imports from your project. That also goes for `python -c`, `python -m`, functions that a script of pdm or a task of poe calls, and recipes and tasks written in Python. I compared 660 commands with what Python does. 2.5.13 got 324 of them wrong as `passed`, and now it is none. The [README](README.md#good-to-know) lists what is not read.
- I went through about 10100 commands of npm packages, Go projects, Python packages and crates, 1765 of them for Task, and 563 programs in Python that start others. None of them gets a new warning.

## 2.5.13

- New: rsElsewhere reads the scripts of pdm and the tasks of poe and pixi, with their variables, arguments, `.env` files and what they depend on, and also `poetry poe`. Until now it skipped them, so the report could say `passed` although a task had set the time zone.
- Fixed: the parameters of a recipe of just were not read, as in `just test app` with `make -C {{dir}}`. Neither were arguments of a dependency, `if`, functions, `[working-directory]`, `[no-cd]` or `set positional-arguments`. rsElsewhere now works out the whole `justfile`.
- I compared 1102 commands with what pdm, poetry, poe, pixi and just do. 2.5.12 got 458 of them wrong as `passed`, and now it is 3. In those three, the task runs a program in Python that starts `make`.
- Long shell scripts take less time to read. The longest one I have, with all that it loads, took 6.4 seconds and now takes 1.3.
- I went through about 8400 commands of npm packages, Go projects, Python packages and crates, 812 of them for pdm, poe, pixi and just. None of them gets a new warning.

## 2.5.12

- Fixed: folders in the variables of a shell script. `declare -A`, `local -n` and `~+/a` were not read, but neither were `local -r dir=a`, `[ -n "$1" ] && dir=$1`, a list with quotes in it, a function that ends in an `if`, or a loop with `break`. A variable that a function calls `local` changed the one outside. In all of these the report could say `passed` although a script had set the time zone. rsElsewhere now goes through every way that a script can take, and keeps apart what `&&`, `||` and `|` do. Of 253 scripts I wrote for this, 2.5.11 got 146 wrong as `passed`, and now it is none.
- Fixed: `process.env` in a `Map`, `Set` or `WeakRef`, and names of variables in a list, as in `for (const name of ['TZ', 'LANG']) delete process.env[name]`. Of 98 ways to write it, 2.5.11 missed 70, and now it is one, a `WeakMap` with an object as its key.
- Fixed: what stands behind `--` for tox and nox, and what they have for it by default, as in `{posargs:tests}` or `session.posargs or ["tests"]`. rsElsewhere also reads `commands_pre`, `{env:NAME}`, labels and `-x` of tox, and the variables, conditions, loops and functions of a `noxfile.py`.
- New: rsElsewhere reads the scripts and variables of Hatch, for `hatch run` and `hatch test`. I compared 353 commands with what tox 3 and 4, nox and Hatch do. 2.5.11 got 160 of them wrong as `passed`, and now it is none.
- I also went through about 8200 commands of npm packages and Go projects and 2200 of 360 Python packages. Five of them get a new warning, all for tests of Django, which sets a time zone by itself.

## 2.5.11

- Fixed: options behind a script were not read, as in `npm test -- --config other.config.js`, `yarn test --no-worker-threads` or `pnpm test test/a.test.js`. If they brought a time zone of their own, the report said `passed`, and if they left out the only test that sets one, it was too careful. rsElsewhere now hands them on the way npm, Yarn, pnpm, Bun, `node --run`, Lerna, Turborepo, Nx and npm-run-all do. I compared 859 commands with what npm 10, Yarn 1 and 4, pnpm 8 and 12 and Bun do. 2.5.10 got 302 of them wrong as `passed`, and now it is none.
- Fixed: `process.env` that a test keeps somewhere before it changes `TZ`. That can be the field of an object or a class, as in `new Zone(process.env).set()`, a list, what a function returns, or what another file exports. Of 88 ways to write it, 2.5.10 missed 63, and now it is one, a `Map`. I also went through the tests of 661 npm packages. None of them gets a new warning.
- Fixed: `--globalSetup` of Jest in the command is read, and so are the tests that `@nx/vite:test` and `@nx/vitest:test` run.
- Fixed: the Linux download could look for files in the wrong folder, and one that you built yourself did not. It missed the `globalSetup` of a `jestConfig` in Nx, for one, and the report said `passed`. The reason is a bug in the library of GCC 10.2, which the download is built with ([99805](https://gcc.gnu.org/bugzilla/show_bug.cgi?id=99805)).

## 2.5.10

- Fixed: with AVA, a time zone that a test set for itself won over the country, and the report said `passed`. That happens when AVA gives each file a process, with `--no-worker-threads`, `workerThreads: false` or before version 4. rsElsewhere now reads these tests, `environmentVariables`, `require` and `nodeArguments`. It also reads `ava.config.js`, which can set the time zone for the threads too. In 315 comparisons with AVA 3 to 7 it was right every time.
- Fixed: the same goes for `process.env.TZ` in a function
  - that gets `process.env`, `'TZ'` or `{ TZ: 'UTC' }` from its caller, as in `setZone(process.env, 'UTC')`,
  - that another function made, as in `before(useZone('UTC'))` or `const { set } = useZone('UTC')`,
  - with the name `set`, and for `(process.env as any).TZ` in TypeScript.
- Fixed: the same goes for a folder that a shell script or a function in it gets as an argument, as in `./test.sh packages/a` with `cd "$1"`. rsElsewhere now follows `$1`, `"$@"`, `shift`, `getopts`, lists, functions, `eval`, `find -exec` and both ways through an `if`. Of 333 scripts I wrote for this, 2.5.9 got 150 wrong as `passed`, and now it is 3. The [README](README.md#good-to-know) lists what is not read.
- Fixed: `LC_ALL=C sort` in a script, or in front of `grep`, `sed` and the like, no longer counts as the language of the tests. In about 2200 scripts and targets of 60 real projects, that was a wrong `NOT APPLIED` 18 times.

## 2.5.9

- Fixed: tests that set `process.env.TZ` never saw the time zone of a country, and the report said `passed`. rsElsewhere now reads the tests that Mocha, `node --test`, Vitest, tape, tap, uvu, Jasmine and borp run, and the files they import. I compared 174 ways to write it with what Node.js 22, Mocha 11 and Vitest 1 to 5 do, and all but two are found. The [README](README.md#good-to-know) lists what is not read.
  - Where all files with tests share one process, as in Mocha, the time zone counts as not checked.
  - Where each file has its own, as in Vitest, the report names the files, and `passed` holds for the others. In the JSON report they are in `own_time_zone`. Of 98 projects I went through, 9 have such tests, most of them in a few files out of hundreds.
- Fixed: the same goes for a time zone in another Makefile, if `make` got there
  - through a loop such as `for d in $(DIRS); do $(MAKE) -C $$d; done`, `while read`, `xargs`, `pushd`, or a variable of the shell,
  - through `cd` or `make -C` with a folder that only a program behind `$(shell ...)` or `$(...)` knows. Every folder counts then that would fit,
  - after `( cd a; ... )`, with `make > log 2>&1`, and from a script that starts with `cd "$(dirname "$0")/.."` or calls `${MAKE:-make}`.
- Fixed: a variable of a Makefile that only has a value under a condition nobody can tell counted as set for `ifdef`.
- Fixed: a tool behind `node node_modules/...`, such as `node node_modules/jest/bin/jest.js`, is recognised.

## 2.5.8

- Fixed: a time zone or language from two more places won over the country, and the report said `passed`. That half now counts as not checked, and the report names the file. I compared 279 variants with what the real tools do. New are
  - a `.env` file that the project loads and lets win, as with `config({ override: true })`, `load_dotenv(override=True)`, `Dotenv.overload`, `Object.assign(process.env, ...)`, `env-cmd`, `dotenv -o` or `dotenv run`. Also `pytest-env` and `pytest-dotenv`,
  - `define`, `$(call ...)`, `$(eval ...)`, `$(foreach ...)` and the other functions in a Makefile, `ifeq` and `ifdef`, `+=`, and variables that go to a make below. rsElsewhere works out simple `$(shell ...)` commands such as `echo`, `cat`, `ls` and `find` without running them. If only running one could tell, every target counts that would fit.
- Fixed: the same goes for `A="b c" jest` with a space in the quotes, for tests started through `dotenv` or `env-cmd`, and for a script that hands its arguments on with `"$@"`.
- To measure that, I put `TZ=UTC` into single recipes of 32 real projects with a Makefile and asked `make -n` which of them run. Of about 2000 answers, 2.5.7 had 68 wrongly as `passed` and 5 too careful. Now it is 1 and 17. The one left is a make that a shell script starts.

## 2.5.7

- Fixed: in a repository with several packages, the report said `NOT APPLIED` because of a package that the command never reached. rsElsewhere now follows Turborepo, Nx, Lerna and pnpm to the packages they run, with `--filter`, `--scope`, tags, `dependsOn` and what the packages use of each other. I asked for the tests of 195 packages and groups in eight repositories with Turborepo. 2.5.6 was too careful 74 times and wrong twice, and now all 195 agree with the list that `turbo` itself prints.
- Fixed: the report said `passed` although a time zone of the project won over the country
  - with Turborepo, for a task of the root such as `//#test`, in the folder of a package, and with `--cwd`,
  - with Nx, for a target with a colon in its name, as in `nx run web:test:unit`, and for `targetDefaults` with a pattern such as `test:*`, for an executor, or in the form of a list,
  - with pnpm and `--filter-prod`.
- Reading the configuration of Vitest is up to 8 times faster in the large repositories I tried.

## 2.5.6

- Fixed: a time zone or language from more places in JavaScript projects won over the country, and the report said `passed`. That half now counts as not checked, and the report names the file. I compared 214 variants with what the real tools do, in two versions of Jest and of Vitest. New are
  - `projects` of Jest and Vitest that code puts together, such as `names.map(...)`, a variable, a function or a list from another file. Every configuration below that folder counts then,
  - targets that Nx runs first because of `dependsOn`, and the same in Turborepo and Lerna,
  - `pretest` and `posttest`, `env: { TZ: zone }` in the configuration of Vitest, and its options `--root` and `--workspace`.
- Fixed: rsElsewhere crashed if a folder in `projects` or in the workspaces of `package.json` had a `{` without its `}`.

## 2.5.5

- Fixed: a time zone or language from three more places won over the country, and the report said `passed`. That half now counts as not checked, and the report names the file. I compared 469 variants with what the real tools do, and where rsElsewhere calls a setting checked, the tests saw it. New are
  - rules of make with a `%`, such as `test-%:` and `$(TESTS): test-%:`, together with `$*`, `$@` and `$(TESTS:%=test-%)`. Also variables that belong to one target or pattern, and an `include` with a variable or a `*`,
  - the tasks in a `Rakefile`, in `rakelib` and in the files it loads: what they need, what they start with `sh`, and what they do to `ENV`. Only the tasks you run count,
  - an `include` in `CMakePresets.json` with `$penv{}`, `${sourceDir}` or another variable.
- Fixed: the same goes for `env -i` and for `unset` with several names, wherever a file of the project starts the tests that way.

## 2.5.4

- Fixed: with tox, no setting reached the tests, and the report said `passed`, if the project uses `tox.toml` or `[tool.tox]` in `pyproject.toml`, if an environment has a `pass_env` of its own, or with tox 3. They get the settings now. tox 4.0 to 4.11.0 cannot let them through, so the report says `NOT APPLIED` there. If you use tox, run it again.
- Fixed: a time zone or language from more places won over the country, and the report said `passed`. That half now counts as not checked, and the report names the file. I compared 263 variants with what the real tools do, and where rsElsewhere calls a setting checked, the tests saw it. New are
  - `set_env` in `tox.toml` and `pyproject.toml`, conditions in `tox.ini` such as `py312: TZ=UTC`, `disallow_pass_env`, `base`, and sections such as `[testenv:py-{a,b}]`,
  - `projects` of Jest and Vitest, and `vitest.workspace.ts` up to Vitest 3. With `vitest --project`, only the projects you chose count,
  - targets of Nx in `project.json`, `package.json` and `nx.json`, with their options, configurations and defaults. Also the Jest and Vitest files behind the executors and plugins of Nx,
  - a `globalSetup` of Jest written as `<rootDir>/setup.js`.
- Fixed: `setupFiles` of Jest that change `process.env.TZ` no longer count. Jest gives them a copy, so the country stays.

## 2.5.3

- Fixed: a time zone or language from four more places won over the country, and the report said `passed`. That half now counts as not checked, and the report names the file. I compared 80 more variants with what the real tools do, 147 in all.
  - The presets of CMake, for `ctest --preset`, `cmake --workflow` and `cmake --build --preset`. What a preset inherits and the environment of its configure preset count too. A variable that is `null` keeps the country, in CTest 3.28 and 4.5.
  - `env` of the tests and of `add_test_setup` in `meson.build`, for `meson test` and `ninja test`. Only the tests you chose count.
  - The scripts of a `Pipfile`, for `pipenv run`. The `.env` file next to the `Pipfile` is now found from a folder below it as well.
  - Modules of a `justfile`, as in `just app::test` or `just app/test`, and what the file above exports to them.
- Fixed: with `ctest --preset`, a time zone in the build folder of the preset went unnoticed if CMake code made it.
- Fixed: a crash when a `noxfile.py` starts `nox` again.

## 2.5.2

- Fixed: a time zone or language set by the tool that starts the tests won over the country, and the report said `passed`. That half now counts as not checked, and the report names the file. I compared 67 variants with what the real tools do. It looks at
  - `ENVIRONMENT`, `ENVIRONMENT_MODIFICATION` and `env TZ=UTC` of a CTest test, also behind `make test`, `ninja test` and `gtest_discover_tests`. With `ctest -R` or `-E`, only the tests you chose count,
  - `[env]` in `.cargo/config.toml`, if it says `force = true`. Without that, Cargo keeps the country,
  - `noxfile.py`, for the sessions that run, and what `session.run` starts,
  - `justfile`, and its `.env` file with `dotenv-override`,
  - the setup and helper files of testthat,
  - a `.env` file that `pipenv run` or the shell loads.
- The README lists the places that are still not read. New there are the presets of CTest and `env` in `meson.build`.

## 2.5.1

- Fixed: a time zone or language set by what the test tool loads before the tests won over the country, and the report said `passed`. That half now counts as not checked, and the report names the file. I planted a time zone mistake behind each of these and ran the real tools. It looks at
  - `conftest.py` and `tests/__init__.py`,
  - the settings of Django, also behind a `runtests.py`. Django uses the time zone of Chicago if they name none,
  - `phpunit.xml` with its bootstrap file, the scripts of `composer.json`, and `config/app.php` of Laravel,
  - `spec_helper.rb`, `rails_helper.rb`, `test_helper.rb` and the `Rakefile`,
  - what Mocha and `node --test` load first,
  - `TestMain` and `init` in Go,
  - shell scripts that the command starts.

  A default such as `os.environ.setdefault("TZ", "UTC")` keeps the country and does not count.
- Fixed: a crash when `jest.config.js`, a setup file, a `Makefile`, `tox.ini` or `pnpm-workspace.yaml` had a very long line, as minified files do.
- The README lists the places that are still not read.

## 2.5.0

- The license changes from MIT to the GNU General Public License, version 3 or later. `NOTICE` has two additional terms: keep the author's name and the project link, and mark changed versions as changed.
- The files that go into your test programs are under the Apache License 2.0: the `cpp` folder, `src/clock.c` and `src/clock.map`.
- Versions up to 2.4.7 stay under the MIT license they came out with.
- The download now contains `NOTICE` and `LICENSES/Apache-2.0.txt`.

## 2.4.7

- Fixed: a time zone or language set in a file that the command leads to won over the country, and the report said `passed`. That half now counts as not checked, and the report names the file. It looks at scripts in the packages of a workspace (npm, yarn, pnpm, lerna, Turborepo, Nx), at what `make` runs for the target you name, at `tox.ini`, and at the configuration of Jest and Vitest with its setup files. A default such as `TZ ?= UTC` or `process.env.TZ ||= 'UTC'` keeps the country and does not count.
- The README lists the places that are not read.
- The planted mistakes behind 2.4.6 are now in `tests/planted`, and CI runs them on macOS and Alpine too.

## 2.4.6

I planted about 400 mistakes that show up only elsewhere, most of them next to a test that fails everywhere: a crash, a clean exit in the middle, a failing clean-up, two tests of one name and so on. They ran through the real test tools of all 17 languages. These still read `passed`:

- Fixed: `"test": "TZ=UTC jest"` in `package.json` won over the country without a word. Scripts are now followed from one to the next, and that half counts as not checked. The same goes for `php -d date.timezone=...` and `DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1` in the command.
- Fixed: if a command starts several test tools and one of them fails at home, new failures of the others could go unnoticed. Names and totals are now compared for each tool.
- Fixed: Bazel hands neither language nor time zone to the tests. It is refused without `--test_env=TZ`.
- Fixed: `bun test` behind `npm test` was checked as if it were Node.js. Bun ignores the system language, and the report now says so.
- Fixed: Wireit skips tests whose files did not change, as Turborepo does. `pytest --testmon` leaves out tests in the second run and is refused.

And if another test already fails at home:

- `prove`: a file that ends with another exit code or a signal after its tests.
- Vitest: a failure outside the tests of a file, such as in `afterAll`.
- GoogleTest: a failure in the global test environment.
- `cargo test` without `--no-fail-fast`: a test program that ends early with exit code 0.
- tinytest and RUnit: tests that did not run.

## 2.4.5

Found in a third reading of the code, this time with the question where a test can fail elsewhere and the report still says `passed`. Each case was reproduced with the real tool first. Run it again if you use Turborepo or Nx, if some of your tests already fail at home, or if your command sets `TZ` itself.

- Fixed: Turborepo and Nx print the old output of a test task without running it, and every country read `same exit code`. rsElsewhere now stops and says how to turn the cache off. The same goes for `gotestsum` without `-count=1`.
- Fixed: `TZ=UTC npm test`, `env -u TZ`, or `-Duser.timezone` in the command won over the country without a word. That half now counts as not checked, and `env -i` is refused.
- Fixed: with `sudo` in the command, PHP never got the time zone, and languages that needed a locale built by rsElsewhere never got theirs. This is now `NOT APPLIED`, and `sudo -E` works.
- Fixed: `pytest --lf`, `rspec --only-failures`, `jest --onlyFailures` and `ctest --rerun-failed` ran only the tests that fail at home. They are refused, as `mix test --failed` was before.

These went unnoticed when another test already fails at home:

- Go without `-v`: a package that ended in the middle, through `log.Fatal`, `os.Exit` or a panic in the background.
- Vitest: errors outside any test.
- unittest: a test marked as an expected failure that passes only elsewhere.
- GoogleTest: a failure in `TearDownTestSuite`.
- TAP: a failed test without a name, or with the name of another one, as `tape` gives them.
- pytest started twice by one command, for example by tox: a failure in any run but the last.
- A command that exits with 0 at home although a test fails, and with an error elsewhere.
- With `--jobs`: another exit code than at home, such as that of a crash. Without `--jobs` it was missed only if fewer tests failed there.

Also fixed: a test that ends a GoogleTest program early and with exit code 0 now makes the country `INCOMPLETE`.

## 2.4.4

Found in a second reading of the code. If you run your tests in a container through `sudo`, `env` or a shell script in the command, run rsElsewhere again inside the container: it could read `passed` although no setting had arrived.

- Fixed: `--save-known` after `--only zone` deleted the differences that come from the language, and the other way round. They now stay in the file, and the report says so.
- Fixed: `sudo docker run`, `env A=1 docker run` and `docker` behind a variable or in a later line of `sh -c` were not refused.
- Fixed: `cargo test go` was refused as if it were Go, and `pytest -k java` was checked as if it were Java.
- Fixed: Go tests were `NOT APPLIED` if `--dates` named the current day and hour.
- `--known` reads a file whose lines end in `\r\n`, as git writes them if told to.

## 2.4.3

Mistakes I found by reading all of the code again and giving every option wrong input.

- Fixed: with `--save-known`, a country in which the command itself broke lost its known differences.
- Fixed: on Alpine, a long line in the output of the tests crashed `--jobs`.
- Fixed: a number too big to count in the output of the tests ended the run with exit code 5.
- Fixed: `pytest tests/go` was refused as if it were Go, and `pytest tests/java` was checked as if it were Java. A folder no longer counts as a tool.
- Fixed: `--dates 2027-03-14@America` was accepted and ran in UTC. `America` is a folder of time zones and not one of them.
- Fixed: pytest did not start if the path of the temporary folder has a space. For `--dates` the report now names the space as the reason.
- Fixed: with the output going to a program that stops reading, such as `head`, the copy of the project was left behind.
- Fixed: `check` counted its own `--logs` as files changed in your project.
- Fixed: on macOS and on Ubuntu without the AppArmor profile, `check` stopped at coverage and test reports of an earlier run.
- A file for `--json`, `--summary` or `--save-known` that cannot be written is reported before the tests run, with exit code 2 instead of 5.
- The heading of the Markdown summary no longer counts known differences as new ones.

## 2.4.2

- `check` and `--jobs` accept projects built with CMake on macOS and on Ubuntu without the AppArmor profile, if the command runs CMake itself, as in `rselsewhere check -- sh -c 'cmake -B build && cmake --build build && ctest --test-dir build'`. With `ctest` alone, `check` still stops, and prints that command.
- Fixed: in a project with C as its only language, CMake left out the helper `rselsewhere_test()` adds, without a word. The language was then never checked.
- The README no longer mixes two ways to write the same command, and its notes on C++, Lua and tox say what was missing when I followed them step by step.

## 2.4.1

`check` and `--jobs` now work in most projects on macOS and on Ubuntu 24.04, where the copy cannot take the place of the original.

- A virtual environment inside the project no longer stops them. The copy of it gets the new path.
- Build folders of Cargo, Maven, Gradle, sbt, .NET, Swift and Mix that contain the path are left out of the copy, and the report says which. Your build tool makes them again.
- Compile logs of native Ruby and Node.js packages no longer count as a file that leads back.
- `check` says when a virtual environment outside the project leads back to it.
- The README has an AppArmor profile that lets rsElsewhere mount on Ubuntu 24.04, and `check` points to it.
- Fixed: the command after `reproduce:` ran the tests in the project itself, even when `check` had printed it.

## 2.4.0

Commands that worked in 2.3 do the same as before. Everything here is new and has to be asked for.

- Added `rselsewhere check`. It runs the tests in a copy, so they cannot change your project, and compares your files at the end. `--here` goes back to the project itself, and `--copy` gives the same protection without `check`.
- `check` finds the test command by itself. It never picks one of several.
- Added `--save-known FILE` and `--known FILE`. Differences in the file are shown as known and do not count for the exit code.
- Added `rselsewhere list`, `doctor`, `help` and `version` as short forms of the options.
- The JSON report says in `known` which differences those are, and the action has a new input `known`.

## 2.3.0

- Added `clock-back` to `--dates`: the night on which the clocks go from 2:00 back to 1:00, so that an hour comes twice. It is part of `--dates all`, which can therefore show failures that 2.2 did not.
- A date can have an hour: `--dates 2028-12-31T23`.
- The JSON report says in `hour` when the tests started.

## 2.2.2

- Fixed: without sbt's JUnit reports, tests that ScalaTest cancels only elsewhere were not mentioned. The totals of ScalaTest, ZIO Test and uTest are now read from the console.
- Fixed: without those reports, 2.2.1 no longer said which suite had failed. All failed suites are now listed.
- When a Maven build breaks elsewhere, the report shows the end of Maven's message, where the reason is.
- sbt 2 messages start with the message, not with the name of sbt's own exception.

## 2.2.1

A second round of trying it on known projects. If you use `prove`, Mill or sbt, run it again: some cases read `passed` although a test had failed or been skipped.

- Fixed: a Perl test file that died elsewhere went unnoticed if one of its tests already fails at home, if one of its TODO tests passes, or if its name has a space.
- Fixed: a Perl TODO test that passes only elsewhere was reported as a bad plan. It is no failure.
- Fixed: two Perl tests of the same name, of which one fails at home and the other elsewhere, were taken for one.
- Fixed: Mill was not recognised. Its reports are now read, and a `user.timezone` or `user.language` in `build.mill` is no longer reported as `passed`.
- Fixed: without sbt's JUnit reports, a test skipped only elsewhere went unnoticed, and the totals were lost when a suite ended with an error.
- Fixed: in languages that ignore the system language, a test that fails now and then could be blamed on the time zone. What fails in one country is now tried at home once more, and what fails there too is left out.
- Fixed: a process that a test had started in a session of its own went on after `--timeout` or Ctrl-C.
- Fixed: on a busy computer a locale could be used half built, and the country was then `NOT APPLIED`.
- A suite that breaks before its first test is called `(the suite itself)` for uTest too, and no longer counts as a test that ran.
- When the command breaks elsewhere without any test results, the report says that they are missing. For Maven and sbt it shows the line with the cause.
- `R CMD check` no longer lists a file next to the tinytest failure inside it, and the message of a tinytest failure ends where the next one starts.

## 2.2.0

- Added `--places`, which runs the tests as if on another computer: with a space in the name of the temporary folder (`temp-with-space`) or with a single processor (`one-cpu`). Without it nothing has changed.
- The JSON report has new fields, `places` and `places_summary`, and the action a new input `places`.

## 2.1.0

Tried on known projects in the seven languages that 1.1 added. If you compared a project that already has failing tests, or that uses tinytest, RUnit or testthat, run it again: some of these could read `passed` although a test had failed.

- Fixed: a new failure went unnoticed if it shared its name with a test that already fails at home, or if it had no name. The totals of the test tool are now compared too.
- Fixed: R tools that print failures and still exit with 0 were reported as `passed`. tinytest, RUnit and the summary reporter of testthat are now read, and testthat no longer stops at 10 failures.
- Fixed: crashes under `swift test --parallel`, errors in the gtest output of busted, and spec files that do not load could be lost.
- Fixed: Java, Kotlin and Scala builds that fix `user.timezone` or `user.language` were reported as `passed` for a setting that never arrived.
- Fixed: sbt 2 behind a script, and tests that ScalaTest cancels only elsewhere, went unnoticed. A sbt server that is gone no longer blocks the run.
- Fixed: `prove -j` could name the wrong test.
- Fixed: `flutter test` started above the package was reported as `passed`, not `time zone passed`.
- Fixed: `prove` was always taken for Perl. It now goes by the first line of the tests.
- Fixed: when every test file breaks at home, the run stops instead of reporting 12 passes.
- Fixed: a test that failed by chance could get an impossible cause in languages that ignore the system language.
- Fixed: a test process of Swift survived `--timeout` and Ctrl-C, and a timeout was shown as an exit code.
- Where the output of the test tool is not understood, the report says `same exit code` and not `passed`.
- Locales are built while the tests run at home, several at a time, and not at all for Ruby, Elixir and Swift.
- `--only zone` and `--only language` work for all chosen countries. `--jobs=2` and the like are accepted.
- When the tests fail at home, you see the end of their output and the names of the tests that are left out.
- Clearer messages for mistyped options, country names and missing locales.

## 2.0.0

- Added `--dates`, which runs the tests on a leap day, at the end of a year or a month, on New Year, on a day without a midnight, or on any date you name. The clock of the computer stays as it is.
- A failure on another date is tried again on an ordinary day, so a leap-day bug and a certificate that has run out are told apart.
- The JSON report has a new list, `dates`, and the action a new input of that name.
- Fixed: a test that fails at home and has a random number in its name was reported as a new failure.
- Everything 1.0 promised still works. Without `--dates` nothing has changed.

## 1.1.0

- Added Scala, R, Perl, Dart, Lua, Elixir and Swift. Dart and Lua follow the system language only if the code asks for it, Elixir and Swift never do.
- `--sets-locale` now also works for Lua.
- sbt 2 is refused unless it runs as `sbt --server testFull`. Otherwise its server and its cache answer every country with the result of the first run.
- Fixed: where a locale could not be installed or built, Ruby took all text for ASCII, and tests could fail because of rsElsewhere. The language is now left alone there, since Ruby does not follow it anyway.
- Reports in folders named `test-reports` are read, as sbt writes them.
- TAP without a dash before the test name is understood.
- The Linux download is now built by GitHub Actions from the tagged commit, with a build attestation.

## 1.0.0

- The options, exit codes, JSON fields and action inputs now stay the same until 2.0.
- The JSON report is [documented](docs/json.md).
- Fixed: on Linux, Java printed `Picked up JAVA_TOOL_OPTIONS` in other countries, and tests that expect an empty error output failed because of it.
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
