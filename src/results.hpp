// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#pragma once
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace rse {

// What one run of the command told us about its tests.
struct TestResults {
    bool named = false;                           // we recognised a test report
    std::map<std::string, std::string> failures;  // full test name -> one line of detail
    long ran = -1;                                // tests that really ran, -1 when the report does not say

    long skipped = -1;                            // for tools that count checks instead of tests
    long failed = -1;                             // the tool's own total, which also counts what we cannot name
    // For prove: a file and how many tests it ran -> the numbers of those that failed.
    std::map<std::string, std::set<std::string>> numbers;

    // One command can start several test tools. How many tests each of them ran and how many failed, if it says so.
    std::map<std::string, long> ran_by, failed_by;
    // What the console names when `failures` comes from report files. Mostly the same tests under other names.
    std::map<std::string, std::string> beside;

    void add_failed(long n) { failed = (failed < 0 ? 0 : failed) + (n > 0 ? n : 0); }
    void add_ran(long n) { ran = (ran < 0 ? 0 : ran) + (n > 0 ? n : 0); }
};

std::string strip_ansi(std::string_view text);

// Drops control characters and cuts long text on a UTF-8 boundary.
std::string one_line(std::string_view text, size_t max_bytes = 200);

// The same without the cut. Names are compared, so two long ones must not become one.
std::string full_name(std::string_view text);

// False when the text is not a JUnit report.
bool parse_junit(std::string_view xml, TestResults& into);

// The report dotnet test writes with its trx logger. Same rules.
bool parse_trx(std::string_view xml, TestResults& into);

// True when Go, Gradle or sbt printed an old result instead of running the tests.
bool reused_results(std::string_view output);

// Jest, Vitest, node:test, TAP, CTest, GoogleTest, unittest, go test, cargo test,
// PHPUnit, Pest, minitest, test-unit, RSpec, XCTest, Swift Testing, dart test,
// testthat, ExUnit, busted, LuaUnit and prove.
void parse_console(std::string_view output, TestResults& into);

// Report files under root that the test tool wrote after `since`, plus `extra`.
TestResults collect_results(const std::filesystem::path& root, std::filesystem::file_time_type since,
                            const std::vector<std::filesystem::path>& extra, std::string_view output);

}  // namespace rse
