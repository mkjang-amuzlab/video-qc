# vqa — 파일 기반 영상 QC 엔진

방송용 영상 파일(TS, M2TS, MP4/MOV, MXF, PS, HLS)을 검사해 화질·음질·컨테이너 오류를 JSON/HTML/PDF 리포트로 출력하는 CLI임.
검사 항목 ID는 Aurora QC 템플릿 체계(101, 102, 4002.001 등)를 따름.

- 언어·라이브러리: C++17, FFmpeg 9.1(LGPL 빌드, 소스 빌드), ONNX Runtime 1.22.0(CPU)
- 빌드 환경: Ubuntu 24.04 Docker 이미지(`Dockerfile`)
- 현재 상태: 계획 항목 구현 완료, 합성 샘플 자동 테스트 통과. 실파일 검증·임계값 튜닝 단계임 → [docs/verification.md](docs/verification.md)

## 1. 검사 항목

| ID | 항목 | 비고 |
|---|---|---|
| 101 | 스트림 요약 | 포맷·코덱·색 정보·GOP·Y/C 평균·라우드니스 |
| 102 / 102-D | 빠른 스캔·손상 진단 | 빈 파일, 포맷 불일치, TS PAT/PMT·스크램블·잘림, MP4 moov 누락·잘림, MXF 헤더·잘림(D30/D31), PS 팩 헤더(D40), HLS 플레이리스트(D50). Stop이면 품질 항목 전부 N/A |
| 103 | 디코딩 오류 | 비디오·오디오 디코더 오류, 위치(시각·바이트) 포함 |
| 300.x | TS TR 101 290 1·2순위, DTS/PTS | TS·M2TS만 |
| 4001.001 | 매크로블로킹 | **임시 기준**(16×16 격자, 갑자기 생긴 깨진 블록 영역 ≥ 0.05%) |
| 4002.001 / .003 | 블랙 / 프리즈 | 무음 동반 옵션 |
| 4012 | 컬러바 | SMPTE·EBU |
| 4022 | 짧은 장면 | 기본 8프레임 이하, 플래시 제외 |
| 4023 | 화면 중앙 정렬 | 활성 영역 좌우·상하 차 |
| 4024 | PVQ(지각 화질) | Google UVQ 1.5 ONNX, `--pvq` 지정 시에만 실행. **임시 기준**(3.0점 미만 5% 초과) |
| 6001 | 클리핑 | 채널별 |
| 6002 | 무음 | 채널별 + 전 채널 동시 |

WAV·AVI·MKV는 미지원 포맷으로, 분석 전에 메시지를 출력하고 종료 코드 3으로 종료함.

## 2. 디렉터리 구성

```
src/          엔진 소스
  main.cpp      CLI 진입점, 항목 조립
  probe.*       102 빠른 스캔 / 102-D 손상 진단
  ts_check.*    300.x TS 검사
  analyze.*     디코딩·필터 기반 검출(101, 103, 4001, 4002, 4012, 4022, 4023, 6001, 6002)
  pvq.*         4024 UVQ 추론
  rules.*       구간 판정·병합 공통 규칙
  tmpl.*        템플릿(AMUZ_ORIGIN, AMUZ_TRANSCODED, JSON 파일)
  report.*      JSON / HTML 리포트
tests/        자동 테스트, 합성 샘플 생성 스크립트(make_samples.cmake)
models/       uvq1p5.onnx 와 출처·변환 기록(models/README.md)
tools/        uvq_to_onnx.py (UVQ PyTorch → ONNX 변환, 일회용), webui.py (테스트용 웹 UI)
docs/         검증 현황, 구현 계획, 4001 조사, Aurora 결과 PDF
notes/        검사 항목 정리, 제안서 근거 자료
dev.sh        빌드 서버에서 빌드·테스트 실행
Dockerfile    빌드 이미지(FFmpeg LGPL + ONNX Runtime)
```

## 3. 빌드와 테스트

### 3.1 빌드 서버 사용 (기본 방식)

