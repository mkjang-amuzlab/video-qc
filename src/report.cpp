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

namespace {

std::string esc(const std::string& s) {
    std::string r;
    for (char c : s) r += c == '<' ? "&lt;" : c == '>' ? "&gt;" : c == '&' ? "&amp;" : c == '"' ? "&quot;" : std::string(1, c);
    return r;
}

}  // namespace

std::string to_html(const std::string& file, const Template& t, const Detections& d,
                    const std::vector<ItemResult>& items, const std::vector<Section>& sections) {
    std::string h =
        "<!doctype html>\n<html><head><meta charset=\"utf-8\"><title>VQA report</title><style>"
        "body{font-family:sans-serif;margin:24px;color:#222}table{border-collapse:collapse;margin:8px 0 20px}"
        "td,th{border:1px solid #ccc;padding:3px 8px;text-align:left;font-size:14px}"
        ".OK{color:#1a7f37}.ERROR{color:#cf222e;font-weight:bold}.NA{color:#888}</style></head><body>\n"
        "<h1>" + esc(file) + "</h1>\n<p>template " + esc(t.name) + " · duration " + fmt("%.3f s", d.duration) +
        " · " + fmt("%.3f fps", d.fps) + "</p>\n";
    for (const auto& s : sections) {
        h += "<h2>" + esc(s.id + " " + s.title) + "</h2>\n<table>";
        for (const auto& [k, v] : s.rows) h += "<tr><th>" + esc(k) + "</th><td>" + esc(v) + "</td></tr>";
        h += "</table>\n";
    }
    h += "<h2>Items</h2>\n<table><tr><th>ID</th><th>Name</th><th>Status</th><th>Count</th></tr>";
    for (const auto& it : items) {
        const char* st = it.na ? "NA" : it.instances.empty() ? "OK" : "ERROR";
        h += "<tr><td>" + esc(it.id) + "</td><td>" + esc(it.name) + "</td><td class=\"" + st + "\">" +
             (it.na ? "N/A" : st) + "</td><td>" + std::to_string(it.instances.size()) + (it.truncated ? "+" : "") +
             "</td></tr>";
    }
    h += "</table>\n";
    for (const auto& it : items) {
        if (it.instances.empty()) continue;
        h += "<h3>" + esc(it.id + " " + it.name) + "</h3>\n<table><tr><th>Start</th><th>End</th><th>Frames</th>"
             "<th>Channel</th><th>Pos</th><th>Note</th></tr>";
        for (const auto& x : it.instances) {
            long sf = std::lround(x.start * d.fps), ef = std::lround(x.end * d.fps);
            h += "<tr><td>" + fmt("%.3f", x.start) + " (" + std::to_string(sf) + ")</td><td>" + fmt("%.3f", x.end) +
                 " (" + std::to_string(ef) + ")</td><td>" + std::to_string(ef - sf) + "</td><td>" +
                 (x.channel == -2 ? "all" : x.channel < 0 ? "" : std::to_string(x.channel)) + "</td><td>" +
                 (x.pos >= 0 ? std::to_string(x.pos) : "") + "</td><td>" + esc(x.note) + "</td></tr>";
        }
        h += "</table>\n";
    }
    return h + "</body></html>\n";
}
