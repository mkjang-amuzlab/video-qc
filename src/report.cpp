#include "report.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>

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

std::string hms(double s) {  // 00:00:14.447
    long ms = std::lround(std::max(0.0, s) * 1000);
    char b[40];
    std::snprintf(b, sizeof b, "%02ld:%02ld:%02ld.%03ld", ms / 3600000, ms / 60000 % 60, ms / 1000 % 60, ms % 1000);
    return b;
}

// ponytail: non-drop-frame count at the nominal rate (29.97 -> 30), like Aurora's "TCR (from start)" on short
// clips; add drop-frame numbering if long 29.97 files must match to the frame.
std::string tcr(long f, double fps) {
    long n = std::max(1L, std::lround(fps)), s = f / n;
    char b[40];
    std::snprintf(b, sizeof b, "%02ld:%02ld:%02ld;%02ld", s / 3600, s / 60 % 60, s % 60, f % n);
    return b;
}

const char* status(const ItemResult& it) { return it.na ? "N/A" : it.instances.empty() ? "OK" : "ERROR"; }
std::string css(const char* st) { return st[0] == 'N' ? "NA" : st; }

double covered(const ItemResult& it) {
    double s = 0;
    for (const auto& x : it.instances) s += x.end - x.start;
    return s;
}

const char* rule_type(const std::string& id) {
    return id[0] == '6' ? "Audio Quality Parameters" : id[0] == '4' ? "Video Quality Parameters"
                                                     : id == "103" ? "Decode Check" : "Syntax Conformance";
}

std::string rule_text(const ItemResult& it, const Template& t) {
    const std::string& id = it.id;
    auto with = [](bool on) { return on ? std::string(" (무음 동반 구간만)") : std::string(); };
    if (id == "4002.001") return fmt("연속 블랙 구간이 템플릿 기준 %g s를 초과함", t.black_s) + with(t.black_with_silence);
    if (id == "4002.003") return fmt("연속 프리즈 구간이 템플릿 기준 %g s를 초과함", t.freeze_s) + with(t.freeze_with_silence);
    if (id == "6002") return fmt("오디오 레벨이 무음 기준 %g dB 이하인 구간이 ", t.silence_db) + fmt("%g s를 초과함", t.silence_s);
    if (id == "6001") return fmt("%g dBFS 이상 샘플이 ", t.clip_dbfs) + std::to_string(t.clip_samples) + "개 이상 연속됨";
    if (id == "4001.001") return fmt("깨진 블록 영역이 화면의 %g%% 이상임", t.mb_area_pct);
    if (id == "4012") return "컬러바 패턴 검출";
    if (id == "4022") return std::to_string(t.short_scene_frames) + "프레임 이하의 짧은 장면";
    if (id == "4023") return fmt("활성 영역이 중앙에서 벗어남 (허용 %g%%)", t.center_tol * 100);
    if (id == "4024") return "PVQ 3.0점 미만 샘플이 5% 초과";
    if (id == "103") return "디코딩 오류";
    return it.name;
}

// "(16 / 480 frames, 3.33% of clip)" for video items, seconds for audio items, nothing for the rest.
std::string extent(const ItemResult& it, const Detections& d) {
    double c = covered(it), pct = d.duration > 0 ? c / d.duration * 100 : 0;
    if (it.id[0] == '4' && d.fps > 0)
        return "(" + std::to_string(std::lround(c * d.fps)) + " / " + std::to_string(std::lround(d.duration * d.fps)) +
               " frames, " + fmt("%.2f%% of clip)", pct);
    if (it.id[0] == '6') return fmt("(%.3f", c) + fmt(" / %.3f seconds, ", d.duration) + fmt("%.2f%% of clip)", pct);
    return "";
}

std::string bar(const std::string& title, const char* color) {
    return "<div class=\"bar " + std::string(color) + "\">" + esc(title) + "</div>\n";
}

// Key/value rows in two columns, filled column-major like the Aurora stream boxes.
std::string grid(const std::vector<std::pair<std::string, std::string>>& rows) {
    std::string h = "<div class=\"grid\"><div>";
    size_t half = (rows.size() + 1) / 2;
    for (size_t i = 0; i < rows.size(); ++i) {
        if (i == half) h += "</div><div>";
        h += "<p>" + esc(rows[i].first) + ": " + esc(rows[i].second) + "</p>";
    }
    return h + "</div></div>\n";
}

