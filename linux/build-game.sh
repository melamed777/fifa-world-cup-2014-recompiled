#!/usr/bin/env bash
# Generates the game code and builds the Linux / Steam Deck app.
#
# Needs the patched SDK from linux/build-sdk.sh and your own extracted copy of
# the game (the folder with default.xex and the two dlc/...xex.dll modules).
#
# Usage:
#   linux/build-game.sh --game-folder /path/to/extracted/game \
#       [--sdk-prefix ../rexglue-sdk/out/install/linux-amd64] [--release]
#
# --game-folder rewrites the paths in pc/fifawc14_manifest.toml (the same file
# Windows builds edit; it is tracked, so don't commit your local paths).
# Environment: CC, CXX override the preset's clang-20 / clang++-20 compilers.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SDK_PREFIX="${REXGLUE_PREFIX:-$ROOT/../rexglue-sdk/out/install/linux-amd64}"
GAME_ROOT=""
PRESET="linux-amd64-relwithdebinfo"

usage() {
  cat <<'EOF'
Usage: linux/build-game.sh --game-folder <dir> [--sdk-prefix <dir>] [--release]

  --game-folder <dir>  extracted Xbox 360 copy (contains default.xex and dlc/)
  --sdk-prefix <dir>   installed patched ReXGlue SDK (default: ../rexglue-sdk/out/install/linux-amd64)
  --release            build with the linux-amd64-release preset instead of RelWithDebInfo
  --debug              build with the linux-amd64-debug preset
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --game-folder) GAME_ROOT="${2:?--game-folder needs a directory}"; shift 2 ;;
    --sdk-prefix) SDK_PREFIX="${2:?--sdk-prefix needs a directory}"; shift 2 ;;
    --release) PRESET="linux-amd64-release"; shift ;;
    --debug) PRESET="linux-amd64-debug"; shift ;;
    -h|--help) usage; exit 0 ;;
    *) echo "error: unknown option '$1'" >&2; usage >&2; exit 1 ;;
  esac
done

if [[ ! -d "$SDK_PREFIX" ]]; then
  echo "error: SDK prefix not found: $SDK_PREFIX (run linux/build-sdk.sh first)" >&2
  exit 1
fi
SDK_PREFIX="$(cd "$SDK_PREFIX" && pwd)"
CONFIG="$(find "$SDK_PREFIX" -name rexglueConfig.cmake -print -quit)"
if [[ -z "$CONFIG" ]]; then
  echo "error: rexglueConfig.cmake not found under $SDK_PREFIX" >&2
  exit 1
fi
REXGLUE_DIR="$(dirname "$CONFIG")"
REXGLUE="$SDK_PREFIX/bin/rexglue"
if [[ ! -x "$REXGLUE" ]]; then
  echo "error: code generator not found at $REXGLUE" >&2
  exit 1
fi

MANIFEST="$ROOT/pc/fifawc14_manifest.toml"
if [[ -n "$GAME_ROOT" ]]; then
  if [[ ! -d "$GAME_ROOT" ]]; then
    echo "error: game folder not found: $GAME_ROOT" >&2
    exit 1
  fi
  GAME_ROOT="$(cd "$GAME_ROOT" && pwd)"
  if [[ ! -f "$GAME_ROOT/default.xex" ]]; then
    echo "error: $GAME_ROOT/default.xex not found" >&2
    exit 1
  fi
  python3 - "$MANIFEST" "$GAME_ROOT" <<'PY'
import json
import re
import sys

path, root = sys.argv[1], sys.argv[2].rstrip("/")
text = open(path, encoding="utf-8").read()
root_toml = json.dumps(root)
text = re.sub(r'(?m)^game_root\s*=\s*"[^"]*"\s*$',
              lambda _: f'game_root = {root_toml}', text, count=1)


def fix_file_path(match):
    value = match.group(1)
    for marker in ("default.xex", "dlc/"):
        at = value.find(marker)
        if at != -1:
            return f'file_path = {json.dumps(root + "/" + value[at:])}'
    return match.group(0)


text = re.sub(r'(?m)^file_path\s*=\s*"([^"]*)"\s*$', fix_file_path, text)
open(path, "w", encoding="utf-8").write(text)
PY
  echo "Updated game paths in $MANIFEST"
fi

echo "Generating C++ from the game (this takes a while)"
(
  cd "$ROOT/pc"
  "$REXGLUE" codegen "$MANIFEST"
)

cmake_args=("-Drexglue_DIR=$REXGLUE_DIR")
if [[ -n "${CC:-}" ]]; then cmake_args+=("-DCMAKE_C_COMPILER=$CC"); fi
if [[ -n "${CXX:-}" ]]; then cmake_args+=("-DCMAKE_CXX_COMPILER=$CXX"); fi

echo "Configuring and building with preset $PRESET"
(
  cd "$ROOT/pc"
  cmake --preset "$PRESET" "${cmake_args[@]}"
  cmake --build --preset "$PRESET" --parallel
)

case "$PRESET" in
  linux-amd64-release) BUILD_DIR="$ROOT/pc/out/build/linux-amd64-release" ;;
  linux-amd64-debug) BUILD_DIR="$ROOT/pc/out/build/linux-amd64-debug" ;;
  *) BUILD_DIR="$ROOT/pc/out/build/linux-amd64-relwithdebinfo" ;;
esac
echo "Built: $BUILD_DIR/fifawc14"
echo "Copy pc/fifawc14.linux.example.toml next to it as fifawc14.toml and set game_data_root."
