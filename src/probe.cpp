// probe.cpp: 102 Quick Scan / 102-D "재생 불가 진단" 구현.
// 파이프라인 첫 단계로, 본 분석 전에 파일이 재생/분석 가능한지 싼 비용으로 판정한다.
// 흐름(probe()): 크기 확인 -> 앞 4 MB 읽기 -> 매직 바이트로 형식 판별 -> 확장자 일치 검사(D03)
//   -> 형식별 구조 진단(TS/MP4/MXF/PS/HLS) -> Stop이 없으면 libav로 짧은 디코드 시험(D60~D62).
// 각 진단은 Finding(code, msg, pos, action)을 쌓고, action이 Warn/Partial/Stop 중 무엇인지는
// "나머지 검사를 계속해도 되는가"로 결정한다:
//   Warn    = 경고만, 모든 검사 계속
//   Partial = 일부 스트림/구간만 쓸 수 없음 (나머지는 검사 가능)
//   Stop    = 재생/분석 불가, 품질 검사 생략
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

// 상수: kHead = 파일 앞에서 읽는 바이트 수(4 MiB; 형식 판별, TS 구조 스캔, MXF/PS 헤더 탐색에 공용).
// kMoovMax = 이보다 큰 moov 박스는 메모리에 올려 파싱하지 않음(진단 생략). kTooSmall = 이보다 작으면 D01
// (단 HLS 플레이리스트는 원래 작으므로 제외). kDecodeS = D62 판정에 쓰는 "처음 N초"(초 단위).
constexpr long long kHead = 4 << 20;       // TS 구조 스캔 바이트 수
constexpr long long kMoovMax = 64 << 20;   // 이보다 큰 moov box는 파싱하지 않는다
constexpr long long kTooSmall = 1024;
constexpr double kDecodeS = 5.0;           // D62: 처음 N초

using A = Finding::Action;

// be32/be64: big-endian(네트워크 바이트 순서) 정수 읽기. MP4 박스 크기, MXF 길이 등에 사용.
uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
uint64_t be64(const uint8_t* p) { return uint64_t(be32(p)) << 32 | be32(p + 4); }

// hex: PID/stream_type 등을 "0x0011" 형태(최소 4자리)로 표기 (메시지용).
std::string hex(long long v) {
    char s[24];
    std::snprintf(s, sizeof s, "0x%04llx", v);
    return s;
}

// ---- 포맷 감지 ----

// magic: 파일 앞부분 h(최대 4 MiB)의 매직 바이트로 컨테이너 형식을 판별한다.
// 반환: "hls","mp4","ts","m2ts","ps","wav","avi","mkv","mxf" 또는 ""(불명). 판별 순서가 곧 우선순위:
//  1) HLS: "#EXTM3U"(UTF-8 BOM 허용)  2) MP4: offset 4에 ftyp/moov/mdat/moof/free/wide/skip 박스 타입
//  3) TS/M2TS: 파일 맨 앞에서 sync(0x47)가 5패킷 연속 일치. 188바이트면 ts(offset 0),
//     192바이트면 m2ts(4바이트 TP_extra_header 뒤 offset 4에서 sync)
//  4) PS: 00 00 01 BA(pack start code)  5) RIFF/WAVE, RIFF/AVI , EBML(1A 45 DF A3, mkv/webm)
//  6) MXF: SMPTE UL 앞부분을 파일 앞 64 KB 안에서 검색(run-in 허용)
//  7) 마지막으로, 앞에 쓰레기 바이트가 있는 TS를 찾음(이 경우 offset != 0이므로 D10으로 별도 보고됨).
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
    if (std::search(h.begin(), lim, mxf, mxf + sizeof mxf) != lim) return "mxf";  // run-in 최대 64 KB
    S = ts_find_sync(b, n, &off);  // 앞쪽 쓰레기 바이트 뒤의 TS (D10으로 보고)
    if (S) return S == 192 ? "m2ts" : "ts";
    return "";
}

