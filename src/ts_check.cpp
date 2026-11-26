#include "ts_check.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <stdexcept>

namespace {

enum Check { SYNC_LOSS, SYNC_BYTE, PAT, CC, PMT, PID, TEI, CRC, PCR, PCR_ACC, PTS, DTS_PTS, DTS_ORDER, START, N_CHECKS };
const char* kId[N_CHECKS] = {"300.1.1", "300.1.2", "300.1.3", "300.1.4", "300.1.5", "300.1.6", "300.2.1",
                             "300.2.2", "300.2.3", "300.2.4", "300.2.5", "300.3.1", "300.3.2", "300.3.3"};
const char* kName[N_CHECKS] = {"TS_sync_loss",       "Sync_byte_error", "PAT_error",          "Continuity_count_error",
                               "PMT_error",          "PID_error",       "Transport_error",    "CRC_error",
                               "PCR_error",          "PCR_accuracy_error", "PTS_error",       "DTS_after_PTS",
                               "DTS_not_increasing", "Stream_start_after_PMT"};

constexpr long long kWrap = (1LL << 33) * 300;  // PCR wraps at 2^33 * 300 ticks of 27 MHz
constexpr uint64_t kPtsMask = (1ULL << 33) - 1;
constexpr double kTick = 27e6;

enum Kind { NONE, PMT_PID, ES };

struct Pt { long long pos, t; };  // byte offset, unwrapped PCR ticks since the PID's first PCR

struct Pid {
    Kind kind = NONE;
    int stream_type = 0;
    int cc = -1;
    bool dup = false, disc = false;
    long long count = 0, scrambled = 0, last = -1, first_pes = -1, declared = -1;
    // PSI
    std::vector<uint8_t> sec;
    long long sec_pos = 0, psi_last = -1;
    bool pmt_ok = false;
    // PCR
    bool pcr_have = false;
    long long pcr_raw = 0, pcr_pos = 0, pcr_t = 0;
    double pcr_rate = 0;  // ticks per byte
    std::vector<Pt> pcrs;
    // PES
    bool ts_have = false;
    uint64_t dts = 0, max_pts = 0;
    long long pts_pos = 0;
};

struct Ev { long long a, b; std::string note; };

uint32_t crc32_mpeg(const uint8_t* p, int n) {
    uint32_t c = 0xFFFFFFFF;
    for (int i = 0; i < n; ++i) {
        c ^= uint32_t(p[i]) << 24;
        for (int k = 0; k < 8; ++k) c = (c & 0x80000000) ? (c << 1) ^ 0x04C11DB7 : c << 1;
    }
    return c;
}

uint64_t ts33(const uint8_t* p) {
    return (uint64_t(p[0] >> 1 & 7) << 30) | (uint64_t(p[1]) << 22) | (uint64_t(p[2] >> 1) << 15) |
           (uint64_t(p[3]) << 7) | (p[4] >> 1);
}
bool ahead(uint64_t a, uint64_t b) { return ((a - b) & kPtsMask) < (1ULL << 32); }  // a >= b modulo 2^33

std::string fmt(const char* f, long long a = 0, long long b = 0, long long c = 0) {
    char s[160];
    std::snprintf(s, sizeof s, f, a, b, c);
    return s;
}

struct Scanner {
    std::vector<Pid> pids = std::vector<Pid>(8192);
    std::vector<Ev> ev[N_CHECKS];
    std::vector<int> pmt_list, es_list;
    int tb = -1;  // time-base PCR PID
    long long nulls = 0, packets = 0;
    bool pat = false;

    void add(int c, long long a, long long b, std::string note) {
        if (ev[c].size() <= 100) ev[c].push_back({a, b, std::move(note)});  // make_item caps at 100
    }

