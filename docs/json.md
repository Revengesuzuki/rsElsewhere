# The JSON report

`rselsewhere --json FILE -- <test command>` writes one object. With `-` it goes to standard output and the readable report moves to standard error. A file that is already there is replaced only if it is empty or an earlier report; otherwise rsElsewhere stops before the tests. Nothing is written after wrong usage (exit code 2), an internal error (5) or Ctrl-C (130).

| Field | Type | Meaning |
|---|---|---|
| `schema_version` | number | 1. It goes up when a field changes its meaning or disappears, not when one is added. |
| `rselsewhere` | string | Version of the program |
| `command` | list of strings | Your test command |
| `language` | string | The language whose settings were changed, such as `"Python"`, or `"other"` |
| `home` | object | The two runs with your own settings |
| `countries` | list of objects | One per country, in the order they were asked for. Empty when the tests fail at home, when no setting can reach them, or when only dates or places were asked for |
| `dates` | list of objects | One per date, in the order they were asked for. Empty without `--dates` |
| `places` | list of objects | One per place, in the order they were asked for. Empty without `--places` |
| `explanations` | list of objects | What `--explain` found, since 3.0.0. Empty without it |
| `hidden_locales` | list of strings | Installed locales the tests could not see during the run |
| `summary` | object | How many countries had each `result`. Dates are not counted here |
| `dates_summary`, `places_summary` | object | The same for dates and for places |
| `exit_code` | number | The exit code of the program |

`home`:

| Field | Type | Meaning |
|---|---|---|
| `usable` | true or false | Whether there was something to compare with |
| `problem` | string or null | Why not |
| `test_names` | true or false | False when only exit codes were compared |
| `tests_run` | number or null | Null when the output did not say, as with testthat, which counts expectations |
| `already_failing` | list of strings | Tests that failed in both runs, left out everywhere |
| `flaky` | list of strings | Tests that failed in one of the two, left out everywhere |
| `own_time_zone` | list of strings | Files with JavaScript tests that set a time zone themselves, so that some or all tests in there did not see the one of a country. Only filled if other tests did |
| `milliseconds` | number | Time of the first run |

Each entry of `countries`:

| Field | Type | Meaning |
|---|---|---|
| `code`, `name` | string | Two-letter code and English name |
| `locale`, `time_zone` | string | What was asked for. Ruby, Elixir and Swift keep your language, since they never read it |
| `result` | string | `same`, `differs`, `incomplete` or `not_applied` |
| `checked` | list of strings | `language`, `time_zone`, both or none. Only these can be trusted when the result is `same`. |
| `reason` | string or null | Why the result is `not_applied` or `incomplete` |
| `tests_run` | number or null | Tests that ran there |
| `differences` | list of objects | Tests that failed only there |

Each entry of `differences` has the full name of the `test` (or, in parentheses, what went wrong when no test could be named), the first line or so of the message as `detail` (or null), and a `cause`: `language`, `time_zone`, `either` (each one alone is enough), `together_or_flaky` (neither one alone was enough), or null with `--no-cause`. `known` is true for a difference listed in the file given with `--known`. If all are, `result` is still `differs`, but they do not count for the exit code.

Each entry of `explanations` stands for the tests that fail for the same reason:

| Field | Type | Meaning |
|---|---|---|
| `part` | string | `language` or `time_zone` |
| `tests` | list of strings | Names of the tests |
| `traits` | list of strings | What the countries have in common, such as `decimal_mark_not_dot` or `behind_utc`. Several if they could not be told apart, none if nothing fits, if the test passed there on another try, or if too few tests ran where it failed |
| `where` | list of strings | The same in words, in the same order. The words can change in any version |
| `sure` | true or false | One trait is left, and at least two countries failed and two passed |
| `fails_in`, `passes_in` | lists of strings | Codes of the countries that were tried |
| `lines` | list of objects | `file` and `line` of code that depends on it. At most 200 |

Each entry of `dates`:

| Field | Type | Meaning |
|---|---|---|
| `name` | string or null | `leap-day`, `year-end`, `new-year`, `month-end`, `no-midnight` or `clock-back`. Null for a date you gave yourself |
| `date` | string | The day the tests saw, like `2028-02-29` |
| `hour` | number | The hour they started in, 12 unless the day or you say otherwise |
| `time_zone` | string or null | The time zone that was set, or null for that of the computer |
| `result`, `reason`, `tests_run`, `differences` | | As for a country |

The `cause` of a difference here is `this_date_or_flaky`, `any_date` (it also fails on an ordinary day two weeks away), `time_zone`, or null.

Each entry of `places`:

| Field | Type | Meaning |
|---|---|---|
| `name` | string | `temp-with-space` or `one-cpu` |
| `result`, `reason`, `tests_run`, `differences` | | As for a country |
| `failed_once` | list of strings | Tests that failed at first and passed when tried again. They are not differences |

The `cause` of a difference here is `space`, `any_temp_folder` (it also fails in a temporary folder without a space), `one_cpu`, or null.
