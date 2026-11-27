// pvq.h: 항목 4024 (Perceptual Video Quality, PVQ)의 공개 인터페이스.
// Google UVQ 1.5 ONNX 모델로 영상을 일정 간격(fps)으로 샘플링해 프레임별 품질 점수(1~5)를 구하고,
// 그 점수열을 템플릿 기준(3.0점 미만 비율 등)으로 판정해 ItemResult / Section 으로 변환한다.
#pragma once
#include <string>
#include <utility>
#include <vector>

#include "rules.h"

// 4024 Perceptual Video Quality: Google UVQ 1.5 (ONNX), 샘플링한 프레임마다 점수 하나(1..5).
// 샘플링 결과 컨테이너. 점수 척도는 1~5 (높을수록 좋은 화질), 시간 단위는 초.
struct PvqResult {
    std::vector<std::pair<double, double>> samples;  // (첫 video frame 기준 시각 s, score)
    double ms_per_sample = 0;                         // 모델 추론 시간만
    std::string error;                                // 비어 있지 않음: 읽기가 일찍 중단되어 samples가 일부만 포함
};

// 첫 video stream을 `fps`로 샘플링하여 UVQ 1.5 자체 전처리를 거친 뒤 각 샘플을
// <model_dir>/uvq1p5.onnx로 점수화한다. video stream이 없으면 빈 결과. 파일이나 모델을
// 열 수 없으면 std::runtime_error를 던진다.
// 한국어 요약: video 의 첫 비디오 스트림을 fps(기본 2 샘플/초)로 샘플링하고, 각 샘플을 1920x1080 RGB로
// 변환해 UVQ 모델로 추론한다. model_dir 은 uvq1p5.onnx 가 들어 있는 디렉터리.
// 반환: 샘플 (시간, 점수) 목록. 비디오 스트림이 없으면 빈 결과, 파일/모델을 열 수 없으면 예외.
// 읽기 도중 오류로 중단되면 error 에 사유를 담고 그때까지의 샘플만 반환한다.
PvqResult pvq_scores(const std::string& video, const std::string& model_dir, double fps = 2.0);

// 전체 파일에서 샘플의 5 % 초과가 score < 3.0이면 ERROR (instance 하나, 0..duration),
// 아니면 10 s 윈도우 단위 (instances = 병합된 실패 윈도우). note = 해당 구간의 평균 raw score.
// 샘플이 없거나 읽기가 불완전하면(error 설정) na이며, 부분 파일 기준 OK는 절대 내지 않는다.
// 한국어 요약: 점수열을 판정한다. 기준은 "3.0점 미만 샘플이 5% 초과".
// 1) 전체 파일 기준으로 초과하면 [0, duration] 하나의 instance 로 ERROR.
// 2) 아니면 10초 윈도우 단위로 검사해 초과한 윈도우들을 병합해 instance 로 만든다.
// duration 은 초 단위 파일 길이. 샘플이 없거나 읽기가 불완전하면 N/A (부분 결과로 OK 처리하지 않음).
ItemResult pvq_item(const PvqResult& r, double duration);

// Section "4024": 평균/최소 score와 샘플 수.
// 한국어 요약: 리포트용 요약 표. 행: samples(개수), (불완전 시) status, mean_score, min_score (소수 3자리).
Section pvq_section(const PvqResult& r);
