// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sys/stat.h>
#include <set>

#include "check.hpp"
#include "json.hpp"
#include "paths.hpp"
#include "summary.hpp"

using namespace rse;

static int failed = 0;
#define CHECK(x)                                                              \
    do {                                                                      \
        if (!(x)) {                                                           \
            std::cerr << __FILE__ << ":" << __LINE__ << ": " << #x << "\n";   \
            ++failed;                                                         \
        }                                                                     \
    } while (0)

static TestResults console(const char* text) {
    TestResults r;
    parse_console(text, r);
    return r;
}

static void countries() {
    CHECK(countries_in(Tier::quick).size() == 12);
    CHECK(countries_in(Tier::standard).size() == 35);
    CHECK(countries_in(Tier::world).size() == 250);
    CHECK(find_country("tr")->posix_locale() == "tr_TR");
    CHECK(find_country("CH:FR")->posix_locale() == "fr_CH");
    for (const char* bad : {"", "T", "XX", "CH:", "CH:f", "CH:../x", "TR,EG"}) CHECK(!find_country(bad));
    std::set<std::string> codes;
    for (const auto& c : all_countries()) CHECK(codes.insert(c.code).second);
}

static void junit() {
    TestResults r;
    CHECK(parse_junit(R"(<?xml version="1.0"?><!-- <testcase name="no"> --><testsuite>
        <testcase name="a &lt; b" classname="p.C"><failure message="expected: &lt;1&gt; but was: &lt;&#1633;&gt;">x</failure></testcase>
        <testcase name="fine"/>
        <testcase name='body > only'><error type="E"><![CDATA[ first
            second ]]></error></testcase>
        <testcase name="printed"><system-out><![CDATA[<failure message="no"/>]]></system-out></testcase>
        <testcase name="skipped"><skipped message="later"/></testcase></testsuite>)", r));
    CHECK(r.named && r.failures.size() == 2);
    CHECK(r.failures["p.C.a < b"] == "expected: <1> but was: <١>");
    CHECK(r.failures["body > only"] == "first second");
    TestResults other;
    CHECK(!parse_junit("<project><testcase name='x'><failure/></testcase></project>", other) && !other.named);
    for (const char* broken : {"", "<", "<testsuite", "<testsuite><testcase name='x", "<testsuite><testcase name=\"x\"><failure>",
                               "<![CDATA[", "<testsuite><testcase name='&#xFFFFFFFF;&bad;&'><failure/></testcase>"}) {
        TestResults b;
        parse_junit(broken, b);
    }
}

static void consoles() {
    auto r = console("ok 1 - a\nnot ok 2 - b\nnot ok 3 - c # TODO later\n");
    CHECK(r.named && r.failures.size() == 1 && r.failures.count("b"));

    r = console("\x1b[31m  ● Cron › next\x1b[0m\n\n    Expected: \"14:40\"\n    Received: \"09:00\"\n  ● Console\nTests: 1 failed\n");
    CHECK(r.failures.size() == 1 && r.failures["Cron › next"] == "Expected: \"14:40\" Received: \"09:00\"");
    // Tests outside describe(), and the same name in two files.
    r = console("PASS test/c.test.ts\nFAIL test/a.test.ts (5.1 s)\n  ● Console\n  ● single\n\n    Expected: 1\n"
                "FAIL unit test/b.test.ts\n  ● single\n  ● Dates › next\n"
                "Summary of all failing tests\nFAIL a.test.ts\n  ● single\nTests:       3 failed, 1 passed, 4 total\n");
    CHECK(r.failures.size() == 3 && r.failures["test/a.test.ts › single"] == "Expected: 1");
    CHECK(r.failures.count("test/b.test.ts › single") && r.failures.count("test/b.test.ts › Dates › next") && r.ran == 4);

    r = console("50% tests passed, 1 tests failed out of 2\n\nThe following tests FAILED:\n\t  1 - reads decimal (Failed)\n\t 12 - b (SEGFAULT)\n");
    CHECK(r.failures.size() == 2 && r.failures.count("reads decimal"));

    r = console("[==========] Running\n[  FAILED  ] A.b (3 ms)\n[  FAILED  ] 1 test, listed below:\n[  FAILED  ] A.b\n");
    CHECK(r.failures.size() == 1 && r.failures.count("A.b"));

    r = console("✖ price (1.512ms)\nℹ tests 3\n✖ failing tests:\n✖ price (1.9ms)\n");
    CHECK(r.failures.size() == 1 && r.failures.count("price"));

    r = console("FAIL: test_a (m.C.test_a)\n---\nRan 2 tests in 0.001s\n");
    CHECK(r.failures.size() == 1 && r.failures.count("test_a (m.C.test_a)"));

    CHECK(!console("hello\nall good\n").named);
    CHECK(console("Ran 2 tests in 0.001s\nOK\n").named);
    CHECK(console("100% tests passed out of 3\n").named);  // CMake 4
}

static void reports() {
    TestResults r;
    CHECK(parse_trx(R"xml(<?xml version="1.0"?><TestRun><Results>
        <UnitTestResult testId="1" testName="N.C.Full(a: &quot;I&quot;)" outcome="Failed"><Output><ErrorInfo><Message>Expected: 1,5
Actual: 15</Message></ErrorInfo></Output></UnitTestResult>
        <UnitTestResult testId="2" testName="Bare" outcome="Failed"/>
        <UnitTestResult testId="3" testName="Fine" outcome="Passed"><Output><ErrorInfo><Message>no</Message></ErrorInfo></Output></UnitTestResult>
        </Results><TestDefinitions><UnitTest id="1"><TestMethod className="N.C" name="Full"/></UnitTest>
        <UnitTest id="2"><TestMethod className="N.D" name="Bare"/></UnitTest></TestDefinitions></TestRun>)xml", r));
    CHECK(r.named && r.failures.size() == 2);
    CHECK(r.failures["N.C.Full(a: \"I\")"] == "Expected: 1,5 Actual: 15" && r.failures.count("N.D.Bare"));
    TestResults other;
    CHECK(!parse_trx("<testsuite/>", other) && !other.named);
    for (const char* broken : {"<TestRun><Results><UnitTestResult outcome='Failed'>", "<TestRun><Message>",
                               "<TestRun></UnitTestResult><Message>x"}) {
        TestResults b;
        parse_trx(broken, b);
    }
}

// A skipped test must not look like one that passed.
static void counts() {
    auto ran = [](const char* text) { return console(text).ran; };
    CHECK(ran("Ran 12 tests in 0.1s\n\nOK (skipped=2)\n") == 10);
    CHECK(ran("Ran 12 tests in 0.1s\n\nFAILED (failures=1, skipped=2)\n") == 10);
    CHECK(ran("Test Suites: 1 passed, 1 total\nTests:       1 failed, 2 skipped, 3 passed, 6 total\n") == 4);
    CHECK(ran(" Test Files  1 passed (1)\n      Tests  3 passed | 1 skipped (4)\n") == 3);
    CHECK(ran("ℹ tests 5\nℹ pass 3\nℹ skipped 2\n") == 3);
    CHECK(ran("TAP version 13\nok 1 - a\nok 2 - b # SKIP no\nnot ok 3 - c\n1..3\n") == 2);
    CHECK(ran("1/3 Test  #1: a ....   Passed    0.00 sec\n2/3 Test  #2: b ....***Skipped   0.00 sec\n"
              "3/3 Test #3: c ....***Failed    0.00 sec\n50% tests passed, 1 tests failed out of 2\n") == 2);
    CHECK(ran("[==========] 7 tests from 2 test suites ran. (1 ms total)\n[  PASSED  ] 5 tests.\n[  SKIPPED ] 2 tests, listed below:\n[  SKIPPED ] A.b\n") == 5);
    CHECK(ran("test result: ok. 4 passed; 0 failed; 1 ignored; 0 measured\ntest result: ok. 2 passed; 0 failed\n") == 6);
    CHECK(ran("OK (6 tests, 9 assertions)\n") == 6);
    CHECK(ran("OK, but some tests were skipped!\nTests: 6, Assertions: 9, Skipped: 2.\n") == 4);
    CHECK(ran("5 runs, 5 assertions, 0 failures, 0 errors, 1 skips\n") == 4);
    CHECK(ran("5 examples, 0 failures, 2 pending\n") == 3);
    CHECK(ran("=== RUN   TestA\n--- PASS: TestA (0.00s)\n=== RUN   TestB\n--- SKIP: TestB (0.00s)\nPASS\nok  \tex/a\t0.1s\n") == 1);
    CHECK(ran("ok  \tex/a\t0.1s\n") == -1);

    TestResults junit;
    CHECK(parse_junit("<testsuites><testsuite><testcase name='a'/><testcase name='b'><skipped/></testcase>"
                      "<testcase name='c'><failure/></testcase></testsuite></testsuites>", junit) && junit.ran == 2);

    Baseline base;
    base.named = true;
    base.ran = 5;
    TestResults run;
    CHECK(!missing_tests(base, run).empty());
    run.named = true;
    CHECK(!missing_tests(base, run).empty());  // a test ended the program before the totals
    run.ran = 5;
    CHECK(missing_tests(base, run).empty());
    run.ran = 3;
    CHECK(missing_tests(base, run) == "2 of 5 tests did not run here");
}

static void long_names() {
    const std::string start(300, 'x');
    const auto r = console(("FAIL: " + start + "1 (m.C)\nFAIL: " + start + "2 (m.C)\nRan 2 tests in 0.1s\n").c_str());
    CHECK(r.failures.size() == 2);
}

static void json() {
    CHECK(json_string("a\"b\\\n\x01") == "\"a\\\"b\\\\\\u000a\\u0001\"");
    CHECK(json_string("ı١😀") == "\"ı١😀\"");
    // Broken bytes, an overlong slash, half a surrogate pair and a cut sequence.
    CHECK(json_string("\xff") == "\"\xEF\xBF\xBD\"");
    for (const char* bad : {"\xC0\xAF", "\xED\xA0\x80", "\xE2\x82", "\xF5\x80\x80\x80"})
        CHECK(json_string(bad).find("\xEF\xBF\xBD") == 1);
}

// Output captured from the real tools.
static void more_consoles() {
    auto r = console("--- FAIL: TestMinute (0.00s)\n    x_test.go:3: minute 30\n--- FAIL: TestSub (0.00s)\n"
                     "    --- FAIL: TestSub/one_case (0.00s)\n        x_test.go:4: bad\nFAIL\nFAIL\tex/a\t0.004s\n"
                     "--- FAIL: TestMinute (0.00s)\nFAIL\nFAIL\tex/b\t0.004s\nFAIL\tex/c [build failed]\nok  \tex/d\t0.1s\n");
    CHECK(r.named && r.failures.size() == 4 && r.failures["ex/a TestMinute"] == "x_test.go:3: minute 30");
    CHECK(r.failures.count("ex/a TestSub/one_case") && r.failures.count("ex/b TestMinute") && r.failures.count("ex/c"));
    r = console("{\"Time\":\"t\",\"Action\":\"output\",\"Package\":\"ex/a\",\"Test\":\"TestM\",\"Output\":\"    x_test.go:3: minute 30\\n\"}\n"
                "{\"Time\":\"t\",\"Action\":\"fail\",\"Package\":\"ex/a\",\"Test\":\"TestM\",\"Elapsed\":0}\n"
                "{\"Time\":\"t\",\"Action\":\"fail\",\"Package\":\"ex/a\",\"Elapsed\":0}\n");
    CHECK(r.failures.size() == 1 && r.failures["ex/a TestM"] == "x_test.go:3: minute 30");

    r = console("     Running unittests src/lib.rs (target/debug/deps/app-21c9aec8219d2b70)\n\nfailures:\n\n---- t::min stdout ----\n\n"
                "thread 't::min' (3418) panicked at src/lib.rs:4:28:\nassertion `left == right` failed\n  left: 30\n right: 0\n"
                "note: run with\n\n\nfailures:\n    t::min\n\ntest result: FAILED. 1 passed; 1 failed\n"
                "     Running tests/it.rs (target/debug/deps/it-7f1f1fca589d53d0)\ntest result: ok. 1 passed\n");
    CHECK(r.failures.size() == 1 && r.failures["app t::min"] == "assertion `left == right` failed left: 30 right: 0");

    r = console("There was 1 error:\n\n1) ATest::testErr\nRuntimeException: boom\n\n--\n\nThere was 1 failure:\n\n1) ATest::testPrice\n"
                "Failed asserting that two strings are identical.\n--- Expected\n+++ Actual\n@@ @@\n-'1.5'\n+'1,5'\n\n"
                "There was 1 risky test:\n\n1) ATest::testRisky\nx\n\nTests: 3, Assertions: 2, Errors: 1, Failures: 1, Risky: 1.\n");
    CHECK(r.failures.size() == 2 && r.failures.count("ATest::testErr"));
    CHECK(r.failures["ATest::testPrice"] == "Failed asserting that two strings are identical. -'1.5' +'1,5'");
    r = console("Report\n ✘ Day\n   │\n   │ Failed asserting x.\n\nTests: 1, Assertions: 1, Failures: 1.\n");
    CHECK(r.failures.size() == 1 && r.failures["Report: Day"] == "Failed asserting x.");
    r = console("   FAILED  Tests\\ATest > epoch minute        \n  Failed asserting x.\n  -'00'\n\n  Tests:    1 failed, 1 passed (2 assertions)\n");
    CHECK(r.failures.size() == 1 && r.failures["Tests\\ATest > epoch minute"] == "Failed asserting x. -'00'");
    CHECK(console("OK (6 tests, 6 assertions)\n").named);

    r = console("  1) Failure:\nATest#test_min [t.rb:3]:\nExpected: 0\n  Actual: 30\n\n  2) Error:\nATest#test_err:\nRuntimeError: boom\n\n"
                "3 runs, 2 assertions, 1 failures, 1 errors, 0 skips\n");
    CHECK(r.failures.size() == 2 && r.failures["ATest#test_min"] == "Expected: 0 Actual: 30" && r.failures.count("ATest#test_err"));
    r = console("Failure: test_min(ATest)\nt.rb:3:in `test_min'\n<0> expected but was\n<30>\n\n=====\n3 tests, 2 assertions, 1 failures, 0 errors\n");
    CHECK(r.failures.size() == 1 && r.failures["test_min(ATest)"] == "<0> expected but was <30>");
    r = console("  1) Report has zero\n     Failure/Error: x\n\n       expected: 0\n            got: 30\n\n     # ./a_spec.rb:2\n\n"
                "2 examples, 1 failure\n\nrspec ./a_spec.rb:2 # Report has zero\n");
    CHECK(r.failures.size() == 1 && r.failures["Report has zero"] == "expected: 0 got: 30");

    CHECK(reused_results("ok  \tex/a\t(cached)\n") && !reused_results("ok  \tex/a\t0.1s\n"));
    CHECK(reused_results("> Task :app:test UP-TO-DATE\n") && reused_results("> Task :integrationTest FROM-CACHE\n"));
    CHECK(!reused_results("> Task :compileTestJava UP-TO-DATE\n> Task :testClasses UP-TO-DATE\n> Task :test\n"));
}

// Also captured from the real tools.
static void consoles_1_1() {
    auto r = console("Test Case 'ReportTests.testClean' passed (0.001 seconds)\n"
                     "/a/A.swift:3: error: ReportTests.testMinute : XCTAssertEqual failed: (\"30\") is not equal to (\"0\") - why\n"
                     "Test Case 'ReportTests.testMinute' failed (0.002 seconds)\n"
                     "Test Case 'ReportTests.testSkip' skipped (0.0 seconds)\n"
                     "\t Executed 3 tests, with 1 test skipped and 1 failure (0 unexpected) in 0.003 (0.003) seconds\n"
                     "\xE2\x9E\x9C Test off() skipped: \"later\"\n"
                     "\xE2\x9C\x98 Test many(_:) recorded an issue with 1 argument s \xE2\x86\x92 0 at B.swift:6:50: Expectation failed: f(s) == 0\n"
                     "\xE2\x9C\x98 Test \"a (b)\" recorded an issue at B.swift:5:40: Expectation failed: x == 0\n"
                     "\xE2\x9C\x98 Test run with 4 tests in 1 suite failed after 0.002 seconds with 2 issues.\n");
    CHECK(r.failures.size() == 3 && r.ran == 5);
    CHECK(r.failures["ReportTests.testMinute"] == "XCTAssertEqual failed: (\"30\") is not equal to (\"0\") - why");
    CHECK(r.failures.count("B.swift: many(_:) with s → 0") && r.failures["B.swift: \"a (b)\""] == "Expectation failed: x == 0");
    r = console("[1/2] Testing Rep.ReportTests/testClean\n[2/2] Testing Rep.ReportTests/testMinute\n");
    CHECK(r.named && r.failures.empty() && r.ran == 2);

    r = console("+0 -1: test/a_test.dart: epoch minute [E]\n  Expected: <0>\n    Actual: <30>\n  \n+2 ~1 -1: Some tests failed.\n\n"
                "Failing tests:\n  test/a_test.dart: epoch minute\n");
    CHECK(r.failures.size() == 1 && r.failures["test/a_test.dart: epoch minute"] == "Expected: <0> Actual: <30>" && r.ran == 3);
    r = console("00:00 +0: a\r00:01 +0 -1: a [E]\n  Expected: x\n00:01 +1 -1: Some tests failed.\n");
    CHECK(r.failures.size() == 1 && r.failures.count("a") && r.ran == 2);
    CHECK(console("+3 ~1: 1 skipped test.\n+3 ~1: All other tests passed!\n").ran == 3);
    r = console("::group::❌ test/a_test.dart: epoch minute (failed)\nExpected: <0>\n  Actual: <30>\n\n::endgroup::\n"
                "::error::2 tests passed, 1 failed, 1 skipped.\n");
    CHECK(r.failures.size() == 1 && r.failures.count("test/a_test.dart: epoch minute") && r.ran == 3);

    const char* r_lang = "\xE2\x9C\x96 | 4    1   2 | a\n── Failure ('test-a.R:2:92'): epoch minute ─────\nx (`actual`) not equal to y.\n\n"
                         "`actual`:   \"30\"\n── 2. Error ('test-a.R:7:20'): err ──\nError in f(): boom\n\n[ FAIL 2 | WARN 0 | SKIP 1 | PASS 2 ]\n"
                         "Error: Test failures\n[ FAIL 2 | WARN 0 | SKIP 1 | PASS 2 ]\n";
    r = console(r_lang);
    CHECK(r.failures.size() == 2 && r.failures["test-a.R: err"] == "Error in f(): boom" && r.ran == -1 && r.skipped == 1);
    CHECK(r.failures["test-a.R: epoch minute"] == "x (`actual`) not equal to y. `actual`: \"30\"");
    Baseline base;
    base.named = true;
    base.skipped = 1;
    CHECK(missing_tests(base, r).empty());
    r.skipped = 3;
    CHECK(missing_tests(base, r) == "2 tests were skipped only here");

    const std::string failures = "  1) test epoch minute (RepTest)\n     test/a_test.exs:3\n     Assertion with == failed\n     left:  30\n\n"
                                 "  2) Other: failure on setup_all callback, all tests have been invalidated\n     ** (RuntimeError) x\n\n";
    r = console((failures + "2 doctests, 4 tests, 1 failure, 1 excluded, 1 skipped, 1 invalid\n").c_str());
    CHECK(r.failures.size() == 2 && r.failures["RepTest test epoch minute"] == "Assertion with == failed left: 30" && r.ran == 3);
    r = console((failures + "Result: 1/3 passed, 1 skipped\nFailed: 2 tests\n").c_str());
    CHECK(r.failures.size() == 2 && r.failures.count("Other setup_all") && r.ran == 3);
    CHECK(console("Result: 455 passed (70 tests, 385 properties), 2 excluded\n").ran == 455);

    r = console("1 success / 1 failure / 1 error / 1 pending : 0,003 seconds\n\nPending → spec/a.lua @ 7\nreport later\n\n"
                "Failure → spec/a.lua @ 3\nreport price\nspec/a.lua:3: Expected objects to be equal.\n\nError -> spec/a.lua @ 5\nreport errs\nboom\n");
    CHECK(r.failures.size() == 2 && r.failures["spec/a.lua: report errs"] == "boom" && r.ran == 3);
    r = console("Tests with errors:\n------------------\n1) T.testErr\nu.lua:7: boom\nstack traceback:\n\tu.lua:7: in x\n\nFailed tests:\n"
                "-------------\n1) T.testPrice\nu.lua:5: expected: \"1.5\"\nactual: \"1,5\"\nstack traceback:\n\n"
                "Ran 4 tests in 0,001 seconds, 2 successes, 1 failure, 1 error, 1 skipped\n");
    CHECK(r.failures.size() == 2 && r.failures["T.testPrice"] == "u.lua:5: expected: \"1.5\" actual: \"1,5\"" && r.ran == 4);
    r = console("1..3\nok     1\tT.testClean\nnot ok 2\tT.testPrice\nok 3\t# SKIP no\n");
    CHECK(r.failures.size() == 1 && r.failures.count("T.testPrice") && r.ran == 2);
    CHECK(!console("not ok 2 of them\n").named);

    const std::string perl = "\n#   Failed test 'month name'\n#   at t/a.t line 3.\n#          got: 'Ocak'\n#     expected: 'January'\n\n"
                             "#   Failed test at t/a.t line 6.\n#          got: '30'\n    #   Failed test 'deep'\n    #   at t/a.t line 7.\n"
                             "    # Looks like you failed 1 test of 2.\n\n#   Failed test 'inner'\n#   at t/a.t line 7.\n";
    const std::string end = "t/a.t (Wstat: 768 (exited 3) Tests: 7 Failed: 3)\nt/d.t (Wstat: 512 (exited 2) Tests: 1 Failed: 0)\nFiles=2, Tests=8,  0 wallclock secs\n";
    r = console((perl + end).c_str());
    CHECK(r.failures.size() == 4 && r.failures["t/a.t: month name"] == "got: 'Ocak' expected: 'January'" && r.ran == 8);
    CHECK(r.failures.count("t/a.t: line 6") && r.failures.count("t/a.t: deep") && r.failures.count("t/d.t"));
    r = console((perl + "not ok 1 - month name\nnot ok 2 - inner\nok 3 # skip no\n" + end).c_str());
    CHECK(r.failures.size() == 4 && !r.failures.count("inner") && r.ran == 7);

    CHECK(reused_results("[info] passed: total 2, failed 0, errors 0, passed 2, cached 2\n"));
    CHECK(!reused_results("[info] passed: total 2, failed 0, errors 0, passed 2, cached 0\n"));
}

// Failures without a name of their own must not disappear behind known ones.
static void totals() {
    auto bad = [](const char* text) { return console(text).failed; };
    CHECK(bad("FAILED (failures=1, errors=2, skipped=4)\nRan 9 tests in 0.1s\n") == 3);
    CHECK(bad("Test Suites: 1 failed, 1 total\nTests:       3 failed, 1 passed, 4 total\n") == 3);
    CHECK(bad("ℹ tests 5\nℹ pass 3\nℹ fail 2\n") == 2);
    CHECK(bad("50% tests passed, 1 tests failed out of 2\n") == 1);
    CHECK(bad("[==========] Running\n[  FAILED  ] 2 tests, listed below:\n[  ERROR   ] 1 error, listed below:\n") == 3);
    CHECK(bad("5 runs, 5 assertions, 2 failures, 1 errors, 1 skips\n") == 3);
    CHECK(bad("Tests: 6, Assertions: 9, Errors: 1, Failures: 2.\n") == 3);
    CHECK(bad("test result: FAILED. 4 passed; 2 failed; 1 ignored\n") == 2);
    CHECK(bad("Result: 1/3 passed, 1 skipped\n") == 2 && bad("2 doctests, 4 tests, 1 failure, 1 excluded\n") == 1);

    Baseline base;
    base.failures["t/a.t: value"] = "";
    base.failed = 1;
    base.exit_codes[0] = base.exit_codes[1] = 1;
    TestResults run;
    run.named = true;
    run.failures = base.failures;
    run.failed = 1;
    CHECK(new_failures(base, run, 1).empty());
    run.failed = 2;
    CHECK(new_failures(base, run, 1).count("(more failed tests than at home)"));
    base.flaky.insert("shaky");  // that one may be the second
    CHECK(new_failures(base, run, 1).empty());

    CHECK(last_lines("a\nb\nc\n\n", 2) == "b\nc" && last_lines("a", 3) == "a" && last_lines("", 3).empty());
}

// From the second field test.
static void consoles_1_2() {
    const char* gtest = "[ RUN      ] spec/a.lua:5: outer test err\nspec/a.lua:5: boom\n[  ERROR   ] spec/a.lua:5: outer test err (0.46 ms)\n"
                        "[==========] 3 tests from 1 test file ran. (3,81 ms total)\n[ SKIPPED  ] 1 test, listed below:\n"
                        "[ SKIPPED  ] spec/a.lua:7: later\n[  ERROR   ] 2 errors, listed below:\n[  ERROR   ] spec/a.lua:5: outer test err\n"
                        "[  ERROR   ] spec/b.lua:1: suite spec/b.lua\n";
    auto r = console(gtest);
    CHECK(r.failures.size() == 2 && r.failures["spec/a.lua:5: outer test err"] == "spec/a.lua:5: boom" && r.ran == 2 && r.failed == 2);

    TestResults junit;
    CHECK(parse_junit("<testsuite><error message='no file x'/><testcase name='a'/></testsuite>", junit));
    CHECK(junit.failures.count("(outside any test) no file x") && junit.ran == 1 && junit.failed == 1);

    r = console("----- FAILED[data]: test_a.R<12--12>\n call| expect_equal(toupper(\"i\"), \"I\")\n diff| Expected 'I'\n\n"
                "Showing 1 out of 3 results: 1 fails, 2 passes (100ms)\n");
    CHECK(r.named && r.failures.size() == 1 && r.failures.count("test_a.R line 12") && r.failed == 1);
    CHECK(console("All ok, 3 results (0.1s)\n").named);
    r = console("s - 2 test functions, 0 errors, 1 failure\nFAILURE in test.upper: Error in checkEquals(x) : 1 mismatch\n");
    CHECK(r.failures.size() == 1 && r.failures.count("test.upper"));
    r = console("══ Failed ═════\n── 1. Failure ('test-b.R:1:30'): breaks abroad ───\nx\n");
    CHECK(r.named && r.failures.count("test-b.R: breaks abroad"));
    r = console("Failure ('test-p.R:15:1'): upper\nx\n\nMaximum number of failures exceeded; quitting.\n");
    CHECK(r.failures.count("test-p.R: upper"));
    r = console("* checking examples ... ERROR\n* checking tests ...\n ERROR\nRunning the tests in ‘tests/one.R’ failed.\n* DONE\n");
    CHECK(r.failures.size() == 2 && r.failures.count("R CMD check: examples") && r.failures.count("R CMD check: tests/one.R"));

    r = console("  1) test name\nin two lines (EprobeTest)\n     test/e_test.exs:7\n     Failed with generated values:\n\n     left: 1\n"
                "     stacktrace:\n       x\n\n1 property, 2 tests, 1 failure\n");
    CHECK(r.failures.size() == 1 && r.failures["EprobeTest test name in two lines"] == "Failed with generated values: left: 1");

    // sbt 2 answering from its cache, and a test that ScalaTest cancelled.
    r = console("[info] Passed: Total 0, Failed 0, Errors 0, Passed 0\n");
    CHECK(r.named && r.ran == 0);
    TestResults aborted;
    CHECK(parse_junit("<testsuite><testcase classname='A' name='(It is not a test it is a sbt.testing.SuiteSelector)'>"
                      "<error message='[7mboom[0m'/></testcase></testsuite>", aborted));
    CHECK(aborted.failures.size() == 1 && aborted.failures["A.(the suite itself)"] == "boom");

    // Swift under --parallel only says that the process ended.
    r = console("Test Case 'XTests.testCrash' started at 2026-12-23\nXTests.swift:9: Fatal error\nerror: Exited with unexpected signal code 4\n");
    CHECK(r.failures.size() == 1 && r.failures.count("XTests.testCrash"));
    r = console("[1/1] Testing Rep.XTests/testCrash\nerror: Process '/b/Rep-test-runner Rep.XTests/testCrash' exited with unexpected signal code 4\n");
    CHECK(r.failures.size() == 1 && r.failures.count("XTests.testCrash"));
    r = console("✘ Test value() recorded an issue at N.swift:3:1: a\n✘ Test value() failed after 0.001 seconds with 1 issue.\n"
                "✘ Test value() recorded an issue at N.swift:9:1: a\n✘ Test value() failed after 0.001 seconds with 1 issue.\n"
                "✘ Suite A failed after 0.002 seconds with 1 issue.\n✘ Test run with 2 tests in 2 suites failed after 0.002 seconds with 2 issues.\n");
    CHECK(r.failures.size() == 1 && r.failed == 2);
    r = console("[pkg_a]: 00:01 +0 -1: test/a_test.dart: one [E]\n[pkg_a]:   Expected: x\n[pkg_a]: 00:01 +1 -1: Some tests failed.\n");
    CHECK(r.failures.size() == 1 && r.failures.count("pkg_a: test/a_test.dart: one") && r.ran == 2);

    // prove -j mixes the messages of two files.
    r = console("    #   Failed test 'in A'\n    #   at t/a.t line 2.\n#   Failed test 'in B'\n#   at t/b.t line 2.\n"
                "#   Failed test 'outer'\n#   at t/a.t line 3.\nt/a.t (Wstat: 256 (exited 1) Tests: 1 Failed: 1)\n  Failed test:  1\n"
                "t/b.t (Wstat: 256 (exited 1) Tests: 1 Failed: 1)\n  Failed test:  1\nFiles=2, Tests=2,  0 wallclock secs\n");
    CHECK(r.failures.size() == 2 && r.failures.count("t/a.t: in A") && r.failures.count("t/b.t: in B") && r.failed == 2);
    r = console("#   Failed test 'first line\n# second line'\n#   at t/b.t line 1.\nWide character in print at x line 125.\n#          got: 'é'\n"
                "t/b.t (Wstat: 256 (exited 1) Tests: 1 Failed: 1)\n  Failed test:  1\nFiles=1, Tests=1,  0 wallclock secs\n");
    CHECK(r.failures.size() == 1 && r.failures["t/b.t: first line second line"] == "got: 'é'");
    r = console("t/b.t (Wstat: 0 Tests: 4 Failed: 1)\n  Failed test:  4\n  Parse errors: Bad plan.\n"
                "t/c.t (Wstat: 0 Tests: 2 Failed: 0)\n  Parse errors: Bad plan.\nFiles=2, Tests=6,  0 wallclock secs\n");
    CHECK(r.failures.size() == 3 && r.failures.count("t/b.t: test 4") && r.failures["t/b.t"] == "bad plan" &&
          r.failures["t/c.t"] == "bad plan" && r.failed == 3);
}

// From the third field test.
static void consoles_2_1() {
    const std::string known = "#   Failed test 'known'\n#   at t/a.t line 2.\n", end = "Files=1, Tests=2,  0 wallclock secs\n";
    const auto home = console((known + "t/a.t (Wstat: 256 (exited 1) Tests: 2 Failed: 1)\n  Failed test:  1\n  Non-zero exit status: 1\n" + end).c_str());
    CHECK(home.failures.size() == 1 && home.failed == 1);
    // The same failure, and then the file dies.
    auto r = console((known + "t/a.t (Wstat: 65280 (exited 255) Tests: 2 Failed: 1)\n  Failed test:  1\n  Non-zero exit status: 255\n"
                      "  Parse errors: No plan found in TAP output\n" + end).c_str());
    CHECK(r.failures.size() == 2 && r.failures["t/a.t"] == "died with wait status 65280" && r.failed == 2);
    r = console((known + "t/a.t (Wstat: 65280 (exited 255) Tests: 2 Failed: 1)\n  Failed test:  1\n  Non-zero exit status: 255\n" + end).c_str());
    CHECK(r.failures.count("t/a.t") && r.failed == 2);

    // A TODO test that passes is no failure, but prove lists its file.
    r = console(("All tests successful.\nt/a.t (Wstat: 0 Tests: 2 Failed: 0)\n  TODO passed:   1\n" + end + "Result: PASS\n").c_str());
    CHECK(r.named && r.failures.empty() && r.failed == 0);
    r = console(("t/a.t (Wstat: 65280 (exited 255) Tests: 2 Failed: 0)\n  TODO passed:   1\n  Non-zero exit status: 255\n"
                 "  Parse errors: No plan found in TAP output\n" + end).c_str());
    CHECK(r.failures.size() == 1 && r.failures.count("t/a.t") && r.failed == 1);

    r = console(("t/b c.t (Wstat: 65280 (exited 255) Tests: 1 Failed: 0)\n  Non-zero exit status: 255\n" + end).c_str());
    CHECK(r.failures.size() == 1 && r.failures.count("t/b c.t") && r.failed == 1);

    // It ran all its tests, one failed, and then something else went wrong.
    for (const char* status : {"1792 (exited 7)", "139 (Signal: SEGV, dumped core)", "65280 (exited 255)"})
        CHECK(console(("#   Failed test 'a'\n#   at t/a.t line 3.\nt/a.t (Wstat: " + std::string(status) + " Tests: 2 Failed: 1)\n  Failed test:  1\n" + end).c_str()).failures.count("t/a.t"));
    for (const char* counts : {"256 (exited 1) Tests: 2 Failed: 1", "512 (exited 2) Tests: 2 Failed: 2", "256 (exited 1) Tests: 2 Failed: 2"})
        CHECK(!console(("#   Failed test 'a'\n#   at t/a.t line 3.\nt/a.t (Wstat: " + std::string(counts) + ")\n  Failed tests:  1-2\n" + end).c_str()).failures.count("t/a.t"));

    // Two tests of one name. The first fails here and the second at home.
    const auto twice = [&](const std::string& number) {
        return console(("#   Failed test 'value is right'\n#   at t/a.t line 3.\nt/a.t (Wstat: 256 (exited 1) Tests: 2 Failed: 1)\n"
                        "  Failed test:  " + number + "\n  Non-zero exit status: 1\n" + end).c_str());
    };
    Baseline base;
    base.failures = twice("2").failures;
    base.failed = 1;
    base.numbers = twice("2").numbers;
    base.failed_by = twice("2").failed_by;
    base.exit_codes[0] = base.exit_codes[1] = 1;
    CHECK(new_failures(base, twice("2"), 1).empty());
    const auto other = new_failures(base, twice("1"), 1);
    CHECK(other.size() == 1 && other.count("t/a.t: test 1"));

    // sbt without its XML: a skipped test did not run, and a suite with an error has a total too.
    r = console("[info] Passed: Total 2, Failed 0, Errors 0, Passed 1, Skipped 1\n");
    CHECK(r.named && r.ran == 1 && r.failed == 0);
    r = console("[error] Error: Total 8, Failed 4, Errors 2, Passed 2, Ignored 4\n");
    CHECK(r.named && r.ran == 8 && r.failed == 6);
    // Some frameworks bring a total of their own, and sbt then only lists the suites.
    r = console("[info] Tests: 9, Passed: 3, Failed: 6\n[error] Failed tests:\n[error] \tp.BTests\n[error] Error during tests:\n[error] \tp.ATests\n"
                "[error] (Test / test) sbt.TestsFailedException: Tests unsuccessful\n");
    CHECK(r.named && r.ran == 9 && r.failed == 6 && r.failures.size() == 2 && r.failures.count("p.BTests") && r.failures.count("p.ATests"));
    r = console("2 tests passed. 5 tests failed. 2 tests ignored.\n[error] Failed tests:\n[error] \tp.ASpec\n");
    CHECK(r.named && r.ran == 7 && r.failed == 5 && r.failures.count("p.ASpec"));
    r = console("[info] Tests: succeeded 1, failed 0, canceled 1, ignored 0, pending 0\n[info] All tests passed.\n");
    CHECK(r.named && r.ran == 1 && r.failed == 0 && r.failures.empty());
    TestResults wrapped;
    CHECK(parse_junit("<testsuite><testcase classname='A' name='a'><error message='sbt.internal.worker1.PersistedException: "
                      "java.lang.Exception: no'/></testcase></testsuite>", wrapped));
    CHECK(wrapped.failures["A.a"] == "java.lang.Exception: no");
    TestResults crashed;  // uTest leaves the name of a suite that could not start empty
    CHECK(parse_junit("<testsuite><testcase classname='p.Crash' name=''><error message='no'/></testcase>"
                      "<testcase classname='p.A' name='a'/></testsuite>", crashed));
    CHECK(crashed.failures.size() == 1 && crashed.failures.count("p.Crash.(the suite itself)") && crashed.ran == 1);

    r = console("----- FAILED[data]: test_a.R<2--2>\n call| f()\n diff| got 'x'\n----- FAILED[data]: test_a.R<3--3>\n call| g()\n diff| got '30'\n"
                "Erreur : 2 out of 3 tests failed\nExécution arrêtée\n");
    CHECK(r.failures["test_a.R line 2"] == "call| f() diff| got 'x'" && r.failures["test_a.R line 3"] == "call| g() diff| got '30'" && r.failed == 2);
    // What R CMD check names is the file with that test in it.
    r = console("* checking tests ...\n ERROR\nRunning the tests in ‘tests/tinytest.R’ failed.\n----- FAILED[data]: test_a.R<2--2>\n call| f()\n"
                "Running the tests in ‘tests/one.R’ failed.\nstop\n* DONE\n");
    CHECK(r.failures.size() == 2 && r.failures.count("test_a.R line 2") && r.failures.count("R CMD check: tests/one.R"));
}

static void text() {
    CHECK(one_line("a\n\tb\x1b[31mc\x07") == "a bc");
    CHECK(one_line("١٢٣٤", 3) == "١...");
}

static void comparing() {
    Baseline base;
    base.failures["old"] = "";
    base.flaky.insert("shaky");
    TestResults run;
    run.failures = {{"old", ""}, {"shaky", ""}, {"new", "d"}};
    auto found = new_failures(base, run, 1);
    CHECK(found.size() == 1 && found.count("new"));
    CHECK(new_failures(Baseline{}, TestResults{}, 7).count("(the command itself)"));
    CHECK(new_failures(Baseline{}, TestResults{}, 0).empty());
    // A build that breaks only there must not hide behind a test that always fails.
    CHECK(new_failures(base, TestResults{}, 1).count("(the command itself)"));
    CHECK(cause_of(true, false) == "language" && cause_of(false, true) == "time zone");
}

static void languages() {
    auto detect = [](std::vector<std::string> c) { return detect_language(c, "/nonexistent"); };
    {
        const TempDir tmp;  // a folder can be called like a tool
        const std::string go = (tmp.path() / "go").string(), java = (tmp.path() / "java").string();
        std::filesystem::create_directory(go);
        std::filesystem::create_directory(java);
        CHECK(caching_problem({"pytest", go}).empty() && detect({"pytest", java}) == Language::python);
    }
    CHECK(!caching_problem({"/usr/local/go/bin/go", "test"}).empty());
    CHECK(zone_exists("Asia/Kathmandu") && !zone_exists("Asia") && !zone_exists("Asia/Nowhere"));
    CHECK(detect({"/usr/bin/python3.12", "t.py"}) == Language::python && detect({"php8.3", "t.php"}) == Language::php);
    CHECK(detect({"./mvnw", "test"}) == Language::java);
    CHECK(detect({"sh", "-c", "cd app && npm test"}) == Language::javascript);
    CHECK(detect({".venv/bin/python", "-m", "pytest"}) == Language::python);
    CHECK(detect({"ctest"}) == Language::cpp);
    CHECK(detect({"dotnet", "test"}) == Language::csharp);
    CHECK(detect({"go", "test"}) == Language::go);
    CHECK(detect({"cargo", "test"}) == Language::rust);
    CHECK(detect({"vendor/bin/phpunit"}) == Language::php);
    CHECK(detect({"bundle", "exec", "rspec"}) == Language::ruby);
    CHECK(detect({"swift", "test"}) == Language::swift && detect({"flutter", "test"}) == Language::dart);
    CHECK(detect({"sbt", "test"}) == Language::scala && detect({"R", "CMD", "check", "x"}) == Language::r);
    CHECK(detect({"mix", "test"}) == Language::elixir && detect({"lua5.4", "t.lua"}) == Language::lua);
    CHECK(detect({"prove", "-l"}) == Language::perl && detect({"pytest", "tests/perl"}) == Language::python);
    CHECK(detect({"make", "check"}) == Language::other);
    CHECK(detect({"./mill", "foo.test"}) == Language::scala && !caching_problem({"./mill", "foo.testCached"}).empty());
    CHECK(!follows(Language::swift, "/nonexistent").language && !follows(Language::elixir, "/nonexistent").language);
    CHECK(!container_problem({"xcodebuild", "test"}).empty() && !caching_problem({"mix", "test", "--stale"}).empty());
    CHECK(sbt_problem({"sbt", "test"}, "/nonexistent").empty() && !sbt_problem({"sbtn", "test"}, "/nonexistent").empty());
    CHECK(!container_problem({"docker", "compose", "run", "app"}).empty());
    CHECK(!container_problem({"sh", "-c", "cd app && podman run x"}).empty());
    CHECK(container_problem({"pytest", "tests/docker", "docker"}).empty());
    for (const std::vector<std::string>& hidden : std::vector<std::vector<std::string>>{
             {"sudo", "docker", "run", "x"}, {"env", "-i", "A=1", "docker", "run", "x"}, {"sh", "-c", "A=1 docker compose run app"},
             {"sh", "-c", "set -e\ncd app\ndocker run x"}, {"sh", "-c", "(docker run x)"}, {"sh", "-c", "if true; then podman run x; fi"},
             {"timeout", "60", "docker", "run", "x"}, {"env", "-u", "A", "docker", "run", "x"}, {"sh", "-c", "nice -n 5 podman run x"}, {"sudo", "-u", "a", "docker", "run", "x"}})
        CHECK(!container_problem(hidden).empty());
    CHECK(container_problem({"sh", "-c", "echo docker && A=docker npm test"}).empty() && container_problem({"env", "A=1", "npm", "test", "docker"}).empty());
    // The name of a test can be that of a tool.
    CHECK(caching_problem({"cargo", "test", "go"}).empty() && detect({"cargo", "test", "go"}) == Language::rust);
    CHECK(detect({"python3", "-m", "pytest", "-k", "java"}) == Language::python && detect({"npm", "test", "--", "java"}) == Language::javascript);
    CHECK(detect({"go", "test", "-run", "java"}) == Language::go && detect({"sh", "-c", "cd java && go test ./..."}) == Language::go);
    CHECK(!caching_problem({"sh", "-c", "cd x && go -C y test"}).empty() && detect({"env", "A=1", "mvn", "test"}) == Language::java);
    CHECK(!follows(Language::go, "/nonexistent").language && follows(Language::java, "/nonexistent").language);
    CHECK(!follows(Language::rust, "/nonexistent").zone);
    CHECK(!follows(Language::dart, "/nonexistent", {"sh", "-c", "cd a && flutter test"}).language);
    CHECK(!caching_problem({"./gradlew", "test"}).empty());
    CHECK(caching_problem({"./gradlew", "test", "--rerun-tasks"}).empty());
    CHECK(!caching_problem({"go", "test", "./..."}).empty());
    CHECK(caching_problem({"npm", "test"}).empty());
}

static void processes() {
    using namespace std::chrono_literals;
    setenv("RSE_KEEP", "old", 1);
    auto r = run_process({"sh", "-c", "echo $RSE_KEEP-$RSE_NEW-${HOME-none}; exit 3"},
                         {{"RSE_KEEP", "x"}, {"RSE_NEW", "y"}, {"HOME", std::nullopt}}, 10s);
    CHECK(r.exit_code == 3 && r.output == "x-y-none\n");
    CHECK(env_or_empty("RSE_KEEP") == "old");
    CHECK(!run_process({"no-such-program-here"}, {}, 1s).started);

    r = run_process({"sleep", "30"}, {}, 200ms);
    CHECK(r.timed_out && r.elapsed < 10s);
    // A daemon that keeps the pipe open must not hold us up.
    r = run_process({"sh", "-c", "sleep 8 & echo done"}, {}, 20s);
    CHECK(r.exit_code == 0 && r.output == "done\n" && r.elapsed < 5s);
    r = run_process({"sh", "-c", "head -c 3000000 /dev/zero"}, {}, 20s);
    CHECK(r.output.size() == 3000000);
    CHECK(!r.cut);
    r = run_process({"sh", "-c", "echo first; head -c 300000000 /dev/zero; echo last"}, {}, 120s);
    CHECK(r.cut && r.exit_code == 0 && r.output.size() < 270000000 && r.output.rfind("first\n", 0) == 0 && r.output.substr(r.output.size() - 5) == "last\n");

    std::filesystem::path kept;
    {
        TempDir t;
        kept = t.path();
        CHECK(std::filesystem::exists(kept));
    }
    CHECK(!std::filesystem::exists(kept));
}

void copies() {
    namespace fs = std::filesystem;
    const TempDir tmp;
    const fs::path from = tmp.path() / "from", to = tmp.path() / "to";
    fs::create_directories(from / "bin");
    std::ofstream(from / "bin/run") << "text";
    fs::permissions(from / "bin/run", fs::perms(0750));
    const auto old = fs::file_time_type::clock::now() - std::chrono::hours(1000);
    fs::last_write_time(from / "bin/run", old);
    fs::last_write_time(from / "bin", old);
    const auto written = fs::last_write_time(from / "bin/run"), folder = fs::last_write_time(from / "bin");
    fs::create_hard_link(from / "bin/run", from / "same");
    fs::create_symlink("nowhere", from / "link");
    CHECK(mkfifo((from / "pipe").c_str(), 0600) == 0);
    copy_tree(from, to);
    CHECK(fs::last_write_time(to / "bin/run") == written && fs::last_write_time(to / "bin") == folder);
    CHECK(fs::status(to / "bin/run").permissions() == fs::perms(0750));
    CHECK(fs::file_size(to / "bin/run") == 4 && fs::equivalent(to / "same", to / "bin/run"));
    CHECK(fs::read_symlink(to / "link") == "nowhere" && !fs::exists(to / "pipe"));

    CHECK(file_mentioning(to, {from.string()}).empty());
    std::ofstream(to / "bin/cache") << std::string("a\0", 2) << from.string() << "/x";
    CHECK(file_mentioning(to, {from.string()}) == "bin/cache");
    std::ofstream(to / "bin/cache") << from.string() << "-2 " << from.string() << "2";  // other folders
    CHECK(file_mentioning(to, {from.string()}).empty());

    // A copy that has to do without the original path.
    auto write = [&](const fs::path& file, const std::string& text) {
        fs::create_directories((to / file).parent_path());
        std::ofstream(to / file, std::ios::binary) << text;
    };
    auto text_of = [&](const fs::path& file) {
        std::ifstream in(to / file, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    const std::string here = from.string();
    write("v/pyvenv.cfg", "home = /usr/bin\n");
    write("v/bin/tool", "#!" + here + "/v/bin/python\n" + here + "-2");
    fs::permissions(to / "v/bin/tool", fs::perms(0555));
    fs::create_symlink(here + "/v/bin/tool", to / "v/bin/link");
    write("Cargo.toml", "");
    write("target/CACHEDIR.TAG", "");
    write("target/debug/x", std::string("\0", 1) + here);
    for (const char* report : {".coverage", "coverage.xml", ".nyc_output/a.json", ".eslintcache", "coverage/clover.xml", "TestResults/a.trx"})
        write(report, here);
    write("node_modules/a/binding.gyp", "");
    write("node_modules/a/build/Makefile", here);
    write("sub/pom.xml", "");
    write("sub/target/classes/x", "nothing in here");
    write("sub/target/maven-status/x", here);
    std::vector<std::string> left_out;
    CHECK(detach(to, {here}, left_out).empty());
    CHECK(left_out == std::vector<std::string>{"target"} && !fs::exists(to / "target") && fs::exists(to / "sub/target/classes/x"));
    CHECK(text_of("v/bin/tool") == "#!" + to.string() + "/v/bin/python\n" + here + "-2");
    CHECK(fs::status(to / "v/bin/tool").permissions() == fs::perms(0555));
    CHECK(fs::read_symlink(to / "v/bin/link") == to / "v/bin/tool" && fs::read_symlink(to / "link") == "nowhere");
    // Programs, and files the user may have written, are left alone. So is a target folder without Cargo.toml.
    write("v/lib/x.so", std::string("\0", 1) + here);
    CHECK(detach(to, {here}, left_out) == "v/lib/x.so");
    fs::remove(to / "v/lib/x.so");
    write("src/coverage/paths.js", here);
    CHECK(detach(to, {here}, left_out) == "src/coverage/paths.js");
    fs::remove_all(to / "src");
    write("other/target/CACHEDIR.TAG", here);
    CHECK(detach(to, {here}, left_out) == "other/target/CACHEDIR.TAG" && text_of("other/target/CACHEDIR.TAG") == here);
    fs::remove_all(to / "other");
    write("v/bin/app", "GET /app");
    CHECK(detach(to, {"/app"}, left_out) == "v/bin/app" && text_of("v/bin/app") == "GET /app");

    fs::remove(to / "v/bin/app");
    write("sub/b/CMakeCache.txt", here);
    CHECK(detach(to, {here}, left_out) == "sub/b/CMakeCache.txt");
    CHECK(detach(to, {here}, left_out, true).empty() && left_out.back() == "sub/b" && !fs::exists(to / "sub/b"));
    fs::create_directories(tmp.path() / "home/p");
    fs::create_directory(tmp.path() / "home/.git");  // settings kept in git
    const std::string home = env_or_empty("HOME");
    setenv("HOME", (tmp.path().string() + "/home/").c_str(), 1);
    CHECK(project_root(tmp.path() / "home/p") == tmp.path() / "home/p");
    home.empty() ? unsetenv("HOME") : setenv("HOME", home.c_str(), 1);

    fs::create_directory(from / ".git");
    CHECK(project_root(from / "bin") == from && project_root(to / "bin") == to / "bin");
}

void summary() {
    CHECK(markdown_text("a|b <i>\n") == "a&#124;b &#60;i&#62; ");
    Baseline base;
    base.usable = base.named = true;
    CountryReport r;
    r.country = *find_country("TR");
    CHECK(markdown_report(Language::python, base, {r}).find("no differences") != std::string::npos);
    r.outcome = Outcome::not_applied;
    r.reason = "why";
    const std::string text = markdown_report(Language::python, base, {r});
    CHECK(text.find("1 of 1 not fully checked") != std::string::npos && text.find("passed") == std::string::npos);
    r.outcome = Outcome::differs;
    r.differences = {{"a", "", "language", true}};
    CountryReport same;
    same.country = *find_country("US");
    CHECK(markdown_report(Language::python, base, {r, same}).rfind("### rsElsewhere: no new differences, 1 of 2 with known ones only\n", 0) == 0);
    CountryReport fresh = r;
    fresh.differences.push_back({"b", "", "language"});
    CHECK(markdown_report(Language::python, base, {r, same, fresh}).rfind("### rsElsewhere: 1 of 3 differ, 1 of 3 with known ones only\n", 0) == 0);
    r.differences.clear();
    for (int i = 0; i < 30; ++i) r.differences.push_back({std::string(20000, '_'), "", "language"});
    CHECK(markdown_report(Language::python, base, std::vector<CountryReport>(9, r)).size() < 300 * 1024);
}

void dates() {
    const std::time_t now = 1798023600;  // 23 December 2026
    auto named = [&](const char* name) { return parse_days(name, now).at(0).date(); };
    CHECK(named("leap-day") == "2028-02-29" && named("month-end") == "2027-01-31");
    CHECK(named("year-end") == "2029-12-31" && named("new-year") == "2027-01-01");
    CHECK(parse_days("leap-day", 4107542400 - 86400).at(0).year == 2104);  // 2100 has none
    const auto two = parse_days("2028-12-31,,2027-05-01", now);
    CHECK(two.size() == 2 && two[0].spec() == "2028-12-31" && two[0].label() == "2028-12-31");
    for (const char* wrong : {"2027-02-29", "2027-2-01", "2027-00-01", "2038-01-01", "leap", ",", "2027-01-01@", "2027-01-01@/etc", "2027-01-01T24", "2027-01-01T-1", "2027-01-01T1", "2027-01-01T01:30"}) {
        bool refused = false;
        try {
            parse_days(wrong, now);
        } catch (const std::invalid_argument&) {
            refused = true;
        }
        CHECK(refused);
    }
    CHECK(ordinary_day({"", 2028, 2, 29}).date() == "2028-02-15" && ordinary_day({"", 2027, 1, 1}).date() == "2027-01-15");
    CHECK(Day({"no-midnight", 2027, 3, 14, "A/B"}).label() == "no midnight, 2027-03-14 in A/B");
    CHECK(Day({"clock-back", 2027, 11, 7, "A/B", 1}).label() == "clock back, 2027-11-07 1:00 in A/B");
    const Day late = parse_days("2027-06-15T23", now).at(0);
    CHECK(late.hour == 23 && late.date() == "2027-06-15" && late.spec() == "2027-06-15T23" && ordinary_day(late).hour == 23);
    CHECK(parse_days("2027-06-15T09", now).at(0).spec() == "2027-06-15T09" && parse_days("2027-06-15T12", now).at(0).spec() == "2027-06-15");
    CHECK(clock_offset({std::time(nullptr) + 7300, 0}, true) == 10800 && clock_offset({std::time(nullptr) - 7300, 0}, true) == -7200);
    CHECK(clock_offset({std::time(nullptr) + 7300, 0}, false) == 9000 && clock_offset({std::time(nullptr) - 7300, 0}, false) == -7200);

    CHECK(date_missed(Language::python, "/usr/bin/dash\n/usr/bin/python3.13\n").empty());
    CHECK(!date_missed(Language::python, "/usr/bin/dash\n").empty() && !date_missed(Language::other, "").empty());
    CHECK(!date_missed(Language::cpp, "/usr/bin/ctest\n").empty() && date_missed(Language::cpp, "/home/a/build/t\n").empty());
    CHECK(date_missed(Language::rust, "/tmp/rustdoctestAb/rust_out\n").empty() && date_missed(Language::rust, "/a/target/debug/deps/rust_x-1\n").empty());
    CHECK(!date_missed(Language::rust, "/root/.cargo/bin/rustup\n").empty());
    CHECK(date_missed(Language::swift, "/a/.build/debug/swift-logPackageTests.xctest\n").empty());
    CHECK(!date_missed(Language::swift, "/tmp/TemporaryDirectory.a/swift-log-manifest\n").empty());
    CHECK(!date_missed(Language::go, "/tmp/go-build1/x.test\n").empty() && date_missed(Language::go, "go /tmp/x.test\n").empty());
}

void odd_results() {
    // Numbers no counter can hold.
    CHECK(console("ok 1 - a\n# tests 99999999999999999999\n").named);
    CHECK(console("Ran 99999999999999999999 tests in 1s\n\nFAILED (failures=99999999999999999999, errors=99999999999999999999)\n").named);
    CHECK(console("test result: ok. 99999999999999999999 passed; 99999999999999999999 failed;\n").named);

    namespace fs = std::filesystem;
    const TempDir tmp;  // links that lead nowhere, next to a report
    const auto since = fs::file_time_type::clock::now() - std::chrono::hours(1);
    fs::create_directory(tmp.path() / "test-results");
    for (char c = 'a'; c <= 'z'; ++c) fs::create_symlink("nowhere", tmp.path() / "test-results" / (std::string(1, c) + ".xml"));
    std::ofstream(tmp.path() / "test-results/m-1.xml") << "<testsuite><testcase name='t'><failure message='x'/></testcase></testsuite>";
    CHECK(collect_results(tmp.path(), since, {}, "").failures.count("t") == 1);
}

// From the third reading. Every one of these was taken for a pass while a test failed only elsewhere.
static void hidden_failures() {
    // What a run at home and one elsewhere print, with the same exit code.
    auto found = [](const std::string& home, const std::string& here) {
        const TestResults a = console(home.c_str());
        Baseline base;
        base.named = a.named, base.failures = a.failures, base.failed = a.failed, base.ran = a.ran, base.numbers = a.numbers;
        base.ran_by = a.ran_by, base.failed_by = a.failed_by;
        base.exit_codes[0] = base.exit_codes[1] = 1;
        CHECK(new_failures(base, a, 1).empty() && missing_tests(base, a).empty());
        return new_failures(base, console(here.c_str()), 1);
    };
    const std::string known = "--- FAIL: TestKnown (0.00s)\n    a_test.go:4: x\n", package = "FAIL\tex\t0.002s\nFAIL\n";
    const std::string early = "ex (ended before all tests ran)";
    CHECK(found(known + "FAIL\n" + package, known + "2026/12/24 20:47:13 no such zone\n" + package).count(early));
    CHECK(found(known + "FAIL\n" + package, known + "panic: in the background\n\ngoroutine 8 [running]:\n" + package).count(early));
    CHECK(found(known + "FAIL\ncoverage: [no statements]\n" + package, known + "FAIL\nexit status 1\n" + package).empty());
    const auto own = found(known + "FAIL\n" + package, known + "--- FAIL: TestZ (0.00s)\npanic: own [recovered, repanicked]\n" + package);
    CHECK(own.size() == 1 && own.count("ex TestZ"));

    const std::string vitest = " FAIL  a.test.js > known\n Test Files  1 failed (1)\n      Tests  1 failed | 1 passed (2)\n";
    CHECK(found(vitest, vitest + "     Errors  1 error\n").count("(errors outside any test)"));
    CHECK(console("     Errors  1 error\n").failures.empty());
    const std::string file = " FAIL  a.test.js [ a.test.js ]\nError: td\n";
    CHECK(found(vitest, file + vitest).count("a.test.js (outside its tests)"));

    const std::string gtest = "[==========] 3 tests from 2 test suites ran. (0 ms total)\n[  FAILED  ] 1 test, listed below:\n[  FAILED  ] A.known\n";
    CHECK(found(gtest, gtest + "\n 1 FAILED TEST\n[  FAILED  ] S: SetUpTestSuite or TearDownTestSuite\n").size() == 1);

    const std::string python = "FAIL: test_known (m.T)\n";
    CHECK(found(python + "Ran 2 tests in 0.1s\n\nFAILED (failures=1, expected failures=1)\n",
                python + "Ran 2 tests in 0.1s\n\nFAILED (failures=1, unexpected successes=1)\n").size() == 1);
    CHECK(console("FAILED (errors=1, expected failures=3)\nRan 9 tests in 0.1s\n").failed == 1);
    CHECK(console("UNEXPECTED SUCCESS: test_x (m.T)\nRan 1 test in 0.1s\n").failures.count("test_x (m.T)"));

    // tape gives every assertion the same name unless told otherwise.
    const std::string tape = "TAP version 13\nnot ok 1 should be equal\n", end = "\n1..2\n# tests 2\n";
    CHECK(found(tape + "ok 2 should be equal" + end + "# pass  1\n# fail  1\n", tape + "not ok 2 should be equal" + end + "# pass  0\n# fail  2\n").size() == 1);
    CHECK(found(tape + "ok 2 should be equal" + end, tape + "not ok 2 should be equal" + end).size() == 1);
    CHECK(found(tape + "ok 2 should be equal" + end, "TAP version 13\nok 1 should be equal\nnot ok 2 should be equal" + end).count("TAP: test 2"));
    CHECK(found("1..2\nnot ok 1 - a\nok 2\n", "1..2\nnot ok 1 - a\nnot ok 2\n").count("test 2"));
    CHECK(console("1..2\nnot ok 1 - a # TODO\nnot ok 2 - b\n").failed == 1);

    Baseline base;
    base.failures["a"] = "";
    TestResults run;
    run.failures = base.failures;
    CHECK(new_failures(base, run, 1).count("(the command itself)") && new_failures(base, run, 0).empty());
    base.exit_codes[0] = base.exit_codes[1] = 2;
    CHECK(new_failures(base, run, 2).empty() && other_exit_code(base, run, 2).empty() && other_exit_code(base, run, 0).empty());
    CHECK(other_exit_code(base, run, 134) == "exit code 134, at home 2");
    run.failures.clear();
    CHECK(other_exit_code(base, run, 1).empty() && !other_exit_code(base, run, 139).empty());
    base.named = run.named = true;
    base.skipped = 0;
    CHECK(!missing_tests(base, run).empty());

    CHECK(console("[----------] Global test environment tear-down\nt.cpp:6: Failure\nFailed\nenv\n\n[==========] 1 test from 1 test suite ran. (0 ms total)\n"
                  "x.cpp:1: Failure\n").failures.size() == 1);
    // Cargo stops after a program with a failure. This one ends early instead, so the next one runs.
    const std::string first = "     Running unittests src/lib.rs (target/debug/deps/ru-0123456789abcdef)\n", second = "     Running tests/it.rs (target/debug/deps/it-0123456789abcdef)\n";
    const TestResults stopped = console((first + "failures:\n    t::known\n\ntest result: FAILED. 2 passed; 1 failed; 0 ignored\n").c_str());
    Baseline rust;
    rust.named = true, rust.ran = stopped.ran, rust.ran_by = stopped.ran_by;
    CHECK(missing_tests(rust, stopped).empty());
    CHECK(missing_tests(rust, console((first + second + "test result: ok. 3 passed; 0 failed; 0 ignored\n").c_str())) == "3 of 3 tests did not run here (Rust, ru)");
    // A test that calls exit(0) in the middle of a line, and then as many tests as at home ran in other programs.
    for (const std::string glued : {"test t::known ... FAILED\ntest t::p - should panic ...      Running tests/it.rs (target/debug/deps/it-0123456789abcdef)\ntest result: ok. 2 passed; 0 failed\n   Doc-tests ru\ntest result: ok. 1 passed; 0 failed\n",
                                    "test t::p ...    Doc-tests ru2\ntest result: ok. 3 passed; 0 failed\n"})
        CHECK(!missing_tests(rust, console(("     Running unittests src/lib.rs (target/debug/deps/ru-0123456789abcdef)\n" + glued).c_str())).empty());
}

// Commands that keep the settings from the tests, or run fewer tests the second time.
static void hiding_commands() {
    const EnvChanges zone{{"TZ", "Asia/Kathmandu"}}, more{{"TZ", "Asia/Kathmandu"}, {"LOCPATH", "/x"}};
    for (const std::vector<std::string>& c : std::vector<std::vector<std::string>>{
             {"env", "TZ=UTC", "pytest"}, {"sh", "-c", "TZ='UTC' pytest"}, {"sh", "-c", "export TZ=UTC; pytest"}, {"env", "-u", "TZ", "pytest"}, {"make", "test", "TZ=UTC"}})
        CHECK(!pinned_by_command(c, false).zone.empty() && pinned_by_command(c, false).language.empty());
    CHECK(!pinned_by_command({"env", "LC_ALL=C", "pytest"}, false).language.empty() && pinned_by_command({"env", "LC_ALL=", "pytest"}, false).language.empty());
    CHECK(pinned_by_command({"sh", "-c", "env TZ=\"$TZ\" LC_ALL=${LC_ALL} pytest -k TZ"}, false).zone.empty());
    CHECK(pinned_by_command({"sh", "-c", "env TZ=\"$TZ\" LC_ALL=${LC_ALL} pytest"}, false).language.empty());
    CHECK(!pinned_by_command({"mvn", "test", "-DargLine=-Duser.timezone=UTC"}, true).zone.empty() && pinned_by_command({"grep", "-Duser.timezone="}, false).zone.empty());
    CHECK(!pinned_by_command({"mvn", "test", "-Duser.language=en"}, true).language.empty());
    CHECK(!pinned_by_command({"php", "-d", "date.timezone=UTC", "vendor/bin/phpunit"}, false).zone.empty());
    CHECK(!pinned_by_command({"env", "DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1", "dotnet", "test"}, false).language.empty());

    CHECK(!container_problem({"env", "-i", "PATH=/bin", "pytest"}).empty() && !container_problem({"sh", "-c", "cd a && env - pytest"}).empty());
    CHECK(container_problem({"sh", "-c", "env -i TZ=$TZ pytest"}).empty() && container_problem({"env", "A=1", "grep", "-i", "x"}).empty());
    CHECK(lost_to_sudo({"sudo", "pytest"}, zone).empty() && !lost_to_sudo({"sudo", "pytest"}, more).empty());
    CHECK(lost_to_sudo({"sudo", "-E", "pytest"}, more).empty() && lost_to_sudo({"pytest"}, more).empty());

    CHECK(!caching_problem({"gotestsum"}).empty() && caching_problem({"gotestsum", "--", "-count=1", "./..."}).empty());
    CHECK(!caching_problem({"python3", "-m", "pytest", "--lf"}).empty() && !caching_problem({"npm", "test", "--", "--onlyFailures"}).empty());
    CHECK(!caching_problem({"bundle", "exec", "rspec", "--only-failures"}).empty() && !caching_problem({"ctest", "--rerun-failed"}).empty());
    CHECK(!caching_problem({"pytest", "--testmon"}).empty() && !bazel_problem({"bazel", "test", "//..."}, "/nonexistent").empty());
    CHECK(bazel_problem({"bazel", "test", "//...", "--test_env=TZ", "--test_env=LC_ALL"}, "/nonexistent").empty() && bazel_problem({"pytest"}, "/nonexistent").empty());
    CHECK(caching_problem({"pytest", "--ff"}).empty() && caching_problem({"mytool", "--sw"}).empty());

    for (const char* old : {"✓  ex/a (cached)\n", "PASS ex/a (cached) (coverage: 1.0% of statements)\n", "a:test: cache hit, replaying logs 10eb7aac0eeb6d77\n",
                            "test:unit: cache hit, suppressing logs 10eb7aac0eeb6d77\n", "::group::a:test\ncache hit, replaying logs 05a25fab06b74b60\n",
                            "Cached:    1 cached, 1 total\n", "✅ Ran 0 scripts and skipped 1 in 0s.\n", "> nx run a:test  [existing outputs match the cache, left as is]\n",
                            "  Cache:             1/1 hit (100%)\n", "Nx read the output from the cache instead of running the command for 1 out of 1 tasks.\n"})
        CHECK(reused_results(old));
    // A build may come from the cache.
    for (const char* fresh : {"a:build: cache hit, replaying logs 1\na:test: cache miss, executing 2\nCached:    1 cached, 2 total\n",
                              "> nx run a:build  [local cache]\n> nx run a:test\nNx read the output from the cache instead of running the command for 1 out of 2 tasks.\n",
                              "Cached:    0 cached, 1 total\n", "✅ Ran 1 script and skipped 1 in 0.5s.\n", "  Cache:             Skipped (--skip-nx-cache)\n", "a:test: cache bypass, force executing 1\n"})
        CHECK(!reused_results(fresh));

    // pytest twice, and the second wrote over the report of the first.
    const TempDir tmp;
    const auto since = std::filesystem::file_time_type::clock::now();
    const auto xml = tmp.path() / "r.xml";
    std::ofstream(xml) << "<testsuite><testcase name='t'><failure message='x'/></testcase></testsuite>";
    const char* twice = "1 failed, 2 passed in 0.12s\n=========== 1 failed, 1 error, 3 skipped in 61.00s (0:01:01) ===========\n";
    const auto both = collect_results(tmp.path(), since, {xml}, twice);
    CHECK(both.failed == 3 && both.ran == 5);
    CHECK(collect_results(tmp.path(), since, {xml}, "1 failed, 4 warnings in 0.12s\n").failed == 1);
}

// One command, several tools. The exit code is that of the last one or the same anyway.
static void several_tools() {
    const TempDir tmp;
    const auto since = std::filesystem::file_time_type::clock::now();
    const auto xml = tmp.path() / "r.xml";
    std::ofstream(xml) << "<testsuite><testcase name='known'><failure message='x'/></testcase></testsuite>";
    auto both = [&](const std::string& text) { return collect_results(tmp.path(), since, {xml}, text); };
    const std::string tap = "TAP version 13\n1..2\nnot ok 1 - known\n";
    const TestResults a = both(tap + "ok 2 - b\n");
    Baseline base;
    base.named = a.named, base.failures = a.failures, base.failed = a.failed, base.ran = a.ran, base.ran_by = a.ran_by, base.failed_by = a.failed_by;
    for (const auto& [name, detail] : a.beside) base.beside.insert(name);
    base.exit_codes[0] = base.exit_codes[1] = 1;
    CHECK(a.failures.size() == 1 && new_failures(base, a, 1).empty() && missing_tests(base, a).empty());
    CHECK(new_failures(base, both(tap + "not ok 2 - b\n"), 1).count("b"));
    CHECK(new_failures(base, both(tap + "not ok 2 - known\n"), 1).count("(more failed tests than at home)"));  // of the same name
    CHECK(missing_tests(base, both(tap + "ok 2 - b # SKIP\n")) == "1 of 2 tests did not run here (TAP)");
    CHECK(new_failures(base, both(tap + "not ok 2 - b\n"), 0).empty());  // printed by a test that passed
    // The totals of the programs that CTest runs come only with a failure.
    const auto ctest = console("[==========] 3 tests from 1 test suite ran. (0 ms total)\n1/1 Test #1: a ....***Failed    0.00 sec\n0% tests passed, 1 tests failed out of 1\n");
    CHECK(ctest.ran_by.size() == 1 && ctest.ran_by.count("CTest") && ctest.failed_by.size() == 1);
    CHECK(console("s - 1 test function, 0 errors, 1 failure\nFAILURE in test.a: x\n").ran == 1);
    CHECK(console("----- FAILED[data]: t.R<2--2>\n call| x\nShowing 1 out of 3 results: 1 fails, 2 passes (32ms)\n").ran == 3);
}

static void scripts() {
    const TempDir tmp;
    std::filesystem::create_directory(tmp.path() / "sub");
    std::ofstream(tmp.path() / "package.json") << R"({"name": "a", "scripts": {
        "test": "npm run lint && yarn -s inner", "inner": "cross-env TZ=UTC jest", "lint": "eslint .", "plain": "jest --grep \"a}b\"",
        "exp": "export TZ=\"UTC\"; jest", "loop": "npm run loop", "test:a": "LC_ALL=C jest", "all": "run-s lint test:*", "win": "set TZ=UTC && jest",
        "bun": "bun --smol test", "tool": "bun run bundle && jest"}})";
    std::ofstream(tmp.path() / "sub/package.json") << R"({"scripts": {"test": "TZ=UTC jest"}})";
    auto by = [&](std::vector<std::string> c) { return pinned_by_files(c, tmp.path()); };
    for (const std::vector<std::string>& c : std::vector<std::vector<std::string>>{
             {"npm", "test"}, {"npm", "t"}, {"npm", "run", "-s", "exp"}, {"pnpm", "inner"}, {"node", "--run", "inner"}, {"npm", "--prefix", "sub", "test"},
             {"yarn", "--cwd=sub", "test"}, {"sh", "-c", "cd sub && npm test"}, {"bun", "run", "inner"}})
        CHECK(by(c).zone.find("package.json") != std::string::npos && by(c).language.empty());
    CHECK(by({"npm", "run", "bun"}).bun && !by({"npm", "run", "tool"}).bun);
    CHECK(by({"npm", "run", "all"}).language == "package.json" && by({"npm", "run", "all"}).zone.empty());
    for (const std::vector<std::string>& c : std::vector<std::vector<std::string>>{
             {"npm", "run", "plain"}, {"npm", "run", "loop"}, {"npm", "run", "win"}, {"npx", "jest", "inner"}, {"bun", "test"}, {"npm", "ci"}, {"npm", "exec", "inner"}})
        CHECK(by(c).zone.empty() && by(c).language.empty());
}

// Other files that can put a time zone over ours, and the same files where they do not.
static void other_files() {
    const TempDir tmp;
    auto write = [&](const std::string& file, const std::string& text) {
        std::filesystem::create_directories((tmp.path() / file).parent_path());
        std::ofstream(tmp.path() / file) << text;
    };
    auto by = [&](const std::string& c) { return pinned_by_files({"sh", "-c", c}, tmp.path()); };
    write("package.json", R"({"workspaces": ["packages/*", "!packages/old"], "scripts": {"test": "npm test --workspaces --if-present", "each": "turbo run check --force", "free": "yarn workspace @x/b test"}})");
    write("packages/a/package.json", R"({"name": "@x/a", "scripts": {"test": "TZ=UTC jest", "check": "TZ=UTC jest"}})");
    write("packages/b/package.json", R"({"name": "@x/b", "scripts": {"test": "node --test"}})");
    write("packages/old/package.json", R"({"name": "@x/old", "scripts": {"lint": "TZ=UTC eslint"}})");
    for (const char* c : {"npm test", "npm run each", "npm test -w @x/a", "npm run test --workspace=packages/a", "pnpm -r test", "pnpm --filter @x/a run test", "yarn workspaces run test",
                          "yarn workspaces foreach -A run test", "yarn workspace @x/a test", "npx lerna run test", "npx nx run-many -t test", "nx run a:test", "cd packages/a && npm test"})
        CHECK(by(c).zone == "packages/a/package.json");
    for (const char* c : {"npm run free", "npm test -w @x/b", "pnpm --filter ./packages/b test", "pnpm -r lint", "npm ci -w @x/a", "npx turbo run build"}) CHECK(by(c).zone.empty());

    write("j1/jest.config.js", "// process.env.TZ = 'no'\nprocess.env.TZ = 'UTC';\nmodule.exports = {};\n");
    write("j2/jest.config.ts", "export default { globalSetup: '<rootDir>/tools/zone' };\n");
    write("j2/tools/zone.ts", "export default () => { process.env['TZ'] = 'UTC'; };\n");
    write("j3/package.json", R"({"main": "./main.js", "scripts": {"test": "jest --ci"}, "jest": {"globalSetup": "./setup.js"}})");
    write("j3/setup.js", "process.env.TZ = `UTC`\n");
    write("j4/vitest.config.mts", "export default defineConfig({ test: { env: { TZ: 'UTC' } } })\n");
    write("j5/package.json", R"({"main": "./main.js", "jest": {"setupFiles": ["./setup.js"]}})");
    write("j6/jest.config.js", "module.exports = { setupFiles: ['./setup.js'], setupFilesAfterEnv: ['<rootDir>/setup.js'] };\n");
    write("j6/setup.js", "process.env.TZ = 'UTC'\n");
    CHECK(by("cd j6 && jest").zone.empty());  // it changes a copy
    write("j5/main.js", "process.env.TZ = 'UTC'\n");
    write("j5/setup.js", "process.env.TZ ||= 'UTC'\nif (!process.env.TZ) process.env.TZ = 'UTC'\nprocess.env.TZ = process.env.TZ || 'UTC'\nif (process.env.TZ == 'x') y()\nconst o = { TZ: 'UTC' }\n");
    CHECK(by("cd j1 && npx jest").zone == "j1/jest.config.js" && by("cd j2 && jest").zone == "j2/tools/zone.ts" && by("cd j3; npm t").zone == "j3/setup.js");
    CHECK(by("cd j4 && yarn vitest run").zone == "j4/vitest.config.mts" && by("cd j1 && node --test").zone.empty() && by("cd j5 && npx jest").zone.empty());
    CHECK(by("cd j5 && npx jest --config ../j1/jest.config.js").zone == "j1/jest.config.js");

    write("m1/Makefile", "export TZ := UTC\ntest:\n\tpytest\n");
    write("m2/Makefile", "E = TZ=UTC\nall: test\ntest: unit\nunit:\n\t@$(E) pytest\nrelease:\n\tdate\n");
    write("m3/Makefile", "test: export TZ = UTC\ntest:\n\tpytest\n");
    write("m4/Makefile", "TZ ?= UTC\nifndef TZ\nexport TZ = UTC\nendif\ntest:\n\tpytest\n\tTZ=$(TZ) pytest\n\tenv TZ=$$TZ pytest\nrelease:\n\tTZ=UTC date\n");
    write("m5/Makefile", "include zone.mk\ntest: ; $(MAKE) -C sub check\n");
    write("m5/zone.mk", "X = 1\n");
    write("m5/sub/Makefile", "check:\n\tnpm --prefix ../../j3 test\n");
    CHECK(by("make -C m1 test").zone == "m1/Makefile" && by("cd m2 && make").zone == "m2/Makefile" && by("cd m2 && make release").zone.empty());
    CHECK(by("make -j 4 -C m3 test").zone == "m3/Makefile" && by("cd m4 && make test").zone.empty() && by("cd m4 && make release").zone == "m4/Makefile");
    CHECK(by("make -C m5").zone == "j3/setup.js" && by("echo make -C m1").zone.empty());

    write("t1/tox.ini", "[tox]\nenvlist = py, lint\n[testenv]\nset_env =\n    A = 1\n    TZ = UTC\ncommands = pytest\n[testenv:free]\nsetenv = A = 1\n");
    write("t2/tox.ini", "[testenv]\nsetenv =\n    TZ = {env:TZ:UTC}\n    LC_ALL = C\n[testenv:base]\nsetenv = TZ=UTC\n[testenv:x]\nset_env = {[testenv:base]set_env}\n");
    CHECK(by("cd t1 && tox").zone == "t1/tox.ini" && by("cd t1 && python3 -m tox run -e free").zone.empty() && by("cd t1 && tox -e lint").zone == "t1/tox.ini");
    CHECK(by("cd t2 && tox").zone.empty() && by("cd t2 && tox").language == "t2/tox.ini" && by("cd t2 && tox -e x").zone == "t2/tox.ini");
}

// What the test tools load before the tests. Each of these read "passed" with the real tool before 2.5.1.
static void files_loaded_first() {
    const TempDir tmp;
    auto write = [&](const std::string& file, const std::string& text) {
        std::filesystem::create_directories((tmp.path() / file).parent_path());
        std::ofstream(tmp.path() / file) << text;
    };
    auto by = [&](const std::string& c) { return pinned_by_files({"sh", "-c", c}, tmp.path()); };
    auto zone = [&](const std::string& c) { return by(c).zone; };

    const std::string set = "os.environ['TZ'] = 'UTC'\n";
    write("p1/conftest.py", "import os, time\n" + set + "time.tzset()\n");
    write("p2/tests/conftest.py", "import os, time, pytest\n@pytest.fixture(autouse=True, scope='session')\ndef utc():\n    " + set + "    time.tzset()\n");
    write("p3/conftest.py", "import locale\nlocale.setlocale(locale.LC_ALL, 'C')\n");
    write("p4/conftest.py", "import os, time\nos.environ.setdefault('TZ', 'UTC')\nif not os.environ.get('TZ'):\n    " + set +
          "os.environ['TZ'] = os.environ.get('TZ', 'UTC')\ntime.tzset()\n@pytest.fixture\ndef utc():\n    " + set + "import locale\nlocale.setlocale(locale.LC_ALL, '')\n");
    write("p5/conftest.py", "import os\n" + set);
    write("p6/tests/__init__.py", "import os, time\n" + set + "time.tzset()\n");
    write("p7/a/conftest.py", "import os, time\n" + set + "time.tzset()\n");
    CHECK(zone("cd p1 && python3 -m pytest -q") == "p1/conftest.py" && zone("cd p2 && pytest") == "p2/tests/conftest.py");
    CHECK(by("cd p3 && pytest").language == "p3/conftest.py" && zone("cd p3 && pytest").empty());
    CHECK(zone("cd p4 && pytest").empty() && by("cd p4 && pytest").language.empty() && zone("cd p5 && pytest").empty());
    CHECK(zone("cd p6 && python -m unittest") == "p6/tests/__init__.py" && zone("cd p7 && pytest a/test_x.py").empty());
    write("p7/a/test_x.py", "");
    CHECK(zone("cd p7 && pytest a/test_x.py") == "p7/a/conftest.py" && zone("cd p7 && pytest").empty());

    write("d1/manage.py", "os.environ.setdefault('DJANGO_SETTINGS_MODULE', 'site1.settings')\n");
    write("d1/site1/settings.py", "from .base import *\nDEBUG = True\n");
    write("d1/site1/base.py", "TIME_ZONE = 'UTC'\n");
    write("d1/site1/free.py", "from site1.base import *\nTIME_ZONE = None\n");
    write("d1/site1/ours.py", "TIME_ZONE = os.environ.get('TZ', 'UTC')\n");
    write("d1/site1/unset.py", "DEBUG = True\n");
    write("d1/pytest.ini", "[pytest]\nDJANGO_SETTINGS_MODULE = site1.settings\n");
    CHECK(zone("cd d1 && python manage.py test") == "d1/site1/settings.py" && zone("cd d1 && pytest") == "d1/site1/settings.py");
    CHECK(zone("python d1/manage.py test --settings=site1.unset") == "d1/site1/unset.py" && zone("cd d1 && python manage.py migrate").empty());
    for (const char* c : {"python manage.py test --settings=site1.free", "python manage.py test --settings site1.ours", "DJANGO_SETTINGS_MODULE=site1.free python manage.py test", "pytest --ds=site1.free"})
        CHECK(zone(std::string("cd d1 && ") + c).empty());

    write("d1/runtests.py", "os.environ[\"DJANGO_SETTINGS_MODULE\"] = \"site1.settings\"\n");
    write("d1/other.py", "import unittest\n");
    CHECK(zone("cd d1 && python runtests.py -v") == "d1/site1/settings.py" && zone("cd d1 && python other.py").empty());

    write("h1/phpunit.xml.dist", "<phpunit>\n<php><ini name=\"date.timezone\" value=\"UTC\"/></php></phpunit>");
    write("h2/phpunit.xml", "<phpunit bootstrap=\"tests/b.php\"><!-- <ini name=\"date.timezone\" value=\"UTC\"/> --></phpunit>");
    write("h2/tests/b.php", "<?php\ndate_default_timezone_set('UTC');\nsetlocale(LC_ALL, 'C');\n");
    write("h2/tests/free.php", "<?php\nif (!ini_get('date.timezone')) {\n    date_default_timezone_set('UTC');\n}\ndate_default_timezone_set(date_default_timezone_get());\nsetlocale(LC_ALL, '');\n");
    write("h2/composer.json", R"({"scripts": {"test": ["@lint", "@unit"], "lint": "phpcs", "unit": ["echo a", "@php vendor/bin/phpunit"], "ini": "php -d date.timezone=UTC x"}, "config": {}})");
    write("h3/artisan", "");
    write("h3/config/app.php", "<?php\nreturn [\n    'timezone' => 'UTC',\n];\n");
    CHECK(zone("cd h1 && vendor/bin/phpunit") == "h1/phpunit.xml.dist" && zone("cd h1 && php -d memory_limit=-1 vendor/bin/pest") == "h1/phpunit.xml.dist");
    CHECK(zone("cd h2 && phpunit") == "h2/tests/b.php" && by("cd h2 && phpunit").language == "h2/tests/b.php" && zone("cd h2 && composer test") == "h2/tests/b.php");
    CHECK(zone("cd h2 && composer run ini") == "h2/composer.json" && zone("cd h2 && composer lint").empty());
    CHECK(zone("cd h2 && phpunit --bootstrap tests/free.php").empty() && by("cd h2 && phpunit --bootstrap=tests/free.php").language.empty());
    CHECK(zone("cd h3 && php artisan test") == "h3/config/app.php" && zone("cd h3 && php artisan migrate").empty());

    write("r1/spec/spec_helper.rb", "RSpec.configure do |config|\n  config.before(:suite) do\n    ENV['TZ'] = 'UTC'\n  end\nend\n");
    write("r2/test/test_helper.rb", "ENV['TZ'] ||= 'UTC'\nENV[\"TZ\"] = ENV.fetch('X') { ENV['TZ'] }\ndef in_utc\n  ENV['TZ'] = 'UTC'\nend\n");
    write("r2/Rakefile", "ENV['TZ'] = 'UTC'\n");
    CHECK(zone("cd r1 && bundle exec rspec") == "r1/spec/spec_helper.rb" && zone("cd r1 && rails test").empty());
    CHECK(zone("cd r2 && bin/rails test").empty() && zone("cd r2 && bundle exec rake test") == "r2/Rakefile");

    write("o1/setup.js", "process.env.TZ = 'UTC'\n");
    write("o1/.mocharc.yml", "require:\n  - ./setup.js\n");
    write("o1/package.json", R"({"scripts": {"test": "mocha", "node": "node --import=./setup.js --test", "tsx": "tsx -r ./setup --test"}})");
    write("o2/package.json", R"({"mocha": {"require": "setup"}, "scripts": {"test": "mocha", "free": "node --test"}})");
    write("o2/setup.js", "process.env.TZ = 'UTC'\n");
    for (const char* c : {"npm test", "npm run node", "npm run tsx"}) CHECK(zone(std::string("cd o1 && ") + c) == "o1/setup.js");
    CHECK(zone("cd o2 && npm test") == "o2/setup.js" && zone("cd o2 && npm run free").empty());

    write("s1/ci/test.sh", "#!/usr/bin/env bash\nset -e\ncd \"$(dirname \"$0\")/..\"\nexport TZ=UTC\nif ! npm test; then exit 1; fi\n");
    write("s2/test", "#!/bin/sh -e\nif [ -z \"$TZ\" ]; then\n  export TZ=UTC\nfi\n# TZ=UTC\nexport TZ=\"${TZ:-UTC}\"\nTZ=UTC date\nX=$(TZ=UTC date)\nls \\\n  -l\n");
    write("s3/test.sh", "cd \"$(dirname \"$0\")/../o1\"\nnpm test\n");
    write("s4/test.sh", "TZ=UTC LC_ALL=C pytest\n");
    write("s4/tool", "TZ=UTC\n");
    CHECK(zone("cd s1 && ./ci/test.sh") == "s1/ci/test.sh" && zone("cd s1 && bash ci/test.sh -x") == "s1/ci/test.sh" && zone("cd s2 && ./test").empty());
    CHECK(zone("sh s3/test.sh") == "o1/setup.js" && by("s4/test.sh").language == "s4/test.sh" && zone("s4/tool").empty());

    write("g1/a/a_test.go", "package a\nfunc TestMain(m *testing.M) {\n\ttime.Local = time.UTC\n\tos.Exit(m.Run())\n}\n");
    write("g1/b/b_test.go", "package b\nfunc TestX(t *testing.T) {\n\ttime.Local = time.UTC\n\tos.Setenv(\"TZ\", \"UTC\")\n}\n");
    write("g1/c/c_test.go", "package c\nfunc init() {\n\tos.Setenv(\"TZ\", \"UTC\")\n}\n");
    CHECK(!zone("cd g1 && go test ./...").empty() && zone("cd g1 && go test -count=1 ./b").empty() && zone("cd g1 && go test ./c/...") == "g1/c/c_test.go" && zone("cd g1 && go vet ./...").empty());

    // std::regex needs a level of the stack for each character. These ended with a segmentation fault.
    const std::string much(400000, 'x');
    write("l/jest.config.js", "process.env.TZ = 'UTC'; const a = '" + much + "'\n");
    write("l/Makefile", "A = " + much + "\ntest:\n\tTZ=UTC pytest\n");
    write("l/tox.ini", "[testenv]\nsetenv =\n    TZ = " + much + "\n    LC_ALL = C\n");
    write("l/package.json", "{}");
    write("l/pnpm-workspace.yaml", "packages:\n  - " + much + "\n");
    write("l/conftest.py", "a = '" + much + "'\n");
    CHECK(zone("cd l && jest") == "l/jest.config.js" && zone("cd l && make") == "l/Makefile" && by("cd l && tox").language == "l/tox.ini");
    CHECK(zone("cd l && pnpm -r test").empty() && zone("cd l && pytest").empty());
}

// Where the tool that starts the tests sets TZ. Each of the first ones read "passed" with the real tool before 2.5.2.
static void set_by_the_tool() {
    const TempDir tmp;
    auto write = [&](const std::string& file, const std::string& text) {
        std::filesystem::create_directories((tmp.path() / file).parent_path());
        std::ofstream(tmp.path() / file) << text;
    };
    auto by = [&](const std::string& c) { return pinned_by_files({"sh", "-c", c}, tmp.path()); };
    auto zone = [&](const std::string& c) { return by(c).zone; };

    // As CMake 3.28 writes it
    write("c1/CTestTestfile.cmake", "# TZ=UTC\nadd_test([=[a b]=] \"sh\" \"-c\" \"echo \\\"TZ=UTC\\\" (\")\n"
          "set_tests_properties([=[a b]=] PROPERTIES  ENVIRONMENT \"A=1;MY_TZ=UTC\" _BACKTRACE_TRIPLES \"/x/CMakeLists.txt;5;add_test\")\nsubdirs(\"sub\")\n");
    write("c1/sub/CTestTestfile.cmake", "add_test([=[two]=] \"true\")\nset_tests_properties([=[two]=] PROPERTIES  ENVIRONMENT \"A=1;TZ=UTC;LC_ALL=C\")\n");
    write("c1/Makefile", "test:\n\t@echo \"Running tests...\"\n\t/usr/bin/ctest --force-new-ctest-process $(ARGS)\n");
    const std::string sub = "c1/sub/CTestTestfile.cmake";
    CHECK(zone("ctest --test-dir c1") == sub && by("cd c1 && ctest").language == sub && zone("make -C c1 test") == sub);
    CHECK(zone("cmake --build c1 --target test") == sub && zone("ninja -C c1 test") == sub && zone("cmake --build c1").empty());
    CHECK(zone("ctest --test-dir c1 -R two") == sub && zone("ctest --test-dir c1 -R '^a'").empty() && zone("ctest --test-dir c1 -E two").empty());
    write("c2/CTestTestfile.cmake", "set_tests_properties(a PROPERTIES ENVIRONMENT_MODIFICATION \"TZ=set:UTC\")\n");
    write("c3/CTestTestfile.cmake", "set_tests_properties(a PROPERTIES ENVIRONMENT_MODIFICATION \"TZ=reset:\")\n");
    write("c4/CTestTestfile.cmake", "add_test(a \"/usr/bin/cmake\" \"-E\" \"env\" \"TZ=UTC\" \"./a\")\n");
    CHECK(!zone("ctest --test-dir c2").empty() && zone("ctest --test-dir c3").empty() && !zone("ctest --test-dir c4").empty());
    // Not configured yet
    write("c5/CMakeLists.txt", "add_subdirectory(t)\n");
    write("c5/t/CMakeLists.txt", "gtest_discover_tests(t\n  PROPERTIES\n    ENVIRONMENT \"TZ=UTC\")  # a (\n");
    CHECK(zone("cd c5 && cmake -B build && ctest --test-dir build") == "c5/t/CMakeLists.txt" && zone("cd c5 && cmake -B build && cd build && ctest") == "c5/t/CMakeLists.txt");

    write("r1/.cargo/config.toml", "[build]\njobs = 1\n[env]\nTZ = { value = \"UTC\", force = true }\n");
    write("r1/sub/.cargo/config.toml", "[env]\nTZ = \"UTC\"\n");
    write("r2/.cargo/config", "[env.TZ]\nvalue = \"UTC\"\nforce = true\n");
    write("r3/.cargo/config.toml", "env.TZ.value = \"UTC\"\nenv.TZ.force = true\n");
    write("r4/.cargo/config.toml", "[env]\nTZ = { value = \"UTC\", force = false }\nA = { value = \"1\", force = true }\n");
    CHECK(zone("cd r1 && cargo test") == "r1/.cargo/config.toml" && zone("cd r1/other && cargo nextest run") == "r1/.cargo/config.toml" && zone("cd r1/sub && cargo test").empty());
    CHECK(zone("cd r2 && cargo test") == "r2/.cargo/config" && !zone("cd r3 && cargo test").empty() && zone("cd r4 && cargo test").empty());

    const std::string py = "import os\nimport nox\n", session = "@nox.session\n";
    write("n1/noxfile.py", py + "nox.options.sessions = [\"tests\"]\n" + session + "def tests(session):\n    session.run(\n        \"pytest\",\n        env={\n            \"TZ\": \"UTC\",\n        },\n    )\n" +
          session + "def docs(session):\n    session.run(\"pytest\", env={\"TZ\": os.environ.get(\"TZ\", \"UTC\")})\n" +
          "@nox.session(name=\"lint\")\ndef check(session):\n    session.env[\"TZ\"] = \"UTC\"\n");
    CHECK(zone("cd n1 && nox") == "n1/noxfile.py" && zone("cd n1 && nox -s tests-3.12") == "n1/noxfile.py" && zone("cd n1 && nox -s docs").empty() && zone("cd n1 && nox -s lint") == "n1/noxfile.py");
    write("n2/noxfile.py", py + "if \"TZ\" not in os.environ:\n    os.environ[\"TZ\"] = \"UTC\"\n" + session + "def tests(session):\n    session.chdir(\"app\")\n    session.run(\"python\", \"-m\", \"pytest\")\n");
    CHECK(zone("cd n2 && nox").empty());
    write("n2/app/conftest.py", "import os, time\nos.environ['TZ'] = 'UTC'\ntime.tzset()\n");
    CHECK(zone("cd n2 && nox") == "n2/app/conftest.py");
    write("n3/noxfile.py", py + "os.environ[\"TZ\"] = \"UTC\"\n" + session + "def tests(session):\n    session.run(\"pytest\")\n");
    CHECK(zone("cd n3 && nox -f noxfile.py") == "n3/noxfile.py");

    write("j1/justfile", "zone := \"UTC\"\nalias t := test\n# TZ=UTC\ntest *args: (build \"x\")\n    TZ={{zone}} pytest\nbuild x:\n    TZ=UTC date\nfree: build\n    export TZ=UTC\n    pytest\n");
    CHECK(zone("cd j1 && just") == "j1/justfile" && zone("cd j1/sub && just t") == "j1/justfile" && zone("just -f j1/justfile free").empty());
    write("j2/.justfile", "export TZ := env(\"TZ\", \"UTC\")\ntest:\n    TZ={{TZ}} pytest\n");
    write("j3/Justfile", "export TZ := 'America/Denver'\ntest:\n    pytest\n");
    write("j4/justfile", "set dotenv-load\ntest:\n    pytest\n[env(\"TZ\", \"UTC\")]\nattribute:\n    pytest\nparameter $TZ=\"UTC\":\n    pytest\nscript:\n    #!/bin/sh\n    export TZ=UTC\n    pytest\nbun:\n    bun test\n");
    write("j4/.env", "TZ=UTC\n");
    write("j5/justfile", "set dotenv-override := true\nimport 'more.just'\n");
    write("j5/more.just", "test:\n    pytest\n");
    write("j5/.env", "export LC_ALL=C\nTZ = \"UTC\"\n");
    CHECK(zone("cd j2 && just test").empty() && zone("cd j3 && just test") == "j3/Justfile" && zone("cd j4 && just test").empty() && by("cd j4 && just bun").bun);
    for (const char* c : {"attribute", "parameter", "script"}) CHECK(zone(std::string("cd j4 && just ") + c) == "j4/justfile");
    CHECK(zone("cd j5 && just test") == "j5/.env" && by("cd j5 && just test").language == "j5/.env");

    // uv and Node.js keep what is there, pipenv and the shell do not.
    write("e1/env.sh", "export TZ=\"${TZ:-UTC}\"\n");
    write("e1/.env", "A=1\nTZ=UTC\n");
    for (const char* c : {". ./.env && pytest", "set -a; source .env; pytest", "export $(cat .env | xargs) && pytest", "env $(grep -v '^#' .env | xargs) pytest", "pipenv run pytest"})
        CHECK(zone(std::string("cd e1 && ") + c) == "e1/.env");
    for (const char* c : {". ./env.sh && pytest", "pytest", "uv run --env-file .env pytest", "node --env-file=.env --test"}) CHECK(zone(std::string("cd e1 && ") + c).empty());

    const std::string r = "Rscript -e 'testthat::test_dir(\"tests/testthat\")'";
    int at = 0;
    auto setup = [&](const std::string& text) {
        const std::string dir = "t" + std::to_string(++at);
        write(dir + "/tests/testthat/setup-a.R", text);
        return by("cd " + dir + " && " + r);
    };
    for (const char* t : {"x <- 1\nSys.setenv(A = \"1\", TZ = \"UTC\")\n", "Sys.setenv(\n  \"TZ\" = \"UTC\"\n)\n", "Sys.unsetenv(\"TZ\")", "withr::local_timezone(\"UTC\", teardown_env())\n",
                          "withr::local_envvar(c(TZ = \"UTC\"), .local_envir = testthat::teardown_env())\n"})
        CHECK(!setup(t).zone.empty());
    for (const char* t : {"if (Sys.getenv(\"TZ\") == \"\") Sys.setenv(TZ = \"UTC\")\n", "Sys.setenv(TZ = Sys.getenv(\"TZ\", \"UTC\"))\n", "utc <- function() {\n  Sys.setenv(TZ = \"UTC\")\n}\n",
                          "Sys.setenv(MY_TZ = \"UTC\")\n# Sys.setenv(TZ = \"UTC\")\n", "withr::local_timezone(\"UTC\")\n", "Sys.setenv(TZ = \"UTC\""})
        CHECK(setup(t).zone.empty());
    CHECK(setup("Sys.setlocale(\"LC_ALL\", \"C\")\n").language == "t12/tests/testthat/setup-a.R" && setup("Sys.setlocale(\"LC_ALL\", \"\")\n").language.empty());

    const std::string much(400000, 'x');
    write("l/CMakeLists.txt", "set(a \"" + much + "\")\nset_tests_properties(a PROPERTIES ENVIRONMENT TZ=UTC)\n");
    write("l/noxfile.py", "a = '" + much + "'\nos.environ['TZ'] = 'UTC'\n");
    write("l/justfile", "a := '" + much + "'\ntest:\n    TZ=UTC pytest\n");
    write("l/tests/testthat/setup.R", "a <- '" + much + "'\nSys.setenv(A = '" + much + "')\nSys.setenv(TZ = 'UTC')\n");
    write("l/.cargo/config.toml", "a = '" + much + "'\n[env]\nTZ = { value = 'UTC', force = true }\n");
    for (const std::string& c : {std::string("ctest --test-dir build"), std::string("nox"), std::string("just"), r, std::string("cargo test")}) CHECK(!zone("cd l && " + c).empty());
}

// Presets of CMake, Meson, modules of just and scripts of a Pipfile. Compared with the real tools before 2.5.3.
static void set_by_more_tools() {
    CHECK(parse_json(R"({"a": [1, {"b": "c\"\n"}], "d": null, "e": true})")["a"].inside[1].second["b"].text == "c\"\n");
    CHECK(parse_json(R"({"d": null})")["d"].null && parse_json("{\"a\": 1").null && parse_json("[1, 2] 3").null && parse_json("").null && parse_json(std::string(100000, '[')).null);

    const TempDir tmp;
    auto write = [&](const std::string& file, const std::string& text) {
        std::filesystem::create_directories((tmp.path() / file).parent_path());
        std::ofstream(tmp.path() / file) << text;
    };
    auto by = [&](const std::string& c) { return pinned_by_files({"sh", "-c", c}, tmp.path()); };
    auto zone = [&](const std::string& c) { return by(c).zone; };

    int at = 0;
    auto preset = [&](const std::string& tests, const std::string& configure = "", const std::string& command = "ctest --preset t") {
        const std::string dir = "p" + std::to_string(++at);
        write(dir + "/CMakePresets.json", R"({"version": 6, "configurePresets": [{"name": "d", "binaryDir": "${sourceDir}/out/${presetName}")" + configure + R"(}], "testPresets": [)" + tests +
              R"(], "buildPresets": [{"name": "bt", "configurePreset": "d", "targets": ["test"]}], "workflowPresets": [{"name": "w", "steps": [{"type": "configure", "name": "d"}, {"type": "test", "name": "t"}]}]})");
        write(dir + "/out/d/CTestTestfile.cmake", "add_test(a \"true\")\n");
        return zone("cd " + dir + " && " + command) == dir + "/CMakePresets.json";
    };
    const std::string t = R"({"name": "t", "configurePreset": "d")", utc = R"(, "environment": {"TZ": "UTC"})", ours = R"(, "environment": {"TZ": "$penv{TZ}"})", null = R"(, "environment": {"TZ": null})";
    const std::string u = R"({"name": "u", "hidden": true)" + utc + "}, ", o = R"({"name": "o", "hidden": true)" + ours + "}, ";
    CHECK(preset(t + utc + "}") && preset(t + utc + "}", "", "ctest --preset=t") && preset(t + "}", utc) && preset(u + t + R"(, "inherits": "u"})") && preset(u + o + t + R"(, "inherits": ["u", "o"]})"));
    CHECK(!preset(t + "}") && !preset(t + ours + "}", utc) && !preset(t + null + "}", utc) && !preset(t + R"(, "inheritConfigureEnvironment": false})", utc) && !preset(u + t + null + R"(, "inherits": "u"})"));
    CHECK(!preset(u + o + t + R"(, "inherits": ["o", "u"]})") && !preset(o + t + R"(, "inherits": "o"})", utc) && !preset(t + utc + "}", "", "ctest --test-dir out/d") && !preset(t + utc + "}", "", "ctest --preset x"));
    CHECK(preset(t + utc + "}", "", "cmake --workflow --preset w") && !preset(t + "}", "", "cmake --workflow --preset=w") && preset(t + "}", utc, "cmake --build --preset bt") && !preset(t + utc + "}", "", "cmake --build --preset bt"));
    CHECK(!preset(R"({"name": "t", "inherits": ["t", "t"]})"));  // it names itself
    write("i/CMakePresets.json", R"({"version": 6, "include": ["more/p.json", "CMakePresets.json"]})");
    write("i/more/p.json", R"({"version": 6, "configurePresets": [{"name": "d", "binaryDir": "b"}], "testPresets": [{"name": "t", "configurePreset": "d", "environment": {"TZ": "UTC", "LC_ALL": "C"}}]})");
    write("i/CMakeUserPresets.json", R"({"version": 6, "testPresets": [{"name": "u", "inherits": "t", "environment": {"TZ": "Asia/Seoul"}}]})");
    CHECK(zone("cd i && ctest --preset t") == "i/more/p.json" && by("cd i && ctest --preset t").language == "i/more/p.json" && zone("cd i && ctest --preset u") == "i/CMakeUserPresets.json");
    // The build folder of the preset, and only the tests it runs
    write("f/CMakePresets.json", R"({"version": 6, "configurePresets": [{"name": "d", "binaryDir": "b"}], "testPresets": [{"name": "t", "configurePreset": "d"}, {"name": "o", "inherits": "t", "filter": {"exclude": {"name": "^a"}}}]})");
    write("f/b/CTestTestfile.cmake", "set_tests_properties(a PROPERTIES ENVIRONMENT TZ=UTC)\n");
    CHECK(zone("cd f && ctest --preset t") == "f/b/CTestTestfile.cmake" && zone("cd f && ctest --preset o").empty());

    // As Meson 1.3 writes it
    write("m/meson.build", "project('x')\nsubdir('t')\nmeson.add_devenv({'TZ': 'UTC'})\n");
    write("m/t/meson.build", "e = environment()  # (\ne.set('TZ',\n  'UTC')\nadd_test_setup('ci', env: e)\nadd_test_setup('o', env: ['MY_TZ=1'])\ntest('a', s, env: ['TZ=UTC'])\n");
    write("m/b/meson-info/meson-info.json", R"({"directories": {"source": ")" + (tmp.path() / "m").string() + R"("}})");
    write("m/b/meson-info/intro-tests.json", R"([{"cmd": ["s"], "env": {"TZ": "UTC"}, "name": "a", "suite": ["x:one", "x:two"]}, {"cmd": ["s"], "env": {"A": "1"}, "name": "b", "suite": ["x"]}])");
    for (const char* c : {"", " a", " 'a*'", " x:a", " x:", " --suite two", " --suite=x:one", " --suite x", " b --setup ci", " b --setup=x:ci"}) CHECK(zone(std::string("cd m && meson test -C b") + c) == "m/meson.build");
    for (const char* c : {" b", " x:b", " y:a", " --suite three", " --no-suite one", " --exclude a", " -j 2 b", " b --setup o", " --suite x:three"}) CHECK(zone(std::string("cd m && meson test -C b") + c).empty());
    CHECK(zone("ninja -C m/b test") == "m/meson.build" && zone("cd m/b && meson test") == "m/meson.build" && zone("ninja -C m/b").empty() && zone("cd m && meson compile -C b").empty());
    auto meson = [&](const std::string& text) {
        const std::string dir = "n" + std::to_string(++at);
        write(dir + "/meson.build", text);
        return !zone("cd " + dir + " && meson setup b && meson test -C b").empty();
    };
    CHECK(meson("test('a', s, env: 'TZ=UTC')") && meson("test('a', s, env: {'TZ': 'UTC'})") && meson("e = environment({'TZ' : 'UTC'})\ntest('a', s,\n  env : e)") && meson("e = ['A=1']\ne += ['TZ=UTC']\ntest('a', s, env: e)"));
    CHECK(!meson("e = environment()\ne.unset('TZ')\ntest('a', s, env: e)") && meson("add_test_setup('ci', env: ['TZ=UTC'], is_default: true)\ntest('a', s)"));
    CHECK(!meson("# TZ=UTC\nmessage('TZ=UTC')\ne = ['TZ=UTC']\ntest('a', s)") && !meson("add_test_setup('ci', env: ['TZ=UTC'])\ntest('a', s)") && !meson("x = '''TZ=UTC\ntest('a', s)"));

    write("j/justfile", "mod foo # x\nmod? bar 'x/y.just'\nmod dir \"x\"\nunexport TZ\ntest: foo::test\nfree x=':':\n    pytest\n");
    write("j/foo.just", "mod deep 'x/y.just'\nfirst:\n    pytest\ntest:\n    TZ=UTC pytest\n");
    write("j/x/y.just", "export TZ := \"UTC\"\ntest:\n    pytest\n");
    write("j/x/Justfile", "set dotenv-override\ntest:\n    pytest\n");
    write("j/.env", "TZ=UTC\n");
    CHECK(zone("cd j && just foo::test") == "j/foo.just" && zone("cd j && just foo test") == "j/foo.just" && zone("cd j && just foo").empty() && zone("cd j && just bar::test") == "j/x/y.just");
    CHECK(zone("cd j && just foo::deep::test") == "j/x/y.just" && zone("cd j && just dir test") == "j/.env" && zone("cd j && just x/test") == "j/.env" && zone("cd j && just free") == "j/justfile");
    write("k/justfile", "export TZ := \"UTC\"\nmod foo\nmod own\n");
    write("k/foo/mod.just", "test:\n    pytest\n");
    write("k/own.just", "export TZ := env(\"TZ\", \"UTC\")\ntest:\n    pytest\n");
    CHECK(zone("cd k && just foo::test") == "k/justfile" && zone("cd k && just own::test").empty());
    write("k2/justfile", "mod foo\ntest: foo::test\nother:\n    pytest\n");
    write("k2/foo.just", "export TZ := \"UTC\"\ntest:\n    pytest\n");
    CHECK(zone("cd k2 && just test") == "k2/foo.just" && zone("cd k2 && just other").empty());

    write("v/Pipfile", "[packages]\ntest = \"*\"\n[scripts]\ninline = \"TZ=UTC pytest\"\nsh = \"sh -c \\\"export TZ=UTC; pytest\\\"\"\nlist = [\n  'true',  # ]\n  'env TZ=UTC pytest',\n]\n\"three\" = '''TZ=UTC pytest'''\n"
          "test = \"pytest\"\nkeeps = \"sh -c 'TZ=${TZ:-UTC} pytest'\"\ncall = {call = \"m:f('TZ=UTC')\"}\nenv = \"env TZ=UTC\"\n[requires]\nlate = \"TZ=UTC pytest\"\n");
    for (const char* c : {"inline", "sh", "list", "three", "env pytest"}) CHECK(zone(std::string("cd v && pipenv run ") + c) == "v/Pipfile" && zone(std::string("cd v/sub && pipenv run ") + c) == "v/Pipfile");
    for (const char* c : {"run test", "run keeps", "run call", "run late", "run pytest", "install inline"}) CHECK(zone(std::string("cd v && pipenv ") + c).empty());
    write("v3/noxfile.py", "import nox\n@nox.session\ndef tests(session):\n    session.run(\"nox\")\n    session.run(\"pytest\", env={\"TZ\": \"UTC\"})\n");
    CHECK(zone("cd v3 && nox") == "v3/noxfile.py");
    write("v2/Pipfile", "[scripts]\nt = \"pipenv run t\"\n");  // calls itself
    CHECK(zone("cd v2 && pipenv run t").empty());
    CHECK(!meson("subdir('.')\nsubdir('.')\nsubdir('.')\nsubdir('.')\nsubdir('.')\nsubdir('.')\ntest('a', s)"));
    write("w/Pipfile", "");
    write("w/.env", "TZ=UTC\n");
    write("w2/Pipfile", "");
    write("w2/sub/.env", "TZ=UTC\n");
    CHECK(zone("cd w/sub && pipenv run pytest") == "w/.env" && zone("cd w2/sub && pipenv run pytest").empty());

    const std::string much(400000, 'x');
    write("l/CMakePresets.json", R"({"a": ")" + much + R"(", "testPresets": [{"name": "t", "environment": {"TZ": "UTC"}}]})");
    write("l/meson.build", "a = '" + much + "'\ntest('a', s, env: ['TZ=UTC'])\n");
    write("l/Pipfile", "[scripts]\na = \"" + much + "\"\nt = \"TZ=UTC pytest\"\n");
    write("l/justfile", "mod foo\n" + much + "\n");
    write("l/foo.just", "a:\n    TZ=UTC pytest\n");
    for (const char* c : {"ctest --preset t", "meson test", "pipenv run t", "just foo::a"}) CHECK(!zone(std::string("cd l && ") + c).empty());
    CHECK(zone("cd l && pipenv run a").empty());
}

// Settings of tox in TOML, projects of Jest and Vitest, targets of Nx. Compared with the real tools before 2.5.4.
static void toml_and_projects() {
    const Json t = parse_toml("a = 1 # x\n[b.\"c.d\"]\ne.f = 'g'\nh = [\n  \"i\", # ]\n  { j = \"k\\n\" },\n]\n[[l]]\nm = '''\nn\n'''\n[[l]]\nm = 2\n");
    CHECK(t["a"].text == "1" && t["b"]["c.d"]["e"]["f"].text == "g" && t["b"]["c.d"]["h"].inside[1].second["j"].text == "k\n" && t["l"].inside[0].second["m"].text == "n\n" && t["l"].inside[1].second["m"].text == "2");
    for (const char* broken : {"a = [", "a = {", "a = {b", "[", "[[a", "a = \"", "= 1", "a.", "a = {b = [}", "\"", "a = '''", "[a]\n[[a]]\nb = 1\n[a.c]\n"}) CHECK(!parse_toml(broken).null);
    CHECK(!parse_toml("a = " + std::string(100000, '[')).null && !parse_toml(std::string(100000, 'a') + " = 1").null);
    CHECK(parse_json("{ // x\n \"a\": [1, 2,], /* y */ }")["a"].inside.size() == 2 && parse_json("{\"a\": 1, , }").null && parse_json("/*").null && parse_json("//").null);

    const TempDir tmp;
    auto write = [&](const std::string& file, const std::string& text) {
        std::filesystem::create_directories((tmp.path() / file).parent_path());
        std::ofstream(tmp.path() / file) << text;
    };
    auto by = [&](const std::string& c) { return pinned_by_files({"sh", "-c", c}, tmp.path()); };
    auto zone = [&](const std::string& c) { return by(c).zone; };

    int at = 0;
    auto tox = [&](const std::string& text, const std::string& command = "tox", const std::string& file = "tox.toml") {
        const std::string dir = "x" + std::to_string(++at);
        write(dir + "/" + file, text);
        write(dir + "/x.env", "TZ=UTC\n");
        write(dir + "/sub/conftest.py", "import os, time\nos.environ['TZ'] = 'UTC'\ntime.tzset()\n");
        const std::string found = zone("cd " + dir + " && " + command);
        CHECK(found.empty() || found.rfind(dir + "/", 0) == 0);
        return !found.empty();
    };
    const std::string base = "env_list = [\"py\"]\n[env_run_base]\ncommands = [[\"pytest\"]]\n";
    for (const char* set : {"set_env = { TZ = \"UTC\" }\n", "set_env.TZ = \"UTC\"\n", "[env_run_base.set_env]\nTZ = \"UTC\"\n", "[env.py]\nset_env.TZ = \"UTC\"\n", "set_env = [{ A = \"1\" }, { TZ = \"UTC\" }]\n", "set_env = '''\nTZ=UTC\n'''\n",
                            "set_env = { file = \"x.env\" }\n", "set_env = { replace = \"ref\", of = [\"env\", \"x\", \"set_env\"] }\n[env.x]\nset_env.TZ = \"UTC\"\n", "set_env.TZ = { value = \"UTC\", marker = \"a\" }\n",
                            "[env.py]\nbase = [\"env_run_base\", \"x\"]\n[env.x]\nset_env.TZ = \"UTC\"\n", "disallow_pass_env = [\"T*\"]\n", "change_dir = \"{tox_root}/sub\"\n", "[env.py]\ncommands = [[\"env\", \"TZ=UTC\", \"pytest\"]]\n"})
        CHECK(tox(base + set));
    for (const char* set : {"", "[env.o]\nset_env.TZ = \"UTC\"\n", "set_env.TZ = \"UTC\"\n[env.py]\nset_env.A = \"1\"\n", "set_env.TZ = { replace = \"env\", name = \"TZ\", default = \"UTC\" }\n", "set_env.TZ = \"{env:TZ:UTC}\"\n",
                            "[env.py]\nbase = [\"py\"]\n", "set_env = { replace = \"ref\", of = [\"env_run_base\", \"set_env\"] }\n"})
        CHECK(!tox(base + set));
    CHECK(tox(base + "[env.o]\nset_env.TZ = \"UTC\"\n", "tox -e o") && tox(base + "[env_base.t]\nfactors = [[\"a\"]]\nset_env.TZ = \"UTC\"\n", "tox -e t-a") && tox(base + "[env.\"3.13\"]\nset_env.TZ = \"UTC\"\n", "tox -e 3.13"));
    CHECK(tox("[tool.tox.env_run_base]\nset_env.TZ = \"UTC\"\n", "tox", "pyproject.toml") && !tox("[tool.other]\nset_env.TZ = \"UTC\"\n", "tox", "pyproject.toml"));
    CHECK(tox("[tool.tox]\nlegacy_tox_ini = \"\"\"\n[testenv]\nset_env =\n    TZ = UTC\n\"\"\"\n", "tox", "pyproject.toml"));
    // tox.ini comes first, then setup.cfg, pyproject.toml and tox.toml.
    write("o/tox.toml", "env_run_base.set_env.TZ = \"UTC\"\n");
    write("o/pyproject.toml", "[project]\nname = \"x\"\n");
    CHECK(zone("cd o && tox") == "o/tox.toml");
    write("o/pyproject.toml", "[tool.tox]\nenv_list = [\"py\"]\n");
    CHECK(zone("cd o && tox").empty() && zone("cd o && tox -c tox.toml") == "o/tox.toml");

    const std::string ini = "[tox]\nenv_list = py\n[testenv]\n";
    for (const auto& [line, env, set] : {std::tuple("a: TZ=UTC", "py-a", true), {"a: TZ=UTC", "a-py", true}, {"a: TZ=UTC", "py-c", false}, {"a,b: TZ=UTC", "py-b", true}, {"!a: TZ=UTC", "py-a", false}, {"!a: TZ=UTC", "py-c", true}, {"a-b: TZ=UTC", "py-a-b", true},
                                         {"a-b: TZ=UTC", "py-a", false}, {"{a,b}: TZ=UTC", "py-b", true}, {"py3{12,13}: TZ=UTC", "py313", true}, {"py3{12,13}: TZ=UTC", "py", false}, {"py-!a: TZ=UTC", "py-c", true}, {"a: TZ={env:TZ:UTC}", "py-a", false},
                                         {"file|x.env", "py", true}})
        CHECK(tox(ini + "set_env =\n    " + line + "\n", std::string("tox -e ") + env, "tox.ini") == set);
    CHECK(tox("[tox]\nenv_list = o, py-{a,b}\n[testenv]\nset_env =\n    b: TZ=UTC\n", "tox", "tox.ini") && !tox("[tox]\nenv_list = o, py-{a,c}\n[testenv]\nset_env =\n    b: TZ=UTC\n", "tox", "tox.ini"));
    CHECK(tox(ini + "[testenv:py-{a,b}]\nset_env = TZ=UTC\n", "tox -e py-b", "tox.ini") && tox(ini + "disallow_pass_env = TZ\n", "tox", "tox.ini") && tox(ini + "commands =\n    !a: env TZ=UTC pytest\n", "tox", "tox.ini"));
    CHECK(tox(ini + "commands = env TZ=UTC pytest\n[testenv:py]\ncommands = {[testenv]commands}\n", "tox", "tox.ini") && tox(ini + "[testenv:x]\nset_env = TZ=UTC\n[testenv:py]\nbase = testenv:x, testenv\n", "tox", "tox.ini"));
    CHECK(tox("[tox:tox]\nenvlist = py\n[testenv]\nsetenv = TZ=UTC\n", "tox", "setup.cfg"));
    write("e/tox.ini", "[tox]\nenv_list = py3{12,13}\n[testenv]\n");
    write("e2/tox.toml", "env_list = [\"a\"]\n[env.b]\npass_env = [\"X\"]\n");
    CHECK((by("cd e && tox").tox == std::vector<std::string>{"py312", "py313"}) && (by("cd e2 && tox").tox == std::vector<std::string>{"b", "a"}) && (by("cd e && tox -e a+b,c").tox == std::vector<std::string>{"c"}) && by("pytest").tox.empty());

    const std::string set = "process.env.TZ = 'UTC'\n", js = set + "module.exports = {}\n";
    auto jest = [&](const std::string& config, const std::string& file, const std::string& text, const std::string& command = "jest") {
        const std::string dir = "j" + std::to_string(++at);
        if (!config.empty()) write(dir + "/jest.config.js", "module.exports = " + config + "\n");
        write(dir + "/packages/a/package.json", "{\"name\": \"a\"}");
        write(dir + "/" + file, text);
        return !zone("cd " + dir + " && " + command).empty();
    };
    for (const char* list : {"{ projects: ['<rootDir>/packages/*'] }", "{ projects: ['packages/a'] }", "{ projects: ['./packages/{a,b}'] }", "{ projects: ['packages/*/jest.config.js'] }", "{ projects: ['<rootDir>/packages/a/jest.config.js'] }", "{ projects: ['packages/!(b)'] }"})
        CHECK(jest(list, "packages/a/jest.config.js", js));
    CHECK(!jest("{ projects: ['packages/b'] }", "packages/a/jest.config.js", js) && !jest("{ projects: ['packages/*', '!packages/a'] }", "packages/a/jest.config.js", js) && !jest("{ roots: ['packages/*'] }", "packages/a/jest.config.js", js));
    CHECK(jest("{ projects: ['packages/*'] }", "packages/a/package.json", R"({"jest": {"globalSetup": "../../g.js"}})") == false && jest("", "packages/a/jest.config.js", js, "jest --projects packages/a packages/b") && jest("", "packages/a/jest.config.js", js, "jest --projects=packages/a"));
    CHECK(jest("{ projects: [{ displayName: 'x', rootDir: 'packages/a', globalSetup: '<rootDir>/s.js' }] }", "packages/a/s.js", set) && jest("{ globalSetup: '<rootDir>/s.js' }", "s.js", set) && !jest("{ setupFiles: ['./s.js'] }", "s.js", set));

    auto vitest = [&](const std::string& root, const std::string& file, const std::string& config, const std::string& command = "vitest run") {
        const std::string dir = "v" + std::to_string(++at);
        write(dir + "/vitest.config.js", "export default defineConfig({ test: " + root + " })\n");
        write(dir + "/packages/a/package.json", "{\"name\": \"a\"}");
        write(dir + "/" + file, config);
        return !zone("cd " + dir + " && " + command).empty();
    };
    const std::string env = "export default defineConfig({ test: { env: { TZ: 'UTC' } } })\n", named = "export default defineConfig({ test: { name: 'pa', env: { TZ: 'UTC' } } })\n";
    CHECK(vitest("{ projects: ['packages/*'] }", "packages/a/vitest.config.ts", env) && !vitest("{ projects: ['packages/*', '!packages/a'] }", "packages/a/vitest.config.ts", env) && vitest("{ projects: ['packages/a/vitest.{unit,e2e}.config.ts'] }", "packages/a/vitest.unit.config.ts", env));
    for (const auto& [option, in] : {std::pair("--project pa", true), {"--project=p*", true}, {"--project other", false}, {"--project '!pa'", false}, {"--project '!other'", true}})
        CHECK(vitest("{ projects: ['packages/a/vitest.config.ts'] }", "packages/a/vitest.config.ts", named, std::string("vitest run ") + option) == in);
    CHECK(vitest("{ projects: ['packages/*'] }", "packages/a/vitest.config.ts", env, "vitest --project a") && vitest("{ projects: [{ test: { name: 'x', root: 'packages/a', setupFiles: ['./s.js'] } }] }", "packages/a/s.js", set));
    write("w3/vitest.workspace.ts", "export default defineWorkspace([\n  'packages/*'])\n");
    write("w3/packages/a/vitest.config.ts", env);
    CHECK(!zone("cd w3 && vitest").empty());
    write("w3/node_modules/vitest/package.json", R"({"version": "4.0.1"})");
    CHECK(zone("cd w3 && vitest").empty());

    write("nx/nx.json", R"({"plugins": ["@nx/jest/plugin", {"plugin": "@nx/vitest", "options": {"testTargetName": "vt"}}], "targetDefaults": {"def": {"options": {"env": {"TZ": "UTC"}}}}})");
    write("nx/apps/a/project.json", R"({
      // a comment
      "name": "a", "implicitDependencies": ["@x/b"], "targets": {
        "cmd": {"command": "TZ=UTC node t.js"}, "free": {"command": "node t.js"},
        "opt": {"executor": "x:y", "options": {"commands": ["true", {"command": "TZ=UTC node t.js"}]}},
        "env": {"executor": "x:y", "options": {"command": "node t.js", "env": {"TZ": "UTC"}}},
        "conf": {"executor": "x:y", "options": {"command": "node t.js"}, "configurations": {"ci": {"env": {"TZ": "UTC"}}}},
        "conf2": {"executor": "x:y", "options": {"command": "node t.js"}, "configurations": {"ci": {"env": {"TZ": "UTC"}}}, "defaultConfiguration": "ci"},
        "def": {"command": "node t.js"}, "exec": {"executor": "nx:run-commands", "options": {"command": "node t.js"}}, "own": {"executor": "nx:run-commands", "options": {"command": "node t.js", "env": {"A": "1"}}},
        "needs": {"command": "node t.js", "dependsOn": ["cmd"]}, "all": {"executor": "nx:noop", "dependsOn": ["cmd", "all"]}, "up": {"executor": "nx:noop", "dependsOn": ["^unit"]},
        "jest": {"executor": "@nx/jest:jest", "options": {"jestConfig": "{projectRoot}/jest.config.js"}}, "cwd": {"executor": "x:y", "options": {"command": "sh t.sh", "cwd": "{projectRoot}"}},
      },
    })");
    write("nx/apps/a/jest.config.js", js);
    write("nx/apps/a/t.sh", "TZ=UTC node t.js\n");
    write("nx/apps/b/package.json", R"({"name": "@x/b", "scripts": {"unit": "TZ=UTC node t.js"}, "nx": {"targets": {"free": {"command": "TZ=UTC node t.js"}}}})");
    write("nx/apps/c/package.json", R"({"name": "c"})");
    write("nx/apps/c/vitest.config.ts", env);
    for (const char* c : {"nx cmd a", "nx run a:opt", "nx env a", "nx run a:conf:ci", "nx conf a -c ci", "nx conf a --configuration=ci", "nx conf2 a", "nx def a", "nx needs a", "nx all a", "nx up a", "nx jest a", "nx cwd a", "nx test a", "nx vt c", "nx free b", "nx unit @x/b",
                          "nx run-many -t free", "nx run-many --targets=lint,cmd --projects=a", "nx affected -t cmd", "cd apps/a && nx cmd", "cd apps/a && nx run a:cmd"})
        CHECK(!zone(std::string("cd nx && ") + c).empty());
    for (const char* c : {"nx free a", "nx conf a", "nx own a", "nx needs a --excludeTaskDependencies", "nx cmd b", "nx vt a", "nx test c", "nx run-many -t free -p a", "nx run-many -t free --exclude=@x/b", "cd apps/a && nx free", "nx reset"}) CHECK(zone(std::string("cd nx && ") + c).empty());

    CHECK(tox_too_old("4.11.0") && tox_too_old("4.2.8") && !tox_too_old("4.11.1") && !tox_too_old("4.23.2") && !tox_too_old("3.28.0") && !tox_too_old("5.0") && !tox_too_old(""));

    const std::string much(400000, 'x');
    write("l/tox.toml", "a = \"" + much + "\"\n[env_run_base]\nset_env.TZ = \"UTC\"\n");
    write("l/jest.config.js", "const a = '" + much + "'\nmodule.exports = { projects: ['p'], setupFiles: ['" + much + "'] }\n");
    write("l/p/jest.config.js", js);
    write("l/nx.json", "{\"a\": \"" + much + "\"}");
    write("l/project.json", "{\"name\": \"l\", \"b\": \"" + much + "\", \"targets\": {\"t\": {\"command\": \"TZ=UTC x\"}}}");
    for (const char* c : {"tox", "jest", "nx t l"}) CHECK(!zone(std::string("cd l && ") + c).empty());
}

// Rules of make with a %, tasks of Rake, and an "include" of CMake presets with a variable. Compared with the real tools before 2.5.5.
static void patterns_and_tasks() {
    const TempDir tmp;
    auto write = [&](const std::string& file, const std::string& text) {
        std::filesystem::create_directories((tmp.path() / file).parent_path());
        std::ofstream(tmp.path() / file) << text;
    };
    auto by = [&](const std::string& c) { return pinned_by_files({"sh", "-c", c}, tmp.path()); };
    int at = 0;
    auto pins = [&](const std::string& name, const std::string& text, const std::string& command) {
        const std::string dir = name + std::to_string(++at);
        write(dir + "/" + name, text);
        return by("cd " + dir + " && " + command).zone == dir + "/" + name;
    };
    auto make = [&](const std::string& text, const std::string& target = "") { return pins("Makefile", text, "make " + target); };
    const std::string utc = "\tTZ=UTC pytest\n", ours = "\tpytest\n";
    CHECK(make("test-%:\n" + utc, "test-a") && !make("test-%:\n" + ours + "run-%:\n" + utc, "test-a") && make("all: test-a\ntest-%:\n" + utc) && make("%:\n" + utc, "a"));
    CHECK(make("T = a b\nall: $(T:%=test-%)\ntest-%:\n" + utc) && make("T = a.c\nall: ${T:.c=.run}\n%.run:\n" + utc) && make("P = t\nT = a\nall: $(T:%=$(P)-%)\nt-%:\n" + utc));
    // Static pattern rules
    CHECK(make("T = test-a\nall: $(T)\n$(T): test-%:\n" + utc) && make("all: test-a\ntest-a: test-%: run-%\nrun-a:\n" + utc) && !make("all: test-a\ntest-a: test-%: run-%\nrun-a:\n" + ours + "run-b:\n" + utc));
    // The shortest stem, then the order. Rules whose needs cannot be made do not count.
    CHECK(make("%-unit:\n" + ours + "test-u%:\n" + utc, "test-unit") && !make("t%-ab:\n" + ours + "tx%ab:\n" + utc, "tx-ab") && !make("test-%: %.none\n" + utc + "test%:\n" + ours, "test-a"));
    CHECK(make("%.a: %.b\n" + utc + "%.b:\n\ttouch $@\n", "x.a") && !make("test-%:\n" + utc + "test-a:\n" + ours, "test-a") && make("test-%:\n" + utc + "test-a: b\nb:\n\ttrue\n", "test-a"));
    CHECK(!make("test-%:\n" + utc + "test-%:\n" + ours, "test-a") && !make(".PHONY: test-a\ntest-%:\n" + utc + "test-a:\n", "test-a") && make("t/test-%:\n" + utc, "t/test-a") && make("test-%:\n" + utc, "t/test-a"));
    CHECK(make("test-%:\n\t$(MAKE) $*\na:\n" + utc + "b:\n" + ours, "test-a") && make("test-%:\n\t$(MAKE) x-$@\nx-test-a:\n" + utc, "test-a") && make("t/%:\n\t$(MAKE) $(*F)\na:\n" + utc, "t/x/a"));
    CHECK(!make("test-%:\n\t$(MAKE) $*\na:\n" + utc + "b:\n" + ours, "test-b") && !make("test-%:\n\tTZ=$$TZ pytest\n", "test-a"));
    // "%:" does not count next to another pattern with the right name, nor for something in between.
    CHECK(!make("%:\n" + utc + "test-%: x\n" + ours, "test-a") && make("t: u-a\n%: ;\n%-a: a b\n" + ours + "b: ;\nx-%: run\n" + ours + "u-%: x-%\n" + utc + "run: ;\n", "t"));
    // Variables of a pattern or a target, which also hold for what it needs
    CHECK(make("test-%: export TZ = UTC\ntest-a:\n" + ours, "test-a") && !make("test-%: export TZ ?= UTC\ntest-a:\n" + ours, "test-a") && !make("test-%: export TZ = UTC\nrun:\n" + ours, "run"));
    CHECK(make("all: E = TZ=UTC\nall: test\ntest:\n\t$(E) pytest\n") && !make("all: test\nx: E = TZ=UTC\ntest:\n\t$(E) pytest\n") && make(".DEFAULT:\n" + utc, "a"));
    // "make a; make b" makes "run" twice, each time with other variables.
    CHECK(make("a: run\nb: E = TZ=UTC\nb: run\nrun:\n\t$(E) pytest\n", "a; make b") && make("test-%: x ;\nx:\n" + utc, "test-a"));
    CHECK(!make(": test-%:\n&: a\n$(X)&: b\ntest-% test-%:\n" + ours + "%-x: %-x-x\n\ttrue\nT = a$(T:%=test-%)\nall: $(T) q-x\n", "all " + std::string(5000, 'a')));  // cut off, or without end
    CHECK(!make("test-%:\n\t$(MAKE) test-$@$*a\n", "test-a"));  // a name that doubles each time
    const auto start = std::chrono::steady_clock::now();
    make("T = a:.${T:.c=.r*un}=U: ${T:.c=.r*un}=UTC p\n%.run::.c=\n" + utc + "all: ${T:.c=.r*un}=U: ${T:.c=.r*un}=UTC p\n%.run::\n" + utc);  // and a variable that does
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(20));
    CHECK(make("ifndef RSE_NO\ntest-%:\n" + utc + "else\ntest-%:\n" + ours + "endif\n", "test-a") && !make("ifdef RSE_NO\ntest-%:\n" + utc + "else\ntest-%:\n" + ours + "endif\n", "test-a") && make("E =\ntest-%:\n\t$(E) pytest\n", "E=TZ=UTC test-a"));
    CHECK(make("a: TZ ?= UTC\nb:\n" + ours, "b") && !make("a: export TZ ?= UTC\nb:\n" + ours, "b") && make("%-a: TZ ?= UTC\nt-a:\n" + ours, "t-a") && !make("%-a: TZ ?= UTC\nb:\n" + ours, "b"));
    CHECK(make("a:\n\tenv -i A=b pytest\n") && make("a:\n\tenv -u A -i pytest\n") && make("a:\n\tunset A TZ; pytest\n") && !make("a:\n\tunset A; pytest\n") && !make("a:\n\tenv A=b pytest -i\n") && !make("a:\n\tenv -u A pytest\n"));
    write("mk/Makefile", "D = more\ninclude $(D)/*.mk\ntest:\n" + ours);
    write("mk/more/zone.mk", "export TZ = UTC\n");
    CHECK(by("make -C mk test").zone == "mk/Makefile");

    auto rake = [&](const std::string& text, const std::string& tasks = "") { return pins("Rakefile", text, "rake " + tasks); };
    auto task = [](const std::string& name, const std::string& line) { return "task " + name + " do\n  " + line + "\nend\n"; };
    const std::string sh = "sh 'TZ=UTC rspec'", plain = "sh 'rspec'", zone = "ENV['TZ'] = 'UTC'";
    CHECK(rake(task(":default", sh)) && !rake(task(":default", plain) + task(":x", sh)) && rake(task(":default", plain) + task(":x", sh), "x") && rake("task(:default) { sh 'TZ=UTC rspec' }\n"));
    CHECK(rake(task(":zone", zone) + task("default: :zone", plain)) && !rake(task(":zone", zone) + task(":default", plain)) && rake(task(":zone", zone) + "task :default => [\n  :y,\n  'zone',\n]\ntask :y\n") && rake(task(":zone", zone) + "task default: %w[y zone]\n"));
    CHECK(rake(task(":x, [:a] => [:zone]", plain) + task(":zone", zone), "'x[1,2]'") && rake(task(":x", sh) + task(":default", "Rake::Task['x'].invoke")) && rake(task(":default", plain) + task(":zone", zone) + "Rake::Task[:default].enhance [:zone]\n"));
    for (const char* line : {"ENV['TZ'] = ENV['ZONE'] || 'UTC'", "ENV.update('TZ' => 'UTC')", "ENV.delete('TZ')", "system({ 'TZ' => 'UTC' }, 'rspec')", "`TZ=UTC rspec`", "sh %{TZ=UTC rspec}", "sh \"TZ=\\\"UTC\\\" rspec\"", "sh <<~SH\n    TZ=UTC rspec\n  SH",
                             "zone = 'UTC'\n  sh \"TZ=#{zone} rspec\"", "if true\n    ENV['TZ'] = 'UTC'\n  end", "sh 'env', 'TZ=UTC', 'rspec'", "%w[UTC].each { |z| ENV['TZ'] = z }"})
        CHECK(rake(task(":default", line)));
    for (const char* line : {"ENV['TZ'] ||= 'UTC'", "ENV['TZ'] = ENV.fetch('TZ', 'UTC')", "ENV['TZ'] = 'UTC' unless ENV['TZ']", "unless ENV['TZ']\n    ENV['TZ'] = 'UTC'\n  end", "puts 'TZ=UTC'", "# ENV['TZ'] = 'UTC'", "sh \"TZ=#{ENV[\"TZ\"]} rspec\"", "x = ENV['TZ'] == 'UTC'", "sh 'rspec' # TZ=UTC rspec"})
        CHECK(!rake(task(":default", line)));
    CHECK(rake("namespace :a do\n  task :x do\n    sh 'TZ=UTC rspec'\n  end\n  task y: :x\nend\n", "a:y") && !rake("namespace :a do\n  task :x do\n    sh 'TZ=UTC rspec'\n  end\nend\ntask :x\n", "x"));
    CHECK(rake("namespace :a do\n  task x: :x\nend\n" + task(":x", sh), "a:x"));  // the one outside
    CHECK(rake(task(":x", sh) + "namespace :a do\n  task(:x) { sh 'rspec' }\n  task(:y) { Rake::Task['x'].invoke }\nend\n", "a:y"));
    CHECK(rake("%w[a b].each do |n|\n  task \"test:#{n}\" do\n    sh 'TZ=UTC rspec'\n  end\nend\n", "test:a") && rake("C = 'TZ=UTC rspec'\n" + task(":default", "sh C")) && !rake("C = 'TZ=UTC rspec'\n" + task(":default", plain)));
    CHECK(rake("def zone\n  ENV['TZ'] = 'UTC'\nend\n" + task(":default", "zone")) && !rake("def zone\n  ENV['TZ'] = 'UTC'\nend\n" + task(":default", plain)) && rake("Rake::TestTask.new(:t) do |t|\n  ENV['TZ'] = 'UTC'\nend\n"));
    CHECK(!rake("=begin\nENV['TZ'] = 'UTC'\n=end\ntask :default\n__END__\nENV['TZ'] = 'UTC'\n") && rake(task(":x", "y = 'a' =~ /[\"'(]/") + task(":default", sh)) && rake("task :default\n", "TZ=UTC") && !rake("task a: :b\ntask b: :a\n", "a"));
    write("rk/Rakefile", "Dir.glob('tasks/*.rake').each { |f| load f }\n");
    write("rk/tasks/a.rake", task(":a", sh));
    write("rk/rakelib/b.rake", task(":b", "ENV['LC_ALL'] = 'C'"));
    write("rk/rakelib/c.rake", task(":c", "ENV['LC_ALL'] = 'C'") + task(":d", "sh 'rake c'") + task(":e", "puts `LC_ALL=C rspec`"));
    CHECK(by("cd rk && rake a; rake c").language == "rk/rakelib/c.rake" && by("cd rk && rake d").language == "rk/rakelib/c.rake" && by("cd rk && rake e").language == "rk/rakelib/c.rake");
    CHECK(by("cd rk/tasks && rake a").zone == "rk/tasks/a.rake" && by("cd rk && rake b").zone.empty() && by("rake -C rk b").language == "rk/rakelib/b.rake");

    auto preset = [&](int version, const std::string& include, const std::string& front = "") {
        const std::string dir = "p" + std::to_string(++at);
        write(dir + "/CMakePresets.json", "{\"version\": " + std::to_string(version) + ", \"include\": [\"" + include + "\"]}");
        write(dir + "/more/a.json", R"({"version": 7, "configurePresets": [{"name": "d", "binaryDir": "b"}], "testPresets": [{"name": "t", "configurePreset": "d", "environment": {"TZ": "UTC"}}]})");
        write(dir + "/more/$b.json", R"({"testPresets": [{"name": "t", "environment": {"TZ": "UTC"}}]})");
        return !by("cd " + dir + " && " + front + "ctest --preset t").zone.empty();
    };
    CHECK(preset(7, "$penv{IN}/a.json", "IN=more ") && preset(7, "$penv{IN}/a.json", "export IN=more; ") && !preset(7, "$penv{IN}/a.json", "IN=more true; ") && !preset(6, "$penv{IN}/a.json", "IN=more ") && preset(7, "more/a$penv{RSE_NOT_SET}.json"));
    CHECK(preset(9, "${sourceDir}/more/a.json") && preset(9, "${fileDir}/more/a.json") && preset(9, "${sourceParentDir}/${sourceDirName}/more/a.json") && !preset(8, "${sourceDir}/more/a.json"));
    CHECK(preset(9, "more/${dollar}b.json") && preset(6, "more/$b.json") && !preset(9, "more/${presetName}.json") && !preset(9, "$penv{"));
}

// Lists of projects that code puts together, targets that others need, pretest and posttest. Compared with the real tools before 2.5.6.
static void built_lists_and_needs() {
    const TempDir tmp;
    auto write = [&](const std::string& file, const std::string& text) {
        std::filesystem::create_directories((tmp.path() / file).parent_path());
        std::ofstream(tmp.path() / file) << text;
    };
    auto zone = [&](const std::string& c) { return pinned_by_files({"sh", "-c", c}, tmp.path()).zone; };
    int at = 0;
    const std::string set = "process.env.TZ = 'UTC'\n";
    auto jest = [&](const std::string& text, const std::string& file = "packages/a/jest.config.js", const std::string& other = "", const std::string& code = "") {
        const std::string dir = "j" + std::to_string(++at);
        write(dir + "/jest.config.js", text);
        write(dir + "/packages/b/jest.config.js", "module.exports = {}\n");
        write(dir + "/" + file, set + "module.exports = {}\n");
        if (!other.empty()) write(dir + "/" + other, code);
        return zone("cd " + dir + " && jest") == dir + "/" + file;
    };
    for (const char* list : {"['a'].map(n => `<rootDir>/packages/${n}`)", "['a'].map((n) => {\n    return 'packages/' + n;\n  })", "require('fs').readdirSync('packages')\n    .map(n => path.join(__dirname, 'packages', n))", "['packages/b', ...['packages/a']]",
                             "process.env.CI ? ['packages/b'] : ['packages/a']", "[`${folder}/a`]", "['packages/b'].concat(more)", "getJestProjects()", "await find()", "[{ rootDir: folder, displayName: 'x' }]", "['packages/a'] /* , 'packages/b' */"})
        CHECK(jest(std::string("module.exports = {\n  projects: ") + list + ",\n}\n"));
    for (const char* text : {"const list = ['packages/a']\nmodule.exports = { projects: list }\n", "let list = ['packages/b']\nif (x) list = ['packages/a']\nmodule.exports = { projects: list }\n", "const projects = []\nprojects.push('packages/' + 'a')\nmodule.exports = { projects }\n",
                             "const projects = ['packages/a']\nmodule.exports = { projects }\n", "module.exports = async () => ({ projects: ['packages/a'] })\n", "const c = {}\nc.projects = ['packages/a']\nmodule.exports = c\n"})
        CHECK(jest(text));
    for (const char* text : {"const list = ['packages/b']\nmodule.exports = { projects: list }\n", "module.exports = { roots: ['a'].map(n => 'packages/' + n) }\n", "// projects: ['a'].map(x)\nmodule.exports = { /* projects: get() */ }\n", "module.exports = { projects: undefined }\n",
                             "module.exports = {\n  projects: [\n    'packages/b', // 'packages/a'\n  ],\n}\n", "const u = 'http://x/*'\nmodule.exports = { projects: ['packages/b'] }\n", "module.exports = { projects: [{ rootDir: __dirname, displayName: 'x' }] }\n"})
        CHECK(!jest(text));
    // A brace without its other half is a name like any other.
    CHECK(jest("module.exports = { projects: ['packages/{a*'] }\n", "packages/{ab/jest.config.js") && jest("module.exports = { projects: ['p\u00fc/*'] }\n", "p\u00fc/a/jest.config.js") && jest("module.exports = { projects: ['packages/{a,b}*', 'x}'] }\n"));
    // From another file, and files with names of their own
    CHECK(jest("module.exports = { ...require('./base') }\n", "packages/a/jest.config.js", "base.js", "module.exports = { projects: ['packages/*'] }\n") && jest("const { projects } = require('./list')\nmodule.exports = { projects }\n", "packages/a/jest.config.js", "list.js", "exports.projects = ['packages/a']\n"));
    CHECK(jest("module.exports = { projects: ['a'].map(n => `packages/${n}/unit.js`) }\n", "packages/a/unit.js") && jest("module.exports = { projects: ['a'].map(n => ({ rootDir: 'packages/' + n, globalSetup: '<rootDir>/s.js' })) }\n", "packages/a/s.js"));
    CHECK(!jest("module.exports = { projects: ['a'].map(n => ({ rootDir: 'packages/' + n, setupFiles: ['<rootDir>/s.js'] })) }\n", "packages/a/s.js"));
    CHECK(jest("module.exports = { projects: get() }\n", "packages/a/s.js", "packages/a/jest.config.js", "module.exports = { globalSetup: '<rootDir>/s.js' }\n"));
    write("up/packages/a/jest.config.js", set);
    write("up/c/jest.config.js", "module.exports = { projects: ['a'].map(n => '../packages/' + n) }\n");
    write("up/d/jest.config.js", "module.exports = { rootDir: '..', projects: ['<rootDir>/packages/*'] }\n");
    CHECK(!zone("cd up/c && jest").empty() && !zone("cd up && jest -c d/jest.config.js").empty() && zone("cd up && jest --rootDir packages/a").empty());
    for (const char* cut : {"projects: [", "projects:", "projects = `${", "projects: ['a", "/*", "//", "projects: a =>", "const $ = 1\nprojects: $\n", "projects,", "{ projects", "projects: [[[[(({", "projects: \\"}) jest(cut);  // cut off, and still no crash

    auto vitest = [&](const std::string& test, const std::string& file, const std::string& text, const std::string& command = "vitest run", const std::string& config = "vitest.config.ts") {
        const std::string dir = "v" + std::to_string(++at);
        write(dir + "/" + config, test);
        write(dir + "/" + file, text);
        return !zone("cd " + dir + " && " + command).empty();
    };
    const std::string env = "export default { test: { env: { TZ: 'UTC' } } }\n", built = "export default { test: { projects: ['a', 'b'].map(n => `packages/${n}`) } }\n", a = "packages/a/vitest.config.ts";
    CHECK(vitest(built, a, env) && vitest(built, a, env, "vitest --project a") && !vitest(built, a, env, "vitest --project b") && vitest("import { list } from './list'\nexport default { test: { projects: list } }\n", "list.ts", "export const list = [{ test: { env: { TZ: 'UTC' } } }]\n"));
    CHECK(vitest("export default { test: { projects: x.map(n => ({ test: { root: `./packages/${n}`, setupFiles: ['./s.ts'] } })) } }\n", "packages/a/s.ts", set) && vitest("export default {}\n", a, env, "vitest --root packages/a"));
    for (const char* e : {"env: { TZ: zone }", "env: { TZ }", "env: {\n  A: 1,\n  TZ,\n}"}) CHECK(vitest(std::string("export default { test: { ") + e + " } }\n", "x", ""));
    for (const char* e : {"env: { TZ: process.env.TZ }", "env: { TZ: process.env.TZ ?? 'UTC' }"}) CHECK(!vitest(std::string("export default { test: { ") + e + " } }\n", "x", ""));
    CHECK(!vitest("const tz = process.env.TZ\nexport default { test: { env: { TZ: tz } } }\n", "x", "") && !vitest("interface E { TZ: string }\nexport default {}\n", "x", ""));
    for (const char* list : {"export default ['a'].map(n => `packages/${n}`)\n", "const list = ['packages/a']\nexport default list\n", "export default defineWorkspace(list)\n", "export default ['packages/b', ...list]\n"}) CHECK(vitest(list, a, env, "vitest", "vitest.workspace.ts"));
    CHECK(!vitest("export default ['packages/b']\n", a, env, "vitest", "vitest.workspace.ts") && vitest("export default ['packages/a']\n", a, env, "vitest --workspace w.ts", "w.ts"));

    auto nx = [&](const std::string& targets, const std::string& b = "", const std::string& command = "nx test a", const std::string& settings = "{}") {
        const std::string dir = "n" + std::to_string(++at);
        write(dir + "/nx.json", settings);
        write(dir + "/a/project.json", R"({"name": "a", "implicitDependencies": ["b"], "targets": {)" + targets + "}}");
        if (!b.empty()) write(dir + "/b/project.json", R"({"name": "b", "targets": {)" + b + "}}");
        return !zone("cd " + dir + " && " + command).empty();
    };
    const std::string utc = R"("unit": {"command": "TZ=UTC node t.js"})", ours = R"("unit": {"command": "node t.js"})";
    auto test = [](const std::string& needs, const std::string& does = R"("command": "node t.js")") { return "\"test\": {" + does + ", \"dependsOn\": [" + needs + "]}, "; };
    CHECK(nx(test(R"("unit")") + utc) && !nx(test(R"("unit")") + ours) && !nx(test("") + utc) && !nx(test(R"("unit")") + utc, "", "nx test a --excludeTaskDependencies") && nx(test(R"("un*")") + utc) && nx(test(R"("unit")", R"("executor": "nx:noop")") + utc));
    for (const char* need : {R"("^unit")", R"("b:unit")", R"({"target": "unit", "projects": ["b"]})", R"({"target": "unit", "projects": "b"})", R"({"target": "unit", "dependencies": true})", R"("^u*")"}) CHECK(nx(test(need) + ours, utc));
    for (const char* need : {R"("^unit")", R"({"target": "unit", "projects": ["b"]})", R"("b:unit")"}) CHECK(!nx(test(need) + "\"x\": {}", ours));
    CHECK(!nx(test(R"("^unit")") + utc, ours) && nx(test(R"("x")") + R"("x": {"command": "true", "dependsOn": ["unit", "test"]}, )" + utc) && nx("\"test\": {\"command\": \"nx unit a\"}, " + utc));
    const std::string usual = R"({"targetDefaults": {"test": {"dependsOn": ["unit"]}}})";
    CHECK(nx(R"("test": {"command": "node t.js"}, )" + utc, "", "nx test a", usual) && !nx(test(R"("x")") + utc, "", "nx test a", usual) && nx(test(R"("...", "x")") + utc, "", "nx test a", usual) && !nx(utc, ours, "nx run-many -t test", usual));

    auto turbo = [&](const std::string& tasks, const std::string& scripts, const std::string& command = "turbo run test") {
        const std::string dir = "t" + std::to_string(++at);
        write(dir + "/package.json", R"({"workspaces": ["apps/*"], "scripts": {"root": "TZ=UTC node t.js"}})");
        write(dir + "/turbo.json", "{\"tasks\": {" + tasks + "}}");
        write(dir + "/apps/a/package.json", R"({"name": "a", "scripts": {"test": "node t.js", )" + scripts + "}}");
        return !zone("cd " + dir + " && " + command).empty();
    };
    const std::string script = R"("unit": "TZ=UTC node t.js")";
    CHECK(turbo(R"("test": {"dependsOn": ["unit"]})", script) && turbo(R"("test": {"dependsOn": ["x"]}, "x": {"dependsOn": ["a#unit"]})", script) && turbo(R"("a#test": {"with": ["unit"]})", script) && turbo(R"("test": {"dependsOn": ["//#root"]})", script));
    CHECK(!turbo(R"("test": {"dependsOn": ["x"]})", script) && !turbo(R"("test": {"dependsOn": ["unit"]})", script, "turbo run test --only") && turbo(R"("test": {"dependsOn": ["test"]})", script, "turbo run a#unit"));

    write("p/package.json", R"({"scripts": {"pretest": "TZ=UTC node t.js", "test": "node t.js", "prenone": "TZ=UTC node t.js", "build": "x"}})");
    CHECK(!zone("cd p && npm test").empty() && zone("cd p && node --run test").empty() && zone("cd p && npm run none").empty() && zone("cd p && npm run build").empty());
}

// Which packages a command reaches in Turborepo, Nx, Lerna and pnpm. Compared with the real tools before 2.5.7.
static void package_graphs() {
    const TempDir tmp;
    auto write = [&](const std::string& file, const std::string& text) {
        std::filesystem::create_directories((tmp.path() / file).parent_path());
        std::ofstream(tmp.path() / file) << text;
    };
    int at = 0;
    const std::string utc = "TZ=UTC node t.js", ours = "node t.js";
    // a uses b, and b uses c. d stands alone.
    auto repo = [&](const std::string& pinned, const std::string& name) {
        const std::string dir = "r" + std::to_string(++at);
        write(dir + "/package.json", R"({"workspaces": ["apps/*"], "scripts": {"test": ")" + (pinned == "//" ? utc : ours) + "\"}}");
        write(dir + "/pnpm-workspace.yaml", "packages:\n  - 'apps/*'\n");
        for (const std::string p : {"a", "b", "c", "d"})
            write(dir + "/apps/" + p + "/package.json", "{\"name\": \"@x/" + p + "\", \"scripts\": {\"" + (p == pinned ? name : "test") + "\": \"" + (p == pinned ? utc : ours) + "\"}" +
                                                            (p == "a" ? R"(, "devDependencies": {"@x/b": "*"})" : p == "b" ? R"(, "dependencies": {"y": "workspace:@x/c@*"})" : "") + "}");
        return dir;
    };
    auto reaches = [&](const std::string& dir, const std::string& command) { return !pinned_by_files({"sh", "-c", "cd " + dir + " && " + command}, tmp.path()).zone.empty(); };
    auto turbo = [&](const std::string& pinned, const std::string& name, const std::string& tasks, const std::string& command = "turbo run test", const std::string& own = "") {
        const std::string dir = repo(pinned, name);
        write(dir + "/turbo.json", "{\"tasks\": {" + tasks + "}}");
        if (!own.empty()) write(dir + "/apps/a/turbo.json", R"({"extends": ["//"], "tasks": {)" + own + "}}");
        return reaches(dir, command);
    };
    const std::string up = R"("test": {"dependsOn": ["^unit"]}, "unit": {})", on = R"("test": {"dependsOn": ["^unit"]}, "unit": {"dependsOn": ["^unit"]})", plain = R"("test": {})", same = R"("test": {"dependsOn": ["unit"]}, "unit": {})";
    CHECK(turbo("b", "unit", up) && !turbo("d", "unit", up) && !turbo("c", "unit", up, "turbo run test --filter=@x/a") && turbo("c", "unit", on, "turbo run test --filter=@x/a"));
    CHECK(!turbo("//", "", plain) && turbo("//", "", plain + R"(, "//#test": {})") && !turbo("//", "", plain + R"(, "//#test": {})", "turbo run test --filter=a"));
    CHECK(!turbo("a", "unit", same + R"(, "@x/a#test": {})") && !turbo("a", "unit", same, "turbo run test", R"("test": {"dependsOn": []})") && turbo("a", "unit", same, "turbo run test", R"("test": {"outputs": []})"));
    CHECK(turbo("a", "unit", same + R"(, "x": {})", "turbo run test", R"("test": {"dependsOn": ["$TURBO_EXTENDS$", "x"]})") && !turbo("a", "unit", plain, "turbo run test --filter=b", R"("test": {"dependsOn": ["unit"]})"));
    CHECK(turbo("b", "test", plain, "cd apps/b && turbo run test") && !turbo("b", "test", plain, "cd apps/a && turbo run test") && turbo("b", "test", plain, "turbo run test --cwd apps/b"));
    for (const auto& [pinned, filter, in] : {std::tuple("a", "@x/a", true), {"b", "@x/a", false}, {"b", "a", false}, {"a", "a", true}, {"b", "@x/*", true}, {"b", "a...", true}, {"c", "a...", true}, {"d", "a...", false}, {"a", "a^...", false}, {"a", "...c", true}, {"c", "...^c", false},
                                             {"a", "!a", false}, {"b", "!a", true}, {"b", "./apps/b", true}, {"b", "./apps/a", false}, {"b", "./apps/*", true}, {"b", "{./apps/a}...", true}, {"b", "a[main]", false}, {"b", "[main]", true}, {"b", "![main]", true}}) {
        CHECK(turbo(pinned, "test", plain, std::string("turbo run test --filter='") + filter + "'") == in);
        CHECK(reaches(repo(pinned, "test"), std::string("pnpm --filter '") + filter + "' test") == in);
    }
    CHECK(reaches(repo("b", "test"), "lerna run test --scope=@x/b") && !reaches(repo("b", "test"), "lerna run test --scope @x/a") && !reaches(repo("b", "test"), "lerna run test --ignore=@x/b"));
    for (const char* cut : {"--filter", "--filter=", "--filter='{'", "--filter='...'", "--filter='!'", "--filter='^'", "--cwd", "--cwd=../../../../.."}) turbo("a", "test", plain, std::string("turbo run test ") + cut);

    auto nx = [&](const std::string& more, const std::string& file = "", const std::string& code = "", const std::string& settings = "{}", const std::string& command = "nx test a", const std::string& root = R"({"devDependencies": {"@nx/js": "24"}})") {
        const std::string dir = "n" + std::to_string(++at);
        write(dir + "/nx.json", settings);
        write(dir + "/package.json", root);
        write(dir + "/tsconfig.base.json", R"({"compilerOptions": {"paths": {"@y/b": ["libs/b/src/index.ts"], "@deep/*": ["libs/b/src/*"]}}})");
        write(dir + "/apps/a/project.json", R"({"name": "a", "targets": {"test": {"command": "node t.js", "dependsOn": ["^unit"]}, "test:x": {"command": "node t.js"}})" + more + "}");
        write(dir + "/libs/b/project.json", R"({"name": "b", "tags": ["t"], "targets": {"unit": {"command": "TZ=UTC node t.js"}}})");
        write(dir + "/libs/b/package.json", R"({"name": "@x/b"})");
        if (!file.empty()) write(dir + "/" + file, code);
        return reaches(dir, command);
    };
    const std::string main = "apps/a/src/main.ts";
    CHECK(!nx("") && nx(R"(, "implicitDependencies": ["b"])") && nx(R"(, "implicitDependencies": ["tag:t"])") && !nx(R"(, "implicitDependencies": ["*", "!b"])") && nx("", "apps/a/package.json", R"({"dependencies": {"@x/b": "*"}})"));
    for (const char* code : {"import { b } from '@y/b'", "import '@deep/x'", "const b = require(\"@x/b\")", "import(/* a */ '@x/b')", "export * from '@x/b/sub'", "import b from '../../../libs/b/src'"}) CHECK(nx("", main, code));
    for (const char* code : {"const b = '@x/b'", "import b from '@x/bb'", "import b from '../other'", "import b from '", "'"}) CHECK(!nx("", main, code));
    CHECK(!nx("", main, "import '@x/b'", R"({"pluginsConfig": {"@nx/js": {"analyzeSourceFiles": false}}})") && !nx("", main, "import '@x/b'", "{}", "nx test a", "{}"));
    // Another plugin can know more.
    CHECK(nx("", "", "", R"({"plugins": ["@nx/gradle"]})") && !nx("", "", "", R"({"plugins": ["@nx/vite/plugin"]})") && nx("", "p.js", "createDependencies", R"({"plugins": ["./p.js"]})") && !nx("", "p.js", "createNodes", R"({"plugins": ["./p.js"]})"));
    write("far/nx.json", "{}");
    write("far/a/project.json", R"({"name": "a", "implicitDependencies": ["m"], "targets": {"test": {"command": "x", "dependsOn": ["^unit"]}}})");
    write("far/m/project.json", R"({"name": "m", "implicitDependencies": ["b"]})");
    write("far/b/project.json", R"({"name": "b", "targets": {"unit": {"command": "TZ=UTC x"}}})");
    CHECK(reaches("far", "nx test a"));
    write("far/m/project.json", R"({"name": "m", "implicitDependencies": ["b"], "targets": {"unit": {"command": "x"}}})");
    CHECK(!reaches("far", "nx test a"));

    // "test:x" is a target or a configuration, and "targetDefaults" go by executor, name and pattern.
    const std::string pin = R"({"options": {"env": {"TZ": "UTC"}}})";
    auto defaults = [&](const std::string& list, const std::string& command) { return nx("", "", "", "{\"targetDefaults\": {" + list + "}}", command); };
    CHECK(defaults("\"test:*\": " + pin, "nx run a:test:x") && !defaults("\"test:*\": " + pin, "nx test a") && !defaults("\"test:*\": " + pin + ", \"test:x\": {}", "nx run a:test:x") && !defaults("\"test\": " + pin, "nx run a:test:x"));
    CHECK(defaults("\"test\": {}, \"nx:run-commands\": " + pin, "nx test a") && !defaults("\"test\": " + pin + ", \"nx:run-commands\": {}", "nx test a"));
    CHECK(defaults("\"test\": [" + pin + "]", "nx test a") && defaults(R"("test": [{"filter": {"projects": ["a"]}, "options": {"env": {"TZ": "UTC"}}}])", "nx test a") && !defaults(R"("test": [{"filter": {"projects": ["b"]}, "options": {"env": {"TZ": "UTC"}}}])", "nx test a"));
    for (const auto& [which, in] : {std::pair("b", true), {"tag:t", true}, {"tag:u", false}, {"directory:libs/*", true}, {"directory:apps/*", false}, {"'*,!b'", false}, {"libs/b", true}}) CHECK(nx("", "", "", "{}", std::string("nx run-many -t unit -p ") + which) == in);
    CHECK(!nx("", "", "", "{}", "nx run-many -t unit --exclude=tag:t"));
}

// Functions, "define" and $(shell ...) in a Makefile. The real make was asked about each of these.
static void functions_of_make() {
    const TempDir tmp;
    auto write = [&](const std::string& file, const std::string& text) {
        std::filesystem::create_directories((tmp.path() / file).parent_path());
        std::ofstream(tmp.path() / file) << text;
    };
    int at = 0;
    std::string dir = "m0";
    auto make = [&](const std::string& text, const std::string& target = "") {
        write(dir + "/Makefile", text);
        const std::string zone = pinned_by_files({"sh", "-c", "cd " + dir + " && make " + target}, tmp.path()).zone;
        dir = "m" + std::to_string(++at);
        return !zone.empty();
    };
    const std::string utc = "\tTZ=UTC pytest\n", ours = "\tpytest\n";
    // define, call and eval
    CHECK(make("define T\nTZ=UTC pytest\nendef\na:\n\t$(T)\n") && !make("define T\npytest\nendef\ndefine X\nTZ=UTC pytest\nendef\na:\n\t$(T)\n") && make("define TZ\nUTC\nendef\nexport TZ\na:\n" + ours));
    CHECK(make("define T\n@true\n-TZ=UTC pytest\nendef\na:\n\t@$(T)\n") && !make("define R\na:\n\tTZ=UTC pytest\nendef\nb:\n" + ours, "b") && make("define A\ndefine B\nTZ=UTC pytest\nendef\nendef\n$(eval $(A))\nall:\n\t$(B)\n"));
    CHECK(make("run = TZ=$(1) $(2)\nall:\n\t$(call run,UTC,pytest)\n") && !make("run = A=$(1) $(2)\nother = TZ=UTC $(2)\nall:\n\t$(call run,UTC,pytest)\n"));
    const std::string rules = "define R\nt-$(1):\n\t$(2) pytest\nendef\n$(eval $(call R,a,TZ=UTC))\n$(eval $(call R,b,A=1))\n";
    CHECK(make(rules, "t-a") && !make(rules, "t-b") && make("define R\nt-$(1):\n" + utc + "endef\n$(foreach x,a b,$(eval $(call R,$(x))))\n", "t-b"));
    CHECK(make("up = $(strip $(eval _u := $1)$(foreach p,a:A b:B,$(eval _u := $(subst $(word 1,$(subst :, ,$p)),$(word 2,$(subst :, ,$p)),$(_u))))$(_u))\nT_AB = t-a\nall: $(T_$(call up,ab))\nt-a:\n" + utc));
    // Functions for texts and names
    for (const std::string needs : {"$(addprefix t-,a b)", "$(patsubst %.c,t-%,a.c)", "$(foreach x,a b,t-$(x))", "$(filter t-%,t-a x)", "$(or $(NOPE),t-a)", "$(sort t-b t-a)", "$(subst x,t,x-a)", "$(word 2,a t-a)", "$(lastword x t-a)", "$(notdir x/t-a)", "$(basename t-a.c)", "$(join t- x,a)", "$(strip  t-a )"})
        CHECK(make("all: " + needs + "\nt-%:\n" + utc + "x a b:\n" + ours));
    CHECK(!make("all: $(filter-out t-%,t-a run)\nt-%:\n" + utc + "run:\n" + ours) && !make("all: $(firstword a t-a)\nt-%:\n" + utc + "a:\n" + ours));
    CHECK(make("X = 1\na:\n\t$(if $(X),TZ=UTC) pytest\n") && !make("X =\na:\n\t$(if $(X),TZ=UTC) pytest\n") && !make("X = 1\na:\n\t$(if $(and $(X),$(RSE_NO)),TZ=UTC) pytest\n") && make("a:\n\t$(foreach z,UTC,TZ=$(z) pytest;)\n"));
    // := reads a variable at once, = later. += adds.
    CHECK(make("A = t-a\nT := $(A)\nA = t-b\nall: $(T)\nt-a:\n" + utc + "t-b:\n" + ours) && !make("A = t-a\nT = $(A)\nA = t-b\nall:\n\tmake $(T)\nt-a:\n" + utc + "t-b:\n" + ours) && make("T = t-a\nT += t-b\nall: $(T)\nt-a:\n" + ours + "t-b:\n" + utc));
    CHECK(make("T := t-a\nT := $(T) t-b\nall: $(T)\nt-a:\n" + utc + "t-b:\n" + ours) && !make("T = t-a\nall: $(T)\nt-a:\n" + utc + "t-b:\n" + ours, "T=t-b") && make("E = $(E)\nall:\n" + utc));
    // Conditions, also with a tab in front
    CHECK(make("X = 2\nifeq ($(X),1)\nE =\nelse ifeq ($(X),2)\nE = TZ=UTC\nelse\nE = A=1\nendif\nall:\n\t$(E) pytest\n") && !make("X = 1\nifeq ($(X),1)\nE = A=1\nelse\nE = TZ=UTC\nendif\nall:\n\t$(E) pytest\n"));
    CHECK(make("ifndef RSE_NO\n\tE := TZ=UTC\nendif\nall:\n\t$(E) pytest\n") && !make("ifdef RSE_NO\nE = TZ=UTC\nendif\nall:\n\t$(E) pytest\n") && make("ifneq (,$(filter t-%,$(MAKECMDGOALS)))\nE = TZ=UTC\nendif\nt-a:\n\t$(E) pytest\n", "t-a"));
    // $(shell ...) that can be told without running it
    write(dir + "/a.tst", ""), write(dir + "/.env", "A=1\nTZ=UTC\n");
    CHECK(make("T := $(shell ls *.tst | sort)\nall: $(T:.tst=.run)\n%.run:\n" + utc));
    CHECK(make("E := $(shell echo TZ=UTC)\na:\n\t$(E) pytest\n") && !make("E := $(shell echo A=UTC)\na:\n\t$(E) pytest\n") && make("E != echo TZ=UTC\na:\n\t$(E) pytest\n") && !make("export TZ := $(shell echo $$TZ)\nall:\n" + ours));
    write(dir + "/t/a.tst", "");
    CHECK(make("T := $(shell find t -name '*.tst')\nall: $(T:t/%.tst=run-%)\nrun-%:\n" + utc));
    write(dir + "/t/x/a.tst", "");
    CHECK(make("all: $(patsubst t/%/a.tst,run-%,$(wildcard t/*/a.tst))\nrun-x:\n" + utc) && !make("all: $(patsubst %.tst,run-%,$(wildcard *.tst))\n" + ours + "run-%:\n" + utc));
    write(dir + "/s/go.mod", ""), write(dir + "/s/Makefile", "a:\n" + utc);
    CHECK(make("D := $(shell find . -mindepth 2 -type f -name go.mod -exec dirname {} \\; | sort)\nall: $(D)\n.PHONY: $(D)\n$(D):\n\t$(MAKE) -C $@\n"));
    write(dir + "/s/Makefile", "a:\n" + utc);
    CHECK(make("D := $(shell cd s && pwd)\nall:\n\t$(MAKE) -C $(D)\n"));
    write(dir + "/a.tst", "");
    CHECK(make("X := $(shell [ -f a.tst ] && echo yes)\nifeq ($(X),yes)\nE = TZ=UTC\nendif\nall:\n\t$(E) pytest\n") && !make("X := $(shell [ -f a.tst ] && echo yes || echo no)\nifeq ($(X),yes)\nE = TZ=UTC\nendif\nall:\n\t$(E) pytest\n"));
    // If it cannot be told, every name that fits counts, and so does a TZ= in the command or in a file that it reads.
    CHECK(make("T := $(shell x y | sed 's/^/t-/')\nall: $(T)\nt-%:\n" + utc) && make("T := $(shell x y)\nall: $(addprefix t-,$(T))\nt-a:\n" + utc) && !make("T := $(shell x y)\nall: $(addprefix t-,$(T))\nt-a:\n" + ours + "x-a:\n" + utc) && make("T := $(shell x y)\n$(T):\n" + utc, "t-a"));
    CHECK(make("E := $(shell if x; then echo TZ=UTC; fi)\nall:\n\t$(E) pytest\n") && !make("D := $(shell TZ=UTC date +%s)\nall:\n\tD=$(D) pytest\n") && !make("V := $(shell git describe 2>/dev/null)\nall:\n\tV=$(V) pytest\nother:\n" + utc));
    write(dir + "/env.sh", "TZ=UTC\n");
    CHECK(make("E := $(shell sed -n 1p env.sh)\nall:\n\t$(E) pytest\n"));
    write(dir + "/env.sh", "A=UTC\n");
    CHECK(!make("E := $(shell sed -n 1p env.sh)\nall:\n\t$(E) pytest\n"));
    // After a condition that nobody knows, B has a value or not.
    for (const std::string& set : {"ifndef B\nall:\n" + utc + "else\nall:\n" + ours + "endif\n", "ifdef B\nall:\n" + utc + "else\nall:\n" + ours + "endif\n"}) CHECK(make("X := $(shell x y)\nifeq ($(X),0)\nB := b\nendif\n" + set));
    CHECK(!make("X := $(shell x y)\nifeq ($(X),0)\nB := b\nendif\nB := c\nifndef B\nall:\n" + utc + "else\nall:\n" + ours + "endif\n"));
    // Variables for a make below this one
    write(dir + "/s/Makefile", "T ?= t-a\nall: $(T)\nt-a:\n" + ours + "t-b:\n" + utc);
    CHECK(make("export T = t-b\nall:\n\t$(MAKE) -C s\n"));
    write(dir + "/s/Makefile", "T ?= t-a\nall: $(T)\nt-a:\n" + ours + "t-b:\n" + utc);
    CHECK(!make("T = t-b\nall:\n\t$(MAKE) -C s\n"));
    write(dir + "/s/Makefile", "T = t-a\nall: $(T)\nt-a:\n" + ours + "t-b:\n" + utc);
    CHECK(make("all:\n\t$(MAKE) -C s\n", "T=t-b") && make("all:\n\tP=\"a b\" $(MAKE) t-a\nt-a:\n" + utc) && make("MAKE += -s\nall:\n\t$(MAKE) t-a\nt-a:\n" + utc));
    // These would never end.
    CHECK(make("f = $(call f,$1x)$(call f,$1y)\nX := $(call f,a)\nall:\n" + utc) && make("define R\n$(eval $(value R))\nendef\n$(eval $(value R))\nall:\n" + utc) && make("include Makefile\nall:\n" + utc));
}

// A .env file that the project loads itself. It counts only if it wins over the variables that are there.
static void loaded_env_files() {
    const TempDir tmp;
    int at = 0;
    auto zone = [&](const std::map<std::string, std::string>& files, const std::string& command) {
        const std::string dir = "e" + std::to_string(++at);
        for (const auto& [file, text] : files) {
            std::filesystem::create_directories((tmp.path() / dir / file).parent_path());
            std::ofstream(tmp.path() / dir / file) << text;
        }
        return pinned_by_files({"sh", "-c", command}, tmp.path() / dir).zone;
    };
    const std::string utc = "TZ=UTC\n", over = "require('dotenv').config({ override: true })\n", keeps = "require('dotenv').config()\n";
    auto node = [&](const std::string& code, const std::string& env = ".env") { return zone({{"a.test.js", code}, {env, utc}}, "node --test"); };
    // Node.js: in a test, in a helper and in a file that is loaded first
    CHECK(node(over) == ".env" && node(keeps).empty() && node("// " + over).empty() && node(over, ".env.prod").empty() && node(over, "sub/.env").empty());
    CHECK(node("require('dotenv').config({\n  path: './.env.ci',\n  override: true,\n})\n", ".env.ci") == ".env.ci" && node("require('dotenv').config({ path: `.env.${x}`, override: true })\n", ".env.ci") == ".env.ci" && node("require('dotenv').config({ path: file, override: true })\n", ".env.ci") == ".env.ci");
    CHECK(node("require('dotenv').config({ path: join(__dirname, 'sub/.env'), override: true })\n", "sub/.env") == "sub/.env" && node("require('dotenv').config({ path: file, override: true })\n", ".env.example").empty());
    CHECK(node("Object.assign(process.env, require('dotenv').parse(fs.readFileSync('.env')))\n") == ".env" && node("const p = parse(fs.readFileSync('.env'))\nfor (const k in p) process.env[k] = p[k]\n") == ".env");
    CHECK(node("const p = parse(fs.readFileSync('.env'))\nfor (const k in p) {\n  if (process.env[k] !== undefined) continue\n  process.env[k] = p[k]\n}\n").empty());
    CHECK(zone({{"t.js", "x\n"}, {"h/setup.js", over}, {".env", utc}}, "mocha -r ./h/setup.js t.js") == ".env" && zone({{".env", utc}}, "DOTENV_CONFIG_OVERRIDE=true node -r dotenv/config --test") == ".env" && zone({{".env", utc}}, "node -r dotenv/config --test").empty() && zone({{".env", utc}}, "node --env-file=.env --test").empty());
    // Jest gives the tests a copy of process.env.
    CHECK(zone({{"jest.config.js", over}, {".env", utc}}, "jest") == ".env" && zone({{"jest.config.js", "module.exports = { globalSetup: './s.js' }\n"}, {"s.js", over}, {".env", utc}}, "jest") == ".env" && zone({{"a.test.js", over}, {".env", utc}}, "jest").empty());
    CHECK(zone({{"jest.config.js", "module.exports = { setupFiles: ['./s.js'] }\n"}, {"s.js", over}, {".env", utc}}, "jest").empty() && zone({{"jest.config.js", "Object.assign(process.env, { TZ: 'UTC' })\n"}}, "jest") == "jest.config.js");
    CHECK(zone({{"vitest.config.ts", "import { config } from 'dotenv'\nexport default { test: { env: { ...config().parsed } } }\n"}, {".env", utc}}, "vitest run") == ".env" && zone({{"vitest.config.ts", "import { loadEnv } from 'vite'\nexport default ({ mode }) => ({ test: { env: loadEnv(mode, '.', '') } })\n"}, {".env", utc}}, "vitest run").empty());
    // Commands that load a file and then start the tests
    CHECK(zone({{".env", utc}}, "env-cmd jest") == ".env" && zone({{".env", utc}}, "env-cmd --no-override jest").empty() && zone({{"c/ci.env", utc}}, "env-cmd -f c/ci.env jest") == "c/ci.env" && zone({{".env", utc}}, "dotenv -- jest").empty() && zone({{".env.ci", utc}}, "dotenv -e .env.ci -o -- jest") == ".env.ci");
    CHECK(zone({{".env-cmdrc.json", R"({"a":{"TZ":"UTC"},"b":{"A":"1"}})"}}, "env-cmd -e a -- jest") == ".env-cmdrc.json" && zone({{".env-cmdrc.json", R"({"a":{"TZ":"UTC"},"b":{"A":"1"}})"}}, "env-cmd -e b -- jest").empty());
    CHECK(zone({{".env", utc}}, "dotenv run -- pytest") == ".env" && zone({{".env", utc}}, "dotenv run --no-override -- pytest").empty() && zone({{".env", utc}, {"package.json", R"({"devDependencies":{"dotenv":"18"}})"}}, "dotenv run -- jest").empty() && zone({{".env", utc}}, "dotenvx run --overload -- jest") == ".env" && zone({{".env", utc}}, "dotenvx run -- jest").empty());
    CHECK(zone({{"jest.config.js", "process.env.TZ = 'UTC'\n"}, {"in.sh", "#!/bin/sh\nexec \"$@\"\n"}}, "./in.sh jest") == "jest.config.js" && zone({{"jest.config.js", "process.env.TZ = 'UTC'\n"}, {"in.sh", "#!/bin/sh\ntrue\n"}}, "./in.sh jest").empty() && zone({{"jest.config.js", "process.env.TZ = 'UTC'\n"}}, "A=\"b c\" jest") == "jest.config.js");
    CHECK(zone({{"jest.config.js", "process.env.TZ = 'UTC'\n"}}, "dotenv -- jest") == "jest.config.js" && zone({{"jest.config.js", "process.env.TZ = 'UTC'\n"}}, "env-cmd -f .env.x jest") == "jest.config.js");
    // Python
    auto python = [&](const std::string& code, const std::string& command = "python3 -m unittest", const std::string& env = ".env") { return zone({{"test_a.py", code}, {env, utc}}, command); };
    CHECK(python("load_dotenv(override=True)\n") == ".env" && python("load_dotenv()\n").empty() && python("load_dotenv(override=False)\n").empty() && python("# load_dotenv(override=True)\n").empty() && python("load_dotenv(find_dotenv(), override=True)\n", "pytest") == ".env");
    CHECK(python("load_dotenv(\n    dotenv_path=Path(__file__).parent / 'c' / '.env',\n    override=True,\n)\n", "pytest", "c/.env") == "c/.env" && python("os.environ.update(dotenv_values('.env'))\n") == ".env" && python("os.environ |= dotenv_values()\n") == ".env" && python("C = {**dotenv_values('.env'), **os.environ}\n").empty());
    CHECK(zone({{"pytest.ini", "[pytest]\nenv =\n    A=1\n    TZ=UTC\n"}}, "pytest") == "pytest.ini" && zone({{"pytest.ini", "[pytest]\nenv =\n    D:TZ=UTC\n"}}, "pytest").empty() && zone({{"pytest.ini", "[pytest]\nenv =\n    TZ={TZ}\n"}}, "pytest").empty() && zone({{"pyproject.toml", "[tool.pytest_env]\nTZ = \"UTC\"\n"}}, "pytest") == "pyproject.toml");
    CHECK(zone({{"pyproject.toml", "[tool.pytest_env]\nTZ = { value = \"UTC\", skip_if_set = true }\n"}}, "pytest").empty() && zone({{"pyproject.toml", "[tool.pytest.ini_options]\nenv = [\"A=1\", \"TZ=UTC\"]\n"}}, "pytest") == "pyproject.toml" && zone({{"pytest.ini", "[pytest]\nenv_override_existing_values = 1\nenv_files = c.env\n"}, {"c.env", utc}}, "pytest") == "c.env" && zone({{"pytest.ini", "[pytest]\nenv_files = c.env\n"}, {"c.env", utc}}, "pytest").empty());
    // Ruby, Go and Rust
    auto ruby = [&](const std::string& code) { return zone({{"spec/a_spec.rb", code}, {".env", utc}}, "rspec"); };
    CHECK(ruby("Dotenv.overload\n") == ".env" && ruby("Dotenv.load\n").empty() && ruby("Dotenv.load('.env', overwrite: true)\n") == ".env" && ruby("Dotenv.load('.env', overwrite: false)\n").empty());
    CHECK(zone({{"a_test.go", "package a\nfunc TestMain(m *testing.M) { godotenv.Overload() }\n"}, {".env", utc}}, "go test ./...") == ".env" && zone({{"a_test.go", "package a\nfunc TestMain(m *testing.M) { godotenv.Load() }\n"}, {".env", utc}}, "go test ./...").empty() && zone({{"src/lib.rs", "fn a() { dotenvy::dotenv_override().ok(); }\n"}, {".env", utc}}, "cargo test") == ".env");
}

// process.env.TZ in the tests themselves and in what they import. What each tool does with it was tried with Node.js 22, Mocha 11 and Vitest 1 to 5.
static void zone_in_tests() {
    const TempDir tmp;
    int at = 0;
    using Files = std::map<std::string, std::string>;
    auto by = [&](const Files& files, const std::string& command) {
        const std::string dir = "z" + std::to_string(++at);
        for (const auto& [file, text] : files) {
            std::filesystem::create_directories((tmp.path() / dir / file).parent_path());
            std::ofstream(tmp.path() / dir / file) << text;
        }
        return pinned_by_files({"sh", "-c", command}, tmp.path() / dir);
    };
    const std::string set = "process.env.TZ = 'UTC'\n", old = "const old = process.env.TZ\n", back = "process.env.TZ = old\n", test = "it('a', () => {})\n", hook = "before(() => { process.env.TZ = 'UTC' })\n";
    // The only file with tests: every test in it sees UTC, or none does.
    auto all = [&](const std::string& code, const Files& more = {}) {
        Files files = more;
        files["a.test.js"] = code;
        const Pinned p = by(files, "node --test");
        CHECK(p.own_zone.empty());
        return !p.zone.empty();
    };
    CHECK(all(set + test) && all(test + set) && all("process.env['TZ'] = \"UTC\"\n") && all("const K = 'TZ'\nprocess.env[K] = z\n") && all("delete process.env.TZ\n") && all("process.env.TZ &&= 'UTC'\n") && all("process.env.A = process.env.TZ = 'UTC'\n"));
    CHECK(all("const { env } = process\nenv.TZ = 'UTC'\n") && all("import { env as e } from 'node:process'\ne.TZ = 'UTC'\n") && all("globalThis.process.env.TZ = 'UTC'\n") && all("Object.assign(process.env, { TZ: 'UTC' })\n") && all("const m = { TZ: 'UTC' }\nObject.assign(process.env, m)\n"));
    CHECK(all("const m = { TZ: 'UTC' }\nfor (const [k, v] of Object.entries(m)) process.env[k] = v\n") && all("Reflect.set(process.env, 'TZ', 'UTC')\n") && all("(() => { process.env.TZ = 'UTC' })()\n") && all("for (const z of ['UTC']) {\n  process.env.TZ = z\n}\n") && all(old + set));
    CHECK(all("process.env.TZ = process.env.TEST_TZ || 'UTC'\n") && all("if (process.env.TZ !== 'UTC') process.env.TZ = 'UTC'\n") && all("if (process.platform !== 'win32') {\n  process.env.TZ = 'UTC'\n}\n") && all("const r = /[/'\"]/\nconst s = `${a ? `'` : '}'}`\n" + set));
    for (const std::string code : {"process.env.TZ ?\?= 'UTC'\n", "process.env.TZ ||= 'UTC'\n", "process.env.TZ = process.env.TZ || 'UTC'\n", "process.env.TZ || (process.env.TZ = 'UTC')\n", "if (!process.env.TZ) process.env.TZ = 'UTC'\n", "if (process.env.TZ === undefined) {\n  process.env.TZ = 'UTC'\n}\n",
                                   "if (!('TZ' in process.env)) process.env.TZ = 'UTC'\n", "if (process.env.TZ) {\n  a()\n} else {\n  process.env.TZ = 'UTC'\n}\n", "if (process.platform === 'win32') process.env.TZ = 'UTC'\n", "// process.env.TZ = 'UTC'\n/* process.env.TZ = 'UTC' */\n", "const s = \"process.env.TZ = 'UTC'\"\n",
                                   "process.env = { ...process.env, TZ: 'UTC' }\n", "if (process.env.TZ == 'UTC') a()\n", "const o = { TZ: 'UTC' }\n", "const { TZ } = process.env\n"})
        CHECK(!all(code + test));
    CHECK(!all(old + set + "const d = new Date()\n" + back) && !all("it('a', () => {\n  " + old + set + back + "})\n") && !all("function utc() { process.env.TZ = 'UTC' }\n" + test) && !all("function in(z, f) {\n  const old = process.env.TZ\n  process.env.TZ = z\n  try { return f() } finally { process.env.TZ = old }\n}\nin('UTC', () => 1)\n"));
    CHECK(!all("it.skipIf(a()).each<T>([1, 2] as const)('a', (n) => {\n  " + set + "})\n") && !all("it.each`\n  a\n  ${1}\n`('a', () => { process.env.TZ = 'UTC' })\n") && !all("test.only('a', async () => { process.env.TZ = 'UTC' })\n") && all("describe.skipIf(a()).each([1])('a', () => {\n  " + hook + test + "})\n"));
    // Hooks and functions, here and in other files
    CHECK(all(hook + test) && all("beforeEach(function () {\n  process.env.TZ = 'UTC'\n})\n" + test) && all("beforeAll(async () => (process.env.TZ = 'UTC'))\n" + test) && all("const utc = () => { process.env.TZ = 'UTC' }\nbefore(utc)\n" + test) && all(old + hook + "after(() => { " + back + "})\n" + test));
    CHECK(all("describe('a', () => {\n  " + hook + test + "})\n") && all("function useUtc() {\n  " + hook + "}\nuseUtc()\n" + test) && !all("after(() => { delete process.env.TZ })\n" + test));
    const std::string fn = "function utc() { process.env.TZ = 'UTC' }\n";
    CHECK(all("import './h/z.js'\n", {{"h/z.js", set}}) && all("import './h/i'\n", {{"h/i/index.js", "require('../z')\n"}, {"h/z.ts", set}}) && all("await import('./h/z.js')\n", {{"h/z.js", set}}) && all("import { x } from './z.js'\n", {{"z.ts", set + "export const x = 1\n"}}));
    CHECK(all("import { u } from './i'\nu()\n", {{"i.js", "export { utc as u } from './z'\n"}, {"z.js", "export " + fn}}) && all("import { utc } from './i'\nbefore(utc)\n", {{"i.js", "export * from './z'\n"}, {"z.js", "export " + fn}}) && all("import a from './z'\na()\n", {{"z.js", "export default " + fn}}) && all("import * as h from './z'\nh.utc()\n", {{"z.js", "export " + fn}}));
    CHECK(all("const { utc: u } = require('./z')\nu()\n", {{"z.js", fn + "module.exports = { utc }\n"}}) && all("const h = require('./z')\nbefore(() => h.utc())\n", {{"z.js", "module.exports = { utc() { process.env.TZ = 'UTC' } }\n"}}) && all("require('./z').utc()\n", {{"z.js", "exports.utc = () => { process.env.TZ = 'UTC' }\n"}}) && all("import { Z } from './z'\nnew Z().utc()\n", {{"z.js", "export class Z { utc() { process.env.TZ = 'UTC' } }\n"}}) && all("class A extends B {\n  constructor() { process.env.TZ = 'UTC' }\n}\nnew A()\n") && !all("class A {\n  constructor() { process.env.TZ = 'UTC' }\n}\n" + test) && all("require('./z')()\n", {{"z.js", "module.exports = function () { process.env.TZ = 'UTC' }\n"}}));
    CHECK(!all("import { utc } from './z'\n" + test, {{"z.js", "export " + fn}}) && !all("import type { Z } from './z'\n" + test, {{"z.ts", set}}) && !all("import './a.js'\nimport './b.js'\n" + test, {{"a.js", "import './b.js'\n"}, {"b.js", "import './a.js'\nfunction f() { g() }\nfunction g() { f() }\nf()\n// TZ env\n"}}));
    CHECK(all("import '@/z'\n", {{"package.json", "{}"}, {"src/z.ts", set}}) && all("import 'help/z'\n", {{"package.json", "{}"}, {"tsconfig.json", "{\n  // paths\n  \"compilerOptions\": { \"paths\": { \"help/*\": [\"./h/*\"] } }\n}\n"}, {"h/z.ts", set}}) && all("import '#z'\n", {{"package.json", R"({"imports": {"#z": {"default": "./h/z.js"}}})"}, {"h/z.js", set}}));

    // Next to a file that leaves TZ alone. Node.js and Vitest give each file a process of its own, in Mocha they share one.
    auto two = [&](const std::string& code, const std::string& command, const Files& more = {}) {
        Files files = more;
        files["test/a.test.js"] = code, files["test/b.test.js"] = test;
        const Pinned p = by(files, command);
        return !p.zone.empty() ? "all" : p.own_zone == std::vector<std::string>{"test/a.test.js"} && p.test_files == 2 ? "one" : p.own_zone.empty() ? "none" : "?";
    };
    const std::string kept = old + "describe('a', () => {\n  " + hook + "  after(() => { " + back + "})\n  " + test + "})\n", some = kept + "describe('b', () => { " + test + "})\n";
    auto is = [&](const std::string& found, const std::string& code, const std::string& command, const Files& more = {}) { return two(code, command, more) == found; };
    for (const char* c : {"node --test", "node --test 'test/**/*.test.js'", "tsx --test test/*.js", "vitest run", "npx vitest run test", "borp"}) CHECK(is("one", set, c) && is("one", hook + test, c) && is("one", kept, c) && is("one", some, c) && is("none", test, c));
    for (const char* c : {"mocha", "mocha test/*.test.js", "npx mocha --timeout 9 test", "nyc mocha --spec test", "node node_modules/mocha/bin/mocha.js", "node --test --test-isolation=none"}) CHECK(is("all", set, c) && is("all", hook + test, c) && is("one", kept, c) && is("one", some, c) && is("none", test, c));
    for (const char* c : {"tape test/*.js", "tape 'test/**/*.js'", "uvu test", "uvu -r esm test test.js$", "jasmine 'test/*.js'"}) CHECK(is("all", set, c) && is("none", test, c));
    CHECK(is("one", set, "tap run test/*.js") && is("one", set, "tap") && is("all", set, "jasmine", {{"spec/support/jasmine.json", R"({"spec_dir": "test", "spec_files": ["**/*.[tT]est.?(m)js"]})"}}));
    CHECK(is("one", some, "node --test test/a.test.js test/b.test.js") && is("all", kept, "node --test test/a.test.js") && is("none", set, "node --test test/b.test.js") && is("none", set, "mocha test/b.test.js") && is("none", set, "vitest run b.test") && is("none", set, "mocha --ignore 'test/a*' test"));
    CHECK(is("all", set, "mocha --parallel") && is("all", "after(() => { delete process.env.TZ })\n" + test, "mocha --parallel") && is("none", "after(() => { delete process.env.TZ })\n" + test, "mocha") && is("one", old + hook + "after(() => { " + back + "})\n" + test, "mocha", {{".mocharc.yml", "parallel: true\n"}}));
    // In a thread process.env is a copy, and without isolation the next file has it too.
    const std::string pool = "export default { test: { pool: ";
    CHECK(is("none", set, "vitest run --pool=threads") && is("none", set, "vitest run", {{"vitest.config.js", pool + "'threads' } }\n"}}) && is("none", set, "vitest run", {{"node_modules/vitest/package.json", R"({"version": "1.6.0"})"}}) && is("one", set, "vitest run", {{"node_modules/vitest/package.json", R"({"version": "2.1.9"})"}}));
    CHECK(is("all", set, "vitest run --no-isolate") && is("one", kept, "vitest run --no-isolate") && is("all", set, "vitest run", {{"vitest.config.js", "export default { test: { poolOptions: { forks: { singleFork: true } } } }\n"}}) && is("all", "after(() => { delete process.env.TZ })\n" + test, "vitest run --no-isolate"));
    CHECK(is("none", set, "vitest run", {{"vitest.config.js", "export default { test: { include: ['test/b*'], coverage: { include: ['test/a.test.js'] } } }\n"}}) && is("all", set, "vitest run", {{"vitest.config.js", "export default { test: { include: ['**/*.test.?(c|m)[jt]s?(x)'], exclude: ['**/b.*'] } }\n"}}) && is("one", set, "vitest run", {{"vitest.config.js", "export default { test: { dir: x(), include: ['app/**/*.test.js'] } }\n"}}));
    CHECK(is("all", set, "mocha", {{".mocharc.yml", "spec:\n  - 'test/*.js'\n"}}) && is("none", set, "mocha", {{".mocharc.json", R"({"spec": ["test/b.test.js"]})"}}) && is("none", set, "jest") && is("one", set, "borp", {{".borp.yaml", "files:\n  - 'test/**/*.test.js'\n"}}));
    // Files that the command builds first
    CHECK(by({{"test/a.ts", set}, {"test/b.ts", test}}, "tsc && mocha build/test/*.js").zone == "test/a.ts" && by({{"src/a.test.ts", set}, {"src/b.test.ts", test}}, "tsc && node --test 'dist/**/*.test.js'").own_zone.size() == 1 && by({{"src/a.ts", set}, {"test/b.ts", test}}, "mocha dist/x/*.js").zone.empty());
    CHECK(by({{"test/set.ts", set}, {"test/a.test.ts", test}, {".mocharc.json", R"({"file": ["./build/test/set.js"], "spec": ["./build/test/**/*.test.js"]})"}}, "mocha").zone == "test/set.ts");
    // A function that hands back what undoes it
    CHECK(is("one", "function zone(z) {\n  " + old + "  process.env.TZ = z\n  return () => { " + back + "}\n}\nlet undo\ndescribe('a', () => {\n  before(() => { undo = zone('UTC') })\n  after(() => undo())\n  " + test + "})\n", "mocha"));
    CHECK(by({{"test/all.js", "import './z.js'\n"}, {"test/z.js", set}}, "node test/all.js").zone == "test/z.js" && by({{"run.js", old}}, "node run.js").zone.empty() && by({{"a.test.js", "import './h.js'\n" + test}, {"h.js", set}, {"b.test.js", test}}, "mocha *.test.js").zone == "h.js");
    // None of these may end the program.
    for (const std::string code : {"process.env.TZ =", "process.env[", "if (", "if (process.env.TZ", "describe('a', () => {", "import {", "export default", "import", "`${", "/", "const { TZ", "function", "(", "a => ", "process.env.TZ = `${"}) CHECK(by({{"a.test.js", code}}, "node --test").own_zone.empty());
}

// Functions that are given process.env, "TZ" or { TZ: ... }, and what other functions make
static void zone_in_functions() {
    const TempDir tmp;
    int at = 0;
    using Files = std::map<std::string, std::string>;
    auto sets = [&](const std::string& code, const std::string& helper = "", const std::string& end = "js") {
        const auto dir = tmp.path() / ("n" + std::to_string(++at));
        std::filesystem::create_directories(dir);
        std::ofstream(dir / ("a.test." + end)) << code;
        if (!helper.empty()) std::ofstream(dir / "h.js") << helper;
        const Pinned p = pinned_by_files({"node", "--test"}, dir);
        CHECK(p.own_zone.empty());
        return !p.zone.empty();
    };
    const std::string fn = "function set(env, z) { env.TZ = z }\n";
    for (const std::string call : {"set(process.env, 'UTC')", "before(() => set(process.env, 'UTC'))", "beforeEach(() => { set(process.env, 'UTC') })", "const e = process.env\nset(e, 'UTC')", "const { env } = process\nset(env, 'UTC')", "set.call(null, process.env, 'UTC')", "before(set.bind(null, process.env, 'UTC'))", "set({}, 'UTC')\nset(process.env, 'UTC')", "set(\n  process.env,\n  'UTC',\n)"}) CHECK(sets(fn + call + "\n"));
    for (const std::string call : {"set({ ...process.env }, 'UTC')", "const e = { ...process.env }\nset(e, 'UTC')", "set({}, 'UTC')", "const { env } = process\nset({}, 'UTC')", "it('a', () => { set(process.env, 'UTC') })", "const old = process.env.TZ\nset(process.env, 'UTC')\nset(process.env, old)", "x()"}) CHECK(!sets(fn + call + "\n"));
    for (const std::string code : {"const set = (e) => { e.TZ = 'UTC' }\nset(process.env)", "const set = e => (e['TZ'] = 'UTC')\nset(process.env)", "function set(z, e) { e.TZ = z }\nset('UTC', process.env)", "function set(z, e = process.env) { e.TZ = z }\nset('UTC')", "function b(e) { e.TZ = 'UTC' }\nfunction a(e) { b(e) }\na(process.env)", "function set(e) { Object.assign(e, { TZ: 'UTC' }) }\nset(process.env)", "function un(e) { delete e.TZ }\nun(process.env)",
                                   "function set(e) { if (e.TZ !== 'UTC') e.TZ = 'UTC' }\nset(process.env)", "((e) => { e.TZ = 'UTC' })(process.env)", "(function (e) { e.TZ = 'UTC' }(process.env))", "const h = { set(e) { e.TZ = 'UTC' } }\nh.set(process.env)", "class Z { constructor(e) { e.TZ = 'UTC' } }\nnew Z(process.env)", "function set({ env }) { env.TZ = 'UTC' }\nset({ env: process.env })", "function set({ env: e }) { e.TZ = 'UTC' }\nset(process)", "function set(p) { p.env.TZ = 'UTC' }\nset(process)",
                                   "function a(e) {\n  const b = () => { e.TZ = 'UTC' }\n  b()\n}\na(process.env)", "function use(e) { before(() => { e.TZ = 'UTC' }) }\nuse(process.env)", "const set = (e) => (z) => { e.TZ = z }\nset(process.env)('UTC')", "class Z {\n  constructor() { this.env = process.env }\n  set() { this.env.TZ = 'UTC' }\n}\nnew Z().set()", "function a(e, n) { if (n) a(e, n - 1); else e.TZ = 'UTC' }\na(process.env, 2)"})
        CHECK(sets(code + "\n"));
    for (const std::string code : {"function set(e) { e.TZ ||= 'UTC' }\nset(process.env)", "function set(e) { if (!e.TZ) e.TZ = 'UTC' }\nset(process.env)", "function b(e) { e.TZ = 'UTC' }\nfunction a(e) { b({ ...e }) }\na(process.env)", "((e) => { e.TZ = 'UTC' })({})", "function run(e, f) {\n  const old = e.TZ\n  e.TZ = 'UTC'\n  f()\n  e.TZ = old\n}\nrun(process.env, g)", "function get(e) { return e.TZ === 'UTC' }\nget(process.env)", "const e = process.env\nfunction set(e) { e.TZ = 'UTC' }\nset({})", "function set({ env }) { env.TZ = 'UTC' }\nset({ env: {} })", "const set = (e) => () => { e.TZ = 'UTC' }\nset(process.env)"})
        CHECK(!sets(code + "\n"));
    // The name of the variable, or an object with it
    CHECK(sets("function put(k, v) { process.env[k] = v }\nput('TZ', 'UTC')\n") && !sets("function put(k, v) { process.env[k] = v }\nput('A', 'UTC') // TZ\n") && sets("function put(v) { Object.assign(process.env, v) }\nput({ TZ: 'UTC' })\n") && !sets("function put(v) { Object.assign(process.env, v) }\nput({ A: 'TZ' })\n") && sets("function put(v) { for (const k in v) process.env[k] = v[k] }\nput({ TZ: 'UTC' })\n"));
    CHECK(!sets("function put(k, v) { if (v === undefined) delete process.env[k]; else process.env[k] = v }\nconst old = process.env.TZ\nput('TZ', 'UTC')\nput('TZ', old)\n") && !sets("function put(v) { Object.assign(process.env, v) }\nconst old = process.env.TZ\nput({ TZ: 'UTC' })\nput({ TZ: old })\n"));
    // What a function returns
    const std::string make = "function make(e, z) {\n  let old\n  const set = () => { old = e.TZ; e.TZ = z }\n  const undo = () => { e.TZ = old }\n  return { set, undo }\n}\n";
    CHECK(sets("const make = (z) => () => { process.env.TZ = z }\nbefore(make('UTC'))\n") && sets("const make = (z) => () => { process.env.TZ = z }\nconst utc = make('UTC')\nutc()\n") && !sets("const make = (z) => () => { process.env.TZ = z }\nconst utc = make('UTC')\n") && sets("const set = (e) => () => { e.TZ = 'UTC' }\nbefore(set(process.env))\n"));
    CHECK(sets(make + "const { set, undo } = make(process.env, 'UTC')\nbefore(set)\n") && sets(make + "const { set: on } = make(process.env, 'UTC')\non()\n") && sets(make + "const z = make(process.env, 'UTC')\nbefore(() => z.set())\n") && !sets(make + "const z = make({}, 'UTC')\nbefore(() => z.set())\n") && !sets(make + "const { set, undo } = make(process.env, 'UTC')\nset()\nundo()\n"));
    // In other files, and in TypeScript
    CHECK(sets("const { set } = require('./h')\nset(process.env, 'UTC')\n", fn + "module.exports = { set }\n") && !sets("const { set } = require('./h')\nset({}, 'UTC')\n", fn + "module.exports = { set }\n") && sets("require('./h')(process.env)\n", "module.exports = (e) => { e.TZ = 'UTC' }\n") && sets("import { put } from './h.js'\nput('TZ', 'UTC')\n", "export function put(k, v) { process.env[k] = v }\n") && sets("import { make } from './h.js'\nconst { set } = make(process.env, 'UTC')\nbefore(set)\n", "export " + make));
    CHECK(sets("function set(env: NodeJS.ProcessEnv, z: string): void { env.TZ = z }\nset(process.env, 'UTC')\n", "", "ts") && sets("const set = (env: Record<string, string | undefined>, z = 'UTC'): void => { env.TZ = z }\nset(process.env)\n", "", "ts") && sets("function set(env: any) { (env as any).TZ = 'UTC' }\nset(process.env as any)\n", "", "ts") && sets("(process.env as any)['TZ'] = 'UTC'\n", "", "ts") && !sets("const z = (process.env as any).TZ\n", "", "ts"));
}

// AVA gives each file a thread, where process.env is a copy, or a process of its own.
static void zone_in_ava() {
    const TempDir tmp;
    int at = 0;
    using Files = std::map<std::string, std::string>;
    const std::string set = "process.env.TZ = 'UTC'\n", test = "test('a', t => t.pass())\n";
    auto is = [&](const std::string& found, const std::string& command, const Files& more = {}, const std::string& code = "") {
        const auto dir = tmp.path() / ("v" + std::to_string(++at));
        Files files = {{"test/a.test.js", code.empty() ? set + test : code}, {"test/b.test.js", test}};
        for (const auto& [file, text] : more) files[file] = text;
        for (const auto& [file, text] : files) {
            std::filesystem::create_directories((dir / file).parent_path());
            std::ofstream(dir / file) << text;
        }
        const Pinned p = pinned_by_files({"sh", "-c", command}, dir);
        return found == (!p.zone.empty() ? "all" : p.own_zone.empty() ? "none" : "one");
    };
    const std::string fork = "npx ava --no-worker-threads";
    auto package = [](const std::string& ava) { return Files{{"package.json", "{\"ava\": {" + ava + "}}"}}; };
    auto version = [](const char* v) { return Files{{"node_modules/ava/package.json", std::string("{\"version\": \"") + v + "\"}"}}; };
    CHECK(is("none", "ava") && is("one", fork) && is("one", "ava", package("\"workerThreads\": false")) && is("none", "ava --worker-threads", package("\"workerThreads\": false")) && is("one", "ava", {{"ava.config.js", "export default { workerThreads: false }\n"}}) && is("one", "ava --config my.config.js", {{"my.config.js", "export default { workerThreads: false }\n"}}) && is("none", "ava", {{"ava.config.js", "export default {\n  // workerThreads: false\n}\n"}}));
    CHECK(is("one", "ava", version("3.15.0")) && is("none", "ava", version("4.0.0")));
    CHECK(is("one", fork, {}, "test.before(() => { process.env.TZ = 'UTC' })\n" + test) && is("one", fork, {}, "test.serial.beforeEach(t => { process.env.TZ = 'UTC' })\n" + test) && is("none", fork, {}, "test.after.always(() => { delete process.env.TZ })\n" + test) && is("none", fork, {}, test));
    CHECK(is("all", fork + " test/a.test.js") && is("all", fork + " test/a.test.js:4,7-9") && is("none", fork + " test/b.test.js") && is("all", fork + " 'test/a*'") && is("one", fork + " -m 'x*' -T 10s test"));
    CHECK(is("none", fork, package("\"files\": [\"test/b*\"]")) && is("none", fork, package("\"files\": [\"!test/a*\"]")) && is("all", fork, package("\"files\": [\"test/*\", \"!test/b*\"]")));
    CHECK(is("none", fork, {{"test/_c.js", set}, {"test/helpers/c.js", set}, {"test/c.ts", set}}, test) && is("one", fork, {{"x/test-c.js", set + test}}, test));
    // What is loaded first. The configuration runs in the process that starts the threads.
    CHECK(is("all", fork, package("\"environmentVariables\": {\"A\": \"b\", \"TZ\": \"UTC\"}"), test) && is("none", "ava", package("\"environmentVariables\": {\"TZ\": \"UTC\"}"), test) && is("none", fork, package("\"environmentVariables\": {\"MY_TZ\": \"UTC\"}"), test));
    CHECK(is("all", "ava", {{"ava.config.js", set + "export default {}\n"}}, test) && is("all", "ava", {{"ava.config.mjs", "export default () => {\n  process.env.TZ = 'UTC'\n  return {}\n}\n"}}, test));
    const std::string required = "export default { workerThreads: false, require: ['./set.js'] }\n";
    CHECK(is("all", "ava", {{"ava.config.js", required}, {"set.js", set}}, test) && is("all", "ava", {{"ava.config.js", required}, {"set.js", "export default () => { process.env.TZ = 'UTC' }\n"}}, test) && is("none", "ava", {{"ava.config.js", required}, {"set.js", "export const f = () => { process.env.TZ = 'UTC' }\n"}}, test) && is("all", fork + " --node-arguments=--import=./set.js", {{"set.js", set}}, test));
}

// Folders that make and the shell go to, if only running something could tell which
static void folders_of_a_command() {
    const TempDir tmp;
    int at = 0;
    const std::string utc = "test:\n\tTZ=UTC pytest\n", ours = "test:\n\tpytest\n";
    auto by = [&](const std::string& recipe, const std::map<std::string, std::string>& more = {}, const std::string& front = "") {
        const auto dir = tmp.path() / ("f" + std::to_string(++at));
        std::map<std::string, std::string> files = {{"s/Makefile", utc}, {"r/Makefile", ours}, {"Makefile", front + "all:\n\t" + recipe + "\n"}};
        for (const auto& [file, text] : more) files[file] = text;
        for (const auto& [file, text] : files) {
            std::filesystem::create_directories((dir / file).parent_path());
            std::ofstream(dir / file) << text;
        }
        return pinned_by_files({"make"}, dir).zone;
    };
    const std::string found = "s/Makefile";
    for (const std::string recipe : {"$(MAKE) -C $(shell ./x)", "$(MAKE) --directory=$(shell ./x) test", "$(MAKE) -C$(shell ./x)", "$(MAKE) -C ./$(shell ./x)/", "$(MAKE) -C $$(./x) test A=1", "$(MAKE) -C `./x`", "cd $(shell ./x) && $(MAKE)", "cd $$(./x); $(MAKE)", "D=$$(./x); $(MAKE) -C $$D", "./x | xargs -n1 $(MAKE) -C",
                                    "./x | xargs -I{} $(MAKE) -C {} test", "for d in $(shell ./x); do $(MAKE) -C $$d; done", "for d in $$(./x); do $(MAKE) -C $$d || exit 1; done", "$(foreach d,$(shell ./x),$(MAKE) -C $(d);)"})
        CHECK(by(recipe) == found && by(recipe, {{"s/Makefile", ours}}).empty());
    CHECK(by("$(MAKE) -C $(D)", {}, "D := $(shell ./x)\n") == found && by("$(MAKE) -C $$D", {}, "export D = $(shell ./x)\n") == found && by("$(MAKE) -C r$(shell ./x)").empty() && by("$(MAKE) -C $(shell ./x)/s") == found && by("$(MAKE) -C $(shell echo r)").empty());
    // A loop goes to each folder in its list.
    for (const std::string recipe : {"for d in r s; do $(MAKE) -C $$d; done", "for d in $(DIRS); do $(MAKE) -C $${d} test || exit 1; done", "@set -e; for d in r s; do \\\n\t  (cd $$d && $(MAKE)); \\\n\tdone", "for d in */; do $(MAKE) -C $$d; done", "D=s; $(MAKE) -C $$D", "D=s && cd $$D && $(MAKE)", "(cd r && $(MAKE)); (cd s && $(MAKE))", "for a in r; do for d in s; do $(MAKE) -C $$d; done; done", "f=s/Makefile; $(MAKE) -C $${f%/*}", "for d in */; do $(MAKE) -C $${d%/}; done", "d=x/s; $(MAKE) -C $${d##*/}",
                                    "sh -c 'for d in r s; do $(MAKE) -C $$d; done'", "pushd s && $(MAKE) && popd", "pushd r; popd; $(MAKE) -C s", "cd r && cd - && $(MAKE) -C s", "for f in $$(find . -mindepth 2 -name Makefile); do $(MAKE) -C $$(dirname $$f); done", "ls | while read d; do $(MAKE) -C $$d; done", "for d in r s; do if [ -d $$d ]; then $(MAKE) -C $$d; fi; done"})
        CHECK(by(recipe, {}, "DIRS = r s\n") == found && by(recipe, {{"s/Makefile", ours}}, "DIRS = r s\n").empty());
    CHECK(by("for d in r; do $(MAKE) -C $$d; done").empty() && by("for d in r; do cd $$d; cd ..; done; $(MAKE) -C s") == found && by("for d in s; do cd $$d; done; $(MAKE)") == found && by("(cd r); $(MAKE) -C s") == found && by("for d in; do x; done; for").empty());
    // The same in a script, which often starts with its own folder.
    auto script = [&](const std::string& text) { return by("ci/t.sh", {{"ci/t.sh", "#!/bin/sh\n" + text}, {"ci/lib.sh", "TOP=\"$(cd \"$HERE/..\" && pwd)\"\n"}}); };
    CHECK(script("cd \"$(dirname \"$0\")/..\"\nmake -C s\n") == found && script("HERE=\"$(cd -- \"$(dirname -- \"${BASH_SOURCE[0]}\")\" && pwd)\"\ncd \"$HERE/../s\"\nmake test\n") == found && script("cd \"${0%/*}/../r\"\nmake\n").empty());
    CHECK(script("HERE=$(cd $(dirname $0) && pwd)\n. \"$HERE/lib.sh\"\ncd \"$TOP\"\nMAKE_BIN=\"${MAKE:-make}\"\nexec \"$MAKE_BIN\" -C s\n") == found && script("cd \"$NOBODY_KNOWS\"\nmake -C s\n") == found && script("make -C s 2>&1 | tee log\nmake -C r > test\n") == found && script("out=$(make -C s 2>&1)\necho \"$out\"\n") == found);
}

// Folders that a script or a function of the shell gets as an argument
static void arguments_of_the_shell() {
    const TempDir tmp;
    int at = 0;
    using Files = std::map<std::string, std::string>;
    // `script` is t.sh, and @ in it or in the command stands for the folder.
    auto found = [&](const std::string& script, const std::string& command, const std::string& folder, const Files& more = {}) {
        const auto dir = tmp.path() / ("a" + std::to_string(++at));
        auto with = [&](std::string text) {
            for (size_t i; (i = text.find('@' + std::string("@"))) != std::string::npos;) text.replace(i, 2, folder);
            return text;
        };
        Files files = more;
        files["t.sh"] = with(script), files["s/Makefile"] = "test:\n\tTZ=UTC pytest\n", files["r/Makefile"] = "test:\n\tpytest\n";
        for (const auto& [file, text] : files) {
            std::filesystem::create_directories((dir / file).parent_path());
            std::ofstream(dir / file) << text;
        }
        return pinned_by_files({"sh", "-c", with(command)}, dir).zone == "s/Makefile";
    };
    auto tells = [&](const std::string& script, const std::string& command = "bash ./t.sh @@", const Files& more = {}) { return found(script, command, "s", more) && !found(script, command, "r", more); };
    for (const std::string script : {"cd \"$1\"\nmake\n", "make -C \"${1}\" test\n", "(cd $1 && make)\n", "dir=\"$1\"\ncd \"$dir\"\nmake\n", "cd \"${1:-x}\"\nmake\n", "D=\"${1:?usage: t.sh dir}\"\ncd \"$D\"\nmake\n", "cd \"./$1/\"\nmake\n", "for d in \"$@\"; do make -C \"$d\"; done\n", "for d; do\n  make -C \"$d\"\ndone\n", "while [ $# -gt 0 ]; do\n  make -C \"$1\"\n  shift\ndone\n", "set -- r $1\nmake -C \"$2\"\n", "make -C \"${@: -1}\"\n",
                                     "sh ./u.sh x \"$@\"\n", "D=$(basename \"$1\")\nmake -C \"$D\"\n", "if [ \"$1\" = s ]; then\n  cd s\nelse\n  cd r\nfi\nmake\n", "case \"$1\" in\n  s) make -C s;;\n  r) make -C r;;\nesac\n", "eval \"make -C $1\"\n", "A=(\"$@\")\nmake -C \"${A[0]}\"\n", "sh -c 'cd \"$1\" && make' _ \"$1\"\n", "[ -d \"$1\" ] && cd \"$1\" # goes there\nmake\n"})
        CHECK(tells(script, "bash ./t.sh @@", {{"u.sh", "cd \"$2\"\nmake\n"}}));
    const std::string there = "cd \"$1\"\nmake\n";
    for (const std::string command : {"sh -eu t.sh @@", "sh t.sh r && sh t.sh @@", "A=b sh t.sh @@ > out 2>&1", "sh t.sh @@ | cat", "for d in r @@; do sh t.sh $d; done"}) CHECK(tells(there, command));
    CHECK(tells("shift 2\ncd \"$1\"\nmake\n", "sh t.sh x y @@") && tells("d=$1\nshift\nmake -C \"$d\" \"$@\"\n", "sh t.sh @@ test") && tells("cd \"$1\"\nshift\n\"$@\"\n", "sh t.sh @@ make test") && tells("cd \"${1%/}\"\nmake\n", "sh t.sh @@/") && tells(there, "make -f M D=@@", {{"M", "test:\n\tsh t.sh $(D)\n"}}));
    CHECK(tells("while [ $# -gt 0 ]; do\n  case \"$1\" in\n    -d) D=\"$2\"; shift 2;;\n    *) shift;;\n  esac\ndone\nmake -C \"$D\"\n", "sh t.sh -v -d @@") && tells("while getopts \"d:v\" o; do\n  case $o in\n    d) D=$OPTARG;;\n  esac\ndone\nmake -C \"$D\"\n", "sh t.sh -v -d @@") && tells("while getopts v o; do :; done\nshift $((OPTIND - 1))\nmake -C \"$1\"\n", "sh t.sh -v @@"));
    // Functions
    const std::string f = "run() {\n  (cd \"$1\" && make)\n}\n";
    for (const std::string script : {f + "run @@\n", f + "for d in r @@; do run $d; done\n", f + "run r\nrun @@\n", f + "if run @@; then echo ok; fi\n", f + "out=$(run @@)\n", f + "! run @@ | tee out\n", std::string("function run {\n  cd \"$1\" && make\n}\nrun @@\n"), std::string("run()\n{\n  local d=\"$1\"\n  make -C \"$d\"\n}\nrun @@\n"), std::string("run() (\n  cd \"$1\"\n  make\n)\nrun @@\n"), std::string("go() { cd \"$1\" || exit 1; }\ngo @@\nmake\n"), std::string("a() { b x \"$@\"; }\nb() { make -C \"$2\"; }\na @@\n"),
                                     std::string("in_dir() { (cd \"$1\"; shift; \"$@\"); }\nin_dir @@ make\n"), std::string("retry() { \"$@\" || \"$@\"; }\nt() { make -C \"$1\"; }\nretry t @@\n"), std::string("D=(\n  r\n  @@\n)\nrun() { make -C \"$1\"; }\nfor d in \"${D[@]}\"; do run \"$d\"; done\n"), std::string("run() { make -C @@; }\ntrap run EXIT\n"), std::string("pick() { D=$1; }\npick @@\nmake -C \"$D\"\n"), std::string("run() {\n  [ -d \"$1\" ] || { echo no; return 1; }\n  make -C \"$1\"\n}\nrun @@\n"), std::string(". ./lib.sh\nlib @@\n")})
        CHECK(tells(script, "bash t.sh", {{"lib.sh", "lib() { make -C \"$1\"; }\n"}}));
    CHECK(tells("main() {\n  cd \"$1\"\n  make\n}\nmain \"$@\"\n") && tells("cmd_t() { make -C \"$1\"; }\nc=$1; shift\n\"cmd_$c\" \"$@\"\n", "sh t.sh t @@"));
    // Never called, or it calls itself
    CHECK(!found("run() { cd s; make; }\ncd r\nmake\n", "sh t.sh", "") && found("run() { [ -z \"$1\" ] && return; make -C \"$1\"; shift; run \"$@\"; }\nrun r s\n", "sh t.sh", "") && !found("a() { a; a; b; }\nb() { a; b x; }\na\n", "sh t.sh", ""));
    // Nobody can tell: every folder counts.
    for (const std::string script : {"read -r d < list\nmake -C \"$d\"\n", "D=x\nmake -C \"${D@Q}\"\n", "make -C \"$(./x $1)\"\n"}) CHECK(found(script, "sh t.sh r", ""));
    CHECK(found(there, "ls | xargs -n1 sh t.sh", "") && found("", "find . -name Makefile -execdir make \\;", "") && found(there, "find . -type d -exec sh t.sh {} \\;", ""));
    // Two ways through an "if"
    CHECK(found("if [ -n \"$X\" ]; then D=s; else D=r; fi\nmake -C $D\n", "sh t.sh", "") && found("if x; then cd s; else cd r; fi\nmake\n", "sh t.sh", "") && !found("if [ a = b ]; then cd s; else cd r; fi\nmake\n", "sh t.sh", ""));
    std::string many;
    for (int i = 0; i < 40; ++i) many += "if x" + std::to_string(i) + "; then A" + std::to_string(i) + "=1; else D=r; fi\n";
    CHECK(found("D=s\n" + many + "make -C $D\n", "sh t.sh", ""));
    // LC_ALL=C in front of a program that is no test, and text that is no command
    auto language = [&](const std::string& script) {
        std::ofstream(tmp.path() / "l.sh") << script;
        return !pinned_by_files({"sh", "-c", "sh l.sh # " + std::to_string(++at)}, tmp.path()).language.empty();
    };
    CHECK(!language("ls | LC_ALL=C sort -u\npytest\n") && language("export LC_ALL=C\npytest\n") && language("LC_ALL=C pytest\n") && !found("cat <<END\nmake -C s\nEND\nmake -C r\n", "sh t.sh", "") && found("su - me <<'END'\nmake -C s\nEND\n", "sh t.sh", "") && found("cat <<END | sh\nmake -C s\nEND\n", "sh t.sh", ""));
    for (const std::string script : {"run() {", "case $1 in", "if", "while [", "function", "function a {", "A=(", "for d", "sh -c '$1", "${1", "${1:", "$(", "esac", "getopts", "while getopts", "a() (", "shift 9", "set --", "I=if\n$I x; then y; fi", "C=case\n$C a in a) b;; esac", "I=while\n$I [ $1 ]; do shift; done", "F=function\n$F a { b; }"}) CHECK(!found(script, "sh t.sh r", ""));
}

// process.env in a field, in a list or from a function
static void zone_in_objects() {
    const TempDir tmp;
    int at = 0;
    auto sets = [&](const std::string& code, const std::string& helper = "", const std::string& end = "js") {
        const auto dir = tmp.path() / ("o" + std::to_string(++at));
        std::filesystem::create_directories(dir);
        std::ofstream(dir / ("a.test." + end)) << code << "\n";
        if (!helper.empty()) std::ofstream(dir / "h.js") << helper << "\n";
        const Pinned p = pinned_by_files({"node", "--test"}, dir);
        CHECK(p.own_zone.empty());
        return !p.zone.empty();
    };
    const std::string z = "class Z {\n  constructor(e) { this.env = e }\n  set() { this.env.TZ = 'UTC' }\n  get() { return this.env.TZ }\n}\n";
    for (const std::string code : {"new Z(process.env).set()", "const z = new Z(process.env)\nz.set()", "const z = new Z(process.env)\nbefore(() => z.set())", "let z\nbefore(() => { z = new Z(process.env); z.set() })", "const y = new Z({})\nconst z = new Z(process.env)\ny.get()\nz.set()", "class Y extends Z {}\nnew Y(process.env).set()", "class Y extends Z { constructor(e) { super(e) } }\nnew Y(process.env).set()"}) CHECK(sets(z + code));
    for (const std::string code : {"new Z({}).set()", "new Z({ ...process.env }).set()", "const z = new Z(process.env)\nz.get()", "const y = new Z({})\nconst z = new Z(process.env)\ny.set()\nz.get()"}) CHECK(!sets(z + code));
    CHECK(sets("const { Z } = require('./h')\nnew Z(process.env).set()", z + "module.exports = { Z }") && sets("const { Z } = require('./h')\nconst z = new Z(process.env)\nbefore(() => z.set())", z + "module.exports = { Z }") && !sets("const { Z } = require('./h')\nnew Z({}).set()", z + "module.exports = { Z }"));
    const std::string uses = "  set() { this.env.TZ = 'UTC' }\n}\n";
    CHECK(sets("class Z {\n  env = process.env\n" + uses + "new Z().set()") && !sets("class Z {\n  env = { ...process.env }\n" + uses + "new Z().set()") && sets("class Z {\n  #env\n  constructor(e) { this.#env = e }\n  set() { this.#env.TZ = 'UTC' }\n}\nnew Z(process.env).set()") && sets("class Z { static env = process.env }\nZ.env.TZ = 'UTC'") && sets("class Z {\n  get env() { return process.env }\n" + uses + "new Z().set()"));
    CHECK(sets("class Z {\n  use(e) { this.env = e; return this }\n" + uses + "new Z().use(process.env).set()") && sets("class Z {\n" + uses + "const z = new Z()\nz.env = process.env\nz.set()") && sets("class Z {\n  constructor(o) { this.env = o.env }\n" + uses + "new Z({ env: process.env }).set()") && sets("class Z {\n  constructor(e) { this.env = e; this.set() }\n" + uses + "new Z(process.env)"));
    CHECK(sets("class Z {\n  constructor(private readonly env: Env) {}\n  set(z: string): void { this.env.TZ = z }\n}\nnew Z(process.env).set('UTC')", "", "ts") && sets("class Z {\n  private readonly env: any = process.env\n  set(z: string): void { this.env!.TZ = z }\n}\nnew Z().set('UTC')", "", "ts") && sets("const o: { env: any } = { env: process.env }\no.env.TZ = 'UTC'", "", "ts") && sets("const get = (): NodeJS.ProcessEnv => process.env\nget().TZ = 'UTC'", "", "ts"));
    // Objects, lists and choices
    for (const std::string code : {"const o = { env: process.env }\no.env.TZ = 'UTC'", "const o = { a: { env: process.env } }\no.a.env.TZ = 'UTC'", "const o = {}\no.env = process.env\no.env.TZ = 'UTC'", "const o = { env: process.env, set() { this.env.TZ = 'UTC' } }\no.set()", "const o = { env: process.env }\nconst { env: e } = o\ne.TZ = 'UTC'", "const o = { env: process.env }\nfunction set(x) { x.env.TZ = 'UTC' }\nset(o)", "const p = process\np.env.TZ = 'UTC'", "const p = require('node:process')\np.env.TZ = 'UTC'",
                                   "for (const e of [process.env]) e.TZ = 'UTC'", ";[process.env].forEach((e) => { e.TZ = 'UTC' })", "const l = [{}, process.env]\nl.forEach((e) => { e.TZ = 'UTC' })", "const l = [process.env]\nl[0].TZ = 'UTC'", "const [a, b] = [{}, process.env]\nb.TZ = 'UTC'", "const l = []\nl.push(process.env)\nl[0].TZ = 'UTC'", "const e = o.env || process.env\ne.TZ = 'UTC'", "const e = o.env ?? process.env\ne.TZ = 'UTC'", "const e = a ? process.env : {}\ne.TZ = 'UTC'", ";(o.env || process.env).TZ = 'UTC'",
                                   "function set(e, z) { e.TZ = z }\nset.apply(null, [process.env, 'UTC'])", "function set(e, z) { e.TZ = z }\nReflect.apply(set, null, [process.env, 'UTC'])", "function set(e, z) { e.TZ = z }\nset(...[process.env, 'UTC'])"})
        CHECK(sets(code));
    for (const std::string code : {"const o = { env: {} }\no.env.TZ = 'UTC' // process", "const l = [{}, process.env]\nl[0].TZ = 'UTC'", "for (const e of [{}]) e.TZ = 'UTC' // process", "const l = [process.env]\nfor (const e of l) f(e.TZ)", "const e = process.env && {}\ne.TZ = 'UTC'"}) CHECK(!sets(code));
    // What a function or a file gives
    for (const std::string code : {"get().TZ = 'UTC'", "const e = get()\ne.TZ = 'UTC'", "function set(e) { e.TZ = 'UTC' }\nset(get())", "Object.assign(get(), { TZ: 'UTC' })"}) CHECK(sets("const get = () => process.env\n" + code) && !sets("const get = () => ({ ...process.env })\n" + code) && sets("const { get } = require('./h')\n" + code, "exports.get = () => { const e = process.env; return e }"));
    CHECK(sets("const same = (e) => e\nsame(process.env).TZ = 'UTC'") && sets("const make = () => ({ env: process.env })\nmake().env.TZ = 'UTC'") && !sets("const get = () => process.env\nif (get().TZ === 'UTC') f()"));
    CHECK(sets("const { env } = require('./h')\nenv.TZ = 'UTC'", "exports.env = process.env") && sets("import { env as e } from './h.js'\ne.TZ = 'UTC'", "const { env } = process\nexport { env }") && sets("import e from './h.js'\ne.TZ = 'UTC'", "export default process.env") && sets("import * as h from './h.js'\nh.e.TZ = 'UTC'", "export { env as e } from 'node:process'") && sets("const h = require('./h')\nh.env.TZ = 'UTC'", "module.exports = { env: process.env }") && sets("const e = require('./h')\ne.TZ = 'UTC'", "module.exports = process.env") && !sets("const { env } = require('./h')\nenv.TZ = 'UTC'", "exports.env = { ...process.env }"));
    // Files that a program made, with the same short names everywhere
    std::string made = "process.env.A;";
    for (int i = 0; i < 4000; ++i) made += "function a(b,c){return a(b.c||c,{c:b,d:[c,a(b)]})}a.b=a(process.env,a).c;";
    CHECK(!sets("// TZ\n" + made) && sets("process.env.TZ = 'UTC'\n" + made));
}

// npm test -- a, and what other tools hand to a script
static void options_behind_a_script() {
    const TempDir tmp;
    int at = 0;
    using Files = std::map<std::string, std::string>;
    // Which of a.test.js, which sets TZ, and b.test.js sees the country: "none" of them has lost it, "one" or "all"
    auto is = [&](const std::string& found, const std::string& script, const std::string& command, const Files& more = {}) {
        const auto dir = tmp.path() / ("p" + std::to_string(++at));
        Files files = {{"package.json", "{\"scripts\": {\"test\": \"" + script + "\"}}"}, {"test/a.test.js", "process.env.TZ = 'UTC'\n"}, {"test/b.test.js", ""}, {"set.js", "process.env.TZ = 'UTC'\n"}, {"o.config.js", "module.exports = { globalSetup: './set.js' }\n"}};
        for (const auto& [file, text] : more) files[file] = text;
        for (const auto& [file, text] : files) {
            std::filesystem::create_directories((dir / file).parent_path());
            std::ofstream(dir / file) << text;
        }
        const Pinned p = pinned_by_files({"sh", "-c", command}, dir);
        const std::string is = !p.zone.empty() ? "all" : p.own_zone.empty() ? "none" : "one";
        if (is != found) std::cerr << command << ": " << is << " and not " << found << ", zone '" << p.zone << "', " << p.own_zone.size() << " of " << p.test_files << " files\n";
        return is == found;
    };
    for (const std::string to : {"npm test -- ", "npm run --silent test -- ", "npm run test ", "yarn test ", "yarn test -- ", "yarn run test ", "pnpm test ", "pnpm run test ", "bun run test ", "bun run test -- ", "node --run test -- "}) CHECK(is("none", "node --test", to + "test/b.test.js") && is("all", "node --test", to + "test/a.test.js") && is("one", "node --test", to));
    for (const std::string to : {"npm test -- ", "yarn test ", "pnpm test ", "bun run test "}) {
        CHECK(is("none", "vitest run", to + "--pool=threads") && is("one", "vitest run", to + "--reporter dot") && is("all", "jest", to + "--config o.config.js") && is("all", "jest", to + "--globalSetup ./set.js") && is("all", "mocha test/b.test.js", to + "--require ./set.js") && is("one", "ava", to + "--no-worker-threads") && is("none", "ava --no-worker-threads", to + "test/b.test.js"));
        const Files two = {{"t.sh", "cd \"$1\"\nmake\n"}, {"s/Makefile", "all:\n\tTZ=UTC jest\n"}, {"r/Makefile", "all:\n\tjest\n"}};
        CHECK(is("all", "sh t.sh", to + "s", two) && is("none", "sh t.sh", to + "r", two) && is("all", "echo a && sh ./t.sh", to + "s", two));
    }
    // npm keeps options for itself up to "--".
    CHECK(is("one", "ava", "npm test -- --no-worker-threads") && is("none", "ava", "npm test --no-worker-threads") && is("all", "mocha test/b.test.js", "npm test --file ./set.js") && is("one", "node --test", "npm test --loglevel error") && is("none", "vitest run", "npm t -- --pool threads"));
    // Yarn hands on the "--" since version 2 and pnpm since 10, or behind "run". Vitest and AVA do not look behind it.
    const Files berry = {{".yarnrc.yml", ""}};
    auto version = [](const char* v) { return Files{{"node_modules/.modules.yaml", std::string("packageManager: pnpm@") + v + "\n"}}; };
    CHECK(is("none", "ava", "yarn test -- --no-worker-threads", berry) && is("one", "ava", "yarn test --no-worker-threads", berry) && is("one", "ava", "yarn test -- --no-worker-threads") && is("none", "ava", "yarn test -- --no-worker-threads", {{"package.json", R"({"packageManager": "yarn@4.1.0", "scripts": {"test": "ava"}})"}}));
    CHECK(is("one", "ava", "pnpm test -- --no-worker-threads", version("9.1.0")) && is("none", "ava", "pnpm test -- --no-worker-threads", version("10.2.0")) && is("one", "ava", "pnpm test -- --no-worker-threads") && is("none", "ava", "pnpm run test -- --no-worker-threads"));
    CHECK(is("all", "mocha test/b.test.js", "pnpm test -r ./set.js"));
    // Only the script itself gets them, and not "pretest".
    CHECK(is("one", "", "npm test -- --no-worker-threads", {{"package.json", R"({"scripts": {"pretest": "mocha", "test": "ava"}})"}, {"test/a.test.js", "describe('a', () => {\n  before(() => { process.env.TZ = 'UTC' })\n  after(() => { process.env.TZ = old })\n})\nconst old = process.env.TZ\n"}}));
    // One package of a workspace, Lerna, Turborepo, Nx and npm-run-all
    const Files web = {{"web/package.json", R"({"name": "web", "scripts": {"test": "ava", "build": "ava"}})"}, {"web/a.test.js", "process.env.TZ = 'UTC'\n"}, {"web/b.test.js", ""}, {"test/a.test.js", ""}, {"pnpm-workspace.yaml", "packages:\n  - web\n"}, {"lerna.json", R"({"packages": ["web"]})"}};
    auto with = [&](Files more) { return more.insert(web.begin(), web.end()), more; };
    const std::string root = R"({"workspaces": ["web"], "scripts": {"test": "ava"}})";
    for (const std::string command : {"npm test -w web -- ", "npm -w web test -- ", "yarn workspace web test ", "yarn workspace web run test ", "pnpm --filter web test ", "pnpm -r test ", "npm test -ws -- ", "npx lerna run test -- "}) CHECK(is("one", "", command + "--no-worker-threads", with({{"package.json", root}})) && is("none", "", command, with({{"package.json", root}})));
    const std::string turbo = R"({"tasks": {"test": {"dependsOn": ["build"]}, "build": {}}})";
    CHECK(is("one", "", "turbo run test -- --no-worker-threads", with({{"package.json", root}, {"turbo.json", turbo}})) && is("none", "", "turbo run test -- --no-worker-threads", with({{"package.json", root}, {"turbo.json", turbo}, {"web/package.json", R"({"name": "web", "scripts": {"test": "x", "build": "ava"}})"}})));
    const Files nx = with({{"package.json", root}, {"nx.json", "{}"}, {"web/project.json", R"({"name": "web", "targets": {"unit": {"command": "ava web", "dependsOn": ["pre"]}, "pre": {"command": "ava"}, "alone": {"executor": "nx:run-commands", "options": {"command": "ava web", "forwardAllArgs": false}}}})"}});
    CHECK(is("one", "", "nx unit web --no-worker-threads", nx) && is("one", "", "nx run web:unit -- --no-worker-threads", nx) && is("one", "", "nx run-many -t unit -p web --skip-nx-cache --no-worker-threads", nx) && is("none", "", "nx unit web --verbose", nx) && is("none", "", "nx alone web --no-worker-threads", nx) && is("one", "", "nx test web --no-worker-threads", nx));
    const Files executor = with({{"package.json", root}, {"nx.json", "{}"}, {"web/vite.config.mjs", "export default {}\n"}, {"web/project.json", R"({"name": "web", "targets": {"unit": {"executor": "@nx/vitest:test", "options": {"configFile": "web/vite.config.mjs"}}, "old": {"executor": "@nx/vite:test"}}})"}});
    CHECK(is("one", "", "nx unit web", executor) && is("one", "", "nx old web", executor) && is("none", "", "nx unit web --pool=threads", executor) && is("none", "", "nx unit web --testFiles=b.test", executor));
    CHECK(is("all", "", "nx test web", with({{"package.json", root}, {"nx.json", "{}"}, {"web/set.js", "process.env.TZ = 'UTC'\n"}, {"web/jest.config.js", "module.exports = { globalSetup: './set' }\n"}, {"web/project.json", R"({"name": "web", "targets": {"test": {"executor": "@nx/jest:jest", "options": {"jestConfig": "web/jest.config.js"}}}})"}})));
    CHECK(is("one", "", "run-s 'unit -- --no-worker-threads' lint", {{"package.json", R"({"scripts": {"unit": "ava", "lint": "x"}})"}}) && is("none", "", "run-s unit lint", {{"package.json", R"({"scripts": {"unit": "ava", "lint": "x"}})"}}));
}

// The release is built with an old library where path.parent_path() can give the path itself.
static void folders_of_paths() {
    const std::string name = "b.js";
    for (const std::filesystem::path root : {"/r", "/r/", "r", ""}) {
        const auto file = root / ("a/" + name);
        CHECK(folder_of(file) == root / "a" && folder_of(folder_of(file / name)) == root / "a" && folder_of(file.lexically_normal()) == root / "a");
    }
    CHECK(folder_of("/") == "/" && folder_of("a") == "" && folder_of("") == "" && folder_of("/a/b/") == "/a/b");
}

// Lists, names and ways through a script. @@ is the folder that make runs in.
static void variables_of_the_shell() {
    const TempDir tmp;
    int at = 0;
    for (const std::string script : {
             "declare -r D=@@\nmake -C \"$D\"\n",
             "f() { local D=@@ E; make -C $D; }\nf\n",
             "declare D\nD=@@\nmake -C $D\n",
             "D=@@\nf() { local D=r; }\nf\nmake -C $D\n",
             "D=@@\nf() { local D; D=r; }\nf\nmake -C $D\n",
             "D=r\nf() { declare -g D=@@; }\nf\nmake -C $D\n",
             "D=r\ng() { make -C $D; }\nf() { local D=@@; g; }\nf\n",
             "f() { local D=@@; g; make -C $D; }\ng() { local D=r; }\nf\n",
             "D=@@\n( D=r )\nmake -C $D\n",
             "D=@@\necho a | { read x; D=r; }\nmake -C $D\n",
             "D=@@\nf() ( D=r )\nf\nmake -C $D\n",
             "f() { if [ -n \"$CI\" ]; then D=r; else D=@@; fi; }\nf\nmake -C $D\n",
             "f() { if [ -z \"$CI\" ]; then D=@@; else D=r; fi; }\nf\nmake -C $D\n",
             "f() { case \"$X\" in \"\") D=@@;; *) D=r;; esac; }\nf a\nmake -C $D\n",
             "f() { D=@@; return; D=r; }\nf\nmake -C $D\n",
             "f() { [ -z \"$CI\" ] && { D=@@; return; }; D=r; }\nf\nmake -C $D\n",
             "f() { if [ -z \"$CI\" ]; then cd @@; else cd r; fi; }\nf\nmake\n",
             "g() { if [ -z \"$CI\" ]; then D=@@; else D=r; fi; }\nf() { g; }\nf\nmake -C $D\n",
             "for D in @@ r; do break; done\nmake -C $D\n",
             "D=./\nD+=@@\nmake -C $D\n",
             "A=()\nA+=(@@)\nmake -C \"${A[0]}\"\n",
             "A=(x y)\nA[1]=@@\nmake -C \"${A[1]}\"\n",
             "A=([0]=r [1]=@@)\nmake -C \"${A[1]}\"\n",
             "A=(@@ r)\nmake -C \"$A\"\n",
             "A=(r @@)\nmake -C \"${A[${#A[@]}-1]}\"\n",
             "A=(r @@)\nfor i in \"${!A[@]}\"; do make -C \"${A[$i]}\"; done\n",
             "A=(r @@)\nfor d in \"${A[@]:1}\"; do make -C $d; done\n",
             "D=r\nunset D\nmake -C ${D:-@@}\n",
             "declare -A M=([a]=@@)\nmake -C \"${M[a]}\"\n",
             "declare -A M=([\"a\"]=\"@@\" [\"b\"]=\"r\")\nmake -C \"${M[\"a\"]}\"\n",
             "declare -A M=(\n  [a]=@@\n  [b]=r\n)\nmake -C \"${M[a]}\"\n",
             "declare -A M\nM[a]=@@\nM[b]=r\nmake -C \"${M[a]}\"\n",
             "declare -A M\nM['a b']=@@\nmake -C \"${M['a b']}\"\n",
             "declare -A M=([a]=@@ [b]=r)\nk=a\nmake -C \"${M[${k}]}\"\n",
             "declare -A M=([a]=@@ [b]=r)\nfor k in \"${!M[@]}\"; do make -C \"${M[$k]}\"; done\n",
             "declare -A M=([@@]=a)\nfor k in \"${!M[@]}\"; do make -C \"$k\"; done\n",
             "declare -A M=([a]=@@ [b]=r)\nfor d in \"${M[@]}\"; do make -C \"$d\"; done\n",
             "declare -A M=([a]=r [b]=@@)\nf() { make -C \"${M[$1]}\"; }\nf b\n",
             "declare -A M\nfor k in a b; do M[$k]=@@; done\nmake -C \"${M[b]}\"\n",
             "declare -A M=([b]=r)\nmake -C \"${M[a]:-@@}\"\n",
             "declare -A M=([a]=\"make -C @@\")\n${M[a]}\n",
             "declare -A M=([a]=@@ [b]=s)\nunset \"M[b]\"\nfor d in \"${M[@]}\"; do make -C \"$d\"; done\n",
             "declare -A M=([a]=b) N=([b]=@@)\nmake -C \"${N[${M[a]}]}\"\n",
             "declare -A M\nif [ -z \"$CI\" ]; then M[a]=@@; else M[a]=r; fi\nmake -C \"${M[a]}\"\n",
             "f() { local -n r=$1; r=@@; }\nf D\nmake -C \"$D\"\n",
             "D=@@\ndeclare -n x=D\nmake -C \"$x\"\n",
             "f() { local -n x=\"$1\"; make -C \"$x\"; }\nE=r\nD=@@\nf D\n",
             "f() { local -n l=$1; for d in \"${l[@]}\"; do make -C $d; done; }\nA=(r @@)\nf A\n",
             "f() { local -n m=$1; make -C \"${m[a]}\"; }\ndeclare -A M=([a]=@@)\nf M\n",
             "f() { local -n l=$1; l+=(@@); }\nA=(r)\nf A\nmake -C \"${A[1]}\"\n",
             "f() { local -n m=$1; m[a]=@@; }\ndeclare -A M\nf M\nmake -C \"${M[a]}\"\n",
             "f() { local -n a=$1 b=$2; a=r; b=@@; }\nf X D\nmake -C \"$D\"\n",
             "g() { local -n q=$1; q=@@; }\nf() { local -n p=$1; g p; }\nf D\nmake -C \"$D\"\n",
             "D=r\nf() { local -n x=D; }\nf\nx=@@\nmake -C $x\n",
             "declare -A M\ndeclare -n x=M[a]\nx=@@\nmake -C \"${M[a]}\"\n",
             "declare -n x\nx=D\nx=@@\nmake -C \"$D\"\n",
             "D=r\nE=@@\ndeclare -n x\nfor x in D E; do make -C $x; done\n",
             "f() { eval \"$1=@@\"; }\nf D\nmake -C \"$D\"\n",
             "x=@@\nn=x\nmake -C \"${!n}\"\n",
             "X_A=@@\nfor n in ${!X_@}; do make -C \"${!n}\"; done\n",
             "make -C ~+/@@\n",
             "cd ~+/@@\nmake\n",
             "D=~+/@@\nmake -C $D\n",
             "cd @@\ncd ../x\nmake -C ~-\n",
             "cd x\nmake -C \"$OLDPWD/@@\"\n",
             "pushd @@ >/dev/null\npushd ../x >/dev/null\nmake -C ~1\n",
             "cd @@\nmake -C \"${PWD%/x}\"\n",
             "D=@@\n[ -n \"$CI\" ] && D=r\nmake -C $D\n",
             "D=@@\n[ -z \"$CI\" ] || D=r\nmake -C $D\n",
             "[ -n \"$CI\" ] && D=r || D=@@\nmake -C $D\n",
             "[ -z \"$CI\" ] && D=@@ || D=r\nmake -C $D\n",
             "D=@@\ngrep -q nothing Makefile 2>/dev/null && D=r\nmake -C $D\n",
             "D=@@\n[ -n \"$CI\" ] && { D=r; echo; }\nmake -C $D\n",
             "D=@@\n[[ -n \"$CI\" && -z \"$X\" ]] && D=r\nmake -C $D\n",
             "D=@@\n[ a = b ] && D=r\nmake -C $D\n",
             "D=@@\n[ a = a ] || D=r\nmake -C $D\n",
             "D=@@\n[ -n \"$CI\" ] && { D=r; exit 0; }\nmake -C $D\n",
             "die() { echo no; exit 1; }\nD=@@\n[ -d \"$D\" ] || { D=r; die; }\nmake -C $D\n",
             "D=@@\n[ $# -gt 0 ] && D=$1\nmake -C $D\n",
             "cd nosuch 2>/dev/null || cd @@\nmake\n",
             "cd @@ || exit 1\nmake\n",
             "if [ -z \"$CI\" ] && [ -d @@ ]; then D=@@; else D=r; fi\nmake -C $D\n",
             "D=@@\n! [ -z \"$CI\" ] && D=r\nmake -C $D\n",
             "for d in nosuch @@ r; do if [ -d \"$d\" ]; then D=$d; break; fi; done\nmake -C $D\n",
             "for d in nosuch @@ r; do [ -d \"$d\" ] && D=$d && break; done\nmake -C $D\n",
             "D=@@\necho a | while read -r x; do D=r; done\nmake -C $D\n",
             "( cd r; exit 1 )\ncd @@\nmake\n",
             "T=(\"make -C @@\" \"make -C r\")\nfor t in \"${T[@]}\"; do $t; done\n",
             "T=(\"cd @@ && make\" \"true\")\nfor t in \"${T[@]}\"; do bash -c \"$t\"; done\n",
             "t=\"cd @@ && make\"\neval \"$t\"\n",
             "A=()\nif [ -z \"$CI\" ]; then A+=(-C @@); fi\nmake \"${A[@]}\"\n",
             "A=(-C @@)\nmake ${A[@]+\"${A[@]}\"}\n",
             "A=(\"a:@@\" \"b:r\")\nmake -C \"${A[0]#*:}\"\n",
             "A=(@@)\n[ ${#A[@]} -gt 0 ] && make -C ${A[0]}\n",
             "make -C \"${X:-${Y:-@@}}\"\n",
             ": \"${D:=@@}\"\nmake -C $D\n",
             "export D=r\nD=@@\nbash -c \"make -C \\$D\"\n",
             "D=x@@y\nmake -C \"${D:1:1}\"\n",
             "D=@@\nD=${D^^}\nmake -C \"${D,,}\"\n",
             "set -- a @@\nwhile [ $# -gt 0 ]; do if [ \"$1\" = a ]; then shift; continue; fi; D=$1; shift; done\nmake -C $D\n",
             "f() { D=$1; [ -n \"$2\" ] && D=$2; make -C $D; }\nf @@\n",
             "main() {\n  parse \"$@\"\n  make -C \"$D\"\n}\nparse() {\n  while [[ $# -gt 0 ]]; do\n    case \"$1\" in\n      --dir) D=\"$2\"; shift 2 ;;\n      *) echo bad; exit 1 ;;\n    esac\n  done\n}\nmain --dir @@\n",
             "f() { local -r here=\"$(cd \"$(dirname \"$0\")\" && pwd)\"; make -C \"$here/@@\"; }\nf\n",
             "echo \"a; exit 1\"\nmake -C @@\n",
             "trap \"make -C @@\" EXIT\n",
             "env -C @@ make\n",
             "if [ -n \"$CI\" ]; then D=r; elif [ -z \"$X\" ]; then D=@@; else D=r; fi\nmake -C $D\n"})
        for (const std::string folder : {"s", "r"}) {
            const auto dir = tmp.path() / ("v" + std::to_string(++at));
            std::string text = script;
            for (size_t i; (i = text.find("@@")) != std::string::npos;) text.replace(i, 2, folder);
            for (const std::string one : {"s", "r", "x"}) std::filesystem::create_directories(dir / one);
            std::ofstream(dir / "s/Makefile") << "test:\n\tTZ=UTC pytest\n", std::ofstream(dir / "r/Makefile") << "test:\n\tpytest\n", std::ofstream(dir / "x/Makefile") << "test:\n";
            std::ofstream(dir / "t.sh") << text;
            const bool sets = pinned_by_files({"bash", "./t.sh"}, dir).zone == "s/Makefile";
            if (sets != (folder == "s")) std::cerr << text << "\n";
            CHECK(sets == (folder == "s"));
        }
}

// process.env and the names of variables in Map, Set and lists
static void zone_in_maps() {
    const TempDir tmp;
    int at = 0;
    auto check = [&](const std::string& code, bool wanted) {
        const auto dir = tmp.path() / ("m" + std::to_string(++at));
        std::filesystem::create_directories(dir);
        std::ofstream(dir / "a.test.js") << "const { before } = require('node:test');\n" << code;
        const bool sets = !pinned_by_files({"node", "--test"}, dir).zone.empty();
        if (sets != wanted) std::cerr << code << "\n";
        CHECK(sets == wanted);
    };
    for (const std::string code : {
             "const m = new Map([['env', process.env]])\nm.get('env').TZ = 'UTC'\n",
             "const m = new Map()\nm.set('env', process.env)\nm.get('env').TZ = 'UTC'\n",
             "const m = new Map().set('a', 1).set('env', process.env)\nm.get('env').TZ = 'UTC'\n",
             "const m = new Map([['env', process.env]])\nconst e = m.get('env')\ne.TZ = 'UTC'\n",
             "const k = 'env'\nconst m = new Map([[k, process.env]])\nm.get(k).TZ = 'UTC'\n",
             "const m = new Map([['env', process.env]])\nm.forEach((e) => { e.TZ = 'UTC' })\n",
             "const m = new Map([['TZ', 'UTC']])\nm.forEach((v, k) => { process.env[k] = v })\n",
             "const m = new Map([['env', process.env]])\nfor (const [k, e] of m) e.TZ = 'UTC'\n",
             "const m = new Map([['env', process.env]])\nfor (const [k, e] of m.entries()) { e.TZ = 'UTC' }\n",
             "const m = new Map([['env', process.env]])\n;[...m.values()][0].TZ = 'UTC'\n",
             "const m = new Map([['TZ', 'UTC']])\nfor (const [k, v] of m) process.env[k] = v\n",
             "const m = new Map([['TZ', 'UTC']])\nfor (const k of m.keys()) process.env[k] = m.get(k)\n",
             "const m = new Map([['TZ', 'UTC']])\nObject.assign(process.env, Object.fromEntries(m))\n",
             "const m = new Map(Object.entries({ TZ: 'UTC' }))\nfor (const [k, v] of m) process.env[k] = v\n",
             "function f(m) { m.get('env').TZ = 'UTC' }\nf(new Map([['env', process.env]]))\n",
             "class Z {\n  constructor() { this.m = new Map(); this.m.set('env', process.env) }\n  set() { this.m.get('env').TZ = 'UTC' }\n}\nnew Z().set()\n",
             "const o = { m: new Map([['env', process.env]]) }\no.m.get('env').TZ = 'UTC'\n",
             "const make = () => new Map([['env', process.env]])\nmake().get('env').TZ = 'UTC'\n",
             "const m = new Map([['a', new Map([['env', process.env]])]])\nm.get('a').get('env').TZ = 'UTC'\n",
             "const m = new Map([['env', process.env]])\nconst n = new Map(m)\nn.get('env').TZ = 'UTC'\n",
             "const m = new Map([['env', process.env]])\nObject.assign(m.get('env'), { TZ: 'UTC' })\n",
             "const m = new Map([['env', process.env]])\ndelete m.get('env').TZ\n",
             "const s = new Set([process.env])\ns.forEach((e) => { e.TZ = 'UTC' })\n",
             "const s = new Set()\ns.add(process.env)\nfor (const e of s) e.TZ = 'UTC'\n",
             "const s = new Set([process.env])\n;[...s][0].TZ = 'UTC'\n",
             "const s = new Set(['TZ', 'A'])\ns.forEach((k) => { delete process.env[k] })\n",
             "const k = {}\nconst w = new WeakMap()\nw.set(k, process.env)\nw.get(k).TZ = 'UTC'\n",
             "const r = new WeakRef(process.env)\nr.deref().TZ = 'UTC'\n",
             "let m\nbefore(() => { m = new Map([['env', process.env]]); m.get('env').TZ = 'UTC' })\n",
             "const m = new Map([['TZ', 'UTC']])\nArray.from(m).forEach(([k, v]) => { process.env[k] = v })\n",
             "const KEYS = ['LANG', 'TZ']\nfor (const k of KEYS) process.env[k] = 'UTC'\n",
             "['LANG', 'TZ'].forEach((k) => { process.env[k] = 'UTC' })\n",
             "for (const k of ['TZ', 'LANG']) delete process.env[k]\n",
             "for (const [k, v] of [['TZ', 'UTC']]) process.env[k] = v\n",
             "[['TZ', 'UTC']].forEach(([k, v]) => { process.env[k] = v })\n",
             "Object.entries({ TZ: 'UTC' }).forEach(([k, v]) => { process.env[k] = v })\n",
             "Object.assign(process.env, Object.fromEntries([['TZ', 'UTC']]))\n",
             "function clear(keys) { for (const k of keys) delete process.env[k] }\nclear(['TZ', 'LANG'])\n",
             "function clear(...keys) { for (const k of keys) delete process.env[k] }\nclear('LANG', 'TZ')\n",
             "function set(vars) { for (const [k, v] of vars) process.env[k] = v }\nset(new Map([['TZ', 'UTC']]))\n",
             "function set(k, v) { process.env[k] = v }\nset('TZ', 'UTC')\n",
             "for (const k of Object.keys(process.env)) delete process.env[k]\n",
             "for (const k in process.env) delete process.env[k]\n"})
        check(code, true);
    for (const std::string code : {
             "const m = new Map([['env', process.env], ['o', {}]])\nm.get('o').TZ = 'UTC'\n",
             "const m = new Map([['env', { ...process.env }]])\nm.get('env').TZ = 'UTC'\n",
             "const m = new Map([['env', process.env]])\nm.get('env').TZ\n",
             "const m = new Map([['A', 'UTC']])\nfor (const [k, v] of m) process.env[k] = v\n",
             "function f(m) { m.get('env').TZ = 'UTC' }\nf(new Map([['env', {}]]))\n",
             "const m = { get: () => ({}) }\nm.get('env').TZ = 'UTC'\n",
             "const s = new Set(['A', 'B'])\nfor (const k of s) process.env[k] = 'UTC'\n",
             "for (const k of ['A', 'LANG']) delete process.env[k]\n",
             "for (const k of ['TZ', 'LANG']) process.env[k]\n",
             "const KEYS = ['TZ', 'LANG']\nconst saved = {}\nfor (const k of KEYS) { saved[k] = process.env[k]; delete process.env[k] }\nfor (const k of KEYS) process.env[k] = saved[k]\n",
             "const KEYS = ['TZ', 'LANG']\nconst saved = new Map()\nfor (const k of KEYS) { saved.set(k, process.env[k]); delete process.env[k] }\nfor (const k of KEYS) process.env[k] = saved.get(k)\n",
             "const saved = new Map()\nfor (const k of ['TZ', 'LANG']) { saved.set(k, process.env[k]); process.env[k] = 'C' }\nfor (const [k, v] of saved) { if (v === undefined) delete process.env[k]; else process.env[k] = v }\n",
             "const saved = {}\nfor (const k of ['TZ', 'LANG']) { saved[k] = process.env[k]; process.env[k] = 'C' }\nObject.assign(process.env, saved)\n",
             "function clear(keys) { for (const k of keys) delete process.env[k] }\nclear(['LANG'])\n",
             "for (const k of Object.keys(process.env)) if (k.startsWith('npm_')) delete process.env[k]\n",
             "const p = new URLSearchParams('A=1')\nfor (const [k, v] of p) process.env[k] = v\n"})
        check(code, false);
}

// What tox, nox and Hatch hand on to their commands
static void options_behind_python_tools() {
    const TempDir tmp;
    int at = 0;
    struct Case {
        std::string command, file, text;
        bool project = false;  // with a pyproject.toml next to it
    };
    for (const auto& c : std::vector<Case>{
             {"tox -- @@", "tox.ini", "[tox]\nskipsdist=true\nno_package=true\nenvlist=a\n[testenv]\nskip_install=true\nallowlist_externals=make\n  sh\ncommands=make -C {posargs}\n"},
             {"tox", "tox.ini", "[tox]\nskipsdist=true\nno_package=true\nenvlist=a\n[testenv]\nskip_install=true\nallowlist_externals=make\n  sh\ncommands=make -C {posargs:@@}\n"},
             {"tox -- @@", "tox.ini", "[tox]\nskipsdist=true\nno_package=true\nenvlist=a\n[testenv]\nskip_install=true\nallowlist_externals=make\n  sh\ncommands=make -C {posargs:x}\n"},
             {"tox -- @@", "tox.ini", "[tox]\nskipsdist=true\nno_package=true\nenvlist=a\n[testenv]\nskip_install=true\nallowlist_externals=make\n  sh\ncommands=make -C []\n"},
             {"tox -- @@", "tox.ini", "[tox]\nskipsdist=true\nno_package=true\nenvlist=a\n[testenv]\nskip_install=true\nallowlist_externals=make\n  sh\ncommands=sh -c 'make -C {posargs}'\n"},
             {"tox -- @@", "tox.ini", "[tox]\nskipsdist=true\nno_package=true\nenvlist=a\n[testenv]\nskip_install=true\nallowlist_externals=make\n  sh\ncommands={[x]commands}\n[x]\ncommands=make -C {posargs}\n"},
             {"tox", "tox.ini", "[tox]\nskipsdist=true\nno_package=true\nenvlist=a\n[testenv]\nskip_install=true\nallowlist_externals=make\n  sh\ncommands=make -C {[x]dir}\n[x]\ndir=@@\n"},
             {"tox", "tox.ini", "[tox]\nskipsdist=true\nno_package=true\nenvlist=a\n[testenv]\nskip_install=true\nallowlist_externals=make\n  sh\ncommands=make -C {env:DDD:@@}\n"},
             {"tox -- @@", "tox.ini", "[tox]\nskipsdist=true\nno_package=true\nenvlist=a\n[testenv]\nskip_install=true\nallowlist_externals=make\n  sh\ncommands=make \\\n    -C {posargs}\n"},
             {"tox -- @@", "tox.ini", "[tox]\nskipsdist=true\nno_package=true\nenvlist=a\n[testenv]\nskip_install=true\nallowlist_externals=make\n  sh\ncommands=- make -C {posargs}\n"},
             {"tox -e a -- @@", "tox.ini", "[tox]\nskipsdist=true\nno_package=true\nenvlist=a\n[testenv]\nskip_install=true\nallowlist_externals=make\n  sh\ncommands=\n  a: make -C {posargs}\n  b: make -C x\n"},
             {"tox", "tox.ini", "[tox]\nskipsdist=true\nno_package=true\nenvlist=a\n[testenv]\nskip_install=true\nallowlist_externals=make\n  sh\ncommands=make -C x\ncommands_pre=make -C @@\n"},
             {"tox -- @@", "tox.ini", "[tox]\nskipsdist=true\nno_package=true\nenvlist=a\n[testenv]\nskip_install=true\nallowlist_externals=make\n  sh\nchangedir=x\ncommands=make -C {posargs}\n"},
             {"tox", "tox.ini", "[tox]\nskipsdist=true\nno_package=true\nenvlist=a\n[testenv]\nskip_install=true\nallowlist_externals=make\n  sh\nsetenv=\n  D=@@\ncommands=make -C {env:D}\n"},
             {"tox", "tox.ini", "[tox]\nskipsdist=true\nno_package=true\nenvlist=a\n[testenv]\nskip_install=true\nallowlist_externals=make\n  sh\nsetenv=\n  D=@@\ncommands=make -C {posargs:{env:D}}\n"},
             {"tox -m t -- @@", "tox.ini", "[tox]\nskipsdist=true\nno_package=true\nenvlist=a\n[testenv]\nskip_install=true\nallowlist_externals=make\n  sh\nlabels=t\ncommands=make -C {posargs}\n"},
             {"tox -x \"testenv.commands=make -C @@\"", "tox.ini", "[tox]\nskipsdist=true\nno_package=true\nenvlist=a\n[testenv]\nskip_install=true\nallowlist_externals=make\n  sh\ncommands=make -C x\n"},
             {"tox -e ALL -- @@", "tox.ini", "[tox]\nskipsdist=true\nno_package=true\nenvlist=a\n[testenv]\nskip_install=true\nallowlist_externals=make\n  sh\ncommands=make -C x\n[testenv:b]\ncommands=make -C {posargs}\n"},
             {"tox run -e a -- @@", "tox.ini", "[tox]\nskipsdist=true\nno_package=true\nenvlist=a\n[testenv]\nskip_install=true\nallowlist_externals=make\n  sh\ncommands=make -C {posargs}\n"},
             {"tox @@", "tox.ini", "[tox]\nskipsdist=true\nno_package=true\nenvlist=a\n[testenv]\nskip_install=true\nwhitelist_externals=make\n  sh\ncommands=make -C {posargs:x}\n"},
             {"tox -- @@", "tox.toml", "no_package=true\nenv_list=[\"a\"]\n[env_run_base]\nskip_install=true\nallowlist_externals=[\"make\",\"sh\"]\ncommands=[[\"make\",\"-C\",{replace=\"posargs\",extend=true}]]\n"},
             {"tox", "tox.toml", "no_package=true\nenv_list=[\"a\"]\n[env_run_base]\nskip_install=true\nallowlist_externals=[\"make\",\"sh\"]\ncommands=[[\"make\",\"-C\",{replace=\"posargs\",default=[\"@@\"],extend=true}]]\n"},
             {"tox -- @@", "tox.toml", "no_package=true\nenv_list=[\"a\"]\n[env_run_base]\nskip_install=true\nallowlist_externals=[\"make\",\"sh\"]\ncommands=[[\"make\",\"-C\",\"{posargs}\"]]\n"},
             {"tox", "tox.toml", "no_package=true\nenv_list=[\"a\"]\n[env_run_base]\nskip_install=true\nallowlist_externals=[\"make\",\"sh\"]\ncommands=[[\"make\",\"-C\",{replace=\"ref\",of=[\"env_run_base\",\"description\"]}]]\ndescription=\"@@\"\n"},
             {"nox -- @@", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session\ndef t(session):\n    session.run(\"make\",\"-C\",*session.posargs)\n"},
             {"nox", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session\ndef t(session):\n    session.run(\"make\",\"-C\",*(session.posargs or [\"@@\"]))\n"},
             {"nox -- @@", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session\ndef t(session):\n    args = session.posargs or [\"x\"]\n    session.run(\"make\",\"-C\",*args)\n"},
             {"nox -- @@", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session\ndef t(session):\n    args = session.posargs if session.posargs else [\"x\"]\n    session.run(\"make\",\"-C\",*args)\n"},
             {"nox", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session\ndef t(session):\n    if session.posargs:\n        session.run(\"make\",\"-C\",*session.posargs)\n    else:\n        session.run(\"make\",\"-C\",\"@@\")\n"},
             {"nox -- @@", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session\ndef t(session):\n    session.run(*([\"make\",\"-C\"] + session.posargs))\n"},
             {"nox -- @@", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session\ndef t(session):\n    cmd = [\"make\",\"-C\"]\n    cmd.extend(session.posargs)\n    session.run(*cmd)\n"},
             {"nox", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session\ndef t(session):\n    cmd = [\"make\",\"-C\"]\n    cmd.append(\"@@\")\n    session.run(*cmd)\n"},
             {"nox -- @@", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session\ndef t(session):\n    session.run(\"make\",\"-C\",session.posargs[0])\n"},
             {"nox -- @@", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session\ndef t(session):\n    session.run(\n        \"make\",\n        \"-C\",\n        *session.posargs,\n        external=True,\n    )\n"},
             {"nox -- @@", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session\ndef t(session):\n    session.run(\"make\",f\"--directory={session.posargs[0]}\")\n"},
             {"nox", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\nD=\"@@\"\n@nox.session\ndef t(session):\n    session.run(\"make\",f\"--directory=./{D}\")\n"},
             {"nox", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session\n@nox.parametrize(\"d\",[\"x\",\"@@\"])\ndef t(session,d):\n    session.run(\"make\",\"-C\",d)\n"},
             {"nox -- x @@", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session\ndef t(session):\n    for d in session.posargs:\n        session.run(\"make\",\"-C\",d)\n"},
             {"nox -- @@", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\ndef go(session, *args):\n    session.run(\"make\",\"-C\",*args)\n@nox.session\ndef t(session):\n    go(session, *session.posargs)\n"},
             {"nox -s t", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session\ndef t(session):\n    session.notify(\"u\", [\"@@\"])\n@nox.session\ndef u(session):\n    session.run(\"make\",\"-C\",*session.posargs)\n"},
             {"nox -- @@", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session\ndef t(session):\n    session.chdir(\"x\")\n    session.run(\"make\",\"-C\",\"../\"+session.posargs[0])\n"},
             {"nox", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session\ndef t(session):\n    with session.chdir(\"@@\"):\n        session.run(\"make\")\n"},
             {"nox -s u -- @@", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session\ndef t(session):\n    session.run(\"make\",\"-C\",\"s\")\n@nox.session\ndef u(session):\n    session.run(\"make\",\"-C\",*session.posargs)\n"},
             {"nox", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session\ndef t(session):\n    session.run(*\"make -C @@\".split())\n"},
             {"nox", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session\ndef t(session):\n    args = session.posargs\n    if not args:\n        args = [\"@@\"]\n    session.run(\"make\",\"-C\",*args)\n"},
             {"nox", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\nfrom pathlib import Path\nHERE=Path(__file__).parent\n@nox.session\ndef t(session):\n    session.run(\"make\",\"-C\",str(HERE / \"@@\"))\n"},
             {"nox -- @@", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session\ndef t(session):\n    session.run(\"sh\",\"-c\",\"make -C \" + \" \".join(session.posargs))\n"},
             {"nox -t q -- @@", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session(tags=[\"q\"])\ndef t(session):\n    session.run(\"make\",\"-C\",*session.posargs)\n"},
             {"nox -s v -- @@", "noxfile.py", "import nox\nnox.options.default_venv_backend=\"none\"\n@nox.session(name=\"v\")\ndef t(session):\n    session.run(\"make\",\"-C\",*session.posargs)\n"},
             {"hatch run t", "hatch.toml", "[envs.default]\nskip-install=true\ndetached=true\ntype=\"virtual\"\n[envs.default.scripts]\nt=\"make -C @@\"\n", true},
             {"hatch run t", "pyproject.toml", "[project]\nname=\"p\"\nversion=\"1\"\n[tool.hatch.envs.default]\nskip-install=true\ndetached=true\ntype=\"virtual\"\n[tool.hatch.envs.default.scripts]\nt=\"make -C @@\"\n"},
             {"hatch run t @@", "hatch.toml", "[envs.default]\nskip-install=true\ndetached=true\ntype=\"virtual\"\n[envs.default.scripts]\nt=\"make -C {args}\"\n", true},
             {"hatch run t", "hatch.toml", "[envs.default]\nskip-install=true\ndetached=true\ntype=\"virtual\"\n[envs.default.scripts]\nt=\"make -C {args:@@}\"\n", true},
             {"hatch run t @@", "hatch.toml", "[envs.default]\nskip-install=true\ndetached=true\ntype=\"virtual\"\n[envs.default.scripts]\nt=\"make -C {args:x}\"\n", true},
             {"hatch run t", "hatch.toml", "[envs.default]\nskip-install=true\ndetached=true\ntype=\"virtual\"\n[envs.default.scripts]\nt=[\"make -C x\",\"make -C @@\"]\n", true},
             {"hatch run a", "hatch.toml", "[envs.default]\nskip-install=true\ndetached=true\ntype=\"virtual\"\n[envs.default.scripts]\nt=\"make -C @@\"\nu=\"make -C x\"\na=[\"u\",\"t\"]\n", true},
             {"hatch run e:t @@", "hatch.toml", "[envs.default]\nskip-install=true\ndetached=true\ntype=\"virtual\"\n[envs.e]\ndetached=true\nskip-install=true\n[envs.e.scripts]\nt=\"make -C {args}\"\n", true},
             {"hatch -e e run t", "hatch.toml", "[envs.default]\nskip-install=true\ndetached=true\ntype=\"virtual\"\n[envs.e]\ndetached=true\nskip-install=true\n[envs.e.scripts]\nt=\"make -C @@\"\n", true},
             {"hatch run e:t", "hatch.toml", "[envs.default]\nskip-install=true\ndetached=true\ntype=\"virtual\"\n[envs.default.scripts]\nt=\"make -C x\"\n[envs.e.scripts]\nt=\"make -C @@\"\n", true},
             {"hatch run e:t", "hatch.toml", "[envs.default]\nskip-install=true\ndetached=true\ntype=\"virtual\"\n[envs.b.scripts]\nt=\"make -C @@\"\n[envs.b]\ndetached=true\n[envs.e]\ntemplate=\"b\"\n", true},
             {"hatch run t", "hatch.toml", "[envs.default]\nskip-install=true\ndetached=true\ntype=\"virtual\"\n[envs.default.scripts]\nt=\"make -C @@\"\n[envs.e.scripts]\nt=\"make -C s\"\n", true},
             {"hatch run e:t", "hatch.toml", "[envs.default]\nskip-install=true\ndetached=true\ntype=\"virtual\"\n[envs.e]\ndetached=true\nskip-install=true\n[[envs.e.matrix]]\nv=[\"1\",\"2\"]\n[envs.e.scripts]\nt=\"make -C @@\"\n", true},
             {"hatch run t", "hatch.toml", "[envs.default]\nskip-install=true\ndetached=true\ntype=\"virtual\"\n[envs.default.env-vars]\nD=\"@@\"\n[envs.default.scripts]\nt=\"make -C $D\"\n", true},
             {"hatch run t", "hatch.toml", "[envs.default]\nskip-install=true\ndetached=true\ntype=\"virtual\"\n[envs.default.scripts]\nt=\"make -C {env:DDD:@@}\"\n", true},
             {"hatch env run -- t @@", "hatch.toml", "[envs.default]\nskip-install=true\ndetached=true\ntype=\"virtual\"\n[envs.default.scripts]\nt=\"make -C {args}\"\n", true},
             {"hatch run t", "hatch.toml", "[envs.default]\nskip-install=true\ndetached=true\ntype=\"virtual\"\n[envs.default.extra-scripts]\nt=\"make -C @@\"\n", true},
             {"hatch run +v=1 e:t", "hatch.toml", "[envs.default]\nskip-install=true\ndetached=true\ntype=\"virtual\"\n[envs.e]\ndetached=true\nskip-install=true\n[[envs.e.matrix]]\nv=[\"1\",\"2\"]\n[envs.e.scripts]\nt=\"make -C @@\"\n", true},
             {"hatch run make -C @@", "hatch.toml", "[envs.default]\nskip-install=true\ndetached=true\ntype=\"virtual\"\n[envs.default.scripts]\nt=\"make -C x\"\n", true}}) {
        for (const std::string folder : {"s", "r"}) {
            const auto dir = tmp.path() / ("p" + std::to_string(++at));
            auto with = [&](std::string text) {
                for (size_t i; (i = text.find("@@")) != std::string::npos;) text.replace(i, 2, folder);
                return text;
            };
            for (const std::string one : {"s", "r", "x"}) std::filesystem::create_directories(dir / one);
            std::ofstream(dir / "s/Makefile") << "test:\n\tTZ=UTC pytest\n", std::ofstream(dir / "r/Makefile") << "test:\n\tpytest\n", std::ofstream(dir / "x/Makefile") << "test:\n";
            if (c.project) std::ofstream(dir / "pyproject.toml") << "[project]\nname=\"p\"\n";
            std::ofstream(dir / c.file) << with(c.text);
            const bool sets = pinned_by_files({"sh", "-c", with(c.command)}, dir).zone == "s/Makefile";
            if (sets != (folder == "s")) std::cerr << with(c.command) << "\n" << with(c.text) << "\n";
            CHECK(sets == (folder == "s"));
        }
    }
    // Hatch sets variables itself.
    auto zone = [&](const std::string& command, const std::string& text) {
        const auto dir = tmp.path() / ("h" + std::to_string(++at));
        std::filesystem::create_directories(dir);
        std::ofstream(dir / "hatch.toml") << text;
        return pinned_by_files({"sh", "-c", command}, dir).zone;
    };
    const std::string own = "[envs.default.env-vars]\nTZ = \"UTC\"\n[envs.default.scripts]\nt = \"pytest\"\n[envs.e.env-vars]\nA = \"1\"\n[envs.d]\ndetached = true\n";
    CHECK(zone("hatch run t", own) == "hatch.toml" && zone("hatch run e:pytest", own) == "hatch.toml" && zone("hatch run d:pytest", own).empty() && zone("hatch test", own).empty() && zone("hatch test", "[envs.hatch-test.env-vars]\nTZ = \"UTC\"\n") == "hatch.toml");
    CHECK(zone("hatch run pytest", "[envs.default.overrides]\nmatrix.z.env-vars = \"TZ=UTC\"\n") == "hatch.toml" && zone("hatch run pytest", "[envs.default.env-vars]\nTZ = \"{env:TZ:UTC}\"\n").empty());
}

// Tasks of pdm, poetry, poe, pixi and just. Compared with the real tools before 2.5.13. s/Makefile sets TZ, r/Makefile does not.
// What the reader finds behind a command, once with "s" where @ stands and once with "r". Only s/Makefile sets TZ.
static std::string both(const std::string& file, const std::string& command, const std::string& text, const std::map<std::string, std::string>& more = {}) {
    std::string found;
    for (const std::string dir : {"s", "r"}) {
        const TempDir tmp;
        auto put = [&](const std::string& name, std::string t) {
            for (size_t i = 0; (i = t.find('@', i)) != std::string::npos;)
                if (t.compare(i, 5, "@nox.") == 0) ++i;
                else t.replace(i, 1, dir);
            std::filesystem::create_directories((tmp.path() / name).parent_path());
            std::ofstream(tmp.path() / name) << t;
        };
        put("s/Makefile", "all:\n\tTZ=UTC pytest\n"), put("r/Makefile", "all:\n\tpytest\n"), put("x/Makefile", "all:\n\tpytest\n"), put(file, text);
        for (const auto& [name, t] : more) put(name, t);
        std::string now = command;
        for (size_t i = 0; (i = now.find('@', i)) != std::string::npos;) now.replace(i, 1, dir);
        if (file.rfind("mise-tasks", 0) == 0) std::filesystem::permissions(tmp.path() / file, std::filesystem::perms::owner_all);
        found += dir + "=" + pinned_by_files({"sh", "-c", now}, tmp.path()).zone + " ";
    }
    return found;
}

// Compared with the real shells, npm, Yarn, pnpm, Bun, just and Rake before 2.5.17.
static void ways_to_start() {
    const std::string right = "s=s/Makefile r= ", a = "make -C \"$1\"\n";
    // A script needs neither ".sh" nor a first line.
    for (const char* command : {"sh go @", "bash go @", "dash go @", "env sh go @", "/bin/sh go @", "bash -e go @", "bash +e go @", "bash -euo pipefail go @", "bash -o errexit -- go @", "bash --norc --rcfile x go @",
                                "sh -s @ < go", "sh -s -- @ <go", "echo a; cat go | sh -s @", "xargs sh go @", "true && sh ./go @", "sh -c 'sh go @'", "find x -exec sh go @ \\;", "bash -c '. ./go @'",
                                "timeout 60 sh go @", "timeout -k 5 -s INT 1m sh go @", "nohup sh go @", "setsid -w sh go @", "stdbuf -oL -e 0 sh go @", "nice -n 5 sh go @", "ionice -c 3 sh go @", "taskset 1 sh go @",
                                "chrt -b 0 sh go @", "flock l sh go @", "flock -w 5 l -c 'sh go @'", "env -u A sh go @", "env --unset A sh go @", "sudo -u a sh go @", "time -f %e sh go @", "xvfb-run -a -n 5 sh go @", "timeout 5 nice -n 1 env -u A B=1 sh go @"})
        CHECK(both("go", command, a) == right);
    for (const char* name : {"make", "test", "pytest", "if", "cd", "run", "env", "node", "echo"}) CHECK(both(name, std::string("sh ") + name + " @", a) == right);
    CHECK(both("go", "sh go @", "#!/usr/bin/env python3\n" + a) == right && both("t.txt", "bash t.txt @", a) == right && both("go", "sh go", "sh two @\n", {{"two", a}}) == right);
    CHECK(both("go", "sh go @", std::string("\177ELF\0", 5) + a) == "s= r= " && both("go", "cat go; sh gone @", a) == "s= r= " && both("go", "echo sh go @", a) == "s= r= ");
    {
        const TempDir tmp;
        std::filesystem::create_directories(tmp.path() / "bin");
        std::ofstream(tmp.path() / "go") << "export TZ=UTC\n";
        std::ofstream(tmp.path() / "bin/go2") << "export TZ=UTC\n";
        CHECK(pinned_by_files({"./go"}, tmp.path()).zone.empty());  // nobody can start it like that
        for (const char* f : {"go", "bin/go2"}) std::filesystem::permissions(tmp.path() / f, std::filesystem::perms::owner_all);
        CHECK(pinned_by_files({"./go"}, tmp.path()).zone == "go" && pinned_by_files({"go"}, tmp.path()).zone.empty());
        CHECK(pinned_by_files({"sh", "-c", "PATH=" + tmp.path().string() + "/bin:$PATH go2"}, tmp.path()).zone == "bin/go2");
        // A program is no script.
        std::ofstream(tmp.path() / "big") << std::string((1u << 20) + 10, 'x');
        std::filesystem::permissions(tmp.path() / "big", std::filesystem::perms::owner_all);
        std::filesystem::create_directories(tmp.path() / "tests");
        std::ofstream(tmp.path() / "tests/__init__.py") << "import os, time\nos.environ['TZ'] = 'UTC'\ntime.tzset()\n";
        std::filesystem::rename(tmp.path() / "big", tmp.path() / "python3");
        CHECK(pinned_by_files({(tmp.path() / "python3").string(), "-m", "unittest"}, tmp.path()).zone == "tests/__init__.py");
    }
    // What a script does to TZ
    const auto sets = [](const std::string& text, const std::string& more = "") {
        const TempDir tmp;
        std::ofstream(tmp.path() / "go") << text;
        std::ofstream(tmp.path() / "e") << more;
        return pinned_by_files({"sh", "go"}, tmp.path()).zone;
    };
    for (const char* text : {"for TZ in UTC; do make; done\n", "read -r TZ <<< UTC\n", "printf -v TZ UTC\n", "TZ+=x\n", "n=TZ\nexport \"$n=UTC\"\nmake\n", "for v in LC_ALL TZ; do export \"$v=C\"; done\n"}) CHECK(sets(text) == "go");
    for (const char* text : {"for tz in UTC; do make; done\n", "read -r TZDATA\n", "n=TY\nexport \"$n=UTC\"\nmake\n", "echo for TZinfo in\n"}) CHECK(sets(text).empty());
    for (const char* text : {"export $(cat e)\n", "export $(grep -v '^#' e | xargs)\n", "source <(sed 's/^/export /' e)\n", "while read -r l; do export \"$l\"; done < e\n", "while IFS== read -r k v; do\n  export \"$k=$v\"\ndone < e\n"})
        CHECK(sets(text, "TZ=UTC\n") == "e" && sets(text, "TY=UTC\n").empty());

    // npm and its kind
    const auto package = [&](const std::string& command, const std::string& scripts, const std::string& more = "") { return both("package.json", command, "{\"scripts\":{" + scripts + "}" + more + "}"); };
    for (const char* command : {"npm rum test", "npm urn test", "npm --loglevel error test", "npm --script-shell bash test", "npm it", "timeout 60 npm test", "nice -n 5 yarn test", "pnpm --reporter append-only test", "pnpm run '/^te/'"})
        CHECK(package(command, "\"test\":\"make -C @\"") == right);
    for (const char* command : {"npm x -c 'make -C @'", "npm exec -c 'make -C @'", "npx --call='make -C @'", "npx -p a -c 'make -C @'", "npx -y make -C @", "pnpm exec make -C @", "pnpm exec -c 'make -C @'", "pnpm make -C @", "yarn cross-env A=1 make -C @"})
        CHECK(package(command, "") == right);
    CHECK(package("npm test", "\"test\":\"$npm_execpath run u\",\"u\":\"make -C @\"") == right && package("npm test", "\"test\":\"node $npm_execpath run u\",\"u\":\"make -C @\"") == right);
    CHECK(package("npm run @", "\"@\":\"make -C $npm_lifecycle_event\"") == right && package("npm test", "\"test\":\"make -C $npm_package_config_d\"", ",\"config\":{\"d\":\"@\"}") == right);
    CHECK(package("npm test", "\"test\":\"cd x && make -C $INIT_CWD/@\"") == right);
    CHECK(package("npm test", "\"test\":\"m\\u0061ke -C @\"") == right && package("npm test", "\"test\":\"true\\nmake -C $npm_package_config_a_d\"", ",\"config\":{\"a\":{\"d\":\"@\"}}") == right);
    const std::map<std::string, std::string> workspace = {{"pk/a/package.json", "{\"name\":\"a\"}"}, {"pk/b/package.json", "{\"name\":\"b\"}"}, {"pnpm-workspace.yaml", "packages:\n  - pk/*\n"}};
    for (const char* command : {"pnpm -r exec make -C ../../@", "pnpm --filter a exec make -C ../../@", "pnpm -r --workspace-concurrency 1 exec make -C ../../@", "npm exec -w a -c 'make -C ../../@'", "npm exec --workspaces -c 'make -C ../../@'"})
        CHECK(both("package.json", command, "{\"workspaces\":[\"pk/*\"]}", workspace) == right);

    // Options in front of the command
    for (const char* command : {"python3 -W error m.py", "python3 -X dev -m m", "python3 -Im m", "coverage run --source . -m m", "coverage run -p --context a m.py", "python3 -m coverage run --rcfile x -m m", "uv run --with a --python 3.12 m.py", "uv run --group dev python m.py",
                                "uv run -m m", "uvx --from a make -C @", "cd x && uv run --directory .. m.py", "timeout 9 uv run --extra a coverage run --omit x m.py", "c8 -r text make -C @", "npx nyc --reporter text -x a make -C @", "c8 --reporter=text make -C @"})
        CHECK(both("m.py", command, "import os\nos.system('make -C @')\n") == right);
    // The exec of mise is its own.
    for (const char* command : {"mise exec -- make -C @", "mise x -- timeout 5 make -C @", "exec make -C @", "exec -a x make -C @"}) CHECK(both("mise.toml", command, "") == right);

    // just and Rake
    CHECK(both("justfile", "just a", "mod m\nalias a := m::t\n", {{"m.just", "t:\n  make -C @\n"}}) == right && both("justfile", "just t --d", "[arg(\"d\", long, value=\"@\")]\nt d=\"x\":\n  make -C {{d}}\n") == right);
    CHECK(both("Rakefile", "rake 't[x, @]'", "task(:t, [:a, :d]) { |_, a| sh \"make -C #{a.d}\" }\n") == right && both("Rakefile", "ruby -S rake t", "task(:t) { sh \"timeout 5 make -C @\" }\n") == right);
    CHECK(both("Rakefile", "rake", "task(default: \"a.x\".ext(\"y\"))\nrule(\".y\" => \".x\") { sh \"make -C @\" }\n", {{"a.x", ""}}) == right);
    CHECK(both("x/a", "ruby -e 'a = \"@\"' -e 'b = a' -e 'system \"make -C #{b}\"'", "") == right && both("x/a", "ruby -e 'a = 1' -e 'p a' && make -C @", "") == right);
}

static void tasks_of_tools() {
    const auto is = [](const std::string& file, const std::string& command, const std::string& text, const std::map<std::string, std::string>& more = {}) { return both(file, command, text, more); };
    const std::string right = "s=s/Makefile r= ";
    const std::string file = "pyproject.toml", scripts = "[tool.pdm.scripts]\n", poe = "[tool.poe.tasks]\n", pixi = "pixi.toml", tasks = "[tasks]\n";

    CHECK(is(file, "pdm run t", scripts + "t = \"make -C @\"\n") == right && is(file, "pdm t @", scripts + "t = \"make -C\"\n") == right && is(file, "pdm run t", scripts + "t = {shell = \"cd @ && make\"}\n") == right);
    CHECK(is(file, "pdm run t @", scripts + "t = \"make -C {args:x} all\"\n") == right && is(file, "pdm run t", scripts + "t = {cmd = [\"make\", \"-C\", \"{args:@}\"]}\n") == right);
    CHECK(is(file, "pdm run t @", scripts + "t = {composite = [\"u {args}\", \"u x\"]}\nu = \"make -C\"\n") == right && is(file, "pdm run t", scripts + "pre_t = \"make -C @\"\nt = \"make -C x\"\n") == right);
    CHECK(is(file, "pdm run -k pre_t t", scripts + "pre_t = \"make -C s\"\nt = \"make -C @\"\n") == right && is(file, "cd x && pdm run -p .. t", scripts + "t = {cmd = \"make\", working_dir = \"@\"}\n") == right);
    CHECK(is(file, "pdm run t", scripts + "_.env = {D = \"x\"}\nt = {cmd = \"make -C ${D}\", env = {D = \"@\"}}\n") == right && is(file, "pdm run t", scripts + "t = {shell = \"make -C $D\", env_file = \".env\"}\n", {{".env", "D='@' # x\n"}}) == right);
    CHECK(is(file, "pdm run t", scripts + "t = {composite = [\"u\", \"v\"]}\nu = {cmd = \"make -C x\", env = {D = \"s\"}}\nv = {shell = \"make -C ${D:-@}\"}\n") == right);
    CHECK(is(file, "pdm run t", scripts + "t = {cmd = \"make -C r\", env = {TZ = \"UTC\"}}\n") == "s=pyproject.toml r=pyproject.toml " && is(file, "pdm run t", scripts + "t = {cmd = \"make -C @\", env = {TZ = \"${TZ:-UTC}\"}}\n") == right);

    CHECK(is(file, "poetry -C . run make -C @", "") == right && is(file, "poetry poe t @", poe + "t = \"make -C\"\n") == right && is(file, "poetry run poe t", poe + "t = \"make -C @\"\n") == right);
    CHECK(is(file, "poe t @", poe + "t = \"\"\"\n# make -C s\nmake\n -C $POE_EXTRA_ARGS\n\"\"\"\n") == right && is(file, "poe t", poe + "t = [\"u @\", {cmd = \"make -C x\"}]\nu = \"make -C\"\n") == right);
    CHECK(is(file, "poe t", poe + "t = {cmd = \"make -C x\", deps = [\"u\"]}\nu.shell = \"cd @; make\"\n") == right && is(file, "poe t -d @", poe + "t = {cmd = \"make -C ${dir}\", args = [{name = \"dir\", options = [\"-d\"], default = \"x\"}]}\n") == right);
    CHECK(is(file, "poe t", "[tool.poe]\nenvfile = \".env\"\ninclude = \"y/more.toml\"\n", {{".env", "D=@\n"}, {"y/more.toml", poe + "t = \"make -C $D\"\n"}}) == right);
    CHECK(is(file, "poe t --d a", poe + "[tool.poe.tasks.t]\ncontrol.expr = \"${d}\"\nargs = [\"d\"]\n[[tool.poe.tasks.t.switch]]\ncase = \"a\"\ncmd = \"make -C @\"\n[[tool.poe.tasks.t.switch]]\ncmd = \"make -C s\"\n") == right);
    CHECK(is(file, "poe t", poe + "t = {cmd = \"make -C $D\", uses = {D = \"u\"}}\nu = {shell = \"echo @\"}\n") == right && is(file, "poe t", poe + "t = {cmd = \"make -C @\", env = {TZ.default = \"UTC\"}}\n") == right);
    CHECK(is("poe_tasks.yaml", "poe t", "env:\n  D: \"@\"  # x\ntasks:\n  t:\n    - cmd: make -C x\n    - shell: |\n        if true; then\n          make -C $D\n        fi\n") == right);

    CHECK(is(pixi, "pixi run t @", tasks + "t = {cmd = \"make -C {{ d }}\", args = [{arg = \"d\", default = \"x\"}]}\n") == right && is(pixi, "pixi run t a", tasks + "t = {cmd = \"make -C {% if d == 'a' %}@{% else %}s{% endif %}\", args = [\"d\"]}\n") == right);
    CHECK(is(pixi, "pixi run t", tasks + "t = {depends-on = [{task = \"u\", args = [\"@\"]}]}\nu = {cmd = \"make -C {{ d }}\", args = [\"d\"]}\n") == right && is(pixi, "pixi run --skip-deps t", tasks + "t = {cmd = \"make -C @\", depends-on = [\"u\"]}\nu = \"make -C s\"\n") == right);
    CHECK(is(pixi, "pixi run -e g t", tasks + "t = \"make -C s\"\n[feature.f.tasks]\nt = \"make -C $D\"\n[feature.f.activation.env]\nD = \"@\"\n[environments]\ng = [\"f\"]\n") == right && is(pixi, "cd x && pixi run t", "[target.unix.tasks]\nt = {cmd = \"make\", cwd = \"@\"}\n") == right);
    CHECK(is(pixi, "pixi run t", "[activation.env]\nTZ = \"UTC\"\n" + tasks + "t = \"make -C r\"\n") == "s=pixi.toml r=pixi.toml " && is(pixi, "pixi run t", "[activation]\nscripts = [\"a.sh\"]\n" + tasks + "t = \"make -C r\"\n", {{"a.sh", "export TZ=UTC\n"}}) == "s=a.sh r=a.sh ");
    CHECK(is(pixi, "pixi run t", "[target.win-64.activation.env]\nTZ = \"UTC\"\n" + tasks + "t = \"make -C @\"\n") == right && is(pixi, "pixi run \"cd @ && make\"", tasks) == right);

    const std::string j = "justfile";
    CHECK(is(j, "just t @", "t d:\n  make -C {{d}}\n") == right && is(j, "just t -C @", "t *a:\n  make {{a}}\n") == right && is(j, "just", "a := \"@\"\nt d=(\"./\" + a):\n  make -C {{d}}\n") == right && is(j, "just d=@", "d := \"x\"\nt:\n  make -C {{d}}\n") == right);
    CHECK(is(j, "just t x u @", "t d:\n  make -C {{d}}\nu d:\n  make -C {{d}}\n") == right && is(j, "just t @", "t e: (u e)\nu d:\n  make -C {{d}}\n") == right && is(j, "just", "t: && u\nu:\n  make -C @\n") == right);
    CHECK(is(j, "just", "d := if \"abc\" =~ \"^a\" { \"@\" } else { \"s\" }\nt:\n  make -C {{d}}\n") == right && is(j, "just t b", "t e:\n  make -C {{ if e == \"a\" { \"s\" } else { \"@\" } }}\n") == right && is(j, "just", "d := `date` / \"x\"\ne := if d == \"a\" { \"x\" } else { \"@\" }\nt:\n  make -C {{e}}\n") == right);
    CHECK(is(j, "just t @", "set positional-arguments\nt d:\n  make -C $1\n") == right && is(j, "just t @", "t $D:\n  #!/bin/sh\n  make -C $D\n") == right && is(j, "just", "[working-directory: \"@\"]\nt:\n  make\n") == right && is(j, "cd @ && just", "[no-cd]\nt:\n  make\n") == right);
    CHECK(is(j, "just t --dir @", "[arg(\"d\", long=\"dir\")]\nt d:\n  make -C {{d}}\n") == right && is(j, "just", "[windows]\nt:\n  make -C s\n[unix]\nt:\n  make -C @\n") == right && is(j, "just m::t @", "mod m\n", {{"m.just", "t d:\n  make -C {{d}}\n"}}) == right);
    CHECK(is(j, "just", "t:\n  cd s\n  make -C @\n") == right && is(j, "just", "f(a) := \"./\" + a\nt:\n  make -C {{ f(\"@\") }}\n") == right && is(j, "just --no-deps t", "t: u\n  make -C @\nu:\n  make -C s\n") == right && is(j, "just -n t", "t:\n  make -C s\n") == "s= r= ");
}

static void tasks_of_task_and_mise() {
    const std::string right = "s=s/Makefile r= ", f = "Taskfile.yml", v = "version: '3'\n", t = v + "tasks:\n  t:\n    cmds:\n      ";
    const auto is = [&](const std::string& file, const std::string& command, const std::string& text, const std::map<std::string, std::string>& more = {}) { return both(file, command, text, more) == right; };
    CHECK(is(f, "task t", t + "- make -C @\n") && is(f, "task", v + "tasks:\n  default: make -C @\n") && is(f, "task -d . t", v + "tasks:\n  t: [make -C x, make -C @]\n") && is(f, "cd x && task t", t + "- make -C @\n"));
    CHECK(is(f, "task t -- @", t + "- make -C {{.CLI_ARGS}}\n") && is(f, "task t D=@", t + "- make -C {{.D}}\n") && is(f, "D=@ task t", t + "- make -C {{.D | default \"x\"}}\n") && is(f, "task t", v + "vars: {D: '@'}\ntasks:\n  t:\n    dir: '{{.D}}'\n    cmds:\n      - make\n"));
    CHECK(is(f, "task t", v + "tasks:\n  t:\n    deps: [{task: u, vars: {D: '@'}}]\n  u:\n    requires: {vars: [D]}\n    cmds:\n      - cmd: make -C {{.D}}\n        silent: true\n") && is(f, "task t", t + "- defer: make -C @\n      - make -C x\n"));
    CHECK(is(f, "task t", t + "- for: [x, '@']\n        cmd: make -C {{.ITEM}}\n") && is(f, "task t", v + "tasks:\n  t:\n    vars: {L: 'x,@'}\n    cmds:\n      - for: {var: L, split: ','}\n        cmd: make -C {{.ITEM}}\n") && is(f, "task t", t + "- '{{range $i, $d := list \"x\" \"@\"}}make -C {{$d}};{{end}}'\n"));
    CHECK(is(f, "task t:@", v + "tasks:\n  t:*:\n    vars: {D: '{{index .MATCH 0}}'}\n    cmds: ['make -C {{.D}}']\n") && is(f, "task short", v + "tasks:\n  t:\n    aliases: [short]\n    cmds: [make -C @]\n") && is(f, "task t", v + "tasks:\n  t:\n    vars:\n      D:\n        sh: echo @\n    cmds: ['make -C {{.D}}']\n"));
    CHECK(is(f, "task m:t", v + "includes:\n  m:\n    taskfile: ./m\n    vars: {D: '@'}\n", {{"m/Taskfile.yml", v + "tasks:\n  t:\n    cmds: ['make -C {{.D}}']\n"}}) && is(f, "task t", v + "includes:\n  m: {taskfile: ./m.yml, flatten: true}\n", {{"m.yml", v + "tasks:\n  t: make -C @\n"}}));
    CHECK(is(f, "task t", t + "- cmd: make -C s\n        platforms: [windows]\n      - make -C @\n") && is(f, "task t", t + "- |\n        cd x\n        make -C ../@\n") && is(f, "task t", t + "- '{{if eq OS \"windows\"}}make -C s{{else}}make -C @{{end}}'\n"));
    // Task keeps a TZ that is there already, and a command can set one of its own.
    CHECK(is(f, "task t", v + "env: {TZ: UTC}\ntasks:\n  t: make -C @\n") && both(f, "task t", t + "- TZ=UTC make -C r\n") == "s=Taskfile.yml r=Taskfile.yml ");
    CHECK(both(f, "TASK_X_ENV_PRECEDENCE=1 task t", v + "env: {TZ: UTC}\ntasks:\n  t: make -C r\n") == "s=Taskfile.yml r=Taskfile.yml ");

    const std::string m = "mise.toml", w = "[tasks]\n";
    CHECK(is(m, "mise run t", w + "t = \"make -C @\"\n") && is(m, "mise check", w + "check = [\"make -C x\", \"make -C @\"]\n") && is(m, "mise r t @", w + "t = \"make -C\"\n") && is(m, "mise run t ::: u", w + "t = \"make -C x\"\nu = \"make -C @\"\n"));
    CHECK(is(m, "mise run t", "[tasks.t]\nrun = \"make\"\ndir = \"@\"\n") && is(m, "mise run t", "[tasks.t]\ndepends = [\"u @\"]\n[tasks.u]\nrun = \"make -C\"\n") && is(m, "mise run t", "[tasks.t]\nrun = [{task = \"u\"}]\n[tasks.u]\nrun = \"make -C @\"\n"));
    CHECK(is(m, "mise run t", "[env]\nD = \"@\"\n" + w + "t = \"make -C $D\"\n") && is(m, "mise run t @", w + "t = \"make -C {{arg(name='d')}}\"\n") && is(m, "mise run t --dir @", "[tasks.t]\nusage = 'flag \"--dir <dir>\"'\nrun = \"make -C $usage_dir\"\n"));
    CHECK(is("mise-tasks/t", "mise run t", "#!/bin/sh\n#MISE description=\"a\"\nmake -C @\n") && is(".config/mise.toml", "mise run t", w + "t = \"make -C @\"\n") && is(m, "mise x -- make -C @", "") && is(m, "mise exec node@22 -c 'make -C @'", ""));
    CHECK(both(m, "mise run t", "[env]\nTZ = \"UTC\"\n" + w + "t = \"make -C r\"\n") == "s=mise.toml r=mise.toml " && both(m, "mise run t", "[tasks.t]\nenv = {TZ = \"UTC\"}\nrun = \"make -C r\"\n") == "s=mise.toml r=mise.toml ");
}

static void commands_of_python() {
    const std::string right = "s=s/Makefile r= ", f = "run.py", go = "python3 run.py", os = "import os, sys, subprocess\n", make = "subprocess.run(['make', '-C', '@'])\n";
    const auto is = [&](const std::string& text, const std::string& command = "python3 run.py", const std::map<std::string, std::string>& more = {}) { return both(f, command, text, more) == right; };
    CHECK(is(os + make) && is("import os\nos.system('make -C @')\n") && is("from subprocess import check_call as c\nc('make -C @', shell=True)\n") && is("import subprocess as sp\nsp.Popen(['make'], cwd='@').wait()\n") && is("import os\nos.execlp('make', 'make', '-C', '@')\n"));
    CHECK(is("print('make -C s')\n# subprocess.run(['make', '-C', 's'])\n" + os + "def never():\n    subprocess.run(['make', '-C', 's'])\n" + make) && is(os + make + "sys.exit(0)\nsubprocess.run(['make', '-C', 's'])\n"));
    CHECK(is(os + "def run(cmd, **kw):\n    print('+', *cmd)\n    subprocess.run(cmd, check=True, **kw)\ndef main():\n    for d in ('x', '@'):\n        run(['make'], cwd=d)\nif __name__ == '__main__':\n    main()\n"));
    CHECK(is(os + "class A:\n    def __init__(self, d):\n        self.d = d\n    def run(self):\n        subprocess.run(['make', '-C', self.d])\nA('@').run()\n") && is(os + "cmd = ['make']\ncmd += ['-C', f'./{sys.argv[1]}']\nsubprocess.run(cmd)\n", go + " @"));
    CHECK(is(os + "import argparse\np = argparse.ArgumentParser()\np.add_argument('--dir', default='x')\np.add_argument('--all', action='store_true')\na = p.parse_args()\nif a.all:\n    subprocess.run(['make', '-C', 's'])\nsubprocess.run('make -C %s' % a.dir, shell=True)\n", go + " --dir=@"));
    CHECK(is(os + "T = {'t': lambda: subprocess.run(['make', '-C', '@']), 'u': lambda: subprocess.run(['make', '-C', 's'])}\nT[sys.argv[1]]()\n", go + " t") && is(os + "if sys.platform == 'win32':\n    subprocess.run(['make', '-C', 's'])\nelse:\n    " + make));
    CHECK(is(os + "from pathlib import Path\nROOT = Path(__file__).resolve().parent\nos.chdir(ROOT / 'x')\nsubprocess.run(['make', '-C', '../@'])\n") && is(os + "with open('cmds') as c:\n    for line in c:\n        os.system(line)\n", go, {{"cmds", "make -C x\nmake -C @\n"}}));
    // The environment that the command gets
    const auto env = [&](std::string text) {
        for (size_t i; (i = text.find("%")) != std::string::npos;) text.replace(i, 1, "T@Z");
        std::string found;
        for (const std::string name : {"TZ", "TY"}) {
            std::string now = text;
            for (size_t i; (i = now.find("T@Z")) != std::string::npos;) now.replace(i, 3, name);
            found += both(f, go, os + now);
        }
        return found == "s=run.py r=run.py s= r= ";
    };
    CHECK(env("subprocess.run(['make', '-C', 'r'], env={**os.environ, '%': 'UTC'})\n") && env("os.environ['%'] = 'UTC'\nsubprocess.run(['make', '-C', 'r'])\n") && env("e = os.environ.copy()\ne.update(%='UTC')\nsubprocess.run(['make', '-C', 'r'], env=e)\n"));
    CHECK(env("subprocess.run(['make', '-C', 'r'], env={k: v for k, v in os.environ.items() if k != '%'})\n") && both(f, go, os + "subprocess.run(['make', '-C', 'r'], env={'PATH': os.environ['PATH']})\n") == "s=run.py r=run.py ");
    CHECK(is(os + "os.environ.setdefault('TZ', 'UTC')\n" + make) && is(os + "subprocess.run(['git', 'log'], env={**os.environ, 'TZ': 'UTC'})\n" + make) && is(os + "e = dict(os.environ, TZ='UTC')\n" + make) && is(os + "old = os.environ['TZ']\nos.environ['TZ'] = 'UTC'\nos.environ['TZ'] = old\n" + make));
    CHECK(env("import time, unittest\nos.environ['%'] = 'UTC'\ntime.tzset()\nunittest.main()\n"));
    // Other ways to start it
    CHECK(is(os + make, "python -m run") && is(os + make, "chmod +x run.py; ./run.py") && is(os + make, "coverage run run.py") && is("import two\ntwo.go('@')\n", go, {{"two.py", "import subprocess\ndef go(d):\n    subprocess.run(['make', '-C', d])\n"}}) && is(os + "subprocess.run([sys.executable, 'two.py'])\n", go, {{"two.py", os + make}}));
    CHECK(is("", "python3 -c 'import os; os.system(\"make -C @\")'") && is("", "python3 - <<'END'\n" + os + make + "END\n") && is(os + make, "sh go.sh", {{"go.sh", "set -e\ncd x\npython3 ../run.py\n"}}) == false);
    CHECK(both("pyproject.toml", "pdm run t", "[tool.pdm.scripts]\nt = {call = \"two:go('@')\"}\n", {{"two.py", "import subprocess\ndef go(d):\n    subprocess.run(['make', '-C', d])\n"}}) == right && both("pyproject.toml", "poe t", "[tool.poe.tasks]\nt = {script = \"two:go\"}\n", {{"two.py", os + "def go():\n    " + make}}) == right);
    CHECK(both("x/go.sh", "sh x/go.sh", "cd .\npython3 -c \"import subprocess\nsubprocess.run(['make', '-C', '@'])\"\n") == right);
    CHECK(both("noxfile.py", "nox", "import nox, subprocess\n@nox.session\ndef t(session):\n    " + make) == right);
    CHECK(both("justfile", "just t", "t:\n  #!/usr/bin/env python3\n  import subprocess\n  " + make) == right);
    // Nonsense and programs without an end
    const std::string deep(5000, '('), many(5000, '[');
    for (const std::string& text : {deep, many, std::string("def a():\n    a()\na()\n"), std::string("while True:\n    pass\n"), std::string("import subprocess, sys\nfor a in 'abcdef':\n    subprocess.run([sys.executable, *sys.argv, a])\n"), std::string("a = []\na.append(a)\nprint(a)\nimport run\n"), std::string("class A:\n    def __init__(s):\n        s.a = A()\nA()\n"), "f'" + std::string(3000, '{') + "'\n", std::string("if x\n  y = \n\t)\nelse:\n ") + std::string(3, '\'')}) both(f, go, text + "\n");
}

static void commands_of_javascript() {
    const std::string right = "s=s/Makefile r= ", f = "run.js", go = "node run.js", c = "const { execSync, spawnSync, spawn, exec } = require('child_process');\n", make = "execSync('make -C @');\n";
    const std::string own = "s=run.js r=run.js ", other = "import { execSync } from 'node:child_process';\n";
    const auto is = [&](const std::string& text, const std::string& command = "node run.js", const std::map<std::string, std::string>& more = {}) { return both(f, command, text, more) == right; };
    const auto file = [&](const std::string& name, const std::string& command, const std::string& text, const std::map<std::string, std::string>& more = {}) { return both(name, command, text, more) == right; };
    CHECK(is(c + make) && is("require('child_process').spawnSync('make', ['-C', '@'], { stdio: 'inherit' })") && is(c + "spawn('make -C @', { shell: true })\n") && is(c + "spawnSync('make', { cwd: '@' })\n") && is(c + "exec('make -C x', () => exec('make -C @'))\n"));
    CHECK(is("// execSync('make -C s')\n" + c + "const a = `execSync('make -C s')`, b = /['\"`]\\/{2}[/]/g, d = 4 / 2 / 1\nfunction never() { execSync('make -C s') }\n" + make) && is(c + make + "process.exit(0);\nexecSync('make -C s')\n"));
    CHECK(is(c + "const run = (cmd, args) => new Promise((ok, no) => spawn(cmd, args).on('close', n => n ? no(new Error(n)) : ok()));\n(async () => { for (const d of ['x', '@']) await run('make', ['-C', d]) })()\n"));
    CHECK(is(c + "class A { #d; constructor(d) { this.#d = d } get dir() { return this.#d } run = () => execSync(`make -C ${this.dir}`) }\nnew A('@').run()\n") && is(c + "const { dir = '@', ...rest } = {};\nconst [bin, ...args] = `make -C ${dir}`.split(' ');\nspawnSync(bin, args)\n"));
    CHECK(is(c + "const t = { test: () => execSync('make -C @'), lint: () => execSync('make -C s') };\nt[process.argv[2]]?.()\n", go + " test") && is(c + "switch (process.argv[2]) { case 'lint': execSync('make -C s'); break; default: execSync('make -C @') }\n"));
    CHECK(is(c + "const path = require('path');\nprocess.chdir(path.join(__dirname, 'x'));\nexecSync('make -C ../@')\n") && is(c + "for (const l of require('fs').readFileSync('cmds', 'utf8').split('\\n').filter(Boolean)) execSync(l)\n", go, {{"cmds", "make -C x\nmake -C @\n"}}));
    CHECK(is(c + "const { values } = require('util').parseArgs({ options: { dir: { type: 'string', short: 'd', default: 'x' } } });\nexecSync('make -C ' + values.dir)\n", go + " -d @") && is(c + "const { program } = require('commander');\nprogram.command('t <dir>').action(d => execSync('make -C ' + d));\nprogram.command('l').action(() => execSync('make -C s'));\nprogram.parse()\n", go + " t @"));
    CHECK(is("require('./two').go('@')\n", go, {{"two.js", c + "exports.go = d => execSync('make -C ' + d)\n"}}) && file("run.mjs", "node run.mjs", "import run, { dir as d } from './two.mjs';\nrun(d)\n", {{"two.mjs", other + "export const dir = '@';\nexport default function (d) { execSync('make -C ' + d) }\n"}}));
    CHECK(file("run.ts", "npx tsx run.ts", other + "interface Job { dir: string; env?: Record<string, string> }\nenum D { A = '@' }\nconst run = <T extends Job>(j: T): void => { execSync(`make -C ${j.dir as string}`) };\nrun({ dir: D.A } satisfies Job);\n"));
    CHECK(is(c + make, "npm test", {{"package.json", "{\"scripts\": {\"test\": \"node run.js\"}}"}}) && file("go", "./go", "#!/usr/bin/env -S node --no-warnings\n" + c + make) && file("a", "node -e \"require('child_process').execSync('make -C @')\"", "") && is(c + "spawnSync(process.execPath, ['two.js'])\n", go, {{"two.js", c + make}}));
    CHECK(file("run.mjs", "node run.mjs", "import { execa, $ } from 'execa';\nawait execa('make', ['-C', 'x']);\nconst a = ['-C', '@'];\nawait $`make ${a}`;\n") && file("run.mjs", "node run.mjs", "import { $ } from 'execa';\nawait $({ cwd: '@' })`make`;\n"));
    CHECK(file("run.mjs", "node run.mjs", "import { $, cd, within } from 'zx';\nawait within(async () => { cd('x'); await $`make` });\nconst d = '@';\nawait $`cd ${d} && make`;\n") && file("run.mjs", "npx zx run.mjs --dir @", "await $`make -C ${argv.dir}`\n") && file("run.mjs", "node run.mjs", "import { $ } from 'zx';\n$.cwd = '@';\nawait $`make`;\n"));
    // The environment that the command gets
    for (const std::string text : {"execSync('make -C r', { env: { ...process.env, TZ: 'UTC' } })", "process.env.TZ = 'UTC';\nexecSync('make -C r')", "const { TZ, ...env } = process.env;\nexecSync('make -C r', { env })", "execSync('make -C r', { env: { PATH: process.env.PATH } })",
                                   "const env = Object.fromEntries(Object.entries(process.env).filter(([k]) => k !== 'TZ'));\nexecSync('make -C r', { env })", "main();\nprocess.env.TZ = 'UTC';\nasync function main() { await null; execSync('make -C r') }"})
        CHECK(both(f, go, c + text) == own);
    CHECK(both("run.mjs", "node run.mjs", "import { execa } from 'execa';\nawait execa('make', ['-C', 'r'], { env: { TZ: 'UTC' } })\n") == "s=run.mjs r=run.mjs " && both("run.mjs", "node run.mjs", "import { $ } from 'zx';\n$.env = { ...process.env, TZ: 'UTC' };\nawait $`make -C r`\n") == "s=run.mjs r=run.mjs ");
    CHECK(is(c + "execSync('make -C @', { env: { TZ: 'UTC', ...process.env, CI: '1' } })") && is(c + "process.env.TZ ||= 'UTC';\n" + make) && is(c + "execSync('git log', { env: { ...process.env, TZ: 'UTC' } });\n" + make) && is(c + make + "process.env.TZ = 'UTC'\n"));
    // Broken and endless ones
    CHECK(is(c + make + "const = ;\nfor (;;) {}\n") && is(c + "(function f() { f() })();\n" + make));
}

static void tasks_of_invoke_and_doit() {
    const std::string right = "s=s/Makefile r= ", f = "tasks.py", i = "from invoke import task, Collection, call\n", t = i + "def t(c, dir='x', cov=True):\n    ", last = "t = task(t)\n", d = "dodo.py", o = "def task_t():\n    return ";
    const auto is = [&](const std::string& name, const std::string& command, const std::string& text, const std::map<std::string, std::string>& more = {}) { return both(name, command, text, more) == right; };
    // An "@" in these files is a folder, so there are no decorators.
    CHECK(is(f, "inv t", t + "c.run('make -C @')\n" + last + "def u(c):\n    c.run('make -C s')\nu = task(u)\n") && is(f, "python3 -m invoke t -d @", t + "c.run(f'make -C {dir}')\n" + last) && is(f, "invoke t --dir=@", t + "with c.cd(dir):\n        c.run('make')\n" + last) && is(f, "inv t --no-cov", t + "c.run('make -C s' if cov else 'make -C @')\n" + last));
    CHECK(is(f, "inv my-t", i + "def a(c, d):\n    c.run('make -C ' + d)\na = task(a)\ndef my_t(c):\n    pass\nmy_t = task(pre=[call(a, d='x'), call(a, d='@')])(my_t)\n") && is(f, "inv in.t", t + "c.run('make -C @')\n" + last + "ns = Collection(Collection('in', t))\n") && is(f, "inv", i + "def t(c):\n    c.run('make -C @')\nt = task(default=True)(t)\n"));
    CHECK(both(f, "inv t", t + "c.run('make -C r', env={'TZ': 'UTC'})\n" + last) == "s=tasks.py r=tasks.py " && both(f, "inv t", t + "c.run('make -C r')\n" + last, {{"invoke.yaml", "run:\n  env:\n    TZ: UTC\n"}}) == "s=tasks.py r=tasks.py ");
    CHECK(is(d, "doit", o + "{'actions': ['make -C x', ['make', '-C', '@']]}\n") && is(d, "doit t", o + "{'actions': ['make -C x'], 'task_dep': ['u']}\ndef task_u():\n    for d in ('x', '@'):\n        yield {'name': d, 'actions': [f'make -C {d}']}\ndef task_v():\n    return {'actions': ['make -C s']}\n"));
    CHECK(is(d, "python3 -m doit run t -d @", o + "{'actions': ['make -C %(d)s'], 'params': [{'name': 'd', 'short': 'd', 'default': 'x'}]}\n") && is(d, "doit", "import subprocess\ndef go(d):\n    subprocess.check_call(['make', '-C', d])\n" + o + "{'actions': [(go, ['@'])]}\n"));
    CHECK(both(d, "doit", "import os\nfrom doit.action import CmdAction\n" + o + "{'actions': [CmdAction('make -C r', env={**os.environ, 'TZ': 'UTC'})]}\n") == "s=dodo.py r=dodo.py ");
}

// Commands that Ruby and Rake start. @@ is the folder that make runs in, and s/Makefile sets the time zone. %% is TZ, or another variable.
static void commands_of_ruby() {
    const TempDir tmp;
    int at = 0;
    const auto with = [](std::string text, bool sets) {
        for (size_t i; (i = text.find("@@")) != std::string::npos;) text.replace(i, 2, sets ? "s" : "r");
        for (size_t i; (i = text.find("%%")) != std::string::npos;) text.replace(i, 2, sets ? "TZ" : "TY");
        return text;
    };
    for (const auto& [command, code] : std::vector<std::pair<std::string, std::string>>{
             {"ruby t.rb", "system \"make -C @@\"\n"},
             {"ruby t.rb", "system(\"make\", \"-C\", \"@@\")\n"},
             {"ruby t.rb", "system(\"make -C @@\") || exit(1)\n"},
             {"ruby t.rb", "system(\"make\", chdir: \"@@\")\n"},
             {"ruby t.rb", "system({\"%%\" => \"UTC\"}, \"make -C r\")\n"},
             {"ruby t.rb", "system({ \"%%\" => nil }, \"make -C r\")\n"},
             {"ruby t.rb", "cmd = %w[make -C]\ncmd << \"@@\"\nsystem(*cmd)\n"},
             {"ruby t.rb", "v = nil\nsystem(*[\"make\", v, \"-C\", \"@@\"].compact)\n"},
             {"ruby t.rb", "puts `make -C @@`\n"},
             {"ruby t.rb", "%x(make -C @@)\n"},
             {"ruby t.rb", "exec({\"%%\" => \"UTC\"}, \"make -C r\")\n"},
             {"ruby t.rb", "pid = Process.spawn({\"%%\" => \"UTC\"}, \"make\", \"-C\", \"r\")\nProcess.waitpid2(pid)\n"},
             {"ruby t.rb", "IO.popen([{\"%%\" => \"UTC\"}, \"make\", \"-C\", \"r\"]).read\n"},
             {"ruby t.rb", "IO.popen(\"make\", chdir: \"@@\", &:read)\n"},
             {"ruby t.rb", "require 'open3'\nout, status = Open3.capture2e(\"make\", \"-C\", \"@@\")\nputs out\n"},
             {"ruby t.rb", "require 'open3'\nstdout, stderr, status = Open3.capture3({\"%%\" => \"UTC\"}, \"make -C r\", chdir: \".\")\n"},
             {"ruby t.rb", "require 'open3'\nOpen3.popen3(\"make -C @@\") do |i, o, e, t|\n  i.close\n  puts o.read\n  t.value\nend\n"},
             {"ruby t.rb", "require 'open3'\nOpen3.pipeline([\"echo\", \"a\"], [{\"%%\" => \"UTC\"}, \"make\", \"-C\", \"r\"])\n"},
             {"ruby t.rb", "ENV[\"%%\"] = \"UTC\"\nsystem \"make -C r\"\n"},
             {"ruby t.rb", "system \"make -C @@\"\nENV[\"TZ\"] = \"UTC\"\n"},
             {"ruby t.rb", "ENV.delete(\"%%\")\nsystem \"make -C r\"\n"},
             {"ruby t.rb", "ENV.merge!({ \"%%\" => \"UTC\", \"B\" => \"2\" })\nsystem \"make -C r\"\n"},
             {"ruby t.rb", "%w[%% B].each do |name|\n  ENV[name] = \"UTC\"\nend\nsystem \"make -C r\"\n"},
             {"ruby t.rb", "system(ENV.to_h.merge(\"%%\" => \"UTC\"), \"make -C r\")\n"},
             {"ruby t.rb", "base = { \"%%\" => \"UTC\" }\nsystem({ \"A\" => \"1\", **base }, \"make -C r\")\n"},
             {"ruby t.rb", "dir = ENV.fetch(\"DIR\", \"@@\")\nsystem \"make -C #{dir}\"\n"},
             {"ruby t.rb", "old = ENV[\"TZ\"]\nENV[\"TZ\"] = \"UTC\"\nENV[\"TZ\"] = old\nsystem \"make -C @@\"\n"},
             {"ruby t.rb", "def with_zone(z)\n  old = ENV[\"%%\"]\n  ENV[\"%%\"] = z\n  yield\nensure\n  ENV[\"%%\"] = old\nend\nwith_zone(\"UTC\") { system \"make -C r\" }\n"},
             {"ruby t.rb", "def with_zone(z)\n  old = ENV[\"TZ\"]\n  ENV[\"TZ\"] = z\n  yield\nensure\n  ENV[\"TZ\"] = old\nend\nwith_zone(\"UTC\") { puts Time.now }\nsystem \"make -C @@\"\n"},
             {"ruby t.rb", "Dir.chdir(\"x\") { Dir.chdir(\"../@@\") { system \"make\" } }\n"},
             {"ruby t.rb", "Dir.chdir(\"x\") { system \"make\" }\nsystem \"make -C @@\"\n"},
             {"ruby t.rb", "Dir.chdir(File.expand_path(\"../@@\", __FILE__)) { system \"make\" }\n"},
             {"ruby t.rb", "require \"pathname\"\nroot = Pathname(__FILE__).dirname.expand_path\nDir.chdir(root.join(\"@@\").to_s) { system \"make\" }\n"},
             {"ruby t.rb", "def run(dir = \"s\")\n  system \"make\", \"-C\", dir\nend\nrun \"@@\"\n"},
             {"ruby t.rb", "def run(x, dir: \"@@\")\n  system \"make -C #{dir}\"\nend\nrun 1\n"},
             {"ruby t.rb", "def sh(*args, **opts)\n  system(*args, **opts)\nend\nsh \"make\", chdir: \"@@\"\n"},
             {"ruby t.rb", "def sh(cmd, env: {})\n  system(env, cmd)\nend\nsh \"make -C r\", env: { \"%%\" => \"UTC\" }\n"},
             {"ruby t.rb", "def dir\n  return \"@@\" if true\n  \"s\"\nend\nsystem \"make -C #{dir}\"\n"},
             {"ruby t.rb", "def run\n  system \"make -C s\"\nend\nsystem \"make -C @@\"\n"},
             {"ruby t.rb", "def each_dir\n  yield \"r\"\n  yield \"@@\"\nend\neach_dir { |d| system \"make -C #{d}\" }\n"},
             {"ruby t.rb", "def sh(...)\n  system(...)\nend\nsh \"make\", \"-C\", \"@@\"\n"},
             {"ruby t.rb", "run = ->(d) { system \"make -C #{d}\" }\nrun.(\"@@\")\n"},
             {"ruby t.rb", "def go(d)\n  system \"make -C #{d}\"\nend\n%w[r @@].each(&method(:go))\n"},
             {"ruby t.rb", "%w[s @@].each { |d| puts d }\nsystem \"make -C @@\"\n"},
             {"ruby t.rb", "{ a: \"r\", b: \"@@\" }.each { |k, d| system \"make -C #{d}\" }\n"},
             {"ruby t.rb", "[:r, :@@].map(&:to_s).each { |c| system \"make -C \" + c }\n"},
             {"ruby t.rb", "%w[s @@ r].select { |d| d == \"@@\" }.each { |d| system \"make -C #{d}\" }\n"},
             {"ruby t.rb", "dirs = [\"r\", \"@@\"]\nwhile d = dirs.shift\n  system \"make -C #{d}\"\nend\n"},
             {"ruby t.rb", "loop do\n  system \"make -C @@\"\n  break\nend\n"},
             {"ruby t.rb", "%w[r @@].each { system \"make -C #{_1}\" }\n"},
             {"ruby t.rb", "case \"a\"\nwhen \"b\" then system \"make -C s\"\nwhen \"a\", \"c\"\n  system \"make -C @@\"\nelse\n  system \"make -C s\"\nend\n"},
             {"ruby t.rb", "case \"abc\"\nwhen /^z/ then d = \"s\"\nwhen /^a/ then d = \"@@\"\nend\nsystem \"make -C #{d}\"\n"},
             {"ruby t.rb", "case { name: \"a\", dir: \"@@\" }\nin { name: \"a\", dir: }\n  system \"make -C #{dir}\"\nend\n"},
             {"ruby t.rb", "quiet = false\nsystem \"make -C s\" if quiet\nsystem \"make -C @@\"\n"},
             {"ruby t.rb", "begin\n  raise \"no\"\nrescue StandardError\n  system \"make -C @@\"\nensure\n  puts \"x\"\nend\n"},
             {"ruby t.rb", "begin\n  puts 1\nensure\n  system \"make -C @@\"\nend\n"},
             {"ruby t.rb", "system \"make -C @@\"\nexit\nsystem \"make -C s\"\n"},
             {"ruby t.rb", "at_exit { system \"make -C @@\" }\n"},
             {"ruby t.rb", "class Runner\n  attr_reader :dir\n  def initialize(dir) = @dir = dir\n  def run = system(\"make -C #{dir}\")\nend\nRunner.new(\"@@\").run\n"},
             {"ruby t.rb", "class Runner\n  class << self\n    def run(d)\n      system \"make -C #{d}\"\n    end\n  end\nend\nRunner.run \"@@\"\n"},
             {"ruby t.rb", "class Base\n  def run\n    system \"make -C #{dir}\"\n  end\nend\nclass Mine < Base\n  def dir = \"@@\"\nend\nMine.new.run\n"},
             {"ruby t.rb", "class Base\n  def run(d)\n    system \"make -C #{d}\"\n  end\nend\nclass Mine < Base\n  def run(d)\n    super\n  end\nend\nMine.new.run(\"@@\")\n"},
             {"ruby t.rb", "class Runner\n  DIR = \"@@\"\nend\nsystem \"make -C #{Runner::DIR}\"\n"},
             {"ruby t.rb", "module Tools\n  module_function\n  def run(d)\n    system \"make -C #{d}\"\n  end\nend\nTools.run \"@@\"\n"},
             {"ruby t.rb", "module Sh\n  def sh(c)\n    system c\n  end\nend\nclass R\n  include Sh\n  def go = sh(\"make -C @@\")\nend\nR.new.go\n"},
             {"ruby t.rb", "R = Struct.new(:dir) do\n  def go\n    system \"make -C #{dir}\"\n  end\nend\nR.new(\"@@\").go\n"},
             {"ruby t.rb", "def go(d) = system(\"make -C #{d}\")\nsend(:go, \"@@\")\n"},
             {"ruby t.rb", "%w[a b].each do |n|\n  define_method(\"run_#{n}\") { |d| system \"make -C #{d}\" }\nend if false\ndefine_singleton_method(:go) { |d| system \"make -C #{d}\" }\ngo \"@@\"\n"},
             {"ruby t.rb", "if __FILE__ == $0\n  system \"make -C @@\"\nend\n"},
             {"ruby t.rb @@", "system \"make -C #{ARGV[0]}\"\n"},
             {"ruby t.rb run @@", "cmd = ARGV.shift\ndir = ARGV.shift || \"s\"\nsystem \"make -C #{dir}\" if cmd == \"run\"\n"},
             {"ruby t.rb @@", "case ARGV[0]\nwhen \"s\" then system \"make -C s\"\nwhen \"r\" then system \"make -C r\"\nend\n"},
             {"ruby t.rb --dir @@", "require \"optparse\"\noptions = {}\nOptionParser.new do |opts|\n  opts.banner = \"Usage\"\n  opts.on(\"-d\", \"--dir DIR\", \"The folder\") { |d| options[:dir] = d }\nend.parse!\nsystem \"make -C #{options[:dir]}\"\n"},
             {"ruby t.rb", "require \"optparse\"\noptions = { dir: \"@@\" }\nOptionParser.new do |opts|\n  opts.on(\"-dDIR\", \"--dir=DIR\") do |d|\n    options[:dir] = d\n  end\nend.parse!(ARGV)\nsystem \"make -C #{options[:dir]}\"\n"},
             {"ruby t.rb --dir @@", "require \"optparse\"\no = {}\nOptionParser.new { |p| p.on(\"--dir DIR\"); p.on(\"--[no-]fast\") }.parse!(into: o)\nsystem \"make -C #{o[:dir]}\"\n"},
             {"ruby t.rb -v @@", "require \"optparse\"\nv = false\nOptionParser.new { |p| p.on(\"-v\") { v = true } }.parse!\nsystem \"make -C #{ARGV.first}\"\n"},
             {"ruby -e 'system \"make -C @@\"'", ""},
             {"ruby -C @@ ../t.rb", "system \"make\"\n"},
             {"ruby t.rb", "system <<~SH\n  set -e\n  make -C @@\nSH\n"},
             {"ruby t.rb", "system <<~'SH'\n  D=@@\n  make -C $D\nSH\n"},
             {"ruby t.rb", "puts <<`SH`\nmake -C @@\nSH\n"},
             {"ruby t.rb", "puts <<~TXT\n  system \"make -C s\"\nTXT\nsystem \"make -C @@\"\n"},
             {"ruby t.rb", "=begin\nsystem \"make -C s\"\n=end\nsystem \"make -C @@\"\n"},
             {"ruby t.rb", "system \"make -C @@\"\n__END__\nsystem \"make -C s\"\n"},
             {"ruby t.rb", "system \"make \" \\\n       \"-C @@\"\n"},
             {"ruby t.rb", "c = +\"make\"\nc << \" -C @@\"\nsystem c\n"},
             {"ruby t.rb", "system format(\"make -C %s\", \"@@\")\n"},
             {"ruby t.rb", "system \"make -C %{d}\" % { d: \"@@\" }\n"},
             {"ruby t.rb", "system \"make -C X\".gsub(\"X\", \"@@\")\n"},
             {"ruby t.rb", "system \"make -C 123\".sub(/\\d+/, \"@@\")\n"},
             {"ruby t.rb", "\"make,-C,@@\".split(\",\").then { |c| system(*c) }\n"},
             {"ruby t.rb", "require \"shellwords\"\nsystem Shellwords.join([\"make\", \"-C\", \"@@\"])\n"},
             {"ruby t.rb", "dirs = { a: \"@@\", b: \"s\" }\nsystem \"make -C #{dirs.fetch(:a)}\"\n"},
             {"ruby t.rb", "c = { a: { b: [\"@@\"] } }\nsystem \"make -C #{c.dig(:a, :b, 0)}\"\n"},
             {"ruby t.rb", "dir = \"@@\"\nh = { dir: }\nsystem \"make -C #{h[:dir]}\"\n"},
             {"ruby t.rb", "dirs = Hash.new(\"@@\")\nsystem \"make -C #{dirs[:a]}\"\n"},
             {"ruby t.rb", "a, *b = %w[s make -C @@]\nsystem(*b)\n"},
             {"ruby t.rb", "l = %w[s make -C @@]\nsystem(*l[1..-1])\n"},
             {"ruby t.rb", "c = [\"make\", \"-C\", \"@@\"].inject { |a, b| a + \" \" + b }\nsystem c\n"},
             {"ruby t.rb", "a = \"@@\"; b = \"s\"\na, b = b, a\nsystem \"make -C #{b}\"\n"},
             {"ruby t.rb", "d = `echo @@`.chomp\nsystem \"make -C #{d}\"\n"},
             {"ruby t.rb", "Thread.new { system \"make -C @@\" }.join\n"},
             {"ruby t.rb", "pid = fork do\n  exec \"make -C @@\"\nend\nProcess.wait pid\n"},
             {"ruby t.rb", "class D\n  def dir(d) = @d = d\n  def go = system(\"make -C #{@d}\")\nend\nx = D.new\nx.instance_eval { dir \"@@\" }\nx.go\n"},
             {"ruby t.rb", "eval 'system \"make -C @@\"'\n"},
             {"ruby t.rb", "n = 0\nbegin\n  n += 1\n  raise \"x\" if n < 2\n  system \"make -C @@\"\nrescue\n  retry\nend\n"},
             {"ruby t.rb", "%w[s @@ r].each do |d|\n  next if d != \"@@\"\n  system \"make -C #{d}\"\nend\n"},
             {"ruby t.rb", "catch(:done) do\n  system \"make -C @@\"\n  throw :done\n  system \"make -C s\"\nend\n"},
             {"ruby t.rb", "class Shell\n  attr_accessor :env\n  def initialize(env: {}) = @env = env\n  def run(*cmd, **opts)\n    out, st = Open3.capture2e(@env, *cmd, **opts)\n    raise \"failed\" unless st.success?\n    out\n  end\nend\nrequire \"open3\"\nShell.new(env: { \"%%\" => \"UTC\" }).run(\"make\", \"-C\", \"r\")\n"},
             {"ruby t.rb", "[\"make\", \"-C\", \"@@\"]\n  .map { |x| x }\n  .then { |c| system(*c) }\n"},
             {"ruby t.rb", "env = ENV.to_h\nenv[\"%%\"] = \"UTC\"\nsystem(env, \"make -C r\")\n"},
             {"ruby t.rb", "env = { \"PATH\" => ENV[\"PATH\"] }\nenv[\"%%\"] = \"UTC\"\nIO.popen([env, \"make\", \"-C\", \"r\"], \"r\") { |f| puts f.read }\n"},
             {"ruby t.rb -d @@ -v", "until ARGV.empty?\n  case ARGV.shift\n  when \"-d\" then dir = ARGV.shift\n  when \"-v\" then v = true\n  end\nend\nsystem \"make -C #{dir}\"\n"},
             {"ruby t.rb a", "C = { \"a\" => -> { system \"make -C @@\" }, \"b\" => -> { system \"make -C s\" } }\nC[ARGV.first].call\n"},
             {"ruby t.rb", "class Step\n  attr_reader :name, :cmd\n  def initialize(name, cmd); @name, @cmd = name, cmd; end\n  def call; puts name; system(cmd); end\nend\n[Step.new(\"a\", \"make -C r\"), Step.new(\"b\", \"make -C @@\")].each(&:call)\n"},
             {"ruby t.rb", "system \"export TZ=UTC\" if \"@@\" == \"r\"\nsystem \"make -C @@\"\n"},
             {"ruby t.rb", "def each_one(l)\n  l.each { |x| yield x }\nend\ndef go\n  return each_one(%w[r @@]) do |d|\n    system \"make -C #{d}\"\n  end\nend\ngo\n"},
             {"rake t", "task :t do\n  sh \"make -C @@\"\nend\n"},
             {"rake t", "task :t do\n  sh({ \"%%\" => \"UTC\" }, \"make -C r\")\nend\n"},
             {"rake t", "task :t do\n  sh \"make\", chdir: \"@@\"\nend\n"},
             {"rake t", "task(:a) { sh \"make -C r\" }\ntask(:b) { sh \"make -C @@\" }\ntask t: %i[a b] do\n  puts 1\nend\n"},
             {"rake t", "task(:other) { sh \"make -C s\" }\ntask(:t) { sh \"make -C @@\" }\n"},
             {"rake t", "task(:env) { ENV[\"%%\"] = \"UTC\" }\ntask t: :env do\n  sh \"make -C r\"\nend\n"},
             {"rake t", "task(:env) { ENV[\"TZ\"] = \"UTC\" }\ntask :t do\n  sh \"make -C @@\"\nend\n"},
             {"rake a:b:t", "namespace :a do\n  namespace \"b\" do\n    task(:u) { sh \"make -C @@\" }\n    task t: :u\n  end\nend\n"},
             {"rake t", "namespace :a do\n  task(:u) { sh \"make -C @@\" }\nend\ntask t: \"a:u\"\n"},
             {"rake \"t[@@]\"", "task :t, [:dir] do |t, args|\n  args.with_defaults(dir: \"s\")\n  sh \"make -C #{args.dir}\"\nend\n"},
             {"rake \"t[@@]\"", "task :a\ntask :t, [:dir] => [:a] do |t, args|\n  sh \"make -C #{args.dir}\"\nend\n"},
             {"rake \"t[x,-C,@@]\"", "task :t, [:a] do |t, args|\n  sh \"make\", *args.extras\nend\n"},
             {"rake t DIR=@@", "task :t do\n  sh \"make -C #{ENV['DIR']}\"\nend\n"},
             {"rake t", "task(:a, [:d]) { |t, a| sh \"make -C #{a.d}\" }\ntask :t do\n  Rake::Task[\"a\"].invoke(\"@@\")\nend\n"},
             {"rake t", "task(:a) { sh \"make -C @@\" }\ntask(:t) { Rake::Task[\"a\"].execute }\n"},
             {"rake t", "%w[r @@].each do |d|\n  task(\"run_#{d}\") { sh \"make -C #{d}\" }\nend\ntask :t do\n  %w[r @@].each { |d| Rake::Task[\"run_#{d}\"].invoke }\nend\n"},
             {"rake t", "%w[s @@ r].each do |d|\n  task(\"run_#{d}\") { sh \"make -C #{d}\" }\nend\ntask t: \"run_@@\"\n"},
             {"rake t", "task(:a) { sh \"make -C @@\" }\ntask(:t) { sh \"make -C r\" }\nRake::Task[\"t\"].enhance([:a])\n"},
             {"rake t", "task(:t) { sh \"make -C s\" }\nRake::Task[\"t\"].clear\ntask(:t) { sh \"make -C @@\" }\n"},
             {"rake t", "file \"out.txt\" => \"Rakefile\" do |t|\n  sh \"make -C @@\"\nend\ntask t: \"out.txt\"\n"},
             {"rake t", "file \"r/Makefile\" do\n  sh \"make -C s\"\nend\ntask t: \"r/Makefile\" do\n  sh \"make -C @@\"\nend\n"},
             {"rake t", "rule \".o\" => \".c\" do |t|\n  sh \"make -C @@\"\nend\ntask t: \"a.o\"\n"},
             {"rake t", "require \"rake/tasklib\"\nclass MyTask < Rake::TaskLib\n  attr_accessor :dir\n  def initialize(name)\n    yield self\n    task(name) { sh \"make -C #{dir}\" }\n  end\nend\nMyTask.new(:t) { |t| t.dir = \"@@\" }\n"},
             {"cd @@ && rake t", "task(:t) { sh \"make -C #{Rake.original_dir}\" }\n"},
             {"rake t", "task :t do\n  cd \"@@\" do\n    sh \"make\"\n  end\nend\n"},
             {"rake t", "dir = \"s\"\ntask(:t) { sh \"make -C #{dir}\" }\ndir = \"@@\"\n"},
             {"rake t FAST=1", "task :t do\n  sh ENV[\"FAST\"] ? \"make -C @@\" : \"make -C s\"\nend\n"},
             {"rake t", "task \"@@\" do |t|\n  sh \"make -C #{t.name}\"\nend\ntask t: \"@@\"\n"},
             {"rake t", "task(:a, [:d]) { |t, a| sh \"make -C #{a[:d]}\" }\ntask(:t) { Rake.application.invoke_task(\"a[@@]\") }\n"},
             {"rake t", "task(:a) { ENV[\"D\"] = ENV[\"D\"].to_s + \"x\" }\ntask(b: :a)\ntask(t: [:a, :b]) { sh \"make -C #{ENV[\"D\"] == \"x\" ? \"@@\" : \"s\"}\" }\n"},
             {"rake a:test", "task(:test) { sh \"make -C s\" }\nnamespace :a do\n  task(:prep) { sh \"make -C @@\" }\n  task test: :prep\nend\n"},
             {"rake t", "JOBS = { a: \"r\", b: \"@@\" }\nJOBS.each_pair do |n, d|\n  task(n) { sh \"make -C #{d}\" }\nend\ntask t: JOBS.keys\n"},
             {"rake t", "def with_env(h)\n  old = h.keys.to_h { |k| [k, ENV[k]] }\n  h.each { |k, v| ENV[k] = v }\n  yield\nensure\n  old.each { |k, v| ENV[k] = v }\nend\ntask(:t) { with_env(\"%%\" => \"UTC\") { sh \"make -C r\" } }\n"},
             {"rake t", "def with_env(h)\n  old = h.keys.to_h { |k| [k, ENV[k]] }\n  h.each { |k, v| ENV[k] = v }\n  yield\nensure\n  old.each { |k, v| ENV[k] = v }\nend\ntask(:t) { with_env(\"TZ\" => \"UTC\") { puts 1 }; sh \"make -C @@\" }\n"},
             {"rake t", "if File.exist?(\"nope\")\n  task(:t) { sh \"make -C s\" }\nelse\n  task(:t) { sh \"make -C @@\" }\nend\n"}})
        for (const bool sets : {true, false}) {
            const auto dir = tmp.path() / ("r" + std::to_string(++at));
            for (const std::string one : {"s", "r", "x"}) std::filesystem::create_directories(dir / one);
            std::ofstream(dir / "s/Makefile") << "all:\n\tTZ=UTC pytest\n", std::ofstream(dir / "r/Makefile") << "all:\n\tpytest\n", std::ofstream(dir / "x/Makefile") << "all:\n\tpytest\n", std::ofstream(dir / "a.c") << "\n";
            std::ofstream(dir / (command.find("rake") != std::string::npos ? "Rakefile" : "t.rb")) << with(code, sets);
            const bool found = !pinned_by_files({"sh", "-c", with(command, sets)}, dir).zone.empty();
            if (found != sets) std::cerr << with(command, sets) << "\n" << with(code, sets) << "\n";
            CHECK(found == sets);
        }
    // Files that it loads, and tests that run inside of it
    const auto dir = tmp.path() / "files";
    std::filesystem::create_directories(dir / "lib"), std::filesystem::create_directories(dir / "test");
    const auto write = [&](const std::string& name, const std::string& text) { std::ofstream(dir / name) << text; };
    const auto zone = [&](const std::string& command) { return pinned_by_files({"sh", "-c", command}, dir).zone; };
    write("lib/run.rb", "module Run\n  def self.go = system({ 'TZ' => 'UTC' }, 'rspec')\nend\n");
    write("a.rb", "require_relative 'lib/run'\nRun.go\n"), write("b.rb", "$:.unshift File.expand_path('lib', __dir__)\nrequire 'run'\nRun.go\n"), write("c.rb", "require 'run'\nRun.go\n"), write("d.rb", "require_relative 'lib/run'\n");
    CHECK(zone("ruby a.rb") == "lib/run.rb" && zone("ruby b.rb") == "lib/run.rb" && zone("ruby -Ilib c.rb") == "lib/run.rb" && zone("ruby -I lib -r run -e 'Run.go'") == "lib/run.rb" && zone("ruby d.rb").empty());
    write("test/help.rb", "ENV['TZ'] = 'UTC'\nrequire 'minitest/autorun'\n"), write("test/a_test.rb", "require 'help'\nclass ATest < Minitest::Test\nend\n"), write("test/b_test.rb", "require 'minitest/autorun'\nclass BTest < Minitest::Test\n  def test_a\n    ENV['TZ'] = 'UTC'\n  end\nend\n");
    CHECK(zone("ruby -Itest test/a_test.rb") == "test/help.rb" && zone("ruby -Itest test/b_test.rb").empty());
    write("Rakefile", "require 'rake/testtask'\nRake::TestTask.new { |t| t.pattern = 'test/a_test.rb' }\nRake::TestTask.new(:b) { |t| t.pattern = 'test/b_test.rb' }\n");
    CHECK(zone("rake test") == "test/help.rb" && zone("rake b").empty());
}

// Test tools that load a file of their own first, and small task runners.
static void loaded_by_tools() {
    const TempDir tmp;
    auto write = [&](const std::string& file, const std::string& text) {
        std::filesystem::create_directories((tmp.path() / file).parent_path());
        std::ofstream(tmp.path() / file) << text;
    };
    auto by = [&](const std::string& c) { return pinned_by_files({"sh", "-c", c}, tmp.path()); };
    auto zone = [&](const std::string& c) { return by(c).zone; };

    // RSpec
    const std::string ruby = "ENV['TZ'] = 'UTC'\n";
    write("r1/.rspec", "--color -r ./h\n"), write("r1/h.rb", ruby), write("r1/o.txt", "-c\n");
    CHECK(zone("cd r1 && rspec") == "r1/h.rb" && zone("cd r1 && bundle exec rspec spec/a_spec.rb") == "r1/h.rb" && zone("cd r1 && rspec -O o.txt").empty());
    write("r2/x/h.rb", ruby), write("r2/lib/l.rb", "ENV['TZ'] ||= 'UTC'\n");
    CHECK(zone("cd r2 && rspec -Ix -rh") == "r2/x/h.rb" && zone("cd r2 && rspec --include x --require=h") == "r2/x/h.rb" && zone("cd r2 && rspec -r l").empty() && zone("cd r2 && rspec").empty());
    write("r3/spec/spec_helper.rb", "require 'json'\nDir[File.join(__dir__, 'support/**/*.rb')].each { |f| require f }\n"), write("r3/spec/support/a/z.rb", ruby);
    write("r4/spec/spec_helper.rb", "require_relative 'support/z'\n"), write("r4/spec/support/z.rb", "RSpec.configure do |c|\n  c.before(:suite) do\n    ENV['TZ'] = 'UTC'\n  end\nend\n");
    write("r5/spec/spec_helper.rb", "require 'z'\nrequire 'spec_helper'\n"), write("r5/other/z.rb", ruby);
    CHECK(zone("cd r3 && rspec") == "r3/spec/support/a/z.rb" && zone("cd r4 && rspec") == "r4/spec/support/z.rb" && zone("cd r5 && rspec").empty());

    // unittest and what is built on it, behave, plugins of pytest
    const std::string python = "import os, time\nos.environ['TZ'] = 'UTC'\ntime.tzset()\n";
    write("y1/pk/__init__.py", python), write("y1/pk/test_a.py", ""), write("y1/other/__init__.py", "");
    for (const std::string c : {"python -m unittest", "python -m unittest pk.test_a", "nose2", "nose2 -s pk", "green pk", "python -m twisted.trial pk", "stestr run"}) CHECK(zone("cd y1 && " + c) == "y1/pk/__init__.py");
    CHECK(zone("cd y1 && python -m unittest other.test_a").empty() && zone("cd y1 && python -m unittest discover -s other").empty());
    write("y2/features/environment.py", "import os, time\ndef before_all(context):\n    os.environ['TZ'] = 'UTC'\n    time.tzset()\n");
    write("y3/features/environment.py", "import os, time\ndef before_tag(context, tag):\n    os.environ['TZ'] = 'UTC'\n    time.tzset()\n");
    CHECK(zone("cd y2 && behave") == "y2/features/environment.py" && zone("cd y2 && behave features/a.feature") == "y2/features/environment.py" && zone("cd y3 && behave").empty());
    write("y4/h.py", python), write("y4/conftest.py", "pytest_plugins = ['h']\n");
    write("y5/h.py", python), write("y5/pytest.ini", "[pytest]\naddopts = -q\n    -p h\npythonpath = .\n");
    write("y6/h.py", python), write("y6/pyproject.toml", "[tool.pytest.ini_options]\naddopts = [\"-p\", \"no:cacheprovider\"]\n");
    CHECK(zone("cd y4 && pytest") == "y4/h.py" && zone("cd y5 && pytest") == "y5/h.py" && zone("cd y6 && pytest").empty() && zone("cd y6 && python -m pytest -ph") == "y6/h.py");

    // Mocha, Playwright, Karma, Craco, Bun, Deno and NODE_OPTIONS
    const std::string js = "process.env.TZ = 'UTC';\n";
    write("j1/.mocharc.js", js + "module.exports = {};\n"), write("j2/m.cjs", js + "module.exports = {};\n");
    CHECK(zone("cd j1 && mocha") == "j1/.mocharc.js" && zone("cd j1 && npx c8 mocha") == "j1/.mocharc.js" && zone("cd j2 && mocha --config m.cjs") == "j2/m.cjs" && zone("cd j2 && mocha").empty());
    write("j3/playwright.config.ts", "export default { globalSetup: require.resolve('./g') };\n"), write("j3/g.ts", "export default () => { process.env.TZ = 'UTC'; };\n");
    write("j4/playwright.config.ts", "export default { use: { timezoneId: 'UTC' } };\n"), write("j5/playwright.config.ts", "export default { use: { locale: 'en-US' } };\n");
    CHECK(zone("cd j3 && npx playwright test") == "j3/g.ts" && zone("cd j3 && npx playwright install").empty() && zone("cd j4 && playwright test") == "j4/playwright.config.ts");
    CHECK(by("cd j5 && playwright test").language == "j5/playwright.config.ts" && zone("cd j5 && playwright test").empty());
    write("j9/playwright.config.ts", "export default { use: { locale: process.env.LANG } };\n");
    CHECK(by("cd j3 && playwright test").language == "Playwright" && by("cd j9 && playwright test").language.empty());
    write("j6/karma.conf.js", js), write("j6/craco.config.js", js), write("j6/s.js", js), write("j6/n.js", "process.env.TZ ?\?= 'UTC';\n");
    CHECK(zone("cd j6 && karma start") == "j6/karma.conf.js" && zone("cd j6 && craco test") == "j6/craco.config.js" && zone("cd j6 && craco build").empty());
    CHECK(zone("cd j6 && NODE_OPTIONS='-r ./s.js' jest") == "j6/s.js" && zone("cd j6 && cross-env NODE_OPTIONS=--import=./s.js node --test") == "j6/s.js" && zone("cd j6 && NODE_OPTIONS=--no-warnings jest").empty());
    CHECK(zone("cd j6 && bun test --preload ./s.js") == "j6/s.js" && zone("cd j6 && bun test --preload ./n.js").empty() && zone("cd j6 && deno test --preload=./s.js") == "j6/s.js");
    write("j7/bunfig.toml", "[test]\npreload = [\"./d.ts\"]\n"), write("j7/d.ts", "Deno.env.set(\"TZ\", \"UTC\");\n" + js);
    CHECK(zone("cd j7 && bun test") == "j7/d.ts" && zone("cd j7 && bun run a").empty());
    write("j8/package.json", R"({"name": "a", "jest": {"globalSetup": "./g.js"}, "scripts": {"test": "TZ=UTC jest", "w": "wireit", "v": "wireit", "k": "wireit"}, "wireit": {"w": {"dependencies": ["u", "./p:test"]}, "u": {"command": "jest"},
        "v": {"command": "jest", "env": {"TZ": "UTC"}}, "k": {"command": "jest", "env": {"TZ": {"external": true}}}}})");
    write("j8/p/package.json", R"({"scripts": {"test": "wireit"}, "wireit": {"test": {"command": "TZ=UTC jest"}}})"), write("j8/g.js", "module.exports = () => {};\n");
    CHECK(zone("cd j8 && rushx test") == "j8/package.json" && zone("cd j8 && npm run w") == "j8/p/package.json" && zone("cd j8 && npm run v") == "j8/package.json" && zone("cd j8 && npm run k").empty());

    // deno task, taskipy, ninja, cargo make
    write("k1/deno.jsonc", "// a\n{\"tasks\": {\"test\": {\"command\": \"deno test\", \"dependencies\": [\"a:b\"]}, \"a:b\": \"TZ=UTC deno test\", \"c\": \"deno test\"}}\n"), write("k1/sub/a.ts", "");
    CHECK(zone("cd k1 && deno task test") == "k1/deno.jsonc" && zone("cd k1/sub && deno task 'a:*'") == "k1/deno.jsonc" && zone("cd k1 && deno task c").empty() && zone("deno task --config k1/deno.jsonc test") == "k1/deno.jsonc");
    write("k2/pyproject.toml", "[tool.taskipy.tasks]\npre_test = \"TZ=UTC pytest\"\ntest = \"pytest\"\nlint = \"ruff\"\n");
    CHECK(zone("cd k2 && task test") == "k2/pyproject.toml" && zone("cd k2 && uv run task test") == "k2/pyproject.toml" && zone("cd k2 && task lint").empty());
    write("k3/build.ninja", "z = UTC\nrule t\n  command = TZ=$z $\n      pytest $in\nrule n\n  command = pytest $in\nbuild a$ b: t x.py | y\nbuild all: phony a$ b\nbuild free: n x.py\ndefault free\n");
    CHECK(zone("cd k3 && ninja all") == "k3/build.ninja" && zone("ninja -C k3 all") == "k3/build.ninja" && zone("cd k3 && ninja").empty() && zone("cd k3 && ninja free").empty() && zone("cd k3 && ninja -t clean").empty());
    write("k4/Makefile.toml", "[tasks.test]\ndependencies = [\"unit\"]\n[tasks.unit]\ncommand = \"pytest\"\nenv = { TZ = \"UTC\" }\n[tasks.free]\ncommand = \"pytest\"\n[tasks.sh]\nscript = [\"export TZ=UTC\", \"pytest\"]\n");
    write("k5/Makefile.toml", "[env]\nTZ = { value = \"UTC\", condition = { env_not_set = [\"TZ\"] } }\n[env.production]\nTZ = \"UTC\"\n[tasks.test]\ncommand = \"pytest\"\n");
    CHECK(zone("cd k4 && cargo make test") == "k4/Makefile.toml" && zone("cd k4 && makers sh") == "k4/Makefile.toml" && zone("cd k4 && cargo make free").empty() && zone("cd k4 && cargo make -e TZ=UTC free") == "k4/Makefile.toml");
    CHECK(zone("cd k5 && cargo make test").empty());

    // .NET, Composer, Bats, Go
    write("n1/x/a.runsettings", "<RunSettings><RunConfiguration><EnvironmentVariables><!-- <LC_ALL>C</LC_ALL> --><TZ>UTC</TZ></EnvironmentVariables></RunConfiguration></RunSettings>");
    write("n1/t/a.csproj", "<Project><PropertyGroup><RunSettingsFilePath>$(MSBuildProjectDirectory)\\..\\x\\a.runsettings</RunSettingsFilePath></PropertyGroup></Project>"), write("n1/u/b.csproj", "<Project/>");
    CHECK(zone("cd n1 && dotnet test") == "n1/x/a.runsettings" && by("cd n1 && dotnet test").language.empty() && zone("cd n1 && dotnet test u").empty() && zone("cd n1 && dotnet test u -s x/a.runsettings") == "n1/x/a.runsettings");
    CHECK(zone("cd n1 && dotnet test u --settings:x/a.runsettings") == "n1/x/a.runsettings" && zone("cd n1 && dotnet build").empty());
    write("c1/composer.json", R"({"scripts": {"a": ["@putenv TZ=UTC", "node test.js"], "b": ["@putenv TZ=UTC", "@php vendor/bin/phpunit"], "c": ["@putenv A=UTC", "node test.js"]}})");
    CHECK(zone("cd c1 && composer a") == "c1/composer.json" && zone("cd c1 && composer run-script b").empty() && zone("cd c1 && composer c").empty());
    write("b1/t/a.bats", "setup() { load h; }\n@test \"a\" {\n  true\n}\n"), write("b1/t/h.bash", "export TZ=UTC\n");
    write("b2/t/a.bats", "@test \"a\" {\n  export TZ=UTC\n}\n@test \"b\" { TZ=UTC date; }\n"), write("b3/t/s/a.bats", "setup_file() {\n  export TZ=UTC\n}\n");
    CHECK(zone("cd b1 && bats t").find("b1/t/") == 0 && zone("cd b2 && bats t").empty() && zone("cd b3 && bats t").empty() && zone("cd b3 && bats -r t") == "b3/t/s/a.bats");
    write("g1/go.mod", "module a\n"), write("g1/a_test.go", "package a\nvar _ = os.Setenv(\"TZ\", \"UTC\")\n");
    CHECK(zone("cd g1 && go test ./...") == "g1/a_test.go");

    // Rails, .npmrc, foreman, honcho and direnv
    write("s1/config/application.rb", ""), write("s1/config/boot.rb", ruby), write("s1/test/a_test.rb", ""), write("s2/config/application.rb", ""), write("s2/config/environments/production.rb", ruby), write("s2/config/initializers/b/a.rb", "ENV['TZ'] ||= 'UTC'\n");
    CHECK(zone("cd s1 && bin/rails test") == "s1/config/boot.rb" && zone("cd s1 && rake test") == "s1/config/boot.rb" && zone("cd s1 && rspec").empty() && zone("cd s2 && bin/rails test").empty());
    write("s3/.npmrc", "# a\nnode-options = \"--require ./s.js\"\n"), write("s3/s.js", js), write("s3/package.json", R"({"scripts": {"test": "jest"}})");
    CHECK(zone("cd s3 && npm test") == "s3/s.js" && zone("cd s3 && jest").empty());
    write("s4/.env", "TZ=UTC\n"), write("s4/b.env", "A=1\n"), write("s4/.envrc", "export TZ=UTC\n");
    for (const std::string c : {"foreman run pytest", "honcho run pytest", "honcho -f P run pytest"}) CHECK(zone("cd s4 && " + c) == "s4/.env");
    CHECK(zone("cd s4 && foreman run -e b.env pytest").empty() && zone("cd s4 && honcho -e b.env run pytest").empty() && zone("cd s4 && foreman start").empty());
    CHECK(zone("cd s4 && direnv exec . pytest") == "s4/.envrc" && zone("direnv exec s4 pytest") == "s4/.envrc" && zone("cd s4 && direnv allow").empty());

    // Names that a script puts together can lead to anything.
    write("q1/a.sh", ". /proc/self/mem\n. /proc/self/clear_refs\n. /proc/kmsg\n. /sys/kernel/notes\nnode /proc/self/mem\n. /\nmake -f /proc/kmsg\njust -f /proc/kmsg\npytest\n");
    CHECK(zone("sh q1/a.sh").empty());
    CHECK(zone("pytest " + std::string(500, '/')).empty() && zone("behave " + std::string(500, '/')).empty());
    // Nested as deep as no program is, and the reader must not run out of stack.
    for (const std::string deep : {"a=>", "("}) {
        std::string text = "process.env.TZ = ";
        for (int i = 0; i < 20000; ++i) text += deep;
        write("q4/a.test.js", text), by("cd q4 && node --test a.test.js");
    }
    write("q4/a.rb", "x = 1\n" + std::string(20001, '\'')), by("cd q4 && ruby a.rb");
    // One very long line. A regular expression needs a piece of the stack for every character.
    write("q3/conftest.py", "pytest_plugins = [" + std::string(300000, 'x') + "\n"), write("q3/spec/spec_helper.rb", "require '" + std::string(300000, 'x') + "'\nENV['TZ'] = '" + std::string(300000, 'x') + "'\n");
    write("q3/a.bats", "load " + std::string(300000, 'x') + "\n"), write("q3/pytest.ini", "[pytest]\naddopts = " + std::string(300000, 'x') + "\n"), write("q3/a.runsettings", "<EnvironmentVariables>" + std::string(300000, ' ') + "</EnvironmentVariables>");
    write("q3/.npmrc", "node-options=" + std::string(19000, 'x')), write("q3/package.json", R"({"scripts": {"test": "jest"}})"), write("q3/composer.json", "{\"scripts\": {\"test\": \"@putenv TZ=" + std::string(300000, 'x') + "\"}}");
    for (const std::string c : {"pytest", "rspec", "bats a.bats", "dotnet test -s a.runsettings", "npm test", "composer test"}) by("cd q3 && " + c);
    // Values that hold themselves
    write("q2/pyproject.toml", "[tool.taskipy.tasks]\ntest = { cmd = \"{p} pytest\", use_vars = true }\n[tool.taskipy.variables]\np = \"{p}{p}\"\n");
    write("q2/Makefile.toml", "extend = \"Makefile.toml\"\n[env]\nA = \"${A}${A}\"\n[tasks.test]\nextend = \"test\"\ndependencies = [\"test\"]\nrun_task = \"test\"\ncommand = \"${A}\"\n");
    write("q2/build.ninja", "include build.ninja\ninclude build.ninja\nz = $z$z\nrule t\n  command = $command$command x\nbuild a: t a\n");
    write("q2/package.json", R"({"scripts": {"test": "wireit"}, "wireit": {"test": {"dependencies": ["test", "./:test"]}}})");
    write("q2/deno.json", R"({"tasks": {"test": {"command": "deno task test", "dependencies": ["test"]}}})");
    for (const std::string c : {"task test", "cargo make test", "ninja", "npm test", "deno task test"}) CHECK(zone("cd q2 && " + c).empty());

    // The variables that Surefire, Gradle and sbt give the tests
    write("m1/pom.xml", "<environmentVariables><TZ>UTC</TZ></environmentVariables>"), write("m2/build.gradle", "test { environment 'TZ', 'UTC' }"), write("m3/build.sbt", "Test / envVars := Map(\"TZ\" -> \"UTC\")"), write("m4/build.gradle.kts", "environment(\"A\", \"TZ\")");
    CHECK(pinned_by_build(tmp.path() / "m1").zone == "pom.xml" && pinned_by_build(tmp.path() / "m2").zone == "build.gradle" && pinned_by_build(tmp.path() / "m3").zone == "build.sbt" && pinned_by_build(tmp.path() / "m4").zone.empty());
}

// What the countries with a difference have in common. Every trait on the list is taken for the truth once.
static void explanations() {
    std::vector<ZoneFacts> zones;
    for (const auto& c : all_countries()) zones.push_back(zone_facts(c.zone));
    const auto& all = all_countries();
    for (const auto& traits : {language_traits(Language::javascript), language_traits(Language::java), language_traits(Language::python), zone_traits(zones, zone_facts("UTC")), zone_traits(zones, {-300, -300, -240, -300})}) {
        CHECK(traits.size() > 60);
        for (const auto& truth : traits) {
            Search search(traits);
            bool any = false;
            for (size_t c = 0; c < all.size(); ++c)
                if (all[c].tier == Tier::quick) search.saw("a", c, truth.has[c]), any |= truth.has[c];
            if (!any) {
                CHECK(!search.next());  // no failure, nothing to look for
                continue;
            }
            for (int runs = 0; runs < 10; ++runs) {
                const auto c = search.next();
                if (!c) break;
                search.saw("a", *c, truth.has[*c]);
            }
            const auto answer = search.answer("a");
            CHECK(answer.traits.size() == 1 && answer.traits[0]->id == truth.id && answer.traits[0]->where == truth.where);
        }
    }
    // Two tests at once, a country that cannot be tried, and countries without a pattern
    auto place = [&](const std::string& code) { return static_cast<size_t>(std::find_if(all.begin(), all.end(), [&](const auto& c) { return c.code == code; }) - all.begin()); };
    const auto traits = language_traits(Language::javascript);
    auto has = [&](const std::string& id, size_t c) { return std::find_if(traits.begin(), traits.end(), [&](const auto& t) { return t.id == id; })->has[c]; };
    Search search(traits);
    search.saw("letters", place("TR"), true), search.saw("numbers", place("TR"), true), search.saw("odd", place("TR"), true), search.saw("odd", place("FR"), true), search.saw("odd", place("US"), true), search.saw("odd", place("GB"), false);
    int runs = 0;
    for (; runs < 20; ++runs) {
        const auto c = search.next();
        if (!c) break;
        search.leave_out(*c);
        if (runs == 1) continue;
        search.saw("letters", *c, has("turkic_i", *c)), search.saw("numbers", *c, has("decimal_mark_not_dot", *c)), search.saw("odd", *c, *c % 2);
    }
    CHECK(runs < 20);
    CHECK(search.answer("letters").traits.size() == 1 && search.answer("letters").traits[0]->id == "turkic_i" && search.answer("letters").sure());
    CHECK(search.answer("numbers").traits.size() == 1 && search.answer("numbers").traits[0]->id == "decimal_mark_not_dot");
    CHECK(search.answer("odd").traits.empty() && !search.answer("odd").sure() && search.answer("none").traits.empty());

    const ZoneFacts india = zone_facts("Asia/Kolkata"), york = zone_facts("America/New_York");
    CHECK(india.now == 330 && india.in_1970 == 330 && york.january == -300 && york.july == -240 && york.in_1970 == -300);
    CHECK(std::getenv("TZ") == nullptr || std::string(std::getenv("TZ")) != "America/New_York");

    // Where to look
    const TempDir tmp;
    auto write = [&](const std::string& file, const std::string& text) {
        std::filesystem::create_directories((tmp.path() / file).parent_path());
        std::ofstream(tmp.path() / file) << text;
    };
    auto lines = [&](Language l, const std::string& topic, const std::string& said = "") {
        std::string out;
        for (const auto& p : places_for(l, topic, tmp.path(), said)) out += p.file + ":" + std::to_string(p.line) + " ";
        return out;
    };
    write("src/B.java", "import java.util.Locale;\n// s.toLowerCase()\nString a = s.toLowerCase();\nString b = s.toLowerCase(Locale.ROOT);\nlist.map(String::toLowerCase);\nString c = String.format(\"%.1f\", x);\nLocalDate d = LocalDate.now();\n");
    write("src/A.java", "var a = s.toUpperCase();\n"), write("src/test/java/ATest.java", "s.toUpperCase();\n"), write("node_modules/a/x.js", "a.toLocaleString()\n"), write("target/C.java", "s.toUpperCase();\n");
    CHECK(lines(Language::java, "letters") == "src/A.java:1 src/B.java:3 " && lines(Language::java, "letters", "at B.java:3") == "src/B.java:3 src/A.java:1 ");
    CHECK(lines(Language::kotlin, "numbers") == "src/B.java:6 " && lines(Language::java, "zone") == "src/B.java:7 " && lines(Language::javascript, "numbers").empty());
    write("a_test.go", "import \"time\"\nt := time.Now().Day()\nu := time.Now().UTC().Day()\nv := time.Now().Add(time.Hour)\n"), write("m.py", "from datetime import datetime\nx = datetime.now()\nz = datetime.now() - start\ny = datetime.now(tz=timezone.utc)\nprint(f\"{x:n}\")\n");
    CHECK(lines(Language::go, "zone") == "a_test.go:2 " && places_for(Language::go, "zone", tmp.path(), "")[0].test && lines(Language::python, "zone") == "m.py:2 " && lines(Language::python, "numbers") == "m.py:5 ");
    write("c/p.cpp", "#include <cstdlib>\ndouble a = strtod(s, 0);\nprintf(\"%d\", 1);\nprintf(\"%5.2f\", a);\nauto t = localtime(&n);\n"), write("P.cs", "using System;\nvar a = double.Parse(s);\nvar b = double.Parse(s, CultureInfo.InvariantCulture);\nvar c = DateTime.Now;\nvar d = s.ToLower();\n");
    CHECK(lines(Language::cpp, "numbers") == "c/p.cpp:2 c/p.cpp:4 " && lines(Language::cpp, "zone") == "c/p.cpp:5 " && lines(Language::csharp, "numbers") == "P.cs:2 " && lines(Language::csharp, "zone") == "P.cs:4 " && lines(Language::csharp, "letters") == "P.cs:5 ");
    write("p.php", "<?php\n$a = date('Y');\n$b = $x->date('Y');\n$c = new DateTime($s);\nfunction update() {}\n"), write("r.rb", "a = Time.now.year\nb = Time.now.utc.year\nc = Time.now - 3\n"), write("l.lua", "local a = os.date('*t')\n"), write("q.pl", "use POSIX qw(strftime);\nmy @t = localtime;\n");
    CHECK(lines(Language::php, "zone") == "p.php:2 p.php:4 " && lines(Language::ruby, "zone") == "r.rb:1 " && lines(Language::lua, "zone") == "l.lua:1 " && lines(Language::perl, "zone") == "q.pl:2 ");
    CHECK(lines(Language::other, "zone").empty() && lines(Language::ruby, "numbers").empty());

    // The reports
    Explanation e;
    e.part = "language", e.tests = {"a|b"}, e.ids = {"decimal_mark_not_dot"}, e.where = {"the decimal mark is not a dot"}, e.sure = true, e.fails_in = {"FR"}, e.passes_in = {"US"}, e.places = {{"a.js", "x.toLocaleString()", 3, false}};
    Baseline base;
    base.usable = base.named = true;
    CountryReport r;
    r.country = *find_country("FR"), r.outcome = Outcome::differs, r.differences = {{"a|b", "", "language"}};
    CHECK(markdown_report(Language::javascript, base, {r}, {e}).find("**1 test fails** where the decimal mark is not a dot (fails in 1 countries, passes in 1).\n- <code>a&#46;js&#58;3</code>") != std::string::npos);
    const Json json = parse_json(json_report(Options{}, Language::javascript, {}, base, {r}, {}, 1, "3", {e}));
    CHECK(json["explanations"].inside.size() == 1 && json["explanations"].inside[0].second["traits"].inside[0].second.text == "decimal_mark_not_dot" && json["explanations"].inside[0].second["lines"].inside[0].second["line"].text == "3");
    CHECK(parse_json(json_report(Options{}, Language::javascript, {}, base, {r}, {}, 1, "3"))["schema_version"].text == "1");
}

int main() {
    folders_of_paths();
    countries();
    junit();
    consoles();
    reports();
    more_consoles();
    consoles_1_1();
    consoles_1_2();
    consoles_2_1();
    totals();
    counts();
    long_names();
    json();
    text();
    comparing();
    languages();
    processes();
    copies();
    summary();
    dates();
    odd_results();
    hidden_failures();
    hiding_commands();
    several_tools();
    scripts();
    other_files();
    files_loaded_first();
    set_by_the_tool();
    set_by_more_tools();
    toml_and_projects();
    patterns_and_tasks();
    built_lists_and_needs();
    package_graphs();
    functions_of_make();
    loaded_env_files();
    zone_in_tests();
    folders_of_a_command();
    zone_in_functions();
    zone_in_ava();
    arguments_of_the_shell();
    zone_in_objects();
    options_behind_a_script();
    variables_of_the_shell();
    zone_in_maps();
    options_behind_python_tools();
    commands_of_ruby();
    ways_to_start();
    tasks_of_tools();
    tasks_of_task_and_mise();
    commands_of_python();
    commands_of_javascript();
    tasks_of_invoke_and_doit();
    loaded_by_tools();
    explanations();
    std::cout << (failed ? "failed\n" : "ok\n");
    return failed ? 1 : 0;
}
