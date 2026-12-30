"""Headless test of the worker's "character" command with tests/data/char_live.json (see make_char.py).

    python -I tests\\char_test.py <luajit.exe> <worker.lua> <pobRoot> [--texts]
"""
import json, pathlib, subprocess, sys, time

luajit, worker, pob_root = sys.argv[1:4]
want_text = "--texts" in sys.argv
here = pathlib.Path(__file__).parent
p = subprocess.Popen([luajit, worker, pob_root], cwd=pob_root + "\\src", stdin=subprocess.PIPE,
                     stdout=subprocess.PIPE, stderr=open(here / "char_test_stderr.log", "w", encoding="utf-8"),
                     text=True, encoding="utf-8")


def call(req):
    p.stdin.write(json.dumps(req) + "\n")
    p.stdin.flush()
    line = p.stdout.readline()
    if not line:
        raise SystemExit("worker closed stdout (see char_test_stderr.log)")
    return json.loads(line)


ev = json.loads(p.stdout.readline())
print("startup:", ev)
src = next((a for a in sys.argv[4:] if a.endswith(".json")), str(here / "data" / "char_live.json"))
char = json.loads(pathlib.Path(src).read_text(encoding="utf8"))
r = call({"id": 1, "cmd": "character", "char": char, "wantText": want_text})
print("character:", r.get("ok"), r.get("error"), f"{r.get('ms', 0):.0f} ms")
print("summary:", json.dumps(r.get("summary")), r.get("className"), r.get("ascendancy"), "mainFound", r.get("mainFound"))
for sk in r.get("skills") or []: print("  skill", sk)
print("report:", json.dumps(r.get("report"), indent=1))
if want_text:
    for slot, text in (r.get("texts") or {}).items():
        print(f"--- {slot}\n{text}")
r = call({"id": 2, "cmd": "node", "node": 1499})
print("node:", r.get("ok"), r.get("error"), r.get("lines"))
call({"id": 3, "cmd": "quit"})
ok = r.get("ok") is not None
