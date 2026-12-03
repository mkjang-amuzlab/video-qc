#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <fstream>
#include <string>

#include "rules.h"
#include "tmpl.h"

int main() {
    // 이상: 4.0 s 미만은 오류 아님, 정확히 4.0 s부터 오류
    assert(judge({{1.0, 4.999}}, 4.0, 10.0).empty());
    assert(judge({{1.0, 5.0}}, 4.0, 10.0).size() == 1);  // 정확히 임계값과 같으면 포함(recall 우선)
    assert(judge({{2.0, 2.0}}, 0, 10.0).empty());         // 임계값 0이면 길이 0 구간은 제외
    assert(judge({{1.0, 5.001}}, 4.0, 10.0).size() == 1);
    // 열린 구간은 파일 끝에서 닫힘
    auto r = judge({{3.0, kOpen}}, 6.0, 10.0);
    assert(r.size() == 1 && r[0].end == 10.0);
    // 음수 시각(첫 video 프레임 이전 오디오)은 "open"이 아님
    auto n = judge({{-0.5, -0.2}}, 0.1, 10.0);
    assert(n.size() == 1 && n[0].end == -0.2);
    // start 기준 정렬, 채널 유지
    auto s = judge({{5, 12, 1}, {0, 8, 0}}, 6.0, 20.0);
    assert(s.size() == 2 && s[0].channel == 0 && s[1].channel == 1);
    // 100개로 제한
    std::vector<Instance> many(150, Instance{0, 1, -1, -1, {}});
    auto it = make_item("4002.001", "Black", many);
    assert(it.instances.size() == 100 && it.truncated);
    assert(!make_item("6002", "Silence", {}).truncated);
    // 템플릿 값
    assert(builtin_template("AMUZ_ORIGIN")->black_s == 4.0);
    assert(builtin_template("AMUZ_ORIGIN")->silence_db == -70.0);
    assert(builtin_template("AMUZ_TRANSCODED")->freeze_s == 2.0);
    assert(!builtin_template("NOPE"));

    // 템플릿 JSON: AMUZ_ORIGIN을 덮어씀, 알 수 없는 키 / 깨진 JSON은 거부
    std::string err;
    std::ofstream("t_ok.json") << "{\"name\": \"CUST\", \"black_s\": 0.5, \"short_scene_frames\": 4,\n"
                                  " \"black_with_silence\": true, \"clip_dbfs\": -0.3}";
    auto j = load_template("t_ok.json", &err);
    assert(j && j->name == "CUST" && j->black_s == 0.5 && j->freeze_s == 6.0 && j->short_scene_frames == 4 &&
           j->black_with_silence && !j->freeze_with_silence && j->clip_dbfs == -0.3);
    std::ofstream("t_key.json") << "{\"blak_s\": 1}";
    assert(!load_template("t_key.json", &err) && err.find("blak_s") != std::string::npos);
    std::ofstream("t_bad.json") << "{\"black_s\": 1,";
    assert(!load_template("t_bad.json", &err));
    std::ofstream("t_type.json") << "{\"black_s\": \"1\"}";
    assert(!load_template("t_type.json", &err));
    assert(load_template("AMUZ_TRANSCODED", &err)->black_s == 0.2);
    assert(!load_template("NOPE", &err) && !load_template("missing.json", &err));

    // 4022: 8프레임 간격 -> 오류, 9 -> 정상, flash(같은 화면으로 복귀) -> 제외
    Cut c1{1.0, {}, {}}, c2{1.0 + 8 / 30.0, {}, {}}, c3{1.0 + 9 / 30.0, {}, {}};
    c1.before.fill(30);   // 첫 번째 컷 이전은 blue
    c2.at.fill(150);      // 두 번째 컷 시점은 green
    c3.at.fill(150);
    assert(short_scenes({c1, c2}, 30, 8).size() == 1);
    assert(short_scenes({c1, c3}, 30, 8).empty());
    c2.inner = 13;  // 짧은 샷 내부가 계속 바뀜(움직임): 제외
    assert(short_scenes({c1, c2}, 30, 8).empty());
    c2.inner = 12, c1.pre = 13;  // 앞 장면 끝이 불안정: 제외
    assert(short_scenes({c1, c2}, 30, 8).empty());
    c1.pre = 0, c2.post = 13;  // 뒤 장면 시작이 불안정: 제외
    assert(short_scenes({c1, c2}, 30, 8).empty());
    c2.post = 12;
    assert(short_scenes({c1, c2}, 30, 8).size() == 1);
    c1.at.fill(60), c2.at.fill(150);  // 같은 구조가 이어지면(짧은 샷 첫 화면 ~ 뒤 첫 화면) 제외
    for (int i = 0; i < 64; ++i) c1.at[i] = 40 + i, c2.at[i] = 80 + i;
    assert(short_scenes({c1, c2}, 30, 8).empty());
    for (int i = 0; i < 64; ++i) c2.at[i] = 150 - 2 * i;
    assert(short_scenes({c1, c2}, 30, 8).size() == 1);
    c2.at.fill(32);  // (거의) blue로 복귀: flash
    assert(short_scenes({c1, c2}, 30, 8).empty());

    // 4023: 폭 320, 1 % = 3.2 px
    Detections dc;
    dc.width = 320, dc.height = 240, dc.duration = 5;
    dc.crop_x1 = 10, dc.crop_x2 = 319 - 30, dc.crop_y1 = 0, dc.crop_y2 = 239;
    auto nc = not_centered(dc, 0.01);
    assert(nc.size() == 1 && nc[0].end == 5 && nc[0].note.find("right=30") != std::string::npos);
    dc.crop_x2 = 319 - 12;
    assert(not_centered(dc, 0.01).empty());
    dc.crop_x1 = 319, dc.crop_x2 = 0;  // 전부 black: 판정 안 함
    assert(not_centered(dc, 0.01).empty());

    // 모든 채널이 동시에 무음
    std::vector<Interval> sil = {{2, 9, 0}, {3, 8, 1}, {12, kOpen, 0}, {11, kOpen, 1}};
    auto as = all_silent(sil, 2, 20);
    assert(as.size() == 2 && as[0].start == 3 && as[0].end == 8 && as[0].channel == -2 && as[1].start == 12 &&
           as[1].end == 20);
    assert(all_silent(sil, 0, 20).empty());
    assert(all_silent(sil, 3, 20).empty());  // 채널 2는 무음 없음
    auto mi = merge_all_channels(judge(sil, 1, 20), judge(as, 1, 20));
    // ch0 [2,9], ch1 [11,20]은 "all" 구간 밖으로 벗어나 유지; ch1 [3,8], ch0 [12,20]은 대체됨
    assert(mi.size() == 4 && mi[0].channel == 0 && mi[1].channel == -2 && mi[2].channel == 1 && mi[3].channel == -2);

    // black과 무음: 겹치는 구간만
    auto bi = intersect({{1, 6}}, as, 20);
    assert(bi.size() == 1 && bi[0].start == 3 && bi[0].end == 6);
    std::puts("test_rules OK");
}
