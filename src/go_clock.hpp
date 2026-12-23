#pragma once
#include <filesystem>
#include <string>
#include <vector>

#include "process.hpp"

namespace rse {

// Adds what makes programs built by the go command read RSELSEWHERE_CLOCK. Returns
// why that is impossible here, or empty.
std::string go_clock(const std::vector<std::string>& command, const std::filesystem::path& scratch, EnvChanges& env);

}  // namespace rse
