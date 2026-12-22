#include "settings.hpp"

#include <algorithm>
#include <clocale>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <locale.h>
#include <sstream>
#ifdef __APPLE__
#include <xlocale.h>
#endif

namespace fs = std::filesystem;

namespace rse {
namespace {

std::string g_self;

// 15 January and 15 July 2027, so both halves of a DST year count.
constexpr std::time_t kWinter = 1799971200, kSummer = 1815609600;

constexpr const char* kJavaProbe = R"(import java.util.*;
public class RsProbe {
    static String or(String s) { return s.isEmpty() ? "-" : s; }
    public static void main(String[] a) {
        Locale l = Locale.getDefault();
        TimeZone z = TimeZone.getDefault();
        System.out.println("probe " + or(l.getLanguage()) + " " + or(l.getCountry()) + " "
            + z.getOffset(1799971200000L) / 60000 + " " + z.getOffset(1815609600000L) / 60000);
    }
}
)";

constexpr const char* kJsProbe =
    "const o=Intl.DateTimeFormat().resolvedOptions(),l=new Intl.Locale(o.locale),"
    "f=s=>-new Date(s*1000).getTimezoneOffset();"
    "console.log('probe',l.language,l.region||'-',f(1799971200),f(1815609600))";

constexpr const char* kPythonProbe =
    "import locale,datetime as d\n"
    "try: n=locale.setlocale(locale.LC_ALL,'')\n"
    "except locale.Error: n='C'\n"
    "p=(n.split('.')[0].split('@')[0]+'_-').split('_')\n"
    "f=lambda s:int(d.datetime.fromtimestamp(s,d.timezone.utc).astimezone().utcoffset().total_seconds()//60)\n"
    "print('probe',p[0],p[1],f(1799971200),f(1815609600))\n";

struct Seen {
    std::string language, region;
    int winter = 0, summer = 0;
};

std::optional<Seen> parse_probe(const std::string& output) {
    std::istringstream lines(output);
    lines.imbue(std::locale::classic());
    for (std::string line; std::getline(lines, line);) {
        std::istringstream words(line);
        words.imbue(std::locale::classic());
        std::string tag;
        Seen s;
        if (!(words >> tag >> s.language >> s.region >> s.winter >> s.summer) || tag != "probe") continue;
        // Java before 17 still answers with the old codes.
        if (s.language == "iw") s.language = "he";
        if (s.language == "in") s.language = "id";
        return s;
    }
    return std::nullopt;
}

std::optional<Seen> run_probe(const std::vector<std::string>& argv, const EnvChanges& env) {
    RunResult r = run_process(argv, env, std::chrono::seconds(60));
    if (!r.started || r.exit_code != 0) return std::nullopt;
    return parse_probe(r.output);
}

std::string base_name(const std::string& path) { return path.substr(path.find_last_of('/') + 1); }

bool has_token(const std::vector<std::string>& command, std::initializer_list<std::string_view> names) {
    // "sh -c 'cd app && npm test'" arrives as one argument, so look inside too.
    for (const auto& arg : command) {
        std::istringstream words(arg);
        for (std::string w; words >> w;)
            for (auto n : names)
                if (base_name(w) == n) return true;
    }
    return false;
}

int offset_minutes(std::time_t t) {
    std::tm local{};
    localtime_r(&t, &local);
    return static_cast<int>(local.tm_gmtoff / 60);
}

bool zone_exists(const std::string& zone) {
    std::string dir = env_or_empty("TZDIR");
    return fs::exists(fs::path(dir.empty() ? "/usr/share/zoneinfo" : dir) / zone);
}

bool system_has(const std::string& name) {
    locale_t l = newlocale(LC_ALL_MASK, name.c_str(), static_cast<locale_t>(nullptr));
    if (!l) return false;
    freelocale(l);
    return true;
}

}  // namespace

std::string_view language_name(Language l) {
    switch (l) {
        case Language::java: return "Java";
        case Language::javascript: return "JavaScript";
        case Language::python: return "Python";
        case Language::cpp: return "C++";
        case Language::other: break;
    }
    return "other";
}

std::optional<Language> parse_language(std::string_view s) {
    if (s == "java") return Language::java;
    if (s == "js" || s == "javascript" || s == "ts" || s == "typescript") return Language::javascript;
    if (s == "python") return Language::python;
    if (s == "cpp" || s == "c++" || s == "c") return Language::cpp;
    if (s == "other") return Language::other;
    return std::nullopt;
}

Language detect_language(const std::vector<std::string>& cmd, const fs::path& dir) {
    if (has_token(cmd, {"mvn", "mvnw", "mvnd", "gradle", "gradlew", "java", "ant"})) return Language::java;
    if (has_token(cmd, {"npm", "npx", "yarn", "pnpm", "node", "bun", "bunx", "deno", "jest", "vitest", "mocha"}))
        return Language::javascript;
    if (has_token(cmd, {"python", "python3", "pytest", "py.test", "tox", "nox", "poetry", "uv", "hatch"}))
        return Language::python;
    if (has_token(cmd, {"ctest", "cmake", "ninja", "meson"})) return Language::cpp;

    auto has = [&](const char* f) { return fs::exists(dir / f); };
    if (has("pom.xml") || has("build.gradle") || has("build.gradle.kts")) return Language::java;
    if (has("package.json")) return Language::javascript;
    if (has("pyproject.toml") || has("setup.py")) return Language::python;
    if (has("CMakeLists.txt") || has("meson.build") || has("CTestTestfile.cmake")) return Language::cpp;
    return Language::other;
}

