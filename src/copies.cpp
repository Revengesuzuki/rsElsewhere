#include "copies.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <map>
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

bool mentions(const fs::path& file, const std::vector<std::string>& paths) {
    const Fd in{open(file.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW)};
    struct stat s {};
    if (in.fd < 0 || fstat(in.fd, &s) != 0 || s.st_size == 0) return false;
    const auto size = static_cast<size_t>(s.st_size);
    void* data = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, in.fd, 0);
    if (data == MAP_FAILED) return false;
    const bool found = std::any_of(paths.begin(), paths.end(), [&](const std::string& p) {
        return memmem(data, size, p.data(), p.size()) != nullptr;
    });
    munmap(data, size);
    return found;
}

bool starts(const std::string& s, const std::string& with) { return s.compare(0, with.size(), with) == 0; }

bool within(const fs::path& p, const fs::path& root) {
    return p == root || starts(p.string(), root.string() + "/");
}

std::string readable(std::uintmax_t bytes) {
    return std::to_string((bytes + (1u << 20) - 1) >> 20) + " MB";
}

}  // namespace

fs::path project_root(const fs::path& dir) {
    const std::string home = env_or_empty("HOME");
    for (fs::path p = dir; p != p.parent_path() && p != home; p = p.parent_path())
        if (fs::exists(p / ".git")) return p;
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
        const std::string name = it->path().filename().string();
        // These only record where something was. Nothing runs from there.
        if (name == ".git" || name == "__pycache__" || name == "surefire-reports" || name == "maven-status") {
            it.disable_recursion_pending();
            continue;
        }
        bool found = false;
        if (it->is_symlink()) {
            const std::string target = fs::read_symlink(it->path()).string();
            found = std::any_of(paths.begin(), paths.end(), [&](const auto& p) { return starts(target, p); });
        } else if (it->is_regular_file()) {
            found = mentions(it->path(), paths);
        }
        if (found) return it->path().lexically_relative(root).string();
        if (interrupted()) break;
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

Copies::Copies(const fs::path& dir, const fs::path& scratch, int count)
    : root_(project_root(dir)) {
    if (within(scratch, root_)) {
        problem_ = "the temporary folder is inside the project";
        return;
    }
    spellings_ = {root_.string()};
    // The shell may have come here through a link.
    if (const fs::path pwd = env_or_empty("PWD"); pwd.is_absolute()) {
        std::error_code ec;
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
                       scratch.parent_path().string() + " has " + readable(free) + " free";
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
    if (const std::string file = file_mentioning(root_, spellings_); !file.empty()) {
        problem_ = file + " contains the path of this folder, so a copy would test the original";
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
    const std::string to = folders_[i].string();
    for (const auto& from : spellings_)
        for (size_t at = 0; (at = text.find(from, at)) != std::string::npos;) {
            const char next = at + from.size() < text.size() ? text[at + from.size()] : '/';
            const bool whole = !std::isalnum(static_cast<unsigned char>(next)) && next != '-' && next != '_' && next != '.';
            if (whole) text.replace(at, from.size(), to);
            at += whole ? to.size() : from.size();
        }
    return text;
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
