#include "settings.hpp"

#include "find_command.hpp"

#include <algorithm>
#include <atomic>
#include <clocale>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iterator>
#include <regex>
#include <set>
#include <locale.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <thread>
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
            + z.getOffset(1799971200000L) / 60000 + " " + z.getOffset(1815609600000L) / 60000 + " "
            + new java.text.SimpleDateFormat("yyyy-MM-dd ", Locale.ROOT).format(new Date())
            + z.getOffset(System.currentTimeMillis()) / 60000);
    }
}
)";

// A Node built with English data still names the locale it was asked for.
constexpr const char* kJsProbe =
    "const o=Intl.DateTimeFormat().resolvedOptions(),"
    "l=Intl.NumberFormat.supportedLocalesOf('fr').length||/^en/.test(o.locale)?new Intl.Locale(o.locale)"
    ":{language:'english-only'},"
    "f=s=>-new Date(s*1000).getTimezoneOffset(),"
    "d=new Date(),p=n=>String(n).padStart(2,'0');"
    "console.log('probe',l.language,l.region||'-',f(1799971200),f(1815609600),"
    "d.getFullYear()+'-'+p(d.getMonth()+1)+'-'+p(d.getDate()),-d.getTimezoneOffset())";

// musl accepts any locale name and then ignores it, so also try one that cannot exist.
constexpr const char* kFakeLocale = "xx_XX.UTF-8";

constexpr const char* kPythonProbe =
    "import locale,datetime as d\n"
    "try: n=locale.setlocale(locale.LC_ALL,'')\n"
    "except locale.Error: n='C'\n"
    "try: locale.setlocale(locale.LC_ALL,'xx_XX.UTF-8'); n='no-locales'\n"
    "except locale.Error: pass\n"
    "p=(n.split('.')[0].split('@')[0]+'_-').split('_')\n"
    "f=lambda s:int(d.datetime.fromtimestamp(s,d.timezone.utc).astimezone().utcoffset().total_seconds()//60)\n"
    "print('probe',p[0],p[1],f(1799971200),f(1815609600),d.date.today(),f(d.datetime.now().timestamp()))\n";

constexpr const char* kCsharpProbe = R"(using System;
using System.Globalization;
string[] name = CultureInfo.CurrentCulture.Name.Split('-');
if (name[0] is not ("" or "en") && !Array.Exists(CultureInfo.GetCultures(CultureTypes.NeutralCultures), c => c.Name == "fr"))
    name = new[] { "english-only" };
int Offset(long s) => (int)TimeZoneInfo.Local.GetUtcOffset(DateTimeOffset.FromUnixTimeSeconds(s)).TotalMinutes;
Console.WriteLine(FormattableString.Invariant(
    $"probe {(name[0] == "" ? "-" : name[0])} {(name.Length > 1 ? name[^1] : "-")} {Offset(1799971200)} {Offset(1815609600)} {DateTime.Now:yyyy-MM-dd} {Offset(DateTimeOffset.UtcNow.ToUnixTimeSeconds())}"));
)";

// Targets whatever SDK is installed and needs no packages, so nothing is downloaded.
constexpr const char* kCsharpProject = R"(<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <OutputType>Exe</OutputType>
    <TargetFramework>net$(BundledNETCoreAppTargetFrameworkVersion)</TargetFramework>
    <UseAppHost>false</UseAppHost>
    <UseSharedCompilation>false</UseSharedCompilation>
    <NuGetAudit>false</NuGetAudit>
  </PropertyGroup>
</Project>
)";

constexpr const char* kGoProbe = R"(package main

import (
	"fmt"
	"time"
)

func offset(s int64) int {
	_, o := time.Unix(s, 0).Zone()
	return o / 60
}

func main() {
	now := time.Now()
	fmt.Println("probe - -", offset(1799971200), offset(1815609600), now.Format("2006-01-02"), offset(now.Unix()))
}
)";

// intl reads the environment by itself, everything else needs setlocale().
constexpr const char* kPhpProbe =
    "$n=setlocale(LC_ALL,'')?:'C';"
    "if($n!=='C'&&class_exists('Locale'))$n=Locale::getDefault();"
    "if(setlocale(LC_ALL,'xx_XX.UTF-8'))$n='no-locales';"
    "$p=explode('_',preg_replace('/[.@].*/','',$n));"
    "echo 'probe ',$p[0],' ',count($p)>1?end($p):'-',' ',intdiv((int)date('Z',1799971200),60),"
    "' ',intdiv((int)date('Z',1815609600),60),date(' Y-m-d '),intdiv((int)date('Z'),60),\"\\n\";";

constexpr const char* kRubyProbe =
    "f=->(s){Time.at(s).utc_offset/60};t=Time.now;"
    "puts \"probe - - #{f[1799971200]} #{f[1815609600]} #{t.strftime('%Y-%m-%d')} #{f[t]}\"";

constexpr const char* kSwiftProbe = R"(import Foundation
func offset(_ s: Double) -> Int { TimeZone.current.secondsFromGMT(for: Date(timeIntervalSince1970: s)) / 60 }
let now = Date(), format = DateFormatter()
format.locale = Locale(identifier: "en_US_POSIX")
format.dateFormat = "yyyy-MM-dd"
print("probe - -", offset(1799971200), offset(1815609600), format.string(from: now), offset(now.timeIntervalSince1970))
)";

constexpr const char* kDartProbe = R"(import 'dart:io';
void main() {
  final p = Platform.localeName.split(RegExp('[.@]')).first.split(RegExp('[_-]'));
  int offset(int s) => DateTime.fromMillisecondsSinceEpoch(s * 1000).timeZoneOffset.inMinutes;
  print('probe ${p.first} ${p.length > 1 ? p.last : '-'} ${offset(1799971200)} ${offset(1815609600)} '
      '${DateTime.now().toIso8601String().substring(0, 10)} ${DateTime.now().timeZoneOffset.inMinutes}');
}
)";

