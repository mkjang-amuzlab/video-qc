# 4024 PVQ — 무기준 화질 평가 오픈소스 비교

작성일: 2026-11-26 · 관련: `check_items_summary.md` 5장 4024, `research_check_items.md` 4024 절

4024(Perceptual Video Quality)를 원본 없이 체감 화질 점수로 구현하기 위해 공개 모델을 비교함. 조건은 상용 사용 가능, CPU 전용, C++(ONNX) 이식, 구간별 1~5점.

**표기**: ✅ 저장소·논문 원문 확인 · ❓ 미확인 또는 추정

---

## 1. 결론

- **Google UVQ 1.5를 그대로 사용함.** 상용 라이선스가 깔끔하고, 1~5점을 바로 내며, 프레임별 점수와 CPU 실측 수치가 공개된 유일한 후보임.
- **UVQ ONNX 변환이 막히면 MDTVSFA(MIT)를 대안으로 둠.** 1~5점 변환식은 자체 소재로 만들어야 함.
- "빠르고 0~5점을 주는" 모델(DOVER, FAST-VQA, Q-Align)은 모두 비상업 라이선스라 납품 제품에 쓸 수 없음.
- 4024는 운영에서 큰 문제가 된 적이 없다고 해 보정 없이 기능만 넣음. 오탐이 많으면 템플릿에서 "참고 표시만"으로 바꿀 수 있게 함.

## 2. Aurora PVQ에 대해 알려진 것

- Tektronix가 Sentry 모니터의 독자 알고리즘을 2016년 Aurora에 옮긴 것으로, 압축 열화 위주의 무기준 점수를 MOS와 비슷한 형식으로 보여 줌 ✅(보도자료·2차 자료).
- 점수 범위(0~5 또는 1~5)와 계산 방식은 공개 자료에 없음 ❓. Aurora 사용 설명서나 설정 화면 이미지로 확인해야 함.
- 따라서 어떤 오픈소스 모델도 Aurora와 같은 점수를 내지 않음. 상관관계만 기대할 수 있음.

## 3. 후보 비교

| 모델 | 라이선스 | 점수 | CPU 속도·연산량 | 프레임별 점수 | 판단 |
|---|---|---|---|---|---|
| **UVQ 1.0/1.5** (Google) | Apache-2.0, 가중치 포함 ✅ | **1~5점 절대 점수** ✅ | 1080p 20초(1 fps 샘플)를 EPYC 4코어 약 17.9초, 1코어 약 43.6초 ✅ | 있음 (`per_frame_scores`) ✅ | **채택** |
| MDTVSFA / VSFA | MIT ✅ | 데이터셋별 척도, 1~5 변환 필요 | 가벼움 (ResNet-50 + GRU) ❓ | 있음 ❓ | **대안 1순위** |
| SimpleVQA | 코드 Apache-2.0 ✅, 가중치 미확인 ❓ | 학습 데이터 척도, 변환 필요 | 중간 (ResNet-50 + SlowFast), GPU 245 ms/클립 ✅ | 클립 단위 | 대안 2순위 |
| DOVER / DOVER-Mobile | **비상업** (S-Lab License 1.0) ✅ | 상대 점수 | CPU 매우 빠름, ONNX 공식 지원 ✅ | 클립 단위 | 제외 (라이선스) |
| FAST-VQA / FasterVQA | **비상업** (S-Lab) ✅ | 0~1 (sigmoid) ✅ | Apple M1 CPU에서 실시간의 14배 ✅ | 클립 단위 | 제외 (라이선스) |
| Q-Align / OneAlign | **비상업** (S-Lab) ✅ | **1~5점** | 약 7B 규모 대형 모델 ❓, GPU 1.7초/클립 ✅ | 클립 단위 | 제외 (CPU 불가) |
| MaxVQA | 비상업 ❓ | — | CLIP 기반, 무거움 | — | 제외 |
| COVER | 코드 MIT ✅, 가중치는 DOVER 계열 조건일 수 있음 ❓ | 상대 점수 | GPU 79 ms/클립 ✅, CPU 수치 없음 | 클립 단위 | 제외 (라이선스 위험) |
| RAPIQUE / VIDEVAL / TLVQM | 미확인 ❓ | 학습 데이터 척도 | MATLAB 기반, 정확도 낮음(SRCC 약 0.71~0.81) ✅ | — | 제외 (이식 부담) |
| BRISQUE / NIQE (OpenCV contrib) | Apache-2.0 ❓ | BRISQUE 0~100(낮을수록 좋음), NIQE 상한 없음 | 매우 빠름 | 있음 | 제외 (체감 화질 지표로 약함) |
| MUSIQ (Google) | Apache-2.0 ❓ | 체크포인트별(0~100, 1~10) | 중간~무거움 | 있음 | 제외 |
| pyiqa (IQA-PyTorch) | **비상업** (PolyForm Noncommercial) ✅ | 모델별 | — | — | 연구용 비교에만 사용 |
| ITU-T P.1204.3 | **유료 라이선스** ✅ | **1~5점**, 초 단위 + 전체 ✅ | CPU 전용 | 초 단위 | 압축 열화만 봄, 비용 발생 |

## 4. 주의

- **학습 데이터**: 대부분 유튜브 같은 일반인 영상(KoNViD, LSVQ, YouTube-UGC)으로 학습됨. 깨끗한 방송·광고 소재는 높은 점수에 몰려 "3점 미만" 기준이 그대로 맞지 않을 수 있음.
- **클립 단위 모델**(DOVER, FAST-VQA, COVER)은 프레임별 점수가 없어 약 1초 단위로 잘라 돌려야 함.
- **가중치 라이선스**: SimpleVQA, MUSIQ, COVER의 가중치 라이선스는 확인하지 못함. 대안으로 쓰기 전에 확인해야 함.
- **속도**: UVQ 실측(4코어 1 fps에서 20초 영상 약 18초)을 비례 환산하면 16코어 VM에서 2 fps 샘플링 시 1080p를 대략 실시간 전후로 처리할 것으로 보임. 물리 8코어면 실시간보다 느릴 수 있음. 1단계 실측으로 확인함.

## 5. 출처

- UVQ: https://github.com/google/uvq
- DOVER: https://github.com/VQAssessment/DOVER
- FAST-VQA / FasterVQA: https://github.com/VQAssessment/FAST-VQA-and-FasterVQA
- COVER: https://github.com/taco-group/COVER
- SimpleVQA: https://github.com/sunwei925/SimpleVQA
- MDTVSFA: https://github.com/lidq92/MDTVSFA
- Q-Align: https://github.com/Q-Future/Q-Align
- ExplainableVQA / MaxVQA: https://github.com/VQAssessment/ExplainableVQA
- RAPIQUE: https://github.com/vztu/RAPIQUE
- IQA-PyTorch: https://github.com/chaofengc/IQA-PyTorch
- ITU-T P.1204.3: https://github.com/Telecommunication-Telemedia-Assessment/bitstream_mode3_p1204_3
- Tektronix PVQ 보도자료: https://www.streamingmedia.com/PressRelease/New-Perceptual-Video-Quality-Scoring-Reduces-False-Positives-in-Automated-Video-QC-Solution_42245.aspx