// ext_formats: 확장자(대소문자 무시)가 가질 수 있는 형식을 " ts m2ts " 처럼 공백으로 감싼 문자열로 반환.
// 호출 측이 " <format> "을 strstr로 찾아 D03(확장자-실제 형식 불일치) 여부를 판단한다.
// 모르는 확장자는 nullptr -> 검사하지 않음.
// 확장자가 정당하게 담을 수 있는 포맷. 알 수 없는 확장자는 검사하지 않는다.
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

// ts_diag: TS/M2TS 진단. ts_check()를 앞 4 MB(kHead)로 제한 실행하고 그 결과를 D-코드로 번역한다.
//  D10 = TS sync 손실(300.1.1 항목의 인스턴스를 그대로 사용; 앞에 쓰레기가 있거나 중간에 sync를 잃음)
//  D11 = PAT 없음: 앞 4 MB 안에 CRC가 맞는 PID 0 섹션이 없음
//  D12 = PAT에는 있으나 유효한 PMT 섹션이 없는 PMT PID
//  D13 = PMT에 선언됐지만 그 PID의 패킷이 하나도 없는 ES
//  D14 = 스크램블(transport_scrambling_control != 0) ES. 일부 ES만이면 Partial, 패킷이 있는
//        모든 ES가 스크램블이면 Stop으로 승격(복호 불가이므로 분석 의미 없음)
//  D15 = 파일 길이가 패킷 크기의 배수가 아님 -> 마지막 패킷 잘림
// 모두 기본 Partial이며 pos는 파일 byte offset.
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
        // 절반 이상일 때만 스크램블로 봄. 수신 오류 녹화본은 비트 오류로 scrambling 비트가 0~1 % 켜짐(utah-479)
        if (e.scrambled * 2 >= e.packets) {
            ++scrambled;
            r.findings.push_back({"D14", "스크램블 ES (PID " + hex(e.pid) + ", " + std::to_string(e.scrambled * 100 / e.packets) + " % 패킷)", -1, A::Partial});
        }
    }
    // 패킷이 존재하는 ES가 전부 스크램블이면 D14를 Stop으로 승격.
    if (scrambled && scrambled == present)
        for (auto& f : r.findings)
            if (f.code == "D14") f.action = A::Stop;
    // 마지막 패킷이 중간에 잘림 (구조로 보이는 잘림만 해당. 패킷 경계에서 잘린 경우는 여기서 감지 불가).
    // D15: 파일 앞 64 KB에서 첫 sync 위치(start)를 다시 찾는다. M2TS(192)는 sync가 패킷 시작보다
    // 4바이트 뒤이므로 start = q0 - 4. (파일 크기 - start) % 패킷크기 가 0이 아니면 마지막 패킷이 중간에 잘린 것.
    // pos는 잘린 마지막 패킷의 시작 offset(= size - 나머지 바이트).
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

// Trak: moov 안의 trak 하나에서 샘플 테이블(stbl) 진단에 필요한 정보만 모은 구조체.
//  stsd/stsz/stco = 각각 sample description / sample size / chunk offset 박스가 있었는지(필수 박스 검사, D22)
//  const_size = stsz의 고정 샘플 크기(0이면 sizes[]에 샘플별 크기), count = 샘플 수
//  chunks = stco(32bit)/co64(64bit)의 청크 파일 offset들
//  stsc = (first_chunk, samples_per_chunk) 런: 어느 청크부터 청크당 샘플 수가 얼마인지
struct Trak {
    bool stsd = false, stsz = false, stco = false;
    uint32_t const_size = 0, count = 0;
    std::vector<uint32_t> sizes;
    std::vector<uint64_t> chunks;
    std::vector<std::pair<uint32_t, uint32_t>> stsc;  // first_chunk (1부터 시작), samples_per_chunk
};
// Moov: moov 파싱 결과. traks = trak 목록, enc = 암호화 단서(encv/enca 샘플 엔트리와 schm 타입, 또는 "pssh"); 비어 있으면 비암호화.
struct Moov {
    std::vector<Trak> traks;
    std::string enc;
};

