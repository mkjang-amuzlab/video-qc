# QC 검출 평가 요약

기준일: 2026-12-04. 지금까지 진행한 평가를 한 문서로 정리함. 항목별 자료 현황은 [qc_testset_table.md](qc_testset_table.md), 실행 환경과 절차는 [experiment_env.md](experiment_env.md), 공개 데이터 상세는 [vqa_dataset_survey.md](vqa_dataset_survey.md) 참고.

## 1. 평가 목표와 기준

- 모든 항목은 **recall ≈ 1**이 목표이고 precision도 중요함(사람이 결과를 검수함).
- 경계선 기준은 놓치지 않는 쪽을 택하고, 정상 소재 오검출은 반드시 확인함.
- 실제 오류에 함께 따라오는 타당한 동반 검출(EXTRA)은 허용함.
- 판정 템플릿은 `AMUZ_TRANSCODED`(블랙 0.2 s, 프리즈 2 s, 무음 1 s, -70 dB) 기준으로 평가함.

## 2. 평가 자료

| 구분 | 내용 | 용도 |
|---|---|---|
| 단위 테스트 | 320×240 합성 샘플, ctest 6개 | 규칙 엔진·검출기 회귀 확인 |
| 생성 실소재 | Xiph 1080p 원본을 1080i 방송형 TS 등으로 인코딩 후 손상 삽입, 75개(정상 `clean_*` 6개 포함), 정답 `labels.json` | 항목별 recall과 동반 검출 확인 |
| 정상 소재 | Xiph 원본 5개, SVT 2022 TS 11개(원본 5종, H.264/HEVC, 6~12 Mbps) | 오검출 확인 |
| 공개 데이터 | FATE 91개, EBU loudness v05, SBD(PlanetEarth 11편 등), BSCV(QHD H.265 12클립, H.264 test 661클립) | 실제 자료로 판정 타당성 확인 |
| 보유 실소재 | ATSC 지상파 녹화 TS 3개(utah-473/479/527, 앞 10 MiB, MPTS), Netflix Open Content 2개(Meridian 4K59.94 12분, Sparks 4K59.94 4분) | 실제 수신 오류·4K 정상 소재 확인 (2026-12-04) |

### 항목별 테스트셋

단위 테스트는 [tests/make_samples.cmake](../tests/make_samples.cmake)의 합성 샘플, 생성 실소재는 `T:\mkjang\dataset\VQA_QC\generated`(정답 `labels.json`)임. (정상)은 검출하지 않아야 하는 오검출 확인용 샘플임.

| 항목 | 단위 테스트 | 생성 실소재 | 공개·보유 데이터 |
|---|---|---|---|
| 4002.001 블랙 | black5, black3, black_noisy, logo | black_2s, black_noisy, black_near_y16(정상), black_with_silence | PlanetEarth(정답 없음, 어두운 소재 확인) |
| 4002.003 프리즈 | freeze_eof, freeze2f, still_gop, still_cut, motion, pulldown | freeze_3s, freeze_2.0s, freeze_3s_2M/1M, freeze_2.5s_2M, freeze_0.5s(정상) | Netflix Meridian·Sparks(텔레시네 정상 소재) |
| 4012 컬러바 | smptebars, smptehdbars, ebubars10 | colorbar_smptehd_head, colorbar_ebu_mid | 없음 |
| 4023 중앙 정렬 | offcenter | offcenter_pillar, letterbox_center(정상) | utah-527 |
| 4022 짧은 장면 | short_scene, short_dark, flash | short{2,4,8}_{0..4} 15개, 어두운 dark{15,30,50}_short{4,8}_{0..2} 18개 | SBD PlanetEarth 11편 |
| 4001.001 매크로블로킹 | macroblock, zerofill | ts_video_zero, ts_video_drop | utah-479/527, BSCV QHD 12클립(원본 12개 포함), BSCV H.264 661클립 |
| 103 디코딩 오류 | corrupt, test_container(페이로드 0) | ts_video_zero, ts_video_drop, 잘림 3종 | FATE 91개, utah 3개 |
| 102 / 102-D 컨테이너 | clean.mp4/mxf/mpg | trunc_ts_70, trunc_mp4_nomoov, trunc_mxf_80 | FATE 91개 |
| 101 라우드니스 | black5 | 전체 | EBU loudness v05 |
| 6001 클리핑 | clip.wav | clip_pcm | EBU 세트(True Peak) |
| 6002 무음 | silence7, silence_left, silence_eof, two_audio, layout_change | silence_3s, silence_left_3s, black_with_silence | 없음 |
| 300.1.x TS 구조 | test_container, pat1s | ts_sync_loss, ts_sync_error, ts_pat_gap, ts_cc_error, ts_pmt_gap, ts_pid_gap | utah 3개 |
| 300.2.x TEI·CRC·PCR·PTS | test_container, pcr200, cbr | ts_tei, ts_pat_crc, ts_pcr_gap, ts_pcr_jitter, ts_pts_gap | utah 3개 |
| 300.3.x PTS/DTS·시작 지연 | test_container | ts_dts_after_pts, ts_dts_back, ts_late_start | 없음 |
| 오검출 확인(정상 소재) | motion, bframes 등 | clean 6개 | Xiph 5개, SVT 2022 11개, Netflix 2개 |