Windows 개발 PC에서 Git Bash로 실행함. `dev.sh`가 소스를 빌드 서버(기본 `192.168.0.246`, `~/vqa`)로 보낸 뒤, Docker 이미지 안에서 빌드하고 테스트까지 실행함.

```bash
./dev.sh                     # 동기화 + cmake 구성 + 빌드 + ctest 6개
./dev.sh <명령>               # 컨테이너 안에서 임의 명령 실행 (작업 폴더 = 프로젝트 루트)
```

- 전제: 빌드 서버에 SSH 키 접속이 가능하고 Docker가 설치되어 있어야 함.
- 환경 변수 `VQA_HOST`, `VQA_DIR`, `VQA_IMAGE`로 서버·폴더·이미지 이름을 바꿀 수 있음.
- 동기화 대상은 `Dockerfile`, `CMakeLists.txt`, `src`, `tests`, `models`뿐임. 로컬에서 지운 파일은 서버에 남음.
- 첫 실행 시 FFmpeg 소스 빌드 때문에 이미지 생성에 시간이 걸림. 이후에는 캐시를 사용함.

### 3.2 Docker가 있는 Linux에서 직접 빌드

```bash
docker build -t vqa-dev .
docker run --rm -u $(id -u):$(id -g) -v $PWD:/src vqa-dev \
  bash -c 'cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build && ctest --test-dir build --output-on-failure'
```

Docker 없이 빌드하려면 `Dockerfile`과 같이 FFmpeg(`/opt/ffmpeg`, pkg-config 등록)와 ONNX Runtime(`/opt/onnxruntime`)을 설치해야 함.

### 3.3 테스트 구성

| ctest 이름 | 내용 |
|---|---|
| rules | 구간 판정·병합 규칙 단위 테스트 |
| make_samples | ffmpeg로 합성 샘플 생성(`tests/samples/`, 이미 있는 파일은 건너뜀) |
| analyze | 품질 검출 항목(블랙·프리즈·컬러바·매크로블로킹 등) |
| e2e | `vqa` CLI 실행, JSON 출력·종료 코드 확인 |
| container | 102/102-D, 300.x (파일을 일부러 손상시켜 검사) |
| pvq | 4024 판정 규칙 + 실제 모델 스모크 테스트(모델 없으면 건너뜀) |

합성 샘플 정의를 바꾼 경우 서버의 기존 파일을 지워야 다시 생성됨: `ssh 192.168.0.246 "rm vqa/tests/samples/<파일>"`.

## 4. 실행

```
vqa <input> [--template AMUZ_ORIGIN|AMUZ_TRANSCODED|<file.json>] [--out report.json] [--html report.html] [--pdf report.pdf] [--pvq <model_dir>] [--progress]
vqa --version
```

| 옵션 | 설명 |
|---|---|
| `<input>` | 검사할 파일. HLS는 `.m3u8` 경로 |
| `--template` | 판정 기준. 기본 `AMUZ_ORIGIN`(원본 소재), `AMUZ_TRANSCODED`(트랜스코딩본), 또는 JSON 파일 |
| `--out` | JSON 리포트 파일. 생략 시 표준 출력 |
| `--html` | HTML 리포트 파일 |
| `--pdf` | PDF 리포트 파일. HTML과 같은 내용을 WeasyPrint로 변환함(`weasyprint`, `fonts-noto-cjk` 필요. 개발 이미지에 포함됨) |
| `--pvq` | 4024 PVQ 실행, 모델 폴더(`models`) 지정. 샘플 프레임당 CPU 약 1 s가 걸려 기본은 꺼져 있음 |
| `--progress` | 진행률을 stderr에 `progress <ts\|analyze\|pvq> <퍼센트>` 줄로 출력함(읽은 바이트 / 파일 크기 기준). 웹 UI가 사용함 |

빌드 서버에서의 실행 예:

```bash
./dev.sh build/vqa real/sample.ts --out real/sample.json --html real/sample.html
./dev.sh build/vqa real/sample.ts --template AMUZ_TRANSCODED --pvq models --out real/sample.json
```

