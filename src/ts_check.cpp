// ts_check.cpp: MPEG-2 TS 구문/타이밍 검사(QC 항목 300.1.1 ~ 300.3.3) 구현.
// 파일을 1 MiB 청크로 스트리밍하며 188바이트(M2TS는 192) 패킷 단위로 Scanner에 먹이고,
// 파일 끝에서 PMT/PAT/PID 누락, 스트림 시작 지연, PCR 정확도를 마무리 검사한다.
// 구조: [packet() 패킷 헤더/적응 필드/CC] -> [psi()/section() PAT·PMT 재조립·파싱] / [pes() PTS·DTS] / [pcr() 시간 기준]
// 모든 시간은 "시간 기준 PCR PID(tb)의 PCR 점"들 사이를 byte 위치로 선형 보간해 초로 환산한다(Scanner::at).
// 이벤트(Ev)는 항목별로 최대 100개까지만 저장(make_item이 100개로 자르므로).
#include "ts_check.h"
#include "progress.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <stdexcept>

namespace {

// Check: 검사 항목 인덱스. kId/kName과 같은 순서이며 TsResult::items의 순서이기도 하다.
//  300.1.x (TR 101 290 Priority 1): 1 TS_sync_loss(sync를 잃음), 2 Sync_byte_error(sync byte != 0x47),
//    3 PAT_error(PAT 없음/주기 초과/table_id 오류/스크램블), 4 Continuity_count_error, 5 PMT_error, 6 PID_error(선언된 ES가 없음/오래 사라짐)
//  300.2.x (Priority 2): 1 Transport_error(TEI 비트), 2 CRC_error(PSI 섹션 CRC), 3 PCR_error(간격/불연속), 4 PCR_accuracy_error(CBR에서만),
//    5 PTS_error(PTS 간격 초과)
//  300.3.x: 1 DTS_after_PTS(DTS > PTS), 2 DTS_not_increasing, 3 Stream_start_after_PMT(PMT 이후 ES 시작 지연)
enum Check { SYNC_LOSS, SYNC_BYTE, PAT, CC, PMT, PID, TEI, CRC, PCR, PCR_ACC, PTS, DTS_PTS, DTS_ORDER, START, N_CHECKS };
const char* kId[N_CHECKS] = {"300.1.1", "300.1.2", "300.1.3", "300.1.4", "300.1.5", "300.1.6", "300.2.1",
                             "300.2.2", "300.2.3", "300.2.4", "300.2.5", "300.3.1", "300.3.2", "300.3.3"};
const char* kName[N_CHECKS] = {"TS_sync_loss",       "Sync_byte_error", "PAT_error",          "Continuity_count_error",
                               "PMT_error",          "PID_error",       "Transport_error",    "CRC_error",
                               "PCR_error",          "PCR_accuracy_error", "PTS_error",       "DTS_after_PTS",
                               "DTS_not_increasing", "Stream_start_after_PMT"};

// PCR은 27 MHz 시계: PCR = base(33bit, 90 kHz) * 300 + extension(9bit). 따라서 한 바퀴는 2^33*300 tick(약 26.5시간).
// PTS/DTS는 33bit 90 kHz 값이라 kPtsMask로 2^33 modulo 연산을 한다. kTick = 초당 27e6 tick.
constexpr long long kWrap = (1LL << 33) * 300;  // PCR은 27 MHz tick 기준 2^33 * 300에서 wrap
constexpr uint64_t kPtsMask = (1ULL << 33) - 1;
constexpr double kTick = 27e6;

// PID의 역할: NONE=미분류, PMT_PID=PAT이 가리킨 PMT를 싣는 PID, ES=PMT가 선언한 elementary stream.
enum Kind { NONE, PMT_PID, ES };

// Pt: PCR 한 점. pos=그 PCR이 있던 패킷의 파일 byte offset, t=첫 PCR 이후 누적 tick(wrap/불연속 보정 완료).
struct Pt { long long pos, t; };  // 바이트 오프셋, PID의 첫 PCR 이후 unwrap된 PCR tick

// Pid: PID(13bit, 0..8191)별 상태.
//  cc = 직전 continuity_counter(-1이면 아직 없음), dup = 직전에 중복 패킷(같은 CC)을 이미 한 번 허용했는지,
//  disc = discontinuity_indicator가 와서 다음 PES의 순서 검사를 리셋해야 하는지
//  count/scrambled = 패킷 수 / scrambling 패킷 수, last = 직전 패킷 byte 위치(간격 검사용),
//  first_pes = 첫 PES 시작(PUSI) 위치, declared = PMT에 선언된 위치(stream start 지연 계산용)
//  sec/sec_pos = PSI 섹션 재조립 버퍼와 섹션 시작 위치, psi_last = 직전 PAT/PMT 섹션 위치(반복 주기 검사용), pmt_ok = 유효 PMT를 봤는지
//  pcr_* = 이 PID의 PCR 추적(원시 값, 위치, 누적 시간, 직전 구간의 tick/byte 비율), pcrs = PCR 점 목록
//  ts_have/dts/max_pts/pts_pos = PES PTS/DTS 순서 검사용 직전 값과 최대 PTS의 위치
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
    double pcr_rate = 0;  // 바이트당 tick
    std::vector<Pt> pcrs;
    // PES
    bool ts_have = false;
    uint64_t dts = 0, max_pts = 0;
    long long pts_pos = 0;
    // 페이로드가 전부 0인 연속 패킷 수와 시작 위치 (디코더가 못 보는 손상, 103 추정)
    long long zero_n = 0, zero_pos = 0;
    bool zero_pusi = false;  // 0 연속 구간 안에 PUSI 패킷이 있었음(PES 헤더까지 0 → 손상)
};

