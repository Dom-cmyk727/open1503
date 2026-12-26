# OPEN1503

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)

An open-source, clean-room **C++20** engine reimplementation for **Anno 1503**, supporting **Anno 1503 - History Edition** (Steam) and **Anno 1503 A.D.** (GOG Classic) on Windows and Linux.

> **Legal Notice:** OPEN1503 contains **no original game assets, binaries, or proprietary source code**. You must own a legal copy of Anno 1503 (History Edition or Classic); OPEN1503 reads your local installation directly at runtime. OPEN1503 is an independent open-source project and is not affiliated with or endorsed by Ubisoft, Blue Byte, Max Design, or Sunflowers.

## Key Features

- **History Edition & Classic Support** (`src/formats/`, `src/assets/`):
  - Auto-detects Steam History Edition and GOG Classic installations (or uses `OPEN1503_GAME_DIR` / `ANNO1503_GAME_DIR`).
  - Reads local `Anlagen.addon` / `Anlagen.dat`, `FigurenHeader.dat`, `Texte.dat`, scenarios, maps, textures, palettes, and localized audio directly from your game directory.
  - Compares parsed content digests instead of raw edition files, enabling cross-edition and cross-language multiplayer.
- **Deterministic Simulation Engine** (`src/sim/`):
  - Integer/fixed-point deterministic simulation covering city building, production chains, farming/forestry/mining, resident needs & housing progression, Knowledge & 38-tech research tree, shipping/trade routes, land & naval combat, diplomacy, pirates (paced from Citizen tier onward), Free Trader (staples including hides/leather, wool, and tools), and Classic/Improved AI opponents.
  - Endless World Generator (`Small`–`Huge` maps, `Small`–`Huge` islands up to `384×384` / `448×448` across all 6 climates) with multi-quadrant ore deposits, smoothed fertility, and active wildlife populations. It uses your original islands as they are; where none fits (the large sizes, or once all shapes are taken) it creates a new one: tectonics, erosion, rivers and rainfall draw the map, and pieces of your original islands paint it, joined where the seam shows least (`src/sim_load/src/island_builder.hpp`).
  - Settler+ city fires (spontaneous house ignition and fire spread) extinguished by 40-tile Fire Brigades, plus optional **Any-Side Road Access** for production buildings.
- **Hardware WebGPU Renderer & Visual Effects** (`src/render/`, `data/effects/`):
  - WebGPU (`wgpu-native`) 2D/isometric renderer with smooth continuous cursor-anchored zoom and 90° camera rotation.
  - Real-time GPU shallow-water coastal waves, shoreline surf & foam, flowing rivers, and ship wakes (toggleable live with `F3` or via **In-Game Menu -> Water / Gfx**).
  - Real-time burning building cutouts, embers, soot, and 60 fps multi-scale flame loops (`data/effects/building_fire.png`), plus parabolic Fire Brigade water jets, spray, and steam.
  - Killed soldiers fall as ragdolls carved out of the game's own pictures, thrown harder by an arrow than by a sword and hardest by a cannon; blood & gore is a separate option, off by default (**In-Game Menu -> Water / Gfx**).
  - Cannonballs smash holes, splinters, and cannons out of ships; a beaten ship blows up, breaks in two, and sinks slowly while its masts and crew go overboard.
- **Lockstep UDP Multiplayer** (`src/net/`, `src/app/`):
  - Up to **12 seats** (Human / AI / Open), LAN auto-discovery (`UDP 15031`), Direct IP:Port (`UDP 15030`, with clipboard copy/paste), 100 ms deterministic lockstep turns with adaptive RTT command delay (`1–6` turns), continuous state-hash desync detection & automatic compressed snapshot resync, Join-In-Progress, AI takeover on disconnect, Host Migration, and in-game chat.
- **Complete Playable UI & Audio** (`src/ui/`, `src/audio/`):
  - Main Menu (with build version footer), Singleplayer Endless World Generator (with 12-color banner picker), Scenario Browser, Save/Load (`*.o153save`), Multiplayer Lobby, In-Game Menu (`Esc`), Kontor/Warehouse & Trade (`K`), Trade Route Editor (`T`), Research Tree (`U`), Diplomacy (`F11`), Statistics (`F2`), Event Chronicle (`L`), optional road-connection point indicators, and Chat (`Enter`).
  - Native SDL3 multi-bus audio mixer (Master, Music, SFX, Speech) with PCM and Microsoft IMA-ADPCM (`0x0011`) WAV decoding.

## La Golondrina

This optional Spanish trade caravel starts **off** in every new world. Enable **Allow La Golondrina construction** in world setup or under **Esc → Game**. In multiplayer, the host controls the setting. The choice is saved with the world. Switching it off stops new orders while existing ships and paid orders continue.

Research the Medium Trader, then select the fourth merchant hull at either shipyard. It costs the same 2,500 gold, 25 t of wood, 10 t of cloth and 7 t of ropes. The ship has four 50 t holds, two troop spaces, 7,000 HP and space for two optional cannons. At full health it sails at 8.40 tiles per game second empty, 75% faster than the Large Trader, and 7.476 fully loaded under the standard cargo rules.

