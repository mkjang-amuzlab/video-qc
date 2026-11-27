#!/usr/bin/env python3
"""vqa 테스트용 웹 UI (Python 표준 라이브러리만 사용).

서버 폴더의 영상 파일(여러 개 선택·업로드 가능)을 템플릿·파라미터·PVQ 옵션으로 build/vqa 에 차례로 돌리고,
파일별 진행률, 결과(HTML/PDF/JSON), 오류 위치를 바로 재생하는 리포트 페이지, 실행 간 결과 비교를 보여줌.

    python3 tools/webui.py [--port 8090] [폴더 ...]      # 기본 폴더: tests/samples real uploads
    VQA_RUN_ARGS="-p 8090:8090" ./dev.sh python3 tools/webui.py   # 빌드 서버 컨테이너에서 실행

ponytail: 작업자 스레드 1개가 대기열을 순서대로 처리, 진행 상태는 메모리에만 둠(서버 재시작 시 "중단됨"),
인증 없음. 내부망 테스트 전용임.
"""
import argparse
import html
import json
import queue
import re
import shutil
import subprocess
import threading
import time
import urllib.parse
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent  # 프로젝트 루트(컨테이너에서는 /src)
VQA = ROOT / "build" / "vqa"
RUNS = ROOT / "build" / "webui_runs"           # 실행마다 하위 폴더 1개: meta.json, report.*, preview.mp4, wave.jpg, thumbs/
PRESETS = ROOT / "build" / "webui_presets"     # 저장한 파라미터: <이름>.json (vqa 템플릿 JSON 형식 그대로)
UPLOADS = ROOT / "uploads"                     # 웹에서 업로드한 파일
EXTS = {".ts", ".m2ts", ".mts", ".mp4", ".mov", ".mxf", ".mpg", ".m3u8", ".wav", ".avi", ".mkv"}
# 내장 템플릿 값(src/tmpl.cpp builtin_template()·src/tmpl.h 기본값과 같게 유지할 것)
_COMMON = {"short_scene_frames": 8, "mb_area_pct": 0.05, "center_tol": 0.01, "clip_dbfs": -0.1, "clip_samples": 3,
           "black_with_silence": False, "freeze_with_silence": False}
BUILTIN = {"AMUZ_ORIGIN": {"black_s": 4.0, "freeze_s": 6.0, "silence_s": 6.0, "silence_db": -70.0, **_COMMON},
           "AMUZ_TRANSCODED": {"black_s": 0.2, "freeze_s": 2.0, "silence_s": 1.0, "silence_db": -70.0, **_COMMON}}
# 웹 UI에서 조정하는 파라미터: (템플릿 JSON 키, 표시 이름, 타입, 설명)
PARAMS = [
    ("black_s", "4002.001 블랙 지속(초 초과)", float, "검은 화면이 이 시간보다 길게 이어지면 오류로 잡음."),
    ("freeze_s", "4002.003 정지 지속(초 초과)", float, "화면이 멈춘(프레임 변화 없음) 구간이 이 시간보다 길면 오류로 잡음."),
    ("silence_s", "6002 무음 지속(초)", float, "오디오가 무음 레벨 이하로 이 시간 이상 이어지면 오류로 잡음."),
    ("silence_db", "무음 레벨(dB)", float, "이 레벨 이하의 오디오를 무음으로 봄. 낮출수록(예: -80) 더 조용해야 무음으로 판정함."),
    ("short_scene_frames", "4022 짧은 장면(프레임 이하)", int, "장면 전환 사이가 이 프레임 수 이하인 짧은 장면을 잡음."),
    ("mb_area_pct", "4001 블록 깨짐 면적(%)", float, "디코딩 오류로 깨진 매크로블록이 화면의 이 비율(%) 이상이면 잡음."),
    ("center_tol", "4023 중앙 허용 오차(비율)", float, "화면 중앙 위치 검사에서 허용하는 어긋남(화면 크기 대비 비율)."),
    ("clip_dbfs", "6001 클리핑 레벨(dBFS)", float, "샘플 크기가 이 레벨 이상이면 클리핑 후보로 봄(0 dBFS = 최대)."),
    ("clip_samples", "6001 클리핑 연속 샘플 수", int, "클리핑 레벨 이상인 샘플이 이 개수 이상 연속되면 클리핑으로 잡음."),
    ("black_with_silence", "블랙은 무음과 겹칠 때만", bool, "켜면 블랙 구간이 무음 구간과 겹칠 때만 오류로 잡음."),
    ("freeze_with_silence", "정지는 무음과 겹칠 때만", bool, "켜면 정지 구간이 무음 구간과 겹칠 때만 오류로 잡음."),
]
STAGES = {"ts": "TS 검사", "analyze": "디코딩 분석", "pvq": "PVQ", "preview": "미리보기 생성"}
NAME_RE = re.compile(r"[\w가-힣 .-]{1,40}")
FILE_RE = re.compile(r"[\w가-힣 .()+-]{1,120}")
RID_RE = re.compile(r"\d{8}-\d{6}-\d{3}")
MAX_THUMBS = 100                                # 실행당 썸네일 최대 개수(발생 시각 기준, 앞에서부터)
SCAN_DIRS = []                                  # main()에서 채움(선택 가능한 파일의 루트 폴더)
JOBS = queue.Queue()                            # 대기 중인 run_id
PROG = {}                                       # run_id -> 진행 표시 문자열(대기/실행 중인 작업만)
PROCS = {}                                      # run_id -> 실행 중인 하위 프로세스(취소 시 종료)
CANCELLED = set()                               # 취소 요청된 run_id


def media_files():
    """SCAN_DIRS 아래 영상 파일 목록(프로젝트 루트 기준 상대 경로)."""
    out = []
    for d in SCAN_DIRS:
        if d.is_dir():
            out += sorted(str(p.relative_to(ROOT)) for p in d.rglob("*") if p.suffix.lower() in EXTS)
    return out