// Runs with the user's .Rprofile and .Renviron, because those can set TZ too.
constexpr const char* kRProbe =
    "n<-Sys.getlocale('LC_COLLATE');"
    "if(nzchar(suppressWarnings(Sys.setlocale('LC_COLLATE','xx_XX.UTF-8'))))n<-'no-locales';"
    "p<-c(strsplit(sub('[.@].*','',n),'_')[[1]],'-');"
    "f<-function(s){z<-format(as.POSIXct(s,origin='1970-01-01'),'%z');m<-as.integer(substring(z,2));"
    "(if(startsWith(z,'-'))-1L else 1L)*(m%/%100L*60L+m%%100L)};"
    "cat('\nprobe',p[1],p[2],f(1799971200),f(1815609600),format(Sys.time(),'%Y-%m-%d'),f(Sys.time()),'\n')";

constexpr const char* kElixirProbe =
    "f = fn s -> u = :calendar.gregorian_seconds_to_datetime(s + 62167219200); "
    "l = :calendar.universal_time_to_local_time(u); "
    "div(:calendar.datetime_to_gregorian_seconds(l) - s - 62167219200, 60) end; "
    "{{y, m, d}, _} = :calendar.local_time(); two = fn n -> String.pad_leading(\"#{n}\", 2, \"0\") end; "
    "IO.puts(\"probe - - #{f.(1799971200)} #{f.(1815609600)} #{y}-#{two.(m)}-#{two.(d)} #{f.(System.os_time(:second))}\")";

// The day of the year wraps on New Year, so the year goes first.
constexpr const char* kLuaProbe =
    "local n=os.setlocale('') or 'C' "
    "local l,r=n:match('^(%a+)_(%a+)') "
    "if os.setlocale('xx_XX.UTF-8') then l,r='no-locales','-' end "
    "local function f(s) local a,b=os.date('*t',s),os.date('!*t',s) "
    "local y=a.year-b.year y=y~=0 and y or a.yday-b.yday "
    "return (y*24+a.hour-b.hour)*60+a.min-b.min end "
    "print(string.format('probe %s %s %d %d %s %d',l or 'C',r or '-',f(1799971200),f(1815609600),"
    "os.date('%Y-%m-%d'),f(os.time())))";

// Perl keeps LC_NUMERIC at "C" outside "use locale", so ask for one category and not for all.
constexpr const char* kPerlProbe =
    "use POSIX qw(setlocale LC_ALL LC_TIME);setlocale(LC_ALL,'');my $n=setlocale(LC_TIME)||'C';"
    "$n='no-locales' if setlocale(LC_ALL,'xx_XX.UTF-8');"
    "my($l,$r)=split /_/,$n=~s/[.@].*//r;"
    "sub f{my@a=localtime$_[0];my@b=gmtime$_[0];((($a[5]<=>$b[5]||$a[7]-$b[7]))*24+$a[2]-$b[2])*60+$a[1]-$b[1]}"
    "my@t=localtime;print join(' ','probe',$l,$r||'-',f(1799971200),f(1815609600),"
    "sprintf('%d-%02d-%02d',$t[5]+1900,$t[4]+1,$t[3]),f(time)),\"\\n\";";

