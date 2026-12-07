// [event.h] 검출기(analyze)가 만들어내는 "원시(raw) 검출 결과" 자료구조 모음.
// 여기의 값은 아직 임계값(최소 지속시간 등) 판정을 거치지 않은 날것의 데이터이며,
// 판정/가공은 rules.cpp (judge, short_scenes, not_centered 등)가 담당한다.
// 시간 단위는 별도 언급이 없으면 모두 초(seconds)이다.
#pragma once
#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

// 검출기 raw 출력. end == kOpen: EOF까지 열려 있음. channel -1: 비디오.
// (시각은 음수일 수 있음: 오디오가 첫 비디오 프레임보다 먼저 시작할 수 있다.)
// kOpen: "끝이 아직 닫히지 않은 구간" 표식(+무한대). 구간이 파일 끝(EOF)까지 이어진 경우 end에 들어간다.
// 소비하는 쪽(judge/intersect 등)이 file_end(보통 Detections::duration)로 치환해서 쓴다.
constexpr double kOpen = std::numeric_limits<double>::infinity();

// 시간 구간 [start, end] (초). channel: -1 = 비디오(또는 채널 구분 없음), 0.. = 오디오 채널 번호.
// black/freeze/silence/colorbar/macroblock 검출 결과에 공통으로 쓰인다.
struct Interval { double start; double end; int channel = -1; };

// t 시점의 장면 컷, 컷 직전 프레임과 컷 프레임의 8x8 루마 썸네일 포함.
// t는 컷 시각(초). before = 컷 직전 프레임, at = 컷 프레임의 8x8 휘도 썸네일(각 64바이트).
// short_scenes()가 "짧은 샷 뒤에 원래 화면으로 돌아오는 플래시"를 걸러낼 때 비교에 쓴다.
// pre/inner/post: 썸네일의 프레임 간 평균 휘도 변화(0..255). pre = 컷 직전 프레임(전 프레임 대비),
// inner = 직전 컷과 이 컷 사이 프레임들의 최댓값, post = 컷 다음 프레임.
struct Cut { double t; std::array<uint8_t, 64> before, at; int pre = 0, inner = 0, post = 0; bool dark = false; };

// 오디오 클리핑 구간(6001). start/end는 초(end가 kOpen일 수 있음), channel은 오디오 채널.
// same_value: 동일 값 연속(클리핑 의심), over_one: 정규화 풀스케일(1.0) 초과.
// main.cpp에서 둘 다 아니면 "연속 고레벨"로 표시한다.
struct Clip { double start, end; int channel; bool same_value, over_one; };

// where: "확정" (tied to a packet/frame), "추정" (decoder log, last packet sent), "위치 미확인".
// t: 발생 시각(초), pos: 파일 내 바이트 오프셋(알 수 없으면 -1), msg: 디코더 메시지 원문.
struct DecodeError { double t; long long pos; std::string where, msg; };

// analyze()의 전체 출력. 항목별 원시 검출 결과와 영상 메타 정보를 담는다.
struct Detections {
    // 구간형 검출: black(4002.001), freeze(4002.003), silence(6002, 채널별), colorbar(4012), macroblock(4001)
    std::vector<Interval> black, freeze, silence, colorbar, macroblock;
    // 움직이는 화면 속 고립된 짧은 프레임 반복(패킷 손실 은닉 등). 4002.003에 길이 기준 없이 추가됨.
    std::vector<Interval> short_freeze;
    // cuts: 장면 컷 목록(4022 Short Scene 입력), clips: 오디오 클리핑(6001), decode_errors: 디코드 에러(103)
    std::vector<Cut> cuts;
    std::vector<Clip> clips;
    std::vector<DecodeError> decode_errors;
    // duration: 파일 길이(초), kOpen 구간을 닫는 file_end로 사용됨. fps: 0이면 short_scenes는 결과 없음.
    // audio_channels: 0이면 오디오 없음. width/height: 해상도(픽셀).
    double duration = 0;
    double fps = 0;
    int audio_channels = 0;
    int width = 0, height = 0;
    // 활성 화면 영역(픽셀 좌표, 포함 범위)의 파일 전체 합집합. -1은 미검출. 4023 판정에 사용.
    int crop_x1 = -1, crop_x2 = -1, crop_y1 = -1, crop_y2 = -1;  // 파일 전체에 걸친 활성 화면의 합집합
    std::vector<std::pair<std::string, std::string>> summary;     // 101 행
};
