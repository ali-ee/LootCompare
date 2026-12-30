"""Headless test of worker.lua: start it like the plugin does, load the test build, run one item and one node compare.

    python -I tests\\worker_test.py <luajit.exe> <worker.lua> <pobRoot> <build.xml>
"""
import json
import subprocess
import sys
import time

luajit, worker, pob_root, xml_path = sys.argv[1:5]
p = subprocess.Popen([luajit, worker, pob_root], cwd=pob_root + "\\src", stdin=subprocess.PIPE,
                     stdout=subprocess.PIPE, stderr=open("worker_test_stderr.log", "w", encoding="utf-8"),
                     text=True, encoding="utf-8")


def recv():
    line = p.stdout.readline()
    if not line:
        raise SystemExit("worker closed stdout (see worker_test_stderr.log)")
    return json.loads(line)


def call(req):
    p.stdin.write(json.dumps(req) + "\n")
    p.stdin.flush()
    return recv()


t = time.time()
ev = recv()
print("startup:", ev, f"({time.time() - t:.1f} s wall)")
if ev.get("event") != "ready":
    raise SystemExit(1)

print("ping:", call({"id": 1, "cmd": "ping"}))
xml = open(xml_path, encoding="utf-8").read()
r = call({"id": 2, "cmd": "build", "xml": xml})
print("build:", r.get("ok"), r.get("error"), f"{r.get('ms', 0):.0f} ms", json.dumps(r.get("summary")))

dagger = """Rarity: Rare
Spike Fang
Plate Piercer
Item Level: 82
Quality: 20
Implicits: 1
Ambushing Hits with this weapon Break 1800 Armour
198% increased Physical Damage
Adds 38 to 66 Physical Damage
24% increased Attack Speed
+29 to Dexterity
"""
r = call({"id": 3, "cmd": "item", "text": dagger})
print("item:", r.get("ok"), r.get("error"), f"{r.get('ms', 0):.1f} ms", r.get("item"))
for s in r.get("slots", []):
    print(f"  {s['slot']} (replacing {s['replacing']}), {s['ms']:.1f} ms:")
    for line in s["lines"]:
        print("    " + line)

r = call({"id": 4, "cmd": "item", "text": "garbage"})
print("bad item:", r.get("ok"), r.get("error"))
r = call({"id": 5, "cmd": "node", "node": 1499})
print("node:", r.get("ok"), r.get("error"), r.get("mode"), r.get("name"), r.get("nodes"), r.get("lines"))
r = call({"id": 6, "cmd": "nope"})
print("unknown:", r)
p.stdin.write(json.dumps({"id": 7, "cmd": "quit"}) + "\n")
p.stdin.flush()
print("quit:", recv(), "exit", p.wait(timeout=10))