struct Seen {
    std::string language, region;
    int winter = 0, summer = 0;
    std::string today;  // these two are for --dates
    int now = 0;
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
        words >> s.today >> s.now;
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

// "python3.12" -> "python", "php8.3" -> "php"
std::string without_version(const std::string& program) {
    const size_t end = program.find_last_not_of("0123456789.");
    return end == std::string::npos ? program : program.substr(0, end + 1);
}

bool has_token(const std::vector<std::string>& command, std::initializer_list<std::string_view> names) {
    // "sh -c 'cd app && npm test'" arrives as one argument, so look inside too.
    for (const auto& arg : command) {
        std::istringstream words(arg);
        for (std::string w; words >> w;)
            for (auto n : names)
                // "pytest tests/go" does not run Go.
                if (std::error_code ec; without_version(base_name(w)) == n && !(w.find('/') != w.npos && fs::is_directory(w, ec))) return true;
    }
    return false;
}

// "go test", but not the last word of "cargo test go".
bool runs_go(const std::vector<std::string>& command) {
    std::string all;
    for (const auto& arg : command) all += arg + " ";
    std::istringstream words(all);
    bool go = false;
    for (std::string w; words >> w;) {
        if (go)
            for (std::string_view next : {"test", "run", "tool", "vet", "build", "generate", "-C"})
                if (w == next) return true;
        go = has_token({w}, {"go"});
    }
    return false;
}

std::string read_text(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// Kotlin builds with the same commands as Java, so only the build file tells.
bool mentions_kotlin(const fs::path& dir) {
    if (fs::exists(dir / "src/test/kotlin")) return true;
    for (const char* f : {"build.gradle.kts", "build.gradle", "pom.xml"}) {
        const std::string text = read_text(dir / f);
        for (const char* s : {"kotlin(\"", "org.jetbrains.kotlin", "libs.plugins.kotlin"})
            if (text.find(s) != std::string::npos) return true;
    }
    return false;
}

bool mentions_scala(const fs::path& dir) {
    if (fs::exists(dir / "build.sbt") || fs::exists(dir / "src/test/scala")) return true;
    for (const char* f : {"build.gradle.kts", "build.gradle", "pom.xml"})
        if (read_text(dir / f).find("org.scala-lang") != std::string::npos) return true;
    return false;
}

// These never ask for the system language, whatever the tests do.
bool ignores_language(Language l) {
#ifdef __APPLE__
    if (l == Language::dart) return true;  // asks macOS itself, not the environment
#endif
    return l == Language::go || l == Language::ruby || l == Language::elixir || l == Language::swift;
}

bool has_file_ending(const fs::path& dir, std::initializer_list<std::string_view> endings) {
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        for (auto e : endings)
            if (it->path().extension().string() == e) return true;
    return false;
}

// Cargo.lock sits at the workspace root, which may be above us.
std::string cargo_lock(fs::path dir) {
    for (;; dir = dir.parent_path()) {
        if (fs::exists(dir / "Cargo.lock")) return read_text(dir / "Cargo.lock");
        if (dir == dir.parent_path()) return {};
    }
}

// The [[package]] entries of one crate. There can be several versions.
std::string lock_entries(const std::string& lock, const std::string& crate) {
    std::string out;
    const std::string wanted = "[[package]]\nname = \"" + crate + "\"\n";
    for (size_t at = 0; (at = lock.find(wanted, at)) != std::string::npos;) {
        const size_t next = lock.find("[[package]]", at + 1);
        out += lock.substr(at, next == std::string::npos ? next : next - at);
        at += wanted.size();
    }
    return out;
}

// prove runs whatever the first line of a test names, not only Perl.
Language language_of_test_scripts(const std::vector<std::string>& command, const fs::path& dir) {
    std::vector<fs::path> places;
    for (const auto& arg : command) {
        std::istringstream words(arg);
        for (std::string w; words >> w;)
            if (std::error_code ec; w[0] != '-' && base_name(w) != "prove" && fs::exists(dir / w, ec)) places.push_back(dir / w);
    }
    if (places.empty()) places.push_back(dir / "t");
    auto of_file = [](const fs::path& file) -> std::optional<Language> {
        std::ifstream in(file);
        std::string first;
        std::getline(in, first);
        if (first.rfind("#!", 0) != 0 || first.find("perl") != std::string::npos) return Language::perl;
        return first.find("lua") != std::string::npos ? Language::lua : Language::other;
    };
    for (const auto& place : places) {
        std::error_code ec;
        if (fs::is_regular_file(place, ec)) return *of_file(place);
        for (fs::recursive_directory_iterator it(place, ec), end; !ec && it != end; it.increment(ec))
            if (it->path().extension() == ".t") return *of_file(it->path());
    }
    return Language::perl;
}

int offset_minutes(std::time_t t) {
    std::tm local{};
    localtime_r(&t, &local);
    return static_cast<int>(local.tm_gmtoff / 60);
}

// Debian only installs "lua5.4", others only "lua" or "luajit".
std::string lua_program(const std::vector<std::string>& command) {
    if (!command.empty() && base_name(command[0]).rfind("lua", 0) == 0 && base_name(command[0]) != "luarocks")
        return command[0];
    for (const char* name : {"lua", "luajit", "lua5.4", "lua5.3", "lua5.2", "lua5.1"})
        if (run_process({name, "-v"}, {}, std::chrono::seconds(10)).started) return name;
    return "lua";
}

// The command that installs the files to build locales from.
std::string how_to_get_locales() {
    const std::string text = read_text("/etc/os-release");
    auto on = [&](std::string_view system) {
        std::istringstream lines(text);
        for (std::string line; std::getline(lines, line);)
            if ((line.rfind("ID=", 0) == 0 || line.rfind("ID_LIKE=", 0) == 0) && line.find(system) != std::string::npos) return true;
        return false;
    };
    if (on("debian") || on("ubuntu")) return "Run: apt-get install locales";
    if (on("fedora") || on("rhel")) return "Run: dnf install glibc-locale-source (or yum)";
    if (on("suse")) return "Run: zypper install glibc-i18ndata";
    return "Install the locale sources of glibc, for example the package locales or glibc-locale-source";
}

std::string why_no_locale(const std::string& name) {
    const std::string missing = "this system has no " + name + " locale";
#ifdef __APPLE__
    return missing;  // its localedef comes without the files to build from
#endif
    if (!run_process({"localedef", "--version"}, {}, std::chrono::seconds(10)).started) return missing;
    const fs::path sources = "/usr/share/i18n";
    if (!fs::exists(sources / "locales/en_US"))
        return missing + " and no files to build it from. " + how_to_get_locales();
    if (fs::exists(sources / "charmaps/UTF-8.gz") && !run_process({"gzip", "--version"}, {}, std::chrono::seconds(10)).started)
        return missing + ", and localedef needs gzip to build it";
    return missing;
}

bool system_has(const std::string& name) {
    locale_t l = newlocale(LC_ALL_MASK, name.c_str(), static_cast<locale_t>(nullptr));
    if (!l) return false;
    freelocale(l);
    return true;
}

}  // namespace

bool zone_exists(const std::string& zone) {
    std::string dir = env_or_empty("TZDIR");
    std::error_code ec;  // "America" is a folder there
    return fs::is_regular_file(fs::path(dir.empty() ? "/usr/share/zoneinfo" : dir) / zone, ec);
}

std::string_view language_name(Language l) {
    switch (l) {
        case Language::java: return "Java";
        case Language::kotlin: return "Kotlin";
        case Language::javascript: return "JavaScript";
        case Language::python: return "Python";
        case Language::cpp: return "C++";
        case Language::csharp: return "C#";
        case Language::go: return "Go";
        case Language::rust: return "Rust";
        case Language::php: return "PHP";
        case Language::ruby: return "Ruby";
        case Language::swift: return "Swift";
        case Language::dart: return "Dart";
        case Language::scala: return "Scala";
        case Language::r: return "R";
        case Language::elixir: return "Elixir";
        case Language::lua: return "Lua";
        case Language::perl: return "Perl";
        case Language::other: break;
    }
    return "other";
}

bool runs_on_jvm(Language l) { return l == Language::java || l == Language::kotlin || l == Language::scala; }

std::optional<Language> parse_language(std::string_view s) {
    if (s == "java") return Language::java;
    if (s == "kotlin") return Language::kotlin;
    if (s == "js" || s == "javascript" || s == "ts" || s == "typescript") return Language::javascript;
    if (s == "python") return Language::python;
    if (s == "cpp" || s == "c++" || s == "c") return Language::cpp;
    if (s == "csharp" || s == "c#" || s == "cs" || s == "dotnet") return Language::csharp;
    if (s == "go") return Language::go;
    if (s == "rust") return Language::rust;
    if (s == "php") return Language::php;
    if (s == "ruby") return Language::ruby;
    if (s == "swift") return Language::swift;
    if (s == "dart") return Language::dart;
    if (s == "scala") return Language::scala;
    if (s == "r") return Language::r;
    if (s == "elixir") return Language::elixir;
    if (s == "lua") return Language::lua;
    if (s == "perl") return Language::perl;
    if (s == "other") return Language::other;
    return std::nullopt;
}

static std::optional<Language> language_of_words(const std::vector<std::string>& cmd, const std::vector<std::string>& whole, const fs::path& dir) {
    const Language jvm = mentions_kotlin(dir) ? Language::kotlin : mentions_scala(dir) ? Language::scala : Language::java;
    if (has_token(cmd, {"gotestsum", "ginkgo"}) || (has_token(cmd, {"go"}) && runs_go(whole))) return Language::go;
    if (has_token(cmd, {"sbt", "sbtn"})) return Language::scala;
    if (has_token(cmd, {"mvn", "mvnw", "mvnd", "gradle", "gradlew", "java", "ant"})) return jvm;
    if (has_token(cmd, {"mill"})) return jvm == Language::java ? Language::scala : jvm;
    if (has_token(cmd, {"kotlin", "kotlinc"})) return Language::kotlin;
    if (has_token(cmd, {"dotnet"})) return Language::csharp;
    if (has_token(cmd, {"cargo"})) return Language::rust;
    if (has_token(cmd, {"php", "phpunit", "pest", "paratest", "composer"})) return Language::php;
    if (has_token(cmd, {"ruby", "rake", "rspec", "bundle", "rails"})) return Language::ruby;
    if (has_token(cmd, {"npm", "npx", "yarn", "pnpm", "node", "bun", "bunx", "deno", "jest", "vitest", "mocha"}))
        return Language::javascript;
    if (has_token(cmd, {"python", "pytest", "py.test", "tox", "nox", "poetry", "uv", "hatch"}))
        return Language::python;
    if (has_token(cmd, {"ctest", "cmake", "ninja", "meson"})) return Language::cpp;
    if (has_token(cmd, {"swift"})) return Language::swift;
    if (has_token(cmd, {"dart", "flutter"})) return Language::dart;
    if (has_token(cmd, {"R", "Rscript"})) return Language::r;
    if (has_token(cmd, {"mix", "elixir"})) return Language::elixir;
    if (has_token(cmd, {"lua", "luajit", "busted", "luarocks"})) return Language::lua;
    if (has_token(cmd, {"prove"})) return language_of_test_scripts(whole, dir);
    if (has_token(cmd, {"perl"})) return Language::perl;
    return std::nullopt;
}

Language detect_language(const std::vector<std::string>& cmd, const fs::path& dir) {
    // The program itself first. Behind it, "java" can also be the name of a test.
    if (!cmd.empty())
        if (const auto l = language_of_words({cmd.front()}, cmd, dir)) return *l;
    if (const auto l = language_of_words(cmd, cmd, dir)) return *l;
    const Language jvm = mentions_kotlin(dir) ? Language::kotlin : mentions_scala(dir) ? Language::scala : Language::java;

    auto has = [&](const char* f) { return fs::exists(dir / f); };
    if (has("pom.xml") || has("build.gradle") || has("build.gradle.kts")) return jvm;
    if (has_file_ending(dir, {".sln", ".slnx", ".csproj"})) return Language::csharp;
    if (has("go.mod")) return Language::go;
    if (has("Cargo.toml")) return Language::rust;
    if (has("composer.json")) return Language::php;
    if (has("Gemfile")) return Language::ruby;
    if (has("package.json")) return Language::javascript;
    if (has("pyproject.toml") || has("setup.py")) return Language::python;
    if (has("CMakeLists.txt") || has("meson.build") || has("CTestTestfile.cmake")) return Language::cpp;
    if (has("Package.swift")) return Language::swift;
    if (has("pubspec.yaml")) return Language::dart;
    if (has("build.sbt") || has("build.mill") || has("build.mill.scala") || has("build.sc")) return Language::scala;
    if (has("mix.exs")) return Language::elixir;
    if (has("DESCRIPTION") && has("NAMESPACE")) return Language::r;
    if (has(".busted") || has_file_ending(dir, {".rockspec"})) return Language::lua;
    if (has("cpanfile") || has("Makefile.PL") || has("Build.PL") || has("dist.ini")) return Language::perl;
    return Language::other;
}

bool keeps_language(Language l) {
    return l == Language::ruby || l == Language::elixir || l == Language::swift;
}

Follows follows(Language lang, const fs::path& dir, const std::vector<std::string>& command) {
    if (lang == Language::dart && (has_token(command, {"flutter"}) ||
                                   read_text(dir / "pubspec.yaml").find("flutter_test:") != std::string::npos))
        return {false, true, "Flutter tests always see en_US"};
    if (lang == Language::swift || lang == Language::dart)
        if (ignores_language(lang))
            return {false, true, std::string(language_name(lang)) + " does not take the language from the environment"};
    if (ignores_language(lang))
        return {false, true, std::string(language_name(lang)) + " does not read the system language"};
    if (lang != Language::rust) return {};

    // std has neither, so it comes down to the crates in use.
    const std::string lock = cargo_lock(dir);
    if (lock.empty()) return {false, false, "there is no Cargo.lock here, so it is unclear what these tests read"};
    auto uses = [&](const char* crate, const char* dependency = "") {
        const std::string entry = lock_entries(lock, crate);
        return !entry.empty() && entry.find(dependency) != std::string::npos;
    };
    // chrono and time only know the local zone with the feature that adds these.
    const bool zone = uses("chrono", "\"iana-time-zone") || uses("time", "\"num_threads") || uses("jiff");
#ifdef __APPLE__
    const bool language = false;  // sys-locale asks macOS itself, not the environment
#else
    const bool language = uses("sys-locale");
#endif
    if (zone && language) return {};
    if (zone) return {false, true, "no crate here reads the system language"};
    if (language) return {true, false, "no crate here reads the time zone"};
    return {false, false, "nothing in Cargo.lock reads the system language or time zone (looked for chrono, "
                          "jiff, time with local-offset, and sys-locale)"};
}

// localedef only writes where we point it, and needs no root for that.
void LocaleStore::build(const std::string& source, const std::string& charmap, const fs::path& target) {
    // Written under another name first, so a build that was cut short is not taken for a locale.
    const fs::path unfinished = target.string() + ".part";
    const auto r = run_process({"nice", "localedef", "-i", source, "-f", charmap, unfinished.string()}, {}, std::chrono::minutes(5));
    std::error_code ec;
    if (!r.timed_out && !r.interrupted && fs::exists(unfinished / "LC_CTYPE") && fs::exists(unfinished / "LC_IDENTIFICATION"))
        fs::rename(unfinished, target, ec);
}

void LocaleStore::prepare(const std::vector<std::string>& names, const std::atomic<bool>& stop) {
    std::vector<std::string> missing;
    for (const auto& name : names)
        if (!system_has(name + ".UTF-8")) missing.push_back(name);
    fs::create_directories(dir_ / "locales");
    std::atomic<size_t> next = 0;
    auto work = [&] {
        for (size_t i; (i = next++) < missing.size() && !stop && !interrupted();)
            if (const fs::path target = dir_ / "locales" / (missing[i] + ".UTF-8"); !fs::exists(target)) build(missing[i], "UTF-8", target);
    };
    std::vector<std::thread> workers;
    for (unsigned i = 0; i < std::clamp(std::thread::hardware_concurrency(), 1u, 8u); ++i) workers.emplace_back(work);
    for (auto& w : workers) w.join();
}

const LocaleStore::Entry& LocaleStore::get(const std::string& name) {
    if (auto it = known_.find(name); it != known_.end()) return it->second;
    Entry e;
    if (system_has(name + ".UTF-8")) {
        e.available = true;
    } else {
        const fs::path dir = dir_ / "locales";
        fs::create_directories(dir);
        if (!fs::exists(dir / (name + ".UTF-8"))) build(name, "UTF-8", dir / (name + ".UTF-8"));
        if (fs::exists(dir / (name + ".UTF-8") / "LC_CTYPE")) {
            e.available = true;
            copy_system_locales();
            // Folders next to the system archive stay visible this way.
            e.locpath = dir.string() + ":/usr/lib/locale";
            if (const std::string own = env_or_empty("LOCPATH"); !own.empty()) e.locpath += ":" + own;
        } else {
            e.problem = why_no_locale(name);
        }
    }
    return known_.emplace(name, e).first->second;
}

// glibc stops reading the system archive once LOCPATH is set. Tests that ask for a
// locale by name would then fail because of us, so build those again next to ours.
void LocaleStore::copy_system_locales() {
    if (copied_) return;
    copied_ = true;
    constexpr size_t kMost = 40;  // about a second each
    std::istringstream names(run_process({"locale", "-a"}, {{"LC_ALL", "C"}}, std::chrono::seconds(30)).output);
    size_t built = 0;
    for (std::string name; names >> name;) {
        // Entries without a country are aliases ("french") or built in ("C", "POSIX").
        if (name.find('_') == std::string::npos || fs::exists(fs::path("/usr/lib/locale") / name)) continue;
        const fs::path target = dir_ / "locales" / name;
        if (fs::exists(target)) continue;
        if (built++ >= kMost) {
            hidden_.push_back(name);
            continue;
        }
        std::string charmap = run_process({"locale", "charmap"}, {{"LC_ALL", name}}, std::chrono::seconds(10)).output;
        while (!charmap.empty() && charmap.back() == '\n') charmap.pop_back();
        std::string source = name;
        if (size_t dot = source.find('.'); dot != std::string::npos) {
            const size_t at = source.find('@', dot);
            source.erase(dot, at == std::string::npos ? at : at - dot);
        }
        build(source, charmap, target);
        if (!fs::exists(target / "LC_CTYPE")) hidden_.push_back(name);
    }
}

EnvChanges settings_env(Language lang, const Country& c, Parts parts, LocaleStore& locales) {
    EnvChanges env;
    if (parts.zone) env["TZ"] = c.zone;
    if (parts.zone && lang == Language::php) {
        // PHP ignores TZ. An empty first entry keeps the usual ini folder.
        const fs::path dir = locales.scratch() / ("php-" + c.code);
        fs::create_directories(dir);
        std::ofstream(dir / "rselsewhere.ini") << "date.timezone=\"" << c.zone << "\"\n";
        env["PHP_INI_SCAN_DIR"] = env_or_empty("PHP_INI_SCAN_DIR") + ":" + dir.string();
    }
    if (parts.language && !keeps_language(lang)) {
        const std::string name = c.posix_locale();
        env["LC_ALL"] = name + ".UTF-8";
        env["LANG"] = name + ".UTF-8";
        env["LANGUAGE"] = std::nullopt;
        const auto& entry = locales.get(name);
        if (!entry.locpath.empty()) env["LOCPATH"] = entry.locpath;
#ifdef __APPLE__
        const bool follows_locale = false;  // Java asks macOS itself
#else
        const bool follows_locale = entry.available;
#endif
        if (runs_on_jvm(lang) && !follows_locale) {
            // Java prints this variable every time, and a test of that output can fail over it.
            // So it is only for systems where LC_ALL does not reach Java.
            std::string options = env_or_empty("JAVA_TOOL_OPTIONS");
            if (!options.empty()) options += ' ';
            env["JAVA_TOOL_OPTIONS"] = options + "-Duser.language=" + c.language + " -Duser.country=" + c.code;
        }
    }
    return env;
}

// The small program that says what this runtime sees. Fills `problem` when it cannot be built.
static std::vector<std::string> probe_command(Language lang, const std::vector<std::string>& command,
                                              const fs::path& scratch, std::string& problem) {
    std::vector<std::string> argv;
    if (runs_on_jvm(lang)) {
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
    } else if (lang == Language::csharp) {
        const fs::path project = scratch / "probe-cs", built = project / "out" / "probe.dll";
        if (!fs::exists(project)) {
            fs::create_directories(project);
            std::ofstream(project / "Program.cs") << kCsharpProbe;
            std::ofstream(project / "probe.csproj") << kCsharpProject;
            run_process({"dotnet", "build", (project / "probe.csproj").string(), "-o", (project / "out").string(),
                         "-nodeReuse:false"}, {{"DOTNET_CLI_TELEMETRY_OPTOUT", "1"}}, std::chrono::seconds(180));
        }
        if (!fs::exists(built)) return problem = "could not run a check with dotnet", argv;
        argv = {"dotnet", built.string()};
    } else if (lang == Language::go) {
        fs::path source = scratch / "probe.go";
        if (!fs::exists(source)) std::ofstream(source) << kGoProbe;
        argv = {"go", "run", source.string()};
    } else if (lang == Language::php) {
        argv = {"php", "-r", kPhpProbe};
    } else if (lang == Language::ruby) {
        argv = {"ruby", "-e", kRubyProbe};
    } else if (lang == Language::swift) {
        const fs::path source = scratch / "probe.swift", built = scratch / "probe-swift";
        if (!fs::exists(source)) {
            std::ofstream(source) << kSwiftProbe;
            run_process({"swiftc", source.string(), "-o", built.string()}, {}, std::chrono::seconds(180));
        }
        if (!fs::exists(built)) return problem = "could not run a check with swiftc", argv;
        argv = {built.string()};
    } else if (lang == Language::dart) {
        const fs::path source = scratch / "probe.dart";
        if (!fs::exists(source)) std::ofstream(source) << kDartProbe;
        argv = {"dart", source.string()};
    } else if (lang == Language::r) {
        argv = {"Rscript", "-e", kRProbe};
    } else if (lang == Language::elixir) {
        argv = {"elixir", "-e", kElixirProbe};
    } else if (lang == Language::lua) {
        argv = {lua_program(command), "-e", kLuaProbe};
    } else if (lang == Language::perl) {
        argv = {"perl", "-e", kPerlProbe};
    } else {
        argv = {g_self, "--self-probe"};
    }
    return argv;
}

std::string probe(Language lang, const std::vector<std::string>& command, const Country& c, Parts parts,
                  const EnvChanges& env, LocaleStore& locales) {
    if (parts.zone && !zone_exists(c.zone)) return "no time zone data for " + c.zone;

    // Each test binary reads the variables itself; follows() has looked at Cargo.lock.
    if (lang == Language::rust) return {};

    // These read the C library's locales. Ask the library itself: a PHP built with GNU
    // gettext says a missing locale was set.
    const bool c_library = lang == Language::python || lang == Language::cpp || lang == Language::php ||
                           lang == Language::r || lang == Language::lua || lang == Language::perl ||
                           lang == Language::other;
    if (parts.language && c_library)
        if (const auto& entry = locales.get(c.posix_locale()); !entry.available) return entry.problem;

    std::string problem;
    const auto argv = probe_command(lang, command, locales.scratch(), problem);
    if (!problem.empty()) return problem;
    auto seen = run_probe(argv, env);
    if (!seen) return "could not run a check with " + base_name(argv[0]);
    if (ignores_language(lang)) parts.language = false;
    if (parts.language && (seen->language != c.language || seen->region != c.code)) {
        const std::string program = argv[0] == g_self ? "a C program" : base_name(argv[0]);
        if (seen->language == "english-only") return program + " was built without data for other languages";
        if (seen->language == "no-locales") return "the C library here (musl) has no other languages";
        return program + " still sees " + seen->language + "_" + seen->region + " instead of " + c.posix_locale();
    }
    if (parts.zone) {
        // Runtimes rename zones (Asia/Katmandu), so compare offsets.
        auto want = run_probe({g_self, "--self-probe"}, {{"TZ", c.zone}});
        if (!want || want->winter != seen->winter || want->summer != seen->summer)
            return base_name(argv[0]) + " did not switch to " + c.zone;
    }
    return {};
}

std::string probe_date(Language lang, const std::vector<std::string>& command, const std::string& date,
                       std::optional<int> offset, const EnvChanges& env, const fs::path& scratch) {
    if (lang == Language::rust) return {};  // needs a crate to know the local date, so only the tests can tell
    std::string problem;
    const auto argv = probe_command(lang, command, scratch, problem);
    if (!problem.empty()) return problem;
    const std::string program = argv[0] == g_self ? "a C program" : base_name(argv[0]);
    const auto seen = run_probe(argv, env);
    if (!seen) return "could not run a check with " + program;
    if (seen->today != date) return program + " still sees " + seen->today + " instead of " + date;
    if (offset && seen->now != *offset) return program + " has other rules for this time zone on " + date;
    return {};
}

std::string invariant_dotnet_project(const fs::path& dir) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name == "node_modules" || name == ".git" || it.depth() > 8) {
            it.disable_recursion_pending();
            continue;
        }
        constexpr std::string_view ending = ".runtimeconfig.json";
        if (name.size() <= ending.size() || name.substr(name.size() - ending.size()) != ending) continue;
        const fs::path bin = it->path().parent_path();
        const bool tests = fs::exists(bin / "testhost.dll") || fs::exists(bin / "Microsoft.Testing.Platform.dll") ||
                           fs::exists(bin / "Microsoft.TestPlatform.CoreUtilities.dll");
        if (tests && read_text(it->path()).find("\"System.Globalization.Invariant\": true") != std::string::npos)
            return name.substr(0, name.size() - ending.size());
    }
    return {};
}

