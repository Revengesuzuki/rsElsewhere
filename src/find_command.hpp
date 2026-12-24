#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace rse {

struct FoundCommand {
    std::vector<std::string> command;
    std::string file;  // that gave it away
};

// The test commands the files of a folder speak for. More than one means that the user has to choose.
std::vector<FoundCommand> find_commands(const std::filesystem::path& dir);

}  // namespace rse