검사할 파일은 서버의 `~/vqa/` 아래에 미리 복사해 둬야 함(`scp sample.ts 192.168.0.246:vqa/real/`).

### 4.1 종료 코드

| 코드 | 의미 |
|---|---|
| 0 | 리포트 작성 완료(오류 검출 여부와 무관) |
| 2 | 사용법 오류, 입출력 실패, 리포트 쓰기 실패 |
| 3 | 미지원 포맷(WAV, AVI, MKV) |

### 4.2 템플릿 JSON

내장 `AMUZ_ORIGIN` 값 위에 지정한 키만 덮어씀. 평면 JSON(중첩 없음)만 지원하며, 모르는 키는 오류로 처리함.

```json
{
  "name": "MY_TEMPLATE",
  "black_s": 4.0,
  "freeze_s": 6.0,
  "silence_s": 6.0,
  "silence_db": -70,
  "short_scene_frames": 8,
  "mb_area_pct": 0.05,
  "center_tol": 0.01,
  "clip_dbfs": -0.1,
  "clip_samples": 3,
  "black_with_silence": false,
  "freeze_with_silence": false
}
```

| 키 | 항목 | 의미 |
|---|---|---|
| black_s / freeze_s / silence_s | 4002.001 / 4002.003 / 6002 | 이 시간(초) 이상 지속되면 오류 |
| silence_db | 6002 | 무음 판정 레벨(dB) |
| short_scene_frames | 4022 | 컷 간격이 이 프레임 수 이하면 오류 |
| mb_area_pct | 4001 | 깨진 블록 영역이 화면의 이 % 이상이면 오류 |
| center_tol | 4023 | 좌우·상하 여백 차 허용 비율 |
| clip_dbfs / clip_samples | 6001 | 이 레벨 이상이 이 샘플 수 이상 연속되면 클리핑 |
| black_with_silence / freeze_with_silence | 4002.001 / .003 | 무음이 동반된 구간만 오류로 봄 |

### 4.3 템플릿 값 설정 가이드

#### 내장 템플릿 기본값

| 키 | AMUZ_ORIGIN | AMUZ_TRANSCODED | 단위 |
|---|---|---|---|
| black_s | 4.0 | 0.2 | 초 |
| freeze_s | 6.0 | 2.0 | 초 |
| silence_s | 6.0 | 1.0 | 초 |
| silence_db | -70 | -70 | dB |
| short_scene_frames | 8 | 8 | 프레임 |
| mb_area_pct | 0.05 | 0.05 | % (0.05 = 화면의 0.05%) |
| center_tol | 0.01 | 0.01 | 비율 (0.01 = 1%) |
| clip_dbfs | -0.1 | -0.1 | dBFS |
| clip_samples | 3 | 3 | 샘플 |
| black_with_silence / freeze_with_silence | false | false | - |

JSON 파일은 항상 `AMUZ_ORIGIN` 위에 덮어씀. 트랜스코딩본 기준에서 일부만 바꾸려면 위 표의 TRANSCODED 값을 JSON에 함께 적어야 함.

#### 키별 설정 방법