// PVQ score over time (red line = 3.0 threshold) and score histogram, inline SVG.
std::string pvq_chart(const PvqResult& r, double duration) {
    double end = duration > 0 ? duration : r.samples.empty() ? 1 : r.samples.back().first + 0.5;
    auto X = [&](double t) { return 40 + t / end * 500; };
    auto Y = [](double s) { return 180 - s / 5 * 170; };
    std::string h = "<svg viewBox=\"0 0 820 210\" class=\"chart\"><g stroke=\"#ccc\" stroke-dasharray=\"3\">";
    for (int s = 0; s <= 5; ++s) h += fmt("<line x1=\"40\" x2=\"540\" y1=\"%.1f\"", Y(s)) + fmt(" y2=\"%.1f\"/>", Y(s));
    h += "</g><g font-size=\"11\" text-anchor=\"end\">";
    for (int s = 0; s <= 5; ++s) h += fmt("<text x=\"34\" y=\"%.1f\">", Y(s) + 4) + std::to_string(s) + "</text>";
    h += "</g><g font-size=\"11\" text-anchor=\"middle\">";
    for (int k = 0; k <= 4; ++k) h += fmt("<text x=\"%.1f\" y=\"198\">", X(end * k / 4)) + hms(end * k / 4).substr(0, 8) + "</text>";
    h += fmt("</g><line x1=\"40\" x2=\"540\" y1=\"%.1f\"", Y(3)) + fmt(" y2=\"%.1f\" stroke=\"#e00\"/>", Y(3));
    h += "<polyline fill=\"none\" stroke=\"#00c\" points=\"";
    for (const auto& [t, s] : r.samples) h += fmt("%.1f,", X(t)) + fmt("%.1f ", Y(s));
    h += "\"/>";
    // histogram: 10 bins of 0.5 points, bar height = share of samples
    int bins[10] = {};
    for (const auto& p : r.samples) bins[std::min(9, std::max(0, int(p.second * 2)))]++;
    h += "<g font-size=\"11\" text-anchor=\"middle\"><rect x=\"600\" y=\"10\" width=\"200\" height=\"170\" fill=\"none\" stroke=\"#999\"/>";
    for (int b = 0; b < 10; ++b) {
        double hgt = r.samples.empty() ? 0 : 170.0 * bins[b] / r.samples.size();
        h += fmt("<rect x=\"%.1f\" ", 600 + b * 20.0) + fmt("y=\"%.1f\" width=\"19\" ", 180 - hgt) +
             fmt("height=\"%.1f\" fill=\"#99f\"/>", hgt);
    }
    for (int s = 0; s <= 5; ++s) h += fmt("<text x=\"%.0f\" y=\"198\">", 600 + s * 40.0) + std::to_string(s) + "</text>";
    return h + "<text x=\"700\" y=\"8\">Distribution Histogram</text></g></svg>\n";
}

std::string instance_cell(const ItemResult& it, const Instance& x, const Detections& d) {
    long sf = std::lround(x.start * d.fps), ef = std::lround(x.end * d.fps);
    bool video = it.id[0] == '4' && d.fps > 0;
    std::string h;
    if (it.id[0] == '6') h += "<p>Audio · Channel(s): " + (x.channel == -2 ? std::string("All Channels") : std::to_string(x.channel)) + "</p>";
    else if (it.id[0] == '4') h += "<p>Video</p>";
    if (x.pos >= 0) h += "<p>Byte offset " + std::to_string(x.pos) + "</p>";
    auto at = [&](const char* what, double s, long f) {
        return "<p>" + std::string(what) + " " + hms(s) + (video ? " | Frame index " + std::to_string(f) : "") +
               (d.fps > 0 ? " | TCR (from start) " + tcr(f, d.fps) : "") + "</p>";
    };
    h += at("Starts at", x.start, sf);
    if (video) h += "<p>Continues for " + std::to_string(ef - sf) + " Frames</p>";
    return h + at("Ends at", x.end, ef);
}

}  // namespace