// "env -i" starts with no variables at all. Fine if the command hands TZ on by itself.
static bool clears_env(const std::vector<std::string>& cmd) {
    bool env = false, cleared = false;
    for (const auto& arg : cmd) {
        if (arg.find("$TZ") != std::string::npos || arg.find("${TZ") != std::string::npos) return false;
        std::istringstream words(arg);
        for (std::string w; words >> w;) {
            cleared |= env && (w == "-" || w == "-i" || w == "--ignore-environment");
            env = base_name(w) == "env" || (env && (w[0] == '-' || w.find('=') != std::string::npos));
        }
    }
    return cleared;
}

std::string container_problem(const std::vector<std::string>& cmd) {
    // Only words that start a command: "pytest tests/docker" is fine.
    auto in_front = [](const std::string& w) {  // of the command, as in "sudo A=1 docker run"
        if (const size_t at = w.find('='); at != std::string::npos && at > 0 && w.find('/') > at) return true;
        for (std::string_view n : {"sudo", "env", "time", "exec", "command", "nice", "nohup"})
            if (base_name(w) == n) return true;
        return w[0] == '-';  // "env -i"
    };
    bool front = true;
    for (const auto& arg : cmd) {
        const bool script = arg.find(' ') != std::string::npos;
        if (!script && !front) continue;
        std::string text;
        for (char c : arg) text += c == '\n' ? std::string(" ; ") : c == '(' || c == ')' ? std::string(1, ' ') + c + ' ' : std::string(1, c);
        std::istringstream words(text);
        bool first = true;
        for (std::string w; words >> w;) {
            if (first)
                for (std::string_view n : {"docker", "docker-compose", "podman", "sail", "ddev", "lando"})
                    if (base_name(w) == n)
                        return "settings do not reach inside " + base_name(w) + ". Run rselsewhere in the container instead.";
            if (first && base_name(w) == "xcodebuild")
                return "xcodebuild does not hand these settings to the tests. Use swift test instead.";
            first = w == "&&" || w == "||" || w == "|" || w == "(" || w == "then" || w == "do" || w.back() == ';' || (first && in_front(w));
            if (!script) front = first;
        }
    }
    if (clears_env(cmd)) return "env -i takes the settings away from the tests. Leave out -i.";
    return {};
}

