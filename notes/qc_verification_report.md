# QC 검출 검증 보고서 (쉬운 버전)

작성일 2026-12-18. 전체 QC 항목의 검증 결과를 한눈에 보도록 정리함. 경위와 상세 수치는 `evaluation_summary.md`, 항목별 자료 표는 `qc_testset_table.md`, 데이터셋 조사는 `vqa_dataset_survey.md`에 있음. 데이터셋 설명은 각 배포처 자료를 2026-12-18에 검색해 옮긴 것이며, 검색으로 확인하지 못한 부분은 그렇다고 적음.

## 1. 한눈에 보기

- **목표:** 모든 항목에서 recall ≈ 1. precision도 중요함(사람이 결과를 검수함). 경계선은 놓치지 않는 쪽으로 판정함.
- **방법:** 정답을 아는 샘플(합성·생성)로 놓침을 재고, 정상 영상과 실제 자료로 오검출을 확인함.
- **결과 요약**

| 구분 | 결과 |
|---|---|
| 단위 테스트(합성 샘플) | 6/6 통과 |
| 생성 실소재 75개 | 놓침 0, 동반 검출(EXTRA) 14건(모두 타당) |
| 정상 소재(Xiph·SVT 2022·MCL-JCV 등) | 오검출 0건. 예외는 원본에 실제로 있는 반복(MCL-JCV SRC20) |
| 실제 자료 | 항목별로 3절 참고 |

- **사용하지 않기로 한 항목:** 4024 지각 화질(2026-12-03), 4001.001 매크로블로킹(2026-12-07). 4001.001 기록은 참고용으로만 남김.

## 2. 어떤 데이터로 검증했나

### 2.1 직접 만든 자료

- **단위 테스트:** `tests/make_samples.cmake`가 만드는 320×240 합성 샘플. ctest로 실행해 규칙 엔진 회귀를 확인함.
- **생성 실소재:** Xiph 1080p 원본을 1080i 방송형 TS 등으로 인코딩한 뒤 손상을 끼워 넣은 75개(정상 6개 포함). 정답은 `labels.json`이고 `tools/check_labels.py`로 채점함(정답 구간 ±0.5 s와 겹치면 HIT).

### 2.2 공개 데이터셋 (배포처 자료 기준)

