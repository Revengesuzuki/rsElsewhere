// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "launchers.hpp"

#include <algorithm>
#include <map>
#include <set>

namespace rse {

static std::string base_name(const std::string& word) { return word.substr(word.rfind('/') + 1); }

bool in_front(const std::string& word) {
    if (word[0] == '-' || word.find('=') != std::string::npos) return true;
    const std::string w = base_name(word);
    if (w.rfind("python", 0) == 0) return true;
    for (const char* n : {"env", "cross-env", "npx", "bunx", "pnpx", "exec", "dlx", "sh", "bash", "dash", "zsh", "ksh", "builtin", "sudo", "time", "nice", "command", "node", "nyc", "c8",
                          "coverage", "poetry", "uv", "uvx", "pipx", "pdm", "pipenv", "pixi", "mise", "x", "run", "corepack", "xvfb-run", "php", "bundle", "if", "elif", "then", "else", "do", "!", "export", "eval"})
        if (w == n) return true;
    return false;
}

bool is_shell(const std::string& word) {
    static const std::set<std::string> all = {"sh", "bash", "dash", "zsh", "ksh"};
    return all.count(base_name(word)) > 0;
}

std::vector<std::string> plainly(const std::vector<std::string>& words) {
    // The options that take the next word, and how many words stand before the command.
    struct Launcher {
        std::set<std::string> with_value;
        size_t before;
    };
    static const std::map<std::string, Launcher> launchers = {
        {"timeout", {{"-k", "-s", "--kill-after", "--signal"}, 1}}, {"gtimeout", {{"-k", "-s", "--kill-after", "--signal"}, 1}},
        {"nohup", {{}, 0}}, {"setsid", {{}, 0}}, {"stdbuf", {{"-i", "-o", "-e", "--input", "--output", "--error"}, 0}},
        {"nice", {{"-n", "--adjustment"}, 0}}, {"ionice", {{"-c", "-n", "--class", "--classdata"}, 0}}, {"chrt", {{"-T", "-P", "-D"}, 1}},
        {"taskset", {{}, 1}}, {"flock", {{"-w", "-E", "--timeout", "--wait", "--conflict-exit-code"}, 1}}, {"time", {{"-f", "-o", "--format", "--output"}, 0}},
        {"env", {{"-u", "--unset"}, 0}}, {"sudo", {{"-u", "-g", "-h", "-p", "-C", "-T", "-r", "-t", "-U", "--user", "--group", "--host", "--prompt"}, 0}},
        {"exec", {{"-a"}, 0}}, {"strace", {{"-e", "-o", "-s", "-E", "-u", "-a", "-O", "-S", "-P", "-I", "-b", "-X"}, 0}}, {"unshare", {{"-S", "-G", "-R", "-w"}, 0}},
        {"xvfb-run", {{"-n", "-s", "-e", "-f", "-p", "-w", "--server-num", "--server-args", "--error-file", "--auth-file", "--xauth-protocol", "--wait"}, 0}},
    };
    // The same for tools that stay in front of the command.
    static const std::map<std::string, std::set<std::string>> stays = {
        {"python", {"-W", "-X"}},
        {"coverage", {"--source", "--source-pkg", "--rcfile", "--omit", "--include", "--data-file", "--context", "--concurrency", "--debug"}},
        {"uv", {"--with", "--with-editable", "--with-requirements", "--from", "-p", "--python", "--group", "--no-group", "--only-group", "--extra", "--no-extra", "--project", "--package", "--index", "--default-index", "--index-url", "--extra-index-url", "--color", "--cache-dir", "--config-file"}},
        {"pipx", {"--spec", "--python", "--pip-args", "--index-url"}},
        {"nyc", {"-r", "--reporter", "-x", "--exclude", "-n", "--include", "-e", "--extension", "-t", "--temp-dir", "--report-dir", "--lines", "--branches", "--functions", "--statements", "--nycrc-path"}},
        {"c8", {"-r", "--reporter", "-x", "--exclude", "-n", "--include", "-e", "--extension", "-o", "--reports-dir", "--report-dir", "--temp-directory", "--lines", "--branches", "--functions", "--statements", "--src", "-c", "--config"}},
    };
    const std::set<std::string>* values = nullptr;
    std::vector<std::string> out;
    size_t i = 0;
    for (; i < words.size(); ++i) {
        if (values && values->count(words[i])) {
            ++i;
            continue;
        }
        if (words[i][0] != '-') {
            const std::string tool = base_name(words[i]);
            const auto is = stays.find(tool.rfind("python", 0) == 0 ? "python" : tool == "uvx" ? "uv" : tool);
            if (is != stays.end()) values = &is->second;
            if (tool == "tool" && !out.empty() && base_name(out.back()) == "uv") continue;  // uv tool run
        }
        if (values == &stays.at("python") && words[i].size() > 2 && words[i][0] == '-' && words[i][1] != '-' && words[i].back() == 'm' && words[i].find_first_not_of("-bBdEiIOPqsSuv") == words[i].size() - 1) {  // -Im
            out.emplace_back("-m");
            continue;
        }
        if (values == &stays.at("uv") && (words[i] == "-m" || words[i] == "--module")) {  // uv run -m pytest
            out.emplace_back("python"), out.emplace_back("-m");
            values = nullptr;
            continue;
        }
        if (values == &stays.at("uv") && words[i] == "--directory" && i + 1 < words.size()) {
            const std::string folder = words[++i];
            out.insert(out.begin(), {"env", "-C", folder});
            continue;
        }
        const std::string name = base_name(words[i]);
        if (is_shell(words[i])) break;
        // The exec in "mise exec -- make" is a command of mise.
        static const std::set<std::string> with_commands = {"mise", "poetry", "uv", "pdm", "pipenv", "pixi", "bundle", "coverage", "corepack"};
        const auto launcher = !out.empty() && with_commands.count(base_name(out.back())) ? launchers.end() : launchers.find(name);
        if (launcher == launchers.end()) {
            if (!in_front(words[i]) && words[i] != "{") break;
            out.push_back(words[i]);
            continue;
        }
        if (in_front(name)) out.push_back(words[i]);
        size_t at = i + 1;
        for (; at < words.size() && words[at].size() > 1 && words[at][0] == '-'; ++at) {
            if (words[at] == "--") {
                ++at;
                break;
            }
            if (name == "env" && (words[at] == "-S" || words[at] == "-C" || words[at].rfind("--", 0) == 0) && words[at] != "--unset" && words[at] != "--ignore-environment") break;
            if (launcher->second.with_value.count(words[at])) ++at;
        }
        at = std::min(words.size(), at + launcher->second.before);
        // flock a.lock -c "make"
        if (name == "flock" && at + 1 < words.size() && (words[at] == "-c" || words[at] == "--command")) out.emplace_back("sh");
        i = at - 1;
    }
    if (i < words.size() && is_shell(words[i])) {
        out.push_back(words[i]);
        size_t at = i + 1;
        bool text = false, input = false;
        for (; at < words.size() && words[at].size() > 1 && (words[at][0] == '-' || words[at][0] == '+'); ++at) {
            const std::string& w = words[at];
            if (w == "--") {
                ++at;
                break;
            }
            if (w[1] == '-') {
                at += w == "--rcfile" || w == "--init-file";
                continue;
            }
            text = text || (w[0] == '-' && w.find('c') != std::string::npos);
            input = input || w.find('s') != std::string::npos;
            at += w.back() == 'o' || w.back() == 'O';
        }
        at = std::min(at, words.size());
        if (at < words.size() && words[at] == "-") ++at;
        if (text) out.emplace_back("-c");
        const auto sign = std::find_if(words.begin() + static_cast<long>(at), words.end(), [](const std::string& w) { return w[0] == '<' && (w.size() == 1 || (w[1] != '<' && w[1] != '(')); });
        // sh -s a < t
        if (!text && sign != words.end() && (input || sign == words.begin() + static_cast<long>(at))) {
            if (sign->size() > 1) out.push_back(sign->substr(1));
            else if (sign + 1 != words.end()) out.push_back(*(sign + 1));
        } else if (input && !text) out.emplace_back("-s");
        i = at;
    }
    out.insert(out.end(), words.begin() + static_cast<long>(std::min(i, words.size())), words.end());
    return out;
}

}  // namespace rse
