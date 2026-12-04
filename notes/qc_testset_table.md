# QC 항목별 테스트셋 현황

기준일: 2026-11-30. 데이터셋 위치와 검증 절차는 [vqa_dataset_survey.md](vqa_dataset_survey.md) 참고.

**열 설명**
- **단위 테스트**: [tests/make_samples.cmake](../tests/make_samples.cmake)로 만드는 320×240 합성 샘플. ctest로 실행함.
- **생성 실소재**: Xiph 원본을 1080i 방송형 TS로 인코딩한 뒤 손상을 넣은 샘플. 위치는 `T:\mkjang\dataset\VQA_QC\generated`, 정답은 같은 폴더의 `labels.json`.
- **공개·보유 데이터**: 외부에서 받았거나 원래 보유한 실제 자료.

| 항목 | 단위 테스트 | 생성 실소재 | 공개·보유 데이터 | 상태 |
|---|---|---|---|---|
| **4002.001** 블랙 | black5, black3, black_noisy, logo | black_2s, black_noisy, black_near_y16(정상), black_with_silence | 없음 | 충분 |
| **4002.003** 프리즈 | freeze_eof, freeze2f, still_gop, still_cut, motion | freeze_3s, freeze_2.0s, freeze_3s_2M/1M, freeze_2.5s_2M, freeze_0.5s(정상) | 없음 | 충분 |
| **4012** 컬러바 | smptebars, smptehdbars, ebubars10 | colorbar_smptehd_head, colorbar_ebu_mid | 없음 | 충분 |
| **4023** 중앙 정렬 | offcenter | offcenter_pillar, letterbox_center(정상) | 없음 | 충분 |
| **4022** 짧은 장면 | short_scene, short_dark, flash | short{2,4,8}_{0..4} 15개, 어두운 dark{15,30,50}_short{4,8}_{0..2} 18개 | `dataset\SBD` (AutoShot, ClipShots, PlanetEarth, RAI) | 자료는 충분. **재현율 33/33**(밝은 15 + 어두운 18, 생성 실소재), **PlanetEarth 11편 검출 3건**(실제 짧은 샷 1건 + 오검출 2건, 2026-12-03 구조 상관 조건 추가 후)(구 규칙 약 36건) |
| **4001.001** 매크로블로킹 | macroblock | ts_video_zero, ts_video_drop | VQEG HDTV 3(일시중지), utah-527 ATSC 수신 오류 녹화본(HIT) | **부족**: 실제 전송 오류 소재 1건 |
| **4024** 지각 화질 | test_pvq | 없음 | avt-vqdb 432개(4.13 GB, 받기 완료, `T:\mkjang\VQA\avt-vqdb`), SVT 2022(받기 완료, 정상 소재 오검출 확인용), LIVE-APV는 MOS가 없어 삭제함 | 자료 확보 완료, 평가는 안 함(2026-12-03 사용하지 않을 예정) |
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
- **받기 완료 (2026-12-01)**: 4024용 avt-vqdb 432개를 받음(평가는 보류 중). LIVE-APV 11개 zip(369 GB)도 받았으나 MOS를 구할 경로가 없어 삭제함.
- **가장 확실한 정답 자료**: Aurora 리포트가 붙은 내부 방송·광고 파일. 현재 PDF 2건뿐임.
- **생성 실소재 검증 결과**: `check_labels.py` 기준 MISS 0건, EXTRA 13건(2026-12-03 판정 "이상" 변경 후, 전부 동반 검출), MISS?(경계값) 없음. 종합 정리는 [evaluation_summary.md](evaluation_summary.md).
- **블랙·프리즈 경계값 정리 (2026-11-30)**: black_near_y16(Y=30)은 블랙 기준 밖이고 freeze_0.5s는 기준 2 s 미만이라, 둘 다 검출하지 않는 것이 규격대로임. 오검출 확인용 정상 샘플로 다시 라벨함. 대신 인코딩 노이즈가 있는 블랙(Y 14~18)을 pix_th=0(Y≤16)에서 놓치는 것을 확인해 blackdetect `pix_th`를 0.02(8비트 제한 범위 Y≤20)로 완화함. Aurora 규격(0 %)보다 느슨하지만 recall을 위해 택함. 단위 샘플 black_noisy와 생성 실소재 black_noisy 모두 검출되고 xiph_svt 오검출 0건.
- **103 TS 페이로드 0 검사 (2026-11-30)**: ts_video_zero는 0으로 채운 페이로드에서 NAL이 일찍 끝나 디코더가 정상 스트림으로 읽고 아무 오류도 내지 않음. 그래서 TS 단계에서 ES PID 페이로드가 4패킷 이상 연속 전부 0이면 103 "추정"으로 표시함(3패킷까지는 NAL 사이 0 패딩일 수 있어 허용). ts_video_zero HIT, xiph_svt 5개 오검출 0건.
- **ts_video_drop 4001.001 (2026-11-30)**: 패킷 유실로 3프레임이 빠지고 나머지는 은닉 처리되어 블록이 16px 단위로 밀림. 텍스처가 많은 인터레이스 소재라 밀린 블록의 공간 경계 강도가 블록 내부와 비슷해(중앙값 약 8 대 8) 기존 검출기로는 안 보였음. 디코더 오류 창(2초) 안에서만 직전 프레임과의 차분에도 같은 블록 경계 검사를 하도록 바꿔 검출함. 사람이 검수하므로 recall을 우선해 차분 검사도 완화 비율 2를 씀. 차분 검사는 정상 소재에서도 물결(ducks 프레임당 최대 60블록)·MPEG-2 블로킹(clean_mpeg2 173블록)에 걸려 오류 창 밖에서는 쓰지 않음. EXTRA는 8 → 9건(ts_sync_error 5.2 s 4001.001, 디코더가 같은 곳에서 MB 오류를 보고한 실제 은닉 손상이라 타당함), xiph_svt 5개 오검출 0건.
- **공개 데이터 검사 결과** (상세는 vqa_dataset_survey.md 7.1)
  - FATE 91개: 크래시 0건, 102/103 판정 타당함. MOV의 4001.001 검출은 edit list와 무관함. 12개는 QR·testsrc2 합성 패턴이라 평가에서 빼고, empty_edit_5s와 clip43qt3(SVQ1 저화질)는 실제로 깨진 정검출임. 진짜 오검출은 생성 실소재 ducks_take_off의 물결 수면이었음. 블록 내부 텍스처 조건을 추가해 없앰(EXTRA 10→8).
  - EBU: 101 라우드니스 값이 규격 허용오차 안에 들어옴. vqa CLI가 WAV를 직접 받지 않음.
  - PlanetEarth: 4022에 장면 안정성 조건을 추가함. 11편에서 오검출이 약 36건에서 5건으로 줄었음. 어두운 화면은 컷 기준을 밝기에 비례해 낮춰서 06편의 어두운 짧은 샷도 잡음(오검출 증가 없음).
  - 4022 재현율: 짧은 샷을 2/4/8프레임 끼워 넣은 생성 실소재 15개와 밝기를 15/30/50 %로 낮춘 어두운 18개를 모두 프레임 단위로 정확히 검출함. 어두운 샘플은 처음에 18개 전부 놓쳤고, 컷 기준·플래시 기준을 밝기 비례로 완화해 해결함(2026-12-01).
