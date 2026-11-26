#include "tmpl.h"

std::optional<Template> builtin_template(std::string_view name) {
    if (name == "AMUZ_ORIGIN") return Template{"AMUZ_ORIGIN", 4.0, 6.0, 6.0, -70.0};
    if (name == "AMUZ_TRANSCODED") return Template{"AMUZ_TRANSCODED", 0.2, 2.0, 1.0, -70.0};
    return std::nullopt;
}