std::string bazel_problem(const std::vector<std::string>& cmd, const fs::path& dir) {
    if (!has_token(cmd, {"bazel", "bazelisk"})) return {};
    std::string options = read_text(dir / ".bazelrc");
    for (const auto& arg : cmd) options += " " + arg;
    if (options.find("--test_env=TZ") != std::string::npos) return {};
    return "Bazel hands no settings to the tests. Add --test_env=TZ --test_env=LC_ALL to your command.";
}

std::string server_problem(const std::vector<std::string>& cmd) {
    for (const char* tool : {"mvnd", "bazel", "bazelisk", "mill"})
        if (has_token(cmd, {tool})) return std::string(tool) + " runs the tests in a server that all copies would share";
    return {};
}

std::string caching_problem(const std::vector<std::string>& cmd) {
    std::string all;
    for (const auto& a : cmd) all += " " + a;
    auto has = [&](const char* s) { return all.find(s) != std::string::npos; };
    if (has_token(cmd, {"gradle", "gradlew"}) && !has("--rerun") && !has("cleanTest"))
        return "Gradle skips tests it already ran. Add --rerun-tasks to your command.";
    if (has_token(cmd, {"gotestsum"}) && !has("-count")) return "Go reuses cached test results. Add -- -count=1 to your command.";
    if (has_token(cmd, {"mill"}) && has("testCached")) return "testCached leaves out tests that passed before. Use testForked.";
    if (runs_go(cmd) && !has("-count"))
        return "Go reuses cached test results. Add -count=1 to your command.";
    if (has_token(cmd, {"mix"}) && (has("--stale") || has("--failed")))
        return "mix test --stale and --failed leave out tests depending on the last run. Run all of them.";
    // The second run would already leave out the tests that passed in the first.
    for (const char* option : {"--lf", "--last-failed", "--sw", "--stepwise", "--only-failures", "--next-failure", "--onlyFailures", "--rerun-failed", "--testmon"})
        if (has_token(cmd, {option}) && (std::string(option).size() > 4 || has_token(cmd, {"pytest"})))
            return std::string(option) + " leaves out tests depending on the last run. Run all of them.";
    return {};
}

