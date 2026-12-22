#pragma once
#include <chrono>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace rse {

// A value of nullopt removes the variable from the child.
using EnvChanges = std::map<std::string, std::optional<std::string>>;

struct RunResult {
    int exit_code = -1;  // 128 + signal when the child was killed
    bool timed_out = false;
    bool interrupted = false;
    bool started = true;
    std::string output;  // stdout and stderr, interleaved
    std::chrono::milliseconds elapsed{0};
};

// Runs argv in its own process group. The parent's environment never changes.
RunResult run_process(const std::vector<std::string>& argv, const EnvChanges& env,
                      std::chrono::milliseconds timeout);

// Ctrl-C and SIGTERM stop the running child, then let us clean up.
void install_signal_handlers();
bool interrupted();

// Two runs in one folder read each other's test reports, so the second one has to
// wait. The lock sits on the folder itself and leaves no file behind.
class FolderLock {
public:
    explicit FolderLock(const std::filesystem::path& dir);
    ~FolderLock();
    FolderLock(const FolderLock&) = delete;
    FolderLock& operator=(const FolderLock&) = delete;
    bool taken() const { return taken_; }  // by another rselsewhere

private:
    int fd_ = -1;
    bool taken_ = false;
};

// Created with mkdtemp and removed on destruction. Nothing else is ever deleted.
class TempDir {
public:
    TempDir();
    ~TempDir();
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

std::string env_or_empty(const char* name);

}  // namespace rse
