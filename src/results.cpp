// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "results.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <regex>
#include <tuple>
#include <utility>

namespace fs = std::filesystem;

namespace rse {
namespace {

bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

// A test can print any number, also one that fits nowhere.
long whole(const char* s) { return std::clamp(std::strtol(s, nullptr, 10), -1000000000L, 1000000000L); }
long whole(const std::string& s) { return whole(s.c_str()); }

std::string_view trim(std::string_view s) {
    while (!s.empty() && space(s.front())) s.remove_prefix(1);
    while (!s.empty() && space(s.back())) s.remove_suffix(1);
    return s;
}

bool starts(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }

void append_utf8(std::string& out, unsigned long cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x110000) {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

std::string decode_entities(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        size_t end = s[i] == '&' ? s.find(';', i) : std::string_view::npos;
        if (end == std::string_view::npos || end - i > 10) {
            out += s[i];
            continue;
        }
        std::string_view name = s.substr(i + 1, end - i - 1);
        if (name == "lt") out += '<';
        else if (name == "gt") out += '>';
        else if (name == "amp") out += '&';
        else if (name == "quot") out += '"';
        else if (name == "apos") out += '\'';
        else if (name.size() > 1 && name[0] == '#') {
            bool hex = name[1] == 'x';
            std::string digits(name.substr(hex ? 2 : 1));
            append_utf8(out, std::strtoul(digits.c_str(), nullptr, hex ? 16 : 10));
        } else {
            out += s.substr(i, end - i + 1);
        }
        i = end;
    }
    return out;
}

struct Tag {
    std::string name;
    std::string_view attributes;
    bool closing = false, empty = false;
    size_t begin = 0, end = 0;
};

// Next element at or after pos. Skips comments, CDATA and declarations.
std::optional<Tag> next_tag(std::string_view xml, size_t pos) {
    while ((pos = xml.find('<', pos)) != std::string_view::npos) {
        std::string_view rest = xml.substr(pos);
        std::string_view stop = starts(rest, "<![CDATA[") ? "]]>" : starts(rest, "<!--") ? "-->"
                              : starts(rest, "<?") || starts(rest, "<!") ? ">" : "";
        if (!stop.empty()) {
            pos = xml.find(stop, pos);
            if (pos == std::string_view::npos) return std::nullopt;
            pos += stop.size();
            continue;
        }
        size_t i = pos + 1;
        for (char quote = 0; i < xml.size() && (quote || xml[i] != '>'); ++i) {
            if (quote) quote = xml[i] == quote ? 0 : quote;
            else if (xml[i] == '"' || xml[i] == '\'') quote = xml[i];
        }
        if (i >= xml.size()) return std::nullopt;

        Tag tag;
        tag.begin = pos;
        tag.end = i + 1;
        std::string_view body = xml.substr(pos + 1, i - pos - 1);
        if (!body.empty() && body.front() == '/') tag.closing = true, body.remove_prefix(1);
        if (!body.empty() && body.back() == '/') tag.empty = true, body.remove_suffix(1);
        size_t cut = std::min(body.find_first_of(" \t\r\n"), body.size());
        tag.name = std::string(body.substr(0, cut));
        tag.attributes = body.substr(cut);
        return tag;
    }
    return std::nullopt;
}

std::string attribute(std::string_view attrs, std::string_view wanted) {
    size_t i = 0;
    while (i < attrs.size()) {
        while (i < attrs.size() && space(attrs[i])) ++i;
        size_t eq = attrs.find('=', i);
        if (eq == std::string_view::npos) break;
        size_t open = attrs.find_first_of("\"'", eq);
        if (open == std::string_view::npos) break;
        size_t close = attrs.find(attrs[open], open + 1);
        if (close == std::string_view::npos) break;
        if (trim(attrs.substr(i, eq - i)) == wanted) return decode_entities(attrs.substr(open + 1, close - open - 1));
        i = close + 1;
    }
    return {};
}

std::string element_text(std::string_view s) {
    s = trim(s);
    if (starts(s, "<![CDATA[")) {
        s.remove_prefix(9);
        return std::string(s.substr(0, s.find("]]>")));
    }
    return decode_entities(s);
}

// "name (1.23ms)" and "name (0 ms)" -> "name". Timings differ on every run.
std::string without_timing(std::string_view s) {
    static const std::regex timing(R"(\s*[\[(]?\d[\d.,]*\s?m?s[\])]?$)");
    return std::regex_replace(std::string(trim(s)), timing, "");
}

std::vector<std::string_view> split_lines(std::string_view s) {
    std::vector<std::string_view> out;
    while (!s.empty()) {
        size_t nl = s.find('\n');
        out.push_back(s.substr(0, nl));
        if (nl == std::string_view::npos) break;
        s.remove_prefix(nl + 1);
    }
    return out;
}

// Jest and Vitest print these a few lines below the test name.
std::string expected_received(const std::vector<std::string_view>& lines, size_t from) {
    std::string out;
    for (size_t i = from; i < lines.size() && i < from + 14; ++i) {
        std::string_view l = trim(lines[i]);
        if (starts(l, "Expected") || starts(l, "Received")) {
            if (!out.empty()) out += "  ";
            out += l;
        }
    }
    return one_line(out);
}

bool read_file(const fs::path& p, std::string& out) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), {});
    return true;
}

void parse_report(std::string_view xml, TestResults& into) {
    if (!parse_junit(xml, into)) parse_trx(xml, into);
}

void read_reports(const fs::path& dir, fs::file_time_type since, TestResults& into) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const auto type = it->path().extension();
        if ((type != ".xml" && type != ".trx") || !it->is_regular_file(ec)) continue;
        auto written = it->last_write_time(ec);
        std::string xml;
        if (!ec && written >= since && read_file(it->path(), xml)) parse_report(xml, into);
    }
}

// The non-empty lines after `from`, up to the first gap.
std::string paragraph(const std::vector<std::string_view>& lines, size_t from) {
    std::string out;
    for (size_t i = from; i < lines.size() && i < from + 12; ++i) {
        const std::string_view l = trim(lines[i]);
        if (l.empty()) break;
        if (starts(l, "--- Expected") || starts(l, "+++ Actual") || starts(l, "@@")) continue;
        if (!out.empty()) out += "  ";
        out += l;
    }
    return one_line(out);
}

std::string json_text(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '\\' || i + 1 == s.size()) {
            out += s[i];
        } else if (s[++i] == 'u' && i + 4 < s.size()) {
            append_utf8(out, std::strtoul(s.substr(i + 1, 4).c_str(), nullptr, 16));
            i += 4;
        } else {
            out += s[i] == 'n' || s[i] == 't' ? ' ' : s[i];
        }
    }
    return out;
}

// "12 passed" and "Tests: 12". Zero when the words are not there.
long number_before(const std::string& line, const std::string& words) {
    const size_t end = line.find(words);
    if (end == std::string::npos) return 0;
    size_t start = end;
    while (start > 0 && line[start - 1] >= '0' && line[start - 1] <= '9') --start;
    return whole(line.c_str() + start);
}

long number_after(const std::string& line, const std::string& words) {
    const size_t at = line.find(words);
    return at == std::string::npos ? 0 : whole(line.c_str() + at + words.size());
}

constexpr const char *kCtest = "CTest", *kJest = "Jest or Vitest", *kNode = "Node.js", *kGtest = "GoogleTest", *kUnittest = "unittest", *kTap = "TAP";

