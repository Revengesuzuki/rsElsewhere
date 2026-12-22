#include <cstdlib>
#include <iostream>
#include <set>

#include "check.hpp"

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
    CHECK(cause_of(true, false) == "language" && cause_of(false, true) == "time zone");
}

static void languages() {
    auto detect = [](std::vector<std::string> c) { return detect_language(c, "/nonexistent"); };
    CHECK(detect({"./mvnw", "test"}) == Language::java);
    CHECK(detect({"sh", "-c", "cd app && npm test"}) == Language::javascript);
    CHECK(detect({".venv/bin/python", "-m", "pytest"}) == Language::python);
    CHECK(detect({"ctest"}) == Language::cpp);
    CHECK(detect({"make", "check"}) == Language::other);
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

int main() {
    countries();
    junit();
    consoles();
    text();
    comparing();
    languages();
    processes();
    std::cout << (failed ? "failed\n" : "ok\n");
    return failed ? 1 : 0;
}