def templates():
    """내장 템플릿 + 저장한 프리셋: 이름 -> 파라미터 값. 프리셋에 없는 키는 AMUZ_ORIGIN 값(vqa JSON 템플릿 규칙)."""
    t = dict(BUILTIN)
    for p in sorted(PRESETS.glob("*.json")):
        try:
            v = json.loads(p.read_text(encoding="utf-8"))
            t.setdefault(p.stem, {k: v.get(k, BUILTIN["AMUZ_ORIGIN"][k]) for k, *_ in PARAMS})
        except (OSError, ValueError):
            pass
    return t


def read_params(form, base):
    """폼 값을 파라미터 dict로 변환. 숫자가 아니면 ValueError. 체크박스는 있으면 True."""
    vals = {}
    for k, _, typ, _ in PARAMS:
        if typ is bool:
            vals[k] = k in form
            continue
        v = typ(form.get(k, [str(base[k])])[0])
        if v != v or v in (float("inf"), float("-inf")):
            raise ValueError(f"잘못된 값: {k}")
        vals[k] = v
    return vals


def preset_path(name):
    """프리셋 이름 검사 후 파일 경로. 이름은 NAME_RE, 내장 템플릿 이름은 쓸 수 없음."""
    name = name.strip()
    if not NAME_RE.fullmatch(name) or name in BUILTIN or name.startswith("."):
        raise ValueError("프리셋 이름은 한글·영문·숫자·공백·._- 1~40자, 내장 템플릿 이름 불가")
    return PRESETS / f"{name}.json"


def save_preset(name, params):
    p = preset_path(name)
    PRESETS.mkdir(parents=True, exist_ok=True)
    p.write_text(json.dumps({"name": p.stem, **params}, ensure_ascii=False), encoding="utf-8")


def write_meta(rid, meta):
    (RUNS / rid / "meta.json").write_text(json.dumps(meta, ensure_ascii=False), encoding="utf-8")


def load_run(rid):
    """(meta, report) 읽기. rid 형식이 틀리거나 리포트가 없으면 ValueError/OSError."""
    if not RID_RE.fullmatch(rid):
        raise ValueError("잘못된 실행 ID")
    return (json.loads((RUNS / rid / "meta.json").read_text(encoding="utf-8")),
            json.loads((RUNS / rid / "report.json").read_text(encoding="utf-8")))


def enqueue(files, template, pvq, params):
    """선택한 파일마다 실행 폴더·template.json·meta.json을 만들고 대기열에 넣음.
    파일은 media_files() 목록에 있는 값만 허용(경로 조작 방지)."""
    allowed, tpls = set(media_files()), templates()
    if not files or any(f not in allowed for f in files) or template not in tpls:
        raise ValueError("허용되지 않은 입력")
    changed = {k: v for k, v in params.items() if v != tpls[template][k]}
    for rel in files:
        rid = time.strftime("%Y%m%d-%H%M%S") + f"-{time.time_ns() // 1_000_000 % 1000:03d}"
        while (RUNS / rid).exists():  # 같은 밀리초 충돌 방지
            rid = rid[:-3] + f"{(int(rid[-3:]) + 1) % 1000:03d}"
        (RUNS / rid).mkdir(parents=True)
        if template not in BUILTIN or changed:  # JSON 템플릿은 AMUZ_ORIGIN 위에 덮어쓰므로 값 전체를 적음
            name = f"{template} 수정" if changed else template
            (RUNS / rid / "template.json").write_text(json.dumps({"name": name, **params}, ensure_ascii=False),
                                                     encoding="utf-8")
        write_meta(rid, {"input": rel, "template": template, "changed": changed, "pvq": pvq, "rc": None,
                         "started": time.strftime("%Y-%m-%d %H:%M:%S"), "elapsed": 0, "errors": None})
        PROG[rid] = "대기"
        JOBS.put(rid)


def cancel(rid):
    """대기 중이면 건너뛰게 하고, 실행 중이면 하위 프로세스를 종료함."""
    if rid not in PROG:
        raise ValueError("대기/실행 중인 작업이 아님")
    CANCELLED.add(rid)
    PROG[rid] = "취소 중"
    if rid in PROCS:
        PROCS[rid].terminate()


def delete_run(rid):
    if not RID_RE.fullmatch(rid) or rid in PROG or not (RUNS / rid).is_dir():
        raise ValueError("삭제할 수 없는 실행(실행 중이거나 없음)")
    shutil.rmtree(RUNS / rid)


def run_job(rid):
    """vqa --progress 실행(진행률을 PROG에 반영) 후 미리보기·파형·썸네일을 만들고 meta.json을 갱신."""
    out = RUNS / rid
    meta = json.loads((out / "meta.json").read_text(encoding="utf-8"))
    t0 = time.time()
    if rid not in CANCELLED:
        tmpl = out / "template.json"
        cmd = [str(VQA), str(ROOT / meta["input"]), "--template", str(tmpl) if tmpl.exists() else meta["template"],
               "--out", str(out / "report.json"), "--html", str(out / "report.html"), "--pdf", str(out / "report.pdf"),
               "--progress"]
        if meta["pvq"]:
            cmd += ["--pvq", str(ROOT / "models")]
        p = PROCS[rid] = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
        err = []
        for line in p.stderr:
            f = line.split()
            if len(f) == 3 and f[0] == "progress":
                PROG[rid] = f"{STAGES.get(f[1], f[1])} {f[2]}%"
            else:
                err.append(line)
        meta["rc"] = p.wait()
        meta["stderr"] = "".join(err)[-2000:]
        try:  # 오류 항목 ID 요약(리포트가 없으면 비워 둠)
            rep = json.loads((out / "report.json").read_text(encoding="utf-8"))
            meta["errors"] = [i["id"] for i in rep["items"] if i["status"] == "ERROR"]
            if rid not in CANCELLED:
                make_preview(rid, ROOT / meta["input"], rep)
        except (OSError, ValueError, KeyError):
            meta["errors"] = None
    meta["cancelled"] = rid in CANCELLED
    meta["elapsed"] = round(time.time() - t0, 1)
    write_meta(rid, meta)


