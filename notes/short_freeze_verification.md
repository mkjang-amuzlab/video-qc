# 짧은 프리즈 검출 검증 보고서 (쉬운 버전)

작성일 2026-12-18. 상세 수치와 경위는 `evaluation_summary.md`, 데이터셋 정보는 `vqa_dataset_survey.md`에 있음.

## 1. 무엇을 검증했나

- 대상: 보고 항목 4002.003(Freeze) 중 **짧은 프리즈**. 패킷 손실을 가리려고 직전 프레임을 1~몇 프레임 그대로 반복해 화면이 잠깐 멈추는 현상임.
- 목표: 손실로 생긴 반복은 빠짐없이 잡고(recall), 원래 영상에 있는 자연스러운 반복은 잡지 않음(precision).
- 판단 방식: 프레임 사이 밝기 차이(mot)가 거의 0인 반복 구간이 앞뒤는 움직이는 화면 사이에 고립되어 있으면 후보로 삼음. 자연 반복(텔레시네, 컷 편집, 주기 반복)은 규칙으로 제외함.

## 2. 이번에 바꾼 것

- **문제:** MCL-JCV의 SRC20 영상은 원본에 25프레임(1초)마다 1프레임이 똑같이 반복됨. 기존 규칙은 간격 2~10프레임까지만 주기로 인정해서 이 반복을 손실로 잘못 검출함.
- **변경:** 같은 간격(11~25프레임)의 고립 반복이 3번 이어지면 자연 주기 반복으로 보고, 앞서 확정한 두 검출도 취소함. (`src/analyze.cpp`, 커밋 272d12e)
- **한 번 실패한 시도:** 간격 2프레임부터 적용했더니 HD3의 실제 손실 클립 src03_hrc09(37프레임 군집)가 사라져, 11프레임 초과로 제한함.

## 3. 어떤 데이터로 검증했나

| 데이터 | 규모 | 용도 | 정답 라벨 |
|---|---|---|---|
| VQEG HD3 | 168개 (손실 63, 코딩 72, 원본 13, 공통 20) | 놓친 것·잘못 잡은 것 모두 확인 | 있음 |
| PlanetEarth | 11편 | 실제 방송 영상에서 잘못 잡는지 | 없음 |
| SVT 2022 | 4K 원본 8개 | 정상 영상 오검출 확인 | 없음 |
| MCL-JCV | 원본 60개 + 압축본 3060개 | 정상 영상(압축 열화 포함) 오검출 확인 | 없음 |

### 데이터셋 설명 (배포처 자료 기준, 2026-12-18 검색)