// How many tests ran, for the tools that print it in a line of their own.
long count_ran(const std::vector<std::string_view>& lines, std::map<std::string, long>& by) {
    static const std::regex ctest(R"(^\s*\d+/\d+ Test\s+#\d+: .*$)");
    static const std::regex gtest(R"(^\[==========\] \d+ tests? from .* ran\..*$)");
    static const std::regex gtest_skipped(R"(^\[ (?: SKIPPED|SKIPPED ) \] \d+ tests?.*$)");
    static const std::regex unittest(R"(^Ran \d+ tests? in .*$)");
    static const std::regex unittest_result(R"(^(?:OK|FAILED) \(.*skipped=\d+.*\)$)");
    static const std::regex jest(R"(^\s*Tests:\s.*\d+ total$)");
    static const std::regex vitest(R"(^\s*Tests  .*\(\d+\)$)");
    static const std::regex node(R"(^(?:# |ℹ )(tests|skipped|skip) (\d+)$)");
    static const std::regex tap(R"(^(?:not )?ok\s+\d+\b.*$)");

    struct Count {
        long ran = 0;
        bool seen = false;
        void add(long n) { ran += n, seen = true; }
    } ctests, gtests, unittests, js, nodes, taps;
    std::smatch m;
    for (auto l : lines) {
        std::string line(l);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() > 2000) continue;
        // One look at the start saves eight expressions for most lines.
        const std::string_view t = trim(line);
        if (t.empty() || !(std::isdigit(static_cast<unsigned char>(t[0])) || starts(t, "[") || starts(t, "Ran ") || starts(t, "OK") ||
                           starts(t, "FAILED") || starts(t, "Tests") || starts(t, "# ") || starts(t, "ℹ") || starts(t, "ok ") ||
                           starts(t, "not ok ")))
            continue;
        if (std::regex_match(line, ctest)) {
            const bool skipped = line.find("***Skipped") != std::string::npos ||
                                 line.find("***Not Run") != std::string::npos;
            ctests.add(skipped ? 0 : 1);
        } else if (std::regex_match(line, gtest)) {
            gtests.add(number_after(line, "] "));
        } else if (std::regex_match(line, gtest_skipped)) {
            gtests.add(-number_after(line, "] "));
        } else if (std::regex_match(line, unittest)) {
            unittests.add(number_after(line, "Ran "));
        } else if (std::regex_match(line, unittest_result)) {
            unittests.add(-number_after(line, "skipped="));
        } else if (std::regex_match(line, jest) || std::regex_match(line, vitest)) {
            js.add(number_before(line, " passed") + number_before(line, " failed"));
        } else if (std::regex_match(line, m, node)) {
            const long n = whole(m[2].str());
            nodes.add(m[1] == "tests" ? n : -n);
        } else if (std::regex_match(line, tap)) {
            taps.add(line.find("# SK") == std::string::npos && line.find("# skip") == std::string::npos);
        }
    }
    // ctest shows the output of the programs it runs, so the outermost tool counts.
    const std::pair<const char*, Count> tools[] = {{kCtest, ctests}, {kJest, js}, {kNode, nodes}, {kGtest, gtests}, {kUnittest, unittests}, {kTap, taps}};
    long outermost = -1;
    for (const auto& [tool, c] : tools) {
        if (!c.seen) continue;
        if (outermost < 0) outermost = c.ran;
        by.emplace(tool, c.ran);
        if (ctests.seen) break;  // with --output-on-failure the rest depends on what failed
    }
    return outermost;
}

// The same for failures. Tests that share a name are one entry in the list of names, but not here.
long count_failed(const std::vector<std::string_view>& lines, std::map<std::string, long>& by) {
    static const std::regex ctest(R"(^\d+% tests passed, (\d+) tests? failed out of \d+$)");
    static const std::regex gtest(R"(^\[  (?:FAILED|ERROR )  \] (\d+) (?:tests?|errors?), listed below:$)");
    static const std::regex unittest(R"(^FAILED \(.*\)$)");
    static const std::regex jest(R"(^\s*Tests:?\s.*\b(\d+) failed.*$)");
    static const std::regex node(R"(^(?:# |ℹ )fail\s+(\d+)$)");  // tape has two spaces
    static const std::regex tap(R"(^not ok\s+\d+\b.*$)");
    long total = 0, taps = 0;
    bool seen = false;
    std::smatch m;
    for (auto l : lines) {
        std::string line(l);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() > 2000) continue;
        if (starts(line, "not ok ")) taps += std::regex_match(line, tap) && line.find("# TODO") == std::string::npos && line.find("# SKIP") == std::string::npos;
        if ((line.find("fail") == std::string::npos && line.find("FAILED") == std::string::npos &&
                                   line.find("listed below") == std::string::npos)) continue;
        const char* tool = std::regex_match(line, m, ctest)   ? kCtest
                           : std::regex_match(line, m, gtest) ? kGtest
                           : std::regex_match(line, m, jest)  ? kJest
                           : std::regex_match(line, m, node)  ? kNode
                                                              : nullptr;
        if (tool) by[tool] += whole(m[1].str()), total += whole(m[1].str()), seen = true;
        else if (std::regex_match(line, unittest)) {
            seen = true;
            long bad = 0;
            for (const char* what : {"failures=", "errors=", "unexpected successes="})  // and not "expected failures="
                bad += number_after(line, std::string("(") + what) + number_after(line, std::string(", ") + what);
            by[kUnittest] += bad, total += bad;
        }
    }
    if (taps) by[kTap] = taps;
    if (const auto it = by.find(kCtest); it != by.end()) by = {*it};  // see count_ran()
    return seen ? total : taps ? taps : -1;
}

void parse_go(const std::vector<std::string_view>& lines, TestResults& into) {
    static const std::regex failed(R"(^\s*--- FAIL: (.+) \(\d[\d.]*s\)$)");
    static const std::regex package(R"(^(ok  |FAIL)\t(\S+)(?:\t|\s+\[)(.*)$)");
    static const std::regex message(R"(^\s+\S+\.go:\d+: .+)");
    static const std::regex json(R"-(^\{.*"Action":"(\w+)","Package":"([^"]+)"(?:,"Test":"((?:[^"\\]|\\.)*)")?(?:.*"Output":"((?:[^"\\]|\\.)*)")?.*\}$)-");

    static const std::regex finished(R"(^\s*--- (?:PASS|FAIL): .+ \(\d[\d.]*s\)$)");
    std::map<std::string, std::string> found, pending, said;
    long ran = 0;
    bool counted = false;
    std::string last_message;
    bool ended = false;  // the package got to its end, or the test that stopped it has a name
    std::smatch m;
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string line(lines[i]);
        if (line.size() > 4000) continue;
        if (starts(line, "=== RUN")) counted = true;
        ended |= line == "FAIL" || (starts(line, "panic: ") && line.find(" [recovered") != std::string::npos);
        if (std::regex_match(line, finished)) ++ran;
        if (std::regex_match(line, m, failed)) {
            // -v prints the message before this line, the short form after it.
            std::string detail = i + 1 < lines.size() && std::regex_match(std::string(lines[i + 1]), message)
                                     ? std::string(trim(lines[i + 1])) : last_message;
            pending.emplace(m[1].str(), one_line(detail));
            last_message.clear();
        } else if (std::regex_match(line, message)) {
            last_message = line;
        } else if (starts(line, "=== RUN")) {
            last_message.clear();
        } else if (std::regex_match(line, m, package)) {
            into.named = true;
            const std::string name = m[2].str();
            if (m[1] == "FAIL" && pending.empty()) found.emplace(name, one_line(m[3].str()));
            for (const auto& [test, detail] : pending) found.emplace(name + " " + test, detail);
            // log.Fatal, os.Exit or a panic outside the test. Without -v nothing else tells which tests are missing.
            if (m[1] == "FAIL" && !pending.empty() && !ended) found.emplace(name + " (ended before all tests ran)", "");
            pending.clear();
            ended = false;
        } else if (starts(line, "{\"") && std::regex_match(line, m, json)) {
            into.named = true;
            const std::string key = m[2].str() + (m[3].matched ? " " + json_text(m[3].str()) : "");
            const std::string text = json_text(m[4].str());
            counted = true;
            if (m[3].matched && (m[1] == "pass" || m[1] == "fail")) ++ran;
            if (std::regex_match(text, message)) said[key] = one_line(text);
            if (m[1] == "fail") found.emplace(key, said[key]);
        }
    }
    if (counted) into.add_ran(ran);
    found.merge(pending);
    // A failing subtest fails its parent and its package too. Keep the innermost.
    for (const auto& [name, detail] : found) {
        auto inner = [&](const std::string& prefix) {
            auto it = found.lower_bound(prefix);
            return it != found.end() && starts(it->first, prefix);
        };
        if (!inner(name + "/") && !inner(name + " ")) into.failures.emplace(full_name(name), detail);
    }
}

