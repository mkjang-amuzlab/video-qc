# QC 엔진 코어 (1차 서브시스템) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 파일 하나를 1회 디코딩해 4002.001 블랙, 4002.003 정지, 6002 무음을 Aurora 템플릿(`AMUZ_ORIGIN`, `AMUZ_TRANSCODED`) 기준으로 판정하고 JSON 리포트를 내는 C++ CLI `vqa`를 만듦.

**Architecture:** FFmpeg C API로 영상·오디오를 한 번 디코딩하고, 필터(blackdetect·freezedetect·silencedetect)는 `d=0`으로 검출만 함. 지속 시간 판정은 규칙 엔진이 템플릿 값으로 따로 함(검출과 판정 분리). 규칙 엔진은 FFmpeg에 의존하지 않는 순수 코드라 단위 테스트로 고정함.

**Tech Stack:** C++17, CMake + Ninja, GCC (Docker `vqa-dev` 이미지, Ubuntu 24.04), FFmpeg 9.1 소스 빌드(LGPL, `/opt/ffmpeg`, pkg-config), CTest + assert 기반 테스트(프레임워크 없음).

**Spec:** `check_items_summary.md`(3장 검출과 판정 분리, 4002.001·4002.003·6002, 7·8장), `research_check_items.md`(1.1 템플릿 값, 1.2 Job 59 정답 데이터)

---

## 0. 전체 로드맵 (6개월, 3개월 MVP)

| 트랙 | 1~3개월 (MVP) | 4~6개월 (완성) |
|---|---|---|
| A 엔진·화질 | **이 계획(코어)** → 103 디코딩 오류, 101·102 요약, 4023, 4022, 6001, 4012, 템플릿 JSON 로드, HTML 리포트 | PDF 리포트, 감시 폴더·REST 연동, 성능(스레드 병렬) |
| B 컨테이너·102-D | 300-TS(TR 101 290 P1·P2, 13818 700 ms), 102-D D01~D03·TS·MP4 | HLS, MXF, 102-D 나머지 |
| C 4001·4024 | 4024 UVQ ONNX 변환·CPU 실측(점수 그대로 표시), 4001 방식 조사 | 4001 구현(블록 검출 + 은닉 정보), 4024 "판정/참고 표시만" 옵션 |
| 검증 | Aurora 리포트 이미지 → JSON 변환(AI 추출 + 사람 확인), 합성 샘플 회귀 테스트 | 고객 VM PoC(통계만 반출) |

- 컨테이너 범위: TS, MXF, MP4, HLS만. PS·IMF·HSS·HDS 제외.
- 트랙 B·C는 이 계획이 끝난 뒤 각자 별도 계획으로 씀. 이 문서는 트랙 A의 첫 단계만 상세화함.

## Global Constraints

- 언어 C++17, 빌드 CMake ≥ 3.20 + Ninja. 개발·대상 OS는 Linux. 빌드·테스트는 빌드 서버(192.168.0.246)의 Docker 컨테이너(`Dockerfile`)에서 함. 로컬에서 `./dev.sh`를 실행하면 소스를 서버 `~/vqa`로 보내고 컨테이너 안에서 아래 명령을 돌림.
- 빌드·테스트 명령(모든 작업 공통): `cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build && ctest --test-dir build --output-on-failure`
- FFmpeg는 libav* C API로만 사용함. 이미지의 FFmpeg는 `--enable-gpl` 없이 빌드한 LGPL이라 납품에도 같은 구성을 씀. GPL 전용 필터·코덱(x264 등) 사용 금지. 테스트 샘플의 H.264 인코딩은 OpenH264(`libopenh264`)로 함.
- CPU 전용. GPU 의존 금지.
- 템플릿 값 (판정은 "초과(>)"):
  - `AMUZ_ORIGIN`: 블랙 4000 ms, 정지 6000 ms, 무음 6000 ms / −70 dB
  - `AMUZ_TRANSCODED`: 블랙 200 ms, 정지 2000 ms, 무음 1000 ms / −70 dB
- 검출 필터 값: `blackdetect=d=0:pic_th=0.95:pix_th=0`, `freezedetect=n=-60dB:d=0`(−60 dB는 임시값), `silencedetect=n=<템플릿 dB>dB:d=0:m=1`.
- 시각은 파일 시작(`AVFormatContext::start_time`) 기준 초. 프레임 번호는 `round(t × fps)`(Job 59: 14.447 s × 29.97 → 433).
- 항목당 인스턴스는 최대 100개(`ErrorUntilOccurences 100`), 넘으면 `truncated: true`.
- 외부 라이브러리 추가 금지(JSON은 직접 출력).

