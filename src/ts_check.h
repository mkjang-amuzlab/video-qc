#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "rules.h"

// ts_check.h: MPEG-TS 구문/타이밍 검사(QC 항목 300.x)의 공개 인터페이스.
// 파이프라인상 위치: probe.cpp의 TS 진단(D10~D15)이 앞 4 MB에 대해 이 모듈을 재사용하고,
// 전체 분석 단계에서는 파일 전체에 대해 300.1.1 ~ 300.3.3 항목 14개를 생성한다.
// 300.1.x = TR 101 290 Priority 1, 300.2.x = Priority 2, 300.3.x = PTS/DTS 순서 및 스트림 시작 검사.
// 시간 기준: 첫 프로그램의 첫 PCR을 0초로 하고, PCR 사이는 byte 위치로 선형 보간한 초(seconds).
// 300 for MPEG-TS: ETSI TR 101 290 priority 1 + 2, ISO 13818-1 PTS/DTS order, stream start after PMT.
// Times are seconds from the first PCR of the first program (byte-position interpolation between PCRs).
struct TsResult {
    std::vector<ItemResult> items;  // 300.1.1 .. 300.3.3, always all of them in fixed order
    Section info;                   // id "300": packet size, CBR, PCR PID, N/A reasons
    int packet_size = 0;            // 188 or 192 (M2TS); 0 = no TS sync found
    bool pat = false;               // a PAT section with valid CRC was seen
    std::vector<int> pmt_missing;   // PIDs listed in the PAT without a valid PMT section
    // Es: PMT에 선언된 elementary stream 1개. packets = 해당 PID 패킷 수(0이면 선언만 되고 없음),
    // scrambled = transport_scrambling_control != 0 인 패킷 수.
    struct Es { int pid, stream_type; long long packets, scrambled; };
    std::vector<Es> es;             // elementary streams declared in PMTs
};

// ts_check(): path의 TS를 처음부터 max_bytes까지(음수면 전체) 스캔. 파일을 열 수 없으면 예외.
// TS sync를 못 찾으면(packet_size==0) 모든 항목이 N/A. 제한 스캔 시 파일 끝 기준 검사는 생략한다.
// ts_find_sync(): 버퍼에서 0x47 sync byte가 188/192 간격으로 5번 반복(또는 버퍼 끝까지 2번 이상 일치)되는
// 첫 위치를 *offset에 넣고 패킷 크기를 반환(없으면 0). 192는 M2TS(앞에 4바이트 timestamp)이므로
// 이 경우 offset은 패킷 시작 + 4 이다.
// max_bytes < 0: whole file. With a limit, end-of-file checks (PID gaps at the end) are skipped.
TsResult ts_check(const std::string& path, long long max_bytes = -1);

// First offset in b[0..n) where 5 sync bytes repeat every 188 or 192 bytes; returns the stride, 0 if none.
int ts_find_sync(const uint8_t* b, size_t n, size_t* offset);
