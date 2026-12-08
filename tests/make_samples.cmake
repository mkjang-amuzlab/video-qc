# ffmpeg CLI로 합성 테스트 샘플을 생성함.
# 사용법: cmake -DFFMPEG_EXE=<ffmpeg> -DOUT=<dir> -P make_samples.cmake
# 기존 파일은 유지됨. 재생성하려면 tests/samples/를 삭제할 것.
file(MAKE_DIRECTORY "${OUT}")

set(V "s=320x240:r=30000/1001")
set(ENC -c:v libopenh264 -b:v 2M -pix_fmt yuv420p -c:a aac -ac 2 -ar 48000 -f mpegts)

function(sample name)
  if(EXISTS "${OUT}/${name}")
    return()
  endif()
  execute_process(COMMAND "${FFMPEG_EXE}" -y -v error ${ARGN} "${OUT}/${name}" RESULT_VARIABLE rc)
  if(NOT rc EQUAL 0)
    file(REMOVE "${OUT}/${name}")
    message(FATAL_ERROR "sample ${name} failed: ${rc}")
  endif()
endfunction()

# 참고: 그래프에서 ';'(CMake 리스트 구분자)를 피함. 다중 구간 영상은 lavfi 입력 여러 개 + concat 사용.
sample(black5.ts
  -f lavfi -i testsrc=${V}:d=2 -f lavfi -i color=c=black:${V}:d=5 -f lavfi -i testsrc=${V}:d=2
  -f lavfi -i sine=f=1000:sample_rate=48000:d=9
  -filter_complex [0:v][1:v][2:v]concat=n=3:v=1:a=0[v] -map [v] -map 3:a ${ENC})

# 인코딩 노이즈가 있는 블랙(Y 약 14~18): pix_th=0이면 놓침.
sample(black_noisy.ts -f lavfi -i color=c=black:${V}:d=3,noise=alls=4:allf=t ${ENC})

sample(black3.ts
  -f lavfi -i testsrc=${V}:d=2 -f lavfi -i color=c=black:${V}:d=3 -f lavfi -i testsrc=${V}:d=2
  -f lavfi -i sine=f=1000:sample_rate=48000:d=7
  -filter_complex [0:v][1:v][2:v]concat=n=3:v=1:a=0[v] -map [v] -map 3:a ${ENC})

# 중앙 흰색 사각형: 55x55 = 프레임의 3.9 %, 이후 68x68 = 6.0 %.
sample(logo.ts
  -f lavfi -i color=c=black:${V}:d=5,drawbox=x=132:y=92:w=55:h=55:c=white:t=fill
  -f lavfi -i color=c=black:${V}:d=5,drawbox=x=126:y=86:w=68:h=68:c=white:t=fill
  -f lavfi -i sine=f=1000:sample_rate=48000:d=10
  -filter_complex [0:v][1:v]concat=n=2:v=1:a=0[v] -map [v] -map 2:a ${ENC})

sample(freeze_eof.ts
  -f lavfi -i testsrc=${V}:d=2,tpad=stop_mode=clone:stop_duration=7
  -f lavfi -i sine=f=1000:sample_rate=48000:d=9 -map 0:v -map 1:a ${ENC})

sample(motion.ts
  -f lavfi -i testsrc=${V}:d=10 -f lavfi -i sine=f=1000:sample_rate=48000:d=10 -map 0:v -map 1:a ${ENC})

# 30번 프레임을 두 번 표시: 2프레임 freeze 1회.
sample(freeze2f.ts
  -f lavfi -i testsrc=${V}:d=3,loop=loop=1:size=1:start=30
  -f lavfi -i sine=f=1000:sample_rate=48000:d=3 -map 0:v -map 1:a ${ENC})