// Ev: 검출된 이벤트 1건. a=시작 byte 위치, b=끝 byte 위치(점 이벤트면 a==b), note=설명. 나중에 at()으로 초 변환.
struct Ev { long long a, b; std::string note; };

// crc32_mpeg: MPEG-2 PSI용 CRC-32(다항식 0x04C11DB7, 초기값 0xFFFFFFFF, 반전 없음).
// 섹션 전체(마지막 CRC_32 4바이트 포함)에 대해 계산하면 정상일 때 0이 된다 -> section()에서 != 0이면 CRC 오류.
uint32_t crc32_mpeg(const uint8_t* p, int n) {
    uint32_t c = 0xFFFFFFFF;
    for (int i = 0; i < n; ++i) {
        c ^= uint32_t(p[i]) << 24;
        for (int k = 0; k < 8; ++k) c = (c & 0x80000000) ? (c << 1) ^ 0x04C11DB7 : c << 1;
    }
    return c;
}

// ts33: PES 헤더의 5바이트 타임스탬프(PTS/DTS)에서 33bit 값 추출(90 kHz tick). 각 바이트의
// 마커 비트(1bit)는 건너뛴다.
uint64_t ts33(const uint8_t* p) {
    return (uint64_t(p[0] >> 1 & 7) << 30) | (uint64_t(p[1]) << 22) | (uint64_t(p[2] >> 1) << 15) |
           (uint64_t(p[3]) << 7) | (p[4] >> 1);
}
// ahead: 33bit 타임스탬프 wrap을 고려해 a가 b보다 같거나 뒤인지 판정(차이를 2^33 modulo로 구해 2^32 미만이면 "앞").
bool ahead(uint64_t a, uint64_t b) { return ((a - b) & kPtsMask) < (1ULL << 32); }  // a >= b (modulo 2^33)

// fmt: snprintf 래퍼. 형식 문자열에는 %lld 계열 인자 최대 3개까지 쓸 수 있고(160자로 잘림) std::string을 반환.
std::string fmt(const char* f, long long a = 0, long long b = 0, long long c = 0) {
    char s[160];
    std::snprintf(s, sizeof s, f, a, b, c);
    return s;
}

