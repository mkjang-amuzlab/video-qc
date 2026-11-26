#include "probe.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>

#include "ts_check.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

namespace {

constexpr long long kHead = 4 << 20;       // bytes of TS structure scanned
constexpr long long kMoovMax = 64 << 20;   // larger moov boxes are not parsed
constexpr long long kTooSmall = 1024;
constexpr double kDecodeS = 5.0;           // D62: first N seconds

using A = Finding::Action;

uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
uint64_t be64(const uint8_t* p) { return uint64_t(be32(p)) << 32 | be32(p + 4); }

std::string hex(long long v) {
    char s[24];
    std::snprintf(s, sizeof s, "0x%04llx", v);
    return s;
}

// ---- format detection ----

std::string magic(const std::vector<uint8_t>& h) {
    const uint8_t* b = h.data();
    size_t n = h.size();
    auto at = [&](size_t off, const char* s) { return n >= off + std::strlen(s) && !std::memcmp(b + off, s, std::strlen(s)); };
    if (at(0, "#EXTM3U") || at(0, "\xEF\xBB\xBF#EXTM3U")) return "hls";
    for (const char* t : {"ftyp", "moov", "mdat", "moof", "free", "wide", "skip"})
        if (at(4, t)) return "mp4";
    size_t off = 0;
    int S = ts_find_sync(b, std::min<size_t>(n, 5 * 192 + 1), &off);
    if (S == 188 && off == 0) return "ts";
    if (S == 192 && off == 4) return "m2ts";
    if (n >= 4 && !std::memcmp(b, "\x00\x00\x01\xBA", 4)) return "ps";
    if (at(0, "RIFF") && at(8, "WAVE")) return "wav";
    if (at(0, "RIFF") && at(8, "AVI ")) return "avi";
    if (at(0, "\x1A\x45\xDF\xA3")) return "mkv";
    static const uint8_t mxf[] = {0x06, 0x0E, 0x2B, 0x34, 0x02, 0x05, 0x01, 0x01, 0x0D, 0x01, 0x02};
    auto lim = h.begin() + std::min<size_t>(n, 65536 + sizeof mxf);
    if (std::search(h.begin(), lim, mxf, mxf + sizeof mxf) != lim) return "mxf";  // run-in up to 64 KB
    S = ts_find_sync(b, n, &off);  // TS after leading garbage (reported as D10)
    if (S) return S == 192 ? "m2ts" : "ts";
    return "";
}

// Formats an extension may legitimately hold; unknown extensions are not checked.
const char* ext_formats(std::string e) {
    for (auto& c : e) c = std::tolower((unsigned char)c);
    if (e == "ts" || e == "m2t" || e == "trp" || e == "tp" || e == "mts" || e == "m2ts") return " ts m2ts ";
    if (e == "mp4" || e == "m4v" || e == "m4a" || e == "mov" || e == "3gp" || e == "f4v") return " mp4 ";
    if (e == "mxf") return " mxf ";
    if (e == "mpg" || e == "mpeg" || e == "vob" || e == "ps" || e == "m2p") return " ps ";
    if (e == "m3u8" || e == "m3u") return " hls ";
    if (e == "wav") return " wav ";
    if (e == "avi") return " avi ";
    if (e == "mkv" || e == "webm" || e == "mka") return " mkv ";
    return nullptr;
}

// ---- TS ----

void ts_diag(const std::string& path, long long size, ProbeResult& r) {
    TsResult t = ts_check(path, kHead);
    for (const auto& i : t.items[0].instances) r.findings.push_back({"D10", "TS sync 손실: " + i.note, i.pos, A::Partial});
    if (!t.pat) r.findings.push_back({"D11", "PAT 없음 (앞 4 MB에 정상 PID 0 섹션 없음)", -1, A::Partial});
    for (int pid : t.pmt_missing) r.findings.push_back({"D12", "PMT 없음 (PID " + hex(pid) + ")", -1, A::Partial});
    size_t scrambled = 0, present = 0;
    for (const auto& e : t.es) {
        if (e.packets == 0) {
            r.findings.push_back({"D13", "PMT에 선언된 ES 패킷 없음 (PID " + hex(e.pid) + ", stream_type " + hex(e.stream_type) + ")", -1, A::Partial});
            continue;
        }
        ++present;
        if (e.scrambled) {
            ++scrambled;
            r.findings.push_back({"D14", "스크램블 ES (PID " + hex(e.pid) + ", " + std::to_string(e.scrambled * 100 / e.packets) + " % 패킷)", -1, A::Partial});
        }
    }
    if (scrambled && scrambled == present)
        for (auto& f : r.findings)
            if (f.code == "D14") f.action = A::Stop;
    // Last packet cut mid-way (only structure-visible truncation; packet-aligned cuts are not detectable here).
    if (t.packet_size) {
        std::vector<uint8_t> h(1 << 16);
        std::ifstream f(path, std::ios::binary);
        f.read(reinterpret_cast<char*>(h.data()), h.size());
        h.resize(f.gcount());
        size_t q0 = 0;
        int S = ts_find_sync(h.data(), h.size(), &q0);
        long long start = S == 192 ? (long long)q0 - 4 : (long long)q0;
        if (S && start >= 0 && (size - start) % S)
            r.findings.push_back({"D15", "TS 마지막 패킷 잘림 (" + std::to_string((size - start) % S) + "바이트)",
                                  size - (size - start) % S, A::Partial});
    }
}

// ---- MP4 ----

struct Trak {
    bool stsd = false, stsz = false, stco = false;
    uint32_t const_size = 0, count = 0;
    std::vector<uint32_t> sizes;
    std::vector<uint64_t> chunks;
    std::vector<std::pair<uint32_t, uint32_t>> stsc;  // first_chunk (1-based), samples_per_chunk
};
struct Moov {
    std::vector<Trak> traks;
    std::string enc;
};

void sample_entries(const uint8_t* b, size_t n, Moov& m) {
    for (size_t i = 8; i + 8 <= n;) {
        size_t sz = be32(b + i);
        if (sz < 8 || sz > n - i) return;
        if (!std::memcmp(b + i + 4, "encv", 4) || !std::memcmp(b + i + 4, "enca", 4)) {
            m.enc = std::string((const char*)b + i + 4, 4);
            for (size_t j = i + 8; j + 12 <= i + sz; ++j)
                if (!std::memcmp(b + j, "schm", 4)) m.enc += " schm=" + std::string((const char*)b + j + 8, 4);
        }
        i += sz;
    }
}

void walk(const uint8_t* p, size_t n, Moov& m, Trak* t) {
    for (size_t i = 0; i + 8 <= n;) {
        uint64_t sz = be32(p + i);
        size_t h = 8;
        if (sz == 1) {
            if (i + 16 > n) return;
            sz = be64(p + i + 8), h = 16;
        } else if (sz == 0) {
            sz = n - i;
        }
        if (sz < h || sz > n - i) return;
        std::string type((const char*)p + i + 4, 4);
        const uint8_t* b = p + i + h;
        size_t bn = sz - h;
        if (type == "trak") {
            m.traks.emplace_back();
            walk(b, bn, m, &m.traks.back());
        } else if (type == "mdia" || type == "minf" || type == "stbl") {
            walk(b, bn, m, t);
        } else if (type == "pssh") {
            if (m.enc.empty()) m.enc = "pssh";
        } else if (t && type == "stsd") {
            t->stsd = true;
            sample_entries(b, bn, m);
        } else if (t && type == "stsz" && bn >= 12) {
            t->stsz = true;
            t->const_size = be32(b + 4);
            t->count = be32(b + 8);
            if (!t->const_size)
                for (size_t k = 0; k < t->count && 12 + 4 * k + 4 <= bn; ++k) t->sizes.push_back(be32(b + 12 + 4 * k));
        } else if (t && type == "stz2") {
            t->stsz = true;  // compact sizes: presence only
        } else if (t && (type == "stco" || type == "co64") && bn >= 8) {
            t->stco = true;
            size_t w = type == "stco" ? 4 : 8;
            for (size_t k = 0, c = be32(b + 4); k < c && 8 + w * (k + 1) <= bn; ++k)
                t->chunks.push_back(w == 4 ? be32(b + 8 + 4 * k) : be64(b + 8 + 8 * k));
        } else if (t && type == "stsc" && bn >= 8) {
            for (size_t k = 0, c = be32(b + 4); k < c && 8 + 12 * (k + 1) <= bn; ++k)
                t->stsc.push_back({be32(b + 8 + 12 * k), be32(b + 12 + 12 * k)});
        }
        i += sz;
    }
}

// Byte offset of the first chunk whose samples end past EOF, -1 if none.
long long chunk_past_eof(const Trak& t, long long size) {
    uint64_t total = t.sizes.empty() ? t.count : t.sizes.size(), s = 0;
    size_t e = 0;
    for (size_t k = 0; k < t.chunks.size(); ++k) {
        while (e + 1 < t.stsc.size() && t.stsc[e + 1].first <= k + 1) ++e;
        uint64_t n = t.stsc.empty() ? 0 : std::min<uint64_t>(t.stsc[e].second, total - std::min(total, s)), sum = 0;
        if (t.sizes.empty()) sum = uint64_t(t.const_size) * n;
        else for (uint64_t j = 0; j < n; ++j) sum += t.sizes[s + j];
        s += n;
        if (t.chunks[k] + sum > (uint64_t)size) return t.chunks[k];
    }
    return -1;
}

void mp4_diag(const std::string& path, long long size, ProbeResult& r) {
    std::ifstream f(path, std::ios::binary);
    bool moov = false, mdat = false, moof = false;
    long long moov_off = 0, moov_size = 0;
    for (long long off = 0; off + 8 <= size;) {
        uint8_t h[16];
        f.seekg(off);
        f.read(reinterpret_cast<char*>(h), std::min<long long>(16, size - off));
        uint64_t sz = be32(h), hs = 8;
        if (sz == 1 && off + 16 <= size) sz = be64(h + 8), hs = 16;
        else if (sz == 0) sz = size - off;
        std::string type((const char*)h + 4, 4);
        if (sz < hs) {
            r.findings.push_back({"D21", "최상위 박스 크기 오류 ('" + type + "')", off, A::Partial});
            break;
        }
        if (sz > uint64_t(size - off)) {
            r.findings.push_back({"D21", "최상위 박스 '" + type + "'가 파일 끝을 넘음 (" + std::to_string(sz) + "바이트, 남은 " +
                                             std::to_string(size - off) + "바이트)", off, A::Partial});
            if (type == "mdat") mdat = true;
            break;
        }
        if (type == "moov") moov = true, moov_off = off + hs, moov_size = sz - hs;
        if (type == "mdat") mdat = true;
        if (type == "moof") moof = true;
        off += sz;
    }
    if (!moov) {
        if (moof) r.findings.push_back({"D24", "fMP4 moof만 있고 init(moov) 없음", -1, A::Stop});
        else r.findings.push_back({"D20", mdat ? "mdat만 있고 moov 없음 (녹화·전송 중단 추정)" : "moov 없음", -1, A::Stop});
        return;
    }
    if (moov_size > kMoovMax) return;  // ponytail: huge moov skipped; stream it if such files show up
    std::vector<uint8_t> buf(moov_size);
    f.seekg(moov_off);
    f.read(reinterpret_cast<char*>(buf.data()), moov_size);
    Moov m;
    walk(buf.data(), buf.size(), m, nullptr);
    if (!m.enc.empty()) {
        r.findings.push_back({"D23", "암호화 MP4 (" + m.enc + ")", moov_off - 8, A::Stop});
        return;
    }
    for (size_t i = 0; i < m.traks.size(); ++i) {
        const Trak& t = m.traks[i];
        std::string miss = std::string(t.stsd ? "" : " stsd") + (t.stsz ? "" : " stsz") + (t.stco ? "" : " stco/co64");
        if (!miss.empty()) {
            r.findings.push_back({"D22", "trak " + std::to_string(i + 1) + " 필수 박스 누락:" + miss, -1, A::Partial});
            continue;
        }
        long long c = chunk_past_eof(t, size);
        if (c >= 0) r.findings.push_back({"D21", "trak " + std::to_string(i + 1) + " 샘플이 파일 끝을 넘음 (잘림)", c, A::Partial});
    }
}

// ---- short decode (D60..D62) ----

void decode_diag(const std::string& path, ProbeResult& r) {
    AVFormatContext* fc = nullptr;
    if (avformat_open_input(&fc, path.c_str(), nullptr, nullptr) < 0) {
        r.findings.push_back({"D62", "libav가 파일을 열지 못함", -1, A::Stop});
        return;
    }
    avformat_find_stream_info(fc, nullptr);
    struct St { AVCodecContext* c = nullptr; bool done = false, expired = false; };
    std::vector<St> st(fc->nb_streams);
    std::vector<Finding> f;
    int total = 0, pending = 0;
    for (unsigned i = 0; i < fc->nb_streams; ++i) {
        const AVCodecParameters* par = fc->streams[i]->codecpar;
        bool video = par->codec_type == AVMEDIA_TYPE_VIDEO;
        if (!video && par->codec_type != AVMEDIA_TYPE_AUDIO) continue;
        ++total;
        std::string tag = "스트림 " + std::to_string(i) + " (" + avcodec_get_name(par->codec_id) + ")";
        const AVCodec* dec = avcodec_find_decoder(par->codec_id);
        if (!dec) {
            f.push_back({"D60", tag + ": 지원하지 않는 코덱", -1, A::Partial});
            continue;
        }
        if (video ? (par->width <= 0 || par->height <= 0) : (par->sample_rate <= 0 || par->ch_layout.nb_channels <= 0)) {
            f.push_back({"D61", tag + ": 코덱 파라미터 없음 (해상도·샘플레이트 0)", -1, A::Partial});
            continue;
        }
        st[i].c = avcodec_alloc_context3(dec);
        if (avcodec_parameters_to_context(st[i].c, par) < 0 || avcodec_open2(st[i].c, dec, nullptr) < 0) {
            avcodec_free_context(&st[i].c);
            f.push_back({"D61", tag + ": 디코더를 열 수 없음", -1, A::Partial});
            continue;
        }
        ++pending;
    }
    AVPacket* pkt = av_packet_alloc();
    AVFrame* fr = av_frame_alloc();
    for (int n = 0; pending > 0 && n < 20000 && av_read_frame(fc, pkt) >= 0; ++n) {
        if ((unsigned)pkt->stream_index < st.size()) {
            St& s = st[pkt->stream_index];
            const AVStream* as = fc->streams[pkt->stream_index];
            int64_t t0 = as->start_time == AV_NOPTS_VALUE ? 0 : as->start_time;
            if (s.c && !s.done && !s.expired) {
                if (pkt->pts != AV_NOPTS_VALUE && av_q2d(as->time_base) * (pkt->pts - t0) > kDecodeS) {
                    s.expired = true, --pending;
                } else if (avcodec_send_packet(s.c, pkt) >= 0 && avcodec_receive_frame(s.c, fr) >= 0) {
                    s.done = true, --pending;
                }
            }
        }
        av_packet_unref(pkt);
    }
    for (unsigned i = 0; i < st.size(); ++i) {
        if (!st[i].c) continue;
        if (!st[i].done && avcodec_send_packet(st[i].c, nullptr) >= 0 && avcodec_receive_frame(st[i].c, fr) >= 0) st[i].done = true;
        if (!st[i].done)
            f.push_back({"D62", "스트림 " + std::to_string(i) + ": 첫 5 s 안에 디코딩된 프레임 없음", -1, A::Partial});
        avcodec_free_context(&st[i].c);
    }
    av_frame_free(&fr);
    av_packet_free(&pkt);
    avformat_close_input(&fc);
    if (total == 0) f.push_back({"D60", "영상·오디오 스트림 없음", -1, A::Stop});
    if ((int)f.size() == total)
        for (auto& x : f) x.action = A::Stop;
    r.findings.insert(r.findings.end(), f.begin(), f.end());
}

// ---- MXF (D30/D31) ----

// Partition pack key (13 bytes; byte 13: 0x02 header, 0x03 body, 0x04 footer) and Random Index Pack key.
const uint8_t kPart[] = {0x06, 0x0E, 0x2B, 0x34, 0x02, 0x05, 0x01, 0x01, 0x0D, 0x01, 0x02, 0x01, 0x01};
const uint8_t kRip[] = {0x06, 0x0E, 0x2B, 0x34, 0x02, 0x05, 0x01, 0x01, 0x0D, 0x01, 0x02, 0x01, 0x01, 0x11, 0x01, 0x00};

void mxf_diag(const std::string& path, long long size, const std::vector<uint8_t>& head, ProbeResult& r) {
    auto it = std::search(head.begin(), head.end(), kPart, kPart + sizeof kPart);
    long long pos = it - head.begin();
    if (it == head.end() || pos + 14 > (long long)head.size() || head[pos + 13] != 0x02) {
        r.findings.push_back({"D30", "MXF 헤더 파티션 없음", it == head.end() ? -1 : pos, A::Stop});
        return;
    }
    // ponytail: walks every KLV with one seek each; fine for files up to a few GB, read in blocks if slow.
    std::ifstream f(path, std::ios::binary);
    bool footer = false;
    long long bad = -1;
    std::string why;
    uint8_t k[25];
    while (pos < size) {
        f.clear();
        f.seekg(pos);
        f.read(reinterpret_cast<char*>(k), sizeof k);
        size_t got = f.gcount();
        int ll = got >= 17 ? (k[16] < 0x80 ? 1 : 1 + (k[16] & 0x7F)) : 0;
        if (got < 17 || ll > 9 || (int)got < 16 + ll) { bad = pos, why = "마지막 KLV 헤더가 잘림"; break; }
        if (std::memcmp(k, kPart, 4)) { bad = pos, why = "KLV 키가 아님 (구조 깨짐)"; break; }
        if (!std::memcmp(k, kPart, sizeof kPart) && k[13] == 0x04) footer = true;
        uint64_t len = ll == 1 ? k[16] : 0;
        for (int i = 1; i < ll; ++i) len = len << 8 | k[16 + i];
        if (len > uint64_t(size - pos)) { bad = pos, why = "마지막 KLV 길이가 파일 끝을 넘음"; break; }
        pos += 16 + ll + (long long)len;
    }
    bool rip = false;
    if (size >= 20) {
        uint8_t t[4];
        f.clear();
        f.seekg(size - 4);
        f.read(reinterpret_cast<char*>(t), 4);
        long long n = be32(t);
        uint8_t key[16];
        if (n >= 20 && n <= size) {
            f.seekg(size - n);
            f.read(reinterpret_cast<char*>(key), 16);
            rip = f.gcount() == 16 && !std::memcmp(key, kRip, 16);
        }
    }
    std::string tail = footer || rip ? "" : " (Footer 파티션·RIP 없음)";
    if (bad >= 0)
        r.findings.push_back({"D31", "MXF 잘림: " + why + tail, bad, A::Partial});
    else if (!tail.empty())
        r.findings.push_back({"D31", "MXF Footer 파티션·RIP 없음 (기록 미완료 추정)", -1, A::Warn});
}

// ---- PS (D40) ----

void ps_diag(long long size, const std::vector<uint8_t>& head, ProbeResult& r) {
    static const uint8_t pack[] = {0x00, 0x00, 0x01, 0xBA};
    int n = 0;
    for (auto it = head.begin(); n < 2 && (it = std::search(it, head.end(), pack, pack + 4)) != head.end(); ++it) ++n;
    if (n < 2 && size > 64 * 1024)
        r.findings.push_back({"D40", "PS pack header 반복 없음 (앞 4 MB에 00 00 01 BA가 1개)", -1, A::Partial});
}

// ---- HLS (D50): playlist syntax, segment files, encryption ----

void hls_diag(const std::string& path, ProbeResult& r) {
    std::ifstream f(path);
    std::string line, dir = path.substr(0, path.find_last_of("/\\") + 1), missing;
    bool target = false, master = false, want_uri = false;
    int segs = 0, lost = 0, ln = 0;
    auto syntax = [&](const std::string& m) { r.findings.push_back({"D50", "플레이리스트 문법 오류 " + std::to_string(ln) + "행: " + m, -1, A::Warn}); };
    while (std::getline(f, line)) {
        ++ln;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        if (line[0] == '#') {
            bool inf = line.rfind("#EXTINF:", 0) == 0, var = line.rfind("#EXT-X-STREAM-INF:", 0) == 0;
            if ((inf || var) && want_uri) syntax("태그 뒤 URI 없음");
            if (inf || var) want_uri = true, master |= var;
            if (line.rfind("#EXT-X-TARGETDURATION:", 0) == 0) target = true;
            if (line.rfind("#EXT-X-KEY:", 0) == 0 && line.find("METHOD=NONE") == std::string::npos)
                r.findings.push_back({"D50", "EXT-X-KEY 암호화 (" + std::to_string(ln) + "행)", -1, A::Stop});
            continue;
        }
        if (!want_uri) syntax("#EXTINF 없는 URI");
        want_uri = false;
        ++segs;
        if (line.find("://") != std::string::npos) continue;  // ponytail: remote segments are not fetched
        std::string file = line.substr(0, line.find('?'));
        if (file[0] != '/' && !(file.size() > 1 && file[1] == ':')) file = dir + file;
        if (!std::ifstream(file)) lost++, missing = missing.empty() ? line : missing;
    }
    if (want_uri) syntax("마지막 태그 뒤 URI 없음");
    if (segs && !master && !target) syntax("#EXT-X-TARGETDURATION 없음");
    if (!segs) r.findings.push_back({"D50", "세그먼트·변형 스트림 없음", -1, A::Stop});
    if (lost)
        r.findings.push_back({"D50", "세그먼트 파일 없음 " + std::to_string(lost) + "/" + std::to_string(segs) + "개 (첫 번째: " + missing + ")",
                              -1, lost == segs ? A::Stop : A::Partial});
}

}  // namespace

