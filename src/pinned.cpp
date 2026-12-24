// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include <algorithm>
#include <cctype>
#include <fstream>
#include <functional>
#include <iterator>
#include <regex>
#include <set>
#include <sstream>

#include "find_command.hpp"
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

// "packages/*" and "libs/**", as package.json names the packages of a workspace.
std::regex folder_pattern(std::string glob) {
    if (glob.rfind("./", 0) == 0) glob.erase(0, 2);
    while (!glob.empty() && glob.back() == '/') glob.pop_back();
    std::string out;
    for (size_t i = 0; i < glob.size(); ++i) {
        if (glob.compare(i, 2, "**") == 0) out += ".*", ++i;
        else if (glob[i] == '*') out += "[^/]*";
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

class Follower {
public:
    explicit Follower(fs::path dir) : base_(std::move(dir)) {}

    // `file` is where the text stands, or empty for the command itself.
    void command(const std::string& text, fs::path dir, const std::string& file) {
        if (!file.empty()) {
            const Pinned here = pinned_by_command({text}, false);
            if (!here.zone.empty()) found.zone = file;
            if (!here.language.empty()) found.language = file;
            static const std::regex bun(R"((^|[\s;&|(])bun(\s+-\S+)*\s+test\b)");
            found.bun |= std::regex_search(text, bun);
        }
        for (const Words& words : commands_in(text)) {
            django_settings_.clear();
            for (size_t i = 0; i < words.size(); ++i) {
                if (words[i].rfind("DJANGO_SETTINGS_MODULE=", 0) == 0) django_settings_ = words[i].substr(23);
                if (words[i] == "cd" && i + 1 < words.size()) dir = (dir / words[i + 1]).lexically_normal();  // also as "sh -c cd"
                if (start(words, i, dir) || !in_front(words[i])) break;
            }
        }
    }

    Pinned found;

private:
    std::string shown(const fs::path& p) const { return p.lexically_normal().lexically_relative(base_.lexically_normal()).string(); }
    bool once(const std::string& what) { return done_.insert(what).second; }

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
        if (tool == "lerna" || tool == "turbo" || tool == "nx") return tasks(tool, rest, dir), true;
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

    // lerna run test, turbo run test lint, nx run-many -t test, nx test app, nx run app:test
    void tasks(const std::string& tool, const Words& words, const fs::path& dir) {
        std::vector<std::string> names;
        bool verb = false;
        for (size_t i = 0; i < words.size() && words[i] != "--"; ++i) {
            const std::string& w = words[i];
            const size_t equals = w.find('=');
            const std::string option = w.substr(0, equals);
            if (option == "-t" || option == "--target" || option == "--targets") {
                std::string list = equals != std::string::npos ? w.substr(equals + 1) : i + 1 < words.size() ? words[++i] : "";
                for (const auto& n : split(list, ",")) names.push_back(n);
            } else if (option == "--filter" || option == "-F" || option == "--scope" || option == "-p" || option == "--projects" || option == "--exclude") {
                if (equals == std::string::npos) ++i;
            } else if (w[0] == '-') {
                continue;
            } else if (!verb && (w == "run" || w == "run-many" || w == "affected")) {
                verb = true;
            } else if (tool != "nx" || !verb) {
                names.push_back(w);
                verb = true;  // for nx, the project comes next
            } else if (const size_t colon = w.find(':'); colon != std::string::npos) {
                names.push_back(w.substr(colon + 1, w.find(':', colon + 1) - colon - 1));
            }
        }
        for (const auto& n : names) everywhere(dir, "", n);
    }

    // ---- Jest and Vitest

    void test_config(const std::string& tool, const Words& words, const fs::path& dir) {
        std::vector<fs::path> files;
        for (size_t i = 0; i < words.size(); ++i) {
            if (words[i] == "--config" || words[i] == "-c") {
                if (i + 1 < words.size()) files.push_back(dir / words[i + 1]);
            } else if (words[i].rfind("--config=", 0) == 0) files.push_back(dir / words[i].substr(9));
        }
        if (files.empty()) {
            for (const char* end : {"js", "ts", "mjs", "cjs", "mts", "cts", "json"}) files.push_back(dir / (tool + ".config." + end));
            if (tool == "vitest")
                for (const char* end : {"js", "ts", "mjs", "cjs", "mts", "cts"}) files.push_back(dir / (std::string("vite.config.") + end));
            else follow_strings(part_of("jest", read_text(dir / "package.json")), dir, dir, tool, 0);
        }
        for (const auto& f : files) config_file(f, dir, tool, 0);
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
        auto pin = [&](const std::string& name) { (name == "TZ" ? found.zone : found.language) = shown(file); };
        std::istringstream clean(text);
        for (std::string line; std::getline(clean, line);) {
            std::smatch m;
            if (std::regex_search(line, m, assigned)) {
                const std::string own = "env." + m[1].str(), before = m.prefix().str(), after = m.suffix().str();  // not "(.*)", which a minified file is too long for
                if (after.find(own) == std::string::npos && before.find(own) == std::string::npos) pin(m[1].str());
            } else if (tool == "vitest" && (std::regex_search(line, m, stubbed) || (depth == 0 && std::regex_search(line, m, listed) && line.find("process.env.") == std::string::npos))) {
                pin(m[1].str());
            }
        }
        follow_strings(text, file.parent_path(), root, tool, depth);
    }

    // The files that a configuration names, such as setupFiles, globalSetup or a shared base.
    void follow_strings(const std::string& text, const fs::path& dir, const fs::path& root, const std::string& tool, int depth) {
        if (depth >= 3) return;
        static const std::regex quoted(R"re(["'`]([^"'`\n]{3,200})["'`])re");
        for (std::sregex_iterator it(text.begin(), text.end(), quoted), end; it != end; ++it) {
            std::string name = (*it)[1].str();
            fs::path from = dir;
            if (name.rfind("<rootDir>/", 0) == 0) name.erase(0, 10), from = root;
            if (name.find('/') == std::string::npos || name[0] == '/' || name.find_first_of("*?$<>| ") != std::string::npos || name.find("node_modules") != std::string::npos) continue;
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
                    if (!here.zone.empty()) found.zone = shown(file);
                    if (!here.language.empty()) found.language = shown(file);
                }
            if (line == "fi" || ends_with(line, " fi") || ends_with(line, ";fi")) asks = false;
        });
        command(kept_out, dir, "");
        return true;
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
            if (w == "-e" && i + 1 < words.size()) chosen = split(words[++i], ",");
            else if (w.rfind("-e", 0) == 0 && w.size() > 2) chosen = split(w.substr(2), ",");
            else if ((w == "-c" || w == "--conf") && i + 1 < words.size()) file = dir / words[++i];
        }
        for (const char* name : {"tox.ini", "setup.cfg"})
            if (file.empty() && read_text(dir / name).find("[testenv") != std::string::npos) file = dir / name;
        if (file.empty() || !once(file.string())) return;

        std::map<std::string, std::map<std::string, std::vector<std::string>>> sections;
        std::string section, key;
        std::istringstream in(read_text(file));
        for (std::string line; std::getline(in, line);) {
            const std::string t = trimmed(line);
            if (t.empty() || t[0] == '#' || t[0] == ';') continue;
            if (line[0] == '[') {
                section = t.substr(1, t.find(']') - 1), key.clear();
            } else if (line[0] == ' ' || line[0] == '\t') {
                if (!key.empty()) sections[section][key].push_back(t);
            } else if (const size_t at = t.find_first_of("=:"); at != std::string::npos) {
                key = trimmed(t.substr(0, at));
                if (key == "setenv") key = "set_env";
                if (key == "env_list") key = "envlist";
                if (const std::string value = trimmed(t.substr(at + 1)); !value.empty()) sections[section][key].push_back(value);
            }
        }
        if (chosen.empty())
            for (const auto& line : sections["tox"]["envlist"])
                for (const auto& e : split(line, ", ")) chosen.push_back(e);
        if (chosen.empty()) chosen.emplace_back("py");
        for (const auto& env : chosen) {
            // An environment takes over whatever its own section does not say.
            const auto own = sections.find("testenv:" + env);
            auto lines = [&](const std::string& what) {
                if (own != sections.end() && own->second.count(what)) return own->second[what];
                return sections["testenv"][what];
            };
            std::vector<std::string> set = lines("set_env");
            for (size_t i = 0; i < set.size() && set.size() < 200; ++i) {
                if (set[i].size() > 8000) continue;
                static const std::regex other(R"(^\{\[([^\]]+)\](\w+)\}$)");
                std::smatch m;
                if (const std::string line = set[i]; std::regex_match(line, m, other)) {
                    const auto& more = sections[m[1].str()][m[2].str() == "setenv" ? "set_env" : m[2].str()];
                    set.insert(set.end(), more.begin(), more.end());
                }
                static const std::regex pair(R"(^(TZ|LC_ALL)\s*=\s*(.*)$)");  // not "py3: TZ=UTC", which is for some environments only
                if (const std::string line = set[i]; std::regex_match(line, m, pair) && m[2].str().find("{env:" + m[1].str()) == std::string::npos)
                    (m[1] == "TZ" ? found.zone : found.language) = shown(file);
            }
            for (const auto& line : lines("commands")) command(line, dir, shown(file));
        }
    }

    fs::path base_;
    std::string django_settings_;  // DJANGO_SETTINGS_MODULE=... in front of the command
    std::set<std::string> done_;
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
