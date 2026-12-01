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
    int short_scene_frames = 8;     // 4022: 컷 간격이 이 프레임 수 이하이면 오류
    double black_pix_th = 0.02;     // 4002.001: 루마가 최저치+이 비율(8비트 제한 범위 0.02 = Y<=20) 이하면 검정 픽셀. 0이면 Aurora 기준(Y<=16)
    double mb_area_pct = 0.05;      // 4001: 깨진 블록 영역 하나가 프레임의 최소 이 % 이상
    double center_tol = 0.01;       // 4023: 허용되는 여백 차이, 폭/높이의 비율
    double clip_dbfs = -0.1;        // 6001: |sample|이 이 레벨 이상이고 ...
    int clip_samples = 3;           // ... 이 개수만큼 연속된 샘플
    // true면 Black/Freeze 구간 중 "모든 오디오 채널이 동시에 무음인 부분"만 인정(main.cpp에서 교집합).
    // 오디오가 없으면 이 옵션은 무시된다.
    bool black_with_silence = false, freeze_with_silence = false;  // 4002.001/.003 옵션
};

// 내장 템플릿 조회. "AMUZ_ORIGIN"(black 4s, freeze 6s, silence 6s, -70dB),
// "AMUZ_TRANSCODED"(black 0.2s, freeze 2s, silence 1s, -70dB). 그 외 이름이면 nullopt.
std::optional<Template> builtin_template(std::string_view name);

// 내장 이름, 또는 키가 AMUZ_ORIGIN을 덮어쓰는 flat JSON 파일 (*.json).
// 실패하면 nullopt를 반환하고 이유를 *err에 넣는다.
std::optional<Template> load_template(const std::string& name_or_path, std::string* err);
