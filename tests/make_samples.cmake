# Generate synthetic test samples with the ffmpeg CLI.
# Usage: cmake -DFFMPEG_EXE=<ffmpeg> -DOUT=<dir> -P make_samples.cmake
# Existing files are kept; delete tests/samples/ to regenerate.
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

# Note: graphs avoid ';' (CMake list separator); multi-part videos use several lavfi inputs + concat.
sample(black5.ts
  -f lavfi -i testsrc=${V}:d=2 -f lavfi -i color=c=black:${V}:d=5 -f lavfi -i testsrc=${V}:d=2
  -f lavfi -i sine=f=1000:sample_rate=48000:d=9
  -filter_complex [0:v][1:v][2:v]concat=n=3:v=1:a=0[v] -map [v] -map 3:a ${ENC})

sample(black3.ts
  -f lavfi -i testsrc=${V}:d=2 -f lavfi -i color=c=black:${V}:d=3 -f lavfi -i testsrc=${V}:d=2
  -f lavfi -i sine=f=1000:sample_rate=48000:d=7
  -filter_complex [0:v][1:v][2:v]concat=n=3:v=1:a=0[v] -map [v] -map 3:a ${ENC})

# Centered white square: 55x55 = 3.9 % of the frame, then 68x68 = 6.0 %.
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

# Frame 30 shown twice: one 2-frame freeze.
sample(freeze2f.ts
  -f lavfi -i testsrc=${V}:d=3,loop=loop=1:size=1:start=30
  -f lavfi -i sine=f=1000:sample_rate=48000:d=3 -map 0:v -map 1:a ${ENC})

sample(video_only.ts -f lavfi -i testsrc=${V}:d=3 -an ${ENC})

# Audio: 1 kHz sine at -20 dBFS with digital silence where noted (aevalsrc, one expression per channel).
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

# Two stereo audio streams: the second is silent 2..9 s (report channels 2 and 3).
sample(two_audio.ts
  -f lavfi -i testsrc=${V}:d=10 -f lavfi -i sine=f=1000:sample_rate=48000:d=10
  -f lavfi -i "aevalsrc=exprs='if(between(t,2,9),0,${SINE})':s=48000:d=10"
  -map 0:v -map 1:a -map 2:a ${ENC})

# Audio layout changes mid-stream: 5 s stereo tone, then 5 s of 5.1 silence (TS byte-concat).
sample(_layout_a.ts -f lavfi -i testsrc=${V}:d=5 -f lavfi -i sine=f=1000:sample_rate=48000:d=5 ${ENC})
sample(_layout_b.ts -f lavfi -i testsrc=${V}:d=5 -f lavfi -i aevalsrc=exprs=0|0|0|0|0|0:s=48000:d=5
  ${ENC} -ac 6 -output_ts_offset 5)
sample(layout_change.ts -i concat:${OUT}/_layout_a.ts|${OUT}/_layout_b.ts -c copy -f mpegts)

# black5.ts with 20 TS packets zeroed in the middle.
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

# --- track A2 ---
set(SINE5 -f lavfi -i sine=f=1000:sample_rate=48000:d=5)
sample(smptebars.ts
  -f lavfi -i testsrc=${V}:d=2 -f lavfi -i smptebars=${V}:d=1 -f lavfi -i testsrc=${V}:d=2 ${SINE5}
  -filter_complex [0:v][1:v][2:v]concat=n=3:v=1:a=0[v] -map [v] -map 3:a ${ENC})
sample(ebubars10.mov -f lavfi -i pal75bars=s=320x240:r=25:d=1 -c:v prores_ks -pix_fmt yuv422p10le)
# blue 1 s / red 5 frames / yellow 1 s (green has the same luma as red: scdet would miss it): short scene. blue / red 2 frames / blue: flash.
sample(short_scene.ts
  -f lavfi -i color=c=blue:${V}:d=1 -f lavfi -i color=c=red:${V},trim=end_frame=5 -f lavfi -i color=c=yellow:${V}:d=1
  -f lavfi -i sine=f=1000:sample_rate=48000:d=2
  -filter_complex [0:v][1:v][2:v]concat=n=3:v=1:a=0[v] -map [v] -map 3:a ${ENC})
sample(flash.ts
  -f lavfi -i color=c=blue:${V}:d=1 -f lavfi -i color=c=red:${V},trim=end_frame=2 -f lavfi -i color=c=blue:${V}:d=1
  -f lavfi -i sine=f=1000:sample_rate=48000:d=2
  -filter_complex [0:v][1:v][2:v]concat=n=3:v=1:a=0[v] -map [v] -map 3:a ${ENC})
# 200x200 picture padded to 320x240: 20 px left, 100 px right.
sample(offcenter.ts -f lavfi -i testsrc=s=200x200:r=30000/1001:d=2,pad=320:240:20:20:black ${SINE5} -shortest ${ENC})
# 1 s clean sine, then 0.1 s at 1.5x full scale: s16 flat tops.
sample(clip.wav
  -f lavfi -i sine=f=100:sample_rate=48000:d=1 -f lavfi -i "aevalsrc=1.5*sin(2*PI*100*t):s=48000:d=0.1"
  -filter_complex [0:a][1:a]concat=n=2:v=0:a=1[a] -map [a] -c:a pcm_s16le)
# Track B (container checks): PCR every 200 ms, PAT/PMT every 1 s (long GOP so keyframes don't force PAT),
# CBR with null packets, and a faststart MP4.
set(TONE3 -f lavfi -i sine=f=1000:sample_rate=48000:d=3)
sample(pcr200.ts -f lavfi -i testsrc=${V}:d=3 ${TONE3} ${ENC} -pcr_period 200)
sample(pat1s.ts -f lavfi -i testsrc=${V}:d=4 -f lavfi -i sine=f=1000:sample_rate=48000:d=4 ${ENC} -g 300 -pat_period 1)
sample(cbr.ts -f lavfi -i testsrc=${V}:d=3 ${TONE3} ${ENC} -b:v 500k -muxrate 2000000)
sample(clean.mp4 -f lavfi -i testsrc=${V}:d=3 ${TONE3}
  -c:v libopenh264 -b:v 1M -pix_fmt yuv420p -c:a aac -ac 2 -movflags +faststart -f mp4)
# 102-D MXF/PS: MPEG-2 OP1a MXF (footer + RIP written by the muxer) and an MPEG-2 program stream.
sample(clean.mxf -f lavfi -i testsrc=s=320x240:r=25:d=3 ${TONE3}
  -c:v mpeg2video -b:v 2M -pix_fmt yuv420p -c:a pcm_s16le -ar 48000 -f mxf)
sample(clean.mpg -f lavfi -i testsrc=${V}:d=3 ${TONE3} -c:v mpeg2video -b:v 2M -c:a mp2 -f mpeg)
# 4001: one black 16x16 macroblock on the grid at (64,64) of a flat grey picture, in frame 30 only.
sample(macroblock.ts
  -f lavfi -i "color=c=gray:${V}:d=3,drawbox=x=64:y=64:w=16:h=16:c=black:t=fill:enable='eq(n,30)'" ${TONE3}
  -map 0:v -map 1:a ${ENC})
