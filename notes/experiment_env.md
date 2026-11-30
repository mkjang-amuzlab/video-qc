# 실험 환경과 인수인계

기준일: 2026-11-30. 다른 세션이 이어서 작업할 때 참고용임. 데이터셋 내용과 결과 상세는 [vqa_dataset_survey.md](vqa_dataset_survey.md), 항목별 현황은 [qc_testset_table.md](qc_testset_table.md) 참고.

## 1. 장비와 경로

| 구분 | 위치 | 비고 |
|---|---|---|
| 로컬 PC | Windows 11, 저장소 `D:\dev\VideoQualityAssessment` | ffmpeg·python 있음. 빌드는 하지 않음 |
| 빌드 서버 | `192.168.0.246`, 소스 `/home/mkjang/vqa` | SSH 키 접속. Docker 이미지 `vqa-dev`에서 빌드·실행 |
| 데이터 (서버) | `/mnt/AI/mkjang/dataset/VQA_QC`, `/mnt/AI/mkjang/dataset/SBD` | 컨테이너에서는 각각 `/data`, `/sbd`로 마운트해서 씀 |
| 데이터 (로컬) | `T:\mkjang\dataset\VQA_QC`, `T:\mkjang\dataset\SBD` | 서버 `/mnt/AI/mkjang/...`와 같은 SMB 공유. 쓰기가 느려서 큰 파일은 서버로 `scp`하는 편이 빠름 |
| 4024 데이터 | `T:\mkjang\VQA\avt-vqdb` | avt-vqdb 432개. 4024는 보류 중 |

## 2. 빌드와 실행 (`dev.sh`)

`dev.sh`는 소스(`src tests models tools` 등)를 tar로 서버에 보낸 뒤 `vqa-dev` 컨테이너에서 명령을 실행함. Git Bash에서 실행함.

- 빌드 + 단위 테스트(ctest 6개): `./dev.sh`
- 컨테이너 안에서 임의 명령: `./dev.sh <명령>` (작업 폴더 = 프로젝트 루트, 실행 파일은 `build/vqa`)
- 데이터 마운트: `VQA_RUN_ARGS="-v /mnt/AI/mkjang/dataset/VQA_QC:/data -v /mnt/AI/mkjang/dataset/SBD:/sbd" ./dev.sh ...`
- 단방향 동기화라 로컬에서 지운 파일은 서버에 남음.

## 3. 웹 UI

서버에서 `vqa-webui` 컨테이너로 상시 실행 중임. 주소는 `http://192.168.0.246:8091` (8090에서 바꿈).

```
docker run -d --rm --name vqa-webui -u 1000:1000 -v /home/mkjang/vqa:/src -w /src -p 8091:8090 vqa-dev python3 tools/webui.py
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

- 생성 실소재: **MISS 1 / EXTRA 8**. 남은 MISS는 `ts_video_drop.ts`의 4001.001임. EXTRA 8건은 동반 검출(sync 오류 뒤 103·300.1.x, PAT/PMT 공백 뒤 300.1.4, 잘림 끝 103, 컬러바 정지 구간의 프리즈)이라 타당함.
- 최근 커밋
  - `0fd0301` 4022 어두운 화면 컷 검출
  - `5136d40` TS 생성 실소재 5종(300.1.1, 300.2.1~2.4)
  - 103 TS 페이로드 0 검사(ES 패킷 4개 이상 연속 0이면 103 추정)
- 남은 과제
  - **4001.001 ts_video_drop 미검출**: 은닉 처리로 밀린 블록의 경계가 내부 텍스처와 비슷해 경계 비율 검출기로는 안 보임. 진단은 원본 `clean_in_to_tree_1080p50.ts`와 프레임별 차이를 내고 4001 조건별 통과 수를 세는 식으로 했음. 손상 파일은 247프레임, 원본은 250프레임이라 손상 이후 프레임은 정렬이 어긋남에 주의.
  - **4022 어두운 화면 컷**: 기준값(kDarkY 43, kDarkMin 2.5, kDarkPost 5)을 실제 짧은 샷 1개로만 맞춤. 재검토 예정이며 PlanetEarth 오검출 5건 검토도 함께 보류 중임.
  - **4001 실제 전송 오류 소재**: 없음. VQEG HDTV 3 재다운로드나 Aurora 리포트가 있는 내부 파일이 필요함. 다운로드는 사용자 확인 후 진행.
  - **4024**: 보류.

## 6. 작업 규칙

- 사용자에게는 한국어로 답하고, 문서는 "~함." 체로 씀.
- 커밋은 요청이 있을 때만 함. 메시지는 파일로 써서 `git commit -F`로 넣고, 끝에 `Co-Authored-By` 줄을 붙임.
- `.claude/`, `dataset/`는 커밋하지 않음.
- 수정은 필요한 부분만 하고, 단위 테스트로 먼저 확인한 뒤 실소재 전체 검증은 마지막에 한 번 돌림.
- bavc/qctools, shupp/video-qc-tools 저장소는 분석하지 않음.
