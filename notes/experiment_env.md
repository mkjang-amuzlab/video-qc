# 실험 환경과 인수인계

기준일: 2026-11-30. 다른 세션이 이어서 작업할 때 참고용임. 데이터셋 내용과 결과 상세는 [vqa_dataset_survey.md](vqa_dataset_survey.md), 항목별 현황은 [qc_testset_table.md](qc_testset_table.md) 참고.

## 1. 장비와 경로

| 구분 | 위치 | 비고 |
|---|---|---|
| 로컬 PC | Windows 11, 저장소 `D:\dev\VideoQualityAssessment` | ffmpeg·python 있음. 빌드는 하지 않음 |
| 빌드 서버 | `192.168.0.246`, 소스 `/home/mkjang/workspace/dev/vqa` | SSH 키 접속. Docker 이미지 `vqa-dev`에서 빌드·실행 |
| 데이터 (서버) | `/mnt/AI/mkjang/dataset/VQA_QC`, `/mnt/AI/mkjang/dataset/SBD` | 컨테이너에서는 각각 `/data`, `/sbd`로 마운트해서 씀 |
| 데이터 (로컬) | `T:\mkjang\dataset\VQA_QC`, `T:\mkjang\dataset\SBD` | 서버 `/mnt/AI/mkjang/...`와 같은 SMB 공유. 쓰기가 느려서 큰 파일은 서버로 `scp`하는 편이 빠름 |
| 4024 데이터 | `T:\mkjang\VQA\avt-vqdb` | avt-vqdb 432개. 4024는 사용하지 않을 예정(2026-12-03) |

## 2. 빌드와 실행 (`dev.sh`)

`dev.sh`는 소스(`src tests models tools` 등)를 tar로 서버에 보낸 뒤 `vqa-dev` 컨테이너에서 명령을 실행함. Git Bash에서 실행함.

- 빌드 + 단위 테스트(ctest 6개): `./dev.sh`
- 컨테이너 안에서 임의 명령: `./dev.sh <명령>` (작업 폴더 = 프로젝트 루트, 실행 파일은 `build/vqa`)
- 데이터 마운트: `VQA_RUN_ARGS="-v /mnt/AI/mkjang/dataset/VQA_QC:/data -v /mnt/AI/mkjang/dataset/SBD:/sbd" ./dev.sh ...`
- 단방향 동기화라 로컬에서 지운 파일은 서버에 남음.

## 3. 웹 UI

서버에서 `vqa-webui` 컨테이너로 상시 실행 중임. 주소는 `http://192.168.0.246:8091` (8090에서 바꿈).

```
docker run -d --rm --name vqa-webui -u 1000:1000 -v /home/mkjang/workspace/dev/vqa:/src -w /src -p 8091:8090 vqa-dev python3 tools/webui.py
```

`--rm`이라 서버 재부팅이나 `docker stop` 뒤에는 위 명령으로 다시 띄워야 함. 소스를 바꿨으면 `./dev.sh`로 빌드한 뒤 컨테이너를 다시 시작함.

## 4. 생성 실소재 검증 절차

1. 로컬에서 생성: `python tools/make_real_samples.py T:\mkjang\dataset\VQA_QC\xiph_svt T:\mkjang\dataset\VQA_QC\generated`. 이미 있는 파일은 건너뛰고 `labels.json`은 다시 씀.
2. 서버에서 전체 분석과 채점 (반드시 `AMUZ_TRANSCODED` 템플릿):
   ```
   VQA_RUN_ARGS="-v /mnt/AI/mkjang/dataset/VQA_QC:/data" ./dev.sh bash -c 'for f in /data/generated/[!_]*.{ts,mp4,mov,mxf}; do build/vqa $f --template AMUZ_TRANSCODED --out $f.json; done; python3 tools/check_labels.py /data/generated'
   ```
3. `check_labels.py` 판정: 상태가 ERROR이고 인스턴스가 정답 구간 ±0.5 s와 겹치면 HIT. `borderline` 라벨은 `MISS?`로 표시하고 집계에서 뺌. 정답에 없는 검출은 EXTRA.
4. 오검출 확인용 정상 소재: `generated/clean_*` 6개와 `/data/xiph_svt` 5개.

전체 실행은 몇 분 걸리므로 백그라운드로 돌리고, 출력은 `grep -E "MISS|EXTRA"`로 줄여서 봄.

## 5. 현재 상태 (2026-11-30)

- 생성 실소재: **MISS 0 / EXTRA 13**(2026-12-03 "이상" 판정 후). EXTRA는 전부 동반 검출(sync 오류 뒤 103·300.1.x·4001.001, PAT/PMT 공백 뒤 300.1.4, 잘림 끝 103, 컬러바 정지 구간의 프리즈)이라 타당함.
- 최근 커밋
  - `0fd0301` 4022 어두운 화면 컷 검출
  - `5136d40` TS 생성 실소재 5종(300.1.1, 300.2.1~2.4)
  - 103 TS 페이로드 0 검사(ES 패킷 4개 이상 연속 0이면 103 추정)
  - 4001 디코더 오류 창에서 프레임 차분 블록 경계 검사(ts_video_drop 검출). recall 우선으로 완화 비율 2를 씀. 실제 전송 오류 소재로 재확인 필요함
  - 블랙 `pix_th` 0 → 0.02(Y≤20): 인코딩 노이즈 블랙(black_noisy) 검출용. 템플릿 JSON의 `black_pix_th`로 조절함(0이면 Aurora 기준 Y≤16). 어두운 실소재(PlanetEarth 심해 등)는 0.02에서 오검출이 크게 늘어(10편 1분 구간 3→20건) 임계값만으로는 노이즈 블랙과 구분되지 않음. black_near_y16·freeze_0.5s는 규격상 미검출이 맞아 정상 샘플로 다시 라벨함