void parse_rust(const std::vector<std::string_view>& lines, TestResults& into) {
    // A test that ends the whole program leaves its own line without an end: "test a ...      Running tests/b.rs (...)"
    static const std::regex running(R"(^(?:test .* \.\.\. )?\s+Running .*\((?:.*/)?(.+)-[0-9a-f]{16}\)$)");
    static const std::regex block(R"(^---- (.+) stdout ----$)");
    std::string binary;
    std::map<std::string, std::string> details;
    std::vector<std::string> names;
    std::smatch m;
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string line(lines[i]);
        if (line.size() > 2000) continue;
        if (std::regex_match(line, m, running)) {
            binary = m[1].str() + " ";
        } else if (const size_t docs = line.find("   Doc-tests "); docs == 0 || (docs != std::string::npos && starts(line, "test "))) {
            binary = std::string(trim(std::string_view(line).substr(docs)).substr(10)) + " ";
        } else if (std::regex_match(line, m, block)) {
            for (size_t j = i + 1; j < lines.size() && j < i + 40 && !starts(lines[j], "----"); ++j) {
                if (!starts(lines[j], "thread '")) continue;
                std::string text;
                for (size_t k = j + 1; k < lines.size() && !trim(lines[k]).empty() && !starts(lines[k], "note: "); ++k)
                    text += std::string(trim(lines[k])) + "  ";
                details[m[1].str()] = one_line(text);
                break;
            }
        } else if (line == "failures:") {
            // Printed twice: before the messages and before the list of names.
            names.clear();
            for (size_t j = i + 1; j < lines.size() && starts(lines[j], "    "); ++j)
                names.emplace_back(trim(lines[j]));
        } else if (starts(line, "test result: ")) {
            into.named = true;
            into.add_ran(number_before(line, " passed") + number_before(line, " failed"));
            into.add_failed(number_before(line, " failed"));
            // Cargo stops at the first program that fails. With other tests failing, other programs run.
            into.ran_by["Rust, " + std::string(binary.empty() ? "tests" : trim(binary))] += number_before(line, " passed") + number_before(line, " failed");
            if (starts(line, "test result: FAILED"))
                for (const auto& n : names) into.failures.emplace(full_name(binary + n), details[n]);
            names.clear();
            details.clear();
        }
    }
}

void parse_php(const std::vector<std::string_view>& lines, TestResults& into) {
    static const std::regex section(R"(^There (?:was|were) \d+ (.+):$)");
    static const std::regex item(R"(^\d+\) (.+)$)");
    static const std::regex summary(R"(^(OK \(\d+ tests?, .*|Tests: \d+, Assertions: \d+.*|\s*Tests: .*\(\d+ assertions?\))$)");
    bool failing = false;
    std::string group;
    std::smatch m;
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string line(lines[i]);
        if (line.size() > 2000) continue;
        if (std::regex_match(line, m, section)) {
            const std::string what = m[1].str();
            failing = what == "error" || what == "errors" || what == "failure" || what == "failures";
        } else if (failing && std::regex_match(line, m, item)) {
            into.failures.emplace(full_name(m[1].str()), paragraph(lines, i + 1));
        } else if (std::regex_match(line, summary)) {
            into.named = true;
            failing = false;
            into.add_failed(number_before(line, " failed") + number_after(line, "Errors: ") + number_after(line, "Failures: "));
            into.add_ran(line[0] == ' ' ? number_before(line, " passed") + number_before(line, " failed")
                         : starts(line, "OK") ? number_before(line, " test")
                                              : number_after(line, "Tests: ") - number_after(line, "Skipped: ") -
                                                    number_after(line, "Incomplete: "));
        } else if (starts(line, " ✘ ")) {  // --testdox, under a line with the class
            std::string name = group + ": " + std::string(trim(std::string_view(line).substr(5)));
            std::string_view next = i + 2 < lines.size() ? trim(lines[i + 2]) : "";
            if (starts(next, "│")) next.remove_prefix(std::string_view("│").size());
            into.failures.emplace(full_name(name), one_line(next));
        } else if (starts(trim(line), "FAILED  ") && line.find(" > ") != std::string::npos) {  // Pest
            std::string_view name = trim(line).substr(8);
            into.failures.emplace(full_name(name.substr(0, name.find("   "))), paragraph(lines, i + 1));
        }
        if (!line.empty() && line[0] != ' ') group = line;
    }
}

void parse_ruby(const std::vector<std::string_view>& lines, TestResults& into) {
    static const std::regex kind(R"(^\s*(?:\d+\) )?(?:Failure|Error):$)");
    static const std::regex minitest(R"(^(\S+#.+?)(?: \[.*\])?:$)");
    static const std::regex test_unit(R"(^(?:Failure|Error): (\S.*?\(\S+\))(?:: (.*))?$)");
    static const std::regex rspec(R"(^rspec \S+ # (.+)$)");
    static const std::regex rspec_item(R"(^\s+\d+\) (.+)$)");
    static const std::regex summary(R"(^(\d+ runs, \d+ assertions, .*|\d+ tests, \d+ assertions, \d+ failures, .*|\d+ examples?, \d+ failures?.*)$)");
    std::map<std::string, std::string> details;
    std::smatch m;
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string line(lines[i]);
        if (line.size() > 2000) continue;
        if (std::regex_match(line, kind) && i + 1 < lines.size()) {
            const std::string next(lines[i + 1]);
            if (std::regex_match(next, m, minitest))
                into.failures.emplace(full_name(m[1].str()), paragraph(lines, i + 2));
        } else if (std::regex_match(line, m, test_unit)) {
            std::string detail = m[2].str();
            for (size_t j = i + 1; detail.empty() && j < lines.size() && !starts(lines[j], "====="); ++j)
                if (starts(lines[j], "<")) detail = paragraph(lines, j);
            into.failures.emplace(full_name(m[1].str()), one_line(detail));
        } else if (std::regex_match(line, m, rspec)) {
            into.failures.emplace(full_name(m[1].str()), details[full_name(m[1].str())]);
        } else if (std::regex_match(line, m, rspec_item)) {
            std::string text;
            for (size_t j = i + 1; j < lines.size() && j < i + 12 && !starts(trim(lines[j]), "# "); ++j) {
                const std::string_view l = trim(lines[j]);
                if (starts(l, "expected") || starts(l, "got")) text += std::string(l) + "  ";
            }
            if (text.empty() && i + 1 < lines.size()) text = std::string(lines[i + 1]);
            details.emplace(full_name(m[1].str()), one_line(text));
        } else if (std::regex_match(line, summary)) {
            into.named = true;
            const long all = number_before(line, " runs") + number_before(line, " tests") + number_before(line, " example");
            into.add_failed(number_before(line, " failure") + number_before(line, " error"));
            into.add_ran(all - number_before(line, " skips") - number_before(line, " pending") -
                         number_before(line, " omissions"));
        }
    }
}

// The next few lines with something in them, up to one that `ends` the message.
template <typename Ends>
std::string message_after(const std::vector<std::string_view>& lines, size_t from, Ends ends) {
    std::string out;
    for (size_t i = from; i < lines.size() && i < from + 12; ++i) {
        const std::string_view l = trim(lines[i]);
        if (ends(l)) break;
        if (!l.empty()) out += std::string(l) + "  ";
    }
    return one_line(out);
}

