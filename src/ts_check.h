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
// MPEG-TS용 300: ETSI TR 101 290 priority 1 + 2, ISO 13818-1 PTS/DTS 순서, PMT 이후 stream 시작.
// 시각은 첫 program의 첫 PCR 기준 초 단위 (PCR 사이는 바이트 위치로 보간).
struct TsResult {
    std::vector<ItemResult> items;  // 300.1.1 .. 300.3.3, 항상 전부 고정된 순서로
    Section info;                   // id "300": 패킷 크기, CBR, PCR PID, N/A 사유
    int packet_size = 0;            // 188 또는 192 (M2TS). 0 = TS sync 없음
    bool pat = false;               // CRC가 유효한 PAT section을 봄
    std::vector<int> pmt_missing;   // PAT에 나열됐으나 유효한 PMT section이 없는 PID
    std::vector<Instance> zero_payload;  // ES 페이로드가 4패킷 이상 연속 전부 0인 구간 (main이 103 "추정"에 합침)
    // Es: PMT에 선언된 elementary stream 1개. packets = 해당 PID 패킷 수(0이면 선언만 되고 없음),
    // scrambled = transport_scrambling_control != 0 인 패킷 수.
    struct Es { int pid, stream_type; long long packets, scrambled; };
    std::vector<Es> es;             // PMT에 선언된 elementary stream
};

// ts_check(): path의 TS를 처음부터 max_bytes까지(음수면 전체) 스캔. 파일을 열 수 없으면 예외.
// TS sync를 못 찾으면(packet_size==0) 모든 항목이 N/A. 제한 스캔 시 파일 끝 기준 검사는 생략한다.
// ts_find_sync(): 버퍼에서 0x47 sync byte가 188/192 간격으로 5번 반복(또는 버퍼 끝까지 2번 이상 일치)되는
// 첫 위치를 *offset에 넣고 패킷 크기를 반환(없으면 0). 192는 M2TS(앞에 4바이트 timestamp)이므로
// 이 경우 offset은 패킷 시작 + 4 이다.
// max_bytes < 0: 파일 전체. 제한을 두면 파일 끝 검사(끝부분 PID 공백)는 생략한다.
TsResult ts_check(const std::string& path, long long max_bytes = -1);

// b[0..n)에서 sync byte 5개가 188 또는 192바이트마다 반복되는 첫 오프셋. stride를 반환하고, 없으면 0.
int ts_find_sync(const uint8_t* b, size_t n, size_t* offset);
