#pragma once
#include <ctime>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "process.hpp"
#include "settings.hpp"

namespace rse {

// A day on which the tests run once more.
struct Day {
    std::string name;  // "leap-day", or empty when the user gave the date
    int year = 0, month = 0, day = 0;
    std::string zone = {};  // empty: the time zone of this computer

    std::string date() const;   // "2028-02-29"
    std::string spec() const;   // "2028-02-29" or "2027-03-14@America/Havana", for --dates
    std::string label() const;  // "leap day, 2028-02-29"
};

// The ordinary day that a failure is tried again on: two weeks away, so the same weekday.
Day ordinary_day(const Day& day);

// "all", names and dates, with commas between them. Throws std::invalid_argument.
std::vector<Day> parse_days(const std::string& list, std::time_t now);

// Why nothing here can be shown another date, or empty.
std::string dates_unsupported(Language lang);

struct Noon {
    long long seconds = 0;  // since 1970
    int offset = 0;         // minutes ahead of UTC
};
// Runs this program again, because the C library knows only one time zone at a time.
std::optional<Noon> noon(const Day& day);

// Seconds to add to the clock so that it is noon there, or up to an hour later.
long long clock_offset(const Noon& noon);

// The variables that move the clock of the tests by `offset` seconds. Every program
// that sees the new date writes its path to the file `seen`. Fills `problem` when the
// date cannot be moved.
EnvChanges clock_env(Language lang, const std::vector<std::string>& command, long long offset,
                     const std::filesystem::path& seen, const std::filesystem::path& scratch, std::string& problem);

// Looks through the paths that a run left in `seen`. Returns why none of them can
// have been the tests, or empty.
std::string date_missed(Language lang, const std::string& seen);

// Hidden options with which rselsewhere starts itself.
int self_noon(const std::string& date);
int self_no_midnight();

}  // namespace rse
