#pragma once
#include <optional>
#include <string>
#include <string_view>

struct Template { std::string name; double black_s, freeze_s, silence_s, silence_db; };

std::optional<Template> builtin_template(std::string_view name);
