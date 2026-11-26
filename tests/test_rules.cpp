#undef NDEBUG
#include <cassert>
#include <cstdio>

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
    std::vector<Instance> many(150, Instance{0, 1, -1});
    auto it = make_item("4002.001", "Black", many);
    assert(it.instances.size() == 100 && it.truncated);
    assert(!make_item("6002", "Silence", {}).truncated);
    // template values
    assert(builtin_template("AMUZ_ORIGIN")->black_s == 4.0);
    assert(builtin_template("AMUZ_ORIGIN")->silence_db == -70.0);
    assert(builtin_template("AMUZ_TRANSCODED")->freeze_s == 2.0);
    assert(!builtin_template("NOPE"));
    std::puts("test_rules OK");
}
