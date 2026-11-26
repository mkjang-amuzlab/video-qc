#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <fstream>
#include <string>

#include "rules.h"
#include "tmpl.h"

int main() {
    // strictly greater: exactly 4.0 s is not an error, 4.001 s is
    assert(judge({{1.0, 5.0}}, 4.0, 10.0).empty());
    assert(judge({{1.0, 5.001}}, 4.0, 10.0).size() == 1);
    // open interval closes at file end
    auto r = judge({{3.0, kOpen}}, 6.0, 10.0);
    assert(r.size() == 1 && r[0].end == 10.0);
    // negative times (audio before first video frame) are not "open"
    auto n = judge({{-0.5, -0.2}}, 0.1, 10.0);
    assert(n.size() == 1 && n[0].end == -0.2);
    // sorted by start, channel preserved
    auto s = judge({{5, 12, 1}, {0, 8, 0}}, 6.0, 20.0);
    assert(s.size() == 2 && s[0].channel == 0 && s[1].channel == 1);
    // cap at 100
    std::vector<Instance> many(150, Instance{0, 1, -1, -1, {}});
    auto it = make_item("4002.001", "Black", many);
    assert(it.instances.size() == 100 && it.truncated);
    assert(!make_item("6002", "Silence", {}).truncated);
    // template values
    assert(builtin_template("AMUZ_ORIGIN")->black_s == 4.0);
    assert(builtin_template("AMUZ_ORIGIN")->silence_db == -70.0);
    assert(builtin_template("AMUZ_TRANSCODED")->freeze_s == 2.0);
    assert(!builtin_template("NOPE"));

    // template JSON: overrides AMUZ_ORIGIN, rejects unknown keys / broken JSON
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

    // 4022: 8 frames apart -> error, 9 -> ok, flash (back to the same picture) -> skipped
    Cut c1{1.0, {}, {}}, c2{1.0 + 8 / 30.0, {}, {}}, c3{1.0 + 9 / 30.0, {}, {}};
    c1.before.fill(30);   // blue before the first cut
    c2.at.fill(150);      // green at the second cut
    c3.at.fill(150);
    assert(short_scenes({c1, c2}, 30, 8).size() == 1);
    assert(short_scenes({c1, c3}, 30, 8).empty());
    c2.at.fill(32);  // back to (almost) blue: flash
    assert(short_scenes({c1, c2}, 30, 8).empty());

    // 4023: 320 wide, 1 % = 3.2 px
    Detections dc;
    dc.width = 320, dc.height = 240, dc.duration = 5;
    dc.crop_x1 = 10, dc.crop_x2 = 319 - 30, dc.crop_y1 = 0, dc.crop_y2 = 239;
    auto nc = not_centered(dc, 0.01);
    assert(nc.size() == 1 && nc[0].end == 5 && nc[0].note.find("right=30") != std::string::npos);
    dc.crop_x2 = 319 - 12;
    assert(not_centered(dc, 0.01).empty());
    dc.crop_x1 = 319, dc.crop_x2 = 0;  // nothing but black: not judged
    assert(not_centered(dc, 0.01).empty());

    // all channels silent at once
    std::vector<Interval> sil = {{2, 9, 0}, {3, 8, 1}, {12, kOpen, 0}, {11, kOpen, 1}};
    auto as = all_silent(sil, 2, 20);
    assert(as.size() == 2 && as[0].start == 3 && as[0].end == 8 && as[0].channel == -2 && as[1].start == 12 &&
           as[1].end == 20);
    assert(all_silent(sil, 0, 20).empty());
    assert(all_silent(sil, 3, 20).empty());  // channel 2 never silent
    auto mi = merge_all_channels(judge(sil, 1, 20), judge(as, 1, 20));
    // ch0 [2,9] and ch1 [11,20] stick out of the "all" spans: kept; ch1 [3,8] and ch0 [12,20]: replaced
    assert(mi.size() == 4 && mi[0].channel == 0 && mi[1].channel == -2 && mi[2].channel == 1 && mi[3].channel == -2);

    // black with silence: overlap only
    auto bi = intersect({{1, 6}}, as, 20);
    assert(bi.size() == 1 && bi[0].start == 3 && bi[0].end == 6);
    std::puts("test_rules OK");
}