// Scanner: 패킷 스트림을 받아 모든 검사 상태를 유지하는 핵심 클래스.
//  pids[8192] = PID별 상태, ev[c] = 항목별 이벤트, pmt_list/es_list = PAT/PMT에서 발견한 PMT PID와 ES PID(발견 순서),
//  tb = 시간 기준으로 쓰는 PCR PID(첫 PMT가 지정한 PCR_PID, 0x1FFF=없음은 제외; -1이면 PCR 없음 -> 시간은 모두 0초),
//  nulls = null 패킷(PID 0x1FFF) 수 (CBR 판정에 사용), packets = 전체 패킷 수, pat = 유효 PAT를 봤는지.
struct Scanner {
    std::vector<Pid> pids = std::vector<Pid>(8192);
    std::vector<Ev> ev[N_CHECKS];
    std::vector<Ev> zeros;  // ES 페이로드 0 연속 구간 (TsResult::zero_payload)
    std::vector<int> pmt_list, es_list;
    int tb = -1;  // 시간 기준 PCR PID
    long long nulls = 0, packets = 0;
    bool pat = false;

    // add: 항목 c에 이벤트 기록. 101개째부터는 버린다(최종 항목이 최대 100개 인스턴스).
    void add(int c, long long a, long long b, std::string note) {
        if (ev[c].size() <= 100) ev[c].push_back({a, b, std::move(note)});  // make_item이 100개로 제한
    }

    // at: 파일 byte 위치 pos를 "첫 PCR 이후 초"로 환산. 시간 기준 PCR 점들 중 pos를 둘러싼 두 점
    // (a,b) 사이를 선형 보간. 첫 PCR 이전이거나 PCR이 없으면 0. 마지막 PCR 이후는 직전 두 점으로 외삽하며,
    // PCR이 1개뿐이면 그 점의 시간을 그대로 쓴다.
    // 지금까지 본 시간 기준 PCR 지점으로 구한, 바이트 오프셋 pos의 초 단위 시각.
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

    // zero_end: ES PID의 "페이로드 전부 0" 연속이 끝남(pos = 끝 위치). kZeroRun개 이상이면 기록.
    // H.264 등은 NAL 사이 0 패딩을 허용하지만 184바이트 패킷이 여러 개 연속으로 0인 경우는 손상으로 봄.
    // stuffing = 구간 안에 PUSI가 없고 바로 다음 PUSI 패킷이 PES start code로 시작함 → PES 끝의 zero
    // stuffing(MPEG-2 ATSC 녹화본 utah-473에서 20~104패킷)이라 정상.
    static constexpr int kZeroRun = 4;
    void zero_end(Pid& s, int pid, long long pos, bool stuffing = false) {
        if (s.zero_n >= kZeroRun && !(stuffing && !s.zero_pusi) && zeros.size() <= 100)
            zeros.push_back({s.zero_pos, pos, fmt("PID 0x%04llx payload all zero in %lld packets", pid, s.zero_n)});
        s.zero_n = 0;
        s.zero_pusi = false;
    }

    // gap: "무엇인가가 limit(초) 넘게 안 나타남" 검사. last = 직전 출현 위치(갱신됨), pos = 이번 위치.
    // 두 위치의 시간 차가 limit을 넘으면 "<what> absent N ms" 이벤트를 [last, pos] 구간으로 기록.
    // 사용처: PAT/PMT 반복 주기 0.5 s 초과(300.1.3/300.1.5), ES PID가 5 s 넘게 안 나옴(300.1.6).
    void gap(int c, long long& last, long long pos, double limit, const std::string& what) {
        if (last >= 0 && at(pos) - at(last) > limit)
            add(c, last, pos, what + fmt(" absent %lld ms", (long long)((at(pos) - at(last)) * 1000)));
        last = pos;
    }