std::string to_html(const std::string& file, const Template& t, const Detections& d,
                    const std::vector<ItemResult>& items, const std::vector<Section>& sections, const JobInfo& job) {
    std::vector<const ItemResult*> errors, na;
    size_t n_inst = 0;
    for (const auto& it : items) {
        if (it.na) na.push_back(&it);
        else if (!it.instances.empty()) errors.push_back(&it), n_inst += it.instances.size();
    }
    const char* top = errors.empty() ? "ok" : "err";
    std::error_code ec;
    auto size = std::filesystem::file_size(file, ec);

    std::string h =
        "<!doctype html>\n<html><head><meta charset=\"utf-8\"><title>VQA Job Report</title><style>"
        "body{font-family:Tahoma,Verdana,'Noto Sans CJK KR',sans-serif;font-size:13px;color:#222;max-width:920px;"
        "margin:16px auto;padding:0 8px}@page{size:A4;margin:12mm}"
        "@media print{body{max-width:none;margin:0;padding:0;font-size:11px}.box,tr,h3{break-inside:avoid}}"
        "p{margin:4px 0}a{color:#00c}.box{border:2px solid #222;margin:0 0 14px}"
        ".bar{color:#fff;font-weight:bold;text-align:center;padding:3px}.ok{background:#118811}.err{background:#e00}"
        ".gray{background:#666}.cols{display:flex}.cols>div{flex:1;padding:4px 8px}.cols>div+div{border-left:2px solid #222}"
        ".grid{display:flex}.grid>div{flex:1;padding:4px 8px}.grid>div+div{border-left:1px solid #222}"
        "table{width:100%;border-collapse:collapse}.sum td{padding:3px 8px}"
        "td.OK,td.ERROR,td.NA{color:#fff;text-align:center;width:90px}td.OK{background:#118811}td.ERROR{background:#e00}"
        "td.NA{background:#999}.det td{border:2px solid #222;padding:4px 8px;vertical-align:top;width:50%}"
        ".red{color:#e00}.dim{color:#888}h3{font-size:13px;font-weight:normal;margin:12px 0 2px}"
        ".chart{width:100%;height:auto}.head{display:flex;justify-content:space-between;padding:6px 8px}"
        "</style></head><body>\n<div class=\"box head\"><div><p>VQA</p><p>File-based video QC</p></div>"
        "<div><p><b><u>Job Report</u></b></p></div><div></div></div>\n";

    // Status / input parameters
    h += "<div class=\"box cols\" style=\"padding:0\"><div style=\"padding:0\">" +
         bar(errors.empty() ? "Status: Completed" : "Status: Completed, with Errors", top) + "<div style=\"padding:4px 8px\">";
    if (!job.started.empty())
        h += "<p>Started: " + esc(job.started) + "</p><p>Ended: " + esc(job.ended) + "</p><p>Job Duration: " +
             hms(job.elapsed_s).substr(0, 8) + "</p>";
    h += "</div></div><div style=\"padding:0\">" + bar("Input Parameters", "gray") + "<div style=\"padding:4px 8px\"><p>Container: " +
         esc(file) + "</p>" + (ec ? "" : "<p>File Size: " + std::to_string(size) + " bytes</p>") + "<p>Template Used: " +
         esc(t.name) + "</p><p>Duration: " + hms(d.duration) + fmt(" · %.3f fps", d.fps) + "</p></div></div></div>\n";

    // Test summary: 300.x collapse into one "300" row, like Aurora
    h += "<div class=\"box\">" + bar("Test Summary", top) + "<table class=\"sum\">";
    auto row = [&](const std::string& id, const std::string& anchor, const std::string& name, double pct, const char* st) {
        h += "<tr><td><a href=\"#" + esc(anchor) + "\">" + esc(id) + "</a></td><td>" + esc(name) + "</td><td style=\"text-align:right\">" +
             (st[0] == 'N' ? std::string("-") : fmt("%.2f %%", pct)) + "</td><td class=\"" + css(st) + "\">" + st + "</td></tr>";
    };
    double ts_cov = 0;
    const ItemResult* ts_first = nullptr;
    bool ts_any = false, ts_err = false, ts_na = true;
    for (const auto& it : items)
        if (it.id.rfind("300.", 0) == 0) {
            ts_any = true, ts_na &= it.na, ts_cov += covered(it);
            if (!it.na && !it.instances.empty() && !ts_err) ts_err = true, ts_first = &it;
        }
    double dur = d.duration > 0 ? d.duration : 1;
    if (ts_any) row("300", ts_first ? ts_first->id : "details", "Container Syntax Tests", ts_cov / dur * 100, ts_na ? "N/A" : ts_err ? "ERROR" : "OK");
    for (const auto& it : items)
        if (it.id.rfind("300.", 0) != 0) row(it.id, it.instances.empty() ? "details" : it.id, it.name, covered(it) / dur * 100, status(it));
    h += "</table><p style=\"text-align:right;padding:0 8px\"><a href=\"#details\">[Jump To Analysis Details]</a></p></div>\n";

    // Stream summary and other info sections (4024 goes to Measurement Results)
    for (const auto& s : sections) {
        if (s.id == "4024" || s.rows.empty()) continue;
        h += "<div class=\"box\">" + bar(s.id + " " + s.title, "gray") + grid(s.rows) + "</div>\n";
    }

    if (job.pvq && !job.pvq->samples.empty()) {
        double sum = 0, mn = 5, mx = 0;
        for (const auto& p : job.pvq->samples) sum += p.second, mn = std::min(mn, p.second), mx = std::max(mx, p.second);
        h += "<div class=\"box\">" + bar("Measurement Results", "gray") + "<div style=\"padding:4px 8px\"><p><b>Video</b> Perceptual Video Quality (PVQ): " +
             fmt("Average %.3f", sum / job.pvq->samples.size()) + fmt(", Minimum %.3f", mn) + fmt(", Maximum %.3f", mx) +
             (job.pvq->error.empty() ? "" : " · <span class=\"red\">미완료 (" + esc(job.pvq->error) + ")</span>") + "</p>" +
             pvq_chart(*job.pvq, d.duration) + "</div></div>\n";
    }

    // Analysis summary
    h += bar("Analysis Summary", top) + "<p style=\"text-align:center\"><span class=\"bar gray\">Template Used - " + esc(t.name) +
         "</span></p><p class=\"red\">" + std::to_string(errors.size()) + " Unique Errors (" + std::to_string(n_inst) +
         " Instances)</p><table class=\"sum\">";
    for (auto* it : errors)
        h += "<tr><td>" + std::to_string(it->instances.size()) + (it->truncated ? "+" : "") + "</td><td>" + extent(*it, d) +
             "</td><td><a href=\"#" + esc(it->id) + "\">" + esc(it->id) + "</a></td><td>" + esc(it->name) +
             "</td><td><a href=\"#" + esc(it->id) + "\">[Jump To First Occurrence]</a></td></tr>";
    h += "</table>";
    if (!na.empty()) {
        h += "<p class=\"dim\">N/A (검사하지 않음): ";
        for (size_t i = 0; i < na.size(); ++i) h += (i ? ", " : "") + esc(na[i]->id);
        h += "</p>";
    }

    // Analysis details
    h += "<div id=\"details\" style=\"margin-top:18px\">" + bar("Analysis Details", top) + "</div>";
    if (!errors.empty())
        h += "<p class=\"red\" style=\"font-size:16px\">Errors (" + std::to_string(errors.size()) + " Unique, " + std::to_string(n_inst) +
             " Instances)</p>";
    for (auto* it : errors) {
        h += "<h3 id=\"" + esc(it->id) + "\">Item ID: <a href=\"#" + esc(it->id) + "\">" + esc(it->id) + "</a> " + esc(it->name) +
             "</h3><p>Instances: " + std::to_string(it->instances.size()) + (it->truncated ? "+ (100건까지만 표시)" : "") + " " +
             extent(*it, d) + "</p><p>Rule Type: " + rule_type(it->id) + "</p><table class=\"det\">";
        for (const auto& x : it->instances)
            h += "<tr><td><p>" + esc(rule_text(*it, t)) + "</p>" + (x.note.empty() ? "" : "<p>" + esc(x.note) + "</p>") +
                 "</td><td>" + instance_cell(*it, x, d) + "</td></tr>";
        h += "</table>\n";
    }

    // Template information
    h += "<div style=\"margin-top:18px\">" + bar("Template Information", "gray") + "</div><p style=\"font-size:15px\">Template Name: " +
         esc(t.name) + "</p><p><b>QC Tests</b></p>" +
         "<p><b>[4001.001] Macroblocking</b> : Max % of frame: " + fmt("%g%%", t.mb_area_pct) + "</p>" +
         "<p><b>[4002.001] Black</b> : " + fmt("Max %g s", t.black_s) + (t.black_with_silence ? " [Audio silence must be present]" : "") + "</p>" +
         "<p><b>[4002.003] Freeze</b> : " + fmt("Max %g s", t.freeze_s) + (t.freeze_with_silence ? " [Audio silence must be present]" : "") + "</p>" +
         "<p><b>[4022] Short Scene</b> : " + std::to_string(t.short_scene_frames) + " frames</p>" +
         "<p><b>[4023] Picture Not Centered</b> : " + fmt("tolerance %g%%", t.center_tol * 100) + "</p>" +
         "<p><b>[4024] Perceptual Video Quality</b> : Quality Score: 3 Error when more than: 5 % For a minimum duration of: 10 Seconds</p>" +
         "<p><b>[6001] Audio Clipping</b> : " + fmt("%g dBFS", t.clip_dbfs) + ", " + std::to_string(t.clip_samples) + " samples</p>" +
         "<p><b>[6002] Silence</b> : " + fmt("maxSilentSeconds: %g", t.silence_s) + fmt(", silenceThresdB: %g", t.silence_db) + "</p>";
    return h + "</body></html>\n";
}
