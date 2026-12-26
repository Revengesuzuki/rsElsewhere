// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#include "task_tools.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

#include "paths.hpp"

namespace rse {

static bool in_name(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }
static bool is_space(char c) { return std::isspace(static_cast<unsigned char>(c)); }

std::string trimmed(const std::string& s) {
    const size_t from = s.find_first_not_of(" \t\r\n");
    return from == std::string::npos ? "" : s.substr(from, s.find_last_not_of(" \t\r\n") + 1 - from);
}

bool is_file(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

bool one_of(const std::string& word, std::initializer_list<const char*> list) {
    return std::any_of(list.begin(), list.end(), [&](const char* one) { return word == one; });
}

// The texts of a list, or the one text
Words texts(const Json& value) {
    if (!value.text.empty()) return {value.text};
    Words out;
    for (const auto& [name, one] : value.inside) out.push_back(one.text);
    return out;
}

bool is_list(const Json& value) { return !value.inside.empty() && value.inside[0].first.empty(); }

// Where the bracket closes that opens at `i`
static size_t closing(const std::string& s, size_t i) {
    int depth = 0;
    for (; i < s.size(); ++i) {
        if (s[i] == '\\') ++i;
        else if (s[i] == '{') ++depth;
        else if (s[i] == '}' && --depth == 0) return i;
    }
    return std::string::npos;
}

// ${NAME}, ${NAME:-a} and ${NAME:+a}, and $NAME if `bare`
std::string filled(const std::string& text, const Variable& variable, bool bare, int depth) {
    std::string out;
    if (text.size() > 100000) return text;
    for (size_t i = 0; i < text.size() && out.size() < 100000; ++i) {
        if (text[i] != '$' || i + 1 == text.size() || depth > 10) {
            out += text[i];
            continue;
        }
        if (text[i + 1] == '{') {
            const size_t end = closing(text, i + 1);
            if (end == std::string::npos) return out + text.substr(i);
            const std::string inside = text.substr(i + 2, end - i - 2);
            size_t n = 0;
            while (n < inside.size() && in_name(inside[n])) ++n;
            const auto is = variable(inside.substr(0, n));
            const bool colon = n < inside.size() && inside[n] == ':';
            const char sign = n + colon < inside.size() ? inside[n + colon] : 0;
            const std::string other = sign ? inside.substr(n + colon + 1) : "";
            const bool there = is && (!colon || !is->empty());
            if (sign == '+') out += there ? filled(other, variable, bare, depth + 1) : "";
            else out += there || sign != '-' ? is.value_or("") : filled(other, variable, bare, depth + 1);
            i = end;
        } else if (bare && in_name(text[i + 1]) && !std::isdigit(static_cast<unsigned char>(text[i + 1]))) {
            size_t end = i + 1;
            while (end < text.size() && in_name(text[end])) ++end;
            out += variable(text.substr(i + 1, end - i - 1)).value_or("");
            i = end - 1;
        } else out += text[i];
    }
    return out;
}

// Words the way shlex of Python makes them. With `variable` also $NAME, and "#" starts a comment, as in a cmd of poe.
Words split_words(const std::string& text, const Variable& variable) {
    Words out;
    std::string word;
    bool any = false;
    char quote = 0;
    auto end_word = [&] {
        if (any) out.push_back(word);
        word.clear(), any = false;
    };
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\\' && quote != '\'' && i + 1 < text.size()) {
            const char next = text[++i];
            if (next == '\n') continue;
            if (quote && next != '"' && next != '\\' && next != '$') word += c;
            word += next, any = true;
        } else if (c == '$' && variable && quote != '\'') {
            size_t end = i + 1;
            if (end < text.size() && text[end] == '{') end = std::min(closing(text, end), text.size() - 1) + 1;
            else
                while (end < text.size() && in_name(text[end])) ++end;
            const std::string is = filled(text.substr(i, end - i), variable, true);
            i = end - 1;
            if (quote) {
                word += is;
                continue;
            }
            for (char v : is)
                if (is_space(v)) end_word();
                else word += v, any = true;
        } else if (quote) {
            if (c == quote) quote = 0;
            else word += c;
        } else if (c == '"' || c == '\'') quote = c, any = true;
        else if (is_space(c)) end_word();
        else if (c == '#' && variable && !any) {
            i = std::min(text.find('\n', i), text.size());
        } else word += c, any = true;
    }
    end_word();
    return out;
}