채점은 `tools/check_labels.py`로 함. 상태가 ERROR이고 정답 구간 ±0.5 s와 겹치면 HIT, 정답에 없는 검출은 EXTRA, 경계값 라벨은 `MISS?`로 집계에서 뺌.

## 3. 종합 결과 (2026-12-03 최종 실행)

- **생성 실소재: MISS 0 / EXTRA 13**
- **SVT 2022 정상 소재 11개: 오검출 0건**(무음 6002 3건은 원본 오디오가 무음인 SVT-VIDEO-QUALITY-TEST 계열이라 타당함. forest_lake 2개는 2026-12-04 추가)
- **단위 테스트: 6/6 통과**

EXTRA 13건은 모두 동반 검출이라 타당함.

| 샘플 | EXTRA | 이유 |
|---|---|---|
| ts_sync_error | 103, 4001.001, 300.1.1, 300.1.4 | sync 오류 뒤 디코딩 오류·MB 손상·CC 불연속이 실제로 생김 |
| ts_pat_gap, ts_pmt_gap | 300.1.4 | 테이블 공백 지점의 CC 불연속 |
| trunc_ts_70, trunc_mxf_80 | 103 | 잘린 끝의 디코딩 오류 |
| colorbar_smptehd_head | 4002.003 | 3 s 정지 컬러바 |
| black_2s, black_near_y16, black_with_silence, colorbar_ebu_mid | 4002.003 | 정확히 2.0 s 정지한 블랙·컬러바(판정 "이상" 변경 후 추가) |

## 4. 항목별 평가

| 항목 | 결과 | 비고 |
|---|---|---|
| 4002.001 블랙 | 생성 샘플 전부 검출 | `black_pix_th` 0.02(Y≤20). 노이즈 블랙(Y 14~18) 때문에 Aurora(Y≤16)보다 완화함 |
| 4002.003 프리즈 | 전부 검출. 저비트레이트(1~2 Mbps) 3개, 정확히 2.0 s 프리즈 포함 | GOP 경계로 쪼개진 프리즈 병합. 텔레시네 소재 오검출 수정(5.6) |
| 4012 컬러바 | 전부 검출 | SMPTE HD(RP 219)·EBU |
| 4023 중앙 정렬 | 전부 검출, 레터박스 중앙은 정상 판정 | |
| 4022 짧은 장면 | 생성 33/33(밝은 15 + 어두운 18, 프레임 단위 정확). PlanetEarth 11편 3건(실제 1 + 오검출 2) | 아래 5.1 참고 |
| 4001.001 매크로블로킹 | ts_video_zero, ts_video_drop 검출. 실제 수신 오류 녹화본 utah-527 검출(눈으로 확인) | 실제 소재 1건뿐이라 검증 부족(5.7) |
| 103 디코딩 오류 | 생성 샘플 전부, FATE 91개 판정 타당 | TS 페이로드 0이 4패킷 이상 이어지면 103 추정. 다음 PES 시작 직전의 zero stuffing은 제외(5.7) |
| 102 / 102-D 컨테이너 | 잘림 3종 검출, FATE 판정 타당 | y4m은 방송 컨테이너 밖이라 102 ERROR 유지 |
| 101 라우드니스 | I·LRA·True Peak 모두 EBU Tech 3341/3342 허용오차 안 | |
| 6001 클리핑 / 6002 무음 | 전부 검출 | 채널별 무음과 전 채널 동시 무음 구분 |
| 300.x TS 계열 | 생성 샘플 전부 HIT | sync, PAT/PMT, CC, PID, TEI, CRC, PCR, PTS/DTS, 시작 지연 |
| 4024 지각 화질 | 평가 안 함 | 사용하지 않을 예정(2026-12-03 결정) |

## 5. 주요 개선과 판단 기록

### 5.1 4022 짧은 장면

