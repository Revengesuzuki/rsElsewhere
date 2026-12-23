#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sys/stat.h>
#include <set>

#include "check.hpp"
#include "json.hpp"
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
    CHECK(missing_tests(base, run).empty());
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
                     "--- FAIL: TestMinute (0.00s)\nFAIL\tex/b\t0.004s\nFAIL\tex/c [build failed]\nok  \tex/d\t0.1s\n");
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
    CHECK(detect({"make", "check"}) == Language::other);
    CHECK(!container_problem({"docker", "compose", "run", "app"}).empty());
    CHECK(!container_problem({"sh", "-c", "cd app && podman run x"}).empty());
    CHECK(container_problem({"pytest", "tests/docker", "docker"}).empty());
    CHECK(!follows(Language::go, "/nonexistent").language && follows(Language::java, "/nonexistent").language);
    CHECK(!follows(Language::rust, "/nonexistent").zone);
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
    for (int i = 0; i < 30; ++i) r.differences.push_back({std::string(20000, '_'), "", "language"});
    CHECK(markdown_report(Language::python, base, std::vector<CountryReport>(9, r)).size() < 300 * 1024);
}

int main() {
    countries();
    junit();
    consoles();
    reports();
    more_consoles();
    counts();
    long_names();
    json();
    text();
    comparing();
    languages();
    processes();
    copies();
    summary();
    std::cout << (failed ? "failed\n" : "ok\n");
    return failed ? 1 : 0;
}