void parse_swift(const std::vector<std::string_view>& lines, TestResults& into) {
    static const std::regex finished(R"(^Test Case '(.+)' (passed|failed) \(.*$)");
    static const std::regex error(R"(^.*: error: (.+?) : (.*)$)");
    static const std::regex executed(R"(^\s*Executed \d+ tests?, with .*$)");
    static const std::regex parallel(R"(^\[(\d+)/(\d+)\] Testing \S+/.*$)");  // passing tests print nothing else
    static const std::regex issue(R"(^\S+ Test (.+?) recorded an issue(?: with \d+ arguments? (.*?))? at (\S+?):\d+:\d+: (.*)$)");
    static const std::regex skipped(R"(^\S+ Test .+ skipped(?:: .*|\.)$)");
    static const std::regex total(R"(^\S+ Test run with (\d+) tests?.* (?:passed|failed) after .*$)");
    static const std::regex started(R"(^Test Case '(.+)' started at .*$)");
    static const std::regex crashed(R"(^error: Exited with unexpected signal code \d+$)");
    static const std::regex process_crashed(R"(^error: Process '.* (?:[^ ]+\.)?([^ ./]+)/([^ ]+)' exited with unexpected signal code \d+$)");
    static const std::regex modern_failed(R"(^\S+ Test (?!run with ).+ failed after .*$)");
    std::map<std::string, std::string> details;
    std::string running;
    long cases = 0, listed = 0, modern = 0;
    std::smatch m;
    for (auto l : lines) {
        const std::string line(l);
        if (line.size() > 2000) continue;
        if (std::regex_match(line, m, started)) {
            running = m[1].str();
        } else if (std::regex_match(line, crashed) && !running.empty()) {
            into.named = true;
            into.add_failed(1);
            into.failures.emplace(full_name(running), "crashed");
        } else if (std::regex_match(line, m, process_crashed)) {
            into.named = true;
            into.add_failed(1);
            into.failures.emplace(full_name(m[1].str() + "." + m[2].str()), "crashed");
        } else if (std::regex_match(line, m, finished)) {
            running.clear();
            ++cases;
            if (m[2] == "failed") into.add_failed(1), into.failures.emplace(full_name(m[1].str()), details[m[1].str()]);
        } else if (std::regex_match(line, m, error)) {
            details.emplace(m[1].str(), one_line(m[2].str()));
        } else if (std::regex_match(line, executed)) {
            into.named = true;
        } else if (std::regex_match(line, m, parallel)) {
            into.named = true;
            if (m[1] == m[2]) listed += whole(m[2].str());
        } else if (std::regex_match(line, m, issue)) {
            // Different suites often have tests of the same name.
            std::string name = m[3].str() + ": " + m[1].str();
            if (m[2].matched) name += " with " + m[2].str();
            into.failures.emplace(full_name(name), one_line(m[4].str()));
        } else if (std::regex_match(line, modern_failed)) {
            into.add_failed(1);
        } else if (std::regex_match(line, skipped)) {
            --modern;
        } else if (std::regex_match(line, m, total)) {
            into.named = true;
            modern += whole(m[1].str());
        }
    }
    if (into.named) into.add_ran((listed ? listed : cases) + std::max(modern, 0L)), into.add_failed(0);
}

// The same for flutter test.
void parse_dart(const std::vector<std::string_view>& lines, TestResults& into) {
    static const std::regex failed(R"(^(?:\d+:\d\d )?\+\d+(?: ~\d+)?(?: -\d+)?: (.+) \[E\]$)");
    static const std::regex done(R"(^(?:\d+:\d\d )?\+(\d+)(?: ~\d+)?(?: -(\d+))?: (?:All (?:other )?tests passed!|Some tests failed\.)$)");
    static const std::regex melos(R"(^\[([\w.-]+)\]: (.*)$)");
    static const std::regex github(R"(^(?:::error::|🎉 )(\d+) tests? passed(?:, (\d+) failed)?.*\.$)");
    std::smatch m;
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string line(trim(lines[i]));
        if (const size_t cr = line.rfind('\r'); cr != std::string::npos) line.erase(0, cr + 1);  // redrawn line
        if (line.size() > 2000) continue;
        std::string package;  // melos writes "[name]: " before every line
        if (std::regex_match(line, m, melos)) package = m[1].str() + ": ", line = std::string(m[2].str());
        constexpr std::string_view group = "::group::❌ ", end = " (failed)";
        if (std::regex_match(line, m, failed)) {
            into.failures.emplace(full_name(package + m[1].str()), paragraph(lines, i + 1));
        } else if (starts(line, group) && line.size() > group.size() + end.size()) {
            into.failures.emplace(full_name(line.substr(group.size(), line.size() - group.size() - end.size())),
                                  paragraph(lines, i + 1));
        } else if (std::regex_match(line, m, done) || std::regex_match(line, m, github)) {
            into.named = true;
            const long bad = m[2].matched ? whole(m[2].str()) : 0;
            into.add_ran(whole(m[1].str()) + bad);
            into.add_failed(bad);
        }
    }
}

// testthat counts expectations and not tests, so only the skipped ones can be compared.
void parse_r(const std::vector<std::string_view>& lines, TestResults& into) {
    static const std::regex item(R"(^(?:── )?(?:\d+\. )?(?:Failure|Error) \('?([^':]+)(?::\d+)*'?\): (.*?)(?: (?:─)+)?$)");
    static const std::regex summary(R"(^\[ FAIL (\d+) \| WARN \d+ \| SKIP (\d+) \| PASS \d+ \]$)");
    static const std::regex tinytest(R"(^-+ FAILED\[.*\]: (\S+)<(\d+)--\d+>$)");
    static const std::regex tinytest_summary(R"(^(?:(?:All ok,|Showing \d+ out of) (\d+) results?|Error: \d+ out of \d+ \w+ failed).*$)");
    static const std::regex runit(R"(^(?:FAILURE|ERROR) in ([^\s:]+): (.*)$)");
    static const std::regex runit_summary(R"(^.* - (\d+) test functions?, \d+ errors?, \d+ failures?$)");
    static const std::regex check_failed(R"(^\* checking (.+) \.\.\. ERROR$)");
    static const std::regex check_file(R"(^Running the tests in ‘(.+)’ failed\.?$)");
    static const std::regex check_output(R"(^Output of ‘(.+)’:$)");  // from collect_results()
    std::vector<std::string> checks;  // what R CMD check itself says
    std::string file;                 // whose output this is
    std::set<std::string> explained;  // files with a failure that has a name
    std::string last;
    std::smatch m;
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string line(trim(lines[i]));
        if (line.size() > 2000) continue;
        if (std::regex_match(line, m, item)) {
            into.failures.emplace(full_name(m[1].str() + ": " + m[2].str()), message_after(lines, i + 1, [](std::string_view l) {
                return starts(l, "──") || starts(l, "══") || starts(l, "[ FAIL") || starts(l, "Failure (") || starts(l, "Error (");
            }));
        } else if (std::regex_match(line, m, summary)) {
            into.named = true;
            if (line == last) continue;  // some reporters print it twice
            last = line;
            into.add_failed(whole(m[1].str()));
            into.skipped = std::max(into.skipped, 0L) + whole(m[2].str());
        } else if (starts(line, "══ DONE ═") || starts(line, "══ Failed ═") || line == "* DONE" ||
                   starts(line, "Maximum number of failures exceeded")) {
            into.named = true;
        } else if (std::regex_match(line, m, tinytest)) {
            into.named = true;
            into.add_failed(1);
            explained.insert(file);
            into.failures.emplace(full_name(m[1].str() + " line " + m[2].str()), message_after(lines, i + 1, [](std::string_view l) {
                return l.empty() || starts(l, "----- FAILED[") || (l.find(" out of ") != l.npos && l.find(" tests failed") != l.npos);
            }));
        } else if (std::regex_match(line, m, tinytest_summary)) {
            into.named = true;
            if (m[1].matched) into.add_ran(whole(m[1].str()));
        } else if (std::regex_match(line, m, runit)) {
            into.failures.emplace(full_name(m[1].str()), one_line(m[2].str()));
        } else if (std::regex_match(line, m, runit_summary)) {
            into.named = true;
            into.add_ran(whole(m[1].str()));  // without deactivated ones
        } else if (std::regex_match(line, m, check_failed) || std::regex_match(line, m, check_file)) {
            checks.push_back(file = m[1].str());
        } else if (std::regex_match(line, m, check_output)) {
            file = m[1].str();
        }
    }
    for (const auto& what : checks)
        if (what != "tests" && !explained.count(what) && (into.failures.empty() || what.find("testthat") == std::string::npos))
            into.failures.emplace(full_name("R CMD check: " + what), "");
}