    // Seconds at byte offset pos, from the time-base PCR points seen so far.
    double at(long long pos) const {
        if (tb < 0) return 0;
        const auto& v = pids[tb].pcrs;
        if (v.empty() || pos <= v[0].pos) return 0;
        auto it = std::upper_bound(v.begin(), v.end(), pos, [](long long p, const Pt& x) { return p < x.pos; });
        if (it == v.end()) {
            if (v.size() < 2) return v.back().t / kTick;
            it = v.end() - 1;
        }
        const Pt &a = *(it - 1), &b = *it;
        return (a.t + double(b.t - a.t) * (pos - a.pos) / (b.pos - a.pos)) / kTick;
    }

    void gap(int c, long long& last, long long pos, double limit, const std::string& what) {
        if (last >= 0 && at(pos) - at(last) > limit)
            add(c, last, pos, what + fmt(" absent %lld ms", (long long)((at(pos) - at(last)) * 1000)));
        last = pos;
    }

    void pcr(Pid& s, long long raw, long long pos, bool disc) {
        if (s.pcr_have) {
            long long d = ((raw - s.pcr_raw) % kWrap + kWrap) % kWrap;
            long long bytes = pos - s.pcr_pos;
            // TR 101 290 2.3: consecutive PCRs must differ by 0..100 ms unless discontinuity_indicator is set.
            // Over 1 s (or backwards, which wraps to huge) is a discontinuity; the time base then continues
            // at the last byte rate instead of following the jump.
            bool jump = d > kTick;
            if (!disc && d > 0.1 * kTick)
                add(PCR, s.pcr_pos, pos, jump ? std::string("PCR discontinuity without indicator") : fmt("PCR interval %lld ms", d / 27000));
            if (!jump && bytes > 0) s.pcr_rate = double(d) / bytes;
            s.pcr_t += jump ? (long long)(s.pcr_rate * bytes) : d;
        }
        s.pcr_have = true;
        s.pcr_raw = raw;
        s.pcr_pos = pos;
        s.pcrs.push_back({pos, s.pcr_t});
    }

    void section(Pid& s, int pid, const uint8_t* p, int len, long long pos) {
        if ((p[1] & 0x80) && crc32_mpeg(p, len) != 0) {
            add(CRC, pos, pos, fmt("PID 0x%04llx table_id 0x%02llx", pid, p[0]));
            return;
        }
        if (pid == 0) {
            if (p[0] != 0) return add(PAT, pos, pos, fmt("table_id 0x%02llx on PID 0", p[0]));
            gap(PAT, s.psi_last, pos, 0.5, "PAT");
            pat = true;
            for (int i = 8; i + 4 <= len - 4; i += 4) {
                int prog = p[i] << 8 | p[i + 1], ppid = (p[i + 2] & 0x1F) << 8 | p[i + 3];
                if (prog && pids[ppid].kind == NONE) {
                    pids[ppid].kind = PMT_PID;
                    pmt_list.push_back(ppid);
                }
            }
        } else if (s.kind == PMT_PID) {
            if (p[0] != 2) return add(PMT, pos, pos, fmt("table_id 0x%02llx on PMT PID 0x%04llx", p[0], pid));
            if (len < 16) return;
            gap(PMT, s.psi_last, pos, 0.5, fmt("PMT PID 0x%04llx", pid));
            s.pmt_ok = true;
            int pcr_pid = (p[8] & 0x1F) << 8 | p[9];
            if (tb < 0 && pcr_pid != 0x1FFF) tb = pcr_pid;
            int i = 12 + ((p[10] & 0x0F) << 8 | p[11]);
            while (i + 5 <= len - 4) {
                int e = (p[i + 1] & 0x1F) << 8 | p[i + 2];
                if (pids[e].kind == NONE) {
                    pids[e].kind = ES;
                    pids[e].stream_type = p[i];
                    pids[e].declared = pos;
                    es_list.push_back(e);
                }
                i += 5 + ((p[i + 3] & 0x0F) << 8 | p[i + 4]);
            }
        }
    }

