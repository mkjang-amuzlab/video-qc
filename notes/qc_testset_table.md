# QC 항목별 테스트셋 현황

기준일: 2026-11-30. 데이터셋 위치와 검증 절차는 [vqa_dataset_survey.md](vqa_dataset_survey.md) 참고.

**열 설명**
- **단위 테스트**: [tests/make_samples.cmake](../tests/make_samples.cmake)로 만드는 320×240 합성 샘플. ctest로 실행함.
- **생성 실소재**: Xiph 원본을 1080i 방송형 TS로 인코딩한 뒤 손상을 넣은 샘플. 위치는 `T:\mkjang\dataset\VQA_QC\generated`, 정답은 같은 폴더의 `labels.json`.
- **공개·보유 데이터**: 외부에서 받았거나 원래 보유한 실제 자료.

| 항목 | 단위 테스트 | 생성 실소재 | 공개·보유 데이터 | 상태 |
|---|---|---|---|---|
| **4002.001** 블랙 | black5, black3, logo | black_2s, black_near_y16, black_with_silence | 없음 | 충분 |
| **4002.003** 프리즈 | freeze_eof, freeze2f, still_gop, still_cut, motion | freeze_3s, freeze_0.5s | 없음 | 충분. 저비트레이트 실소재는 부족 |
| **4012** 컬러바 | smptebars, smptehdbars, ebubars10 | colorbar_smptehd_head, colorbar_ebu_mid | 없음 | 충분 |
| **4023** 중앙 정렬 | offcenter | offcenter_pillar, letterbox_center(정상) | 없음 | 충분 |
| **4022** 짧은 장면 | short_scene, short_dark, flash | short{2,4,8}_{0..4} 15개 | `dataset\SBD` (AutoShot, ClipShots, PlanetEarth, RAI) | 자료는 충분. **재현율 15/15**(생성 실소재), **PlanetEarth 11편에서 실제 짧은 샷 1/1 검출, 오검출 5건**(구 규칙 약 36건) |
| **4001.001** 매크로블로킹 | macroblock | ts_video_zero, ts_video_drop | VQEG HDTV 3(일시중지) | **부족**: 실제 전송 오류 소재 없음 |
| **4024** 지각 화질 | test_pvq | 없음 | avt-vqdb 432개(4.13 GB, 받기 완료, `T:\mkjang\VQA\avt-vqdb`), LIVE-APV(받는 중), SVT 2022(일시중지) | 받는 중 |
| **103** 디코딩 오류 | corrupt, test_container(페이로드 0) | ts_video_zero, ts_video_drop, 잘림 3종 | FATE 91개 | 충분 |
| **102 / 102-D** 컨테이너 | clean.mp4/mxf/mpg | trunc_ts_70, trunc_mp4_nomoov, trunc_mxf_80 | FATE 91개 | 충분 |
| **101** 요약·라우드니스 | black5 (gop·loudness 행) | 전체 | EBU loudness test set v05 | 통과: I·LRA·True Peak 모두 Tech 3341/3342 허용오차 안 |
| **6001** 클리핑 | clip.wav | clip_pcm | EBU 세트(True Peak) | 충분 |
| **6002** 무음 | silence7, silence_left, silence_eof, two_audio, layout_change | silence_3s, silence_left_3s, black_with_silence | 없음 | 충분 |
| **300.1.1** TS sync loss | test_container | ts_sync_loss | 없음 | 충분 |
| **300.1.2** sync byte | test_container | ts_sync_error | 없음 | 충분 |
| **300.1.3** PAT | test_container, pat1s | ts_pat_gap | 없음 | 충분 |
| **300.1.4** CC | test_container | ts_cc_error, ts_video_drop | 없음 | 충분 |
| **300.1.5** PMT | test_container | ts_pmt_gap | 없음 | 충분 |
| **300.1.6** PID 누락 | test_container (noaudio, audiogap) | ts_pid_gap | 없음 | 충분 |
| **300.2.1~2.4** TEI, CRC, PCR 간격·정확도 | test_container, pcr200, cbr | ts_tei, ts_pat_crc, ts_pcr_gap, ts_pcr_jitter | 없음 | 충분 |
| **300.2.5** PTS 간격 | test_container (ptsgap) | ts_pts_gap, ts_pid_gap(동반) | 없음 | 충분 |
| **300.3.1** PTS < DTS | test_container (bframes 조작) | ts_dts_after_pts | 없음 | 충분 |
| **300.3.2** DTS 감소 | test_container (bframes 조작) | ts_dts_back | 없음 | 충분 |
| **300.3.3** 스트림 시작 지연 | test_container (latestart) | ts_late_start | 없음 | 충분 |
| **오검출 확인** (정상 소재) | motion, bframes 등 | clean 6개 | xiph_svt 5개 | 충분 |