def ffmpeg(*args):
    return subprocess.run(["ffmpeg", "-v", "error", "-y", *args], stdout=subprocess.DEVNULL,
                          stderr=subprocess.DEVNULL).returncode == 0


def make_preview(rid, src, rep):
    """브라우저가 TS를 직접 재생하지 못하므로 480p H.264(OpenH264)+AAC MP4를 만들고,
    그것으로 오디오 파형(wave.jpg, 이 FFmpeg 빌드엔 PNG 인코더 없음)과 발생 시각 썸네일(thumbs/<ms>.jpg)을 만듦. 실패하면 해당 파일 없이 넘어감.
    ponytail: 매번 전체 재인코딩, 긴 파일이 많아지면 H.264 입력은 -c copy 리먹스로 바꿀 것."""
    out = RUNS / rid
    dst, dur = out / "preview.mp4", rep.get("duration_s") or 0
    cmd = ["ffmpeg", "-v", "error", "-y", "-i", str(src), "-map", "0:v:0?", "-map", "0:a:0?",
           "-vf", "scale=-2:'min(480,trunc(ih/2)*2)'", "-c:v", "libopenh264", "-b:v", "1500k", "-c:a", "aac",
           "-b:a", "128k", "-movflags", "+faststart", "-progress", "pipe:1", str(dst)]
    p = PROCS[rid] = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    for line in p.stdout:
        if line.startswith("out_time_us=") and dur > 0 and line[12:].strip().isdigit():
            PROG[rid] = f"{STAGES['preview']} {min(100, int(int(line[12:]) / 1e4 / dur))}%"
    if p.wait() != 0 or rid in CANCELLED:
        dst.unlink(missing_ok=True)
        return
    PROG[rid] = "파형·썸네일 생성"
    ffmpeg("-i", str(dst), "-filter_complex", "showwavespic=s=1200x100:scale=sqrt:colors=0x66aaff",
           "-frames:v", "1", str(out / "wave.jpg"))
    times = sorted({round(i["start_s"], 1) for it in rep["items"] for i in it.get("instances") or []
                    if i.get("start_s") is not None})[:MAX_THUMBS]
    (out / "thumbs").mkdir(exist_ok=True)
    for t in times:
        if rid in CANCELLED:
            return
        ffmpeg("-ss", str(t), "-i", str(dst), "-frames:v", "1", "-vf", "scale=160:-2", "-q:v", "5",
               str(out / "thumbs" / f"{int(t * 1000)}.jpg"))


def worker():
    while True:
        rid = JOBS.get()
        if rid not in CANCELLED:
            PROG[rid] = "시작"
        try:
            run_job(rid)
        except Exception as ex:  # 작업 하나가 실패해도 대기열은 계속 처리
            print(f"작업 실패 {rid}: {ex}", flush=True)
        PROG.pop(rid, None)
        PROCS.pop(rid, None)
        CANCELLED.discard(rid)


def history():
    """최근 실행 순으로 (run_id, meta) 목록."""
    rows = []
    for d in sorted(RUNS.glob("*/meta.json"), reverse=True):
        try:
            rows.append((d.parent.name, json.loads(d.read_text(encoding="utf-8"))))
        except (OSError, ValueError):
            pass
    return rows


def rows_html():
    """실행 이력 표의 행들(2초마다 /rows 로 다시 받아 교체함). data-s는 결과 필터용 분류."""
    e = html.escape
    rows = ""
    for rid, m in history():
        if rid in PROG:
            s, res = "run", f'<span class="run">{e(PROG[rid])}</span>'
        elif m.get("cancelled"):
            s, res = "fail", '<span class="err">취소됨</span>'
        elif m["rc"] is None:
            s, res = "fail", '<span class="err">중단됨</span>'
        elif m["errors"] is None:
            s, res = "fail", (f'<span class="err">실패 rc={m["rc"]}</span>'
                              f'<small class="clip">{e(m.get("stderr", "").strip()[-200:])}</small>')
        elif m["errors"]:
            s, res = "err", f'<span class="err">오류 {len(m["errors"])}</span><small class="mono">{e(", ".join(m["errors"]))}</small>'
        else:
            s, res = "ok", '<span class="ok">정상</span>'
        links = " ".join(f'<a href="/runs/{rid}/report.{x}" target="_blank">{x.upper()}</a>'
                         for x in ("html", "pdf", "json") if (RUNS / rid / f"report.{x}").exists())
        has_rep = rid not in PROG and (RUNS / rid / "report.json").exists()
        if has_rep:
            links = f'<a class="play" href="/view/{rid}" target="_blank">▶ 재생</a> ' + links
        act = (f'<button type="button" class="sm" data-act="cancel" data-id="{rid}">취소</button>' if rid in PROG else
               f'<button type="button" class="sm danger" data-act="delete" data-id="{rid}">삭제</button>')
        cmp = f'<input type="checkbox" name="cmp" value="{rid}" aria-label="비교 선택">' if has_rep else ""
        chg = "".join(f"<small class='mono'>{e(k)}={e(str(v))}</small>" for k, v in m.get("changed", {}).items())
        d, _, f = m["input"].rpartition("/")
        rows += (f'<tr data-s="{s}"><td>{cmp}</td><td class="num">{e(m["started"])}</td>'
                 f'<td><b>{e(f)}</b><small>{e(d)}/</small></td><td>{e(m["template"])}'
                 f"{' <span class=run>PVQ</span>' if m['pvq'] else ''}{chg}</td><td class='num'>{m['elapsed']} s</td>"
                 f"<td>{res}</td><td class='links'>{links}</td><td>{act}</td></tr>")
    return rows or '<tr><td colspan="8" class="empty">실행 이력 없음 · 위에서 파일을 골라 실행하세요</td></tr>'


