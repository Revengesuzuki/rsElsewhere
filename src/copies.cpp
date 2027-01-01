// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "copies.hpp"
#include "paths.hpp"
#include "results.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <map>
#include <string_view>
#include <sys/mman.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/clonefile.h>
#else
#include <sys/ioctl.h>
#endif

extern char** environ;

namespace fs = std::filesystem;

namespace rse {
namespace {

[[noreturn]] void fail(const fs::path& p) { throw std::system_error(errno, std::generic_category(), p.string()); }

struct Fd {
    int fd;
    ~Fd() {
        if (fd >= 0) close(fd);
    }
};

struct stat info(const fs::path& p) {
    struct stat s {};
    if (lstat(p.c_str(), &s) != 0) fail(p);
    return s;
}

void set_times(const fs::path& p, const struct stat& s) {
#ifdef __APPLE__
    const timespec times[2] = {s.st_atimespec, s.st_mtimespec};
#else
    const timespec times[2] = {s.st_atim, s.st_mtim};
#endif
    if (utimensat(AT_FDCWD, p.c_str(), times, AT_SYMLINK_NOFOLLOW) != 0) fail(p);
}

void copy_file(const fs::path& from, const fs::path& to, const struct stat& s) {
#ifdef __APPLE__
    if (clonefile(from.c_str(), to.c_str(), CLONE_NOFOLLOW) == 0) return;
#endif
    const Fd in{open(from.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW)};
    if (in.fd < 0) fail(from);
    const Fd out{open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600)};
    if (out.fd < 0) fail(to);
    bool cloned = false;
#ifndef __APPLE__
    // FICLONE, which old kernel headers do not have. Shares the blocks on btrfs and XFS.
    cloned = ioctl(out.fd, _IOW(0x94, 9, int), in.fd) == 0;
#endif
    static thread_local std::vector<char> buffer(1 << 20);
    while (!cloned) {
        const ssize_t n = read(in.fd, buffer.data(), buffer.size());
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) fail(from);
        if (n == 0) break;
        for (ssize_t done = 0; done < n;) {
            const ssize_t w = write(out.fd, buffer.data() + done, static_cast<size_t>(n - done));
            if (w < 0 && errno != EINTR) fail(to);
            if (w > 0) done += w;
        }
    }
    if (fchmod(out.fd, s.st_mode & 07777) != 0) fail(to);
}

// Where `path` stands in a text, and not only the start of a longer name.
size_t find_path(std::string_view text, const std::string& path, size_t at = 0) {
    for (; at < text.size(); at += path.size()) {
        const void* found = memmem(text.data() + at, text.size() - at, path.data(), path.size());
        if (!found) break;
        at = static_cast<size_t>(static_cast<const char*>(found) - text.data());
        const char next = at + path.size() < text.size() ? text[at + path.size()] : '/';
        if (!std::isalnum(static_cast<unsigned char>(next)) && next != '-' && next != '_' && next != '.') return at;
    }
    return std::string_view::npos;
}

std::string replace_paths(std::string text, const std::vector<std::string>& paths, const std::string& to) {
    for (const auto& from : paths)
        for (size_t at = 0; (at = find_path(text, from, at)) != std::string::npos; at += to.size()) text.replace(at, from.size(), to);
    return text;
}

bool mentions(const fs::path& file, const std::vector<std::string>& paths) {
    const Fd in{open(file.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW)};
    struct stat s {};
    if (in.fd < 0 || fstat(in.fd, &s) != 0 || s.st_size == 0) return false;
    const auto size = static_cast<size_t>(s.st_size);
    void* data = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, in.fd, 0);
    if (data == MAP_FAILED) return false;
    const bool found = std::any_of(paths.begin(), paths.end(), [&](const std::string& p) {
        return find_path({static_cast<const char*>(data), size}, p) != std::string_view::npos;
    });
    munmap(data, size);
    return found;
}

bool starts(const std::string& s, const std::string& with) { return s.compare(0, with.size(), with) == 0; }