## Review Focus

1. **한글·괄호·공백 파일 경로** — 고객 소재 이름이 `캘러웨이(팬츠)_…ts` 형태임. 경로를 그대로 FFmpeg에 넘겨 열려야 함 → Task 5에서 한글·괄호·공백 이름 복사본으로 e2e 테스트.
2. **오디오 또는 영상 스트림이 없는 파일** — 없는 쪽 검사는 건너뛰고 해당 항목은 OK, 크래시 없음 → Task 3에서 영상만 있는 샘플 테스트.
3. **TS 시작 PTS 오프셋** — TS는 PTS가 0이 아님(보통 1.4 s 이상). 리포트 시각이 0 기준이어야 함 → Task 3 샘플이 모두 TS라 자동 검증됨.
4. **파일 끝까지 이어지는 블랙·정지·무음** — 필터가 끝 이벤트를 내지 않음 → 규칙 엔진이 파일 끝에서 닫음. Task 2 단위 테스트 + Task 3·4 끝 구간 샘플.
5. **중간에 깨진 패킷** — 디코딩 오류 패킷이 있어도 중단하지 않고 계속 진행(103 집계는 다음 계획) → Task 3에서 일부 바이트를 덮어쓴 샘플로 확인.

---

## 파일 구조

```
CMakeLists.txt            빌드 정의 (pkg-config로 FFmpeg 찾음)
.gitignore
src/event.h               Interval, Detections
src/tmpl.h/.cpp           Template, builtin_template()
src/rules.h/.cpp          judge(), make_item()
src/analyze.h/.cpp        analyze(): 1회 디코딩 + 필터 + 메타데이터 파싱
src/report.h/.cpp         to_json()
src/main.cpp              CLI
tests/test_rules.cpp      규칙 엔진 단위 테스트
tests/test_analyze.cpp    합성 샘플 검출 테스트
tests/make_samples.cmake  ffmpeg CLI로 합성 샘플 생성
tests/e2e.cmake           vqa 실행 후 JSON 확인
```

---

### Task 1: 프로젝트 골격과 FFmpeg 링크

**Files:**
- Create: `CMakeLists.txt`, `.gitignore`, `src/main.cpp`

