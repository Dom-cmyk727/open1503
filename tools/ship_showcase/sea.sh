#!/bin/sh
# Pictures of the moving open sea for the showcase, taken by the game's own renderer:
#   sh tools/ship_showcase/sea.sh <anno1503.exe> <game_dir> [group] [pictures]
# Writes cache/ship_showcase/sea_<group>.mkv, 15 pictures a second. Original game art: never commit or publish it.
set -e
exe=$1; game=$2; g=${3:-0}; n=${4:-360}
out=$(cd "$(dirname "$0")/../../cache/ship_showcase" && pwd -W 2>/dev/null || pwd)
mkdir -p "$out/sea"
seq 0 $((n - 1)) | xargs -P 8 -I{} sh -c 'f=$(printf %04d {}); "$0" --view "$1/Scenes/0010SingleEndlos/00_1024_easyentry_01.sze" --game-dir "$1" --group $2 --at 520,560 --size 960x540 --time $(({} * 1000 / 15)) --water enhanced --png "$3/sea/$2_$f.png" >/dev/null 2>&1' "$exe" "$game" "$g" "$out"
ffmpeg -v error -y -framerate 15 -i "$out/sea/${g}_%04d.png" -c:v ffv1 -pix_fmt bgr0 "$out/sea_$g.mkv"
rm -f "$out/sea/${g}_"*.png
