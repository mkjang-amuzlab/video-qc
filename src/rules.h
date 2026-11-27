// [rules.h] 판정(rule) 계층: event.h의 원시 검출 결과(Interval/Cut/...)를 템플릿 임계값으로 판정하여
// 리포트용 구조(Instance / ItemResult / Section)로 바꾸는 순수 함수 모음.
// 입출력 시간 단위는 초(seconds), short_scenes만 프레임 단위 임계값을 쓴다.
// 구간의 끝이 kOpen(EOF까지 열려 있음)이면 호출 시 넘겨주는 file_end로 닫아서 사용한다.
#pragma once
#include <string>
#include <utility>
#include <vector>

#include "event.h"

// channel: -1 video/none, -2 all audio channels. pos: byte offset (-1 unknown). note: free text.
// Instance = 리포트에 찍히는 "오류 1건". start/end는 초 단위(end는 이미 닫힌 값, kOpen 아님).
// channel: -1 비디오/해당 없음, 0.. 특정 오디오 채널, -2 모든 오디오 채널 동시.
struct Instance { double start, end; int channel = -1; long long pos = -1; std::string note; };
// na: item could not be checked (shown as "N/A", e.g. stream missing or undecodable).
// ItemResult = QC 항목 1개의 결과(id 예: "4002.001"). instances가 비어 있고 na가 false면 "이상 없음".
// truncated: instances가 상한(100건)으로 잘렸음을 뜻함. na가 true면 검사 자체가 불가능했던 항목.
struct ItemResult { std::string id, name; std::vector<Instance> instances; bool truncated = false; bool na = false; };
// Free-form report section (101 summary, 102-D diagnosis, ...): ordered key/value rows.
struct Section { std::string id, title; std::vector<std::pair<std::string, std::string>> rows; };

// Keep intervals strictly longer than min_dur_s; open ends close at file_end. Sorted by start.
// (초 단위. "초과" 비교이므로 길이가 min_dur_s와 정확히 같으면 제외됨. min_dur_s=0이면 길이 0 초과인 구간 전부.
//  구간 병합은 하지 않고 channel은 그대로 유지. 동일 start면 입력 순서 유지(stable).)
std::vector<Instance> judge(std::vector<Interval> raw, double min_dur_s, double file_end);

// Cap at 100 instances (Aurora ErrorUntilOccurences), flag truncation.
// (앞에서부터 100건만 남기고 truncated=true로 표시. na는 false로 시작하며 호출자(main)가 필요시 설정.)
ItemResult make_item(std::string id, std::string name, std::vector<Instance> inst);

// 4022: neighbouring cuts max_frames or fewer apart; a flash (picture returns to the one before) is skipped.
// (인접한 두 컷 사이를 반올림 프레임 수(간격(초) x fps)로 환산해 max_frames "이하"이면 후보.
//  fps<=0이면 결과 없음. Instance는 [앞 컷 t, 뒤 컷 t], note는 "N frames".)
std::vector<Instance> short_scenes(const std::vector<Cut>& cuts, double fps, int max_frames);

// 4023: one whole-file instance when left/right or top/bottom margins differ by more than tol.
// (tol은 가로/세로 크기에 대한 비율. 활성 화면 영역이 미검출이면 빈 결과. Instance 구간은 [0, duration].)
std::vector<Instance> not_centered(const Detections& d, double tol);

// Overlap of two interval lists (each sorted, non-overlapping per list is not required). kOpen -> file_end.
// (구현은 두 리스트를 start로 정렬한 뒤 투 포인터로 훑으므로, 각 리스트 내부 구간끼리 겹치지 않는다고 가정함.
//  결과 구간의 channel은 기본값 -1이고, 길이가 0인 겹침은 제외.)
std::vector<Interval> intersect(const std::vector<Interval>& a, const std::vector<Interval>& b, double file_end);

// Spans where all channels 0..channels-1 are silent at once, channel -2. Empty if channels == 0.
std::vector<Interval> all_silent(const std::vector<Interval>& silence, int channels, double file_end);

// Drop per-channel instances lying fully inside an "all" instance, then add the "all" ones. Sorted.
// (포함 판정은 1e-9초 허용 오차. 일부만 겹치는 채널별 인스턴스는 그대로 남는다.)
std::vector<Instance> merge_all_channels(std::vector<Instance> per_ch, const std::vector<Instance>& all);
