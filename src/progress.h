// [progress.h] --progress 옵션: 긴 단계(TS 검사, 디코딩 분석, PVQ)의 진행률을 stderr에
// "progress <단계> <퍼센트>" 한 줄씩 출력함. 테스트용 웹 UI(tools/webui.py)가 읽어서 표시함.
// 진행률은 읽은 바이트 / 파일 크기 기준이며 퍼센트 값이 바뀔 때만 출력함.
#pragma once
#include <algorithm>
#include <cstdio>
#include <cstring>

inline bool g_progress = false;  // main()이 --progress 인자를 보면 true로 설정함

inline void report_progress(const char* stage, long long done, long long total) {
    static const char* last_stage = "";
    static int last = -1;
    if (!g_progress || total <= 0) return;
    int pct = int(std::clamp(done * 100 / total, 0LL, 100LL));
    if (pct == last && std::strcmp(stage, last_stage) == 0) return;
    last = pct, last_stage = stage;
    std::fprintf(stderr, "progress %s %d\n", stage, pct);
    std::fflush(stderr);
}
