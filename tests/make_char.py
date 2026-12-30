"""Builds tests/data/char_live.json (a "character" command payload) from a PobProbe gear dump.

The tree comes from the worker's test build (the guide build, not the live tree: the probe dumps had none);
the gems are the live character's, typed from the Skills panel screenshot. Used by worker_test.py.
"""
import json, re, sys, pathlib

here = pathlib.Path(__file__).parent
dump = (here / "data" / "gear_dump_20261229.txt").read_text(encoding="utf8")
slot_of = {2: "Body Armour", 3: "Weapon 1", 4: "Weapon 2", 5: "Helmet", 6: "Amulet", 7: "Ring 1", 8: "Ring 2",
           9: "Gloves", 10: "Boots", 11: "Belt", 15: "Weapon 1 Swap", 16: "Weapon 2 Swap"}
flask_slot = {0: "Flask 1", 1: "Flask 2", 2: "Charm 1", 3: "Charm 2", 4: "Charm 3"}
items, inv, cur = [], None, None
for line in dump.splitlines():
    m = re.match(r"\[(\d+)\] ", line)
    if m:
        inv = int(m.group(1)); continue
    m = re.match(r"\s+ITEM slot=\((\d+),(\d+)\)", line)
    if m:
        x = int(m.group(1))
        slot = flask_slot.get(x) if inv == 12 else slot_of.get(inv)
        cur = {"slot": slot, "implicits": [], "explicits": [], "enchants": [], "runes": []}
        items.append(cur); continue
    if cur is None: continue
    m = re.match(r"\s+base=(.*?) \| unique/rare name=(.*)$", line)
    if m: cur["base"], cur["name"] = m.group(1), m.group(2); continue
    m = re.match(r"\s+summary valid=\d rarity=(\d) ilvl=(\d+).*corrupted=(\d)", line)
    if m: cur["rarity"], cur["ilvl"], cur["corrupted"] = int(m.group(1)), int(m.group(2)), m.group(3) == "1"; continue
    m = re.match(r"\s+MOD ([IEN]) \w+ gen=\d+ id=(\S+) .* v0=(-?\d+) v1=(-?\d+)", line)
    if m:
        key = {"I": "implicits", "E": "explicits", "N": "enchants"}[m.group(1)]
        cur[key].append({"id": m.group(2), "v": [int(m.group(3)), int(m.group(4))]})
# What the v0.3 dump added for the jacket.
for it in items:
    if it.get("name") == "Apocalypse Coat":
        it["quality"], it["sockets"], it["runes"] = 20, 2, ["Iron Rune", "Greater Iron Rune"]

xml = (here.parent / "Plugins/LootCompare/worker/test/test_build.xml").read_text(encoding="utf8")
spec = re.search(r'<Spec [^>]*nodes="([^"]*)"', xml).group(1)
nodes = [[int(n), 0] for n in spec.split(",") if n]
gems = [{"path": "Metadata/Items/Gems/SkillGem" + p, "name": n, "level": l, "quality": 0, "supports": []}
        for p, n, l in [("DaggerStab", "Dagger Stab", 13), ("BladeOfNight", "Blade of Night", 12),
                        ("ShadowAssault", "Shadow Assault", 12), ("EtherealKnives", "Ethereal Knives", 11),
                        ("GhostDance", "Ghost Dance", 12), ("Shroud", "Shroud", 11)]]
char = {"level": 70, "classId": 4, "ascendancy": 1, "nodes": nodes, "attributes": [], "jewelSockets": [],
        "items": items, "gems": gems, "mainSkill": "Dagger Stab"}
out = here / "data" / "char_live.json"
out.write_text(json.dumps(char, indent=1), encoding="utf8")
print(f"{len(items)} items, {sum(len(i['implicits']) + len(i['explicits']) for i in items)} mods, {len(nodes)} nodes -> {out}")