**정리**
- **실제 자료가 부족함**: 4001은 실제 전송 오류로 깨진 소재가 없음. VQEG HDTV 3을 다시 받거나, Aurora 리포트가 있는 내부 파일을 써야 함.
- **TS 생성 실소재 추가 (2026-11-30)**: 300.1.1(패킷 사이 100바이트 삽입), 300.2.1(null 패킷 TEI), 300.2.2(PAT CRC), 300.2.3(PCR 0.3 s 누락), 300.2.4(PCR 3개 +2 µs) 5개를 만들었고 모두 HIT임. ts_sync_loss는 끼운 바이트 때문에 300.2.4와 102(크기가 188 배수 아님)도 함께 나오며, 이는 정상 판정이라 정답에 넣음.
- **받는 중**: LIVE-APV STREAM3. 4024용 avt-vqdb는 432개를 모두 받았고 평가는 보류 중임.
- **가장 확실한 정답 자료**: Aurora 리포트가 붙은 내부 방송·광고 파일. 현재 PDF 2건뿐임.
- **생성 실소재 검증 결과**: `check_labels.py` 기준 MISS 1건(ts_video_drop의 4001.001), 경계값 샘플 2건은 집계 제외.
- **103 TS 페이로드 0 검사 (2026-11-30)**: ts_video_zero는 0으로 채운 페이로드에서 NAL이 일찍 끝나 디코더가 정상 스트림으로 읽고 아무 오류도 내지 않음. 그래서 TS 단계에서 ES PID 페이로드가 4패킷 이상 연속 전부 0이면 103 "추정"으로 표시함(3패킷까지는 NAL 사이 0 패딩일 수 있어 허용). ts_video_zero HIT, xiph_svt 5개 오검출 0건.
- **ts_video_drop 4001.001 미검출**: 패킷 유실로 3프레임이 빠지고 나머지는 은닉 처리되어 블록이 16px 단위로 밀림. 텍스처가 많은 인터레이스 소재라 밀린 블록의 경계 강도가 블록 내부와 비슷해(중앙값 약 8 대 8) 경계 비율 기반 검출기로는 보이지 않음. 103과 300.1.4로는 검출됨. 추후 재검토.
- **공개 데이터 검사 결과** (상세는 vqa_dataset_survey.md 7.1)
  - FATE 91개: 크래시 0건, 102/103 판정 타당함. MOV의 4001.001 검출은 edit list와 무관함. 12개는 QR·testsrc2 합성 패턴이라 평가에서 빼고, empty_edit_5s와 clip43qt3(SVQ1 저화질)는 실제로 깨진 정검출임. 진짜 오검출은 생성 실소재 ducks_take_off의 물결 수면이었음. 블록 내부 텍스처 조건을 추가해 없앰(EXTRA 10→8).
  - EBU: 101 라우드니스 값이 규격 허용오차 안에 들어옴. vqa CLI가 WAV를 직접 받지 않음.
  - PlanetEarth: 4022에 장면 안정성 조건을 추가함. 11편에서 오검출이 약 36건에서 5건으로 줄었음. 어두운 화면은 컷 기준을 밝기에 비례해 낮춰서 06편의 어두운 짧은 샷도 잡음(오검출 증가 없음).
  - 4022 재현율: 짧은 샷을 2/4/8프레임 끼워 넣은 생성 실소재 15개를 모두 프레임 단위로 정확히 검출함.
