#undef NDEBUG
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include "probe.h"
#include "ts_check.h"

using Bytes = std::vector<uint8_t>;

static std::string S(const char* name) { return std::string(SAMPLES_DIR) + "/" + name; }
static Bytes load(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(f), {});
}
static std::string save(const char* name, const Bytes& b) {
    std::string p = std::string(TMP_DIR) + "/" + name;
    std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(b.data()), b.size());
    return p;
}
static int pid(const Bytes& b, size_t i) { return (b[i * 188 + 1] & 0x1F) << 8 | b[i * 188 + 2]; }
static Bytes without_pid(const Bytes& b, int p) {
    Bytes out;
    for (size_t i = 0; i < b.size() / 188; ++i)
        if (pid(b, i) != p) out.insert(out.end(), b.begin() + i * 188, b.begin() + (i + 1) * 188);
    return out;
}
static const ItemResult& item(const TsResult& r, const std::string& id) {
    for (const auto& it : r.items)
        if (it.id == id) return it;
    assert(!"no such item");
    return r.items[0];
}
static size_t count(const TsResult& r, const char* id) { return item(r, id).instances.size(); }
static void dump(const char* what, const TsResult& r) {
    for (const auto& it : r.items)
        for (const auto& i : it.instances) std::fprintf(stderr, "%s %s %.3f @%lld %s\n", what, it.id.c_str(), i.start, i.pos, i.note.c_str());
}
static bool has(const ProbeResult& r, const char* code) {
    for (const auto& f : r.findings)
        if (f.code == code) return true;
    for (const auto& row : probe_section(r).rows) std::fprintf(stderr, "  %s: %s\n", row.first.c_str(), row.second.c_str());
    return false;
}

