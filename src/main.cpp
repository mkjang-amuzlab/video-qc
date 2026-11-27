#include <chrono>
#include <cstdio>
#include <ctime>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

#include <spawn.h>
#include <sys/wait.h>

#include "analyze.h"
#include "probe.h"
#include "pvq.h"
#include "report.h"
#include "rules.h"
#include "tmpl.h"
#include "ts_check.h"

extern "C" {
#include <libavutil/avutil.h>
}
extern char** environ;

static int usage() {
    std::fprintf(stderr,
                 "usage: vqa <input> [--template AMUZ_ORIGIN|AMUZ_TRANSCODED|<file.json>] [--out report.json] "
                  "[--html report.html] [--pdf report.pdf] [--pvq <model_dir>]\n");
    return 2;  // exit codes: 0 report written, 2 usage/IO error, 3 unsupported format
}

static bool write(const std::string& path, const std::string& text) {
    std::ofstream f(path, std::ios::binary);
    f << text;
    f.close();  // buffered data hits the disk here (ENOSPC shows up now, not at the << above)
    if (f) return true;
    std::fprintf(stderr, "vqa: cannot write %s\n", path.c_str());
    return false;
}

// ponytail: PDF = the HTML report rendered by an external WeasyPrint; no in-process PDF writer.
static bool write_pdf(const std::string& path, const std::string& html) {
    std::string tmp = path + ".tmp.html";
    if (!write(tmp, html)) return false;
    const char* args[] = {"weasyprint", "-q", tmp.c_str(), path.c_str(), nullptr};
    pid_t pid;
    int st = -1;
    bool ok = posix_spawnp(&pid, "weasyprint", nullptr, nullptr, const_cast<char**>(args), environ) == 0 &&
              waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0;
    std::remove(tmp.c_str());
    if (!ok) std::fprintf(stderr, "vqa: cannot write %s (weasyprint 필요)\n", path.c_str());
    return ok;
}

static std::string now() {
    std::time_t t = std::time(nullptr);
    char b[32];
    std::strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", std::localtime(&t));
    return b;
}

int main(int argc, char** argv) {
    const std::string started = now();
    const auto t0 = std::chrono::steady_clock::now();
    std::string input, tmpl_name = "AMUZ_ORIGIN", out_path, html_path, pdf_path, model_dir;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--version") {
            std::printf("vqa %s (FFmpeg %s)\n", VQA_VERSION, av_version_info());
            return 0;
        } else if ((a == "--template" || a == "--out" || a == "--html" || a == "--pdf" || a == "--pvq") && i + 1 < argc) {
            (a == "--template" ? tmpl_name : a == "--out" ? out_path : a == "--html" ? html_path
                                          : a == "--pdf" ? pdf_path : model_dir) = argv[++i];
        } else if (a.rfind("--", 0) == 0 || !input.empty()) {
            return usage();
        } else {
            input = a;
        }
    }
    if (input.empty()) return usage();
    std::string err;
    auto t = load_template(tmpl_name, &err);
    if (!t) {
        std::fprintf(stderr, "vqa: %s\n", err.c_str());
        return 2;
    }

    av_log_set_level(AV_LOG_ERROR);
    Detections d;
    ProbeResult pr;
    TsResult ts;
    PvqResult pq;
    try {
        pr = probe(input);
        if (pr.unsupported()) {
            std::fprintf(stderr, "vqa: 미지원 포맷 (%s). 지원: TS, M2TS, MP4/MOV, MXF, PS, HLS\n", pr.format.c_str());
            return 3;
        }
        if (pr.format == "ts" || pr.format == "m2ts") ts = ts_check(input);
        // 102 stop: the file cannot be analysed; every quality item is N/A
        if (!pr.stop()) d = analyze(input, *t);
        // ponytail: 4024 costs ~1 s CPU per sampled frame, so it runs only on request
        if (!pr.stop() && !model_dir.empty()) pq = pvq_scores(input, model_dir);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "vqa: %s\n", e.what());
        return 2;
    }

    double end = d.duration;
    bool audio = d.audio_channels > 0;
    auto silent = all_silent(d.silence, d.audio_channels, end);
    // "with silence": only the part silent on every channel counts (no audio: option ignored)
    auto black = t->black_with_silence && audio ? intersect(d.black, silent, end) : d.black;
    auto freeze = t->freeze_with_silence && audio ? intersect(d.freeze, silent, end) : d.freeze;

    std::vector<Instance> errors, clips;
    for (auto& e : d.decode_errors) errors.push_back({e.t, e.t, -1, e.pos, e.where + " " + e.msg});
    for (auto& c : d.clips)
        clips.push_back({c.start, c.end == kOpen ? end : c.end, c.channel, -1,
                         c.over_one ? "정규화 풀스케일 초과" : c.same_value ? "클리핑 의심" : "연속 고레벨"});

    std::vector<ItemResult> items = {
        make_item("103", "Decode Error", errors),
        make_item("4001.001", "Macroblocking", judge(d.macroblock, 0, end)),
        make_item("4002.001", "Black", judge(black, t->black_s, end)),
        make_item("4002.003", "Freeze", judge(freeze, t->freeze_s, end)),
        make_item("4012", "Colour Bar", judge(d.colorbar, 0, end)),
        make_item("4022", "Short Scene", short_scenes(d.cuts, d.fps, t->short_scene_frames)),
        make_item("4023", "Picture Not Centered", not_centered(d, t->center_tol)),
        make_item("6001", "Clipping", clips),
        make_item("6002", "Silence",
                  merge_all_channels(judge(d.silence, t->silence_s, end), judge(silent, t->silence_s, end))),
        pvq_item(pq, end),
    };
    items[7].na = items[8].na = !audio;  // 6001, 6002
    if (pr.stop())
        for (auto& it : items) it.na = true;
    items.insert(items.begin(), probe_item(pr));
    items.insert(items.end(), ts.items.begin(), ts.items.end());
    std::vector<Section> sections = {probe_section(pr), {"101", "Stream Summary", d.summary}};
    if (ts.packet_size) sections.push_back(ts.info);
    if (!pq.samples.empty()) sections.push_back(pvq_section(pq));

    if (!html_path.empty() || !pdf_path.empty()) {
        JobInfo job{started, now(), std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), &pq};
        std::string html = to_html(input, *t, d, items, sections, job);
        if (!html_path.empty() && !write(html_path, html)) return 2;
        if (!pdf_path.empty() && !write_pdf(pdf_path, html)) return 2;
    }
    std::string json = to_json(input, *t, d, items, sections);
    if (out_path.empty()) {
        std::cout << json;
        return 0;
    }
    return write(out_path, json) ? 0 : 2;
}
