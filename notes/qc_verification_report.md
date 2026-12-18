# QC 검출 검증 보고서

경위와 상세 수치는 `evaluation_summary.md`, 항목별 자료 표는 `qc_testset_table.md`에 있음. 데이터셋 설명은 각 배포처 자료 기준이며, 확인하지 못한 부분은 그렇다고 적음.

## 1. 요약

- **목표:** 모든 항목 recall ≈ 1, precision도 중요함.
- **방법:** 정답이 있는 샘플로 놓침을, 정상 영상과 실제 자료로 오검출을 확인함.

| 구분 | 결과 |
|---|---|
| 단위 테스트 | 6/6 통과 |
| 생성 실소재 75개 | 놓침 0, 동반 검출 14건(모두 타당) |
| 정상 소재 | 오검출 0건. 예외는 원본에 실제로 있는 반복(MCL-JCV SRC20) |

- **사용하지 않는 항목:** 4024 지각 화질, 4001.001 매크로블로킹(기록은 참고용).

## 2. 검증 데이터

### 2.1 직접 만든 자료

- **단위 테스트:** `tests/make_samples.cmake`의 320×240 합성 샘플.
- **생성 실소재:** Xiph 1080p 원본을 1080i 방송형 TS 등으로 인코딩한 뒤 손상을 넣은 75개(정상 6개 포함). 정답은 `labels.json`, 채점은 `tools/check_labels.py`(정답 구간 ±0.5 s와 겹치면 HIT).

### 2.2 공개 데이터셋