- 장면 안정성 조건(앞 장면 끝·짧은 샷 내부·뒤 장면 시작 프레임 변화 12 이하)으로 PlanetEarth 오검출을 약 36건에서 5건으로 줄임.
- 어두운 화면은 컷 기준과 플래시 기준을 밝기에 비례해 낮춰 어두운 샘플 18개를 모두 잡음(처음에는 전부 놓침).
- 짧은 샷 첫 화면과 그 뒤 첫 화면의 8x8 구조 상관이 0.7을 넘으면 같은 장면이 이어지는 것으로 보고 제외함. 오검출이 5건에서 2건으로 줄었고 생성 샘플 recall은 그대로임.
- 남은 오검출 2건(01편 번개성 노출 변화, 11편 타임랩스)은 구조 상관으로 구분되지 않아 보류함.

### 5.2 지속 시간 판정 "초과" → "이상"

- recall 우선으로 블랙·프리즈·무음은 길이가 기준값과 정확히 같아도 오류로 판정함. Aurora 템플릿의 "초과"와는 경계값에서만 다름.
- 임계값 0인 항목은 길이 0 구간을 빼려고 "초과"를 유지함.

### 5.3 블랙 `black_pix_th` 튜닝

- PlanetEarth 11편 블랙 검출 수: 0 → 68, 0.01 → 90, 0.015 → 114, 0.02 → 129.
- 0.01은 오검출을 줄이지만 노이즈 블랙과의 여유가 없어 recall 우선으로 0.02를 유지함. 어두운 실소재 오검출은 템플릿별 값으로 조절함.

### 5.4 4001.001 패킷 유실 은닉

- 디코더 오류 창(2 s) 안에서만 직전 프레임과의 차분에도 블록 경계 검사를 함. recall 우선으로 완화 비율 2를 씀.
- 오류 창 밖에서는 물결·MPEG-2 블로킹 오검출 때문에 쓰지 않음.

### 5.5 ffmpeg 교차 검증

- ffmpeg blackdetect/freezedetect/silencedetect 결과와 대조함. 차이는 모두 설명됨: 정확히 2.0 s 프리즈(5.2로 해결), ffmpeg가 노이즈 허용 때문에 freeze_3s를 놓침, 좌채널만 무음은 채널별 판정 차이.

### 5.6 텔레시네 소재 프리즈 오검출 (2026-12-04)

- Meridian(24p 영화를 59.94p로 올린 4K)에서 움직이는 장면이 프리즈 56건으로 잡힘. 같은 프레임이 2~3장씩 반복되어 freezedetect가 1~2프레임 조각을 간격 0으로 계속 내고, GOP 경계용 병합(간격 0.25 s 이내)이 이를 이어 붙였음.
- 병합 전 조각 자체가 0.15 s 이상일 때만 잇도록 고침. Meridian 56 → 7건, Sparks 6 → 4건. 남은 건은 정지 샷, 끝 로고 카드, 블랙 구간 동반 검출이라 타당함. 합성 샘플 `pulldown.ts` 테스트 추가.
- 생성 실소재 MISS 0 / EXTRA 13, SVT·Xiph 정상 소재 결과 변화 없음.

### 5.7 실제 수신 오류 TS (utah ATSC 녹화본, 2026-12-04)

- **utah-473**(정상 수신, TEI 0): 끝의 103은 10 MiB 절단 지점이라 타당함. 300.2.4 PCR 지터 ±38~40 µs는 직접 선형 맞춤으로 확인한 실제 값이라 타당함(허용 ±500 ns).
- **utah-479**(TEI 5 %, CC 319): 103·300.x 검출. vqa가 고르는 비디오(스트림 14)는 정지 그래픽 광고라 은닉(P 프레임 855 MB)이 화면에 거의 안 보임. 4001.001 2건은 디코더 은닉 프레임과 일치함. 다른 프로그램(스트림 13)의 눈에 보이는 손상은 분석 대상이 아니라 4001에 안 잡힘.
- **utah-527**(TEI 2415): 4001.001 0.17~1.5 s 검출, 손상 프레임과 일치함. 실제 전송 오류에서 처음 확인한 HIT임.
- 이 과정에서 고친 버그 3건:
  - MPTS에서 다른 프로그램 오디오까지 분석해 길이가 늘고 시각이 음수가 됨 → 비디오와 같은 프로그램의 오디오만 씀(473 프리즈 오검출 해소).
  - 비트 오류로 일부 패킷만 scrambling 비트가 켜져 D14가 Stop으로 승격, 전 항목 N/A가 됨 → 패킷 절반 이상일 때만 스크램블로 봄(479).
  - 손상 TS는 기본 probesize 5 MB로 시퀀스 헤더를 못 찾음 → 분석·디코드 진단도 50 MB / 20 s로 엶.
