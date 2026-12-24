// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "go_clock.hpp"

#include <fstream>
#include <iterator>
#include <sstream>
#include <vector>

namespace fs = std::filesystem;

namespace rse {
namespace {

// Go asks the kernel for the time and not the C library, so its own source has to
// change. "go build -overlay" takes other files in place of those of the standard
// library, and the installed Go stays as it is. The offset is read when a program
// starts, so nothing is compiled again for another date.
struct Change {
    const char* file;  // below GOROOT/src
    const char* old;   // has to be there exactly once, or this Go is not known. Empty: add at the end
    const char* text;
};

constexpr const char* kStart = R"go(		envs[i] = gostring(argv_index(argv, argc+1+i))
	}
	rselsewhereStart()
}

// Seconds rselsewhere adds to the date. Set before any goroutine runs, only read later.
var rselsewhereOffset int64

func rselsewhereStart() {
	const key = "RSELSEWHERE_CLOCK="
	for _, s := range envs {
		if len(s) <= len(key) || s[:len(key)] != key {
			continue
		}
		s = s[len(key):]
		minus := s[0] == '-'
		if minus {
			s = s[1:]
		}
		n := int64(0)
		for i := 0; i < len(s); i++ {
			if s[i] < '0' || s[i] > '9' || n > 1<<33 {
				return
			}
			n = n*10 + int64(s[i]-'0')
		}
		if minus {
			n = -n
		}
		rselsewhereOffset = n
		return
	}
}

//go:linkname os_rselsewhereOffset os.rselsewhereOffset
func os_rselsewhereOffset() int64 { return rselsewhereOffset }
)go";

constexpr const char* kSeen = R"go(
func rselsewhereMove(times ...*syscall.Timespec) {
	by := syscall.NsecToTimespec(rselsewhereOffset() * 1e9)
	for _, t := range times {
		t.Sec += by.Sec
	}
}

// Tells rselsewhere that this program has the new date.
func init() {
	path, ok := syscall.Getenv("RSELSEWHERE_CLOCK_SEEN")
	args := runtime_args()
	if !ok || len(args) == 0 {
		return
	}
	fd, err := syscall.Open(path, syscall.O_WRONLY|syscall.O_CREAT|syscall.O_APPEND|syscall.O_CLOEXEC, 0600)
	if err == nil {
		syscall.Write(fd, []byte("go "+args[0]+"\n"))
		syscall.Close(fd)
	}
}

func fillFileStatFromSys()go";

constexpr Change kChanges[] = {
    {"runtime/runtime1.go", R"go(		envs[i] = gostring(argv_index(argv, argc+1+i))
	}
}
)go", kStart},
    {"runtime/timestub.go", R"go(	sec, nsec = walltime()
)go", R"go(	sec, nsec = walltime()
	sec += rselsewhereOffset
)go"},
    {"runtime/time_linux_amd64.s", R"go(	MOVQ	16(SP), AX	// realtime sec
)go", R"go(	MOVQ	16(SP), AX	// realtime sec
	ADDQ	runtime·rselsewhereOffset(SB), AX
)go"},
    {"os/file_posix.go", R"go(syscall.NsecToTimespec(t.UnixNano()))go", R"go(syscall.NsecToTimespec(t.UnixNano() - rselsewhereOffset()*1e9))go"},
    {"os/file_posix.go", "", R"go(
func rselsewhereOffset() int64 // in package runtime
)go"},
    {"os/stat_linux.go", R"go(	fs.modTime = time.Unix(fs.sys.Mtim.Unix())
)go", R"go(	rselsewhereMove(&fs.sys.Atim, &fs.sys.Mtim, &fs.sys.Ctim)
	fs.modTime = time.Unix(fs.sys.Mtim.Unix())
)go"},
    {"os/stat_linux.go", R"go(
func fillFileStatFromSys()go", kSeen},
    {"os/stat_darwin.go", R"go(	fs.modTime = time.Unix(fs.sys.Mtimespec.Unix())
)go", R"go(	rselsewhereMove(&fs.sys.Atimespec, &fs.sys.Mtimespec, &fs.sys.Ctimespec, &fs.sys.Birthtimespec)
	fs.modTime = time.Unix(fs.sys.Mtimespec.Unix())
)go"},
    {"os/stat_darwin.go", R"go(
func fillFileStatFromSys()go", kSeen},
};

std::string read_text(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

std::string quoted(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + '"';
}

// Returns why this version of Go cannot be changed, or empty.
std::string write_overlay(const std::string& root, const fs::path& folder) {
    std::string json, name;
    std::string text;
    auto finish = [&] {
        if (name.empty()) return;
        std::string copy = name;
        for (char& c : copy)
            if (c == '/') c = '_';
        std::ofstream(folder / copy, std::ios::binary) << text;
        json += (json.empty() ? "" : ",\n") + quoted(root + "/src/" + name) + ": " + quoted((folder / copy).string());
    };
    for (const Change& c : kChanges) {
        if (name != c.file) {
            finish();
            name = c.file;
            text = read_text(root + "/src/" + name);
        }
        const std::string old = c.old;
        if (old.empty()) {
            text += c.text;
            continue;
        }
        const size_t at = text.find(old);
        if (at == std::string::npos || text.find(old, at + 1) != std::string::npos)
            return "the date cannot be changed in this version of Go. It works with 1.21 to 1.27";
        text.replace(at, old.size(), c.text);
    }
    finish();
    std::ofstream(folder / "overlay.json", std::ios::binary) << "{\"Replace\": {\n" << json << "\n}}\n";
    return {};
}

}  // namespace

std::string go_clock(const std::vector<std::string>& command, const fs::path& scratch, EnvChanges& env) {
    const RunResult asked = run_process({"go", "env", "GOROOT", "GOFLAGS", "GOMODCACHE", "GOVERSION"}, {}, std::chrono::seconds(300));
    if (!asked.started || asked.exit_code != 0) return "could not run a check with go";
    std::istringstream lines(asked.output);
    std::string root, flags, modules, version;
    std::getline(lines, root) && std::getline(lines, flags) && std::getline(lines, modules) && std::getline(lines, version);

    bool own_overlay = flags.find("-overlay") != std::string::npos;
    for (const auto& arg : command) own_overlay |= arg.find("-overlay") != std::string::npos;
    if (own_overlay) return "the command uses -overlay itself, and Go takes only one";

    const fs::path folder = scratch / "go-clock";
    // Go does not let anybody replace files of a version that it downloaded by itself.
    // Under another name it does.
    const bool downloaded = !modules.empty() && root.rfind(modules + "/", 0) == 0;
    const std::string seen_as = downloaded ? (folder / "goroot").string() : root;
    if (!fs::exists(folder / "overlay.json")) {
        fs::create_directories(folder);
        std::error_code ec;
        if (downloaded) fs::create_directory_symlink(root, folder / "goroot", ec);
        if (std::string why = write_overlay(seen_as, folder); !why.empty()) return why;
    }
    if (downloaded) {
        env["GOROOT"] = seen_as;
        env["PATH"] = seen_as + "/bin:" + env_or_empty("PATH");
        env["GOTOOLCHAIN"] = version + "+auto";
    }
    env["GOFLAGS"] = flags + (flags.empty() ? "" : " ") + "'-overlay=" + (folder / "overlay.json").string() + "' -count=1";
    return {};
}

}  // namespace rse
