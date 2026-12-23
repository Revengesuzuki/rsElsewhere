# The JSON report

`rselsewhere --json FILE -- <test command>` writes one object. With `-` it goes to standard output and the readable report moves to standard error. Nothing is written after wrong usage (exit code 2), an internal error (5) or Ctrl-C (130).

| Field | Type | Meaning |
|---|---|---|
| `schema_version` | number | 1. It goes up when a field changes its meaning or disappears, not when one is added. |
| `rselsewhere` | string | Version of the program |
| `command` | list of strings | Your test command |
| `language` | string | The language whose settings were changed, such as `"Python"`, or `"other"` |
| `home` | object | The two runs with your own settings |
| `countries` | list of objects | One per country, in the order they were asked for. Empty when the tests fail at home or no setting can reach them |
| `hidden_locales` | list of strings | Installed locales the tests could not see during the run |
| `summary` | object | How many countries had each `result` |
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
| `milliseconds` | number | Time of the first run |

Each entry of `countries`:

| Field | Type | Meaning |
|---|---|---|
| `code`, `name` | string | Two-letter code and English name |
| `locale`, `time_zone` | string | What was set |
| `result` | string | `same`, `differs`, `incomplete` or `not_applied` |
| `checked` | list of strings | `language`, `time_zone`, both or none. Only these can be trusted when the result is `same`. |
| `reason` | string or null | Why the result is `not_applied` or `incomplete` |
| `tests_run` | number or null | Tests that ran there |
| `differences` | list of objects | Tests that failed only there |

Each entry of `differences` has the full name of the `test`, the first line or so of the message as `detail` (or null), and a `cause`: `language`, `time_zone`, `either` (each one alone is enough), `together_or_flaky` (neither one alone was enough), or null with `--no-cause`.
