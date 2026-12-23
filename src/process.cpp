#include "process.hpp"

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <stdexcept>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>
#ifdef __linux__
#include <sched.h>
#include <sys/mount.h>
#endif

extern char** environ;

namespace rse {
namespace {

volatile std::sig_atomic_t g_stop = 0;
void on_signal(int) { g_stop = 1; }

std::vector<std::string> build_env(const EnvChanges& changes) {
    std::vector<std::string> out;
    for (char** e = environ; *e; ++e) {
        std::string entry = *e;
        if (!changes.count(entry.substr(0, entry.find('=')))) out.push_back(std::move(entry));
    }
    for (const auto& [name, value] : changes)
        if (value) out.push_back(name + "=" + *value);
    return out;
}

std::vector<char*> pointers(std::vector<std::string>& strings) {
    std::vector<char*> out;
    for (auto& s : strings) out.push_back(s.data());
    out.push_back(nullptr);
    return out;
}

// execvpe is a GNU extension, so look the program up ourselves.
std::string find_program(const std::string& name, std::string path) {
    if (name.find('/') != std::string::npos) return name;
    for (size_t start = 0; start <= path.size();) {
        size_t end = path.find(':', start);
        if (end == std::string::npos) end = path.size();
        std::string dir = path.substr(start, end - start);
        std::string candidate = (dir.empty() ? "." : dir) + "/" + name;
        if (access(candidate.c_str(), X_OK) == 0 && !std::filesystem::is_directory(candidate)) return candidate;
        start = end + 1;
    }
    return {};
}

bool write_file(const char* path, const char* text) {
    const int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    const auto size = static_cast<ssize_t>(std::strlen(text));
    const bool ok = write(fd, text, static_cast<size_t>(size)) == size;
    close(fd);
    return ok;
}

// Prepared before fork, because nothing may allocate after it.
struct Entry {
    std::string root, copy, cwd, uid_map, gid_map;
    struct stat expected {};
    bool mounted;

    explicit Entry(const Place& p)
        : root(p.root.string()), copy(p.copy.string()), cwd(p.cwd.string()),
          uid_map(std::to_string(geteuid()) + " " + std::to_string(geteuid()) + " 1"),
          gid_map(std::to_string(getegid()) + " " + std::to_string(getegid()) + " 1"), mounted(p.mounted) {
        stat(copy.c_str(), &expected);
    }

    // In the child. The mount is private to it and goes away with it.
    bool enter() const {
#ifdef __linux__
        if (mounted) {
            if (unshare(CLONE_NEWNS) != 0) {
                if (unshare(CLONE_NEWUSER | CLONE_NEWNS) != 0) return false;
                write_file("/proc/self/setgroups", "deny");
                if (!write_file("/proc/self/uid_map", uid_map.c_str()) || !write_file("/proc/self/gid_map", gid_map.c_str()))
                    return false;
            }
            if (mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr) != 0) return false;
            if (mount(copy.c_str(), root.c_str(), nullptr, MS_BIND, nullptr) != 0) return false;
            struct stat seen {};
            if (stat(root.c_str(), &seen) != 0 || seen.st_ino != expected.st_ino || seen.st_dev != expected.st_dev)
                return false;
        }
#else
        if (mounted) return false;
#endif
        return chdir(cwd.c_str()) == 0;
    }
};

std::mutex g_fork;

}  // namespace

std::string env_or_empty(const char* name) {
    const char* v = std::getenv(name);
    return v ? v : "";
}

void install_signal_handlers() {
    struct sigaction sa {};
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGHUP, &sa, nullptr);
}

bool interrupted() { return g_stop != 0; }

#ifdef __linux__
int usable_cpus() {
    cpu_set_t set;
    return sched_getaffinity(0, sizeof set, &set) == 0 ? CPU_COUNT(&set) : 0;
}

// Runs between fork and exec.
static bool keep_one_cpu() {
    cpu_set_t set, one;
    if (sched_getaffinity(0, sizeof set, &set) != 0) return false;
    CPU_ZERO(&one);
    for (int i = 0; i < CPU_SETSIZE; ++i) {
        if (!CPU_ISSET(i, &set)) continue;
        CPU_SET(i, &one);
        break;
    }
    return sched_setaffinity(0, sizeof one, &one) == 0;
}
#else
int usable_cpus() { return 0; }
static bool keep_one_cpu() { return false; }
#endif

