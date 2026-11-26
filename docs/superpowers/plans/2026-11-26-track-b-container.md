# 트랙 B: 102 Quick Scan · 102-D 진단 · 300 TS 검사 Implementation Plan

**Goal:** 파일 앞뒤 몇 MB와 TS 패킷 구조만 읽어 102(Quick Scan)·102-D(재생 불가 원인 코드)를 판정하고, TS 파일 전체를 스트리밍으로 읽어 300(ETSI TR 101 290 P1·P2, ISO 13818 PTS/DTS, PMT 후 700 ms 스트림 시작)을 판정함. 결과는 기존 `ItemResult`·`Section`(src/rules.h)으로 냄.

**Spec:** `check_items_summary.md` 102·102-D·300·7장, `research_check_items.md` 102-D 원인 코드 표(D01~D62).

**제약:** 코어 계획의 Global Constraints를 그대로 따름(C++17, LGPL FFmpeg C API만, 외부 라이브러리 추가 금지). `src/analyze.cpp`·`src/main.cpp`·`src/report.*`는 다른 작업자가 바꾸는 중이라 건드리지 않음. main 연결은 이 트랙 밖에서 함.

## 파일

```
src/ts_check.h/.cpp   300 TS 검사 (스트리밍 파서, 102-D가 앞부분만 재사용)
src/probe.h/.cpp      102 Quick Scan + 102-D 진단
tests/test_container.cpp  생성 샘플 + 메모리 변형 복사본으로 검사 동작 확인
tests/make_samples.cmake  sample() 호출 추가 (PCR·PAT 주기 늘린 TS, MP4)
CMakeLists.txt        vqa_core에 .cpp 추가, test_container 등록
```

## 인터페이스

```cpp
// ts_check.h
struct TsResult {
    std::vector<ItemResult> items;   // 300.1.1 ~ 300.3.3
    Section info;                    // id "300": 패킷 크기, CBR 여부, PCR PID, N/A 사유
    int packet_size = 188;
    bool pat = false;                // CRC 정상 PAT 섹션 수신
    std::vector<int> pmt_missing;    // PAT에 있으나 정상 PMT 섹션이 없는 PID
    struct Es { int pid, stream_type; long long packets, scrambled; };
    std::vector<Es> es;              // PMT에 선언된 ES
};
TsResult ts_check(const std::string& path, long long max_bytes = -1);

// probe.h
struct Finding { enum Action { Warn, Partial, Stop };
                 std::string code, msg; long long pos = -1; Action action = Warn; };
struct ProbeResult { std::string format; std::vector<Finding> findings; bool stop() const; };
ProbeResult probe(const std::string& path);
ItemResult probe_item(const ProbeResult&);    // id "102", partial/stop 발견이 있으면 인스턴스 = 오류
Section probe_section(const ProbeResult&);    // id "102-D"
```

## 기본값 (7장 및 규격)

- 판정은 "초과(>)"로 통일함.
- PAT·PMT 주기 0.5 s, PID 부재 5 s, PCR 간격 100 ms, PCR 정확도 ±500 ns, PTS 간격 700 ms(TR 101 290 V1.4.1 표 5.0b). PMT 후 스트림 시작 700 ms(7장: Aurora와 같게).
- 102 끝 잘림(패킷 경계에서 잘린 TS)은 구조로 확정할 수 없어 보고하지 않음(7장 "종료 지점 미확인"은 전체 디코딩 결과가 필요해 main 연결 때 처리).
- 102-D 진단 범위: 앞 4 MB(TS 구조), MP4는 최상위 박스를 파일 전체에서 헤더만 따라가고 `moov`는 최대 64 MB까지 읽음. D60~D62 디코딩 시도는 첫 5 s.
- D01: 0바이트 또는 1 KB 미만(HLS 텍스트 제외).
- 2.3: 연속 PCR 값 차이가 0~100 ms 밖이고 discontinuity_indicator가 없으면 오류로 봄(1 s 초과·역행은 "discontinuity", 나머지는 "interval"로 표기). 바이트 속도로 예측한 PCR과 비교하는 방식은 VBR에서 오검출이 많아 쓰지 않음.
- 2.4: 앞뒤 PCR로 바이트 위치 선형 예측한 값과의 차이가 ±500 ns 초과면 오류로 봄.
- CBR 판정: null 패킷(PID 0x1FFF)이 있으면 CBR로 봄. 없으면 2.4는 N/A이고 `info`에 사유를 적음.
- 시각: 첫 PCR 기준 초. PCR 사이는 바이트 위치로 선형 보간, 마지막 PCR 뒤는 직전 PCR 구간 속도로 외삽, 첫 PCR 앞은 0으로 고정함. 시간 간격 판정은 스캔 중 그때까지의 PCR로 추정함.