// sample_entries: stsd 박스 본문(b, n)을 훑어 암호화된 샘플 엔트리(encv/enca)를 찾는다.
// 찾으면 m.enc에 엔트리 타입과 그 안의 schm(scheme type, 예: cenc) 값을 기록. 8은 stsd의
// version/flags(4) + entry_count(4)를 건너뛰는 값.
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

// walk: MP4 박스 트리를 재귀로 순회하며 Moov m을 채운다. p[0..n)은 박스들이 나열된 영역,
// t는 현재 속한 trak(최상위 moov 직속이면 nullptr).
// 박스 헤더: size(4, big-endian) + type(4). size==1이면 뒤에 64bit largesize(헤더 16바이트),
// size==0이면 "부모 영역 끝까지". 크기가 비정상(헤더보다 작거나 영역 초과)이면 파싱을 중단(조용히 return).
// 내려가는 컨테이너: trak, mdia, minf, stbl. 수집: pssh(DRM 단서), stsd, stsz/stz2, stco/co64, stsc.
// stsz/stco/stsc 본문은 version/flags(4) 다음에 필드가 오므로 b+4, b+8 등의 offset이 나온다.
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
            t->stsz = true;  // compact sizes: 존재 여부만 기록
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

// chunk_past_eof: 샘플 테이블로 각 청크의 끝 위치를 계산해, 청크 끝이 파일 크기(size)를 넘는
// 첫 청크의 시작 offset을 반환한다(없으면 -1). 파일이 중간에 잘렸는데 moov는 온전한 경우를 잡는 용도.
// 계산: 청크 k의 샘플 수는 stsc 런에서 결정(런 인덱스 e를 k+1 기준으로 전진), 샘플 크기 합은
// 고정 크기면 const_size*n, 아니면 sizes[]의 해당 구간 합. 남은 샘플 수(total - s)를 넘지 않게 제한한다.
// 청크 끝 = chunks[k] + 합.
// 샘플이 EOF를 넘어 끝나는 첫 chunk의 바이트 오프셋, 없으면 -1.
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

// mp4_diag: MP4/MOV 진단.
//  1단계: 최상위 박스를 파일 전체에 걸쳐 헤더만 읽으며(seek) 순회. moov/mdat/moof 존재 여부를 기록.
//    D21 = 최상위 박스 크기가 헤더보다 작거나 파일 끝을 넘음(전송/기록 중단으로 잘림). Partial. 순회 중단.
//  2단계: moov가 없으면 Stop. moof만 있으면 D24(fMP4인데 init segment(moov) 없음),
//    그 외 D20(moov 없음; mdat만 있으면 "녹화·전송 중단 추정" - moov는 보통 녹화 종료 시 기록되므로).
//  3단계: moov를 통째로 읽어 walk() 파싱(kMoovMax 초과면 생략).
//    D23 = 암호화(encv/enca/pssh) -> Stop (복호 불가).
//    D22 = trak에 stsd/stsz/stco(co64) 중 필수 박스 누락 -> Partial (그 trak은 샘플 위치를 알 수 없음).
//    D21 = 샘플 테이블상 청크가 파일 끝을 넘음(mdat 잘림) -> Partial, pos는 해당 청크 offset.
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
    if (moov_size > kMoovMax) return;  // ponytail: 거대한 moov는 건너뜀. 그런 파일이 나오면 스트리밍 방식으로 처리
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

// ---- 짧은 디코드 (D60..D62) ----

