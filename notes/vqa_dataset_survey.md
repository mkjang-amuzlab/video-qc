# 평가용 VQA 데이터셋 선정

참고: [Video Quality Assessment: A Comprehensive Survey](https://github.com/taco-group/Video-Quality-Assessment-A-Comprehensive-Survey) (arXiv 2412.04508). README는 데이터셋을 Legacy(합성 왜곡) / UGC(일반인 영상) / AIGC(생성 영상) 세 그룹으로 나눔.

대상 검사 항목: 4024 PVQ(UVQ 1.5) 임계값 튜닝, 4001 매크로블로킹 검증.

## 1. 확보 중 (2026-11-30 기준 다운로드 중)

| 데이터셋 | 비고 |
|---|---|
| LIVE-APV | 서베이 목록에는 없음. 전문 제작 소스 + 압축 열화 |
| SVT 2022 | 서베이 목록에는 없음. 전문 제작 소스 |
| VQEG HDTV 3 | 서베이 목록에는 없음. 방송 HD + 압축·전송 오류 |

세 데이터셋 모두 방송 소재와 성격이 가까워서 1순위 평가 세트로 씀.

### AVT-VQDB-UHD-1 (MOS 있는 압축 열화 영상)

- 위치: `T:\mkjang\VQA\avt-vqdb\test_{1..4}\` (각 폴더에 영상 + `mos_ci.csv`). 출처 `https://avtshare01.rz.tu-ilmenau.de/avt-vqdb-uhd-1/`.
- 서버에 공개된 열화 영상 432개(4.13 GB)를 전부 받음: test_1 120개(10초, 1.39 GB), test_2 96개, test_3 96개(8초, 각 1.1 GB), test_4 120개(8초, 4K 소스, 0.51 GB).
- 구성: H.264/HEVC/VP9 × 360p~2160p × 비트레이트 단계. 압축·스케일링 열화만 있고 전송 오류는 없음.
- `mos_ci.csv`는 756행이지만 Harmonic(american_football, monkeys, venice, air_acrobatics), surfing(Sony), LeagueOfLegends, Moment_of_Intensity 소스의 영상은 서버에 없음(라이선스로 추정). 이 행은 영상 없이 점수만 있음.
- 용도: blurdetect/blockdetect 등 비학습 지표와 4024 점수가 MOS와 얼마나 맞는지 확인.
- 원본(무손실)은 받지 않음: `src_videos_fullhd` 12개 16.4 GB, `src_videos` 4K 12개 53.6 GB. 원본 비교(VMAF/PSNR) 항목을 만들 때 필요함.

## 2. 서베이 목록 중 추가 후보

| 데이터셋 | 분류 | 용도 | 이유 |
|---|---|---|---|
| MCL-V | Legacy, FR | 4024 | 1080p 전문 소스에 H.264 압축과 스케일링 열화를 넣음. 송출·트랜스코딩 조건과 비슷함 |
| LIVE-VQA | Legacy, FR | 4024, 4001 | MPEG-2/H.264 압축 + IP·무선 패킷 손실. 매크로블로킹이 생긴 샘플로 쓸 수 있음. 해상도가 낮고 프레임 단위 위치 라벨은 없음 |
| KoNViD-1k / LIVE-VQC | UGC, NR | 4024 기준선 | NR 모델 성능 수치가 논문에 많이 공개돼 있음. ONNX 변환본이 원본과 같은 SROCC를 내는지 확인하는 용도 |
| PUGCQ | UGC | 4024 참고 | 전문가가 만든 UGC라서 방송과 UGC의 중간쯤 되는 품질 분포임 |

## 3. 제외

- YouTube-UGC: UVQ 학습 데이터라 평가 결과가 부풀려짐.
- LSVQ: 대부분의 NR 모델이 학습에 사용함. 용량도 큼.
- BVI-HFR, LIVE-YT-HFR, BVI-VFI: 고프레임레이트·프레임 보간 전용으로 현재 검사 항목과 무관함.
- AIGC 전체(Chivileva, EvalCrafter, FETV, VBench, T2VQA-DB, GAIA, LGVQ): 생성 영상의 결함을 다루므로 방송 QC와 맞지 않음.
- CVD2014, TaoLive, KVQ, LIVE-YT-Gaming, Tele-VQA, Maxwell, DIVIDE-3k 등: 카메라 결함·라이브커머스·숏폼·게임 등 대상이 달라 우선순위가 낮음.

## 4. 평가 방법

1. MOS 척도가 데이터셋마다 다름. "3.0점 미만" 기준은 데이터셋별로 로지스틱 매핑을 거친 뒤 비교함.
2. 1차 지표는 SROCC/PLCC로 봄. 2차로 MOS 하위 구간을 "불량"으로 놓고 ROC를 그려 임계값을 정함.
3. 순서: ① 방송형 3종으로 임계값 튜닝 → ② MCL-V로 교차 검증 → ③ KoNViD-1k로 모델 변환 확인.

## 5. 4024를 쓰지 않는 경우

MOS 데이터셋은 지각 화질 점수(4024)를 맞추는 데만 필요함. 나머지 항목(블랙·프리즈·컬러바·무음·클리핑·TS 오류 등)은 규칙으로 판정하므로 MOS 라벨이 쓸모없음.

- 남는 용도는 4001 매크로블로킹뿐임. 패킷 손실·전송 오류가 들어간 LIVE-VQA, VQEG HDTV 3만 실제 손상 샘플로 쓸 수 있음.
- 이 경우 MOS가 아니라 "손상이 있는가 / 어느 프레임인가"가 정답이어야 함. 공개 데이터셋에는 프레임 단위 라벨이 없으므로 [4001 조사](../docs/research/4001-macroblocking-methods.md)의 합성 손상 방식과 Aurora 결과가 있는 실파일 비교가 주 검증 수단이 됨.
- LIVE-APV, SVT 2022, MCL-V, KoNViD-1k 등 압축 열화·UGC 데이터셋은 필요 없음. 다만 "깨끗한 소재에서 오검출이 없는지" 확인하는 음성(negative) 샘플로는 쓸 수 있음.

## 6. 나머지 검사 항목용 데이터

블랙, 프리즈, 컬러바, TS 오류 같은 항목에는 공개된 표준 데이터셋이 거의 없음. 합성 샘플은 `tests/make_samples.cmake`가 이미 만들고 있으므로, 부족한 것은 실파일임.

| 항목 | 공개 자료 | 비고 |
|---|---|---|
| 4022 짧은 장면 (플래시 제외 포함) | RAI Shot Boundary, BBC Planet Earth, ClipShots | 장면 전환 위치 라벨이 있음. 길이 8프레임 이하인 장면만 골라서 정답으로 씀 |
| 101 라우드니스, 6001 클리핑 | EBU Tech 3341/3342 테스트 신호 (EBU 무료 배포) | 기대값이 정해진 라우드니스·True Peak 신호라 측정 정확도를 검증할 수 있음 |
| 102 / 102-D / 103 컨테이너·디코딩 | FFmpeg FATE 샘플 모음 (samples.ffmpeg.org) | MXF·PS·MP4 등 다양한 포맷과 깨진 파일이 들어 있음. 오탐과 크래시 확인에 씀 |
| 300.x TS 오류 | 공개 데이터셋은 확인하지 못함 | 실제 방송 TS에 TSDuck으로 CC 오류, PCR 지터, PAT 누락 등을 넣어서 만듦 |
| 4002 블랙·프리즈, 4012 컬러바, 4023 중앙 정렬 | 공개 데이터셋은 확인하지 못함 | 합성 샘플과 실제 광고·방송 소재로 검증함 |
| 전 항목 오검출 확인 (정상 샘플) | Netflix Open Content, Xiph derf 모음 | 깨끗한 전문 제작 소스임. 어떤 항목도 검출되지 않아야 정상 |

가장 쓸모 있는 정답 데이터는 내부 자료임. Aurora 리포트가 같이 있는 실제 방송·광고 파일(현재 docs/에 PDF 2건이 있음)을 모으면 항목별 검출 위치를 바로 비교할 수 있음. 공개 자료는 이를 보완하는 용도로 씀.

## 7. 확보 현황과 생성 샘플 (2026-11-30)

| 항목 | 위치 | 내용 |
|---|---|---|
| 4022 | `T:\mkjang\dataset\SBD` | 기존 보유분(AutoShot, ClipShots, PlanetEarth, RaiSceneDetection) 사용. 추가 다운로드 없음 |
| 102 / 102-D / 103 | `T:\mkjang\dataset\VQA_QC\fate\{mxf,mpegts,mpegps,mpeg2,mov}` | FFmpeg FATE 샘플 91개(약 51 MB) |
| 정상 소스 | `T:\mkjang\dataset\VQA_QC\xiph_svt` | Xiph SVT 1080p50 y4m 5종(crowd_run, ducks_take_off, in_to_tree, old_town_cross, park_joy), 각 약 1.5 GB |
| 합성 손상 샘플 | `T:\mkjang\dataset\VQA_QC\generated` | `tools/make_real_samples.py`로 생성. 정답은 같은 폴더의 `labels.json` |
| 101 / 6001 | `dataset\ebu-loudness-test-setv05.zip` (저장소 로컬, git 미추적) | EBU loudness test set v05(87.4 MB). tech.ebu.ch가 자동 다운로드를 막아서 [배포 페이지](https://tech.ebu.ch/publications/ebu_loudness_test_set)에서 수동으로 받음 |
| 제외 | — | Netflix Open Content는 ProRes/IMF 원본이라 용량이 커서 받지 않음 |

생성 샘플은 Xiph 소스를 방송형 1080i25 H.264/MP2 TS(CBR 16 Mbps)로 인코딩하고 손상을 넣은 것임. 정상(clean), 블랙·프리즈·컬러바·중앙 정렬·무음·클리핑, TS 패킷 조작(CC·PAT·PMT·sync·비디오 손상/유실, 오디오 PID 누락·늦은 시작, PTS 점프, PTS<DTS, DTS 감소), 잘림(TS/MP4/MXF) 샘플이 있음. `borderline` 라벨은 임계값 경계 확인용이라 집계에서 뺌.

검증 절차:

1. `python tools/make_real_samples.py <y4m 폴더> <출력 폴더>` (로컬 ffmpeg 사용)
2. 출력 폴더를 `/mnt/AI/...`로 복사함. 이 PC에서 T: 드라이브(SMB) 쓰기가 느리므로 빌드 서버로 `scp`하는 편이 빠름.
3. `VQA_RUN_ARGS="-v /mnt/AI/mkjang/dataset/VQA_QC:/data" ./dev.sh bash -c 'for f in /data/generated/[!_]*.{ts,mp4,mov,mxf}; do build/vqa $f --template AMUZ_TRANSCODED --out $f.json; done; python3 tools/check_labels.py /data/generated'`
4. `check_labels.py`가 파일별 HIT / MISS / EXTRA(오검출 후보)를 출력함.

손상 길이(2~3 s)가 기본 템플릿 AMUZ_ORIGIN(블랙 4 s / 프리즈·무음 6 s)보다 짧으므로 반드시 AMUZ_TRANSCODED로 돌려야 함.

1차 결과 (2026-11-30, 27개 파일, MISS 4 / EXTRA 10):

- 정상 검출: 블랙, 블랙+무음, 무음(전체·좌채널), 클리핑, 중앙 정렬, 컬러바(중간), 300.1.2/1.3/1.4/1.5, 102/102-D(TS·MP4·MXF 잘림). 정상 소재 6개 중 5개는 검출 없음.
- MISS
  - `freeze_3s.ts`(4002.003): 실제로 프레임이 3 s 동안 고정돼 있는데도 검출되지 않음. 엔진 확인이 필요함.
  - `colorbar_smptehd_head.ts`(4012): 시작 3 s의 SMPTE HD 바를 컬러바가 아닌 프리즈로만 판정함.
  - `ts_video_zero.ts`(103), `ts_video_drop.ts`(4001.001): 손상 방식에 따라 103과 4001이 서로 엇갈려 검출됨.
- EXTRA
  - ducks_take_off 소스(물결 텍스처)에서 4001.001 단발 오검출이 2건 나옴. 정상 소재인데도 검출됨.
  - sync 오류에 동반된 103/300.1.1/300.1.4, PAT/PMT 공백 뒤의 300.1.4, 잘림 끝의 103은 연쇄 검출이라 타당함.

2차 결과 (2026-11-30, 컬러바 수정 후, MISS 3 / EXTRA 10):

- `colorbar_smptehd_head.ts`(4012): HIT로 바뀜. 원인은 SMPTE RP 219 HD 바가 양옆 1/8을 회색 사이드 바로 쓰는데 검출기가 전체 폭을 7등분했기 때문임. `colorbar()`에 "가운데 3/4을 7등분" 배치를 추가하고 `tests/make_samples.cmake`에 `smptehdbars.ts` 테스트를 넣음. 같은 구간의 4002.003(프리즈)도 같이 나오는데, 정지된 바 화면이라 타당함.
- `freeze_3s.ts`(4002.003): 이후 수정으로 HIT가 됨(아래 "프리즈 추가 조사" 참고).

프리즈 추가 조사 (2026-11-30, 수정 후 MISS 2 / EXTRA 10):

- 프레임별 차이(루마 평균 절대 차이, 0~255)를 재 보니 정지 구간의 P-frame은 0.00~0.2, GOP 경계(12프레임마다)의 I-frame만 2~6.5로 튐. 움직이는 구간은 3.6 이상이고, 장면 컷은 44였음.
- 그래서 `-60dB`(약 0.26)에서는 프리즈 구간이 0.48 s 단위로 쪼개졌고(간격 0~0.2 s), 각 조각이 2 s 기준을 넘지 못해 MISS가 됨. 엔진이 인접 구간을 합치지 않는 것이 원인이었음.
- 임계값을 `-35dB`로 느슨하게 하는 방법은 쓰지 않음. 기존 테스트 `motion.ts`(testsrc 320x240)는 프레임 차이가 0.3~0.44로 정지 P-frame과 차이가 거의 없어서 프리즈로 판정되기 때문임. 움직임이 적은 실소재에서도 같은 오검출이 생길 수 있음.
- 수정: 임계값은 `-60dB`로 두고, `collect()`에서 직전 프리즈 구간과 0.25 s 이내로 다시 시작하고 그 사이에 장면 컷(scdet)이 없으면 하나로 합침. 컷이 있으면 서로 다른 정지 화면이므로 합치지 않음.
- 회귀 테스트: `still_gop.ts`(정지 노이즈 화면, GOP 12 → 하나로 합쳐져야 함), `still_cut.ts`(서로 다른 정지 화면 1.5 s씩 + 컷 → 합치면 안 됨).
- 한계:
  - 밝기와 구성이 비슷한 정지 화면끼리는 scdet 점수가 기준 10 미만이라(노이즈끼리 9.7) 컷으로 보지 않고 합쳐짐. 이 경우 4022 짧은 장면 검출도 같이 놓침.
  - 0.25 s 간격은 1080i25 16 Mbps와 openh264 2 Mbps 측정값 기준임. 저비트레이트나 다른 인코더 실소재로 다시 확인해야 함.
- 남은 MISS `ts_video_zero.ts`(103), `ts_video_drop.ts`(4001.001)는 손상 방식에 따라 디코더가 오류를 내거나(103) 화면이 깨지거나(4001) 둘 중 하나만 나오는 것이라 엔진 결함으로 보기 어려움. 라벨을 "103 또는 4001"로 완화하는 것이 맞음.
- `clean_ducks_take_off`, `silence_left_3s`(같은 소스)의 4001.001 단발 오검출은 그대로 남음. 물결 텍스처에서 생기는 4001 오검출로 별도 조사가 필요함.

### 7.1 공개 데이터셋 검사 결과 (2026-11-30)

생성 실소재 재검사(32개): MISS 2 / EXTRA 10으로 프리즈 조사 직후와 같음. 회귀 없음.

**FFmpeg FATE 91개 (102 / 102-D / 103, 견고성)** — 정답 라벨이 없으므로 크래시 여부와 판정의 타당성만 봄. 결과 JSON은 `VQA_QC\fate_out`.

- 크래시·타임아웃(120 s) 0건. 모두 rc=0으로 끝남.
- 102 ERROR: 암호화(CENC/PIFF 5개), 미지원 코덱(uncv, MPEG-H, T.35 트랙), 4 GB 오프셋 오버플로, mdat 2개, raw 비트스트림(.bits/.bs), opatom 인덱스 누락 등 → 타당함. `.txt/.xml/md5sum`도 102로 거부함.
- 103 ERROR: `empty_edit_5s`(54건), `C0023S01.mxf`(17건), `loewe.ts`, `pmtchange.ts`, `mp4-init-nonkeyframe` 등 실제로 디코더가 오류를 내는 샘플 → 타당함.
- **4001.001 오검출 의심**: edit list 샘플(`mov-1elist-*`, `mov-3elist*`, `mov_ibi_elst_starts_b`, `elst_ends_betn_b_and_i`, `mov_editlist_reorder_delay`, `empty_edit_5s` 등 14개)에서 시작 0.04~0.5 s 구간부터 4~28건씩 나옴. edit list로 앞부분을 잘라낸 B-frame 참조 문제로 보이며, 실제 화면이 깨지는지 육안 확인이 필요함.
- 기타: 6001이 iLBC(저비트레이트 음성 코덱)와 XDCAM MXF(`omneon_*`, 100건)에서 나옴. 4002.001(블랙)은 Dolby Vision 샘플 시작 0.4 s, 4023은 alpha·360°·DVD 정지 화면에서 나옴. 소재 특성상 타당한지 따로 확인해야 함.

**EBU loudness test set v05 (101 요약값)** — vqa CLI가 WAV를 받지 않아 `ffmpeg -c:a copy`로 MOV에 담아 측정함. vqa는 최종 I/LRA/True Peak만 내므로 순간·단기 최대값 시험(3341-9~14)은 제외함.

| 시험 | 기대값 | 측정값 | 판정 |
|---|---|---|---|
| 3341-1~8 통합 라우드니스 | -23 LUFS ±0.1 (2번은 -33) | -22.96~-23.02 (2번 -32.96) | 통과 |
| 3342-1~4, 3341-7/8(3342-5/6) LRA | 10 / 5 / 20 / 15 / 5 / 15 LU ±1 | 10.0 / 5.0 / 19.99 / 15.0 / 4.99 / 15.03 | 통과 |
| 3341-15~18 True Peak | -6.0 dBTP (-0.4/+0.2) | -6.0 | 통과 |
| 3341-19 True Peak | +3.0 dBTP | +3.0 | 통과 |
| 3341-20~23 True Peak | 0.0 dBTP | -0.1 | 통과 |
| 1 kHz 사인 -20/-26/-40, 핑크 노이즈 -23 | 표기값 | -19.96 / -25.96 / -40.00 / -22.97 | 통과 |

- 측정은 ffmpeg `ebur128`이 함. 통합값과 LRA가 규격 허용오차 안에 들어오므로 101 라우드니스 행은 믿을 수 있음.
- 한계: WAV 직접 입력이 안 됨(CLI 포맷 제한). 요약값은 문자열로만 나오고 판정(목표 -23/-24 LUFS 초과 여부)은 없음.

**BBC Planet Earth (4022 짧은 장면)** — `SBD\PlanetEarth`의 01·02·06·11편(각 약 48분, 360x288 25 fps)을 AMUZ_TRANSCODED(8프레임 이하)로 검사함. 편당 70~90 s 걸림. 정답은 `annotations/shots`에서 길이 8프레임 이하인 샷임. 결과 JSON은 `VQA_QC\sbd_out`.

| 편 | 정답 짧은 샷 | 검출 | 적중 |
|---|---|---|---|
| 01 | 0 | 6 | — |
| 02 | 2 | 0 | 0 |
| 06 | 2 | 3 | 0 |
| 11 | 3 | 8 | 0 |

- **재현율 0/7, 정밀도 0/17**. 4022는 실소재에서 현재 쓸 수 없는 수준임.
- 놓친 이유
  - 정답 7개 중 3개(02편 3064, 11편 22289·33039)는 앞뒤가 정답 공백 구간(디졸브 등 점진 전환)인 조각이라 하드 컷 기준 4022의 대상이 아님.
  - 하드 컷으로 둘러싸인 짧은 샷(02편 20883, 06편 29787 등)은 한쪽 경계의 scdet 점수가 5.5~9.2로 기준 10에 못 미쳐 컷 하나만 잡힘. 그래서 짧은 장면이 만들어지지 않음.
- 오검출 17건은 모두 정답상 긴 샷 내부(예: 01편 47358~47387은 30프레임짜리 한 샷)임. 빠른 움직임·번쩍임에서 scdet이 컷을 연달아 냄.
- 개선 방향: scdet 기준을 낮추면 오검출이 더 늘어나므로 단일 임계값으로는 해결되지 않음. 짧은 구간 양쪽 컷의 점수 조건을 따로 두거나, 히스토그램 기반 컷 검출(예: TransNetV2·PySceneDetect 방식)과 비교가 필요함. 해상도가 낮은(360x288) 자료라 방송 해상도에서 다시 확인해야 함.

**4022 개선 후 재검사 (2026-11-30)** — 11편 전체, 결과 JSON은 `VQA_QC\sbd_out2`. 프레임별 scdet 점수와 썸네일은 `VQA_QC\sbd_scores`에 덤프함.
- 정답 재확인: 프레임을 직접 보니 "하드 컷 사이 8프레임 이하" 정답 중 실제 짧은 샷은 06편 29787(7프레임, 어두운 화면) 1개뿐임. 02편 20883은 안개 화면 전환 중간, 11편 47172는 휩팬, 06편 56479는 뒤가 점진 전환임.
- 규칙 추가: 짧은 장면 앞 장면의 끝 프레임, 짧은 구간 내부, 뒤 장면의 첫 프레임에서 썸네일 프레임 간 평균 휘도 변화가 모두 12 이하일 때만 오류로 봄. 빠른 움직임·번개처럼 컷이 몰려 나오는 구간은 이 변화가 큼.
- 결과: 오검출 약 36건(구 규칙, 11편 기준 오프라인 계산) → **5건**. 남은 5건은 번개(04편 56338), 타임랩스 노출 변화(11편 33861), 실제 컷 직후 움직임으로 생긴 두 번째 컷(04편 49251, 07편 18006, 01편 47400)임.
- 한계: 06편 29787은 어두운 화면이라 컷 점수가 2.9와 5.5뿐이어서 scdet 단계에서 놓침. scdet 기준을 6으로 낮추면 오검출이 100건 이상으로 늘어 채택하지 않음.

**4022 재현율 (2026-11-30)** — `make_real_samples.py`의 `short{2,4,8}_{0..4}.ts` 15개. Xiph 원본 A를 5 s에 다른 원본 S로 L프레임(1080i25 기준) 바꾼 뒤 세 번째 원본 C로 이어 붙임(A로 돌아오면 플래시로 제외되므로).
- 결과: **15/15 검출**. 검출 구간이 삽입 위치(125~125+L 프레임)와 정확히 일치하고 중복 검출 없음. crowd_run·park_joy처럼 움직임이 큰 소재도 안정성 조건(임계값 12)에 걸리지 않음. clean 6개에서 4022 오검출 없음.
- 한계: 모두 밝은 실외 소재의 하드 컷임. 어두운 화면·디졸브 사이의 짧은 샷은 이 샘플로 측정되지 않음.

## 8. 라이선스

대부분 연구용으로만 배포됨. 내부 평가에는 문제없지만 재배포하거나 상용 모델 학습에 쓰려면 각 데이터셋 조건을 따로 확인해야 함.
