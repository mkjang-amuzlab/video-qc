// report.h: 검사 결과 리포트 생성 인터페이스.
// to_json: 기계 판독용 JSON (README 4.4 형식). to_html: 사람이 보는 Aurora 스타일 Job Report
// (단일 HTML 문서이며 --pdf 옵션 시 이 HTML을 WeasyPrint 로 PDF 변환한다).
#pragma once
#include <string>
#include <vector>

#include "event.h"
#include "pvq.h"
#include "rules.h"
#include "tmpl.h"

// 한국어 요약: file/템플릿 이름/길이/fps, items(항목별 status·instances), sections(요약 표)를 JSON 문자열로 반환.
// status 는 N/A, OK(instance 없음), ERROR(instance 있음). 시간은 초, 프레임 번호는 시간*fps 반올림.
std::string to_json(const std::string& file, const Template& t, const Detections& d,
                    const std::vector<ItemResult>& items, const std::vector<Section>& sections = {});

// Job facts only the caller knows (HTML header) and PVQ samples for the score chart.
// 한국어 요약: 호출자만 아는 작업 정보. started/ended 는 로컬 시각 문자열, elapsed_s 는 초 단위 소요 시간,
// pvq 는 PVQ 차트를 그릴 샘플(없으면 nullptr 이고 Measurement Results 박스는 생략).
struct JobInfo {
    std::string started, ended;  // local time "YYYY-MM-DD HH:MM:SS"
    double elapsed_s = 0;
    const PvqResult* pvq = nullptr;
};

// Aurora-style job report as one self-contained HTML page (no scripts, no external files):
// status, test summary, stream summary, PVQ chart, analysis summary/details, template information.
// 한국어 요약: 위 구성의 HTML 문자열을 반환한다. job.started 가 비어 있으면 시작/종료/소요 시간 줄은 생략한다.
std::string to_html(const std::string& file, const Template& t, const Detections& d,
                    const std::vector<ItemResult>& items, const std::vector<Section>& sections = {},
                    const JobInfo& job = {});
