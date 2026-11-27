// [rules.h] 판정(rule) 계층: event.h의 원시 검출 결과(Interval/Cut/...)를 템플릿 임계값으로 판정하여
// 리포트용 구조(Instance / ItemResult / Section)로 바꾸는 순수 함수 모음.
// 입출력 시간 단위는 초(seconds), short_scenes만 프레임 단위 임계값을 쓴다.
// 구간의 끝이 kOpen(EOF까지 열려 있음)이면 호출 시 넘겨주는 file_end로 닫아서 사용한다.
#pragma once
#include <string>
#include <utility>
#include <vector>

#include "event.h"

// channel: -1 비디오/없음, -2 모든 오디오 채널. pos: 바이트 오프셋 (-1 미상). note: 자유 텍스트.
// Instance = 리포트에 찍히는 "오류 1건". start/end는 초 단위(end는 이미 닫힌 값, kOpen 아님).
// channel: -1 비디오/해당 없음, 0.. 특정 오디오 채널, -2 모든 오디오 채널 동시.
struct Instance { double start, end; int channel = -1; long long pos = -1; std::string note; };
// na: 항목을 검사할 수 없음 ("N/A"로 표시, 예: 스트림 없음 또는 디코드 불가).
// ItemResult = QC 항목 1개의 결과(id 예: "4002.001"). instances가 비어 있고 na가 false면 "이상 없음".
// truncated: instances가 상한(100건)으로 잘렸음을 뜻함. na가 true면 검사 자체가 불가능했던 항목.
struct ItemResult { std::string id, name; std::vector<Instance> instances; bool truncated = false; bool na = false; };
// 자유 형식 리포트 섹션 (101 summary, 102-D diagnosis, ...): 순서 있는 key/value 행.
struct Section { std::string id, title; std::vector<std::pair<std::string, std::string>> rows; };

// min_dur_s보다 엄격히 긴 구간만 유지; 열린 끝은 file_end에서 닫음. 시작 기준 정렬.
// (초 단위. "초과" 비교이므로 길이가 min_dur_s와 정확히 같으면 제외됨. min_dur_s=0이면 길이 0 초과인 구간 전부.
//  구간 병합은 하지 않고 channel은 그대로 유지. 동일 start면 입력 순서 유지(stable).)
std::vector<Instance> judge(std::vector<Interval> raw, double min_dur_s, double file_end);

// 인스턴스를 100개로 제한 (Aurora ErrorUntilOccurences), 잘림 표시.
// (앞에서부터 100건만 남기고 truncated=true로 표시. na는 false로 시작하며 호출자(main)가 필요시 설정.)
ItemResult make_item(std::string id, std::string name, std::vector<Instance> inst);

// 4022: 인접한 컷이 max_frames 이하로 떨어져 있음; flash(화면이 그 앞의 화면으로 돌아옴)는 건너뜀.
// (인접한 두 컷 사이를 반올림 프레임 수(간격(초) x fps)로 환산해 max_frames "이하"이면 후보.
//  fps<=0이면 결과 없음. Instance는 [앞 컷 t, 뒤 컷 t], note는 "N frames".)
std::vector<Instance> short_scenes(const std::vector<Cut>& cuts, double fps, int max_frames);

// 4023: 좌/우 또는 상/하 여백 차이가 tol보다 크면 파일 전체 인스턴스 1개.
// (tol은 가로/세로 크기에 대한 비율. 활성 화면 영역이 미검출이면 빈 결과. Instance 구간은 [0, duration].)
std::vector<Instance> not_centered(const Detections& d, double tol);

// 두 구간 목록의 교집합 (각 목록이 정렬되어 있으면 되며, 목록 내 비중첩은 필수 아님). kOpen -> file_end.
// (구현은 두 리스트를 start로 정렬한 뒤 투 포인터로 훑으므로, 각 리스트 내부 구간끼리 겹치지 않는다고 가정함.
//  결과 구간의 channel은 기본값 -1이고, 길이가 0인 겹침은 제외.)
std::vector<Interval> intersect(const std::vector<Interval>& a, const std::vector<Interval>& b, double file_end);

// 모든 채널 0..channels-1이 동시에 무음인 구간, channel -2. channels == 0이면 비어 있음.
std::vector<Interval> all_silent(const std::vector<Interval>& silence, int channels, double file_end);

// "all" 인스턴스 안에 완전히 들어가는 채널별 인스턴스를 버리고 "all" 인스턴스를 추가. 정렬됨.
// (포함 판정은 1e-9초 허용 오차. 일부만 겹치는 채널별 인스턴스는 그대로 남는다.)
std::vector<Instance> merge_all_channels(std::vector<Instance> per_ch, const std::vector<Instance>& all);
