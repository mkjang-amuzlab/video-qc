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
    assert(near(d.black[0].start, 2.002, 0.01) && near(d.black[0].end, 7.007, 0.01));  // TS start offset removed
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

    // Audio: AAC frame boundaries, so 0.05 s tolerance.
    auto s = analyze(S("silence7.ts"), O);
    auto si = judge(s.silence, O.silence_s, s.duration);
    assert(s.audio_channels == 2 && si.size() == 2 && si[0].channel != si[1].channel);
    assert(near(si[0].start, 2.0, 0.05) && near(si[0].end, 9.0, 0.05));

    auto sl = analyze(S("silence_left.ts"), T);
    auto li = judge(sl.silence, T.silence_s, sl.duration);
    assert(li.size() == 1 && li[0].channel == 0);

    auto e = analyze(S("silence_eof.ts"), T);
    auto ei = judge(e.silence, T.silence_s, e.duration);
    assert(ei.size() == 2 && near(ei[0].end, e.duration, 0.05));

    auto m = analyze(S("motion.ts"), T);  // raw has sub-ms zero-crossing hits at d=0; none may pass judging
    assert(judge(m.silence, T.silence_s, m.duration).empty());

    // 2.0 -> 5.1 at 5 s: graph is rebuilt instead of aborting; new channels are checked too.
    auto lc = analyze(S("layout_change.ts"), T);
    auto lci = judge(lc.silence, T.silence_s, lc.duration);
    bool ch5 = false;
    for (auto& x : lci) ch5 |= x.channel == 5 && near(x.start, 5.0, 0.1);
    assert(ch5);

    auto ta = analyze(S("two_audio.ts"), O);
    auto tai = judge(ta.silence, O.silence_s, ta.duration);
    assert(ta.audio_channels == 4 && tai.size() == 2 && tai[0].channel >= 2 && tai[1].channel >= 2);

    // 4012 colour bars: SMPTE in the middle second, EBU 10-bit 4:2:2 throughout; none in testsrc
    auto cb = analyze(S("smptebars.ts"), O);
    assert(cb.colorbar.size() == 1 && near(cb.colorbar[0].start, 2.0) && near(cb.colorbar[0].end, 3.0));
    assert(analyze(S("ebubars10.mov"), O).colorbar.size() == 1);
    assert(m.colorbar.empty() && m.clips.empty() && m.decode_errors.empty());

    // 4022: 5-frame scene -> 1 instance; 2-frame flash back to the same picture -> none
    auto ss = analyze(S("short_scene.ts"), O);
    assert(short_scenes(ss.cuts, ss.fps, O.short_scene_frames).size() == 1);
    auto fl = analyze(S("flash.ts"), O);
    assert(fl.cuts.size() == 2 && short_scenes(fl.cuts, fl.fps, O.short_scene_frames).empty());

    // 4023: 200x200 picture at (20,20) in 320x240 -> not centred; full frame -> centred
    assert(not_centered(analyze(S("offcenter.ts"), O), O.center_tol).size() == 1);
    assert(not_centered(m, O.center_tol).empty());

    // 6001: 1.5x sine clipped by s16 from 1.0 s on channel 0, values stuck at full scale
    auto cl = analyze(S("clip.wav"), O);
    assert(!cl.clips.empty() && cl.clips[0].channel == 0 && near(cl.clips[0].start, 1.0, 0.02) && cl.clips[0].same_value);

    // 4001 (provisional criteria): sudden grid-aligned block in one frame -> one short instance; none in clean content
    auto mb = analyze(S("macroblock.ts"), O);
    assert(mb.macroblock.size() == 1 && near(mb.macroblock[0].start, 1.001) && mb.macroblock[0].end - mb.macroblock[0].start < 0.05);
    auto big = O;
    big.mb_area_pct = 1.0;  // template threshold reaches the video pipe: a 0.33 % block no longer counts
    assert(analyze(S("macroblock.ts"), big).macroblock.empty());
    for (auto* x : {&m, &cb, &ss, &fl, &l, &f})
        if (!x->macroblock.empty()) std::fprintf(stderr, "4001 false positive at %.3f\n", x->macroblock[0].start);
    assert(m.macroblock.empty() && cb.macroblock.empty() && ss.macroblock.empty() && fl.macroblock.empty() && l.macroblock.empty());

    // 103: damaged packets are reported; 101 summary rows
    assert(!analyze(S("corrupt.ts"), O).decode_errors.empty());
    bool gop = false, loud = false;
    for (auto& [k, v] : d.summary) gop |= k == "gop", loud |= k.rfind("loudness", 0) == 0;
    assert(gop && loud);

    bool threw = false;
    try { analyze(S("missing.ts"), O); } catch (const std::runtime_error&) { threw = true; }
    assert(threw);

    std::puts("test_analyze OK");
}