- **Xiph.org 테스트 미디어(derf's collection):** 영상 압축 연구용 표준 테스트 클립 모음. 대부분 비압축 YUV4MPEG이고 자유 재배포 가능한 것으로 여겨짐. 생성 실소재의 원본과 정상 소재로 씀. ([Xiph.org Test Media](https://media.xiph.org/), [QUALINET](https://qualinet.github.io/databases/video/xiph_org_test_media/))
- **SVT Open Content 2022:** 스웨덴 SVT가 R&D용으로 공개한 무손실 테스트 영상(Natural Complexity). EXR·JPEG2000 저장, CC BY 4.0, FTP 배포. 4K 50p 사양은 배포처 검색으로 확인하지 못했고 받은 파일에서 직접 확인한 값임. 열화가 없어 정상 소재 오검출 확인에 씀. ([SVT Open Content](https://www.svt.se/opensource/content), [SVT 블로그](https://medium.com/the-svt-tech-blog/introducing-svt-open-content-a-piece-of-natural-complexity-6679b8c1b3bb))
- **Netflix Open Content(Meridian·Sparks):** Netflix가 공개한 4K HDR 영상. Netflix 페이지는 CC BY 4.0이라 적지만 Meridian은 CC BY-NC-ND 4.0이라는 자료도 있어 라이선스 확인이 필요함. 정상 4K 소재 오검출 확인에 씀. ([Netflix Open Content](https://opencontent.netflix.com/))
- **MCL-JCV:** USC MCL이 만든 JND 기반 H.264/AVC 화질 데이터셋(ICIP 2016). 고정 QP 1~51 압축본과 원본 제공. 페이지는 IP 문제로 30개 중 24개만 공개했다고 적지만 받은 파일에는 SRC01~30이 모두 있음. 정답 없이 압축 열화가 있는 정상 영상의 오검출 확인에만 씀. ([USC MCL-JCV](https://mcl.usc.edu/mcl-jcv-dataset/), [논문 정보](https://dblp.org/rec/conf/icip/WangGHLJSWKAK16))
- **VQEG HDTV 3 (vqeghd3):** VQEG HDTV 프로젝트의 주관 화질 시험 데이터셋 5종 중 하나로 CDVL에서 키워드 `vqeghd3`로 받음. 한 실험은 9개 원본에 21개 처리 조건(HRC)을 적용하며 일부는 패킷 손실(0.7%, 4.2% 등)로 흐림·움직임 결함·녹색 블록을 만듦. 약 84 GB 통짜 ZIP으로만 배포됨. 우리는 1080p 168클립을 손실 63, 코딩 72, 원본 13, 공통 20으로 분류해 씀(자체 분류). 정답이 있는 유일한 실제 손실 자료임. ([VQEG HDTV](https://www.vqeg.org/projects/hdtv/), [NTIA 논문](https://its.ntia.gov/publications/download/vpqm_10_2.pdf), [VMAF 문서](https://github.com/netflix/vmaf/blob/master/resource/doc/datasets.md))
- **SBD / BBC Planet Earth:** Zenodo에 공개된 "BBC Dataset for video shot detection". BBC 다큐 Planet Earth 11편이며 샷 경계 연구의 표준 벤치마크임(편당 약 50분). 4022 짧은 장면과 블랙의 오검출 확인에 씀(손실 정답 없음). ([Zenodo](https://zenodo.org/records/14865504), [AutoShot 논문](https://arxiv.org/pdf/2304.06116))
- **FFmpeg FATE 샘플(fate-suite):** FFmpeg 회귀 테스트(FATE)용 샘플 모음으로 rsync로 받음(약 1 GB대). 다양한 코덱·컨테이너 샘플이 들어 있어 102/103 판정과 크래시 여부 확인에 씀(91개). ([FATE 문서](https://ffmpeg.org/fate.html))
- **EBU 라우드니스 테스트 세트:** EBU가 Tech 3341·3342 준수 여부를 확인하라고 낸 오디오 70개 묶음. 예를 들어 신호 1은 1 kHz 스테레오 사인으로 −23.0 LUFS ±0.1 LU가 정답임. 101 라우드니스 검증에 씀. ([EBU 테스트 세트](https://tech.ebu.ch/publications/ebu_loudness_test_set), [Tech 3341](https://tech.ebu.ch/docs/tech/tech3341.pdf))
- **BSCV (Bitstream-Corrupted Video):** NeurIPS 2023 벤치마크로 비트스트림이 손상된 영상 복원용 데이터셋. 약 3만 클립, 프레임 절반에 손상이 있고 H.264 비트스트림과 손상본·복원 프레임을 제공함. 우리가 쓴 QHD H.265 12클립(원본·손상본 쌍)과 H.264 test 661클립이 공식 저장소 설명과 일치하는지는 검색으로 확인하지 못함. 손상 영상의 검출 확인에 씀. ([GitHub](https://github.com/liutighe/bscv-dataset), [논문](https://arxiv.org/abs/2309.13890))

### 2.3 보유 실소재

- **utah ATSC 녹화본 3개(utah-473/479/527):** 지상파 수신 녹화 TS(앞 10 MiB, MPTS). 외부 배포 자료가 아니라 출처 설명은 없음. 실제 전송 오류 확인에 씀.

## 3. 항목별 결과

| 항목 | 검증 자료 | 결과 | 비고 |
|---|---|---|---|
| 4002.001 블랙 | 합성, 생성 실소재, PlanetEarth | 생성 샘플 전부 검출 | 노이즈 블랙(Y 14~18)을 위해 `black_pix_th` 0.02로 완화. 어두운 실소재(PlanetEarth·Meridian)는 블랙 오검출이 남고 임계값만으론 못 줄임 |
| 4002.003 프리즈 | 합성, 생성 실소재, HD3, PlanetEarth, SVT, MCL-JCV | 2 s 이상 프리즈 전부 검출. 짧은 프리즈는 HD3 손실 44/63 | 상세는 3.1 |
| 4012 컬러바 | 합성, 생성 실소재 | 전부 검출 | SMPTE HD(RP 219)·EBU |
| 4023 중앙 정렬 | 합성, 생성 실소재, utah-527 | 전부 검출, 레터박스 중앙은 정상 판정 | utah-527 상단 약 21줄 검정은 정검출 |
| 4022 짧은 장면 | 생성 실소재 33개, PlanetEarth 11편 | 생성 33/33(프레임 단위 정확). PlanetEarth 3건(실제 1 + 오검출 2) | 번개·타임랩스 2건은 못 가름 |
| 4001.001 매크로블로킹 | 생성 실소재, utah, BSCV | 생성·utah-527 검출. BSCV QHD 10/12, H.264 661/661 | **사용 안 함**, 참고용 |
| 103 디코딩 오류 | 생성 실소재, FATE 91개, utah | 생성 전부, FATE 판정 타당 | utah-473의 오검출 1건은 수정함 |
| 102 / 102-D 컨테이너 | 생성(잘림 3종), FATE | 전부 검출, FATE 판정 타당 | |
| 101 라우드니스 | EBU 세트 | I·LRA·True Peak 모두 규격 허용오차 안 | |
| 6001 클리핑 | 합성, 생성, EBU(True Peak) | 전부 검출 | |
| 6002 무음 | 합성, 생성 실소재 | 전부 검출 | 채널별·전 채널 무음 구분 |
| 300.x TS 구조·TEI·CRC·PCR·PTS/DTS | 합성, 생성 실소재, utah 3개 | 생성 샘플 전부 HIT | utah-473 PCR 지터는 실제 값이라 타당 |
| 4024 지각 화질 | 없음 | 평가 안 함 | 사용 안 함 |

### 3.1 프리즈(4002.003) 상세

- **긴 프리즈(2 s 이상):** 생성 샘플 전부 검출. 저비트레이트 3개와 정확히 2.0 s 포함. 판정을 "초과"에서 "이상"으로 바꿔 경계값도 잡음. ffmpeg freezedetect와 비교해 차이는 모두 설명됨.
- **짧은 프리즈(1~몇 프레임 반복):** 패킷 손실을 직전 프레임 반복으로 가린 경우를 잡도록 추가함. 정확한 반복이 움직이는 화면 사이에 고립되어 있을 때만 후보로 삼고, 컷·텔레시네(주기 반복)·느린 팬의 근사 반복은 걸러냄.
- **최신 변경(2026-12-18):** 같은 간격(11~25프레임)으로 3번 이어지는 자연 반복을 걸러냄(MCL-JCV SRC20의 1초 주기 반복 대응).

| 자료 | 결과 |
|---|---|
| HD3 손실 63 | 44개 검출(짧은 프리즈 추가 전 33개) |
| HD3 코딩 72 | 4개(저비트레이트로 건너뛴 프레임, 실제 반복으로 판단) |
| HD3 원본 13 | 0건 |
| PlanetEarth 11편 | 10건(6편). 모두 원본에 있는 편집 반복 |
| SVT 2022 8개 | 0건 |
| MCL-JCV 원본 60 + 압축본 3060 | SRC20 외 0건. SRC20 압축본 102개 중 79개 0건, 23개 1~3건(원본에 있는 컷 직전 4프레임 정지) |
| Meridian·Sparks | 이전 판정 0건. 이번 변경 뒤 재확인 못 함 |

## 4. 실제 오류 자료로 확인한 것

- **utah-527(실제 전송 오류):** 4001.001이 0.17~1.5 s에서 검출되고 손상 프레임과 일치함. 실제 전송 오류에서 처음 확인한 HIT임. 이 과정에서 MPTS 오디오 혼입, 부분 scrambling 비트, probesize 부족 버그 3건을 고침.
- **BSCV QHD H.265:** 손상본 10/12 검출, 원본 오검출 0건. 16×16 블록 전체가 거의 0이면 깨진 블록으로 보는 규칙을 추가해 4/12에서 올림. 남은 2개는 미세한 어긋남과 1프레임 번짐임.
- **BSCV H.264 test:** 661/661 검출. 손상 없는 클립이 없어 클립 단위 오검출률은 못 잼.
- **HD3:** 처음 103·4001만으로 손실 33/63이었고, 디코더가 이전 프레임을 반복한 은닉이 놓친 주원인이라 짧은 프리즈를 추가함(44/63).
- **텔레시네 오검출 수정:** Meridian 프리즈 56건 → 7건(남은 건은 정지 샷·로고·블랙 동반이라 타당).

## 5. 남은 한계와 미정

- **실제 전송 오류 소재 부족:** 4001은 utah-527 1건과 BSCV(인공 손상)뿐. 4001.001을 쓰지 않기로 해 더 진행하지 않음.
- **Aurora 정답 대조 부족:** Aurora 리포트가 있는 자료는 PDF 2건뿐.
- **짧은 프리즈:** 텔레시네 소재의 주기 학습 전(3 s) 손실, 근사 반복, 오류 전파형 손실은 놓침(HD3 19개). 컷 직전 4프레임 정지를 편집 중복으로 걸러낼지는 미정.
- **4022:** 번개·타임랩스의 노출 변화 오검출 2건.
- **블랙:** 어두운 실소재 오검출은 임계값으로 못 줄임. PlanetEarth에 정답 라벨이 없음.
- **미확인:** 이번 프리즈 규칙 변경 뒤 Meridian·Sparks 재실행.
- **라벨 없는 셋:** PlanetEarth, SVT, MCL-JCV는 오검출 확인용이라 검출률은 정답이 있는 자료(생성 실소재, HD3, BSCV)로만 평가함.

## 6. 결론

정답이 있는 자료(생성 실소재 75개, HD3, BSCV)에서 recall 목표를 대체로 충족했고, 정상 소재 오검출은 원본에 실제로 있는 반복·편집점을 빼면 0건임. 남은 약점은 5절의 한계이며, 가장 크게 남은 것은 텔레시네 소재의 짧은 프리즈와 실제 전송 오류 자료 부족임.