# 공통 스타일: 색은 :root 토큰으로만 지정(다크 모드는 토큰만 바꿈). 상태는 색+글자 배지로 표시함.
CSS = """:root{--bg:#f6f7fb;--card:#fff;--fg:#0f172a;--muted:#64748b;--line:#e2e8f0;--soft:#f1f5f9;
--pri:#4f46e5;--pri-h:#4338ca;--on-pri:#fff;--ok:#047857;--ok-bg:#d1fae5;--err:#b91c1c;--err-bg:#fee2e2;
--warn:#b45309;--warn-bg:#fef3c7;--run:#1d4ed8;--run-bg:#dbeafe;--hl:#fef9c3;
--mono:ui-monospace,SFMono-Regular,Consolas,"D2Coding",monospace}
@media(prefers-color-scheme:dark){:root{--bg:#0b1020;--card:#131a2e;--fg:#e2e8f0;--muted:#94a3b8;--line:#26304a;
--soft:#1a2238;--pri:#818cf8;--pri-h:#a5b4fc;--on-pri:#0b1020;--ok:#6ee7b7;--ok-bg:#064e3b;--err:#fca5a5;
--err-bg:#7f1d1d;--warn:#fcd34d;--warn-bg:#78350f;--run:#93c5fd;--run-bg:#1e3a8a;--hl:#3b3712}}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--fg);
font:14px/1.5 Pretendard,"Malgun Gothic","Apple SD Gothic Neo",system-ui,sans-serif}
header{background:var(--card);border-bottom:1px solid var(--line);padding:12px 24px;display:flex;align-items:baseline;
gap:12px;flex-wrap:wrap}
header h1{font-size:18px;margin:0}header .back{text-decoration:none;font-weight:600}
main{max-width:1280px;margin:0 auto;padding:20px 24px;display:grid;gap:16px}
.card{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:16px;min-width:0}
.card h2{font-size:15px;margin:0 0 12px}
a{color:var(--pri)}small,.muted{color:var(--muted)}td small,.params small{display:block}
.mono,.num{font-family:var(--mono);font-variant-numeric:tabular-nums}.num{white-space:nowrap}
input,select,button{font:inherit;color:inherit}
input:not([type=checkbox]),select{background:var(--card);border:1px solid var(--line);border-radius:6px;padding:4px 8px;
min-height:32px}
input:not([type=checkbox]):hover,select:hover{border-color:var(--muted)}
input:invalid{border-color:var(--err)}
button{min-height:32px;padding:4px 12px;border:1px solid var(--line);border-radius:6px;background:var(--card);
cursor:pointer;transition:background .15s,border-color .15s}
button:hover{background:var(--soft);border-color:var(--muted)}
button.primary{background:var(--pri);border-color:var(--pri);color:var(--on-pri);font-weight:600}
button.primary:hover{background:var(--pri-h);border-color:var(--pri-h)}
button.danger{color:var(--err)}button.sm{white-space:nowrap;min-height:28px;padding:2px 10px;font-size:13px}
:focus-visible{outline:2px solid var(--pri);outline-offset:2px}
input[type=checkbox]{width:16px;height:16px;margin:0 4px 0 0;accent-color:var(--pri);vertical-align:-3px;cursor:pointer}
label,summary{cursor:pointer}
.ok,.err,.run,.warn{display:inline-block;padding:0 8px;border-radius:999px;font-size:12px;font-weight:600;
line-height:20px;white-space:nowrap}
.ok{color:var(--ok);background:var(--ok-bg)}.err{color:var(--err);background:var(--err-bg)}
.run{color:var(--run);background:var(--run-bg)}.warn{color:var(--warn);background:var(--warn-bg)}
.tbl{overflow:auto;border:1px solid var(--line);border-radius:8px}
table{width:100%;border-collapse:collapse}
th{position:sticky;top:0;background:var(--soft);font-size:12px;color:var(--muted);font-weight:600;text-align:left;
padding:8px;white-space:nowrap}
td{border-top:1px solid var(--line);padding:8px;vertical-align:top}
tbody tr:hover td{background:var(--soft)}
.toolbar{display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin-bottom:12px}.grow{flex:1}
kbd{font-family:var(--mono);font-size:12px;border:1px solid var(--line);border-bottom-width:2px;border-radius:4px;
padding:0 5px;background:var(--soft)}
@media(prefers-reduced-motion:reduce){*{transition:none!important;scroll-behavior:auto!important}}"""


def head(title, css=""):
    return (f'<!doctype html><html lang="ko"><head><meta charset="utf-8">'
            f'<meta name="viewport" content="width=device-width,initial-scale=1"><title>{title}</title>'
            f"<style>{CSS}\n{css}</style></head><body>")


