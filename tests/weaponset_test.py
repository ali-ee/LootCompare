"""Weapon sets: every skill's DPS per weapon set it can use, and weapons compared in both sets (set II with the
best skill set II can use, unless the main skill can use it); req.sets picks the active set (1 or 2).

    python -I tests\\weaponset_test.py <luajit.exe> <worker.lua> <pobRoot> <snapshot.json with a Weapon 1 Swap item>
"""
import json, subprocess, sys, time
luajit, worker, pob, snap = sys.argv[1:5]
p = subprocess.Popen([luajit, worker, pob], cwd=pob + "\\src", stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                     stderr=subprocess.DEVNULL, text=True, encoding="utf-8")
def call(r):
    p.stdin.write(json.dumps(r) + "\n"); p.stdin.flush(); return json.loads(p.stdout.readline())
p.stdout.readline()
char = json.load(open(snap, encoding="utf8")); char["resPenalty"] = -30
t = time.time()
r = call({"id": 1, "cmd": "character", "char": char})
print("build", r.get("ok"), r.get("error"), "main", r["summary"].get("mainSkill"), "%.0f ms" % ((time.time() - t) * 1000))
for s in r.get("skills", []):
    f = lambda v: "-" if v is None else "%.0f" % v
    print("   %-22s dps %-6s set I %-6s set II %s" % (s["name"], f(s.get("dps")), f(s.get("set1")), f(s.get("set2"))))
for slot in ("Weapon 1", "Weapon 2", "Weapon 1 Swap", "Ring 1"):
    it = next(i for i in char["items"] if i.get("slot") == slot)
    f = {k: v for k, v in it.items() if k != "slot"}
    for sets in (1, 2):
        a = call({"id": 2, "cmd": "item", "fact": f, "sets": sets})
        print(slot, "sets", sets, a.get("ok"), a.get("error"), [(s["slot"], s["count"]) for s in a.get("slots", [])])
it = next(i for i in char["items"] if i.get("slot") == "Weapon 1")
a = call({"id": 3, "cmd": "item", "fact": {k: v for k, v in it.items() if k != "slot"}})
for s in a["slots"]:
    print("--", s["slot"]); print("   " + "\n   ".join(s["lines"][:6]))
