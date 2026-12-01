# VQEG HDTV Phase I HRC 정리

기준일: 2026-12-01. 출처는 VQEG HDTV Final Report v2.0 부록 II와 `VQEG_HDTV_Final_Report_Data.xls`. 보고서 PDF는 `T:\mkjang\VQA\vqeg-hdtv\report_v2\`에 있음(https://www.vqeg.org/media/4212/vqeg_hdtv_final_report_version_2.0.zip, 공개 다운로드). 이전에 받은 PDF는 깨져 있었음.

영상 본체는 CDVL 로그인이 필요해 아직 없음(VQEG_HDTV_3.zip, 87.5 GB 중 189 MB). 영상이 없으면 이 표는 어느 실험에 전송 오류 소재가 있는지 아는 용도로만 씀.

## 실험별 전송 오류(4001 후보) 포함 여부

| 실험 | 해상도/fps | 코덱 | 전송 오류 HRC | 오류 방식 |
|---|---|---|---|---|
| vqeghd1 | 1080p30 | MPEG-2 6~18 Mbps | HRC 1~4, 6~8, 10~14, 15 (코딩만: 5, 9) | IP 스트리밍, G.1050 case 133 c~g 버스트 손실 |
| vqeghd2 | 1080i30 | H.264, MPEG-2 | HRC 5~8 (짧은 버스트 0.7%, 긴 버스트 4.2%), 14~15 (비트 오류 3회) | JM/FFMPEG 시뮬레이션 |
| vqeghd3 | 1080p30 | MPEG-2, H.264 | HRC 2, 5, 8, 9, 10, 12, 13 (PLR 0.015~0.5%) | 버스트 손실. HRC 16~21은 VBR 코딩만 |
| vqeghd4 | 1080i25, 720p | H.264, MPEG-2 | HRC 1~8 (낮음~높음) | Tandberg 인코더+Anue 네트워크 에뮬레이터. HRC 9~15는 오류 없음 |
| vqeghd5 | 1080i25 | H.264, MPEG-2 | HRC 09~13 등 (PLR 0.125~2%) | 슬라이싱 오류와 프리징 오류 두 종류. 16 HRC x 9 SRC = 144 PVS |
| vqeghd6 | - | - | 비공개 | 데이터셋 비공개 |

## 활용 메모

- 4001(디코더 오류, ts_video_drop 포함) 실소재 검증에는 vqeghd5(슬라이싱/프리징 구분)와 vqeghd4(실장비 오류)가 가장 적합함. 둘 다 CDVL에서 키워드로 받아야 함.
- vqeghd3는 CDVL 링크 id 3021로 받던 중이었음.
- 이 소재는 AVI 등 비TS 포맷일 수 있어 TS 계열 규칙(103, 300.1.x)은 시험하기 어려움.