def page():
    e = html.escape
    tpls = templates()
    opts = "".join(f"<option>{e(f)}</option>" for f in media_files()) or "<option disabled>파일 없음</option>"
    topts = "".join(f"<option>{e(t)}</option>" for t in tpls)
    d = BUILTIN["AMUZ_ORIGIN"]
    fields = "".join(
        f'<div title="{e(desc)}">'
        + (f'<label class="chk"><input type="checkbox" name="{k}"{" checked" if d[k] else ""}>{e(lbl)}</label>'
           if typ is bool else
           f'<label>{e(lbl)} <input name="{k}" value="{d[k]}" required inputmode="decimal" '
           f'pattern="{"-?[0-9]+" if typ is int else "-?[0-9]*[.]?[0-9]+"}"></label>')
        + f"<small>{e(desc)}</small></div>"
        for k, lbl, typ, desc in PARAMS)
    presets = "".join(
        f'<span class="chip">{e(n)} <a href="/presets/{urllib.parse.quote(n)}.json" download="{e(n)}.json">JSON</a>'
        f'<button class="sm danger" formaction="/preset_delete" name="del" value="{e(n)}" formnovalidate '
        f'aria-label="프리셋 {e(n)} 삭제" onclick="return confirm(\'프리셋 {e(n)} 을(를) 삭제할까요?\')">삭제</button></span>'
        for n in tpls if n not in BUILTIN) or "<small>없음</small>"
    dirs = e(", ".join(str(d.relative_to(ROOT)) if d.is_relative_to(ROOT) else str(d) for d in SCAN_DIRS))
    return head("VQA 테스트", """.cols{display:grid;grid-template-columns:minmax(0,2fr) minmax(260px,1fr);gap:16px}
@media(max-width:800px){.cols{grid-template-columns:1fr}}
.lbl{display:block;font-weight:600;font-size:13px;margin-bottom:4px}
select[multiple]{width:100%;padding:4px;font-family:var(--mono);font-size:13px}
.side{display:flex;flex-direction:column;gap:10px}.side select{width:100%}.side hr{border:0;border-top:1px solid var(--line);margin:4px 0}
.up{display:flex;gap:6px;flex-wrap:wrap;align-items:center}.up input{flex:1;min-width:0}
details{margin-top:16px;border-top:1px solid var(--line);padding-top:12px}summary{font-weight:600}
.params{display:grid;grid-template-columns:repeat(auto-fill,minmax(250px,1fr));gap:8px;margin-top:12px}
.params>div{background:var(--soft);border-radius:8px;padding:8px 10px}
.params label{display:flex;justify-content:space-between;gap:8px;align-items:center;font-size:13px;font-weight:600}
.params label.chk{justify-content:flex-start}
.params input:not([type=checkbox]){width:88px;text-align:right;font-family:var(--mono)}
.params small{margin-top:2px;font-size:12px;line-height:1.4}
.presets{display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin-top:12px}
.chip{display:inline-flex;gap:8px;align-items:center;border:1px solid var(--line);border-radius:999px;padding:2px 3px 2px 12px}
.chip button{border-radius:999px}
td.links a{margin-right:6px;font-size:13px}a.play{font-weight:600}
td small.mono{font-size:12px;margin-top:2px}.clip{max-width:360px;overflow-wrap:anywhere}
.empty{text-align:center;color:var(--muted);padding:32px}""") + f"""
<header><h1>VQA 테스트</h1><span class="muted">영상 품질 검사 · 내부 테스트용</span></header><main>
<form class="card" method="post" action="/run"><h2>새 실행</h2>
<div class="cols"><div><label class="lbl" for="file">파일 <small style="display:inline">Ctrl/Shift로 여러 개 선택 · 차례로 실행됨</small></label>
<select id="file" name="file" multiple size="10" required>{opts}</select><small>검색 폴더: {dirs}</small></div>
<div class="side"><div><label class="lbl" for="tpl">템플릿 / 프리셋</label><select id="tpl" name="template">{topts}</select></div>
<label><input type="checkbox" name="pvq">PVQ (4024) 포함 <small style="display:inline">· 느림</small></label>
<button class="primary">선택한 파일 실행</button><hr>
<div><span class="lbl">파일 업로드</span><div class="up"><input type="file" id="up" multiple aria-label="업로드할 파일">
<button type="button" onclick="upload()">업로드</button></div>
<small id="upst" aria-live="polite">uploads/ 에 저장되어 파일 목록에 나타남</small></div></div></div>
<details open><summary>파라미터 <small style="display:inline">· 템플릿/프리셋을 바꾸면 그 값으로 초기화됨, 항목에 마우스를 올리면 설명</small></summary>
<div class="params">{fields}</div>
<div class="presets"><input name="preset_name" placeholder="프리셋 이름" maxlength="40" aria-label="프리셋 이름">
<button formaction="/preset" formnovalidate>현재 값 저장</button><small>같은 이름이면 덮어씀 ·</small>
<span class="lbl" style="margin:0">저장된 프리셋</span>{presets}</div></details></form>
<section class="card"><h2>실행 이력</h2>
<div class="toolbar"><input id="q" class="grow" placeholder="파일·템플릿 검색" aria-label="이력 검색">
<select id="fs" aria-label="결과 필터"><option value="">전체 결과</option><option value="ok">정상</option>
<option value="err">오류</option><option value="fail">실패·취소</option><option value="run">대기·실행 중</option></select>
<button type="button" onclick="compare()">선택 항목 비교</button></div>
<div class="tbl"><table><thead><tr><th></th><th>시작</th><th>파일</th><th>템플릿</th><th>소요</th><th>결과</th><th>리포트</th><th></th></tr></thead>
<tbody id="rows">{rows_html()}</tbody></table></div></section></main>
<script>const B={json.dumps(tpls, ensure_ascii=False)};const T=document.querySelector('[name=template]');
const tb=document.getElementById('rows'),Q=document.getElementById('q'),FS=document.getElementById('fs');
function fill(){{for(const[k,v]of Object.entries(B[T.value])){{const i=document.querySelector('[name='+k+']');
if(i.type==='checkbox')i.checked=v;else i.value=v;}}}}
T.onchange=fill;const t0=new URLSearchParams(location.search).get('t');if(t0&&B[t0]){{T.value=t0;fill();}}
function filt(){{const q=Q.value.toLowerCase(),s=FS.value;for(const tr of tb.rows)
tr.hidden=!(tr.textContent.toLowerCase().includes(q)&&(!s||tr.dataset.s===s));}}
Q.oninput=filt;FS.onchange=filt;
const checked=()=>[...tb.querySelectorAll('input[name=cmp]:checked')].map(x=>x.value);
function refresh(){{const sel=checked();fetch('/rows').then(r=>r.text()).then(h=>{{tb.innerHTML=h;
for(const v of sel){{const c=tb.querySelector('input[value="'+v+'"]');if(c)c.checked=true;}}filt();}});}}
setInterval(refresh,2000);
tb.onclick=ev=>{{const b=ev.target.closest('button[data-act]');if(!b)return;
if(b.dataset.act==='delete'&&!confirm('이 실행 결과를 삭제할까요?'))return;
fetch('/'+b.dataset.act+'/'+b.dataset.id,{{method:'POST'}}).then(r=>r.ok?refresh():r.text().then(alert));}};
function compare(){{const r=checked();if(r.length<2)return alert('비교할 실행을 2개 이상 체크하세요');
open('/compare?'+r.map(x=>'r='+x).join('&'));}}
async function upload(){{const st=document.getElementById('upst');
for(const f of document.getElementById('up').files){{
const ok=await new Promise(res=>{{const x=new XMLHttpRequest();x.open('POST','/upload?name='+encodeURIComponent(f.name));
x.upload.onprogress=e=>st.textContent=f.name+' '+Math.round(e.loaded*100/e.total)+'%';
x.onload=()=>{{if(x.status!==200)alert(f.name+': '+x.responseText);res(x.status===200);}};
x.onerror=()=>{{alert(f.name+': 업로드 실패');res(false);}};x.send(f);}});if(!ok)break;}}
location.reload();}}</script>
</body></html>"""


