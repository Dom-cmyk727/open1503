#!/usr/bin/env bash
# Builds a Linux release tarball of the game: open1503-<version>-linux-x86_64.tar.gz.
#
# Contents (top folder open1503-<version>-linux-x86_64/):
#   open1503                   the game, Release build, stripped, RPATH $ORIGIN
#   data/ui, data/maps,        the layout, map, and effect files the game reads
#   data/effects               next to its executable
#   launch-open1503.sh         start script; explains OPEN1503_GAME_DIR and the other variables
#   README-linux.txt           dependencies, controls, and first steps
#   LICENSE, THIRD_PARTY_NOTICES.md, licenses/   the project's and the bundled libraries' licenses
# No game files. wgpu-native is linked statically, so there is no libwgpu_native.so to ship.
# SDL3 comes from the system by default (linux-gcc preset) or is linked statically when
# passed --cmake-arg -DANNO_SYSTEM_SDL=OFF.
#
# The debug information goes into open1503-<version>-linux-x86_64.debug next to the tarball
# (linked from the executable with a .gnu_debuglink), not into the tarball.
#
# Usage: tools/package/linux_tarball.sh [--version V] [--out DIR] [--build-dir DIR] [--cmake-arg ARG]...
#   --version V      default: the CMake project version plus the short git hash, e.g. 0.1.0-g1234567
#   --out DIR        where the tarball goes (default: build/package)
#   --build-dir DIR  the Release build tree (default: build/linux-package)
#   --cmake-arg ARG  extra configure argument, repeatable (e.g. FETCHCONTENT_SOURCE_DIR_* for offline)
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
VERSION=""
OUT=$ROOT/build/package
BDIR=$ROOT/build/linux-package
CMAKE_ARGS=()
while [ $# -gt 0 ]; do
  case "$1" in
    --version) VERSION=$2; shift 2 ;;
    --out) OUT=$2; shift 2 ;;
    --build-dir) BDIR=$2; shift 2 ;;
    --cmake-arg) CMAKE_ARGS+=("$2"); shift 2 ;;
    -h|--help) sed -n '2,22p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done
if [ "$(uname -s)" != Linux ] || [ "$(uname -m)" != x86_64 ]; then
  echo "linux_tarball.sh builds the linux-x86_64 package on a 64-bit x86 Linux host only" >&2
  exit 2
fi
for tool in cmake strip objcopy objdump tar gcc; do
  command -v "$tool" > /dev/null || { echo "missing tool: $tool" >&2; exit 2; }
done

