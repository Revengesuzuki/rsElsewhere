#pragma once
#include <string>
#include <string_view>
#include <vector>

#include "check.hpp"

namespace rse {

// Text that Markdown shows as it is, whatever a test is called.
std::string markdown_text(std::string_view s);

// A short report for places that show Markdown, such as a GitHub job summary.
std::string markdown_report(Language language, const Baseline& base,
                            const std::vector<CountryReport>& countries);

}  // namespace rse