    // PSI payload: reassemble sections across packets (pointer_field on PUSI, 0xFF stuffing ends a packet).
    void psi(Pid& s, int pid, const uint8_t* p, int n, bool pusi, long long pos) {
        auto sec_len = [](const uint8_t* q) { return 3 + ((q[1] & 0x0F) << 8 | q[2]); };
        if (!pusi) {
            if (s.sec.empty()) return;
            s.sec.insert(s.sec.end(), p, p + n);
            if (s.sec.size() >= 3 && (int)s.sec.size() >= sec_len(s.sec.data())) {
                section(s, pid, s.sec.data(), sec_len(s.sec.data()), s.sec_pos);
                s.sec.clear();
            }
            return;
        }
        int ptr = p[0];
        ++p, --n;
        if (ptr > n) return s.sec.clear();
        if (!s.sec.empty()) {
            s.sec.insert(s.sec.end(), p, p + ptr);
            if (s.sec.size() >= 3 && (int)s.sec.size() >= sec_len(s.sec.data()))
                section(s, pid, s.sec.data(), sec_len(s.sec.data()), s.sec_pos);
            s.sec.clear();
        }
        p += ptr, n -= ptr;
        while (n > 0 && p[0] != 0xFF) {
            if (n >= 3 && sec_len(p) <= n) {
                section(s, pid, p, sec_len(p), pos);
                n -= sec_len(p), p += sec_len(p);
            } else {
                s.sec.assign(p, p + n);
                s.sec_pos = pos;
                return;
            }
        }
    }

    void pes(Pid& s, int pid, const uint8_t* p, int n, long long pos) {
        if (n < 14 || p[0] || p[1] || p[2] != 1) return;
        int sid = p[3];
        if (sid == 0xBC || sid == 0xBE || sid == 0xBF || sid == 0xF0 || sid == 0xF1 || sid == 0xF2 || sid == 0xF8 ||
            sid == 0xFF || (p[6] & 0xC0) != 0x80)
            return;
        int f = p[7] >> 6;
        if (f < 2 || (f == 3 && n < 19)) return;
        uint64_t pts = ts33(p + 9), dts = f == 3 ? ts33(p + 14) : pts;
        if (f == 3 && !ahead(pts, dts)) add(DTS_PTS, pos, pos, fmt("PID 0x%04llx DTS > PTS", pid));
        if (s.ts_have && !s.disc) {
            if (!ahead(dts, s.dts)) add(DTS_ORDER, pos, pos, fmt("PID 0x%04llx DTS decreased", pid));
            if (ahead(pts, s.max_pts)) {
                long long d = (pts - s.max_pts) & kPtsMask;
                if (d > 0.7 * 90000) add(PTS, s.pts_pos, pos, fmt("PID 0x%04llx PTS interval %lld ms", pid, d / 90));
                s.max_pts = pts;
                s.pts_pos = pos;
            }
        } else {
            s.max_pts = pts;
            s.pts_pos = pos;
        }
        s.dts = dts;
        s.ts_have = true;
        s.disc = false;
    }

