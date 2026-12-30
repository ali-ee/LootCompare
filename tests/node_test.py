"""Headless test of the worker's "node" command (Phase 3) on a character snapshot.

    python -I tests\\node_test.py <luajit.exe> <worker.lua> <pobRoot> [snapshot.json] [node ids...]
"""
import json, pathlib, subprocess, sys

luajit, worker, pob_root = sys.argv[1:4]
here = pathlib.Path(__file__).parent
rest = sys.argv[4:]
src = next((a for a in rest if a.endswith(".json")), str(here / "data" / "char_snapshot_20261229.json"))
ids = [int(a) for a in rest if a.isdigit()]
p = subprocess.Popen([luajit, worker, pob_root], cwd=pob_root + "\\src", stdin=subprocess.PIPE,
                     stdout=subprocess.PIPE, stderr=open(here / "node_test_stderr.log", "w", encoding="utf-8"),
                     text=True, encoding="utf-8")


def call(req):
    p.stdin.write(json.dumps(req) + "\n")
    p.stdin.flush()
    return json.loads(p.stdout.readline())


print("startup:", json.loads(p.stdout.readline()))
char = json.loads(pathlib.Path(src).read_text(encoding="utf8"))
char["resPenalty"] = -30
r = call({"id": 1, "cmd": "character", "char": char})
print("character:", r.get("ok"), r.get("error"))
allocated = [n for n, _ in char["nodes"]]
# an allocated notable (Killer Instinct 56453), an allocated small node, an unallocated one (1499), a bad id
ids = ids or [56453, allocated[3], 1499, 1]
ok = True
for n, node in enumerate(ids):
    r = call({"id": 10 + n, "cmd": "node", "node": node})
    print(f"\n== node {node}: ok={r.get('ok')} err={r.get('error')} {r.get('name')} ({r.get('type')}) mode={r.get('mode')}"
          f" nodes={r.get('nodes')} {r.get('ms', 0):.1f} ms")
    for line, tone in zip(r.get("lines") or [], r.get("tones") or []):
        print(f"    {tone or ' '} {line}")
call({"id": 99, "cmd": "quit"})
