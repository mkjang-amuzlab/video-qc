"""실제 영상 소스(Xiph SVT 1080p50 y4m)로 검사 항목별 테스트 파일과 정답 라벨을 만듦.

사용법: python tools/make_real_samples.py <y4m 폴더> <출력 폴더>
- ffmpeg가 PATH에 있어야 함.
- 출력: 방송형 1080i25 H.264/MP2 TS(CBR 16 Mbps) 위주 + labels.json(파일별 기대 검출 항목·구간).
- tests/make_samples.cmake(합성 패턴)와 달리 실제 영상 위에 손상을 넣는 것이 목적임.
"""
import json
import os
import subprocess
import sys

SRC_DIR, OUT = sys.argv[1], sys.argv[2]
SOURCES = sorted(f for f in os.listdir(SRC_DIR) if f.endswith(".y4m"))
DUR = 10  # 소스 길이(500프레임 @ 50p)

VIDEO = ["-c:v", "libx264", "-preset", "fast", "-b:v", "12M", "-maxrate", "12M", "-bufsize", "6M",
         "-flags", "+ildct+ilme", "-top", "1", "-g", "12", "-bf", "2", "-pix_fmt", "yuv420p"]
INTERLACE = "tinterlace=interleave_top,fieldorder=tff"  # 50p → 1080i25
TS = ["-c:a", "mp2", "-b:a", "192k", "-f", "mpegts", "-muxrate", "16M"]
# 핑크 노이즈 약 -20 dBFS 스테레오. 실제 소재처럼 무음이 아닌 배경음 역할.
NOISE = ["-f", "lavfi", "-i", f"anoisesrc=color=pink:amplitude=0.1:sample_rate=48000:duration={DUR},"
         "pan=stereo|c0=c0|c1=c0"]

labels = []


def ffmpeg(*args):
    subprocess.run(["ffmpeg", "-y", "-hide_banner", "-loglevel", "error", *args], check=True)