- **Xiph.org 테스트 미디어:** 영상 압축 연구용 표준 테스트 클립 모음. 대부분 비압축 YUV4MPEG이고 자유 재배포 가능한 것으로 여겨짐. 생성 실소재의 원본과 정상 소재로 씀. ([Xiph.org](https://media.xiph.org/), [QUALINET](https://qualinet.github.io/databases/video/xiph_org_test_media/))
- **SVT Open Content 2022:** 스웨덴 SVT가 R&D용으로 공개한 무손실 테스트 영상(Natural Complexity). EXR·JPEG2000, CC BY 4.0, FTP 배포. 4K 50p 사양은 배포처에서 확인하지 못했고 받은 파일로 확인함. 정상 소재 오검출 확인에 씀. ([SVT Open Content](https://www.svt.se/opensource/content), [SVT 블로그](https://medium.com/the-svt-tech-blog/introducing-svt-open-content-a-piece-of-natural-complexity-6679b8c1b3bb))
- **Netflix Open Content(Meridian·Sparks):** Netflix 공개 4K HDR 영상. Netflix 페이지는 CC BY 4.0이라 적지만 Meridian은 CC BY-NC-ND 4.0이라는 자료도 있어 라이선스 확인이 필요함. 정상 4K 소재 확인에 씀. ([Netflix Open Content](https://opencontent.netflix.com/))
- **MCL-JCV:** USC MCL의 JND 기반 H.264/AVC 화질 데이터셋. 고정 QP 1~51 압축본과 원본 제공. 페이지는 30개 중 24개만 공개했다고 적지만 받은 파일에는 SRC01~30이 모두 있음. 압축 열화가 있는 정상 영상의 오검출 확인에만 씀. ([USC MCL-JCV](https://mcl.usc.edu/mcl-jcv-dataset/), [논문 정보](https://dblp.org/rec/conf/icip/WangGHLJSWKAK16))
- **VQEG HDTV 3 (vqeghd3):** VQEG HDTV 주관 화질 데이터셋 5종 중 하나. CDVL에서 키워드 `vqeghd3`로 받고 약 84 GB 통짜 ZIP으로만 배포됨. 한 실험은 9개 원본에 21개 처리 조건(HRC)을 적용하고, 일부는 패킷 손실(0.7%, 4.2% 등)로 흐림·움직임 결함·녹색 블록을 만듦. 1080p 168클립을 손실 63, 코딩 72, 원본 13, 공통 20으로 분류해 씀(자체 분류). 정답이 있는 유일한 실제 손실 자료임. ([VQEG HDTV](https://www.vqeg.org/projects/hdtv/), [NTIA 논문](https://its.ntia.gov/publications/download/vpqm_10_2.pdf), [VMAF 문서](https://github.com/netflix/vmaf/blob/master/resource/doc/datasets.md))
- **SBD / BBC Planet Earth:** Zenodo의 "BBC Dataset for video shot detection". BBC 다큐 Planet Earth 11편(편당 약 50분), 샷 경계 연구의 표준 벤치마크. 4022·블랙 오검출 확인에 씀(손실 정답 없음). ([Zenodo](https://zenodo.org/records/14865504), [AutoShot 논문](https://arxiv.org/pdf/2304.06116))
- **FFmpeg FATE 샘플:** FFmpeg 회귀 테스트용 샘플 모음(약 1 GB대, rsync 배포). 102/103 판정과 크래시 확인에 씀(91개). ([FATE 문서](https://ffmpeg.org/fate.html))
- **EBU 라우드니스 테스트 세트:** Tech 3341·3342 준수 확인용 오디오 70개. 예: 신호 1은 1 kHz 스테레오 사인, 정답 −23.0 LUFS ±0.1 LU. 101 검증에 씀. ([EBU 테스트 세트](https://tech.ebu.ch/publications/ebu_loudness_test_set), [Tech 3341](https://tech.ebu.ch/docs/tech/tech3341.pdf))
- **BSCV:** NeurIPS 2023 비트스트림 손상 영상 복원 벤치마크. 약 3만 클립, 프레임 절반에 손상. 우리가 쓴 QHD H.265 12클립과 H.264 test 661클립이 공식 설명과 일치하는지는 확인하지 못함. 손상 영상 검출 확인에 씀. ([GitHub](https://github.com/liutighe/bscv-dataset), [논문](https://arxiv.org/abs/2309.13890))

### 2.3 보유 실소재

- **utah ATSC 녹화본 3개(utah-473/479/527):** 지상파 수신 녹화 TS(앞 10 MiB, MPTS). 실제 전송 오류 확인에 씀.

## 3. 항목별 결과

| 항목 | 검증 자료 | 결과 | 비고 |
|---|---|---|---|
| 4002.001 블랙 | 합성, 생성, PlanetEarth | 생성 샘플 전부 검출 | `black_pix_th` 0.02로 완화. 어두운 실소재는 오검출이 남음 |
| 4002.003 프리즈 | 합성, 생성, HD3, PlanetEarth, SVT, MCL-JCV | 2 s 이상 전부 검출. 짧은 프리즈는 HD3 손실 44/63 | 3.1 참고 |
| 4012 컬러바 | 합성, 생성 | 전부 검출 | SMPTE HD·EBU |
| 4023 중앙 정렬 | 합성, 생성, utah-527 | 전부 검출, 레터박스 중앙은 정상 | utah-527 상단 검정 21줄은 정검출 |
| 4022 짧은 장면 | 생성 33개, PlanetEarth | 생성 33/33. PlanetEarth 3건(실제 1 + 오검출 2) | 번개·타임랩스 2건은 못 가름 |
| 4001.001 매크로블로킹 | 생성, utah, BSCV | 생성·utah-527 검출. BSCV QHD 10/12, H.264 661/661 | 사용 안 함 |
| 103 디코딩 오류 | 생성, FATE 91개, utah | 생성 전부, FATE 판정 타당 | utah-473 오검출 1건 수정 |
| 102 / 102-D 컨테이너 | 생성(잘림 3종), FATE | 전부 검출 | |
| 101 라우드니스 | EBU 세트 | I·LRA·True Peak 허용오차 안 | |
| 6001 클리핑 | 합성, 생성, EBU | 전부 검출 | |
| 6002 무음 | 합성, 생성 | 전부 검출 | 채널별·전 채널 구분 |
| 300.x TS 계열 | 합성, 생성, utah 3개 | 생성 전부 HIT | utah-473 PCR 지터는 실제 값 |
| 4024 지각 화질 | 없음 | 평가 안 함 | 사용 안 함 |

### 3.1 프리즈 상세

- **긴 프리즈(2 s 이상):** 생성 샘플 전부 검출(저비트레이트 3개, 정확히 2.0 s 포함). 판정을 "초과"에서 "이상"으로 바꿔 경계값도 잡음.
- **짧은 프리즈(1~몇 프레임 반복):** 정확한 반복이 움직이는 화면 사이에 고립된 경우만 후보로 삼음. 컷·텔레시네·근사 반복은 거름.
- **긴 주기 자연 반복:** 같은 간격(11~25프레임) 3회 반복은 자연 반복으로 거름(MCL-JCV SRC20 대응).

| 자료 | 결과 |
|---|---|
| HD3 손실 63 | 44개 검출(짧은 프리즈 추가 전 33개) |
| HD3 코딩 72 | 4개(저비트레이트로 건너뛴 프레임, 실제 반복) |
| HD3 원본 13 | 0건 |
| PlanetEarth 11편 | 10건(6편). 모두 원본의 편집 반복 |
| SVT 2022 8개 | 0건 |
| MCL-JCV 원본 60 + 압축본 3060 | SRC20 외 0건. SRC20 압축본 102개 중 79개 0건, 23개 1~3건(원본의 컷 직전 4프레임 정지) |
| Meridian·Sparks | 이전 판정 0건. 이번 변경 뒤 재확인 안 함 |

## 4. 실제 오류 자료 결과

- **utah-527:** 4001.001이 손상 프레임과 일치해 검출됨. 실제 전송 오류에서 처음 확인한 HIT. 이 과정에서 버그 3건(MPTS 오디오 혼입, 부분 scrambling 비트, probesize 부족)을 고침.
- **BSCV QHD H.265:** 손상본 10/12 검출, 원본 오검출 0건. 남은 2개는 미세한 어긋남과 1프레임 번짐.
- **BSCV H.264 test:** 661/661 검출. 손상 없는 클립이 없어 오검출률은 못 잼.
- **HD3:** 103·4001만으로 33/63이었고, 놓친 주원인이 디코더의 이전 프레임 반복 은닉이라 짧은 프리즈를 추가해 44/63.
- **텔레시네 오검출 수정:** Meridian 프리즈 56건 → 7건(남은 건은 타당).

## 5. 남은 한계

- 실제 전송 오류 소재 부족(utah-527 1건, BSCV는 인공 손상).
- Aurora 정답 대조 자료가 PDF 2건뿐.
- 짧은 프리즈: 텔레시네 소재의 주기 학습 전 손실, 근사 반복, 오류 전파형 손실을 놓침(HD3 19개). 컷 직전 4프레임 정지를 편집 중복으로 거를지는 미정.
- 4022: 번개·타임랩스 노출 변화 오검출 2건.
- 블랙: 어두운 실소재 오검출은 임계값으로 못 줄임. PlanetEarth에 정답 없음.
- Meridian·Sparks 재실행 안 함.
- PlanetEarth, SVT, MCL-JCV는 정답이 없어 오검출 확인용으로만 씀.
