// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "explain.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <functional>
#include <regex>
#include <set>
#include <sstream>

#include "paths.hpp"

namespace fs = std::filesystem;

namespace rse {
namespace {

struct Writing {
    std::string decimal, group, digits, calendar, order, clock;
    bool turkic_i, right_to_left;
    std::string number, date;  // 1234567.5 and 4 March 2027
};
const std::vector<Writing>& written() {
    static const std::vector<Writing> list = {
#include "traits_data.inc"
    };
    return list;
}

bool by_system_locale(Language l) {
    return l == Language::cpp || l == Language::python || l == Language::php || l == Language::r || l == Language::perl || l == Language::lua;
}

// "decimal_point" of the source of a locale, such as /usr/share/i18n/locales/de_DE. Empty if it is not there.
std::string system_value(const std::string& name, const std::string& key, const std::string& section, int depth = 0) {
    std::istringstream lines(read_all(fs::path("/usr/share/i18n/locales") / name));
    bool inside = false;
    std::string value;
    for (std::string line; std::getline(lines, line);) {
        if (line == section) inside = true;
        if (line == "END " + section) break;
        if (!inside) continue;
        const size_t open = line.find('"'), close = line.rfind('"');
        if (open == std::string::npos || close == open) continue;
        const std::string text = line.substr(open + 1, close - open - 1);
        if (line.rfind("copy", 0) == 0 && depth < 5) return system_value(text, key, section, depth + 1);
        if (line.rfind(key, 0) == 0) value = text.empty() ? "none" : text;
    }
    if (value.rfind("<U", 0) != 0) return value;
    const unsigned long c = std::strtoul(value.c_str() + 2, nullptr, 16);
    if (c < 0x80) return std::string(1, static_cast<char>(c));
    if (c < 0x800) return {static_cast<char>(0xC0 | c >> 6), static_cast<char>(0x80 | (c & 63))};
    return {static_cast<char>(0xE0 | c >> 12), static_cast<char>(0x80 | (c >> 6 & 63)), static_cast<char>(0x80 | (c & 63))};
}

std::string shown_mark(const std::string& mark) {
    if (mark == "\u00a0" || mark == "\u202f") return "a space that is not U+0020";
    if (mark == "none") return "missing";
    return "\"" + mark + "\"";
}

std::string utc(int minutes) {
    char text[32];
    std::snprintf(text, sizeof text, minutes % 60 ? "UTC%c%d:%02d" : "UTC%c%d", minutes < 0 ? '-' : '+', std::abs(minutes) / 60, std::abs(minutes) % 60);
    return minutes == 0 ? "UTC" : text;
}

// Traits that say the same of every country are one.
std::vector<Trait> different(std::vector<Trait> all) {
    std::stable_sort(all.begin(), all.end(), [](const Trait& a, const Trait& b) { return a.weight > b.weight; });
    std::vector<Trait> out;
    std::set<std::vector<bool>> seen;
    for (auto& t : all)
        if (std::find(t.has.begin(), t.has.end(), true) != t.has.end() && seen.insert(t.has).second) out.push_back(std::move(t));
    return out;
}

}  // namespace

std::vector<Trait> language_traits(Language language) {
    const auto& countries = all_countries();
    std::vector<Writing> all = written();
    if (by_system_locale(language))
        for (size_t i = 0; i < all.size(); ++i) {
            const std::string name = countries[i].posix_locale();
            if (const std::string mark = system_value(name, "decimal_point", "LC_NUMERIC"); !mark.empty()) all[i].decimal = mark;
            if (const std::string mark = system_value(name, "thousands_sep", "LC_NUMERIC"); !mark.empty()) all[i].group = mark;
            all[i].digits = "latn", all[i].calendar = "gregory";  // strftime() and printf() know no others
        }
    std::vector<Trait> out;
    auto add = [&](std::string id, std::string where, std::string topic, double weight, const std::function<bool(const Writing&, const Country&)>& is) {
        Trait t{std::move(id), std::move(where), std::move(topic), weight, {}};
        for (size_t i = 0; i < all.size(); ++i) t.has.push_back(is(all[i], countries[i]));
        out.push_back(std::move(t));
    };
    add("turkic_i", "the capital letter of \"i\" has a dot, and \"I\" becomes a letter without one", "letters", 8, [](auto& w, auto&) { return w.turkic_i; });
    add("decimal_mark_not_dot", "the decimal mark is not a dot", "numbers", 8, [](auto& w, auto&) { return w.decimal != "."; });
    add("digits_not_0_to_9", "numbers have digits of their own instead of 0 to 9", "numbers", 8, [](auto& w, auto&) { return w.digits != "latn"; });
    add("calendar_not_gregorian", "the calendar is not the Gregorian one", "dates", 8, [](auto& w, auto&) { return w.calendar != "gregory"; });
    add("thousands_mark_not_comma", "thousands are not separated by a comma", "numbers", 6, [](auto& w, auto&) { return w.group != ","; });
    add("day_before_month", "a date does not start with the month", "dates", 6, [](auto& w, auto&) { return w.order != "mdy"; });
    add("not_english", "the language is not English", "words", 6, [](auto&, auto& c) { return c.language != "en"; });
    add("clock_24_hours", "the clock has 24 hours, without am and pm", "dates", 5, [](auto& w, auto&) { return w.clock == "h23"; });
    add("right_to_left", "text runs from right to left", "words", 5, [](auto& w, auto&) { return w.right_to_left; });
    add("numbers_differ", "a number is not written as 1,234.5", "numbers", 5, [](auto& w, auto&) { return w.decimal != "." || w.group != "," || w.digits != "latn"; });
    add("decimals_differ", "a number is not written as 1.5", "numbers", 5, [](auto& w, auto&) { return w.decimal != "." || w.digits != "latn"; });
    add("dates_differ", "a date is not written as 3/4/2027", "dates", 4, [](auto& w, auto&) { return w.order != "mdy" || w.calendar != "gregory" || w.digits != "latn"; });
    add("clock_12_hours", "the clock has am and pm", "dates", 4, [](auto& w, auto&) { return w.clock == "h12"; });
    std::set<std::string> decimals, groups, digits, calendars, orders, languages;
    for (size_t i = 0; i < all.size(); ++i) decimals.insert(all[i].decimal), groups.insert(all[i].group), digits.insert(all[i].digits), calendars.insert(all[i].calendar), orders.insert(all[i].order), languages.insert(countries[i].language);
    for (const auto& v : decimals) add("decimal_mark", "the decimal mark is " + shown_mark(v), "numbers", 4, [&](auto& w, auto&) { return w.decimal == v; });
    for (const auto& v : groups) add("thousands_mark", "the mark between thousands is " + shown_mark(v), "numbers", 4, [&](auto& w, auto&) { return w.group == v; });
    for (const auto& v : digits)
        if (v != "latn") add("digits", "the digits are " + std::string(v == "arab" ? "Arabic (٠ to ٩)" : v == "arabext" ? "Persian (۰ to ۹)" : "those of one script (" + v + ")"), "numbers", 3, [&](auto& w, auto&) { return w.digits == v; });
    for (const auto& v : calendars)
        if (v != "gregory") add("calendar", "the calendar is " + std::string(v == "persian" ? "the Persian one" : v == "buddhist" ? "the Buddhist one" : v), "dates", 3, [&](auto& w, auto&) { return w.calendar == v; });
    for (const auto& v : orders)
        add("date_order", "a date starts with the " + std::string(v == "mdy" ? "month" : v[0] == 'd' ? "day" : "year"), "dates", 4, [&](auto& w, auto&) { return w.order[0] == v[0]; });
    for (const auto& v : languages) add("one_language", "the language is \"" + v + "\"", "words", 1, [&](auto&, auto& c) { return c.language == v; });
    return different(std::move(out));
}

ZoneFacts zone_facts(const std::string& zone) {
    const char* before = std::getenv("TZ");
    const std::string old = before ? before : "";
    if (!zone.empty()) setenv("TZ", zone.c_str(), 1);
    tzset();
    auto offset = [](std::time_t at) {
        std::tm t{};
        localtime_r(&at, &t);
        return static_cast<int>(t.tm_gmtoff / 60);
    };
    const std::time_t now = std::time(nullptr);
    std::tm t{};
    gmtime_r(&now, &t);
    const std::time_t year = now - (t.tm_yday * 24L + t.tm_hour) * 3600L;
    const ZoneFacts out{offset(now), offset(year + 14 * 86400L), offset(year + 195 * 86400L), offset(0)};
    if (before) setenv("TZ", old.c_str(), 1);
    else unsetenv("TZ");
    tzset();
    return out;
}

std::vector<Trait> zone_traits(const std::vector<ZoneFacts>& zones, const ZoneFacts& home) {
    std::vector<Trait> out;
    auto add = [&](std::string id, std::string where, double weight, const std::function<bool(const ZoneFacts&)>& is) {
        Trait t{std::move(id), std::move(where), "zone", weight, {}};
        for (const auto& z : zones) t.has.push_back(is(z));
        out.push_back(std::move(t));
    };
    add("behind_utc", "the clock is behind UTC", 8, [](auto& z) { return z.now < 0; });
    add("ahead_of_utc", "the clock is ahead of UTC", 8, [](auto& z) { return z.now > 0; });
    add("not_utc", "the clock does not show UTC", 8, [](auto& z) { return z.now != 0; });
    add("not_whole_hours", "the clock is not a whole number of hours from UTC", 8, [](auto& z) { return z.now % 60 != 0; });
    add("clocks_change", "the clocks change in summer", 8, [](auto& z) { return z.january != z.july; });
    add("not_your_zone", "the clock is not the same as yours (" + utc(home.now) + ")", 7, [&](auto& z) { return z.now != home.now; });
    add("not_your_zones", "the clock is not always the same as yours", 5, [&](auto& z) { return z.january != home.january || z.july != home.july; });
    add("behind_yours", "the clock is behind yours (" + utc(home.now) + ")", 6, [&](auto& z) { return z.now < home.now; });
    add("ahead_of_yours", "the clock is ahead of yours (" + utc(home.now) + ")", 6, [&](auto& z) { return z.now > home.now; });
    add("clocks_change_north", "the clocks go forward in the northern summer", 4, [](auto& z) { return z.july > z.january; });
    add("clocks_change_south", "the clocks go forward in the southern summer", 4, [](auto& z) { return z.july < z.january; });
    add("not_whole_hours_1970", "the clock was not a whole number of hours from UTC in 1970", 5, [](auto& z) { return z.in_1970 % 60 != 0; });
    add("behind_utc_1970", "the clock was behind UTC in 1970", 5, [](auto& z) { return z.in_1970 < 0; });
    add("ahead_of_utc_1970", "the clock was ahead of UTC in 1970", 5, [](auto& z) { return z.in_1970 > 0; });
    const std::array<std::tuple<int ZoneFacts::*, const char*, double>, 4> times = {{{&ZoneFacts::now, "", 2}, {&ZoneFacts::january, " in January", 1.5}, {&ZoneFacts::july, " in July", 1.5}, {&ZoneFacts::in_1970, " in 1970", 1}}};
    for (const auto& [when, name, weight] : times) {
        std::set<int> values;
        for (const auto& z : zones) values.insert(z.*when);
        for (const int v : values) {
            add("from_offset", "the clock is " + utc(v) + " or further ahead" + name, weight, [&, w = when](auto& z) { return z.*w >= v; });
            add("up_to_offset", "the clock is " + utc(v) + " or further behind" + name, weight, [&, w = when](auto& z) { return z.*w <= v; });
            add("one_offset", "the clock is " + utc(v) + name, weight / 2, [&, w = when](auto& z) { return z.*w == v; });
        }
    }
    return different(std::move(out));
}

std::vector<const Trait*> Search::fitting(const std::map<size_t, bool>& seen) const {
    std::vector<const Trait*> out;
    for (const auto& t : traits_)
        if (std::all_of(seen.begin(), seen.end(), [&](const auto& s) { return t.has[s.first] == s.second; })) out.push_back(&t);
    return out;
}

std::optional<size_t> Search::next() const {
    const auto& countries = all_countries();
    std::set<std::map<size_t, bool>> kinds;  // tests that behaved alike count once
    for (const auto& [test, seen] : seen_)
        if (std::any_of(seen.begin(), seen.end(), [](const auto& s) { return s.second; })) kinds.insert(seen);
    std::vector<double> score(countries.size());
    for (const auto& seen : kinds) {
        const auto fit = fitting(seen);
        const auto known = [&](bool failed) { return std::count_if(seen.begin(), seen.end(), [&](const auto& s) { return s.second == failed; }); };
        for (size_t c = 0; c < countries.size(); ++c) {
            if (seen.count(c) || out_.count(c)) continue;
            double fails = 0, passes = 0;
            for (const Trait* t : fit) (t->has[c] ? fails : passes) += t->weight;
            score[c] += std::min(fails, passes);
            // One country is no pattern: look for a second one that fails, and for one that passes.
            if (fails > passes && known(true) < 4) score[c] += 0.3;
            if (passes > fails && known(false) < 4) score[c] += 0.2;
        }
    }
    std::optional<size_t> best;
    for (size_t c = 0; c < countries.size(); ++c)
        if (score[c] > 0 && (!best || score[c] > score[*best] + 1e-9 || (score[c] > score[*best] - 1e-9 && countries[c].tier < countries[*best].tier))) best = c;
    return best;
}

Search::Answer Search::answer(const std::string& test) const {
    Answer out;
    const auto it = seen_.find(test);
    if (it == seen_.end()) return out;
    for (const auto& [country, failed] : it->second) (failed ? out.fails : out.passes).push_back(country);
    out.traits = fitting(it->second);
    if (out.traits.empty()) return out;
    // The unlikely ones do not count beside a likely one.
    const double most = (*std::max_element(out.traits.begin(), out.traits.end(), [](auto a, auto b) { return a->weight < b->weight; }))->weight;
    std::erase_if(out.traits, [&](const Trait* t) { return t->weight < most * 0.6; });
    return out;
}

std::string example_of(const std::string& topic, size_t country, Language language) {
    const Writing& w = written()[country];
    if (topic == "letters") return "In " + all_countries()[country].code + ", \"TITLE\" is \"tıtle\" in small letters, and \"title\" is \"TİTLE\" in capitals";
    if (by_system_locale(language)) return "";
    if (topic == "numbers") return "In " + all_countries()[country].code + ", 1,234,567.5 is written " + w.number;
    if (topic == "dates") return "In " + all_countries()[country].code + ", 3/4/2027 is written " + w.date;
    return "";
}

// ---- where to look

namespace {

struct Pattern {
    const char* topics;  // the topics it belongs to
    const char* code;
};
struct Source {
    std::vector<std::string> endings;
    std::vector<Pattern> patterns;
};

const Source& source_of(Language language) {
    static const Source java = {{".java", ".kt", ".kts", ".scala"}, {
        {"letters", R"re(\.to(?:Lower|Upper)Case\(\s*\)|\.to(?:Lower|Upper)Case\b(?!\s*\())re"},
        {"numbers", R"re(\bString\.format\(\s*"|"\.format(?:ted)?\(|\.printf\(\s*"|\bnew DecimalFormat\(|\bDecimalFormat\(|\bNumberFormat\.get\w*Instance\(\s*\)|\bnew Scanner\()re"},
        {"dates words", R"re(\bDateTimeFormatter\.ofPattern\([^,]*\)|\bSimpleDateFormat\([^,]*\)|\bDateFormat\.get\w*Instance\(|\.ofLocalized\w+\(|\bWeekFields\.of\(Locale\.getDefault|\bCalendar\.getInstance\(\s*\))re"},
        {"words", R"re(\.getDisplay\w+\(|\bResourceBundle\.getBundle\(|\bLocale\.getDefault\(|\bCollator\.getInstance\(\s*\))re"},
        {"zone", R"re(\bZoneId\.systemDefault\(|\bLocal(?:Date|DateTime|Time)\.now\(\s*\)|\bZonedDateTime\.now\(\s*\)|\bOffsetDateTime\.now\(\s*\)|\bnew Date\([^)]*,|\bCalendar\.getInstance\(\s*\)|\bGregorianCalendar\(\s*\)|\bSimpleDateFormat\(|\bTimeZone\.getDefault\(|\bTimestamp\.valueOf\(|\.toLocalDateTime\(\s*\))re"}}};
    static const Source js = {{".js", ".ts", ".mjs", ".cjs", ".mts", ".cts", ".jsx", ".tsx", ".vue", ".svelte"}, {
        {"letters", R"re(\.toLocale(?:Lower|Upper)Case\(\s*(?!undefined)[^)\s])re"},
        {"numbers", R"re(\.toLocaleString\(\s*(?:\)|undefined|\[\s*\])|\bIntl\.NumberFormat\(\s*(?:\)|undefined|\[\s*\]))re"},
        {"dates words", R"re(\.toLocale(?:Date|Time)?String\(\s*(?:\)|undefined|\[\s*\])|\bIntl\.DateTimeFormat\(\s*(?:\)|undefined|\[\s*\]))re"},
        {"words", R"re(\.localeCompare\([^,]*\)|\bIntl\.\w+\(\s*(?:\)|undefined|\[\s*\]))re"},
        {"zone", R"re(\.[gs]et(?:Date|Day|Month|FullYear|Hours|Minutes|TimezoneOffset)\(|\bnew Date\([^)]*,|\.to(?:Date|Time)?String\(\s*\).*\b[dD]ate|\.toLocale(?:Date|Time)String\(|\b(?:dayjs|moment)\(|\bDateTime\.(?:now|local|fromISO|fromJSDate|fromMillis)\(|\b(?:format|startOf\w+|endOf\w+|parse)\(\s*(?:new Date|\w*[dD]ate\b))re"}}};
    static const Source python = {{".py"}, {
        {"numbers", R"re(\blocale\.(?:atof|atoi|delocalize|format_string|currency|str)\(|\{[^{}"']*:[<>=^+ #0-9_]*n\})re"},
        {"dates words", R"re(\.strftime\(|\bstrptime\(|\bcalendar\.(?:month|day)_)re"},
        {"words letters", R"re(\blocale\.str(?:coll|xfrm)\(|\bgettext\()re"},
        {"zone", R"re(\bdatetime\.(?:now|today)\(\s*\)(?!\s*-)|\bdate\.today\(|\bfromtimestamp\([^,]*\)|\btime\.(?:localtime|mktime|strftime|ctime)\(|\.astimezone\(\s*\)|\.timestamp\(\s*\))re"}}};
    static const Source csharp = {{".cs", ".fs", ".vb", ".razor"}, {
        {"letters", R"re(\.To(?:Lower|Upper)\(\s*\))re"},
        {"numbers", R"re(\b(?:double|decimal|float|Double|Decimal|Single)\.(?:Try)?Parse\(|\bConvert\.To(?:Double|Decimal|Single|String)\(|\.ToString\(\s*(?:"[^"]*")?\s*\)|\b[sS]tring\.Format\(|\$")re"},
        {"dates words", R"re(\bDate(?:Time|Only|TimeOffset)\.(?:Try)?Parse\w*\(|\.To(?:Short|Long)(?:Date|Time)String\(|\.ToString\(\s*(?:"[^"]*")?\s*\)|\$"[^"]*\{[^}"]*:)re"},
        {"words", R"re(\.(?:CompareTo|StartsWith|EndsWith|IndexOf)\(\s*"[^"]*"\s*\)|\bstring\.Compare\(|\.OrderBy\()re"},
        {"zone", R"re(\bDate(?:Time|TimeOffset)\.Now\b|\bDateTime\.Today\b|\.ToLocalTime\(|\bTimeZoneInfo\.Local\b|\.LocalDateTime\b|\bnew DateTimeOffset\([^,]*\))re"}}};
    static const Source cpp = {{".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".m", ".mm"}, {
        {"letters words", R"re(\bto(?:upper|lower)\(|\bstrcoll\(|\bstrcasecmp\()re"},
        {"numbers", R"re(\b(?:strto(?:d|f|ld)|ato[f]|(?:std::)?sto(?:d|f|ld)|to_string)\(|\b\w*scanf\([^;]*%[^;"]*[fgelFGE]|\b\w*printf\([^;]*%[-+ #0-9.*l]*[fgeaFGE])re"},
        {"dates words", R"re(\bstrftime\(|\bstrptime\(|\bput_time\(|\bget_time\()re"},
        {"zone", R"re(\blocaltime(?:_r|_s)?\(|\bmktime\(|\btimelocal\(|\bctime(?:_r)?\(|\bcurrent_zone\(|\btzset\()re"}}};
    static const Source go = {{".go"}, {{"zone", R"re(\btime\.Local\b|\.Local\(\)|\.Format\(|\.(?:Year|Month|Day|Hour|Minute|Weekday|YearDay|ISOWeek|Date|Clock)\(\))re"}}};
    static const Source rust = {{".rs"}, {{"zone", R"re(\bLocal::|\bLocal\b.*\b(?:from|with|ymd|timestamp)|\bnow_local\(|\blocal_offset|\bZoned::now\(|\bTimeZone::system\(|::<Local>)re"}, {"numbers dates words letters", R"re(\bsys_locale::|\bget_locales?\()re"}}};
    static const Source php = {{".php", ".phtml"}, {
        {"numbers", R"re(\bs?printf\([^;]*%[-+0-9.]*[fgeEGn]|\bNumberFormatter\(|\blocaleconv\()re"},
        {"dates words", R"re(\bstrftime\(|\bIntlDateFormatter\b|\bstrcoll\()re"}, {"letters", R"re(\b(?:strto(?:upper|lower)|ucfirst|ucwords)\()re"},
        {"zone", R"re((?:^|[^\w>:$])(?:date|mktime|strtotime|getdate|localtime|idate|date_create)\(|\bnew \\?Date(?:Time|TimeImmutable)\(|\bdate_default_timezone_get\(|\bCarbon\w*::(?:now|parse|today|create))re"}}};
    static const Source ruby = {{".rb", ".rake"}, {{"zone", R"re(\bTime\.(?:now|at\([^)]*\))\.(?:year|month|mon|day|hour|min|wday|yday|to_date|to_s|strftime|beginning_of|end_of)|\bTime\.(?:local|mktime|parse|strptime|new\()|\bDate\.today\b|\bDateTime\.now\b|\.(?:strftime|localtime|getlocal|to_time)\b)re"}}};
    static const Source swift = {{".swift"}, {{"zone", R"re(\bCalendar\.current\b|\bCalendar\(|\bTimeZone\.(?:current|autoupdatingCurrent)\b|\bDateFormatter\(|\bISO8601DateFormatter\()re"}}};
    static const Source dart = {{".dart"}, {{"zone", R"re(\bDateTime\.now\(|\bDateTime\(|\.toLocal\(|\bfromMillisecondsSinceEpoch\([^,]*\)|\.timeZone(?:Offset|Name)\b|\bDateTime\.parse\()re"}, {"numbers dates words letters", R"re(\bPlatform\.localeName\b|\b(?:Date|Number)Format\b)re"}}};
    static const Source r = {{".R", ".r", ".Rmd"}, {
        {"numbers", R"re(\bSys\.localeconv\(|\bOutDec\b)re"}, {"letters words", R"re(\bto(?:upper|lower)\(|\bsort\(|\border\()re"},
        {"dates words", R"re(\b(?:format|strftime|strptime|as\.Date)\([^)]*%|\b(?:months|weekdays)\()re"},
        {"zone", R"re(\bas\.POSIX[cl]t\(|\bSys\.time\(|\bstrftime\(|\bstrptime\(|\bISOdate(?:time)?\(|\bSys\.timezone\()re"}}};
    static const Source elixir = {{".ex", ".exs"}, {{"zone", R"re(\bNaiveDateTime\.local_now\(|:calendar\.(?:local|universal_time_to)|:erlang\.localtime)re"}}};
    static const Source lua = {{".lua"}, {
        {"numbers", R"re(\bstring\.format\([^)]*%[-+0-9.]*[fgeG]|:format\(|\btonumber\(|\btostring\()re"}, {"letters", R"re([:.](?:upper|lower)\()re"},
        {"dates words", R"re(\bos\.date\()re"}, {"zone", R"re(\bos\.(?:date|time)\()re"}}};
    static const Source perl = {{".pl", ".pm", ".t"}, {
        {"numbers", R"re(\bs?printf\b[^;]*%[-+0-9.]*[fgeG]|\bstrtod\()re"}, {"letters", R"re(\b(?:lc|uc|ucfirst|lcfirst)\b)re"},
        {"dates words", R"re(\bstrftime\b)re"}, {"zone", R"re(\blocaltime\b|\bmktime\b|\btimelocal\b|\bstrftime\b)re"}}};
    static const Source none;
    switch (language) {
        case Language::java: case Language::kotlin: case Language::scala: return java;
        case Language::javascript: return js;
        case Language::python: return python;
        case Language::csharp: return csharp;
        case Language::cpp: return cpp;
        case Language::go: return go;
        case Language::rust: return rust;
        case Language::php: return php;
        case Language::ruby: return ruby;
        case Language::swift: return swift;
        case Language::dart: return dart;
        case Language::r: return r;
        case Language::elixir: return elixir;
        case Language::lua: return lua;
        case Language::perl: return perl;
        case Language::other: break;
    }
    return none;
}

bool for_tests(const std::string& file) {
    static const std::regex name(R"re((?:^|/)(?:tests?|specs?|__tests__|testing|t|e2e|fixtures?|examples?|benchmarks?|docs?)/|(?:^|/)(?:test_|conftest)[^/]*$|[._-](?:test|tests|spec)\.\w+$|(?:Test|Tests|Spec|IT)\.\w+$)re", std::regex::icase);
    return std::regex_search(file, name);
}

}  // namespace

std::vector<CodeLine> places_for(Language language, const std::string& topic, const fs::path& dir, const std::string& said) {
    const Source& source = source_of(language);
    std::vector<std::regex> wanted;
    for (const auto& p : source.patterns)
        if ((" " + std::string(p.topics) + " ").find(" " + topic + " ") != std::string::npos) wanted.emplace_back(p.code);
    if (wanted.empty()) return {};
    static const std::set<std::string> others = {"node_modules", "vendor", "target", "build", "dist", "out", "bin", "obj", "venv", "__pycache__", "site-packages", "third_party", "deps", "_build", "coverage", "Pods", "packrat", "renv"};
    // A line that names a culture, a locale or a zone has been thought about.
    static const std::regex settled_language(R"re(Invariant|Locale\.(?:ROOT|ENGLISH|US|UK)|\bLocale\.of\(|['"]en(?:[-_]\w+)?['"])re");
    static const std::regex settled_zone(R"re(timeZone\s*:|\bZoneOffset\.UTC\b|\btz\s*=|\btzinfo\s*=|\b(?:time)?zone\.utc\b|['"]UTC['"]|-\s*datetime\.now\(|\.UTC\(\)|\.(?:utc|gmtime)\b|\b(?:toUTCString|toISOString)\()re");
    static const std::regex import(R"re(^(?:import|use|using|from|#\s*include|require|package)\b[^=]*$)re");
    std::vector<std::string> files;
    std::error_code ec;
    size_t seen = 0;
    for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end && ++seen < 100000; it.increment(ec)) {
        std::error_code none;
        const std::string name = it->path().filename().string();
        if (it->is_directory(none)) {
            if (name[0] == '.' || others.count(name) || it->is_symlink(none) || it.depth() > 15) it.disable_recursion_pending();
        } else if (it->is_regular_file(none) && std::find(source.endings.begin(), source.endings.end(), it->path().extension().string()) != source.endings.end() && it->file_size(none) < 500000 &&
                   name.find(".min.") == std::string::npos)
            files.push_back(it->path().lexically_relative(dir).string());
    }
    auto rank = [&](const std::string& f) { return (said.find(fs::path(f).filename().string()) != std::string::npos ? 0 : 1) + (for_tests(f) ? 2 : 0); };
    std::stable_sort(files.begin(), files.end(), [&](const auto& a, const auto& b) { return std::pair(rank(a), a) < std::pair(rank(b), b); });
    std::vector<CodeLine> out;
    for (const auto& f : files) {
        const bool test = for_tests(f);
        if (test && !out.empty() && !out.front().test) break;  // the program has some itself
        std::istringstream lines(read_all(dir / f));
        size_t number = 0;
        for (std::string line; std::getline(lines, line) && out.size() < 200;) {
            ++number;
            const size_t from = line.find_first_not_of(" \t");
            if (from == std::string::npos || line.size() > 400) continue;
            line.erase(0, from);
            if (line.rfind("//", 0) == 0 || line[0] == '*' || line.rfind("/*", 0) == 0 || (line[0] == '#' && language != Language::cpp) || line.rfind("--", 0) == 0) continue;
            if (std::regex_search(line, topic == "zone" ? settled_zone : settled_language) || std::regex_match(line, import) || std::none_of(wanted.begin(), wanted.end(), [&](const auto& w) { return std::regex_search(line, w); })) continue;
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            out.push_back({f, line, number, test});
        }
    }
    return out;
}

}  // namespace rse