    void packet(const uint8_t* b, long long pos) {
        ++packets;
        int pid = (b[1] & 0x1F) << 8 | b[2];
        bool tei = b[1] & 0x80, pusi = b[1] & 0x40;
        int tsc = b[3] >> 6, afc = b[3] >> 4 & 3, cc = b[3] & 0x0F;
        if (tei) add(TEI, pos, pos, fmt("PID 0x%04llx", pid));
        if (pid == 0x1FFF) {
            ++nulls;
            return;
        }
        Pid& s = pids[pid];
        ++s.count;
        if (tsc) ++s.scrambled;
        int off = 4;
        bool disc = false;
        if (afc & 2) {
            int len = b[4];
            off = 5 + len;
            if (off > 188) return;
            if (len > 0) {
                disc = b[5] & 0x80;
                if ((b[5] & 0x10) && len >= 7) {
                    long long base = (long long)b[6] << 25 | b[7] << 17 | b[8] << 9 | b[9] << 1 | b[10] >> 7;
                    pcr(s, base * 300 + ((b[10] & 1) << 8 | b[11]), pos, disc);
                }
            }
        }
        if (s.cc >= 0 && !disc) {
            if (!(afc & 1)) {
                if (cc != s.cc) add(CC, pos, pos, fmt("PID 0x%04llx CC %lld without payload changed", pid, cc));
            } else if (cc == s.cc) {
                if (s.dup) add(CC, pos, pos, fmt("PID 0x%04llx CC %lld repeated more than once", pid, cc));
                s.dup = true;
                return;  // duplicate packet: payload already processed
            } else if (cc != ((s.cc + 1) & 0x0F)) {
                add(CC, pos, pos, fmt("PID 0x%04llx CC expected %lld got %lld", pid, (s.cc + 1) & 0x0F, cc));
                s.sec.clear();
            }
        }
        if (afc & 1) s.dup = false;
        s.cc = cc;
        if (disc) s.disc = true;
        if (s.kind == ES) gap(PID, s.last, pos, 5.0, fmt("PID 0x%04llx", pid));
        s.last = pos;
        if (tei || !(afc & 1) || off >= 188) return;
        const uint8_t* p = b + off;
        int n = 188 - off;
        if (s.kind == ES) {
            if (pusi && s.first_pes < 0) s.first_pes = pos;
            if (pusi && !tsc) pes(s, pid, p, n, pos);
        } else if (pid == 0 || pid == 1 || pid == 0x10 || pid == 0x11 || s.kind == PMT_PID) {
            if (!tsc) psi(s, pid, p, n, pusi, pos);
            else if (pid == 0 || s.kind == PMT_PID) add(pid == 0 ? PAT : PMT, pos, pos, fmt("PID 0x%04llx scrambled", pid));
        }
    }
};

}  // namespace

int ts_find_sync(const uint8_t* b, size_t n, size_t* offset) {
    for (size_t q = 0; q < n; ++q) {
        if (b[q] != 0x47) continue;
        for (int S : {188, 192}) {
            int k = 0;
            while (k < 5 && q + k * S < n && b[q + k * S] == 0x47) ++k;
            if (k == 5 || (k >= 2 && q + k * S >= n)) {
                if (offset) *offset = q;
                return S;
            }
        }
    }
    return 0;
}

