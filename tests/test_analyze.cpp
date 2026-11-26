#undef NDEBUG
#include <cassert>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>

#include "analyze.h"
#include "rules.h"
#include "tmpl.h"

static std::string S(const char* name) { return std::string(SAMPLES_DIR) + "/" + name; }
static bool near(double a, double b, double tol = 0.034) {
    if (std::fabs(a - b) <= tol) return true;
    std::fprintf(stderr, "near failed: %.4f vs %.4f (tol %.3f)\n", a, b, tol);
    return false;
}

int main() {
    auto O = *builtin_template("AMUZ_ORIGIN");
    auto T = *builtin_template("AMUZ_TRANSCODED");

    auto d = analyze(S("black5.ts"), O);
    assert(judge(d.black, O.black_s, d.duration).size() == 1);
    assert(near(d.black[0].start, 2.0) && near(d.black[0].end, 7.0));  // TS start offset removed
    assert(near(d.fps, 29.97, 0.01));

    auto b3 = analyze(S("black3.ts"), O);
    assert(judge(b3.black, O.black_s, b3.duration).empty());
    assert(judge(b3.black, T.black_s, b3.duration).size() == 1);

    assert(analyze(S("motion.ts"), O).freeze.empty());

    auto f2 = analyze(S("freeze2f.ts"), T);
    assert(f2.freeze.size() == 1 && judge(f2.freeze, T.freeze_s, f2.duration).empty());

    auto f = analyze(S("freeze_eof.ts"), O);
    auto fi = judge(f.freeze, O.freeze_s, f.duration);
    assert(fi.size() == 1 && near(fi[0].start, 2.0) && near(fi[0].end, f.duration));

    auto l = analyze(S("logo.ts"), O);
    assert(l.black.size() == 1 && near(l.black[0].start, 0.0) && near(l.black[0].end, 5.0));

    assert(analyze(S("video_only.ts"), O).audio_channels == 0);

    assert(judge(analyze(S("corrupt.ts"), O).black, O.black_s, 9.0).size() == 1);

    bool threw = false;
    try { analyze(S("missing.ts"), O); } catch (const std::runtime_error&) { threw = true; }
    assert(threw);

    std::puts("test_analyze OK");
}
