#!/usr/bin/env python3
"""vqa 테스트용 웹 UI (Python 표준 라이브러리만 사용).

서버 폴더의 영상 파일을 골라 템플릿·PVQ 옵션으로 build/vqa 를 실행하고,
결과(HTML/PDF/JSON)를 실행 이력과 함께 보여줌.

    python3 tools/webui.py [--port 8090] [폴더 ...]      # 기본 폴더: tests/samples real
    VQA_RUN_ARGS="-p 8090:8090" ./dev.sh python3 tools/webui.py   # 빌드 서버 컨테이너에서 실행

ponytail: 실행은 요청 스레드에서 동기 처리(끝날 때까지 응답 대기), 인증 없음.
내부망 테스트 전용이며, 여러 명이 쓰거나 긴 작업이 많아지면 작업 큐·인증을 붙일 것.
"""
import argparse
import html
import json
import subprocess
import time
import urllib.parse
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent  # 프로젝트 루트(컨테이너에서는 /src)
VQA = ROOT / "build" / "vqa"
RUNS = ROOT / "build" / "webui_runs"           # 실행마다 하위 폴더 1개: meta.json, report.*
EXTS = {".ts", ".m2ts", ".mts", ".mp4", ".mov", ".mxf", ".mpg", ".m3u8", ".wav", ".avi", ".mkv"}
TEMPLATES = ["AMUZ_ORIGIN", "AMUZ_TRANSCODED"]
SCAN_DIRS = []                                  # main()에서 채움(선택 가능한 파일의 루트 폴더)


def media_files():
    """SCAN_DIRS 아래 영상 파일 목록(프로젝트 루트 기준 상대 경로)."""
    out = []
    for d in SCAN_DIRS:
        if d.is_dir():
            out += sorted(str(p.relative_to(ROOT)) for p in d.rglob("*") if p.suffix.lower() in EXTS)
    return out


def run_vqa(rel, template, pvq):
    """vqa 1회 실행 후 실행 폴더 이름을 반환. rel은 media_files() 목록에 있는 값만 허용(경로 조작 방지)."""
    if rel not in media_files() or template not in TEMPLATES:
        raise ValueError("허용되지 않은 입력")
    run_id = time.strftime("%Y%m%d-%H%M%S") + f"-{time.time_ns() % 1000:03d}"
    out = RUNS / run_id
    out.mkdir(parents=True)
    cmd = [str(VQA), str(ROOT / rel), "--template", template, "--out", str(out / "report.json"),
           "--html", str(out / "report.html"), "--pdf", str(out / "report.pdf")]
    if pvq:
        cmd += ["--pvq", str(ROOT / "models")]
    t0 = time.time()
    p = subprocess.run(cmd, capture_output=True, text=True)
    meta = {"input": rel, "template": template, "pvq": pvq, "rc": p.returncode, "stderr": p.stderr[-2000:],
            "started": time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(t0)), "elapsed": round(time.time() - t0, 1)}
    try:  # 오류 항목 ID 요약(리포트가 없으면 비워 둠)
        items = json.loads((out / "report.json").read_text(encoding="utf-8"))["items"]
        meta["errors"] = [i["id"] for i in items if i["status"] == "ERROR"]
    except (OSError, ValueError, KeyError):
        meta["errors"] = None
    (out / "meta.json").write_text(json.dumps(meta, ensure_ascii=False), encoding="utf-8")
    return run_id


def history():
    """최근 실행 순으로 (run_id, meta) 목록."""
    rows = []
    for d in sorted(RUNS.glob("*/meta.json"), reverse=True):
        try:
            rows.append((d.parent.name, json.loads(d.read_text(encoding="utf-8"))))
        except (OSError, ValueError):
            pass
    return rows