int main() {
    // ---- 300: clean VBR TS has no errors, 2.4 is N/A ----
    auto clean = ts_check(S("motion.ts"));
    dump("clean", clean);
    for (const auto& it : clean.items) assert(it.instances.empty());
    assert(clean.packet_size == 188 && clean.pat && clean.es.size() == 2);
    assert(item(clean, "300.2.4").na && !item(clean, "300.1.4").na);

    Bytes ts = load(S("motion.ts"));
    size_t mid = ts.size() / 188 / 2;
    while (pid(ts, mid) != 0x100) ++mid;  // a video packet (ffmpeg's first ES PID)

    Bytes drop = ts;
    drop.erase(drop.begin() + mid * 188, drop.begin() + (mid + 1) * 188);
    assert(count(ts_check(save("drop.ts", drop)), "300.1.4") == 1);

    Bytes tei = ts;
    tei[mid * 188 + 1] |= 0x80;
    assert(count(ts_check(save("tei.ts", tei)), "300.2.1") == 1);

    size_t pat = 0;
    for (size_t i = 0, seen = 0; i < ts.size() / 188; ++i)
        if (pid(ts, i) == 0 && ++seen == 2) {
            pat = i;
            break;
        }
    Bytes badpat = ts;
    badpat[pat * 188 + 5 + 8] ^= 0xFF;  // first program_number byte of the PAT section
    auto bp = ts_check(save("badpat.ts", badpat));
    assert(count(bp, "300.2.2") == 1 && item(bp, "300.2.2").instances[0].pos == (long long)pat * 188);

    auto sync = ts_check(S("corrupt.ts"));  // 20 zeroed packets in the middle
    assert(count(sync, "300.1.1") == 1 && count(sync, "300.1.2") == 1);

    auto pcr = ts_check(S("pcr200.ts"));
    dump("pcr200", pcr);
    assert(count(pcr, "300.2.3") >= 1 && count(pcr, "300.1.4") == 0);

    auto pat1 = ts_check(S("pat1s.ts"));
    dump("pat1s", pat1);
    assert(count(pat1, "300.1.3") >= 1 && count(pat1, "300.1.5") >= 1);
    assert(pat1.items[2].instances[0].end - pat1.items[2].instances[0].start > 0.5);

    auto cbr = ts_check(S("cbr.ts"));
    dump("cbr", cbr);
    assert(!item(cbr, "300.2.4").na);
    for (const auto& it : cbr.items) assert(it.instances.empty());
    Bytes jit = load(S("cbr.ts"));
    for (size_t i = jit.size() / 188 / 2;; ++i) {  // move one mid-file PCR by 1 base tick (11 us)
        uint8_t* b = &jit[i * 188];
        if (!((b[3] & 0x20) && b[4] >= 7 && (b[5] & 0x10))) continue;
        uint64_t base = uint64_t(b[6]) << 25 | b[7] << 17 | b[8] << 9 | b[9] << 1 | b[10] >> 7;
        ++base;
        b[6] = base >> 25, b[7] = base >> 17, b[8] = base >> 9, b[9] = base >> 1, b[10] = (b[10] & 0x7F) | (base & 1) << 7;
        break;
    }
    assert(count(ts_check(save("jitter.ts", jit)), "300.2.4") >= 1);

    auto nopat_ts = ts_check(save("nopat.ts", without_pid(ts, 0)));
    assert(!nopat_ts.pat && count(nopat_ts, "300.1.3") == 1);

    // ---- 102 / 102-D ----
    auto pc = probe(S("motion.ts"));
    assert(pc.format == "ts" && pc.findings.empty() && probe_item(pc).instances.empty() && !pc.stop());
    auto pm = probe(S("clean.mp4"));
    assert(pm.format == "mp4" && pm.findings.empty());

    auto e = probe(save("empty.ts", {}));
    assert(has(e, "D01") && e.stop() && probe_item(e).instances.size() == 1);

    Bytes rnd(200000);
    std::mt19937 rng(1);
    for (auto& c : rnd) c = rng() & 0xFF;
    auto pr = probe(save("random.ts", rnd));
    assert(has(pr, "D02") && pr.stop() && pr.findings[0].msg.find("전송 미완료") == std::string::npos);
    auto pz = probe(save("zeros.ts", Bytes(65536, 0)));
    assert(has(pz, "D02") && pz.findings[0].msg.find("전송 미완료") != std::string::npos);

    Bytes mp4 = load(S("clean.mp4"));
    auto mis = probe(save("mp4_as.ts", mp4));
    assert(mis.format == "mp4" && has(mis, "D03") && !mis.stop() && probe_item(mis).instances.empty());

    Bytes nomoov = mp4;
    std::string s(nomoov.begin(), nomoov.end());
    size_t m = s.find("moov") - 4;
    size_t msz = size_t(nomoov[m]) << 24 | nomoov[m + 1] << 16 | nomoov[m + 2] << 8 | nomoov[m + 3];
    nomoov.erase(nomoov.begin() + m, nomoov.begin() + m + msz);
    auto p20 = probe(save("nomoov.mp4", nomoov));
    assert(has(p20, "D20") && p20.stop());

    Bytes cut = mp4;
    cut.resize(mp4.size() * 6 / 10);
    auto p21 = probe(save("cut.mp4", cut));
    assert(has(p21, "D21") && !p21.stop() && probe_item(p21).instances.size() >= 1);

    auto p11 = probe(save("nopat.ts", without_pid(ts, 0)));
    assert(has(p11, "D11") && !p11.stop());
    auto p12 = probe(save("nopmt.ts", without_pid(ts, 0x1000)));
    assert(has(p12, "D12"));

    Bytes tail = ts;
    tail.resize(ts.size() - 100);
    auto p15 = probe(save("tail.ts", tail));
    assert(has(p15, "D15") && p15.findings[0].pos == (long long)(tail.size() / 188 * 188));

    Bytes scr = ts;
    for (size_t i = 0; i < scr.size() / 188; ++i)
        if (pid(scr, i) == 0x100 || pid(scr, i) == 0x101) scr[i * 188 + 3] |= 0x80;
    auto p14 = probe(save("scrambled.ts", scr));
    assert(has(p14, "D14") && p14.stop());

    auto p10 = probe(S("corrupt.ts"));
    assert(has(p10, "D10") && !p10.stop());

    // ---- MXF: clean, cut at 60 % (D31), header partition turned into a body partition (D30) ----
    auto pmx = probe(S("clean.mxf"));
    assert(pmx.format == "mxf" && pmx.findings.empty());
    Bytes mxf = load(S("clean.mxf"));
    Bytes mcut(mxf.begin(), mxf.begin() + mxf.size() * 6 / 10);
    auto p31 = probe(save("cut.mxf", mcut));
    assert(has(p31, "D31") && !p31.stop());
    mxf[13] = 0x03;
    auto p30 = probe(save("nohead.mxf", mxf));
    assert(has(p30, "D30") && p30.stop());

    // ---- PS: clean MPEG-2 PS, then one pack header followed by noise (D40) ----
    auto pps = probe(S("clean.mpg"));
    assert(pps.format == "ps" && !has(pps, "D40"));
    Bytes noise(100000);
    std::mt19937 rng7(7);
    for (auto& c : noise) c = uint8_t(rng7());
    noise[0] = 0, noise[1] = 0, noise[2] = 1, noise[3] = 0xBA;
    assert(has(probe(save("onepack.mpg", noise)), "D40"));

    // ---- HLS: absolute segment paths; missing segment, encryption, missing URI ----
    auto m3u8 = [&](const char* name, const std::string& body) {
        std::string p = std::string(TMP_DIR) + "/" + name;
        std::ofstream(p) << "#EXTM3U\n#EXT-X-TARGETDURATION:10\n" << body;
        return probe(p);
    };
    std::string seg = "#EXTINF:3,\n" + S("motion.ts") + "\n";
    auto hok = m3u8("ok.m3u8", seg + "#EXT-X-ENDLIST\n");
    assert(hok.format == "hls" && hok.findings.empty());
    auto hmiss = m3u8("miss.m3u8", seg + "#EXTINF:3,\nnope.ts\n");
    assert(has(hmiss, "D50") && !hmiss.stop());
    assert(m3u8("key.m3u8", "#EXT-X-KEY:METHOD=AES-128,URI=\"k\"\n" + seg).stop());
    auto huri = m3u8("nouri.m3u8", seg + "#EXTINF:3,\n");
    assert(has(huri, "D50") && !huri.stop());

    std::puts("test_container OK");
}
