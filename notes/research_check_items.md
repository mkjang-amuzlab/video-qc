# 영상 품질 검사 항목별 기술 조사

- 작성일: 2026-11-26
- 대상: `check_items.txt`의 10개 항목 (Aurora 템플릿 `AMUZ_ORIGIN` 기준) + 범위 확정으로 추가된 4022/4023/6001
- 확정 범위는 **[8. 확정 범위](#8-확정-범위-2026-11-26)** 참고 (아래 본문의 "확인 필요" 표현보다 8장이 우선)
- 참고 자료: `docs/IMG_6847~6853.jpg` (Aurora 템플릿 설정 화면), `docs/*.pdf` (Aurora Job Report 2건)

---

## 0. 요약

| ID | 항목 | 핵심 기술 | 1차 구현 수단 | 난이도 |
|---|---|---|---|---|
| 101 | Stream Summary | 메타데이터 수집 | ffprobe + MediaInfo + ffmpeg(signalstats/ebur128) | 하 |
| 102 | Quick Scan | 헤더/구조 사전 검사 | ffprobe(probe only) + TS 패킷 샘플 검사 | 하 |
| 102-D | 재생 불가 진단 (추가) | 매직 바이트 + 형식별 구조로 원인 코드 판정 | 300 TS 파서 + MP4 박스 파서 재사용 | 중 |
| 103 | Video Decode Check | 전체 디코딩 + 에러 로그 | `ffmpeg -err_detect ... -f null` / libavcodec C API | 하~중 |
| 300 | Containers | TR 101 290, ISO 13818-1 | **자체 TS 파서(C++)** + TSDuck 교차검증 | 중~상 |
| 4001.001 | Macroblocking | 블록 경계 불연속(국소) + 디코더 은닉 정보 | 자체 C++ 알고리즘 (+ffmpeg `blockdetect` 보조) | **상** |
| 4002.001 | Black Frames | 휘도 임계 + 픽셀 비율 | ffmpeg `blackdetect` | 하 |
| 4002.003 | Freeze Frames | 프레임 간 차이(MAFD) | ffmpeg `freezedetect` | 하 |
| 4012 | Color Bar | 수직 띠 패턴 매칭 (+1kHz 톤) | 자체 C++ 알고리즘 + Goertzel | 중 |
| 4024 | PVQ | No-reference VQA (딥러닝) | **Google UVQ (Apache-2.0, CPU)** + VMAF 기반 자체 보정 | **상** |
| 4022 | Short Scene (추가) | 장면 전환 검출 → 짧은 샷 길이 판정 | ffmpeg `scdet` (PySceneDetect는 개발 중 대조용) | 중 |
| 4023 | Not Centered (추가) | 검정 여백(레터박스/필러박스) 좌우·상하 비대칭 | ffmpeg `cropdetect` | 하~중 |
| 6001 | Audio Clipping (추가) | 풀스케일 연속 샘플 검출 | 자체 C++ + ffmpeg `astats`(보조) | 하~중 |
| 6002 | Audio Silence | 레벨 임계 + 지속시간 | ffmpeg `silencedetect` (채널별) | 하 |

핵심 결론
1. **6개 항목(101/102/103/4002.001/4002.003/6002)은 FFmpeg 표준 필터로 거의 그대로 대응**된다. 로컬 ffmpeg 6.1.1에 `blackdetect`, `freezedetect`, `silencedetect`, `blockdetect`, `signalstats`, `ebur128`, `astats`, `idet` 모두 포함되어 있음을 확인했다.
2. **300(TS)는 자체 파서 구현을 권장**한다. TS는 188바이트 고정 패킷이라 파싱이 단순하고, Aurora처럼 "어느 PID에서 몇 초 지점에 어떤 규칙 위반" 형태로 보고하려면 직접 구현이 가장 통제하기 쉽다. TSDuck은 교차검증용으로 쓴다.
3. **4001(매크로블록)과 4024(PVQ)는 Aurora 알고리즘이 비공개(Tektronix 독자 기술)** 라서 동일 결과를 낼 수 없다. **Aurora 정답 데이터는 확보할 수 없으므로**, 손상 위치를 알고 만든 합성 데이터(4001)와 VMAF 기준 열화 데이터(4024)로 자체 기준을 세워 임계값을 정한다. Aurora와 수치가 똑같을 것을 목표로 하지 않는다.
4. 구조적으로는 **"디코딩 1회 → 프레임별 특징값 시계열 → 템플릿 규칙 엔진"** 형태가 효율적이다. 항목마다 파일을 따로 디코딩하면 시간이 항목 수만큼 늘어난다.

---

## 1. 참고 자료에서 확인한 사실

### 1.1 현재 템플릿 설정값 (스크린샷 기준, check_items.txt와 일치)

| ID | 설정 |
|---|---|
| 4001.001 | Single Macroblock 0.05 (% of frame), Consecutive Frames 1 |
| 4002.001 | 4000 ms, Black level tolerance 0 %, Ignore failures 5 % of picture area, Audio silence 조건 OFF, Ignore VANC OFF |
| 4002.003 | 6000 ms, Audio silence OFF, Ignore when black OFF, Analog freeze OFF |
| 4012 | Duration 1 Frames, Test tone 조건 OFF |
| 4024 | Program: 3점 / 5 %, Short-term: 3점 / 5 % / 10초, Dump PVQ Data OFF |
| 6002 | -70 dB, 6.0 s, 채널 `*`, 서비스 번호 1,2 (service type Any) |

### 1.2 Aurora 리포트에서 확인한 사항
- 장비: **Tektronix Aurora Pro 6.7.13** (현재는 Telestream 소유 제품군). 코어 3~4개, GPU 0개로 16초 TS 파일을 10~21초에 처리.
- 소재 특성: **MPEG-TS, H.264 High@L4/4.1, 1920x1080, 29.97p, 6 Mbps CBR, GOP 15, AAC-LC 스테레오 48 kHz (ADTS)**. 광고 소재(15초)로 보인다.
- 리포트의 템플릿 값은 현재와 다르다 (과거 버전):
  - Job 59 (`amuz_origin`, 2021): Black 100, Freeze 100 (+무음 조건), Silence 1.0 s
  - Job 3009 (`AMUZ_TRANSCODED`, 2023): Black 200, Freeze 2000, Silence 1.0 s, 그리고 **4022(Subliminal/Short Scene), 4023(Active Picture Not Centered), 6001(Audio Clipping)** 이 추가로 포함됨 → check_items.txt에는 없음.
- 실제 검출 사례 (Job 59) — 구현 검증용으로 좋은 정답 데이터:
  - `4002.003 Freeze`: 프레임 433~448 (14.447 s~14.948 s), 16 프레임
  - `6002 Silence`: 15.018 s~16.000 s, All Channels
  - `1000.1025` (300번 하위): "Stream does not start within 700 ms of PMT start" — AAC PID 0x1F42, 실제 717.481 ms, **ISO/IEC 13818-4 §2.4.4.8** 근거. 즉 300번은 TR 101 290뿐 아니라 ISO 13818 적합성 규칙도 포함한다.
- 리포트 공통 설정: `BlackLevel 16`, `WhiteLevel 235` (limited range), `ErrorUntilOccurences 100 Instances / Stop Reporting`, Audio Service Map `T2=Stereo, T4=Stereo,Stereo, T6=5.1 ...`.

### 1.3 리포트 출력 형식 (재현 목표)
- 항목별: Item ID, 이름, 인스턴스 수, 전체 대비 비율(프레임 수/초, %), Rule Type
- 인스턴스별: 스트림(PID, 코덱), 시작/끝 시간 + **프레임 인덱스 + TCR(타임코드)**, 지속 프레임 수
- 서머리: 항목별 OK/ERROR와 % 값

---

## 2. 항목별 조사

### 101 — Calculate Stream Summary

**목적**: 판정 없이 정보 수집.

**필드별 수집 방법** (Aurora 리포트 필드 기준)

| 필드 | 방법 |
|---|---|
| 컨테이너 형식, 파일 크기, 전체 비트레이트, Runtime | `ffprobe -show_format` |
| 코덱, 프로파일/레벨, 해상도, 프레임레이트, SAR/DAR, pix_fmt(→4:2:0, 8bit), color primaries/transfer, field_order, refs | `ffprobe -show_streams` |
| Frame Count | `ffprobe -count_packets` (빠름) 또는 디코딩 시 카운트 |
| GOP Min/Max | `ffprobe -select_streams v:0 -show_entries packet=pts_time,flags` → 키프레임(`K`) 간격 계산 (디코딩 불필요) |
| CBR/VBR 판정 | 패킷 크기로 초 단위 비트레이트 계산 후 변동계수로 판정, TS는 PCR 기반 mux rate |
| Entropy Coding(CABAC), Buffer Size(CPB), Ref Frames | **MediaInfo**(MediaInfoLib C++ API)가 `Format settings, CABAC`, `ReFrames`, `Bit rate mode`를 바로 줌. 또는 `ffmpeg -bsf:v trace_headers`로 SPS/PPS 필드 확인 |
| Quantization Avg/Min/Max | H.264 디코더 `-export_side_data venc_params` 로 MB별 QP 추출 (C API `AV_FRAME_DATA_VIDEO_ENC_PARAMS` 또는 showinfo). *실측 검증 필요, 후순위* |
| Luma/Chroma Avg (+mV) | `signalstats` 의 YAVG/UAVG/VAVG. mV 변환식: **Y: (Y−16)/219×700**, **C: (C−128)/224×700** → 리포트 값(138→389 mV, 120→−25 mV, 131→9 mV)과 일치 확인 |
| Interlaced / Cadence | 메타데이터는 ffprobe `field_order`, 실제 판정은 `idet` 필터 (파일명에 `29I`가 있으나 Aurora는 Progressive로 보고 → 메타데이터 기반으로 보임) |
| 오디오: 샘플레이트, 채널 수/배치, 프로파일(LC), ADTS | ffprobe + MediaInfo |
| Peak Level (dBFS) | `astats` Peak_level |
| True Peak (dBTP), Loudness, LRA | `ebur128=peak=true` (Integrated LKFS, LRA, True peak). ATSC A/85 = ITU-R BS.1770 기반이라 동일 계열 |
| Dynamic Range | Aurora 정의 불명확 → LRA(EBU Tech 3342)로 대체하고 리포트에 정의를 명시 |

**권장**: libavformat(ffprobe와 같은 정보) + MediaInfoLib 두 개만으로 대부분 해결. 휘도/라우드니스는 아래 4장의 단일 디코딩 패스에서 함께 수집.

---

### 102 — Quick Scan

**목적**: 전체 디코딩 없이 파일이 정상 인식되는지 빠르게 판정.

**검사 내용**
1. `ffprobe` 가 형식/스트림을 인식하는지 (실패 시 즉시 ERROR)
2. 파일 크기 vs (비트레이트 × 재생시간) 일관성, 스트림별 duration 차이
3. TS 전용: 파일 크기가 188(또는 192, M2TS)의 배수인지, 앞/중간/끝 샘플 구간에서 `0x47` sync byte 정렬 확인, 처음 수백 ms 안에 PAT/PMT 존재
4. 코덱 파라미터 존재 여부 (SPS/PPS 파싱 가능, 해상도 0 아님 등)
5. 파일 끝 잘림(truncated) 여부: 마지막 패킷 완전성

**구현**: ffprobe(`-probesize`/`-analyzeduration` 제한) + 300번 TS 파서의 "샘플링 모드" 재사용. 수 초 이내 완료가 목표.

---

### 102-D — 재생 불가 파일 진단 (102 하위 흐름, 범위 추가)

**목적**: "재생이 안 된다"를 ERROR 한 줄로 끝내지 않고 **원인 코드 + 바이트 위치**까지 리포트에 남긴다. 원인이 확정되면 103/4xxx/6xxx는 "검사 불가"로 표시해, 디코딩 실패에서 파생된 가짜 오류(블랙·정지·무음 등)가 쏟아지지 않게 한다.

**로컬 실측으로 확인한 사실 (FFmpeg 6.1.1, 일부러 손상시킨 파일 10종)** — "ffprobe 성공 = 재생 가능"이 아니다

| 손상 파일 | ffprobe 결과 | 디코딩 결과 | 의미 |
|---|---|---|---|
| 녹화 중단 MP4 (moov 없음) | 실패, `moov atom not found` | 실패 | ffprobe 메시지로 원인 식별 가능 |
| 0바이트 `.mp4` | 실패, **역시 `moov atom not found`** | 실패 | 메시지가 오해를 부름 → 크기 검사를 먼저 해야 함 |
| 임의 바이트 200 KB | **성공** (`bintext` 1280x10000으로 인식) | 성공 | ffprobe 결과만 믿으면 정상 판정 → **매직 바이트 검사 필수** |
| faststart MP4 뒤 절반 잘림 | **성공** (재생시간도 원본대로 보고) | 120프레임 중 60프레임, 오류 6줄 | 잘림을 ffprobe가 못 잡음 → 샘플 오프셋 vs 파일 크기 비교 필요 |
| CENC 암호화 MP4 (`encv`/`sinf`/`tenc`) | **성공** (h264로 정상 표시) | 오류 569줄 | 암호화를 먼저 판별하지 않으면 103이 대량의 디코딩 오류로 오판 |
| TS에서 PAT 제거 / PMT 제거 | **성공**, 120프레임 전부 디코딩 | 오류 0 | ffmpeg는 PES를 직접 찾아 재생하지만 셋톱박스·일반 플레이어는 재생 불가 → **자체 TS 파서로만 검출** |
| TS 스크램블 비트 설정 | 성공, 오류 0 | 오류 0 | ffmpeg는 `transport_scrambling_control`을 무시 → 헤더 비트를 직접 봐야 함 |
| TS 앞 절반을 0x00으로 덮음 | 성공 | `could not find sync byte` 120줄 | 메시지로 sync 손실 식별 가능, 구간 위치는 자체 파서로 |

**진단 흐름**

```
1. 크기 검사        : 0바이트 / 수 KB 미만 → D01
2. 매직 바이트 판별 : 확장자와 무관하게 실제 형식 결정 (아래 표). 미일치 → D02, 확장자와 다름 → D03(경고)
3. 형식별 구조 진단 : 해당 형식 파서로 원인 코드 판정 (300 파서 재사용, 처음 몇 MB + 끝 몇 MB만)
4. ffprobe 메시지    : 보조 근거로 원문을 리포트에 첨부
5. 첫 N초 디코딩 시도: 구조는 정상인데 프레임 0개 → D61/D62
```

| 형식 | 매직 바이트 |
|---|---|
| TS / M2TS | 오프셋 0·188·376에 `0x47` (M2TS는 192 간격, 앞 4바이트 타임코드) |
| PS | `00 00 01 BA` |
| MP4 / MOV | 오프셋 4에 `ftyp`/`moov`/`mdat`/`free`/`wide`/`skip` |
| MXF | `06 0E 2B 34 02 05 01 01 0D 01 02` (Header Partition Pack, 앞 64 KB 안 run-in 허용) |
| HLS / HSS / HDS | 텍스트 `#EXTM3U` / XML 루트 `SmoothStreamingMedia` / `manifest`(F4M) |
| 참고용 (Aurora 범위 밖) | MKV `1A 45 DF A3`, AVI `RIFF....AVI `, 원시 H.264 `00 00 00 01` → "지원하지 않는 형식"으로 보고 |

**원인 코드**

| 코드 | 원인 | 판정 근거 |
|---|---|---|
| D01 | 빈 파일 / 너무 작음 | 파일 크기 |
| D02 | 형식 불명 | 매직 바이트 미일치. 앞부분이 0x00으로 채워져 있으면 "전송 미완료 추정"으로 부기 |
| D03 | 확장자와 실제 형식 불일치 (경고) | 매직 바이트 vs 확장자 |
| D10 | TS sync 손실 | `0x47` 188 간격 정렬이 깨진 구간과 바이트 오프셋 |
| D11 | PAT 없음 | PID 0x0000 패킷 없음 |
| D12 | PMT 없음 | PAT가 가리키는 PMT PID 패킷 없음 |
| D13 | ES 없음 | PMT에 선언된 비디오/오디오 PID 패킷 없음 |
| D14 | TS 스크램블(암호화) | ES 패킷의 `transport_scrambling_control` ≠ 0 비율 |
| D20 | MP4 moov 없음 | 최상위 박스에 `mdat`만 있고 `moov` 없음 (녹화·다운로드 중단) |
| D21 | MP4 잘림 | 최상위 박스 크기가 파일 끝을 넘음, 또는 `stco`/`co64` 오프셋 + `stsz` 크기 > 파일 크기 |
| D22 | MP4 필수 박스 누락 | `trak`에 `stsd`/`stsz`/`stco` 없음 |
| D23 | MP4 암호화 | 샘플 엔트리 `encv`/`enca`, `sinf`/`schm`(`cenc`/`cbcs`), `pssh` |
| D24 | fMP4 init 세그먼트 없음 | `moof`만 있고 `moov` 없음 |
| D30 | MXF 헤더 파티션 없음 | Header Partition Pack 키 없음 |
| D31 | MXF 잘림 | Footer Partition / Random Index Pack 없음 + 마지막 KLV 길이가 파일 끝을 넘음 |
| D40 | PS pack header 없음 | `00 00 01 BA` 반복 없음 |
| D50 | HLS 재생 불가 | 플레이리스트 문법 오류, 세그먼트 파일 없음, `EXT-X-KEY` 암호화 |
| D60 | 지원하지 않는 코덱 | PMT `stream_type`/MP4 샘플 엔트리가 디코더 목록에 없음 |
| D61 | 코덱 파라미터 없음 | SPS/PPS(또는 avcC) 없음, 해상도 0 |
| D62 | 디코딩 시작 불가 | 구조 정상인데 첫 N초 디코딩 프레임 0 (IDR 없음 등) |

**구현**
- 새 파서는 만들지 않는다. 300번 TS 파서, 공통 **MP4 박스 파서**, MXF KLV 파서의 앞부분만 쓴다. 파일 앞뒤 몇 MB만 읽으므로 수 초 안에 끝난다.
- **MP4/MOV는 Aurora 300 목록에 없지만** 재생 불가 진단에는 넣는다. 박스 파서를 어차피 만들기 때문에 추가 비용이 작다. 다만 MP4/MOV 문법 적합성 전체 검사는 범위 밖이다.
- 외부 도구: Bento4 `mp4dump`는 GPL-2라 상용 배포에서 제외. GPAC MP4Box(LGPL-2.1)는 교차검증용으로만 쓴다.
- 검증용 테스트 벡터도 실측과 같은 방식으로 만든다. lavfi로 만든 정상 파일에서 바이트를 잘라내거나 덮어쓰거나 PID를 제거하면, 원인 코드마다 정답이 정해진 파일이 생긴다 (5장).

---

### 103 — Video Decode Check

**목적**: 처음부터 끝까지 실제 디코딩하여 오류 검출.

**방법 A (판정용, 가장 간단)**
```
ffmpeg -v error -err_detect crccheck+bitstream+buffer -i in.ts -map 0:v:0 -f null - 2> decode_errors.txt
```
- stderr에 나오는 H.264 디코더 메시지로 분류:
  - `error while decoding MB x y` → 손상 매크로블록
  - `concealing N DC, N AC, N MV errors in P frame` → 에러 은닉(=눈에 보이는 깨짐 가능성 높음, 4001과 연계)
  - `Missing reference picture`, `reference picture missing during reorder` → 참조 프레임 누락
  - `non-existing PPS/SPS`, `Invalid NAL unit size`, `decode_slice_header error` → 비트스트림 문법 오류
- 디코딩된 프레임 수 vs 패킷 수 비교 → 누락 프레임

**방법 B (위치 특정용)**: libavcodec C API로 디코딩 루프를 돌리면서 `av_log_set_callback` 콜백으로 에러 메시지를 받아 직전 프레임 PTS에 매핑 → 리포트에 시간/프레임 인덱스 기록.

**주의**
- GPU(NVDEC) 디코딩은 빠르지만 에러 은닉 동작과 에러 보고가 SW 디코더와 달라 **검사 목적엔 SW 디코더 사용** 권장.
- 이 디코딩 패스를 4001/4002/4012/4024의 프레임 공급원으로 공유해야 전체 처리 시간이 줄어든다.

---

### 300 — Containers (TS, PS, MXF, IMF, HLS, HSS, HDS)

**범위 확정: Aurora와 같이 7개 형식 전체 지원.** 현재 소재가 전부 TS이므로 구현 순서는 TS → PS → HLS → MXF → IMF → HSS → HDS로 둔다.

#### 300-TS: ETSI TR 101 290 + ISO/IEC 13818-1/-4

| 우선순위 | 항목 | 규칙 요약 |
|---|---|---|
| P1 | 1.1 TS_sync_loss / 1.2 Sync_byte_error | sync byte `0x47` 연속 손실 / 오류 |
| P1 | 1.3 PAT_error | PID 0x0000이 0.5 s 이내 반복되지 않음, table_id≠0x00, 스크램블 |
| P1 | 1.4 Continuity_count_error | PID별 CC 순서 오류(중복 1회 허용, adaptation-only 패킷 예외) |
| P1 | 1.5 PMT_error | PMT PID가 0.5 s 이내 반복되지 않음, table_id≠0x02 |
| P1 | 1.6 PID_error | PMT에 선언된 PID가 일정 시간 내 나타나지 않음 |
| P2 | 2.1 Transport_error | TEI 비트 = 1 |
| P2 | 2.2 CRC_error | PAT/PMT/CAT 등 섹션 CRC32 불일치 |
| P2 | 2.3 PCR_repetition / discontinuity | PCR 간격 > 100 ms (V1.4.1 기준, 40 ms는 예전 권고값) / discontinuity_indicator 없이 > 100 ms 점프 |
| P2 | 2.4 PCR_accuracy_error | ±500 ns 초과 (파일에선 CBR 가정, 바이트 위치 기반 계산) |
| P2 | 2.5 PTS_error | PTS 반복 간격 > 700 ms |
| P2 | 2.6 CAT_error | 스크램블 PID가 있는데 CAT 없음 |
| P3 | NIT/SDT/EIT/TDT 등 SI | DVB SI 전용. 국내 ATSC/IPTV 소재에는 대부분 해당 없음 → 옵션 |
| 13818 | 스트림 시작 시점 (Aurora 1000.1025) | PMT 시작 후 각 ES의 첫 PTS가 700 ms 이내 |
| 13818 | PTS/DTS 정합성 | DTS ≤ PTS, 단조 증가, PCR 대비 PTS 선행 범위 |

**구현 옵션**

| 옵션 | 장점 | 단점 |
|---|---|---|
| **자체 C++ TS 파서 (권장)** | 188바이트 고정 구조라 단순, 규칙/메시지/시간 위치 완전 통제, Aurora 리포트 형식 재현 쉬움 | 규칙 하나하나 직접 구현·검증 필요 |
| TSDuck (`tsp -P continuity`, `-P pcrverify`, `tsanalyze`, C++ `ts::tr101290::Analyzer` 클래스) | 검증된 오픈소스(BSD), TR 101 290 분석기 내장 | CLI 출력 파싱 필요, 일부 타이밍 규칙은 라이브 입력 전제 |
| 상용 (Elecard Stream Analyzer, Interra BATON 등) | 완성도 | 비용, 통합 어려움 |

→ **자체 파서로 P1/P2 + 13818 시작시점 규칙 구현, TSDuck으로 교차검증**. 대용량 파일은 메모리 매핑 후 188바이트 패킷을 순차 처리한다(처리 속도는 1단계 실측). TSDuck(C++, BSD-2)은 개발 중 라이브러리로 링크해 결과를 대조할 수 있다.

#### 300-기타 컨테이너

| 형식 | 검사 규칙 (핵심) | 활용 가능한 오픈소스 (라이선스, 2026-11 확인) | 구현 판단 |
|---|---|---|---|
| PS (MPEG-2 Program Stream) | ISO 13818-1: pack header(0x000001BA) 주기, SCR 단조 증가·간격, system header, PES 헤더 정합, PTS/DTS 규칙(TS와 공용) | 없음 (ffprobe로 보조) | **자체 파서**. TS 파서의 PES/PTS 로직 재사용 → 난이도 중 |
| HLS (M3U8) | RFC 8216: `#EXTM3U` 첫 줄, `EXT-X-TARGETDURATION` ≥ 반올림한 세그먼트 길이, MEDIA-SEQUENCE/DISCONTINUITY 연속성, 마스터-미디어 플레이리스트 참조, 세그먼트 존재, **각 세그먼트를 300-TS/fMP4 검사에 투입** | `m3u8`(Python, MIT — 개발 중 대조용), muxinc/hlstools(MIT, 2019년 이후 정체) | 자체 규칙 + 세그먼트는 기존 TS 검사 재사용 → 중. Apple `mediastreamvalidator`는 macOS 전용·비공개라 제외 |
| MXF | SMPTE 377-1: KLV 구조, 파티션(Header/Body/Footer) 정합, Random Index Pack, 인덱스 테이블, KAG, OP1a/OP-Atom 운영 패턴, 에센스 디스크립터와 실제 에센스 일치 | bbc/bmx·libMXF(BSD-3, **2025년 저장소 아카이브**), MXFInspect(LGPL-3, Windows GUI, 파티션·RIP 검사만 구현), MediaInfo(BSD-2) | **오픈 검증기가 없음 → 자체 KLV 파서가 필요**. 난이도 상. 상용 MXF 분석기 도입도 비교 대상 |
| IMF | SMPTE ST 2067: CPL/PKL/ASSETMAP XML 스키마·참조 무결성, 해시, 트랙 파일(MXF) 구조, App 2E 제약 | **Netflix Photon (Apache-2.0, 활발히 유지)** | Photon을 외부 프로세스로 호출(Java 런타임 필요) → 중 |
| HSS/ISM (Smooth Streaming) | 클라이언트 manifest(XML) 스키마, 서버 manifest(.ism), fMP4 fragment 박스 구조(moof/mdat/tfxd), 타임스케일·청크 시간 연속성 | 없음 | 자체 구현(XML + MP4 박스 파서) → 중. 레거시 포맷이라 우선순위 최하위 |
| HDS (F4M/F4F) | F4M XML, bootstrap(abst) 박스, F4F fragment 구조 | 없음 | 자체 구현 → 중. Adobe 단종 포맷이라 실제 소재가 생길 때 착수 권장 |

공통 기반: **MP4/ISOBMFF 박스 파서**(HLS fMP4, HSS, HDS, IMF 일부가 공유)를 한 번 만들어 재사용한다.

---

### 4001.001 — Macroblocking Artifacts Level 1

**설정 해석**: "눈에 보이는 단일 매크로블록이 화면의 0.05 % 이상 가리면 1프레임만으로 오류".
1920×1080에서 0.05 % = 약 1,037 픽셀 ≈ **16×16 매크로블록 4개 정도** (4개 = 1,024픽셀로 기준 미달, 5개부터 해당). 즉 아주 작은 깨짐도 잡는 엄격한 설정이다.

**Aurora 방식**: 비공개. 관련 특허(US11856204 "Macroblocking artifact detection")는 매크로블록 경계의 에지 강도를 측정해 프레임 단위로 집계하는 방식을 설명한다.

**구현 후보**

| 방식 | 내용 | 평가 |
|---|---|---|
| ffmpeg `blockdetect` | Muijs & Kirenko(2005) 방식. 블록 경계 위치 기울기 / 그 외 위치 기울기 비율을 **프레임 전체 단일 값**으로 출력(`lavfi.block`) | 압축 블록화 정도의 전역 지표. "화면 몇 %가 깨졌나"는 못 구함 → **보조 지표** |
| **국소 블록 검출 (자체 구현, 권장)** | 8×8/16×16 격자마다 (a) 경계 4변의 불연속 강도, (b) 내부 평탄도, (c) 주변 블록 대비 색/밝기 이질성, (d) 이전 프레임 대비 급변을 계산 → "깨진 블록" 마스크 → 면적 % 계산 → 0.05 % 비교 | Aurora 설정 의미(면적 %)와 직접 대응. C++ 블록 단위 루프로 구현(SIMD·스레드 병렬 적용 가능) |
| **디코더 에러 은닉 정보 (103 연계)** | `concealing N DC/AC/MV errors` 메시지의 MB 수 → 면적 % (1080p = 8,160 MB) | 전송 오류형 깨짐에는 매우 정확. 인코더 압축형 깨짐은 못 잡음 |
| 딥러닝 분류기 | 패치 단위 CNN으로 깨짐 여부 분류 | 학습 데이터 필요. 2단계 고려 |

→ **국소 블록 검출 + 디코더 은닉 정보 결합**을 권장. 오탐 위험(체크무늬, 건물 창문, 텍스트 그래픽 등 실제 격자 패턴)이 크므로 **"경계가 격자에 정확히 정렬 + 시간적으로 갑자기 나타남"** 조건이 중요하다.

**검증 데이터 생성 (Aurora 정답 없음 → 손상 위치를 알고 만드는 방식)**:
1. 깨끗한 TS에서 특정 프레임의 비디오 TS 패킷만 지정해 손상/삭제 → 디코더 은닉으로 깨진 블록이 생긴 **프레임 번호를 미리 앎** (정답 라벨)
2. 깨진 면적은 원본 디코딩 프레임과의 블록별 차이로 계산 → 0.05 % 경계 근처 사례를 일부러 만들어 임계값 확인
3. 오탐 확인용으로 깨지지 않은 고비트레이트 소재(체크무늬·건물·자막 많은 장면)에서 검출 0건을 목표로 함
4. 인코더 압축형 블록화는 같은 원본을 낮은 비트레이트로 인코딩한 열화본으로 확인 (VMAF로 열화 정도를 함께 기록)

---

### 4002.001 — Black Frames

**ffmpeg `blackdetect` 로 직접 대응**
```
blackdetect=d=4:pic_th=0.95:pix_th=0.00
```

| Aurora 설정 | ffmpeg 옵션 | 비고 |
|---|---|---|
| 4000 ms | `d=4` | blackdetect는 d **이상**을 보고 → 후처리로 **초과(>)** 만 오류 처리 |
| Black level tolerance 0 % | `pix_th=0` | limited range에서 픽셀 휘도 ≤ 16 만 검정 (템플릿 BlackLevel 16과 일치) |
| Ignore failures 5 % of picture area | `pic_th=0.95` | 화면 95 % 이상이 검정이면 블랙 프레임 |
| Audio silence must be present | — | 6002 결과 구간과 **교집합**일 때만 오류 |
| Ignore VANC | `crop` 으로 상단 VANC 라인 제외 | SD(720×512/486) MXF 등에서만 의미. HD TS에선 영향 없음 |

**주의**: 실제 인코딩된 검정은 Y=16±1~2 노이즈가 있어 `pix_th=0`이면 놓칠 수 있다. 실제 인코딩된 검정 화면(합성 `color=black` → H.264 6 Mbps)으로 `pix_th` 미세 조정(예: 0.01~0.02) 여부 결정.

---

### 4002.003 — Freeze Frames

**ffmpeg `freezedetect` 로 대응**
```
freezedetect=n=-60dB:d=6
```

| Aurora 설정 | 구현 |
|---|---|
| 6000 ms | `d=6`, 후처리로 초과(>) 판정 |
| Audio silence must be present | 6002 결과와 교집합 |
| Ignore when black frames are present | 4002.001 블랙 구간을 차감 |
| Analog freeze detection | 노이즈 허용치 상향(`n=-40dB` 수준) 또는 다운스케일·블러 후 비교 → 노이즈 낀 정지화면도 정지로 판정 |

- `freezedetect`는 프레임 간 평균 절대차(MAFD)를 노이즈 임계값과 비교한다.
- 광고 엔드카드(로고 정지화면) 같은 **의도된 정지**는 기술적으로 구분 불가 → 정책(임계 시간)으로 처리.
- 정답 데이터: Job 59의 프레임 433~448 구간.

---

### 4012 — Color Bar Pattern Detection

**FFmpeg에 컬러바 검출 필터는 없음 → 자체 구현 필요.**

**대상 패턴**: SMPTE EG 1 (SD 75 %), SMPTE RP 219 (HD bars), EBU 100/75 % bars. 공통점은 **화면 상단 2/3 이상이 수직 띠 7~8개**(흰-노-청록-초-자홍-빨-파(-검))로 구성되고, 띠 순서대로 휘도가 단조 감소한다는 것.

**알고리즘 (경량)**
1. 프레임을 작게 축소 (예: 64×36)
2. 상단 영역에서 **열(column)별 세로 분산이 작음** = 수직으로 균일한지 확인
3. 열 방향으로 색 구간 분할 → 띠 개수 7~8, 폭이 거의 균등한지 확인
4. 띠 색을 기준값과 비교. BT.709 75 % bars (8bit YCbCr):
   흰 (180,128,128) / 노 (168,44,136) / 청록 (145,147,44) / 초 (134,63,52) / 자홍 (63,193,204) / 빨 (51,109,212) / 파 (28,212,120)
   → 100 %/75 %, 601/709 변형에 견디도록 **정확한 값보다 "휘도 감소 순서 + 색상(hue) 순서"** 로 판정
5. 지속 프레임 수 ≥ 설정(1 프레임)이면 오류

**Test tone 옵션**: 같은 구간 오디오에 Goertzel/FFT로 1 kHz 성분 에너지 비율이 지배적인지(+레벨 −20/−18 dBFS 부근) 확인.

**검증 데이터**: ffmpeg `smptebars`, `smptehdbars`, `testsrc` + `sine=frequency=1000` 으로 무한히 생성 가능 → 가장 테스트하기 쉬운 항목.

---

### 4024 — Perceptual Video Quality (PVQ)

**Aurora 방식**: Tektronix 독자 기술(Sentry/PQA600의 eMOS 기반). 비공개. 0(나쁨)~5(우수) 점수, 프레임 단위 판정.

**판정 규칙 (구현 대상)**
- Program: 전체 프레임 중 점수 < 3 인 프레임 비율 > 5 % → 오류
- Short-term: 슬라이딩 윈도우(10 s)에서 점수 < 3 비율 > 5 % 가 10 s 이상 지속 → 오류
- 참고: Job 3009 결과 Avg 4.595 / Min 4.400 / Max 4.950

**오픈 No-reference VQA 후보**

| 모델 | 출력 | 특징 | 라이선스/주의 |
|---|---|---|---|
| **Google UVQ 1.5** | MOS **1~5** | YouTube UGC 대상, 콘텐츠/왜곡/압축 특징 결합. 점수 척도가 Aurora와 가장 유사 | **Apache-2.0 확인 → 상용 가능** (저장소 활발, 2026-11 갱신) |
| DOVER / DOVER-Mobile | 상대 점수(정규화 필요) | 기술적/미적 품질 분리, Mobile은 가벼움 | **S-Lab License 1.0 = 비상업 전용 → 제외** (상용은 저자 별도 협의) |
| FAST-VQA / FasterVQA | 상대 점수 | DOVER의 기반 | **S-Lab License 1.0 → 제외** |
| ITU-T P.1204.3 참조 구현 | MOS 1~5 | 비트스트림 기반 압축 품질 추정 | **비상업 연구용만 허용 → 제외** (상용은 ITU 권리자와 별도 라이선스) |
| pyiqa (IQA-PyTorch) | 각종 IQA | 모델 모음 | **PolyForm Noncommercial → 제외** |
| BRISQUE (OpenCV contrib `quality` 모듈) | 프레임별 IQA | 고전 방식, 매우 가벼움, 정확도 낮음 | Apache-2.0 → 상용 가능. **UVQ의 보조/대체 후보** |
| VMAF (Netflix) | 0~100 (Full-reference) | 원본이 있어야 함 → 검사 자체엔 못 쓰지만 **보정용 기준 점수**로 사용 | BSD-2-Clause-Patent → 상용 가능 |

→ **확정 조건(CPU, 상용)에서는 UVQ가 사실상 유일한 딥러닝 후보.** 모델 가중치도 같은 저장소에 Apache-2.0으로 포함되어 있다.

**구현 방안**
0. **C++ 실행**: UVQ 1.5는 PyTorch 모델(저장소 `uvq1p5_pytorch`)이므로 ONNX로 변환해 **ONNX Runtime(MIT) C++ API**로 실행한다. 변환 후 같은 입력에서 PyTorch 원본과 점수가 일치하는지 1단계에서 확인하고, 변환이 안 되거나 점수가 맞지 않으면 원본 PyTorch 코드를 **Python 서비스**로 띄우고 C++ 엔진이 로컬 API로 호출한다(4장 참고). 이때 C++ 쪽에서 샘플링·축소한 프레임만 넘겨 전송량을 줄인다.
1. UVQ는 **클립 단위 점수**를 내므로 1초 정도의 슬라이딩 윈도우로 돌려 **시간축 점수 시계열**을 만들고 프레임에 할당.
2. **CPU 전용**: 프레임 샘플링(예: 초당 1~5프레임, 입력 축소)으로 처리 시간을 맞춘다. UVQ 1.5의 CPU 처리 속도는 공개 수치가 없어 **1단계에서 실측 필요**(목표 예: 실시간의 1배 이내).
3. **보정 (Aurora 정답 없음)**: 깨끗한 원본을 비트레이트를 단계적으로 낮춰 인코딩한 열화본 세트를 만들고, 원본 대비 **VMAF**를 기준 점수로 삼아 UVQ 점수와의 상관(SRCC/PLCC)을 확인한다. 임계값 3점은 처음엔 UVQ MOS를 그대로 쓰고, "VMAF가 명백히 낮은 구간(예: < 40)"을 놓치지 않도록 조정한다.
4. 참고 기준: Job 3009(정상 소재)의 Aurora PVQ는 평균 4.6 — 정상 소재에서 UVQ가 3점 미만으로 떨어지지 않는지(오탐) 확인.

**리스크**: UVQ는 UGC 데이터로 학습되어 고비트레이트 방송 소재에서 변별력이 낮을 수 있다. 설정 임계값이 3점이므로 "명백히 나쁜 구간"만 잡으면 되는 점은 유리하다. Aurora 점수와 수치가 다를 수 있음을 사용자 문서에 명시해야 한다.

---

### 4022 — Subliminal Shot / Short Scene Detection (범위 추가)

**설정**: Job 3009 템플릿 값 `8` → **8프레임 이하 길이의 샷**을 오류로 보는 것으로 해석 (단위는 Aurora 화면에서 재확인 필요).

**구현**
1. 장면 전환(컷) 검출: ffmpeg `scdet`(프레임 간 차이 기반 점수, `lavfi.scd.time` 출력)을 제품에 사용. PySceneDetect(BSD-3, 로컬 0.6.6 설치 확인)의 ContentDetector는 Python이라 개발 중 결과 대조용으로만 사용
2. 연속한 두 컷 사이 길이 = 샷 길이 → ≤ 8프레임이면 오류
3. 오탐 대책: 플래시/섬광은 프레임 하나가 튀었다 돌아오는 형태 → "컷 전후 프레임이 서로 비슷하면 컷이 아님" 조건 추가. 디졸브(서서히 전환)는 컷으로 안 잡히는 것이 정상

**로컬 검증**: 빨강 3초 → 파랑 0.2초(6프레임) → 초록 3초 합성 영상에서 `scdet=t=10`이 3.0 s, 3.2 s 두 컷을 정확히 검출 → 6프레임 샷 판정 가능 확인.

---

### 4023 — Active Picture Not Centered (범위 추가)

**의미**: 레터박스/필러박스 여백이 좌우(또는 상하)로 **비대칭**이라 실제 영상이 화면 중앙에 있지 않은 경우.

**구현**
1. ffmpeg `cropdetect`로 검정 여백을 제외한 활성 영역(x1, x2, y1, y2) 측정
2. 왼쪽 여백 = x1, 오른쪽 여백 = (폭−1)−x2 → 차이가 허용치(예: 폭의 1 % 또는 8픽셀) 초과 시 오류. 상하도 동일
3. 어두운 장면에서는 활성 영역이 작게 잡히므로 **장면 전체에서 가장 넓게 잡힌 영역**(또는 밝은 프레임만) 기준으로 판정
4. 허용치는 Aurora 설정값이 리포트에 없음 → 기본값을 정하고 템플릿에서 조정 가능하게

**로컬 검증**: 1600×1080 영상을 1920 폭 왼쪽 280px 위치에 배치한 합성 영상에서 `cropdetect` 결과 `x1:280 x2:1879` → 왼쪽 280px / 오른쪽 40px 비대칭 검출 확인.

---

### 6001 — Audio Clipping Detection (범위 추가)

**의미**: 샘플이 풀스케일(0 dBFS)에 붙어 파형 꼭대기가 잘린 구간.

**구현**
1. 디코딩한 PCM(float)에서 채널별로 |x| ≥ 임계(예: −0.1 dBFS)인 샘플이 **N개 이상 연속**(예: 3샘플, EBU 관행)이면 클리핑 1회
2. 위치(시간)·채널·연속 길이를 인스턴스로 기록
3. AAC 등 손실 압축은 디코딩 후 0 dBFS를 넘거나 평평하지 않을 수 있음 → 1.0 초과 값도 클리핑으로 처리하고, True Peak(`ebur128=peak=true`)를 보조 지표로 기록
4. ffmpeg `astats`의 `Flat_factor`(평평한 꼭대기 정도), `Peak_count`는 구간 단위 보조 지표로 사용

**로컬 검증**: 1 kHz 사인파를 +30 dB로 클리핑 → `astats` Peak level 0.0 dB, Flat factor 25.3, Peak count 37000 (정상 사인파는 Flat factor 0) → 검출 가능 확인.

---

### 6002 — Audio Silence

**ffmpeg `silencedetect` 로 대응**
```
silencedetect=n=-70dB:d=6:m=1
```
- `m=1`(mono): **채널별 독립 검출** → 채널 `*`(어느 채널이든 무음이면 오류) 조건에 대응.
- "넘게" → 후처리로 6.0 s **초과**만 오류.
- **서비스 번호 1,2**: Aurora의 Audio Service Map(T2=Stereo, T4=Stereo,Stereo, T6=5.1 …)에 따라 오디오 채널을 서비스로 묶은 단위. 우리 구현에서는 "서비스 N = N번째 오디오 스트림(또는 채널 그룹)"으로 매핑 규칙을 정의해야 함. 현재 소재(AAC 스테레오 1개)는 서비스 1만 존재.
- dB 기준: silencedetect는 샘플 진폭 기준(dBFS). Aurora가 RMS 창 기반일 가능성이 있어 **경계 케이스는 Aurora와 비교 보정**.
- 정답 데이터: Job 59의 15.018 s~16.000 s 구간.

---

## 3. 단일 패스 처리 예시 (101/4001보조/4002/6002)

FFmpeg 필터 그래프 하나로 대부분의 프레임/오디오 지표를 한 번의 디코딩으로 수집할 수 있다.
```
ffmpeg -hide_banner -i in.ts -filter_complex ^
 "[0:v:0]blackdetect=d=4:pic_th=0.95:pix_th=0,freezedetect=n=-60dB:d=6,blockdetect,signalstats,metadata=mode=print:file=video_meta.txt[v];^
  [0:a:0]silencedetect=n=-70dB:d=6:m=1,astats=metadata=1:reset=1,ebur128=peak=true[a]" ^
 -map "[v]" -map "[a]" -f null -
```
- 블랙/정지/무음 구간은 stderr 로그 + 프레임 메타데이터(`lavfi.black_start`, `lavfi.freezedetect.freeze_start`, `lavfi.silence_start.N` 등)로 나온다.
- 컬러바·국소 매크로블록·PVQ는 C++에서 libav* C API로 디코딩한 같은 프레임을 받아 스레드로 병렬 처리하는 구조가 이상적이다(PVQ는 ONNX Runtime).

**로컬 실행 검증 (FFmpeg 6.1.1, 합성 TS: 블랙 5s → 컬러바 7s, 무음 7s → 1 kHz 5s, H.264 6 Mbps/GOP15/AAC)**
| 필터 | 결과 | 구현 시 주의 |
|---|---|---|
| blackdetect | `black_start 0.021 / black_end 5.026 / 5.005s` 정상 | 시작이 0.021s — TS 시작 PTS 오프셋. 시간은 첫 PTS 기준으로 정규화 필요 |
| freezedetect | `freeze_start 5.026`만 출력, `freeze_end` 없음 | **파일 끝까지 정지면 끝 이벤트가 안 나옴** → 규칙 엔진이 EOF에서 열린 구간을 닫아야 함. 정적인 컬러바도 정지로 잡힘 → 4012 컬러바 구간 제외 규칙 여부 결정 필요 |
| silencedetect m=1 | 채널 0/1 각각 `0 ~ 7.019s` 정상 | AAC 프라이밍/프레임 경계로 약 +19ms 오차. Aurora 오차 기준과 비교 필요 |
| ebur128 | I −18.3 LUFS, Peak −18.0 dBFS 정상 | 0.1s마다 로그가 대량 출력 → `-v` 조절 또는 `metadata` 파일 출력으로 받을 것 |
| blockdetect | 프레임 360개에 `lavfi.block` 기록, 전체 평균 `nan` | 평탄한 프레임에서 NaN 발생 → NaN 처리 필요. 전역 지표라 4001(국소 0.05%)에는 보조용으로만 사용 |

---

## 4. 권장 아키텍처 (개요)

```
입력 파일
 ├─ [A] 구조 분석: 102 Quick Scan → (실패 시 102-D 진단, 원인 확정되면 [B][C] 생략) → 300 TS 파서 → 101 메타데이터(ffprobe/MediaInfo)
 ├─ [B] 디코딩 1회 (libav* C API, SW 디코더)
 │     ├─ 103 디코드 에러 로그 수집
 │     ├─ 프레임별 특징: 블랙 비율, MAFD, 국소 블록 마스크, 컬러바 매칭, 휘도 통계
 │     └─ (샘플링) PVQ 모델 입력
 ├─ [C] 오디오: 채널별 레벨 시계열, 1 kHz 톤, 라우드니스
 └─ [D] 규칙 엔진: 템플릿(JSON/YAML, Aurora ID·설정값 그대로) → 구간 판정
          (임계 시간 초과, 교집합 조건, 인스턴스 100개 제한) → 리포트(JSON → HTML/PDF)
```
- 언어: **C++17 이상** + FFmpeg libav* C API(동적 링크), UVQ는 ONNX Runtime C++ API. 처리 속도(프레임별 자체 분석, GIL 없는 스레드 병렬)와 FFmpeg C API 직접 사용 때문에 선택했다.
- Python은 **개발 도구로만** 쓰고 제품에 넣지 않는다: 합성 손상 영상 생성, VMAF 보정, UVQ ONNX 변환, PySceneDetect·m3u8 등과의 결과 대조.
- **대체 경로**: C++로 동작시키기 어려운 기능(1순위 후보: UVQ)은 Python으로 구현해 별도 프로세스로 띄우고 C++ 엔진이 로컬 API(HTTP 또는 gRPC)로 호출한다. 프로세스가 분리되어 Python 쪽 오류가 엔진을 멈추지 않는다. 대신 이 경우 Python 런타임과 PyTorch(BSD-3)가 제품 배포물에 포함되고, 프레임 전송 비용이 생긴다(1단계 실측에 포함).
- 이 보고서의 실측은 로컬 Python 3.10과 **로컬에 이미 설치돼 있던 FFmpeg 6.1.1**로 했다. 버전을 고른 것이 아니므로 제품은 최신 안정판 기준으로 하고, 쓰는 필터의 동작은 그 버전에서 다시 확인한다 (8.3 참고).
- 템플릿을 Aurora와 동일한 ID·필드로 정의하면 기존 Aurora 템플릿 설정을 그대로 옮길 수 있다.

---

## 5. 검증 전략

1. **합성 테스트 벡터** (ffmpeg lavfi로 생성): 블랙(`color=black`), 정지(`tpad`/`loop`), 컬러바(`smptehdbars`), 1 kHz 톤(`sine`), 무음(`anullsrc`), 손상(`noise` bsf, TS 패킷 드롭으로 CC 오류)
2. **Aurora 리포트 수치와 비교 (보조)**: 원본 파일·덤프는 없지만, 리포트 PDF 2건에 적힌 값(Job 59 정지 프레임 433~448, 무음 15.018~16.000 s, AAC 시작 717.481 ms)을 합성으로 비슷한 상황을 재현해 감각을 맞추는 참고치로만 사용.
3. **4001/4024 자체 기준**: 손상 위치를 알고 만든 데이터(4001)와 VMAF 기준 열화 세트(4024)로 검출률·오탐률·상관도를 측정해 임계값 결정. Aurora와 수치 일치는 목표로 하지 않는다.

---

## 6. 구현 우선순위 제안

(8장 확정 범위 반영)

1. **1단계 (FFmpeg 대응, 빠른 성과)**: 101, 102, 103, 4002.001, 4002.003, 6002 + **6001, 4023** + 102-D 기본(D01~D03 크기·매직 바이트) + 템플릿/규칙 엔진/리포트 골격 + UVQ ONNX 변환·점수 일치 확인·CPU 속도 실측
2. **2단계**: 300-TS (P1 → P2 → 13818 규칙) + 102-D TS 진단(D10~D14), **MP4 박스 파서 + 102-D MP4 진단(D20~D24)**, 4012 컬러바, 4022 짧은 장면
3. **3단계 (연구 성격)**: 4001 매크로블록, 4024 PVQ — 합성 손상·VMAF 열화 세트로 자체 보정
4. **4단계 (컨테이너 확장)**: PS → HLS → IMF(Photon 연동) → MXF(자체 KLV 파서) → HSS → HDS. MP4 박스 파서는 2단계에서 이미 만든 것을 쓰고, 각 형식의 102-D 진단 코드(D30~D50)를 파서와 함께 넣는다

---

## 7. 남은 확인 사항

1. **4022 설정값 `8`의 단위**(프레임인지)와 **4023 허용치** — Aurora 템플릿 화면에서 확인 필요. 확인 전까지는 8프레임 / 폭·높이의 1 %를 기본값으로 둔다
2. **6001 기준** — Aurora 설정값이 리포트에 없음. 기본값 −0.1 dBFS·3샘플 연속으로 시작
3. **파일당 처리 시간 목표** — CPU 전용이라 4024(UVQ)가 병목이 될 가능성이 큼
4. **배포 형태** — 아래 8.3 라이선스 주의사항에 영향

---

## 8. 확정 범위 (2026-11-26)

### 8.1 결정 사항
| 항목 | 결정 | 영향 |
|---|---|---|
| 300 컨테이너 | **Aurora 전체 (TS, PS, MXF, IMF, HLS, HSS, HDS)** | 구현량이 가장 큰 부분. MXF·HSS·HDS는 쓸 만한 오픈 검증기가 없어 자체 파서 필요 |
| 추가 항목 | **4022, 4023, 6001 포함** | 모두 FFmpeg 필터 + 소량의 자체 로직으로 가능(로컬 검증 완료) |
| Aurora 정답 데이터 | **받을 수 없음** | 4001/4024는 Aurora 수치 재현이 아니라 자체 기준(합성 손상·VMAF)으로 보정 |
| 실행 환경 | **CPU 전용, 상용 제품** | PVQ는 UVQ(Apache-2.0)만 사용 가능. DOVER·FAST-VQA·P.1204.3·pyiqa는 비상업 라이선스라 제외 |
| 템플릿 | 기본값: `AMUZ_ORIGIN`·`AMUZ_TRANSCODED` 둘 다 | 규칙 엔진이 템플릿 파일을 읽는 구조라 추가 비용 거의 없음 |
| 재생 불가 진단 | **102-D 추가, MP4/MOV는 진단만 포함** | Aurora에 없는 자체 확장. MP4/MOV 문법 적합성 전체 검사는 범위 밖 |

### 8.2 최종 검사 항목 (13개)
101, 102, 103, 300, 4001.001, 4002.001, 4002.003, 4012, **4022**, **4023**, 4024, **6001**, 6002
(+ 102의 하위 흐름 **102-D 재생 불가 진단**. 별도 Aurora ID가 아니라 102 결과에 원인 코드로 붙는다)

### 8.3 상용 배포 시 라이선스 주의
- **FFmpeg 버전**: 6.1.1은 로컬에 설치돼 있던 버전이라 실측에 썼을 뿐이다. 제품은 최신 안정판을 쓰고, 이 보고서에서 쓰는 필터(`blackdetect`, `freezedetect`, `silencedetect`, `blockdetect`, `scdet`, `cropdetect`, `ebur128`, `astats`, `signalstats`)의 출력 형식·기본값과 3장 실측값(TS 시작 오프셋, AAC 무음 경계 등)을 그 버전에서 다시 측정한다. 제품에 함께 배포하는 FFmpeg 라이브러리 버전은 고정한다.
- **로컬 FFmpeg 6.1.1은 GPL 빌드**(`--enable-gpl`, `--enable-libx264`)다. 제품에 포함해 배포하려면 **LGPL 빌드**(GPL 옵션·libx264 제외)를 따로 만들어야 한다. 검사에는 디코더만 필요하므로 기능상 문제는 없다. (libx264는 테스트 데이터 생성용 개발 환경에서만 사용)
- LGPL FFmpeg는 **동적 링크**(DLL/so)로 사용해 사용자가 라이브러리를 교체할 수 있게 하고, 사용한 FFmpeg 버전의 소스 제공 방법을 고지한다
- 상용 오픈소스 후보 정리: UVQ(Apache-2.0), ONNX Runtime(MIT), PyTorch(BSD-3, Python 대체 경로 사용 시), TSDuck(BSD-2), Netflix Photon(Apache-2.0), VMAF(BSD-2-Clause-Patent), OpenCV contrib(Apache-2.0), MediaInfo(BSD-2), libMXF/bmx(BSD-3, 아카이브됨), MXFInspect(LGPL-3)
- H.264/AAC 등 **코덱 특허 라이선스**(디코더 포함 제품 배포 시)는 별도로 법무 검토 필요

---

## 참고 출처
- FFmpeg `blockdetect` 소스(Muijs & Kirenko 2005 기반, `lavfi.block` 메타데이터): https://ffmpeg.org/doxygen/6.1/vf__blockdetect_8c_source.html
- ETSI TR 101 290 V1.4.1: https://www.etsi.org/deliver/etsi_tr/101200_101299/101290/01.04.01_60/tr_101290v010401p.pdf
- TSDuck 사용자 가이드 / 명령어 목록 / TR 101 290 Analyzer 클래스: https://tsduck.io/download/docs/tsduck.html , https://tsduck.io/commands/ , https://tsduck.io/doxy/d9/ddc/classts_1_1tr101290_1_1Analyzer.html
- Google UVQ: https://github.com/google/uvq , https://research.google/blog/uvq-measuring-youtubes-perceptual-video-quality/
- DOVER: https://github.com/vqassessment/DOVER
- Tektronix Aurora PVQ 발표: https://www.streamingmedia.com/PressRelease/New-Perceptual-Video-Quality-Scoring-Reduces-False-Positives-in-Automated-Video-QC-Solution_42245.aspx , https://tek.com.cn/blog/monitoring-picture-quality-file-based-video-content
- 매크로블록 검출 특허 US11856204: https://patents.google.com/patent/US11856204
- 라이선스 확인(GitHub LICENSE 원문, 2026-11-26): https://github.com/google/uvq , https://github.com/QualityAssessment/DOVER , https://github.com/VQAssessment/FAST-VQA-and-FasterVQA , https://github.com/Telecommunication-Telemedia-Assessment/bitstream_mode3_p1204_3 , https://github.com/chaofengc/IQA-PyTorch , https://github.com/Netflix/vmaf
- IMF 검증 Netflix Photon: https://github.com/Netflix/photon
- MXF 도구: https://github.com/bbc/bmx , https://github.com/rayden84/MXFInspect , https://github.com/ebu/MXFTools/wiki
- HLS: https://github.com/muxinc/hlstools , https://developer.apple.com/documentation/http-live-streaming/examples-and-validation
