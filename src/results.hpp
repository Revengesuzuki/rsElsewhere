#pragma once
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace rse {

// What one run of the command told us about its tests.
struct TestResults {
    bool named = false;                           // we recognised a test report
    std::map<std::string, std::string> failures;  // test name -> one line of detail
};

std::string strip_ansi(std::string_view text);

// Drops control characters and cuts long text on a UTF-8 boundary.
std::string one_line(std::string_view text, size_t max_bytes = 200);

// False when the text is not a JUnit report.
bool parse_junit(std::string_view xml, TestResults& into);

// The report dotnet test writes with its trx logger. Same rules.
bool parse_trx(std::string_view xml, TestResults& into);

// True when Go or Gradle printed an old result instead of running the tests.
bool reused_results(std::string_view output);

// Jest, Vitest, node:test, TAP, CTest, GoogleTest, unittest, go test, cargo test,
// PHPUnit, Pest, minitest, test-unit and RSpec.
void parse_console(std::string_view output, TestResults& into);

// Report files under root that the test tool wrote after `since`, plus `extra`.
TestResults collect_results(const std::filesystem::path& root, std::filesystem::file_time_type since,
                            const std::vector<std::filesystem::path>& extra, std::string_view output);

}  // namespace rse