std::string sbt_problem(const std::vector<std::string>& cmd, const fs::path& dir) {
    if (!has_token(cmd, {"sbt", "sbtn"})) return {};
    std::istringstream properties(read_text(dir / "project/build.properties"));
    bool two = false;
    for (std::string line; std::getline(properties, line);) {
        std::erase_if(line, [](char c) { return c == ' ' || c == '\t'; });
        two |= line.rfind("sbt.version=2", 0) == 0;
    }
    const bool client = has_token(cmd, {"sbtn", "--client", "-client", "--jvm-client"}) ||
                        env_or_empty("SBT_NATIVE_CLIENT") == "true";
    if (two && (client || !has_token(cmd, {"--server"})))
        return "sbt 2 hands the tests to a server that keeps the settings of its first run. Use: sbt --server testFull";
    if (client) return "sbt's client hands the tests to a server that keeps the settings of its first run. Use sbt without it.";
    for (const auto& arg : cmd) {
        std::istringstream words(arg);
        for (std::string w; words >> w;) {
            const std::string task = w.substr(w.find_last_of("/:") + 1);  // "core/test", "core/Test/test"
            if (task == "testQuick") return "testQuick leaves out tests that passed before. Use test, or testFull in sbt 2.";
            if (two && task == "test") return "sbt 2 reuses old test results. Use testFull instead of test.";
        }
    }
    return {};
}

