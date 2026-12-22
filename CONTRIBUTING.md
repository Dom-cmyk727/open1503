# Contributing to OPEN1503

Thank you for your interest in contributing to **OPEN1503**!

## License

By contributing to this repository, you agree that your contributions will be licensed under the **GNU General Public License v3.0 or (at your option) any later version** (see [`LICENSE`](LICENSE)).

## Strict Clean-Room Policy

OPEN1503 is a clean-room open-source engine reimplementation. To protect the project and all contributors, **never submit**:

1. **Original game assets or data files** — no textures, sprites, audio, music, speech, videos, fonts, palettes, maps, scenarios, or extracted game text (`Texte.dat` strings, etc.) from Anno 1503.
2. **Proprietary or reverse-engineered code** — no original binaries, disassembled/decompiled code (e.g. Ghidra/IDA output), binary dumps, or scripts that disassemble/emulate original executables.
3. **Copyrighted third-party material** incompatible with GPLv3.

All tests added to the repository must either use **purely synthetic test fixtures** or read a user's local installation at runtime via `ANNO1503_GAME_DIR` (skipping cleanly when unset).

## Code Guidelines

- **C++20** with warnings treated as errors (`/W4 /WX` on MSVC, `-Wall -Wextra -Werror` on GCC/Clang).
- **Simulation determinism (`src/sim/`):** deterministic integer/fixed-point arithmetic only; no non-deterministic container iteration, wall-clock reads, or platform-dependent floats. Run `python -I tools/lint_sim.py` to verify.
- Format C++ changes using `.clang-format` and include unit tests for new behavior or bug fixes.
