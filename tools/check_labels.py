"""make_real_samples.py가 만든 labels.json과 vqa JSON 리포트를 비교함.

사용법: python3 tools/check_labels.py <샘플 폴더>   (각 파일 옆에 <파일>.json 리포트가 있어야 함)
- 기대 항목: status가 ERROR이고 구간이 기대 구간(±0.5 s)과 겹치면 HIT, 아니면 MISS.
  102-D는 sections의 result가 ok가 아니면 HIT.
- 기대하지 않은 ERROR 항목은 EXTRA로 출력(오검출 후보).
"""
import json
import os
import sys

TOL = 0.5
d = sys.argv[1]
labels = json.load(open(os.path.join(d, "labels.json"), encoding="utf-8"))
miss = extra = 0
for lab in labels:
    path = os.path.join(d, lab["file"] + ".json")
    if not os.path.exists(path):
        print(f"{lab['file']}: 리포트 없음")
        continue
    rep = json.load(open(path, encoding="utf-8"))
    items = {it["id"]: it for it in rep["items"]}
    sec = {s["id"]: dict(map(tuple, s["rows"])) for s in rep["sections"]}
    out, expected = [], set()
    for ex in lab["expect"]:
        expected.add(ex["item"])
        if ex["item"] == "102-D":
            ok = sec.get("102-D", {}).get("result", "ok") != "ok"
        else:
            it = items.get(ex["item"], {})
            ok = it.get("status") == "ERROR" and (ex["start"] is None or any(
                i["start_s"] <= ex["end"] + TOL and i["end_s"] >= ex["start"] - TOL for i in it["instances"]))
        tag = "HIT " if ok else ("MISS?" if ex.get("borderline") else "MISS")
        miss += not ok and not ex.get("borderline")
        out.append(f"{tag} {ex['item']}")
    for it in rep["items"]:
        if it["status"] == "ERROR" and it["id"] not in expected:
            span = ",".join(f"{i['start_s']:.1f}-{i['end_s']:.1f}" for i in it["instances"][:3])
            out.append(f"EXTRA {it['id']}[{span}]")
            extra += 1
    print(f"{lab['file']:<30} " + (" | ".join(out) or "OK (검출 없음)"))
print(f"\nMISS {miss}, EXTRA {extra} (MISS? 는 경계값 샘플이라 집계 제외)")