def view_page(rid):
    """미리보기 영상 + 타임라인 마커 + 오디오 파형 + 항목별 발생 위치(썸네일). 위치를 누르면 그 시각으로 이동해 재생함."""
    e = html.escape
    m, rep = load_run(rid)
    out, dur, fps = RUNS / rid, rep.get("duration_s") or 0, rep.get("fps") or 25
    items = marks = ""
    for it in rep["items"]:
        if not it.get("instances"):
            continue
        cls = {"ERROR": "err", "WARNING": "warn"}.get(it["status"], "ok")
        lis = ""
        for i in it["instances"]:
            if i.get("start_s") is None:
                continue
            s, en = i["start_s"], i.get("end_s") or i["start_s"]
            th = out / "thumbs" / f"{int(round(s, 1) * 1000)}.jpg"
            img = (f'<img src="/runs/{rid}/thumbs/{th.name}" loading="lazy" alt="">' if th.exists()
                   else '<span class="noimg"></span>')
            lis += (f'<li><a href="#" data-t="{s}" data-e="{en}">{img}<span><span class="num">{s:.3f}s ~ {en:.3f}s</span>'
                    f'{" · ch" + e(str(i["channel"])) if i.get("channel") is not None else ""}'
                    f'{"<small>" + e(i["note"]) + "</small>" if i.get("note") else ""}</span></a></li>')
            if dur > 0:
                marks += (f'<span class="mk {cls}" data-t="{s}" data-e="{en}" title="{e(it["id"])} {e(it["name"])} {s:.3f}s"'
                          f' style="left:{s / dur * 100:.3f}%;width:{max(0.0, (en - s) / dur * 100):.3f}%"></span>')
        more = " <small>(일부만 표시)</small>" if it.get("truncated") else ""
        items += (f'<h3><span class="{cls}">{e(it["status"])}</span> <span class="mono">{e(it["id"])}</span> '
                  f'{e(it["name"])} <small>{len(it["instances"])}건{more}</small></h3><ul>{lis}</ul>')
    has_v = (out / "preview.mp4").exists()
    video = (f'<video id="v" src="/runs/{rid}/preview.mp4" controls preload="auto"></video>' if has_v
             else "<p><span class='err'>미리보기 영상 없음</span> <small>생성 실패 또는 영상 트랙 없음</small></p>")
    wave = (f'<img id="wave" class="seek" src="/runs/{rid}/wave.jpg" alt="오디오 파형" title="오디오 파형(누르면 이동)">'
            if (out / "wave.jpg").exists() else "")
    return head("VQA 리포트 재생", """main{max-width:1600px}
.wrap{display:grid;grid-template-columns:minmax(0,3fr) minmax(300px,2fr);gap:16px;align-items:start}
@media(max-width:900px){.wrap{grid-template-columns:1fr}}
.player{position:sticky;top:12px}video{width:100%;display:block;background:#000;border-radius:6px}
.lab{font-size:12px;color:var(--muted);margin:10px 0 4px}
.tl{position:relative;height:22px;background:var(--soft);border:1px solid var(--line);border-radius:4px;cursor:pointer}
.mk{position:absolute;top:2px;bottom:2px;min-width:3px;padding:0;border-radius:2px;opacity:.8}
.mk.err{background:var(--err)}.mk.warn{background:var(--warn)}.mk.ok{background:var(--ok)}.mk:hover{opacity:1}
#ph{position:absolute;top:-3px;bottom:-3px;width:2px;background:var(--fg);pointer-events:none}
#wave{width:100%;height:56px;display:block;cursor:pointer;border-radius:4px;background:#000}
.ctl{display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin-top:12px}#now{margin-left:auto}
.list{max-height:calc(100vh - 110px);overflow:auto;padding:0}
.list h3{position:sticky;top:0;z-index:1;background:var(--card);margin:0;padding:10px 16px;font-size:14px;
border-bottom:1px solid var(--line)}
ul{margin:0;padding:6px 8px 10px;list-style:none}
li a{display:flex;gap:10px;align-items:center;padding:4px 8px;border-radius:6px;color:inherit;text-decoration:none;
border-left:3px solid transparent;transition:background .15s}
li a:hover{background:var(--soft)}li a.cur{background:var(--hl);border-left-color:var(--pri)}
li img,.noimg{width:112px;aspect-ratio:16/9;object-fit:cover;border-radius:4px;background:#000;flex:none}""") + f"""
<header><a class="back" href="/">← 목록</a><h1>{e(m["input"].rpartition("/")[2])}</h1>
<span class="muted">{e(m["input"])} · {e(m["template"])} · {e(m["started"])}</span>
<a href="/runs/{rid}/report.html" target="_blank">HTML 리포트</a></header>
<main><div class="wrap"><div class="player card">{video}
<div class="lab">검출 구간 <small style="display:inline">· 막대를 누르면 그 위치로 이동</small></div>
<div class="tl seek" id="tl">{marks}<i id="ph"></i></div>{'<div class="lab">오디오 파형</div>' + wave if wave else ""}
<div class="ctl"><label><input type="checkbox" id="loop">구간 반복</label>
<button type="button" onclick="step(-1)" aria-label="이전 프레임">◀ 1프레임</button>
<button type="button" onclick="step(1)" aria-label="다음 프레임">1프레임 ▶</button>
<span id="now" class="num" aria-live="off"></span></div>
<small>단축키 <kbd>,</kbd> <kbd>.</kbd> 프레임 이동 · <kbd>Space</kbd> 재생/정지 · 구간 반복은 마지막으로 누른 구간을 반복함</small></div>
<div class="list card">{items or '<p class="empty" style="padding:24px">검출 항목 없음</p>'}</div></div></main>
<script>const v=document.getElementById('v'),fps={fps},dur={dur};let A=null,E=null;
function step(n){{if(!v)return;v.pause();v.currentTime=Math.max(0,v.currentTime+n/fps);}}
document.querySelectorAll('[data-t]').forEach(a=>a.onclick=ev=>{{ev.preventDefault();ev.stopPropagation();if(!v)return;
document.querySelectorAll('.cur').forEach(x=>x.classList.remove('cur'));
const li=document.querySelector('li a[data-t="'+a.dataset.t+'"]');if(li){{li.classList.add('cur');li.scrollIntoView({{block:'nearest'}});}}
A=+a.dataset.t;E=Math.max(+a.dataset.e,A+0.5);v.currentTime=A;v.play();}});
document.querySelectorAll('.seek').forEach(el=>el.onclick=ev=>{{if(!v||!dur)return;
const r=el.getBoundingClientRect();v.currentTime=(ev.clientX-r.left)/r.width*dur;}});
document.addEventListener('keydown',ev=>{{if(!v||ev.target.tagName==='INPUT')return;
if(ev.key===',')step(-1);else if(ev.key==='.')step(1);
else if(ev.key===' '){{ev.preventDefault();v.paused?v.play():v.pause();}}}});
if(v)v.ontimeupdate=()=>{{const t=v.currentTime;
if(document.getElementById('loop').checked&&A!==null&&t>=E)v.currentTime=A;
document.getElementById('now').textContent='현재 '+t.toFixed(3)+' s (프레임 '+Math.round(t*fps)+')';
if(dur)document.getElementById('ph').style.left=(t/dur*100)+'%';}};</script>
</body></html>"""