| 키 | 판정 방식 | 값을 올리면 | 값을 내리면 | 설정 팁 |
|---|---|---|---|---|
| black_s / freeze_s / silence_s | 구간 길이가 값을 **초과**해야 오류(같으면 OK) | 짧은 구간 무시, 검출 감소 | 짧은 구간도 오류, 검출 증가 | 원본 소재는 연출상 블랙·무음이 있어 길게, 트랜스코딩본은 원본에 없던 구간을 잡도록 짧게 둠 |
| silence_db | 모든 샘플이 이 레벨 이하일 때 무음(ffmpeg silencedetect `n`) | 작은 잡음도 무음으로 봄, 검출 증가 | 완전 무음에 가까워야 무음, 검출 감소 | -70 dB는 디지털 무음에 가까움. 배경 잡음이 있는 무음을 잡으려면 -60 ~ -50 |
| short_scene_frames | 컷 간격이 이 프레임 수 **이하**면 오류. 짧은 장면 앞뒤 화면이 같으면(플래시) 제외 | 더 긴 장면까지 오류, 검출 증가 | 아주 짧은 장면만 오류 | 29.97 fps에서 8프레임 ≈ 0.27 s |
| mb_area_pct | 한 프레임의 깨진 블록 연결 영역 중 최대 영역이 화면의 이 % 이상이면 오류 | 큰 손상만 오류 | 작은 손상도 오류, 오검출 위험 증가 | 16×16 블록(256 px) 기준. 1080p에서 0.05% ≈ 1037 px ≈ 블록 5개, SD(720×576)에서 0.05% ≈ 207 px → 블록 1개로도 오류 |
| center_tol | 활성 영역 좌우 여백 차가 `폭 × 값`, 상하 여백 차가 `높이 × 값` 이하면 정상 | 치우침 허용 범위 확대 | 몇 픽셀 차이도 오류 | 1920 폭에서 0.01 ≈ 19 px |
| clip_dbfs | 샘플 절댓값이 `10^(값/20)`(선형) 이상이면 고레벨 | 0에 가까울수록 진짜 풀스케일만 | 더 낮은 레벨도 고레벨로 봄 | -0.1 dBFS ≈ 풀스케일의 98.9% |
| clip_samples | 고레벨 샘플이 채널별로 이 개수 이상 연속되면 클리핑 | 긴 클리핑만 오류 | 순간 피크도 오류 | 48 kHz에서 3샘플 ≈ 0.06 ms. 같은 값이 이 개수 이상 이어지면 "클리핑 의심"으로 표기 |
| black_with_silence / freeze_with_silence | true면 블랙/프리즈 구간 중 전 채널이 동시에 무음인 부분만 오류 | - | - | 켜면 무음 검출의 최소 길이 제한이 풀려 짧은 무음도 겹침 판정에 사용됨. 오디오가 없는 파일에서는 무시됨 |

#### 템플릿에 없는 고정값

아래 값은 코드에 고정되어 있어 바꾸려면 소스를 수정하고 다시 빌드해야 함. 위치는 [docs/verification.md](docs/verification.md) 3.2절 참고.

| 항목 | 값 | 위치 |
|---|---|---|
| 4002.001 블랙 판정 | blackdetect `pic_th=0.95`, `pix_th=0` | `src/analyze.cpp` |
| 4002.003 프리즈 판정 | freezedetect `n=-60dB` | `src/analyze.cpp` |
| 4002.003 짧은 프리즈 판정 | 32x32 루마 평균 차이 `kRepMot` 0.25, `kMoveMot` 0.75, `kExact` 0.02, 반복 간격 11~25프레임 3회는 자연 반복으로 제외 | `src/analyze.cpp` |
| 4001 블록 판정 | `kEdgeMin` 10, `kEdgeRatio` 3, `kEdgeRatioErr` 2, `kErrWindowS` 2 s, 4변 중 3변 | `src/analyze.cpp` |
| 4024 PVQ 판정 | 3.0점 미만 샘플 5% 초과(전체 또는 10 s 구간) | `src/pvq.cpp`, `src/pvq.h` |

#### 값 조정 절차

1. 기준이 될 내장 템플릿의 값을 JSON으로 옮겨 적음(위 예시 참고). `name`은 리포트의 `template`에 그대로 표시됨.
2. 바꿀 키만 수정함. 모르는 키나 중첩 객체가 있으면 실행 시 오류로 종료함.
3. 같은 파일을 기존 템플릿과 새 템플릿으로 각각 실행해 결과를 비교함.

   ```bash
   ./dev.sh build/vqa real/sample.ts --out real/base.json
   ./dev.sh build/vqa real/sample.ts --template real/my.json --out real/my.json.out
   ```

4. 오검출·미검출이 줄었는지 항목 ID별 `instances`로 확인함. 시간 기준 값(`*_s`)은 리포트의 `start_s`/`end_s` 차이를 보고 정하면 됨.

### 4.4 리포트

`--out`(생략 시 표준 출력)은 JSON, `--html`은 HTML, `--pdf`는 PDF로 같은 결과를 출력함. JSON·HTML은 UTF-8임.

