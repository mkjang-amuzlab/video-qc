// [tmpl.h] 검사 템플릿(임계값 묶음) 정의.
// 템플릿은 각 QC 항목의 판정 기준(최소 지속시간, 허용 오차 등)을 담으며,
// 내장 템플릿(AMUZ_ORIGIN, AMUZ_TRANSCODED) 또는 평면 JSON 파일로 지정할 수 있다.
// 구현은 tmpl.cpp 참고.
#pragma once
#include <optional>
#include <string>
#include <string_view>

// 검사 기준 값 묶음. JSON 키 이름은 멤버 이름과 동일하다(name 포함).
// 기본값이 있는 멤버는 JSON에서 생략하면 AMUZ_ORIGIN의 값(=아래 기본값)이 유지된다.
struct Template {
    // name: 리포트에 표시되는 템플릿 이름
    std::string name;
    // 아래 4개는 기본값이 없음(내장 템플릿이 값을 채움):
    //   black_s   : 4002.001 Black, 이 초 "초과"로 지속되면 오류(judge는 엄격한 > 비교)
    //   freeze_s  : 4002.003 Freeze, 위와 동일
    //   silence_s : 6002 Silence 최소 지속시간(초)
    //   silence_db: 무음 판정 레벨(dB, 예: -70). 검출기(analyze)에서 사용
    double black_s, freeze_s, silence_s, silence_db;
    int short_scene_frames = 8;     // 4022: cut-to-cut gap of this many frames or fewer is an error
    double mb_area_pct = 0.05;      // 4001: one broken-block region at least this % of the frame
    double center_tol = 0.01;       // 4023: margin difference allowed, fraction of width/height
    double clip_dbfs = -0.1;        // 6001: |sample| at or above this level ...
    int clip_samples = 3;           // ... for this many consecutive samples
    // true면 Black/Freeze 구간 중 "모든 오디오 채널이 동시에 무음인 부분"만 인정(main.cpp에서 교집합).
    // 오디오가 없으면 이 옵션은 무시된다.
    bool black_with_silence = false, freeze_with_silence = false;  // 4002.001/.003 option
};

// 내장 템플릿 조회. "AMUZ_ORIGIN"(black 4s, freeze 6s, silence 6s, -70dB),
// "AMUZ_TRANSCODED"(black 0.2s, freeze 2s, silence 1s, -70dB). 그 외 이름이면 nullopt.
std::optional<Template> builtin_template(std::string_view name);

// Built-in name, or a flat JSON file (*.json) whose keys override AMUZ_ORIGIN.
// On failure returns nullopt and puts the reason in *err.
std::optional<Template> load_template(const std::string& name_or_path, std::string* err);
