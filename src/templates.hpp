// Copyright (C) 2026 Revengesuzuki
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional terms: see NOTICE

#pragma once
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "json.hpp"

namespace rse {

// Values are Json. `null` with a text is false or 0, and '\1' in a text stands for what only running it could tell.
using Arguments = std::vector<std::pair<std::string, Json>>;  // the name, if it has one, and the value
struct TemplateNames {
    std::function<std::optional<Json>(const std::string& name)> variable;  // also asked for "env.HOME" before "env"
    std::function<std::optional<Json>(const std::string& name, const Arguments&)> function;
    std::function<bool(const std::string& id)> pick;  // for a condition that nobody can tell
};

// {{if .A}} ... {{end}} of Go, as in a Taskfile
std::string go_template(const std::string& text, const TemplateNames& names);
Json go_value(const std::string& expression, const TemplateNames& names);
// {% if a %} ... {% endif %} and {{ a | lower }}, as in pixi and mise
std::string jinja(const std::string& text, const TemplateNames& names);

}  // namespace rse