// Whether this folder holds nothing but what the build tool makes again when the tests are started.
bool made_again(const fs::path& dir) {
    std::error_code ec;
    const std::string name = dir.filename().string();
    const fs::path parent = folder_of(dir);
    auto beside = [&](const char* f) { return fs::exists(parent / f, ec); };
    auto inside = [&](const char* f) { return fs::exists(dir / f, ec); };
    const bool gradle = beside("build.gradle") || beside("build.gradle.kts");
    if (name == "target")
        return (beside("Cargo.toml") && inside("CACHEDIR.TAG")) || (beside("pom.xml") && inside("classes")) ||
               (inside("streams") && (beside("build.sbt") || fs::exists(folder_of(parent) / "build.sbt", ec)));
    if (name == "build") return gradle && (inside("classes") || inside("tmp"));
    if (name == ".gradle") return gradle || beside("settings.gradle") || beside("settings.gradle.kts");
    if (name == "obj") return inside("project.assets.json");
    if ((name == "Debug" || name == "Release") && parent.filename() == "bin") {
        for (const auto& e : fs::directory_iterator(folder_of(parent), ec))
            if (const auto end = e.path().extension(); end == ".csproj" || end == ".fsproj" || end == ".vbproj") return true;
        return false;
    }
    if (name == ".build") return beside("Package.swift");
    if (name == "_build") return beside("mix.exs");
    return name == ".cache" && parent.filename() == "node_modules";
}

// These only say where something was. Nothing runs from there.
bool records_only(const fs::path& p) {
    for (const char* name : {".git", "__pycache__", "surefire-reports", "maven-status", "gem_make.out", "mkmf.log", "TestResults",
                             ".coverage", "coverage.xml", ".nyc_output", ".eslintcache"})
        if (p.filename() == name) return true;
    std::error_code ec;
    if (p.filename() == "coverage")  // of Jest and others, and not a package of that name
        return fs::exists(p / "coverage-final.json", ec) || fs::exists(p / "clover.xml", ec) || fs::exists(p / "lcov.info", ec);
    // node-gyp. The finished module is loaded from where it is.
    return p.filename() == "build" && fs::exists(folder_of(p) / "binding.gyp", ec);
}

bool in_virtual_environment(const fs::path& file, const fs::path& root) {
    std::error_code ec;
    for (fs::path p = folder_of(file); p != root && p != folder_of(p); p = folder_of(p))
        if (fs::exists(p / "pyvenv.cfg", ec)) return true;
    return false;
}

// Not for paths like "/app", which can also be a part of another path or of a web address.
bool rewrite(const fs::path& file, const std::vector<std::string>& paths, const std::string& to) {
    for (const auto& p : paths)
        if (p.find('/', 1) == std::string::npos) return false;
    std::string text;
    {
        std::ifstream in(file, std::ios::binary);
        text.assign(std::istreambuf_iterator<char>(in), {});
        if (!in || text.find('\0') != std::string::npos) return false;
    }
    const struct stat s = info(file);
    if (chmod(file.c_str(), (s.st_mode & 07777) | 0200) != 0) return false;
    // The file gets a new time on purpose. Python would go on using what it compiled from the old one.
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    return (out << replace_paths(std::move(text), paths, to)) && out.flush() && chmod(file.c_str(), s.st_mode & 07777) == 0;
}

bool within(const fs::path& p, const fs::path& root) {
    return p == root || starts(p.string(), root.string() + "/");
}

std::string readable(std::uintmax_t bytes) {
    return std::to_string((bytes + (1u << 20) - 1) >> 20) + " MB";
}

}  // namespace

bool mounts_need_profile() {
    std::ifstream in("/proc/sys/kernel/apparmor_restrict_unprivileged_userns");
    return geteuid() != 0 && in.get() == '1';
}

fs::path project_root(const fs::path& dir) {
    const fs::path home = env_or_empty("HOME");
    std::error_code ec;
    for (fs::path p = dir; p != folder_of(p) && !fs::equivalent(p, home, ec); p = folder_of(p))
        if (fs::exists(p / ".git", ec)) return p;
    return dir;
}

TreeSize tree_size(const fs::path& root) {
    TreeSize total;
    for (const auto& e : fs::recursive_directory_iterator(root)) {
        ++total.files;
        if (!e.is_symlink() && e.is_regular_file()) total.bytes += e.file_size();
    }
    return total;
}

