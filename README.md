# Loot Compare

A [POE2Fixer](https://github.com/POEFixer/ExamplePlugin) plugin for Path of Exile 2. Hover an item or a passive, with
the mouse or the controller, and a small window beside the game's tooltip shows how it would change **your current
character**, as [Path of Building (PoE2)](https://github.com/PathOfBuildingCommunity/PathOfBuilding-PoE2) computes it:
DPS, life, energy shield, resistances, attributes and the rest.

- **Your live character.** Your passive tree, gear and skill gems are read from the game and rebuilt in Path of
  Building whenever they change. No build import, no copy-pasting.
- **Items and passives.** Items in your inventory, stash, vendor windows and corpse loot are compared per slot they
  fit (both rings, both weapon slots). Passives are compared alone and with the path leading to them.
- **Readable.** Lines are grouped under **Attack**, **Defences** and **Stats**, with icons, the change aligned on the
  right (green better, red worse) and resistances with their totals: `+12% Fire Resistance (63% → 75%)`.
- **Mouse and controller.** Works with both of the game's interfaces.

## Install

In POE2Fixer, open **Plugins → Add from GitHub**, paste

```
https://github.com/ali-ee/LootCompare
```

and press **Add**. Or download `LootCompare.zip` from [Releases](https://github.com/ali-ee/LootCompare/releases/latest)
and extract it into the POE2Fixer folder (it creates `Plugins\LootCompare\`). Then enable **Loot Compare** in the
Plugins tab.

**First run:** Path of Building is not bundled. Open Loot Compare's settings and press **Update PoB**: it downloads
the latest PoE2 release from GitHub (about 500 MB to download, about 160 MB kept on disk) into `pob\`. Press it again
later to update.

Requires POE2Fixer 438 or later for the best results; older versions fall back to the plugin's own memory reads.

## Use

Hover an item or a passive. The window opens beside the game's tooltip, never over it, on the side you choose.
Press the toggle key (settings) to hide or show it.

## Performance

- Compares are near-instant: about 5 ms per slot (about 10 ms for an item that fits two slots).
- Your character is rebuilt in Path of Building in under a second (0.6 to 0.9 s) after you change gear, passives or
  gems. Path of Building starts in about 2 seconds.
- Path of Building runs as a separate background process and uses about 480 MB of RAM; the plugin itself very little.

## Settings

| Setting | What it does |
|---|---|
| Show the compare window | turns the window on or off |
| Campaign | where you are in the campaign: sets the resistance penalty (the game does not expose it) |
| Weapon set | compare weapons against the game's active set, or always set I or II |
| Sections | show or hide the Attack, Defences and Stats lines |
| Side, Text size, Toggle key | where the window opens, its text size and a key to hide it |
| Main skill | the skill whose DPS is shown: the game's or one you pick |
| Update PoB, Restart calculator | install or update Path of Building, restart it |

The **Character** card shows Path of Building's numbers next to the game's own, so you can see they match, and lists
what Path of Building cannot model. The closed **Diagnostics** card is for reporting problems.

## Limits

- Items on the ground are left out (drops are almost always unidentified).
- Weapons are compared against one weapon set only (the active one by default).
- Mods and passives Path of Building does not know are left out; the window says how many.
- Calculations use Path of Building's default configuration (no enemy, buff or condition settings); only the
  campaign resistance penalty is set by you (Campaign).
- The numbers are Path of Building's: a guide, not the game's own values.

## Build

Visual Studio 2022 with the "Desktop development with C++" workload, then:

```
tools\build_luajit.cmd        (once: builds worker\luajit.exe and lua51.dll)
build.cmd                     -> x64\Release\Plugins\LootCompare
tools\package.cmd             -> x64\Release\LootCompare.zip (the release zip)
```

| Path | What |
|---|---|
| `Plugins\LootCompare\src\` | the plugin: settings, compare window, game reads, the Path of Building process |
| `Plugins\LootCompare\worker\` | `worker.lua` (Path of Building headless, line-JSON protocol), `lib\character.lua` (live character to PoB) |
| `POEFixer\` | the POE2Fixer plugin SDK and ImGui |
| `lib\`, `third_party\LuaJIT\` | nlohmann/json, miniz, LuaJIT |
| `tests\` | headless tests of the worker on a saved character (`python -I tests\item_test.py <luajit.exe> <worker.lua> <pobRoot>`) |

## Licence and thanks

MIT, see [LICENSE](LICENSE). Third-party code and its licences: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
Thanks to [POEFixer](https://github.com/POEFixer/ExamplePlugin) for the plugin SDK and to
[Build Planner](https://github.com/POEFixer/BuildPlanner) for the game memory offsets, used with permission.

Path of Exile is a trademark of Grinding Gear Games. This plugin is not affiliated with or endorsed by Grinding Gear
Games.
