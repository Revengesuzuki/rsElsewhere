// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "logs.hpp"

#include <cctype>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>

namespace fs = std::filesystem;

namespace rse {
namespace {

constexpr const char* kList = ".rselsewhere-logs";
constexpr const char* kFirstLine = "# Written by rselsewhere --logs, which replaces only these files while they are unchanged";

std::string digest(const std::string& text) {
    std::uint64_t h = 14695981039346656037u;
    for (unsigned char c : text) h = (h ^ c) * 1099511628211u;
    return std::to_string(h) + "-" + std::to_string(text.size());
}

std::string content(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

bool there(const fs::path& file) {
    std::error_code ec;
    return fs::symlink_status(file, ec).type() != fs::file_type::not_found;
}

bool regular(const fs::path& file) {
    std::error_code ec;
    return fs::symlink_status(file, ec).type() == fs::file_type::regular;
}

// Names and digests, or nothing if somebody else has a file of that name.
std::optional<std::map<std::string, std::string>> read_list(const fs::path& folder) {
    std::map<std::string, std::string> out;
    if (!there(folder / kList)) return out;
    if (!regular(folder / kList)) return std::nullopt;
    std::ifstream in(folder / kList, std::ios::binary);
    std::string line;
    if (!std::getline(in, line) || line != kFirstLine) return std::nullopt;
    while (std::getline(in, line))
        if (const size_t cut = line.find(' '); cut != std::string::npos) out[line.substr(cut + 1)] = line.substr(0, cut);
    return out;
}

bool ours(const fs::path& file, const std::map<std::string, std::string>& list) {
    const auto it = list.find(file.filename().string());
    return it != list.end() && regular(file) && digest(content(file)) == it->second;
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

std::string foreign_log(const fs::path& folder, const std::vector<std::string>& names) {
    const auto list = read_list(folder);
    if (!list) return (folder / kList).string();
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path file = it->path();
        if (lower(file.extension().string()) != ".log" || ours(file, *list)) continue;
        // macOS does not tell np.log from NP.log.
        const std::string stem = lower(file.stem().string());
        for (const auto& name : names)
            if (stem.compare(0, name.size(), lower(name)) == 0 && (stem.size() == name.size() || stem[name.size()] == '-')) return file.string();
    }
    return "";
}

bool write_log(const fs::path& folder, const std::string& name, const std::string& text) {
    static std::mutex one;
    const std::lock_guard<std::mutex> guard(one);
    auto list = read_list(folder);
    const fs::path file = folder / name;
    if (!list || (there(file) && !ours(file, *list))) return false;
    std::ofstream(file, std::ios::binary) << text;
    (*list)[name] = digest(text);
    std::ofstream out(folder / kList, std::ios::binary);
    out << kFirstLine << "\n";
    for (const auto& [log, sum] : *list) out << sum << " " << log << "\n";
    return true;
}

}  // namespace rse