void copy_tree(const fs::path& from, const fs::path& to) {
    std::map<std::pair<dev_t, ino_t>, fs::path> linked;
    std::vector<std::pair<fs::path, struct stat>> folders{{to, info(from)}};
    fs::create_directories(to);
    for (const auto& e : fs::recursive_directory_iterator(from)) {
        if (interrupted()) return;
        const struct stat s = info(e.path());
        const fs::path target = to / e.path().lexically_relative(from);
        if (S_ISDIR(s.st_mode)) {
            fs::create_directory(target);
            folders.emplace_back(target, s);
        } else if (S_ISLNK(s.st_mode)) {
            fs::create_symlink(fs::read_symlink(e.path()), target);
            set_times(target, s);
        } else if (S_ISREG(s.st_mode)) {
            if (s.st_nlink > 1) {
                const auto [first, fresh] = linked.try_emplace({s.st_dev, s.st_ino}, target);
                if (!fresh) {
                    fs::create_hard_link(first->second, target);
                    continue;
                }
            }
            copy_file(e.path(), target, s);
            set_times(target, s);
        }
    }
    // Last, because every new file changes them. We must be able to delete the copy.
    for (auto it = folders.rbegin(); it != folders.rend(); ++it) {
        if (chmod(it->first.c_str(), (it->second.st_mode & 07777) | 0700) != 0) fail(it->first);
        set_times(it->first, it->second);
    }
}

std::string file_mentioning(const fs::path& root, const std::vector<std::string>& paths) {
    for (fs::recursive_directory_iterator it(root), end; it != end; ++it) {
        if (records_only(it->path())) {
            it.disable_recursion_pending();
            continue;
        }
        bool found = false;
        if (it->is_symlink()) {
            const std::string target = fs::read_symlink(it->path()).string();
            found = std::any_of(paths.begin(), paths.end(), [&](const auto& p) { return find_path(target, p) == 0; });
        } else if (it->is_regular_file()) {
            found = mentions(it->path(), paths);
        }
        if (found) return it->path().lexically_relative(root).string();
        if (interrupted()) break;
    }
    return {};
}

std::string detach(const fs::path& copy, const std::vector<std::string>& paths, std::vector<std::string>& left_out, bool cmake_again) {
    for (fs::recursive_directory_iterator it(copy), end; it != end; ++it) {
        if (interrupted()) break;
        const fs::path path = it->path();
        const std::string name = path.lexically_relative(copy).string();
        if (records_only(path)) {
            it.disable_recursion_pending();
        } else if (it->is_symlink()) {
            const std::string target = fs::read_symlink(path).string(), now = replace_paths(target, paths, copy.string());
            if (now == target) continue;
            fs::remove(path);
            fs::create_symlink(now, path);
        } else if (it->is_directory()) {
            if (!made_again(path) && !(cmake_again && fs::exists(path / "CMakeCache.txt"))) continue;
            it.disable_recursion_pending();
            if (file_mentioning(path, paths).empty()) continue;
            fs::remove_all(path);
            left_out.push_back(name);
        } else if (it->is_regular_file() && mentions(path, paths)) {
            if (!in_virtual_environment(path, copy) || !rewrite(path, paths, copy.string())) return name;
        }
    }
    return {};
}

std::string pointing_environment(const fs::path& env, const std::vector<std::string>& paths) {
    std::error_code ec;
    for (const auto& python : fs::directory_iterator(env / "lib", ec))
        for (const auto& e : fs::directory_iterator(python.path() / "site-packages", ec)) {
            const auto end = e.path().extension();
            if ((end == ".pth" || end == ".egg-link" || end == ".py") && mentions(e.path(), paths)) return e.path().filename().string();
        }
    return {};
}

TreeState tree_state(const fs::path& root) {
    TreeState out;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        struct stat s {};
        if (it->path().filename() == ".git") {
            it.disable_recursion_pending();
            continue;
        }
        if (lstat(it->path().c_str(), &s) != 0) continue;
#ifdef __APPLE__
        const timespec time = s.st_mtimespec;
#else
        const timespec time = s.st_mtim;
#endif
        // The time of a folder says no more than the files in it.
        out[it->path().lexically_relative(root).string()] =
            S_ISDIR(s.st_mode) ? std::to_string(s.st_mode)
                               : std::to_string(s.st_mode) + " " + std::to_string(s.st_size) + " " + std::to_string(time.tv_sec) + "." + std::to_string(time.tv_nsec);
        if (interrupted()) break;
    }
    return out;
}

std::pair<size_t, std::string> changed_files(const TreeState& before, const TreeState& after) {
    std::pair<size_t, std::string> out{0, ""};
    auto note = [&](const std::string& name) {
        if (!out.first++) out.second = name;
    };
    for (const auto& [name, state] : before)
        if (const auto now = after.find(name); now == after.end() || now->second != state) note(name);
    for (const auto& [name, state] : after)
        if (!before.count(name)) note(name);
    return out;
}