bool sbt_server_running(const fs::path& dir) {
    // The file stays behind when sbt was killed, so ask the socket.
    const std::string text = read_text(dir / "project/target/active.json");
    const std::string mark = "local://";
    const size_t at = text.find(mark);
    if (at == std::string::npos) return !text.empty();
    const std::string path = text.substr(at + mark.size(), text.find('"', at) - at - mark.size());
    sockaddr_un address{};
    if (path.size() >= sizeof address.sun_path) return true;
    address.sun_family = AF_UNIX;
    path.copy(address.sun_path, path.size());
    const int s = socket(AF_UNIX, SOCK_STREAM, 0);
    const bool answers = s >= 0 && connect(s, reinterpret_cast<const sockaddr*>(&address), sizeof address) == 0;
    if (s >= 0) close(s);
    return answers;
}

Pinned pinned_by_build(const fs::path& dir) {
    Pinned found;
    auto look = [&](const std::string& text, const std::string& name) {
        if (found.zone.empty() && text.find("user.timezone") != std::string::npos) found.zone = name;
        if (found.language.empty() && (text.find("user.language") != std::string::npos || text.find("user.country") != std::string::npos))
            found.language = name;
    };
    for (const char* variable : {"SBT_OPTS", "MAVEN_OPTS", "GRADLE_OPTS"}) look(env_or_empty(variable), variable);
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        const std::string name = it->path().filename().string();
        std::error_code entry_error;
        if (it->is_directory(entry_error)) {
            // The options of a module are at most a few folders down.
            if (it.depth() >= 3 || name == "target" || name == "build" || name == "src" || name == "node_modules" || name == ".git")
                it.disable_recursion_pending();
            continue;
        }
        const std::string type = it->path().extension().string();
        const std::string folder = it->path().parent_path().filename().string();
        if (name == "pom.xml" || type == ".sbt" || type == ".gradle" || name == "build.gradle.kts" || name == "gradle.properties" ||
            name == ".jvmopts" || name == ".sbtopts" || folder == ".mvn" || (folder == "project" && type == ".scala") ||
            type == ".mill" || name == "build.mill.scala" || name == "build.sc")
            look(read_text(it->path()), fs::relative(it->path(), dir, entry_error).string());
    }
    return found;
}