#### JSON 예시

합성 샘플 `tests/samples/black5.ts`(2.0~7.0 s 블랙)를 기본 템플릿으로 검사한 실제 출력임. 일부 항목은 `…`로 줄임.

```json
{
  "file": "tests/samples/black5.ts",
  "template": "AMUZ_ORIGIN",
  "duration_s": 9.009,
  "fps": 29.970,
  "items": [
    {"id": "102", "name": "Quick_Scan", "status": "OK", "truncated": false, "instances": []},
    {"id": "4002.001", "name": "Black", "status": "ERROR", "truncated": false, "instances": [
      {"start_s": 2.002, "end_s": 7.007, "start_frame": 60, "end_frame": 210, "frames": 150, "channel": null}
    ]},
    {"id": "4024", "name": "Perceptual Video Quality", "status": "N/A", "truncated": false, "instances": []},
    {"id": "300.1.3", "name": "PAT_error", "status": "ERROR", "truncated": false, "instances": [
      {"start_s": 2.369, "end_s": 2.526, "start_frame": 71, "end_frame": 76, "frames": 5, "channel": null, "pos": 99452, "note": "PAT absent 700 ms"},
      …
    ]},
    …
  ],
  "sections": [
    {"id": "102-D", "title": "재생 불가 진단", "rows": [["format", "ts"], ["result", "ok"]]},
    {"id": "101", "title": "Stream Summary", "rows": [["format", "MPEG-TS (MPEG-2 Transport Stream)"], ["bit_rate", "289 kb/s"], ["stream 0", "h264 Constrained Baseline, 320x240, 29.970 fps, yuv420p, …"], ["stream 1", "aac LC, 63 kb/s, 48000 Hz, stereo"], ["luma_avg", "154.0 mV"], ["chroma_avg", "Cb 2.2 mV, Cr -3.1 mV"], ["gop", "60..150"], ["loudness 1", "-21.073 LUFS, LRA 0.000 LU, true peak -20.1 dBTP"]]},
    {"id": "300", "title": "TS", "rows": [["packet_size", "188"], ["packets", "1736"], ["pcr_pid", "0x0100"], ["cbr", "no"], ["300.2.4", "N/A: not CBR (no null packets)"]]}
  ]
}
```

#### 최상위 필드

| 필드 | 내용 |
|---|---|
| `file` | 입력 경로(명령줄에 준 그대로) |
| `template` | 사용한 템플릿 이름(JSON 파일이면 그 안의 `name`) |
| `duration_s` | 파일 길이(초) |
| `fps` | 비디오 프레임률. 비디오가 없으면 0 |
| `items` | 검사 항목 결과 목록 |
| `sections` | 항목 판정과 별개인 정보 표 목록 |

#### `items[]`

| 필드 | 내용 |
|---|---|
| `id` / `name` | 항목 ID와 이름(1절 표 참고) |
| `status` | `OK`(검출 없음), `ERROR`(1건 이상 검출), `N/A`(검사하지 않음) |
| `truncated` | 검출이 100건을 넘어 앞 100건만 담았으면 `true` |
| `instances` | 검출 구간 목록. `OK`·`N/A`면 빈 배열 |

`N/A`가 되는 경우: 102 결과가 Stop(품질 항목 전부), `--pvq` 미지정·PVQ 분석 미완료(4024), CBR이 아닌 TS(300.2.4), TS sync를 찾지 못함(300.x 전부), 해당 스트림 없음(예: 오디오 없는 파일의 6001·6002).

#### `instances[]`

| 필드 | 내용 |
|---|---|
| `start_s` / `end_s` | 구간 시작·끝(초). 파일 시작 기준이며 TS 시작 오프셋은 빼서 0부터 셈. 파일 끝까지 이어지면 `end_s` = `duration_s` |
| `start_frame` / `end_frame` / `frames` | `start_s`·`end_s` × `fps`를 반올림한 프레임 번호와 그 차이 |
| `channel` | 오디오 채널 번호(0부터, 여러 오디오 스트림은 이어서 번호 매김). `"all"`은 전 채널 동시, `null`은 비디오·컨테이너 항목 |
| `pos` | 파일 바이트 위치(알 수 있을 때만) |
| `note` | 부가 설명(예: `PAT absent 700 ms`, 4022 `5 frames`, 4023 여백 값, 4024 평균 점수) |