void parse_elixir(const std::vector<std::string_view>& lines, TestResults& into) {
    static const std::regex item(R"(^\s+\d+\) (\S+ .+) \((\S+)\)$)");
    static const std::regex started(R"(^\s+\d+\) (?:test|property|doctest) .*$)");
    static const std::regex place(R"(^\s+\S+\.exs?:\d+$)");
    static const std::regex setup(R"(^\s+\d+\) (\S+): failure on setup_all callback.*$)");
    static const std::regex summary(R"(^(?:\d+ (?:tests?|doctests?|property|properties), )+\d+ failures?(?:, \d+ (?:skipped|excluded|invalid))*$)");
    static const std::regex number(R"((\d+) (\w+))");
    static const std::regex result(R"(^Result: (?:(\d+)/)?(\d+) (?:passed|tests)\b.*$)");  // since 1.20
    std::smatch m;
    const auto message = [&](size_t from) {
        return message_after(lines, from, [](std::string_view l) {
            return starts(l, "stacktrace:") || (l.size() > 2 && std::isdigit(static_cast<unsigned char>(l[0])) && l.find(") ") < 5);
        });
    };
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string line(lines[i]);
        if (line.size() > 2000) continue;
        if (std::regex_match(line, started) && !std::regex_match(line, setup))  // a name can have line breaks
            for (size_t more = 0; more < 4 && !std::regex_match(line, item) && i + 1 < lines.size(); ++more)
                line += " " + std::string(trim(lines[++i]));
        if (std::regex_match(line, m, item) && i + 1 < lines.size() && std::regex_match(std::string(lines[i + 1]), place)) {
            into.failures.emplace(full_name(m[2].str() + " " + m[1].str()), message(i + 2));
        } else if (std::regex_match(line, m, setup)) {
            into.failures.emplace(full_name(m[1].str() + " setup_all"), message(i + 1));
        } else if (std::regex_match(line, summary)) {
            into.named = true;
            long ran = 0;
            for (std::sregex_iterator it(line.begin(), line.end(), number), end; it != end; ++it) {
                const long n = whole((*it)[1].str());
                const std::string what = (*it)[2].str();
                if (what == "skipped" || what == "excluded" || what == "invalid") ran -= n;
                else if (what == "failure" || what == "failures") into.add_failed(n);
                else ran += n;
            }
            into.add_ran(ran);
        } else if (std::regex_match(line, m, result)) {
            into.named = true;
            const long all = whole(m[2].str());
            into.add_ran(all);
            into.add_failed(m[1].matched ? all - whole(m[1].str()) : 0);
        }
    }
}

void parse_lua(const std::vector<std::string_view>& lines, TestResults& into) {
    static const std::regex busted(R"(^(?:Failure|Error) (?:->|→) (.+) @ \d+$)");
    static const std::regex busted_summary(R"(^(\d+) success(?:es)? / (\d+) failures? / (\d+) errors? / \d+ pending.*$)");
    static const std::regex luaunit(R"(^\d+\) (.+)$)");
    static const std::regex luaunit_summary(R"(^Ran (\d+) tests? in .+, \d+ success.*$)");
    bool failing = false;
    std::smatch m;
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string line(lines[i]);
        if (line.size() > 2000) continue;
        if (std::regex_match(line, m, busted) && i + 1 < lines.size()) {
            into.failures.emplace(full_name(m[1].str() + ": " + std::string(lines[i + 1])), paragraph(lines, i + 2));
        } else if (std::regex_match(line, m, busted_summary)) {
            into.named = true;
            const long bad = whole(m[2].str()) + whole(m[3].str());
            into.add_ran(whole(m[1].str()) + bad);
            into.add_failed(bad);
        } else if (line == "Tests with errors:" || line == "Failed tests:") {
            failing = true;
        } else if (std::regex_match(line, m, luaunit_summary)) {
            into.named = true;
            failing = false;
            into.add_ran(whole(m[1].str()));
            into.add_failed(number_before(line, " failure") + number_before(line, " error"));
        } else if (failing && std::regex_match(line, m, luaunit)) {
            into.failures.emplace(full_name(m[1].str()),
                                  message_after(lines, i + 1, [](std::string_view l) { return starts(l, "stack traceback"); }));
        }
    }
}

// prove hides the TAP, but the tests explain their failures on stderr.
void parse_perl(const std::vector<std::string_view>& lines, TestResults& into) {
    static const std::regex failed(R"(^( *)#\s+Failed test (?:'(.*)'|at (.+) line (\d+)\.)$)");
    static const std::regex begun(R"(^ *#\s+Failed test '.*$)");
    static const std::regex place(R"(^ *#\s+at (.+) line \d+\.$)");
    static const std::regex file(R"(^(\S.*?)\s+\(Wstat: (\d+).*\bTests: (\d+) Failed: (\d+)\)$)");
    static const std::regex numbers(R"(^  Failed tests?:\s+(.+)$)");
    static const std::regex summary(R"(^Files=\d+, Tests=(\d+), .*$)");
    static const std::regex skipped(R"(^ok \d+ .*# skip.*$)", std::regex::icase);
    struct File {
        std::string name, status, tests, numbers;
        long failed = 0;
        bool parse_errors = false;
    };
    std::vector<File> files;
    std::map<std::string, size_t> depth;  // per file, because prove -j mixes them
    long not_run = 0, named = 0, total = 0;
    std::smatch m;
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string line(lines[i]);
        if (line.size() > 2000) continue;
        size_t next = i + 1;
        if (std::regex_match(line, begun) && line.back() != '\'')  // a name can have line breaks
            for (size_t more = 0; more < 4 && next < lines.size() && line.back() != '\''; ++more) {
                std::string_view l = trim(lines[next++]);
                if (starts(l, "#")) l.remove_prefix(1);
                line += " " + std::string(trim(l));
            }
        if (std::regex_match(line, m, failed)) {
            std::string name = m[2].str(), where = m[3].str();
            if (!m[2].matched) name = "line " + m[4].str();
            std::smatch at;
            if (m[2].matched && next < lines.size()) {
                const std::string below(lines[next]);
                if (std::regex_match(below, at, place)) where = at[1].str(), ++next;
            }
            const size_t indent = static_cast<size_t>(m[1].length());
            const bool parent = indent < depth[where];  // fails because of the subtest above it
            depth[where] = indent;
            named += indent == 0;
            if (parent) continue;
            std::string detail;
            for (; next < lines.size() && next < i + 12; ++next) {
                const std::string_view l = trim(lines[next]);
                if (starts(l, "Wide character in ")) continue;
                if (!starts(l, "#") || l.find("Failed test") != l.npos || l.find("Looks like") != l.npos) break;
                detail += std::string(trim(l.substr(1))) + "  ";
            }
            into.failures.emplace(full_name(where + ": " + name), one_line(detail));
        } else if (std::regex_match(line, m, file)) {
            files.push_back({m[1].str(), m[2].str(), m[3].str(), "", whole(m[4].str())});
            total += files.back().failed;
        } else if (!files.empty() && std::regex_match(line, m, numbers)) {
            files.back().numbers = m[1].str();
            into.numbers[files.back().name + " " + files.back().tests].insert(m[1].str());
        } else if (!files.empty() && starts(line, "  Parse errors: ")) {
            files.back().parse_errors = true;
        } else if (std::regex_match(line, skipped)) {
            ++not_run;
        } else if (std::regex_match(line, m, summary)) {
            into.named = true;
            into.add_ran(whole(m[1].str()) - not_run);
            not_run = 0;
        }
    }
    long broken = 0;
    // Some failures print nothing, and with -m nobody does. Then the report at the end has their numbers.
    for (const auto& f : files) {
        // A file can die or miss its plan besides the tests that failed. After failures alone the exit
        // status is their number, or 1 without Test::More. A file with neither is listed for a TODO test that passed.
        const long status = whole(f.status);
        const bool died = f.failed == 0 ? status != 0 : status != 0 && status != 256 && status != 256 * std::min(f.failed, 255L);
        if (died || f.parse_errors) {
            ++broken;
            into.failures.emplace(full_name(f.name), f.status == "0" ? "bad plan" : "died with wait status " + f.status);
        }
        if (f.failed == 0 || named >= total) continue;
        const auto known = into.failures.lower_bound(f.name + ": ");
        if (known == into.failures.end() || !starts(known->first, f.name + ": "))
            into.failures.emplace(full_name(f.name + ": test " + f.numbers), "");
    }
    if (into.named) into.add_failed(total + broken);
}