def make(name, src, vf="", af="", expect=(), extra_in=(), fc=None, out_fmt=TS, note="", br=None):
    """src 영상 + 핑크 노이즈로 name을 만들고 라벨을 기록함."""
    dst = os.path.join(OUT, name)
    if not os.path.exists(dst):
        args = ["-i", os.path.join(SRC_DIR, src), *extra_in, *NOISE]
        if fc:  # 입력이 여러 개라 filter_complex가 필요한 경우. 출력 라벨은 [v].
            args += ["-filter_complex", f"{fc},{INTERLACE}[v]", "-map", "[v]"]
        else:
            args += ["-vf", ",".join(x for x in (vf, INTERLACE) if x), "-map", "0:v"]
        args += ["-map", f"{1 + extra_in.count('-i')}:a"]  # 노이즈 입력은 맨 뒤
        if af:
            args += ["-af", af]
        tmp = os.path.join(OUT, "_tmp_" + name)  # 실패 시 반쯤 쓴 파일이 남아 다음 실행에서 건너뛰지 않도록
        v = VIDEO if not br else [br if x == "12M" else str(int(br[:-1]) // 2) + "M" if x == "6M" else x for x in VIDEO]
        ffmpeg(*args, *v, *out_fmt, tmp)
        os.replace(tmp, dst)
    labels.append({"file": name, "source": src, "expect": list(expect), "note": note})
    return dst


def e(item, start=None, end=None, **kw):
    return {"item": item, "start": start, "end": end, **kw}


# ---------- TS 패킷 조작 ----------
PKT = 188
NULL = bytes([0x47, 0x1F, 0xFF, 0x10]) + b"\xff" * 184
VPID, PMT_PID = 0x100, 0x1000  # ffmpeg mpegts 기본값


def pid(p):
    return ((p[1] & 0x1F) << 8) | p[2]


def ts_edit(src, name, fn, expect, note):
    """src TS를 패킷 리스트로 읽어 fn(pkts)로 고친 뒤 저장. 위치는 CBR이라 바이트 비율 ≈ 시간 비율."""
    dst = os.path.join(OUT, name)
    if not os.path.exists(dst):
        data = open(src, "rb").read()
        pkts = [bytearray(data[i:i + PKT]) for i in range(0, len(data) - PKT + 1, PKT)]
        fn(pkts)
        open(dst, "wb").write(b"".join(pkts))
    labels.append({"file": name, "source": os.path.basename(src), "expect": expect, "note": note})


def span(pkts, t0, t1):
    n = len(pkts)
    return range(int(n * t0 / DUR), int(n * t1 / DUR))


def replace_pid_with_null(target, t0, t1):
    def fn(pkts):
        for i in span(pkts, t0, t1):
            if pid(pkts[i]) == target:
                pkts[i][:] = NULL
    return fn


APID = 0x101  # 오디오(ffmpeg 기본값)


def get33(b, o):
    return ((b[o] >> 1) & 7) << 30 | b[o + 1] << 22 | (b[o + 2] >> 1) << 15 | b[o + 3] << 7 | b[o + 4] >> 1


def set33(b, o, v):
    v &= (1 << 33) - 1
    b[o:o + 5] = bytes([(b[o] & 0xF0) | ((v >> 29) & 0x0E) | 1, (v >> 22) & 0xFF, ((v >> 14) & 0xFE) | 1,
                        (v >> 7) & 0xFF, ((v << 1) & 0xFE) | 1])


def video_pes(pkts, t0, t1):
    """t0~t1 구간 비디오 PES 헤더: (패킷, PES 시작 오프셋, PTS+DTS 여부). PTS는 +9, DTS는 +14."""
    for i in span(pkts, t0, t1):
        p = pkts[i]
        if pid(p) != VPID or not p[1] & 0x40:
            continue
        o = 4 + (1 + p[4] if p[3] & 0x20 else 0)
        if p[o:o + 3] == b"\0\0\1":
            yield p, o, p[o + 7] >> 6 == 3


def pts_jump(pkts):
    """5 s 이후 비디오 PTS/DTS를 1 s 뒤로 밂: PTS 간격 1 s > 0.7 s."""
    for p, o, dts in video_pes(pkts, 5, DUR):
        set33(p, o + 9, get33(p, o + 9) + 90000)
        if dts:
            set33(p, o + 14, get33(p, o + 14) + 90000)


def dts_after_pts(pkts):
    p, o = next((p, o) for p, o, dts in video_pes(pkts, 5, DUR) if dts)
    set33(p, o + 9, get33(p, o + 14) - 900)  # PTS를 DTS보다 10 ms 앞으로


def dts_back(pkts):
    p, o = next((p, o) for p, o, dts in video_pes(pkts, 5, DUR) if dts)
    set33(p, o + 14, get33(p, o + 14) - 45000)  # DTS를 0.5 s 당김: 직전 PES보다 감소


def cc_errors(pkts):
    vids = [i for i in span(pkts, 3, 7) if pid(pkts[i]) == VPID]
    for i in vids[:: max(1, len(vids) // 5)][:5]:  # 5군데 CC를 2씩 건너뜀
        pkts[i][3] = (pkts[i][3] & 0xF0) | ((pkts[i][3] + 2) & 0x0F)


def sync_errors(pkts):
    for i in list(span(pkts, 5, 6))[:10]:
        pkts[i][0] = 0x00


def sync_loss(pkts):
    """5 s 지점 패킷 사이에 0x00 100바이트를 끼움: 정렬이 깨져 재동기 필요(300.1.1) + sync byte 오류(300.1.2)."""
    pkts.insert(span(pkts, 5, 6)[0], bytearray(100))


def tei_nulls(pkts):
    """null 패킷 10개에 TEI 비트를 켬. null이라 페이로드 손상 없이 300.2.1만 남음."""
    for i in [i for i in span(pkts, 5, 6) if pid(pkts[i]) == 0x1FFF][:10]:
        pkts[i][1] |= 0x80


def pat_crc(pkts):
    """PAT 섹션 1개의 transport_stream_id 바이트를 바꿔 CRC 불일치(300.2.2). 다음 PAT가 곧 와서 PAT 간격은 정상."""
    i = next(i for i in span(pkts, 5, 6) if pid(pkts[i]) == 0 and pkts[i][1] & 0x40)
    pkts[i][5 + pkts[i][4] + 4] ^= 0xFF


def pcr_pkts(pkts, t0, t1):
    for i in span(pkts, t0, t1):
        p = pkts[i]
        if pid(p) == VPID and p[3] & 0x20 and p[4] >= 7 and p[5] & 0x10:
            yield p


def pcr_gap(pkts):
    """5.0~5.3 s PCR 플래그를 끔(필드 바이트는 남아 adaptation field 안 쓰레기로 무시됨): PCR 간격 > 100 ms."""
    for p in pcr_pkts(pkts, 5, 5.3):
        p[5] &= ~0x10


def pcr_jitter(pkts):
    """PCR 3개(5, 5.5, 6 s 부근)를 +2 µs(54 tick) 밂: CBR 선형 예측 대비 500 ns 초과(300.2.4)."""
    for t in (5, 5.5, 6):
        p = next(pcr_pkts(pkts, t, t + 0.1))
        base = p[6] << 25 | p[7] << 17 | p[8] << 9 | p[9] << 1 | p[10] >> 7
        ext = (p[10] & 1) << 8 | p[11]
        v = base * 300 + ext + 54
        base, ext = (v // 300) % (1 << 33), v % 300
        p[6:12] = bytes([base >> 25 & 0xFF, base >> 17 & 0xFF, base >> 9 & 0xFF, base >> 1 & 0xFF,
                         (base & 1) << 7 | 0x7E | ext >> 8, ext & 0xFF])


def video_zero(pkts):
    """비디오 패킷 150개의 payload를 0으로 채움 → 디코딩 오류·매크로블로킹."""
    n = 0
    for i in span(pkts, 5, 7):
        p = pkts[i]
        if pid(p) != VPID or n >= 150:
            continue
        off = 4 + (1 + p[4] if p[3] & 0x20 else 0)
        p[off:] = bytes(PKT - off)
        n += 1


def video_drop(pkts):
    """비디오 패킷 300개를 null로 바꿈(CC 불연속 + 화면 손상)."""
    n = 0
    for i in span(pkts, 5, 7):
        if pid(pkts[i]) == VPID and n < 300:
            pkts[i][:] = NULL
            n += 1


def truncate(src, name, ratio, expect, note):
    dst = os.path.join(OUT, name)
    if not os.path.exists(dst):
        data = open(src, "rb").read()
        open(dst, "wb").write(data[: int(len(data) * ratio) + 77])  # +77: 패킷/박스 경계 중간에서 끊음
    labels.append({"file": name, "source": os.path.basename(src), "expect": expect, "note": note})


def main():
    os.makedirs(OUT, exist_ok=True)
    s = (SOURCES * 5)[:5]  # 소스가 5개 미만이면 돌려 씀

    # 정상 소재: 모든 항목에서 검출이 없어야 함(오검출 확인용).
    clean = [make(f"clean_{os.path.splitext(f)[0]}.ts", f, note="정상. 어떤 항목도 검출되면 안 됨") for f in SOURCES]
    clean = (clean * 3)[:3]
    make("clean_mpeg2.ts", s[0], note="정상 MPEG-2 버전",
         out_fmt=["-c:v", "mpeg2video", "-b:v", "15M", "-maxrate", "15M", "-bufsize", "3M", *TS[0:]])

    # 4002.001 블랙
    make("black_2s.ts", s[1], vf="drawbox=c=black:t=fill:enable='between(t,4,6)'",
         expect=[e("4002.001", 4, 6)])
    make("black_near_y16.ts", s[2], vf="drawbox=c=0x101010:t=fill:enable='between(t,4,6)'",
         note="Y=30 near-black. 블랙 기준(Y<=20) 밖이라 검출되면 오검출")
    make("black_noisy.ts", s[2], vf="drawbox=c=black:t=fill:enable='between(t,4,6)',noise=alls=4:allf=t:enable='between(t,4,6)'",
         expect=[e("4002.001", 4, 6)], note="인코딩 노이즈가 있는 블랙(Y 14~18)")
    make("black_with_silence.ts", s[3], vf="drawbox=c=black:t=fill:enable='between(t,4,6)'",
         af="volume=0:enable='between(t,4,6)'",
         expect=[e("4002.001", 4, 6), e("6002", 4, 6)], note="블랙+무음 동반 옵션 확인")

    # 4002.003 프리즈 (200번 프레임을 3초간 반복). 판정 기준은 AMUZ_TRANSCODED(블랙 0.2 s, 프리즈 2 s, 무음 1 s)
    make("freeze_3s.ts", s[4], fc="[0:v]split[a][b];[a][b]freezeframes=first=200:last=349:replace=200",
         expect=[e("4002.003", 4, 7)])
    # 저비트레이트(인코딩 노이즈·블록 변화가 큰 소재)에서도 프리즈가 검출되는지 확인
    for br, src in (("2M", s[4]), ("1M", s[0])):
        make(f"freeze_3s_{br}.ts", src, fc="[0:v]split[a][b];[a][b]freezeframes=first=200:last=349:replace=200",
             expect=[e("4002.003", 4, 7)], br=br, note=f"{br}bps 프리즈 3 s")
    make("freeze_2.5s_2M.ts", s[2], fc="[0:v]split[a][b];[a][b]freezeframes=first=200:last=324:replace=200",
         expect=[e("4002.003", 4, 6.5)], br="2M", note="2M 프리즈 2.5 s")
    make("freeze_2.0s.ts", s[3], fc="[0:v]split[a][b];[a][b]freezeframes=first=200:last=299:replace=200",
         expect=[e("4002.003", 4, 6)], note="정확히 2.0 s 프리즈(기준값과 같음). recall 우선이라 검출해야 함")
    make("freeze_0.5s.ts", s[0], fc="[0:v]split[a][b];[a][b]freezeframes=first=200:last=224:replace=200",
         note="0.5 s 프리즈. 기준 2 s 미만이라 검출되면 오검출")

    # 4012 컬러바 (시작 3초 슬레이트)
    make("colorbar_smptehd_head.ts", s[1], extra_in=["-f", "lavfi", "-i", f"smptehdbars=s=1920x1080:r=50:d={DUR}"],
         fc="[0:v][1:v]overlay=enable='lt(t,3)'", expect=[e("4012", 0, 3)])
    make("colorbar_ebu_mid.ts", s[2],
         extra_in=["-f", "lavfi", "-i", f"pal75bars=s=1920x1080:r=50:d={DUR}"],
         fc="[0:v][1:v]overlay=enable='between(t,4,6)'", expect=[e("4012", 4, 6)])

    # 4022 짧은 장면: 5 s에 A → S(L프레임, 25i 기준) → C로 하드 컷. 소스 조합 5개 x 길이 3종 = 재현율 측정용.
    # 짧은 샷 뒤에 A로 돌아오면 플래시 규칙에 걸리므로 다른 소스 C로 이어 붙임.
    for i in range(5):
        a, sh, c = s[i], s[(i + 1) % 5], s[(i + 2) % 5]
        for L in (2, 4, 8):
            d = L * 0.04
            make(f"short{L}_{i}.ts", a, extra_in=["-i", os.path.join(SRC_DIR, sh), "-i", os.path.join(SRC_DIR, c)],
                 fc=f"[0:v][1:v]overlay=enable='between(t,5,{5 + d - 0.01:.2f})'[x];"
                    f"[x][2:v]overlay=enable='gte(t,{5 + d - 0.01:.2f})'",
                 expect=[e("4022", 5, 5 + d, frames=L)], note=f"{a} → {sh} {L}프레임 → {c}")

    # 4022 어두운 짧은 샷: 위와 같은 구성을 루마 16+(Y-16)*k로 눌러 어둡게 함(k=0.15/0.3/0.5, 최대 Y 약 49/82/125).
    # scdet 점수는 화면 밝기에 비례해 작아져 밝은 소재보다 놓치기 쉬움. 어두운 컷 기준(kDarkY 등)의 여유 측정용.
    for k in (15, 30, 50):
        for i in range(3):
            a, sh, c = s[i], s[(i + 1) % 5], s[(i + 2) % 5]
            for L in (4, 8):
                d = L * 0.04
                make(f"dark{k}_short{L}_{i}.ts", a, extra_in=["-i", os.path.join(SRC_DIR, sh), "-i", os.path.join(SRC_DIR, c)],
                     fc=f"[0:v][1:v]overlay=enable='between(t,5,{5 + d - 0.01:.2f})'[x];"
                        f"[x][2:v]overlay=enable='gte(t,{5 + d - 0.01:.2f})',lutyuv=y='16+(val-16)*{k / 100}'",
                     expect=[e("4022", 5, 5 + d, frames=L)], note=f"밝기 k={k / 100}. {a} → {sh} {L}프레임 → {c}")

    # 4023 중앙 정렬
    make("offcenter_pillar.ts", s[3], vf="scale=1440:1080,pad=1920:1080:120:0:black",
         expect=[e("4023", 0, DUR)], note="좌 120px / 우 360px")
    make("letterbox_center.ts", s[4], vf="scale=1920:800,pad=1920:1080:0:140:black",
         note="상하 대칭 레터박스. 4023 검출되면 안 됨")

    # 6002 무음 / 6001 클리핑
    make("silence_3s.ts", s[0], af="volume=0:enable='between(t,3,6)'", expect=[e("6002", 3, 6)])
    make("silence_left_3s.ts", s[1], af="channelsplit[l][r];[l]volume=0:enable='between(t,3,6)'[l2];[l2][r]amerge",
         expect=[e("6002", 3, 6, channel=1)], note="왼쪽 채널만 무음")
    make("clip_pcm.mov", s[2], af="volume=30:enable='between(t,5,5.5)'",
         expect=[e("6001", 5, 5.5)], note="PCM 오디오라 클리핑 평탄부가 그대로 남음",
         out_fmt=["-c:a", "pcm_s16le", "-c:v", "prores_ks", "-profile:v", "2", "-pix_fmt", "yuv422p10le"])

    # TS 손상(300.x / 103 / 4001) — clean_* TS를 패킷 단위로 고침
    base = clean[0]
    ts_edit(base, "ts_cc_error.ts", cc_errors, [e("300.1.4", 3, 7)], "비디오 PID CC 5회 불연속")
    ts_edit(base, "ts_pat_gap.ts", replace_pid_with_null(0, 4, 6), [e("300.1.3", 4, 6)], "PAT 2초 누락(null로 대체)")
    ts_edit(base, "ts_pmt_gap.ts", replace_pid_with_null(PMT_PID, 4, 6), [e("300.1.5", 4, 6)], "PMT 2초 누락")
    ts_edit(base, "ts_sync_error.ts", sync_errors, [e("300.1.2", 5, 6)], "sync byte 10개 손상")
    ts_edit(base, "ts_sync_loss.ts", sync_loss,
            [e("300.1.1", 5, 5), e("300.1.2", 5, 5), e("300.2.4", 5, 5), e("102", note="크기가 188 배수 아님")],
            "패킷 사이 100바이트 끼움: sync 잃고 재동기. 끼운 바이트만큼 PCR 위치가 밀려 300.2.4, 파일 크기로 102 동반")
    ts_edit(base, "ts_tei.ts", tei_nulls, [e("300.2.1", 5, 6)], "null 패킷 10개 TEI=1")
    ts_edit(base, "ts_pat_crc.ts", pat_crc, [e("300.2.2", 5, 6)], "PAT 1개 CRC 불일치")
    ts_edit(base, "ts_pcr_gap.ts", pcr_gap, [e("300.2.3", 5, 5.3)], "5.0~5.3 s PCR 없음")
    ts_edit(base, "ts_pcr_jitter.ts", pcr_jitter, [e("300.2.4", 5, 6.1)], "PCR 3개 +2 µs")
    ts_edit(clean[1], "ts_video_zero.ts", video_zero, [e("103", 5, 7), e("4001.001", 5, 7)], "비디오 payload 150패킷 0으로")
    ts_edit(clean[2], "ts_video_drop.ts", video_drop,
            [e("300.1.4", 5, 7), e("103", 5, 7), e("4001.001", 5, 7)], "비디오 300패킷 유실")
    ts_edit(base, "ts_pid_gap.ts", replace_pid_with_null(APID, 2, 8), [e("300.1.6", 2, 8), e("300.2.5", 2, 8)],
            "오디오 PID 6초 누락(그동안 오디오 PTS도 끊겨 300.2.5 동반)")
    ts_edit(base, "ts_late_start.ts", replace_pid_with_null(APID, 0, 2), [e("300.3.3", 0, 2)],
            "오디오가 PMT 선언 후 2초 뒤에 시작")
    ts_edit(base, "ts_pts_gap.ts", pts_jump, [e("300.2.5", 5, 5)], "5초 이후 비디오 PTS/DTS +1초")
    ts_edit(base, "ts_dts_after_pts.ts", dts_after_pts, [e("300.3.1", 5, 5)], "비디오 PES 1개 PTS < DTS")
    ts_edit(base, "ts_dts_back.ts", dts_back, [e("300.3.2", 5, 5)], "비디오 PES 1개 DTS 0.5초 감소")

    # 102-D 잘림
    truncate(base, "trunc_ts_70.ts", 0.7, [e("102-D", note="TS 잘림"), e("102")], "70% 지점에서 패킷 중간 절단")
    mp4 = make("_full.mp4", s[3], out_fmt=["-c:a", "aac", "-b:a", "192k"])
    labels.pop()
    truncate(mp4, "trunc_mp4_nomoov.mp4", 0.8, [e("102-D", note="moov 누락"), e("102")], "faststart 없이 만든 MP4를 80%에서 절단")
    mxf = make("_full.mxf", s[4], out_fmt=["-c:v", "mpeg2video", "-b:v", "30M", "-maxrate", "30M", "-bufsize", "6M",
                                       "-c:a", "pcm_s16le", "-f", "mxf"])
    labels.pop()
    truncate(mxf, "trunc_mxf_80.mxf", 0.8, [e("102-D", note="MXF 잘림(D31)"), e("102")], "MXF 80% 절단")

    with open(os.path.join(OUT, "labels.json"), "w", encoding="utf-8") as f:
        json.dump(labels, f, ensure_ascii=False, indent=2)
    print(f"{len(labels)} files → {OUT}")


if __name__ == "__main__":
    main()