#### `sections[]`

각 섹션은 `id`, `title`, `rows`(`[키, 값]` 문자열 쌍 목록)로 구성됨.

| id | 내용 |
|---|---|
| `102-D` | `format`(판별한 컨테이너), `result`(`ok` / `warn` / `partial` / `stop`), 이어서 진단 코드별 행(예: `["D31", "MXF 잘림: … [partial] @12345"]`, `@` 뒤는 바이트 위치) |
| `101` | 컨테이너 형식·비트레이트, 스트림별 코덱·해상도·색 정보, `luma_avg`·`chroma_avg`(mV), `gop`(최소..최대 프레임), 오디오 스트림별 `loudness N` |
| `300` | TS일 때만. 패킷 크기·개수, PCR PID, CBR 여부, N/A 사유 |
| `4024` | `--pvq` 지정 시만. `samples`(샘플 수), `mean_score`·`min_score`(1~5점), 중단 시 `status: 미완료 (<오류>)` |

#### HTML

외부 파일·스크립트 없는 단일 페이지이며 Job Report 형식을 따름. 출력 순서는 다음과 같음.

1. Status(오류 없으면 `Completed` 초록, 있으면 `Completed, with Errors` 빨강)와 Input Parameters(시작·종료 시각, 소요 시간, 파일명·크기, 컨테이너, 템플릿, 길이·fps)
2. Test Summary: 항목별 ID·이름·클립 대비 비율·상태. 300.x는 `300 Container Syntax Tests` 한 줄로 묶음
3. 섹션 박스(102-D, 101, 300)
4. Measurement Results: `--pvq` 지정 시 PVQ 점수 꺾은선(기준선 3점)과 분포 히스토그램(SVG)
5. Analysis Summary: 오류 항목별 건수와 범위(영상은 프레임, 오디오는 초 단위)
6. Analysis Details: 항목별 규칙 설명(템플릿 기준값 포함)과 검출 표(시작 시각·프레임·TCR, 지속 프레임, 종료 시각, 채널, 설명)
7. Template Information: 적용 템플릿 값

상태는 OK 초록, ERROR 빨강, N/A 회색으로 표시함. 썸네일은 출력하지 않음. PDF는 이 HTML을 A4로 인쇄한 것이며 박스·표 행이 페이지 사이에서 잘리지 않게 함. 예시는 `notes/black5.html`·`.pdf`(`--pvq` 포함), `notes/silence7.html`·`.pdf`에 있음.

### 4.5 테스트용 웹 UI

`tools/webui.py`는 서버 폴더의 파일을 골라 vqa를 실행하고 리포트(HTML/PDF/JSON)와 실행 이력을 보여주는 웹 페이지임. Python 표준 라이브러리만 사용함. 빌드(`./dev.sh`)를 먼저 마친 뒤 아래처럼 빌드 서버 컨테이너에서 백그라운드로 띄움.

```
VQA_RUN_ARGS="-d --name vqa-webui -p 8090:8090" ./dev.sh python3 tools/webui.py
```

