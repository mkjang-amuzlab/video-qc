#pragma once
#include <string>
#include <vector>

#include "rules.h"

// probe.h: "102 Quick Scan / 102-D 재생 불가 진단" 모듈의 공개 인터페이스.
// 파이프라인상 위치: 본격적인 품질 검사(디코딩/분석) 전에 가장 먼저 실행되는 사전 검사 단계.
// 파일 크기, 매직 바이트(컨테이너 형식), 컨테이너 구조(파일 앞/뒤), 짧은 디코드 시험을 통해
// "이 파일이 재생 가능한가"를 진단하고, 결과를 Finding(D-코드) 목록으로 모은다.
// 결과는 probe_item()으로 QC 항목 102(Quick_Scan), probe_section()으로 리포트 섹션 102-D로 변환된다.
// Stop finding이 하나라도 있으면(ProbeResult::stop()) 호출 측은 이후 품질 검사를 건너뛴다.
// 102 Quick Scan + 102-D diagnosis: size, magic bytes, container structure (file head/tail), short decode.
// Action: Warn = all checks continue, Partial = some streams/ranges unusable, Stop = skip quality checks.
// Finding: 진단 결과 1건.
//   code   : D-코드. D01 빈/너무 작은 파일, D02 형식 불명, D03 확장자-형식 불일치,
//            D10~D15 TS(sync 손실, PAT/PMT 없음, ES 패킷 없음, 스크램블, 마지막 패킷 잘림),
//            D20~D24 MP4(moov 없음, 박스/샘플 잘림, 필수 박스 누락, 암호화, fMP4 init 없음),
//            D30~D31 MXF(헤더 파티션 없음, 잘림/Footer 없음), D40 PS(pack header 반복 없음),
//            D50 HLS(플레이리스트 문법/세그먼트/암호화), D60~D62 짧은 디코드(코덱 미지원, 파라미터 없음, 프레임 없음).
//   msg    : 사람이 읽는 설명(한국어).
//   pos    : 문제 위치(파일 byte offset). 모르면 -1.
//   action : Warn = 경고만(모든 검사 계속), Partial = 일부 스트림/구간만 사용 불가,
//            Stop = 재생 불가로 보고 품질 검사 생략.
struct Finding {
    enum Action { Warn, Partial, Stop };
    std::string code, msg;  // code: D01..D62 (D15 = TS last packet truncated)
    long long pos = -1;     // byte offset, -1 unknown
    Action action = Warn;
};
// ProbeResult: probe()의 전체 결과. format은 매직 바이트로 판별한 컨테이너 이름,
// findings는 발견 순서대로의 진단 목록. stop()은 Stop finding 존재 여부,
// unsupported()는 이 도구가 처리하지 않는 형식(wav/avi/mkv)인지 여부(CLI가 거부함).
struct ProbeResult {
    std::string format;  // ts, m2ts, mp4, mxf, ps, hls, wav, avi, mkv, or "" (unknown)
    std::vector<Finding> findings;
    bool stop() const;
    bool unsupported() const { return format == "wav" || format == "avi" || format == "mkv"; }
};

// probe(): path 파일을 진단한다. 파일을 열 수 없으면 예외. 파일 앞 4 MB만 읽어 형식을 판별하고
// 형식별 구조 진단 + (Stop이 없으면) 짧은 디코드 시험까지 수행한다.
// probe_item(): Warn을 제외한 Partial/Stop finding마다 인스턴스 1개를 가진 항목 "102"로 변환.
// probe_section(): 형식, 전체 결과(ok/warn/partial/stop 중 최악), finding별 1행을 가진 "102-D" 섹션으로 변환.
// Throws std::runtime_error if the file cannot be opened.
ProbeResult probe(const std::string& path);
ItemResult probe_item(const ProbeResult& r);     // id "102": one instance per Partial/Stop finding
Section probe_section(const ProbeResult& r);     // id "102-D": format, result, one row per finding