Pinned pinned_by_command(const std::vector<std::string>& cmd, bool jvm) {
    const std::string here = "the command";
    Pinned found;
    std::string before;
    for (const auto& arg : cmd) {
        std::string text;
        for (char c : arg)
            if (c != '\'' && c != '"') text += c == '(' || c == ';' ? ' ' : c;
        if (jvm && text.find("-Duser.timezone=") != std::string::npos) found.zone = here;
        if (jvm && (text.find("-Duser.language=") != std::string::npos || text.find("-Duser.country=") != std::string::npos)) found.language = here;
        if (text.find("date.timezone=") != std::string::npos) found.zone = here;  // php -d
        std::istringstream words(text);
        for (std::string w; words >> w; before = w) {
            if (w == "DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1" || w == "DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=true") found.language = here;
            if (before == "set") continue;  // for Windows. Here it sets nothing
            const bool unset = before == "unset" || before == "-u" || before == "--unset";
            if ((w.rfind("TZ=", 0) == 0 && w.find("$TZ") == w.npos && w.find("${TZ") == w.npos) || (unset && w == "TZ") || w == "-uTZ" ||
                w == "--unset=TZ")
                found.zone = here;
            // Without a value LANG counts, and that has the language too.
            if (w.rfind("LC_ALL=", 0) == 0 && w.size() > 7 && w.find("$LC_ALL") == w.npos && w.find("${LC_ALL") == w.npos) found.language = here;
        }
    }
    return found;
}

// Follows "npm test" and the like from one script to the next.
static void look_in_scripts(const std::string& text, fs::path dir, std::set<std::string>& done, Pinned& found) {
    std::string spaced;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\'' || text[i] == '"') continue;
        if (std::string_view(";|&()\n").find(text[i]) != std::string_view::npos) spaced += " ; ";
        else spaced += text[i];
    }
    std::vector<std::string> words;
    std::istringstream in(spaced);
    for (std::string w; in >> w;) words.push_back(w);

    auto run = [&](const fs::path& where, const std::string& name) {
        const auto scripts = package_scripts(read_text(where / "package.json"));
        for (const auto& [script, body] : scripts) {
            // npm-run-all takes "test:*"
            const size_t star = name.find('*');
            if (star == std::string::npos ? script != name : script.rfind(name.substr(0, star), 0) != 0) continue;
            if (!done.insert((where / script).string()).second) continue;
            const Pinned here = pinned_by_command({body}, false);
            if (!here.zone.empty()) found.zone = "package.json";
            if (!here.language.empty()) found.language = "package.json";
            static const std::regex bun(R"((^|[\s;&|(])bun(\s+-\S+)*\s+test\b)");
            found.bun |= std::regex_search(body, bun);
            look_in_scripts(body, where, done, found);
        }
    };
    for (size_t i = 0; i < words.size(); ++i) {
        const std::string tool = base_name(words[i]);
        if (tool == "cd" && i + 1 < words.size()) dir /= words[++i];
        const bool npm = tool == "npm", several = tool == "npm-run-all" || tool == "run-s" || tool == "run-p";
        if (tool == "node" && i + 2 < words.size() && words[i + 1] == "--run") run(dir, words[i + 2]);
        if (!npm && !several && tool != "yarn" && tool != "pnpm" && tool != "bun") continue;
        fs::path where = dir;
        bool named = false;  // after "run"
        for (++i; i < words.size() && words[i] != ";" && words[i] != "--"; ++i) {
            const std::string& w = words[i];
            if (w[0] == '-') {
                const size_t equals = w.find('=');
                const std::string option = w.substr(0, equals);
                if (option != "--prefix" && option != "-C" && option != "--cwd" && option != "--dir") continue;
                if (equals != std::string::npos) where = dir / w.substr(equals + 1);
                else if (i + 1 < words.size()) where = dir / words[++i];
                continue;
            }
            if (several) {
                run(where, w);
                continue;
            }
            if (!named && (w == "run" || w == "run-script")) {
                named = true;
                continue;
            }
            // "bun test" has nothing to do with the scripts, and "npm x" takes only a few of them.
            if (!named && (w == "t" || w == "tst") && tool != "yarn" && tool != "bun") run(where, "test");
            else if (named || (tool != "bun" && (!npm || w == "test"))) run(where, w);
            break;
        }
    }
}

Pinned pinned_by_scripts(const std::vector<std::string>& cmd, const fs::path& dir) {
    std::string text;
    for (const auto& arg : cmd) text += arg + " ";
    Pinned found;
    std::set<std::string> done;
    look_in_scripts(text, dir, done, found);
    return found;
}

std::string lost_to_sudo(const std::vector<std::string>& cmd, const EnvChanges& env) {
    if (!has_token(cmd, {"sudo"}) || has_token(cmd, {"-E", "--preserve-env"})) return {};
    for (const auto& [name, value] : env)
        if (value && name != "TZ" && name != "LC_ALL" && name != "LANG") return "sudo does not hand " + name + " to the tests. Use sudo -E";
    return {};
}

void set_self_path(std::string path) { g_self = std::move(path); }
const std::string& self_path() { return g_self; }

int self_probe() {
    const char* set = std::setlocale(LC_ALL, "");
    std::string name = set ? set : "C";
    if (std::setlocale(LC_ALL, kFakeLocale)) name = "no-locales";
    name = name.substr(0, name.find_first_of(".@"));
    size_t cut = name.find('_');
    std::string lang = name.substr(0, cut);
    std::string region = cut == std::string::npos ? "-" : name.substr(cut + 1);
    const std::time_t now = std::time(nullptr);
    std::tm t{};
    localtime_r(&now, &t);
    std::printf("probe %s %s %d %d %d-%02d-%02d %d\n", lang.c_str(), region.c_str(), offset_minutes(kWinter),
                offset_minutes(kSummer), t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, offset_minutes(now));
    return 0;
}

}  // namespace rse