- 접속: `http://192.168.0.246:8090/` (내부망의 다른 PC에서도 접속됨. 8080은 서버에서 이미 사용 중)
- 종료: `ssh 192.168.0.246 docker rm -f vqa-webui`
- 파일 목록: `tests/samples`, `real`, `uploads` 아래 영상 파일. "업로드"로 PC의 파일을 `uploads/`에 올릴 수 있음(같은 이름은 거부, 확장자 제한). 다른 폴더는 인자로 지정함(`python3 tools/webui.py --port 8090 폴더1 폴더2`, 프로젝트 루트 기준이며 컨테이너에 마운트된 경로만 가능함).
- 파라미터: 템플릿/프리셋을 고르면 그 값이 입력란에 채워지고, 각 항목 아래에 설명이 표시됨. 바꾼 값이 있으면 실행 폴더에 `template.json`(이름 `<템플릿> 수정`)을 만들어 `--template`으로 넘김. 이력에는 바꾼 값만 표시됨.
- 프리셋: 이름을 적고 "파라미터 저장"을 누르면 현재 값이 `build/webui_presets/<이름>.json`(vqa 템플릿 JSON 형식)으로 저장되어 템플릿 목록에 추가됨. 같은 이름이면 덮어씀. 저장된 프리셋 목록에서 JSON 내려받기·삭제가 가능함.
- 실행: 파일을 여러 개 선택하면 파일마다 작업이 대기열에 들어가 차례로 실행됨. 이력 표가 2초마다 갱신되며 실행 중인 파일은 단계별 진행률(TS 검사 / 디코딩 분석 / PVQ / 미리보기 생성)이 표시됨. 대기·실행 중인 작업은 "취소", 끝난 작업은 "삭제"(실행 폴더 삭제)할 수 있음.
- 이력: 검색어(파일·템플릿)와 결과(정상/오류/실패·취소/실행 중)로 거를 수 있음. 2개 이상 체크하고 "선택 항목 비교"를 누르면 항목별 상태·건수를 나란히 보여주고 다른 항목을 강조함.
- 재생: 이력의 "재생"을 누르면 리포트 재생 페이지가 열림. 검출 항목의 발생 구간(썸네일 포함)이나 영상 아래 타임라인 마커를 누르면 그 시각으로 이동해 재생됨. "구간 반복"을 켜면 마지막으로 누른 구간을 반복함. 프레임 이동은 버튼 또는 `,` `.` 키, 스페이스는 재생/정지. 오디오 파형을 누르면 그 위치로 이동함. 영상은 분석 후 ffmpeg로 만든 480p 미리보기(`preview.mp4`, OpenH264+AAC)임.
- 실행 결과: `build/webui_runs/<시작시각>/`에 `report.*`, `preview.mp4`, `wave.jpg`, `thumbs/`(발생 시각 썸네일, 최대 100장), `meta.json`으로 저장되며 목록 화면의 이력이 됨.
- 작업자 1개가 대기열을 처리하며 진행 상태는 메모리에만 있으므로 서버를 재시작하면 남은 작업은 "중단됨"으로 표시됨. 인증이 없으므로 내부망 테스트 용도로만 사용함. 시각은 한국 시간(Dockerfile `TZ=Asia/Seoul`)으로 표시됨.

## 5. 라이선스 메모

- FFmpeg는 `--enable-gpl` 없이 LGPL로 빌드함. 테스트 샘플의 H.264 인코딩은 x264(GPL) 대신 OpenH264(BSD)를 사용함.
- ONNX Runtime은 MIT 라이선스임. Microsoft 공식 NuGet 패키지에서 sha256을 고정해 받음.
- `models/uvq1p5.onnx`는 Google UVQ(Apache-2.0)에서 변환한 것임. 출처와 검증 내역은 [models/README.md](models/README.md)에 있음.

## 6. 관련 문서

- [docs/verification.md](docs/verification.md): 항목별 검증 현황, 임시 기준, 실파일 검증 절차, 튜닝 위치, 결정 필요 사항
- [docs/research/4001-macroblocking-methods.md](docs/research/4001-macroblocking-methods.md): 매크로블로킹 검출 방법 조사
- [docs/superpowers/plans/](docs/superpowers/plans/): 구현 계획 문서
- [notes/research_check_items.md](notes/research_check_items.md): 검사 항목 조사(102-D 코드 정의 포함)
- [notes/qc_verification_report.md](notes/qc_verification_report.md): QC 전 항목 검증 보고서(데이터셋별 결과)
- [notes/short_freeze_verification.md](notes/short_freeze_verification.md): 짧은 프리즈 검증 보고서
- [notes/evaluation_summary.md](notes/evaluation_summary.md): 평가 경위와 상세 수치