RunResult run_process(const std::vector<std::string>& argv, const EnvChanges& env,
                      std::chrono::milliseconds timeout, const Place* place, bool one_cpu) {
    using clock = std::chrono::steady_clock;
    RunResult result;
    const auto changed = env.find("PATH");
    const std::string path = changed != env.end() && changed->second ? *changed->second : env_or_empty("PATH");
    const std::string program = argv.empty() ? "" : find_program(argv[0], path);
    if (program.empty()) {
        result.started = false;
        result.exit_code = 127;
        return result;
    }

    // Everything that allocates happens before fork.
    auto args = argv;
    auto env_strings = build_env(env);
    auto arg_ptrs = pointers(args);
    auto env_ptrs = pointers(env_strings);

    std::optional<Entry> entry;
    if (place) entry.emplace(*place);

    int out[2];
    std::unique_lock lock(g_fork);  // no other child may inherit the pipe
    if (pipe(out) != 0) throw std::system_error(errno, std::generic_category(), "pipe");
    fcntl(out[0], F_SETFD, FD_CLOEXEC);
    fcntl(out[1], F_SETFD, FD_CLOEXEC);

    const auto begin = clock::now();
    const pid_t pid = fork();
    if (pid < 0) {
        int e = errno;
        close(out[0]);
        close(out[1]);
        throw std::system_error(e, std::generic_category(), "fork");
    }
    if (pid == 0) {
        setpgid(0, 0);
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        if (entry && !entry->enter()) _exit(125);
        if (one_cpu && !keep_one_cpu()) _exit(125);
        // A background process group must not read the terminal.
        int null = open("/dev/null", O_RDONLY);
        if (null >= 0) dup2(null, STDIN_FILENO);
        dup2(out[1], STDOUT_FILENO);
        dup2(out[1], STDERR_FILENO);
        execve(program.c_str(), arg_ptrs.data(), env_ptrs.data());
        _exit(errno == ENOENT ? 127 : 126);
    }
    setpgid(pid, pid);
    close(out[1]);
    lock.unlock();

    // Waits for the command itself. A daemon it leaves behind (Gradle, for one)
    // may keep the pipe open for hours, so end of file is not the signal to stop.
    char buf[65536];
    int status = 0;
    bool exited = false, eof = false;
    int signals = 0;
    clock::time_point next_signal{};
    while (true) {
        if (!exited) {
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid || (w < 0 && errno == ECHILD)) exited = true;
        }
        pollfd p{out[0], POLLIN, 0};
        int ready = eof ? 0 : poll(&p, 1, exited ? 0 : 50);
        if (eof && !exited) usleep(20000);
        if (ready > 0) {
            ssize_t n = read(out[0], buf, sizeof buf);
            if (n > 0) result.output.append(buf, static_cast<size_t>(n));
            else if (n == 0) eof = true;
        } else if (exited) {
            break;
        }

        const auto now = clock::now();
        if (!exited && !signals && (interrupted() || now - begin > timeout)) {
            (interrupted() ? result.interrupted : result.timed_out) = true;
            next_signal = now;
        }
        if (!exited && (result.interrupted || result.timed_out) && now >= next_signal) {
            // Swift runs the tests in a group of their own and only passes on an interrupt.
            kill(-pid, signals == 0 ? SIGINT : signals == 1 ? SIGTERM : SIGKILL);
            next_signal = now + std::chrono::seconds(signals++ == 0 ? 2 : 5);
        }
    }
    close(out[0]);
    // It would go on writing to the copy that the next country gets.
    if (place) kill(-pid, SIGKILL);

    result.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    result.elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - begin);
    return result;
}

FolderLock::FolderLock(const std::filesystem::path& dir) : fd_(open(dir.c_str(), O_RDONLY | O_CLOEXEC)) {
    // Some network drives cannot lock. That is no reason to refuse to run.
    if (fd_ >= 0 && flock(fd_, LOCK_EX | LOCK_NB) != 0) taken_ = errno == EWOULDBLOCK;
}

FolderLock::~FolderLock() {
    if (fd_ >= 0) close(fd_);
}

TempDir::TempDir() {
    std::string tmpl = (std::filesystem::temp_directory_path() / "rselsewhere-XXXXXX").string();
    if (!mkdtemp(tmpl.data())) throw std::system_error(errno, std::generic_category(), "mkdtemp");
    path_ = tmpl;
}

TempDir::~TempDir() {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::remove_all(path_, ec);
    if (!ec) return;
    // A test left a read-only folder in its copy.
    std::error_code ignored;
    chmod(path_.c_str(), 0700);
    for (fs::recursive_directory_iterator it(path_, ignored), end; !ignored && it != end; it.increment(ignored))
        if (it->symlink_status(ec).type() == fs::file_type::directory) chmod(it->path().c_str(), 0700);
    fs::remove_all(path_, ignored);
}

}  // namespace rse
