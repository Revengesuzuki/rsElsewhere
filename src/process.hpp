// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#pragma once
#include <chrono>
#include <filesystem>
#include <functional>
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
    bool cut = false;    // some of the output is left out, as there was too much
    std::chrono::milliseconds elapsed{0};
};

// Where a command runs when several run at once.
struct Place {
    std::filesystem::path root;  // the project
    std::filesystem::path copy;  // our copy of it
    std::filesystem::path cwd;
    // Put the copy over the original path, for this command only (Linux). Everything
    // that wrote the path down then finds the copy.
    bool mounted = false;
};

// Runs argv in its own process group. The parent's environment never changes.
// With a place, whatever the command leaves behind is stopped as well.
// one_cpu keeps it and everything it starts on a single processor (Linux).
RunResult run_process(const std::vector<std::string>& argv, const EnvChanges& env,
                      std::chrono::milliseconds timeout, const Place* place = nullptr, bool one_cpu = false);

// Where commands without a place of their own run from now on. Our own checks would otherwise
// leave files in the project, such as compiled Python. Set it while nothing runs.
void set_usual_place(const Place* place);

// How many processors a program started here may use, or 0 when that cannot be limited.
int usable_cpus();

// Ctrl-C, SIGTERM and SIGHUP stop the running child, then let us clean up.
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

// Calls this on a thread with a stack of 512 MB, of which only what is used takes memory. For reading code of others,
// which can be nested as deep as it likes.
void with_deep_stack(const std::function<void()>& work);

}  // namespace rse
