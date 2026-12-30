"""Headless test of the worker's "item" command (Phase 2): loads a character snapshot, then compares items
made from its own gear as if they were hovered.

    python -I tests\\item_test.py <luajit.exe> <worker.lua> <pobRoot> [snapshot.json]
"""
import copy, json, pathlib, subprocess, sys

luajit, worker, pob_root = sys.argv[1:4]
here = pathlib.Path(__file__).parent
src = sys.argv[4] if len(sys.argv) > 4 else str(here / "data" / "char_snapshot_20261229.json")
p = subprocess.Popen([luajit, worker, pob_root], cwd=pob_root + "\\src", stdin=subprocess.PIPE,
                     stdout=subprocess.PIPE, stderr=open(here / "item_test_stderr.log", "w", encoding="utf-8"),
                     text=True, encoding="utf-8")


def call(req):
    p.stdin.write(json.dumps(req) + "\n")
    p.stdin.flush()
    line = p.stdout.readline()
    if not line:
        raise SystemExit("worker closed stdout (see item_test_stderr.log)")
    return json.loads(line)


print("startup:", json.loads(p.stdout.readline()))
char = json.loads(pathlib.Path(src).read_text(encoding="utf8"))
char["resPenalty"] = -30
r = call({"id": 1, "cmd": "character", "char": char})
print("character:", r.get("ok"), r.get("error"), "dps", round(r["summary"]["dps"], 1))

by_slot = {i["slot"]: i for i in char["items"] if i.get("slot")}
cases = []
dagger = copy.deepcopy(by_slot["Weapon 2"])          # the off-hand dagger with +30% more added fire
for m in dagger["explicits"]:
    if m["id"].startswith("LocalAddedFireDamage"):
        m["v"] = [m["v"][0] * 1.3, m["v"][1] * 1.3]
cases.append(("stronger dagger", dagger))
cases.append(("Ring 1 itself", copy.deepcopy(by_slot["Ring 1"])))
big = copy.deepcopy(by_slot["Ring 1"])               # fire over the cap before and after: the over-cap line
for m in big["explicits"]:
    if m["id"].startswith("FireResist"):
        m["v"] = [200.0, 0.0]
cases.append(("Ring 1 with 200% fire", big))
if "Helmet" in by_slot:
    cases.append(("Helmet itself", copy.deepcopy(by_slot["Helmet"])))
charm = by_slot.get("Charm 1")
if charm:
    cases.append(("a charm", copy.deepcopy(charm)))

ok = True
for n, (label, fact) in enumerate(cases):
    r = call({"id": 10 + n, "cmd": "item", "fact": fact})
    print(f"\n== {label}: ok={r.get('ok')} err={r.get('error')} item={r.get('item')} note={r.get('note')}"
          f" skipped={r.get('skipped')} approx={r.get('approx')} {r.get('ms', 0):.0f} ms")
    ok = ok and r.get("ok", False)
    for s in r.get("slots") or []:
        print(f"  [{s['slot']}] {s['count']} changes, {s['ms']:.1f} ms")
        n = len(s["lines"])
        cols = [s.get(k) or [""] * n for k in ("stats", "values", "labels", "notes")]
        for line, tone, st, v, lb, nt in zip(s["lines"], s["tones"], *cols):
            print(f"    {tone or ' '} {line}" + (f"   | {st} | {v} | {lb} | {nt}" if st else ""))
call({"id": 99, "cmd": "quit"})
sys.exit(0 if ok else 1)