The original model in `tools/golondrina.cjs` generates the two sail poses, 16 headings, three zoom levels and shipyard icon. Run `node tools/golondrina.cjs` only when changing the artwork. CMake embeds the supplied sprites in the game.

## Requirements

- A legally purchased installation of **Anno 1503 - History Edition** (Steam) or **Anno 1503 A.D.** (GOG Classic).
- **Build tools:** CMake ≥ 3.25, Python 3.8+, and a C++20 compiler:
  - **Windows:** Visual Studio 2022+ (MSVC x64)
  - **Linux:** GCC 13+ or Clang 18+, Ninja, and SDL3 (`ANNO_SYSTEM_SDL=ON` in the `linux-*` presets, or pass `-DANNO_SYSTEM_SDL=OFF` to build and link SDL3 statically)
- Dependencies (`SDL3`, `wgpu-native`, `doctest`) are fetched automatically via CMake `FetchContent` with pinned SHA-256 checksums (see [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)).

## Building from Source

### Windows (MSVC x64)

```powershell
cmake --preset msvc
cmake --build --preset msvc --target open1503
```

### Linux (GCC / Clang)

```bash
cmake --preset linux-gcc
cmake --build --preset linux-gcc --target open1503
```

Additional presets in [`CMakePresets.json`](CMakePresets.json): `msvc-offline`, `linux-clang`, and `linux-asan`.

### Android (experimental)

See [`android/README.md`](android/README.md).

## Running OPEN1503

Point `OPEN1503_GAME_DIR` (or `ANNO1503_GAME_DIR`) at your local Anno 1503 installation if it is not in a default Steam/GOG folder, then run `open1503`:

```powershell
# Windows (PowerShell)
$env:OPEN1503_GAME_DIR = "C:\Program Files (x86)\Steam\steamapps\common\Anno 1503 - History Edition"
.\build\msvc\src\app\Release\open1503.exe
```

Useful command-line options:
- `open1503` — Launches into the Main Menu.
- `open1503 --endless [--seed 1503] [--players 4] [--map-size small|medium|large|huge] [--island-size small|medium|large|huge]` — Starts an Endless match directly.
- `open1503 --load <path.o153save>` — Loads a save file directly.
- `open1503 --lang de|en` — Forces German or English UI and game text.
- `open1503 --window 1920x1080` / `--fullscreen` / `--skip-intro` — Display and startup options.
- `open1503 --host [--port 15030] [--name Governor]` — Opens a hosted Multiplayer Lobby.
- `open1503 --join <host-ip> [--port 15030] [--name Admiral]` — Connects to a multiplayer host.
- `open1503 --mp-self-test` — Runs a local 6-peer (5+1 JIP) UDP lockstep verification.

## Running Tests

Unit tests run without game files (tests requiring original data automatically skip unless `ANNO1503_GAME_DIR` is set):

```powershell
cmake --build --preset msvc --target anno_formats_tests anno_assets_tests anno_audio_tests anno_render_tests anno_render_gpu_tests anno_sim_tests anno_net_tests anno_ui_tests anno_app_tests anno_test_support_tests
ctest --preset msvc --output-on-failure
python -I tools/lint_sim.py
```

Standalone browser/capture showcases for our procedural visual effects live in `tools/fire_showcase/`, `tools/ragdoll_showcase/`, and `tools/ship_showcase/`.

## Controls

| Input | Action |
|---|---|
| Arrow keys / `WASD` (+ `Shift` for 2.5×) / Right-drag | Pan camera |
| Mouse wheel / `+` `-` / `Home` | Smooth continuous zoom / reset zoom to 1:1 |
| `Q` / `E` | Rotate camera view (90° left / right) |
| `B` / `R` (or `,` / `.` / Middle-click) / `F` / `X` | Construction Menu / rotate building ghost / auto-fill fields or forest / demolish |
| Left-click / Left-drag box | Select building, ship, or multiple units |
| Right-click (`Shift` + Right-click to queue waypoints) | Sail/move/attack with selected ships or land units; right-click hills with Scout to prospect |
| `G` / `M` / `F4` | Land or board Scout / build Market House with Scout / cycle ships |
| `K` (or `C`) / `T` / `U` / `L` | Kontor Ledger / Trade Routes / Research Tree / Event Chronicle |
| `F11` / `F2` (or `Tab`) | Diplomacy & Treaties / Empire Statistics |
| `F3` | Toggle Enhanced Water vs Original Water |
| `P` / `F5` / `F6` / `F7` / `F8` | Pause / 1× / 2× / 4× / 8× speed (multiplayer host-only, max 2×) |
| `F10` / `F9` | Quick Save / Quick Load |
| `F1` / `Shift + F1` | Hotkey Reference / FPS & frame-time telemetry overlay |
| `F12` | Sandbox grant (+10M Gold & +5,000t goods, singleplayer only) |
| `Enter` / `Esc` | Multiplayer Chat / cancel tool or open In-Game Menu |

## Contributing & License

- **License:** GNU General Public License v3.0 or later ([`LICENSE`](LICENSE)). Third-party library licenses are listed in [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).
- **Contributing:** See [`CONTRIBUTING.md`](CONTRIBUTING.md) for our clean-room policy and code guidelines.