- 미결 2건 판정:
  - 473의 103 "PID 0x0031 payload all zero" 추정은 오검출이었음. MPEG-2 비디오 PID에 0 패킷 연속(20~104개)이 11번 있고, 모두 바로 다음 패킷이 PUSI=1이고 PES start code(`000001e0`)로 시작함. PES 끝의 정상 zero stuffing임. 0 구간 안에 PUSI가 없고 다음 PUSI 패킷이 start code로 시작하면 103 추정에서 빼도록 고침. PES 헤더까지 0이 된 손상(구간 안에 PUSI 포함)은 그대로 잡음. 단위 테스트 추가.
  - 527의 4023(left 245 / right 246 / top 21 / bottom 0)은 정검출임. 화면 위쪽 약 21줄이 실제 검정(Y≈0)이고 아래쪽은 영상이 끝까지 차 있어 상하 차이 21 px가 허용치(높이의 1 %, 10.8 px)를 넘음.

### 5.8 BSCV QHD H.265 비트스트림 손상 (2026-12-04)

- 자료: BSCV `QHD_H265.zip`. 4K HEVC 12클립, 각각 손상본(`BSC_h265/NN_2.h265`, 원본보다 2048 B 짧음)과 원본(`GT_h265`)이 있음. raw ES는 지원 포맷이 아니라 `ffmpeg -f hevc -framerate 25 -i x -c copy x.mp4`로 다시 담아 검사함.
- 처음 결과: 손상본 12개 중 4개만 검출(103 3건, 4001 1건), 원본 오검출 0건.
- 놓친 8개 원인: 디코더 오류 없이 화면만 깨짐(PSNR 8~20 dB)이라 103 근거가 없음. 7개는 받지 못한 CTU가 Y=U=V=0(초록 단색)으로 채워짐. 4001은 "4변 중 3변 이상 강한 경계" 조건이라 평평한 초록 영역을 못 봄. 그중 3개(01·02·07)는 휘도 변화로 컷(scdet 12~19)이 되어 4001 검사 자체를 건너뜀.
- 수정: 16×16 블록 전체가 Y·U·V ≤ 2(8비트)이면 깨진 블록으로 봄. 정상 영상에는 없는 값(블랙은 U=V=128)이라 시간 조건 없이 컷 프레임에서도 검사함. 단위 테스트(`zerofill.ts`) 추가.
- 수정 후: 손상본 10/12 검출, 원본 오검출 0건, generated 회귀 MISS 0 / EXTRA 13 그대로.
- 남은 2개: 03은 PSNR 22~25 dB의 미세한 위치 어긋남이라 눈으로도 거의 구분이 안 됨. 11은 1프레임 블록 번짐(비율 3 기준 미달로 추정)임.
- H.264 test_142048(661클립, 저해상도, 오류 영역 마스크 포함, 원본 비트스트림 없음): 같은 방식으로 MP4에 다시 담아 검사함. 마스크상 모든 클립에 손상이 있고, 661/661 검출(103·4001 모두 661). 4001 구간 7,450개 중 5,635개(76%)가 마스크 손상 프레임 ±2 안임. 나머지는 손상 전파 프레임인지 오검출인지 원본이 없어 가리지 못함. 기타 ERROR는 4023 27건, 4022 4건. 손상 없는 클립이 없어 클립 단위 오검출률은 이 자료로 잴 수 없음.

## 6. 한계와 남은 과제

- **4001 실제 전송 오류 소재 부족**: utah-527 1건과 BSCV QHD 12클립·H.264 661클립(5.8)을 확인함. BSCV H.264는 손상 없는 클립이 없어 오검출률 확인에는 못 씀. MPTS는 한 프로그램만 분석하므로 다른 프로그램 손상은 4001 대상이 아님. 추가 후보는 ReTRiEVED(공개 링크 만료, 문의 필요), EPFL-PoliMI·Poly@NYU(메일로 비밀번호 요청), LIVE Mobile(신청서), VQEG HDTV(CDVL 로그인)임. 상세는 [vqa_dataset_survey.md](vqa_dataset_survey.md) 9절.
- **Aurora 정답 대조 부족**: Aurora 리포트가 있는 자료는 PDF 2건뿐임.
- **4022 노출 변화 오검출**: 번개·타임랩스 2건은 현재 방식으로 못 가름.
- **어두운 실소재 블랙 오검출**: 임계값만으로는 줄일 수 없고, PlanetEarth에는 정답 라벨이 없음. 누아르풍 Meridian도 블랙 14건이 나옴.
