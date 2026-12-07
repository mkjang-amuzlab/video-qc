// [main.cpp] vqa CLI 진입점. 입력 영상 1개를 검사해 QC 리포트(JSON, 선택적으로 HTML/PDF)를 만든다.
//
// 전체 파이프라인 (main 함수 순서):
//   1. 인자 파싱: <input> [--template ..] [--out ..] [--html ..] [--pdf ..] [--pvq <model_dir>] [--progress] / --version
//   2. 템플릿 로드(load_template): 내장 이름 또는 .json 파일. 실패 시 종료 코드 2
//   3. probe(): 컨테이너/스트림 조사. 미지원 포맷이면 종료 코드 3
//   4. ts_check(): TS/M2TS일 때만 패킷 수준 점검(항목 및 정보 섹션 생성)
//   5. analyze(): 디코딩하며 black/freeze/silence/colorbar/macroblock/컷/클리핑/디코드 에러 검출
//      (probe 결과가 "stop"(102)이면 분석 자체를 건너뜀)
//   6. pvq_scores(): --pvq 지정 시에만 실행(프레임당 CPU 부담이 커서 옵션 요청 시에만)
//   7. black/freeze를 "무음과의 교집합"으로 제한할지 템플릿 옵션에 따라 결정
//   8. 항목 목록(items) 구성 + 판정(rules.cpp) + N/A 처리, 섹션(sections) 구성
//   9. 출력: HTML/PDF(옵션), JSON(--out 파일 또는 stdout)
//
// 종료 코드: 0 = 리포트 작성 완료(검출된 오류가 있어도 0), 2 = 사용법/입출력/분석 예외 오류, 3 = 미지원 포맷.
// 시간 단위는 별도 언급이 없으면 초(seconds)이다.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

#include <spawn.h>
#include <sys/wait.h>

#include "analyze.h"
#include "probe.h"
#include "progress.h"
#include "pvq.h"
#include "report.h"
#include "rules.h"
#include "tmpl.h"
#include "ts_check.h"

extern "C" {
#include <libavutil/avutil.h>
}
// posix_spawnp에 현재 환경변수를 그대로 넘기기 위해 필요
extern char** environ;

// 사용법을 stderr에 출력하고 종료 코드 2를 반환(잘못된 인자 / 입력 누락).
static int usage() {
    std::fprintf(stderr,
                 "usage: vqa <input> [--template AMUZ_ORIGIN|AMUZ_TRANSCODED|<file.json>] [--out report.json] "
                  "[--html report.html] [--pdf report.pdf] [--pvq <model_dir>] [--progress]\n");
    return 2;  // 종료 코드: 0 리포트 작성됨, 2 사용법/IO 오류, 3 지원하지 않는 포맷
}

// 텍스트를 바이너리 모드로 파일에 쓴다(줄바꿈 변환 없음). 실패하면 stderr에 메시지를 내고 false.
static bool write(const std::string& path, const std::string& text) {
    std::ofstream f(path, std::ios::binary);
    f << text;
    f.close();  // 버퍼된 데이터가 여기서 디스크에 기록됨 (ENOSPC는 위 << 가 아니라 여기서 드러난다)
    if (f) return true;
    std::fprintf(stderr, "vqa: cannot write %s\n", path.c_str());
    return false;
}

// ponytail: PDF = 외부 WeasyPrint로 렌더링한 HTML 리포트; 프로세스 내 PDF writer 없음.
// 동작: HTML을 "<path>.tmp.html"에 쓰고 -> `weasyprint -q tmp path` 실행(PATH에서 탐색) -> 임시 파일 삭제.
// weasyprint가 없거나 실패(종료 코드 != 0)하면 false.
static bool write_pdf(const std::string& path, const std::string& html) {
    std::string tmp = path + ".tmp.html";
    if (!write(tmp, html)) return false;
    const char* args[] = {"weasyprint", "-q", tmp.c_str(), path.c_str(), nullptr};
    pid_t pid;
    int st = -1;
    bool ok = posix_spawnp(&pid, "weasyprint", nullptr, nullptr, const_cast<char**>(args), environ) == 0 &&
              waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0;
    std::remove(tmp.c_str());
    if (!ok) std::fprintf(stderr, "vqa: cannot write %s (weasyprint 필요)\n", path.c_str());
    return ok;
}

// 현재 로컬 시각을 "YYYY-MM-DD HH:MM:SS" 문자열로 반환(리포트의 시작/종료 시각 표기용).
static std::string now() {
    std::time_t t = std::time(nullptr);
    char b[32];
    std::strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", std::localtime(&t));
    return b;
}