def compare_page(rids):
    """여러 실행의 항목별 상태·발생 건수를 나란히 표시. 실행 간 다른 행은 강조함."""
    e = html.escape
    runs = [(rid, *load_run(rid)) for rid in rids]
    names, cols = {}, []
    for _, _, rep in runs:
        d = {}
        for it in rep["items"]:
            names.setdefault(it["id"], it["name"])
            n = len(it.get("instances") or [])
            d[it["id"]] = (it["status"], f'{n}{"+" if it.get("truncated") else ""}')
        cols.append(d)
    ths = "".join(f'<th><span class="fn">{e(m["input"].rpartition("/")[2])}</span><small>{e(m["template"])}'
                  + "".join(f" {e(k)}={e(str(v))}" for k, v in m.get("changed", {}).items())
                  + f'</small><small class="num">{e(m["started"])} · <a href="/view/{rid}" target="_blank">재생</a></small></th>'
                  for rid, m, _ in runs)
    body = ""
    for i in sorted(names, key=lambda x: [int(p) if p.isdigit() else p for p in re.split(r"[.]", x)]):
        cells = [c.get(i, ("-", "")) for c in cols]
        diff = len(set(cells)) > 1
        tds = "".join(f'<td><span class="{ {"ERROR": "err", "OK": "ok", "WARNING": "warn"}.get(s, "na")}">{e(s)}</span>'
                      f'{" <span class=num>" + n + "건</span>" if n and n != "0" else ""}</td>' for s, n in cells)
        body += (f'<tr class="{"diff" if diff else "same"}"><td class="num">{e(i)}</td><td>{e(names[i])}'
                 f'{" <small style=display:inline>· 다름</small>" if diff else ""}</td>{tds}</tr>')
    ndiff = body.count('class="diff"')
    return head("VQA 결과 비교", """main{max-width:1600px}.fn{display:block;color:var(--fg);font-size:13px}
th small{display:block;font-weight:400}.na{color:var(--muted);font-size:12px}
tr.diff td{background:var(--hl)}tr.diff td:first-child{box-shadow:inset 3px 0 var(--warn)}
.tbl{max-height:calc(100vh - 170px)}""") + f"""
<header><a class="back" href="/">← 목록</a><h1>결과 비교</h1>
<span class="muted">실행 {len(runs)}개 · 다른 항목 {ndiff}개</span></header>
<main><section class="card"><div class="toolbar"><label><input type="checkbox"
onchange="document.querySelectorAll('tr.same').forEach(r=>r.hidden=this.checked)">다른 항목만 보기</label></div>
<div class="tbl"><table><thead><tr><th>ID</th><th>항목</th>{ths}</tr></thead><tbody>{body}</tbody></table></div>
</section></main></body></html>"""


