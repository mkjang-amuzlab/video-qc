// pvq.h: 항목 4024 (Perceptual Video Quality, PVQ)의 공개 인터페이스.
// Google UVQ 1.5 ONNX 모델로 영상을 일정 간격(fps)으로 샘플링해 프레임별 품질 점수(1~5)를 구하고,
// 그 점수열을 템플릿 기준(3.0점 미만 비율 등)으로 판정해 ItemResult / Section 으로 변환한다.
#pragma once
#include <string>
#include <utility>
#include <vector>

#include "rules.h"

// 4024 Perceptual Video Quality: Google UVQ 1.5 (ONNX), one score (1..5) per sampled frame.
// 샘플링 결과 컨테이너. 점수 척도는 1~5 (높을수록 좋은 화질), 시간 단위는 초.
struct PvqResult {
    std::vector<std::pair<double, double>> samples;  // (time s from first video frame, score)
    double ms_per_sample = 0;                         // model inference time only
    std::string error;                                // non-empty: reading stopped early, samples cover only part
};

// Samples the first video stream at `fps` with UVQ 1.5's own preprocessing and scores each sample
// with <model_dir>/uvq1p5.onnx. No video stream: empty result. Throws std::runtime_error if the
// file or the model cannot be opened.
// 한국어 요약: video 의 첫 비디오 스트림을 fps(기본 2 샘플/초)로 샘플링하고, 각 샘플을 1920x1080 RGB로
// 변환해 UVQ 모델로 추론한다. model_dir 은 uvq1p5.onnx 가 들어 있는 디렉터리.
// 반환: 샘플 (시간, 점수) 목록. 비디오 스트림이 없으면 빈 결과, 파일/모델을 열 수 없으면 예외.
// 읽기 도중 오류로 중단되면 error 에 사유를 담고 그때까지의 샘플만 반환한다.
PvqResult pvq_scores(const std::string& video, const std::string& model_dir, double fps = 2.0);

// ERROR if more than 5 % of samples score < 3.0 over the whole file (one instance 0..duration),
// else per 10 s window (instances = merged failing windows). note = mean raw score of the span.
// No samples or incomplete read (error set): na, never a partial-file OK.
// 한국어 요약: 점수열을 판정한다. 기준은 "3.0점 미만 샘플이 5% 초과".
// 1) 전체 파일 기준으로 초과하면 [0, duration] 하나의 instance 로 ERROR.
// 2) 아니면 10초 윈도우 단위로 검사해 초과한 윈도우들을 병합해 instance 로 만든다.
// duration 은 초 단위 파일 길이. 샘플이 없거나 읽기가 불완전하면 N/A (부분 결과로 OK 처리하지 않음).
ItemResult pvq_item(const PvqResult& r, double duration);

// Section "4024": mean/min score and sample count.
// 한국어 요약: 리포트용 요약 표. 행: samples(개수), (불완전 시) status, mean_score, min_score (소수 3자리).
Section pvq_section(const PvqResult& r);
