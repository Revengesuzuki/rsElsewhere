#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "process.hpp"

namespace rse {

// The folder to copy: the repository around `dir`, because tests often read
// files next to the package they are in. Without one, `dir` itself.
std::filesystem::path project_root(const std::filesystem::path& dir);

struct TreeSize {
    std::uintmax_t bytes = 0, files = 0;
};
TreeSize tree_size(const std::filesystem::path& root);

// Copies files, links, modes and times. Build tools compare the times, so a copy
// without them would be compiled again. Sockets and pipes are left out.
void copy_tree(const std::filesystem::path& from, const std::filesystem::path& to);

// The first file or link that mentions one of these paths, or empty. CMake, venv
// and others write down where they are, and a moved copy then runs the original.
std::string file_mentioning(const std::filesystem::path& root, const std::vector<std::string>& paths);

// One copy of the project per job.
class Copies {
public:
    // Fills problem() instead of throwing when the project cannot be run in copies.
    Copies(const std::filesystem::path& dir, const std::filesystem::path& scratch, int count);

    const std::string& problem() const { return problem_; }
    size_t size() const { return places_.size(); }

    const Place& place(size_t i) const { return places_[i]; }
    // Where a file of the project is in copy i, seen from outside.
    std::filesystem::path inside(size_t i, const std::filesystem::path& original) const;
    bool covers(const std::filesystem::path& original) const;
    // The command and variables for copy i.
    std::vector<std::string> command(size_t i, std::vector<std::string> command) const;
    EnvChanges env(size_t i, EnvChanges changes) const;

private:
    std::string moved(size_t i, std::string text) const;

    std::filesystem::path root_;
    std::vector<std::string> spellings_;  // of root_, which may be reached through a link
    std::vector<Place> places_;
    std::vector<std::filesystem::path> folders_, temps_;
    std::string problem_;
};

}  // namespace rse