bool ProbeResult::stop() const {
    return std::any_of(findings.begin(), findings.end(), [](const Finding& f) { return f.action == A::Stop; });
}

ProbeResult probe(const std::string& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) throw std::runtime_error("cannot open " + path);
    long long size = f.tellg();
    std::vector<uint8_t> head(std::min(size, kHead));
    f.seekg(0);
    f.read(reinterpret_cast<char*>(head.data()), head.size());
    f.close();

    ProbeResult r;
    if (size == 0) {
        r.findings.push_back({"D01", "빈 파일 (0바이트)", 0, A::Stop});
        return r;
    }
    r.format = magic(head);
    if (size < kTooSmall && r.format != "hls") {
        r.findings.push_back({"D01", "파일이 너무 작음 (" + std::to_string(size) + "바이트)", 0, A::Stop});
        return r;
    }
    if (r.format.empty()) {
        size_t z = std::min<size_t>(head.size(), 4096);
        bool zeros = std::all_of(head.begin(), head.begin() + z, [](uint8_t c) { return c == 0; });
        r.findings.push_back({"D02", std::string("형식 불명 (매직 바이트 불일치)") + (zeros ? ", 앞부분 0x00: 전송 미완료 추정" : ""), 0, A::Stop});
        return r;
    }
    if (r.unsupported()) return r;  // rejected by the CLI; skip the costly diagnostics
    size_t slash = path.find_last_of("/\\"), dot = path.find_last_of('.');
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) {
        const char* ok = ext_formats(path.substr(dot + 1));
        if (ok && !std::strstr(ok, (" " + r.format + " ").c_str()))
            r.findings.push_back({"D03", "확장자 " + path.substr(dot) + "와 실제 형식 " + r.format + " 불일치", -1, A::Warn});
    }
    if (r.format == "ts" || r.format == "m2ts") ts_diag(path, size, r);
    if (r.format == "mp4") mp4_diag(path, size, r);
    if (r.format == "mxf") mxf_diag(path, size, head, r);
    if (r.format == "ps") ps_diag(size, head, r);
    if (r.format == "hls") hls_diag(path, r);  // HLS segments are not decoded here
    if (!r.stop() && r.format != "hls") decode_diag(path, r);
    return r;
}

ItemResult probe_item(const ProbeResult& r) {
    std::vector<Instance> inst;
    for (const auto& f : r.findings)
        if (f.action != A::Warn) inst.push_back({0, 0, -1, f.pos, f.code + " " + f.msg});
    return make_item("102", "Quick_Scan", std::move(inst));
}

Section probe_section(const ProbeResult& r) {
    static const char* kAct[] = {"warn", "partial", "stop"};
    int worst = -1;
    for (const auto& f : r.findings) worst = std::max(worst, (int)f.action);
    Section s{"102-D", "재생 불가 진단", {{"format", r.format.empty() ? "unknown" : r.format},
                                         {"result", worst < 0 ? "ok" : kAct[worst]}}};
    for (const auto& f : r.findings)
        s.rows.push_back({f.code, f.msg + " [" + kAct[f.action] + "]" + (f.pos >= 0 ? " @" + std::to_string(f.pos) : "")});
    return s;
}