def page():
    e = html.escape
    opts = "".join(f"<option>{e(f)}</option>" for f in media_files()) or "<option disabled>파일 없음</option>"
    tpls = "".join(f"<option>{t}</option>" for t in TEMPLATES)
    rows = ""
    for rid, m in history():
        if m["errors"] is None:
            res = f'<span class="err">실패 (rc={m["rc"]})</span> <small>{e(m.get("stderr", "").strip()[-200:])}</small>'
        elif m["errors"]:
            res = '<span class="err">오류</span> ' + e(", ".join(m["errors"]))
        else:
            res = '<span class="ok">정상</span>'
        links = " ".join(f'<a href="/runs/{rid}/report.{x}" target="_blank">{x.upper()}</a>'
                         for x in ("html", "pdf", "json") if (RUNS / rid / f"report.{x}").exists())
        rows += (f"<tr><td>{e(m['started'])}</td><td>{e(m['input'])}</td><td>{e(m['template'])}"
                 f"{' +PVQ' if m['pvq'] else ''}</td><td>{m['elapsed']} s</td><td>{res}</td><td>{links}</td></tr>")
    return f"""<!doctype html><html><head><meta charset="utf-8"><title>VQA 테스트</title><style>
body{{font-family:sans-serif;font-size:14px;max-width:1100px;margin:20px auto;padding:0 12px}}
form{{display:flex;gap:8px;align-items:center;flex-wrap:wrap;padding:12px;border:1px solid #ccc}}
select{{min-width:320px}}table{{width:100%;border-collapse:collapse;margin-top:16px}}
td,th{{border-bottom:1px solid #ddd;padding:5px;text-align:left;vertical-align:top}}
.ok{{color:#118811;font-weight:bold}}.err{{color:#e00;font-weight:bold}}small{{color:#888}}
</style></head><body><h2>VQA 테스트</h2>
<form method="post" action="/run" onsubmit="this.querySelector('button').disabled=true;this.querySelector('button').textContent='실행 중…'">
<select name="file">{opts}</select><select name="template">{tpls}</select>
<label><input type="checkbox" name="pvq"> PVQ (4024, 느림)</label><button>실행</button></form>
<p><small>검색 폴더: {e(", ".join(str(d.relative_to(ROOT)) if d.is_relative_to(ROOT) else str(d) for d in SCAN_DIRS))}</small></p>
<table><tr><th>시작</th><th>파일</th><th>템플릿</th><th>소요</th><th>결과</th><th>리포트</th></tr>{rows}</table>
</body></html>"""


class Handler(SimpleHTTPRequestHandler):
    def __init__(self, *a, **kw):
        super().__init__(*a, directory=str(RUNS), **kw)  # /runs/... 는 RUNS 폴더의 정적 파일로 서빙

    def send_text(self, body, code=200):
        data = body.encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        if self.path == "/":
            return self.send_text(page())
        if self.path.startswith("/runs/"):
            self.path = self.path[len("/runs"):]  # SimpleHTTPRequestHandler가 RUNS 밖으로 나가는 경로를 막음
            return super().do_GET()
        self.send_error(404)

    def do_POST(self):
        if self.path != "/run":
            return self.send_error(404)
        form = urllib.parse.parse_qs(self.rfile.read(int(self.headers.get("Content-Length", 0))).decode("utf-8"))
        try:
            run_vqa(form.get("file", [""])[0], form.get("template", [""])[0], "pvq" in form)
        except ValueError as ex:
            return self.send_text(html.escape(str(ex)), 400)
        self.send_response(303)  # 실행 후 목록으로 돌아감(새로고침 시 재실행 방지)
        self.send_header("Location", "/")
        self.end_headers()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8090)
    ap.add_argument("dirs", nargs="*", default=["tests/samples", "real"])
    args = ap.parse_args()
    SCAN_DIRS[:] = [(ROOT / d).resolve() for d in args.dirs]
    RUNS.mkdir(parents=True, exist_ok=True)
    print(f"VQA 테스트 UI: http://0.0.0.0:{args.port}/", flush=True)
    ThreadingHTTPServer(("0.0.0.0", args.port), Handler).serve_forever()


if __name__ == "__main__":
    main()
