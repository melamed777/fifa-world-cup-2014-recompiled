#!/usr/bin/env bash
# Copies the runnable Linux build into a self-contained folder for a Steam Deck
# or another Linux machine. No game files are copied: you supply your own copy
# (folder with default.xex, or an .iso) in fifawc14.toml.
#
# Usage: linux/package.sh [build-dir] [output-dir]
#   Defaults: pc/out/build/linux-amd64-relwithdebinfo -> out/linux/fifawc14
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD="${1:-$ROOT/pc/out/build/linux-amd64-relwithdebinfo}"
OUT="${2:-$ROOT/out/linux/fifawc14}"

if [[ ! -x "$BUILD/fifawc14" ]]; then
  echo "error: $BUILD/fifawc14 not found (build the game first)" >&2
  exit 1
fi

mkdir -p "$OUT"
cp -f "$BUILD/fifawc14" "$OUT/"
cp -f "$BUILD/playstation_buttons.bin" "$OUT/"
for lib in "$BUILD"/librexruntime*.so "$BUILD"/librexgpu-xenos*.so "$BUILD"/libTracyClient*.so; do
  if [[ -e "$lib" ]]; then
    cp -f "$lib" "$OUT/"
  fi
done
for launcher in "$ROOT/launcher/out/linux/Launcher" "$ROOT/launcher/out/Launcher"; do
  if [[ -x "$launcher" ]]; then
    cp -f "$launcher" "$OUT/Launcher"
    break
  fi
done

# Keeps settings and saves in this folder instead of the user data directory.
touch "$OUT/portable.txt"

if [[ ! -f "$OUT/fifawc14.toml" ]]; then
  cp "$ROOT/pc/fifawc14.linux.example.toml" "$OUT/fifawc14.toml"
  echo "Wrote $OUT/fifawc14.toml; edit game_data_root before playing."
fi

echo "Linux package ready in $OUT"
echo "Copy the folder to the Deck and add $OUT/fifawc14 as a non-Steam game."