// Tasks of a monorepo that make something for the tests.
constexpr const char* kNoTests[] = {"build", "compile", "generate", "codegen", "lint", "type", "install", "prepare"};

// The names come from the XML that sbt writes. Without it, this at least tells whether anything ran.
void parse_sbt(const std::vector<std::string_view>& lines, TestResults& into) {
    static const std::regex total(R"(^\[(?:info|error)\] (?:Passed|Failed|Error): Total \d+, Failed (\d+), Errors (\d+), Passed (\d+).*$)");
    static const std::regex scalatest(R"(^(?:\[info\] )?Tests: succeeded (\d+), failed (\d+), canceled .*$)");
    static const std::regex utest(R"(^(?:\[info\] )?Tests: \d+, Passed: (\d+), Failed: (\d+)$)");
    static const std::regex zio(R"(^(?:\[info\] )?(\d+) tests passed\. (\d+) tests failed\. \d+ tests ignored\.$)");
    static const std::regex suite(R"(^\[error\] \t([\w.$-]+)$)");
    bool listing = false;
    std::smatch m;
    for (auto l : lines) {
        const std::string line(trim(l));
        if (line.size() > 2000) continue;
        if (listing && std::regex_match(line, m, suite)) {
            into.failures.emplace(full_name(m[1].str()), "");
            continue;
        }
        listing = line == "[error] Failed tests:" || line == "[error] Error during tests:";
        into.named |= listing;
        if (std::regex_match(line, m, scalatest) || std::regex_match(line, m, utest) || std::regex_match(line, m, zio)) {
            into.named = true;
            into.add_ran(whole(m[1].str()) + whole(m[2].str()));
            into.add_failed(whole(m[2].str()));
        }
        if (!std::regex_match(line, m, total)) continue;
        into.named = true;
        const long bad = whole(m[1].str()) + whole(m[2].str());
        into.add_ran(bad + whole(m[3].str()));  // the total can have skipped ones in it
        into.add_failed(bad);
    }
}

// "sh -c 'pytest a; pytest b'" and tox start pytest several times, and each run writes over the report of the one before.
void add_pytest_totals(std::string_view output, TestResults& into) {
    static const std::regex last(R"(^(?:=+ )?(\d+ [a-z]+(?:, \d+ [a-z]+)*) in \d[\d.]*s(?: \([\d:]+\))?(?: =+)?$)");
    static const std::regex part(R"((\d+) ([a-z]+))");
    const std::string text = strip_ansi(output);
    long runs = 0, ran = 0, failed = 0;
    std::smatch m;
    for (auto l : split_lines(text)) {
        const std::string line(trim(l));
        if (line.size() > 500 || line.find(" in ") == std::string::npos || !std::regex_match(line, m, last)) continue;
        ++runs;
        const std::string counts = m[1].str();
        for (std::sregex_iterator it(counts.begin(), counts.end(), part), end; it != end; ++it) {
            const std::string what = (*it)[2].str();
            const bool bad = what == "failed" || what == "error" || what == "errors";
            if (bad) failed += whole((*it)[1].str());
            if (bad || what == "passed" || what == "xpassed") ran += whole((*it)[1].str());
        }
    }
    if (runs < 2) return;
    into.ran = std::max(into.ran, ran);
    into.failed = std::max(into.failed, failed);
}

// Turborepo, Nx and Wireit print the old output of a task again when no file changed. They do not look at the language or the time zone.
bool reused_task(const std::vector<std::string_view>& lines) {
    static const std::regex turbo(R"(^(?:(\S+): )?cache hit, .*$)");
    static const std::regex nx(R"(^.*\bnx run (\S+)\s+\[(?:existing outputs match the cache.*|local cache|remote cache)\]$)");
    static const std::regex total(R"(^(?:Cached:\s+[1-9]\d* cached, \d+ total|Cache:\s+[1-9]\d*/\d+ hit .*|Nx read the output from the cache instead of .*|.*\bRan 0 scripts and skipped [1-9]\d* in .*)$)");
    bool named = false, counted = false;
    std::string group;  // on GitHub the name of the task stands in a line of its own
    std::smatch m;
    for (auto l : lines) {
        const std::string line(trim(l));
        if (line.size() > 2000) continue;
        if (starts(line, "::group::")) group = line.substr(9);
        if (line.find("ache") == std::string::npos && line.find("Ran 0 scripts") == std::string::npos) continue;
        counted |= std::regex_match(line, total);
        if (!std::regex_match(line, m, turbo) && !std::regex_match(line, m, nx)) continue;
        const std::string name = m[1].matched ? m[1].str() : group;
        const std::string task = name.substr(name.find(':') + 1);  // behind the package
        named = true;
        // What the tests need may come from the cache, the tests may not.
        const bool other = std::any_of(std::begin(kNoTests), std::end(kNoTests), [&](const char* w) { return task.find(w) != std::string::npos; });
        if (!other || name.find("test") == 0 || task.find("test") != std::string::npos) return true;
    }
    return counted && !named;
}

// ScalaTest reports tests it cancelled as if they had run, except on the console.
long scalatest_cancelled(std::string_view output) {
    static const std::regex counts(R"(^(?:\[info\] )?Tests: succeeded \d+, failed \d+, canceled (\d+), .*$)");
    const std::string text = strip_ansi(output);
    long all = 0;
    std::smatch m;
    for (auto l : split_lines(text)) {
        const std::string line(trim(l));
        if (line.size() < 2000 && std::regex_match(line, m, counts)) all += whole(m[1].str());
    }
    return all;
}

}  // namespace

std::string strip_ansi(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '\x1b') {
            out += s[i];
        } else if (i + 1 < s.size() && s[i + 1] == '[') {
            i += 2;
            while (i < s.size() && !(s[i] >= '@' && s[i] <= '~')) ++i;
        }
    }
    return out;
}

std::string one_line(std::string_view s, size_t max_bytes) {
    std::string out;
    for (char c : strip_ansi(s)) {
        auto u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7F) c = ' ';
        if (c == ' ' && (out.empty() || out.back() == ' ')) continue;
        out += c;
    }
    if (out.size() > max_bytes) {
        size_t cut = max_bytes;
        while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) --cut;
        out.resize(cut);
        out += "...";
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

// XML cannot hold the escape character, so only the rest of a color code is left: "[7m".
static std::string without_color(const std::string& text) {
    static const std::regex color(R"(\[\d{1,2}(?:;\d{1,2})*m)");
    return std::regex_replace(text, color, "");
}

std::string full_name(std::string_view text) { return one_line(text, std::string::npos); }

bool parse_junit(std::string_view xml, TestResults& into) {
    bool is_report = false, in_case = false;
    long ran = 0, failed = 0;
    std::string test;
    for (size_t pos = 0; auto tag = next_tag(xml, pos);) {
        pos = tag->end;
        if (tag->name == "testsuite" || tag->name == "testsuites") {
            if (!tag->closing) is_report = true;
        } else if (tag->name == "testcase" && is_report) {
            if (!tag->closing) ++ran;
            in_case = !tag->closing && !tag->empty;
            if (in_case) {
                std::string cls = attribute(tag->attributes, "classname");
                std::string name = attribute(tag->attributes, "name");
                // sbt writes these for a suite that broke outside its tests.
                if (name.find("sbt.testing.SuiteSelector") != std::string::npos || (name.empty() && !cls.empty()))
                    name = "(the suite itself)", --ran;
                test = full_name(cls.empty() ? name : cls + "." + name);
            }
        } else if (in_case && !tag->closing && tag->name == "skipped") {
            --ran;
        } else if (is_report && !tag->closing && (tag->name == "failure" || tag->name == "error")) {
            std::string detail = attribute(tag->attributes, "message");
            if (detail.empty() && !tag->empty)
                detail = element_text(xml.substr(pos, xml.find("</" + tag->name, pos) - pos));
            detail = without_color(detail);
            constexpr std::string_view wrapper = "sbt.internal.worker1.PersistedException: ";  // sbt 2
            if (starts(detail, wrapper)) detail.erase(0, wrapper.size());
            // Outside a test it is a file that could not be loaded.
            if (in_case) into.failures.emplace(test, one_line(detail));
            else into.failures.emplace(full_name("(outside any test) " + one_line(detail)), "");
            ++failed;
        }
    }
    into.named |= is_report;
    if (is_report) into.add_ran(ran), into.add_failed(failed);
    return is_report;
}

