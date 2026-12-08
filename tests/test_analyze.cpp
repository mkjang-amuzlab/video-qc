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
    assert(near(d.black[0].start, 2.002, 0.01) && near(d.black[0].end, 7.007, 0.01));  // TS 시작 오프셋 제거됨
    assert(near(d.fps, 29.97, 0.01));

    auto b3 = analyze(S("black3.ts"), O);
    assert(judge(b3.black, O.black_s, b3.duration).empty());
    assert(judge(b3.black, T.black_s, b3.duration).size() == 1);
    assert(analyze(S("black_noisy.ts"), O).black.size() == 1);  // 노이즈 블랙(Y 14~18)도 검정
    {auto strict = O; strict.black_pix_th = 0;  // 템플릿 black_pix_th가 필터에 전달됨: Aurora 기준(Y<=16)이면 놓침
     assert(analyze(S("black_noisy.ts"), strict).black.empty());}

    assert(analyze(S("motion.ts"), O).freeze.empty());

    auto f2 = analyze(S("freeze2f.ts"), T);
    assert(f2.freeze.size() == 1 && judge(f2.freeze, T.freeze_s, f2.duration).empty());

    auto sg = analyze(S("still_gop.ts"), T);
    assert(judge(sg.freeze, T.freeze_s, sg.duration).size() == 1);
    auto sc = analyze(S("still_cut.ts"), T);
    assert(sc.freeze.size() >= 2 && judge(sc.freeze, T.freeze_s, sc.duration).empty());
    auto pd = analyze(S("pulldown.ts"), T);  // 반복 프레임 조각을 이어 붙이면 안 됨 (Meridian 4K60 오검출)
    assert(judge(pd.freeze, T.freeze_s, pd.duration).empty());

    auto sf = analyze(S("shortfreeze.mkv"), T);  // 움직이는 화면 속 1프레임 반복 1회
    assert(sf.short_freeze.size() == 1 && near(sf.short_freeze[0].start, 46 / 29.97, 0.04));
    auto st = analyze(S("stutter.mkv"), T);  // 3프레임 간격 반복 2회 -> 한 구간
    assert(st.short_freeze.size() == 1 && near(st.short_freeze[0].start, 46 / 29.97, 0.04) && near(st.short_freeze[0].end, 51 / 29.97, 0.04));
    assert(analyze(S("telecine30.mkv"), T).short_freeze.empty());  // 주기적 반복(텔레시네), 3 s 넘게 계속됨
    auto tl = analyze(S("telecine_loss.mkv"), T);  // 주기 반복 속 위상 밖 반복만 검출
    assert(tl.short_freeze.size() == 1 && near(tl.short_freeze[0].start, 125 / 29.97, 0.04));
    auto cr = analyze(S("cutrep.mkv"), T);  // 컷 직후 1프레임 반복
    assert(cr.short_freeze.size() == 1 && near(cr.short_freeze[0].start, 47 / 29.97, 0.04));
    assert(sg.short_freeze.empty() && pd.short_freeze.empty());   // 정지 화면, 24p->59.94p

    auto f = analyze(S("freeze_eof.ts"), O);
    auto fi = judge(f.freeze, O.freeze_s, f.duration);
    assert(fi.size() == 1 && near(fi[0].start, 2.0) && near(fi[0].end, f.duration));

    auto l = analyze(S("logo.ts"), O);
    assert(l.black.size() == 1 && near(l.black[0].start, 0.0) && near(l.black[0].end, 5.0));

    assert(analyze(S("video_only.ts"), O).audio_channels == 0);

    assert(judge(analyze(S("corrupt.ts"), O).black, O.black_s, 9.0).size() == 1);

    // 오디오: AAC 프레임 경계이므로 허용 오차 0.05 s.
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

    auto m = analyze(S("motion.ts"), T);  // raw에는 d=0에서 sub-ms zero-crossing 검출이 있으나 판정 통과는 없어야 함
    assert(judge(m.silence, T.silence_s, m.duration).empty());

    // 5 s에 2.0 -> 5.1 전환: 중단 대신 그래프를 재구성하며 새 채널도 검사함.
    auto lc = analyze(S("layout_change.ts"), T);
    auto lci = judge(lc.silence, T.silence_s, lc.duration);
    bool ch5 = false;
    for (auto& x : lci) ch5 |= x.channel == 5 && near(x.start, 5.0, 0.1);
    assert(ch5);

    auto ta = analyze(S("two_audio.ts"), O);
    auto tai = judge(ta.silence, O.silence_s, ta.duration);
    assert(ta.audio_channels == 4 && tai.size() == 2 && tai[0].channel >= 2 && tai[1].channel >= 2);

    // 4012 컬러바: 중간 1초는 SMPTE, 전 구간 EBU 10-bit 4:2:2; testsrc에는 없음
    auto cb = analyze(S("smptebars.ts"), O);
    assert(cb.colorbar.size() == 1 && near(cb.colorbar[0].start, 2.0) && near(cb.colorbar[0].end, 3.0));
    assert(analyze(S("ebubars10.mov"), O).colorbar.size() == 1);
    assert(analyze(S("smptehdbars.ts"), O).colorbar.size() == 1);
    assert(m.colorbar.empty() && m.clips.empty() && m.decode_errors.empty());

    // 4022: 5프레임 장면 -> 1건; 같은 화면으로 돌아가는 2프레임 flash -> 없음
    auto ss = analyze(S("short_scene.ts"), O);
    assert(short_scenes(ss.cuts, ss.fps, O.short_scene_frames).size() == 1);
    // 어두운 화면의 짧은 장면: 뒤쪽 컷 점수가 10 미만이어도 밝기 비례 기준으로 잡혀 1건
    auto sd = analyze(S("short_dark.ts"), O);
    assert(sd.cuts.size() == 2 && short_scenes(sd.cuts, sd.fps, O.short_scene_frames).size() == 1);
    auto fl = analyze(S("flash.ts"), O);
    assert(fl.cuts.size() == 2 && short_scenes(fl.cuts, fl.fps, O.short_scene_frames).empty());

    // 4023: 320x240 내 (20,20)의 200x200 화면 -> 중앙 아님; 전체 프레임 -> 중앙
    assert(not_centered(analyze(S("offcenter.ts"), O), O.center_tol).size() == 1);
    assert(not_centered(m, O.center_tol).empty());

    // 6001: 채널 0에서 1.0 s부터 1.5배 사인파가 s16으로 clip되어 값이 풀스케일에 고정됨
    auto cl = analyze(S("clip.wav"), O);
    assert(!cl.clips.empty() && cl.clips[0].channel == 0 && near(cl.clips[0].start, 1.0, 0.02) && cl.clips[0].same_value);

    // 4001 (잠정 기준): 한 프레임에 갑자기 나타난 그리드 정렬 블록 -> 짧은 1건; 정상 콘텐츠에는 없음
    auto mb = analyze(S("macroblock.ts"), O);
    assert(mb.macroblock.size() == 1 && near(mb.macroblock[0].start, 1.001) && mb.macroblock[0].end - mb.macroblock[0].start < 0.05);
    auto big = O;
    big.mb_area_pct = 1.0;  // 템플릿 임계값이 video pipe에 전달됨: 0.33 % 블록은 더 이상 집계되지 않음
    assert(analyze(S("macroblock.ts"), big).macroblock.empty());
    for (auto* x : {&m, &cb, &ss, &fl, &l, &f})
        if (!x->macroblock.empty()) std::fprintf(stderr, "4001 false positive at %.3f\n", x->macroblock[0].start);
    assert(m.macroblock.empty() && cb.macroblock.empty() && ss.macroblock.empty() && fl.macroblock.empty() && l.macroblock.empty());
    // 4001: Y=U=V=0 초록 채움(BSCV)은 경계가 없고 컷 프레임이어도 잡힘
    auto zf = analyze(S("zerofill.ts"), O);
    assert(zf.macroblock.size() == 1 && near(zf.macroblock[0].start, 1.001));

    // 103: 손상 패킷이 보고됨; 101 요약 행
    auto cor = analyze(S("corrupt.ts"), O);
    assert(!cor.decode_errors.empty() && cor.macroblock.empty());  // 오류 창 차분 검사: 깨끗한 블랙 화면엔 없음
    bool gop = false, loud = false;
    for (auto& [k, v] : d.summary) gop |= k == "gop", loud |= k.rfind("loudness", 0) == 0;
    assert(gop && loud);

    bool threw = false;
    try { analyze(S("missing.ts"), O); } catch (const std::runtime_error&) { threw = true; }
    assert(threw);

    std::puts("test_analyze OK");
}
