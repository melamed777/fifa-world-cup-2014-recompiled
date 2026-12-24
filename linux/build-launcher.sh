#!/usr/bin/env bash
# Builds the native Linux launcher (same screens/art as the Windows Launcher.exe,
# drawn with SDL3 + OpenGL3 + Dear ImGui).
#
# Needs the patched SDK checkout + install from linux/build-sdk.sh.
#
# Usage: linux/build-launcher.sh [sdk-checkout-dir]
# Environment: REXGLUE_SDK_DIR, REXGLUE_PREFIX, CC, CXX, BUILD_TYPE, CMAKE_ARGS
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SDK_DIR="${REXGLUE_SDK_DIR:-${1:-$ROOT/../rexglue-sdk}}"
SDK_PREFIX="${REXGLUE_PREFIX:-$SDK_DIR/out/install/linux-amd64}"
BUILD_TYPE="${BUILD_TYPE:-Release}"
BUILD_DIR="${LAUNCHER_BUILD_DIR:-$ROOT/launcher/out/linux}"

if [[ ! -f "$SDK_DIR/thirdparty/imgui/imgui.h" ]]; then
  echo "error: SDK source tree not found at $SDK_DIR (run linux/build-sdk.sh first)" >&2
  exit 1
fi
if [[ ! -d "$SDK_PREFIX" ]]; then
  echo "error: installed SDK not found at $SDK_PREFIX" >&2
  exit 1
fi

extra=()
if [[ -n "${CMAKE_ARGS:-}" ]]; then
  read -r -a extra <<< "$CMAKE_ARGS"
fi

cmake -S "$ROOT/launcher" -B "$BUILD_DIR" -G Ninja \
  -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
  -DCMAKE_C_COMPILER="${CC:-clang-20}" \
  -DCMAKE_CXX_COMPILER="${CXX:-clang++-20}" \
  -DREXSDK_DIR="$SDK_DIR" \
  -DREXSDK_INSTALL="$SDK_PREFIX" \
  ${extra[@]+"${extra[@]}"}
cmake --build "$BUILD_DIR" --parallel
echo "Launcher built: $BUILD_DIR/Launcher"