bool parse_trx(std::string_view xml, TestResults& into) {
    struct Failure { std::string id, name, detail; };
    std::vector<Failure> failed;
    std::map<std::string, std::string> classes;  // test id -> class
    bool is_report = false, in_failed = false;
    long ran = 0;
    std::string defining;
    for (size_t pos = 0; auto tag = next_tag(xml, pos);) {
        pos = tag->end;
        if (tag->closing) {
            if (tag->name == "UnitTestResult") in_failed = false;
        } else if (tag->name == "TestRun") {
            is_report = true;
        } else if (tag->name == "UnitTestResult") {
            const std::string outcome = attribute(tag->attributes, "outcome");
            if (outcome != "NotExecuted") ++ran;
            const bool bad = outcome == "Failed" || outcome == "Error" || outcome == "Timeout" || outcome == "Aborted";
            if (bad) failed.push_back({attribute(tag->attributes, "testId"), attribute(tag->attributes, "testName"), {}});
            in_failed = bad && !tag->empty;
        } else if (tag->name == "Message" && in_failed && failed.back().detail.empty() && !tag->empty) {
            failed.back().detail = one_line(element_text(xml.substr(pos, xml.find("</Message", pos) - pos)));
        } else if (tag->name == "UnitTest") {
            defining = attribute(tag->attributes, "id");
        } else if (tag->name == "TestMethod") {
            classes.emplace(defining, attribute(tag->attributes, "className"));
        }
    }
    if (!is_report) return false;
    into.named = true;
    into.add_ran(ran);
    into.add_failed(static_cast<long>(failed.size()));
    for (const auto& f : failed) {
        // NUnit and MSTest give the bare method name.
        const std::string cls = classes[f.id];
        const bool full = cls.empty() || f.name.rfind(cls, 0) == 0;
        into.failures.emplace(full_name(full ? f.name : cls + "." + f.name), f.detail);
    }
    return true;
}

bool reused_results(std::string_view output) {
    static const std::regex gradle(R"(^> Task (?:\S*:)?(\w+) (?:UP-TO-DATE|FROM-CACHE)$)");
    static const std::regex sbt(R"(^\[info\] passed: total \d+, .*\bcached [1-9]\d*$)");
    static const std::regex gotestsum(R"(^(?:✓|PASS)\s+\S+ \(cached\)(?: .*)?$)");
    const std::string text = strip_ansi(output);
    const auto lines = split_lines(text);
    if (reused_task(lines)) return true;
    std::smatch m;
    for (auto l : lines) {
        const std::string line(trim(l));
        if (line.size() > 4000) continue;
        if (line.find(" (cached)") != std::string::npos && std::regex_match(line, gotestsum)) return true;
        if (line.find("ok  \t") != std::string::npos && line.find("\t(cached)") != std::string::npos) return true;
        if (line.find("ok  \\t") != std::string::npos && line.find("\\t(cached)") != std::string::npos) return true;
        if (std::regex_match(line, sbt)) return true;
        // "test" and "integrationTest", but not "compileTestJava" or "processTestResources".
        if (starts(line, "> Task ") && std::regex_match(line, m, gradle)) {
            const std::string task = m[1].str();
            if (task == "test" || (task.size() > 4 && task.substr(task.size() - 4) == "Test")) return true;
        }
    }
    return false;
}