# 정지 노이즈 화면 4 s, GOP 12: I-frame마다 차이가 튀어 freezedetect 구간이 ~0.4 s마다 끊김 -> 하나로 이어져야 함.
sample(still_gop.ts -f lavfi -i color=gray:${V}:d=4,noise=alls=40 -an -g 12 ${ENC})
# 서로 다른 정지 화면 1.5 s씩, 사이에 컷(scdet 검출): 합치면 안 됨.
# (밝기가 같은 노이즈끼리는 scdet 점수가 기준 10 미만이라 컷으로 안 잡히므로 밝기를 다르게 함)
sample(still_cut.ts
  -f lavfi -i color=gray:${V}:d=1.5,noise=alls=40:all_seed=1
  -f lavfi -i color=0x404040:${V}:d=1.5,noise=alls=40:all_seed=2
  -filter_complex [0:v][1:v]concat=n=2:v=1:a=0[v] -map [v] -an -g 12 ${ENC})

# 24p를 59.94p로 올린 움직이는 화면: 같은 프레임이 2~3장씩 반복됨(1~2프레임 정지가 간격 0으로 이어짐) -> 프리즈 아님.
sample(pulldown.ts -f lavfi -i testsrc=s=320x240:r=24000/1001:d=4,fps=60000/1001 -an ${ENC})

# 시간 노이즈(매 프레임 바뀌는 화면)에서 45번 프레임을 한 번 더 표시: 고립된 1프레임 반복 = 짧은 프리즈.
# 노이즈는 손실 인코딩하면 반복 프레임도 달라지므로 무손실(ffv1) 160x120으로 만듦.
set(LL -an -c:v ffv1 -pix_fmt yuv420p -f matroska)
sample(shortfreeze.mkv -f lavfi -i color=gray:s=160x120:r=30000/1001:d=3,noise=alls=40:allf=t,loop=loop=1:size=1:start=46 ${LL})
# 같은 노이즈 5 s를 24p -> 29.97p로: 5프레임마다 1프레임 반복(주기적) -> 짧은 프리즈 아님.
# 45번과 3프레임 뒤에 1프레임씩 반복: 가까운 반복은 한 구간(끊김)으로 묶임.
sample(stutter.mkv -f lavfi -i color=gray:s=160x120:r=30000/1001:d=3,noise=alls=40:allf=t,loop=loop=1:size=1:start=46,loop=loop=1:size=1:start=49 ${LL})
sample(telecine30.mkv -f lavfi -i color=gray:s=160x120:r=24000/1001:d=5,noise=alls=40:allf=t,fps=30000/1001 ${LL})
# 텔레시네 4 s 지점 125번 프레임이 직전 프레임 복사로 바뀜(손실 은닉): 주기 위상 밖 반복 1건.
sample(telecine_loss.mkv -f lavfi -i color=gray:s=160x120:r=24000/1001:d=7,noise=alls=40:allf=t,fps=30000/1001,select=n-125,fps=30000/1001 ${LL})
# 46번에서 장면이 바뀐 직후 첫 프레임이 1번 더 나옴: 컷 직후 1프레임 반복(손실 은닉)
sample(cutrep.mkv -f lavfi -i color=gray:s=160x120:r=30000/1001:d=1.5,noise=alls=8:allf=t -f lavfi -i color=white:s=160x120:r=30000/1001:d=1.5,noise=alls=8:allf=t -filter_complex concat=n=2:v=1:a=0,loop=loop=1:size=1:start=46 ${LL})

sample(video_only.ts -f lavfi -i testsrc=${V}:d=3 -an ${ENC})

# 오디오: -20 dBFS 1 kHz 사인파, 명시된 구간은 디지털 무음 (aevalsrc, 채널당 표현식 1개).
set(SINE "0.1*sin(2*PI*1000*t)")
sample(silence7.ts
  -f lavfi -i testsrc=${V}:d=10
  -f lavfi -i "aevalsrc=exprs='if(between(t,2,9),0,${SINE})':s=48000:d=10" -map 0:v -map 1:a ${ENC})
sample(silence_left.ts
  -f lavfi -i testsrc=${V}:d=10
  -f lavfi -i "aevalsrc=exprs='if(between(t,2,5),0,${SINE})|${SINE}':s=48000:d=10" -map 0:v -map 1:a ${ENC})
sample(silence_eof.ts
  -f lavfi -i testsrc=${V}:d=4
  -f lavfi -i "aevalsrc=exprs='if(gte(t,2),0,${SINE})':s=48000:d=4" -map 0:v -map 1:a ${ENC})