const LocaleStore::Entry& LocaleStore::get(const std::string& name) {
    if (auto it = known_.find(name); it != known_.end()) return it->second;
    Entry e;
    if (system_has(name + ".UTF-8")) {
        e.available = true;
    } else {
        // localedef only writes where we point it, and needs no root for that.
        fs::path dir = dir_ / "locales" / name;
        fs::create_directories(dir);
        run_process({"localedef", "-i", name, "-f", "UTF-8", (dir / (name + ".UTF-8")).string()}, {},
                    std::chrono::seconds(60));
        if (fs::exists(dir / (name + ".UTF-8") / "LC_CTYPE")) {
            e.available = true;
            e.locpath = dir.string();
        }
    }
    return known_.emplace(name, e).first->second;
}

EnvChanges settings_env(Language lang, const Country& c, Parts parts, LocaleStore& locales) {
    EnvChanges env;
    if (parts.zone) env["TZ"] = c.zone;
    if (parts.language) {
        const std::string name = c.posix_locale();
        env["LC_ALL"] = name + ".UTF-8";
        env["LANG"] = name + ".UTF-8";
        env["LANGUAGE"] = std::nullopt;
        const auto& entry = locales.get(name);
        if (!entry.locpath.empty()) env["LOCPATH"] = entry.locpath;
        if (lang == Language::java) {
            // Works even where the system lacks the locale. Keep what the user already set.
            std::string options = env_or_empty("JAVA_TOOL_OPTIONS");
            if (!options.empty()) options += ' ';
            env["JAVA_TOOL_OPTIONS"] = options + "-Duser.language=" + c.language + " -Duser.country=" + c.code;
        }
    }
    return env;
}

std::string probe(Language lang, const std::vector<std::string>& command, const Country& c, Parts parts,
                  const EnvChanges& env, const fs::path& scratch) {
    if (parts.zone && !zone_exists(c.zone)) return "no time zone data for " + c.zone;

    std::vector<std::string> argv;
    if (lang == Language::java) {
        fs::path source = scratch / "RsProbe.java";
        if (!fs::exists(source)) std::ofstream(source) << kJavaProbe;
        std::string home = env_or_empty("JAVA_HOME");
        argv = {home.empty() ? "java" : home + "/bin/java", source.string()};
    } else if (lang == Language::javascript) {
        if (has_token(command, {"deno"})) argv = {"deno", "eval", kJsProbe};
        else if (has_token(command, {"bun", "bunx"})) argv = {"bun", "-e", kJsProbe};
        else argv = {"node", "-e", kJsProbe};
    } else if (lang == Language::python) {
        std::string exe = "python3";
        if (!command.empty() && base_name(command[0]).rfind("python", 0) == 0) exe = command[0];
        argv = {exe, "-c", kPythonProbe};
    } else {
        argv = {g_self, "--self-probe"};
    }

    auto seen = run_probe(argv, env);
    if (!seen) return "could not run a check with " + base_name(argv[0]);
    if (parts.language && (seen->language != c.language || seen->region != c.code)) {
        std::string got = seen->language + "_" + seen->region;
        return base_name(argv[0]) + " still sees " + got + " instead of " + c.posix_locale();
    }
    if (parts.zone) {
        // Runtimes rename zones (Asia/Katmandu), so compare offsets.
        auto want = run_probe({g_self, "--self-probe"}, {{"TZ", c.zone}});
        if (!want || want->winter != seen->winter || want->summer != seen->summer)
            return base_name(argv[0]) + " did not switch to " + c.zone;
    }
    return {};
}

std::string caching_problem(const std::vector<std::string>& cmd) {
    std::string all;
    for (const auto& a : cmd) all += " " + a;
    auto has = [&](const char* s) { return all.find(s) != std::string::npos; };
    if (has_token(cmd, {"gradle", "gradlew"}) && !has("--rerun") && !has("cleanTest"))
        return "Gradle skips tests it already ran. Add --rerun-tasks to your command.";
    if (has_token(cmd, {"go"}) && !has("-count"))
        return "Go reuses cached test results. Add -count=1 to your command.";
    return {};
}

void set_self_path(std::string path) { g_self = std::move(path); }

int self_probe() {
    const char* set = std::setlocale(LC_ALL, "");
    std::string name = set ? set : "C";
    name = name.substr(0, name.find_first_of(".@"));
    size_t cut = name.find('_');
    std::string lang = name.substr(0, cut);
    std::string region = cut == std::string::npos ? "-" : name.substr(cut + 1);
    std::printf("probe %s %s %d %d\n", lang.c_str(), region.c_str(), offset_minutes(kWinter),
                offset_minutes(kSummer));
    return 0;
}

}  // namespace rse
