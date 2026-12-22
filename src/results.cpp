#include "results.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <optional>
#include <regex>

namespace fs = std::filesystem;

namespace rse {
namespace {

bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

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

void read_reports(const fs::path& dir, fs::file_time_type since, TestResults& into) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != ".xml" || !it->is_regular_file(ec)) continue;
        auto written = it->last_write_time(ec);
        std::string xml;
        if (!ec && written >= since && read_file(it->path(), xml)) parse_junit(xml, into);
    }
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

bool parse_junit(std::string_view xml, TestResults& into) {
    bool is_report = false, in_case = false;
    std::string test;
    for (size_t pos = 0; auto tag = next_tag(xml, pos);) {
        pos = tag->end;
        if (tag->name == "testsuite" || tag->name == "testsuites") {
            is_report = true;
        } else if (tag->name == "testcase" && is_report) {
            in_case = !tag->closing && !tag->empty;
            if (in_case) {
                std::string cls = attribute(tag->attributes, "classname");
                std::string name = attribute(tag->attributes, "name");
                test = one_line(cls.empty() ? name : cls + "." + name);
            }
        } else if (in_case && !tag->closing && (tag->name == "failure" || tag->name == "error")) {
            std::string detail = attribute(tag->attributes, "message");
            if (detail.empty() && !tag->empty)
                detail = element_text(xml.substr(pos, xml.find("</" + tag->name, pos) - pos));
            into.failures.emplace(test, one_line(detail));
        }
    }
    into.named |= is_report;
    return is_report;
}

void parse_console(std::string_view raw, TestResults& into) {
    const std::string text = strip_ansi(raw);
    const auto lines = split_lines(text);
    static const std::regex tap(R"(^\s*(not )?ok \d+(?: - (.*))?$)");
    static const std::regex ctest_failed(R"(^\s*\d+ - (.+) \((Failed|Timeout|SEGFAULT|Child aborted|Subprocess aborted|Not Run|ILLEGAL|Numerical|OTHER_FAULT|Subprocess killed)\).*$)");
    static const std::regex unittest(R"(^(?:FAIL|ERROR): (\S+ \(.+\))$)");
    static const std::regex unittest_ran(R"(^Ran \d+ tests? in .*$)");

    bool ctest_list = false;
    std::smatch m;
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string line(lines[i]);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() > 2000) continue;
        const std::string_view t = trim(line);
        auto fail = [&](std::string_view name, std::string detail = {}) {
            into.named = true;
            std::string clean = one_line(without_timing(name));
            if (!clean.empty()) into.failures.emplace(clean, std::move(detail));
        };

        if (starts(line, "The following tests FAILED:")) {
            ctest_list = true;
        } else if (ctest_list && std::regex_match(line, m, ctest_failed)) {
            fail(m[1].str(), m[2].str());
        } else if (t.find("% tests passed,") != std::string_view::npos) {
            into.named = true;
        } else if (starts(t, "[  FAILED  ] ")) {
            std::string_view name = t.substr(13);
            if (name.find('.') != std::string_view::npos && name.find(" test") == std::string_view::npos)
                fail(name.substr(0, name.find(", where ")));
        } else if (starts(t, "[==========]") || starts(t, "Test Suites: ") || starts(t, "Test Files  ")) {
            into.named = true;
        } else if (starts(t, "● ") && t.find(" › ") != std::string_view::npos) {
            fail(t.substr(std::string_view("● ").size()), expected_received(lines, i + 1));
        } else if (starts(t, "FAIL  ") && t.find(" > ") != std::string_view::npos) {
            fail(t.substr(6), expected_received(lines, i + 1));
        } else if (std::regex_match(line, m, tap)) {
            into.named = true;
            std::string name = m[2].str();
            if (m[1].matched && name.find("# TODO") == std::string::npos && name.find("# SKIP") == std::string::npos)
                fail(name);
        } else if (starts(t, "✖ ") && t != "✖ failing tests:") {
            fail(t.substr(std::string_view("✖ ").size()));
        } else if (starts(t, "ℹ tests ")) {
            into.named = true;
        } else if (std::regex_match(line, m, unittest)) {
            fail(m[1].str());
        } else if (std::regex_match(line, unittest_ran)) {
            into.named = true;
        }
    }
}

TestResults collect_results(const fs::path& root, fs::file_time_type since, const std::vector<fs::path>& extra,
                            std::string_view output) {
    TestResults results;
    std::error_code ec;
    // The kernel stamps files with a clock that can lag by one tick.
    since -= std::chrono::milliseconds(20);

    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        std::error_code entry_error;
        if (!it->is_directory(entry_error)) continue;
        const std::string name = it->path().filename().string();
        if (name == "node_modules" || name == ".git" || name == ".venv" || it.depth() > 8) {
            it.disable_recursion_pending();
        } else if (name == "surefire-reports" || name == "failsafe-reports" || name == "test-results") {
            read_reports(it->path(), since, results);
            it.disable_recursion_pending();
        }
    }
    for (const auto& p : extra) {
        std::string xml;
        if (fs::is_directory(p, ec)) read_reports(p, since, results);
        else if (auto written = fs::last_write_time(p, ec); !ec && written >= since && read_file(p, xml))
            parse_junit(xml, results);
    }
    if (!results.named) parse_console(output, results);
    return results;
}

}  // namespace rse
