# Third-party notices

Loot Compare (`LootCompare.dll` and its `worker\` folder) uses the third-party code below. Path of Building is
not shipped with the plugin: the "Update PoB" button downloads it from its GitHub releases into `pob\`.

| Component | Use | License |
|---|---|---|
| [Dear ImGui](https://github.com/ocornut/imgui) 1.93.0 | UI, compiled into the DLL | MIT |
| [JSON for Modern C++](https://github.com/nlohmann/json) 3.12.0 | worker protocol, compiled into the DLL | MIT |
| [miniz](https://github.com/richgel999/miniz) 11.3.2 | unpacking Path of Building, compiled into the DLL | MIT |
| [LuaJIT](https://github.com/LuaJIT/LuaJIT) 2.1 (commit b82d612) | `worker\luajit.exe`, `worker\lua51.dll` | MIT |
| [Path of Building Community (PoE2)](https://github.com/PathOfBuildingCommunity/PathOfBuilding-PoE2) | the calculator, downloaded at run time; its `LICENSE.md` is kept in `pob\<version>\` | MIT |

Also used, with thanks:

- [POEFixer](https://github.com/POEFixer/ExamplePlugin): `POEFixer\` is the POEFixer plugin SDK (headers and ImGui
  as the SDK ships them), needed to build. The plugin reads the game through the SDK.
- [Build Planner](https://github.com/POEFixer/BuildPlanner): the memory offsets and the reading approach in
  `CharacterReader`, `HoverReader` and `Offsets` (the fallback reads used when the SDK cannot answer) come from the
  Build Planner plugin, used with its author's permission.

Path of Exile and its content are the property of Grinding Gear Games; this plugin is not affiliated with or
endorsed by Grinding Gear Games.

## LuaJIT

```text
Copyright (C) 2005-2025 Mike Pall. All rights reserved.

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
documentation files (the "Software"), to deal in the Software without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to
permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of
the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
```

The Dear ImGui, nlohmann/json, miniz and Path of Building licences are MIT licences of the same wording, with the
copyright lines: Omar Cornut (Dear ImGui); Niels Lohmann (nlohmann/json); Rich Geldreich, RAD Game Tools and
Valve Software (miniz); David Gowor (Path of Building).
