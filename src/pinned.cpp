// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include <sys/utsname.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <list>
#include <memory>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <unordered_map>

#include "find_command.hpp"
#include "js_script.hpp"
#include "js_zone.hpp"
#include "json.hpp"
#include "launchers.hpp"
#include "nox_sessions.hpp"
#include "python_script.hpp"
#include "ruby_script.hpp"
#include "paths.hpp"
#include "process.hpp"
#include "settings.hpp"
#include "tasks.hpp"

namespace fs = std::filesystem;

namespace rse {
namespace {

// The reader marks things with control characters, so none may come from a file.
std::string without_signs(std::string text) {
    for (char& c : text)
        if (c > 0 && c < ' ' && c != '\t' && c != '\n' && c != '\r') c = ' ';
    return text;
}

std::string read_text(const fs::path& p) {
    std::error_code ec;
    // Files in /proc have no size, and reading some of them never ends.
    if (!fs::is_regular_file(p, ec) || fs::file_size(p, ec) == 0 || fs::file_size(p, ec) > (1u << 20)) return {};
    return without_signs(read_all(p));
}

std::string base_name(const std::string& path) { return path.substr(path.find_last_of('/') + 1); }

std::string trimmed(const std::string& s) {
    const size_t from = s.find_first_not_of(" \t\r"), to = s.find_last_not_of(" \t\r");
    return from == std::string::npos ? "" : s.substr(from, to - from + 1);
}

std::vector<std::string> split(const std::string& s, const char* at) {
    std::vector<std::string> out;
    for (size_t i = 0; (i = s.find_first_not_of(at, i)) != std::string::npos;) {
        const size_t end = std::min(s.find_first_of(at, i), s.size());
        out.push_back(s.substr(i, end - i));
        i = end;
    }
    return out;
}

using Words = std::vector<std::string>;

// The simple commands of a line for the shell.
std::vector<Words> commands_in(const std::string& text) {
    std::vector<Words> out(1);
    std::string word;
    auto end_word = [&] {
        if (!word.empty()) out.back().push_back(word);
        word.clear();
    };
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\'' || c == '"') {
            // A="b c" is one word
            const size_t close = text.find_first_of(std::string(1, c) + "\n", i + 1);
            if (!word.empty() && word.find('=') == word.size() - 1 && word[0] != '-' && close != std::string::npos && text[close] == c) word += text.substr(i + 1, close - i - 1), i = close;
            continue;
        }
        if (c == ' ' || c == '\t') end_word();
        else if (c == ';' || c == '|' || c == '&' || c == '\n' || (c == '(' && (i == 0 || text[i - 1] != '$')) || c == ')') {
            end_word();
            if (!out.back().empty()) out.emplace_back();
        } else word += c;
    }
    end_word();
    return out;
}

// "py3{12,13}-{a,b}" stands for four names, and a comma outside of the brackets starts the next one.
std::vector<std::string> expand_braces(const std::string& text) {
    std::vector<std::string> parts(1), out;
    int depth = 0;
    for (char c : text) {
        depth += c == '{' ? 1 : c == '}' && depth > 0 ? -1 : 0;
        if (depth == 0 && (c == ',' || c == ' ' || c == '\n')) parts.emplace_back();
        else if (c != ' ' && c != '\n') parts.back() += c;
    }
    for (size_t i = 0; i < parts.size() && out.size() < 500 && parts.size() < 2000; ++i) {
        const std::string part = parts[i];
        const size_t open = part.find('{'), close = part.find('}', open);
        if (open == std::string::npos || close == std::string::npos) {
            if (!part.empty()) out.push_back(part);
            continue;
        }
        const std::string inside = part.substr(open + 1, close - open - 1);
        for (size_t from = 0, to; from <= inside.size(); from = to + 1) {
            to = std::min(inside.find(',', from), inside.size());
            parts.push_back(part.substr(0, open) + inside.substr(from, to - from) + part.substr(close + 1));
        }
    }
    return out;
}

// "packages/*" and "libs/**", as package.json names the packages of a workspace.
std::regex folder_pattern(std::string glob) {
    if (glob.rfind("./", 0) == 0) glob.erase(0, 2);
    while (!glob.empty() && glob.back() == '/') glob.pop_back();
    int open = 0;
    bool braces = true;  // and none without its other half
    for (char c : glob) open += c == '{' ? 1 : c == '}' ? -1 : 0, braces = braces && open >= 0;
    braces = braces && open == 0;
    std::string out;
    for (size_t i = 0; i < glob.size(); ++i) {
        open += glob[i] == '{' ? 1 : glob[i] == '}' ? -1 : 0;
        if (glob.compare(i, 2, "**") == 0) out += ".*", ++i;
        else if (glob[i] == '*') out += "[^/]*";
        else if (braces && glob[i] == '{') out += "(?:";
        else if (braces && glob[i] == '}') out += ")";
        else if (braces && open > 0 && glob[i] == ',') out += "|";
        else if (std::isalnum(static_cast<unsigned char>(glob[i])) || static_cast<unsigned char>(glob[i]) > 127 || glob[i] == '/' || glob[i] == '_') out += glob[i];
        else out += std::string("\\") + glob[i];
    }
    return std::regex(out);
}

std::string package_name(const std::string& package) {
    static const std::regex name(R"re("name"\s*:\s*"([^"]+)")re");
    std::smatch m;
    return std::regex_search(package, m, name) ? m[1].str() : "";
}

bool ends_with(const std::string& s, const std::string& end) { return s.size() >= end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0; }

bool is_file(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

// Calls `line` for each line that is not empty or a comment, without the spaces around it.
void each_line(const std::string& text, const std::function<void(const std::string& line, size_t indent)>& line) {
    std::istringstream in(text);
    for (std::string l; std::getline(in, l);) {
        const std::string t = trimmed(l);
        if (!t.empty() && t.size() < 4000 && t[0] != '#' && t.rfind("//", 0) != 0) line(t, l.find_first_not_of(" \t"));
    }
}

// The scripts of composer.json. One can be a list of commands.
std::map<std::string, std::vector<std::string>> composer_scripts(const std::string& json) {
    std::map<std::string, std::vector<std::string>> out;
    static const std::regex scripts(R"re("scripts"\s*:\s*\{)re");
    std::smatch found;
    if (!std::regex_search(json, found, scripts)) return out;
    std::string key;
    bool value = false, list = false;
    for (size_t i = static_cast<size_t>(found.position() + found.length()); i < json.size() && json[i] != '}'; ++i) {
        if (json[i] == ':') value = true;
        if (json[i] == '[') list = true;
        if (json[i] == ']') list = false;
        if (json[i] == ',' && !list) value = false;
        if (json[i] != '"') continue;
        std::string text;
        for (++i; i < json.size() && json[i] != '"'; ++i) {
            if (json[i] == '\\') ++i;
            if (i < json.size()) text += json[i];
        }
        if (value) out[key].push_back(text);
        else key = text;
    }
    return out;
}

// The text between the '(' at `open` and its ')', over several lines too. Brackets in quotes do not count.
std::string in_brackets(const std::string& text, size_t open) {
    char quote = 0;
    int depth = 0;
    for (size_t i = open; i < text.size(); ++i) {
        const char c = text[i];
        if (quote) {
            if (c == '\\') ++i;
            else if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') quote = c;
        else if (c == '(') ++depth;
        else if (c == ')' && --depth == 0) return text.substr(open + 1, i - open - 1);
    }
    return {};
}

// The words in quotes, up to `end`.
Words quoted_words(const std::string& text, size_t from = 0, size_t end = std::string::npos) {
    Words out;
    end = std::min(end, text.size());
    for (size_t i = from; i < end; ++i) {
        if (text[i] != '"' && text[i] != '\'') continue;
        const size_t close = text.find(text[i], i + 1);
        if (close == std::string::npos) break;
        out.push_back(text.substr(i + 1, close - i - 1));
        i = close;
    }
    return out;
}

// The statements of a Meson file, without comments. One can go over several lines.
std::vector<std::string> meson_statements(const std::string& text) {
    std::vector<std::string> out(1);
    int depth = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\'') {
            const std::string quote = text.compare(i, 3, "\'\'\'") == 0 ? "\'\'\'" : "'";
            size_t end = i + quote.size();
            while (end < text.size() && text.compare(end, quote.size(), quote) != 0) end += text[end] == '\\' ? 2 : 1;
            end = std::min(end + quote.size(), text.size());
            out.back() += text.substr(i, end - i);
            i = end - 1;
        } else if (c == '#') {
            while (i + 1 < text.size() && text[i + 1] != '\n') ++i;
        } else if (c == '\n' && depth <= 0) {
            if (out.back() = trimmed(out.back()); !out.back().empty()) out.emplace_back();
        } else {
            depth += c == '(' || c == '[' || c == '{' ? 1 : c == ')' || c == ']' || c == '}' ? -1 : 0;
            out.back() += c;
        }
    }
    out.back() = trimmed(out.back());
    return out;
}

// "foo*", as in "meson test 'foo*'"
bool fits_glob(const std::string& name, const std::string& glob) {
    size_t n = 0, g = 0, star = std::string::npos, from = 0;
    while (n < name.size()) {
        if (g < glob.size() && glob[g] == '*') star = g++, from = n;
        else if (g < glob.size() && (glob[g] == '?' || glob[g] == name[n])) ++g, ++n;
        else if (star != std::string::npos) g = star + 1, n = ++from;
        else return false;
    }
    while (g < glob.size() && glob[g] == '*') ++g;
    return g == glob.size();
}

// The commands of a CMake file with their arguments.
std::vector<std::pair<std::string, Words>> cmake_calls(const std::string& text) {
    std::vector<std::pair<std::string, Words>> out;
    std::string word;
    bool inside = false;
    int depth = 0;
    auto end_word = [&] {
        if (inside && !word.empty()) out.back().second.push_back(word);
        if (inside) word.clear();
    };
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '#') {
            i = text.find('\n', i);
            if (i == std::string::npos) break;
            end_word();
        } else if (c == '[' && word.empty() && i + 1 < text.size() && (text[i + 1] == '=' || text[i + 1] == '[')) {  // [=[name]=]
            const size_t open = text.find('[', i + 1);
            if (open == std::string::npos) break;
            const std::string close = "]" + std::string(open - i - 1, '=') + "]";
            const size_t end = text.find(close, open);
            if (end == std::string::npos) break;
            word = text.substr(open + 1, end - open - 1);
            end_word();
            i = end + close.size() - 1;
        } else if (c == '"' && inside) {
            for (++i; i < text.size() && text[i] != '"'; ++i) {
                if (text[i] == '\\') ++i;
                if (i < text.size()) word += text[i];
            }
        } else if (c == '(') {
            if (!inside) out.emplace_back(word, Words()), word.clear(), inside = true;
            ++depth;
        } else if (c == ')') {
            end_word();
            if (depth > 0 && --depth == 0) inside = false;
        } else if (std::isspace(static_cast<unsigned char>(c))) {
            if (inside) end_word();
            else if (c == '\n') word.clear();
        } else word += c;
    }
    return out;
}

// Variables by their name. A copy costs nothing until one of the two changes.
class Names {
public:
    using Map = std::map<std::string, std::string>;
    using const_iterator = Map::const_iterator;

    Names() = default;
    Names(Map all) : all_(std::make_shared<Shared>(Shared{std::move(all), 0})) {}

    const Map& map() const {
        static const Map none;
        return all_ ? all_->map : none;
    }
    operator const Map&() const { return map(); }
    const_iterator begin() const { return map().begin(); }
    const_iterator end() const { return map().end(); }
    const_iterator find(const std::string& name) const { return map().find(name); }
    const_iterator lower_bound(const std::string& name) const { return map().lower_bound(name); }
    size_t count(const std::string& name) const { return map().count(name); }
    size_t size() const { return map().size(); }
    bool operator==(const Names& o) const { return all_ == o.all_ || (hash() == o.hash() && map() == o.map()); }
    bool operator!=(const Names& o) const { return !(*this == o); }
    size_t hash() const {
        if (!all_) return 1;
        if (!all_->hash) {
            size_t h = 1;
            for (const auto& [name, value] : all_->map) h = (h * 31 + std::hash<std::string>()(name)) * 31 + std::hash<std::string>()(value);
            all_->hash = h ? h : 2;
        }
        return all_->hash;
    }

    // The map of this copy alone
    Map& own() {
        if (!all_) all_ = std::make_shared<Shared>();
        else if (all_.use_count() > 1) all_ = std::make_shared<Shared>(Shared{all_->map, 0});
        all_->hash = 0;
        return all_->map;
    }
    std::string operator[](const std::string& name) const {
        const auto is = find(name);
        return is == end() ? "" : is->second;
    }
    void put(const std::string& name, const std::string& value) {
        if (const auto is = find(name); is == end() || is->second != value) own()[name] = value;
    }
    void erase(const std::string& name) {
        if (count(name)) own().erase(name);
    }

private:
    struct Shared {
        Map map;
        size_t hash = 0;  // 0 if nobody asked yet
    };
    std::shared_ptr<Shared> all_;
};

class Follower {
public:
    explicit Follower(fs::path dir) : base_(std::move(dir)) {}

    // `file` is where the text stands, or empty for the command itself.
    void command(const std::string& text, fs::path dir, const std::string& file) {
        // A noxfile.py can start nox again, and a script itself.
        if (depth_ > 40 || text.size() > 200000 || !once(dir.string() + "\n" + file + "\n" + (handed_ ? joined(*handed_) : "") + "\n" + way_ + text)) return;
        ++depth_;
        follow(text, dir, file);
        --depth_;
    }

    Pinned found;

private:
    std::string started_in_;  // where npm was started
    std::string here_;  // the file whose commands are read

    // for TZ in UTC, read TZ, printf -v TZ, TZ+=x
    void sets_in(const std::string& line, const std::string& where) {
        if ((line.find("TZ") == std::string::npos && line.find("LC_ALL") == std::string::npos) || line.size() > 4000) return;
        static const std::regex sets(R"re((?:^|[\s;&|(])(?:for\s+(TZ|LC_ALL)\s+in\s|(?:read(?:\s+-r)?|printf\s+-v)\s+(TZ|LC_ALL)\b|(TZ|LC_ALL)\+=))re");
        if (std::smatch m; std::regex_search(line, m, sets)) (m.str(1) + m.str(2) + m.str(3) == "TZ" ? found.zone : found.language) = where;
    }

    void follow(const std::string& whole, fs::path dir, const std::string& file) {
        const std::string before = std::exchange(here_, std::string(file.empty() ? here_ : file));
        const std::string text = with_plain_code(whole);
        if (!file.empty()) {
            const Pinned here = pinned_by_command({text}, false);
            if (!here.zone.empty()) found.zone = file;
            if (!here.language.empty()) found.language = file;
            look_for_bun(text);
            static const std::regex bare(R"((^|[\s;&|(/])env(\s+-u\s+\S+)*\s+(-i|-|--ignore-environment)\s)"), unset(R"((^|[\s;&|(])unset\s+([\w-]+\s+)*TZ\b)");
            if (text.size() < 4000 && std::regex_search(text, bare)) found.zone = found.language = file;
            if (text.size() < 4000 && std::regex_search(text, unset)) found.zone = file;
            each_line(text, [&](const std::string& line, size_t) { sets_in(line, file); });
        }
        // export $(cat .env | xargs)
        fs::path at = dir;
        for (const Words& words : commands_in(text)) {
            for (size_t i = 0; i < words.size(); ++i) {
                if (words[i] == "cd" && i + 1 < words.size()) at = (at / words[i + 1]).lexically_normal();
                const bool list = i > 0 && words[i].rfind("$(", 0) == 0 && (words[i - 1] == "export" || words[i - 1] == "env");
                if (list)
                    for (size_t j = i; j < words.size(); ++j) {
                        std::string name = words[j];
                        name.erase(0, name.find_first_not_of("$("));
                        while (!name.empty() && name.back() == ')') name.pop_back();
                        if (!name.empty() && is_file(at / name)) dotenv(at / name);
                    }
            }
        }
        // source <(grep TZ test.env)
        static const std::regex sourced(R"re((?:^|[\s;&|])(?:\.|source)\s+<\(([^()\n]{0,300})\))re");
        if (text.size() < 100000 && text.find("<(") != std::string::npos)
            for (std::sregex_iterator it(text.begin(), text.end(), sourced), end; it != end; ++it)
                for (const Words& words : commands_in((*it)[1].str()))
                    for (const auto& w : words)
                        if (is_file(dir / w)) dotenv(dir / w);
        // while read -r line; do export "$line"; done < test.env
        static const std::regex any(R"re(\bexport\s+"?\$\{?\w+\}?(?:=\S*)?"?\s*(?:;|\n|$))re");
        if (text.size() < 20000 && text.find("read") != std::string::npos && text.find("export") != std::string::npos)
            each_line(text, [&](const std::string& line, size_t) {
                if (line.size() > 4000 || !std::regex_search(line, any)) return;
                for (const Words& words : commands_in(text))
                    for (size_t i = 1; i < words.size(); ++i)
                        if (words[i - 1] == "<" && is_file(dir / words[i])) dotenv(dir / words[i]);
            });
        const auto outside = variables_;
        const auto functions = functions_;
        Shell shell;
        shell.exported = outside;
        shell.arguments = std::exchange(handed_, std::nullopt);
        const Commands commands = commands_of(text);
        run(*commands, 0, commands->size(), dir, shell);
        run_the_rest(*commands, dir, shell);
        variables_ = outside, functions_ = functions, here_ = before;
    }

    // ---- the shell

    enum class Answer { no, yes, perhaps };

    // How things stand at one place of a script
    struct ShellState {
        fs::path dir;
        Names own, exported;
        std::optional<Words> arguments;
        fs::path before;               // cd -
        std::vector<fs::path> pushed;  // pushd
        Answer worked = Answer::perhaps;  // the last command, for && and ||
        bool operator==(const ShellState& o) const { return dir == o.dir && worked == o.worked && arguments == o.arguments && own == o.own && exported == o.exported; }
    };
    using States = std::vector<ShellState>;
    struct Shell {
        Names exported, own;  // variables. A list is "a b", and one with names has "list[name]" too.
        std::optional<Words> arguments;                    // $1 and so on, if they can be told
        fs::path before;
        std::vector<fs::path> pushed;
        Answer worked = Answer::perhaps;
        size_t steps = 0, depth = 0, ways = 0, parts = 0;
        std::set<std::string> inside;  // the functions that run right now
        std::set<size_t> seen;         // how things stood behind each "if"
        States *ends = nullptr, *breaks = nullptr, *returns = nullptr;  // where the part that runs now, its loop and its function put how they end
        std::vector<std::map<std::string, std::map<std::string, std::string>>> locals;  // what the variables of each function hide
    };
    using Commands = std::shared_ptr<const std::vector<Words>>;
    struct ShellFunction {
        Commands body;
        fs::path dir;  // where the shell was when it read this
        bool named = false;  // by any other command
    };
    static constexpr char print_ = '\5';  // stands around the number of a command in $( )

    static constexpr const char* pattern_ = "case)";
    static constexpr char space_ = '\6';  // in quotes in a list: A=("b c" d)
    static constexpr char list_ = '\7';   // starts the text of a list
    static constexpr char refers_ = '\x0e';  // starts the value of "local -n a=b"
    static constexpr char jump_ = '\x0f';    // stands in front of exit, return, break and continue

    static constexpr char code_ = '\x10';  // starts a program in Python, JavaScript or Ruby, in hexadecimal

    static bool is_name(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }
    static std::string plain_code(const std::string& word) {
        std::string out;
        for (size_t i = 1; i + 1 < word.size(); i += 2) out += static_cast<char>((word[i] - 'a') * 16 + (word[i + 1] - 'a'));
        return out;
    }
    // Writes the program in "python -c '...'", "node -e '...'" and "python <<END" as one word, before somebody takes it for shell.
    static std::string with_plain_code(const std::string& text) {
        if (text.find("python") == std::string::npos && text.find("node") == std::string::npos && text.find("zx") == std::string::npos && text.find("ruby") == std::string::npos) return text;
        const auto next_program = [&](size_t from, size_t& size) {
            size_t first = std::string::npos;
            for (const std::string name : {"python", "node", "zx", "ruby"})
                for (size_t at = from; (at = text.find(name, at)) != std::string::npos && at < first; ++at) {
                    const auto edge = [&](size_t i) { return i >= text.size() || std::string(" \t\n;&|()'\"`/").find(text[i]) != std::string::npos; };
                    if (name != "python" && ((at > 0 && !edge(at - 1)) || at + name.size() >= text.size() || (text[at + name.size()] != ' ' && text[at + name.size()] != '\t'))) continue;
                    first = at, size = name.size();
                    break;
                }
            return first;
        };
        std::string out;
        size_t from = 0;
        const auto put = [&](size_t start, const std::string& code, size_t end) {
            out += text.substr(from, start - from) + code_;
            for (const char c : code) out += static_cast<char>('a' + (static_cast<unsigned char>(c) >> 4)), out += static_cast<char>('a' + (static_cast<unsigned char>(c) & 15));
            from = end;
        };
        size_t size = 0;
        for (size_t at = 0; (at = next_program(at, size)) != std::string::npos; at = std::max(at + size, from)) {
            size_t i = at + size;
            const bool python = size == 6;
            while (i < text.size() && (std::isdigit(static_cast<unsigned char>(text[i])) || text[i] == '.')) ++i;
            // Options in front of it
            bool code = false;
            size_t option = i;
            while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) {
                while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) ++i;
                option = i;
                if (code || text[i] != '-') break;
                while (i < text.size() && std::string(" \t\n;&|<>").find(text[i]) == std::string::npos) ++i;
                code = python ? text[i - 1] == 'c' && text[option + 1] != '-' : one_of_these(text.substr(option, i - option), {"-e", "-p", "-pe", "--eval", "--print"});
            }
            if (option >= text.size()) break;
            // Ruby takes several: ruby -e 'a = 1' -e 'p a'
            while (code && option < text.size() && (text[option] == '\'' || text[option] == '"')) {
                const char quote = text[option];
                std::string is;
                size_t end = option + 1;
                for (; end < text.size() && text[end] != quote; ++end) {
                    if (quote == '\'') is += text[end];
                    else if (text[end] == '\\' && end + 1 < text.size() && std::string("\\\"$`").find(text[end + 1]) != std::string::npos) is += text[++end];
                    else if (text[end] == '$' && end + 1 < text.size() && (std::isalnum(static_cast<unsigned char>(text[end + 1])) || std::string("_{(@*").find(text[end + 1]) != std::string::npos)) {
                        // Nobody asks here what a variable is.
                        is += unknown_;
                        ++end;
                        if (const char open = text[end]; open == '{' || open == '(') {
                            for (int depth = 0; end < text.size(); ++end)
                                if (depth += text[end] == open ? 1 : text[end] == (open == '{' ? '}' : ')') ? -1 : 0; depth == 0) break;
                        } else
                            while (end + 1 < text.size() && is_name(text[end + 1])) ++end;
                    } else is += text[end];
                }
                if (end >= text.size()) break;
                put(option, is, end + 1);
                option = text.find_first_not_of(" \t", end + 1);
                if (option == std::string::npos || text.compare(at, 4, "ruby") != 0 || text.compare(option, 2, "-e") != 0) break;
                option = text.find_first_not_of(" \t", option + 2);
            }
            if (!code && text[option] == '<' && option + 1 < text.size() && std::string("<(&").find(text[option + 1]) == std::string::npos) {
                out += text.substr(from, option - from), from = option + 1;  // python < file
            } else if (!code && text.compare(option, 2, "<<") == 0 && text.compare(option, 3, "<<<") != 0) {
                size_t word = option + 2;
                const bool tabs = word < text.size() && text[word] == '-';
                if (tabs) ++word;
                while (word < text.size() && (text[word] == ' ' || text[word] == '\'' || text[word] == '"' || text[word] == '\\')) ++word;
                size_t end = word;
                while (end < text.size() && is_name(text[end])) ++end;
                const std::string sign = text.substr(word, end - word);
                const size_t line = text.find('\n', end);
                if (sign.empty() || line == std::string::npos) continue;
                std::string is;
                for (size_t next = line + 1; next < text.size();) {
                    const size_t stop = std::min(text.find('\n', next), text.size());
                    std::string one = text.substr(next, stop - next);
                    if (tabs) one.erase(0, std::min(one.find_first_not_of('\t'), one.size()));
                    if (one == sign) {
                        const std::string behind = text.substr(end, line - end);
                        put(option, is, stop);
                        out.insert(out.rfind(code_), python ? "-c " : "-e ");
                        out += behind.substr(std::min(behind.find_first_of(" ;&|)"), behind.size()));
                        break;
                    }
                    is += one + "\n", next = stop + 1;
                }
            }
        }
        return out + text.substr(from);
    }

    // Writes a few things in a way that needs no quotes: A=(b c) as A="b c", and "sh -c 'cd $1' _ a" as "( set -- a; cd $1 )".
    static std::string plainer(std::string text) {
        for (size_t at = 0; (at = text.find("=(", at)) != std::string::npos; ++at) {
            size_t name = at;
            const bool more = name > 0 && text[name - 1] == '+';
            if (more) --name;
            const size_t end_of_name = name;
            while (name > 0 && (std::isalnum(static_cast<unsigned char>(text[name - 1])) || text[name - 1] == '_')) --name;
            size_t close = at + 1;
            for (int depth = 0; close < text.size(); ++close)
                if (depth += text[close] == '(' ? 1 : text[close] == ')' ? -1 : 0; depth == 0) break;
            if (name == end_of_name || close >= text.size()) continue;
            std::string inside;
            char quote = 0;
            int depth = 0;
            for (size_t i = at + 2; i < close; ++i) {
                const char c = text[i];
                depth += c == '(' ? 1 : c == ')' ? -1 : 0;
                if (quote ? c == quote : c == '"' || c == '\'') quote = quote ? 0 : c;
                else inside += c == '"' || c == '\'' ? std::string() : std::string(1, c == '\n' ? ' ' : quote && depth == 0 && (c == ' ' || c == '\t') ? space_ : c);
            }
            const std::string own = text.substr(name, end_of_name - name), now = own + (more ? "+=\"" : "=\"") + list_ + inside + "\"";
            text.replace(name, close + 1 - name, now);
            at = name + own.size();
        }
        // ?(a|b) in a pattern
        static const std::regex group(R"re([?*+@]\([^()\s]{0,200}\))re");
        if (text.find("esac") != std::string::npos) text = std::regex_replace(text, group, std::string(1, unknown_));
        // M["a b"]
        static const std::regex named(R"re((\w\[)(?:"([^"'\]\n]{0,200})"|'([^"'\]\n]{0,200})')\])re");
        if (text.find("[\"") != std::string::npos || text.find("['") != std::string::npos) {
            std::string out;
            size_t from = 0;
            for (std::sregex_iterator it(text.begin(), text.end(), named), end; it != end; ++it) {
                std::string key = (*it)[2].str() + (*it)[3].str();
                std::replace(key.begin(), key.end(), ' ', space_);
                out += text.substr(from, static_cast<size_t>(it->position()) - from) + (*it)[1].str() + key + "]";
                from = static_cast<size_t>(it->position() + it->length());
            }
            text = out + text.substr(from);
        }
        for (const std::string last : {"${@: -1}", "${!#}"})
            for (size_t at; (at = text.find(last)) != std::string::npos;) text.replace(at, last.size(), "${@:last}");
        static const std::regex own_shell(R"re(\b(?:ba|da|k|z)?sh((?:\s+-[a-z]+)*)\s+-[a-z]*c\s+(?:'([^']{0,2000})'|"((?:[^"\\]|\\.){0,2000})")([^;&|\n)]{0,500}))re");
        std::string out;
        size_t from = 0;
        for (std::sregex_iterator it(text.begin(), text.end(), own_shell), end; it != end; ++it) {
            std::string inside = (*it)[2].str() + (*it)[3].str();
            for (size_t at = 0; (at = inside.find("\\$", at)) != std::string::npos; ++at) inside.erase(at, 1);
            if (!std::regex_search(inside, std::regex(R"re(\$\{?[1-9@*])re")) || (!(*it)[2].matched && inside.size() == (*it)[3].str().size())) continue;
            Words handed = split((*it)[4].str(), " \t\"'");
            if (!handed.empty() && handed.back() == "\\") handed.pop_back();  // of "\;"
            const auto start = static_cast<size_t>(it->position());
            const size_t line = text.find_last_of(";&|\n", start) == std::string::npos ? 0 : text.find_last_of(";&|\n", start) + 1;
            const std::string front = text.substr(line, start - line);
            if (front.find("xargs") != std::string::npos && front.find("-I") == std::string::npos) handed.emplace_back(1, unknown_);
            for (auto& w : handed)
                if (w == "{}" || (front.find("xargs") != std::string::npos && w == "%")) w = std::string(1, unknown_);
            if (!handed.empty()) handed.erase(handed.begin());  // $0
            out += text.substr(from, start - from) + "\n( set -- " + joined(handed) + "\n" + inside + "\n)\n";
            from = start + static_cast<size_t>(it->length());
        }
        return out + text.substr(from);
    }

    // A script can read the same file or function many times over.
    Commands commands_of(const std::string& text) {
        if (const auto is = read_.find(text); is != read_.end()) return is->second;
        auto all = std::make_shared<const std::vector<Words>>(shell_commands(text, printed_));
        if ((read_size_ += text.size()) < kept_) read_.emplace(text, all);
        return all;
    }
    Commands commands_in_file(const fs::path& file) {
        const auto [is, isNew] = read_files_.try_emplace(file.lexically_normal().string());
        if (isNew) is->second = commands_of(shell_code(own_folder_in(file)));
        return is->second;
    }

    // Like commands_in(), but ( ) && || and | are commands too, and $( ) and ` ` are part of a word.
    static std::vector<Words> shell_commands(const std::string& raw, Words& printed) {
        const std::string text = plainer(raw);
        const size_t before = printed.size();
        bool closed = true;
        auto out = shell_commands(text, printed, true, closed);
        if (closed) return out;
        printed.resize(before);  // Nobody knows what stands in quotes, so all counts.
        return shell_commands(text, printed, false, closed);
    }

    static std::vector<Words> shell_commands(const std::string& text, Words& printed, bool signs, bool& closed) {
        std::vector<Words> out;
        char quote = 0;
        std::string plain;
        auto flush = [&] {
            for (auto& words : commands_in(plain))
                if (!words.empty()) out.push_back(std::move(words));
            plain.clear();
        };
        size_t open = 0;
        for (size_t i = 0; i < text.size(); ++i) {
            const bool tick = text[i] == '`';
            if (signs && text[i] == '\\' && quote != '\'' && i + 1 < text.size() && text[i + 1] != '\n') {
                plain += text[i++];
                if (text[i] != '(' && text[i] != ')' && text[i] != '$' && text[i] != '`') {
                    plain += text[i];
                    continue;
                }
            }
            if (signs && (quote ? text[i] == quote : text[i] == '"' || text[i] == '\'')) quote = quote ? 0 : text[i];
            if (tick || (text[i] == '$' && i + 1 < text.size() && text[i + 1] == '(')) {
                size_t end = i + (tick ? 1 : 2);
                for (int depth = 1; end < text.size(); ++end) {
                    if (tick ? text[end] == '`' : text[end] == ')' && --depth == 0) break;
                    if (!tick && text[end] == '(') ++depth;
                }
                if (end < text.size()) {
                    const size_t from = i + (tick ? 1 : 2);
                    plain += print_ + std::to_string(printed.size()) + print_;
                    printed.push_back(text.substr(from, end - from));
                    i = end;
                    continue;
                }
            }
            if (text[i] == '(' || text[i] == ')') {  // a ) alone ends a pattern of "case"
                flush();
                out.push_back({text[i] == '(' || open > 0 ? std::string(1, text[i]) : pattern_});
                if (text[i] == '(') ++open;
                else if (open > 0) --open;
                continue;
            }
            if (text.compare(i, 2, ";;") == 0) {
                flush();
                out.push_back({";;"});
                ++i;
                continue;
            }
            if (signs && !quote && (text[i] == '|' || text.compare(i, 2, "&&") == 0) && !(i > 0 && text[i - 1] == '>')) {
                flush();
                const bool two = i + 1 < text.size() && text[i + 1] == text[i];
                out.push_back({text.substr(i, two ? 2 : 1)});
                i += two || (i + 1 < text.size() && text[i + 1] == '&');  // |&
                continue;
            }
            if (signs && !quote && std::isalpha(static_cast<unsigned char>(text[i])) && (i == 0 || std::isspace(static_cast<unsigned char>(text[i - 1])) || text[i - 1] == ';'))
                for (const std::string word : {"exit", "return", "break", "continue"}) {
                    if (text.compare(i, word.size(), word) != 0 || (i + word.size() < text.size() && (std::isalnum(static_cast<unsigned char>(text[i + word.size()])) || text[i + word.size()] == '_' || text[i + word.size()] == '='))) continue;
                    const size_t last = plain.find_last_not_of(" \t");
                    const size_t start = last == std::string::npos ? 0 : plain.find_last_of(" \t\n;&", last) + 1;
                    if (last == std::string::npos || std::string("\n;&").find(plain[last]) != std::string::npos || one_of_these(plain.substr(start, last + 1 - start), {"then", "else", "do", "{"})) plain += jump_;
                }
            plain += text[i];
        }
        flush();
        closed = !quote;
        return out;
    }

    // ---- the variables of the shell

    // The name behind "local -n"
    static std::string meant(const Shell& shell, std::string name) {
        for (int i = 0; i < 10; ++i) {
            const size_t open = name.find('[');
            const auto is = shell.own.find(name.substr(0, open));
            if (is == shell.own.end() || is->second.size() < 2 || is->second[0] != refers_) break;
            name = is->second.substr(1) + (open == std::string::npos ? "" : name.substr(open));
        }
        return name;
    }

    static auto elements(const Names& own, const std::string& list) { return std::pair(own.lower_bound(list + "["), own.lower_bound(list + "\\")); }

    // Writes a list anew after one of its elements changed.
    static void gather(Names& own, const std::string& list) {
        std::string all;
        const auto [from, to] = elements(own, list);
        for (auto it = from; it != to && all.size() < 5000; ++it) {
            std::string value = it->second;
            std::replace(value.begin(), value.end(), ' ', space_);
            all += (all.empty() ? "" : " ") + value;
        }
        own.put(list, list_ + all);
    }

    // Whether the value of a variable is a list, and what it is without the sign for that
    static bool is_list(const std::string& value) { return !value.empty() && value[0] == list_; }
    static std::string bare(const std::string& value) { return is_list(value) ? value.substr(1) : value; }

    // Gives each element of a list its number.
    static void spread(Names& own, const std::string& list) {
        const auto [from, to] = elements(own, list);
        if (from != to || !own.count(list)) return;
        const std::string is = own[list];
        const Words all = is_list(is) ? split(is.substr(1), " \t\r\n") : is.empty() ? Words() : Words{is};
        for (size_t i = 0; i < all.size() && i < 500; ++i) own.put(list + "[" + std::to_string(i) + "]", spaced(all[i]));
    }

    static std::string spaced(std::string text) {
        std::replace(text.begin(), text.end(), space_, ' ');
        return text;
    }

    static void forget(Names& own, const std::string& name) {
        if (const size_t open = name.find('['); open != std::string::npos) {
            spread(own, name.substr(0, open));
            own.erase(name);
            return gather(own, name.substr(0, open));
        }
        if (const auto [from, to] = elements(own, name); from != to) {
            auto& all = own.own();
            all.erase(all.lower_bound(name + "["), all.lower_bound(name + "\\"));
        }
        own.erase(name);
    }

    static void set(Shell& shell, std::string name, std::string value) {
        const bool more = !name.empty() && name.back() == '+';
        if (more) name.pop_back();
        if (const auto is = shell.own.find(name); is != shell.own.end() && is->second == std::string(1, refers_)) return shell.own.put(name, refers_ + value);  // local -n a; a=b
        name = meant(shell, name);
        std::replace(name.begin(), name.end(), ' ', space_);
        auto& own = shell.own;
        if (const size_t open = name.find('['); open != std::string::npos) {
            const std::string list = name.substr(0, open);
            spread(own, list);
            if (const auto [from, to] = elements(own, list); std::distance(from, to) > 500) return;
            own.put(name, (more ? own[name] : "") + spaced(value));
            return gather(own, list);
        }
        const bool list = is_list(value);
        if (list) value.erase(0, 1);
        else value = spaced(value);
        static const std::regex named(R"re(^(\[[^\]]*\])=)re");
        const Words parts = list ? split(value, " \t\r\n") : Words();
        const bool names = std::any_of(parts.begin(), parts.end(), [](const std::string& p) { return p[0] == '[' && std::regex_search(p.substr(0, 300), named); });
        if (list && more && !names) {
            if (const auto [from, to] = elements(own, name); from != to) {
                size_t next = static_cast<size_t>(std::distance(from, to));
                for (const auto& p : parts) own.put(name + "[" + std::to_string(next++) + "]", spaced(p));
                return gather(own, name);
            }
        }
        if (names) {
            if (!more) forget(own, name);
            else spread(own, name);
            size_t next = 0;
            for (const auto& p : parts) {
                std::smatch m;
                const std::string front = p.substr(0, 300);
                if (next > 500) break;
                if (std::regex_search(front, m, named)) own.put(name + m[1].str(), spaced(p.substr(static_cast<size_t>(m.length()))));
                else own.put(name + "[" + std::to_string(next) + "]", spaced(p));
                ++next;
            }
            return gather(own, name);
        }
        const std::string old = more ? own[name] : "";
        if (more && !list && is_list(old)) return set(shell, name + "[0]+", value);
        if (const auto [from, to] = elements(own, name); from != to) forget(own, name);
        value = bare(old) + (list && !old.empty() ? " " : "") + value;
        if (value.size() >= 500) value = joined(different(split(value, " \t\r\n")));  // a list that a loop adds to
        if (shell.exported.count(name)) shell.exported.put(name, spaced(value));
        own.put(name, (list ? std::string(1, list_) : "") + value);
    }

    // ${list[key]}, or nothing if there is no such element
    static std::optional<std::string> element(const Shell& shell, const std::string& list, std::string key, const std::string& all) {
        std::replace(key.begin(), key.end(), ' ', space_);
        const auto from = shell.own.lower_bound(list + "["), to = shell.own.lower_bound(list + "\\");
        if (const auto is = shell.own.find(list + "[" + key + "]"); is != shell.own.end()) return is->second;
        if (has_unknown(key) || key.find('$') != std::string::npos || std::any_of(from, to, [](const auto& e) { return has_unknown(e.first); })) return std::string(1, unknown_);
        // A number, "n", "n + 1" or "-1"
        static const std::regex sum(R"re(^(-?\w+)(?:([+-])(\d{1,6}))?$)re");
        std::smatch m;
        key.erase(std::remove(key.begin(), key.end(), space_), key.end());
        if (key.size() > 100 || !std::regex_match(key, m, sum)) return from == to ? std::optional<std::string>(std::string(1, unknown_)) : std::nullopt;
        std::string first = m[1].str();
        if (first[0] != '-' && !std::isdigit(static_cast<unsigned char>(first[0]))) {
            const auto is = shell.own.find(first);
            if (is != shell.own.end() && !is->second.empty() && is->second.find_first_not_of("0123456789") == std::string::npos) first = is->second;
            else return from == to ? std::optional<std::string>(std::string(1, unknown_)) : std::nullopt;
        }
        const Words parts = is_list(all) ? split(all.substr(1), " \t\r\n") : all.empty() ? Words() : Words{all};
        long number = std::atol(first.c_str()) + (m[2].matched ? (m[2] == "-" ? -1 : 1) * std::atol(m[3].str().c_str()) : 0);
        if (from != to)
            if (const auto is = shell.own.find(list + "[" + std::to_string(number) + "]"); is != shell.own.end()) return is->second;
        if (number < 0) number += static_cast<long>(parts.size());
        if (has_unknown(all)) return std::string(1, unknown_);
        if (number < 0 || number >= static_cast<long>(parts.size()) || (from != to && first[0] != '-')) return std::nullopt;
        return spaced(parts[static_cast<size_t>(number)]);
    }

    // Where the bracket that opens at `open` closes
    static size_t end_of_bracket(const std::string& w, size_t open) {
        int depth = 0;
        for (size_t i = open; i < w.size(); ++i)
            if (depth += w[i] == w[open] ? 1 : w[i] == (w[open] == '{' ? '}' : ']') ? -1 : 0; depth == 0) return i;
        return w.find(w[open] == '{' ? '}' : ']', open);
    }

    // Puts in what $NAME and $(command) stand for. A part that only running it could tell becomes unknown_.
    Words filled_in(const Words& words, const fs::path& dir, Shell& shell) {
        Words out;
        for (std::string w : words) {
            // ~+/a and ~-/a, also in D=~+/a
            for (const size_t at : {size_t{0}, w.find("=~") == std::string::npos ? size_t{0} : w.find("=~") + 1})
                if (w.size() > at + 1 && w[at] == '~' && (w.size() == at + 2 || w[at + 2] == '/')) {
                    const char which = w[at + 1];
                    const auto number = static_cast<size_t>(which - '0');
                    if (which == '+' || which == '0') w.replace(at, 2, dir.string());
                    else if (which == '-' && !shell.before.empty()) w.replace(at, 2, shell.before.string());
                    else if (which > '0' && which <= '9' && number <= shell.pushed.size()) w.replace(at, 2, shell.pushed[shell.pushed.size() - number].string());
                }
            if (w.find_first_of(std::string("$") + print_) == std::string::npos) {
                if (w.size() > 3 && w[0] != '-' && w.find('=') == std::string::npos && w.find('{') < w.find(',') && w.find(',') < w.find('}') && w.find('}') != std::string::npos)
                    for (const auto& one : expand_braces(w)) out.push_back(one);  // {a,b}
                else out.push_back(w);
                continue;
            }
            std::string text;
            bool several = false;
            for (size_t i = 0; i < w.size(); ++i) {
                if (w[i] == print_) {
                    const size_t end = w.find(print_, i + 1);
                    if (end == std::string::npos) break;
                    const size_t which = static_cast<size_t>(std::atoi(w.c_str() + i + 1));
                    if (which >= printed_.size()) break;
                    const std::string inside = with_arguments(printed_[which], shell);
                    command(inside, dir, "");  // out=$(npm test)
                    Makefile here;
                    here.dir = dir;
                    std::string quiet = inside;
                    for (const std::string to : {"2>/dev/null", "2>&1", "&>/dev/null", ">/dev/null", "> /dev/null"})
                        for (size_t at; (at = quiet.find(to)) != std::string::npos;) quiet.erase(at, to.size());
                    for (const char c : shell_output(quiet, here, false))
                        if (!is_unknown(c)) text += c;
                        else if (text.empty() || text.back() != unknown_) text += unknown_;
                    several = true;
                    i = end;
                } else if (w[i] == '\\' && i + 1 < w.size() && w[i + 1] == '$') continue;  // sh -c "make -C \$D"
                else if (w[i] == '$' && i + 1 < w.size()) {
                    const bool braces = w[i + 1] == '{';
                    size_t end = i + 1 + braces;
                    if (shell.arguments && end < w.size() && (w[end] == '@' || w[end] == '*' || w[end] == '#') && (!braces || (end + 1 < w.size() && w[end + 1] == '}'))) {
                        text += w[end] == '#' ? std::to_string(shell.arguments->size()) : joined(*shell.arguments);
                        several = true;
                        i = end + braces;
                        continue;
                    }
                    while (end < w.size() && (std::isalnum(static_cast<unsigned char>(w[end])) || w[end] == '_')) ++end;
                    if (shell.arguments && braces && w.compare(end, 2, "@:") == 0 && w.back() == '}') {  // ${@:2}
                        const auto first = w[end + 2] == 'l' ? shell.arguments->size() : static_cast<size_t>(std::max(1, std::atoi(w.c_str() + end + 2)));
                        if (first > 0 && first <= shell.arguments->size()) text += joined(Words(shell.arguments->begin() + static_cast<long>(first) - 1, shell.arguments->end()));
                        several = true;
                        i = w.size() - 1;
                        continue;
                    }
                    if (!braces && std::isdigit(static_cast<unsigned char>(w[i + 1]))) end = i + 2;
                    const std::string name = w.substr(i + 1 + braces, end - i - 1 - braces);
                    if (shell.arguments && !name.empty() && name != "0" && name.find_first_not_of("0123456789") == std::string::npos) {
                        const auto number = static_cast<size_t>(std::atoi(name.c_str()));
                        shell.own.put(name, number <= shell.arguments->size() ? (*shell.arguments)[number - 1] : "");
                    }
                    const size_t close = braces ? end_of_bracket(w, i + 1) : std::string::npos;
                    auto put = [&](const std::string& what, size_t last) {
                        text += what;
                        several = true;
                        i = last;
                    };
                    // ${!name}, ${!list[@]}, ${!front@} and ${#list[@]}
                    if (name.empty() && close != std::string::npos && (w[end] == '!' || w[end] == '#') && end + 1 < close) {
                        size_t behind = end + 1;
                        while (behind < close && (std::isalnum(static_cast<unsigned char>(w[behind])) || w[behind] == '_')) ++behind;
                        const std::string of = w.substr(end + 1, behind - end - 1), rest = w.substr(behind, close - behind), list = meant(shell, of);
                        const bool all = rest == "[@]" || rest == "[*]";
                        const auto is = shell.own.find(all ? list : of);
                        const auto [from, to] = elements(shell.own, list);
                        const auto size = all && from != to ? static_cast<size_t>(std::distance(from, to)) : is == shell.own.end() ? 0 : split(bare(is->second), " \t\r\n").size();
                        if (w[end] == '#') {
                            if (!of.empty() && (rest.empty() || all) && is != shell.own.end() && !has_unknown(is->second)) put(std::to_string(all ? size : is->second.size()), close);
                            else if (!of.empty() && all && is == shell.own.end()) put("0", close);
                            else put(std::string(1, unknown_), close);
                        } else if (all) {
                            Words keys;
                            if (from != to)
                                for (auto it = from; it != to; ++it) keys.push_back(it->first.substr(list.size() + 1, it->first.size() - list.size() - 2));
                            else
                                for (size_t n = 0; n < size && n < 500; ++n) keys.push_back(std::to_string(n));
                            put(joined(keys), close);
                        } else if (rest == "@" || rest == "*") {
                            std::set<std::string> names;
                            for (const auto* known : {&shell.own, &variables_})
                                for (auto it = known->lower_bound(of); it != known->end() && it->first.rfind(of, 0) == 0; ++it) names.insert(it->first.substr(0, it->first.find('[')));
                            put(joined(Words(names.begin(), names.end())), close);
                        } else if (is != shell.own.end() && is->second.size() > 1 && is->second[0] == refers_) put(is->second.substr(1), close);
                        else {
                            const std::string other = of.empty() ? "" : joined(filled_in({"${" + of + "}"}, dir, shell));
                            if (other.empty() || has_unknown(other) || (!std::isalnum(static_cast<unsigned char>(other[0])) && other[0] != '_') || other.find_first_of("${} ") != std::string::npos) put(std::string(1, unknown_), close);
                            else put(joined(filled_in({"${" + other + rest + "}"}, dir, shell)), close);
                        }
                        continue;
                    }
                    // What the variable is, or its element
                    std::string value, real = meant(shell, name);
                    bool known = false;
                    if (!name.empty() && name != "TZ" && name != "LC_ALL") {
                        std::string key;
                        bool in_list = false;
                        if (const size_t open = real.find('['); open != std::string::npos) key = real.substr(open + 1, real.size() - open - 2), real.erase(open), in_list = true;
                        const auto own = shell.own.find(real), given = variables_.find(real);
                        known = own != shell.own.end() || given != variables_.end();
                        if (known) value = own != shell.own.end() ? own->second : given->second;
                        else if (name == "PWD" || (name == "OLDPWD" && !shell.before.empty())) value = (name == "PWD" ? dir : shell.before).string(), known = true;
                        if (known && !value.empty() && value[0] == refers_) value = std::string(1, unknown_);
                        if (const size_t bracket = close != std::string::npos && end < w.size() && w[end] == '[' ? end_of_bracket(w, end) : std::string::npos; bracket < close) {
                            key = w.substr(end + 1, bracket - end - 1);
                            if (key.find_first_of(std::string("$") + print_) != std::string::npos) key = joined(filled_in({key}, dir, shell));
                            in_list = true;
                            end = bracket + 1;
                        }
                        if (in_list && (key == "@" || key == "*")) {
                            static const std::regex part(R"re(^:\s*(\d{1,4})(?::(\d{1,4}))?$)re");
                            const std::string cut = w.substr(end, close - end);
                            if (std::smatch m; known && std::regex_match(cut, m, part)) {  // ${list[@]:1}
                                Words all = split(bare(value), " \t\r\n");
                                all.erase(all.begin(), all.begin() + static_cast<long>(std::min<size_t>(all.size(), static_cast<size_t>(std::atoi(m[1].str().c_str())))));
                                if (m[2].matched && all.size() > static_cast<size_t>(std::atoi(m[2].str().c_str()))) all.resize(static_cast<size_t>(std::atoi(m[2].str().c_str())));
                                put(joined(all), close);
                                continue;
                            }
                            value = bare(value);
                        } else if (in_list) {
                            const auto one = element(shell, real, key, value);
                            known = one && known;
                            value = one.value_or("");
                        } else if (is_list(value)) {
                            const auto first = element(shell, real, "0", value);
                            value = first.value_or("");
                        }
                        if (in_list && !known) {
                            known = true;  // nothing
                            if (w[end] == '}') {
                                put("", close);
                                continue;
                            }
                        }
                    }
                    if (name.empty() || name == "TZ" || name == "LC_ALL") {
                        if (close != std::string::npos && name.empty() && w[end] == '!') put(std::string(1, unknown_), close);
                        else text += w[i];
                        continue;
                    }
                    const std::string cut = close == std::string::npos ? "" : w.substr(end, close - end);  // what stands behind the name
                    // ${MAKE:-make}, ${X+a}
                    if (const size_t sign = cut.find_first_not_of(":"); sign < 2 && std::string("-=?+").find(cut[sign]) != std::string::npos) {
                        const bool there = !value.empty();
                        const std::string other = cut.substr(sign + 1);
                        std::string now = value;
                        if ((cut[sign] == '+') == there) now = other.empty() || cut[sign] == '?' ? "" : joined(filled_in({other}, dir, shell));
                        else if (cut[sign] == '+') now.clear();
                        if (cut[sign] == '=' && !there) set(shell, name, now);
                        put(now, close);
                        continue;
                    }
                    if (!known) {
                        text += w[i];
                        continue;
                    }
                    if (cut.empty()) {
                        put(value, braces ? close == std::string::npos ? w.size() : close : end - 1);
                        continue;
                    }
                    if (has_unknown(value)) {
                        put(std::string(1, unknown_), close);
                        continue;
                    }
                    // ${f/a/b}
                    if (cut[0] == '/' && cut.find_first_of("*?[$") == std::string::npos) {
                        const bool all = cut.size() > 1 && cut[1] == '/';
                        const size_t middle = std::min(cut.find('/', 1 + all), cut.size());
                        const std::string old = cut.substr(1 + all, middle - 1 - all), now = middle < cut.size() ? cut.substr(middle + 1) : "";
                        for (size_t at = 0; !old.empty() && (at = value.find(old, at)) != std::string::npos && value.size() < 100000; at += now.size()) {
                            value.replace(at, old.size(), now);
                            if (!all) break;
                        }
                        put(value, close);
                        continue;
                    }
                    // ${f%/*} and ${f##*/}
                    if (cut[0] == '%' || cut[0] == '#') {
                        const bool twice = cut.size() > 1 && cut[1] == cut[0], front = cut[0] == '#';
                        const std::string off = cut.find('$') == std::string::npos ? cut.substr(1 + twice) : joined(filled_in({cut.substr(1 + twice)}, dir, shell));
                        size_t best = 0;  // how many characters go
                        for (size_t n = 1; n <= value.size() && !(best && !twice); ++n)
                            if (fits_glob(front ? value.substr(0, n) : value.substr(value.size() - n), off)) best = n;
                        put(has_unknown(off) ? std::string(1, unknown_) : front ? value.substr(best) : value.substr(0, value.size() - best), close);
                        continue;
                    }
                    // ${f:1:2}, ${f^^} and ${f,,}
                    static const std::regex part(R"re(^:(\d{1,4})(?::(\d{1,4}))?$)re");
                    if (std::smatch m; std::regex_match(cut, m, part)) put(value.substr(std::min(value.size(), static_cast<size_t>(std::atoi(m[1].str().c_str()))), m[2].matched ? static_cast<size_t>(std::atoi(m[2].str().c_str())) : std::string::npos), close);
                    else if (cut == "^^" || cut == ",,") {
                        std::transform(value.begin(), value.end(), value.begin(), [&](unsigned char c) { return static_cast<char>(cut == "^^" ? std::toupper(c) : std::tolower(c)); });
                        put(value, close);
                    } else put(std::string(1, unknown_), close);
                } else text += w[i];
            }
            const size_t equals = text.find('=');
            if (several && (equals == std::string::npos || text.find(' ') < equals)) {
                for (const auto& one : split(text, " \t\r\n")) out.push_back(spaced(one));
            } else out.push_back(equals != std::string::npos && is_list(text.substr(equals + 1)) ? text : spaced(text));
        }
        return out;
    }

    // Where the loop ends that starts with command i
    static size_t end_of_loop(const std::vector<Words>& all, size_t i, size_t end) {
        int depth = 1;
        for (++i; i < end; ++i) {
            size_t w = 0;
            while (w < all[i].size() && (all[i][w] == "do" || all[i][w] == "then" || all[i][w] == "else" || all[i][w] == "{")) ++w;
            if (w >= all[i].size()) continue;
            if (all[i][w] == "for" || all[i][w] == "while" || all[i][w] == "until") ++depth;
            if (all[i][w] == "done" && --depth == 0) return i;
        }
        return end;
    }

    static bool one_of_these(const std::string& word, std::initializer_list<const char*> list) {
        return std::any_of(list.begin(), list.end(), [&](const char* w) { return word == w; });
    }

    static Words different(const Words& words) {
        Words out;
        std::set<std::string> seen;
        for (const auto& w : words)
            if (seen.insert(w).second) out.push_back(w);
        return out;
    }

    // $1 and "$@" in a command that stands in $( )
    static std::string with_arguments(std::string text, const Shell& shell) {
        if (!shell.arguments) return text;
        for (size_t at = 0; (at = text.find('$', at)) != std::string::npos; ++at) {
            const bool braces = text.compare(at, 2, "${") == 0;
            const size_t name = at + 1 + braces;
            if (name >= text.size() || (braces && (name + 1 >= text.size() || text[name + 1] != '}'))) continue;
            std::string is;
            if (text[name] == '@' || text[name] == '*') is = joined(*shell.arguments);
            else if (text[name] < '1' || text[name] > '9') continue;
            else if (const auto number = static_cast<size_t>(text[name] - '1'); number < shell.arguments->size()) is = (*shell.arguments)[number];
            text.replace(at, 2 + 2 * braces, is);
            at += is.size() - 1;
        }
        return text;
    }

    // Whether command c starts a function: "a() {", "a() (", "function a {". If so, what is in it is from `body` to `end`.
    static bool defines(const std::vector<Words>& all, size_t c, std::string& name, size_t& body, size_t& end) {
        size_t open = c;
        if (all[c][0] == "function" && all[c].size() > 1) {
            name = all[c][1];
            if (c + 2 < all.size() && all[c + 1][0] == "(" && all[c + 2][0] == ")") open = c + 3;
            else if (all[c].size() == 2) open = c + 1;
        } else {
            if (c + 3 >= all.size() || all[c + 1][0] != "(" || all[c + 2][0] != ")" || all[c].back() == "(") return false;
            name = all[c].back(), open = c + 3;
        }
        if (open >= all.size() || (open > c && all[open][0] != "{" && all[open][0] != "(")) return false;
        const bool round = open > c && all[open][0] == "(";
        int depth = 0;
        for (end = open; end < all.size(); ++end)
            for (const auto& w : all[end]) {
                depth += w == (round ? "(" : "{") ? 1 : w == (round ? ")" : "}") ? -1 : 0;
                if (depth == 0 && w == (round ? ")" : "}")) {
                    body = open;
                    return ++end, true;
                }
            }
        return false;
    }

    // Functions that no command names. One like "$cmd" or eval can still start them, with nobody knows what.
    void run_the_rest(const std::vector<Words>& all, const fs::path& dir, Shell& shell) {
        const bool can = std::any_of(all.begin(), all.end(), [](const Words& words) {
            size_t i = 0;
            while (i < words.size() && (in_front(words[i]) || words[i] == "{")) ++i;
            return (i < words.size() && (words[i] == "trap" || (words[i][0] == '$' && words[i].find("MAKE") == std::string::npos)));
        });
        if (!can) return;
        for (const auto& [name, f] : std::map(functions_)) {
            if (functions_[name].named || f.dir.empty() || !once("rest " + name + " " + dir.string() + " " + std::to_string(f.body->size()))) continue;
            shell.arguments = Words(9, std::string(1, unknown_));
            finish(*f.body, 0, f.body->size(), dir, shell);
        }
    }

    static ShellState state_of(const Shell& shell, const fs::path& dir) { return {dir, shell.own, shell.exported, shell.arguments, shell.before, shell.pushed, shell.worked}; }

    static fs::path go_to(const ShellState& state, Shell& shell) {
        shell.own = state.own, shell.exported = state.exported, shell.arguments = state.arguments, shell.before = state.before, shell.pushed = state.pushed, shell.worked = state.worked;
        return state.dir;
    }

    static void add(States& all, const States& more) {
        for (const auto& s : more)
            if (std::find(all.begin(), all.end(), s) == all.end()) all.push_back(s);
    }

    // Leaves one for each folder. A variable that they do not agree on is unknown then.
    static States fewer(States all) {
        States out;
        for (auto& e : all) {
            const auto same = std::find_if(out.begin(), out.end(), [&](const ShellState& f) { return f.dir == e.dir; });
            if (same == out.end()) {
                out.push_back(std::move(e));
                continue;
            }
            for (auto [mine, its] : {std::pair(&same->own, &e.own), std::pair(&same->exported, &e.exported)}) {
                if (*mine == *its) continue;
                for (const auto& [name, value] : *its) mine->put(name, mine->count(name) && (*mine)[name] != value ? std::string(1, unknown_) : value);
            }
            if (same->arguments != e.arguments) same->arguments = Words(9, std::string(1, unknown_));
            same->worked = Answer::perhaps;
        }
        return out;
    }

    // Runs a part of a script, and returns every way it can end. That is none if it always leaves the script.
    States finish(const std::vector<Words>& all, size_t from, size_t to, const fs::path& dir, Shell& shell) {
        States ends;
        const auto outside = std::exchange(shell.ends, &ends);
        ++shell.parts;
        run(all, from, to, dir, shell);
        shell.ends = outside;
        return ends;
    }

    // Goes on in a function of the shell
    States call(const std::string& name, Words arguments, const fs::path& dir, Shell& shell) {
        functions_[name].named = true;
        if (shell.depth > 20 || (steps_ > most_ && !once("function " + name))) return {state_of(shell, dir)};
        const Commands body = functions_[name].body;
        const auto outside = shell.arguments;
        arguments.erase(std::remove_if(arguments.begin(), arguments.end(), [](const std::string& w) { return w.empty() || w.find_first_of("<>") != std::string::npos; }), arguments.end());
        const std::string own = name + " " + joined(arguments) + "\n" + dir.string();
        if (!shell.inside.insert(own).second) return {state_of(shell, dir)};  // It calls itself.
        shell.arguments = std::move(arguments);
        ++shell.depth;
        shell.locals.emplace_back();
        States returns;
        const auto over = std::exchange(shell.returns, &returns), loop = std::exchange(shell.breaks, nullptr);
        shell.worked = Answer::perhaps;
        States ends = finish(*body, 0, body->size(), dir, shell);
        add(ends, returns);
        shell.returns = over, shell.breaks = loop;
        const auto hidden = std::move(shell.locals.back());
        shell.locals.pop_back();
        --shell.depth;
        shell.inside.erase(own);
        States out;
        for (auto& e : ends) {
            for (const auto& [variable, was] : hidden) {
                forget(e.own, variable);
                if (!was.empty()) e.own.own().insert(was.begin(), was.end());
            }
            Words numbers;  // $1 of the function
            for (auto it = e.own.lower_bound("0"); it != e.own.end() && it->first[0] <= '9'; ++it)
                if (it->first.find_first_not_of("0123456789") == std::string::npos) numbers.push_back(it->first);
            for (const auto& number : numbers) e.own.erase(number);
            e.arguments = outside;
            add(out, {e});
        }
        return out.size() > (steps_ > many_ ? 1 : 12) ? fewer(std::move(out)) : out;
    }

    // The options that getopts would find, each with its value. The last one has no name.
    static std::vector<std::pair<std::string, std::string>> options(const std::string& letters, const Shell& shell) {
        std::vector<std::pair<std::string, std::string>> out;
        const Words& given = *shell.arguments;
        size_t next = 0;
        for (; next < given.size() && given[next].size() > 1 && given[next][0] == '-' && given[next] != "--"; ++next) {
            const std::string word = given[next];
            for (size_t i = 1; i < word.size(); ++i) {
                const size_t at = letters.find(word[i], letters[0] == ':');
                const bool value = at != std::string::npos && at + 1 < letters.size() && letters[at + 1] == ':';
                out.emplace_back(std::string(1, word[i]), !value ? "" : i + 1 < word.size() ? word.substr(i + 1) : next + 1 < given.size() ? given[++next] : "");
                if (value || next >= given.size()) break;
            }
        }
        out.emplace_back("", std::to_string(next + 1));
        return out;
    }

    // How many commands belong to the one at `i`: ( ... ), { ... } or a loop as a whole
    static size_t length_of(const std::vector<Words>& all, size_t i, size_t to) {
        const bool round = all[i][0] == "(", braces = all[i][0] == "{";
        int depth = 0;
        for (size_t c = i; c < to; ++c) {
            if (round || braces) {
                for (const auto& w : all[c]) {
                    depth += w == (round ? "(" : "{") ? 1 : w == (round ? ")" : "}") ? -1 : 0;
                    if (depth == 0) return c + 1 - i;
                }
                continue;
            }
            size_t w = 0;
            while (w + 1 < all[c].size() && one_of_these(all[c][w], {"do", "then", "else", "{", "!", "time"})) ++w;
            depth += one_of_these(all[c][w], {"if", "case", "for", "while", "until"}) ? 1 : one_of_these(all[c][w], {"fi", "esac", "done"}) ? -1 : 0;
            if (depth <= 0) return c + 1 - i;
        }
        return 1;
    }

    // Whether a command works, for the && or || behind it. In front of && a usual one counts as "yes", since a script that fails tells nothing.
    static Answer works(const Words& words, const fs::path& dir, bool either) {
        size_t i = 0;
        while (i + 1 < words.size() && one_of_these(words[i], {"do", "then", "else", "{", "}", "time", "command"})) ++i;
        if (i >= words.size()) return Answer::perhaps;
        if (words[i] == "false") return Answer::no;
        if (one_of_these(words[i], {"!", "[", "[[", "test"})) return condition(words, i, dir);
        static const std::set<std::string> usual = {":", "true", "cd", "pushd", "popd", "mkdir", "cp", "mv", "rm", "ln", "echo", "printf", "export", "set", "shift", "local", "declare", "typeset", "readonly", "source", ".", "make", "gmake", "npm", "npx", "yarn", "pnpm", "bun", "go", "cargo", "cmake", "ninja",
                                                    "pip", "pip3", "python", "python3", "pytest", "tox", "node", "tar", "touch", "sleep", "sed", "cat", "apt-get", "chmod", "eval", "unset", "trap"};
        std::error_code ec;
        const bool sure = words[i].find('=') != std::string::npos || one_of_these(words[i], {":", "true", "echo", "printf", "export", "set", "shift", "local", "declare", "typeset", "readonly"}) || (words[i] == "cd" && i + 1 < words.size() && fs::is_directory(dir / words[i + 1], ec));
        return sure || (!either && usual.count(base_name(words[i]))) ? Answer::yes : Answer::perhaps;
    }

    // What a test in [ ] gives, if that can be told
    static Answer condition(const Words& words, size_t i, const fs::path& dir) {
        if (i < words.size() && words[i] == "!") {
            const Answer a = condition(words, i + 1, dir);
            return a == Answer::yes ? Answer::no : a == Answer::no ? Answer::yes : a;
        }
        if (i >= words.size() || !one_of_these(words[i], {"[", "[[", "test"})) return Answer::perhaps;
        Words w(words.begin() + static_cast<long>(i) + 1, words.end());
        if (!w.empty() && (w.back() == "]" || w.back() == "]]")) w.pop_back();
        if (std::any_of(w.begin(), w.end(), [](const std::string& x) { return has_unknown(x) || x.find('$') != std::string::npos; })) return Answer::perhaps;
        const auto is = [](bool b) { return b ? Answer::yes : Answer::no; };
        const auto sign = [](const std::string& x) { return one_of_these(x, {"=", "==", "!=", "-eq", "-ne", "-gt", "-lt", "-ge", "-le"}); };
        if (!w.empty() && (w[0] == "-z" || w[0] == "-n") && w.size() < 3) return is((w.size() == 1) == (w[0] == "-z"));
        if (w.size() == 2 && one_of_these(w[0], {"-d", "-f", "-e"})) return is_there(dir / w[1]) ? Answer::yes : Answer::perhaps;  // else a build can make it
        if (!w.empty() && w.size() < 3 && sign(w[0])) w.insert(w.begin(), "");  // an empty text leaves no word
        if (w.size() == 2 && sign(w[1])) w.emplace_back();
        if (w.size() != 3 || !sign(w[1])) return Answer::perhaps;
        if (w[1][0] != '-') return is(fits_glob(w[0], w[2]) == (w[1][0] == '='));
        const int a = std::atoi(w[0].c_str()), b = std::atoi(w[2].c_str());
        return is(w[1] == "-eq" ? a == b : w[1] == "-ne" ? a != b : w[1] == "-gt" ? a > b : w[1] == "-lt" ? a < b : w[1] == "-ge" ? a >= b : a <= b);
    }

    // The parts of an "if" or "case" that can run, as commands from first to last. `end` is where fi or esac stands.
    std::vector<std::pair<size_t, size_t>> branches(const std::vector<Words>& all, size_t c, size_t to, size_t loop, const Words& words, const fs::path& dir, size_t& end) {
        std::vector<std::pair<size_t, size_t>> out;
        const bool cases = words[loop] == "case";
        auto word_of = [&](size_t i) {
            size_t w = 0;
            while (w + 1 < all[i].size() && one_of_these(all[i][w], {"do", "then", "else", "{"})) ++w;
            return all[i][w];
        };
        std::vector<size_t> marks;
        int depth = 0;
        for (end = c + 1; end < to; ++end) {
            const std::string w = word_of(end);
            if (w == "if" || w == "case") ++depth;
            if (depth == 0 && (w == (cases ? "esac" : "fi"))) break;
            if (depth == 0 && (cases ? all[end][0] == ";;" : one_of_these(all[end][0], {"elif", "else"}))) marks.push_back(end);
            if (w == "fi" || w == "esac") --depth;
        }
        if (end >= to) return {};
        bool sure = false;  // that one of them runs
        if (!cases) {
            size_t from = c + 1;
            marks.push_back(end);
            // Only a test that stands alone in front of "then" can be told.
            auto answer = [&](size_t at, const Words& w, size_t i) { return at + 1 < to && all[at + 1][0] == "then" ? condition(w, i, dir) : Answer::perhaps; };
            Answer a = answer(c, words, loop + 1);
            for (const size_t mark : marks) {
                if (a != Answer::no && !sure) out.emplace_back(from, mark);
                sure = sure || a == Answer::yes;
                if (mark == end) break;
                from = mark;
                if (all[mark][0] == "else") a = Answer::yes;
                else a = Answer::perhaps;
            }
        } else {
            const std::string value = loop + 2 < words.size() && words[loop + 2] == "in" ? words[loop + 1] : words.size() > loop + 1 && words[loop + 1] == "in" ? "" : std::string(1, unknown_);
            const bool known = !has_unknown(value) && value.find('$') == std::string::npos;
            size_t from = c;
            marks.push_back(end);
            for (const size_t mark : marks) {
                size_t body = from;
                Words patterns;
                for (; body < mark && all[body][0] != pattern_ && all[body][0] != ")"; ++body)
                    for (size_t i = body == c ? static_cast<size_t>(std::find(all[c].begin(), all[c].end(), "in") - all[c].begin()) + 1 : 0; i < all[body].size(); ++i) patterns.push_back(all[body][i]);
                if (body < mark && !sure) {
                    const bool fits = std::any_of(patterns.begin(), patterns.end(), [&](const std::string& p) { return fits_glob(value, p); }), any = std::count(patterns.begin(), patterns.end(), "*") > 0;
                    const bool perhaps = !fits && std::any_of(patterns.begin(), patterns.end(), [](const std::string& p) { return has_unknown(p) || p.find_first_of("[$") != std::string::npos; });
                    if (!known || fits || perhaps) out.emplace_back(body + 1, mark);
                    sure = any || (known && fits);
                }
                from = mark + 1;
            }
        }
        if (!sure) out.emplace_back(end, end);
        return out;
    }

    // Returns the folder it ends in.
    // Follows the commands, and adds how they end to shell.ends.
    void run(const std::vector<Words>& all, size_t from, size_t to, fs::path dir, Shell& shell) {
        auto ended = [&] {
            if (shell.ends) add(*shell.ends, {state_of(shell, dir)});
        };
        for (size_t c = from; c < to; ++c) {
            if (++shell.steps > 20000 || ++steps_ > 4 * most_) return ended();
            // Goes on at command `next` once for every way that things can stand. False if there is none.
            auto go_on = [&](States ends, size_t next) {
                if (ends.empty()) {
                    if (shell.ends) return false;
                    c = next - 1;  // A script that always ends here has nothing behind it, but who knows.
                    return true;
                }
                if (next >= to || all[next][0] != "&&")
                    if (next >= to || all[next][0] != "||") {
                        States same;
                        for (auto& e : ends) e.worked = Answer::perhaps, add(same, {e});
                        ends = std::move(same);
                    }
                if ((shell.ways += ends.size() - 1) > 24 || shell.steps > 3000 || steps_ > many_) ends = fewer(std::move(ends));  // too many ways
                if (steps_ > most_) ends.erase(ends.begin(), ends.end() - 1);
                for (size_t i = 0; i < ends.size(); ++i) {
                    dir = go_to(ends[i], shell);
                    if (i + 1 == ends.size()) break;
                    std::string state = std::to_string(shell.parts) + " " + std::to_string(reinterpret_cast<std::uintptr_t>(&all[0])) + " " + std::to_string(next) + " " + std::to_string(static_cast<int>(shell.worked)) + dir.string() + "\n" + (shell.arguments ? joined(*shell.arguments) : "");
                    state += "\n" + std::to_string(shell.own.hash());
                    if (!shell.seen.insert(std::hash<std::string>()(state)).second) continue;
                    const size_t parts = shell.parts;
                    run(all, next, to, dir, shell);
                    shell.parts = parts;
                }
                c = next - 1;
                return true;
            };
            // Runs the body of a loop once for each of `count`, from every way that the one before can end.
            auto each = [&](size_t count, size_t first, size_t last, const std::function<bool(size_t)>& before) {
                States now = {state_of(shell, dir)}, breaks, out;
                const auto outside = std::exchange(shell.breaks, &breaks);
                for (size_t i = 0; i < count && !now.empty(); ++i) {
                    States next;
                    for (const auto& s : now) {
                        dir = go_to(s, shell);
                        if (before(i)) add(next, finish(all, first, last, dir, shell));
                        else add(out, {state_of(shell, dir)});
                    }
                    now = next.size() > (steps_ > many_ ? 1 : 12) ? fewer(std::move(next)) : std::move(next);
                }
                shell.breaks = outside;
                add(out, now), add(out, breaks);
                return out.size() > (steps_ > many_ ? 1 : 12) ? fewer(std::move(out)) : out;
            };
            if (all[c].empty()) continue;
            if (all[c].size() == 1 && (all[c][0] == ";;" || all[c][0] == pattern_ || all[c][0] == ")")) continue;
            // a && b, a || b: whether b runs, if that can be told
            if (all[c].size() == 1 && (all[c][0] == "&&" || all[c][0] == "||")) {
                if (c + 1 >= to) break;
                const Answer worked = shell.worked, wanted = all[c][0] == "&&" ? Answer::yes : Answer::no;
                if (worked == wanted || one_of_these(all[c + 1][0], {"then", "do", "fi", "done", "else"})) continue;
                const size_t next = std::min(to, c + 1 + length_of(all, c + 1, to));
                States ends;
                if (worked == Answer::perhaps) {
                    const ShellState now = state_of(shell, dir);
                    ends = finish(all, c + 1, next, dir, shell);
                    dir = go_to(now, shell);
                    shell.worked = wanted == Answer::yes ? Answer::no : Answer::yes;
                }
                add(ends, {state_of(shell, dir)});
                if (!go_on(std::move(ends), next)) return;
                continue;
            }
            // (( n++ )), let n=n+1
            if (all[c][0] == "let" || (all[c].size() == 1 && all[c][0] == "(" && c + 1 < to && all[c + 1].size() == 1 && all[c + 1][0] == "(")) {
                const size_t next = std::min(to, c + length_of(all, c, to));
                static const std::regex changes(R"re(([A-Za-z_]\w*)\s*(?:\+\+|--|(?:[-+*/%]|<<|>>)?=(?!=))|(?:\+\+|--)([A-Za-z_]\w*))re");
                for (; c < next; ++c) {
                    const std::string text = joined(all[c]).substr(0, 1000);
                    for (std::sregex_iterator it(text.begin(), text.end(), changes), end; it != end; ++it) set(shell, (*it)[1].str() + (*it)[2].str(), std::string(1, unknown_));
                }
                --c;
                shell.worked = Answer::perhaps;
                continue;
            }
            // ( a ) and what stands behind a | have a shell of their own.
            if (all[c].size() == 1 && (all[c][0] == "(" || all[c][0] == "|") && c + 1 < to) {
                const bool pipe = all[c][0] == "|";
                const size_t length = length_of(all, pipe ? c + 1 : c, to);
                if (!pipe && length == 1) continue;
                const size_t next = std::min(to, c + length + pipe);
                const ShellState now = state_of(shell, dir);
                const auto returns = std::exchange(shell.returns, nullptr), breaks = std::exchange(shell.breaks, nullptr);
                const States ends = finish(all, c + 1, pipe ? next : next - 1, dir, shell);
                shell.returns = returns, shell.breaks = breaks;
                dir = go_to(now, shell);
                shell.worked = ends.size() == 1 ? ends[0].worked : ends.empty() ? Answer::perhaps : shell.worked;
                c = next - 1;
                continue;
            }
            if (std::string name; true) {
                size_t body = 0, end = 0;
                if (defines(all, c, name, body, end) && end <= to) {
                    // What read_ keeps stays in its place.
                    Commands known = read_size_ < kept_ ? bodies_[&all[c]] : nullptr;
                    if (!known) {
                        std::vector<Words> own(all.begin() + static_cast<long>(body), all.begin() + static_cast<long>(end));
                        if (body == c) own[0].erase(own[0].begin(), own[0].begin() + 1), own[0][0] = "{";  // function a {
                        known = std::make_shared<const std::vector<Words>>(std::move(own));
                        if (read_size_ < kept_) bodies_[&all[c]] = known;
                    }
                    functions_[name] = {known, dir};
                    c = end - 1;
                    continue;
                }
            }
            // exit, return, break and continue
            if (const auto leaves = std::find_if(all[c].begin(), all[c].end(), [](const std::string& w) { return w[0] == jump_; }); leaves != all[c].end()) {
                const std::string word = leaves->substr(1);
                const auto now = state_of(shell, dir);
                if (word == "return" && shell.returns) return add(*shell.returns, {now});
                if (word == "break" && shell.breaks) return add(*shell.breaks, {now});
                if (word == "continue" && shell.breaks) return ended();
                if (word == "exit" && shell.ends) return;
                continue;
            }
            django_settings_.clear();
            if (variables_ != shell.exported) variables_ = shell.exported;
            Words words = filled_in(all[c], dir, shell);
            if (std::none_of(words.begin(), words.end(), [&](const std::string& w) { return functions_.count(w) > 0; })) words = plainly(words);
            if (words.empty()) continue;
            shell.worked = works(words, dir, c + 1 < to && all[c + 1][0] == "||");

            size_t front = 0;
            while (front + 1 < words.size() && one_of_these(words[front], {"do", "then", "else", "{"})) ++front;
            // eval "$command", and sh -c "$command"
            if (const auto shell_word = std::find_if(words.begin() + static_cast<long>(front), words.end(), [](const std::string& w) { return !in_front(w) || w == "eval" || one_of_these(base_name(w), {"sh", "bash", "dash", "zsh", "ksh"}); });
                shell_word != words.end() && shell_word + 1 != words.end() && (*shell_word == "eval" || (in_front(*shell_word) && (shell_word + 1)->size() > 1 && (*(shell_word + 1))[0] == '-' && (shell_word + 1)->back() == 'c' && shell_word + 2 != words.end()))) {
                const bool eval = *shell_word == "eval";
                Words parts(shell_word + (eval ? 1 : 2), words.end());
                for (auto& w : parts)
                    if (const size_t equals = w.find('='); equals != std::string::npos && equals < w.find(' ') && w.find(' ') != std::string::npos && w.find_first_of("\"\n;&|") == std::string::npos) w = w.substr(0, equals + 1) + "\"" + w.substr(equals + 1) + "\"";
                const std::string text = joined(parts);
                const bool several = std::any_of(shell_word + 1, words.end(), [](const std::string& w) { return w.find_first_of(" ;&|") != std::string::npos; });
                if ((eval || several) && shell.depth < 20) {
                    const Commands inside = commands_of(text);
                    const ShellState now = state_of(shell, dir);
                    ++shell.depth;
                    States ends = inside->size() == 1 && (*inside)[0].empty() ? States{now} : finish(*inside, 0, inside->size(), dir, shell);
                    --shell.depth;
                    if (!eval) ends = {now};
                    if (!go_on(std::move(ends), c + 1)) return;
                    continue;
                }
            }
            // sh -c D=a
            if (size_t i = front; one_of_these(words[i], {"sh", "bash", "dash", "zsh", "ksh"})) {
                while (i + 1 < words.size() && words[i + 1][0] == '-' && words[i].back() != 'c') ++i;
                if (words[i][0] == '-' && words[i].back() == 'c' && i + 1 < words.size()) {
                    words.erase(words.begin() + static_cast<long>(front), words.begin() + static_cast<long>(i) + 1);
                    words = plainly(words);
                    if (words.size() <= front) continue;
                }
            }
            // export, local and their kind
            if (one_of_these(words[front], {"export", "local", "declare", "typeset", "readonly"})) {
                std::string flags;
                size_t i = front + 1;
                for (; i < words.size() && (words[i][0] == '-' || words[i][0] == '+'); ++i) flags += words[i][0] == '-' ? words[i].substr(1) : "";
                const auto has = [&](char f) { return flags.find(f) != std::string::npos; };
                const bool own = !shell.locals.empty() && !has('g') && words[front] != "export" && words[front] != "readonly";
                if (!has('f') && !has('F') && !has('p'))
                    for (; i < words.size(); ++i) {
                        const size_t equals = words[i].find('=');
                        std::string name = words[i].substr(0, equals), value = equals == std::string::npos ? "" : words[i].substr(equals + 1);
                        const std::string list = name.substr(0, name.find_first_of("[+"));
                        // export "$name=UTC"
                        if (equals != std::string::npos && (list == "TZ" || list == "LC_ALL") && (words[front] == "export" || has('x')) && !here_.empty() && std::none_of(all[c].begin(), all[c].end(), [&](const std::string& w) { return w.find(list) != std::string::npos; }))
                            if (std::string& is = list == "TZ" ? found.zone : found.language; is.empty()) is = here_;
                        if (list.empty() || list.find_first_of("<>|&;}") != std::string::npos) continue;
                        if (own && !shell.locals.back().count(list)) {
                            auto& was = shell.locals.back()[list];
                            const auto [from, last] = elements(shell.own, list);
                            was.insert(from, last);
                            if (const auto is = shell.own.find(list); is != shell.own.end()) was.insert(*is);
                            forget(shell.own, list);
                        }
                        if (has('l') || has('u')) std::transform(value.begin(), value.end(), value.begin(), [&](unsigned char c) { return static_cast<char>(has('l') ? std::tolower(c) : std::toupper(c)); });
                        if (has('n')) shell.own.put(name, refers_ + value);
                        else if (equals != std::string::npos) set(shell, name, value);
                        if (words[front] == "export" || has('x'))
                            if (const auto is = shell.own.find(list); is != shell.own.end()) shell.exported.put(list, spaced(bare(is->second)));
                        if (list == "DJANGO_SETTINGS_MODULE") django_settings_ = value;
                    }
                shell.worked = Answer::yes;
                continue;
            }
            if (words[front] == "unset") {
                for (size_t i = front + 1; i < words.size(); ++i)
                    if (words[i][0] != '-') forget(shell.own, meant(shell, words[i])), shell.exported.erase(words[i]);
                continue;
            }
            // trap "make clean" EXIT
            if (words[front] == "trap") {
                while (words.size() > front + 1 && (words.back().find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") == std::string::npos)) words.pop_back();
                words.erase(words.begin(), words.begin() + static_cast<long>(front) + 1);
                if (words.empty() || words[0][0] == '-') continue;
                const ShellState now = state_of(shell, dir);
                finish({words}, 0, 1, dir, shell);
                dir = go_to(now, shell);
                continue;
            }
            // env -C a make
            fs::path at = dir;
            for (size_t i = front; i + 2 < words.size(); ++i)
                if (base_name(words[i]) == "env" && words[i + 1] == "-C" && !has_unknown(words[i + 2])) at = dir / words[i + 2], words.erase(words.begin() + static_cast<long>(i) + 1, words.begin() + static_cast<long>(i) + 3);
            // for d in a b; do make -C $d; done
            size_t loop = 0;
            while (loop < words.size() && (words[loop] == "do" || words[loop] == "then" || words[loop] == "else" || words[loop] == "{" || words[loop] == "@" || words[loop] == "sh" || words[loop] == "bash" || (words[loop][0] == '-' && loop > 0 && words[loop].back() == 'c'))) ++loop;
            // ls | while read d; do make -C $d; done
            if (loop + 2 < words.size() && words[loop] == "while" && std::find(words.begin(), words.end(), "read") != words.end())
                for (size_t i = words.size() - 1; words[i] != "read"; --i)
                    if (words[i][0] != '-') set(shell, words[i], std::string(1, unknown_));
            // Other commands that fill a variable
            size_t fills = loop;
            while (fills + 1 < words.size() && words[fills].find('=') != std::string::npos) ++fills;  // IFS=: read a
            if (fills + 1 < words.size() && one_of_these(words[fills], {"read", "mapfile", "readarray", "printf"}) && (words[fills] != "printf" || words[fills + 1] == "-v")) {
                for (size_t i = fills + 1; i < words.size() && words[i].find('<') == std::string::npos; ++i)
                    if (words[i][0] != '-') {
                        set(shell, words[i], (words[fills] == "mapfile" || words[fills] == "readarray" ? std::string(1, list_) : "") + unknown_);
                        if (words[fills] == "printf") break;
                    }
                continue;
            }
            if (loop < words.size() && (words[loop] == "while" || words[loop] == "until")) {
                const size_t end = end_of_loop(all, c, to);
                States ends;
                if (loop + 3 < words.size() && words[loop + 1] == "getopts" && shell.arguments) {
                    const auto given = options(words[loop + 2], shell);
                    ends = each(given.size(), c + 1, end, [&](size_t i) {
                        if (!given[i].first.empty()) return set(shell, words[loop + 3], given[i].first), set(shell, "OPTARG", given[i].second), true;
                        return set(shell, "OPTIND", given[i].second), false;
                    });
                } else {
                    // while [ $# -gt 0 ]; do make -C $1; shift; done. Others go round twice, since the second time can be different.
                    const bool shifts = shell.arguments && std::any_of(all.begin() + static_cast<long>(c), all.begin() + static_cast<long>(end), [](const Words& w) { return std::find(w.begin(), w.end(), "shift") != w.end(); });
                    const bool alone = c + 1 < to && all[c + 1][0] == "do";
                    States some;
                    ends = each(shifts ? shell.arguments->size() + 2 : 3, c + 1, end, [&](size_t round) {
                        const Words asked = filled_in(all[c], dir, shell);
                        const Answer now = asked.size() <= loop + 1 || !alone ? Answer::perhaps : one_of_these(asked[loop + 1], {"true", ":"}) ? Answer::yes : condition(asked, loop + 1, dir);
                        if (now == (words[loop] == "while" ? Answer::no : Answer::yes)) return false;
                        if (now == Answer::perhaps) {
                            add(some, {state_of(shell, dir)});
                            if (round >= 2 && (!shifts || shell.arguments->empty())) return false;
                        }
                        return shifts ? !(shell.arguments->empty() && now == Answer::perhaps) : round < 2;
                    });
                    add(ends, some);
                    if (ends.size() > (steps_ > many_ ? 1 : 12)) ends = fewer(std::move(ends));
                }
                if (!go_on(std::move(ends), end + 1)) return;
                continue;
            }
            if (loop < words.size() && (words[loop] == "if" || words[loop] == "case") && std::count(all[c].begin(), all[c].end(), words[loop]) > 0) {
                size_t end = c;
                if (words[loop] == "if") {
                    const States asked = finish({Words(all[c].begin() + (std::find(all[c].begin(), all[c].end(), "if") - all[c].begin()) + 1, all[c].end())}, 0, 1, dir, shell);
                    if (!asked.empty()) dir = go_to(asked.back(), shell);
                }
                const auto parts = branches(all, c, to, loop, words, dir, end);
                if (!parts.empty()) {
                    States ends;
                    const ShellState start = state_of(shell, dir);
                    for (const auto& [first, last] : parts) {
                        dir = go_to(start, shell);
                        shell.worked = Answer::perhaps;
                        add(ends, finish(all, first, last, dir, shell));
                    }
                    if (!go_on(std::move(ends), end + 1)) return;
                    continue;
                }
            }
            if (loop + 2 == words.size() && words[loop] == "for" && shell.arguments) {  // for d; do
                words.push_back("in");
                words.insert(words.end(), shell.arguments->begin(), shell.arguments->end());
            }
            if (loop + 2 < words.size() && words[loop] == "for" && words[loop + 2] == "in") {
                const std::string name = words[loop + 1];
                const size_t end = end_of_loop(all, c, to);
                Words values;
                for (size_t i = loop + 3; i < words.size(); ++i) {
                    if (words[i].find_first_of("*?") == std::string::npos) values.push_back(words[i]);
                    else
                        for (const auto& file : like(words[i].substr(0, words[i].find_last_not_of('/') + 1), dir)) values.push_back(file);
                }
                values = different(values);
                States ends = each(std::min<size_t>(values.size(), 500), c + 1, end, [&](size_t i) {
                    if (const auto is = shell.own.find(name); is != shell.own.end() && !is->second.empty() && is->second[0] == refers_) shell.own.put(name, refers_ + values[i]);
                    else set(shell, name, values[i]);
                    return true;
                });
                if (!go_on(std::move(ends), end + 1)) return;
                continue;
            }
            for (const auto& w : words) {
                const size_t equals = w.find('=');
                const std::string name = w.substr(0, equals), value = equals == std::string::npos ? "" : w.substr(equals + 1);
                if ((name != "DOTENV_CONFIG_OVERRIDE" && name != "DOTENV_OVERRIDE" && name != "dotenv_config_override") || value.empty() || value == "false") continue;
                fs::path at = ".env";
                for (const auto& other : words)
                    if (const size_t is = other.find('='); is != std::string::npos && (other.substr(0, is) == "DOTENV_CONFIG_PATH" || other.substr(0, is) == "DOTENV_PATH" || other.substr(0, is) == "dotenv_config_path")) at = other.substr(is + 1);
                dotenv(dir / at);
            }
            if (shell.arguments && words[loop < words.size() ? loop : 0] == "shift") {
                if (words.size() > loop + 1 && has_unknown(words[loop + 1]) && shell.own.count("OPTIND")) words[loop + 1] = std::to_string(std::atoi(shell.own["OPTIND"].c_str()) - 1);  // $((OPTIND - 1))
                const size_t count = std::min<size_t>(words.size() > loop + 1 ? static_cast<size_t>(std::max(0, std::atoi(words[loop + 1].c_str()))) : 1, shell.arguments->size());
                shell.arguments->erase(shell.arguments->begin(), shell.arguments->begin() + static_cast<long>(count));
                continue;
            }
            if (words.size() > 1 && words[0] == "set" && words[1] == "--") {
                shell.arguments = Words(words.begin() + 2, words.end());
                continue;
            }
            // make -C a*
            for (size_t i = 1; i < words.size(); ++i)
                if (words[i - 1] == "-C") std::replace(words[i].begin(), words[i].end(), '*', unknown_);
            const bool only_sets = std::all_of(words.begin(), words.end(), [](const std::string& w) { return w.find('=') != std::string::npos || one_of_these(w, {"{", "do", "then", "else"}); });
            // Only make and cd do something with a folder that nobody knows.
            const bool open = !only_sets && std::any_of(words.begin(), words.end(), has_unknown);
            if (open && std::none_of(words.begin(), words.end(), [&](const std::string& w) { return w == "cd" || w == "pushd" || w == "xargs" || w == "find" || base_name(w) == "make" || base_name(w) == "gmake" || functions_.count(w) || ends_with(w, ".sh") || (w.find('/') != std::string::npos && !has_unknown(w) && is_file(dir / w)); })) words = without_unknown(words);
            if (words.empty()) continue;
            // Functions that another program starts
            if (one_of_these(words[0], {"xargs", "find", "parallel"}) && !functions_.empty())
                for (size_t i = 1; i < words.size(); ++i)
                    if (functions_.count(words[i])) {
                        Words handed(words.begin() + static_cast<long>(i) + 1, words.end());
                        for (auto& w : handed)
                            if (w == "{}") w = std::string(1, unknown_);
                        if (words[0] == "xargs") handed.emplace_back(1, unknown_);
                        const ShellState now = state_of(shell, dir);
                        call(words[i], handed, dir, shell);
                        dir = go_to(now, shell);
                        break;
                    }
            // xvfb "$@", also if xvfb is nothing we know
            if (shell.arguments && !one_of_these(words[0], {"echo", "printf", "for", "set"}) && std::any_of(all[c].begin() + 1, all[c].end(), [](const std::string& w) { return w == "$@" || w == "${@}" || w == "$*"; })) {
                size_t from = 0;
                while (from < words.size() && in_front(words[from])) ++from;
                if (from < words.size() && !functions_.count(words[from])) behind(*shell.arguments, 0, dir);
            }
            // cat t | sh -s a
            if (c > 1 && all[c - 1][0] == "|" && all[c - 2].size() > 1 && all[c - 2][all[c - 2].size() - 2] == "cat" && is_shell(words[0]) && (words.size() == 1 || words[1] == "-s")) {
                if (words.size() > 1) words.erase(words.begin() + 1);
                words.insert(words.begin() + 1, all[c - 2].back());
            }
            for (size_t i = 0; i < words.size(); ++i) {
                if (shell_file(words, i, at == dir || i == 0 ? dir : at)) break;
                if (words[i].rfind("DJANGO_SETTINGS_MODULE=", 0) == 0) django_settings_ = words[i].substr(23);
                if (const size_t equals = words[i].find('='); equals != std::string::npos && words[i][0] != '-') {
                    const std::string name = words[i].substr(0, equals), value = words[i].substr(equals + 1);
                    variables_.put(name, value);
                    if (only_sets) set(shell, name, value);
                }
                if (words[i] == "popd" && !shell.pushed.empty()) dir = shell.pushed.back(), shell.pushed.pop_back();
                if ((words[i] == "cd" || words[i] == "pushd") && i + 1 < words.size()) {  // also as "sh -c cd"
                    if (words[i] == "pushd") shell.pushed.push_back(dir);
                    fs::path& before = shell.before;
                    if (words[i + 1] == "-") {
                        if (!before.empty()) std::swap(dir, before);
                        break;
                    }
                    std::error_code ec;
                    if (!has_unknown(words[i + 1]) && !fs::exists(dir / words[i + 1], ec) && !before.empty() && fs::exists(before / words[i + 1], ec)) dir = before;  // x && cd a || cd b
                    before = dir;
                    std::replace(words[i + 1].begin(), words[i + 1].end(), '*', unknown_);
                    if (has_unknown(words[i + 1])) {
                        const ShellState now = state_of(shell, dir);
                        for (const auto& folder : folders_like(words[i + 1], dir, false)) finish(all, c + 1, to, folder, shell), go_to(now, shell);
                        return ended();
                    }
                    const std::string& folder = words[i + 1] == "--" && i + 2 < words.size() ? words[i + 2] : words[i + 1];
                    if (folder.find_first_of("$}") == std::string::npos) dir = (dir / folder).lexically_normal();  // else nobody knows where that is
                }
                if ((words[i] == "." || words[i] == "source") && i + 1 < words.size()) {
                    // The variables and functions of that file count here.
                    const std::string file = "." + (dir / words[i + 1]).lexically_normal().string();
                    if (shell.inside.size() < 20 && shell.inside.insert(file).second) {
                        const Commands inside = commands_in_file(dir / words[i + 1]);
                        std::set<std::string> known;
                        for (const auto& [name, f] : functions_) known.insert(name);
                        States returns;
                        const auto over = std::exchange(shell.returns, &returns), breaks = std::exchange(shell.breaks, nullptr);
                        const auto arguments = shell.arguments;
                        if (i + 2 < words.size()) shell.arguments = without_redirections(Words(words.begin() + static_cast<long>(i) + 2, words.end()));
                        States ends = finish(*inside, 0, inside->size(), dir, shell);
                        if (i + 2 < words.size())
                            for (ShellState& end : ends) end.arguments = arguments;
                        shell.arguments = arguments;
                        add(ends, returns);
                        shell.returns = over, shell.breaks = breaks;
                        shell.inside.erase(file);
                        for (auto& [name, f] : functions_)
                            if (!known.count(name)) f.dir.clear();
                        start(words, i, dir);
                        if (!go_on(std::move(ends), c + 1)) return;
                        break;
                    }
                }
                if (functions_.count(words[i])) {
                    if (!go_on(call(words[i], Words(words.begin() + static_cast<long>(i) + 1, words.end()), dir, shell), c + 1)) return;
                    break;
                }
                if (start(words, i, at == dir || i == 0 ? dir : at) || !(in_front(words[i]) || has_unknown(words[i]) || words[i] == "{" || only_sets)) break;
            }
        }
        ended();
    }

    static Words without_unknown(const Words& words) {
        Words out;
        for (const auto& w : words)
            if (const std::string known = settled(w); !known.empty()) out.push_back(known);
        return out;
    }

    // The folders of the project that a name with an unknown part can mean
    std::vector<fs::path> folders_like(std::string name, const fs::path& dir, bool with_makefile) {
        walk_project();
        while (name.size() > 1 && name.back() == '/') name.pop_back();
        std::vector<fs::path> out;
        for (const auto& [folder, makefile] : folders_) {
            if (with_makefile && !makefile) continue;
            const std::string own = folder.lexically_relative(dir.lexically_normal()).string();
            if (can_fit(own, name) || can_fit("./" + own, name) || can_fit(folder.string(), name)) out.push_back(folder);
        }
        return out;
    }

    // Names as they stand in the folder. macOS would also find "Makefile" as "makefile".
    static std::set<std::string> names_in(const fs::path& dir) {
        std::set<std::string> out;
        std::error_code ec;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) out.insert(it->path().filename().string());
        return out;
    }

    std::string shown(const fs::path& p) const { return p.lexically_normal().lexically_relative(base_.lexically_normal()).string(); }
    bool once(const std::string& what) { return done_.size() < 100000 && done_.insert(what).second; }

    void look_for_bun(const std::string& text) {
        static const std::regex bun(R"((^|[\s;&|(])bun(\s+-\S+)*\s+test\b)");
        found.bun |= std::regex_search(text, bun);
    }

    // `name` is TZ or LC_ALL
    void pin(const std::string& name, const fs::path& file) { (name == "TZ" ? found.zone : found.language) = shown(file); }

    // "sh t a": the file t, whatever its name and its first line are. False if there is no such file.
    bool shell_file(const Words& words, size_t i, const fs::path& dir) {
        if (!is_shell(words[i]) || i + 1 >= words.size() || words[i + 1][0] == '-' || !is_file(dir / words[i + 1])) return false;
        const Words rest(words.begin() + static_cast<long>(i) + 2, words.end());
        if (!shell_script(dir / words[i + 1], dir, rest, true)) return false;
        if (hands_on(dir / words[i + 1])) behind(rest, 0, dir);
        return true;
    }

    // Tools whose tests can load a .env file. Jest gives the tests a copy of process.env, so there only what its configuration loads counts.
    void load_env(const std::string& tool, const Words& rest, const fs::path& dir) {
        static const std::map<std::string, std::string> tools = {{"vitest", "js"}, {"mocha", "js"}, {"_mocha", "js"}, {"tap", "js"}, {"tape", "js"}, {"jasmine", "js"}, {"uvu", "js"}, {"pytest", "py"}, {"py.test", "py"}, {"unittest", "py"},
            {"manage.py", "py"}, {"django-admin", "py"}, {"nose2", "py"}, {"rspec", "rb"}, {"rake", "rb"}, {"rails", "rb"}, {"gotestsum", "go"}, {"cargo", "rs"}};
        const auto known = tools.find(tool);
        std::string language = known == tools.end() ? "" : known->second;
        if ((tool == "node" || tool == "tsx") && std::find(rest.begin(), rest.end(), "--test") != rest.end()) language = "js";
        if (tool == "go" && !rest.empty() && rest[0] == "test") language = "go";
        if (ends_with(tool, ".py")) language = "py";
        cwd_ = dir;
        if (!language.empty()) loaders(language, dir);
    }

    // "node node_modules/jest/bin/jest.js" starts Jest.
    static std::string tool_name(const std::string& word) {
        const std::string name = base_name(word);
        if (word.find("node_modules/") == std::string::npos) return name;
        for (const char* end : {".js", ".mjs", ".cjs"})
            if (ends_with(name, end)) return name.substr(0, name.size() - std::string(end).size());
        return name;
    }

    // Behind "--" Vitest and AVA look at nothing, and the others only at names of files.
    static Words without_end_of_options(const std::string& tool, Words words) {
        const auto sign = std::find(words.begin(), words.end(), "--");
        if (sign == words.end() || !one_of_these(tool, {"vitest", "ava", "mocha", "_mocha", "jest", "tap", "tape", "jasmine", "uvu", "borp"})) return words;
        Words names;
        if (tool != "vitest" && tool != "ava") std::copy_if(sign, words.end(), std::back_inserter(names), [](const std::string& w) { return w[0] != '-'; });
        words.erase(sign, words.end());
        words.insert(words.end(), names.begin(), names.end());
        return words;
    }

    // Goes on with what this word starts. False if it is none of the tools below.
    // The same command again tells nothing new.
    bool start(const Words& words, size_t i, const fs::path& dir) {
        static const std::set<std::string> nothing = {"[", "[[", "test", "echo", "printf", "}", ":", "true", "false", "cd", "set", "fi", "done", "esac", "shift", "return", "mkdir", "rm", "cp", "mv", "cat", "sleep", "kill", "wait", "shopt"};
        if (nothing.count(words[i])) return true;
        std::string key = dir.string() + "\n" + django_settings_;
        for (size_t w = i; w < words.size(); ++w) key += "\n" + words[w];
        for (const auto& [name, value] : variables_) key += '\n', key += name, key += '=', key += value;
        const auto [is, isNew] = started_.try_emplace(std::hash<std::string>()(key), true);
        if (!isNew) return is->second;
        const bool known = starts(words, i, dir);
        return started_[std::hash<std::string>()(key)] = known;
    }

    bool starts(const Words& words, size_t i, const fs::path& dir) {
        const std::string tool = tool_name(words[i]);
        const Words rest = without_end_of_options(tool, Words(words.begin() + static_cast<long>(i) + 1, words.end()));
        if (tool == "node" && rest.size() > 1 && rest[0] == "--run") return script(dir, rest[1], false, rest.size() > 3 && rest[2] == "--" ? Words(rest.begin() + 3, rest.end()) : Words()), true;
        if (tool == "npx" || tool == "pnpx" || tool == "bunx") return programs(tool, rest, 0, dir, false, {}), true;
        if (const auto options = variables_.find("NODE_OPTIONS"); options != variables_.end() && !in_front(tool) && options->second.size() < 4000) loaded_first(split(options->second, " \t"), dir);
        if (tool == "bun" && has(rest, "test")) preloaded(rest, dir);
        if (tool == "npm" || tool == "pnpm" || tool == "yarn" || tool == "bun") return package_manager(tool, rest, dir), true;
        if (tool == "xargs") {
            // "ls | xargs -n1 make -C" adds what it reads, or puts it where {} stands.
            static const std::set<std::string> with_value = {"-n", "-P", "-L", "-d", "-s", "-a", "-E"};
            size_t from = 0;
            std::string place;
            for (; from < rest.size() && rest[from][0] == '-'; ++from) {
                if (rest[from] == "-I" && from + 1 < rest.size()) place = rest[++from];
                else if (rest[from].rfind("-I", 0) == 0) place = rest[from].substr(2);
                else if (with_value.count(rest[from])) ++from;
            }
            Words then;
            for (; from < rest.size(); ++from) {
                then.push_back(rest[from]);
                if (const size_t at = place.empty() ? std::string::npos : then.back().find(place); at != std::string::npos) then.back().replace(at, place.size(), 1, unknown_);
            }
            if (place.empty()) then.emplace_back(1, unknown_);
            return behind(then, 0, dir), true;
        }
        if (tool == "find") {
            // find a -name b -exec make -C {} \;
            const auto runs = std::find_if(rest.begin(), rest.end(), [](const std::string& w) { return w == "-exec" || w == "-execdir" || w == "-ok"; });
            if (runs == rest.end()) return true;
            Words then(runs + 1, rest.end());
            if (!then.empty() && (then.back() == "\\" || then.back() == "+")) then.pop_back();
            for (auto& w : then)
                for (size_t at; (at = w.find("{}")) != std::string::npos;) w.replace(at, 2, 1, unknown_);
            for (const auto& folder : *runs == "-execdir" ? folders_like(std::string(1, unknown_), dir, false) : std::vector<fs::path>{dir}) behind(then, 0, folder);
            return true;
        }
        if (tool == "npm-run-all" || tool == "run-s" || tool == "run-p") {
            // Also "test -- --watch" in quotes
            for (size_t i = 0; i < rest.size(); ++i) {
                if (rest[i][0] == '-') continue;
                const std::string& name = rest[i];
                Words more;
                if (i + 1 < rest.size() && rest[i + 1] == "--") {
                    const auto scripts = package_scripts(read_text(dir / "package.json"));
                    for (++i; i + 1 < rest.size() && std::none_of(scripts.begin(), scripts.end(), [&](const auto& s) { return s.first == rest[i + 1]; });) more.push_back(rest[++i]);
                }
                script(dir, name, true, more);
            }
            return true;
        }
        if (tool == "dotenv" || tool == "dotenv-cli" || tool == "env-cmd" || tool == "dotenvx" || tool == "godotenv") return with_file(tool == "dotenv-cli" ? "dotenv" : tool, rest, dir);
        if ((tool == "foreman" || tool == "honcho" || tool == "direnv") && !rest.empty()) {
            // "foreman run a", "honcho -e b.env run a" and "direnv exec . a"
            const auto run = std::find(rest.begin(), rest.end(), tool == "direnv" ? "exec" : "run");
            if (run == rest.end()) return false;
            size_t at = static_cast<size_t>(run - rest.begin()) + 1;
            Words files;
            for (size_t i = 0; i < rest.size() && tool != "direnv"; ++i) {
                if (i >= at && rest[i][0] != '-') break;
                if ((rest[i] == "-e" || rest[i] == "--env" || rest[i] == "-f" || rest[i] == "--procfile" || rest[i] == "-d" || rest[i] == "--app-root") && i + 1 < rest.size()) {
                    if (rest[i][1] == 'e' || rest[i] == "--env") files = split(rest[i + 1], ",");
                    ++i;
                } else if (rest[i].rfind("--env=", 0) == 0) files = split(rest[i].substr(6), ",");
                if (i >= at) at = i + 1;
            }
            if (tool == "direnv") sourced(at < rest.size() ? dir / rest[at] / ".envrc" : dir / ".envrc", dir), ++at;
            else
                for (const auto& f : files.empty() ? Words{".env"} : files) dotenv(dir / f);
            return behind(rest, std::min(at, rest.size()), dir), true;
        }
        load_env(tool, rest, dir);
        if (tool == "rushx" && !rest.empty()) return script(dir, rest[0], false, Words(rest.begin() + 1, rest.end())), true;
        if (tool == "deno" && tasks(deno_tasks, rest, dir)) return true;
        if (tool == "deno" && has(rest, "test")) return preloaded(rest, dir), true;
        if (tool == "playwright" && has(rest, "test")) return playwright(rest, dir), true;
        if (tool == "karma" || (tool == "ng" && has(rest, "test"))) return loaded_config(rest, dir, tool == "ng" ? "--karma-config" : "", "karma.conf"), true;
        if (tool == "craco" && has(rest, "test")) loaded_config(rest, dir, "--config", "craco.config");
        if ((one_of_these(tool, {"react-scripts", "craco"}) && has(rest, "test")) || (tool == "vue-cli-service" && has(rest, "test:unit"))) return test_config("jest", rest, dir), true;
        if (tool == "dotnet" && has(rest, "test")) return dotnet(rest, dir), true;
        if (tool == "bats") return bats(rest, dir), true;
        if (tool == "nx") return nx(rest, dir), true;
        if (tool == "lerna") return lerna(rest, dir), true;
        if (tool == "turbo") return turbo(rest, dir), true;
        if (tool == "jest" || tool == "vitest") return test_config(tool, rest, dir), true;
        if (tool == "make" || tool == "gmake") return make(rest, dir), true;
        if (tool == "tox") return tox(rest, dir), true;
        if (tool == "hatch" && hatch(rest, dir)) return true;
        if (tool == "pytest" || tool == "py.test") return pytest(rest, dir), true;
        if (one_of_these(tool, {"unittest", "nose2", "green", "trial", "twisted.trial", "stestr"})) return python_packages(tool, rest, dir), true;
        if (tool == "behave") return behave(rest, dir), true;
        if (tool == "rye" && !rest.empty() && rest[0] == "test") return pytest(Words(rest.begin() + 1, rest.end()), dir), true;
        python_words(words, i, rest, dir);
        ruby_words(words, i, rest, dir);
        if (js_words(words, i, rest, dir)) return true;
        if ((tool == "manage.py" || tool == "django-admin") && !rest.empty() && rest[0] == "test") return django(rest, dir / words[i], dir), true;
        // runtests.py, as many libraries for Django have
        if (ends_with(tool, ".py") && tool != "manage.py" && read_text(dir / words[i]).find("DJANGO_SETTINGS_MODULE") != std::string::npos) return django(rest, dir / words[i], dir), true;
        if (tool == "composer") return composer(rest, dir), true;
        if (tool == "phpunit" || tool == "pest" || tool == "paratest" || (tool == "artisan" && !rest.empty() && rest[0] == "test")) return phpunit(rest, dir), true;
        if (tool == "rspec" || tool == "rake" || (tool == "rails" && !rest.empty() && rest[0].rfind("test", 0) == 0)) {
            if (tool == "rake" && !rake_program(rest, dir)) rake(rest, dir);
            if (tool == "rspec") rspec(rest, dir);
            return ruby(tool, dir), true;
        }
        if (tool == "mocha" || tool == "_mocha") return mocha(rest, dir), true;
        if ((tool == "node" || tool == "tsx") && std::find(rest.begin(), rest.end(), "--test") != rest.end()) return node_test(rest, dir), true;
        if (tool == "tape" || tool == "tap" || tool == "uvu" || tool == "jasmine") return other_tests(tool, rest, dir), true;
        if (tool == "borp") return node_test(rest, dir, true), true;
        if (tool == "ava") return ava(rest, dir), true;
        if ((tool == "node" || tool == "tsx" || tool == "ts-node") && node_file(rest, dir)) return true;
        if ((tool == "go" && !rest.empty() && rest[0] == "test") || tool == "gotestsum") return go(rest, dir), true;
        if (tool == "ctest") return ctest(rest, dir), true;
        if (tool == "meson" && !rest.empty() && rest[0] == "test") return meson(rest, dir), true;
        if (tool == "cmake" || tool == "ninja") return build_tool(tool, rest, dir), true;
        if (const size_t name = !rest.empty() && rest[0][0] == '+' ? 1 : 0; tool == "cargo-make" || tool == "makers" || (tool == "cargo" && rest.size() > name && rest[name] == "make"))
            return tasks(cargo_make_tasks, Words(rest.begin() + static_cast<long>(tool == "makers" ? 0 : std::min(rest.size(), name + (rest.size() > name && rest[name] == "make"))), rest.end()), dir), true;
        if (tool == "cargo") return cargo(dir), true;
        if (tool == "nox") return nox(rest, dir), true;
        if (tool == "just") return tasks(just_tasks, rest, dir), true;
        if (tool == "pdm") return tasks(pdm_tasks, rest, dir);
        if (tool == "poetry") return tasks(poetry_tasks, rest, dir);
        if (tool == "poe" || tool == "poethepoet") return tasks(poe_tasks, rest, dir);
        if (tool == "pixi") return tasks(pixi_tasks, rest, dir);
        if ((tool == "task" || tool == "go-task") && (tasks(taskfile_tasks, rest, dir) || tasks(taskipy_tasks, rest, dir))) return true;
        if (tool == "mise") return tasks(mise_tasks, rest, dir);
        if (tool == "Rscript" || tool == "R") return testthat(rest, dir), true;
        if ((words[i] == "." || words[i] == "source") && !rest.empty()) return sourced(dir / rest[0], dir), true;
        if (tool == "pipenv" && pipenv(rest, dir)) return true;
        if (words[i].find('=') == std::string::npos && words[i][0] != '-') {
            // PATH="$PWD/tools:$PATH" check
            if (const auto path = variables_.find("PATH"); path != variables_.end() && words[i].find('/') == std::string::npos)
                for (const std::string& folder : split(path->second, ":"))
                    if (folder.find_first_of("$`") == std::string::npos && !has_unknown(folder) && folder[0] == '/' && !shown(folder).empty() && shown(folder)[0] != '.' && is_file(fs::path(folder) / words[i]) &&
                        shell_script(fs::path(folder) / words[i], dir, rest)) return true;
            // #!/usr/bin/env -S just --justfile, #!/usr/bin/make -f
            if (const std::string first = read_text(dir / words[i]).substr(0, 200); first.rfind("#!", 0) == 0) {
                Words all = split(first.substr(2, first.find('\n') - 2), " \t\r");
                while (all.size() > 1 && (base_name(all[0]) == "env" || all[0] == "-S")) all.erase(all.begin());
                if (all.size() > 1 && one_of_these(base_name(all[0]), {"just", "make", "gmake", "task"})) {
                    all.push_back(words[i]);
                    all.insert(all.end(), rest.begin(), rest.end());
                    return behind(all, 0, dir), true;
                }
            }
            if (words[i].find('/') == std::string::npos && !ends_with(words[i], ".sh") && read_text(dir / words[i]).rfind("#!", 0) != 0) return false;
            if (!shell_script(dir / words[i], dir, rest)) return false;
            if (hands_on(dir / words[i])) behind(rest, 0, dir);
            return true;
        }
        return false;
    }

    // ---- package.json

    // False when there is no such script. npm-run-all takes "test:*". `more` is what "npm test -- a" puts behind it.
    bool script(const fs::path& dir, const std::string& name, bool around = true, const Words& more = {}) {
        const size_t star = name.find('*');
        const auto scripts = package_scripts(read_text(dir / "package.json"));
        around = around && star == std::string::npos && std::any_of(scripts.begin(), scripts.end(), [&](const auto& s) { return s.first == name; });
        bool any = false;
        for (const auto& [key, body] : scripts) {
            const bool own = star == std::string::npos ? key == name : key.rfind(name.substr(0, star), 0) == 0;
            // "npm test" also runs pretest and posttest.
            if (!own && !(around && (key == "pre" + name || key == "post" + name))) continue;
            any |= own;
            std::string behind = own && !more.empty() ? " " + joined(more) : "";
            if (++script_runs_[(dir / "package.json").string() + "\n" + key] > (behind.size() > 1000 ? 5 : 200)) behind.clear();  // one that starts itself
            if (!once((dir / "package.json").string() + " " + key + behind)) continue;
            const auto outside = variables_;
            // node-options=--require ./a.js
            static const std::regex options(R"re((?:^|\n)[ \t]*node-options[ \t]*=[ \t]*["']?([^\n"']+))re");
            const std::string npmrc = read_text(dir / ".npmrc");
            if (std::smatch m; npmrc.size() < 4000 && std::regex_search(npmrc, m, options)) variables_.put("NODE_OPTIONS", m[1].str());
            if (body.find("$npm_") != std::string::npos || body.find("${npm_") != std::string::npos || body.find("INIT_CWD") != std::string::npos) {
                const Json all = parse_json(read_text(dir / "package.json"));
                const std::function<void(const Json&, const std::string&)> config = [&](const Json& of, const std::string& before) {
                    for (const auto& [name, value] : of.inside) value.inside.empty() ? variables_.put(before + name, value.text) : config(value, before + name + "_");
                };
                config(all["config"], "npm_package_config_");
                variables_.put("npm_package_name", all["name"].text), variables_.put("npm_lifecycle_event", key), variables_.put("npm_execpath", "npm"), variables_.put("INIT_CWD", started_in_.empty() ? dir.string() : started_in_);
            }
            if (body == "wireit" || body.rfind("wireit ", 0) == 0) {
                Words all = {key};
                if (own) all.insert(all.end(), more.begin(), more.end());
                tasks(wireit_tasks, all, dir);
            } else command(body + behind, dir, shown(dir / "package.json"));
            variables_ = outside;
        }
        return any;
    }

    // The folders of a workspace. With `which`, only the package of that name or in that folder, if there is one.
    std::vector<fs::path> packages(const fs::path& dir, const std::string& which) {
        std::vector<std::string> globs;
        std::smatch m;
        static const std::regex json(R"re("(?:workspaces|packages)"\s*:\s*(?:\{\s*"packages"\s*:\s*)?\[([^\]]*)\])re"), text(R"re("([^"]+)")re");
        for (const char* f : {"package.json", "lerna.json"}) {
            const std::string s = read_text(dir / f);
            if (!std::regex_search(s, m, json)) continue;
            const std::string list = m[1].str();
            for (std::sregex_iterator it(list.begin(), list.end(), text), end; it != end; ++it) globs.push_back((*it)[1].str());
        }
        static const std::regex item(R"re(^\s*-\s*["']?([^"'#\s]+)["']?.*$)re");
        std::istringstream yaml(read_text(dir / "pnpm-workspace.yaml"));
        bool listing = false;
        for (std::string line; std::getline(yaml, line);) {
            if (line.size() > 1000) continue;
            if (line.rfind("packages:", 0) == 0) listing = true;
            else if (listing && std::regex_match(line, m, item)) globs.push_back(m[1].str());
            else if (!line.empty() && line[0] != ' ' && line[0] != '#') listing = false;
        }
        std::vector<fs::path> all, named;
        std::error_code ec;
        for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !globs.empty() && !ec && it != end; it.increment(ec)) {
            std::error_code entry;
            if (!it->is_directory(entry) || it->is_symlink(entry)) continue;
            const std::string name = it->path().filename().string();
            if (name == "node_modules" || name[0] == '.' || it.depth() > 5) {
                it.disable_recursion_pending();
                continue;
            }
            const std::string folder = it->path().lexically_relative(dir).string();
            bool in = false;
            for (const auto& g : globs) {
                const bool out = g[0] == '!';
                if (std::regex_match(folder, folder_pattern(out ? g.substr(1) : g))) in = !out;
            }
            if (!in || !fs::exists(it->path() / "package.json", entry)) continue;
            all.push_back(it->path());
            const std::string wanted = which.rfind("./", 0) == 0 ? which.substr(2) : which;
            if (!which.empty() && (folder == wanted || package_name(read_text(it->path() / "package.json")) == which)) named.push_back(it->path());
        }
        return named.empty() ? all : named;
    }

    void everywhere(const fs::path& dir, const std::string& which, const std::string& name, const Words& more) {
        for (const auto& p : packages(dir, which)) script(p, name, true, more);
    }

    // The words behind "--"
    static Words behind_sign(const Words& words) {
        const auto sign = std::find(words.begin(), words.end(), "--");
        return sign == words.end() ? Words() : Words(sign + 1, words.end());
    }

    // The first number in "packageManager": "pnpm@9.1.0" of this project, or 0. Yarn 1 has no .yarnrc.yml.
    static int manager_version(const std::string& tool, const fs::path& dir) {
        std::error_code ec;
        for (fs::path at = dir.lexically_normal();; at = folder_of(at)) {
            const std::string text = read_text(at / "package.json");
            if (const size_t is = text.find("\"" + tool + "@"); is != std::string::npos && text.find("packageManager") < is) return std::atoi(text.c_str() + is + tool.size() + 2);
            if (tool == "yarn" && is_file(at / ".yarnrc.yml")) return 4;
            const std::string installed = tool == "pnpm" ? read_text(at / "node_modules/.modules.yaml") : "";
            if (const size_t is = installed.find("pnpm@"); is != std::string::npos) return std::atoi(installed.c_str() + is + 5);
            if (at == folder_of(at) || fs::exists(at / ".git", ec)) return 0;
        }
    }

    // The options that take the next word
    static const std::set<std::string>& npm_with_value() {
        static const std::set<std::string> all = {"-w", "--workspace", "-C", "--prefix", "--loglevel", "--script-shell", "--registry", "--userconfig", "--globalconfig", "--cache", "--node-options", "--omit", "--include", "-c", "--call"};
        return all;
    }

    // What the script gets of the words behind its name. npm keeps options for itself up to "--". The others hand on
    // everything, Yarn since version 2 and pnpm also the "--". There can be two ways if the version is not known.
    static std::vector<Words> handed_on(const std::string& tool, const Words& words, size_t from, bool run, const fs::path& dir) {
        const Words behind(words.begin() + static_cast<long>(std::min(from, words.size())), words.end());
        if (tool == "npm") {
            // It does not know the options of the script. "npm test --file a.js" hands on only a.js.
            Words out;
            for (size_t i = 0; i < behind.size(); ++i) {
                const std::string& w = behind[i];
                if (w == "--") {
                    out.insert(out.end(), behind.begin() + static_cast<long>(i) + 1, behind.end());
                    break;
                }
                if (w[0] != '-') out.push_back(w);
                else if (npm_with_value().count(w)) ++i;
            }
            return {out};
        }
        const size_t sign = static_cast<size_t>(std::find(behind.begin(), behind.end(), "--") - behind.begin());
        if (sign == behind.size() || (sign > 0 && (tool != "pnpm" || run))) return {behind};
        Words without = behind;
        without.erase(without.begin() + static_cast<long>(sign));
        if (tool == "bun") return {without};
        const int version = manager_version(tool, dir);
        if (tool == "yarn") return {version > 1 ? behind : without};
        if (run || version > 9) return {behind};
        return version > 0 ? std::vector<Words>{without} : std::vector<Words>{without, behind};
    }

    void package_manager(const std::string& tool, const Words& words, fs::path dir) {
        const bool npm = tool == "npm";
        const std::string started_in = std::exchange(started_in_, dir.string());
        package_words(tool, npm, words, dir);
        started_in_ = started_in;
    }

    void package_words(const std::string& tool, bool npm, const Words& words, fs::path dir) {
        static const std::set<std::string> others = {"--reporter", "--workspace-concurrency", "--loglevel", "--registry", "--cache-folder", "--modules-folder", "--mutex", "--network-timeout", "--use-yarnrc"};
        fs::path here = dir;  // what stands behind the name belongs to a program
        bool several = false, run = false, only_one = false;
        std::vector<std::string> which, plain;
        size_t rest = words.size();
        bool before = false;  // whether "several" stood in front of the name
        for (size_t i = 0; i < words.size(); ++i) {
            if (plain.empty()) before = several;
            if (words[i] == "--") {
                if (run && plain.empty()) continue;  // "npm run -- test"
                break;
            }
            // From here on the words belong to the script. "pnpm test" took options behind its name up to version 9.
            if (!plain.empty() && !npm && plain[0] != "exec" && (run || tool != "pnpm")) break;
            if (plain.size() > 1 && plain[0] == "exec") break;
            const std::string& w = words[i];
            if (plain.empty() && (npm ? npm_with_value().count(w) > 0 && w != "-w" && w != "--workspace" && w != "-C" && w != "--prefix" : others.count(w) > 0)) {
                ++i;
                continue;
            }
            const size_t equals = w.find('=');
            const std::string option = w.substr(0, equals);
            auto value = [&]() -> std::string { return equals != std::string::npos ? w.substr(equals + 1) : i + 1 < words.size() ? words[++i] : ""; };
            if (option == "--prefix" || option == "-C" || option == "--cwd" || option == "--dir") dir = (dir / value()).lexically_normal();
            else if (option == "-w" && !npm) continue;  // the root, for pnpm
            else if (option == "-w" || option == "--workspace" || option == "--filter" || option == "-F" || option == "--filter-prod") several = true, which.push_back(value());
            else if (w == "-ws" || w == "--workspaces" || (!npm && (w == "-r" || w == "--recursive"))) several = true;
            else if (w[0] == '-') continue;
            else if (plain.empty() && !run && (w == "run" || w == "run-script" || (npm && (w == "rum" || w == "urn")))) run = true;
            else if (plain.empty() && !run && tool == "yarn" && w == "workspaces") several = true;
            else if (plain.empty() && !run && tool == "yarn" && w == "workspace") several = only_one = true, which.push_back(value());
            else if (plain.empty() && several && !only_one && (w == "foreach" || w == "recursive")) continue;
            else if (plain.empty() && !run && !npm && w == "recursive") several = true;
            else {
                if (plain.empty()) rest = i;
                if (plain.size() < (plain.empty() || plain[0] == "exec" ? 2 : 1)) here = dir;
                plain.push_back(npm && w == "x" && plain.empty() && !run ? "exec" : w);
            }
        }
        if (plain.empty()) return;
        std::string name = plain[0];
        if (!run && (name == "t" || name == "tst") && (npm || tool == "pnpm")) name = "test";
        if (!run && npm && (name == "it" || name == "cit" || name == "install-test" || name == "install-ci-test")) name = "test";
        if (!run && name == "exec" && !script_there(dir, name)) return programs(tool, words, rest + 1, here, several, which);
        if (!run && (npm ? name != "test" && name != "exec" : tool == "bun" && name == "test" && !several)) return;  // "bun test" runs no script
        const std::vector<Words> ways = handed_on(tool, words, rest + 1, run, dir);
        if (several) {
            if (which.empty()) which.emplace_back();
            for (const Words& more : ways) {
                if (tool == "pnpm" && !which[0].empty()) {
                    const std::vector<Package> all = graph_of(packages(dir, ""));
                    for (const size_t i : filtered(all, which, dir)) script(all[i].folder, name, true, more);
                    continue;
                }
                for (const auto& one : which) everywhere(dir, one.find_first_of("*!.[{^") == std::string::npos || one.rfind("./", 0) == 0 ? one : "", name, more);
            }
            // Since version 10, "pnpm test -r a.js" means the -r of the test tool.
            if (tool != "pnpm" || before) return;
        }
        bool there = false;
        if (tool == "pnpm" && name.size() > 2 && name[0] == '/' && name.back() == '/') {  // pnpm run "/^test:/"
            for (const auto& [key, body] : package_scripts(read_text(dir / "package.json"))) {
                try {
                    if (key.size() < 300 && std::regex_search(key, std::regex(name.substr(1, name.size() - 2)))) script(dir, key, true, ways[0]);
                } catch (const std::regex_error&) {
                    script(dir, key);
                }
            }
            return;
        }
        for (const Words& more : ways) there |= script(dir, name, true, more);
        if (!there && (!run || tool == "yarn" || tool == "bun")) programs(tool, words, rest, here, false, {});  // yarn jest
    }

    static bool script_there(const fs::path& dir, const std::string& name) { return package_scripts(read_text(dir / "package.json")).count(name) > 0; }

    // "npm exec jest", "pnpm exec -c 'cd a && jest'" and "pnpm -r exec jest", with the command at words[from].
    void programs(const std::string& tool, const Words& words, size_t from, const fs::path& dir, bool several, const Words& which) {
        std::vector<fs::path> folders = {dir};
        if (several && tool == "pnpm" && !which.empty()) {
            folders.clear();
            const std::vector<Package> all = graph_of(packages(dir, ""));
            for (const size_t i : filtered(all, which, dir)) folders.push_back(all[i].folder);
        } else if (several) {
            folders.clear();
            for (const std::string& one : which.empty() ? Words{""} : which)
                for (const auto& folder : packages(dir, one)) folders.push_back(folder);
        }
        bool text = false;
        Words program;
        for (size_t i = from; i < words.size() && program.empty(); ++i) {
            const std::string& w = words[i];
            if (w == "-c" || w == "--call" || w == "--shell-mode") text = true;
            else if (w.rfind("--call=", 0) == 0) text = true, program.assign(words.begin() + static_cast<long>(i), words.end()), program[0].erase(0, 7);
            else if (w == "-w" || w == "--workspace" || w == "-p" || w == "--package") ++i;
            else if (w[0] != '-') program.assign(words.begin() + static_cast<long>(i), words.end());
        }
        if (program.empty() || one_of_these(base_name(program[0]), {"npm", "pnpm", "yarn", "bun"})) return;
        if (const size_t version = program[0].rfind('@'); !text && version != std::string::npos && version > 0) program[0].resize(version);  // npx jest@30
        for (const auto& folder : folders) text ? command(joined(program), folder, "") : behind(program, 0, folder);
    }

    // ---- the packages of a workspace and what they use, for Turborepo, Lerna and pnpm

    struct Package {
        fs::path folder;
        std::string name;
        std::set<size_t> uses;  // others of the same workspace
    };

    static std::vector<Package> graph_of(const std::vector<fs::path>& folders) {
        std::vector<Package> out;
        std::vector<Json> files;
        std::map<std::string, size_t> known;
        for (const auto& folder : folders) {
            files.push_back(parse_json(read_text(folder / "package.json")));
            const std::string name = files.back()["name"].text;
            known.emplace(name, out.size());
            out.push_back({folder, name, {}});
        }
        for (size_t i = 0; i < out.size(); ++i)
            for (const char* kind : {"dependencies", "devDependencies", "optionalDependencies"})
                for (const auto& [name, version] : files[i][kind].inside) {
                    // "x": "workspace:web@*" means web, and "web": "npm:other@1" does not.
                    const size_t from = version.text.rfind("workspace:", 0) == 0 ? 10 : 0, end = version.text.find_last_of('@');
                    const auto other = known.find(from > 0 && end != std::string::npos && end > from ? version.text.substr(from, end - from) : name);
                    if (other != known.end() && other->second != i && version.text.rfind("npm:", 0) != 0) out[i].uses.insert(other->second);
                }
        return out;
    }

    // What "--filter=web...", "--filter=./apps/*" and "--filter='!docs'" choose. Without one it is everything. A part
    // such as [main] asks git what has changed, so it leaves nothing out here.
    static std::set<size_t> filtered(const std::vector<Package>& all, const Words& filters, const fs::path& dir) {
        std::set<size_t> in, out;
        bool only_out = true;
        for (std::string f : filters) {
            const bool no = !f.empty() && f[0] == '!';
            if (no) f.erase(0, 1);
            only_out = only_out && no;
            const bool users = f.rfind("...", 0) == 0;
            if (users) f.erase(0, 3);
            bool used = ends_with(f, "..."), others = false;
            if (used) f.resize(f.size() - 3);
            if (!f.empty() && f[0] == '^') others = true, f.erase(0, 1);
            if (!f.empty() && f.back() == '^') others = true, f.pop_back();
            const size_t since = f.find('[');
            if (since != std::string::npos) {
                if (no) continue;
                f.resize(since);
            }
            std::string folder;
            if (const size_t open = f.find('{'); open != std::string::npos) folder = f.substr(open + 1, f.find('}', open) - open - 1), f.resize(open);
            else if (!f.empty() && f[0] == '.') folder.swap(f);
            std::set<size_t> own;
            const std::string at = folder.empty() ? "" : (dir / folder).lexically_normal().string();
            auto choose = [&](const std::string& ending) {
                for (size_t i = 0; i < all.size(); ++i) {
                    const std::string here = all[i].folder.lexically_normal().string();
                    const bool below = at.empty() || fits_glob(here, at) || fits_glob(here, at + (at.back() == '/' ? "*" : "/*"));
                    if (below && (f.empty() || fits_glob(all[i].name, f) || (!ending.empty() && ends_with(all[i].name, ending)))) own.insert(i);
                }
            };
            choose("");
            if (own.empty() && !f.empty()) choose("/" + f);  // "web" for "@x/web"
            std::set<size_t> chosen = own;
            for (bool more = users || used; more;) {
                const size_t before = chosen.size();
                for (size_t i = 0; i < all.size(); ++i)
                    for (const size_t u : all[i].uses) {
                        if (used && chosen.count(i)) chosen.insert(u);
                        if (users && chosen.count(u)) chosen.insert(i);
                    }
                more = chosen.size() > before;
            }
            if (others)
                for (const size_t i : own) chosen.erase(i);
            (no ? out : in).insert(chosen.begin(), chosen.end());
        }
        if (only_out)
            for (size_t i = 0; i < all.size(); ++i) in.insert(i);
        for (const size_t i : out) in.erase(i);
        return in;
    }

    // lerna run test --scope=web
    void lerna(const Words& words, const fs::path& dir) {
        Words names, filters;
        for (size_t i = 0; i < words.size() && words[i] != "--"; ++i) {
            const size_t equals = words[i].find('=');
            const std::string option = words[i].substr(0, equals);
            if (option == "--scope" || option == "--ignore") {
                const std::string value = equals != std::string::npos ? words[i].substr(equals + 1) : i + 1 < words.size() ? words[++i] : "";
                filters.push_back(option == "--ignore" ? std::string("!").append(value) : value);
            } else if (words[i][0] != '-' && (words[i] != "run" || i > 0)) names.push_back(words[i]);
        }
        const std::vector<Package> all = graph_of(packages(dir, ""));
        std::string chosen;
        for (const size_t i : filtered(all, filters, dir)) {
            for (const auto& n : names) script(all[i].folder, n, true, behind_sign(words));
            chosen += "," + all[i].name;
        }
        if (is_file(dir / "nx.json") && !names.empty()) {
            Words run = {"run-many", "-t"};
            run.insert(run.end(), names.begin(), names.end());
            if (!filters.empty()) run.insert(run.end(), {"-p", chosen + ",none"});
            nx(run, dir);
        }
    }

    // turbo run test lint --filter=web. It also runs what "dependsOn" and "with" name in turbo.json, which a package can have too.
    void turbo(const Words& words, fs::path dir) {
        Words names, filters;
        bool alone = false, all_of_them = false;
        for (size_t i = 0; i < words.size() && words[i] != "--"; ++i) {
            const std::string& w = words[i];
            const size_t equals = w.find('=');
            const std::string option = w.substr(0, equals);
            auto value = [&] { return equals != std::string::npos ? w.substr(equals + 1) : i + 1 < words.size() ? words[++i] : ""; };
            if (option == "--filter" || option == "-F") filters.push_back(value());
            else if (option == "--cwd") dir = (dir / value()).lexically_normal();
            else if (option == "--scope") value(), all_of_them = true;  // of version 1, with rules of its own
            else if (w == "--only") alone = true;
            else if (w[0] != '-' && (w != "run" || i > 0)) names.push_back(w);
        }
        auto file_in = [](const fs::path& folder) { return parse_json(read_text(is_file(folder / "turbo.json") ? folder / "turbo.json" : folder / "turbo.jsonc")); };
        // The file of a package "extends" that of the root.
        fs::path root = dir.lexically_normal();
        while (root != folder_of(root) && (file_in(root).null || !file_in(root)["extends"].null)) root = folder_of(root);
        if (file_in(root).null) root = dir;

        std::vector<fs::path> folders = packages(root, "");
        folders.push_back(root);
        std::vector<Package> all = graph_of(folders);
        const size_t top = all.size() - 1;
        all[top].name = "//";
        std::vector<Json> files;
        for (const auto& p : all) files.push_back(file_in(p.folder));
        std::map<std::string, size_t> known;
        for (size_t i = 0; i < all.size(); ++i) known.emplace(all[i].name, i);

        // In the folder of a package it takes only that one.
        if (filters.empty())
            for (size_t i = 0; i < top; ++i)
                if (all[i].folder.lexically_normal() == dir.lexically_normal()) filters.push_back(all[i].name);
        const std::set<size_t> chosen = filtered(all, all_of_them ? Words() : filters, dir);

        // The settings of a task for one package: its own file, those it extends, "web#test" and "test" of the root.
        std::function<void(size_t, const std::string&, std::vector<const Json*>&, int)> settings_of = [&](size_t in, const std::string& task, std::vector<const Json*>& into, int depth) {
            if (depth > 5) return;
            if (in != top) {
                into.push_back(&files[in]["tasks"][task]);
                for (const auto& from : texts(files[in]["extends"]))
                    if (const auto other = known.find(from); from != "//" && other != known.end()) settings_of(other->second, task, into, depth + 1);
            }
            if (depth > 0) return;
            for (const char* list : {"tasks", "pipeline"}) {
                const Json& own = files[top][list][all[in].name + "#" + task];
                into.push_back(own.null && in != top ? &files[top][list][task] : &own);
            }
        };
        std::vector<std::pair<size_t, std::string>> todo;
        std::set<std::pair<size_t, std::string>> seen;
        auto add = [&](size_t in, const std::string& task) {
            if (!task.empty() && seen.insert({in, task}).second) todo.emplace_back(in, task);
        };
        for (const auto& n : names) {
            const size_t sharp = n.find('#');
            const auto one = sharp == std::string::npos ? known.end() : known.find(n.substr(0, sharp));
            if (one != known.end()) add(one->second, n.substr(sharp + 1));
            else
                for (const size_t i : chosen)
                    if (i != top || !files[top]["tasks"]["//#" + n].null) add(i, n);
        }
        const size_t named = todo.size();  // The tasks that these need get no "-- a".
        for (size_t t = 0; t < todo.size() && t < 20000; ++t) {
            const auto [in, task] = todo[t];
            script(all[in].folder, task, true, t < named ? behind_sign(words) : Words());
            std::vector<const Json*> settings;
            settings_of(in, task, settings, 0);
            for (const char* kind : {"dependsOn", "with"})
                for (const Json* one : settings) {
                    if ((*one)[kind].null) continue;
                    const Words needs = texts((*one)[kind]);
                    for (const std::string& need : needs) {
                        const std::string plain = need.substr(!need.empty() && need[0] == '^');
                        const size_t sharp = plain.find('#');
                        if (plain.empty() || plain[0] == '$' || (alone && std::find(names.begin(), names.end(), plain) == names.end())) continue;
                        if (need[0] == '^')
                            for (const size_t u : all[in].uses) add(u, plain);
                        else if (sharp == std::string::npos) add(in, plain);
                        else if (const auto other = known.find(plain.substr(0, sharp)); other != known.end()) add(other->second, plain.substr(sharp + 1));
                    }
                    if (std::find(needs.begin(), needs.end(), "$TURBO_EXTENDS$") == needs.end()) break;  // it takes the place of the next
                }
        }
    }

    // ---- Nx

    struct NxProject {
        fs::path folder, file;
        std::string name;
        Json targets;
        Words implicit, tags;
        std::string package;  // the name in package.json
        std::set<std::string> asks;  // for these packages, in package.json
    };
    struct NxRun {
        bool alone = false;  // nx --excludeTaskDependencies
        Words more;          // what the next target gets from the command line
        std::map<std::string, const NxProject*> up;  // the project that asked for "^target" first, where nothing says what uses what
        std::map<const NxProject*, std::vector<const NxProject*>> uses;
        std::map<std::string, const NxProject*> imported;  // "@x/web", as the code names a project
        std::map<std::string, const NxProject*> folders;
        bool ready = false, guess = false, code = false;  // code: Nx reads the imports
    };

    static std::vector<NxProject> nx_projects(const fs::path& root) {
        std::vector<NxProject> out;
        auto look = [&](const fs::path& folder) {
            const Json project = parse_json(read_text(folder / "project.json")), package = parse_json(read_text(folder / "package.json"));
            if (project.null && package.null) return;
            std::string name = project["name"].text;
            if (name.empty()) name = package["nx"]["name"].text;
            if (name.empty()) name = package["name"].text;
            if (name.empty()) name = folder.filename().string();
            const bool own = !project["targets"].null;
            NxProject one{folder, folder / (own ? "project.json" : "package.json"), name, own ? project["targets"] : package["nx"]["targets"], texts(project["implicitDependencies"]), texts(project["tags"]), package["name"].text, {}};
            for (const auto& more : texts(package["nx"]["implicitDependencies"])) one.implicit.push_back(more);
            for (const auto& more : texts(package["nx"]["tags"])) one.tags.push_back(more);
            for (const char* kind : {"dependencies", "devDependencies", "peerDependencies", "optionalDependencies"})
                for (const auto& [other, version] : package[kind].inside) one.asks.insert(other);
            out.push_back(one);
        };
        look(root);
        std::error_code ec;
        for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code entry;
            if (!it->is_directory(entry) || it->is_symlink(entry)) continue;
            const std::string name = it->path().filename().string();
            if (name == "node_modules" || name == "dist" || name[0] == '.' || it.depth() > 6) it.disable_recursion_pending();
            else look(it->path());
        }
        return out;
    }

    // nx test app, nx run app:test:ci, nx run-many -t test lint -p app, nx affected -t test
    void nx(const Words& words, const fs::path& dir) {
        Words targets, wanted, without, more;
        std::string verb, configuration;
        for (size_t i = 0; i < words.size() && words[i] != "--"; ++i) {
            const std::string& w = words[i];
            const size_t equals = w.find('=');
            const std::string option = w.substr(0, equals);
            auto values = [&](Words& into) {
                if (equals != std::string::npos) return void([&] { for (const auto& v : split(w.substr(equals + 1), ",")) into.push_back(v); }());
                while (i + 1 < words.size() && words[i + 1][0] != '-')
                    for (const auto& v : split(words[++i], ",")) into.push_back(v);
            };
            if (option == "-t" || option == "--target" || option == "--targets") values(targets);
            else if (option == "-p" || option == "--projects" || option == "--project") values(wanted);
            else if (option == "--exclude") values(without);
            else if (option == "-c" || option == "--configuration") {
                Words one;
                values(one);
                if (!one.empty()) configuration = one[0];
            } else if (w[0] == '-') {
                // Everything that Nx does not know goes to the target.
                static const std::set<std::string> own = {"--parallel", "--maxParallel", "--skip-nx-cache", "--skipNxCache", "--disableNxCache", "--disableRemoteCache", "--skipRemoteCache", "--verbose", "--output-style", "--outputStyle", "--runner", "--batch", "--nx-bail", "--nxBail", "--nxIgnoreCycles", "--base", "--head", "--files", "--uncommitted",
                                                          "--untracked", "--all", "--graph", "--dte", "--tui", "--no-tui", "--tuiAutoExit", "--excludeTaskDependencies", "--exclude-task-dependencies", "--skipSync"};
                if (!own.count(option)) more.push_back(w);
                else if (one_of_these(w, {"--parallel", "--base", "--head", "--files", "--output-style", "--outputStyle", "--runner"}) && i + 1 < words.size() && words[i + 1][0] != '-') ++i;
            } else if (verb.empty()) verb = w;
            else if (verb == "run" && targets.empty()) {
                const size_t colon = w.find(':');
                wanted.push_back(w.substr(0, colon));
                if (colon != std::string::npos) targets.push_back(w.substr(colon + 1));
            } else if (verb != "run-many" && verb != "affected" && wanted.empty()) wanted.push_back(w);
            else more.push_back(w);
        }
        const Words last = behind_sign(words);
        more.insert(more.end(), last.begin(), last.end());
        NxRun before;  // a target can start nx again
        std::swap(before, nx_);
        nx_.alone = std::any_of(words.begin(), words.end(), [](const std::string& w) { return w == "--excludeTaskDependencies" || w == "--exclude-task-dependencies"; });
        const bool many = verb == "run-many" || verb == "affected";
        if (!many && verb != "run" && !verb.empty()) targets = {verb};

        fs::path root = dir.lexically_normal();
        while (!is_file(root / "nx.json") && root != folder_of(root)) root = folder_of(root);
        if (!is_file(root / "nx.json")) root = dir;
        const Json settings = parse_json(read_text(root / "nx.json"));
        const std::vector<NxProject> all = nx_projects(root);
        // Without a name it is the project of this folder.
        const auto here = std::find_if(all.begin(), all.end(), [&](const NxProject& p) { return p.folder.lexically_normal() == dir.lexically_normal(); });
        for (const auto& p : all) {
            const bool in = wanted.empty() ? many || here == all.end() || &*here == &p : nx_chosen(p, wanted, root);
            if (!in || (!without.empty() && nx_chosen(p, without, root))) continue;
            auto start_it = [&, &p = p](const std::string& name, const std::string& with) {
                nx_.more = more;
                nx_target(settings, root, all, p, name, with);
            };
            for (const auto& t : targets) {
                if (t.find('*') != std::string::npos) {
                    for (const auto& [own, value] : p.targets.inside)
                        if (fits_glob(own, t)) start_it(own, configuration);
                    for (const auto& [own, text] : package_scripts(read_text(p.folder / "package.json")))
                        if (fits_glob(own, t)) start_it(own, configuration);
                    continue;
                }
                // "app:test:ci" is the target "test:ci", or else "test" with the configuration "ci".
                const size_t colon = verb == "run" ? t.find_last_of(':') : std::string::npos;
                if (colon == std::string::npos || nx_has(p, t)) start_it(t, configuration);
                else start_it(t.substr(0, colon), t.substr(colon + 1));
            }
        }
        std::swap(before, nx_);
    }

    // `over` on top of `base`
    static Json merged(const Json& base, const Json& over) {
        if (over.null) return base;
        if (base.inside.empty() || over.inside.empty() || base.inside[0].first.empty() || over.inside[0].first.empty()) return over;
        Json out = base;
        for (const auto& [key, value] : over.inside) {
            const auto same = std::find_if(out.inside.begin(), out.inside.end(), [&, &name = key](const auto& e) { return e.first == name; });
            if (same == out.inside.end()) out.inside.emplace_back(key, value);
            else same->second = merged(Json(same->second), value);
        }
        return out;
    }

    // What "targetDefaults" says: by the executor, by the name, or by the longest pattern such as "test:*". It can be
    // a list whose parts are for some projects only.
    static Json nx_defaults(const Json& all, const fs::path& root, const NxProject& p, const std::string& name, const Json& target) {
        const std::string executor = !target["executor"].null ? target["executor"].text : !target["command"].null ? "nx:run-commands" : target.null && nx_has(p, name) ? "nx:run-script" : "";
        std::vector<std::string> keys;
        for (const auto& [key, value] : all.inside)
            if (key != executor && key != name && key.find_first_of("*?{") != std::string::npos) {
                const Words forms = expand_braces(key);
                if (std::any_of(forms.begin(), forms.end(), [&](const auto& f) { return fits_glob(name, f); })) keys.push_back(key);
            }
        std::sort(keys.begin(), keys.end(), [](const auto& a, const auto& b) { return a.size() > b.size(); });
        keys.insert(keys.begin(), name);
        if (!executor.empty()) keys.insert(keys.begin(), executor);
        for (const auto& key : keys) {
            const Json& value = all[key];
            if (value.null) continue;
            if (value.inside.empty() || !value.inside[0].first.empty()) return value;
            Json out;
            bool any = false;
            for (const auto& [none, one] : value.inside) {
                const Json& filter = one["filter"];
                const Words projects = texts(filter["projects"]);
                if ((!projects.empty() && !nx_chosen(p, projects, root)) || (!filter["executor"].null && filter["executor"].text != executor) || (!filter["plugin"].null && !target.null)) continue;
                out = any ? merged(out, one) : one;
                any = true;
            }
            if (any) return out;
        }
        return all["no such key"];
    }

    // "web", "@x/*", "tag:ui", "directory:apps/*" and "!docs". The last one that fits decides.
    static bool nx_chosen(const NxProject& p, const Words& patterns, const fs::path& root) {
        const std::string folder = p.folder.lexically_relative(root).string();
        bool in = !patterns.empty() && patterns[0][0] == '!';
        for (const auto& pattern : patterns) {
            const bool no = pattern[0] == '!';
            std::string which = pattern.substr(no);
            const bool by_folder = which.rfind("directory:", 0) == 0;
            if (by_folder) which.erase(0, 10);
            if (which.rfind("name:", 0) == 0) which.erase(0, 5);
            if (which.rfind("tag:", 0) == 0 ? has_tag(p, which) : (!by_folder && (fits_glob(p.name, which) || (p.name.size() > which.size() && ends_with(p.name, "/" + which)))) || fits_glob(folder, which)) in = !no;
        }
        return in;
    }

    void nx_target(const Json& settings, const fs::path& root, const std::vector<NxProject>& all, const NxProject& p, const std::string& name, const std::string& asked) {
        const Words more = std::exchange(nx_.more, {});  // not for the targets that this one needs
        const std::string behind = more.empty() ? "" : " " + joined(more);
        if (!once("nx " + p.folder.string() + ":" + name + ":" + asked + behind)) return;
        const Json& target = p.targets[name];
        const Json defaults = nx_defaults(settings["targetDefaults"], root, p, name, target);
        const std::string executor = !target["executor"].null ? target["executor"].text : defaults["executor"].text;
        const std::string set = !target["defaultConfiguration"].null ? target["defaultConfiguration"].text : defaults["defaultConfiguration"].text;
        const std::string configuration = asked.empty() ? set : asked;
        const fs::path file = p.file;
        // An option of the project replaces the default as a whole.
        std::pair<const Json*, fs::path> none = {&target["no such key"], file};
        auto option = [&](const char* key) {
            for (const auto& [from, where] : {std::pair<const Json*, fs::path>(&target["configurations"][configuration][key], file), {&target["options"][key], file},
                                              {&defaults["configurations"][configuration][key], root / "nx.json"}, {&defaults["options"][key], root / "nx.json"}})
                if (!from->null) return std::pair(from, where);
            return none;
        };
        auto filled = [&](std::string text) {
            for (const auto& [macro, value] : {std::pair<std::string, std::string>("{projectRoot}", p.folder.lexically_relative(root).string()), {"{workspaceRoot}", "."}, {"{projectName}", p.name}})
                for (size_t at = 0; (at = text.find(macro, at)) != std::string::npos; at += value.size()) text.replace(at, macro.size(), value);
            return text;
        };

        if (!settings["plugins"].null || nx_has(p, name))
            nx_needs(settings, root, all, p, target["dependsOn"], defaults["dependsOn"], asked);

        const auto [environment, set_in] = option("env");
        for (const std::string n : {"TZ", "LC_ALL"})
            if (!(*environment)[n].text.empty() && executor != "nx:run-script" && !(target.null && nx_has(p, name))) pin(n, set_in);  // a script gets no "env"
        const fs::path cwd = root / filled(option("cwd").first->text);
        bool starts = false;
        auto run = [&](const Json& c, const fs::path& where) {
            const std::string text = !c.text.empty() ? c.text : c["command"].text;
            if (!text.empty()) starts = true, command(filled(text) + (option("forwardAllArgs").first->text == "false" ? "" : behind), cwd.lexically_normal(), shown(where));
        };
        run(target["command"], file);
        if (target["command"].null) run(defaults["command"], root / "nx.json");
        for (const char* key : {"command", "commands"}) {
            const auto [value, where] = option(key);
            run(*value, where);
            for (const auto& [index, one] : value->inside)
                if (index.empty()) run(one, where);
        }
        if (executor == "nx:run-script") return void(script(p.folder, option("script").first->text.empty() ? name : option("script").first->text, true, more));
        if (starts) return;

        const std::string config = option("jestConfig").first->text + option("configFile").first->text;
        const std::string runner = ends_with(executor, ":jest") ? "jest" : ends_with(executor, ":vitest") || executor == "@nx/vite:test" || executor == "@nx/vitest:test" ? "vitest" : "";
        if (!runner.empty()) {
            if (config.empty()) return test_config(runner, more, p.folder);
            vitest_.clear();
            config_file(root / filled(config), folder_of(root / filled(config)), runner, 0);
            if (runner == "vitest") vitest_tests(more, p.folder);
            return;
        }
        if (!executor.empty() && executor != "nx:noop") return;
        if (executor == "nx:noop") return;
        if (script(p.folder, name, true, more)) return;
        // The plugins make a target from the configuration of the test tool.
        for (const auto& [index, plugin] : settings["plugins"].inside) {
            const std::string which = plugin.text.empty() ? plugin["plugin"].text : plugin.text;
            const bool jest = which == "@nx/jest/plugin" || which == "@nx/jest";
            if (!jest && which != "@nx/vite/plugin" && which != "@nx/vitest" && which != "@nx/vitest/plugin") continue;
            const std::string called = plugin["options"][jest ? "targetName" : "testTargetName"].text;
            if ((called.empty() ? "test" : called) == name) test_config(jest ? "jest" : "vitest", more, p.folder);
        }
    }

    static bool nx_has(const NxProject& p, const std::string& target) {
        const auto scripts = package_scripts(read_text(p.folder / "package.json"));
        return !p.targets[target].null || std::any_of(scripts.begin(), scripts.end(), [&](const auto& s) { return s.first == target; });
    }

    static bool has_tag(const NxProject& p, const std::string& tag) {
        return std::any_of(p.tags.begin(), p.tags.end(), [&](const std::string& t) { return fits_glob(t, tag.substr(4)); });
    }

    // How Nx finds out which projects one uses. Its plugins for other languages have ways of their own.
    void nx_prepare(const Json& settings, const fs::path& root, const std::vector<NxProject>& all) {
        nx_.ready = true;
        static const std::set<std::string> known = {"js", "jest", "vite", "vitest", "eslint", "webpack", "rollup", "rspack", "rsbuild", "cypress", "playwright", "next", "nuxt", "remix", "react", "react-native", "expo", "detox", "storybook", "angular", "node", "web", "vue", "esbuild", "module-federation"};
        for (const auto& [index, plugin] : settings["plugins"].inside) {
            const std::string which = plugin.text.empty() ? plugin["plugin"].text : plugin.text;
            // One of the repository itself adds nothing if it has no createDependencies.
            if (which.rfind("./", 0) == 0 || which.rfind("tools/", 0) == 0) {
                const std::string code = read_text(root / which);
                nx_.guess |= code.empty() || code.find("createDependencies") != std::string::npos || code.find("export *") != std::string::npos;
                continue;
            }
            const Words parts = split(which, "/");
            nx_.guess |= parts.size() < 2 || (parts[0] != "@nx" && parts[0] != "@nrwl") || !known.count(parts[1]);
        }
        for (const auto& p : all) {
            nx_.folders[p.folder.lexically_normal().string()] = &p;
            if (!p.package.empty()) nx_.imported.emplace(p.package, &p);
        }
        const Json package = parse_json(read_text(root / "package.json"));
        for (const char* kind : {"dependencies", "devDependencies"})
            for (const auto& [name, version] : package[kind].inside) {
                static const std::set<std::string> reads = {"workspace", "js", "node", "next", "react", "angular", "web"};
                nx_.code |= name.rfind("@nrwl/", 0) == 0 || (name.rfind("@nx/", 0) == 0 && reads.count(name.substr(4)));
            }
        for (const char* plugin : {"@nx/js", "@nrwl/js"})
            if (const Json& own = settings["pluginsConfig"][plugin]; !own.null) nx_.code = own["analyzeSourceFiles"].text != "false";
        for (const char* file : {"tsconfig.base.json", "tsconfig.json"}) {
            const Json typescript = parse_json(read_text(root / file));
            for (const auto& [name, places] : typescript["compilerOptions"]["paths"].inside)
                for (const std::string& place : texts(places))
                    if (const NxProject* p = nx_owner((root / place.substr(0, place.find('*'))).lexically_normal())) nx_.imported.emplace(ends_with(name, "/*") ? name.substr(0, name.size() - 2) : name, p);
        }
    }

    // Whether the text that starts at `quote` stands behind "from", "import", "import(" or "require("
    static bool imports(const std::string& code, size_t quote) {
        size_t end = quote;
        auto back = [&] {
            while (end > 0 && std::isspace(static_cast<unsigned char>(code[end - 1]))) --end;
        };
        back();
        if (end > 1 && code[end - 1] == '/' && code[end - 2] == '*') return true;  // import(/* webpackChunkName: "x" */ 'x')
        if (end > 0 && code[end - 1] == '(') --end;
        back();
        for (const std::string word : {"from", "import", "require", "require.resolve"})
            if (end >= word.size() && code.compare(end - word.size(), word.size(), word) == 0) return true;
        return false;
    }

    const NxProject* nx_owner(fs::path at) const {
        for (;; at = folder_of(at)) {
            if (const auto p = nx_.folders.find(at.string()); p != nx_.folders.end()) return p->second;
            if (at == folder_of(at)) return nullptr;
        }
    }

    // The projects that this one uses: in package.json, in "implicitDependencies" and in the imports of its code
    const std::vector<const NxProject*>& nx_uses(const NxProject& p, const std::vector<NxProject>& all) {
        const auto [found_before, fresh] = nx_.uses.try_emplace(&p);
        if (!fresh) return found_before->second;
        std::set<const NxProject*> out;
        for (const auto& name : p.asks)
            if (const auto other = nx_.imported.find(name); other != nx_.imported.end()) out.insert(other->second);
        for (const auto& name : p.implicit) {
            const bool no = name[0] == '!';
            const std::string plain = name.substr(no);
            for (const auto& other : all)
                if (plain.rfind("tag:", 0) == 0 ? has_tag(other, plain) : fits_glob(other.name, plain)) no ? void(out.erase(&other)) : void(out.insert(&other));
        }
        std::error_code ec;
        for (fs::recursive_directory_iterator it(p.folder, fs::directory_options::skip_permission_denied, ec), end; nx_.code && !ec && it != end; it.increment(ec)) {
            std::error_code entry;
            const std::string name = it->path().filename().string();
            if (it->is_directory(entry)) {
                if (it->is_symlink(entry) || name == "node_modules" || name == "dist" || name == ".git" || name == ".nx" || nx_.folders.count(it->path().lexically_normal().string())) it.disable_recursion_pending();
                continue;
            }
            static const std::set<std::string> endings = {".ts", ".tsx", ".js", ".jsx", ".mjs", ".cjs", ".mts", ".cts", ".vue", ".svelte", ".astro"};
            if (!endings.count(it->path().extension().string())) continue;
            const std::string text = read_text(it->path());
            for (size_t at = 0; (at = text.find_first_of("'\"`", at)) != std::string::npos;) {
                const size_t close = text.find_first_of("'\"`\n", at + 1);
                if (close == std::string::npos) break;
                std::string from = text.substr(at + 1, std::min<size_t>(close - at - 1, 300));
                const bool import = imports(text, at);
                at = text[close] == '\n' ? close + 1 : close;  // a closing one can also be the next that opens
                if (!import) continue;
                if (from.rfind("..", 0) == 0) {
                    if (const NxProject* other = nx_owner((folder_of(it->path()) / from).lexically_normal())) out.insert(other);
                    continue;
                }
                for (;; from.resize(from.find_last_of('/'))) {
                    if (const auto other = nx_.imported.find(from); other != nx_.imported.end()) {
                        out.insert(other->second);
                        break;
                    }
                    if (from.find('/') == std::string::npos) break;
                }
            }
        }
        out.erase(&p);
        nx_.uses[&p].assign(out.begin(), out.end());
        return nx_.uses[&p];
    }

    // The targets that Nx runs first: "unit", "^unit" of the projects this one uses, "b:unit", { "target": "unit", "projects": ["b"] }
    void nx_needs(const Json& settings, const fs::path& root, const std::vector<NxProject>& all, const NxProject& p, const Json& own, const Json& usual, const std::string& asked) {
        if (nx_.alone) return;
        auto start = [&](const NxProject& in, const std::string& n) {
            if (n.find_first_of("*?{") == std::string::npos) return nx_target(settings, root, all, in, n, asked);
            const Words forms = expand_braces(n);
            auto fits = [&](const std::string& name) { return std::any_of(forms.begin(), forms.end(), [&](const auto& f) { return fits_glob(name, f); }); };
            for (const auto& [name, target] : in.targets.inside)
                if (fits(name)) nx_target(settings, root, all, in, name, asked);
            for (const auto& [name, text] : package_scripts(read_text(in.folder / "package.json")))
                if (fits(name)) nx_target(settings, root, all, in, name, asked);
        };
        auto others = [&](const std::string& n) {
            if (!nx_.ready) nx_prepare(settings, root, all);
            if (nx_.guess) {
                const auto [first, fresh] = nx_.up.emplace(n + " " + asked, &p);
                if (!fresh) return first->second == &p ? void() : start(*first->second, n);  // it had all but itself then
                for (const auto& other : all)
                    if (&other != &p) start(other, n);
                return;
            }
            // Where one has no such target, those it uses itself count.
            std::vector<const NxProject*> todo = nx_uses(p, all);
            std::set<const NxProject*> seen = {&p};
            for (size_t i = 0; i < todo.size(); ++i) {
                const NxProject& other = *todo[i];
                if (!seen.insert(&other).second) continue;
                start(other, n);
                if (!nx_has(other, n)) {
                    for (const NxProject* next : nx_uses(other, all)) todo.push_back(next);
                }
            }
        };
        auto some = [&](const Words& which, const std::string& n) {
            for (const auto& other : all)
                if (nx_chosen(other, which, root)) start(other, n);
        };
        for (const auto& [index, need] : own.null ? usual.inside : own.inside) {
            const std::string n = need.text.empty() ? need["target"].text : need.text;
            if (n.empty()) continue;
            if (n == "...") nx_needs(settings, root, all, p, usual, usual, asked);  // those of targetDefaults too
            else if (n[0] == '^') others(n.substr(1));
            else if (need.text.empty() && need["dependencies"].text == "true") others(n);
            else if (const Words named = texts(need["projects"]); need.text.empty() && !named.empty()) {
                if (named[0] == "self" || named[0] == "dependencies") named[0] == "self" ? start(p, n) : others(n);
                else some(named, n);
            } else {
                start(p, n);
                if (const size_t colon = n.find(':'); colon != std::string::npos) some({n.substr(0, colon)}, n.substr(colon + 1));
            }
        }
    }

    // ---- Jest and Vitest

    void test_config(const std::string& tool, const Words& words, fs::path dir) {
        std::vector<fs::path> files, folders, lists;
        const fs::path start = dir;
        only_projects_.clear();
        for (size_t i = 0; i < words.size(); ++i) {
            const size_t equals = words[i].find('=');
            const std::string option = words[i].substr(0, equals);
            const bool more = i + 1 < words.size();
            const std::string value = equals != std::string::npos ? words[i].substr(equals + 1) : more ? words[i + 1] : "";
            if ((option == "--config" || option == "-c") && !value.empty()) files.push_back(start / value);
            if ((option == (tool == "jest" ? "--rootDir" : "--root") || (option == "-r" && tool == "vitest")) && !value.empty()) dir = (start / value).lexically_normal();
            if (option == "--globalSetup" && tool == "jest" && !value.empty()) config_file(start / value, start, tool, 1);
            if (option == "--workspace" && tool == "vitest") lists.push_back(start / value);
            if (option == "--project" && tool == "vitest") only_projects_.push_back(value);
            if (option == "--projects" && tool == "jest") {
                if (equals != std::string::npos) folders.push_back(dir / value);
                else
                    while (i + 1 < words.size() && words[i + 1][0] != '-') folders.push_back(dir / words[++i]);
            }
        }
        vitest_.clear();
        if (files.empty()) config_in(tool == "jest" ? start : dir, tool);
        for (const auto& f : files) config_file(f, dir, tool, 0);
        for (const auto& f : lists) projects(read_text(f), folder_of(f), dir, tool, true);
        for (const auto& f : folders) is_file(f) ? config_file(f, folder_of(f), tool, 0) : config_in(f, tool);
        if (tool == "vitest") vitest_tests(words, dir);
    }

    // The configuration of Jest or Vitest in a folder
    void config_in(const fs::path& dir, const std::string& tool) {
        for (const char* end : {"js", "ts", "mjs", "cjs", "mts", "cts", "json"}) config_file(dir / (tool + ".config." + end), dir, tool, 0);
        if (tool == "vitest") {
            for (const char* end : {"js", "ts", "mjs", "cjs", "mts", "cts"}) config_file(dir / (std::string("vite.config.") + end), dir, tool, 0);
            if (!no_workspace_file(dir))
                for (const char* end : {"js", "ts", "mjs", "cjs", "mts", "cts", "json"}) config_file(dir / (std::string("vitest.workspace.") + end), dir, tool, 0);
        } else if (const std::string text = part_of("jest", read_text(dir / "package.json")); !text.empty()) {
            projects(text, dir, dir, tool);
            follow_strings(without_setup_files(text), dir, dir, tool, 0);
        }
    }

    // Vitest reads vitest.workspace.ts up to version 3.
    static bool no_workspace_file(const fs::path& dir) { return tool_version("vitest", dir) > 3; }

    // Jest gives the tests a copy of process.env, and the setup files too. TZ changes nothing there.
    static std::string without_setup_files(std::string text) {
        static const std::regex start(R"re(\bsetupFiles(?:AfterEnv)?["']?\s*:\s*)re");
        std::smatch m;
        while (std::regex_search(text, m, start)) {
            const size_t from = static_cast<size_t>(m.position()), value = from + static_cast<size_t>(m.length());
            const size_t end = text.find_first_of(value < text.size() && text[value] == '[' ? "]" : ",}\n", value);
            text.erase(from, end == std::string::npos ? end : end - from);
        }
        return text;
    }

    // JavaScript without its comments. "packages/*" in quotes is none.
    static std::string without_comments(const std::string& code) {
        std::string out;
        char quote = 0;
        for (size_t i = 0; i < code.size(); ++i) {
            const char c = code[i], next = i + 1 < code.size() ? code[i + 1] : ' ';
            if (quote) {
                if (c == '\\' && i + 1 < code.size()) out += code[i++];
                else if (c == quote || (c == '\n' && quote != '`')) quote = 0;
            } else if (c == '/' && next == '*') {
                i = std::min(code.find("*/", i + 2), code.size() - 2) + 1;
                continue;
            } else if (c == '/' && next == '/') {
                i = std::min(code.find('\n', i), code.size()) - 1;
                continue;
            } else if (c == '"' || c == '\'' || c == '`') quote = c;
            out += code[i];
        }
        return out;
    }

    // What stands behind "projects:", up to the comma or bracket that ends it
    static std::string value_at(const std::string& code, size_t from) {
        char quote = 0;
        int depth = 0;
        size_t i = from;
        for (; i < code.size(); ++i) {
            const char c = code[i];
            if (quote) {
                if (c == '\\') ++i;
                else if (c == quote) quote = 0;
            } else if (c == '"' || c == '\'' || c == '`') quote = c;
            else if (c == '(' || c == '[' || c == '{') ++depth;
            else if (c == ')' || c == ']' || c == '}') {
                if (--depth < 0) break;
            } else if (depth == 0 && (c == ',' || c == ';')) break;
            else if (depth == 0 && c == '\n') {
                // The next line goes on with ".map(...)", or this one is not finished.
                const size_t next = code.find_first_not_of(" \t\r\n", i), before = code.find_last_not_of(" \t\r\n", i);
                const bool more = next != std::string::npos && std::string(".?:&|+").find(code[next]) != std::string::npos;
                if (!more && before != std::string::npos && before >= from && std::string("=>?:&|+").find(code[before]) == std::string::npos) break;
            }
        }
        return trimmed(code.substr(from, i - from));
    }

    // Takes the texts of a plain list. False if code puts the list together.
    static bool plain_list(const std::string& value, std::vector<std::string>& globs) {
        if (value.empty() || value[0] != '[') return false;
        char quote = 0;
        int depth = 0;
        std::string word;
        size_t i = 0;
        for (; i < value.size(); ++i) {
            const char c = value[i];
            if (quote) {
                if (c == '$' && quote == '`') return false;
                if (c != quote) word += c;
                else if (quote = 0; depth == 1) globs.push_back(word);
            } else if (c == '"' || c == '\'' || c == '`') quote = c, word.clear();
            else if (c == '[' || c == '{' || c == '(') ++depth;
            else if (c == ']' || c == '}' || c == ')') {
                if (--depth == 0) break;
            } else if (depth == 1 && c != ',' && !std::isspace(static_cast<unsigned char>(c))) return false;
        }
        static const std::regex type(R"re(^\s*(?:(?:as|satisfies)\s.*)?$)re"), folder(R"re(\b(?:root|rootDir)\s*(?::\s*(?!['"\s]|__dirname\b)|[,}]))re"), spread(R"re([{,]\s*\.\.\.)re");
        const std::string rest = value.substr(std::min(i + 1, value.size()));
        return rest.size() < 1000 && std::regex_match(rest, type) && !std::regex_search(value, folder) && !std::regex_search(value, spread);
    }

    // The folders and configuration files in "projects: [...]". `whole` is for a file that is such a list itself.
    void projects(const std::string& text, const fs::path& dir, const fs::path& root, const std::string& tool, bool whole = false) {
        std::vector<std::string> globs;
        if (const Json all = whole ? parse_json(text) : Json(); !all.inside.empty() && all.inside[0].first.empty()) {  // vitest.workspace.json
            for (const auto& [none, one] : all.inside) globs.push_back(one.text);
            return project_list(globs, dir, root, tool);
        }
        static const std::regex start(R"re((?:\bprojects|\bworkspace)["']?\s*(?::|=(?![=>]))\s*|\bdefineWorkspace\(\s*|\bexport default\s+)re"), shorthand(R"re([{,]\s*(?:projects|workspace)\s*[,}])re"),
            changed(R"re(\bprojects\s*\.\s*(?:push|unshift|splice)\b)re"), name(R"re(^[A-Za-z_$][\w$]*$)re"), nothing(R"re(^(?:undefined|null|true|false|string\b.*|defineWorkspace\b.*|\{[^]*)?$)re");
        const std::string code = without_comments(text);
        bool built = std::regex_search(code, changed), any = false;
        for (std::sregex_iterator it(code.begin(), code.end(), start), end; it != end; ++it) {
            const std::string what = it->str();
            const bool list = what.rfind("export", 0) == 0;
            if (list && !whole) continue;
            std::string value = value_at(code, static_cast<size_t>(it->position() + it->length()));
            // A variable of this file that nothing changes later
            for (int round = 0; round < 3 && value.size() < 100 && std::regex_match(value, name); ++round) {
                const std::string own = std::regex_replace(value, std::regex(R"(\$)"), "\\$");
                const std::regex set("\\b(?:const|let|var)\\s+" + own + R"re((?:\s*:[^=;\n]*)?\s*=\s*)re"), later("(?:^|[^.\\w$])" + own + R"re(\s*(?:\.\s*(?:push|unshift|splice)\b|\[[^\]]*\]\s*=(?!=)))re"), again("(?:^|[^.\\w$])" + own + R"re(\s*=(?![=>]))re");
                std::smatch m;
                if (!std::regex_search(code, m, set) || std::regex_search(code, later) || std::distance(std::sregex_iterator(code.begin(), code.end(), again), std::sregex_iterator()) > 1) break;
                value = value_at(code, static_cast<size_t>(m.position() + m.length()));
            }
            if (value.size() < 2000 && std::regex_match(value, nothing)) continue;
            any = true;
            if (what[0] == 'w' && value.size() > 2 && (value[0] == '"' || value[0] == '\'') && value.find(value[0], 1) == value.size() - 1) {  // workspace: './projects.ts'
                const fs::path file = dir / value.substr(1, value.size() - 2);
                projects(read_text(file), folder_of(file), root, tool, true);
            } else if (!plain_list(value, globs)) built = true;
        }
        if (!any && std::regex_search(code, shorthand)) built = true;  // from another file
        if (built) return built_projects(code, dir, root, tool);
        project_list(globs, dir, root, tool);
    }

    bool in_repository(const fs::path& folder) const {
        std::error_code ec;
        for (fs::path at = folder; at != folder_of(at); at = folder_of(at))
            if (fs::exists(at / ".git", ec)) return true;
        return folder.lexically_relative(base_.lexically_normal()).string().rfind("..", 0) != 0;
    }

    // Code puts the list together, so every folder and file counts that could be in it.
    void built_projects(const std::string& code, const fs::path& dir, const fs::path& root, const std::string& tool) {
        // The names of files in this code and in what it imports: globalSetup: '<rootDir>/setup.js', `packages/${name}/unit.config.js`
        static const std::regex quoted(R"re((['"`])([^'"`\n]{1,300})\1)re"), inserted(R"re(\$\{[^}]*\})re"), ending(R"re(\.(?:js|ts|mjs|cjs|mts|cts|json)$)re");
        Words names;
        std::vector<fs::path> folders = {dir.lexically_normal()};
        std::vector<std::pair<std::string, fs::path>> texts = {{code, dir}};
        std::set<std::string> seen;
        for (size_t t = 0; t < texts.size() && t < 20; ++t) {
            const auto [text, folder] = texts[t];
            const std::string used = tool == "jest" ? without_setup_files(text) : text;
            for (std::sregex_iterator it(used.begin(), used.end(), quoted), end; it != end; ++it) {
                std::string one = (*it)[2].str();
                const bool path = one[0] == '.' || one[0] == '<' || one.find("${") != std::string::npos;
                one = std::regex_replace(one, inserted, "*");
                // "../packages/" + name. Without a name, "../.." has to stay in the repository, or it leads to the neighbours.
                std::error_code ec;
                if (const fs::path outside = (folder / one.substr(0, one.find('*'))).lexically_normal(); one.rfind("..", 0) == 0 && fs::is_directory(outside, ec) && folders.size() < 10 && (one.find_first_not_of("./") < one.find('*') || in_repository(outside))) folders.push_back(outside);
                const bool full = std::regex_search(one, ending);
                if (!full && !path) continue;
                const std::string base = base_name(one);
                if (base.find(".test.") != std::string::npos || base.find(".spec.") != std::string::npos) continue;  // "include"
                // "*.ts" would be every file there is.
                const std::string stem = base.substr(0, base.find_last_of('.'));
                if (stem.find_first_not_of("*. ") != std::string::npos && names.size() < 200) names.push_back(base);
                if (one[0] != '.') continue;
                for (const char* more : {"", ".js", ".ts", ".mjs", ".cjs", ".mts", ".cts", "/index.js", "/index.ts"}) {
                    const fs::path file = (folder / (one + more)).lexically_normal();
                    if (!is_file(file)) continue;
                    if (seen.insert(file.string()).second) texts.emplace_back(without_comments(read_text(file)), folder_of(file));
                    break;
                }
            }
        }

        std::string what = "projects " + tool;
        for (const auto& f : folders) what += " " + f.string();
        for (const auto& n : names) what += " " + n;
        if (walking_ || !once(what)) return;  // a list inside of a project counts for nothing
        std::vector<fs::path> chosen;
        int looked = 0;
        for (const auto& from : folders) {
            std::error_code ec;
            if (&from != &folders[0]) chosen.push_back(from);
            for (fs::recursive_directory_iterator it(from, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end && ++looked < 100000; it.increment(ec)) {
                std::error_code entry;
                const std::string name = it->path().filename().string();
                if (it->is_directory(entry)) {
                    if (it->is_symlink(entry) || name == "node_modules" || name[0] == '.' || it.depth() > 6) it.disable_recursion_pending();
                    else chosen.push_back(it->path());
                } else if (std::any_of(names.begin(), names.end(), [&](const std::string& n) {
                               if (fits_glob(name, n)) return true;
                               const std::string end = it->path().extension().string();
                               return (end == ".js" || end == ".ts" || end == ".mjs" || end == ".cjs" || end == ".mts" || end == ".cts") && fits_glob(name, n + end);
                           })) chosen.push_back(it->path());
            }
        }
        // The projects first, since <rootDir> is their own folder. Then what the code imports.
        walking_ = true;
        for (const auto& c : chosen) project(c, tool);
        for (const auto& f : seen) config_file(f, root, tool, 0);
        walking_ = false;
    }

    void project_list(const std::vector<std::string>& globs, const fs::path& dir, const fs::path& root, const std::string& tool) {
        if (globs.empty()) return;

        std::vector<std::pair<std::string, bool>> above;  // "../packages/*"
        for (std::string g : globs) {
            const bool out = !g.empty() && g[0] == '!' && g.compare(0, 2, "!(") != 0;
            if (out) g.erase(0, 1);
            fs::path from = dir;
            if (g.rfind("<rootDir>", 0) == 0) g.erase(0, 9), from = root;
            while (!g.empty() && g[0] == '/') g.erase(0, 1);
            if (g.size() > 500 || g.find('$') != std::string::npos) continue;
            // "!(business)" is taken as "*"
            for (size_t open, close; (open = g.find('(')) != std::string::npos && (close = g.find(')', open)) != std::string::npos;)
                g.replace(open > 0 ? open - 1 : 0, close - open + (open > 0 ? 2 : 1), "*");
            const std::string plain = (from / g).lexically_normal().lexically_relative(dir.lexically_normal()).string();
            if (!out && g.find_first_of("*{?") == std::string::npos) project(dir / (plain == "." ? "" : plain), tool);
            else above.emplace_back(plain, out);
        }
        if (above.empty()) return;
        size_t up = 0;
        for (const auto& [plain, out] : above)
            for (size_t n = 0; plain.compare(3 * n, 3, "../") == 0; ++n) up = std::max(up, n + 1);
        fs::path from = dir.lexically_normal();
        if (from.filename().empty()) from = folder_of(from);
        for (size_t n = 0; n < up; ++n) from = folder_of(from);
        std::vector<std::pair<std::regex, bool>> patterns;
        for (const auto& [plain, out] : above) patterns.emplace_back(folder_pattern((dir / plain).lexically_normal().lexically_relative(from).string()), out);
        std::vector<fs::path> chosen;
        std::error_code ec;
        int looked = 0;
        for (fs::recursive_directory_iterator it(from, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end && ++looked < 100000; it.increment(ec)) {
            std::error_code entry;
            const std::string name = it->path().filename().string();
            if (it->is_directory(entry) && (it->is_symlink(entry) || name == "node_modules" || name[0] == '.' || it.depth() > 6)) {
                it.disable_recursion_pending();
                continue;
            }
            const std::string path = it->path().lexically_relative(from).string();
            bool in = false;
            if (path.size() < 1000 && (it->is_directory(entry) || name.find(".config.") != std::string::npos || name.find("jest") != std::string::npos))
                for (const auto& [pattern, out] : patterns)
                    if (std::regex_match(path, pattern)) in = !out;
            if (in) chosen.push_back(it->path());
        }
        for (const auto& c : chosen) project(c, tool);
    }

    void project(const fs::path& at, const std::string& tool) {
        const bool file = is_file(at);
        const fs::path folder = file ? folder_of(at) : at;
        if (tool == "vitest" && !only_projects_.empty()) {
            std::string name, text = file ? read_text(at) : "";
            for (const char* f : {"vitest.config.js", "vitest.config.ts", "vitest.config.mjs", "vitest.config.mts", "vite.config.js", "vite.config.ts", "vite.config.mjs", "vite.config.mts"})
                if (text.empty()) text = read_text(folder / f);
            static const std::regex named(R"re(\bname\s*:\s*['"]([^'"]{1,200})['"])re");
            std::smatch m;
            if (std::regex_search(text, m, named)) name = m[1].str();
            else if (name = package_name(read_text(folder / "package.json")); name.empty()) name = folder.filename().string();
            bool in = std::all_of(only_projects_.begin(), only_projects_.end(), [](const std::string& p) { return p[0] == '!'; });
            for (const auto& p : only_projects_)
                if (!p.empty() && fits_glob(name, p[0] == '!' ? p.substr(1) : p)) in = p[0] != '!';
            if (!in) return void(once(at.lexically_normal().string()));  // so that nothing else reads it
        }
        if (file) config_file(at, folder, tool, 0);
        else config_in(folder, tool);
    }

    // The object after "jest": or "mocha": in package.json.
    static std::string part_of(const std::string& tool, const std::string& package) {
        const std::regex key("\"" + tool + "\"\\s*:\\s*\\{");
        std::smatch m;
        if (!std::regex_search(package, m, key)) return {};
        const size_t from = static_cast<size_t>(m.position() + m.length());
        size_t end = from;
        for (int open = 1; end < package.size() && open > 0; ++end) open += package[end] == '{' ? 1 : package[end] == '}' ? -1 : 0;
        return package.substr(from, end - from);
    }

    void config_file(const fs::path& file, const fs::path& root, const std::string& tool, int depth) {
        if (!is_file(file) || !once(file.lexically_normal().string())) return;
        const std::string raw = read_text(file);
        if (raw.empty()) return;
        std::string text;
        std::istringstream lines(raw);
        for (std::string line; std::getline(lines, line);)
            if (const std::string t = trimmed(line); t.rfind("//", 0) != 0 && t[0] != '*' && t.rfind("/*", 0) != 0) text += t + "\n";

        // Only if it is written without a condition: ||= and "if (!process.env.TZ)" keep what is there.
        static const std::regex assigned(R"re(process\.env(?:\.|\[['"])(TZ|LC_ALL)(?:['"]\])?\s*=(?!=))re");
        static const std::regex stubbed(R"re(stubEnv\(\s*['"](TZ|LC_ALL)['"])re"), listed(R"re((?:^|[\s{,'"])(TZ|LC_ALL)['"]?\s*:\s*(?!string\b|undefined\b|null\b)[^\s,}])re"), alone(R"re(\benv\s*:\s*\{(?:[^{}]*[\s,])?(TZ|LC_ALL)\s*[,}])re");
        static const std::regex folder(R"re(\b(root|rootDir)["']?\s*:\s*['"]([^'"\n]{1,300})['"])re");
        const bool config = depth == 0 || text.find("defineConfig") != std::string::npos || text.find("defineProject") != std::string::npos;  // and no setup file
        auto pin = [&](const std::string& name) { (name == "TZ" ? found.zone : found.language) = shown(file); };
        if (tool == "vitest" && depth == 0) vitest_.push_back({file, root, without_comments(raw)});
        else if (tool == "vitest" && config && !vitest_.empty()) vitest_.back().text += "\n" + without_comments(raw);
        std::istringstream clean(text);
        for (std::string line; std::getline(clean, line);) {
            if (line.find("TZ") == std::string::npos && line.find("LC_ALL") == std::string::npos) continue;
            std::smatch m;
            if (std::regex_search(line, m, assigned)) {
                const std::string own = "env." + m[1].str(), before = m.prefix().str(), after = m.suffix().str();  // not "(.*)", which a minified file is too long for
                if (after.find(own) == std::string::npos && before.find(own) == std::string::npos) pin(m[1].str());
            } else if (static const std::regex lone(R"re(^(TZ|LC_ALL),?$)re"); tool == "vitest" && config && std::regex_match(line, m, lone) && text.find("env") != std::string::npos) {
                pin(m[1].str());
            } else if (tool == "vitest" && (std::regex_search(line, m, stubbed) || (config && (std::regex_search(line, m, listed) || std::regex_search(line, m, alone)) && line.find("process.env") == std::string::npos))) {
                // const tz = process.env.TZ
                static const std::regex variable(R"re((?:TZ|LC_ALL)['"]?\s*:\s*([A-Za-z_]\w*)\b)re");
                std::smatch v;
                if (std::regex_search(line, v, variable) && std::regex_search(text, std::regex("\\b" + v[1].str() + "\\s*=\\s*process\\.env\\b"))) continue;
                pin(m[1].str());
            }
        }
        if (found.zone.empty()) calls_in(file);
        loader(file, "js", cwd_);
        // test: { env: parse(...) } of Vitest
        static const std::regex table(R"re(\benv\s*[:,}])re"), parsed(R"re(\bparsed\b|\bparse(?:Env)?\()re");
        if (tool == "vitest" && config && std::regex_search(text, table) && std::regex_search(text, parsed) && (text.find("otenv") != std::string::npos || text.find("parseEnv") != std::string::npos)) take_over(texts_with_env(text), file, "js", cwd_);
        if (tool != "jest" && tool != "vitest") return follow_strings(text, folder_of(file), root, tool, depth);
        // Those of a shared base count from the folder of the first file.
        const fs::path outer = top_;
        if (depth == 0) top_ = folder_of(file);
        const std::string base = file.filename().string();
        const bool whole = depth == 0 && base.rfind("vitest.workspace.", 0) == 0;
        if (whole || raw.find("projects") != std::string::npos || raw.find("workspace") != std::string::npos) projects(raw, top_, root, tool, whole);
        if (tool == "jest") text = without_setup_files(text);
        follow_strings(text, folder_of(file), root, tool, depth);
        // A project in the list can have a folder of its own.
        for (std::sregex_iterator it(text.begin(), text.end(), folder), end; it != end && depth == 0; ++it)
            if (const fs::path at = (folder_of(file) / (*it)[2].str()).lexically_normal(); at != folder_of(file).lexically_normal()) follow_strings(text, at, at, tool, depth);
        top_ = outer;
    }

    // What a file sets that is loaded before the tests, also through functions of other files
    void calls_in(const fs::path& file) {
        js_.look_at({file});
        for (const char* function : {"", "default", "setup", "mochaGlobalSetup", "beforeAll", "beforeEach"})
            if (const JsEffect e = js_.of(file, function); e.now || e.hook) return pin("TZ", e.file);
    }

    // The files that a configuration names, such as globalSetup, setupFiles of Vitest or a shared base.
    void follow_strings(const std::string& text, const fs::path& dir, const fs::path& root, const std::string& tool, int depth) {
        if (depth >= 3) return;
        static const std::regex quoted(R"re(["'`]([^"'`\n]{0,200})["'`])re");
        for (std::sregex_iterator it(text.begin(), text.end(), quoted), end; it != end; ++it) {
            std::string name = (*it)[1].str();
            fs::path from = dir;
            const bool below = name.rfind("<rootDir>/", 0) == 0;
            if (below) name.erase(0, 10), from = root;
            if (tool == "vitest" && (name.find(".test.") != std::string::npos || name.find(".spec.") != std::string::npos)) continue;  // "include"
            if (name.empty() || (!below && name.find('/') == std::string::npos) || name[0] == '/' || name.find_first_of("*?$<>| ") != std::string::npos || name.find("node_modules") != std::string::npos) continue;
            for (const char* ending : {"", ".js", ".ts", ".mjs", ".cjs", ".mts", ".cts"}) {
                const fs::path file = from / (name + ending);
                std::error_code ec;
                if (!fs::is_regular_file(file, ec)) continue;
                config_file(file, root, tool, depth + 1);
                break;
            }
        }
    }

    // ---- Mocha and Node.js

    void loaded(const std::string& name, const fs::path& dir) {
        if (name.empty() || name[0] == '-') return;
        for (const char* ending : {"", ".js", ".ts", ".mjs", ".cjs", ".mts", ".cts"})
            if (is_file(dir / (name + ending))) return config_file(dir / (name + ending), dir, "", 1);
        if (name.find('/') != std::string::npos && ends_with(name, "js") && name.find("node_modules") == std::string::npos)
            if (const auto files = not_built(fs::path(name).lexically_normal().string(), dir); files.size() == 1) config_file(files[0], dir, "", 1);
    }

    // The files that are loaded before the tests: -r setup.js, --import=./setup.mjs
    void loaded_first(const Words& words, const fs::path& dir) {
        for (size_t i = 0; i < words.size(); ++i) {
            const size_t equals = words[i].find('=');
            const std::string option = words[i].substr(0, equals);
            if (option != "-r" && option != "--require" && option != "--import" && option != "--file") continue;
            const std::string value = equals != std::string::npos ? words[i].substr(equals + 1) : i + 1 < words.size() ? words[i + 1] : "";
            for (const auto& name : split(value, ",")) loaded(name, dir);
        }
    }

    // "bun test --preload ./a.ts", also in bunfig.toml, and "deno test --preload ./a.ts"
    void preloaded(const Words& words, const fs::path& dir) {
        Words names;
        for (size_t i = 0; i < words.size(); ++i)
            for (const std::string option : {"--preload", "--require", "--import", "-r"}) {
                if (words[i] == option && i + 1 < words.size()) names.push_back(words[i + 1]);
                if (words[i].rfind(option + "=", 0) == 0) names.push_back(words[i].substr(option.size() + 1));
            }
        const std::string own = option(words, {"-c", "--config"});
        const Json all = parse_toml(read_text(dir / (ends_with(own, ".toml") ? own : "bunfig.toml")));
        for (const Json* list : {&all["test"]["preload"]})
            for (const auto& name : texts(*list)) names.push_back(name);
        for (const auto& name : names) {
            loaded(name, dir);
            static const std::regex set(R"re((?:^|\n)\s*Deno\.env\.set\(\s*["'](TZ|LC_ALL)["'])re");
            const std::string text = name.find("://") == std::string::npos ? read_text(dir / name) : "";
            if (std::smatch m; std::regex_search(text, m, set)) pin(m[1].str(), dir / name);
        }
    }

    void mocha(const Words& words, const fs::path& dir) {
        loaded_first(words, dir);
        std::string text = part_of("mocha", read_text(dir / "package.json"));
        for (const char* end : {"js", "cjs", "mjs", "yaml", "yml", "jsonc", "json"}) text += read_text(dir / (std::string(".mocharc.") + end)) + "\n";
        for (const char* end : {"js", "cjs", "mjs"}) config_file(dir / (std::string(".mocharc.") + end), dir, "", 1);
        if (const std::string config = option(words, {"--config"}); !config.empty()) {
            text += read_text(dir / config);
            if (ends_with(config, "js")) config_file(dir / config, dir, "", 1);
        }
        const Words specs = listed(text, "spec");
        for (const auto& name : split(text, " \t\r\n\"'`,:[]{}()"))
            if (std::find(specs.begin(), specs.end(), name) == specs.end()) loaded(name, dir);

        Words from = arguments_of(words, {"-r", "--require", "-R", "--reporter", "-t", "--timeout", "-g", "--grep", "-f", "--fgrep", "--config", "--package", "-u", "--ui", "-O", "--reporter-option", "--reporter-options", "-s", "--slow", "--extension",
                                          "--ignore", "--exclude", "--file", "-j", "--jobs", "--retries", "-n", "--node-option", "--watch-files", "--watch-ignore", "--spec", "--import", "--loader"});
        if (const std::string spec = option(words, {"--spec"}); !spec.empty()) from.push_back(spec);
        from.insert(from.end(), specs.begin(), specs.end());
        if (from.empty()) from = {"test"};
        const bool deep = has(words, "--recursive") || std::regex_search(text, std::regex(R"re(\brecursive["']?\s*:\s*true)re"));
        Words without;
        for (size_t i = 0; i < words.size(); ++i)
            for (const std::string name : {"--ignore", "--exclude"}) {
                if (words[i] == name && i + 1 < words.size()) without.push_back(words[i + 1]);
                if (words[i].rfind(name + "=", 0) == 0) without.push_back(words[i].substr(name.size() + 1));
            }
        for (const auto& name : listed(text, "ignore")) without.push_back(name);
        // With --parallel a process takes one file after the other.
        const bool parallel = has(words, "--parallel") || has(words, "-p") || std::regex_search(text, std::regex(R"re(\bparallel["']?\s*:\s*true)re"));
        judge(scripts_in(from, dir, deep, without), parallel ? Together::in_turn : Together::whole);
    }

    // A configuration in JavaScript that runs in the process that starts the tests
    void loaded_config(const Words& words, const fs::path& dir, const std::string& name, const std::string& file) {
        std::string own = name.empty() ? "" : option(words, {name});
        for (const auto& w : words)
            if (name.empty() && own.empty() && w.find(".conf") != std::string::npos && is_file(dir / w)) own = w;  // karma start a.conf.js
        if (!own.empty()) return config_file(dir / own, dir, "", 1);
        for (const char* end : {".js", ".ts", ".cjs", ".mjs"}) config_file(dir / (file + end), dir, "", 1);
    }

    // The configuration of Playwright runs in every process with tests, and what globalSetup sets reaches them.
    void playwright(const Words& words, const fs::path& dir) {
        std::vector<fs::path> files;
        if (const std::string own = option(words, {"-c", "--config"}); !own.empty() && is_file(dir / own)) files.push_back(dir / own);
        else
            for (const char* end : {"ts", "js", "mts", "mjs", "cts", "cjs"}) files.push_back((own.empty() ? dir : dir / own) / (std::string("playwright.config.") + end));
        // The pages have a zone of their own then. Their language is American English unless "locale" says something else.
        static const std::regex page(R"re(\b(timezoneId|locale)["']?\s*:\s*(["'`])?)re");
        bool ours = false;
        for (const auto& file : files) {
            config_file(file, folder_of(file), "playwright", 0);
            const std::string text = without_comments(read_text(file));
            for (std::sregex_iterator it(text.begin(), text.end(), page), end; it != end; ++it) {
                if ((*it)[2].matched) pin((*it)[1] == "locale" ? "LC_ALL" : "TZ", file);
                else ours |= (*it)[1] == "locale";
            }
        }
        if (!ours && found.language.empty()) found.language = "Playwright";
    }

    // ---- .NET

    static std::string without_xml_comments(const std::string& text) {
        std::string out;
        size_t from = 0;
        for (size_t at; (at = text.find("<!--", from)) != std::string::npos;) {
            out += text.substr(from, at - from);
            const size_t end = text.find("-->", at);
            if (end == std::string::npos) return out;
            from = end + 3;
        }
        return out + text.substr(from);
    }

    // <EnvironmentVariables> of a .runsettings file wins over what is there.
    void run_settings(const fs::path& file) {
        const std::string text = without_xml_comments(read_text(file));
        const size_t from = text.find("<EnvironmentVariables>"), to = text.find("</EnvironmentVariables>");
        if (from == std::string::npos || to == std::string::npos || to < from) return;
        const std::string set = text.substr(from, to - from);
        static const std::regex variable(R"re(<(TZ|LC_ALL)>\s*[^<\s])re");
        for (std::sregex_iterator it(set.begin(), set.end(), variable), end; it != end; ++it) pin((*it)[1].str(), file);
    }

    void dotnet(const Words& words, const fs::path& dir) {
        for (size_t i = 0; i < words.size(); ++i) {
            for (const std::string name : {"-s", "--settings"}) {
                if (words[i] == name && i + 1 < words.size()) return run_settings(dir / words[i + 1]);
                if (words[i].rfind(name + ":", 0) == 0 || words[i].rfind(name + "=", 0) == 0) return run_settings(dir / words[i].substr(name.size() + 1));
            }
            static const std::regex property(R"re(^[-/]+(?:p|property):RunSettingsFilePath=(.+)$)re");
            if (std::smatch m; std::regex_match(words[i], m, property)) return run_settings(dir / m[1].str());
        }
        fs::path from = dir;
        for (const auto& w : words) {
            std::error_code ec;
            if (w[0] != '-' && w != "test" && fs::is_directory(dir / w, ec)) from = (dir / w).lexically_normal();
            else if (w[0] != '-' && ends_with(w, "proj") && is_file(dir / w)) from = folder_of((dir / w).lexically_normal());
        }
        static const std::regex path(R"re(<RunSettingsFilePath[^>]*>\s*([^<]*[^<\s])\s*<)re"), folder(R"re(\$\((\w+)\)[\\/]?)re");
        auto look = [&](const fs::path& file) {
            const std::string text = read_text(file);
            for (std::sregex_iterator it(text.begin(), text.end(), path), end; it != end; ++it) {
                std::string name = (*it)[1].str();
                std::replace(name.begin(), name.end(), '\\', '/');
                const std::string bare = std::regex_replace(name, folder, "");
                for (const fs::path& at : {folder_of(file), dir, base_}) {
                    if (!is_file(at / bare)) continue;
                    run_settings(at / bare);
                    break;
                }
            }
        };
        for (const auto& file : of_kind("net", {"**/*.??proj", "**/Directory.Build.*"}, from)) look(file);
        for (fs::path at = from; at != folder_of(at) && !shown(at).empty() && shown(at)[0] != '.'; at = folder_of(at)) look(folder_of(at) / "Directory.Build.props");
    }

    // ---- Bats

    // What a file does outside of its tests, in setup, setup_file and what it loads. A test sets variables only for itself.
    void bats(const Words& words, const fs::path& dir) {
        const bool deep = has(words, "-r") || has(words, "--recursive");
        for (const auto& name : arguments_of(words, {"-c", "-f", "--filter", "--filter-tags", "--filter-status", "-F", "--formatter", "-j", "--jobs", "-o", "--output", "--report-formatter", "--setup-suite-file", "--gather-test-outputs-in", "--code-quote-style", "--line-reference-format"})) {
            std::vector<fs::path> files;
            if (is_file(dir / name)) files.push_back((dir / name).lexically_normal());
            else files = of_kind("bats", {deep ? "**/*.bats" : "*.bats"}, dir / name);
            const std::string own = option(words, {"--setup-suite-file"});
            const fs::path suite = !own.empty() ? dir / own : (is_file(dir / name) ? folder_of(dir / name) : dir / name) / "setup_suite.bash";
            if (is_file(suite)) sourced(suite, dir);
            for (const auto& file : files) {
                static const std::regex test(R"re(^\s*@test\s.*\{\s*$)re"), load(R"re((^|[\s;&{])(?:bats_)?load\s+["']?([^"'\s;]+)["']?(?=[\s;]|$))re");
                std::string code, indent;
                bool inside = false;
                std::istringstream lines(read_text(file));
                for (std::string line; std::getline(lines, line);) {
                    std::smatch m;
                    if (inside) {
                        inside = trimmed(line) != "}" || line.substr(0, line.find('}')) != indent;
                        continue;
                    }
                    if (line.size() < 4000 && line.find("@test") != std::string::npos) {
                        inside = std::regex_match(line, test);
                        indent = line.substr(0, line.find('@'));
                        continue;
                    }
                    if (line.size() < 4000 && std::regex_search(line, m, load)) {
                        const fs::path other = folder_of(file) / m[2].str();
                        line = m.prefix().str() + m[1].str() + ". '" + (is_file(other) ? other : fs::path(other.string() + ".bash")).string() + "'" + m.suffix().str();
                    }
                    code += line + "\n";
                }
                for (const auto& [variable, value] : {std::pair<std::string, std::string>{"BATS_TEST_DIRNAME", folder_of(file).string()}, {"BATS_TEST_FILENAME", file.string()}})
                    for (const std::string& way : {"${" + variable + "}", "$" + variable})
                        for (size_t at; (at = code.find(way)) != std::string::npos;) code.replace(at, way.size(), value);
                // Bats calls these itself.
                for (const char* function : {"setup_file", "setup"})
                    if (code.find(function) != std::string::npos) code += std::string(function) + "\n";
                shell_text(code, dir, shown(file));
            }
        }
    }

    // ---- the tests themselves, where they set process.env.TZ. Jest gives them a copy, so there it changes nothing.

    static bool has(const Words& words, const std::string& word) { return std::find(words.begin(), words.end(), word) != words.end(); }

    // The value of "--config a" or "--config=a"
    static std::string option(const Words& words, const std::vector<std::string>& names) {
        for (size_t i = 0; i < words.size(); ++i)
            for (const auto& name : names) {
                if (words[i] == name && i + 1 < words.size()) return words[i + 1];
                if (words[i].rfind(name + "=", 0) == 0) return words[i].substr(name.size() + 1);
            }
        return {};
    }

    // The words that are no option and no value of one
    static Words arguments_of(const Words& words, const std::set<std::string>& with_value) {
        Words out;
        for (size_t i = 0; i < words.size(); ++i) {
            if (with_value.count(words[i])) ++i;
            else if (words[i][0] != '-' && words[i].find_first_of("<>") == std::string::npos) out.push_back(words[i]);
        }
        return out;
    }

    // What a list in a configuration holds: spec: ['a', 'b'] or, in YAML, lines with "- a"
    static Words listed(const std::string& text, const std::string& key) {
        const std::regex start("(?:^|[\\s{,\"'])" + key + "[\"']?\\s*:[ \\t]*");
        Words out;
        for (std::sregex_iterator it(text.begin(), text.end(), start), end; it != end; ++it) {
            size_t from = static_cast<size_t>(it->position() + it->length());
            if (from >= text.size()) continue;
            if (text[from] == '[') {
                size_t to = from;  // the ] that is in no text, as "[sS]pec.js" has one
                for (char quote = 0; ++to < text.size() && (quote || text[to] != ']');)
                    if (quote ? text[to] == quote : text[to] == '"' || text[to] == '\'' || text[to] == '`') quote = quote ? 0 : text[to];
                const std::string inside = text.substr(from + 1, to - from - 1);
                const Words quoted = quoted_words(inside);
                const Words plain = split(inside, ", \t\r\n");
                out.insert(out.end(), quoted.empty() ? plain.begin() : quoted.begin(), quoted.empty() ? plain.end() : quoted.end());
            } else if (text[from] == '\'' || text[from] == '"' || text[from] == '`') {
                out.push_back(text.substr(from + 1, text.find(text[from], from + 1) - from - 1));
            } else if (text[from] != '\n' && text[from] != '\r') {
                out.push_back(trimmed(text.substr(from, text.find_first_of("\n,}", from) - from)));
            } else {
                std::istringstream lines(text.substr(from));
                for (std::string line; std::getline(lines, line);) {
                    line = trimmed(line);
                    if (line.empty()) continue;
                    if (line.rfind("- ", 0) != 0) break;
                    line = trimmed(line.substr(2));
                    if (line.size() > 1 && (line[0] == '"' || line[0] == '\'')) line = line.substr(1, line.find(line[0], 1) - 1);
                    out.push_back(line);
                }
            }
        }
        return out;
    }

    // Makes several plain patterns of "a/**/*.{test,spec}.?(c|m)[jt]s", with only *, **, ? and [ ] in them
    static Words plain_patterns(const std::string& glob) {
        Words todo = {glob.rfind("./", 0) == 0 ? glob.substr(2) : glob}, out;
        while (!todo.empty() && out.size() + todo.size() < 500) {
            const std::string text = todo.back();
            todo.pop_back();
            size_t open = 0;
            while (open < text.size() && !(text[open] == '{' && text.find('}', open) != std::string::npos) && !(open + 1 < text.size() && text[open + 1] == '(' && std::string("?*+@!").find(text[open]) != std::string::npos)) ++open;
            if (open >= text.size()) {
                out.push_back(text);
                continue;
            }
            const bool braces = text[open] == '{';
            const size_t from = open + (braces ? 1 : 2);
            Words parts(1);
            size_t end = from;
            for (int depth = 1; end < text.size(); ++end) {
                depth += text[end] == '{' || text[end] == '(' ? 1 : text[end] == '}' || text[end] == ')' ? -1 : 0;
                if (depth == 0) break;
                if (depth == 1 && text[end] == (braces ? ',' : '|')) parts.emplace_back();
                else parts.back() += text[end];
            }
            if (end >= text.size()) {
                out.push_back(text.substr(0, open) + "*");
                continue;
            }
            if (!braces && text[open] == '?') parts.push_back("");
            if (!braces && (text[open] == '*' || text[open] == '+' || text[open] == '!')) parts = {"*"};
            for (const auto& part : parts) todo.push_back(text.substr(0, open) + part + text.substr(end + 1));
        }
        return out;
    }

    static bool fits_path(const char* path, const char* glob) {
        for (; *glob; ++glob, ++path) {
            if (glob[0] == '*' && glob[1] == '*') {
                const char* rest = glob + 2;
                if (*rest == '/') {  // no folder or several
                    if (fits_path(path, rest + 1)) return true;
                    for (; *path; ++path)
                        if (*path == '/' && fits_path(path + 1, rest + 1)) return true;
                    return false;
                }
                for (;; ++path) {
                    if (fits_path(path, rest)) return true;
                    if (!*path) return false;
                }
            }
            if (*glob == '*') {
                for (;; ++path) {
                    if (fits_path(path, glob + 1)) return true;
                    if (!*path || *path == '/') return false;
                }
            }
            if (!*path) return false;
            const char* close = *glob == '[' ? std::strchr(glob + 1, ']') : nullptr;
            if (close) {
                const bool other = glob[1] == '!' || glob[1] == '^';
                bool in = false;
                for (const char* c = glob + 1 + other; c < close; ++c) {
                    if (c[1] == '-' && c + 2 < close) in = in || (c[0] <= *path && *path <= c[2]), c += 2;
                    else in = in || *c == *path;
                }
                if (in == other) return false;
                glob = close;
            } else if (*glob == '?' ? *path == '/' : *glob != *path) return false;
        }
        return !*path;
    }

    // The files of the project below a folder that fit one of these. Relative names count from there.
    std::vector<fs::path> fitting(const Words& globs, const fs::path& dir, const Words& without = {}) {
        walk_project();
        if (scripts_.empty())
            for (const auto& [language, file] : sources_)
                if (language == "js") scripts_.push_back(file.lexically_normal().string());
        auto patterns = [](const Words& texts) {
            Words out;
            for (const auto& t : texts)
                for (const auto& p : plain_patterns(t)) out.push_back(std::count(p.begin(), p.end(), '*') > 12 ? "**" : p);  // that would take too long
            return out;
        };
        const Words wanted = patterns(globs), unwanted = patterns(without);
        std::string front = dir.lexically_normal().string();
        if (front == ".") front.clear();
        if (!front.empty() && front.back() != '/') front += '/';
        std::vector<fs::path> out;
        for (const auto& file : scripts_) {
            if (file.rfind(front, 0) != 0) continue;
            auto fits = [&](const std::string& p) { return fits_path(file.c_str() + front.size(), p.c_str()); };
            if (std::any_of(wanted.begin(), wanted.end(), fits) && std::none_of(unwanted.begin(), unwanted.end(), fits)) out.push_back(file);
        }
        return out;
    }

    // The same for files of another kind. No braces here.
    std::vector<fs::path> of_kind(const std::string& language, Words globs, const fs::path& dir) {
        walk_project();
        for (auto& g : globs)
            if (std::count(g.begin(), g.end(), '*') > 6) g = "**";  // that would take too long
        std::vector<fs::path> out;
        const std::string whole = (dir / "").lexically_normal().string(), front = whole == "./" ? "" : whole;
        for (const auto& [own, path] : sources_) {
            const std::string file = own == language ? path.lexically_normal().string() : "";
            if (!file.empty() && file.rfind(front, 0) == 0 && std::any_of(globs.begin(), globs.end(), [&](const auto& g) { return fits_path(file.c_str() + front.size(), g.c_str()); })) out.push_back(file);
        }
        return out;
    }

    static std::string below(const fs::path& file, const fs::path& dir) {
        const std::string own = file.lexically_normal().lexically_relative(dir.lexically_normal()).string();
        return own.rfind("..", 0) == 0 ? "" : own;
    }

    // Files, folders and patterns as they stand in a command
    std::vector<fs::path> scripts_in(const Words& from, const fs::path& dir, bool deep, const Words& without = {}) {
        std::vector<fs::path> out;
        for (std::string name : from) {
            std::error_code ec;
            while (name.size() > 1 && name.back() == '/') name.pop_back();
            name = fs::path(name).lexically_normal().string();
            if (is_file(dir / name)) {
                out.push_back((dir / name).lexically_normal());
                continue;
            }
            const bool folder = fs::is_directory(dir / name, ec);
            const std::string glob = !folder ? name : (fs::path(name) / (deep ? "**/*" : "*")).lexically_normal().string();
            auto files = fitting({glob}, dir, without);
            if (files.empty() && !folder) files = not_built(glob, dir, without);
            out.insert(out.end(), files.begin(), files.end());
        }
        return out;
    }

    // "build/test/**/*.js" before the first build stands for test/**/*.ts.
    std::vector<fs::path> not_built(std::string glob, const fs::path& dir, const Words& without = {}) {
        if (ends_with(glob, "js")) glob.replace(glob.size() - 2, 2, "[jt]s");
        for (size_t slash; (slash = glob.find('/')) != std::string::npos && glob.rfind("**", 0) != 0;) {
            glob.erase(0, slash + 1);
            if (glob.find("test") == std::string::npos && glob.find("spec") == std::string::npos) break;
            if (auto files = fitting({glob, "src/" + glob}, dir, without); !files.empty()) return files;
        }
        return {};
    }

    // Whether files of tests share one process: each has its own, all are loaded before the first test, or one after the other
    enum class Together { no, whole, in_turn };

    void judge(const std::vector<fs::path>& files, Together together) {
        std::set<std::string> own, all;
        size_t full = 0;  // files where no test sees the country
        js_.look_at(files);
        for (const auto& file : files) {
            if (!all.insert(shown(file)).second) continue;
            const JsEffect e = js_.of(file);
            if (!e.now && !e.hook) {
                // afterAll(() => delete process.env.TZ) takes the country from the files behind this one.
                if (!e.back && (together == Together::in_turn ? e.gone || e.root_gone : together == Together::whole && e.gone)) return pin("TZ", file);
                continue;
            }
            const bool stays = together == Together::whole ? e.now || e.root_hook || !e.back : !e.back;
            if (together != Together::no && stays) return pin("TZ", e.file);  // It holds for the files behind this one too.
            own.insert(shown(file));
            full += e.now || !e.some;
        }
        judged_.insert(all.begin(), all.end());
        found.test_files = judged_.size();
        if (!all.empty() && full == all.size()) return pin("TZ", all.size() == 1 ? js_.of(files[0]).file : files[0]);
        for (const auto& file : own)
            if (std::find(found.own_zone.begin(), found.own_zone.end(), file) == found.own_zone.end()) found.own_zone.push_back(file);
    }

    // borp is a runner around the tests of Node.js.
    void node_test(const Words& words, const fs::path& dir, bool borp = false) {
        loaded_first(words, dir);
        Words from = arguments_of(words, {"-r", "--require", "--import", "--loader", "--experimental-loader", "-C", "--conditions", "--test-reporter", "--test-reporter-destination", "--test-name-pattern", "--test-skip-pattern", "--test-concurrency", "--test-timeout",
                                                "--test-shard", "--test-coverage-include", "--test-coverage-exclude", "--env-file", "--tsconfig", "--test-isolation", "--experimental-test-isolation", "--reporter", "-p", "--pattern", "-i", "--ignore", "--timeout"});
        const std::string isolation = option(words, {"--test-isolation", "--experimental-test-isolation"});
        static const Words usual = {"**/*.test.?(c|m)[jt]s", "**/*-test.?(c|m)[jt]s", "**/*_test.?(c|m)[jt]s", "**/test-*.?(c|m)[jt]s", "**/test.?(c|m)[jt]s", "**/test/**/*.?(c|m)[jt]s"};
        if (borp) {
            if (const std::string pattern = option(words, {"-p", "--pattern"}); from.empty() && !pattern.empty()) from = {pattern};
            if (from.empty()) from = listed(read_text(dir / ".borp.yaml") + "\n" + read_text(dir / ".borp.yml"), "files");
            if (from.empty()) from = {"**/*.test.{js,mjs,cjs,ts,mts,cts}"};
        }
        judge(from.empty() ? fitting(usual, dir) : scripts_in(from, dir, true), isolation == "none" ? Together::whole : Together::no);
    }

    // In tape, uvu and Jasmine all files share one process, tap gives each its own.
    void other_tests(const std::string& tool, const Words& words, const fs::path& dir) {
        loaded_first(words, dir);
        Words from = arguments_of(words, {"-r", "--require", "--import", "--loader", "-i", "--ignore", "--config", "--helper", "--filter", "--reporter", "--seed", "-R", "-t", "--timeout", "-j", "--jobs", "-c", "--cwd"});
        if (tool == "tap" && !from.empty() && from[0] == "run") from.erase(from.begin());
        if (tool == "uvu" && from.size() > 1) from.resize(1);  // The second one is a pattern.
        if (from.empty() && tool == "jasmine") {
            std::string text;
            for (const char* end : {"json", "js", "mjs", "cjs"}) text += read_text(dir / (std::string("spec/support/jasmine.") + end)) + "\n";
            const Words folder = listed(text, "spec_dir");
            for (const auto& glob : listed(text, "spec_files")) from.push_back((fs::path(folder.empty() ? "" : folder[0]) / glob).string());
            if (from.empty()) from = {"**/*[sS]pec.?(m|c)js"};
        }
        if (from.empty()) from = {"**/{test,tests,__tests__}/**/*.?(c|m)[jt]s?(x)", "**/*.{test,tests,spec}.?(c|m)[jt]s?(x)", "**/{test,tests}.?(c|m)[jt]s?(x)"};
        judge(scripts_in(from, dir, true), tool == "tap" ? Together::no : Together::whole);
    }

    // Since version 4, AVA runs each file in a thread, where process.env is a copy. Before, and if it is told to, in a process.
    void ava(const Words& words, const fs::path& dir) {
        std::string text = part_of("ava", read_text(dir / "package.json"));
        fs::path config = option(words, {"--config"});
        if (!config.empty()) config = dir / config;
        std::error_code ec;
        for (fs::path up = dir.lexically_normal(); config.empty() && text.empty(); up = folder_of(up)) {
            for (const char* end : {"js", "cjs", "mjs"})
                if (const fs::path file = up / (std::string("ava.config.") + end); is_file(file)) config = file;
            if (up == folder_of(up) || fs::exists(up / ".git", ec)) break;
        }
        if (is_file(config)) {
            text = without_comments(read_text(config));
            // This one runs in the process that starts the others.
            js_.look_at({config});
            for (const char* function : {"", "default"})
                if (const JsEffect e = js_.of(config, function); e.now) return pin("TZ", e.file);
            cwd_ = dir;
            loader(config, "js", dir);
        }
        bool threads = !std::regex_search(text, std::regex(R"re(\bworkerThreads["']?\s*:\s*false\b)re"));
        for (const auto& w : words) {
            if (w == "--no-worker-threads") threads = false;
            if (w.rfind("--worker-threads", 0) == 0) threads = true;  // also "=false", which AVA does not understand
        }
        const int version = tool_version("ava", dir);
        if (threads && (version == 0 || version > 3)) return;
        load_env("mocha", words, dir);

        static const std::regex variables(R"re(\benvironmentVariables["']?\s*:\s*\{([^{}]*)\})re"), zone(R"re((?:^|[\s,'"])(TZ|LC_ALL)["']?\s*(?::|,|$))re");
        for (std::sregex_iterator it(text.begin(), text.end(), variables), end; it != end; ++it) {
            const std::string inside = (*it)[1].str();
            for (std::sregex_iterator name(inside.begin(), inside.end(), zone); name != end; ++name) pin((*name)[1].str(), config.empty() ? dir / "package.json" : config);
        }
        Words arguments = listed(text, "nodeArguments");
        for (const auto& w : split(option(words, {"--node-arguments"}), " ")) arguments.push_back(w);
        loaded_first(arguments, dir);
        for (const auto& name : listed(text, "require"))
            if (const auto files = name[0] == '.' ? scripts_in({name}, dir, false) : std::vector<fs::path>(); !files.empty()) {
                js_.look_at(files);
                for (const char* function : {"", "default"})  // Since version 6 it calls that function too.
                    if (const JsEffect e = js_.of(files[0], function); e.now && (!*function || version == 0 || version > 5)) return pin("TZ", e.file);
            }

        Words globs, without;
        for (const auto& glob : listed(text, "files")) glob[0] == '!' ? without.push_back(glob.substr(1)) : globs.push_back(glob);
        const std::string end = text.find("extensions") == std::string::npos && text.find("typescript") == std::string::npos ? "?(c|m)js" : "?(c|m)[jt]s?(x)";
        if (globs.empty()) {
            for (const char* usual : {"test.", "{src,source}/test.", "**/__tests__/**/*.", "**/*.spec.", "**/*.test.", "**/test-*.", "**/test/**/*.", "**/tests/**/*."}) globs.push_back(usual + end);
            without.insert(without.end(), {"**/__tests__/**/__{helper,fixture}?(s)__/**/*", "**/test?(s)/**/{helper,fixture}?(s)/**/*"});
        }
        for (const char* never : {"**/_*", "{coverage,.nyc_output}/**"}) without.push_back(never);
        std::vector<fs::path> files, chosen;
        for (const auto& glob : globs)
            for (const auto& file : scripts_in({glob}, dir, true, without)) files.push_back(file);
        // "ava test/a.js:12" takes some tests of one file.
        const Words names = arguments_of(words, {"-m", "--match", "-T", "--timeout", "-c", "--concurrency", "--config", "--node-arguments"});
        for (const auto& name : names) {
            const std::string path = std::regex_replace(name, std::regex(R"re(:[\d,-]+$)re"), "");
            for (const auto& file : scripts_in({path}, dir, true))
                if (is_file(dir / path) || std::find(files.begin(), files.end(), file) != files.end()) chosen.push_back(file);
        }
        judge(chosen.empty() ? files : chosen, Together::no);
    }

    // "node test/all.js" without any test tool
    bool node_file(const Words& words, const fs::path& dir) {
        const Words from = arguments_of(words, {"-r", "--require", "--import", "--loader", "--experimental-loader", "-C", "--conditions", "--env-file", "--tsconfig", "-P", "--project"});
        if (from.empty() || from[0].find("node_modules") != std::string::npos || !std::regex_search(from[0], std::regex(R"re(\.[cm]?[jt]sx?$)re")) || !is_file(dir / from[0])) return false;
        loaded_first(words, dir);
        judge({dir / from[0]}, Together::no);
        return true;
    }

    // include: [...] in test: { }, and not that of coverage
    static Words test_list(const std::string& code, const std::string& key, bool& sure) {
        Words out;
        const std::regex start("\\b" + key + "[\"']?\\s*:\\s*");
        for (std::sregex_iterator it(code.begin(), code.end(), start), end; it != end; ++it) {
            size_t open = static_cast<size_t>(it->position());
            for (int depth = 1; open > 0 && depth > 0;) depth += code[--open] == '{' ? -1 : code[open] == '}' ? 1 : 0;
            const std::string before = trimmed(code.substr(open > 40 ? open - 40 : 0, open > 40 ? 40 : open));
            if (!std::regex_search(before, std::regex(R"re(\btest["']?\s*:$)re"))) continue;
            const size_t from = static_cast<size_t>(it->position() + it->length());
            std::vector<std::string> globs;
            if (!plain_list(value_at(code, from), globs)) sure = false;
            out.insert(out.end(), globs.begin(), globs.end());
        }
        return out;
    }

    void vitest_tests(const Words& words, const fs::path& dir) {
        if (vitest_.empty()) vitest_.push_back({dir, dir, ""});
        if (has(words, "bench") || has(words, "list")) return;
        const std::string asked = option(words, {"--pool"});
        const int version = tool_version("vitest", dir);
        Words names = arguments_of(words, {"--config", "-c", "--root", "-r", "--project", "--pool", "--reporter", "--outputFile", "--dir", "--environment", "-t", "--testNamePattern", "--maxWorkers", "--minWorkers", "--shard", "--testTimeout", "--hookTimeout",
                                           "--bail", "--retry", "--exclude", "--mode", "--workspace", "--logHeapUsage", "--changed"});
        if (!names.empty() && (names[0] == "run" || names[0] == "watch" || names[0] == "dev" || names[0] == "related")) names.erase(names.begin());
        if (const std::string file = option(words, {"--testFiles"}); !file.empty()) names.push_back(file);  // of @nx/vitest:test
        const auto all = vitest_;
        for (const auto& unit : all) {
            // One that only lists the others has no tests of its own.
            const bool lists = std::regex_search(unit.text, std::regex(R"re(\b(?:projects|workspace)["']?\s*:)re")) || unit.file.filename().string().rfind("vitest.workspace.", 0) == 0;
            bool sure = true;
            Words include = test_list(unit.text, "include", sure);
            if (lists && include.empty() && all.size() > 1) continue;
            const Words exclude = test_list(unit.text, "exclude", sure);
            static const std::regex pool(R"re(\bpool["']?\s*:\s*['"](\w+)['"])re"), one(R"re(\bisolate["']?\s*:\s*false\b|\bsingleFork["']?\s*:\s*true\b)re"), where(R"re(\broot["']?\s*:\s*['"]([^'"\n]{1,300})['"])re");
            std::string kind = asked;
            if (std::smatch m; kind.empty() && std::regex_search(unit.text, m, pool)) kind = m[1].str();
            // In a thread it is a copy again. Before version 2 that was the usual way.
            if (kind.empty() && version > 0 && version < 2) kind = "threads";
            if (kind == "threads" || kind == "vmThreads") continue;
            const bool shares = kind == "vmForks" || has(words, "--no-isolate") || has(words, "--isolate=false") || has(words, "--poolOptions.forks.singleFork") || std::regex_search(unit.text, one);
            if (include.empty() || !sure) {
                include.push_back("**/*.{test,spec}.?(c|m)[jt]s?(x)");
                if (!sure) include.push_back("**/{test,tests,__tests__,spec}/**/*.?(c|m)[jt]s?(x)");
            }
            // Relative names count from "dir", if there is one.
            static const std::regex folder(R"re(\bdir["']?\s*:\s*['"]([^'"\n]{1,300})['"])re");
            fs::path top = unit.root;
            if (std::smatch m; std::regex_search(unit.text, m, folder)) top = (unit.root / m[1].str()).lexically_normal();
            if (const std::string given = option(words, {"--dir"}); !given.empty()) top = (dir / given).lexically_normal();
            std::vector<fs::path> roots = {top}, files;
            for (std::sregex_iterator it(unit.text.begin(), unit.text.end(), where), end; it != end; ++it) roots.push_back((unit.root / (*it)[1].str()).lexically_normal());
            for (const auto& root : roots)
                for (const auto& file : fitting(include, root, exclude)) files.push_back(file);
            if (files.empty()) files = fitting({"**/*.{test,spec}.?(c|m)[jt]s?(x)"}, unit.root);  // only code knows where they are
            // "vitest run date" takes the files with "date" in their path.
            std::vector<fs::path> chosen;
            for (const auto& file : files)
                if (std::any_of(names.begin(), names.end(), [&](const std::string& n) { return file.string().find(n.rfind("./", 0) == 0 ? n.substr(2) : n) != std::string::npos; })) chosen.push_back(file);
            if (!names.empty() && chosen.empty() && all.size() > 1) continue;
            judge(chosen.empty() ? files : chosen, shares ? Together::in_turn : Together::no);
        }
    }

    static int tool_version(const std::string& tool, const fs::path& dir) {
        for (fs::path at = dir.lexically_normal();; at = folder_of(at)) {
            if (const std::string text = read_text(at / "node_modules" / tool / "package.json"); !text.empty()) return std::max(1, std::atoi(parse_json(text)["version"].text.c_str()));
            if (at == folder_of(at)) return 0;
        }
    }

    // ---- shell scripts

    // The text of a script, where the ways to ask for its own folder are replaced by that
    static std::string own_folder_in(const fs::path& file) {
        const std::string text = read_text(file);
        static const std::string self = R"re((?:\$0|\$\{0\}|\$BASH_SOURCE|\$\{BASH_SOURCE(?:\[0\])?\}))re";
        static const std::regex own("\\$\\(\\s*dirname\\s+(?:--\\s+)?\"?(?:" + self + "|\\$\\(\\s*(?:readlink\\s+-f|realpath)\\s+\"?" + self + "\"?\\s*\\))\"?\\s*\\)|\\$\\{(?:0|BASH_SOURCE(?:\\[0\\])?)%/\\*\\}");
        std::string named;
        size_t from = 0;
        for (std::sregex_iterator it(text.begin(), text.end(), own), end; it != end; ++it) {
            named += text.substr(from, static_cast<size_t>(it->position()) - from) + folder_of(file).string();
            from = static_cast<size_t>(it->position() + it->length());
        }
        return named + text.substr(from);
    }

    // Leaves out "> log", also with a space in it.
    static Words without_redirections(Words arguments) {
        for (size_t i = 0; i < arguments.size(); ++i)
            if (const size_t sign = arguments[i].find_first_of("<>"); sign != std::string::npos) arguments.erase(arguments.begin() + static_cast<long>(i), arguments.begin() + static_cast<long>(std::min(arguments.size(), i + 1 + (sign + 1 == arguments[i].size())))), --i;
        return arguments;
    }

    // `named` if a shell gets the file. Else its first line or its name must say that it is for one, or nothing says
    // what it is for: then the shell that starts "./go" reads it.
    bool shell_script(const fs::path& file, const fs::path& dir, Words arguments, bool named = false) {
        if (!is_file(file)) return false;
        const std::string text = read_text(file), first = text.substr(0, std::min<size_t>(text.find('\n'), 200));
        static const std::regex shell(R"(^#!.*\b(?:ba|da|k|z)?sh\b.*$)");
        if (text.empty() || text.find('\0') < 1000) return false;
        if (!named && (first.rfind("#!", 0) == 0 ? !std::regex_match(first, shell) : !ends_with(file.string(), ".sh") && (fs::status(file).permissions() & fs::perms::owner_exec) == fs::perms::none)) return false;
        if (!named && first.rfind("#!", 0) == 0) {  // #!/usr/bin/env -S TZ=UTC bash
            const Pinned here = pinned_by_command({first.substr(2)}, false);
            if (!here.zone.empty()) found.zone = shown(file);
            if (!here.language.empty()) found.language = shown(file);
        }
        arguments = without_redirections(arguments);
        const std::string name = file.lexically_normal().string();
        size_t length = 0;
        for (const auto& w : arguments) length += w.size() + 1;
        if (++script_runs_[name] > (length > 1000 ? 5 : 200)) arguments.assign(9, std::string(1, unknown_));  // one that starts itself with ever more
        if (!once(name + "\n" + dir.string() + "\n" + joined(arguments))) return true;
        const auto functions = std::exchange(functions_, {});
        handed_ = arguments;
        shell_text(own_folder_in(file), dir, shown(file));
        handed_.reset(), functions_ = functions;
        return true;
    }

    // "./in-env.sh jest", if the script has "$@" somewhere
    static bool hands_on(const fs::path& file) {
        const std::string text = read_text(file);
        return text.find("\"$@\"") != std::string::npos || text.find("$*") != std::string::npos;
    }

    // ". ./.env" changes TZ even without "export", because the TZ we set is exported.
    void sourced(const fs::path& file, const fs::path& dir) {
        if (is_file(file) && once(file.lexically_normal().string())) shell_text(read_text(file), dir, shown(file));
    }

    // Cuts off "# ..." behind a command
    static std::string without_comment(const std::string& line) {
        char quote = 0;
        for (size_t i = 0; i < line.size(); ++i) {
            if (line[i] == '\\' && quote != '\'') ++i;
            else if (quote) quote = line[i] == quote ? 0 : quote;
            else if (line[i] == '"' || line[i] == '\'' || line[i] == '`') quote = line[i];
            else if (line[i] == '#' && i > 0 && (line[i - 1] == ' ' || line[i - 1] == '\t')) return line.substr(0, i);
        }
        return line;
    }

    // The lines of a script without comments, and without the text in "cat <<END". That in "su - me <<END" is code.
    static std::string shell_code(const std::string& text) {
        std::string out, end;
        static const std::regex start(R"re((?:^|[^<])<<-?\s*["'\\]?(\w+))re"), text_only(R"re(\b(?:cat|tee|read|diff|patch|sed|awk|jq|git|mail|curl|kubectl|psql|mysql|sqlite3|python\d?|node|ruby|perl)\b[^|;&]*<<(?!.*\|\s*(?:sudo\s+)?(?:ba|da|k|z)?sh\b))re");
        each_line(text, [&](const std::string& whole, size_t) {
            if (!end.empty()) {
                if (whole == end) end.clear();
                return;
            }
            const std::string line = without_comment(whole);
            out += line + "\n";
            if (std::smatch m; line.find("<<") != std::string::npos && std::regex_search(line, m, start) && std::regex_search(line, text_only)) end = m[1].str();
        });
        return out;
    }

    static std::string program_of(const Words& words) {
        for (const auto& w : words)
            if (w.find('=') == std::string::npos && w[0] != '-' && !in_front(w) && w != "export" && w != "declare" && w != "unset") return base_name(w);
        return "";
    }
    static bool other_program(const std::string& program) {
        static const std::set<std::string> all = {"date", "git", "touch", "echo", "printf", "tar", "ls", "find", "cp", "sort", "uniq", "grep", "egrep", "fgrep", "sed", "awk", "gawk", "tr", "cut", "comm", "join", "diff", "wc", "cat", "stat"};
        return all.count(program) > 0;
    }
    static bool only_other(const std::string& text) {
        static constexpr std::array<const char*, 8> kStarts = {"subprocess", "os.system", "exec", "spawn", "popen", "import(", "test", "run"};
        const std::vector<Words> all = commands_in(with_plain_code(text));
        return !all.empty() && std::all_of(all.begin(), all.end(), [](const Words& words) {
            const std::string program = program_of(words);
            if (other_program(program) || program == "pip" || program == "pip3" || (!words.empty() && one_of_these(words.back(), {"--version", "-V"}))) return true;
            for (size_t i = 0; i + 1 < words.size(); ++i)  // python -Im build
                if (words[i].size() > 1 && words[i].size() < 5 && words[i][0] == '-' && words[i][1] != '-' && words[i].back() == 'm') return one_of_these(words[i + 1], {"build", "pip", "venv", "virtualenv", "ensurepip", "compileall", "twine"});
            if (program.empty() || program[0] != code_) return false;
            const std::string code = plain_code(program);  // python -c 'import a; print(a.b)'
            return std::none_of(kStarts.begin(), kStarts.end(), [&](const char* word) { return code.find(word) != std::string::npos; });
        });
    }

    // `where` is the file to name in the report.
    void shell_text(std::string text, const fs::path& dir, const std::string& where) {
        for (size_t at; (at = text.find("\\\n")) != std::string::npos;) text.replace(at, 2, " ");

        text = with_plain_code(text);
        const std::string code = shell_code(text);
        bool asks = false;  // inside an "if" that looks at the TZ we set
        each_line(text, [&](const std::string& whole, size_t) {
            const std::string line = without_comment(whole);
            if (line.rfind("if ", 0) == 0 && line.find("TZ") != std::string::npos) asks = true;
            if (!asks) sets_in(line, where);
            if (!asks)
                for (const Words& words : commands_in(line)) {
                    const std::string program = program_of(words);
                    std::string all;
                    for (const auto& w : words) all += w + " ";
                    // "TZ=UTC date" changes nothing for the tests.
                    const Pinned here = other_program(program) ? Pinned{} : pinned_by_command({all}, false);
                    if (!here.zone.empty()) found.zone = where;
                    if (!here.language.empty()) found.language = where;
                }
            if (line == "fi" || ends_with(line, " fi") || ends_with(line, ";fi")) asks = false;
        });
        look_for_bun(code);
        const std::string before = std::exchange(here_, where);
        command(code, dir, "");
        here_ = before;
    }

    // What a .env file says about TZ and LC_ALL
    static std::set<std::string> set_in(const fs::path& file) {
        std::set<std::string> out;
        each_line(read_text(file), [&](std::string line, size_t) {
            if (line.rfind("export ", 0) == 0) line = trimmed(line.substr(7));
            const size_t equals = line.find('=');
            if (equals == std::string::npos) return;
            const std::string name = trimmed(line.substr(0, equals)), value = trimmed(line.substr(equals + 1));
            if ((name == "TZ" || name == "LC_ALL") && !value.empty() && value.find("$" + name) == std::string::npos && value.find("${" + name) == std::string::npos) out.insert(name);
        });
        return out;
    }

    void dotenv(const fs::path& file) {
        for (const auto& name : set_in(file)) pin(name, file);
    }

    // ---- .env files that the project loads itself

    // Goes through the project once. Most have no .env file with a TZ, and then nothing else has to be read.
    void walk_project() {
        if (walked_) return;
        walked_ = true;
        static const std::set<std::string> others = {"node_modules", ".git", ".venv", "venv", ".tox", ".nox", "vendor", "target", "__pycache__", ".yarn", ".next", ".nx", ".turbo", "bower_components", "site-packages"};
        size_t seen = 0;
        std::error_code ec;
        // The folders above, up to the root of the repository
        fs::path top = fs::absolute(base_, ec).lexically_normal();
        for (int up = 0; up < 8 && !fs::exists(top / ".git", ec) && in_repository(top) && top != folder_of(top); ++up) {
            top = folder_of(top);
            for (const auto& name : names_in(top))
                if ((name.rfind(".env", 0) == 0 || ends_with(name, ".env")) && !set_in(top / name).empty()) env_files_.push_back(top / name);
        }
        for (fs::recursive_directory_iterator it(base_.empty() ? "." : base_, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end && ++seen < 300000; it.increment(ec)) {
            std::error_code entry;
            const std::string name = it->path().filename().string();
            static const std::set<std::string> makes = {"Makefile", "makefile", "GNUmakefile"}, starts = {"package.json", "tox.ini", "pytest.ini", "pyproject.toml", "setup.cfg", "conftest.py", "manage.py", "go.mod", "Cargo.toml", "composer.json", "Gemfile", "Rakefile", "justfile", "noxfile.py", "CMakeLists.txt", "meson.build"};
            if (makes.count(name)) folders_[folder_of(it->path()).lexically_normal()] = true;
            else if (starts.count(name)) folders_.try_emplace(folder_of(it->path()).lexically_normal(), false);
            if (it->is_directory(entry)) {
                if (others.count(name) || it->is_symlink(entry) || it.depth() > 12) it.disable_recursion_pending();
            } else if (name.rfind(".env", 0) == 0 || ends_with(name, ".env")) {
                if (!set_in(it->path()).empty()) env_files_.push_back(it->path());
            } else if (const size_t dot = name.rfind('.'); dot != std::string::npos) {
                static const std::map<std::string, std::string> languages = {{"js", "js"}, {"ts", "js"}, {"mjs", "js"}, {"cjs", "js"}, {"mts", "js"}, {"cts", "js"}, {"jsx", "js"}, {"tsx", "js"}, {"py", "py"}, {"rb", "rb"}, {"go", "go"}, {"rs", "rs"}, {"bats", "bats"}, {"csproj", "net"}, {"fsproj", "net"}, {"vbproj", "net"}, {"props", "net"}, {"targets", "net"}};
                if (const auto language = languages.find(name.substr(dot + 1)); language != languages.end()) sources_.emplace_back(language->second, it->path());
            }
        }
        std::sort(sources_.begin(), sources_.end());
    }

    // The tests can load a .env file in any of their files, or in one that they import. So each file counts below the folder where they start.
    void loaders(const std::string& language, const fs::path& dir) {
        if (!once("loaders " + language + " " + dir.string())) return;
        walk_project();
        if (env_files_.empty()) return;
        const bool examples = std::all_of(env_files_.begin(), env_files_.end(), is_example);
        const std::string below = dir.lexically_normal().string();
        for (const auto& [of, file] : sources_)
            if (of == language && (below == "." || below.empty() || file.lexically_normal().string().rfind(below, 0) == 0)) {
                if (examples && std::none_of(env_files_.begin(), env_files_.end(), [text = read_text(file)](const auto& e) { return text.find(e.filename().string()) != std::string::npos; })) continue;
                loader(file, language, dir);
            }
    }

    // .env.example is there to be copied. It counts only where its name stands.
    static bool is_example(const fs::path& file) {
        const std::string name = file.filename().string();
        return std::any_of(std::begin(examples_), std::end(examples_), [&](const char* e) { return name.find(e) != std::string::npos; });
    }
    static constexpr const char* examples_[] = {"example", "sample", "template", "schema", "dist"};

    static std::string without_hashes(const std::string& code) {
        std::string out;
        std::istringstream in(code);
        for (std::string line; std::getline(in, line);) out += (trimmed(line)[0] == '#' ? "" : line) + "\n";
        return out;
    }

    // Finds what puts a .env file over the variables that are there: config({ override: true }), load_dotenv(override=True), Dotenv.overload
    void loader(const fs::path& file, const std::string& language, const fs::path& dir) {
        const std::string raw = read_text(file);
        auto has = [&](const char* text) { return raw.find(text) != std::string::npos; };
        const bool calls_one = (has("verride") || has("verwrite") || has("verload")) && (language != "js" || has("otenv")), by_hand = language == "js" ? has("process.env") && (has("Object.assign") || has("process.env[")) : language == "py" && has("environ");
        if (!calls_one && !by_hand) return;
        const std::string code = language == "py" || language == "rb" ? without_hashes(raw) : without_comments(raw);
        static const std::map<std::string, std::regex> calls = {
            {"js", std::regex(R"re(\b(?:config|configDotenv|populate|load|loadEnv|dotenvLoad)\s*\()re")},
            {"py", std::regex(R"re(\b(?:load_dotenv|read_env|read_envfile|read_dotenv|load_env|autoload)\s*\()re")},
            {"rb", std::regex(R"re(\bDotenv(?:::Rails)?\.(?:load!?|overload!?|overwrite!?|overwrite\s*=))re")},
            {"go", std::regex(R"re(\bgodotenv\.Overload\s*\()re")},
            {"rs", std::regex(R"re(\b(?:dotenv_override|from_path_override|from_filename_override|from_read_override)\s*\()re")}};
        static const std::regex js(R"re(\boverride\s*:\s*(?!false\b))re"), py(R"re(\bover(?:ride|write)\s*=\s*(?!False\b))re"), rb(R"re(over(?:load|write(?!:\s*false)))re");
        const bool dotenv_here = code.find("otenv") != std::string::npos || code.find("arseEnv") != std::string::npos;
        const std::regex& call = calls.at(language);
        for (std::sregex_iterator it(code.begin(), code.end(), call), end; it != end; ++it) {
            const size_t at = static_cast<size_t>(it->position()), stop = at + static_cast<size_t>(it->length());
            std::string inside;
            if (code[stop - 1] == '(') inside = in_brackets(code, stop - 1);
            else inside = code[stop] == '(' ? in_brackets(code, stop) : code.substr(stop, code.find('\n', stop) - stop);
            const std::string whole = it->str() + inside;
            if (language == "js" ? !(dotenv_here && std::regex_search(inside, js)) : language == "py" ? !std::regex_search(inside, py) : language == "rb" && !std::regex_search(whole, rb)) continue;
            take_over(inside, file, language, dir);
        }
        // What the file parsed goes over the environment by hand.
        std::string all;
        if (language == "js" ? code.find("Object.assign") != std::string::npos || code.find("process.env[") != std::string::npos : language == "py" && code.find("environ") != std::string::npos) all = texts_with_env(code);
        if (language == "js") {
            static const std::regex assigned(R"re(\bObject\.assign\(\s*process\.env\s*,)re"), one(R"re(\bprocess\.env\[\s*[A-Za-z_]\w*\s*\]\s*=(?!=)[^\n]*)re"), ours(R"re((?:^|[\s{,'"])(TZ|LC_ALL)['"]?\s*:\s*(?!undefined\b)([^,}\n]*))re");
            for (std::sregex_iterator it(code.begin(), code.end(), assigned), end; it != end; ++it) {
                const std::string inside = in_brackets(code, code.find('(', static_cast<size_t>(it->position())));
                for (std::sregex_iterator set(inside.begin(), inside.end(), ours), none; set != none; ++set)
                    if ((*set)[2].str().find("process.env." + (*set)[1].str()) == std::string::npos) pin((*set)[1].str(), file);
                if (inside.find("process.env", it->str().size() - std::string("Object.assign(").size()) == std::string::npos && (dotenv_here || !all.empty())) take_over(all, file, language, dir);
            }
            for (std::sregex_iterator it(code.begin(), code.end(), one), end; it != end; ++it)
                if ((dotenv_here || !all.empty()) && !keeps(code, static_cast<size_t>(it->position()), it->str(), "process.env")) take_over(all, file, language, dir);
        } else if (language == "py") {
            static const std::regex updated(R"re(\benviron(?:\.update\(|\s*\|=)([^\n]*))re"), one(R"re(\benviron\[\s*[A-Za-z_]\w*\s*\]\s*=(?!=)[^\n]*)re");
            const bool values = code.find("dotenv_values") != std::string::npos || !all.empty();
            for (std::sregex_iterator it(code.begin(), code.end(), updated), end; it != end; ++it)
                if (values) take_over(all, file, language, dir);
            for (std::sregex_iterator it(code.begin(), code.end(), one), end; it != end; ++it)
                if (values && !keeps(code, static_cast<size_t>(it->position()), it->str(), "environ")) take_over(all, file, language, dir);
        }
    }

    // "if (!(k in process.env)) process.env[k] = v" and "process.env[k] = process.env[k] || v" keep what is there.
    static bool keeps(const std::string& code, size_t at, const std::string& line, const std::string& environment) {
        if (line.find(environment, environment.size() + 1) != std::string::npos) return true;
        size_t from = at;
        for (int lines = 0; lines < 12 && from > 0; ++lines) {
            const size_t before = code.rfind('\n', from - 1), start = before == std::string::npos ? 0 : before + 1;
            const std::string near = code.substr(start, from - start);
            if (near.find("if") != std::string::npos && near.find(environment) != std::string::npos) return true;
            if (before == std::string::npos) break;
            from = before;
        }
        return false;
    }

    // The texts of a file that name a .env file, as they stand there
    static std::string texts_with_env(const std::string& code) {
        std::string out;
        static const std::regex text(R"re(["'`]((?:[\w./$\{}@~-]{0,200}/)?\.env(?:\.[\w.${}-]{0,60})?)["'`])re");
        for (std::sregex_iterator it(code.begin(), code.end(), text), end; it != end; ++it)
            if ((*it)[1].str().find("process.env") == std::string::npos) out += "'" + (*it)[1].str() + "' ";
        return out;
    }

    // `inside` is what stands in the brackets. The .env file named there wins over the country.
    void take_over(const std::string& inside, const fs::path& file, const std::string& language, const fs::path& dir) {
        Words names;
        bool open = false;  // the name can only be told by running the code
        static const std::regex quoted(R"re(["'`]([^"'`\n]{0,300})["'`])re");
        for (std::sregex_iterator it(inside.begin(), inside.end(), quoted), end; it != end; ++it) {
            const std::string name = (*it)[1].str();
            if (name.find("utf") == 0 || name.find("latin") == 0 || name.empty()) continue;
            open = open || name.find_first_of("{*%") != std::string::npos;
            names.push_back(name);
        }
        const std::string word = std::regex_replace(std::regex_replace(inside, quoted, ""), std::regex(R"re(\b(?:override|overwrite|verbose|encoding|debug|quiet|interpolate|recurse|silent)\s*[:=]\s*\w*|find_dotenv\(\s*\)|usecwd=True)re"), "");
        std::set<fs::path> folders = {dir, base_};
        const fs::path root = base_.lexically_normal();
        for (fs::path at = folder_of(file).lexically_normal();; at = folder_of(at)) {
            folders.insert(at);
            if (at == root || at == folder_of(at) || at.string().size() <= root.string().size()) break;
        }
        bool there = false;
        auto look = [&](const fs::path& at) {
            if (!is_file(at)) return;
            there = true;
            dotenv(at);
        };
        if (names.empty() && word.find_first_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") == std::string::npos) {
            if (language == "js" || language == "rb") return look(dir / ".env");
            for (const auto& folder : folders) look(folder / ".env");
            return;
        }
        if (!open && !names.empty()) {
            std::string together;
            for (const auto& name : names) together += (together.empty() ? "" : "/") + name;
            for (const auto& folder : folders) {
                look(folder / together);
                for (const auto& name : names) look(folder / name);
            }
            if (there) return;
        }
        walk_project();
        for (const auto& at : env_files_) {
            const std::string own = at.filename().string();
            if (open || names.empty() ? !is_example(at) : std::any_of(names.begin(), names.end(), [&](const auto& name) { return base_name(name) == own; })) dotenv(at);
        }
    }

    // dotenv -e .env.ci -o -- jest, env-cmd -f ci.env jest, dotenv run -- pytest
    bool with_file(const std::string& tool, const Words& words, const fs::path& dir) {
        Words files, wanted;
        fs::path list;
        size_t i = 0;
        bool over = tool == "env-cmd", run = false;
        for (; i < words.size(); ++i) {
            const std::string& w = words[i];
            const size_t equals = w[0] == '-' ? w.find('=') : std::string::npos;
            const std::string option = w.substr(0, equals);
            auto value = [&]() -> std::string { return equals != std::string::npos ? w.substr(equals + 1) : i + 1 < words.size() ? words[++i] : ""; };
            if (w == "--") {
                ++i;
                break;
            }
            if (option == "-o" || option == "--override" || option == "--overload" || option == "--overwrite") over = true;
            else if (option == "--no-override") over = false, run = false;
            else if (option == "-f" || option == "--file" || option == "--env-file" || (option == "-e" && tool == "dotenv")) {
                for (const auto& f : split(value(), ",")) files.push_back(f);
            } else if (option == "-e" || option == "--environments" || option == "--env") {
                if (tool == "env-cmd") wanted = split(value(), ",");
                else value();
            } else if (option == "-r" || option == "--rc-file") list = dir / value();
            else if (option == "-c" && tool == "dotenv" && i + 1 < words.size() && words[i + 1][0] != '-') {
                const std::string name = words[++i];
                for (const std::string& f : {".env." + name + ".local", std::string(".env.local"), ".env." + name, std::string(".env")}) files.push_back(f);
            } else if (option == "-v" || option == "-q" || option == "--quote" || option == "--convention") {
                if (tool == "dotenv" && (option != "-q" || (i + 1 < words.size() && words[i + 1] != "--" && words[i + 1] != "run"))) value();
            } else if (w == "run" && !run && tool != "env-cmd" && tool != "godotenv") {
                run = true;
                // The one for Python puts its file over the variables, the one for Node.js does not.
                if (tool == "dotenv" && read_text(dir / "package.json").find("\"dotenv\"") == std::string::npos && std::find(words.begin(), words.end(), "--no-override") == words.end()) over = true;
            } else if (tool == "env-cmd" && w.find(".env") != std::string::npos && is_file(dir / w)) files.push_back(w);  // up to version 8
            else if (w[0] != '-') break;
        }
        if (over && !wanted.empty()) {
            for (const char* name : {".env-cmdrc", ".env-cmdrc.json", ".env-cmdrc.js", ".env-cmdrc.cjs", ".env-cmdrc.mjs"}) {
                if (!files.empty() || !list.empty()) break;
                if (is_file(dir / name)) list = dir / name;
            }
            if (!files.empty()) list = dir / files[0];
            const std::string text = read_text(list);
            const Json all = parse_json(text);
            for (const char* name : {"TZ", "LC_ALL"}) {
                bool sets = all.null && text.find(name) != std::string::npos;
                for (const auto& one : wanted) sets = sets || !all[one][name].text.empty();
                if (sets) pin(name, list);
            }
        } else if (over) {
            if (files.empty()) files.push_back(".env");
            for (const auto& f : files) dotenv(dir / f);
        }
        behind(words, i, dir);
        return true;
    }

    // Goes on with the command that starts at this word.
    void behind(const Words& all, size_t i, const fs::path& dir) {
        const Words words = plainly(Words(all.begin() + static_cast<long>(std::min(i, all.size())), all.end()));
        for (i = 0; i < words.size(); ++i)
            if (shell_file(words, i, dir) || start(words, i, dir) || !in_front(words[i])) return;
    }

    // ---- the tasks of pdm, poetry, poe, pixi and just

    static std::string unquoted(const std::string& s) {
        return s.size() > 1 && (s[0] == '"' || s[0] == '\'') && s.back() == s[0] ? s.substr(1, s.size() - 2) : s;
    }

    // False if the command does something else.
    Outside outside() {
        Outside outside;
        outside.variable = [&](const std::string& name) -> std::optional<std::string> {
            if (const auto is = variables_.find(name); is != variables_.end()) return is->second;
            if (name == "TZ" || name == "LC_ALL") return "$" + name;  // what we set
            const char* is = std::getenv(name.c_str());
            return is ? std::optional<std::string>(is) : std::nullopt;
        };
        outside.output = [&](const std::string& command, const std::string& folder) {
            Makefile in;
            in.dir = folder;
            return shell_output(command, in, false);
        };
        return outside;
    }
    bool tasks(Tasks (*of)(const Words&, const std::string&, const Outside&), const Words& words, const fs::path& dir) {
        const Tasks all = of(words, dir.lexically_normal().string(), outside());
        if (!all) return false;
        start_all(*all, dir);
        return true;
    }
    void start_all(const std::vector<Task>& all, const fs::path& dir) {
        const auto before = variables_;
        const std::string way = way_;
        for (const Task& task : all) {
            if (++tasks_ > 3000) break;
            static const std::regex shebang(R"(^#!.*\bpython[\d.]*\b.*$)");
            const bool python = task.text.rfind("#!", 0) == 0 && std::regex_match(task.text.substr(0, std::min<size_t>(task.text.find('\n'), 200)), shebang);
            const bool harmless = task.python.empty() && !python && only_other(task.text);
            for (const std::string name : {"TZ", "LC_ALL"}) {
                if (harmless) break;
                const auto is = task.variables.find(name);
                if (is != task.variables.end() && is->second.find("$" + name) == std::string::npos) pin(name, task.from.at(name));
                if (task.without.count(name)) pin(name, task.file);
            }
            for (const auto& [name, value] : task.variables)
                if (value != "$" + name) variables_.put(name, value);
            for (const auto& name : task.without) variables_.put(name, "");
            // The same command with other variables is another one.
            way_.clear();
            for (const auto& [name, value] : variables_) way_ += name + "=" + value + "\n";
            if (!task.arguments.empty()) handed_ = task.arguments;
            if (!task.python.empty() || python) {
                if (!python) python_file(task.python);
                python_program({task.python, python ? task.text : "", task.call, task.folder.empty() ? dir.string() : task.folder, task.modules, task.arguments}, shown(task.python.empty() ? task.file : task.python));
            }
            else if (has_unknown(task.folder)) for (const auto& folder : folders_like(task.folder, dir, false)) shell_text(task.text, folder, shown(task.file));
            else shell_text(task.text, task.folder, task.file.empty() ? "" : shown(task.file));
            handed_.reset();
            variables_ = before;
        }
        way_ = way;
    }

    // ---- pipenv

    // It puts .env over what is there. uv, just and Node.js keep it. True if a script of the Pipfile runs.
    bool pipenv(const Words& words, const fs::path& dir) {
        size_t i = 0;
        while (i < words.size() && words[i][0] == '-') ++i;
        if (i + 1 >= words.size() || words[i] != "run") return false;
        fs::path at = dir.lexically_normal();
        while (!is_file(at / "Pipfile") && at != folder_of(at)) at = folder_of(at);
        if (!is_file(at / "Pipfile")) at = dir;
        const std::string elsewhere = env_or_empty("PIPENV_DOTENV_LOCATION");
        if (env_or_empty("PIPENV_DONT_LOAD_ENV").empty()) dotenv(elsewhere.empty() ? at / ".env" : dir / elsewhere);

        const std::string text = read_text(at / "Pipfile");
        bool scripts = false;
        size_t start = 0;
        while (start < text.size()) {
            const size_t end = std::min(text.find('\n', start), text.size());
            const std::string line = trimmed(text.substr(start, end - start));
            const size_t equals = line.find('=');
            const size_t value = text.find('=', start) + 1;
            start = end + 1;
            if (line.empty() || line[0] == '#') continue;
            if (line[0] == '[') scripts = line.rfind("[scripts]", 0) == 0;
            if (!scripts || equals == std::string::npos || unquoted(trimmed(line.substr(0, equals))) != words[i + 1]) continue;
            // name = "command", or a list of them. { call = "module:function" } starts no tool.
            const size_t from = text.find_first_not_of(" \t", value);
            if (from == std::string::npos || text[from] == '{' || !once((at / "Pipfile").string() + " " + words[i + 1])) return true;
            std::string extra;
            for (size_t k = i + 2; k < words.size(); ++k) extra += " " + words[k];
            for (const auto& one : toml_strings(text, from)) command(one + extra, dir, shown(at / "Pipfile"));
            return true;
        }
        return false;
    }

    // The string at `from`, or those of the list that starts there.
    static Words toml_strings(const std::string& text, size_t from) {
        Words out;
        const bool list = text[from] == '[';
        for (size_t i = from; i < text.size(); ++i) {
            const char c = text[i];
            if (c == ']' && list) break;
            if (c == '#') i = std::min(text.find('\n', i), text.size());
            if (c != '"' && c != '\'') continue;
            const std::string quote(text.compare(i, 3, std::string(3, c)) == 0 ? 3 : 1, c);
            std::string s;
            for (i += quote.size(); i < text.size() && text.compare(i, quote.size(), quote) != 0; ++i) {
                if (c == '"' && text[i] == '\\' && i + 1 < text.size()) ++i;
                s += text[i];
            }
            i += quote.size() - 1;
            out.push_back(s);
            if (!list) break;
        }
        return out;
    }

    // ---- CTest

    void ctest(const Words& words, const fs::path& dir) {
        fs::path at = dir;
        std::string only, without, preset;
        for (const auto& w : words)
            if (w.rfind("--preset=", 0) == 0) preset = w.substr(9);
        for (size_t i = 0; i + 1 < words.size(); ++i) {
            if (words[i] == "--preset") preset = words[i + 1];
            if (words[i] == "--test-dir") at = (dir / words[i + 1]).lexically_normal();
            if (words[i] == "-R" || words[i] == "--tests-regex") only = words[i + 1];
            if (words[i] == "-E" || words[i] == "--exclude-regex") without = words[i + 1];
        }
        if (!preset.empty()) at = test_preset(preset, dir, only, without);
        auto fits = [](const std::string& name, const std::string& pattern, bool otherwise) {
            try {
                return std::regex_search(name.substr(0, 1000), std::regex(pattern));
            } catch (const std::regex_error&) {  // CMake writes some of them differently
                return otherwise;
            }
        };
        const std::function<bool(const std::string&)> chosen = [&](const std::string& name) {
            return (only.empty() || fits(name, only, true)) && (without.empty() || !fits(name, without, false));
        };
        if (is_file(at / "CTestTestfile.cmake")) return cmake_file(at / "CTestTestfile.cmake", chosen, 0);
        // The command makes the build folder itself.
        cmake_file(is_file(dir / "CMakeLists.txt") ? dir / "CMakeLists.txt" : folder_of(dir) / "CMakeLists.txt", nullptr, 0);
    }

    // CMakeLists.txt, or the CTestTestfile.cmake that CMake makes from it
    void cmake_file(const fs::path& file, const std::function<bool(const std::string&)>& chosen, int depth) {
        if (depth > 12 || !once(file.lexically_normal().string())) return;
        for (const auto& [name, args] : cmake_calls(read_text(file))) {
            if (args.empty()) continue;
            if (name == "subdirs" || name == "add_subdirectory") {
                for (const auto& folder : args) cmake_file(folder_of(file) / folder / file.filename(), chosen, depth + 1);
            } else if (name == "include") {
                cmake_file(folder_of(file) / args[0], chosen, depth + 1);
            } else if (name == "add_test") {
                // add_test(NAME x COMMAND env TZ=UTC ./x)
                bool env = false;
                for (const auto& a : args) {
                    env |= base_name(a) == "env";
                    for (const char* n : {"TZ", "LC_ALL"})
                        if (env && a.rfind(std::string(n) + "=", 0) == 0 && (!chosen || chosen(args[0]))) pin(n, file);
                }
            } else {
                const auto properties = std::find(args.begin(), args.end(), "PROPERTIES");
                if (name == "set_tests_properties" && chosen && std::none_of(args.begin(), properties, chosen)) continue;
                bool change = false, env = false;
                for (const auto& a : args) {
                    if (a == "ENVIRONMENT" || a == "ENVIRONMENT_MODIFICATION") env = true, change = a != "ENVIRONMENT";
                    if (!env) continue;
                    for (const auto& one : split(a, ";"))
                        for (const std::string n : {"TZ", "LC_ALL"})
                            if (one.rfind(n + "=", 0) == 0 && (!change || one.rfind(n + "=set:", 0) == 0 || one.rfind(n + "=unset:", 0) == 0) && one != "LC_ALL=") pin(n, file);
                }
            }
        }
    }

    // ---- the presets of CMake

    struct Preset {
        const Json* json;
        fs::path file;
    };
    using Presets = std::map<std::string, Preset>;  // "testPresets t"

    // What an "include" can use: $penv{} since version 7, and most of the others since version 9.
    std::string with_macros(const std::string& text, const fs::path& file, const fs::path& dir, int version) const {
        std::string out;
        for (size_t i = 0; i < text.size(); ++i) {
            const size_t open = text[i] == '$' && version >= 7 ? text.find('{', i) : std::string::npos;
            const size_t close = open == std::string::npos ? open : text.find('}', open);
            const std::string kind = close == std::string::npos ? "none" : text.substr(i + 1, open - i - 1);
            if (kind != "penv" && (!kind.empty() || version < 9)) {
                out += text[i];
                continue;
            }
            const std::string name = text.substr(open + 1, close - open - 1);
            utsname host{};
            if (kind == "penv") out += variable_of_command(name);
            else if (name == "sourceDir") out += dir.string();
            else if (name == "sourceParentDir") out += folder_of(dir).string();
            else if (name == "sourceDirName") out += dir.filename().string();
            else if (name == "fileDir") out += folder_of(file).string();
            else if (name == "hostSystemName" && uname(&host) == 0) out += host.sysname;
            else if (name == "dollar") out += '$';
            else if (name == "pathListSep") out += ':';
            i = close;
        }
        return out;
    }

    std::string variable_of_command(const std::string& name) const {
        if (const auto set = variables_.find(name); set != variables_.end()) return set->second;
        const char* value = std::getenv(name.c_str());
        return value ? value : "";
    }

    void read_presets(const fs::path& file, const fs::path& dir, Presets& into, int depth) {
        if (depth > 5 || !is_file(file)) return;
        auto& kept = read_json_[file.string()];
        if (!kept) kept = std::make_unique<Json>(parse_json(read_text(file)));
        const Json& root = *kept;
        const int version = std::atoi(root["version"].text.c_str());
        for (const auto& [name, value] : root["include"].inside) read_presets(folder_of(file) / with_macros(value.text, file, dir, version), dir, into, depth + 1);
        for (const char* kind : {"configurePresets", "buildPresets", "testPresets", "workflowPresets"})
            for (const auto& [name, value] : root[kind].inside) into[std::string(kind) + " " + value["name"].text] = {&value, file};
    }

    Presets presets(const fs::path& dir) {
        Presets out;
        read_presets(dir / "CMakePresets.json", dir, out, 0);
        read_presets(dir / "CMakeUserPresets.json", dir, out, 0);
        return out;
    }

    static Words texts(const Json& value) {  // "a" or ["a", "b"]
        Words out;
        if (!value.text.empty()) out.push_back(value.text);
        for (const auto& [name, one] : value.inside) out.push_back(one.text);
        return out;
    }

    // The preset and those it inherits from, in the order that CMake asks them.
    static std::vector<Preset> line_of(const Presets& all, const std::string& kind, const std::string& name, int depth = 0) {
        const auto found = all.find(kind + " " + name);
        if (found == all.end() || depth > 20) return {};
        std::vector<Preset> out = {found->second};
        for (const auto& parent : texts((*found->second.json)["inherits"])) {
            const auto more = line_of(all, kind, parent, depth + 1);
            out.insert(out.end(), more.begin(), more.end());
            if (out.size() > 200) break;
        }
        return out;
    }

    static std::string first_of(const std::vector<Preset>& line, const std::string& key) {
        for (const auto& p : line)
            if (const std::string& text = (*p.json)[key].text; !text.empty()) return text;
        return {};
    }

    // Pins what the preset sets. The environment of its configure preset comes last. If a variable is null,
    // ours stays: CTest 3.28 and 4.5 do not remove it, although the documentation says so.
    void preset_environment(const Presets& all, const std::string& kind, const std::string& name) {
        std::vector<Preset> line = line_of(all, kind, name);
        const std::string configure = first_of(line, "configurePreset");
        if (first_of(line, "inheritConfigureEnvironment") != "false")
            for (const auto& p : line_of(all, "configurePresets", configure)) line.push_back(p);
        for (const std::string variable : {"TZ", "LC_ALL"})
            for (const auto& p : line) {
                const Json& environment = (*p.json)["environment"];
                const auto set = std::find_if(environment.inside.begin(), environment.inside.end(), [&](const auto& e) { return e.first == variable; });
                if (set == environment.inside.end()) continue;
                const std::string& value = set->second.text;
                if (!set->second.null && value.find("env{" + variable + "}") == std::string::npos && !(variable == "LC_ALL" && value.empty())) pin(variable, p.file);
                break;
            }
    }

    // The build folder of a preset
    static fs::path binary_dir(const Presets& all, const std::string& kind, const std::string& name, const fs::path& dir) {
        const std::string configure = first_of(line_of(all, kind, name), "configurePreset");
        std::string at = first_of(line_of(all, "configurePresets", configure), "binaryDir");
        for (const auto& [macro, value] : {std::pair<std::string, std::string>("${sourceDir}", dir.string()), {"${presetName}", configure}, {"${sourceDirName}", dir.filename().string()}})
            for (size_t i; (i = at.find(macro)) != std::string::npos && value.find(macro) == std::string::npos;) at.replace(i, macro.size(), value);
        return (dir / at).lexically_normal();
    }

    fs::path test_preset(const std::string& name, const fs::path& dir, std::string& only, std::string& without) {
        const Presets all = presets(dir);
        preset_environment(all, "testPresets", name);
        for (const auto& p : line_of(all, "testPresets", name)) {
            const Json& filter = (*p.json)["filter"];
            if (only.empty()) only = filter["include"]["name"].text;
            if (without.empty()) without = filter["exclude"]["name"].text;
        }
        return binary_dir(all, "testPresets", name, dir);
    }

    // ---- Meson

    static bool sets(const std::string& code, const std::string& name) {
        for (size_t i = 0; (i = code.find('\'', i)) != std::string::npos;) {
            const size_t end = code.find('\'', i + 1);
            if (end == std::string::npos) break;
            const std::string word = code.substr(i + 1, end - i - 1);
            const size_t next = code.find_first_not_of(" \t\n", end + 1);
            if (word.rfind(name + "=", 0) == 0 && word.size() > name.size() + 1) return true;
            if (word == name && next != std::string::npos && (code[next] == ':' || code[next] == ',')) return true;
            i = end + 1;
        }
        return false;
    }

    void read_meson(const fs::path& folder, std::vector<std::string>& into, int depth) {
        if (depth > 12 || !once((folder / "meson.build").lexically_normal().string())) return;
        for (const auto& s : meson_statements(read_text(folder / "meson.build"))) {
            into.push_back(s);
            if (s.rfind("subdir(", 0) == 0)
                if (const Words name = quoted_words(s); !name.empty()) read_meson(folder / name[0], into, depth + 1);
        }
    }

    void meson(const Words& words, const fs::path& dir) {
        fs::path at = dir;
        Words names, suites, no_suites, excluded;
        std::string setup;
        for (size_t i = 1; i < words.size(); ++i) {
            const size_t equals = words[i].rfind("--", 0) == 0 ? words[i].find('=') : std::string::npos;
            const std::string option = words[i].substr(0, equals);
            if (option[0] != '-') {
                names.push_back(option);
                continue;
            }
            const std::set<std::string> with_value = {"-C", "--setup", "--suite", "--no-suite", "--exclude", "--wrapper", "--wrap", "-j", "--num-processes", "--maxfail", "--logbase",
                                                      "-t", "--timeout-multiplier", "--repeat", "--gdb-path", "--test-args", "--slice", "--max-lines"};
            if (!with_value.count(option)) continue;
            const std::string value = equals != std::string::npos ? words[i].substr(equals + 1) : i + 1 < words.size() ? words[++i] : "";
            if (option == "-C") at = (dir / value).lexically_normal();
            if (option == "--setup") setup = value.substr(value.find(':') + 1);
            if (option == "--suite") suites.push_back(value);
            if (option == "--no-suite") no_suites.push_back(value);
            if (option == "--exclude") excluded.push_back(value);
        }

        // Where the project is. Before "meson setup" ran, the folder of the command or the one above.
        fs::path source = parse_json(read_text(at / "meson-info/meson-info.json"))["directories"]["source"].text;
        if (source.empty() || !is_file(source / "meson.build")) source = is_file(dir / "meson.build") ? dir : folder_of(at);
        const fs::path file = source / "meson.build";
        std::vector<std::string> code;
        read_meson(source, code, 0);

        // Names that hold TZ: "e = environment({'TZ': 'UTC'})", "e.set('TZ', 'UTC')"
        std::map<std::string, std::set<std::string>> holds;
        static const std::regex assigned(R"re(^(\w+)\s*\+?=(?!=))re"), changed(R"re(^(\w+)\.(?:set|append|prepend)\s*\()re"), given(R"re(\benv\s*:\s*(\w+))re");
        auto set_by = [&](const std::string& s, const std::string& name) {
            std::smatch m;
            return sets(s, name) || (std::regex_search(s, m, given) && holds[m[1].str()].count(name));
        };
        const Json tests = parse_json(read_text(at / "meson-info/intro-tests.json"));
        for (const auto& s : code) {
            if (s.size() > 20000) continue;
            for (const std::string name : {"TZ", "LC_ALL"}) {
                std::smatch m;
                if ((std::regex_search(s, m, assigned) || std::regex_search(s, m, changed)) && sets(s, name)) holds[m[1].str()].insert(name);
                if (s.rfind("add_test_setup(", 0) == 0) {
                    static const std::regex standard(R"re(\bis_default\s*:\s*true\b)re");
                    const Words quoted = quoted_words(s);
                    if (!quoted.empty() && (setup.empty() ? std::regex_search(s, standard) : quoted[0].substr(quoted[0].find(':') + 1) == setup) && set_by(s, name)) pin(name, file);
                }
                // What Meson wrote down itself is better, see below.
                if (tests.null && s.rfind("test(", 0) == 0) {
                    const Words quoted = quoted_words(s);
                    if ((names.empty() || quoted.empty() || std::any_of(names.begin(), names.end(), [&](const auto& n) { return fits_glob(quoted[0], n.substr(n.find(':') + 1)); })) && set_by(s, name)) pin(name, file);
                }
            }
        }
        auto in_suite = [](const Json& test, const Words& wanted) {
            for (const auto& [none, suite] : test["suite"].inside)
                for (const auto& w : wanted) {
                    const size_t colon = suite.text.find(':'), cut = w.find(':');
                    const std::string project = suite.text.substr(0, colon), own = colon == std::string::npos ? "" : suite.text.substr(colon + 1);
                    if (cut == std::string::npos ? w == project || w == own : w.substr(0, cut) == project && (cut + 1 == w.size() || w.substr(cut + 1) == own)) return true;
                }
            return false;
        };
        for (const auto& [none, test] : tests.inside) {
            const std::string project = test["suite"].inside.empty() ? "" : test["suite"].inside[0].second.text;
            auto named = [&](const Words& list) {
                return std::any_of(list.begin(), list.end(), [&](const std::string& n) {
                    const size_t colon = n.find(':');
                    if (colon == std::string::npos) return fits_glob(test["name"].text, n);
                    return fits_glob(project.substr(0, project.find(':')), n.substr(0, colon)) && (colon + 1 == n.size() || fits_glob(test["name"].text, n.substr(colon + 1)));
                });
            };
            if ((!names.empty() && !named(names)) || named(excluded) || (!suites.empty() && !in_suite(test, suites)) || in_suite(test, no_suites)) continue;
            for (const std::string name : {"TZ", "LC_ALL"})
                if (!test["env"][name].text.empty()) pin(name, file);
        }
    }

    // cmake --build build --target test, ninja -C build test, cmake --workflow --preset ci
    void build_tool(const std::string& tool, const Words& words, const fs::path& dir) {
        fs::path at = dir;
        std::string preset;
        bool builds = tool == "ninja", workflow = false, test = false;
        for (size_t i = 0; i < words.size(); ++i) {
            const bool more = i + 1 < words.size();
            if (words[i].rfind("--preset=", 0) == 0) preset = words[i].substr(9);
            else if (words[i] == "--preset" && more) preset = words[++i];
            else if (words[i] == "--workflow") workflow = true;
            else if (words[i] == (tool == "ninja" ? "-C" : "--build")) {
                builds = true;
                if (more && words[i + 1][0] != '-') at = (dir / words[++i]).lexically_normal();
            } else test |= words[i] == "test" || words[i] == "--target=test";
        }
        if (!preset.empty() && workflow) {
            const Presets all = presets(dir);
            for (const auto& p : line_of(all, "workflowPresets", preset))
                for (const auto& [none, step] : (*p.json)["steps"].inside)
                    if (step["type"].text == "test") ctest({"--preset", step["name"].text}, dir);
            return;
        }
        if (!preset.empty() && builds) {
            const Presets all = presets(dir);
            for (const auto& p : line_of(all, "buildPresets", preset))
                for (const auto& target : texts((*p.json)["targets"])) test |= target == "test";
            if (test) preset_environment(all, "buildPresets", preset);
            at = binary_dir(all, "buildPresets", preset, dir);
        }
        const bool made = is_file(at / "CTestTestfile.cmake"), by_meson = is_file(at / "meson-info/meson-info.json") || is_file(at / "meson.build");
        if (tool == "ninja" && !made && !by_meson && tasks(ninja_tasks, words, dir)) return;
        if (!builds || !test) return;
        if (made) ctest({}, at);
        else if (tool == "ninja") meson({"test"}, at);
    }

    // ---- Cargo

    // [env] in .cargo/config.toml, of this folder or one above. Only "force = true" wins over what is there.
    void cargo(const fs::path& dir) {
        std::set<std::string> seen;
        auto look = [&](const fs::path& folder) {
            for (const char* f : {"config", "config.toml"}) {
                const fs::path file = folder / f;
                std::string section;
                std::map<std::string, bool> forced;
                each_line(read_text(file), [&](const std::string& line, size_t) {
                    if (line[0] == '[') {
                        section = line.substr(1, line.find(']') - 1) + ".";
                        return;
                    }
                    const size_t equals = line.find('=');
                    if (equals == std::string::npos) return;
                    std::string key = section + line.substr(0, equals), value;
                    for (const char* drop = " \t\"'"; *drop; ++drop) key.erase(std::remove(key.begin(), key.end(), *drop), key.end());
                    for (char c : line.substr(equals + 1))
                        if (c != ' ' && c != '\t') value += c;
                    for (const std::string n : {"TZ", "LC_ALL"}) {
                        if (key == "env." + n) forced[n] |= value.find("force=true") != std::string::npos;
                        if (key == "env." + n + ".force") forced[n] |= value.rfind("true", 0) == 0;
                    }
                });
                for (const auto& [name, force] : forced)
                    if (seen.insert(name).second && force) pin(name, file);
                if (is_file(file)) break;
            }
        };
        for (fs::path at = dir.lexically_normal();; at = folder_of(at)) {
            look(at / ".cargo");
            if (at == folder_of(at)) break;
        }
        const std::string home = env_or_empty("CARGO_HOME");
        look(!home.empty() ? fs::path(home) : fs::path(env_or_empty("HOME")) / ".cargo");
    }

    // ---- testthat

    void testthat(const Words& words, const fs::path& dir) {
        std::vector<fs::path> files;
        for (const fs::path& folder : {dir / "tests/testthat", dir / "testthat", dir.filename() == "testthat" ? dir : fs::path()}) {
            std::error_code ec;
            if (folder.empty()) continue;
            for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
                const std::string name = it->path().filename().string();
                if ((name.rfind("setup", 0) == 0 || name.rfind("helper", 0) == 0) && (ends_with(name, ".R") || ends_with(name, ".r"))) files.push_back(it->path());
            }
        }
        for (const auto& w : words) {
            if (ends_with(w, "testthat.R")) files.push_back(dir / w);
            if (w == "check") files.push_back(dir / "tests/testthat.R");
        }
        for (const auto& f : files) r_file(f);
    }

    // Only what stands at the edge: 'if (Sys.getenv("TZ") == "") Sys.setenv(TZ = "UTC")' keeps ours.
    void r_file(const fs::path& file) {
        const std::string text = read_text(file);
        static const std::regex zone(R"re((?:^|[\s(,"'`])TZ["'`]?\s*=\s*([^,]*))re");
        for (size_t at = 0; at < text.size(); at = text.find('\n', at), at += at != std::string::npos) {
            const size_t open = text.find_first_of("(\n", at);
            if (open == std::string::npos) break;
            if (text[open] == '\n') continue;
            std::string name = text.substr(at, open - at);
            if (const size_t package = name.rfind(':'); package != std::string::npos) name.erase(0, package + 1);
            const bool local = name == "local_envvar" || name == "local_timezone";
            if (!local && name != "Sys.setenv" && name != "Sys.unsetenv" && name != "Sys.setlocale") continue;
            const std::string args = in_brackets(text, open);
            const Words quoted = quoted_words(args);
            // Without teardown_env() a local_ function ends with the file.
            if (args.size() > 4000 || (local && args.find("teardown_env") == std::string::npos)) continue;
            std::smatch m;
            if (name == "Sys.setlocale") {
                if (quoted.size() > 1 && quoted[0] == "LC_ALL" && !quoted[1].empty()) found.language = shown(file);
            } else if (name == "local_timezone" ? args.find("getenv") == std::string::npos
                       : name == "Sys.unsetenv" ? std::find(quoted.begin(), quoted.end(), "TZ") != quoted.end()
                                                : std::regex_search(args, m, zone) && m[1].str().find("getenv") == std::string::npos) {
                found.zone = shown(file);
            }
        }
    }

    // ---- Python

    // A file that is loaded before all tests. What only one of its functions does is left out, unless
    // pytest calls that function every time.
    void python_file(const fs::path& file) {
        const std::string text = read_text(file);
        static const std::regex zone(R"re((?:environ\[\s*['"]TZ['"]\s*\]\s*=(?!=)|setenv\(\s*['"]TZ['"]\s*,)(.*))re");
        static const std::regex language(R"re(\bsetlocale\(\s*(?:locale\.)?LC_ALL\s*,\s*['"][^'"])re");
        const bool applied = text.find("tzset") != std::string::npos;  // without it, Python keeps the zone it started with
        bool automatic = false, inside = false;
        each_line(text, [&](const std::string& line, size_t indent) {
            if (indent == 0) {
                if (line[0] == '@') automatic |= line.find("fixture") != std::string::npos && line.find("autouse=True") != std::string::npos;
                else if (line.rfind("def ", 0) == 0) inside = automatic || line.rfind("def pytest_configure", 0) == 0 || line.rfind("def pytest_sessionstart", 0) == 0 || line.rfind("def before_all(", 0) == 0, automatic = false;
                else if (line[0] != ')') inside = false;
            }
            if (indent > 0 && !inside) return;
            std::smatch m;
            if (applied && std::regex_search(line, m, zone) && m[1].str().find("environ") == std::string::npos) found.zone = shown(file);
            if (std::regex_search(line, language)) found.language = shown(file);
        });
    }

    // What a program starts. `where` is the file to name if it changes TZ for tests that run inside of it.
    void python_program(const PythonStart& start, const std::string& where) {
        if (programs_.size() > 12 || ++all_programs_ > 400 || !once("python\n" + start.file + "\n" + start.code + "\n" + start.call + "\n" + start.folder + "\n" + joined(start.arguments) + "\n" + way_)) return;
        // One that starts itself with ever more arguments
        if (has_unknown(start.folder) || std::count(programs_.begin(), programs_.end(), start.file) > 2) return;
        programs_.push_back(start.file);
        const PythonRun all = python_commands(start, outside());
        if (all.zone) found.zone = where;
        if (all.language) found.language = where;
        start_all(all.tasks, start.folder);
        programs_.pop_back();
    }

    // "python run_tests.py", "python -m tools.test", "python -c '...'" and a file that starts with "#!/usr/bin/env python3"
    void python_words(const Words& words, size_t i, const Words& rest, const fs::path& dir) {
        bool python = false, module = false, code = false;
        for (size_t p = i; p-- > 0;) {
            const std::string name = base_name(words[p]);
            if (words[p] == "-m" && p + 1 == i) module = true;
            else if (words[p] == "-c" && p + 1 == i) code = true;
            else if (name.rfind("python", 0) == 0 || name == "pypy" || name == "pypy3" || (name == "run" && p > 0 && base_name(words[p - 1]) == "coverage")) {
                python = true;
                break;
            } else if (words[p][0] != '-' && !(p > 0 && (words[p - 1] == "-W" || words[p - 1] == "-X"))) break;
        }
        PythonStart start{"", "", "", dir.string(), "", without_redirections(rest)};
        if (code && words[i][0] == code_) start.code = plain_code(words[i]);
        else if (python && module) {
            std::string name = words[i];
            std::replace(name.begin(), name.end(), '.', '/');
            for (const char* end : {".py", "/__main__.py"})
                if (start.file.empty() && is_file(dir / (name + end))) start.file = (dir / (name + end)).lexically_normal().string();
            start.modules = dir.string();
        } else {
            const fs::path file = (dir / words[i]).lexically_normal();
            static const std::regex shebang(R"(^#!.*\bpython[\d.]*\b.*$)");
            if (python && is_file(file / "__main__.py")) start.file = (file / "__main__.py").string();
            else if (is_file(file) && (python || ends_with(words[i], ".py") || (words[i].find('/') != std::string::npos && [&] {
                         const std::string text = read_text(file);
                         return std::regex_match(text.substr(0, std::min<size_t>(text.find('\n'), 200)), shebang);
                     }()))) start.file = file.string();
        }
        const std::string tool = base_name(words[i]);
        if ((python && module && start.file.empty() && one_of_these(words[i], {"invoke", "doit"})) || (!python && one_of_these(tool, {"inv", "invoke", "doit"}))) {
            const std::string package = tool == "doit" ? "doit" : "invoke";
            start.code = "import " + package + "\n" + package + "._main()\n", start.modules = dir.string();
        }
        if (!start.file.empty() || !start.code.empty()) python_program(start, start.file.empty() ? "" : shown(start.file));
    }

    // ---- programs in JavaScript

    static bool runs_javascript(const std::string& tool) { return one_of_these(tool, {"node", "nodejs", "tsx", "ts-node", "ts-node-esm", "ts-node-script", "babel-node", "esno", "jiti", "swc-node", "zx"}); }

    // What a program starts. True if that is all it does for the tests, and it has none of its own.
    bool js_program(const JsStart& start) {
        if (programs_.size() > 12 || ++all_programs_ > 400 || !once("node\n" + start.file + "\n" + start.code + "\n" + start.folder + "\n" + joined(start.arguments) + "\n" + joined(start.first) + "\n" + way_)) return false;
        if (has_unknown(start.folder) || std::count(programs_.begin(), programs_.end(), start.file) > 2) return false;
        programs_.push_back(start.file);
        JsRun all = js_commands(start, outside());
        // What a single test starts with other variables says nothing about the rest.
        if (all.tests) all.tasks.erase(std::remove_if(all.tasks.begin(), all.tasks.end(), [](const Task& task) {
            static const std::set<std::string> tools = {"make", "gmake", "npm", "npx", "yarn", "pnpm", "bun", "jest", "vitest", "mocha", "ava", "tap", "tape", "jasmine", "playwright", "cypress", "pytest", "tox", "nox", "cargo", "go", "ctest", "mvn", "gradle", "sh", "bash", "turbo", "nx", "lerna", "just", "task", "mise"};
            const bool changes = task.without.count("TZ") || task.without.count("LC_ALL") || task.variables.count("TZ") || task.variables.count("LC_ALL");
            const auto commands = commands_in(task.text);
            return changes && std::none_of(commands.begin(), commands.end(), [](const Words& words) { return tools.count(program_of(words)) > 0; });
        }), all.tasks.end());
        start_all(all.tasks, start.folder);
        programs_.pop_back();
        return all.whole && !all.tests && std::any_of(all.tasks.begin(), all.tasks.end(), [](const Task& task) { return !only_other(task.text); });
    }

    // "node scripts/test.js", "node -e '...'", "zx test.mjs" and a file that starts with "#!/usr/bin/env node"
    bool js_words(const Words& words, size_t i, const Words& rest, const fs::path& dir) {
        const std::string tool = base_name(words[i]);
        if (!runs_javascript(tool)) {
            const fs::path file = (dir / words[i]).lexically_normal();
            if (words[i].find('/') == std::string::npos || words[i].find("node_modules/") != std::string::npos || (i > 0 && runs_javascript(base_name(words[i - 1]))) || !is_file(file)) return false;
            const std::string text = read_text(file);
            const std::string line = text.substr(0, std::min<size_t>(text.find('\n'), 200));
            if (line.rfind("#!", 0) != 0) return false;
            Words all;
            std::string word;
            for (const char c : line.substr(2) + " ")
                if (!std::isspace(static_cast<unsigned char>(c))) word += c;
                else if (!word.empty()) all.push_back(std::exchange(word, ""));
            while (!all.empty() && (base_name(all[0]) == "env" || all[0] == "-S")) all.erase(all.begin());
            if (all.empty() || !runs_javascript(base_name(all[0]))) return false;
            all.push_back(file.string());
            all.insert(all.end(), rest.begin(), rest.end());
            return js_words(all, 0, Words(all.begin() + 1, all.end()), dir);
        }
        const Words given = without_redirections(rest);
        JsStart start{"", "", dir.string(), {}, {}, tool == "zx"};
        static const std::set<std::string> with_value = {"-C", "--conditions", "--loader", "--experimental-loader", "--env-file", "--input-type", "--title", "--tsconfig", "-P", "--project", "-O", "--shell", "--postfix", "--ext", "--registry", "--env"};
        size_t at = given.size() > 1 && given[0] == "-" && given[1] == "-e" ? 1 : 0;  // node - <<END
        const auto value_of = [&](std::initializer_list<const char*> names, std::string& value) {
            for (const std::string name : names) {
                if (given[at] == name && at + 1 < given.size()) return value = given[++at], true;
                if (name.size() > 2 && given[at].rfind(name + "=", 0) == 0) return value = given[at].substr(name.size() + 1), true;
            }
            return false;
        };
        const auto file_of = [&](const std::string& name) { return js_module(name[0] == '/' || name[0] == '.' ? name : "./" + name, start.folder); };
        for (; at < given.size() && given[at].size() > 1 && given[at][0] == '-'; ++at) {
            std::string value;
            if (given[at] == "--test") return false;
            if (given[at] == "--") {
                ++at;
                break;
            }
            if (value_of({"-r", "--require", "--import"}, value)) {
                if (const std::string file = value[0] == '.' || value[0] == '/' ? file_of(value) : ""; !file.empty()) start.first.push_back(file);
            } else if (value_of({"-e", "--eval", "-p", "--print", "-pe"}, value)) {
                start.code = value[0] == code_ ? plain_code(value) : value;
                ++at;
                break;
            } else if (start.zx && value_of({"--cwd"}, value)) start.folder = (fs::path(start.folder) / value).lexically_normal().string();
            else if (start.zx && value_of({"--prefix"}, value)) start.prefix = value;
            else if (start.zx && value_of({"--env"}, value)) dotenv(dir / value);
            else if (with_value.count(given[at])) ++at;
        }
        if (start.code.empty()) {
            if (at < given.size() && tool == "tsx" && given[at] == "watch") ++at;
            if (at >= given.size() || given[at].find("node_modules/") != std::string::npos || has_unknown(given[at])) return false;
            start.file = (dir / given[at]).lexically_normal().string();
            if (!is_file(start.file) || std::regex_search(start.file, std::regex(R"re(\.(node|wasm|json)$)re"))) start.file = file_of(given[at]);
            ++at;
        }
        if (start.file.empty() && start.code.empty()) return false;
        start.arguments.assign(given.begin() + static_cast<long>(std::min(at, given.size())), given.end());
        return js_program(start);
    }

    void pytest(const Words& words, const fs::path& dir) {
        std::vector<fs::path> folders = {dir};
        bool named = false;
        std::string settings = django_settings_;
        for (const auto& w : words) {
            if (w.rfind("--ds=", 0) == 0) settings = w.substr(5);
            std::error_code ec;
            const fs::path p = dir / w.substr(0, w.find("::"));
            if (w[0] == '-' || !fs::exists(p, ec)) continue;
            named = true;
            for (fs::path f = p.lexically_normal(); f.string().size() > dir.string().size() && f != folder_of(f); f = folder_of(f)) folders.push_back(f);
        }
        if (!named) folders.push_back(dir / "tests"), folders.push_back(dir / "test");
        for (const auto& f : folders) python_file(f / "conftest.py"), python_file(f / "__init__.py");

        pytest_plugins(words, dir);
        plugin_files(words, folders, dir);

        // pytest-django
        static const std::regex module(R"re(DJANGO_SETTINGS_MODULE['"]?\s*[=,]\s*['"]?([\w.]+))re");
        for (const char* f : {"pytest.ini", "pyproject.toml", "tox.ini", "setup.cfg", "conftest.py", "tests/conftest.py"}) {
            const std::string text = read_text(dir / f);
            std::smatch m;
            if (settings.empty() && std::regex_search(text, m, module)) settings = m[1].str();
        }
        if (const fs::path file = python_module(settings, dir); !file.empty()) django_zone(file, dir);
    }

    // "-p name" of the command and of addopts, and pytest_plugins = ["name"] of a conftest.py
    void plugin_files(Words words, const std::vector<fs::path>& folders, const fs::path& dir) {
        Words below = {"", "src", "tests", "test"};
        for (const char* f : {"pytest.ini", ".pytest.ini", "pyproject.toml", "tox.ini", "setup.cfg"}) {
            const std::string text = read_text(dir / f);
            static const std::regex key(R"re((?:^|\n)(addopts|pythonpath)\s*=\s*)re");
            for (std::sregex_iterator it(text.begin(), text.end(), key), end; it != end; ++it) {
                size_t at = static_cast<size_t>(it->position() + it->length());
                size_t stop = at < text.size() && text[at] == '[' ? text.find(']', at) : text.find('\n', at);
                while (stop < text.size() && text[at] != '[' && stop + 1 < text.size() && (text[stop + 1] == ' ' || text[stop + 1] == '\t')) stop = text.find('\n', stop + 1);
                const Words more = split(text.substr(at, stop == std::string::npos ? stop : stop - at), " \t\r\n\"',[]");
                auto& into = (*it)[1] == "addopts" ? words : below;
                into.insert(into.end(), more.begin(), more.end());
            }
        }
        Words names;
        for (size_t i = 0; i < words.size(); ++i)
            if (words[i] == "-p" && i + 1 < words.size()) names.push_back(words[++i]);
            else if (words[i].rfind("-p", 0) == 0 && words[i].size() > 2) names.push_back(words[i].substr(2));
        for (const auto& folder : folders) {
            const std::string text = "\n" + read_text(folder / "conftest.py");
            const size_t at = text.find("\npytest_plugins");
            if (at == std::string::npos) continue;
            size_t from = text.find_first_not_of(" \t", at + 15);
            if (from == std::string::npos || text[from] != '=') continue;
            from = std::min(text.find_first_not_of(" \t", from + 1), text.size());
            const bool several = from < text.size() && (text[from] == '[' || text[from] == '(');
            for (const auto& name : quoted_words(text.substr(from, std::min(text.find_first_of(several ? "])" : "\n", from), text.size()) - from))) names.push_back(name);
        }
        for (const auto& name : names)
            for (const auto& folder : below)
                if (const fs::path file = python_module(name, dir / folder); !file.empty()) {
                    python_file(file);
                    break;
                }
    }

    // unittest and what is built on it import the packages in which they look for tests.
    void python_packages(const std::string& tool, const Words& words, const fs::path& dir) {
        std::vector<fs::path> named, all;
        for (const auto& w : words) {
            std::error_code ec;
            const std::string plain = w[0] == '-' ? w.substr(std::min(w.find('=') + 1, w.size())) : w;
            if (plain.empty() || plain[0] == '-' || plain == "discover" || (tool == "stestr" && plain == "run")) continue;
            fs::path at = dir;
            const bool path = plain.find('/') != std::string::npos || fs::is_directory(dir / plain, ec);
            for (const auto& part : split(plain, path ? "/" : ".")) named.push_back(at /= part);
            if (path && fs::is_directory(at, ec)) all.push_back(at);
        }
        if (tool == "stestr" && named.empty()) {
            static const std::regex path(R"re((?:^|\n)test_path\s*=\s*(\S+))re");
            const std::string text = read_text(dir / ".stestr.conf");
            if (std::smatch m; std::regex_search(text, m, path)) all.push_back((dir / m[1].str()).lexically_normal());
        }
        if (named.empty() && all.empty()) all.push_back(dir);
        for (const auto& folder : all) {
            named.push_back(folder);
            for (const auto& file : of_kind("py", {"*/__init__.py", "*/*/__init__.py"}, folder)) named.push_back(folder_of(file));
        }
        for (const auto& folder : named) python_file(folder / "__init__.py");
    }

    void behave(const Words& words, const fs::path& dir) {
        std::vector<fs::path> folders;
        for (const auto& w : words)
            for (fs::path at = (dir / w.substr(0, w.find(':'))).lexically_normal(); w[0] != '-' && at.string().size() > dir.string().size() && at != folder_of(at); at = folder_of(at)) folders.push_back(at);
        folders.push_back(dir / "features");
        for (const auto& folder : folders) {
            python_file(folder / "environment.py");
            for (const auto& file : of_kind("py", {"steps/*.py"}, folder)) python_file(file);
        }
    }

    // pytest-env and pytest-dotenv
    void pytest_plugins(const Words& words, const fs::path& dir) {
        for (size_t i = 0; i < words.size(); ++i)
            if (words[i].rfind("--envfile", 0) == 0) dotenv(dir / (words[i].size() > 10 ? words[i].substr(10) : i + 1 < words.size() ? words[i + 1] : ""));
        // "TZ=UTC", "R:TZ=UTC", and "D:TZ=UTC", which keeps ours
        auto set = [&](std::string line, const fs::path& file) {
            bool keeps = false;
            for (; line.size() > 2 && line[1] == ':'; line = trimmed(line.substr(2))) keeps |= line[0] == 'D' || line[0] == 'd';
            const size_t equals = line.find('=');
            const std::string name = trimmed(line.substr(0, equals));
            if (!keeps && (name == "TZ" || name == "LC_ALL") && line.find("{" + name + "}") == std::string::npos) pin(name, file);
        };
        auto files = [&](const Words& names) {
            for (const auto& name : names.empty() ? Words{".env"} : names) dotenv(dir / name);
        };
        for (const char* name : {"pytest.ini", ".pytest.ini", "tox.ini", "setup.cfg"}) {
            const fs::path file = dir / name;
            std::string section, key;
            std::map<std::string, Words> values;
            each_line(read_text(file), [&](const std::string& line, size_t indent) {
                if (line[0] == '[') section = line, key.clear();
                else if (section != "[pytest]" && section != "[tool:pytest]") return;
                else if (indent == 0) {
                    const size_t equals = line.find('=');
                    key = trimmed(line.substr(0, equals));
                    if (equals != std::string::npos && !trimmed(line.substr(equals + 1)).empty()) values[key].push_back(trimmed(line.substr(equals + 1)));
                } else if (!key.empty()) values[key].push_back(line);
            });
            for (const auto& line : values["env"]) set(line, file);
            if (const Words& over = values["env_override_existing_values"]; !over.empty() && over[0] != "0" && over[0] != "false") files(values["env_files"]);
        }
        for (const char* name : {"pyproject.toml", "pytest.toml", ".pytest.toml"}) {
            const fs::path file = dir / name;
            const std::string text = read_text(file);
            if (text.find("env") == std::string::npos) continue;
            const Json all = parse_toml(text);
            const bool project = std::string(name) == "pyproject.toml";
            const Json& tables = project ? all["tool"]["pytest_env"] : all["pytest_env"];
            for (const char* ours : {"TZ", "LC_ALL"}) {
                const Json& one = tables[ours];
                const std::string& value = one["value"].text.empty() ? one.text : one["value"].text;
                if (!one.null && one["skip_if_set"].text != "true" && value.find("{" + std::string(ours) + "}") == std::string::npos) pin(ours, file);
            }
            for (const Json* options : {project ? &all["tool"]["pytest"]["ini_options"] : &all["pytest"], &all["tool"]["pytest"]}) {
                for (const auto& [key, line] : (*options)["env"].inside) set(line.text, file);
                if (const Json& over = (*options)["env_override_existing_values"]; !over.null && over.text != "0" && over.text != "false") {
                    Words names;
                    for (const auto& [key, one] : (*options)["env_files"].inside) names.push_back(one.text);
                    files(names);
                }
            }
        }
    }

    // A variable of the shell that runs, or one from outside
    std::string variable(const std::string& name) const {
        const auto is = variables_.find(name);
        return is != variables_.end() ? is->second : env_or_empty(name.c_str());
    }

    // Puts in what {name} and {name:rest} stand for, as tox and Hatch write it. `is` gets both and gives nothing for what it does not know.
    static std::string filled_braces(const std::string& text, const std::function<std::optional<std::string>(const std::string&, const std::string&)>& is, int depth = 0) {
        std::string out;
        for (size_t i = 0; i < text.size() && out.size() < 100000; ++i) {
            const size_t close = text[i] == '{' && depth < 10 ? end_of_bracket(text, i) : std::string::npos;
            if (close == std::string::npos) {
                out += text[i];
                continue;
            }
            const std::string inside = text.substr(i + 1, close - i - 1);
            const size_t colon = inside.find(':');
            const auto now = is(inside.substr(0, colon), colon == std::string::npos ? "" : filled_braces(inside.substr(colon + 1), is, depth + 1));
            out += now ? *now : text.substr(i, close + 1 - i);
            i = close;
        }
        return out;
    }

    // ---- Hatch

    // hatch run test:unit -k a, hatch env run -e test unit, hatch test. False if it does something else.
    bool hatch(const Words& words, fs::path dir) {
        while (!is_file(dir / "pyproject.toml") && !is_file(dir / "hatch.toml") && dir != folder_of(dir)) dir = folder_of(dir);
        std::string env = variable("HATCH_ENV"), what;
        size_t i = 0;
        auto options = [&] {
            for (; i < words.size() && words[i][0] == '-' && words[i] != "--"; ++i) {
                if ((words[i] == "-e" || words[i] == "--env") && i + 1 < words.size()) env = words[++i];
                else if (one_of_these(words[i], {"-p", "--project", "--data-dir", "--cache-dir", "--config", "-i", "--include", "-x", "--exclude", "-py", "--python", "--retries", "--retry-delay", "-f", "--filter"})) ++i;
            }
        };
        options();
        if (i < words.size() && words[i] == "env") ++i;
        if (i >= words.size() || (words[i] != "run" && words[i] != "test")) return false;
        const bool test = words[i++] == "test";
        options();
        if (i < words.size() && words[i] == "--") ++i;
        while (!test && i < words.size() && words[i].size() > 1 && (words[i][0] == '+' || (words[i][0] == '-' && words[i].find('=') != std::string::npos))) ++i;
        Words asked(words.begin() + static_cast<long>(std::min(i, words.size())), words.end());
        if (const auto sign = std::find(asked.begin(), asked.end(), "--"); sign != asked.end()) asked.erase(sign);

        const Json project = parse_toml(read_text(dir / "pyproject.toml")), own = parse_toml(read_text(dir / "hatch.toml"));
        const Json all = own.inside.empty() ? project["tool"]["hatch"] : merged(project["tool"]["hatch"], own);
        const fs::path file = own.inside.empty() ? dir / "pyproject.toml" : dir / "hatch.toml";
        if (test) env = "hatch-test", asked.insert(asked.begin(), "run");
        else if (const size_t colon = asked.empty() ? std::string::npos : asked[0].find(':'); colon != std::string::npos && !asked[0].substr(0, colon).empty()) env = asked[0].substr(0, colon), asked[0].erase(0, colon + 1);
        if (env.empty()) env = "default";
        if (all["envs"][env].null) env = env.substr(0, env.find('.'));  // test.py3.12 is one of a matrix
        // An environment has what the one it is based on has.
        std::vector<const Json*> from;
        for (std::string name = env; from.size() < 10;) {
            const Json& one = all["envs"][name];
            from.push_back(&one);
            const std::string base = !one["template"].text.empty() ? one["template"].text : name == "default" || test || one["detached"].text == "true" ? name : "default";
            if (base == name) break;
            name = base;
        }
        auto scripts = [&](const std::string& name) {
            for (const Json* one : from)
                for (const char* kind : {"scripts", "extra-scripts"})
                    if (const Json& is = (*one)[kind][name]; !is.null) return is.text.empty() ? texts(is) : Words{is.text};
            const Json& is = all["scripts"][name];
            if (is.null && test && name == "run") return Words{"pytest{env:HATCH_TEST_ARGS:} {args}"};
            return is.text.empty() ? texts(is) : Words{is.text};
        };
        // One script can name another one, with more behind it.
        std::function<Words(const std::string&, int)> flat = [&](const std::string& line, int depth) {
            std::string text = trimmed(line);
            if (text.rfind("- ", 0) == 0) text = trimmed(text.substr(2));
            const size_t space = std::min(text.find(' '), text.size());
            const Words inside = depth < 10 ? scripts(text.substr(0, space)) : Words();
            if (inside.empty()) return Words{text};
            Words out;
            for (const auto& c : inside)
                for (const auto& one : flat(c, depth + 1))
                    if (out.size() < 500) out.push_back(depth < 0 ? one : one + text.substr(space));
            return out;
        };
        if (asked.empty()) return true;
        std::string behind = joined(Words(asked.begin() + 1, asked.end()));
        if (test && behind.empty()) {
            for (const Json* one : from)
                if (behind.empty()) behind = joined(texts((*one)["default-args"]));
            if (behind.empty()) behind = "tests";
        }
        const auto before = variables_;
        const auto fill = [&](const std::string& text, const std::string& arguments) {
            return filled_braces(text, [&](const std::string& name, const std::string& rest) -> std::optional<std::string> {
                if (name == "args") return arguments.empty() ? rest : arguments;
                if (name == "root") return dir.string();
                if (name == "/") return "/";
                if (name == "env_name") return env;
                const size_t colon = rest.find(':');
                if (name == "matrix") return colon == std::string::npos ? std::string(1, unknown_) : rest.substr(colon + 1);
                if (name != "env") return std::nullopt;
                const std::string is = variable(rest.substr(0, colon));
                return is.empty() && colon != std::string::npos ? rest.substr(colon + 1) : is;
            });
        };
        for (size_t n = from.size(); n-- > 0;) {
            for (const auto& [name, value] : (*from[n])["env-vars"].inside) {
                if ((name == "TZ" || name == "LC_ALL") && value.text.find("{env:" + name) == std::string::npos) pin(name, file);
                variables_.put(name, fill(value.text, ""));
            }
            // [envs.test.overrides] matrix.zone.env-vars = "TZ=UTC"
            std::function<void(const Json&, bool)> look = [&](const Json& value, bool in) {
                for (const std::string name : {"TZ", "LC_ALL"})
                    if (in && value.text.rfind(name + "=", 0) == 0) pin(name, file);
                for (const auto& [name, one] : value.inside) look(one, in || name == "env-vars" || name == "set-env-vars");
            };
            look((*from[n])["overrides"], false);
        }
        const bool script = !scripts(asked[0]).empty();
        for (const auto& line : script ? flat(asked[0], -1) : Words{joined(asked)}) command(fill(line, script ? behind : ""), dir, shown(file));
        variables_ = before;
        return true;
    }

    // ---- nox

    void nox(const Words& words, const fs::path& dir) {
        fs::path file = dir / "noxfile.py";
        Words chosen, tags;
        bool named = false, listing = false, tagging = false;
        for (size_t i = 0; i < words.size() && words[i] != "--"; ++i) {
            const std::string& w = words[i];
            if (w[0] == '-') listing = w == "-s" || w == "-e" || w == "--session" || w == "--sessions", tagging = w == "-t" || w == "--tag" || w == "--tags" || w == "-k" || w == "--keywords";
            else if (listing) chosen.push_back(w), named = true;
            else if (tagging) tags.push_back(w), named = true;
            if ((w == "-f" || w == "--noxfile") && i + 1 < words.size()) file = dir / words[i + 1];
        }
        const std::string text = read_text(file);
        if (const std::string asked = variable("NOXSESSION"); !named && !asked.empty()) chosen = split(asked, ","), named = true;
        if (!named)
            if (const size_t at = text.find("nox.options.sessions"); at != std::string::npos) chosen = quoted_words(text, at, text.find_first_of("])", at));
        auto starts = [&](const std::string& session) {
            for (const auto& c : chosen)
                if (c == session || c.rfind(session + "-", 0) == 0 || c.rfind(session + "(", 0) == 0) return true;  // tests-3.12
            return chosen.empty();
        };
        Words functions;
        for (const auto& c : nox_commands(text, folder_of(file).string(), behind_sign(words), [&](const std::string& name, const std::string& decorators) {
                 if (!tags.empty()) return std::any_of(tags.begin(), tags.end(), [&](const std::string& t) { return name.find(t) != std::string::npos || decorators.find(t) != std::string::npos || t.find(' ') != std::string::npos; });
                 const bool is = starts(name) && (decorators.find("default=False") == std::string::npos || !chosen.empty());
                 if (is) functions.push_back(name);
                 return is;
             })) {
            std::string whole;
            for (const auto& w : c.words) whole += w + " ";
            if (!has_unknown(c.folder)) command(whole, (folder_of(file) / c.folder).lexically_normal(), shown(file));
        }
        // What a session starts without nox
        if (text.find("subprocess") != std::string::npos || text.find("os.system") != std::string::npos)
            for (const auto& name : functions) python_program({file.string(), "", name + "(_)", folder_of(file).string(), "", {}}, shown(file));

        static const std::regex set(R"re((?:['"](TZ|LC_ALL)['"]\s*(:|\]\s*=(?!=))|[(,]\s*(TZ|LC_ALL)\s*(=)(?!=))\s*([^,]*))re");
        static const std::regex own_name(R"re(\bname\s*=\s*['"]([^'"]+)['"])re");
        bool session = false, function = false, runs = true, by_default = true;
        std::string name;
        std::istringstream lines(text);
        for (std::string line; std::getline(lines, line);) {
            const std::string t = trimmed(line);
            if (t.empty() || t[0] == '#' || t.size() > 4000) continue;
            std::smatch m;
            if (line[0] != ' ' && line[0] != '\t') {
                if (t[0] == '@') {
                    session |= t.find("session") != std::string::npos;
                    if (t.find("default=False") != std::string::npos) by_default = false;
                    if (std::regex_search(t, m, own_name)) name = m[1].str();
                    continue;
                }
                function = t.rfind("def ", 0) == 0;
                if (function) {
                    if (name.empty()) name = trimmed(t.substr(4, t.find('(') - 4));
                    runs = !session || !tags.empty() || (starts(name) && (by_default || !chosen.empty()));
                }
                if (t[0] != ')') session = false, by_default = true, name.clear();
            }
            if (function && !runs) continue;
            if (std::regex_search(line, m, set)) {
                const bool assigned = m[2].str() != ":" && !m[2].str().empty(), below = line[0] == ' ' || line[0] == '\t';
                const std::string value = m[5].str();
                // "if not os.environ.get('TZ'):" stands in front of an assignment that is further in.
                if (value.find("environ") == std::string::npos && value.find("getenv") == std::string::npos && (function || !assigned || !below)) pin(m[1].str() + m[3].str(), file);
            }
        }
    }

    static fs::path python_module(std::string name, const fs::path& dir) {
        if (name.empty()) return {};
        std::replace(name.begin(), name.end(), '.', '/');
        for (const char* below : {"", "src"})
            for (const char* end : {".py", "/__init__.py"})
                if (is_file(dir / below / (name + end))) return dir / below / (name + end);
        return {};
    }

    void django(const Words& words, const fs::path& manage, const fs::path& dir) {
        std::string settings = django_settings_;
        for (size_t i = 0; i < words.size(); ++i) {
            if (words[i].rfind("--settings=", 0) == 0) settings = words[i].substr(11);
            else if (words[i] == "--settings" && i + 1 < words.size()) settings = words[i + 1];
        }
        static const std::regex module(R"re(DJANGO_SETTINGS_MODULE['"]\s*[,\]]\s*=?\s*['"]([\w.]+))re");
        const std::string text = read_text(manage);
        std::smatch m;
        if (settings.empty()) settings = env_or_empty("DJANGO_SETTINGS_MODULE");
        if (settings.empty() && std::regex_search(text, m, module)) settings = m[1].str();
        fs::path file = python_module(settings, folder_of(manage));
        if (file.empty()) file = python_module(settings, dir);
        if (!file.empty()) django_zone(file, folder_of(manage));
    }

    // Django sets TZ itself, to the zone of Chicago if the settings name none. Only TIME_ZONE = None keeps ours.
    void django_zone(const fs::path& file, const fs::path& root) {
        std::function<std::string(const fs::path&, int)> zone = [&](const fs::path& f, int depth) {
            std::string value;
            static const std::regex all(R"re(^from\s+(\.*)([\w.]*)\s+import\s+\*.*$)re"), set(R"re(^TIME_ZONE\s*(?::[^=]*)?=\s*(.*)$)re");
            each_line(read_text(f), [&](const std::string& line, size_t) {
                std::smatch m;
                if (std::regex_match(line, m, set)) value = m[1].str();
                if (depth >= 5 || !std::regex_match(line, m, all)) return;
                fs::path from = root;
                if (m[1].length() > 0) from = folder_of(f);
                for (long up = 1; up < m[1].length(); ++up) from = folder_of(from);
                if (const fs::path next = python_module(m[2].str(), from); !next.empty())
                    if (const std::string there = zone(next, depth + 1); !there.empty()) value = there;
            });
            return value;
        };
        const std::string value = zone(file, 0);
        if (value.rfind("None", 0) != 0 && value.find("\"TZ\"") == std::string::npos && value.find("'TZ'") == std::string::npos) found.zone = shown(file);
    }

    // ---- PHP

    void composer(const Words& words, const fs::path& dir) {
        std::string name;
        for (const auto& w : words) {
            if (w == "--") break;
            if (w[0] == '-') continue;
            if (name.empty() && (w == "run" || w == "run-script")) continue;
            name = w;
            break;
        }
        if (name == "exec") return command_after(words, "exec", dir);
        const fs::path file = dir / "composer.json";
        const auto scripts = composer_scripts(read_text(file));
        const auto script = scripts.find(name);
        if (script == scripts.end() || !once(file.string() + " " + name)) return;
        std::string put;
        for (const std::string& line : script->second) {
            static const std::regex sets(R"re(^@putenv\s+(TZ|LC_ALL)(?:=.*)?$)re");
            if (std::smatch m; line.size() < 4000 && std::regex_match(line, m, sets)) {
                put = m[1].str();
                continue;
            }
            // PHP does not look at TZ, but others do.
            if (const std::string program = base_name(line.substr(0, line.find(' '))); !put.empty() && (put == "LC_ALL" || !one_of_these(program, {"@php", "php", "phpunit", "pest", "paratest", "simple-phpunit"}))) pin(put, file);
            if (line.rfind("@php ", 0) == 0 || line.rfind("@composer ", 0) == 0) command(line.substr(1), dir, shown(file));
            else if (line[0] == '@') composer({line.substr(1)}, dir);
            else command(line, dir, shown(file));
        }
    }

    void command_after(const Words& words, const std::string& word, const fs::path& dir) {
        std::string text;
        for (auto it = std::find(words.begin(), words.end(), word); it != words.end(); ++it)
            if (*it != word) text += *it + " ";
        command(text, dir, "");
    }

    // Only what stands at the edge: "if (!ini_get('date.timezone')) {" keeps ours.
    void php_file(const fs::path& file) {
        static const std::regex zone(R"re(^\\?(?:date_default_timezone_set\(|ini_set\(\s*['"]date\.timezone['"])(.*)$)re");
        static const std::regex language(R"re(^\\?setlocale\(\s*\\?LC_ALL\s*,\s*['"][^'"])re");
        each_line(read_text(file), [&](const std::string& line, size_t indent) {
            std::smatch m;
            if (indent > 0) return;
            if (std::regex_match(line, m, zone) && m[1].str().find("_get") == std::string::npos && m[1].str().find("getenv") == std::string::npos) found.zone = shown(file);
            if (std::regex_search(line, language)) found.language = shown(file);
        });
    }

    void phpunit(const Words& words, const fs::path& dir) {
        fs::path file, bootstrap;
        for (size_t i = 0; i < words.size(); ++i) {
            const size_t equals = words[i].find('=');
            const std::string option = words[i].substr(0, equals);
            const std::string value = equals != std::string::npos ? words[i].substr(equals + 1) : i + 1 < words.size() ? words[i + 1] : "";
            if (option == "-c" || option == "--configuration") file = dir / value;
            if (option == "--bootstrap") bootstrap = dir / value;
        }
        std::error_code ec;
        const fs::path folder = fs::is_directory(file, ec) ? file : dir;
        if (file.empty() || folder == file) {
            file.clear();
            for (const char* name : {"phpunit.xml", "phpunit.dist.xml", "phpunit.xml.dist"})
                if (file.empty() && is_file(folder / name)) file = folder / name;
        }
        const std::string text = without_xml_comments(read_text(file));
        static const std::regex ini(R"re(<ini\s+(?:name="date\.timezone"\s+value="[^"]+"|value="[^"]+"\s+name="date\.timezone"))re"), attribute(R"re(\sbootstrap="([^"]+)")re");
        std::smatch m;
        if (std::regex_search(text, ini)) found.zone = shown(file);
        if (bootstrap.empty() && std::regex_search(text, m, attribute)) bootstrap = folder_of(file) / m[1].str();
        if (!bootstrap.empty()) php_file(bootstrap);
        php_file(dir / "tests/Pest.php");

        // Laravel sets the zone of its configuration whenever a test starts the application.
        static const std::regex laravel(R"re(\n\s*'timezone'\s*=>\s*([^\n]+))re");
        const std::string app = read_text(dir / "config/app.php");
        if (is_file(dir / "artisan") && std::regex_search(app, m, laravel) && m[1].str().find("'TZ'") == std::string::npos) found.zone = shown(dir / "config/app.php");
    }

    // ---- Ruby

    // At the edge, or in a block that runs before all tests. "||=" keeps ours.
    void ruby_file(const fs::path& file, const fs::path& dir) {
        if (!is_file(file) || !once("ruby file " + file.lexically_normal().string())) return;
        static const std::regex zone(R"re(^ENV\[\s*['"]TZ['"]\s*\]\s*=(?!=)(.*)$)re");
        bool before = false;
        each_line(read_text(file), [&](const std::string& line, size_t indent) {
            if (line.size() > 4000) return;
            if (line.find("before(:suite)") != std::string::npos || line.find("before :suite") != std::string::npos) before = true;
            else if (line == "end" || line == "}") before = false;
            std::smatch m;
            if ((indent == 0 || before) && std::regex_match(line, m, zone) && m[1].str().find("ENV[") == std::string::npos) found.zone = shown(file);
            // require "support/zone", and Dir[Rails.root.join("spec/support/**/*.rb")].each { |f| require f }
            if (indent > 0 || line.find("require") == std::string::npos) return;
            static const std::regex require(R"re(^(require|require_relative)[\s(]+['"]([^'"#]+)['"]\)?$)re");
            if (std::regex_match(line, m, require)) {
                const std::string name = m[2].str() + (ends_with(m[2].str(), ".rb") ? "" : ".rb");
                for (const fs::path& at : m[1] == "require" ? std::vector<fs::path>{dir, dir / "lib", dir / "spec", dir / "test"} : std::vector<fs::path>{folder_of(file)})
                    if (is_file(at / name)) return ruby_file(at / name, dir);
            } else if (line.rfind("Dir", 0) == 0) {
                for (std::string glob : quoted_words(line)) {
                    if (!ends_with(glob, ".rb")) continue;
                    if (const size_t brace = glob.rfind('}'); brace != std::string::npos) glob.erase(0, brace + 1);
                    glob.erase(0, glob.find_first_not_of("./"));
                    for (const fs::path& at : {dir, folder_of(file)})
                        for (const auto& one : of_kind("rb", {glob}, at)) ruby_file(one, dir);
                }
            }
        });
    }

    // The files that RSpec loads first: --require in the command, .rspec and .rspec-local
    void rspec(const Words& words, const fs::path& dir) {
        Words names, folders = {".", "lib", "spec"};
        std::string own;  // --options FILE stands for all the others
        auto read = [&](const Words& all) {
            for (size_t i = 0; i < all.size(); ++i) {
                const std::string& w = all[i];
                auto value = [&](const std::string& brief, const std::string& full) -> std::string {
                    if (w == brief || w == full) return i + 1 < all.size() ? all[++i] : "";
                    if (w.rfind(full + "=", 0) == 0) return w.substr(full.size() + 1);
                    return w.rfind(brief, 0) == 0 && w[1] != '-' ? w.substr(brief.size()) : "";
                };
                if (const std::string name = value("-r", "--require"); !name.empty()) names.push_back(name);
                else if (const std::string folder = value("-I", "--include"); !folder.empty()) folders.push_back(folder);
                else if (const std::string tests = value("--default-path", "--default-path"); !tests.empty()) folders.push_back(tests);
                else if (const std::string file = value("-O", "--options"); !file.empty()) own = file;
            }
        };
        read(words);
        for (const std::string& file : own.empty() ? Words{".rspec", ".rspec-local"} : Words{own}) read(split(read_text(dir / file), " \t\r\n\"'"));
        for (const auto& name : names)
            for (const auto& folder : folders) {
                const fs::path file = (dir / folder / (ends_with(name, ".rb") ? name : name + ".rb")).lexically_normal();
                if (!is_file(file)) continue;
                ruby_file(file, dir);
                break;
            }
    }

    void ruby(const std::string& tool, const fs::path& dir) {
        if (tool != "rails")
            for (const char* f : {"spec/spec_helper.rb", "spec/rails_helper.rb"}) ruby_file(dir / f, dir);
        if (tool != "rspec")
            for (const char* f : {"test/test_helper.rb", "test/helper.rb"}) ruby_file(dir / f, dir);
        // The application of Rails
        if (is_file(dir / "config/application.rb") && (tool != "rspec" || is_file(dir / "spec/rails_helper.rb"))) {
            for (const char* f : {"config/boot.rb", "config/application.rb", "config/environment.rb", "config/environments/test.rb"}) ruby_file(dir / f, dir);
            for (const auto& f : of_kind("rb", {"config/initializers/**/*.rb"}, dir)) ruby_file(f, dir);
        }
    }

    // What a program starts. False if it could not be read to the end.
    bool ruby_program(const RubyStart& start) {
        if (programs_.size() > 12 || ++all_programs_ > 400 || !once("ruby\n" + start.file + "\n" + start.code + "\n" + start.folder + "\n" + joined(start.arguments) + "\n" + joined(start.first) + "\n" + way_)) return true;
        if (has_unknown(start.folder) || std::count(programs_.begin(), programs_.end(), start.file) > 2) return true;
        programs_.push_back(start.file);
        const RubyRun all = ruby_commands(start, outside());
        if (!all.zone.empty()) found.zone = all.zone[0] == '/' ? shown(all.zone) : all.zone;
        if (!all.language.empty() && start.rake) found.language = shown(all.language);
        start_all(all.tasks, start.folder);
        programs_.pop_back();
        return all.whole;
    }
    bool rake_program(const Words& rest, const fs::path& dir) {
        RubyStart start;
        start.folder = dir.string(), start.rake = true;
        for (const auto& w : without_redirections(rest)) {  // rake "test[a, b]" came as two words
            Words& all = start.arguments;
            if (!all.empty() && all.back().find('[') != std::string::npos && all.back().find(']') == std::string::npos && w.find(']') != std::string::npos) all.back() += w;
            else all.push_back(w);
        }
        return ruby_program(start);
    }
    // "ruby test.rb", "ruby -e '...'" and a file that starts with "#!/usr/bin/env ruby"
    void ruby_words(const Words& words, size_t i, const Words& rest, const fs::path& dir) {
        const std::string tool = base_name(words[i]);
        RubyStart start;
        start.folder = dir.string();
        const Words given = without_redirections(rest);
        size_t at = 0;
        if (tool == "ruby" || tool == "jruby") {
            for (; at < given.size() && given[at].size() > 1 && given[at][0] == '-'; ++at) {
                const std::string& w = given[at];
                const auto value = [&] { return w.size() > 2 ? w.substr(2) : at + 1 < given.size() ? given[++at] : std::string(); };
                if (w == "--") {
                    ++at;
                    break;
                }
                if (w == "-e") {
                    const std::string code = value();
                    start.code += (!code.empty() && code[0] == code_ ? plain_code(code) : code) + "\n";
                } else if (w.rfind("-r", 0) == 0) start.first.push_back(value());
                else if (w.rfind("-I", 0) == 0) {
                    const std::string all = value();
                    for (size_t from = 0; from <= all.size();) {
                        const size_t end = std::min(all.find(':', from), all.size());
                        start.paths.push_back(all.substr(from, end - from)), from = end + 1;
                    }
                } else if (w.rfind("-C", 0) == 0) start.folder = (fs::path(start.folder) / value()).lexically_normal().string();
                else if (w == "-S" && at + 1 < given.size()) return behind(given, at + 1, start.folder);
                else if (w == "-c" || w == "-v" || w == "--version" || w == "-h") {
                    if (w != "-v") return;
                }
            }
            if (start.code.empty()) {
                if (at >= given.size() || given[at] == "-") return;
                start.file = (fs::path(start.folder) / given[at++]).lexically_normal().string();
            }
        } else {
            const fs::path file = (dir / words[i]).lexically_normal();
            if (i > 0 && one_of_these(base_name(words[i - 1]), {"ruby", "jruby"})) return;
            if (words[i].find('/') == std::string::npos || !is_file(file)) return;
            const std::string text = read_text(file);
            static const std::regex shebang(R"(^#!.*\bj?ruby[\d.]*\b.*$)");
            if (!std::regex_match(text.substr(0, std::min<size_t>(text.find('\n'), 200)), shebang)) return;
            start.file = file.string();
        }
        if (start.code.empty() && !is_file(start.file)) return;
        start.arguments.assign(given.begin() + static_cast<long>(std::min(at, given.size())), given.end());
        ruby_program(start);
    }

    // ---- Rake, for a Rakefile that the program above could not go through

    struct RakeTask {
        std::string name, scope;  // "db:test" and "db:". A * stands for what the file puts together: "test:#{name}".
        Words needs, body;
        fs::path file;
    };
    struct Rakefile {
        std::list<RakeTask> tasks;
        std::map<std::string, std::string> values;    // of variables that are a text, or a list of words
        std::map<std::string, std::string> variables;  // the lines that set those outside of the tasks
        std::set<std::string> read;                    // the files so far
    };

    // The texts in a line of Ruby: "...", '...', `...`, %w[...] and so on. If it uses the TZ it got, that is $TZ then.
    static Words ruby_texts(const std::string& line, const std::map<std::string, std::string>& values) {
        Words out;
        for (size_t i = 0; i < line.size(); ++i) {
            char open = line[i], close = open;
            size_t from = i + 1;
            if (open == '%') {
                const size_t at = line.find_first_not_of("qQwWiIx", i + 1);
                if (at == std::string::npos || at > i + 2 || std::string("{[(<|").find(line[at]) == std::string::npos || (at == i + 1 && i > 0 && (std::isalnum(static_cast<unsigned char>(line[i - 1])) || line[i - 1] == ')'))) continue;
                open = line[at], close = open == '{' ? '}' : open == '[' ? ']' : open == '(' ? ')' : open == '<' ? '>' : '|', from = at + 1;
            } else if (open == '#') {
                break;  // a comment
            } else if (open != '"' && open != '\'' && open != '`') continue;
            std::string text;
            int depth = 1;
            for (i = from; i < line.size(); ++i) {
                if (line[i] == '\\' && i + 1 < line.size()) {
                    text += line[++i];
                    continue;
                }
                if (line[i] == '#' && i + 1 < line.size() && line[i + 1] == '{' && open != '\'') {
                    const size_t start = i + 2;
                    for (int inside = 0; i < line.size(); ++i)
                        if (line[i] == '{') ++inside;
                        else if (line[i] == '}' && --inside == 0) break;
                    const std::string code = line.substr(start, std::min(i, line.size()) - start);
                    const auto value = values.find(code);
                    if (value != values.end()) text += value->second;
                    else if (names_ours(code)) text += code.find("LC_ALL") != std::string::npos ? "$LC_ALL" : "$TZ";
                    else if (code.find("__dir__") != std::string::npos) text += ".";
                    else if (ends_with(text, "=")) text += "x";  // TZ=#{zone}
                    continue;
                }
                if (line[i] == close && --depth == 0) break;
                if (line[i] == open && open != close) ++depth;
                text += line[i];
            }
            out.push_back(text);
        }
        return out;
    }

    // ENV['TZ'] or ENV.fetch("TZ")
    static bool names_ours(const std::string& code) {
        static const std::regex own(R"re(\bENV\b.{0,12}['"](?:TZ|LC_ALL)['"])re");
        return std::regex_search(code, own);
    }

    // What a line of Ruby does to TZ and LC_ALL, for all that Ruby starts later: ENV['TZ'] = 'UTC', ENV.delete('TZ'), { 'TZ' => 'UTC' }
    void ruby_environment(const std::string& line, const fs::path& file, bool tables) {
        static const std::regex sets(R"re(\bENV\[\s*['"](TZ|LC_ALL)['"]\s*\]\s*(?:,[^=()]*)?=(?![=~>])(.*)$)re"), removes(R"re(\bENV\.(?:delete|store|replace|update|merge!)\W*['"](TZ|LC_ALL)['"](.*)$)re"),
            table(R"re((?:['"](TZ|LC_ALL)['"]\s*=>|\b(TZ|LC_ALL):\s)(.*)$)re");
        std::smatch m;
        for (const auto* one : {&sets, &removes, &table}) {
            if ((one == &table && !tables) || !std::regex_search(line, m, *one)) continue;
            const std::string name = m[1].length() > 0 ? m[1].str() : m[2].str();
            const std::string value = m[m.size() - 1].str(), condition = value.substr(std::min(value.find(" if "), value.size()));
            const bool compares = condition.find("== '") != std::string::npos || condition.find("== \"") != std::string::npos;
            // Without LC_ALL, LANG counts, and that has the language too.
            if (name == "LC_ALL" && (line.find(".delete") != std::string::npos || trimmed(value).rfind("nil", 0) == 0)) continue;
            if (!names_ours(compares ? value.substr(0, value.size() - condition.size()) : value)) pin(name, file);
        }
    }

    // The names in ":a, [:b] => %w[c d]"
    static Words rake_names(const std::string& code, const std::map<std::string, std::string>& values) {
        static const std::regex name(R"re(^(?:([A-Za-z_]\w*[?!]?):(?!:)|:([A-Za-z_]\w*[?!]?)|([A-Za-z_]\w*)))re");
        Words out;
        for (size_t i = 0; i < code.size();) {
            const std::string rest = code.substr(i);
            std::smatch m;
            if (code[i] == '"' || code[i] == '\'' || code[i] == '%') {
                size_t end = i + 1;
                const char close = code[i] != '%' ? code[i] : code.find('[', i) < i + 4 ? ']' : ')';
                while (end < code.size() && code[end] != close) end += code[end] == '\\' ? 2 : 1;
                std::string text = code.substr(i, end + 1 - i);
                static const std::regex inserted(R"re(#\{[^}]*\})re");
                text = std::regex_replace(text, inserted, "*");
                for (const auto& one : ruby_texts(text, values))
                    for (const auto& word : split(one, code[i] == '%' ? " " : "\n")) out.push_back(word);
                i = end + 1;
            } else if (std::regex_search(rest, m, name)) {
                if (m[3].length() == 0) out.push_back(m[1].str() + m[2].str());
                else if (const auto value = values.find(m[3].str()); value != values.end() && !value->second.empty())
                    for (const auto& word : split(value->second, " ")) out.push_back(word);
                else out.push_back("*");
                i += static_cast<size_t>(m.length());
            } else ++i;
        }
        return out;
    }

    // Lines that belong together become one: open brackets, a comma at the end, a text for the shell with <<~SH.
    static std::vector<std::string> ruby_lines(const std::string& text) {
        std::vector<std::string> out;
        std::istringstream in(text);
        std::string whole;
        int brackets = 0;
        for (std::string line; std::getline(in, line);) {
            if (line.rfind("__END__", 0) == 0) break;
            if (line.rfind("=begin", 0) == 0) {
                while (std::getline(in, line) && line.rfind("=end", 0) != 0) {}
                continue;
            }
            if (trimmed(line).empty() || trimmed(line)[0] == '#') continue;
            static const std::regex document(R"re(<<[~-]?(['"`]?)([A-Z]\w*)\1)re");
            std::smatch m;
            if (line.size() < 4000 && std::regex_search(line, m, document)) {
                const std::string end = m[2].str();
                std::string body;
                for (std::string more; std::getline(in, more) && trimmed(more) != end;) body += trimmed(more) + "\n";
                for (size_t at = 0; (at = body.find_first_of("\\'\n", at)) != std::string::npos; ++at) {
                    if (body[at] == '\n') body[at] = ';';
                    else body.insert(at++, "\\");
                }
                line = line.substr(0, static_cast<size_t>(m.position())) + "'" + body + "'" + m.suffix().str();
            }
            // A bracket in a regular expression does not wait for the next line.
            const size_t first = line.find_first_not_of(" \t");
            if (brackets > 0 && !whole.empty() && first <= whole.find_first_not_of(" \t") && std::string(")]}").find(line[first]) == std::string::npos) {
                if (whole.size() < 4000) out.push_back(whole);
                whole.clear(), brackets = 0;
            }
            whole += whole.empty() ? line : " " + trimmed(line);
            char quote = 0;
            for (size_t i = 0; i < line.size(); ++i) {
                const char c = line[i];
                if (c == '\\') ++i;
                else if (quote) quote = c == quote ? 0 : quote;
                else if (c == '"' || c == '\'' || c == '`') quote = c;
                else if (c == '#') break;
                else if (c == '(' || c == '[') ++brackets;
                else if ((c == ')' || c == ']') && brackets > 0) --brackets;
            }
            const std::string so_far = trimmed(line);
            if ((brackets > 0 || so_far.back() == ',' || ends_with(so_far, "=>") || so_far.back() == '\\') && whole.size() < 8000 && !ends_with(so_far, "|") && !ends_with(so_far, "{")) {
                if (whole.back() == '\\') whole.pop_back();
                continue;
            }
            if (whole.size() < 4000) out.push_back(whole);
            whole.clear(), brackets = 0;
        }
        if (whole.size() < 4000 && !whole.empty()) out.push_back(whole);
        return out;
    }

    void read_rakefile(const fs::path& file, const fs::path& dir, Rakefile& into, int depth, const std::string& scope = "") {
        if (depth > 5 || !is_file(file) || !into.read.insert(file.lexically_normal().string()).second) return;
        static const std::regex task(R"re(^(?:(?:multitask|task|file|rule)\b|(?:[\w:]*(?:Task|Tasks)\w*)\.(?:new|create|define_task|define)\b)(.*)$)re"), space(R"re(^namespace\b(.*?)(?:\bdo\b|[\s)]\{).*$)re"),
            again(R"re(^Rake::Task\[\s*[:'"]+([\w:-]+)['"]?\s*\]\.(enhance|clear)\b(.*)$)re"), function(R"re(^def\s+(?:self\.)?(\w+[?!]?))re"), value(R"re(^([A-Za-z_]\w*)\s*=\s*(?:%[wi]\[|\[|['"]).*$)re"),
            set(R"re(^([A-Za-z_]\w*)\s*=(?![=~>]).*$)re"), block(R"re((?:\bdo|\{)\s*(\|[^|]*\|)?\s*(?:;|$))re"), word(R"re(^(?:if|unless|begin|while|until|case|for|class|module)\b)re"), loads(R"re(\b(?:import|load|require|require_relative)\b|\.rake\b)re");
        struct Block {
            size_t indent;
            std::string scope;
            RakeTask* task;
            bool configures, ours;  // the block of TestTask.new runs when the file is read, and "unless ENV['TZ']" keeps ours
        };
        std::vector<Block> open;
        for (const std::string& whole : ruby_lines(read_text(file))) {
            const size_t indent = whole.find_first_not_of(" \t");
            const std::string line = trimmed(whole);
            if (std::regex_search(line, std::regex(R"re(^(?:end|\})(?:\W|$))re"))) {
                size_t at = open.size();
                while (at > 0 && open[at - 1].indent != indent) --at;
                if (at > 0) open.resize(at - 1);
                else if (!open.empty()) open.pop_back();
                continue;
            }
            Block in = open.empty() ? Block{0, scope, nullptr, false, false} : open.back();
            in.indent = indent;
            std::smatch m;
            std::string code = line, rest;
            bool opens = !ends_with(line, " end") && (std::regex_search(line, block) || std::regex_search(line, word));
            const bool in_task = in.task && !in.configures;
            if (!in_task && std::regex_match(line, m, space)) {
                const Words names = rake_names(m[1].str(), into.values);
                in.scope += (names.empty() ? "*" : names[0]) + ":";
            } else if (!in_task && (std::regex_match(line, m, task) || std::regex_match(line, m, again) || std::regex_search(line, m, function))) {
                const bool more = line.rfind("Rake::Task[", 0) == 0, def = line.rfind("def ", 0) == 0;
                rest = def ? "" : m[m.size() - 1].str();
                // Its own block: "do |t| ...", "{ ... }"
                std::string head = rest, body;
                static const std::regex start(R"re((?:\bdo\b|[\s)]\{)\s*(?:\|[^|]*\|)?\s*;?)re");
                std::smatch b;
                if (std::regex_search(rest, b, start)) head = b.prefix().str(), body = b.suffix().str();
                if (more && m[2] == "clear") {
                    const std::string name = in.scope + m[1].str();
                    for (auto& t : into.tasks)
                        if (t.name == name || t.name == m[1].str()) t.needs.clear(), t.body.clear();
                    continue;
                }
                RakeTask made;
                made.file = file, made.scope = in.scope;
                size_t arrow = head.find("=>");
                static const std::regex key(R"re(^[\s(]*(?:\w+[?!]?|"[^"]*"|'[^']*'):\s)re");
                std::smatch k;
                if (arrow == std::string::npos && std::regex_search(head, k, key)) arrow = static_cast<size_t>(k.length()) - 1;
                const Words names = def ? Words{"def " + m[1].str()} : more ? Words{m[1].str()} : rake_names(head.substr(0, arrow), into.values);
                in.configures = !def && !more && line.find('.') < line.find_first_of(" (");
                const std::string usual = line.find("Test") < line.find('.') ? "test" : line.find("Cucumber") < line.find('.') ? "cucumber" : "spec";
                if (def) made.name = names[0];
                else if (line.rfind("rule", 0) == 0) made.name = "*" + (names.empty() ? "" : names[0]);  // rule '.o' => '.c'
                else made.name = (more ? "" : in.scope) + (!names.empty() ? names[0] : in.configures ? usual : "*");
                if (arrow != std::string::npos) made.needs = rake_names(head.substr(arrow + (head[arrow] == '=' ? 2 : 0)), into.values);
                else if (more) made.needs = rake_names(head, into.values);
                into.tasks.push_back(made);
                in.task = &into.tasks.back(), in.ours = false;
                static const std::regex endless(R"re(^def\s+[\w.]+[?!]?(?:\([^)]*\))?\s+=\s(.*)$)re");
                if (def) opens = !ends_with(line, " end");
                if (def && std::regex_match(line, b, endless)) body = b[1].str(), opens = false;
                if (body.find_first_not_of(" ") != std::string::npos && !opens) in.task->body.push_back(body);
                code.clear();
            } else if (std::regex_match(line, m, value)) {
                std::string all;
                for (const auto& t : line.find('[') < line.find_first_of("'\"") && line.find('%') == std::string::npos ? rake_names(line.substr(line.find('=') + 1), into.values) : ruby_texts(line, into.values)) all += (all.empty() ? "" : " ") + t;
                into.values[m[1].str()] = all;
            }
            if (!in_task && std::regex_match(line, m, set)) into.variables[m[1].str()] = line;
            if (opens && line.find("TZ") != std::string::npos && names_ours(line) && std::regex_search(line, word)) in.ours = true;
            if (!in.ours && !code.empty()) {
                const bool keeps = line.find(" unless ") != std::string::npos && names_ours(line.substr(line.find(" unless ")));
                if (!in.task || in.configures) {
                    if (!keeps) ruby_environment(line, file, line.find("ENV") != std::string::npos);
                    if (std::regex_search(line, loads)) load_rake(line, file, dir, into, depth, line.find("import") == std::string::npos ? in.scope : "");
                    if (line.find("load_tasks") != std::string::npos) load_rake("'lib/tasks/**/*.rake'", file, dir, into, depth);
                    static const std::regex deps(R"re(^\w+\.deps\s*(?:=|<<|\+=)(.*)$)re");
                    if (in.task && std::regex_match(line, m, deps))
                        for (const auto& n : rake_names(m[1].str(), into.values)) in.task->needs.push_back(n);
                }
                if (in.task && !keeps) in.task->body.push_back(line);
            }
            if (opens) open.push_back(in);
        }
    }

    // import 'tasks/a.rake', Dir.glob(File.join(__dir__, 'tasks', '*.rake')).each { |f| load f }
    void load_rake(const std::string& line, const fs::path& file, const fs::path& dir, Rakefile& into, int depth, const std::string& scope = "") {
        static const std::regex inserted(R"re(#\{(?!__dir__)[^}]*\})re");
        Words texts;
        std::string joined;
        for (const auto& t : ruby_texts(std::regex_replace(line, inserted, "*"), into.values)) {
            joined += (joined.empty() ? "" : "/") + t;
            for (const auto& one : t.find('{') == std::string::npos ? Words{t} : expand_braces(t)) texts.push_back(one);
        }
        texts.push_back(joined);
        for (const auto& t : texts) {
            if (t.empty()) continue;
            for (const auto& from : {dir, folder_of(file), dir / "lib"}) {
                const size_t star = t.find('*');
                if (star == std::string::npos) {
                    for (const char* end : {"", ".rb", ".rake"}) read_rakefile(from / (t + end), dir, into, depth + 1, scope);
                    continue;
                }
                const size_t slash = t.find_last_of('/', star);
                const fs::path at = slash == std::string::npos ? from : (from / t.substr(0, slash)).lexically_normal();
                const bool any = t.back() == '*';  // "tasks/#{name}"
                if (!any && !ends_with(t, ".rake") && !ends_with(t, ".rb")) continue;
                std::vector<fs::path> files;
                std::error_code ec;
                int looked = 0;
                for (fs::recursive_directory_iterator it(at, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end && ++looked < 20000; it.increment(ec))
                    if ((any ? it->path().extension() == ".rake" : it->path().extension() == fs::path(t).extension()) && (t.find("**") != std::string::npos || folder_of(it->path()) == at)) files.push_back(it->path());
                std::sort(files.begin(), files.end());
                for (const auto& f : files) read_rakefile(f, dir, into, depth + 1, scope);
            }
        }
    }

    void rake(const Words& words, fs::path dir) {
        Words asked;
        fs::path file;
        for (size_t i = 0; i < words.size(); ++i) {
            const std::string& w = words[i];
            const bool more = i + 1 < words.size();
            if ((w == "-f" || w == "--rakefile") && more) file = words[++i];
            else if (w.rfind("--rakefile=", 0) == 0) file = w.substr(11);
            else if ((w == "-C" || w == "--directory") && more) dir = (dir / words[++i]).lexically_normal();
            else if (w[0] != '-' && w.find('=') == std::string::npos) asked.push_back(w.substr(0, w.find('[')));
        }
        // It also looks in the folders above.
        for (fs::path at = dir; file.empty(); at = folder_of(at)) {
            const auto there = names_in(at);
            for (const char* name : {"rakefile", "Rakefile", "rakefile.rb", "Rakefile.rb"})
                if (file.empty() && there.count(name) && is_file(at / name)) file = at / name, dir = at;
            if (at == folder_of(at)) break;
        }
        if (file.empty()) return;
        file = dir / file;
        for (const auto& w : words)
            if (w.rfind("TZ=", 0) == 0 || w.rfind("LC_ALL=", 0) == 0) pin(w.substr(0, w.find('=')), file);
        Rakefile parsed;
        read_rakefile(file, dir, parsed, 0);
        load_rake("'rakelib/*.rake'", file, dir, parsed, 0);
        if (asked.empty()) asked.push_back("default");

        // Rake runs a task once, but "rake a; rake b" can run it twice.
        std::set<std::string> asked_for;
        std::set<const RakeTask*> ran;
        std::function<void(const std::string&, const std::string&, int)> visit = [&](const std::string& name, const std::string& scope, int depth) {
            if (depth > 100 || !asked_for.insert(scope + " " + name).second) return;
            // Its own name or one with a *, first in the namespace that asks and then in those around it
            auto run = [&](const std::string& full, bool open) {
                bool any = false;
                for (const auto& t : parsed.tasks) {
                    const bool put_together = t.name.find('*') != std::string::npos;
                    if (name.find('*') != std::string::npos) {
                        if (open || t.name.rfind("def ", 0) == 0 || (!put_together && !fits_glob(t.name, full))) continue;
                    } else if (put_together != open || !(open ? fits_glob(full, t.name) : t.name == full)) continue;
                    any = true;
                    if (!ran.insert(&t).second) continue;
                    for (const auto& n : t.needs) visit(n, t.scope + n == t.name ? "" : t.scope, depth + 1);  // "task test: :test" means the one outside
                    for (const auto& line : t.body) rake_line(line, t, dir, parsed, [&](const std::string& n) { visit(n, "", depth + 1); });  // Rake::Task["x"] does not look in the namespace
                }
                return any;
            };
            const bool top = name.rfind("rake:", 0) == 0;
            for (const bool open : {false, true})
                for (std::string at = top ? "" : scope;;) {
                    if (run(at + (top ? name.substr(5) : name), open)) return;
                    if (at.empty()) break;
                    at.pop_back();
                    at = at.find(':') == std::string::npos ? "" : at.substr(0, at.find_last_of(':') + 1);
                }
        };
        for (const auto& name : asked) visit(name, "", 0);
    }

    // One line of what a task does
    void rake_line(const std::string& line, const RakeTask& task, const fs::path& dir, const Rakefile& all, const std::function<void(const std::string&)>& visit) {
        static const std::regex runs(R"re(`|%x|\b(?:sh|system|popen|capture\w*)\b)re"), says(R"re(^(?:puts|print|warn|raise|abort|desc|fail|p|pp|logger\.\w+)\b)re"), other(R"re((?:Rake(?:::Task|\.application)\[|\binvoke_task[\s(])\s*[:'"]+([\w:-]+)['"]?\s*(?:[\]),]|$))re"), folder(R"re(\b(?:cd|chdir)\b[\s(]*['"]([^'"]+)['"])re");
        if (std::regex_search(line, says) && !std::regex_search(line, runs)) return;
        ruby_environment(line, task.file, true);
        std::smatch m;
        if (std::regex_search(line, m, other)) visit(m[1].str());
        else if (const size_t at = line.find("Rake::Task["); at != std::string::npos) {
            const Words names = rake_names(line.substr(at + 11, line.find(']', at) - at - 11), all.values);
            visit(names.empty() ? "*" : names[0]);
        }
        static const std::regex key(R"re(\bENV\[\s*([A-Za-z_]\w*)\s*\]\s*=(?![=~>]))re");
        if (std::regex_search(line, m, key))
            if (const auto name = all.values.find(m[1].str()); name != all.values.end() && (name->second == "TZ" || name->second == "LC_ALL")) pin(name->second, task.file);
        // "sh COMMAND"
        for (const auto& [name, value] : all.variables)
            if (value != line && line.find(name) != std::string::npos && std::regex_search(line, std::regex("(^|[^\\w:'\"])" + name + "\\b")) && once("rake variable " + name + " " + task.name + task.file.string())) rake_line(value, task, dir, all, visit);
        for (const auto& t : all.tasks)
            if (t.name.rfind("def ", 0) == 0 && line.find(t.name.substr(4)) != std::string::npos && std::regex_search(line, m, std::regex("(^|[^\\w:'\"])" + t.name.substr(4, t.name.find_first_of("?!") - 4) + "\\b"))) visit(t.name);
        const Words texts = ruby_texts(line, all.values);
        std::string joined;
        for (const auto& t : texts) joined += t + " ";
        std::vector<fs::path> at = {dir};
        for (const auto& l : task.body)
            if (std::regex_search(l, m, folder)) at.push_back((dir / m[1].str()).lexically_normal());
        for (const auto& d : at) {
            for (const auto& t : texts) command(t, d, shown(task.file));
            command(joined, d, shown(task.file));
        }
    }

    // ---- Go

    // Each package is a program of its own. TestMain() and init() run before its tests.
    void go(const Words& words, const fs::path& dir) {
        std::vector<fs::path> folders;
        auto look = [&](const fs::path& folder) {
            std::error_code ec;
            for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
                if (ends_with(it->path().filename().string(), "_test.go")) go_file(it->path());
        };
        for (const auto& w : words) {
            std::error_code ec;
            const bool below = ends_with(w, "...");
            const fs::path at = (dir / (below ? w.substr(0, w.size() - 3) : w)).lexically_normal();
            if (w[0] == '-' || (w[0] != '.' && w[0] != '/') || !fs::is_directory(at, ec)) continue;
            folders.push_back(at);
            for (fs::recursive_directory_iterator it(at, fs::directory_options::skip_permission_denied, ec), end; below && !ec && it != end; it.increment(ec)) {
                std::error_code entry;
                if (!it->is_directory(entry) || it->is_symlink(entry)) continue;
                const std::string name = it->path().filename().string();
                if (name == "vendor" || name == "testdata" || name == "node_modules" || name[0] == '.' || name[0] == '_' || fs::exists(it->path() / "go.mod", entry)) it.disable_recursion_pending();
                else folders.push_back(it->path());
            }
        }
        if (folders.empty()) folders.push_back(dir);
        for (const auto& f : folders) look(f);
    }

    void go_file(const fs::path& file) {
        static const std::regex zone(R"re((?:^|[\s;{])(?:time\.Local\s*=(?!=)|(?:_\s*=\s*|err\s*:?=\s*)?os\.Setenv\(\s*"TZ"))re");
        bool inside = false;
        each_line(read_text(file), [&](const std::string& line, size_t indent) {
            if (indent == 0) inside = line.rfind("func TestMain(", 0) == 0 || line.rfind("func init()", 0) == 0 || line.rfind("var ", 0) == 0;
            if (inside && std::regex_search(line, zone)) found.zone = shown(file);
        });
    }

    // ---- make

    struct Assignment {
        std::string name, op, value;
    };
    struct Rule {
        std::vector<std::string> needs, recipe;
        std::vector<Assignment> own;  // variables for this target, such as "test: export TZ = UTC"
        std::string stem;             // what the % of a static pattern rule stands for
        bool terminal = false;        // "%::"
    };
    struct Makefile {
        std::map<std::string, std::string> variables;
        std::map<std::string, Rule> rules;
        std::list<std::pair<std::string, Rule>> patterns, replaced;  // "test-%", in their order
        std::string first;
        std::vector<std::string> global;  // variables that go to every recipe
        std::vector<std::string> goals;   // of the command
        std::set<std::string> unsure;     // variables that perhaps have no value, after a condition that nobody knows
        std::set<std::string> fixed;      // variables of the command, as in "make E=x". They win over the file.
        std::set<std::string> exported;   // names that go to the recipes, or "*" for all
        std::map<std::string, std::string> outer;  // variables that were set in front of make
        std::set<std::string> open;       // variables that are being read now, for one that names itself
        fs::path dir;
        bool guess = false;               // in a file that is perhaps not the one make includes
        std::set<std::string> named;      // TZ and LC_ALL, if a file has them
        int evaluating = 0;               // how many $(eval ...) are open
        size_t expanded = 0;              // characters so far
    };

    static constexpr size_t most_expanded_ = 30000000;

    // Stand for what $(shell ...) prints, if only running it could tell. The second one is a list of files, the third can hold a TZ=, the last an LC_ALL=.
    static constexpr char unknown_ = '\1', unknown_files_ = '\2', perhaps_zone_ = '\3', perhaps_language_ = '\4';
    static bool is_unknown(char c) { return c >= unknown_ && c <= perhaps_language_; }
    static bool has_unknown(const std::string& s) { return std::any_of(s.begin(), s.end(), is_unknown); }

    // Whether two names can be the same, if each unknown part or % can be anything
    static bool can_fit(const std::string& a, const std::string& b) {
        auto open = [](char c) { return c == '%' || is_unknown(c); };
        const auto a1 = std::find_if(a.begin(), a.end(), open), b1 = std::find_if(b.begin(), b.end(), open);
        const auto a2 = std::find_if(a.rbegin(), a.rend(), open), b2 = std::find_if(b.rbegin(), b.rend(), open);
        if (a1 == a.end() && b1 == b.end()) return a == b;
        const size_t front = static_cast<size_t>(std::min(a1 - a.begin(), b1 - b.begin())), back = static_cast<size_t>(std::min(a2 - a.rbegin(), b2 - b.rbegin()));
        return std::equal(a.begin(), a.begin() + static_cast<long>(front), b.begin()) && std::equal(a.rbegin(), a.rbegin() + static_cast<long>(back), b.rbegin()) &&
               (a1 != a.end() || a.size() + 1 >= b.size()) && (b1 != b.end() || b.size() + 1 >= a.size());
    }

    static void assignment(const std::string& name, const std::string& op, const std::string& value, std::vector<std::string>& into) {
        // make hands a variable on if it came from the environment, and TZ did. "?=" keeps that one.
        if ((name == "TZ" || name == "LC_ALL") && op != "?" && value.find("$(" + name) == std::string::npos && value.find("${" + name) == std::string::npos) into.push_back(name + "=" + value);
    }

    // Whether `name` fits "test-%", and what the % then stands for
    static bool fits_pattern(const std::string& name, const std::string& pattern, std::string& stem) {
        const size_t at = pattern.find('%');
        if (at == std::string::npos) return stem.clear(), name == pattern;
        const std::string end = pattern.substr(at + 1);
        if (name.size() < pattern.size() - 1 || name.compare(0, at, pattern, 0, at) != 0 || !ends_with(name, end.c_str())) return false;
        stem = name.substr(at, name.size() - at - end.size());
        return true;
    }

    static std::string with_stem(std::string text, const std::string& stem) {
        if (const size_t at = text.find('%'); at != std::string::npos) text.replace(at, 1, stem);
        return text;
    }

    // The first `c` outside of $(...)
    static size_t outside(const std::string& text, char c) {
        int depth = 0;
        for (size_t i = 0; i < text.size(); ++i) {
            if ((text[i] == '(' || text[i] == '{') && i > 0 && (text[i - 1] == '$' || depth > 0)) ++depth;
            else if ((text[i] == ')' || text[i] == '}') && depth > 0) --depth;
            else if (text[i] == c && depth == 0) return i;
        }
        return std::string::npos;
    }

    static const char* from_outside(const std::string& name, const Makefile& in) {
        const auto v = in.outer.find(name);
        return v != in.outer.end() ? v->second.c_str() : std::getenv(name.c_str());
    }

    // `perhaps` is for one below an "if" that only make can answer. It keeps the value from the other branch too.
    static void set_variable(const std::string& name, const std::string& op, std::string value, Makefile& into, bool perhaps = false) {
        const auto old = into.variables.find(name);
        if (op == "?" && into.unsure.count(name)) perhaps = true;
        if (into.fixed.count(name) || (op == "?" && !perhaps && (old != into.variables.end() || from_outside(name, into)))) return;
        if (op == "!") value = shell_output(value, into);
        else if (op[0] == ':') value = expand(value, into);
        const bool joins = old != into.variables.end() && (op == "+" || (perhaps && old->second.size() < 20000 && value.find(old->second) == std::string::npos));
        if (!perhaps || op == "?") into.unsure.erase(name);
        else if (old == into.variables.end() && !from_outside(name, into)) into.unsure.insert(name);
        into.variables[name] = joins ? old->second + " " + value : value;
    }

    static void read_makefile(const fs::path& file, const fs::path& dir, Makefile& into, int depth) {
        if (!is_file(file)) return;
        const std::string name = file.lexically_relative(dir).string();
        into.variables["MAKEFILE_LIST"] += " " + (name.empty() ? file.string() : name);
        const std::string text = read_text(file);
        for (const char* ours : {"TZ", "LC_ALL"})
            if (text.find(std::string(ours) + "=") != std::string::npos || text.find(std::string(ours) + " ") != std::string::npos) into.named.insert(ours);
        make_text(text, dir, into, depth);
    }


    // ifdef A, ifneq ($(A),b), ifeq "$(A)" "b"
    static Answer condition(const std::string& t, Makefile& in) {
        const size_t space = t.find_first_of(" \t(\"'");
        const std::string word = t.substr(0, space), rest = space == std::string::npos ? "" : trimmed(t.substr(space));
        const bool other = word == "ifndef" || word == "ifneq";
        std::string a, b;
        if (word == "ifdef" || word == "ifndef") {
            const std::string name = trimmed(expand(rest, in));
            const auto v = in.variables.find(name);
            a = v != in.variables.end() ? v->second : value_of(name, in, 0);
            if (has_unknown(name) || in.unsure.count(name) || trimmed(a) == std::string(1, unknown_)) return Answer::perhaps;
            return a.empty() == other ? Answer::yes : Answer::no;
        }
        if (rest[0] == '(') {
            const size_t end = closing(rest, 0);
            const Words both = arguments(rest.substr(1, end == std::string::npos ? end : end - 1), 2);
            if (both.size() < 2) return Answer::perhaps;
            a = trimmed(expand(both[0], in)), b = trimmed(expand(both[1], in));
        } else {
            const size_t end = rest.empty() ? std::string::npos : rest.find(rest[0], 1);
            const std::string second = end == std::string::npos ? "" : trimmed(rest.substr(end + 1));
            if (second.size() < 2) return Answer::perhaps;
            a = expand(rest.substr(1, end - 1), in), b = expand(second.substr(1, second.find(second[0], 1) - 1), in);
        }
        if (has_unknown(a) || has_unknown(b)) return Answer::perhaps;
        return (a == b) != other ? Answer::yes : Answer::no;
    }

    static void make_text(const std::string& whole, const fs::path& dir, Makefile& into, int depth) {
        static const std::regex define(R"re(^(?:(?:export|override)\s+)*define\s+([^\s=:?+!]+)\s*(\?|::?:?|\+|!)?=?\s*$)re");
        static const std::regex variable(R"re(^(?:(?:export|override|private)\s+)*([\w.-]+)\s*(\?|::?:?|\+|!)?=\s*(.*)$)re");
        std::istringstream in(whole);
        std::vector<Rule*> open;  // those that the next lines of a recipe belong to
        bool below = false;  // a rule, where a tab starts a line of the recipe
        struct If {
            Answer now;                  // for the lines that follow
            Answer before = Answer::no;  // whether an earlier branch was the right one
        };
        std::vector<If> ifs;
        for (std::string line; std::getline(in, line);) {
            for (std::string more; !line.empty() && line.back() == '\\' && std::getline(in, more);) line.back() = ' ', line += trimmed(more);
            const bool out = std::any_of(ifs.begin(), ifs.end(), [](const If& i) { return i.now == Answer::no; });
            if (line[0] == '\t' && below) {
                for (Rule* r : open)
                    if (!out) r->recipe.push_back(line.substr(1));
                continue;
            }
            const std::string t = trimmed(line.substr(0, line.find(" #")));
            if (t.empty() || t[0] == '#' || t.size() > 8000) continue;  // std::regex takes a level of the stack for each character
            const std::string first_word = t.substr(0, t.find_first_of(" \t(\"'"));
            if (first_word == "ifdef" || first_word == "ifndef" || first_word == "ifeq" || first_word == "ifneq") {
                ifs.push_back({out ? Answer::no : condition(t, into)});
                continue;
            }
            if (first_word == "else") {
                if (ifs.empty()) continue;
                If& i = ifs.back();
                if (i.now == Answer::yes || (i.now == Answer::perhaps && i.before == Answer::no)) i.before = i.now;
                const std::string next = trimmed(t.substr(4));
                const Answer here = i.before == Answer::yes ? Answer::no : next.rfind("if", 0) == 0 ? condition(next, into) : Answer::yes;
                i.now = here == Answer::yes ? (i.before == Answer::perhaps ? Answer::perhaps : Answer::yes) : here;
                continue;
            }
            if (t == "endif") {
                if (!ifs.empty()) ifs.pop_back();
                continue;
            }
            if (out) continue;
            below = false;
            const bool perhaps = into.guess || std::any_of(ifs.begin(), ifs.end(), [](const If& i) { return i.now == Answer::perhaps; });
            std::smatch m;
            if (std::regex_match(t, m, define)) {
                open.clear();
                const std::string name = m[1].str(), op = m[2].str();
                std::string value;
                int inside = 1;
                for (std::string more; std::getline(in, more);) {
                    const std::string first = more[0] == '\t' ? "" : split(more, " \t\r").empty() ? "" : split(more, " \t\r")[0];
                    if (first == "define") ++inside;
                    if (first == "endef" && --inside == 0) break;
                    value += (value.empty() ? "" : "\n") + more;
                }
                assignment(name, op, value, into.global);
                if ((name != "TZ" && name != "LC_ALL") || op != "?") set_variable(name, op, value, into, perhaps);
            } else if (t.rfind("include ", 0) == 0 || t.rfind("-include ", 0) == 0 || t.rfind("sinclude ", 0) == 0) {
                open.clear();
                for (std::string f : split(expand(t.substr(t.find(' ')), into), " \t")) {
                    const bool before = into.guess;
                    if (has_unknown(f)) into.guess = true;  // "Makefile.$(OS)": all that it can be
                    std::replace_if(f.begin(), f.end(), is_unknown, '*');
                    if (depth < 8 && f != "*")
                        for (const auto& name : like(f, dir)) read_makefile(dir / name, dir, into, depth + 1);
                    into.guess = before;
                }
            } else if (std::regex_match(t, m, variable)) {
                open.clear();
                assignment(m[1].str(), m[2].str(), m[3].str(), into.global);
                const bool ours = (m[1] == "TZ" || m[1] == "LC_ALL") && m[2] == "?";  // $(TZ) is then the one we set
                if (!ours) set_variable(m[1].str(), m[2].str(), m[3].str(), into, perhaps);
                if (t.rfind("export", 0) == 0) into.exported.insert(m[1].str());
            } else if (first_word == "export" && outside(t, '=') == std::string::npos) {
                open.clear();
                const Words names = split(expand(t.substr(6), into), " \t\n");
                into.exported.insert(names.begin(), names.end());
                if (names.empty()) into.exported.insert("*");
            } else if (t[0] == '$' && outside(t, ':') == std::string::npos && outside(t, '=') == std::string::npos) {
                // $(eval $(call RULES,a)), or a call that is a line of its own
                open.clear();
                const std::string line_of_call = expand(t, into);
                if (depth < 8 && line_of_call.find_first_not_of(" \t\n") != std::string::npos && !has_unknown(line_of_call)) make_text(line_of_call, dir, into, depth + 1);
            } else if (const size_t colon = outside(t, ':'); colon != std::string::npos && colon > 0 && outside(t, '=') > colon) {
                std::string left = expand(t.substr(0, colon), into);
                const std::string rest = trimmed(t.substr(colon + (t[colon + 1] == ':' ? 2 : 1)));
                if (ends_with(left, "&")) left.pop_back();  // "a b &:" makes both at once
                read_rule(split(left, " \t\n"), rest, perhaps, into, open);
                below = true;
                for (Rule* r : open) r->terminal = t[colon + 1] == ':';
            }
        }
    }

    // `rest` is what stands behind the colon.
    static void read_rule(const std::vector<std::string>& targets, std::string rest, bool perhaps, Makefile& into, std::vector<Rule*>& open) {
        static const std::regex variable(R"re(^(?:(?:export|override|private)\s+)*([\w.-]+)\s*(\?|::?:?|\+|!)?=\s*(.*)$)re");
        open.clear();
        std::smatch v;
        if (std::regex_match(rest, v, variable)) {
            Assignment set{v[1].str(), v[2].str(), v[3].str()};
            if (rest.rfind("export", 0) == 0) into.exported.insert(set.name);
            // make 4.3 takes TZ out of the environment for "test: TZ ?= UTC", and then for all targets. With "export" it does not.
            const bool lost = set.name == "TZ" && set.op == "?" && rest.find("export ") == std::string::npos;
            if (lost) set.op = "", set.value = "";
            for (const auto& target : targets) {
                if (lost && target.find('%') == std::string::npos) into.global.push_back("TZ="), into.rules[target];
                else if (target.find('%') == std::string::npos) into.rules[target].own.push_back(set);
                else into.patterns.push_back({target, {{}, {}, {set}, "", false}});
            }
            return;
        }
        std::string inline_recipe;
        if (const size_t at = rest.find(';'); at != std::string::npos) inline_recipe = rest.substr(at + 1) + " ", rest.resize(at);  // also an empty one is a recipe
        std::string needs = expand(rest, into), form;
        if (const size_t at = outside(needs, ':'); at != std::string::npos) form = trimmed(needs.substr(0, at)), needs = needs.substr(at + 1);  // "$(TESTS): test-%: run-%"
        for (auto target : targets) {
            if (has_unknown(target) && !form.empty() && can_fit(target, form)) target = with_stem(form, std::string(1, unknown_));  // it has to fit that
            if (target.find('%') != std::string::npos) {
                const Words asked = split(needs, " \t|");
                // The same pattern again takes the place of the first, but not behind an "else".
                for (auto p = into.patterns.begin(); p != into.patterns.end() && !perhaps;)
                    if (const auto here = p++; here->first == target && here->second.own.empty() && here->second.needs == asked && std::find(open.begin(), open.end(), &here->second) == open.end()) into.replaced.splice(into.replaced.end(), into.patterns, here);
                into.patterns.push_back({target, {asked, {}, {}, "", false}});
                open.push_back(&into.patterns.back().second);
            } else {
                if (into.first.empty() && (target[0] != '.' || target.find('/') != std::string::npos)) into.first = target;
                Rule& r = into.rules[target];
                std::string stem;
                if (!form.empty() && fits_pattern(target, form, stem)) r.stem = stem;
                for (const auto& n : split(needs, " \t|")) r.needs.push_back(form.empty() ? n : with_stem(n, stem));
                open.push_back(&r);
            }
            if (!inline_recipe.empty()) open.back()->recipe.push_back(inline_recipe);
        }
    }

    // The place of the bracket that closes the one at `open`. As in make, only brackets of the same kind count.
    static size_t closing(const std::string& s, size_t open) {
        const char from = s[open], to = from == '(' ? ')' : '}';
        int depth = 0;
        for (size_t i = open; i < s.size(); ++i)
            if (s[i] == from) ++depth;
            else if (s[i] == to && --depth == 0) return i;
        return std::string::npos;
    }

    // The arguments of a function, at most `most`. The last one keeps its commas.
    static Words arguments(const std::string& s, size_t most) {
        Words out(1);
        std::string open;
        for (const char c : s) {
            if (c == '(' || c == '{') open += c;
            else if (!open.empty() && c == (open.back() == '(' ? ')' : '}')) open.pop_back();
            if (c == ',' && open.empty() && out.size() < most) out.emplace_back();
            else out.back() += c;
        }
        return out;
    }

    static std::string joined(const Words& words) {
        std::string out;
        for (const auto& w : words) out += (out.empty() ? "" : " ") + w;
        return out;
    }

    // $(name), or $(name:%.c=%.o)
    static std::string value_of(std::string name, Makefile& in, int depth) {
        if (const size_t end = name.find_first_of(" \t\n"); end != std::string::npos && end > 0) {
            const std::string function = name.substr(0, end);
            if (std::string out; name.find_first_not_of(" \t\n", end) != std::string::npos && run_function(function, name.substr(name.find_first_not_of(" \t\n", end)), in, depth, out)) return out;
        }
        if (name.find('$') != std::string::npos) name = expand(name, in, depth + 1);
        const size_t colon = name.find(':'), equals = colon == std::string::npos ? colon : name.find('=', colon);
        if (equals == std::string::npos) {
            if (name == "CURDIR") return in.dir.string();
            if (name == "MAKECMDGOALS") return joined(in.goals);
            if (name == "MAKE_VERSION" || name == ".FEATURES") return std::string(1, unknown_);
            const auto v = in.variables.find(name);
            if (v == in.variables.end()) {
                if (name == "TZ" || name == "LC_ALL") return "$$" + name;  // the ones we set
                const char* outer = from_outside(name, in);
                return outer ? escaped(outer) : "";
            }
            if (v->second.find('$') == std::string::npos) return v->second;
            if (!in.open.insert(name).second) return "";
            const std::string value = v->second, out = expand(value, in, depth + 1);
            in.open.erase(name);
            return out;
        }
        std::string from = trimmed(name.substr(colon + 1, equals - colon - 1)), to = trimmed(name.substr(equals + 1));
        if (from.find('%') == std::string::npos) from = "%" + from, to = "%" + to;
        return patsubst(from, to, value_of(name.substr(0, colon), in, depth + 1));
    }

    static std::string patsubst(const std::string& from, const std::string& to, const std::string& text) {
        std::string stem;
        Words out;
        for (const auto& word : split(text, " \t\n"))
            if (word.size() == 1 && is_unknown(word[0])) out.push_back(with_stem(to, word));
            else out.push_back(fits_pattern(word, from, stem) ? with_stem(to, stem) : word);
        return joined(out);
    }

    // The functions of make. False if there is none of that name.
    static bool run_function(const std::string& name, const std::string& rest, Makefile& in, int depth, std::string& out) {
        static const std::map<std::string, size_t> most = {{"subst", 3}, {"patsubst", 3}, {"strip", 1}, {"findstring", 2}, {"filter", 2}, {"filter-out", 2}, {"sort", 1}, {"word", 2}, {"wordlist", 3}, {"words", 1},
            {"firstword", 1}, {"lastword", 1}, {"dir", 1}, {"notdir", 1}, {"suffix", 1}, {"basename", 1}, {"addsuffix", 2}, {"addprefix", 2}, {"join", 2}, {"wildcard", 1}, {"realpath", 1}, {"abspath", 1}, {"if", 3}, {"or", 99}, {"and", 99},
            {"foreach", 3}, {"call", 99}, {"eval", 1}, {"shell", 1}, {"value", 1}, {"origin", 1}, {"flavor", 1}, {"info", 1}, {"warning", 1}, {"error", 1}, {"file", 1}};
        const auto known = most.find(name);
        if (known == most.end()) return false;
        out.clear();
        if (depth > 60) return true;
        Words a = arguments(rest, known->second);
        auto now = [&](size_t i) { return i < a.size() ? expand(a[i], in, depth + 1) : ""; };
        if (name == "if") {
            const std::string is = trimmed(now(0));
            out = now(is.empty() ? 2 : 1);
            if (has_unknown(is)) out += " " + now(2);  // either
            return true;
        }
        if (name == "or" || name == "and") {
            for (size_t i = 0; i < a.size(); ++i) {
                const std::string one = trimmed(now(i));
                out = has_unknown(out) ? out + " " + one : one;  // it could be empty
                if (!has_unknown(out) && out.empty() != (name == "or")) break;
            }
            return true;
        }
        if (name == "foreach") {
            const std::string variable = trimmed(now(0));
            const bool had = in.variables.count(variable) > 0;
            const std::string before = had ? in.variables[variable] : "";
            Words all;
            for (const auto& word : split(now(1), " \t\n")) {
                in.variables[variable] = word;
                if (const std::string one = now(2); !one.empty()) all.push_back(one);
            }
            if (had) in.variables[variable] = before;
            else in.variables.erase(variable);
            out = joined(all);
            return true;
        }
        for (auto& one : a) one = expand(one, in, depth + 1);
        const Words words = split(a.back(), " \t\n");
        Words made;
        auto each = [&](const std::function<std::string(const std::string&)>& change) {
            for (const auto& w : words) made.push_back(change(w));
            out = joined(made);
        };
        auto slash = [](const std::string& w) { return w.find_last_of('/'); };
        auto number = [&](size_t i) { return static_cast<size_t>(std::max(0, std::atoi(a[i].c_str()))); };
        if (a.size() < 2 && known->second > 1 && name != "call") return true;
        if (name == "call") return out = called(a, in, depth), true;
        if (name == "eval") {
            std::string text = a[0];
            for (size_t at = 0; (at = text.find("$$", at)) != std::string::npos; ++at) text.erase(at, 1);
            if (++in.evaluating < 9) make_text(text, in.dir, in, 0);
            --in.evaluating;
        }
        else if (name == "shell") out = shell_output(a[0], in, false);
        else if (name == "value") out = in.variables.count(trimmed(a[0])) ? in.variables[trimmed(a[0])] : "";
        else if (name == "origin" || name == "flavor") {
            const std::string of = trimmed(a[0]);
            const bool built_in = of == "CC" || of == "CXX" || of == "AR" || of == "LD" || of == "AS" || of == "RM" || of == "MAKE";
            out = in.fixed.count(of) ? "command line" : in.variables.count(of) ? "file" : of == "TZ" || of == "LC_ALL" || from_outside(of, in) ? "environment" : built_in ? "default" : "undefined";
        }
        else if (name == "file") out = a[0].find('<') == std::string::npos ? "" : shell_output("cat " + a[0].substr(a[0].find('<') + 1), in);
        else if (name == "subst" && a.size() == 3) {
            out = a[2];
            for (size_t at = 0; !a[0].empty() && (at = out.find(a[0], at)) != std::string::npos && out.size() < 200000; at += a[1].size()) out.replace(at, a[0].size(), a[1]);
        } else if (name == "patsubst" && a.size() == 3) out = patsubst(trimmed(a[0]), trimmed(a[1]), a[2]);
        else if (name == "strip") out = joined(words);
        else if (name == "findstring") out = has_unknown(a[0] + a[1]) ? std::string(1, unknown_) : a[1].find(a[0]) != std::string::npos ? a[0] : "";
        else if (name == "filter" || name == "filter-out") {
            if (has_unknown(a[0])) return out = std::string(1, unknown_), true;
            const Words patterns = split(a[0], " \t\n");
            std::string stem;
            for (const auto& w : words) {
                if (name == "filter" && w.size() == 1 && is_unknown(w[0])) {
                    for (const auto& p : patterns) made.push_back(with_stem(p, w));  // those that are left all fit
                    continue;
                }
                const bool fits = std::any_of(patterns.begin(), patterns.end(), [&](const auto& p) { return fits_pattern(w, p, stem); });
                if (has_unknown(w) || fits == (name == "filter")) made.push_back(w);
            }
            out = joined(made);
        } else if (name == "sort") {
            const std::set<std::string> sorted(words.begin(), words.end());
            out = joined(Words(sorted.begin(), sorted.end()));
        } else if (name == "word") out = number(0) > 0 && number(0) <= words.size() ? words[number(0) - 1] : "";
        else if (name == "wordlist" && a.size() == 3) {
            for (size_t i = std::max<size_t>(number(0), 1); i <= std::min(number(1), words.size()); ++i) made.push_back(words[i - 1]);
            out = joined(made);
        } else if (name == "words") out = std::to_string(words.size());
        else if (name == "firstword" || name == "lastword") out = words.empty() ? "" : name == "firstword" ? words[0] : words.back();
        else if (name == "dir") each([&](const std::string& w) { return slash(w) == std::string::npos ? (has_unknown(w) ? w : "./") : w.substr(0, slash(w) + 1); });
        else if (name == "notdir") each([&](const std::string& w) { return base_name(w); });
        else if (name == "suffix" || name == "basename") {
            for (const auto& w : words) {
                const size_t dot = w.find_last_of('.');
                const bool has = dot != std::string::npos && (slash(w) == std::string::npos || dot > slash(w));
                if (name == "basename") made.push_back(has ? w.substr(0, dot) : w);
                else if (has) made.push_back(w.substr(dot));
            }
            out = joined(made);
        } else if (name == "addsuffix") each([&](const std::string& w) { return w + a[0]; });
        else if (name == "addprefix") each([&](const std::string& w) { return a[0] + w; });
        else if (name == "join") {
            const Words left = split(a[0], " \t\n");
            for (size_t i = 0; i < std::max(left.size(), words.size()); ++i) made.push_back((i < left.size() ? left[i] : "") + (i < words.size() ? words[i] : ""));
            out = joined(made);
        } else if (name == "wildcard") {
            for (const auto& w : words)
                for (const auto& f : like(w, in.dir)) made.push_back(f);
            out = joined(made);
        } else if (name == "abspath" || name == "realpath") each([&](const std::string& w) { return (in.dir / w).lexically_normal().string(); });
        return true;
    }

    // $(call name,a,b), also with the name of a function
    static std::string called(const Words& a, Makefile& in, int depth) {
        const std::string name = trimmed(a[0]);
        const auto body = in.variables.find(name);
        if (body == in.variables.end()) {
            std::string rest, out;
            for (size_t i = 1; i < a.size(); ++i) rest += (i > 1 ? "," : "") + a[i];
            return name != "call" && run_function(name, rest, in, depth + 1, out) ? out : "";
        }
        const std::string text = body->second;
        std::map<std::string, std::string> before;
        for (int i = 0; i < 10; ++i) {
            const std::string number = std::to_string(i);
            if (const auto v = in.variables.find(number); v != in.variables.end()) before[number] = v->second;
            in.variables[number] = static_cast<size_t>(i) < a.size() ? a[static_cast<size_t>(i)] : "";
        }
        const std::string out = expand(text, in, depth + 1);
        for (int i = 0; i < 10; ++i) {
            const std::string number = std::to_string(i);
            if (const auto v = before.find(number); v != before.end()) in.variables[number] = v->second;
            else in.variables.erase(number);
        }
        return out;
    }

    // The names of files that fit "test/*.c", as they were asked for
    static Words like(const std::string& glob, const fs::path& dir) {
        if (glob.size() > 1000) return {};
        std::vector<std::pair<std::string, size_t>> at = {{"", 0}};  // the path so far, and where the rest of the glob starts
        Words out;
        std::error_code ec;
        for (size_t i = 0; i < at.size() && at.size() < 5000; ++i) {
            const auto [done, from] = at[i];
            const size_t end = std::min(glob.find('/', from), glob.size());
            const std::string part = glob.substr(from, end - from);
            auto take = [&](const std::string& name) {
                if (end == glob.size()) out.push_back(done + name);
                else if (fs::is_directory(dir / (done + name + "/"), ec)) at.emplace_back(done + name + "/", end + 1);
            };
            if (part.find_first_of("*?[") == std::string::npos) {
                if (part.empty() || is_there(dir / (done + part))) take(part);
                continue;
            }
            std::string plain = part;  // [a-z] is read as ?
            for (size_t open; (open = plain.find('[')) != std::string::npos;) plain.replace(open, std::min(plain.find(']', open), plain.size() - 1) - open + 1, "?");
            for (const auto& name : names_in(dir / (done.empty() ? "." : done)))
                if ((name[0] != '.' || part[0] == '.') && fits_glob(name, plain)) take(name);
        }
        std::sort(out.begin(), out.end());
        return out;
    }

    // A text that make does not read again
    static std::string escaped(std::string s) {
        for (size_t at = 0; (at = s.find('$', at)) != std::string::npos; at += 2) s.insert(at, "$");
        std::replace(s.begin(), s.end(), '\n', ' ');
        return trimmed(s);
    }

    static std::string go_env(const std::string& name) {
        if (const char* set = std::getenv(name.c_str())) return set;
        utsname system{};
        if (uname(&system) != 0) return "";
        const std::string machine = system.machine, home = std::getenv("HOME") ? std::getenv("HOME") : "";
        if (name == "GOOS" || name == "GOHOSTOS") return std::string(system.sysname) == "Darwin" ? "darwin" : "linux";
        if (name == "GOARCH" || name == "GOHOSTARCH") return machine == "x86_64" ? "amd64" : machine == "aarch64" ? "arm64" : machine;
        return name == "GOPATH" && !home.empty() ? home + "/go" : "";
    }

    static bool installed(const std::string& tool) {
        const char* path = std::getenv("PATH");
        for (const auto& folder : split(path ? path : "", ":"))
            if (is_file(fs::path(folder) / tool)) return true;
        return tool.find('/') != std::string::npos && is_file(tool);
    }

    // What a command prints, as far as that can be told without running it: echo, cat, ls, find -name, which.
    static std::string shell_output(const std::string& raw, Makefile& in, bool expands = true) {
        std::string text = expands ? expand(raw, in) : raw, out;
        for (size_t at = 0; (at = text.find("$$", at)) != std::string::npos; ++at) text.erase(at, 1);
        // A TZ= has to come from the command or from a file that it names.
        auto perhaps = [&] {
            static const std::regex files(R"re(^\W*(?:find|ls|git\s+ls-files|go\s+list)\b)re");
            std::string is(1, std::regex_search(text.substr(0, 200), files) ? unknown_files_ : unknown_);
            for (const std::string name : {"TZ", "LC_ALL"}) {
                bool can = false;
                for (const Words& words : commands_in(text)) {
                    bool front = true;
                    for (const auto& w : words) {
                        const size_t at = w.find(name + "=");
                        if (at != std::string::npos && !(front && at == 0) && (at == 0 || !std::isalnum(static_cast<unsigned char>(w[at - 1])))) can = true;
                        front = front && in_front(w);
                        if (w.size() < 300 && w[0] != '-') can = can || names(in.dir / w, name, &w == &words[0] || base_name(words[0]) == "sh" || base_name(words[0]) == "bash");
                    }
                }
                if (can) is += name == "TZ" ? perhaps_zone_ : perhaps_language_;
            }
            return is;
        };
        // [ -f a ] && echo b || echo c
        static const std::regex asks(R"re(^\s*(?:\[|test)\s+(?:(-[a-z])\s+["']?([^\s"'$`]+)["']?|["']?([^\s"'$`]*)["']?\s+(!?==?)\s+["']?([^\s"'$`]*)["']?)\s*\]?\s*&&\s*echo\s+["']?([\w./-]+)["']?\s*(?:\|\|\s*echo\s+["']?([\w./-]+)["']?)?\s*$)re");
        if (std::smatch m; text.size() <= 4000 && !has_unknown(text) && std::regex_match(text, m, asks)) {
            std::error_code ec;
            const std::string kind = m[1].str(), sign = m[4].str();
            const fs::path file = in.dir / m[2].str();
            if (!kind.empty() && kind != "-f" && kind != "-d" && kind != "-e") return perhaps();
            const bool is = !kind.empty() ? (kind == "-f" ? is_file(file) : kind == "-d" ? fs::is_directory(file, ec) : is_there(file)) : (m[3] == m[5]) != (sign[0] == '!');
            return is ? m[6].str() : m[7].str();
        }
        // "a || b": what the second one prints, if the first one prints nothing
        if (const size_t either = text.find("||"); either != std::string::npos && text.size() <= 4000 && text.find_first_of("\"'`(;{") > either) {
            const std::string first = shell_output(escaped(text.substr(0, either)), in, false);
            return first.empty() ? shell_output(escaped(text.substr(either + 2)), in, false) : first;
        }
        // "uname -s | tr A-Z a-z"
        static const std::regex lower(R"re(^([^|`]*)\|\s*tr\s+(?:A-Z\s+a-z|'A-Z'\s+'a-z'|"A-Z"\s+"a-z"|'?\[:upper:\]'?\s+'?\[:lower:\]'?|"\[:upper:\]"\s+"\[:lower:\]")\s*$)re");
        if (std::smatch m; text.size() <= 4000 && std::regex_match(text, m, lower)) {
            std::string low = shell_output(escaped(m[1].str()), in, false);
            std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return low;
        }
        if (text.size() > 4000 || has_unknown(text) || text.find_first_of("|`") != std::string::npos) {
            // Filters that keep the words as they are
            static const std::regex same(R"re(^((?:[^|`"'&;<>\\]|\\;|"[^"|`]*"|'[^'|`]*')*?)((?:\s*\|\s*(?:sort(?:\s+-[ru]+)?|uniq|xargs(?:\s+echo)?|tr\s+(?:'\\n'|"\\n"|\\\\n)\s+(?:' '|" ")))+)\s*$)re");
            std::smatch m;
            if (text.size() <= 4000 && !has_unknown(text) && std::regex_match(text, m, same)) return shell_output(escaped(m[1].str()), in, false);
            return perhaps();
        }
        fs::path at = in.dir;
        for (const Words& all : commands_in(text)) {
            Words words;
            for (const auto& w : all)
                if (w.rfind("2>", 0) != 0 && w != "/dev/null") words.push_back(w);
            if (words.empty()) continue;
            const std::string tool = base_name(words[0]);
            auto known = [](const std::string& w) { return w.find_first_of("$(`<>") == std::string::npos; };
            if (tool == "true" || tool == "cd" || tool == "mkdir" || tool == "touch") {
                if (tool == "cd" && words.size() == 3 && words[1] == "--") words.erase(words.begin() + 1);
                if (tool == "cd" && (words.size() != 2 || !known(words[1]))) return perhaps();
                if (tool == "cd") at = (at / words[1]).lexically_normal();
                continue;
            }
            if (tool == "echo" || tool == "printf") {
                for (size_t i = 1; i < words.size(); ++i) {
                    if (words[i].find_first_of("`<>") != std::string::npos || words[i].find("$(") != std::string::npos || (tool == "printf" && words[i].find('%') != std::string::npos)) return perhaps();
                    std::string word = words[i];
                    for (size_t at; (at = word.find("\\n")) != std::string::npos;) word.replace(at, 2, " ");
                    if (word[0] != '-') out += " " + escaped(word);
                }
            } else if (tool == "pwd") out += " " + (at.filename().empty() ? folder_of(at) : at).string();
            else if ((tool == "which" || (tool == "command" && words.size() > 2 && words[1] == "-v")) && known(words.back())) out += installed(words.back()) ? " " + words.back() : "";
            else if ((tool == "dirname" || tool == "basename") && words.size() == 2 && known(words[1])) {
                const size_t slash = words[1].find_last_of('/');
                out += " " + (tool == "basename" ? base_name(words[1]) : slash == std::string::npos ? "." : words[1].substr(0, slash));
            } else if (tool == "uname" && (words.size() == 1 || (words.size() == 2 && (words[1] == "-s" || words[1] == "-m")))) {
                utsname system{};
                if (uname(&system) != 0) return perhaps();
                out += " " + std::string(words.size() == 2 && words[1] == "-m" ? system.machine : system.sysname);
            } else if (tool == "go" && words.size() == 3 && words[1] == "env" && (words[2] == "GOBIN" || !go_env(words[2]).empty())) out += " " + go_env(words[2]);
            else if (joined(words) == "git rev-parse --show-toplevel") {
                std::error_code ec;
                for (fs::path top = at; !top.empty(); top = folder_of(top)) {
                    if (fs::exists(top / ".git", ec)) {
                        out += " " + top.string();
                        break;
                    }
                    if (top == folder_of(top)) break;
                }
            }
            else if (tool == "printenv" && words.size() == 2) {
                if (const char* value = from_outside(words[1], in)) out += " " + escaped(value);
            } else if (tool == "cat" && std::all_of(words.begin(), words.end(), known)) {
                for (size_t i = 1; i < words.size(); ++i)
                    for (const auto& f : like(words[i], at)) out += " " + escaped(read_text(at / f));
            } else if (tool == "ls" && std::all_of(words.begin(), words.end(), known)) {
                size_t named = 0;
                for (size_t i = 1; i < words.size(); ++i) {
                    if (words[i][0] == '-') {
                        if (words[i] != "-1") return perhaps();
                        continue;
                    }
                    ++named;
                    for (const auto& f : like(words[i], at)) {
                        std::error_code ec;
                        if (!fs::is_directory(at / f, ec)) out += " " + f;
                        else
                            for (const auto& name : names_in(at / f))
                                if (name[0] != '.') out += " " + name;
                    }
                }
                if (named == 0)
                    for (const auto& name : names_in(at))
                        if (name[0] != '.') out += " " + name;
            } else if (tool == "find" && std::all_of(words.begin(), words.end(), known)) {
                Words from;
                std::string name = "*", type, print;
                Words without, outside_of;
                int deepest = 1000, first = 0;
                size_t i = 1;
                for (; i < words.size() && words[i][0] != '-'; ++i) from.push_back(words[i]);
                for (; i + 1 < words.size(); i += 2) {
                    if (words[i] == "-name") name = words[i + 1];
                    else if (words[i] == "-maxdepth") deepest = std::atoi(words[i + 1].c_str());
                    else if (words[i] == "-mindepth") first = std::atoi(words[i + 1].c_str());
                    else if (words[i] == "-exec" && i + 2 < words.size() && (words[i + 1] == "dirname" || words[i + 1] == "basename") && words[i + 2] == "{}") print = words[i + 1], i = words.size() - 2;
                    else if ((words[i] == "-not" || words[i] == "!") && i + 2 < words.size() && words[i + 1] == "-path") outside_of.push_back(words[++i + 1]);
                    else if ((words[i] == "-not" || words[i] == "!") && i + 2 < words.size() && words[i + 1] == "-name") without.push_back(words[++i + 1]);
                    else if (words[i] == "-type" && (words[i + 1] == "f" || words[i + 1] == "d")) type = words[i + 1];
                    else return perhaps();
                }
                if (i < words.size() && words[i] != "-print") return perhaps();
                if (from.empty()) from = {"."};
                size_t seen = 0;
                for (const auto& f : from) {
                    std::error_code ec;
                    for (fs::recursive_directory_iterator it(at / f, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
                        std::error_code entry;
                        if (++seen > 20000) return perhaps();
                        const bool folder = it->is_directory(entry);
                        if (it.depth() + 1 >= deepest) it.disable_recursion_pending();
                        const std::string own = it->path().filename().string();
                        if (deepest == 0 || std::any_of(without.begin(), without.end(), [&](const auto& w) { return fits_glob(own, w); })) continue;
                        if ((!type.empty() && folder != (type == "d")) || !fits_glob(own, name)) continue;
                        const std::string full = (ends_with(f, "/") ? f : f + "/") + it->path().lexically_relative(at / f).string();
                        if (it.depth() + 1 < first || std::any_of(outside_of.begin(), outside_of.end(), [&](const auto& p) { return fits_glob(full, p); })) continue;
                        out += " " + (print.empty() ? full : print == "basename" ? base_name(full) : full.substr(0, full.find_last_of('/')));
                    }
                }
            } else return perhaps();
            if (out.size() > 100000) return perhaps();
        }
        return trimmed(out);
    }

    // Whether a file has "TZ=" in a line that is no comment. If it is `started`, "TZ=UTC date" in it does not count.
    static bool names(const fs::path& file, const std::string& name, bool started) {
        bool found = false;
        const std::string text = is_file(file) ? read_text(file) : "";
        const bool script = started && (ends_with(file.string(), ".sh") || std::regex_search(text.substr(0, 60), std::regex(R"re(^#!.*sh\b)re")));
        each_line(text, [&](const std::string& line, size_t) {
            if (script && line.find("echo") == std::string::npos && line.find("printf") == std::string::npos) return;
            const size_t at = line.find(name + "=");
            found = found || (at != std::string::npos && (at == 0 || !std::isalnum(static_cast<unsigned char>(line[at - 1]))));
        });
        return found;
    }

    static std::string expand(const std::string& s, Makefile& in, int depth = 0) {
        std::string out;
        in.expanded += s.size() + 16;
        if (depth > 60 || in.expanded > most_expanded_) return out;
        for (size_t i = 0; i < s.size() && out.size() < 200000; ++i) {
            const char next = i + 1 < s.size() ? s[i + 1] : ' ';
            if (s[i] != '$') {
                out += s[i];
            } else if (next == '$') {
                out += "$$", ++i;
            } else if (next == '(' || next == '{') {
                const size_t end = closing(s, i + 1);
                if (end == std::string::npos) {
                    out += s[i];
                    continue;
                }
                out += value_of(s.substr(i + 2, end - i - 2), in, depth);
                i = end;
            } else if (in.variables.count(std::string(1, next))) {
                out += value_of(std::string(1, next), in, depth), ++i;
            } else out += s[i];
        }
        return out;
    }

    // A recipe with what $(shell ...) could have printed
    static std::string settled(const std::string& text) {
        std::string out;
        for (const char c : text)
            if (c == perhaps_zone_) out += "TZ=? ";
            else if (c == perhaps_language_) out += "LC_ALL=? ";
            else if (!is_unknown(c)) out += c;
        return out;
    }

    // The same, but the folder of "make -C" and "cd" keeps its unknown part. A list after "in" does too.
    static std::string with_folders(const std::string& text) {
        if (!has_unknown(text)) return text;
        static const std::regex place(R"re((?:\b(?:cd|pushd)\s+|\s-C\s*|--directory[=\s]\s*|\bin\s+)[^\s;&|]*$)re");
        std::string out;
        for (const char c : text) {
            if (!is_unknown(c)) out += c;
            else if (const size_t from = out.size() > 300 ? out.size() - 300 : 0; c <= unknown_files_ && std::regex_search(out.begin() + static_cast<long>(from), out.end(), place)) out += unknown_;
            else out += settled(std::string(1, c));
        }
        return out;
    }

    // $@, $*, $< and their folders and names
    static void automatic(Makefile& in, const std::string& target, const std::string& stem, const Words& needs) {
        std::string all;
        for (const auto& n : needs) all += (all.empty() ? "" : " ") + n;
        for (const auto& [sign, value] : {std::pair<std::string, std::string>("@", target), {"*", stem}, {"<", needs.empty() ? "" : needs[0]}, {"^", all}, {"+", all}}) {
            in.variables[sign] = value;
            const size_t slash = value.find_last_of('/');
            in.variables[sign + "D"] = slash == std::string::npos ? "." : value.substr(0, slash);
            in.variables[sign + "F"] = value.substr(slash + 1);
        }
    }

    // Takes the pattern rules for a target that has no recipe of its own: the one with the shortest stem, and
    // the first one too, because make 3.81 on macOS takes that.
    std::vector<Rule> pattern_rules(const std::string& target, const Makefile& in, const fs::path& dir, int depth) {
        // Rules whose needs would have to come from other patterns are the second choice.
        for (const int deeper : {4, depth})
            if (const auto fit = fitting_rules(target, in, dir, deeper, depth > 0); !fit.empty()) return fit;
        return {};
    }

    std::vector<Rule> fitting_rules(const std::string& target, const Makefile& in, const fs::path& dir, int depth, bool between) {
        std::vector<std::pair<size_t, Rule>> fit;
        const size_t slash = target.find_last_of('/');
        bool specific = false;
        for (const auto& [pattern, rule] : in.patterns) {
            if (between && pattern == "%" && !rule.terminal) continue;  // make does not take "%:" for something in between
            if (!rule.own.empty() || (!rule.needs.empty() && rule.recipe.empty())) continue;
            const bool with_folder = pattern.find('/') != std::string::npos || slash == std::string::npos;
            const std::string folder = with_folder ? "" : target.substr(0, slash + 1);
            Rule r = rule;
            if (!fits_pattern(target.substr(folder.size()), pattern, r.stem) || r.stem.empty()) continue;
            if (pattern != "%") specific = true;
            const size_t length = r.stem.size();
            bool can = true;
            for (auto& n : r.needs) {
                if (n.find('%') != std::string::npos) n = folder + with_stem(n, r.stem);
                can = can && can_be_made(n, in, dir, depth);
            }
            if (!can || (r.needs.empty() && is_there(dir / target))) continue;
            r.stem = folder + r.stem;
            fit.emplace_back(pattern == "%" ? std::string::npos : length, r);
        }
        // "%:" is out as soon as another pattern has the right name, even if that one cannot be used.
        if (specific) fit.erase(std::remove_if(fit.begin(), fit.end(), [](const auto& f) { return f.first == std::string::npos && !f.second.terminal; }), fit.end());
        if (fit.empty()) return {};
        const auto shortest = std::min_element(fit.begin(), fit.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        std::vector<Rule> out = {shortest->second};
        if (shortest != fit.begin()) out.push_back(fit.front().second);
        return out;
    }

    static bool is_there(const fs::path& path) {
        std::error_code ec;  // a name can be too long
        return fs::exists(path, ec);
    }

    bool can_be_made(const std::string& name, const Makefile& in, const fs::path& dir, int depth) {
        if (name.find('$') != std::string::npos || has_unknown(name) || in.rules.count(name) || std::find(in.goals.begin(), in.goals.end(), name) != in.goals.end() || is_there(dir / name)) return true;
        for (const auto& [target, rule] : in.rules)
            if (std::find(rule.needs.begin(), rule.needs.end(), name) != rule.needs.end()) return true;
        return depth < 4 && !pattern_rules(name, in, dir, depth + 1).empty();
    }

    void make(const Words& words, fs::path dir) {
        // Only running $(shell ...) could tell the folder, so each one counts that would fit.
        for (size_t i = 0; i < words.size(); ++i) {
            std::string name;
            for (const std::string option : {"-C", "--directory="})
                if (words[i].size() > option.size() && words[i].rfind(option, 0) == 0) name = words[i].substr(option.size());
            const bool next = words[i] == "-C" || words[i] == "--directory";
            if (next && i + 1 < words.size()) name = words[i + 1];
            if (!has_unknown(name)) continue;
            Words others(words.begin(), words.begin() + static_cast<long>(i));
            others.insert(others.end(), words.begin() + static_cast<long>(i) + 1 + next, words.end());
            for (const auto& folder : folders_like(name, dir, true)) make(others, folder);
            return;
        }
        std::vector<std::string> targets;
        fs::path file;
        for (size_t i = 0; i < words.size(); ++i) {
            const std::string& w = words[i];
            if ((w == "-C" || w == "--directory") && i + 1 < words.size()) dir = (dir / words[++i]).lexically_normal();
            else if (w.rfind("--directory=", 0) == 0) dir = (dir / w.substr(12)).lexically_normal();
            else if (w.rfind("-C", 0) == 0) dir = (dir / w.substr(2)).lexically_normal();
            else if (has_unknown(w)) continue;
            else if (w.find_first_of("<>") != std::string::npos) i += w.back() == '>' || w.back() == '<';  // > log
            else if ((w == "-f" || w == "--file" || w == "--makefile") && i + 1 < words.size()) file = words[++i];
            else if (w[0] != '-' && w.find('=') == std::string::npos && w.find_first_not_of("0123456789") != std::string::npos) targets.push_back(w);
        }
        const auto there = names_in(dir);
        for (const char* name : {"GNUmakefile", "makefile", "Makefile"})
            if (file.empty() && there.count(name)) file = name;
        if (file.empty()) return;
        Makefile parsed;
        parsed.variables["MAKE"] = "make";
        // "make E=x" wins over the file.
        parsed.goals = targets;
        parsed.dir = dir;
        parsed.outer = variables_;
        for (const auto& [name, value] : given_) parsed.variables[name] = value, parsed.fixed.insert(name);
        for (const auto& w : words)
            if (const size_t equals = w.find('='); equals != std::string::npos && w[0] != '-') parsed.variables[w.substr(0, equals)] = w.substr(equals + 1), parsed.fixed.insert(w.substr(0, equals));
        read_makefile(dir / file, dir, parsed, 0);
        if (const auto goal = parsed.variables.find(".DEFAULT_GOAL"); targets.empty()) targets.push_back(goal != parsed.variables.end() ? goal->second : parsed.first);
        const std::string where = shown(dir / file);
        const Words phony = parsed.rules.count(".PHONY") ? parsed.rules[".PHONY"].needs : Words();
        // The variables of a target also hold for what it needs. "make a; make b" can make the same thing twice.
        std::set<std::string> made;
        std::function<void(const std::string&, const std::map<std::string, std::string>&, int)> visit = [&](const std::string& target, const std::map<std::string, std::string>& around, int depth) {
            if (depth > 100 || target.size() > 1000 || made.size() > 5000 || !made.insert(target).second) return;
            const auto rule = parsed.rules.find(target);
            std::vector<Rule> todo;
            if (rule != parsed.rules.end()) todo.push_back(rule->second);
            if ((todo.empty() || todo[0].recipe.empty()) && std::find(phony.begin(), phony.end(), target) == phony.end()) {
                const auto more = pattern_rules(target, parsed, dir, 0);
                todo.insert(todo.end(), more.begin(), more.end());
                if (const auto last = parsed.rules.find(".DEFAULT"); todo.empty() && last != parsed.rules.end() && !is_there(dir / target)) todo.push_back({{}, last->second.recipe, {}, "", false});  // only its recipe
            }
            // Only running $(shell ...) could tell which names these are, so all count that fit. A make below this one
            // does not have to try them all again.
            if (const bool open = has_unknown(target); (todo.empty() || !open) && target != file.string() && (!open || once("fits " + (dir / file).string() + " " + target))) {
                const bool files = target.size() == 1 && target[0] == unknown_files_;  // those are there
                Words others;
                for (const auto& [name, r] : parsed.rules)
                    if ((name[0] != '.' || name.find('/') != std::string::npos) && name != target && (target.find(unknown_files_) == std::string::npos || std::find(phony.begin(), phony.end(), name) == phony.end()) && (open || has_unknown(name)) && can_fit(name, target) && (!files || has_unknown(name) || is_there(dir / name))) others.push_back(name);
                for (const auto& [pattern, r] : parsed.patterns)
                    if (open && r.own.empty() && can_fit(pattern, target)) todo.push_back(r), todo.back().stem = std::string(1, unknown_);
                for (const auto& name : others) visit(name, around, depth + 1);
            }
            if (todo.empty()) return;

            auto variables = around;
            std::vector<Assignment> own;
            std::string stem;
            for (const auto& [pattern, r] : parsed.patterns)
                if (fits_pattern(target, pattern, stem)) own.insert(own.end(), r.own.begin(), r.own.end());
            if (rule != parsed.rules.end()) own.insert(own.end(), rule->second.own.begin(), rule->second.own.end());
            parsed.variables.swap(variables);
            automatic(parsed, target, "", {});
            std::vector<std::string> sets = parsed.global;
            for (const auto& a : own) {
                assignment(a.name, a.op, a.value, sets);
                if ((a.name == "TZ" || a.name == "LC_ALL") && a.op == "?") continue;
                std::string& value = parsed.variables[a.name];
                if (a.op == "+") value += " " + a.value;
                else if (a.op != "?" || value.empty()) value = a.value;
            }
            for (const auto& s : sets) command(settled(expand(s, parsed)), dir, where);
            const auto here = parsed.variables;
            for (auto& r : todo) {
                if (std::string needs = joined(r.needs); needs.find('$') != std::string::npos && parsed.rules.count(".SECONDEXPANSION")) {
                    automatic(parsed, target, r.stem, {});
                    for (size_t at = 0; (at = needs.find("$$", at)) != std::string::npos; ++at) needs.erase(at, 1);
                    r.needs = split(expand(needs, parsed), " \t\n");
                }
                for (const auto& n : r.needs) visit(n, here, depth + 1);
            }
            const auto handed = variables_;
            if (std::any_of(todo.begin(), todo.end(), [](const Rule& r) { return !r.recipe.empty(); }))
                for (const auto& [name, value] : here)
                    if (parsed.exported.count(name) || parsed.exported.count("*") || handed.count(name)) {
                        const std::string is = expand(value, parsed);
                        variables_.put(name, !is.empty() && is[0] <= unknown_files_ && std::all_of(is.begin(), is.end(), is_unknown) ? std::string(1, unknown_) : settled(is));
                    }
            for (const auto& r : todo) {
                automatic(parsed, target, r.stem, r.needs);
                for (const auto& line : r.recipe) {
                    std::string text = expand(line, parsed);
                    for (size_t at = 0; (at = text.find("$$", at)) != std::string::npos; ++at) text.erase(at, 1);
                    // A variable made with "define" can hold several lines.
                    for (auto one : split(text, "\n")) {
                        one = trimmed(one);
                        command(with_folders(one.substr(std::min(one.find_first_not_of("@-+ "), one.size()))), dir, where);
                    }
                }
            }
            parsed.variables.swap(variables);
            variables_ = handed;
        };
        const auto given = given_;
        for (const auto& name : parsed.fixed) given_[name] = parsed.variables[name];
        targets.insert(targets.begin(), file.string());  // make starts with its own file, and "%: x" fits that too
        const auto all = parsed.variables;
        for (const auto& t : targets) visit(t, all, 0);
        given_ = given;
        if (parsed.expanded > most_expanded_)  // too much to read to the end
            for (const auto& name : parsed.named) pin(name, dir / file);
    }

    // ---- tox

    void tox(const Words& words, const fs::path& dir) {
        std::vector<std::string> chosen;
        fs::path file;
        tox_ = {};
        tox_.from = dir;
        tox_.behind = behind_sign(words);
        static const std::set<std::string> verbs = {"run", "r", "run-parallel", "p", "legacy", "le", "list", "l", "config", "c", "devenv", "d", "depends", "de", "quickstart", "q", "exec", "e", "schema"};
        const bool sign = std::find(words.begin(), words.end(), "--") != words.end();
        for (size_t i = 0; i < words.size() && words[i] != "--"; ++i) {
            const std::string& w = words[i];
            auto next = [&](Words& into) {
                while (i + 1 < words.size() && words[i + 1][0] != '-') into.push_back(words[++i]);
            };
            if (w == "-e" && i + 1 < words.size()) chosen = expand_braces(words[++i]);
            else if (w.rfind("-e", 0) == 0 && w.size() > 2) chosen = expand_braces(w.substr(2));
            else if ((w == "-c" || w == "--conf") && i + 1 < words.size()) file = dir / words[++i];
            else if (w == "-m") next(tox_.labels);
            else if ((w == "-x" || w == "--override") && i + 1 < words.size()) {
                tox_.over.push_back(words[++i]);
                while (i + 1 < words.size() && words[i + 1][0] != '-' && words[i + 1].find("env") != 0 && words[i + 1] != "tox") tox_.over.back() += " " + words[++i];
                // Without its quotes the value is several words.
                while (i + 2 < words.size() && tox_.over.back().find('=') != std::string::npos && !sign) tox_.over.back() += " " + words[++i];
                if (i + 1 < words.size() && words[i + 1] != "--" && !sign) tox_.over.back() += " " + words[++i];
            } else if (one_of_these(w, {"-f", "--workdir", "--work-dir", "--root", "--result-json", "--hashseed", "--installpkg", "--skip-env", "--runner", "--default-runner", "--index-url", "-i", "--develop-pkg"})) ++i;
            else if (w[0] != '-' && (tox_.exec = i == 0 && (w == "exec" || w == "e"), !(i == 0 && verbs.count(w))) && !sign) tox_.behind.push_back(w);  // before version 4
        }
        if (chosen.empty()) chosen = expand_braces(variable("TOXENV"));
        if (tox_.exec) return command(joined(tox_.behind), dir, "");
        tox_.all = std::count(chosen.begin(), chosen.end(), "ALL") > 0;
        if (tox_.all) chosen.clear();
        // The first of these that has settings for tox
        std::error_code ec;
        const fs::path in = file.empty() ? dir : file;
        if (file.empty() || fs::is_directory(file, ec)) {
            file = is_file(in / "tox.ini") ? in / "tox.ini" : fs::path();
            if (const std::string cfg = read_text(in / "setup.cfg"); file.empty() && (cfg.find("[testenv") != std::string::npos || cfg.find("[tox:tox]") != std::string::npos)) file = in / "setup.cfg";
            if (file.empty() && !parse_toml(read_text(in / "pyproject.toml"))["tool"]["tox"].null) file = in / "pyproject.toml";
            if (file.empty()) file = in / "tox.toml";
        }
        std::string whole = file.string();
        for (const auto& e : chosen) whole += " " + e;
        whole += "\n" + joined(tox_.behind) + "\n" + joined(tox_.over) + joined(tox_.labels) + dir.string();
        if (!is_file(file) || !once(whole)) return;
        const std::string text = read_text(file);
        if (!ends_with(file.string(), ".toml")) return tox_ini(text, chosen, file);
        const Json all = parse_toml(text);
        const Json& settings = file.filename() == "pyproject.toml" ? all["tool"]["tox"] : all;
        if (const std::string& ini = settings["legacy_tox_ini"].text; !ini.empty()) return tox_ini(ini, chosen, file);
        tox_toml(settings, chosen, file);
    }

    // What the command line of tox says
    struct Tox {
        fs::path from;
        Words behind, over, labels;
        bool all = false, exec = false;
    };

    // One command of tox with all it stands for
    std::string tox_command(std::string line, const std::string& env, const fs::path& folder, const fs::path& file, const std::map<std::string, std::string>& set, const std::function<std::optional<std::string>(const std::string&, const std::string&)>& other) {
        while (line.rfind("- ", 0) == 0 || line.rfind("! ", 0) == 0) line = trimmed(line.substr(2));
        Words given = tox_.behind;
        if (folder.lexically_normal() != tox_.from.lexically_normal())
            for (auto& g : given)
                if (g[0] != '-' && is_there(tox_.from / g)) g = (tox_.from / g).lexically_normal().string();
        for (size_t at; (at = line.find("[]")) != std::string::npos;) line.replace(at, 2, "{posargs}");
        return filled_braces(line, [&](const std::string& name, const std::string& rest) -> std::optional<std::string> {
            if (name == "posargs") return given.empty() ? rest : joined(given);
            if (name == "envname" || name == "env_name") return env;
            if (name == "toxinidir" || name == "tox_root") return folder_of(file).string();
            if (name == "/") return "/";
            if (name == "env") {
                const size_t colon = rest.find(':');
                const auto own = set.find(rest.substr(0, colon));
                const std::string is = own != set.end() ? own->second : variable(rest.substr(0, colon));
                return is.empty() && colon != std::string::npos ? rest.substr(colon + 1) : is;
            }
            return other(name, rest);
        });
    }

    void tox_environment(const std::string& name) {
        if (name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-") == std::string::npos && found.tox.size() < 200) found.tox.push_back(name);
    }

    static fs::path tox_folder(std::string text, const fs::path& file) {
        for (const std::string own : {"{toxinidir}", "{tox_root}"})
            for (size_t at; (at = text.find(own)) != std::string::npos;) text.replace(at, own.size(), folder_of(file).string());
        return text.find('{') == std::string::npos ? (folder_of(file) / text).lexically_normal() : folder_of(file);
    }

    // One line of set_env: "TZ=UTC" or "file|x.env"
    void tox_variable(const std::string& line, const fs::path& file) {
        if (line.rfind("file|", 0) == 0) return dotenv(tox_folder(trimmed(line.substr(5)), file));
        for (const std::string name : {"TZ", "LC_ALL"}) {
            if (line.rfind(name, 0) != 0) continue;
            const std::string rest = trimmed(line.substr(name.size()));
            if (!rest.empty() && rest[0] == '=' && rest.find("{env:" + name) == std::string::npos) pin(name, file);
        }
    }

    // "py312,py313-a: TZ=UTC" is for some environments only. False if this is none of them. Takes the condition away.
    static bool tox_condition(std::string& line, const std::string& env) {
        const size_t colon = line.find(": ");
        if (colon == std::string::npos || line.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_ {}.,!-") != colon) return true;
        const Words has = split(env, "-");
        bool fits = false;
        for (const auto& one : expand_braces(line.substr(0, colon))) {
            const Words factors = split(one, "-");
            fits |= std::all_of(factors.begin(), factors.end(), [&](const std::string& f) {
                const bool no = f[0] == '!';
                return (std::find(has.begin(), has.end(), no ? f.substr(1) : f) != has.end()) != no;
            });
        }
        line = trimmed(line.substr(colon + 1));
        return fits;
    }

    using IniSections = std::map<std::string, std::map<std::string, Words>>;

    static Words ini_lines(IniSections& sections, const std::string& section, const std::string& key, const std::string& env, int depth = 0) {
        Words out;
        if (depth > 10) return out;
        const auto own = sections.find(section);
        if (own != sections.end() && own->second.count(key)) {
            for (std::string line : own->second[key]) {
                if (line.size() > 8000 || !tox_condition(line, env)) continue;
                static const std::regex other(R"(^\{\[([^\]]+)\](\w+)\}$)");
                std::smatch m;
                if (std::regex_match(line, m, other)) {
                    for (const auto& more : ini_lines(sections, m[1].str(), m[2].str() == "setenv" ? "set_env" : m[2].str(), env, depth + 1)) out.push_back(more);
                } else out.push_back(line);
                if (out.size() > 2000) break;
            }
            return out;
        }
        // An environment takes over whatever its own section does not say.
        if (section == "testenv") return out;
        const Words bases = own != sections.end() && own->second.count("base") ? own->second["base"] : Words{"testenv"};
        for (const auto& line : bases)
            for (const auto& base : split(line, ", "))
                if (out = ini_lines(sections, base, key, env, depth + 1); !out.empty()) return out;
        return out;
    }

    // Lines that end with a backslash go on in the next one.
    static Words whole_lines(const Words& lines) {
        Words out;
        bool more = false;
        for (std::string line : lines) {
            const bool next = line.back() == '\\';
            if (next) line = trimmed(line.substr(0, line.size() - 1));
            if (more) out.back() += " " + line;
            else out.push_back(line);
            more = next;
        }
        return out;
    }

    void tox_ini(const std::string& text, std::vector<std::string> chosen, const fs::path& file) {
        IniSections sections;
        Words now;  // "[testenv:py-{a,b}]" is two sections
        std::string key;
        std::istringstream in(text);
        for (std::string line; std::getline(in, line);) {
            const std::string t = trimmed(line);
            if (t.empty() || t[0] == '#' || t[0] == ';') continue;
            if (line[0] == '[') {
                const std::string name = t.substr(1, t.find(']') - 1);
                now = {name == "tox:tox" ? "tox" : name}, key.clear();
                if (name.rfind("testenv:", 0) == 0 && name.size() < 1000) {
                    now.clear();
                    for (const auto& e : expand_braces(name.substr(8))) now.push_back("testenv:" + e);
                }
            } else if (line[0] == ' ' || line[0] == '\t') {
                for (const auto& s : now)
                    if (!key.empty()) sections[s][key].push_back(t);
            } else if (const size_t at = t.find_first_of("=:"); at != std::string::npos) {
                key = trimmed(t.substr(0, at));
                for (const auto& [old, name] : {std::pair("setenv", "set_env"), std::pair("env_list", "envlist"), std::pair("change_dir", "changedir")})
                    if (key == old) key = name;
                for (const auto& s : now) {
                    Words& lines = sections[s][key];
                    if (const std::string value = trimmed(t.substr(at + 1)); !value.empty()) lines.push_back(value);
                }
            }
        }
        for (const auto& o : tox_.over) {  // -x testenv.set_env=TZ=UTC
            const size_t equals = o.find('='), dot = o.rfind('.', equals);
            if (equals == std::string::npos || dot == std::string::npos) continue;
            const bool more = o[equals - 1] == '+';
            std::string own = trimmed(o.substr(dot + 1, equals - dot - 1 - more));
            if (own == "setenv") own = "set_env";
            Words& lines = sections[o.substr(0, dot)][own];
            if (!more) lines.clear();
            lines.push_back(trimmed(o.substr(equals + 1)));
        }
        if (chosen.empty()) {
            std::string list;
            for (const auto& line : sections["tox"]["envlist"]) list += line + "\n";
            chosen = expand_braces(list);
        }
        if (tox_.all || !tox_.labels.empty())
            for (const auto& [name, values] : sections)
                if (name.rfind("testenv:", 0) == 0 && !std::count(chosen.begin(), chosen.end(), name.substr(8))) chosen.push_back(name.substr(8));
        if (chosen.empty()) chosen.emplace_back("py");
        for (const auto& env : chosen) {
            tox_environment(env);
            auto lines = [&](const std::string& what) { return ini_lines(sections, "testenv:" + env, what, env); };
            if (!tox_.labels.empty() && sections["tox"]["labels"].empty()) {
                const Words own = split(joined(lines("labels")), ", ");
                if (std::none_of(own.begin(), own.end(), [&](const std::string& l) { return std::count(tox_.labels.begin(), tox_.labels.end(), l) > 0; })) continue;
            }
            std::map<std::string, std::string> set;
            for (const auto& line : lines("set_env")) {
                tox_variable(line, file);
                if (const size_t equals = line.find('='); equals != std::string::npos) set[trimmed(line.substr(0, equals))] = trimmed(line.substr(equals + 1));
            }
            for (const auto& line : lines("disallow_pass_env"))
                for (const auto& name : split(line, ", ")) tox_keeps_out(name, file);
            const Words to = lines("changedir");
            const fs::path folder = tox_folder(to.empty() ? "" : to[0], file);
            // {[other]key} in a line
            const auto other = [&](const std::string& name, const std::string&) -> std::optional<std::string> {
                const size_t close = name.find(']');
                if (name[0] != '[' || close == std::string::npos) return std::nullopt;
                return joined(ini_lines(sections, name.substr(1, close - 1), name.substr(close + 1), env));
            };
            const auto before = variables_;
            for (const auto& [name, value] : set) variables_.put(name, value);
            for (const char* key : {"commands_pre", "commands", "commands_post"})
                for (const auto& line : whole_lines(lines(key))) command(tox_command(line, env, folder, file, set, other), folder, shown(file));
            variables_ = before;
        }
    }

    void tox_keeps_out(const std::string& name, const fs::path& file) {
        for (const char* n : {"TZ", "LC_ALL"})
            if (fits_glob(n, name)) pin(n, file);
    }

    // ---- tox.toml, and [tool.tox] in pyproject.toml

    static const Json& toml_at(const Json& all, const Words& path) {
        const Json* at = &all;
        for (const auto& p : path) at = &(*at)[p];
        return *at;
    }

    // What an environment says, or those it is based on
    static const Json& tox_value(const Json& all, const Json& env, const std::string& key, int depth = 0) {
        if (!env[key].null || depth > 10) return env[key];
        if (&env == &all["env_run_base"]) return env[key];
        const Words bases = env["base"].null ? Words{"env_run_base"} : texts(env["base"]);
        for (const auto& base : bases) {
            const Json& value = tox_value(all, base == "env_run_base" ? all[base] : all["env"][base], key, depth + 1);
            if (!value.null) return value;
        }
        return all["no such key"];
    }

    // ["pytest", { replace = "posargs", default = ["tests"], extend = true }] as one line
    std::string tox_words(const Json& all, const Json& value, const std::map<std::string, std::string>& set, int depth) const {
        if (value.inside.empty() || depth > 10) return value.text;
        const std::string& kind = value["replace"].text;
        auto of = [&](const Json& one) { return one.null ? "" : tox_words(all, one, set, depth + 1); };
        if (kind == "posargs") return tox_.behind.empty() ? of(value["default"]) : joined(tox_.behind);
        if (kind == "env") {
            const auto own = set.find(value["name"].text);
            const std::string is = own != set.end() ? own->second : variable(value["name"].text);
            return is.empty() ? of(value["default"]) : is;
        }
        if (kind == "ref") return of(!value["of"].null ? toml_at(all, texts(value["of"])) : all["env"][value["env"].text][value["key"].text]);
        if (kind == "if") return of(value["then"]) + " " + of(value["else"]);
        if (!kind.empty()) return std::string(1, unknown_);
        std::string out;
        for (const auto& [name, one] : value.inside) out += of(one) + " ";
        return out;
    }

    void tox_toml(const Json& all, std::vector<std::string> chosen, const fs::path& file) {
        if (tox_.all || !tox_.labels.empty())
            for (const auto& [name, table] : all["env"].inside) chosen.push_back(name);
        if (chosen.empty())
            for (const auto& [none, e] : all["env_list"].inside) {
                if (!e.text.empty()) chosen.push_back(e.text);
                else  // { product = [...] } makes names, which can be any of those with a table
                    for (const auto& [name, table] : all["env"].inside) chosen.push_back(name);
            }
        if (chosen.empty()) chosen.emplace_back("py");
        for (const char* kind : {"env", "env_base"})
            for (const auto& [name, table] : all[kind].inside)
                if (!table["pass_env"].null) tox_environment(name);  // others can be based on it
        for (const auto& name : chosen) {
            tox_environment(name);
            const Json* env = &all["env"][name];
            for (const auto& [base, table] : all["env_base"].inside)
                if (env->null && name.rfind(base + "-", 0) == 0) env = &table;
            tox_set_env(all, tox_value(all, *env, "set_env"), file, 0);
            for (const auto& out : texts(tox_value(all, *env, "disallow_pass_env"))) tox_keeps_out(out, file);
            const fs::path folder = tox_folder(tox_value(all, *env, "change_dir").text, file);
            std::map<std::string, std::string> set;
            for (const auto& [own, value] : tox_value(all, *env, "set_env").inside) set[own] = value.text;
            const auto before = variables_;
            for (const auto& [own, value] : set) variables_.put(own, value);
            for (const char* key : {"commands_pre", "commands", "commands_post"})
                for (const auto& [none, line] : tox_value(all, *env, key).inside) command(tox_command(line.text.empty() ? tox_words(all, line, set, 0) : line.text, name, folder, file, set, [](const std::string&, const std::string&) { return std::nullopt; }), folder, shown(file));
            variables_ = before;
        }
    }

    // { TZ = "UTC" }, a list of such tables, "TZ=UTC", { file = "x.env" } or { replace = "ref", of = ["env", "x", "set_env"] }
    void tox_set_env(const Json& all, const Json& value, const fs::path& file, int depth) {
        if (depth > 10) return;
        if (!value.text.empty()) return each_line(value.text, [&](const std::string& line, size_t) { tox_variable(line, file); });
        if (value["replace"].text == "ref") {
            const Words path = texts(value["of"]);
            return tox_set_env(all, toml_at(all, path), file, depth + 1);
        }
        if (!value["file"].text.empty()) dotenv(tox_folder(value["file"].text, file));
        for (const auto& [name, one] : value.inside) {
            if (name.empty()) tox_set_env(all, one, file, depth + 1);
            if (name != "TZ" && name != "LC_ALL") continue;
            // { replace = "env", name = "TZ", default = "UTC" } keeps ours.
            if (!(one["replace"].text == "env" && one["name"].text == name) && one.text.find("{env:" + name) == std::string::npos) pin(name, file);
        }
    }

    fs::path base_;
    Names variables_;  // A=1 in front of the command, and what was exported before
    std::map<std::string, std::string> given_;      // A=1 behind make, which goes to every make below too
    std::string django_settings_;  // DJANGO_SETTINGS_MODULE=... in front of the command
    static constexpr size_t many_ = 10000, most_ = 60000;  // from there on the ways through a script are put together sooner, and then each function runs once
    size_t steps_ = 0;                      // commands of the shell that were followed
    Tox tox_;
    std::map<size_t, bool> started_;  // the commands so far, and whether they start something
    std::map<std::string, ShellFunction> functions_;  // of the shell that is read right now
    Words printed_;                                   // the commands in $( )
    static constexpr size_t kept_ = 20000000;
    size_t read_size_ = 0;
    std::unordered_map<std::string, Commands> read_;      // texts for the shell, up to kept_ characters
    std::map<std::string, Commands> read_files_;
    std::unordered_map<const Words*, Commands> bodies_;  // of functions, by where they start in read_
    std::optional<Words> handed_;                      // the arguments of a script that is about to be read
    std::map<std::string, size_t> script_runs_;
    std::string way_;  // the variables that a task got
    int tasks_ = 0;
    std::set<std::string> done_;
    int depth_ = 0;  // how many commands led to this one
    Words only_projects_;  // vitest --project
    NxRun nx_;
    bool walking_ = false;  // through all that could be a project
    Words programs_;  // that run right now
    size_t all_programs_ = 0;
    bool walked_ = false;  // through the project, for these two:
    std::vector<fs::path> env_files_;                          // those with a TZ or LC_ALL
    std::vector<std::pair<std::string, fs::path>> sources_;  // the language, and the file
    Words scripts_;                                            // those of JavaScript
    std::set<std::string> judged_;                             // the files with tests that were looked at
    JsFiles js_;
    struct VitestConfig {
        fs::path file, root;
        std::string text;
    };
    std::vector<VitestConfig> vitest_;  // those that this command reads
    std::map<fs::path, bool> folders_;  // those of the project that tests can start in, and whether there is a Makefile
    fs::path cwd_;                                             // where the test tool starts
    fs::path top_;         // the folder of the configuration that the command starts with
    std::map<std::string, std::unique_ptr<Json>> read_json_;  // Preset points into these
};

}  // namespace

Pinned pinned_by_files(const std::vector<std::string>& cmd, const fs::path& dir) {
    // "sh -c 'cd app && npm test'" arrives as one argument, so all of it is read as one text.
    std::string text;
    for (const auto& arg : cmd) text += without_signs(arg) + " ";
    Pinned found;
    with_deep_stack([&] {
        Follower follower(dir);
        follower.command(text, dir, "");
        found = std::move(follower.found);
    });
    return found;
}

}  // namespace rse