    // pcr: PID s에서 PCR(raw, 27 MHz tick, wrap 전 원시값)을 pos 위치에서 만났을 때 호출.
    // 직전 PCR과의 차 d(wrap 보정, tick)로:
    //  - d가 0.1 s 초과이고 discontinuity_indicator(disc)가 없으면 300.2.3 PCR_error. 1 s 초과(또는 역행 -> modulo로 매우 큰 값)는
    //    "불연속"으로 보고, 시간축은 점프를 따라가지 않고 직전 tick/byte 비율(pcr_rate)로 이어 붙인다.
    //  - 점프가 아니면 pcr_rate = d / (두 PCR 사이 byte 수)를 갱신하고 누적 시간 pcr_t += d.
    // 결과 점 (pos, pcr_t)을 pcrs에 추가 -> at()의 보간 기준.
    void pcr(Pid& s, long long raw, long long pos, bool disc) {
        if (s.pcr_have) {
            long long d = ((raw - s.pcr_raw) % kWrap + kWrap) % kWrap;
            long long bytes = pos - s.pcr_pos;
            // TR 101 290 2.3: discontinuity_indicator가 설정되지 않은 한 연속 PCR 간격은 0..100 ms여야 한다.
            // 1 s 초과(또는 역행하여 wrap되면 매우 큰 값)는 discontinuity로 보며, 이때 시간 기준은 점프를 따르지 않고
            // 마지막 byte rate로 이어간다.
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

    // section: 재조립이 끝난 PSI 섹션 1개(p[0..len))를 해석. pos = 섹션 시작 패킷 위치.
    // section_syntax_indicator(p[1]의 0x80)가 1이면 CRC_32를 검사해 틀리면 300.2.2 CRC_error 후 해석 안 함.
    //  PID 0 (PAT): table_id가 0이 아니면 300.1.3 PAT_error. 정상이면 직전 PAT와의 간격을 gap()으로 검사(0.5 s 초과 시 PAT_error),
    //    pat=true, 그리고 프로그램 루프(헤더 8바이트 뒤, 4바이트씩, 끝의 CRC 4바이트 제외)에서
    //    program_number != 0(0은 NIT)인 항목의 PID를 PMT PID로 등록.
    //  PMT PID: table_id가 2가 아니면 300.1.5 PMT_error. 정상이면 간격 검사(0.5 s), pmt_ok=true,
    //    PCR_PID(p[8..9])를 시간 기준으로 채택(최초 1회, 0x1FFF 제외), program_info 건너뛴 뒤 ES 루프
    //    (stream_type 1B + elementary_PID 2B + ES_info_length 2B + 기술자)에서 새 ES PID를 등록하고 선언 위치 기록.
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

    // psi: PSI 패킷 페이로드(p, n바이트)에서 섹션을 조립해 section()으로 넘긴다.
    // 섹션 길이 = 3 + section_length(하위 12bit). PUSI가 없으면 진행 중인 섹션(s.sec)에 이어 붙이고 길이가 차면 완성.
    // PUSI가 있으면 첫 바이트 pointer_field만큼은 이전 섹션의 끝부분이므로 먼저 붙여 마무리하고(pointer가 페이로드보다
    // 크면 버퍼 폐기), 그 뒤에서 새 섹션들을 파싱한다. 한 패킷에 여러 섹션이 있을 수 있고, 0xFF(stuffing)를 만나면
    // 그 패킷의 나머지는 무시. 섹션이 패킷 끝에서 잘리면 s.sec에 저장해 다음 패킷으로 이어간다.
    // PSI payload: 패킷에 걸친 section을 재조립 (PUSI의 pointer_field, 0xFF stuffing은 패킷의 끝).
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

    // pes: PUSI가 켜진 ES 패킷의 페이로드(p, n바이트)에서 PES 헤더의 PTS/DTS를 검사.
    // start code 00 00 01이 아니거나, PTS/DTS 헤더가 없는 stream_id(program_stream_map 0xBC, padding 0xBE,
    // private_2 0xBF, ECM/EMM 0xF0/0xF1, DSMCC 0xF2, 0xF8, program_stream_directory 0xFF)이거나,
    // 헤더의 고정 비트(p[6]의 상위 2bit)가 "10"이 아니면 건너뜀. PTS_DTS_flags(f, p[7]>>6): 2=PTS만, 3=PTS+DTS(그 외는 시간 정보 없음 -> 무시). DTS가 없으면 dts=pts.
    //  300.3.1 DTS_after_PTS: f==3인데 PTS가 DTS보다 앞섬(DTS > PTS)
    //  300.3.2 DTS_not_increasing: 직전 PES의 DTS보다 감소 (직전에 discontinuity가 있었으면 검사 안 함)
    //  300.2.5 PTS_error: 최대 PTS 이후 새 PTS가 오기까지 간격이 0.7 s(90 kHz로 63000 tick) 초과
    // 모든 비교는 33bit wrap을 고려(ahead). 불연속 직후 또는 첫 PES는 기준값만 초기화한다.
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

    // packet: TS 패킷 1개(b[0..188), sync byte 0x47 확인 후 호출됨; M2TS도 sync부터 188바이트만 사용) 처리. pos = 파일 byte 위치.
    // TS 헤더 4바이트: sync(8) | TEI(1) PUSI(1) priority(1) PID(13) | scrambling(2) adaptation_field_control(2) CC(4).
    //  TEI=1 -> 300.2.1 Transport_error. PID 0x1FFF는 null 패킷(CBR 패딩)이라 개수만 세고 종료.
    //  adaptation field(afc & 2): 길이 b[4], 플래그 b[5]의 0x80 = discontinuity_indicator, 0x10 = PCR 있음
    //    (PCR 6바이트: base 33bit + reserved 6 + extension 9bit -> base*300+ext). 필드가 패킷을 넘으면 무시.
    //  continuity counter(CC): 불연속 표시가 없을 때, 페이로드 없는 패킷(afc&1==0)은 CC가 변하면 안 되고,
    //    페이로드 있는 패킷은 직전+1(mod 16)이어야 함. 같은 CC가 한 번 반복되는 것은 허용(중복 패킷)이나 두 번 이상이면 오류,
    //    중복 패킷은 페이로드를 이미 처리했으므로 return. 어긋나면 300.1.4 CC error 후 PSI 재조립 버퍼 폐기.
    //  ES PID는 gap()으로 5 s 넘게 안 나오면 300.1.6 PID_error. TEI/페이로드 없음이면 여기서 종료.
    //  페이로드: ES면 첫 PES 위치 기록 + PUSI에서 pes() 호출(스크램블이면 헤더를 읽을 수 없으니 생략).
    //    PID 0(PAT), 1(CAT), 0x10(NIT), 0x11(SDT) 또는 PMT PID는 psi()로 처리(스크램블이 아닐 때만);
    //    스크램블된 PAT/PMT는 해당 항목(300.1.3/300.1.5) 오류.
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
                return;  // 중복 패킷: payload는 이미 처리됨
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
            if (!tsc && std::all_of(p, p + n, [](uint8_t x) { return x == 0; })) {
                if (s.zero_n++ == 0) s.zero_pos = pos;
                s.zero_pusi |= pusi;
            } else if (s.zero_n) {
                zero_end(s, pid, pos, pusi && n >= 3 && p[0] == 0 && p[1] == 0 && p[2] == 1);
            }
            if (pusi && s.first_pes < 0) s.first_pes = pos;
            if (pusi && !tsc) pes(s, pid, p, n, pos);
        } else if (pid == 0 || pid == 1 || pid == 0x10 || pid == 0x11 || s.kind == PMT_PID) {
            if (!tsc) psi(s, pid, p, n, pusi, pos);
            else if (pid == 0 || s.kind == PMT_PID) add(pid == 0 ? PAT : PMT, pos, pos, fmt("PID 0x%04llx scrambled", pid));
        }
    }
};

}  // namespace 끝