int main(int argc, char** argv) {
    // 리포트의 시작 시각과 소요 시간(steady_clock) 측정 기준
    const std::string started = now();
    const auto t0 = std::chrono::steady_clock::now();
    // [1단계] 인자 파싱. 템플릿 기본값은 AMUZ_ORIGIN. 입력 파일은 정확히 1개만 허용.
    std::string input, tmpl_name = "AMUZ_ORIGIN", out_path, html_path, pdf_path, model_dir;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--version") {
            std::printf("vqa %s (FFmpeg %s)\n", VQA_VERSION, av_version_info());
            return 0;
        } else if (a == "--progress") {
            g_progress = true;
        // 값을 받는 옵션: 다음 인자를 해당 변수에 저장(값이 없으면 아래 usage 분기로 떨어짐)
        } else if ((a == "--template" || a == "--out" || a == "--html" || a == "--pdf" || a == "--pvq") && i + 1 < argc) {
            (a == "--template" ? tmpl_name : a == "--out" ? out_path : a == "--html" ? html_path
                                          : a == "--pdf" ? pdf_path : model_dir) = argv[++i];
        // 알 수 없는 "--" 옵션이거나 입력 파일이 이미 지정된 상태에서 위치 인자가 또 오면 사용법 오류
        } else if (a.rfind("--", 0) == 0 || !input.empty()) {
            return usage();
        } else {
            input = a;
        }
    }
    if (input.empty()) return usage();
    // [2단계] 템플릿 로드. 실패 사유는 err에 담겨 오며 종료 코드 2.
    std::string err;
    auto t = load_template(tmpl_name, &err);
    if (!t) {
        std::fprintf(stderr, "vqa: %s\n", err.c_str());
        return 2;
    }

    // [3~6단계] 조사/검사. FFmpeg 로그는 ERROR 이상만 출력.
    // d: 분석 검출 결과, pr: probe 결과, ts: TS 패킷 검사 결과, pq: PVQ 점수. 실행되지 않은 단계는 기본값(빈 값)으로 남는다.
    av_log_set_level(AV_LOG_ERROR);
    Detections d;
    ProbeResult pr;
    TsResult ts;
    PvqResult pq;
    try {
        pr = probe(input);
        // 지원하지 않는 컨테이너면 리포트 없이 종료 코드 3
        if (pr.unsupported()) {
            std::fprintf(stderr, "vqa: 미지원 포맷 (%s). 지원: TS, M2TS, MP4/MOV, MXF, PS, HLS\n", pr.format.c_str());
            return 3;
        }
        // TS 계열(ts, m2ts)만 패킷 수준 점검
        if (pr.format == "ts" || pr.format == "m2ts") ts = ts_check(input);
        // 102 stop: 파일을 분석할 수 없음; 모든 품질 항목은 N/A
        if (!pr.stop()) d = analyze(input, *t);
        // ponytail: 4024는 샘플 프레임당 CPU ~1초가 들어서 요청 시에만 실행
        if (!pr.stop() && !model_dir.empty()) pq = pvq_scores(input, model_dir);
    // probe/analyze/pvq 중 예외(파일 열기 실패 등)는 종료 코드 2
    } catch (const std::exception& e) {
        std::fprintf(stderr, "vqa: %s\n", e.what());
        return 2;
    }

    // [7단계] 구간 후처리. end = 파일 길이(초)로, kOpen 구간을 닫는 데 사용.
    // silent = 모든 오디오 채널이 동시에 무음인 구간(채널 -2). 오디오가 없으면 비어 있음.
    double end = d.duration;
    bool audio = d.audio_channels > 0;
    auto silent = all_silent(d.silence, d.audio_channels, end);
    // "with silence": 모든 채널에서 동시에 무음인 부분만 센다 (오디오 없음: 옵션 무시)
    // 템플릿 옵션이 켜져 있고 오디오가 있을 때만 Black/Freeze를 무음 구간과 교집합. 아니면 원본 그대로.
    auto black = t->black_with_silence && audio ? intersect(d.black, silent, end) : d.black;
    auto freeze = t->freeze_with_silence && audio ? intersect(d.freeze, silent, end) : d.freeze;

    // [8단계] 항목 구성. 구간형이 아닌 항목(103, 6001)은 Instance를 직접 만든다.
    // errors(103): 디코드 에러 1건당 시점 t의 점 인스턴스(start==end), pos=바이트 오프셋, note="<확정|추정|위치 미확인> <메시지>"
    // clips(6001): 클리핑 구간. kOpen이면 파일 끝으로 닫고, 원인(같은 값 연속 등)을 note에 한글로 표기
    std::vector<Instance> errors, clips;
    // 4002.003: freeze_s 초과 프리즈 + 움직이는 화면 속 짧은 프레임 반복(길이 기준 없음, 무음 옵션 무시)
    auto freezes = judge(freeze, t->freeze_s, end);
    const size_t nlong = freezes.size();
    for (auto& s : d.short_freeze)  // 긴 프리즈와 겹치면 중복이므로 생략
        if (std::none_of(freezes.begin(), freezes.begin() + nlong, [&](auto& f) { return f.start < s.end && s.start < f.end; }))
            freezes.push_back({s.start, s.end, -1, -1, "짧은 프리즈(프레임 반복)"});
    std::sort(freezes.begin(), freezes.end(), [](auto& a, auto& b) { return a.start < b.start; });
    for (auto& e : d.decode_errors) errors.push_back({e.t, e.t, -1, e.pos, e.where + " " + e.msg});
    // 디코더가 정상 스트림으로 읽어 보고하지 않는 손상(TS 페이로드가 연속 0)도 103 추정으로 표시
    for (auto e : ts.zero_payload) errors.push_back((e.note = "추정 " + e.note, e));
    for (auto& c : d.clips)
        clips.push_back({c.start, c.end == kOpen ? end : c.end, c.channel, -1,
                         c.over_one ? "정규화 풀스케일 초과" : c.same_value ? "클리핑 의심" : "연속 고레벨"});

    // 항목 ID별 판정 기준(임계값은 모두 템플릿 값, judge는 "초과"일 때만 오류):
    //   103      Decode Error   : 판정 없이 전부 표시
    //   4001.001 Macroblocking  : 임계 0초 -> 검출된 구간 전부(면적 기준 mb_area_pct는 analyze 단계에서 적용)
    //   4002.001 Black          : black_s 초과 지속 (옵션 시 무음과의 교집합)
    //   4002.003 Freeze         : freeze_s 초과 지속 (옵션 시 무음과의 교집합) + 짧은 프리즈(analyze의 short_freeze)
    //   4012     Colour Bar     : 임계 0초 -> 검출된 구간 전부
    //   4022     Short Scene    : 컷 간격이 short_scene_frames(프레임) 이하(플래시 제외)
    //   4023     Picture Not Centered : 여백 좌우/상하 차이가 center_tol(가로/세로 비율) 초과
    //   6001     Clipping       : 클리핑 구간 전부
    //   6002     Silence        : silence_s 초과 지속. 채널별 + 전 채널 동시 무음을 합치되 중복은 제거
    //   (PVQ)    pvq_item       : --pvq 점수 기반 항목(pvq.h의 pvq_item이 pq와 파일 길이 end로 생성)
    std::vector<ItemResult> items = {
        make_item("103", "Decode Error", errors),
        make_item("4001.001", "Macroblocking", judge(d.macroblock, 0, end)),
        make_item("4002.001", "Black", judge(black, t->black_s, end)),
        make_item("4002.003", "Freeze", freezes),
        make_item("4012", "Colour Bar", judge(d.colorbar, 0, end)),
        make_item("4022", "Short Scene", short_scenes(d.cuts, d.fps, t->short_scene_frames)),
        make_item("4023", "Picture Not Centered", not_centered(d, t->center_tol)),
        make_item("6001", "Clipping", clips),
        make_item("6002", "Silence",
                  merge_all_channels(judge(d.silence, t->silence_s, end), judge(silent, t->silence_s, end))),
        pvq_item(pq, end),
    };
    // N/A 규칙: 오디오가 없으면 오디오 항목(인덱스 7=6001, 8=6002)은 N/A.
    // probe가 stop(102)이면 분석을 안 했으므로 위 품질 항목 전부 N/A.
    items[7].na = items[8].na = !audio;  // 6001, 6002
    if (pr.stop())
        for (auto& it : items) it.na = true;
    // probe 항목(102)은 맨 앞에, TS 점검 항목은 맨 뒤에 붙인다(위 N/A 처리 이후이므로 N/A 대상이 아님).
    items.insert(items.begin(), probe_item(pr));
    items.insert(items.end(), ts.items.begin(), ts.items.end());
    // 섹션: probe 정보, 101 Stream Summary는 항상. TS 정보는 TS를 실제로 읽었을 때(packet_size != 0),
    // PVQ 섹션은 샘플이 있을 때만 추가.
    std::vector<Section> sections = {probe_section(pr), {"101", "Stream Summary", d.summary}};
    if (ts.packet_size) sections.push_back(ts.info);
    if (!pq.samples.empty()) sections.push_back(pvq_section(pq));

    // [9단계] 출력. HTML과 PDF는 같은 HTML 문자열을 공유하므로 한 번만 생성.
    // JobInfo = 시작/종료 시각과 총 소요 시간(초) + PVQ 결과 포인터. 쓰기 실패 시 종료 코드 2.
    if (!html_path.empty() || !pdf_path.empty()) {
        JobInfo job{started, now(), std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), &pq};
        std::string html = to_html(input, *t, d, items, sections, job);
        if (!html_path.empty() && !write(html_path, html)) return 2;
        if (!pdf_path.empty() && !write_pdf(pdf_path, html)) return 2;
    }
    // JSON은 항상 생성: --out이 없으면 stdout, 있으면 파일. 성공 시 0, 파일 쓰기 실패 시 2.
    std::string json = to_json(input, *t, d, items, sections);
    if (out_path.empty()) {
        std::cout << json;
        return 0;
    }
    return write(out_path, json) ? 0 : 2;
}
