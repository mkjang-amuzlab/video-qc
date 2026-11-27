#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

#include "pvq.h"

// 2 fps의 n개 샘플, 지정한 bad 시각(점수 2.0)을 제외하고 모두 4.5.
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
    // 전체 파일: 40개 중 3개 bad (7.5 %) -> 전체 구간 1건, note = 평균
    auto w = pvq_item(synth(40, {1.0, 9.0, 17.0}), 20.0);
    assert(w.id == "4024" && w.instances.size() == 1);
    assert(w.instances[0].start == 0 && w.instances[0].end == 20.0 && w.instances[0].note == "4.312");

    // 경계: 40개 중 2개 bad (정확히 5 %), 12.5 s 간격이라 모든 10 s 윈도우가 <= 1/20 (5 %) -> OK
    assert(pvq_item(synth(40, {2.5, 15.0}), 20.0).instances.empty());

    // 윈도우 규칙: 240개 중 인접 bad 2개 (전체 0.8 %) -> 둘을 모두 포함하는 윈도우에서 2/20 = 10 %
    auto win = pvq_item(synth(240, {50.0, 50.5}), 120.0);
    assert(win.instances.size() == 1);
    assert(win.instances[0].start == 41.0 && win.instances[0].end == 60.0);  // 윈도우 41..50 병합됨

    // 10 s 미만: 윈도우 규칙은 건너뛰고 전체 파일 1/12 (8.3 %) 규칙은 계속 적용
    assert(pvq_item(synth(12, {3.0}), 6.0).instances.size() == 1);
    assert(pvq_item(synth(40, {}), 20.0).instances.empty());
    assert(pvq_item(PvqResult{}, 5.0).na);
    auto part = synth(40, {});
    part.error = "read: I/O error";  // 조기 중단: 전체 파일에 대해 OK가 될 수 없음
    assert(pvq_item(part, 20.0).na && pvq_section(part).rows[1].first == "status");

    auto sec = pvq_section(synth(4, {0.5}));
    assert(sec.id == "4024" && sec.rows[0].second == "4" && sec.rows[1].second == "3.875" && sec.rows[2].second == "2.000");
    std::puts("test_pvq judge OK");

    // 실제 모델 smoke test: 정상 vs 블러 처리된 저비트레이트 testsrc2.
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
    assert(c.samples.size() == 8 && b.samples.size() == 8);  // 2 fps로 4 s
    assert(c.samples[1].first == 0.5);
    assert(mean_score(b) < mean_score(c));
    std::puts("test_pvq smoke OK");
}
