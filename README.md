# OPEN1503

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)

An open-source, clean-room **C++20** engine reimplementation for **Anno 1503**, supporting **Anno 1503 - History Edition** (Steam) and **Anno 1503 A.D.** (GOG Classic) on Windows and Linux.

> **Legal Notice:** OPEN1503 contains **no original game assets, binaries, or proprietary source code**. You must own a legal copy of Anno 1503 (History Edition or Classic); OPEN1503 reads your local installation directly at runtime. OPEN1503 is an independent open-source project and is not affiliated with or endorsed by Ubisoft, Blue Byte, Max Design, or Sunflowers.

## Key Features

- **History Edition & Classic Support** (`src/formats/`, `src/assets/`):
  - Auto-detects Steam History Edition and GOG Classic installations (or uses `OPEN1503_GAME_DIR` / `ANNO1503_GAME_DIR`).
  - Reads local `Anlagen.addon` / `Anlagen.dat`, `FigurenHeader.dat`, `Texte.dat`, scenarios, maps, textures, palettes, and localized audio directly from your game directory.
- **Deterministic Simulation Engine** (`src/sim/`):
  - Integer/fixed-point deterministic simulation covering city building, production chains, farming/forestry/mining, resident needs & housing progression, Knowledge & 38-tech research tree, shipping/freight routes, naval combat, diplomacy, pirates, Free Trader, and AI opponents.
- **Hardware WebGPU Renderer & Enhanced Water** (`src/render/`):
  - WebGPU (`wgpu-native`) 2D/isometric renderer with smooth continuous cursor-anchored zoom and 90° camera rotation.
  - Real-time GPU shallow-water coastal waves, shoreline surf & foam, flowing rivers, and ship wakes (toggleable live with `F3` or via **In-Game Menu -> Water / Gfx**).
  - Killed soldiers fall as ragdolls carved out of the game's own pictures, thrown harder by an arrow than by a sword and hardest by a cannon; blood & gore is a separate option, off by default (**In-Game Menu -> Water / Gfx**).
  - Cannonballs smash holes, splinters and cannons out of ships; a beaten ship blows up, breaks in two and sinks slowly while its masts and crew go overboard.
- **Lockstep UDP Multiplayer** (`src/net/`, `src/app/`):
  - Up to **8–12 seats** (Human / AI / Open), LAN auto-discovery (`UDP 15031`), Direct IP:Port (`UDP 15030`), 100 ms deterministic lockstep turns, continuous state-hash desync detection & automatic compressed snapshot resync, Join-In-Progress, AI takeover on disconnect, Host Migration, and in-game chat.
- **Complete Playable UI & Audio** (`src/ui/`, `src/audio/`):
  - Main Menu, Singleplayer Endless World Generator, Scenario Browser, Save/Load (`*.o153save`), Multiplayer Lobby, In-Game Menu (`Esc`), Kontor/Warehouse & Trade (`K`), Ship Panel, Diplomacy (`D`), Statistics (`F2`), and Chat (`Enter`).
  - Native SDL3 multi-bus audio mixer (Master, Music, SFX, Speech) with PCM and Microsoft IMA-ADPCM (`0x0011`) WAV decoding.

## Requirements

- A legally purchased installation of **Anno 1503 - History Edition** (Steam) or **Anno 1503 A.D.** (GOG Classic).
- **Build tools:** CMake ≥ 3.25, Python 3.8+, and a C++20 compiler:
  - **Windows:** Visual Studio 2022+ (MSVC x64)
  - **Linux:** GCC 13+ or Clang 18+, Ninja, and SDL3 (`ANNO_SYSTEM_SDL=ON`)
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

## Running OPEN1503

Point `OPEN1503_GAME_DIR` (or `ANNO1503_GAME_DIR`) at your local Anno 1503 installation if it is not in a default Steam/GOG folder, then run `open1503`:

```powershell
# Windows (PowerShell)
$env:OPEN1503_GAME_DIR = "C:\Program Files (x86)\Steam\steamapps\common\Anno 1503 - History Edition"
.\build\msvc\src\app\Release\open1503.exe
```

Useful command-line options:
- `open1503` — Launches into the Main Menu.
- `open1503 --endless [--seed 1503] [--players 4]` — Starts an Endless match directly.
- `open1503 --host [--port 15030] [--name Governor]` — Opens a hosted Multiplayer Lobby.
- `open1503 --join <host-ip> [--port 15030] [--name Admiral]` — Connects to a multiplayer host.
- `open1503 --mp-self-test` — Runs a local 2-peer UDP lockstep verification.

## Running Tests

Unit tests run without game files (tests requiring original data automatically skip unless `ANNO1503_GAME_DIR` is set):

```powershell
cmake --build --preset msvc --target anno_formats_tests anno_sim_tests anno_net_tests anno_ui_tests anno_audio_tests anno_app_tests
ctest --preset msvc --output-on-failure
```

## Controls

| Input | Action |
|---|---|
| Arrow keys / `WASD` / Right-drag | Pan camera |
| Mouse wheel / `Home` | Smooth continuous zoom / reset zoom |
| `Q` / `E` or `,` / `.` | Rotate camera view (90° steps) |
| Left-click ship / building | Select entity |
| Right-click water | Sail selected ship |
| `Esc` | Open / close In-Game Menu |
| `K` / `D` / `F2` | Kontor & Trade / Diplomacy / Statistics |
| `F3` | Toggle Enhanced Water vs Original Water |
| `P` / `F8` / `F5` / `F6` | Pause / 50% / 100% / 200% speed |
| `F10` / `F9` | Quick Save / Quick Load |
| `Enter` | Open Multiplayer Chat |

## Contributing & License

- **License:** GNU General Public License v3.0 or later ([`LICENSE`](LICENSE)). Third-party library licenses are listed in [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).
- **Contributing:** See [`CONTRIBUTING.md`](CONTRIBUTING.md) for our clean-room policy and code guidelines.