TsResult ts_check(const std::string& path, long long max_bytes) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open " + path);
    const size_t kChunk = 1 << 20;
    std::vector<uint8_t> buf;
    size_t p = 0;
    long long base = 0;  // file offset of buf[0]
    bool eof = false, limited = false;
    auto fill = [&](size_t need) {
        while (!eof && buf.size() - p < need) {
            buf.erase(buf.begin(), buf.begin() + p);
            base += p;
            p = 0;
            size_t old = buf.size();
            buf.resize(old + kChunk);
            f.read(reinterpret_cast<char*>(buf.data() + old), kChunk);
            buf.resize(old + f.gcount());
            if (f.gcount() == 0) eof = true;
            if (max_bytes >= 0 && base + (long long)buf.size() >= max_bytes) {
                buf.resize(max_bytes - base);
                eof = limited = true;
            }
        }
    };

    TsResult r;
    Scanner sc;
    fill(kChunk);
    size_t q0 = 0;
    int S = ts_find_sync(buf.data(), buf.size(), &q0);
    r.packet_size = S;
    if (S) {
        size_t expect = S == 192 ? 4 : 0;
        if (q0 != expect) sc.add(SYNC_LOSS, 0, q0, fmt("no sync in first %lld bytes", q0));
        p = q0;
        auto aligned = [&](size_t q) {
            for (int k = 0; k < 5 && q + k * S < buf.size(); ++k)
                if (buf[q + k * S] != 0x47) return false;
            return true;
        };
        for (;;) {
            fill(5 * S + 188);
            size_t avail = buf.size() - p;
            if (avail < 188) break;
            if (buf[p] == 0x47) {
                sc.packet(&buf[p], base + p);
                p += S;
                continue;
            }
            long long pos = base + p;
            sc.add(SYNC_BYTE, pos, pos, fmt("byte 0x%02llx", buf[p]));
            if (avail < S + 188u || buf[p + S] == 0x47) {  // one corrupted sync byte: skip the packet
                p += S;
                continue;
            }
            size_t q = p + 1;
            bool found = false;
            for (;;) {
                for (; q + 4 * S < buf.size() || (eof && q < buf.size()); ++q)
                    if (buf[q] == 0x47 && aligned(q)) {
                        found = true;
                        break;
                    }
                if (found || eof) break;
                p = q;
                fill(5 * S + 188);
                q = p;
            }
            sc.add(SYNC_LOSS, pos, base + q, fmt("resync after %lld bytes", base + q - pos));
            p = q;
            if (!found) break;
        }
    }
    long long end = base + buf.size();

    // End-of-file checks.
    for (int pid : sc.pmt_list)
        if (!sc.pids[pid].pmt_ok) {
            r.pmt_missing.push_back(pid);
            sc.add(PMT, 0, 0, fmt("no valid PMT on PID 0x%04llx", pid));
        }
    if (S && !sc.pat) sc.add(PAT, 0, 0, "no valid PAT");
    for (int pid : sc.es_list) {
        const Pid& s = sc.pids[pid];
        r.es.push_back({pid, s.stream_type, s.count, s.scrambled});
        if (s.count == 0) sc.add(PID, s.declared, s.declared, fmt("PID 0x%04llx declared in PMT, never present", pid));
        else if (!limited && sc.at(end) - sc.at(s.last) > 5.0)
            sc.add(PID, s.last, end, fmt("PID 0x%04llx absent until end of file", pid));
        if (s.first_pes > s.declared && sc.at(s.first_pes) - sc.at(s.declared) > 0.7)
            sc.add(START, s.declared, s.first_pes,
                   fmt("PID 0x%04llx starts %lld ms after PMT", pid,
                       (long long)((sc.at(s.first_pes) - sc.at(s.declared)) * 1000)));
    }
    bool cbr = sc.nulls > 0;
    if (cbr && sc.tb >= 0) {  // local linear prediction from the neighbouring PCRs
        const auto& v = sc.pids[sc.tb].pcrs;
        for (size_t i = 1; i + 1 < v.size(); ++i) {
            double pred = v[i - 1].t + double(v[i + 1].t - v[i - 1].t) * (v[i].pos - v[i - 1].pos) / (v[i + 1].pos - v[i - 1].pos);
            double err_ns = (v[i].t - pred) / kTick * 1e9;
            if (std::abs(err_ns) > 500) sc.add(PCR_ACC, v[i].pos, v[i].pos, fmt("PCR off by %lld ns", (long long)err_ns));
        }
    }

    r.pat = sc.pat;
    r.info.id = "300";
    r.info.title = "TS";
    r.info.rows = {{"packet_size", std::to_string(S)},
                   {"packets", std::to_string(sc.packets)},
                   {"pcr_pid", sc.tb < 0 ? "none" : fmt("0x%04llx", sc.tb)},
                   {"cbr", cbr ? "yes (null packets present)" : "no"}};
    if (limited) r.info.rows.push_back({"scanned_bytes", std::to_string(end)});
    for (int c = 0; c < N_CHECKS; ++c) {
        std::vector<Instance> inst;
        for (const auto& e : sc.ev[c]) inst.push_back({sc.at(e.a), sc.at(e.b), -1, e.a, e.note});
        r.items.push_back(make_item(kId[c], kName[c], std::move(inst)));
    }
    if (!S) {
        for (auto& it : r.items) it.na = true;
        r.info.rows.push_back({"note", "no TS sync found"});
    } else {
        if (!cbr) {
            r.items[PCR_ACC].na = true;
            r.info.rows.push_back({"300.2.4", "N/A: not CBR (no null packets)"});
        }
        if (sc.tb < 0) r.info.rows.push_back({"note", "no PCR: times are 0, interval checks inactive"});
    }
    return r;
}