void parse_console(std::string_view raw, TestResults& into) {
    const std::string text = strip_ansi(raw);
    const auto lines = split_lines(text);
    static const std::regex tap(R"(^\s*(not )?ok \d+(?: - (.*))?$)");
    static const std::regex tap_no_dash(R"(^(not )?ok\s+\d+\s+([^-\s].*)$)");  // LuaUnit, testthat
    static const std::regex tap_plan(R"(^1\.\.\d+\s*$)");
    const bool planned = std::any_of(lines.begin(), lines.end(), [&](std::string_view l) {
        return l.size() < 20 && std::regex_match(l.begin(), l.end(), tap_plan);
    });
    static const std::regex ctest_failed(R"(^\s*\d+ - (.+) \((Failed|Timeout|SEGFAULT|Child aborted|Subprocess aborted|Not Run|ILLEGAL|Numerical|OTHER_FAULT|Subprocess killed)\).*$)");
    static const std::regex unittest(R"(^(?:FAIL|ERROR|UNEXPECTED SUCCESS): (\S+ \(.+\))$)");
    static const std::regex unittest_ran(R"(^Ran \d+ tests? in .*$)");
    // "FAIL test/a.test.ts (5.1 s)", with the name of the project first if there are several.
    static const std::regex jest_file(R"(^(PASS|FAIL) (?:\S+ )?(\S+\.\S+)(?: \(.*\))?$)");
    std::vector<std::string> tap_names;
    size_t gtest_from = 0;
    // What the test printed since it started. The list at the end has no message.
    const auto gtest_message = [&](size_t end) {
        std::string out;
        for (size_t j = std::exchange(gtest_from, 0); j > 0 && j < end; ++j) out += std::string(trim(lines[j])) + "  ";
        return one_line(out);
    };
    static const std::regex vitest_errors(R"(^Errors  \d+ errors?$)");
    bool ctest_list = false, jest_named = false, jest_repeats = false, vitest_end = false, gtest_global = false;
    std::map<std::string, int> tap_seen;  // how often each name comes up, passed or not
    std::vector<std::pair<std::string, std::string>> tap_failed;  // name and number
    const auto tap_line = [&](const std::string& line, const std::string& name) {
        ++tap_seen[name];
        const size_t digit = line.find_first_of("0123456789");
        const std::string number = line.substr(digit, line.find_first_not_of("0123456789", digit) - digit);
        if (line[0] == 'n' && name.find("# TODO") == std::string::npos && name.find("# SKIP") == std::string::npos) tap_failed.emplace_back(name, number);
        return number;
    };
    std::string jest_failing;
    std::smatch m;
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string line(lines[i]);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() > 2000) continue;
        const std::string_view t = trim(line);
        auto fail = [&](std::string_view name, std::string detail = {}) {
            into.named = true;
            std::string clean = full_name(without_timing(name));
            if (!clean.empty()) into.failures.emplace(clean, std::move(detail));
        };

        if (starts(line, "The following tests FAILED:")) {
            ctest_list = true;
        } else if (ctest_list && std::regex_match(line, m, ctest_failed)) {
            fail(m[1].str(), m[2].str());
        } else if (t.find("% tests passed") != std::string_view::npos) {
            into.named = true;
        } else if (starts(t, "[ RUN      ] ")) {
            gtest_from = i + 1;
        } else if (starts(t, "[----------] ") || starts(t, "[==========] ")) {
            into.named |= starts(t, "[=");
            gtest_global = t.find("Global test environment") != std::string_view::npos;
        } else if (gtest_global && t.size() > 9 && t.substr(t.size() - 9) == ": Failure") {
            fail("(the global test environment)", paragraph(lines, i + 1));
        } else if (starts(t, "[  FAILED  ] ") || starts(t, "[  ERROR   ] ")) {  // busted has both
            const std::string_view name = t.substr(13);
            if (name.find('.') != std::string_view::npos && name.find(", listed below") == std::string_view::npos)
                fail(name.substr(0, name.find(", where ")), gtest_message(i));
            else if (name.find(": SetUpTestSuite or TearDownTestSuite") != std::string_view::npos)
                fail(name);
        } else if (starts(t, "[==========]") || starts(t, "Test Suites: ") || starts(t, "Test Files  ")) {
            into.named = true;
            vitest_end |= starts(t, "Test Files  ");
        } else if (vitest_end && starts(t, "Errors  ") && std::regex_match(std::string(t), vitest_errors)) {
            fail("(errors outside any test)", std::string(t));
        } else if ((starts(line, "PASS ") || starts(line, "FAIL ")) && std::regex_match(line, m, jest_file)) {
            jest_failing = m[1] == "FAIL" ? m[2].str() + " › " : "";
        } else if (t == "Summary of all failing tests" && jest_named) {
            jest_repeats = true;  // with paths that can start at another folder
        } else if (starts(t, "● ") && t != "● Console" && !jest_repeats && (!jest_failing.empty() || t.find(" › ") != std::string_view::npos)) {
            // Different files often have tests of the same name.
            jest_named = true;
            fail(jest_failing + std::string(t.substr(std::string_view("● ").size())), expected_received(lines, i + 1));
        } else if (starts(t, "FAIL  ") && t.find(" > ") != std::string_view::npos) {
            fail(t.substr(6), expected_received(lines, i + 1));
        } else if (starts(t, "FAIL  ") && t.back() == ']' && t.find(" [ ") != std::string_view::npos) {  // Vitest, for what is outside the tests of a file
            fail(std::string(t.substr(6, t.find(" [ ") - 6)) + " (outside its tests)", i + 1 < lines.size() ? one_line(lines[i + 1]) : "");
        } else if ((starts(t, "ok ") || starts(t, "not ok ")) && std::regex_match(line, m, tap)) {
            into.named = true;
            std::string name = m[2].str();
            if (name.size() > 2 && name.substr(name.size() - 2) == " {") name.resize(name.size() - 2);  // Test2 subtests
            const std::string number = t.size() == line.size() ? tap_line(line, name) : "";
            if (name.empty() && !number.empty()) name = "test " + number;
            if (m[1].matched && name.find("# TODO") == std::string::npos && name.find("# SKIP") == std::string::npos)
                fail(name), tap_names.push_back(full_name(without_timing(name)));
        } else if (planned && (starts(line, "ok ") || starts(line, "not ok ")) && std::regex_match(line, m, tap_no_dash)) {
            into.named = true;
            const std::string name = m[2].str();
            tap_line(line, name);
            const auto comment = [](std::string_view l) { return !starts(l, "#"); };
            if (m[1].matched && name.find("# TODO") == std::string::npos && name.find("# SKIP") == std::string::npos)
                fail(name, message_after(lines, i + 1, comment));
        } else if (starts(t, "✖ ") && !starts(t, "✖ | ") && t != "✖ failing tests:") {
            fail(t.substr(std::string_view("✖ ").size()));
        } else if (starts(t, "ℹ tests ")) {
            into.named = true;
        } else if ((starts(line, "FAIL: ") || starts(line, "ERROR: ") || starts(line, "UNEXPECTED SUCCESS: ")) && std::regex_match(line, m, unittest)) {
            fail(m[1].str());
        } else if (starts(line, "Ran ") && std::regex_match(line, unittest_ran)) {
            into.named = true;
        }
    }
    // Going through all the lines is slow. Without one of these words the summary line cannot be there.
    using Words = std::vector<std::string_view>;
    const std::tuple<const char*, void (*)(const std::vector<std::string_view>&, TestResults&), Words> tools[] = {
        {"Go", parse_go, {"ok  \t", "FAIL\t", "\"Action\":"}},
        {"Rust", parse_rust, {"test result: "}},
        {"PHP", parse_php, {"OK (", "Tests:"}},
        {"Ruby", parse_ruby, {" runs, ", " tests, ", " example"}},
        {"Swift", parse_swift, {"Executed ", "Test run with ", "] Testing ", "unexpected signal code"}},
        {"Dart", parse_dart, {" passed", "Some tests failed."}},
        {"R", parse_r, {"[ FAIL ", "══ ", "* DONE", "Maximum number of", "- FAILED[", "All ok, ", "Showing ", "Error: ", " test function"}},
        {"Elixir", parse_elixir, {"Result: ", " failure"}},
        {"Lua", parse_lua, {" success"}},
        {"Perl", parse_perl, {"Files="}},
        {"Scala", parse_sbt, {": Total ", "Tests: succeeded ", ", Passed: ", " tests passed. ", "] Failed tests:"}},
    };
    for (const auto& [tool, parse, words] : tools) {
        if (std::none_of(words.begin(), words.end(), [&](std::string_view w) { return text.find(w) != std::string::npos; })) continue;
        TestResults found;
        parse(lines, found);
        // Without its summary line this is not that tool's output.
        if (!found.named) continue;
        into.named = true;
        if (parse == parse_perl && !found.failures.empty())
            for (const auto& name : tap_names) into.failures.erase(name);  // prove -v, now known with their files
        into.failures.merge(found.failures);
        into.numbers.merge(found.numbers);
        into.ran_by.merge(found.ran_by);
        if (found.skipped >= 0) into.skipped = found.skipped;
        if (found.ran >= 0) into.add_ran(found.ran), into.ran_by[tool] = found.ran;
        if (found.failed >= 0) into.add_failed(found.failed), into.failed_by[tool] = found.failed;
        if (parse == parse_perl) tap_failed.clear();  // it has the numbers of each file
    }
    // Two tests of one name, as tape makes them. The name does not tell which of them failed, the number does.
    std::string repeated;
    size_t all = 0;
    for (const auto& [name, count] : tap_seen) all += static_cast<size_t>(count);
    for (const auto& [name, number] : tap_failed)
        if (tap_seen[name] > 1) repeated += (repeated.empty() ? "" : ", ") + number;
    if (!repeated.empty()) into.numbers["TAP " + std::to_string(all)].insert(repeated);
    if (!into.named) return;
    if (const long ran = count_ran(lines, into.ran_by); into.ran < 0) into.ran = ran;
    if (const long failed = count_failed(lines, into.failed_by); into.failed < 0) into.failed = failed;
}

TestResults collect_results(const fs::path& root, fs::file_time_type since, const std::vector<fs::path>& extra,
                            std::string_view output) {
    TestResults results;
    std::string console(output);
    std::error_code ec;
    // The kernel stamps files with a clock that can lag by one tick.
    since -= std::chrono::milliseconds(20);

    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        std::error_code entry_error;
        if (!it->is_directory(entry_error)) continue;
        const std::string name = it->path().filename().string();
        if (name == "node_modules" || name == ".git" || name == ".venv" || name == "vendor" || it.depth() > 8) {
            it.disable_recursion_pending();
        } else if (name == "surefire-reports" || name == "failsafe-reports" || name == "test-results" ||
                   name == "test-reports" ||  // sbt
                   name == "TestResults") {
            read_reports(it->path(), since, results);
            it.disable_recursion_pending();
        } else if (it->path().extension() == ".dest") {  // Mill
            std::string xml;
            const fs::path report = it->path() / "test-report.xml";
            if (auto written = fs::last_write_time(report, entry_error); !entry_error && written >= since && read_file(report, xml))
                parse_report(xml, results);
            it.disable_recursion_pending();
        } else if (it->path().extension() == ".Rcheck") {
            // R CMD check itself only prints the last 13 lines, and nothing when all is well.
            for (fs::directory_iterator file(it->path() / "tests", ec), last; !ec && file != last; file.increment(ec)) {
                std::string text;
                const std::string base = file->path().filename().string();
                if (const size_t at = base.find(".Rout"); at != std::string::npos &&
                    file->last_write_time(entry_error) >= since && read_file(file->path(), text))
                    console += "\nOutput of ‘tests/" + base.substr(0, at) + ".R’:\n" + text;
            }
            ec.clear();
            it.disable_recursion_pending();
        }
    }
    for (const auto& p : extra) {
        std::string xml;
        if (fs::is_directory(p, ec)) read_reports(p, since, results);
        else if (auto written = fs::last_write_time(p, ec); !ec && written >= since && read_file(p, xml))
            parse_report(xml, results);
    }
    if (!results.named) parse_console(console, results);
    else {
        if (results.ran > 0) results.ran = std::max(0L, results.ran - scalatest_cancelled(output));
        add_pytest_totals(output, results);
        TestResults printed;
        parse_console(console, printed);
        results.beside = std::move(printed.failures);
        results.ran_by = std::move(printed.ran_by);
        results.failed_by = std::move(printed.failed_by);
    }
    return results;
}

}  // namespace rse