class Handler(SimpleHTTPRequestHandler):
    def __init__(self, *a, **kw):
        super().__init__(*a, directory=str(RUNS), **kw)  # /runs/... 는 RUNS 폴더의 정적 파일로 서빙

    def send_text(self, body, code=200, ctype="text/html; charset=utf-8"):
        data = body.encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def redirect(self, loc):
        self.send_response(303)  # 처리 후 목록으로 돌아감(새로고침 시 재전송 방지)
        self.send_header("Location", loc)
        self.end_headers()

    def do_GET(self):
        u = urllib.parse.urlsplit(self.path)
        path = u.path
        try:
            if path == "/":
                return self.send_text(page())
            if path == "/rows":
                return self.send_text(rows_html())
            if path.startswith("/view/"):
                return self.send_text(view_page(path[6:]))
            if path == "/compare":
                rids = urllib.parse.parse_qs(u.query).get("r", [])
                if len(rids) < 2:
                    raise ValueError("비교할 실행 2개 이상 필요")
                return self.send_text(compare_page(rids))
            if path.startswith("/presets/") and path.endswith(".json"):
                p = preset_path(urllib.parse.unquote(path[9:-5]))
                return self.send_text(p.read_text(encoding="utf-8"), ctype="application/json; charset=utf-8")
        except (OSError, ValueError, KeyError):
            return self.send_error(404)
        m = re.fullmatch(r"/runs/(\d{8}-\d{6}-\d{3})/preview\.mp4", path)
        if m and (RUNS / m[1] / "preview.mp4").exists():
            return self.send_video(RUNS / m[1] / "preview.mp4")
        if path.startswith("/runs/"):
            self.path = self.path[len("/runs"):]  # SimpleHTTPRequestHandler가 RUNS 밖으로 나가는 경로를 막음
            return super().do_GET()
        self.send_error(404)

    def send_video(self, f):
        """Range 요청 지원(없으면 브라우저가 재생 위치 이동을 못 함). 'bytes=a-b' 한 구간만 처리."""
        size = f.stat().st_size
        r = re.fullmatch(r"bytes=(\d*)-(\d*)", self.headers.get("Range", ""))
        a, b = 0, size - 1
        if r and not (r[1] or r[2]):
            r = None
        if r:
            a, b = (int(r[1]), min(int(r[2] or size - 1), size - 1)) if r[1] else (max(0, size - int(r[2])), size - 1)
            if a > b:
                self.send_response(416)
                self.send_header("Content-Range", f"bytes */{size}")
                return self.end_headers()
        self.send_response(206 if r else 200)
        self.send_header("Content-Type", "video/mp4")
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Content-Length", str(b - a + 1))
        if r:
            self.send_header("Content-Range", f"bytes {a}-{b}/{size}")
        self.end_headers()
        with f.open("rb") as fp:
            fp.seek(a)
            left = b - a + 1
            while left > 0 and (chunk := fp.read(min(1 << 16, left))):
                self.wfile.write(chunk)
                left -= len(chunk)

    def upload(self, query):
        """요청 본문 전체를 uploads/<이름>에 저장(multipart 아님, 브라우저가 파일을 그대로 보냄)."""
        name = urllib.parse.parse_qs(query).get("name", [""])[0]
        left = int(self.headers.get("Content-Length", 0))
        err = ("허용되지 않은 파일 이름/확장자" if not FILE_RE.fullmatch(name) or name.startswith(".")
               or Path(name).suffix.lower() not in EXTS else
               "같은 이름의 파일이 이미 있음" if (UPLOADS / name).exists() else None)
        if err:  # 본문을 다 읽어 버려야 클라이언트가 연결 끊김 대신 400 응답을 받음
            while left > 0 and (chunk := self.rfile.read(min(1 << 20, left))):
                left -= len(chunk)
            raise ValueError(err)
        dst = UPLOADS / name
        UPLOADS.mkdir(parents=True, exist_ok=True)
        tmp = UPLOADS / f".{name}.part"
        with tmp.open("wb") as fp:
            while left > 0 and (chunk := self.rfile.read(min(1 << 20, left))):
                fp.write(chunk)
                left -= len(chunk)
        if left:
            tmp.unlink()
            raise ValueError("업로드가 중간에 끊김")
        tmp.rename(dst)

    def do_POST(self):
        u = urllib.parse.urlsplit(self.path)
        path = u.path
        try:
            if path == "/upload":
                self.upload(u.query)
                return self.send_text("ok")
            if path.startswith("/cancel/"):
                cancel(path[8:])
                return self.send_text("ok")
            if path.startswith("/delete/"):
                delete_run(path[8:])
                return self.send_text("ok")
            if path not in ("/run", "/preset", "/preset_delete"):
                return self.send_error(404)
            form = urllib.parse.parse_qs(self.rfile.read(int(self.headers.get("Content-Length", 0))).decode("utf-8"))
            if path == "/preset_delete":
                preset_path(form.get("del", [""])[0]).unlink(missing_ok=True)
                return self.redirect("/")
            tpls, tpl = templates(), form.get("template", [""])[0]
            if tpl not in tpls:
                raise ValueError("허용되지 않은 템플릿")
            params = read_params(form, tpls[tpl])
            if path == "/preset":
                name = form.get("preset_name", [""])[0].strip()
                save_preset(name, params)
                return self.redirect("/?t=" + urllib.parse.quote(name))
            enqueue(form.get("file", []), tpl, "pvq" in form, params)
        except ValueError as ex:
            return self.send_text(html.escape(str(ex)), 400)
        self.redirect("/?t=" + urllib.parse.quote(tpl))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8090)
    ap.add_argument("dirs", nargs="*", default=["tests/samples", "real", "uploads"])
    args = ap.parse_args()
    SCAN_DIRS[:] = [(ROOT / d).resolve() for d in args.dirs]
    RUNS.mkdir(parents=True, exist_ok=True)
    threading.Thread(target=worker, daemon=True).start()
    print(f"VQA 테스트 UI: http://0.0.0.0:{args.port}/", flush=True)
    ThreadingHTTPServer(("0.0.0.0", args.port), Handler).serve_forever()


if __name__ == "__main__":
    main()