## 결과 → 이후 검사 (102-D 표)

| 코드 | 내용 | action |
|---|---|---|
| D01, D02 | 빈 파일·너무 작음 / 형식 불명(앞부분 0x00이면 "전송 미완료 추정") | stop |
| D03 | 확장자 불일치 | warn |
| D10 | TS sync 손실(바이트 오프셋) | partial |
| D11, D12, D13 | PAT 없음 / PMT 없음 / ES 패킷 없음 | partial (ffmpeg는 PES를 직접 찾아 디코딩하므로 화질 검사는 계속함) |
| D14 | 스크램블 ES | 모든 ES가 스크램블이면 stop, 아니면 partial |
| D15 | TS 마지막 패킷 잘림(자체 추가 코드) | partial |
| D20, D24 | moov 없음 / moof만 있음 | stop |
| D21, D22 | MP4 잘림 / trak 필수 박스 누락 | partial |
| D23 | MP4 암호화 | stop |
| D60, D61, D62 | 디코더 없음 / 코덱 파라미터 없음 / 첫 5 s 프레임 0 | 스트림별 partial, 모든 스트림이면 stop |

## Tasks

- [ ] **Task 1: ts_check** — 188/192 패킷 동기, PSI 섹션 재조립·CRC, PAT/PMT 해석, CC, PCR, PES PTS/DTS. 300 항목 id: 1.1 `TS_sync_loss`, 1.2 `Sync_byte_error`, 1.3 `PAT_error`, 1.4 `Continuity_count_error`, 1.5 `PMT_error`, 1.6 `PID_error`, 2.1 `Transport_error`, 2.2 `CRC_error`, 2.3 `PCR_error`, 2.4 `PCR_accuracy_error`, 2.5 `PTS_error`, 3.1 `DTS_after_PTS`, 3.2 `DTS_not_increasing`, 3.3 `Stream_start_after_PMT`.
  - 테스트(`test_container`): 정상 TS → 300 오류 0, 패킷 1개 삭제 → 1.4, TEI 비트 → 2.1, PAT 바이트 변조 → 2.2, `-pcr_period 200` → 2.3, `-pat_period 1` → 1.3·1.5, `-muxrate` CBR → 2.4 검사됨·오류 0, PCR 1틱 이동 → 2.4, 일반 VBR → 2.4 N/A, 20패킷 0x00 → 1.1·1.2, PAT 제거 → 1.3.
- [ ] **Task 2: probe** — 크기·매직(TS/M2TS/MP4/MXF/PS/HLS/WAV/MKV)·확장자, TS 구조(ts_check 앞 4 MB 재사용), MP4 박스 진단, libav 짧은 디코딩.
  - 테스트: 정상 TS·MP4 → 102 오류 0, 0바이트 → D01, 무작위 바이트 → D02, 앞 0x00 → D02 "전송 미완료 추정", `.mp4`를 `.ts`로 → D03, moov 제거 → D20, 뒤 절반 잘림 → D21, PAT 제거 → D11, PMT 제거 → D12, TS 끝 100바이트 잘림 → D15, 스크램블 비트 → D14.

## 이번 범위에서 미룸

- MXF D30·D31, PS D40, HLS D50(형식 판별만 함), HLS·MXF·PS의 300 검사.
- 2.5 정지 영상 예외(still picture 판별 없음), 2.4는 시각 기준 PCR PID(첫 프로그램)만 검사함.
- 1.3·1.5의 섹션 문법 세부(section_number 등), 2.x의 CAT·NIT·SDT 외 SI 테이블 CRC.
- 102의 비트레이트×길이 일관성 검사, ffprobe 메시지 첨부.