- 남은 과제
  - **4022 어두운 화면 컷 (2026-12-01 재검토 완료)**: 어두운 짧은 샷 생성 샘플 18개가 전부 MISS였던 것을 고침. 컷 기준 완화(kDarkY 43→80, kDarkMin 2.5→2.0), 플래시 기준 밝기 비례, 어두운 컷이 낀 1프레임 샷 제외, 앞뒤 구조 상관 0.8 초과 제외. 생성 샘플 33/33 검출, PlanetEarth 11편 6건(실제 1 + 오검출 5, 완화 전과 같음). 남은 오검출 5건은 어두운 규칙과 무관한 기존 건임.
  - **2026-12-03 추가**: 짧은 샷 첫 화면과 뒤 첫 화면의 8x8 구조 상관이 0.7 초과면 제외(실제 컷 직후 움직임이 만든 두 번째 컷). 생성 샘플 상관 0.60 이하, 오검출 3건 0.75~0.95. 결과: 생성 MISS 0·EXTRA 9 유지, PlanetEarth 3건(실제 1 + 오검출 2: 01편 1896초 번개성 노출 변화, 11편 1354초 타임랩스 노출 변화, 상관 0.64·-0.03이라 구분 불가). 번개·타임랩스는 구조 상관으로 못 가름.
  - **교차 검증 (2026-12-03)**: EXTRA 9건 재검토(독립 CC 검사·ffmpeg 디코드 오류·정지 컬러바로 전부 타당), ffmpeg blackdetect/freezedetect/silencedetect와 대조(차이는 전부 설명됨: 정확히 2.0 s 프리즈는 엄격한 ">" 규칙으로 미검출(같은 날 "이상"으로 바꿔 해결), ffmpeg는 노이즈 허용 때문에 freeze_3s를 놓침, 좌채널만 무음은 채널별 판정 차이). 저비트레이트 프리즈 샘플(`freeze_3s_2M`, `freeze_3s_1M`, `freeze_2.5s_2M`, make_real_samples.py의 `br` 인자) 3개 모두 검출. 생성 실소재 MISS 0·EXTRA 9 유지.
- **블랙 `black_pix_th` 튜닝 (2026-12-03, 기본값 0.02 유지)**: 값별 PlanetEarth 11편 전체 4002.001 검출 수 0→68, 0.01→90, 0.015→114, 0.02→129. 생성 샘플은 `black_noisy`가 0.01부터 검출(0은 미검출), `black_near_y16` 0건·`black_2s` 1건은 전 구간 동일. 0.01은 오검출 39건을 줄이지만 샘플 노이즈 블랙이 Y 14~18이라 여유가 없어 실제 노이즈 블랙을 놓칠 위험이 있음. recall 우선이라 0.02 유지함. 어두운 실소재 오검출은 임계값으로는 못 줄이고 템플릿별 `black_pix_th`로 조절함. PlanetEarth 검출은 진짜 페이드·암전도 섞여 있어 정답 라벨이 없음.
- **지속 시간 판정 "초과" → "이상" (2026-12-03, recall 우선)**: 블랙·프리즈·무음은 길이가 템플릿 값과 정확히 같아도 오류로 판정함(부동소수 오차 1e-6 허용). 임계값 0인 항목(매크로블록·컬러바 등)은 길이 0 구간을 빼려고 "초과"를 유지함. 정확히 2.0 s 프리즈 샘플 `freeze_2.0s` 추가, 검출됨. 생성 실소재 MISS 0·EXTRA 9→13. 늘어난 4건은 블랙·컬러바가 정확히 2.0 s 정지한 구간의 프리즈 동반 검출(black_2s, black_near_y16, black_with_silence, colorbar_ebu_mid)이라 타당함. SVT 정상 소재 9개는 변화 없음(원본 무음인 SVT-VIDEO-QUALITY-TEST 계열 6002만). Aurora의 "초과" 규격과는 경계값에서만 다름.
- **y4m 102 (2026-12-03, 변경 없음)**: y4m은 102 "형식 불명(매직 바이트 불일치)" ERROR, 나머지 항목 N/A. .txt/.xml과 같은 처리이고 방송 컨테이너(TS/MXF/MOV/MP4) 밖이라 유지함.
- **4001 실제 전송 오류 소재**: 없음. VQEG HDTV 3 재다운로드나 Aurora 리포트가 있는 내부 파일이 필요함. 다운로드는 사용자 확인 후 진행.
  - **4024**: 사용하지 않을 예정(2026-12-03 사용자 결정). 평가 안 함.

## 6. 작업 규칙

- 모든 항목은 recall ≈ 1이 목표이고 precision도 중요함(사람이 검수함). 경계선 기준은 놓치지 않는 쪽을 택하되 정상 소재 오검출은 반드시 확인함. 타당한 동반 검출 EXTRA는 허용함.
- 사용자에게는 한국어로 답하고, 문서는 "~함." 체로 씀.
- 커밋은 요청이 있을 때만 함. 메시지는 파일로 써서 `git commit -F`로 넣고, 끝에 `Co-Authored-By` 줄을 붙임.
- `.claude/`, `dataset/`는 커밋하지 않음.
- 수정은 필요한 부분만 하고, 단위 테스트로 먼저 확인한 뒤 실소재 전체 검증은 마지막에 한 번 돌림.
- bavc/qctools, shupp/video-qc-tools 저장소는 분석하지 않음.
