#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

#include "analyze.h"
#include "report.h"
#include "rules.h"
#include "tmpl.h"

extern "C" {
#include <libavutil/avutil.h>
}

static int usage() {
    std::fprintf(stderr,
                 "usage: vqa <input> [--template AMUZ_ORIGIN|AMUZ_TRANSCODED|<file.json>] [--out report.json] "
                 "[--html report.html]\n");
    return 2;
}

static bool write(const std::string& path, const std::string& text) {
    std::ofstream f(path, std::ios::binary);
    if (f << text) return true;
    std::fprintf(stderr, "vqa: cannot write %s\n", path.c_str());
    return false;
}

int main(int argc, char** argv) {
    std::string input, tmpl_name = "AMUZ_ORIGIN", out_path, html_path;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--version") {
            std::printf("vqa %s (FFmpeg %s)\n", VQA_VERSION, av_version_info());
            return 0;
        } else if ((a == "--template" || a == "--out" || a == "--html") && i + 1 < argc) {
            (a == "--template" ? tmpl_name : a == "--out" ? out_path : html_path) = argv[++i];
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
    try {
        d = analyze(input, *t);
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
        make_item("4002.001", "Black", judge(black, t->black_s, end)),
        make_item("4002.003", "Freeze", judge(freeze, t->freeze_s, end)),
        make_item("4012", "Colour Bar", judge(d.colorbar, 0, end)),
        make_item("4022", "Short Scene", short_scenes(d.cuts, d.fps, t->short_scene_frames)),
        make_item("4023", "Picture Not Centered", not_centered(d, t->center_tol)),
        make_item("6001", "Clipping", clips),
        make_item("6002", "Silence",
                  merge_all_channels(judge(d.silence, t->silence_s, end), judge(silent, t->silence_s, end))),
    };
    items[6].na = items[7].na = !audio;
    std::vector<Section> sections = {{"101", "Stream Summary", d.summary}};

    if (!html_path.empty() && !write(html_path, to_html(input, *t, d, items, sections))) return 2;
    std::string json = to_json(input, *t, d, items, sections);
    if (out_path.empty()) {
        std::cout << json;
        return 0;
    }
    return write(out_path, json) ? 0 : 2;
}