Words joined(Words a, const Words& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

Words from(const Words& words, size_t i) { return Words(words.begin() + static_cast<long>(std::min(i, words.size())), words.end()); }

// "module.name:function(a)": the file of the module
void put_call(Task& task, const std::string& call, const fs::path& folder) {
    const size_t colon = call.find(':');
    std::string name = call.substr(0, colon);
    std::replace(name.begin(), name.end(), '.', '/');
    for (const char* below : {"", "src"})
        for (const char* end : {".py", "/__init__.py"})
            if (const fs::path file = folder / below / (name + end); !name.empty() && is_file(file)) {
                task.python = file.lexically_normal().string(), task.modules = (folder / below).lexically_normal().string();
                task.call = colon == std::string::npos ? "" : trimmed(call.substr(colon + 1));
                return;
            }
}

fs::path folder_with(const std::string& name, fs::path folder) {
    for (folder = folder.lexically_normal();; folder = folder_of(folder)) {
        if (is_file(folder / name)) return folder;
        if (folder == folder_of(folder)) return {};
    }
}

// The value of an option, as in "-p a" or "--project=a". Moves `i` behind it.
bool option(const Words& words, size_t& i, std::initializer_list<const char*> names, std::string& value) {
    for (const std::string name : names) {
        if (words[i] == name && i + 1 < words.size()) return value = words[++i], true;
        if (name.size() > 2 && words[i].rfind(name + "=", 0) == 0) return value = words[i].substr(name.size() + 1), true;
        if (name.size() == 2 && words[i].size() > 2 && words[i][1] != '-' && words[i].rfind(name, 0) == 0) return value = words[i].substr(2), true;
    }
    return false;
}

std::string text_of_file(const std::string& path) {
    if (!is_file(path)) return {};
    std::ifstream in(path, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return text.size() > 5000000 ? "" : text;
}

std::string in_quotes(const std::vector<std::string>& words) {
    std::string out;
    for (const auto& w : words) {
        if (!out.empty()) out += ' ';
        if (!w.empty() && std::all_of(w.begin(), w.end(), [](char c) { return in_name(c) || c == '\1' || std::string("-./=:@%+,").find(c) != std::string::npos; })) {
            out += w;
            continue;
        }
        out += '\'';
        for (char c : w) out += c == '\'' ? std::string("'\\''") : std::string(1, c);
        out += '\'';
    }
    return out;
}

std::vector<std::pair<std::string, std::string>> env_file(const std::string& path, const std::function<std::optional<std::string>(const std::string&)>& variable) {
    std::vector<std::pair<std::string, std::string>> out;
    const std::string text = text_of_file(path);
    const Variable both = [&](const std::string& name) {
        for (size_t n = out.size(); n-- > 0;)
            if (out[n].first == name) return std::optional(out[n].second);
        return variable(name);
    };
    for (size_t at = 0; at < text.size();) {
        size_t end = std::min(text.find('\n', at), text.size());
        std::string line = trimmed(text.substr(at, end - at));
        const size_t start = at;
        at = end + 1;
        if (line.rfind("export ", 0) == 0) line = trimmed(line.substr(7));
        const size_t equals = line.find('=');
        if (line.empty() || line[0] == '#' || equals == std::string::npos) continue;
        const std::string name = trimmed(line.substr(0, equals));
        if (name.empty() || !std::all_of(name.begin(), name.end(), [](char c) { return in_name(c) || c == '.' || c == '-'; })) continue;
        std::string value = trimmed(line.substr(equals + 1));
        if (!value.empty() && (value[0] == '"' || value[0] == '\'')) {
            const size_t open = text.find(value[0], start);
            size_t close = open + 1;
            while (close < text.size() && text[close] != value[0]) close += text[close] == '\\' && value[0] == '"' ? 2 : 1;
            const char quote = value[0];
            value = text.substr(open + 1, std::min(close, text.size()) - open - 1);
            at = std::max(at, std::min(text.find('\n', std::min(close, text.size())), text.size()) + 1);
            if (quote == '"') value = filled(value, both, true);
        } else {
            if (const size_t comment = value.find(" #"); comment != std::string::npos) value = trimmed(value.substr(0, comment));
            value = filled(value, both, true);
        }
        out.emplace_back(name, value);
    }
    return out;
}

// ---- YAML, as much of it as a file with tasks has

namespace {

class YamlReader {
public:
    explicit YamlReader(const std::string& text) {
        std::istringstream in(text);
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            lines_.push_back(line);
        }
    }
    Json all() {
        skip();
        return at_ < lines_.size() ? block(indent(lines_[at_]), 0) : Json();
    }

private:
    static size_t indent(const std::string& line) { return std::min(line.find_first_not_of(' '), line.size()); }
    void skip() {
        while (at_ < lines_.size()) {
            const std::string t = trimmed(lines_[at_]);
            if (!t.empty() && t[0] != '#' && t != "---") return;
            ++at_;
        }
    }
    // Where the key ends, as in "a: b" or "'a b':"
    static size_t colon(const std::string& t) {
        char quote = 0;
        for (size_t i = 0; i < t.size(); ++i) {
            if (quote) {
                if (t[i] == '\\' && quote == '"') ++i;
                else if (t[i] == quote) quote = 0;
            } else if ((t[i] == '"' || t[i] == '\'') && i == 0) quote = t[i];
            else if (t[i] == ':' && (i + 1 == t.size() || t[i + 1] == ' ')) return i;
        }
        return std::string::npos;
    }
    static std::string without_comment(const std::string& raw) {
        const std::string t = trimmed(raw);
        const bool quotes = !t.empty() && std::string("\"'[{").find(t[0]) != std::string::npos;  // elsewhere they are plain signs
        char quote = 0;
        for (size_t i = 0; i < t.size(); ++i) {
            if (quote) {
                if (t[i] == '\\' && quote == '"') ++i;
                else if (t[i] == quote) quote = 0;
            } else if (quotes && (t[i] == '"' || t[i] == '\'') && (i == 0 || t[i - 1] == ' ' || t[i - 1] == '[' || t[i - 1] == '{')) quote = t[i];
            else if (t[i] == '#' && (i == 0 || t[i - 1] == ' ')) return trimmed(t.substr(0, i));
        }
        return trimmed(t);
    }
    // Whether the quotes or brackets that the value starts with end in it
    static bool closed(const std::string& t) {
        char quote = 0;
        int depth = 0;
        for (size_t i = 0; i < t.size(); ++i) {
            if (quote) {
                if (t[i] == '\\' && quote == '"') ++i;
                else if (t[i] == quote) quote = 0;
            } else if (t[i] == '"' || t[i] == '\'') quote = t[i];
            else if (t[i] == '[' || t[i] == '{') ++depth;
            else if (t[i] == ']' || t[i] == '}') --depth;
            if (!quote && depth <= 0) return true;
        }
        return false;
    }
    static Json text(std::string s) {
        Json out;
        out.null = false, out.text = std::move(s);
        return out;
    }
    static Json flow(const std::string& t, size_t& i, int depth) {
        Json out;
        out.null = false;
        while (i < t.size() && is_space(t[i])) ++i;
        if (i >= t.size() || depth > 20) return Json();
        if (t[i] == '"' || t[i] == '\'') {
            const char quote = t[i++];
            for (; i < t.size() && (t[i] != quote || (quote == '\'' && i + 1 < t.size() && t[i + 1] == quote)); ++i) {
                if (quote == '\'' && t[i] == quote) ++i;
                else if (quote == '"' && t[i] == '\\' && i + 1 < t.size()) {
                    ++i;
                    out.text += t[i] == 'n' ? '\n' : t[i] == 't' ? '\t' : t[i];
                    continue;
                }
                out.text += t[i];
            }
            ++i;
        } else if (t[i] == '[' || t[i] == '{') {
            const char end = t[i++] == '[' ? ']' : '}';
            while (i < t.size() && t[i] != end) {
                if (is_space(t[i]) || t[i] == ',') {
                    ++i;
                    continue;
                }
                const size_t before = i;
                std::string name;
                if (end == '}') {
                    name = flow(t, i, depth + 1).text;
                    while (i < t.size() && (is_space(t[i]) || t[i] == ':')) ++i;
                }
                out.inside.push_back({name, flow(t, i, depth + 1)});
                if (i == before) ++i;
            }
            ++i;
        } else {
            const size_t start = i;
            while (i < t.size() && t[i] != ',' && t[i] != ']' && t[i] != '}' && !(t[i] == ':' && (i + 1 == t.size() || t[i + 1] == ' '))) ++i;
            out.text = trimmed(t.substr(start, i - start));
        }
        return out;
    }
    // What stands behind "name:" or "- ". `outer` is how far the name is indented.
    Json value(const std::string& raw, size_t outer, int depth, bool item = false) {
        const std::string t = without_comment(raw);
        if (t.empty() || (t[0] != '&' && t[0] != '!')) return plain_value(t, outer, depth, item);
        const size_t space = std::min(t.find(' '), t.size());
        const Json is = value(t.substr(space), outer, depth, item);
        if (t[0] == '&') anchors_[t.substr(1, space - 1)] = is;
        return is;
    }
    Json plain_value(std::string t, size_t outer, int depth, bool item) {
        if (t.empty()) {
            skip();
            if (at_ >= lines_.size()) return Json();
            const size_t in = indent(lines_[at_]);
            const std::string next = lines_[at_].substr(in);
            const bool list = next.rfind("- ", 0) == 0 || next == "-";
            if (in < outer || (in == outer && (!list || item))) return Json();
            if (list || (next[0] != '[' && next[0] != '{' && colon(next) != std::string::npos)) return block(in, depth + 1);
            ++at_;  // the value stands in a line of its own
            t = next[0] == '"' || next[0] == '\'' ? trimmed(next) : without_comment(next);
            if (t.empty()) return Json();
        }
        if (t[0] == '*') return anchors_[t.substr(1)];
        if (t[0] == '|' || t[0] == '>') {
            std::string all;
            const size_t digit = t.find_first_of("123456789");
            size_t in = digit == std::string::npos ? 0 : outer + static_cast<size_t>(t[digit] - '0');
            for (; at_ < lines_.size(); ++at_) {
                const std::string& line = lines_[at_];
                if (trimmed(line).empty()) {
                    all += '\n';
                    continue;
                }
                if (!in) in = indent(line);
                if (indent(line) < in || in <= outer) break;
                all += line.substr(in) + (t[0] == '|' ? "\n" : " ");
            }
            return text(all);
        }
        // It can go on in the next lines.
        if (t[0] == '"' || t[0] == '\'' || t[0] == '[' || t[0] == '{')
            for (size_t more = 0; at_ < lines_.size() && !closed(t) && ++more < 500; ++at_) {
                const std::string line = trimmed(lines_[at_]);
                if (t[0] == '"' && t.back() == '\\') t.pop_back(), t += line;
                else t += (line.empty() ? "\n" : " ") + (t[0] == '[' || t[0] == '{' ? without_comment(line) : line);
            }
        else while (at_ < lines_.size() && !trimmed(lines_[at_]).empty() && indent(lines_[at_]) > outer) t += " " + without_comment(lines_[at_++]);
        if (t[0] == '"' || t[0] == '\'' || t[0] == '[' || t[0] == '{') {
            size_t i = 0;
            return flow(t, i, 0);
        }
        return text(t);
    }
    Json block(size_t in, int depth) {
        Json out;
        out.null = false;
        if (depth > 30) return out;
        std::vector<Json> more;
        std::optional<bool> list;
        for (skip(); at_ < lines_.size() && indent(lines_[at_]) == in; skip()) {
            const std::string line = lines_[at_].substr(in);
            const bool item = line.rfind("- ", 0) == 0 || line == "-";
            // A list can stand as far in as its own name, and then the next name ends it.
            if (item != list.value_or(item)) break;
            list = item;
            if (item) {
                const std::string rest = without_comment(line.substr(1));
                if (!rest.empty() && (rest.rfind("- ", 0) == 0 || (rest[0] != '{' && rest[0] != '[' && colon(rest) != std::string::npos))) {  // "- a: b", with more of it below
                    const size_t further = line.find_first_not_of(' ', 1);
                    lines_[at_] = std::string(in + further, ' ') + trimmed(line.substr(1));
                    out.inside.push_back({"", block(in + further, depth + 1)});
                    continue;
                }
                ++at_;
                out.inside.push_back({"", value(line.substr(1), in, depth, true)});
                continue;
            }
            const size_t end = colon(line);
            ++at_;
            if (end == std::string::npos) continue;
            std::string name = trimmed(line.substr(0, end));
            if (name.size() > 1 && (name[0] == '"' || name[0] == '\'')) name = name.substr(1, name.size() - 2);
            const Json is = value(line.substr(end + 1), in, depth);
            if (name != "<<") out.inside.push_back({name, is});
            else more.push_back(is);  // "<<: *a"
        }
        for (const Json& one : more)
            for (const auto& [name, is] : one.inside)
                if (out[name].null) out.inside.push_back({name, is});
        return out;
    }

    Words lines_;
    size_t at_ = 0;
    std::map<std::string, Json> anchors_;
};

}  // namespace

Json parse_yaml(const std::string& text) { return YamlReader(text).all(); }

Json json_text(std::string text) {
    Json out;
    out.null = false, out.text = std::move(text);
    return out;
}

void add_new(std::vector<Task>& all, std::set<std::string>& seen, const std::vector<Task>& more) {
    for (const auto& t : more) {
        std::string key = t.text + "\n" + t.folder + "\n" + t.file + "\n" + t.python + in_quotes(t.arguments);
        for (const auto& [n, v] : t.variables) key += "\n" + n + "=" + v;
        for (const auto& n : t.without) key += "\n-" + n;
        if (seen.insert(key).second) all.push_back(t);
    }
}

}  // namespace rse
