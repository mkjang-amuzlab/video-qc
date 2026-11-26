#include "tmpl.h"

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iterator>

std::optional<Template> builtin_template(std::string_view name) {
    if (name == "AMUZ_ORIGIN") return Template{"AMUZ_ORIGIN", 4.0, 6.0, 6.0, -70.0};
    if (name == "AMUZ_TRANSCODED") return Template{"AMUZ_TRANSCODED", 0.2, 2.0, 1.0, -70.0};
    return std::nullopt;
}

namespace {

// Minimal flat-object reader: {"key": number | "string" | true | false, ...}. No nesting, no escapes.
struct Reader {
    const std::string& j;
    size_t i = 0;
    void ws() { while (i < j.size() && std::isspace((unsigned char)j[i])) ++i; }
    bool eat(char c) { ws(); if (i < j.size() && j[i] == c) { ++i; return true; } return false; }
    bool str(std::string& out) {
        if (!eat('"')) return false;
        size_t e = j.find('"', i);
        if (e == std::string::npos || j.find('\\', i) < e) return false;
        out = j.substr(i, e - i);
        i = e + 1;
        return true;
    }
    std::string token() {  // number / true / false
        ws();
        size_t b = i;
        while (i < j.size() && (std::isalnum((unsigned char)j[i]) || j[i] == '-' || j[i] == '+' || j[i] == '.')) ++i;
        return j.substr(b, i - b);
    }
};

bool num(const std::string& s, double& out) {
    char* end = nullptr;
    out = std::strtod(s.c_str(), &end);
    return !s.empty() && *end == '\0';
}

}  // namespace

std::optional<Template> load_template(const std::string& s, std::string* err) {
    if (auto b = builtin_template(s)) return b;
    auto fail = [&](const std::string& m) -> std::optional<Template> {
        if (err) *err = m;
        return std::nullopt;
    };
    if (s.size() < 5 || s.compare(s.size() - 5, 5, ".json") != 0) return fail("unknown template '" + s + "'");
    std::ifstream f(s, std::ios::binary);
    if (!f) return fail("cannot read template " + s);
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());

    Template t = *builtin_template("AMUZ_ORIGIN");
    t.name = s.substr(s.find_last_of("/\\") + 1);
    t.name.resize(t.name.size() - 5);
    Reader r{text};
    if (!r.eat('{')) return fail(s + ": expected '{'");
    if (!r.eat('}')) {
        do {
            std::string key, sv;
            if (!r.str(key) || !r.eat(':')) return fail(s + ": bad key near byte " + std::to_string(r.i));
            r.ws();
            bool is_str = r.i < text.size() && text[r.i] == '"';
            if (is_str ? !r.str(sv) : (sv = r.token()).empty()) return fail(s + ": bad value for " + key);
            double v = 0;
            bool is_num = !is_str && num(sv, v), is_bool = !is_str && (sv == "true" || sv == "false");
            if (key == "name" && is_str) t.name = sv;
            else if (key == "black_s" && is_num) t.black_s = v;
            else if (key == "freeze_s" && is_num) t.freeze_s = v;
            else if (key == "silence_s" && is_num) t.silence_s = v;
            else if (key == "silence_db" && is_num) t.silence_db = v;
            else if (key == "short_scene_frames" && is_num) t.short_scene_frames = int(v);
            else if (key == "center_tol" && is_num) t.center_tol = v;
            else if (key == "mb_area_pct" && is_num) t.mb_area_pct = v;
            else if (key == "clip_dbfs" && is_num) t.clip_dbfs = v;
            else if (key == "clip_samples" && is_num) t.clip_samples = int(v);
            else if (key == "black_with_silence" && is_bool) t.black_with_silence = sv == "true";
            else if (key == "freeze_with_silence" && is_bool) t.freeze_with_silence = sv == "true";
            else return fail(s + ": unknown key or wrong type: " + key);
        } while (r.eat(','));
        if (!r.eat('}')) return fail(s + ": expected '}' near byte " + std::to_string(r.i));
    }
    r.ws();
    if (r.i != text.size()) return fail(s + ": trailing data");
    return t;
}