# 스테레오 오디오 스트림 2개: 두 번째는 2..9 s 무음 (리포트의 채널 2, 3).
sample(two_audio.ts
  -f lavfi -i testsrc=${V}:d=10 -f lavfi -i sine=f=1000:sample_rate=48000:d=10
  -f lavfi -i "aevalsrc=exprs='if(between(t,2,9),0,${SINE})':s=48000:d=10"
  -map 0:v -map 1:a -map 2:a ${ENC})

# 스트림 도중 오디오 레이아웃 변경: 5 s 스테레오 톤 후 5 s 5.1 무음 (TS byte-concat).
sample(_layout_a.ts -f lavfi -i testsrc=${V}:d=5 -f lavfi -i sine=f=1000:sample_rate=48000:d=5 ${ENC})
sample(_layout_b.ts -f lavfi -i testsrc=${V}:d=5 -f lavfi -i aevalsrc=exprs=0|0|0|0|0|0:s=48000:d=5
  ${ENC} -ac 6 -output_ts_offset 5)
sample(layout_change.ts -i concat:${OUT}/_layout_a.ts|${OUT}/_layout_b.ts -c copy -f mpegts)

# black5.ts 중간의 TS 패킷 20개를 0으로 채움.
if(NOT EXISTS "${OUT}/corrupt.ts")
  file(COPY_FILE "${OUT}/black5.ts" "${OUT}/corrupt.ts")
  file(SIZE "${OUT}/corrupt.ts" size)
  math(EXPR mid "${size} / 188 / 2")
  execute_process(COMMAND dd if=/dev/zero "of=${OUT}/corrupt.ts" bs=188 seek=${mid} count=20 conv=notrunc
                  RESULT_VARIABLE rc OUTPUT_QUIET ERROR_QUIET)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "corrupt.ts failed")
  endif()
endif()

# --- 트랙 A2 ---
set(SINE5 -f lavfi -i sine=f=1000:sample_rate=48000:d=5)
sample(smptebars.ts
  -f lavfi -i testsrc=${V}:d=2 -f lavfi -i smptebars=${V}:d=1 -f lavfi -i testsrc=${V}:d=2 ${SINE5}
  -filter_complex [0:v][1:v][2:v]concat=n=3:v=1:a=0[v] -map [v] -map 3:a ${ENC})
sample(smptehdbars.ts -f lavfi -i smptehdbars=s=640x360:r=25:d=1 ${ENC})  # RP 219: 바가 가운데 3/4
sample(ebubars10.mov -f lavfi -i pal75bars=s=320x240:r=25:d=1 -c:v prores_ks -pix_fmt yuv422p10le)
# blue 1 s / red 5프레임 / yellow 1 s (green은 red와 luma가 같아 scdet이 놓침): 짧은 장면. blue / red 2프레임 / blue: flash.
sample(short_scene.ts
  -f lavfi -i color=c=blue:${V}:d=1 -f lavfi -i color=c=red:${V},trim=end_frame=5 -f lavfi -i color=c=yellow:${V}:d=1
  -f lavfi -i sine=f=1000:sample_rate=48000:d=2
  -filter_complex [0:v][1:v][2:v]concat=n=3:v=1:a=0[v] -map [v] -map 3:a ${ENC})
# 회색 1 s / 어두운 회색(Y 40) 5프레임 / 검정(Y 16) 1 s: 두 번째 컷은 scdet 점수 9.4로 10 미만이라 어두운 화면 기준으로만 잡힘.
sample(short_dark.ts
  -f lavfi -i color=c=0x808080:${V}:d=1 -f lavfi -i color=c=0x1c1c1c:${V},trim=end_frame=5 -f lavfi -i color=c=black:${V}:d=1
  -f lavfi -i sine=f=1000:sample_rate=48000:d=2
  -filter_complex [0:v][1:v][2:v]concat=n=3:v=1:a=0[v] -map [v] -map 3:a ${ENC})
