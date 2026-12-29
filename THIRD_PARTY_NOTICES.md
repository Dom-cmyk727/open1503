# Third-Party Software Notices

OPEN1503 is licensed under the **GNU General Public License, version 3 or (at your option) any later version** (see [`LICENSE`](LICENSE)).

It uses the following third-party open-source libraries, each distributed under its own GPLv3-compatible license. Binary distributions that bundle these components must include their corresponding license notices.

| Component | Version | Used by | License | Source |
|---|---|---|---|---|
| SDL 3 | 3.4.18 | `open1503`, `anno1503` (window, input, audio) | zlib | https://github.com/libsdl-org/SDL |
| wgpu-native | v29.0.1.1 | `open1503`, `anno1503`, `bench_frame` (WebGPU renderer) | MIT OR Apache-2.0 | https://github.com/gfx-rs/wgpu-native |
| FFmpeg (libavformat, libavcodec, libavutil; Bink and JPEG decoding only, unmodified) | 8.1.4 | `open1503` (movies) | LGPL-2.1-or-later | https://ffmpeg.org |
| SDL 3 Android Java sources | 3.4.18 | Android app (`android/app/src/main/java/org/libsdl/app`, unchanged) | zlib | https://github.com/libsdl-org/SDL |
| Gradle wrapper | 8.12 | builds the Android app | Apache-2.0 | https://github.com/gradle/gradle |
| doctest | 2.4.12 | unit tests only (not shipped in game binaries) | MIT | https://github.com/doctest/doctest |

Dependency versions and checksums are pinned in [`CMakeLists.txt`](CMakeLists.txt), [`cmake/WgpuNative.cmake`](cmake/WgpuNative.cmake) and [`cmake/Ffmpeg.cmake`](cmake/Ffmpeg.cmake). Update this table whenever a dependency version changes.

## Original Game Assets & Trademarks

**Anno 1503** is copyright its respective rights holders (originally Max Design / Sunflowers, now Ubisoft). "ANNO" and "Anno 1503" are trademarks of their respective owners.

OPEN1503 is an independent, community-developed open-source engine reimplementation and is **not affiliated with, endorsed by, or sponsored by Ubisoft, Blue Byte, Max Design, or Sunflowers**. This repository contains **no original game assets, binaries, or proprietary code**. You must supply your own legally obtained copy of Anno 1503 (History Edition or Classic) to play.
