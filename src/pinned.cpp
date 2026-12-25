// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include <algorithm>
#include <cctype>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <regex>
#include <set>
#include <sstream>

#include "find_command.hpp"
#include "json.hpp"
#include "settings.hpp"

namespace fs = std::filesystem;

namespace rse {
namespace {

std::string read_text(const fs::path& p) {
    std::error_code ec;
    if (!fs::is_regular_file(p, ec) || fs::file_size(p, ec) > (1u << 20)) return {};
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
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
        if (c == '\'' || c == '"') continue;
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
    std::string out;
    for (size_t i = 0; i < glob.size(); ++i) {
        if (glob.compare(i, 2, "**") == 0) out += ".*", ++i;
        else if (glob[i] == '*') out += "[^/]*";
        else if (glob[i] == '{') out += "(?:";
        else if (glob[i] == '}') out += ")";
        else if (glob[i] == ',') out += "|";
        else if (std::isalnum(static_cast<unsigned char>(glob[i])) || glob[i] == '/' || glob[i] == '_') out += glob[i];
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

class Follower {
public:
    explicit Follower(fs::path dir) : base_(std::move(dir)) {}

    // `file` is where the text stands, or empty for the command itself.
    void command(const std::string& text, fs::path dir, const std::string& file) {
        // A noxfile.py can start nox again, and a script itself.
        if (depth_ > 40 || !once(dir.string() + "\n" + file + "\n" + text)) return;
        ++depth_;
        follow(text, dir, file);
        --depth_;
    }

    Pinned found;

private:
    void follow(const std::string& text, fs::path dir, const std::string& file) {
        if (!file.empty()) {
            const Pinned here = pinned_by_command({text}, false);
            if (!here.zone.empty()) found.zone = file;
            if (!here.language.empty()) found.language = file;
            look_for_bun(text);
        }
        for (const Words& words : commands_in(text)) {
            django_settings_.clear();
            // export $(cat .env | xargs)
            for (size_t i = 1; i + 1 < words.size(); ++i)
                if (words[i].rfind("$(", 0) == 0 && (words[i - 1] == "export" || words[i - 1] == "env"))
                    for (size_t j = i + 1; j < words.size(); ++j)
                        if (base_name(words[j]).rfind(".env", 0) == 0) dotenv(dir / words[j]);
            for (size_t i = 0; i < words.size(); ++i) {
                if (words[i].rfind("DJANGO_SETTINGS_MODULE=", 0) == 0) django_settings_ = words[i].substr(23);
                if (words[i] == "cd" && i + 1 < words.size()) dir = (dir / words[i + 1]).lexically_normal();  // also as "sh -c cd"
                if (start(words, i, dir) || !in_front(words[i])) break;
            }
        }
    }

    std::string shown(const fs::path& p) const { return p.lexically_normal().lexically_relative(base_.lexically_normal()).string(); }
    bool once(const std::string& what) { return done_.insert(what).second; }

    void look_for_bun(const std::string& text) {
        static const std::regex bun(R"((^|[\s;&|(])bun(\s+-\S+)*\s+test\b)");
        found.bun |= std::regex_search(text, bun);
    }

    // `name` is TZ or LC_ALL
    void pin(const std::string& name, const fs::path& file) { (name == "TZ" ? found.zone : found.language) = shown(file); }

    // Words that can stand before the tool, as in "cross-env A=1 npx jest" and "python -m tox".
    static bool in_front(const std::string& word) {
        if (word[0] == '-' || word.find('=') != std::string::npos) return true;
        const std::string w = base_name(word);
        if (w.rfind("python", 0) == 0) return true;
        for (const char* n : {"env", "cross-env", "npx", "bunx", "pnpx", "exec", "dlx", "sh", "bash", "sudo", "time", "nice", "command", "node", "nyc", "c8",
                              "coverage", "poetry", "uv", "uvx", "pipx", "hatch", "pdm", "pipenv", "run", "corepack", "xvfb-run", "php", "bundle", "if", "then", "else", "do", "!"})
            if (w == n) return true;
        return false;
    }

    // Goes on with what this word starts. False if it is none of the tools below.
    bool start(const Words& words, size_t i, const fs::path& dir) {
        const std::string tool = base_name(words[i]);
        const Words rest(words.begin() + static_cast<long>(i) + 1, words.end());
        if (tool == "node" && rest.size() > 1 && rest[0] == "--run") return script(dir, rest[1]), true;
        if (tool == "npm" || tool == "pnpm" || tool == "yarn" || tool == "bun") return package_manager(tool, rest, dir), true;
        if (tool == "npm-run-all" || tool == "run-s" || tool == "run-p") {
            for (const auto& w : rest)
                if (w[0] != '-') script(dir, w);
            return true;
        }
        if (tool == "nx") return nx(rest, dir), true;
        if (tool == "lerna" || tool == "turbo") return tasks(rest, dir), true;
        if (tool == "jest" || tool == "vitest") return test_config(tool, rest, dir), true;
        if (tool == "make" || tool == "gmake") return make(rest, dir), true;
        if (tool == "tox") return tox(rest, dir), true;
        if (tool == "pytest" || tool == "py.test") return pytest(rest, dir), true;
        if (tool == "unittest") return python_file(dir / "tests/__init__.py"), true;
        if ((tool == "manage.py" || tool == "django-admin") && !rest.empty() && rest[0] == "test") return django(rest, dir / words[i], dir), true;
        // runtests.py, as many libraries for Django have
        if (ends_with(tool, ".py") && tool != "manage.py" && read_text(dir / words[i]).find("DJANGO_SETTINGS_MODULE") != std::string::npos) return django(rest, dir / words[i], dir), true;
        if (tool == "composer") return composer(rest, dir), true;
        if (tool == "phpunit" || tool == "pest" || tool == "paratest" || (tool == "artisan" && !rest.empty() && rest[0] == "test")) return phpunit(rest, dir), true;
        if (tool == "rspec" || tool == "rake" || (tool == "rails" && !rest.empty() && rest[0].rfind("test", 0) == 0)) return ruby(tool, dir), true;
        if (tool == "mocha" || tool == "_mocha") return mocha(rest, dir), true;
        if ((tool == "node" || tool == "tsx") && std::find(rest.begin(), rest.end(), "--test") != rest.end()) return loaded_first(rest, dir), true;
        if ((tool == "go" && !rest.empty() && rest[0] == "test") || tool == "gotestsum") return go(rest, dir), true;
        if (tool == "ctest") return ctest(rest, dir), true;
        if (tool == "meson" && !rest.empty() && rest[0] == "test") return meson(rest, dir), true;
        if (tool == "cmake" || tool == "ninja") return build_tool(tool, rest, dir), true;
        if (tool == "cargo") return cargo(dir), true;
        if (tool == "nox") return nox(rest, dir), true;
        if (tool == "just") return just(rest, dir), true;
        if (tool == "Rscript" || tool == "R") return testthat(rest, dir), true;
        if ((words[i] == "." || words[i] == "source") && !rest.empty()) return sourced(dir / rest[0], dir), true;
        if (tool == "pipenv" && pipenv(rest, dir)) return true;
        if (words[i].find('=') == std::string::npos && words[i][0] != '-') return shell_script(dir / words[i], dir);
        return false;
    }

    // ---- package.json

    // False when there is no such script. npm-run-all takes "test:*".
    bool script(const fs::path& dir, const std::string& name) {
        const size_t star = name.find('*');
        bool any = false;
        for (const auto& [key, body] : package_scripts(read_text(dir / "package.json"))) {
            if (star == std::string::npos ? key != name : key.rfind(name.substr(0, star), 0) != 0) continue;
            any = true;
            if (once((dir / "package.json").string() + " " + key)) command(body, dir, shown(dir / "package.json"));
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

    void everywhere(const fs::path& dir, const std::string& which, const std::string& name) {
        for (const auto& p : packages(dir, which)) script(p, name);
    }

    void package_manager(const std::string& tool, const Words& words, fs::path dir) {
        const bool npm = tool == "npm";
        bool several = false, run = false, only_one = false;
        std::vector<std::string> which, plain;
        size_t rest = words.size();
        for (size_t i = 0; i < words.size() && words[i] != "--"; ++i) {
            const std::string& w = words[i];
            const size_t equals = w.find('=');
            const std::string option = w.substr(0, equals);
            auto value = [&]() -> std::string { return equals != std::string::npos ? w.substr(equals + 1) : i + 1 < words.size() ? words[++i] : ""; };
            if (option == "--prefix" || option == "-C" || option == "--cwd" || option == "--dir") dir = (dir / value()).lexically_normal();
            else if (option == "-w" && !npm) continue;  // the root, for pnpm
            else if (option == "-w" || option == "--workspace" || option == "--filter" || option == "-F") several = true, which.push_back(value());
            else if (w == "-ws" || w == "--workspaces" || w == "-r" || w == "--recursive") several = true;
            else if (w[0] == '-') continue;
            else if (plain.empty() && !run && (w == "run" || w == "run-script")) run = true;
            else if (plain.empty() && !run && tool == "yarn" && w == "workspaces") several = true;
            else if (plain.empty() && !run && tool == "yarn" && w == "workspace") several = only_one = true, which.push_back(value());
            else if (plain.empty() && several && !only_one && (w == "foreach" || w == "recursive")) continue;
            else if (plain.empty() && !run && !npm && w == "recursive") several = true;
            else {
                if (plain.empty()) rest = i;
                plain.push_back(w);
            }
        }
        if (plain.empty()) return;
        std::string name = plain[0];
        if (!run && (name == "t" || name == "tst") && (npm || tool == "pnpm")) name = "test";
        if (!run && (npm ? name != "test" && name != "exec" : tool == "bun" && name == "test" && !several)) return;  // "bun test" runs no script
        if (several) {
            if (which.empty()) which.emplace_back();
            for (const auto& one : which) everywhere(dir, one.find_first_of("*!.[{^") == std::string::npos || one.rfind("./", 0) == 0 ? one : "", name);
        } else if (!script(dir, name) && !run) {
            // "yarn jest" and "npm exec jest" start the program of that name.
            const size_t from = name == "exec" ? rest + 1 : rest;
            for (size_t i = from; i < words.size(); ++i) {
                if (words[i][0] == '-') continue;
                const std::string program = base_name(words[i]);
                if (program != "npm" && program != "pnpm" && program != "yarn" && program != "bun") start(words, i, dir);
                break;
            }
        }
    }

    // lerna run test, turbo run test lint
    void tasks(const Words& words, const fs::path& dir) {
        std::vector<std::string> names;
        bool verb = false;
        for (size_t i = 0; i < words.size() && words[i] != "--"; ++i) {
            const std::string& w = words[i];
            const size_t equals = w.find('=');
            const std::string option = w.substr(0, equals);
            if (option == "--filter" || option == "-F" || option == "--scope") {
                if (equals == std::string::npos) ++i;
            } else if (w[0] == '-') {
                continue;
            } else if (!verb && w == "run") {
                verb = true;
            } else names.push_back(w);
        }
        for (const auto& n : names) everywhere(dir, "", n);
    }

    // ---- Nx

    struct NxProject {
        fs::path folder, file;
        std::string name;
        Json targets;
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
            out.push_back({folder, folder / (own ? "project.json" : "package.json"), name, own ? project["targets"] : package["nx"]["targets"]});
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
        Words targets, wanted, without;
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
            } else if (w[0] == '-') continue;
            else if (verb.empty()) verb = w;
            else if (verb == "run") {
                const Words parts = split(w, ":");
                wanted.push_back(parts[0]);
                if (parts.size() > 1) targets.push_back(parts[1]);
                if (parts.size() > 2) configuration = parts[2];
            } else if (verb != "run-many" && verb != "affected" && wanted.empty()) wanted.push_back(w);
        }
        const bool many = verb == "run-many" || verb == "affected";
        if (!many && verb != "run" && !verb.empty()) targets = {verb};

        fs::path root = dir.lexically_normal();
        while (!is_file(root / "nx.json") && root != root.parent_path()) root = root.parent_path();
        if (!is_file(root / "nx.json")) root = dir;
        const Json settings = parse_json(read_text(root / "nx.json"));
        const std::vector<NxProject> all = nx_projects(root);
        auto fits = [&](const NxProject& p, const std::string& n) {
            return fits_glob(p.name, n) || (p.name.size() > n.size() && ends_with(p.name, "/" + n)) || p.folder.lexically_relative(root).string() == n;
        };
        // Without a name it is the project of this folder.
        const auto here = std::find_if(all.begin(), all.end(), [&](const NxProject& p) { return p.folder.lexically_normal() == dir.lexically_normal(); });
        for (const auto& p : all) {
            const bool in = wanted.empty() ? many || here == all.end() || &*here == &p : std::any_of(wanted.begin(), wanted.end(), [&](const auto& n) { return n.rfind("tag:", 0) == 0 || fits(p, n); });
            if (!in || std::any_of(without.begin(), without.end(), [&](const auto& n) { return fits(p, n); })) continue;
            for (const auto& t : targets) nx_target(settings, root, all, p, t, configuration);
        }
    }

    void nx_target(const Json& settings, const fs::path& root, const std::vector<NxProject>& all, const NxProject& p, const std::string& name, const std::string& asked) {
        if (!once("nx " + p.folder.string() + ":" + name + ":" + asked)) return;
        const Json& target = p.targets[name];
        const Json& by_name = settings["targetDefaults"][name];
        const Json& defaults = by_name.null ? settings["targetDefaults"][target["executor"].text] : by_name;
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

        const auto [environment, set_in] = option("env");
        for (const std::string n : {"TZ", "LC_ALL"})
            if (!(*environment)[n].text.empty()) pin(n, set_in);
        const fs::path cwd = root / filled(option("cwd").first->text);
        bool starts = false;
        auto run = [&](const Json& c, const fs::path& where) {
            const std::string text = !c.text.empty() ? c.text : c["command"].text;
            if (!text.empty()) starts = true, command(filled(text), cwd.lexically_normal(), shown(where));
        };
        run(target["command"], file);
        if (target["command"].null) run(defaults["command"], root / "nx.json");
        for (const char* key : {"command", "commands"}) {
            const auto [value, where] = option(key);
            run(*value, where);
            for (const auto& [index, one] : value->inside)
                if (index.empty()) run(one, where);
        }
        if (executor == "nx:run-script") return void(script(p.folder, option("script").first->text.empty() ? name : option("script").first->text));
        if (starts) return;

        const std::string config = option("jestConfig").first->text + option("configFile").first->text;
        const std::string runner = ends_with(executor, ":jest") ? "jest" : ends_with(executor, ":vitest") || executor == "@nx/vite:test" || executor == "@nx/vitest:test" ? "vitest" : "";
        if (!runner.empty()) {
            if (!config.empty()) return config_file(root / filled(config), (root / filled(config)).parent_path(), runner, 0);
            return config_in(p.folder, runner);
        }
        if (!executor.empty() && executor != "nx:noop") return;
        // A target that does nothing itself stands for those it depends on.
        const Json& needs = !target["dependsOn"].null ? target["dependsOn"] : defaults["dependsOn"];
        if (executor == "nx:noop") {
            for (const auto& [index, need] : needs.inside) {
                const std::string n = need.text.empty() ? need["target"].text : need.text;
                if (n[0] != '^') nx_target(settings, root, all, p, n, asked);
                else
                    for (const auto& other : all)
                        if (&other != &p) nx_target(settings, root, all, other, n.substr(1), asked);
            }
            return;
        }
        if (script(p.folder, name)) return;
        // The plugins make a target from the configuration of the test tool.
        for (const auto& [index, plugin] : settings["plugins"].inside) {
            const std::string which = plugin.text.empty() ? plugin["plugin"].text : plugin.text;
            const bool jest = which == "@nx/jest/plugin" || which == "@nx/jest";
            if (!jest && which != "@nx/vite/plugin" && which != "@nx/vitest" && which != "@nx/vitest/plugin") continue;
            const std::string called = plugin["options"][jest ? "targetName" : "testTargetName"].text;
            if ((called.empty() ? "test" : called) == name) config_in(p.folder, jest ? "jest" : "vitest");
        }
    }

    // ---- Jest and Vitest

    void test_config(const std::string& tool, const Words& words, const fs::path& dir) {
        std::vector<fs::path> files, folders;
        only_projects_.clear();
        for (size_t i = 0; i < words.size(); ++i) {
            const size_t equals = words[i].find('=');
            const std::string option = words[i].substr(0, equals);
            const bool more = i + 1 < words.size();
            const std::string value = equals != std::string::npos ? words[i].substr(equals + 1) : more ? words[i + 1] : "";
            if ((option == "--config" || option == "-c") && !value.empty()) files.push_back(dir / value);
            if (option == "--project" && tool == "vitest") only_projects_.push_back(value);
            if (option == "--projects" && tool == "jest") {
                if (equals != std::string::npos) folders.push_back(dir / value);
                else
                    while (i + 1 < words.size() && words[i + 1][0] != '-') folders.push_back(dir / words[++i]);
            }
        }
        if (files.empty()) config_in(dir, tool);
        for (const auto& f : files) config_file(f, dir, tool, 0);
        for (const auto& f : folders) is_file(f) ? config_file(f, f.parent_path(), tool, 0) : config_in(f, tool);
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
    static bool no_workspace_file(const fs::path& dir) {
        for (fs::path at = dir.lexically_normal();; at = at.parent_path()) {
            if (const std::string text = read_text(at / "node_modules/vitest/package.json"); !text.empty()) return std::atoi(parse_json(text)["version"].text.c_str()) > 3;
            if (at == at.parent_path()) return false;
        }
    }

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

    // The folders and configuration files in "projects: [...]"
    void projects(const std::string& text, const fs::path& dir, const fs::path& root, const std::string& tool) {
        static const std::regex list(R"re((?:\bprojects|\bworkspace)["']?\s*[:=]\s*\[|\bdefineWorkspace\(\s*\[|\bexport default \[)re");
        std::vector<std::string> globs;
        std::smatch m;
        if (std::regex_search(text, m, list)) {
            char quote = 0;
            int depth = 0;
            std::string word;
            for (size_t i = static_cast<size_t>(m.position() + m.length()); i < text.size() && depth >= 0; ++i) {
                const char c = text[i];
                if (quote) {
                    if (c != quote) word += c;
                    else if (quote = 0; depth == 0) globs.push_back(word);
                } else if (c == '"' || c == '\'' || c == '`') quote = c, word.clear();
                else depth += c == '[' || c == '{' || c == '(' ? 1 : c == ']' || c == '}' || c == ')' ? -1 : 0;
            }
        } else if (const Json all = parse_json(text); !all.inside.empty() && all.inside[0].first.empty()) {  // vitest.workspace.json
            for (const auto& [none, one] : all.inside) globs.push_back(one.text);
        }
        if (globs.empty()) return;

        std::vector<std::pair<std::regex, bool>> patterns;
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
            else patterns.emplace_back(folder_pattern(plain), out);
        }
        if (patterns.empty()) return;
        std::vector<fs::path> chosen;
        std::error_code ec;
        for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code entry;
            const std::string name = it->path().filename().string();
            if (it->is_directory(entry) && (it->is_symlink(entry) || name == "node_modules" || name[0] == '.' || it.depth() > 6)) {
                it.disable_recursion_pending();
                continue;
            }
            const std::string path = it->path().lexically_relative(dir).string();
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
        const fs::path folder = file ? at.parent_path() : at;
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
        const std::string raw = read_text(file);
        if (raw.empty() || !once(file.lexically_normal().string())) return;
        std::string text;
        std::istringstream lines(raw);
        for (std::string line; std::getline(lines, line);)
            if (const std::string t = trimmed(line); t.rfind("//", 0) != 0 && t[0] != '*' && t.rfind("/*", 0) != 0) text += t + "\n";

        // Only if it is written without a condition: ||= and "if (!process.env.TZ)" keep what is there.
        static const std::regex assigned(R"re(process\.env(?:\.|\[['"])(TZ|LC_ALL)(?:['"]\])?\s*=(?!=))re");
        static const std::regex stubbed(R"re(stubEnv\(\s*['"](TZ|LC_ALL)['"])re"), listed(R"re((?:^|[\s{,'"])(TZ|LC_ALL)['"]?\s*:\s*['"`])re");
        static const std::regex folder(R"re(\b(root|rootDir)["']?\s*:\s*['"]([^'"\n]{1,300})['"])re");
        const bool config = depth == 0 || text.find("defineConfig") != std::string::npos || text.find("defineProject") != std::string::npos;  // and no setup file
        auto pin = [&](const std::string& name) { (name == "TZ" ? found.zone : found.language) = shown(file); };
        std::istringstream clean(text);
        for (std::string line; std::getline(clean, line);) {
            std::smatch m;
            if (std::regex_search(line, m, assigned)) {
                const std::string own = "env." + m[1].str(), before = m.prefix().str(), after = m.suffix().str();  // not "(.*)", which a minified file is too long for
                if (after.find(own) == std::string::npos && before.find(own) == std::string::npos) pin(m[1].str());
            } else if (tool == "vitest" && (std::regex_search(line, m, stubbed) || (config && std::regex_search(line, m, listed) && line.find("process.env.") == std::string::npos))) {
                pin(m[1].str());
            }
        }
        if (tool != "jest" && tool != "vitest") return follow_strings(text, file.parent_path(), root, tool, depth);
        if (depth == 0) projects(text, file.parent_path(), root, tool);
        if (tool == "jest") text = without_setup_files(text);
        follow_strings(text, file.parent_path(), root, tool, depth);
        // A project in the list can have a folder of its own.
        for (std::sregex_iterator it(text.begin(), text.end(), folder), end; it != end && depth == 0; ++it)
            if (const fs::path at = (file.parent_path() / (*it)[2].str()).lexically_normal(); at != file.parent_path().lexically_normal()) follow_strings(text, at, at, tool, depth);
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

    void mocha(const Words& words, const fs::path& dir) {
        loaded_first(words, dir);
        std::string text = part_of("mocha", read_text(dir / "package.json"));
        for (const char* end : {"js", "cjs", "yaml", "yml", "jsonc", "json"}) text += read_text(dir / (std::string(".mocharc.") + end)) + "\n";
        for (const auto& name : split(text, " \t\r\n\"'`,:[]{}()")) loaded(name, dir);
    }

    // ---- shell scripts

    bool shell_script(const fs::path& file, const fs::path& dir) {
        if (!is_file(file)) return false;
        std::string text = read_text(file);
        const std::string first = text.substr(0, std::min<size_t>(text.find('\n'), 200));
        static const std::regex shell(R"(^#!.*\b(?:ba|da|k|z)?sh\b.*$)");
        if (first.rfind("#!", 0) == 0 ? !std::regex_match(first, shell) : !ends_with(file.string(), ".sh")) return false;
        if (!once(file.lexically_normal().string())) return true;
        for (const char* own : {"$(dirname \"$0\")", "$(dirname $0)", "$(dirname \"${BASH_SOURCE[0]}\")", "$(dirname ${BASH_SOURCE[0]})", "$(dirname \"$BASH_SOURCE\")"})
            for (size_t at; (at = text.find(own)) != std::string::npos;) text.replace(at, std::string(own).size(), file.parent_path().string());
        shell_text(text, dir, shown(file));
        return true;
    }

    // ". ./.env" changes TZ even without "export", because the TZ we set is exported.
    void sourced(const fs::path& file, const fs::path& dir) {
        if (is_file(file) && once(file.lexically_normal().string())) shell_text(read_text(file), dir, shown(file));
    }

    // `where` is the file to name in the report.
    void shell_text(std::string text, const fs::path& dir, const std::string& where) {
        for (size_t at; (at = text.find("\\\n")) != std::string::npos;) text.replace(at, 2, " ");

        std::string kept_out;
        bool asks = false;  // inside an "if" that looks at the TZ we set
        each_line(text, [&](const std::string& line, size_t) {
            kept_out += line + "\n";
            if (line.rfind("if ", 0) == 0 && line.find("TZ") != std::string::npos) asks = true;
            if (!asks)
                for (const Words& words : commands_in(line)) {
                    std::string all, program;
                    for (const auto& w : words) {
                        all += w + " ";
                        if (program.empty() && w.find('=') == std::string::npos && w[0] != '-' && !in_front(w) && w != "export" && w != "declare" && w != "unset") program = base_name(w);
                    }
                    // "TZ=UTC date" changes nothing for the tests.
                    bool other = false;
                    for (const char* n : {"date", "git", "touch", "echo", "printf", "tar", "ls", "find", "cp"}) other |= program == n;
                    const Pinned here = other ? Pinned{} : pinned_by_command({all}, false);
                    if (!here.zone.empty()) found.zone = where;
                    if (!here.language.empty()) found.language = where;
                }
            if (line == "fi" || ends_with(line, " fi") || ends_with(line, ";fi")) asks = false;
        });
        look_for_bun(kept_out);
        command(kept_out, dir, "");
    }

    void dotenv(const fs::path& file) {
        each_line(read_text(file), [&](std::string line, size_t) {
            if (line.rfind("export ", 0) == 0) line = trimmed(line.substr(7));
            const size_t equals = line.find('=');
            if (equals == std::string::npos) return;
            const std::string name = trimmed(line.substr(0, equals)), value = trimmed(line.substr(equals + 1));
            if ((name == "TZ" || name == "LC_ALL") && !value.empty() && value.find("$" + name) == std::string::npos && value.find("${" + name) == std::string::npos) pin(name, file);
        });
    }

    // ---- just

    struct Recipe {
        std::vector<std::string> needs, lines;
        std::set<std::string> sets;  // [env("TZ", "UTC")] and "test $TZ='UTC':"
    };
    struct Justfile {
        std::map<std::string, std::string> variables;
        std::map<std::string, Recipe> recipes;
        std::map<std::string, std::string> aliases, settings;
        std::map<std::string, std::vector<fs::path>> modules;  // where the source of each can be
        std::set<std::string> exported, unexported;
        std::string first;
    };

    // env("TZ", "UTC") and the older env_var_or_default(). Not "America/Denver".
    static bool asks_env(const std::string& s) { return s.find("env(") != std::string::npos || s.find("env_var") != std::string::npos; }

    // The colon after the parameters of a recipe, as in "test x=':': foo::build"
    static size_t colon_of(const std::string& line) {
        char quote = 0;
        for (size_t i = 0; i < line.size(); ++i) {
            if (quote) {
                if (line[i] == quote) quote = 0;
            } else if (line[i] == '"' || line[i] == '\'') quote = line[i];
            else if (line[i] == ':') return i;
        }
        return std::string::npos;
    }

    static std::string unquoted(const std::string& s) {
        return s.size() > 1 && (s[0] == '"' || s[0] == '\'') && s.back() == s[0] ? s.substr(1, s.size() - 2) : s;
    }

    void read_justfile(const fs::path& file, Justfile& into, int depth) {
        static const std::regex assigned(R"re(^(export\s+|alias\s+|set\s+)?([\w-]+)\s*:=\s*(.*)$)re"), flag(R"re(^(set|unexport)\s+([\w-]+)$)re");
        static const std::regex attribute(R"re(\benv\(\s*['"](TZ|LC_ALL)['"])re"), parameter(R"re(\$(TZ|LC_ALL)\s*=\s*([^:]*))re");
        static const std::regex module(R"re(^mod\??\s+([\w-]+)(\s+x?["'][^"']+["'])?\s*(?:#.*)?$)re");
        std::istringstream in(read_text(file));
        Recipe* current = nullptr;
        std::set<std::string> attributes;
        for (std::string line; std::getline(in, line);) {
            const std::string t = trimmed(line);
            if (t.empty() || t.size() > 4000) continue;
            if (line[0] == ' ' || line[0] == '\t') {
                if (current) current->lines.push_back(t);
                continue;
            }
            current = nullptr;
            std::smatch m;
            if (t[0] == '#') continue;
            if (t[0] == '[') {
                if (std::regex_search(t, m, attribute)) attributes.insert(m[1].str());
            } else if (std::regex_match(t, m, flag)) {
                if (m[1] == "set") into.settings[m[2].str()] = "true";
                else into.unexported.insert(m[2].str());
            } else if (std::regex_match(t, m, assigned)) {
                const std::string kind = trimmed(m[1].str()), name = m[2].str(), value = m[3].str();
                (kind == "alias" ? into.aliases : kind == "set" ? into.settings : into.variables)[name] = unquoted(value);
                if (kind == "export") into.exported.insert(name);
            } else if (std::regex_match(t, m, module)) {
                const fs::path at = file.parent_path();
                const std::string name = m[1].str(), path = unquoted(trimmed(m[2].str()));
                if (path.empty()) into.modules[name] = {at / (name + ".just"), at / name};
                else into.modules[name].push_back(at / path);
            } else if (t.rfind("import", 0) == 0) {
                if (const Words name = quoted_words(t); !name.empty() && depth < 3) read_justfile(file.parent_path() / name[0], into, depth + 1);
            } else if (const size_t colon = colon_of(t); colon != std::string::npos) {
                const std::string head = t.substr(0, colon);
                const Words words = split(head, " \t");
                if (words.empty()) continue;
                const std::string name = words[0][0] == '@' ? words[0].substr(1) : words[0];
                current = &into.recipes[name];
                *current = {split(t.substr(colon + 1), " \t()&"), {}, attributes};
                if (std::regex_search(head, m, parameter) && !asks_env(m[2].str())) current->sets.insert(m[1].str());
                attributes.clear();
                if (into.first.empty() && depth == 0) into.first = name;
            }
        }
    }

    void just(const Words& words, fs::path dir) {
        fs::path file;
        Words chosen;
        for (size_t i = 0; i < words.size(); ++i) {
            const std::string& w = words[i];
            if ((w == "-f" || w == "--justfile") && i + 1 < words.size()) file = dir / words[++i];
            else if ((w == "-d" || w == "--working-directory") && i + 1 < words.size()) dir = (dir / words[++i]).lexically_normal();
            else if (w[0] != '-' && w.find('=') == std::string::npos) chosen.push_back(w);
        }
        // "just app/test" takes the file from there.
        if (!chosen.empty() && file.empty())
            if (const size_t slash = chosen[0].rfind('/'); slash != std::string::npos) {
                dir = (dir / chosen[0].substr(0, slash)).lexically_normal();
                chosen[0].erase(0, slash + 1);
                if (chosen[0].empty()) chosen.erase(chosen.begin());
            }
        // It looks in the folders above too, and starts the recipes where the file is.
        for (fs::path at = dir.lexically_normal(); file.empty(); at = at.parent_path()) {
            file = justfile_in(at);
            if (!file.empty()) dir = at;
            if (at == at.parent_path()) break;
        }
        // foo::test and "foo test" are the same.
        Words path;
        for (const auto& w : chosen)
            for (const auto& part : split(w, ":")) path.push_back(part);
        recipes(file, dir, path, {}, 0);
    }

    static fs::path justfile_in(const fs::path& folder) {
        std::error_code ec;
        for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
            std::string name = it->path().filename().string();
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::tolower(c); });
            if ((name == "justfile" || name == ".justfile") && is_file(it->path())) return it->path();
        }
        return {};
    }

    // `handed` is what the file above exports. A module gets that, unless it has a variable of that name itself.
    void recipes(const fs::path& file, const fs::path& dir, const Words& chosen, std::map<std::string, fs::path> handed, int depth) {
        if (!is_file(file) || depth > 5) return;
        Justfile parsed;
        read_justfile(file, parsed, 0);
        const bool all = parsed.settings["export"] == "true";
        for (const char* name : {"TZ", "LC_ALL"}) {
            const auto v = parsed.variables.find(name);
            if (v == parsed.variables.end() || !(all || parsed.exported.count(name))) continue;
            handed.erase(name);
            if (!asks_env(v->second)) handed[name] = file;
        }

        auto expand = [&](std::string s) {
            for (size_t at = 0, end; (at = s.find("{{", at)) != std::string::npos && (end = s.find("}}", at)) != std::string::npos;) {
                const std::string name = trimmed(s.substr(at + 2, end - at - 2));
                const auto v = parsed.variables.find(name);
                std::string value = v != parsed.variables.end() ? v->second : name;
                if (asks_env(value) && value.find("TZ") != std::string::npos) value = "$TZ";
                if (asks_env(value) && value.find("LC_ALL") != std::string::npos) value = "$LC_ALL";
                s.replace(at, end + 2 - at, value);
                at += value.size();
            }
            return s;
        };
        auto override_file = [&] {
            if (parsed.settings["dotenv-override"] != "true") return;
            const std::string path = parsed.settings["dotenv-path"], name = parsed.settings["dotenv-filename"];
            if (!path.empty()) return dotenv(dir / path);
            for (fs::path at = dir.lexically_normal();; at = at.parent_path()) {
                if (const fs::path env = at / (name.empty() ? ".env" : name); is_file(env)) return dotenv(env);
                if (at == at.parent_path()) return;
            }
        };
        // Goes to a recipe, or to one of a module: {"foo", "test"}
        std::function<bool(const Words&)> visit = [&](const Words& path) {
            if (path.empty()) return false;
            if (const auto m = parsed.modules.find(path[0]); m != parsed.modules.end()) {
                for (const auto& at : m->second) {
                    fs::path source = at;
                    std::error_code ec;
                    if (fs::is_directory(at, ec)) source = is_file(at / "mod.just") ? at / "mod.just" : justfile_in(at);
                    if (!is_file(source)) continue;
                    override_file();
                    recipes(source, source.parent_path(), Words(path.begin() + 1, path.end()), handed, depth + 1);
                    break;
                }
                return true;
            }
            const auto alias = parsed.aliases.find(path[0]);
            const auto recipe = parsed.recipes.find(alias != parsed.aliases.end() ? alias->second : path[0]);
            if (recipe == parsed.recipes.end() || !once(file.string() + ": " + recipe->first)) return false;
            override_file();
            for (const auto& [name, from] : handed) pin(name, from);
            for (const auto& name : parsed.unexported)
                if (name == "TZ" || name == "LC_ALL") pin(name, file);
            for (const auto& n : recipe->second.sets) pin(n, file);
            for (const auto& n : recipe->second.needs) visit(split(n, ":"));
            std::string text;
            for (const auto& line : recipe->second.lines) text += expand(line) + "\n";
            if (text.rfind("#!", 0) == 0) return shell_text(text, dir, shown(file)), false;
            for (size_t at; (at = text.find("\\\n")) != std::string::npos;) text.replace(at, 2, " ");
            each_line(text, [&](const std::string& line, size_t) {
                const std::string plain = line.substr(std::min(line.find_first_not_of("@- "), line.size()));
                // Each line has a shell of its own, so "export TZ=UTC" alone does nothing.
                if (plain.rfind("export ", 0) != 0 || plain.find_first_of(";&") != std::string::npos) shell_text(plain, dir, shown(file));
            });
            return false;
        };
        if (chosen.empty()) visit({parsed.first});
        for (size_t i = 0; i < chosen.size(); ++i)
            if (visit(Words(chosen.begin() + static_cast<long>(i), chosen.end()))) break;  // the rest belongs to the module
    }

    // ---- pipenv

    // It puts .env over what is there. uv, just and Node.js keep it. True if a script of the Pipfile runs.
    bool pipenv(const Words& words, const fs::path& dir) {
        size_t i = 0;
        while (i < words.size() && words[i][0] == '-') ++i;
        if (i + 1 >= words.size() || words[i] != "run") return false;
        fs::path at = dir.lexically_normal();
        while (!is_file(at / "Pipfile") && at != at.parent_path()) at = at.parent_path();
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
        cmake_file(is_file(dir / "CMakeLists.txt") ? dir / "CMakeLists.txt" : dir.parent_path() / "CMakeLists.txt", nullptr, 0);
    }

    // CMakeLists.txt, or the CTestTestfile.cmake that CMake makes from it
    void cmake_file(const fs::path& file, const std::function<bool(const std::string&)>& chosen, int depth) {
        if (depth > 12 || !once(file.lexically_normal().string())) return;
        for (const auto& [name, args] : cmake_calls(read_text(file))) {
            if (args.empty()) continue;
            if (name == "subdirs" || name == "add_subdirectory") {
                for (const auto& folder : args) cmake_file(file.parent_path() / folder / file.filename(), chosen, depth + 1);
            } else if (name == "include") {
                cmake_file(file.parent_path() / args[0], chosen, depth + 1);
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

    void read_presets(const fs::path& file, Presets& into, int depth) {
        if (depth > 5 || !is_file(file)) return;
        auto& kept = read_json_[file.string()];
        if (!kept) kept = std::make_unique<Json>(parse_json(read_text(file)));
        const Json& root = *kept;
        for (const auto& [name, value] : root["include"].inside)
            if (value.text.find('$') == std::string::npos) read_presets(file.parent_path() / value.text, into, depth + 1);
        for (const char* kind : {"configurePresets", "buildPresets", "testPresets", "workflowPresets"})
            for (const auto& [name, value] : root[kind].inside) into[std::string(kind) + " " + value["name"].text] = {&value, file};
    }

    Presets presets(const fs::path& dir) {
        Presets out;
        read_presets(dir / "CMakePresets.json", out, 0);
        read_presets(dir / "CMakeUserPresets.json", out, 0);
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
        if (!is_file(source / "meson.build")) source = is_file(dir / "meson.build") ? dir : at.parent_path();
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
        if (!builds || !test) return;
        if (is_file(at / "CTestTestfile.cmake")) ctest({}, at);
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
        for (fs::path at = dir.lexically_normal();; at = at.parent_path()) {
            look(at / ".cargo");
            if (at == at.parent_path()) break;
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
                else if (line.rfind("def ", 0) == 0) inside = automatic || line.rfind("def pytest_configure", 0) == 0 || line.rfind("def pytest_sessionstart", 0) == 0, automatic = false;
                else if (line[0] != ')') inside = false;
            }
            if (indent > 0 && !inside) return;
            std::smatch m;
            if (applied && std::regex_search(line, m, zone) && m[1].str().find("environ") == std::string::npos) found.zone = shown(file);
            if (std::regex_search(line, language)) found.language = shown(file);
        });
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
            for (fs::path f = p.lexically_normal(); f.string().size() > dir.string().size(); f = f.parent_path()) folders.push_back(f);
        }
        if (!named) folders.push_back(dir / "tests"), folders.push_back(dir / "test");
        for (const auto& f : folders) python_file(f / "conftest.py"), python_file(f / "__init__.py");

        // pytest-django
        static const std::regex module(R"re(DJANGO_SETTINGS_MODULE['"]?\s*[=,]\s*['"]?([\w.]+))re");
        for (const char* f : {"pytest.ini", "pyproject.toml", "tox.ini", "setup.cfg", "conftest.py", "tests/conftest.py"}) {
            const std::string text = read_text(dir / f);
            std::smatch m;
            if (settings.empty() && std::regex_search(text, m, module)) settings = m[1].str();
        }
        if (const fs::path file = python_module(settings, dir); !file.empty()) django_zone(file, dir);
    }

    // ---- nox

    void nox(const Words& words, const fs::path& dir) {
        fs::path file = dir / "noxfile.py";
        Words chosen;
        bool named = false, listing = false;
        for (size_t i = 0; i < words.size() && words[i] != "--"; ++i) {
            const std::string& w = words[i];
            if (w[0] == '-') listing = w == "-s" || w == "-e" || w == "--session" || w == "--sessions";
            else if (listing) chosen.push_back(w), named = true;
            if ((w == "-f" || w == "--noxfile") && i + 1 < words.size()) file = dir / words[i + 1];
        }
        const std::string text = read_text(file);
        if (!named)
            if (const size_t at = text.find("nox.options.sessions"); at != std::string::npos) chosen = quoted_words(text, at, text.find_first_of("])", at));
        auto starts = [&](const std::string& session) {
            for (const auto& c : chosen)
                if (c == session || c.rfind(session + "-", 0) == 0 || c.rfind(session + "(", 0) == 0) return true;  // tests-3.12
            return chosen.empty();
        };

        static const std::regex set(R"re((?:['"](TZ|LC_ALL)['"]\s*(:|\]\s*=(?!=))|[(,]\s*(TZ|LC_ALL)\s*(=)(?!=))\s*([^,]*))re");
        static const std::regex own_name(R"re(\bname\s*=\s*['"]([^'"]+)['"])re");
        bool session = false, function = false, runs = true, by_default = true;
        std::string name;
        fs::path in = dir;
        size_t at = 0;  // of the line in `text`
        std::istringstream lines(text);
        for (std::string line; std::getline(lines, line); at += line.size() + 1) {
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
                    runs = !session || (starts(name) && (by_default || !chosen.empty()));
                    in = dir;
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
            if (const size_t cd = t.find("session.chdir("); cd != std::string::npos)
                if (const Words to = quoted_words(t, cd); !to.empty()) in = dir / to[0];
            if (const size_t run = line.find("session.run("); run != std::string::npos) {
                const std::string args = in_brackets(text, at + run + 11);
                std::string whole;
                for (const auto& w : quoted_words(args, 0, args.find("env="))) whole += w + " ";
                command(whole, in, shown(file));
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
        fs::path file = python_module(settings, manage.parent_path());
        if (file.empty()) file = python_module(settings, dir);
        if (!file.empty()) django_zone(file, manage.parent_path());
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
                if (m[1].length() > 0) from = f.parent_path();
                for (long up = 1; up < m[1].length(); ++up) from = from.parent_path();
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
        for (const std::string& line : script->second) {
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
        std::string text = read_text(file);
        for (size_t at; (at = text.find("<!--")) != std::string::npos;) {
            const size_t end = text.find("-->", at);
            text.erase(at, end == std::string::npos ? end : end + 3 - at);
        }
        static const std::regex ini(R"re(<ini\s+(?:name="date\.timezone"\s+value="[^"]+"|value="[^"]+"\s+name="date\.timezone"))re"), attribute(R"re(\sbootstrap="([^"]+)")re");
        std::smatch m;
        if (std::regex_search(text, ini)) found.zone = shown(file);
        if (bootstrap.empty() && std::regex_search(text, m, attribute)) bootstrap = file.parent_path() / m[1].str();
        if (!bootstrap.empty()) php_file(bootstrap);
        php_file(dir / "tests/Pest.php");

        // Laravel sets the zone of its configuration whenever a test starts the application.
        static const std::regex laravel(R"re(\n\s*'timezone'\s*=>\s*([^\n]+))re");
        const std::string app = read_text(dir / "config/app.php");
        if (is_file(dir / "artisan") && std::regex_search(app, m, laravel) && m[1].str().find("'TZ'") == std::string::npos) found.zone = shown(dir / "config/app.php");
    }

    // ---- Ruby

    // At the edge, or in a block that runs before all tests. "||=" keeps ours.
    void ruby_file(const fs::path& file) {
        static const std::regex zone(R"re(^ENV\[\s*['"]TZ['"]\s*\]\s*=(?!=)(.*)$)re");
        bool before = false;
        each_line(read_text(file), [&](const std::string& line, size_t indent) {
            if (line.find("before(:suite)") != std::string::npos || line.find("before :suite") != std::string::npos) before = true;
            else if (line == "end" || line == "}") before = false;
            std::smatch m;
            if ((indent == 0 || before) && std::regex_match(line, m, zone) && m[1].str().find("ENV[") == std::string::npos) found.zone = shown(file);
        });
    }

    void ruby(const std::string& tool, const fs::path& dir) {
        if (tool == "rake") ruby_file(dir / "Rakefile");
        if (tool != "rails")
            for (const char* f : {"spec/spec_helper.rb", "spec/rails_helper.rb"}) ruby_file(dir / f);
        if (tool != "rspec")
            for (const char* f : {"test/test_helper.rb", "test/helper.rb"}) ruby_file(dir / f);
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
            if (indent == 0) inside = line.rfind("func TestMain(", 0) == 0 || line.rfind("func init()", 0) == 0;
            if (inside && std::regex_search(line, zone)) found.zone = shown(file);
        });
    }

    // ---- make

    struct Rule {
        std::vector<std::string> needs, recipe, sets;  // sets: "TZ=UTC" for this target
    };
    struct Makefile {
        std::map<std::string, std::string> variables;
        std::map<std::string, Rule> rules;
        std::string first;
        std::vector<std::string> global;  // variables that go to every recipe
    };

    static void assignment(const std::string& name, const std::string& op, const std::string& value, std::vector<std::string>& into) {
        // make hands a variable on if it came from the environment, and TZ did. "?=" keeps that one.
        if ((name == "TZ" || name == "LC_ALL") && op != "?" && value.find("$(" + name) == std::string::npos && value.find("${" + name) == std::string::npos) into.push_back(name + "=" + value);
    }

    void read_makefile(const fs::path& file, const fs::path& dir, Makefile& into, int depth) {
        static const std::regex variable(R"re(^(?:(?:export|override|private)\s+)*([\w.-]+)\s*(\?|::?:?|\+|!)?=\s*(.*)$)re");
        static const std::regex rule(R"re(^([^:=#\t][^:=]*?)\s*::?(?!=)\s*(.*)$)re");
        std::istringstream in(read_text(file));
        std::vector<std::string> targets;
        std::vector<bool> kept;  // one for each open "if": whether it asks for a TZ that is not set
        for (std::string line; std::getline(in, line);) {
            for (std::string more; !line.empty() && line.back() == '\\' && std::getline(in, more);) line.back() = ' ', line += trimmed(more);
            if (line[0] == '\t') {
                for (const auto& t : targets) into.rules[t].recipe.push_back(line.substr(1));
                continue;
            }
            const std::string t = trimmed(line.substr(0, line.find(" #")));
            if (t.empty() || t[0] == '#' || t.size() > 8000) continue;  // std::regex takes a level of the stack for each character
            if (t.rfind("if", 0) == 0 && t.find_first_of(" (") != std::string::npos) {
                kept.push_back(t == "ifndef TZ" || t == "ifeq ($(TZ),)" || t == "ifndef LC_ALL" || t == "ifeq ($(LC_ALL),)");
                continue;
            }
            if (t.rfind("else", 0) == 0) {
                if (!kept.empty()) kept.back() = false;
                continue;
            }
            if (t == "endif") {
                if (!kept.empty()) kept.pop_back();
                continue;
            }
            const bool skip = std::find(kept.begin(), kept.end(), true) != kept.end();
            std::smatch m;
            if ((t.rfind("include ", 0) == 0 || t.rfind("-include ", 0) == 0) && depth < 3) {
                for (const auto& f : split(t.substr(t.find(' ')), " ")) read_makefile(dir / f, dir, into, depth + 1);
            } else if (std::regex_match(t, m, variable)) {
                targets.clear();
                if (!skip) assignment(m[1].str(), m[2].str(), m[3].str(), into.global);
                const bool ours = (m[1] == "TZ" || m[1] == "LC_ALL") && (m[2] == "?" || skip);  // $(TZ) is then the one we set
                if (!ours && (m[2] != "?" || !into.variables.count(m[1].str()))) into.variables[m[1].str()] = m[3].str();
            } else if (std::regex_match(t, m, rule)) {
                targets = split(expand(m[1].str(), into), " \t");
                std::string rest = m[2].str(), inline_recipe;
                std::smatch v;
                if (std::regex_match(rest, v, variable)) {
                    for (const auto& target : targets) assignment(v[1].str(), v[2].str(), v[3].str(), into.rules[target].sets);
                    targets.clear();
                    continue;
                }
                if (const size_t at = rest.find(';'); at != std::string::npos) inline_recipe = rest.substr(at + 1), rest.resize(at);
                for (const auto& target : targets) {
                    if (into.first.empty() && target[0] != '.' && target.find('%') == std::string::npos) into.first = target;
                    Rule& r = into.rules[target];
                    for (const auto& n : split(expand(rest, into), " \t|")) r.needs.push_back(n);
                    if (!inline_recipe.empty()) r.recipe.push_back(inline_recipe);
                }
            }
        }
    }

    static std::string expand(std::string s, const Makefile& in) {
        for (int round = 0; round < 4; ++round) {
            std::string out;
            for (size_t i = 0; i < s.size(); ++i) {
                const char close = i + 1 < s.size() && s[i + 1] == '(' ? ')' : '}';
                const size_t end = s[i] == '$' && i + 1 < s.size() && (s[i + 1] == '(' || s[i + 1] == '{') ? s.find(close, i) : std::string::npos;
                if (s[i] == '$' && i + 1 < s.size() && s[i + 1] == '$') {
                    out += "$$", ++i;
                    continue;
                }
                if (end == std::string::npos) {
                    out += s[i];
                    continue;
                }
                const std::string name = s.substr(i + 2, end - i - 2);
                const auto v = in.variables.find(name);
                if (name == "MAKE") out += "make";
                else if (v != in.variables.end()) out += v->second;
                else if (name == "TZ" || name == "LC_ALL") out += "$$" + name;  // of the environment
                i = end;
            }
            if (out == s) break;
            s = out;
        }
        return s;
    }

    void make(const Words& words, fs::path dir) {
        std::vector<std::string> targets;
        fs::path file;
        for (size_t i = 0; i < words.size(); ++i) {
            const std::string& w = words[i];
            if ((w == "-C" || w == "--directory") && i + 1 < words.size()) dir = (dir / words[++i]).lexically_normal();
            else if ((w == "-f" || w == "--file" || w == "--makefile") && i + 1 < words.size()) file = words[++i];
            else if (w[0] != '-' && w.find('=') == std::string::npos && w.find_first_not_of("0123456789") != std::string::npos) targets.push_back(w);
        }
        // Names as they stand in the folder. macOS would also find "Makefile" as "makefile".
        std::set<std::string> there;
        std::error_code ec;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) there.insert(it->path().filename().string());
        for (const char* name : {"GNUmakefile", "makefile", "Makefile"})
            if (file.empty() && there.count(name)) file = name;
        if (file.empty()) return;
        Makefile parsed;
        read_makefile(dir / file, dir, parsed, 0);
        if (const auto goal = parsed.variables.find(".DEFAULT_GOAL"); targets.empty()) targets.push_back(goal != parsed.variables.end() ? goal->second : parsed.first);
        const std::string where = shown(dir / file);
        std::function<void(const std::string&)> visit = [&](const std::string& target) {
            const auto rule = parsed.rules.find(target);
            if (rule == parsed.rules.end() || !once((dir / file).string() + ": " + target)) return;
            for (const auto& s : parsed.global) command(expand(s, parsed), dir, where);
            for (const auto& s : rule->second.sets) command(expand(s, parsed), dir, where);
            for (const auto& n : rule->second.needs) visit(n);
            for (const auto& line : rule->second.recipe) {
                std::string text = expand(line, parsed);
                for (size_t at = 0; (at = text.find("$$", at)) != std::string::npos; ++at) text.erase(at, 1);
                command(text.substr(std::min(text.find_first_not_of("@-+ "), text.size())), dir, where);
            }
        };
        for (const auto& t : targets) visit(t);
    }

    // ---- tox

    void tox(const Words& words, const fs::path& dir) {
        std::vector<std::string> chosen;
        fs::path file;
        for (size_t i = 0; i < words.size() && words[i] != "--"; ++i) {
            const std::string& w = words[i];
            if (w == "-e" && i + 1 < words.size()) chosen = expand_braces(words[++i]);
            else if (w.rfind("-e", 0) == 0 && w.size() > 2) chosen = expand_braces(w.substr(2));
            else if ((w == "-c" || w == "--conf") && i + 1 < words.size()) file = dir / words[++i];
        }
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
        if (!is_file(file) || !once(whole)) return;
        const std::string text = read_text(file);
        if (!ends_with(file.string(), ".toml")) return tox_ini(text, chosen, file);
        const Json all = parse_toml(text);
        const Json& settings = file.filename() == "pyproject.toml" ? all["tool"]["tox"] : all;
        if (const std::string& ini = settings["legacy_tox_ini"].text; !ini.empty()) return tox_ini(ini, chosen, file);
        tox_toml(settings, chosen, file);
    }

    void tox_environment(const std::string& name) {
        if (name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-") == std::string::npos && found.tox.size() < 200) found.tox.push_back(name);
    }

    static fs::path tox_folder(std::string text, const fs::path& file) {
        for (const std::string own : {"{toxinidir}", "{tox_root}"})
            for (size_t at; (at = text.find(own)) != std::string::npos;) text.replace(at, own.size(), file.parent_path().string());
        return text.find('{') == std::string::npos ? (file.parent_path() / text).lexically_normal() : file.parent_path();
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
        if (chosen.empty()) {
            std::string list;
            for (const auto& line : sections["tox"]["envlist"]) list += line + "\n";
            chosen = expand_braces(list);
        }
        if (chosen.empty()) chosen.emplace_back("py");
        for (const auto& env : chosen) {
            tox_environment(env);
            auto lines = [&](const std::string& what) { return ini_lines(sections, "testenv:" + env, what, env); };
            for (const auto& line : lines("set_env")) tox_variable(line, file);
            for (const auto& line : lines("disallow_pass_env"))
                for (const auto& name : split(line, ", ")) tox_keeps_out(name, file);
            const Words folder = lines("changedir");
            for (const auto& line : lines("commands")) command(line, tox_folder(folder.empty() ? "" : folder[0], file), shown(file));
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

    void tox_toml(const Json& all, std::vector<std::string> chosen, const fs::path& file) {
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
            for (const auto& [none, line] : tox_value(all, *env, "commands").inside) {
                std::string text = line.text;
                for (const auto& [index, word] : line.inside) text += word.text + " ";
                command(text, folder, shown(file));
            }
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
    std::string django_settings_;  // DJANGO_SETTINGS_MODULE=... in front of the command
    std::set<std::string> done_;
    int depth_ = 0;  // how many commands led to this one
    Words only_projects_;  // vitest --project
    std::map<std::string, std::unique_ptr<Json>> read_json_;  // Preset points into these
};

}  // namespace

Pinned pinned_by_files(const std::vector<std::string>& cmd, const fs::path& dir) {
    // "sh -c 'cd app && npm test'" arrives as one argument, so all of it is read as one text.
    std::string text;
    for (const auto& arg : cmd) text += arg + " ";
    Follower follower(dir);
    follower.command(text, dir, "");
    return follower.found;
}

}  // namespace rse