// ts_find_sync: (공개 함수, 설명은 ts_check.h 참고) 모든 위치 q에서 0x47을 찾고, 188 또는 192 간격으로
// 연속 5번 0x47이면(또는 버퍼가 끝나 2번 이상 맞았으면) 동기로 인정. 188을 먼저 시도한다.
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

// ts_check: 파일 스트리밍 + 패킷 루프 + 파일 끝 마무리 검사.
// 버퍼 관리: buf = 슬라이딩 윈도(현재 읽는 위치 p 앞은 버림), base = buf[0]의 파일 offset, 1 MiB 단위로 읽는다.
// fill(need) = p 이후 need바이트가 확보될 때까지 읽기. max_bytes가 있으면 거기서 잘라 limited=true(파일 끝 기준 검사 생략).
TsResult ts_check(const std::string& path, long long max_bytes) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open " + path);
    f.seekg(0, std::ios::end);
    const long long fsize = max_bytes < 0 ? (long long)f.tellg() : 0;  // 진행률 분모(probe의 제한 실행은 0 = 출력 안 함)
    f.seekg(0);
    const size_t kChunk = 1 << 20;
    std::vector<uint8_t> buf;
    size_t p = 0;
    long long base = 0;  // buf[0]의 파일 오프셋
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
            report_progress("ts", base + (long long)buf.size(), fsize);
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
    // 첫 sync 탐색 결과 S(패킷 크기, 0이면 TS 아님). 기대 offset은 188=0, M2TS=4. 다르면 앞에 쓰레기가 있는 것이므로
    // 300.1.1 TS_sync_loss(0..q0 구간). 이후 패킷 루프: sync byte(0x47)가 맞으면 packet() 처리 후 S만큼 전진.
    // 틀리면 300.1.2 Sync_byte_error 기록. 다음 패킷 sync가 맞으면 "한 바이트만 깨진 것"으로 보고 그 패킷만 건너뜀.
    // 아니면 sync를 잃은 것: 이후 위치에서 5패킷 연속 정렬되는 0x47을 찾아 재동기(300.1.1, [잃은 위치, 재동기 위치])하고,
    // 끝까지 못 찾으면 중단. (TR 101 290의 "sync 5개 연속 확보 / 잃으면 2개 이상" 규칙을 단순화한 구현)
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
            if (avail < S + 188u || buf[p + S] == 0x47) {  // sync byte 하나가 손상됨: 패킷 건너뜀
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

    // 파일 끝 마무리 검사 (end = 스캔한 마지막 byte 위치).
    //  - PAT가 가리킨 PMT PID에 유효 PMT가 없으면 pmt_missing에 넣고 300.1.5 PMT_error ("no valid PMT").
    //  - TS인데 유효 PAT가 한 번도 없으면 300.1.3 PAT_error ("no valid PAT").
    //  - ES마다: 패킷이 0개면 300.1.6 PID_error(선언됐으나 없음). 있다면 마지막 패킷부터 파일 끝까지 5 s 초과 부재면
    //    PID_error (스캔 제한 시에는 끝이 아니므로 생략). 또한 첫 PES가 PMT 선언 위치보다 0.7 s 넘게 늦으면
    //    300.3.3 Stream_start_after_PMT.
    // 파일 끝 검사.
    for (int pid : sc.pmt_list)
        if (!sc.pids[pid].pmt_ok) {
            r.pmt_missing.push_back(pid);
            sc.add(PMT, 0, 0, fmt("no valid PMT on PID 0x%04llx", pid));
        }
    if (S && !sc.pat) sc.add(PAT, 0, 0, "no valid PAT");
    for (int pid : sc.es_list) {
        if (sc.pids[pid].zero_n) sc.zero_end(sc.pids[pid], pid, end);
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
    // CBR 판정: null 패킷(PID 0x1FFF)이 하나라도 있으면 CBR(고정 비트레이트 패딩)로 간주(휴리스틱).
    // 300.2.4 PCR_accuracy_error는 CBR에서만 의미가 있다(byte 위치와 시간이 비례하므로). 각 PCR을 양옆 PCR로
    // 선형 예측한 값과 비교해 오차가 500 ns(TR 101 290의 PCR 정확도 허용치 +-500 ns)를 넘으면 이벤트.
    bool cbr = sc.nulls > 0;
    if (cbr && sc.tb >= 0) {  // 인접 PCR로부터 국소 선형 예측
        const auto& v = sc.pids[sc.tb].pcrs;
        for (size_t i = 1; i + 1 < v.size(); ++i) {
            double pred = v[i - 1].t + double(v[i + 1].t - v[i - 1].t) * (v[i].pos - v[i - 1].pos) / (v[i + 1].pos - v[i - 1].pos);
            double err_ns = (v[i].t - pred) / kTick * 1e9;
            if (std::abs(err_ns) > 500) sc.add(PCR_ACC, v[i].pos, v[i].pos, fmt("PCR off by %lld ns", (long long)err_ns));
        }
    }

    // 결과 조립: info 섹션(packet_size, packets, pcr_pid, cbr, 제한 스캔 시 scanned_bytes),
    // 항목 14개(이벤트 위치를 at()으로 초 변환한 Instance)를 고정 순서로 생성.
    // 처리 불가 표시: TS sync가 없으면 모든 항목 N/A. CBR이 아니면 300.2.4만 N/A. PCR이 없으면(tb<0) 시간이 전부 0이라
    // 간격 기반 검사가 의미 없음을 note로 남긴다.
    r.pat = sc.pat;
    for (const auto& e : sc.zeros) r.zero_payload.push_back({sc.at(e.a), sc.at(e.b), -1, e.a, e.note});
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