- **VQEG HDTV 3 (vqeghd3):** VQEG HDTV 프로젝트가 만든 주관 화질 시험 데이터셋 5종(vqeghd1~5) 중 하나로, CDVL(Consumer Digital Video Library)에서 키워드 `vqeghd3`로 찾아 받음. NTIA 논문에 따르면 한 실험은 9개 원본에 21개 HRC(처리 조건)를 적용하며, 일부 HRC는 패킷 손실(예: 짧은 0.7% 손실, 4.2% 손실)과 그에 따른 흐림·움직임 결함·녹색 블록 같은 전송 오류를 담음. Netflix VMAF 문서에 따르면 개별 파일은 받을 수 없고 약 84 GB 통짜 ZIP으로만 배포됨. 손실·코딩·원본·공통 구분과 개수는 이 프로젝트에서 붙인 분류임.
  - 출처: [VQEG HDTV](https://www.vqeg.org/projects/hdtv/), [NTIA 분석 논문](https://its.ntia.gov/publications/download/vpqm_10_2.pdf), [Netflix VMAF datasets.md](https://github.com/netflix/vmaf/blob/master/resource/doc/datasets.md)
- **PlanetEarth (BBC):** Zenodo에 공개된 "BBC Dataset for video shot detection"으로 BBC 다큐멘터리 Planet Earth 11편을 담고, 샷 경계·장면 분할 연구의 표준 벤치마크로 쓰임. 한 논문 기준 편당 약 50분. 손실 정답은 없음.
  - 출처: [Zenodo 레코드](https://zenodo.org/records/14865504), [AutoShot 논문](https://arxiv.org/pdf/2304.06116)
- **SVT Open Content Video Test Suite 2022 (Natural Complexity):** 스웨덴 SVT가 R&D용으로 공개한 무손실 테스트 영상. 원본은 EXR·JPEG2000으로 저장되고 CC BY 4.0 라이선스이며 FTP(`svtopencontent.svt.se`)로 배포함. 문서를 같이 배포해야 하고 배포 요금은 받을 수 없음. 4K 50p 사양은 검색 결과로 확인하지 못했고, 사용한 8개는 받은 파일에서 직접 확인한 값임.
  - 출처: [SVT Open Content](https://www.svt.se/opensource/content), [SVT 블로그](https://medium.com/the-svt-tech-blog/introducing-svt-open-content-a-piece-of-natural-complexity-6679b8c1b3bb)
- **MCL-JCV:** USC MCL이 만든 JND(최소 인지 차이) 기반 H.264/AVC 화질 평가 데이터셋(ICIP 2016). 단일 패스 고정 QP(1~51)로 압축한 영상과 원본을 제공함. USC 페이지는 IP 문제로 30개 중 24개 소스만 공개했다고 적는데, 우리가 받은 파일에는 SRC01~30이 모두 있어 배포본이 페이지 설명과 다를 수 있음.
  - 출처: [USC MCL-JCV](https://mcl.usc.edu/mcl-jcv-dataset/), [논문 정보(dblp)](https://dblp.org/rec/conf/icip/WangGHLJSWKAK16)

## 4. 결과

| 항목 | 변경 전 | 변경 후 | 의미 |
|---|---|---|---|
| HD3 손실 63개 중 검출 | 44 | 44 | 놓치는 손실이 늘지 않음 |
| HD3 코딩 열화 72개 중 검출 | 4 | 4 | 오검출 후보 수 그대로 |
| HD3 원본 13개 | 0 | 0 | 원본에서 오검출 없음 |
| HD3 공통 20개 중 검출 | 5 | 5 | 그대로 |
| PlanetEarth | 10건(6편) | 10건(6편) | 그대로. 원본 편집 단계의 실제 반복임 |
| SVT 2022 8개 | 0 | 0 | 오검출 없음 |
| MCL-JCV SRC20 압축본 102개 | 모두 1~3건 | 79개 0건, 23개 1~3건 | 자연 반복 대부분 제거 |
| MCL-JCV 나머지 2951개 + 원본 58개 | 0 | 0 | 오검출 없음 |
| 자동 테스트(ctest) | 6/6 통과 | 6/6 통과 | |

## 5. 남은 한계

- **SRC20 23개:** 압축이 강해 반복 프레임이 흐려지면 반복 사건으로 세어지지 않아, 38~41번 컷 직전 4프레임 정지 1~3건이 남음. 이는 원본에 실제로 있는 정지이며 손실이 아님. 편집 중복으로 걸러낼지는 미정.
- **놓친 손실 19개(HD3):** 근사 반복(완전히 같지 않은 프레임), 원본이 주기 반복이라 주기 학습(3 s) 전에 손실이 생긴 경우, 오류가 번지는 손실 등. 상세는 평가 요약의 "남은 미검출" 참고.
- **코딩 오검출 후보 4개:** src01_hrc18 등. PSNR이 크게 떨어지는 프레임이 있어 실제 반복일 가능성이 높음.
- **미확인:** 이번 규칙 변경 뒤 Meridian·Sparks 데이터는 다시 돌리지 않음.
- SVT 2022와 MCL-JCV는 정답 라벨이 없어 오검출 확인에만 사용함. 손실 검출률은 HD3로만 평가함.

## 6. 결론

규칙을 넓혀도 HD3와 PlanetEarth 결과는 변하지 않았고, MCL-JCV SRC20의 자연 반복 검출은 대부분 사라졌음. 남은 23개는 원본에 실제로 있는 컷 직전 정지임.
