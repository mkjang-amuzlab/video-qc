#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

#include "pvq.h"

// n samples at 2 fps, all 4.5 except the given bad times (score 2.0).
static PvqResult synth(int n, std::initializer_list<double> bad) {
    PvqResult r;
    for (int i = 0; i < n; ++i) {
        double t = i * 0.5, s = 4.5;
        for (double b : bad)
            if (t == b) s = 2.0;
        r.samples.push_back({t, s});
    }
    return r;
}

static double mean_score(const PvqResult& r) {
    double s = 0;
    for (auto& p : r.samples) s += p.second;
    return s / double(r.samples.size());
}

int main() {
    // whole file: 3 of 40 bad (7.5 %) -> one instance over the whole file, note = mean
    auto w = pvq_item(synth(40, {1.0, 9.0, 17.0}), 20.0);
    assert(w.id == "4024" && w.instances.size() == 1);
    assert(w.instances[0].start == 0 && w.instances[0].end == 20.0 && w.instances[0].note == "4.312");

    // boundary: 2 of 40 bad (exactly 5 %), 12.5 s apart so every 10 s window has <= 1/20 (5 %) -> OK
    assert(pvq_item(synth(40, {2.5, 15.0}), 20.0).instances.empty());

    // window rule: 2 adjacent bad of 240 (0.8 % overall) -> 2/20 = 10 % in the windows holding both
    auto win = pvq_item(synth(240, {50.0, 50.5}), 120.0);
    assert(win.instances.size() == 1);
    assert(win.instances[0].start == 41.0 && win.instances[0].end == 60.0);  // windows 41..50 merged

    // shorter than 10 s: window rule skipped, whole-file 1/12 (8.3 %) still applies
    assert(pvq_item(synth(12, {3.0}), 6.0).instances.size() == 1);
    assert(pvq_item(synth(40, {}), 20.0).instances.empty());
    assert(pvq_item(PvqResult{}, 5.0).na);
    auto part = synth(40, {});
    part.error = "read: I/O error";  // stopped early: never an OK for the whole file
    assert(pvq_item(part, 20.0).na && pvq_section(part).rows[1].first == "status");

    auto sec = pvq_section(synth(4, {0.5}));
    assert(sec.id == "4024" && sec.rows[0].second == "4" && sec.rows[1].second == "3.875" && sec.rows[2].second == "2.000");
    std::puts("test_pvq judge OK");

    // Smoke test with the real model: clean vs blurred low-bitrate testsrc2.
    if (!std::ifstream(MODEL_DIR "/uvq1p5.onnx")) {
        std::puts("test_pvq smoke SKIPPED (no " MODEL_DIR "/uvq1p5.onnx)");
        return 0;
    }
    std::string ff = FFMPEG_EXE " -v error -y -f lavfi -i testsrc2=s=1280x720:r=30:d=4 -c:v libopenh264 ";
    std::string clean = TMP_DIR "/pvq_clean.mp4", bad = TMP_DIR "/pvq_bad.mp4";
    assert(std::system((ff + "-b:v 8M " + clean).c_str()) == 0);
    assert(std::system((ff + "-vf gblur=sigma=10 -b:v 30k " + bad).c_str()) == 0);
    auto c = pvq_scores(clean, MODEL_DIR), b = pvq_scores(bad, MODEL_DIR);
    std::printf("clean: %zu samples mean %.3f (%.0f ms/sample)\n", c.samples.size(), mean_score(c), c.ms_per_sample);
    std::printf("bad:   %zu samples mean %.3f (%.0f ms/sample)\n", b.samples.size(), mean_score(b), b.ms_per_sample);
    assert(c.samples.size() == 8 && b.samples.size() == 8);  // 4 s at 2 fps
    assert(c.samples[1].first == 0.5);
    assert(mean_score(b) < mean_score(c));
    std::puts("test_pvq smoke OK");
}