Copies::Copies(const fs::path& dir, const fs::path& scratch, int count, bool cmake_again)
    : root_(project_root(dir)) {
    std::error_code ec;
    if (const fs::path real = fs::canonical(scratch, ec); within(ec ? scratch : real, root_)) {
        problem_ = "the temporary folder is inside the project";
        return;
    }
    spellings_ = {root_.string()};
    // The shell may have come here through a link.
    if (const fs::path pwd = env_or_empty("PWD"); pwd.is_absolute()) {
        const std::string below = dir.string().substr(root_.string().size());
        const std::string shown = pwd.string();
        if (shown != dir.string() && fs::equivalent(pwd, dir, ec) && shown.size() > below.size() &&
            shown.compare(shown.size() - below.size(), below.size(), below) == 0)
            spellings_.push_back(shown.substr(0, shown.size() - below.size()));
    }
#ifdef __APPLE__
    // /var, /tmp and /etc are links into /private there.
    if (starts(root_.string(), "/private/")) spellings_.push_back(root_.string().substr(8));
#endif
    try {
        const TreeSize size = tree_size(root_);
        const std::uintmax_t need = size.bytes * static_cast<unsigned>(count);
        if (const auto free = fs::space(scratch).available; need > free / 10 * 9) {
            problem_ = std::to_string(count) + " copies need " + readable(need) + " and " +
                       folder_of(scratch).string() + " has " + readable(free) + " free";
            return;
        }
        for (int i = 1; i <= count; ++i) {
            // Short names: a Unix socket in a test has about 100 bytes for its path.
            const fs::path job = scratch / std::to_string(i);
            folders_.push_back(job / "copy");
            temps_.push_back(job / "tmp");
            fs::create_directories(job / "tmp");
            copy_tree(root_, folders_.back());
            if (interrupted()) return;
            places_.push_back({root_, folders_.back(), dir, true});
        }
    } catch (const std::exception& e) {
        problem_ = std::string("the project could not be copied: ") + e.what();
        places_.clear();
        return;
    }
    const RunResult test = run_process({"true"}, {}, std::chrono::seconds(10), &places_[0]);
    if (test.started && test.exit_code == 0) return;

    // Only the plain copies are left. They have another path, so nothing may point back.
    try {
        for (const auto& folder : folders_) {
            left_out_.clear();
            if (const std::string file = detach(folder, spellings_, left_out_, cmake_again); !file.empty()) {
                for (fs::path p = folder_of(folder / file); p != folder && cmake_build_.empty(); p = folder_of(p))
                    if (fs::exists(p / "CMakeCache.txt")) cmake_build_ = p.lexically_relative(folder / dir.lexically_relative(root_)).string();
                problem_ = full_name(file) + " contains the path of this folder, so a copy would test the original";
                places_.clear();
                return;
            }
        }
    } catch (const std::exception& e) {
        problem_ = std::string("the copy could not be separated from the project: ") + e.what();
        places_.clear();
        return;
    }
    for (size_t i = 0; i < places_.size(); ++i)
        places_[i] = {root_, folders_[i], folders_[i] / dir.lexically_relative(root_), false};
}

bool Copies::covers(const fs::path& original) const { return within(original, root_); }

fs::path Copies::inside(size_t i, const fs::path& original) const {
    return covers(original) ? folders_[i] / original.lexically_relative(root_) : original;
}

std::string Copies::moved(size_t i, std::string text) const {
    return replace_paths(std::move(text), spellings_, folders_[i].string());
}

std::vector<std::string> Copies::command(size_t i, std::vector<std::string> command) const {
    if (!places_[i].mounted)
        for (auto& arg : command) arg = moved(i, arg);
    return command;
}

EnvChanges Copies::env(size_t i, EnvChanges changes, bool own_temp) const {
    if (!places_[i].mounted) {
        for (char** e = environ; *e; ++e) {
            const std::string entry = *e;
            const size_t cut = entry.find('=');
            if (cut == std::string::npos || changes.count(entry.substr(0, cut))) continue;
            const std::string value = entry.substr(cut + 1), now = moved(i, value);
            if (now != value) changes[entry.substr(0, cut)] = now;
        }
        changes["PWD"] = places_[i].cwd.string();
    }
    if (own_temp) changes["TMPDIR"] = temps_[i].string();
    return changes;
}

}  // namespace rse
