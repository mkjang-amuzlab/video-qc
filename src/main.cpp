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
    std::fprintf(stderr, "usage: vqa <input> [--template AMUZ_ORIGIN|AMUZ_TRANSCODED|<file.json>] [--out report.json]\n");
    return 2;
}

int main(int argc, char** argv) {
    std::string input, tmpl_name = "AMUZ_ORIGIN", out_path;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--version") {
            std::printf("vqa %s (FFmpeg %s)\n", VQA_VERSION, av_version_info());
            return 0;
        } else if ((a == "--template" || a == "--out") && i + 1 < argc) {
            (a == "--template" ? tmpl_name : out_path) = argv[++i];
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
    std::vector<ItemResult> items = {
        make_item("4002.001", "Black", judge(d.black, t->black_s, d.duration)),
        make_item("4002.003", "Freeze", judge(d.freeze, t->freeze_s, d.duration)),
        make_item("6002", "Silence", judge(d.silence, t->silence_s, d.duration)),
    };
    std::string json = to_json(input, *t, d, items);

    if (out_path.empty()) {
        std::cout << json;
        return 0;
    }
    std::ofstream f(out_path, std::ios::binary);
    if (!(f << json)) {
        std::fprintf(stderr, "vqa: cannot write %s\n", out_path.c_str());
        return 2;
    }
    return 0;
}