if [ -z "$VERSION" ]; then
  base=$(sed -n 's/^project([^)]*VERSION \([0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt" | head -1)
  hash=$(git -C "$ROOT" rev-parse --short=7 HEAD 2>/dev/null || echo nogit)
  VERSION="${base:-0.0.0}-g$hash"
fi
NAME=open1503-$VERSION-linux-x86_64

# Release build of the game only, with the linux-gcc preset's settings and an RPATH of $ORIGIN,
# so libraries placed next to the executable later (for example SDL3) are found first.
cmake --preset linux-gcc -S "$ROOT" -B "$BDIR" \
  -DCMAKE_BUILD_TYPE=Release \
  '-DCMAKE_BUILD_RPATH=$ORIGIN' \
  "${CMAKE_ARGS[@]}" > "$BDIR.configure.log" 2>&1 || {
  echo "configure failed, see $BDIR.configure.log" >&2; exit 1; }
cmake --build "$BDIR" --target open1503 -j "$(nproc)" > "$BDIR.build.log" 2>&1 || {
  echo "build failed, see $BDIR.build.log" >&2; exit 1; }

STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
P=$STAGE/$NAME
mkdir -p "$P/data" "$P/licenses" "$OUT"

cp "$BDIR/src/app/open1503" "$P/open1503"
objcopy --only-keep-debug "$P/open1503" "$OUT/$NAME.debug"
strip --strip-unneeded "$P/open1503"
( cd "$OUT" && objcopy --add-gnu-debuglink="$NAME.debug" "$P/open1503" )
cp -r "$ROOT/data/ui" "$ROOT/data/maps" "$ROOT/data/effects" "$P/data/"
cp "$ROOT/LICENSE" "$ROOT/THIRD_PARTY_NOTICES.md" "$P/"
cp "$ROOT/tools/package/licenses/"*.txt "$P/licenses/"

cat > "$P/launch-open1503.sh" <<'EOF'
#!/usr/bin/env bash
# Starts OPEN1503 from this folder. Any arguments are passed on (for example --skip-intro,
# --window 1920x1080, --fullscreen).
#
# Where the game files come from (you need your own copy of ANNO 1503):
#   OPEN1503_GAME_DIR   the folder of your ANNO 1503 installation (GOG or History Edition).
#                       Without it, OPEN1503 looks in Steam libraries, ~/Games/Heroic, ~/GOG Games,
#                       ~/Games and in Wine prefixes (~/.wine, Heroic prefixes) by itself.
#   ANNO1503_GAME_DIR   the older name of the same variable; OPEN1503_GAME_DIR wins.
# Where OPEN1503 writes:
#   ANNO_SAVE_DIR       the save folder. Default: $XDG_DATA_HOME/open1503/saves,
#                       else ~/.local/share/open1503/saves.
# Rendering and sound (SDL3 and wgpu read these themselves):
#   SDL_VIDEODRIVER     e.g. x11 or wayland, to force one.
#   SDL_AUDIODRIVER     e.g. pipewire, pulseaudio, alsa, or dummy for no sound.
#   WGPU_BACKEND        vulkan is the default on Linux.
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
cd "$here" || exit 1
exec "$here/open1503" "$@"
EOF
chmod +x "$P/launch-open1503.sh"

# The newest glibc and libstdc++ symbol versions the executable needs: the oldest distribution it
# runs on is set by the machine it was built on, so the README states them.
need_glibc=$(objdump -T "$P/open1503" | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1 | sed 's/GLIBC_//')
need_glibcxx=$(objdump -T "$P/open1503" | grep -o 'GLIBCXX_[0-9.]*' | sort -uV | tail -1 | sed 's/GLIBCXX_//')
SDL_MIN=$(sed -n 's/.*find_package(SDL3 \([0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt" | head -1)
if objdump -p "$P/open1503" | grep 'NEEDED.*libSDL3' > /dev/null; then
  sdl_dep_line="- SDL 3, version ${SDL_MIN:-3.4} or newer (package \"sdl3\" on Arch/CachyOS, \"libsdl3-0\" on
  Debian/Ubuntu, \"SDL3\" on Fedora). It is not bundled."
  sdl_not_yet="SDL3 is not bundled in this build (pass --cmake-arg -DANNO_SYSTEM_SDL=OFF to link SDL3 statically)."
else
  sdl_dep_line="- SDL 3 is statically linked into open1503 (no system libsdl3 package required)."
  sdl_not_yet="There is no AppImage yet; this build links both wgpu-native and SDL 3 statically."
fi
cat > "$P/README-linux.txt" <<EOF
OPEN1503 $VERSION for Linux (x86_64)
====================================

OPEN1503 is a new engine for ANNO 1503. It contains no original game files: you need your own
copy of ANNO 1503 (GOG version or History Edition).

Start
-----
    ./launch-open1503.sh

The script explains the environment variables. If your game folder is not found by itself,
start with OPEN1503_GAME_DIR=/path/to/your/ANNO1503 ./launch-open1503.sh

Needed from the system
----------------------
${sdl_dep_line}
- A Vulkan driver for your GPU (Mesa RADV/ANV/NVK or the NVIDIA driver) and the Vulkan loader
  (libvulkan.so.1). The renderer is wgpu-native, built into the executable.
- glibc ${need_glibc} or newer and libstdc++ with GLIBCXX_${need_glibcxx} or newer. These come
  from the machine this package was built on ($(gcc --version | head -1)); an older
  distribution needs a package built on an older system.
- Optional: ffmpeg in PATH for the intro video. Without it the intro is skipped.

Useful CLI Options
------------------
- ./launch-open1503.sh --endless --players 4 [--map-size large] [--island-size huge]
- ./launch-open1503.sh --load <file.o153save>
- ./launch-open1503.sh --lang de|en --skip-intro
- ./launch-open1503.sh --host --name Governor   (UDP 15030)
- ./launch-open1503.sh --join <ip> --name Name
- ./launch-open1503.sh --mp-self-test           (local 6-peer 5+1 JIP UDP lockstep check)

Controls
--------
- Arrow keys / WASD (+ Shift) / R-drag : Pan camera
- Mouse wheel / + - / Home             : Smooth zoom / reset zoom to 1:1
- Q / E                                : Rotate camera 90 degrees
- B / R (, . MClick) / F / X           : Build Menu / rotate ghost / auto-fill / demolish
- Right-click (Shift + R-click)        : Move/sail/attack (hold Shift to queue waypoints)
- G / M / F4                           : Land/board Scout / build Market / cycle ships
- K (C) / T / U / L                    : Kontor / Trade Routes / Research / Chronicle
- F11 / F2 (Tab) / F1 (Shift+F1)       : Diplomacy / Statistics / Hotkeys (FPS overlay)
- F3                                   : Toggle Enhanced Water vs Original Water
- P / F5 / F6 / F7 / F8                : Pause / 1x / 2x / 4x / 8x speed (MP max 2x)
- F10 / F9 / Enter / Esc               : Quick Save / Quick Load / MP Chat / Menu

Files
-----
- Saves:    \$XDG_DATA_HOME/open1503/saves (default ~/.local/share/open1503/saves)
- Settings: still the folder the game is started from (this folder, via the script)

Licenses
--------
OPEN1503 is GPL-3.0-or-later (LICENSE). Third-party parts: THIRD_PARTY_NOTICES.md and licenses/.

Not yet
-------
${sdl_not_yet}
EOF

tar -C "$STAGE" --owner=0 --group=0 --numeric-owner -czf "$OUT/$NAME.tar.gz" "$NAME"
( cd "$OUT" && sha256sum "$NAME.tar.gz" > "$NAME.tar.gz.sha256" )
echo "package: $OUT/$NAME.tar.gz"
echo "size:    $(stat -c %s "$OUT/$NAME.tar.gz") bytes"
echo "sha256:  $(cut -d' ' -f1 "$OUT/$NAME.tar.gz.sha256")"
echo "debug:   $OUT/$NAME.debug"
