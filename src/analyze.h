// analyze.h - analyze.cpp의 공개 인터페이스. 입력 파일 하나를 분석해 원시 검출 결과(Detections)를 돌려준다.
// 검출 결과는 event.h, 템플릿(임계값 설정)은 tmpl.h에 정의되어 있다.
#pragma once
#include <string>

#include "event.h"
#include "tmpl.h"

// 입력: path(분석할 파일), t(템플릿: 무음 dB/초, 클리핑 dBFS/샘플 수 등).
// 출력: 파일 시작(기준 시각) 기준 초 단위의 black/freeze/silence/colorbar/macroblock/clip 구간,
// 컷, 디코드 오류, duration/fps/채널 수, 101 요약 행. 종료되지 않은 구간은 end == kOpen.
// One decode pass; raw black/freeze/silence intervals in seconds from file start.
// Throws std::runtime_error (path + FFmpeg error) if the file cannot be opened.
Detections analyze(const std::string& path, const Template& t);