// decode_diag: libav로 파일을 열어 각 영상/오디오 스트림의 첫 프레임이 실제로 디코딩되는지 시험.
// 컨테이너 구조가 멀쩡해도 코덱 문제로 재생이 안 되는 경우를 잡는다. Stop 판정이 없을 때만 호출됨(HLS 제외).
//  D62 = libav가 파일을 열지 못함(Stop), 또는 스트림이 첫 kDecodeS(5)초 안에 디코딩된 프레임을 못 냄(Partial)
//  D60 = 디코더가 없는 코덱(Partial), 또는 영상/오디오 스트림이 하나도 없음(Stop)
//  D61 = 코덱 파라미터 없음(해상도 또는 sample_rate/채널 수가 0) 혹은 디코더 open 실패(Partial)
// 절차: 스트림별로 디코더를 열고(pending=아직 판정 안 된 스트림 수) 패킷을 최대 20000개까지 읽는다.
// 패킷의 pts가 스트림 시작 + 5초를 넘으면 그 스트림은 expired(포기), 프레임이 하나 나오면 done.
// 마지막에 flush(null 패킷)해서 지연된 프레임을 한 번 더 시도. 마지막으로 "문제 있는 스트림 수 == 총 스트림 수"
// (= 쓸 수 있는 스트림이 하나도 없음)이면 모든 finding을 Stop으로 승격한다.
void decode_diag(const std::string& path, ProbeResult& r) {
    AVFormatContext* fc = nullptr;
    AVDictionary* opt = nullptr;
    av_dict_set(&opt, "probesize", "50000000", 0);  // 손상 TS: 기본 5 MB로는 시퀀스 헤더를 못 찾음 (analyze.cpp와 같은 값)
    av_dict_set(&opt, "analyzeduration", "20000000", 0);  // 20 s
    int oe = avformat_open_input(&fc, path.c_str(), nullptr, &opt);
    av_dict_free(&opt);
    if (oe < 0) {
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

// Partition pack key (13바이트. 13번째 바이트: 0x02 header, 0x03 body, 0x04 footer)와 Random Index Pack key.
const uint8_t kPart[] = {0x06, 0x0E, 0x2B, 0x34, 0x02, 0x05, 0x01, 0x01, 0x0D, 0x01, 0x02, 0x01, 0x01};
const uint8_t kRip[] = {0x06, 0x0E, 0x2B, 0x34, 0x02, 0x05, 0x01, 0x01, 0x0D, 0x01, 0x02, 0x01, 0x01, 0x11, 0x01, 0x00};

// mxf_diag: MXF 진단. MXF는 KLV(Key 16바이트 + BER Length + Value) 나열 구조.
//  D30 = 앞 4 MB(head)에서 Header Partition Pack(키 바이트 13 == 0x02)을 못 찾음 -> Stop
//  D31 = 헤더부터 KLV를 하나씩 따라가다 구조가 깨짐/마지막 KLV가 파일 끝을 넘음(Partial, pos=문제 KLV 위치),
//        또는 구조는 온전하나 Footer Partition(0x04)도 Random Index Pack(RIP)도 없음 -> 기록 미완료 추정(Warn).
// BER 길이: 첫 바이트 < 0x80이면 그 값이 길이(1바이트), 아니면 하위 7비트만큼의 바이트가 길이(최대 8바이트 -> ll<=9).
// 키 앞 4바이트(06 0E 2B 34, SMPTE UL 프리픽스)가 아니면 "KLV 키가 아님".
// RIP 확인: 파일 마지막 4바이트 = RIP 전체 길이(big-endian)이므로 size-n 위치의 키가 kRip과 같은지 본다.
void mxf_diag(const std::string& path, long long size, const std::vector<uint8_t>& head, ProbeResult& r) {
    auto it = std::search(head.begin(), head.end(), kPart, kPart + sizeof kPart);
    long long pos = it - head.begin();
    if (it == head.end() || pos + 14 > (long long)head.size() || head[pos + 13] != 0x02) {
        r.findings.push_back({"D30", "MXF 헤더 파티션 없음", it == head.end() ? -1 : pos, A::Stop});
        return;
    }
    // ponytail: KLV마다 seek 한 번씩 하며 순회. 수 GB 파일까지는 무방하고, 느리면 블록 단위로 읽을 것.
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

// ps_diag: MPEG Program Stream 진단. 앞 4 MB 안에서 pack start code(00 00 01 BA)를 최대 2개까지 센다.
// 64 KB보다 큰 파일인데 1개뿐이면 D40(pack header가 반복되지 않음 = PS 구조가 아니거나 손상) Partial.
void ps_diag(long long size, const std::vector<uint8_t>& head, ProbeResult& r) {
    static const uint8_t pack[] = {0x00, 0x00, 0x01, 0xBA};
    int n = 0;
    for (auto it = head.begin(); n < 2 && (it = std::search(it, head.end(), pack, pack + 4)) != head.end(); ++it) ++n;
    if (n < 2 && size > 64 * 1024)
        r.findings.push_back({"D40", "PS pack header 반복 없음 (앞 4 MB에 00 00 01 BA가 1개)", -1, A::Partial});
}

// ---- HLS (D50): 플레이리스트 문법, 세그먼트 파일, 암호화 ----

// hls_diag: HLS 플레이리스트(.m3u8)를 텍스트로 한 줄씩 검사. 모두 D50.
//  - 문법: #EXTINF / #EXT-X-STREAM-INF 태그 다음에는 URI 줄이 와야 하고(want_uri), 태그 없는 URI도 오류,
//    미디어 플레이리스트(master가 아님)에는 #EXT-X-TARGETDURATION 필요 -> Warn
//  - #EXT-X-KEY가 METHOD=NONE이 아니면 암호화 -> Stop
//  - 세그먼트/변형 스트림 URI가 하나도 없으면 Stop
//  - 로컬 세그먼트 파일(플레이리스트와 같은 폴더 기준 상대경로, 쿼리스트링 제거)이 없으면 D50:
//    전부 없으면 Stop, 일부만 없으면 Partial. "://"가 있는 원격 URI는 가져오지 않고 건너뜀.
// 세그먼트 내용 자체는 디코딩하지 않는다.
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
        if (line.find("://") != std::string::npos) continue;  // ponytail: 원격 세그먼트는 가져오지 않음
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

}  // namespace 끝

// ProbeResult::stop: Stop action finding이 하나라도 있으면 true (이후 품질 검사 생략 신호).
bool ProbeResult::stop() const {
    return std::any_of(findings.begin(), findings.end(), [](const Finding& f) { return f.action == A::Stop; });
}

// probe: 진단 진입점. 파일 전체 크기와 앞 min(size, 4 MiB) 바이트(head)를 읽은 뒤 순서대로 판정한다.
//  D01 = 0바이트 파일, 또는 1024바이트 미만(HLS 제외) -> Stop, 이후 검사 없이 즉시 반환
//  D02 = 형식 불명(매직 바이트 불일치) -> Stop. 앞 4096바이트가 전부 0x00이면 "전송 미완료 추정" 문구를 추가
//  unsupported(wav/avi/mkv)면 비싼 진단 없이 반환(CLI가 별도로 거부함)
//  D03 = 확장자가 알려진 것인데 실제 형식과 다름 -> Warn (검사는 계속)
// 그 다음 형식별 진단을 호출하고, Stop이 없고 HLS가 아니면 짧은 디코드 시험(D60~D62)을 수행한다.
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
    if (r.unsupported()) return r;  // CLI가 거부함. 비용이 큰 진단은 건너뜀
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
    if (r.format == "hls") hls_diag(path, r);  // HLS 세그먼트는 여기서 디코드하지 않음
    if (!r.stop() && r.format != "hls") decode_diag(path, r);
    return r;
}

// probe_item: QC 항목 "102"(Quick_Scan) 생성. Warn은 제외하고 Partial/Stop finding마다 인스턴스를 하나 만든다.
// Instance 필드는 {시작 시간 0, 끝 시간 0, (미사용) -1, byte 위치 f.pos, "Dxx 메시지"}. 시간은 파일 구조 진단이라 의미 없어 0.
ItemResult probe_item(const ProbeResult& r) {
    std::vector<Instance> inst;
    for (const auto& f : r.findings)
        if (f.action != A::Warn) inst.push_back({0, 0, -1, f.pos, f.code + " " + f.msg});
    return make_item("102", "Quick_Scan", std::move(inst));
}

// probe_section: 리포트 섹션 "102-D"(재생 불가 진단) 생성. 첫 두 행은 format(없으면 "unknown")과
// result: finding이 없으면 "ok", 있으면 가장 심각한 action(warn < partial < stop; enum 순서가 곧 심각도)의 이름.
// 이후 finding마다 1행: 키 = D-코드, 값 = "메시지 [action]" + 위치가 있으면 " @byte offset".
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