**Interfaces:**
- Produces: 타깃 `vqa_core`(정적 라이브러리, 이후 src/*.cpp 추가), `vqa`(실행 파일), CMake 변수 `FFMPEG_EXE`(`find_program(ffmpeg)`).

- [ ] **Step 1:** `git init`, `.gitignore`에 `build/`, `tests/samples/` 추가.
- [ ] **Step 2:** `CMakeLists.txt` 작성. `pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libavfilter libavutil libswresample)`, `enable_testing()`, `-Wall -Wextra`.
- [ ] **Step 3:** `main.cpp`: `vqa --version`이 `vqa 0.1.0 (FFmpeg <av_version_info()>)`를 출력.
- [ ] **Step 4:** 빌드 후 `./dev.sh build/vqa --version` → `9.1` 포함 출력.
- [ ] **Step 5:** Commit `chore: CMake skeleton linking FFmpeg`.

### Task 2: 템플릿과 규칙 엔진

**Files:**
- Create: `src/event.h`, `src/tmpl.h`, `src/tmpl.cpp`, `src/rules.h`, `src/rules.cpp`, `tests/test_rules.cpp`

**Interfaces:**
- Produces:
  ```cpp
  struct Interval { double start; double end; int channel = -1; }; // end < 0: 열린 구간, channel -1: 영상
  struct Detections { std::vector<Interval> black, freeze, silence;
                      double duration = 0; double fps = 0; int audio_channels = 0; };
  struct Template { std::string name; double black_s, freeze_s, silence_s, silence_db; };
  std::optional<Template> builtin_template(std::string_view name);
  struct Instance { double start, end; int channel; };
  struct ItemResult { std::string id, name; std::vector<Instance> instances; bool truncated = false; };
  std::vector<Instance> judge(std::vector<Interval> raw, double min_dur_s, double file_end);
  ItemResult make_item(std::string id, std::string name, std::vector<Instance> inst); // 100개 제한
  ```

- [ ] **Step 1: 실패하는 테스트 작성** (`tests/test_rules.cpp`, `assert` + `main`, Release에서도 assert가 살아 있도록 파일 맨 위 `#undef NDEBUG`)
  ```cpp
  // 초과(>) 판정: 정확히 4.0 s는 오류 아님, 4.001 s는 오류
  assert(judge({{1.0, 5.0}}, 4.0, 10.0).empty());
  assert(judge({{1.0, 5.001}}, 4.0, 10.0).size() == 1);
  // 열린 구간은 파일 끝에서 닫음
  auto r = judge({{3.0, -1}}, 6.0, 10.0);           // 7 s
  assert(r.size() == 1 && r[0].end == 10.0);
  // 시작 시각 순 정렬, 채널 보존
  auto s = judge({{5, 12, 1}, {0, 8, 0}}, 6.0, 20.0);
  assert(s[0].channel == 0 && s[1].channel == 1);
  // 100개 제한
  std::vector<Instance> many(150, Instance{0, 1, -1});
  auto it = make_item("4002.001", "Black", many);
  assert(it.instances.size() == 100 && it.truncated);
  // 템플릿 값
  assert(builtin_template("AMUZ_ORIGIN")->black_s == 4.0);
  assert(builtin_template("AMUZ_TRANSCODED")->freeze_s == 2.0);
  assert(!builtin_template("NOPE"));
  ```
- [ ] **Step 2:** `CMakeLists.txt`에 `add_executable(test_rules …)` + `add_test`. 빌드 → 링크 실패(미정의 심볼) 확인.
- [ ] **Step 3:** `tmpl.cpp`, `rules.cpp` 구현. 값은 Global Constraints 그대로. `judge`는 열린 구간을 `file_end`로 닫고 `end - start > min_dur_s`만 남긴 뒤 `start` 기준 정렬.
- [ ] **Step 4:** 빌드·테스트 → `test_rules` PASS.
- [ ] **Step 5:** Commit `feat: template and rule engine`.

### Task 3: 합성 샘플과 영상 검출 (블랙·정지)

**Files:**
- Create: `tests/make_samples.cmake`, `src/analyze.h`, `src/analyze.cpp`, `tests/test_analyze.cpp`

**Interfaces:**
- Consumes: `Detections`, `Interval`, `Template`(Task 2)
- Produces: `Detections analyze(const std::string& path, const Template& t);` — 열기 실패 시 `std::runtime_error`(메시지에 경로와 FFmpeg 오류 문자열). 샘플 경로는 컴파일 정의 `SAMPLES_DIR`. `make_samples.cmake`는 CTest fixture(`FIXTURES_SETUP samples`)로 테스트 전에 실행됨.

- [ ] **Step 1: 샘플 생성 스크립트.** `make_samples.cmake`는 `FFMPEG_EXE`로 아래를 `tests/samples/`에 만듦(이미 있으면 건너뜀). 공통: 320x240, 30000/1001 fps, H.264, AAC 스테레오 48 kHz, MPEG-TS. 오디오는 따로 정하지 않으면 1 kHz −20 dBFS 사인.

  | 파일 | 영상 | 검증 의도 |
  |---|---|---|
  | `black5.ts` | testsrc 2 s → 검정 5 s → testsrc 2 s | ORIGIN 블랙 1건(약 2.0~7.0 s) |
  | `black3.ts` | testsrc 2 s → 검정 3 s → testsrc 2 s | ORIGIN 0건, TRANSCODED 1건 |
  | `logo.ts` | 검정 배경 + 중앙 흰 사각형 면적 4 % 5 s → 6 % 5 s | 0~5 s만 블랙(7장 5 % 규칙) |
  | `freeze_eof.ts` | testsrc 2 s → `tpad=stop_mode=clone:stop_duration=7` | ORIGIN 정지 1건, 끝 = 파일 끝 |
  | `motion.ts` | testsrc 10 s | 정지 검출 0건(같은 프레임 시작·끝 폐기) |
  | `freeze2f.ts` | testsrc 3 s, `loop=loop=1:size=1:start=30` | 정지 검출 1건(약 2프레임), TRANSCODED 판정 0건 |
  | `video_only.ts` | testsrc 3 s, `-an` | 크래시 없음, `audio_channels == 0` |
  | `corrupt.ts` | `black5.ts` 복사 후 중간 188바이트 × 20개를 0으로 덮음 | 예외 없이 끝까지 진행, 블랙 1건 유지 |

- [ ] **Step 2: 실패하는 테스트 작성** (`tests/test_analyze.cpp`, `near()` 기본 허용 오차 1프레임 = 0.034 s)
  ```cpp
  auto O = *builtin_template("AMUZ_ORIGIN");
  auto T = *builtin_template("AMUZ_TRANSCODED");
  auto d = analyze(S("black5.ts"), O);
  assert(judge(d.black, O.black_s, d.duration).size() == 1);
  assert(near(d.black[0].start, 2.0) && near(d.black[0].end, 7.0));   // TS 오프셋 제거 확인
  assert(near(d.fps, 29.97, 0.01));
  auto b3 = analyze(S("black3.ts"), O);
  assert(judge(b3.black, O.black_s, b3.duration).empty() && judge(b3.black, T.black_s, b3.duration).size() == 1);
  assert(analyze(S("motion.ts"), O).freeze.empty());
  auto f2 = analyze(S("freeze2f.ts"), T);
  assert(f2.freeze.size() == 1 && judge(f2.freeze, T.freeze_s, f2.duration).empty());
  auto f = analyze(S("freeze_eof.ts"), O);
  auto fi = judge(f.freeze, O.freeze_s, f.duration);
  assert(fi.size() == 1 && near(fi[0].end, f.duration));
  auto l = analyze(S("logo.ts"), O);
  assert(l.black.size() == 1 && near(l.black[0].start, 0.0) && near(l.black[0].end, 5.0));
  assert(analyze(S("video_only.ts"), O).audio_channels == 0);
  assert(judge(analyze(S("corrupt.ts"), O).black, O.black_s, 9.0).size() == 1);
  ```
- [ ] **Step 3:** 테스트 실행 → 링크 실패 확인.
- [ ] **Step 4: `analyze` 구현 (영상 부분).**
  - `avformat_open_input` → `avformat_find_stream_info` → `av_find_best_stream`(영상·오디오 각각, 없으면 건너뜀).
  - 영상 필터 그래프: `buffer → blackdetect=… → freezedetect=… → buffersink` (Global Constraints 값).
  - 패킷 루프: 디코딩 오류(`AVERROR_INVALIDDATA` 등)는 무시하고 계속. 끝에서 디코더·필터 flush.
  - buffersink 프레임의 `metadata`에서 `lavfi.black_start`/`lavfi.black_end`, `lavfi.freeze_start`/`lavfi.freeze_end`를 읽어 `start_time` 초를 빼고 `Interval` 생성. 끝이 없는 구간은 `end = -1`.
  - **같은 프레임 폐기 규칙**: `freeze_start`와 `freeze_end`가 같은 출력 프레임에서 나오면 그 이벤트는 버림(d=0에서 움직이는 화면이 내는 1프레임 간격 이벤트). 다른 프레임에서 끝난 것만 정지임.
  - `duration`: `fmt->duration / AV_TIME_BASE`, 없으면 마지막 프레임 시각 + 1프레임. `fps`: `av_guess_frame_rate`.
- [ ] **Step 5:** 빌드·테스트 → `test_analyze` PASS.
- [ ] **Step 6:** Commit `feat: one-pass video analysis (black, freeze)`.

### Task 4: 오디오 무음 검출 (6002)

**Files:**
- Modify: `src/analyze.cpp`, `tests/make_samples.cmake`, `tests/test_analyze.cpp`

**Interfaces:**
- Consumes: `analyze()`(Task 3)
- Produces: `Detections::silence`(채널별 `Interval`, `channel`은 0부터), `Detections::audio_channels`

- [ ] **Step 1: 샘플 추가**

  | 파일 | 오디오 | 검증 의도 |
  |---|---|---|
  | `silence7.ts` | 사인 2 s → `anullsrc` 7 s → 사인 1 s (양 채널) | ORIGIN 채널 0·1 각 1건(약 2.0~9.0 s) |
  | `silence_left.ts` | 왼쪽만 무음 3 s, 오른쪽 사인 | TRANSCODED 채널 0만 1건 |
  | `silence_eof.ts` | 사인 2 s → 무음 2 s(끝까지) | TRANSCODED 1건, 끝 = 파일 끝 |

- [ ] **Step 2: 실패하는 테스트 작성** (AAC 프레임 경계 때문에 오디오 허용 오차는 0.05 s)
  ```cpp
  auto s = analyze(S("silence7.ts"), O);
  auto si = judge(s.silence, O.silence_s, s.duration);
  assert(s.audio_channels == 2 && si.size() == 2 && si[0].channel != si[1].channel);
  assert(near(si[0].start, 2.0, 0.05) && near(si[0].end, 9.0, 0.05));
  auto l = analyze(S("silence_left.ts"), T);
  auto li = judge(l.silence, T.silence_s, l.duration);
  assert(li.size() == 1 && li[0].channel == 0);
  auto e = analyze(S("silence_eof.ts"), T);
  auto ei = judge(e.silence, T.silence_s, e.duration);
  assert(ei.size() == 2 && near(ei[0].end, e.duration, 0.05));   // 양 채널
  ```
- [ ] **Step 3:** 실행 → FAIL 확인.
- [ ] **Step 4: 구현.** 오디오 필터 그래프 `abuffer → silencedetect=n=<t.silence_db>dB:d=0:m=1 → abuffersink`. 메타데이터 키 `lavfi.silence_start.N`/`lavfi.silence_end.N`의 접미사 N을 채널 번호로 파싱(1부터인지 0부터인지 `silence_left.ts`로 확인해 0부터로 맞춤). 시각에서 `start_time`을 뺌.
- [ ] **Step 5:** 빌드·테스트 → 전체 PASS.
- [ ] **Step 6:** Commit `feat: per-channel silence detection`.

### Task 5: JSON 리포트와 CLI

**Files:**
- Create: `src/report.h`, `src/report.cpp`, `tests/e2e.cmake`
- Modify: `src/main.cpp`, `CMakeLists.txt`

**Interfaces:**
- Consumes: `analyze`, `judge`, `make_item`, `builtin_template`
- Produces: `std::string to_json(const std::string& file, const Template& t, const Detections& d, const std::vector<ItemResult>& items);`
  CLI: `vqa <input> [--template AMUZ_ORIGIN|AMUZ_TRANSCODED] [--out report.json]`. 기본 템플릿 `AMUZ_ORIGIN`, `--out` 없으면 stdout. 종료 코드: 분석 완료 0(오류 항목이 있어도 0), 열기 실패·인자 오류 2.

- [ ] **Step 1: 실패하는 e2e 테스트 작성** (`e2e.cmake`, `cmake -P`로 실행)
  - `vqa black5.ts` 출력에 `"id": "4002.001"`, `"status": "ERROR"`, `"start_frame": 60` 포함(2.0 s × 29.97 ≈ 60).
  - `vqa motion.ts` 출력에 `"status": "ERROR"` 없음.
  - `black5.ts`를 `블랙 샘플(팬츠).ts`로 복사해 실행 → 종료 코드 0, `"status": "ERROR"` 포함, `"file"` 값에 한글 이름 그대로.
  - 없는 파일 → 종료 코드 2, stderr에 파일 이름.
  - 알 수 없는 템플릿 이름 → 종료 코드 2.
- [ ] **Step 2:** 실행 → FAIL 확인.
- [ ] **Step 3: 구현.** JSON 형태:
  ```json
  {"file": "...", "template": "AMUZ_ORIGIN", "duration_s": 9.009, "fps": 29.97,
   "items": [{"id": "4002.001", "name": "Black", "status": "ERROR", "truncated": false,
              "instances": [{"start_s": 2.002, "end_s": 7.007, "start_frame": 60, "end_frame": 210,
                             "frames": 150, "channel": null}]}]}
  ```
  항목 순서 4002.001 Black, 4002.003 Freeze, 6002 Silence. 문자열은 `"`·`\`·제어 문자만 이스케이프(한글은 UTF-8 그대로). 무음 인스턴스의 `channel`은 0부터의 정수.
- [ ] **Step 4:** 빌드·테스트 → 전체 PASS.
- [ ] **Step 5: Job 59 대조(수동).** 고객 소재가 없으므로 지금은 생략. 소재를 받으면 `vqa <Job59 파일> --template AMUZ_ORIGIN` 결과를 리포트(정지 14.447 s·433프레임, 무음 15.018~16.000 s)와 비교함.
- [ ] **Step 6:** Commit `feat: JSON report and CLI`.

---

## 이 계획에서 뺀 것 (다음 계획)

- 템플릿 옵션(무음 동반, 블랙 구간 제외, 검사 범위 조건): 현재 두 템플릿 모두 OFF라 넣지 않음. 템플릿 JSON 로드와 함께 추가.
- 6002 "All Channels" 병합 표시: 지금은 채널별 인스턴스. Aurora 리포트 대조 단계에서 추가.
- 103 디코딩 오류 집계, 101·102 요약, HTML 리포트: 트랙 A 다음 계획.
- 성능(스레드 병렬): 1080p 실측 후 판단.
