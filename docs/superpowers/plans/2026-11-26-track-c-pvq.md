# 트랙 C: 4024 PVQ(UVQ 1.5 ONNX) + 4001 방식 조사 Implementation Plan

**Goal:** Google UVQ 1.5를 ONNX로 변환해 ONNX Runtime C++(CPU)로 실행하고, 샘플 점수(1~5)로 4024를 판정함. 4001은 방식 조사 문서만 냄.

**Architecture:** `pvq.cpp`가 자체 디코딩 루프(libav)로 영상을 열고, UVQ 레퍼런스와 같은 필터 체인(`fps=2:start_time=0:round=up,scale=w=1920:h=1080:flags=bicubic,format=rgb24`)으로 샘플 프레임을 만들어 모델에 넣음. 점수 계산(`pvq_scores`)과 판정(`pvq_item`)을 분리해 판정은 모델 없이 단위 테스트함. `analyze.cpp`·`main.cpp`·`report.*`는 건드리지 않음(연결은 트랙 A가 함).

**Spec:** `check_items_summary.md` 5장 4024 계산 규칙·7장 기본값, `research_check_items.md` 4024, `pvq_oss_survey.md`.

## 파일

| 파일 | 내용 |
|---|---|
| `tools/uvq_to_onnx.py` | UVQ 1.5 PyTorch → ONNX 변환 + PyTorch 대비 출력 비교(서버의 일회용 Python 컨테이너에서만 실행) |
| `models/uvq1p5.onnx`, `models/README.md` | 변환 모델(50 MB 미만이면 커밋), 출처 커밋·라이선스(Apache-2.0) 기록 |
| `src/pvq.h`, `src/pvq.cpp` | 디코딩·샘플링·ONNX 추론, 판정, 섹션 |
| `tests/test_pvq.cpp` | 판정 단위 테스트 + 모델이 있으면 스모크 테스트 |
| `Dockerfile` | ONNX Runtime 공식 Microsoft 빌드(NuGet `Microsoft.ML.OnnxRuntime`, 버전·SHA256 고정, CPU) 설치 |
| `docs/research/4001-macroblocking-methods.md` | 4001 방식 조사 |

## 인터페이스

```cpp
struct PvqResult { std::vector<std::pair<double, double>> samples; /* (시각 s, 점수) */ double ms_per_sample = 0; };
// model_dir/uvq1p5.onnx가 없거나 열기 실패 시 std::runtime_error.
PvqResult pvq_scores(const std::string& video, const std::string& model_dir, double fps = 2.0);
ItemResult pvq_item(const PvqResult& r, double duration);   // id "4024"
Section pvq_section(const PvqResult& r);                    // id "4024": 평균·최소 점수, 샘플 수
```

## 판정 기본값

- 불량 샘플: 점수 < 3.0. 불량 비율의 분모는 샘플 수(7장 기본안).
- 전체: 불량 비율 > 5 % → 인스턴스 1개(0 ~ duration). 정확히 5 %는 통과.
- 10초 창: 샘플 단위로 이동, 창 [t, t+10) 안 불량 비율 > 5 % → 오류. 겹치거나 맞닿은 오류 창은 하나로 합침. 10초 미만 소재는 창 판정 생략, 파일 끝을 넘는 잔여 창은 만들지 않음.
- 전체와 창이 함께 걸리면 전체 인스턴스만 냄(창은 전체에 포함되므로).
- note: 원 점수 평균(전체 인스턴스는 파일 평균, 창 인스턴스는 창 평균, 소수 3자리).
- 샘플링 2 fps(5 % 경계를 표현하는 최소 수준).

## Tasks

1. **계획 문서** → 커밋.
2. **UVQ → ONNX 변환**: `tools/uvq_to_onnx.py`로 `UVQ1p5Core`를 입력 `(1,3,1080,1920)` float(−1~1) → 출력 `(1,1)` 점수로 내보냄. 무작위 입력과 실제 프레임에서 PyTorch와 비교(허용 오차 1e-3 점). 크기 확인 후 `models/`에 커밋.
3. **판정 테스트 먼저**: `tests/test_pvq.cpp`
   - `whole_file_over_5pct`: 40샘플 중 3개 불량(7.5 %) → 전체 인스턴스 1개.
   - `boundary_exactly_5pct`: 20 s, 40샘플 중 떨어진 불량 2개(5 %), 각 10초 창에서도 1/20 = 5 % → OK.
   - `window_rule`: 120 s, 240샘플 중 인접 불량 2개(전체 0.8 %) → 창 인스턴스 1개, 그 구간을 포함.
   - `short_file`: 6 s 소재는 창 판정 생략.
   - `smoke_model`(모델 있을 때만): testsrc2 원본 vs 강한 블러·저비트레이트 열화본 → 열화본 평균 점수가 낮음. 샘플당 CPU 시간 출력.
4. **`pvq.cpp` 구현**, `CMakeLists.txt`에 ORT 링크(`/opt/onnxruntime`) 추가.
5. **서버 빌드·테스트**, PyTorch 레퍼런스(`uvq_inference.py --fps 2`)와 C++ 점수 대조.
6. **4001 방식 조사 문서** → 커밋.

## 레퍼런스와 다른 점 (의도)

- 레퍼런스는 길이를 `ceil(duration)`초로 잡고 모자란 샘플을 검정 프레임으로 채움. 여기서는 실제 디코딩된 샘플만 채점함(검정 패딩은 가짜 점수를 만듦).
- 레퍼런스는 `ffmpeg` CLI 파이프, 여기서는 같은 필터 문자열을 libavfilter로 직접 실행함. 시각은 `start_time`을 뺀 값으로 필터에 넣음(CLI 기본 동작과 같음).

## 미룬 것

- VMAF 기반 점수 보정, 전 프레임 채점 옵션, "참고 표시만" 템플릿 옵션, 템플릿 값(3점·5 %·10 s) 외부화.
- 추론 스레드 수 튜닝·배치 추론, 디코딩 1회 공유(analyze와 통합).
- 4001 구현(이번 MVP는 조사 문서만).