sample(flash.ts
  -f lavfi -i color=c=blue:${V}:d=1 -f lavfi -i color=c=red:${V},trim=end_frame=2 -f lavfi -i color=c=blue:${V}:d=1
  -f lavfi -i sine=f=1000:sample_rate=48000:d=2
  -filter_complex [0:v][1:v][2:v]concat=n=3:v=1:a=0[v] -map [v] -map 3:a ${ENC})
# 200x200 화면을 320x240으로 패딩: 왼쪽 20 px, 오른쪽 100 px.
sample(offcenter.ts -f lavfi -i testsrc=s=200x200:r=30000/1001:d=2,pad=320:240:20:20:black ${SINE5} -shortest ${ENC})
# 1 s 정상 사인파 후 0.1 s는 풀스케일의 1.5배: s16 flat top 발생.
sample(clip.wav
  -f lavfi -i sine=f=100:sample_rate=48000:d=1 -f lavfi -i "aevalsrc=1.5*sin(2*PI*100*t):s=48000:d=0.1"
  -filter_complex [0:a][1:a]concat=n=2:v=0:a=1[a] -map [a] -c:a pcm_s16le)
# Track B (컨테이너 검사): PCR 200 ms마다, PAT/PMT 1 s마다 (키프레임이 PAT를 강제하지 않도록 long GOP),
# null 패킷 포함 CBR, 그리고 faststart MP4.
set(TONE3 -f lavfi -i sine=f=1000:sample_rate=48000:d=3)
sample(pcr200.ts -f lavfi -i testsrc=${V}:d=3 ${TONE3} ${ENC} -pcr_period 200)
sample(pat1s.ts -f lavfi -i testsrc=${V}:d=4 -f lavfi -i sine=f=1000:sample_rate=48000:d=4 ${ENC} -g 300 -pat_period 1)
# B-frame이 있어 비디오 PES에 PTS+DTS가 모두 들어감(300.3.1/300.3.2 조작용).
sample(bframes.ts -f lavfi -i testsrc=${V}:d=3 -an -c:v mpeg2video -bf 2 -b:v 2M -f mpegts)
sample(cbr.ts -f lavfi -i testsrc=${V}:d=3 ${TONE3} ${ENC} -b:v 500k -muxrate 2000000)
sample(clean.mp4 -f lavfi -i testsrc=${V}:d=3 ${TONE3}
  -c:v libopenh264 -b:v 1M -pix_fmt yuv420p -c:a aac -ac 2 -movflags +faststart -f mp4)
# 102-D MXF/PS: MPEG-2 OP1a MXF (footer + RIP는 muxer가 기록)와 MPEG-2 program stream.
sample(clean.mxf -f lavfi -i testsrc=s=320x240:r=25:d=3 ${TONE3}
  -c:v mpeg2video -b:v 2M -pix_fmt yuv420p -c:a pcm_s16le -ar 48000 -f mxf)
sample(clean.mpg -f lavfi -i testsrc=${V}:d=3 ${TONE3} -c:v mpeg2video -b:v 2M -c:a mp2 -f mpeg)
# 4001: 균일한 회색 화면의 (64,64) 그리드 위치에 검은 16x16 매크로블록 1개, 30번 프레임에만 존재.
sample(macroblock.ts
  -f lavfi -i "color=c=gray:${V}:d=3,drawbox=x=64:y=64:w=16:h=16:c=black:t=fill:enable='eq(n,30)'" ${TONE3}
  -map 0:v -map 1:a ${ENC})
# 4001: 30번 프레임만 아래 절반이 Y=U=V=0(초록 단색, 디코더가 못 받은 CTU). 장면 변화가 커서 컷으로도 잡힘.
sample(zerofill.ts
  -f lavfi -i "testsrc=${V}:d=3,format=yuv420p,geq=lum='if(eq(N,30)*gte(Y,H/2),0,lum(X,Y))':cb='if(eq(N,30)*gte(Y,H/2),0,cb(X,Y))':cr='if(eq(N,30)*gte(Y,H/2),0,cr(X,Y))'" ${TONE3}
  -map 0:v -map 1:a ${ENC})
