#include "process.hpp"

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <stdexcept>
#include <sys/file.h>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>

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
std::string find_program(const std::string& name) {
    if (name.find('/') != std::string::npos) return name;
    std::string path = env_or_empty("PATH");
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
}

bool interrupted() { return g_stop != 0; }

RunResult run_process(const std::vector<std::string>& argv, const EnvChanges& env,
                      std::chrono::milliseconds timeout) {
    using clock = std::chrono::steady_clock;
    RunResult result;
    const std::string program = argv.empty() ? "" : find_program(argv[0]);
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

    int out[2];
    if (pipe(out) != 0) throw std::system_error(errno, std::generic_category(), "pipe");
    fcntl(out[0], F_SETFD, FD_CLOEXEC);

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
        // A background process group must not read the terminal.
        int null = open("/dev/null", O_RDONLY);
        if (null >= 0) dup2(null, STDIN_FILENO);
        dup2(out[1], STDOUT_FILENO);
        dup2(out[1], STDERR_FILENO);
        if (out[1] > 2) close(out[1]);
        execve(program.c_str(), arg_ptrs.data(), env_ptrs.data());
        _exit(errno == ENOENT ? 127 : 126);
    }
    setpgid(pid, pid);
    close(out[1]);

    // Waits for the command itself. A daemon it leaves behind (Gradle, for one)
    // may keep the pipe open for hours, so end of file is not the signal to stop.
    char buf[65536];
    int status = 0;
    bool exited = false, eof = false, term_sent = false;
    clock::time_point kill_at{};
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
        if (!exited && !term_sent && (interrupted() || now - begin > timeout)) {
            (interrupted() ? result.interrupted : result.timed_out) = true;
            kill(-pid, SIGTERM);
            term_sent = true;
            kill_at = now + std::chrono::seconds(5);
        }
        if (!exited && term_sent && now > kill_at) kill(-pid, SIGKILL);
    }
    close(out[0]);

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
    std::error_code ignored;
    std::filesystem::remove_all(path_, ignored);
}

}  // namespace rse
