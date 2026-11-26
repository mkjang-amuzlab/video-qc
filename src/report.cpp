#include "report.h"

#include <cmath>
#include <cstdio>

namespace {

std::string quote(const std::string& s) {
    std::string r = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') {
            r += '\\';
            r += char(c);
        } else if (c < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\u%04x", c);
            r += buf;
        } else {
            r += char(c);  // UTF-8 passes through
        }
    }
    return r + "\"";
}

std::string fmt(const char* f, double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, f, v);
    return buf;
}

}  // namespace

std::string to_json(const std::string& file, const Template& t, const Detections& d,
                    const std::vector<ItemResult>& items, const std::vector<Section>& sections) {
    std::string j = "{\n  \"file\": " + quote(file) + ",\n  \"template\": " + quote(t.name) +
                    ",\n  \"duration_s\": " + fmt("%.3f", d.duration) + ",\n  \"fps\": " + fmt("%.3f", d.fps) +
                    ",\n  \"items\": [";
    for (size_t i = 0; i < items.size(); ++i) {
        const auto& it = items[i];
        j += i ? ",\n" : "\n";
        j += "    {\"id\": " + quote(it.id) + ", \"name\": " + quote(it.name) + ", \"status\": " +
             (it.na ? "\"N/A\"" : it.instances.empty() ? "\"OK\"" : "\"ERROR\"") + ", \"truncated\": " +
             (it.truncated ? "true" : "false") + ", \"instances\": [";
        for (size_t k = 0; k < it.instances.size(); ++k) {
            const auto& x = it.instances[k];
            long sf = std::lround(x.start * d.fps), ef = std::lround(x.end * d.fps);
            j += k ? ",\n" : "\n";
            j += "      {\"start_s\": " + fmt("%.3f", x.start) + ", \"end_s\": " + fmt("%.3f", x.end) +
                 ", \"start_frame\": " + std::to_string(sf) + ", \"end_frame\": " + std::to_string(ef) +
                 ", \"frames\": " + std::to_string(ef - sf) +
                 ", \"channel\": " + (x.channel == -2 ? "\"all\"" : x.channel < 0 ? "null" : std::to_string(x.channel));
            if (x.pos >= 0) j += ", \"pos\": " + std::to_string(x.pos);
            if (!x.note.empty()) j += ", \"note\": " + quote(x.note);
            j += "}";
        }
        j += it.instances.empty() ? "]}" : "\n    ]}";
    }
    j += "\n  ],\n  \"sections\": [";
    for (size_t i = 0; i < sections.size(); ++i) {
        const auto& s = sections[i];
        j += std::string(i ? "," : "") + "\n    {\"id\": " + quote(s.id) + ", \"title\": " + quote(s.title) +
             ", \"rows\": [";
        for (size_t k = 0; k < s.rows.size(); ++k)
            j += std::string(k ? ", " : "") + "[" + quote(s.rows[k].first) + ", " + quote(s.rows[k].second) + "]";
        j += "]}";
    }
    return j + (sections.empty() ? "]\n}\n" : "\n  ]\n}\n");
}
