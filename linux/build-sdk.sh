#!/usr/bin/env bash
# Clones the pinned ReXGlue SDK, applies this fork's patches and installs both
# configurations the game needs (Release codegen tool, RelWithDebInfo runtime).
#
# Usage: linux/build-sdk.sh [sdk-checkout-dir]
#   Default checkout: ../rexglue-sdk next to this repository.
# Environment:
#   CC, CXX           compilers (default clang-20 / clang++-20)
#   CMAKE_ARGS        extra arguments passed to the SDK's CMake configure
#   REXGLUE_SDK_REPO  SDK git URL (default upstream rexglue-sdk)
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SDK_DIR="${1:-$ROOT/../rexglue-sdk}"
SDK_REPO="${REXGLUE_SDK_REPO:-https://github.com/rexglue/rexglue-sdk.git}"
SDK_COMMIT="bd833a2"
CC="${CC:-clang-20}"
CXX="${CXX:-clang++-20}"

if [[ ! -d "$SDK_DIR/.git" ]]; then
  if [[ -e "$SDK_DIR" ]]; then
    echo "error: $SDK_DIR exists but is not a git checkout" >&2
    exit 1
  fi
  echo "Cloning ReXGlue SDK into $SDK_DIR"
  git clone -c core.autocrlf=false "$SDK_REPO" "$SDK_DIR"
fi

git -C "$SDK_DIR" fetch --tags origin
if [[ "$(git -C "$SDK_DIR" rev-parse --short=7 HEAD 2>/dev/null || true)" != "${SDK_COMMIT:0:7}" ]]; then
  git -C "$SDK_DIR" checkout "$SDK_COMMIT"
fi
echo "Updating SDK submodules"
git -C "$SDK_DIR" submodule update --init --recursive --depth 1 --jobs 4

MARKER="$SDK_DIR/.fifawc14-patches.sha256"
PATCH_HASH="$(cat "$ROOT"/patches/rexglue-sdk/*.patch | sha256sum | cut -d' ' -f1)"
if [[ -f "$MARKER" && "$(cat "$MARKER")" == "$PATCH_HASH" ]]; then
  echo "SDK patches already applied"
else
  if [[ -n "$(git -C "$SDK_DIR" status --porcelain --untracked-files=no)" ]]; then
    echo "error: $SDK_DIR has local changes; use a clean checkout at $SDK_COMMIT" >&2
    exit 1
  fi
  shopt -s nullglob
  for patch in "$ROOT"/patches/rexglue-sdk/*.patch; do
    echo "Applying $(basename "$patch")"
    git -C "$SDK_DIR" apply "$patch"
  done
  shopt -u nullglob
  printf '%s\n' "$PATCH_HASH" > "$MARKER"
fi

extra=()
if [[ -n "${CMAKE_ARGS:-}" ]]; then
  read -r -a extra <<< "$CMAKE_ARGS"
fi

echo "Configuring ReXGlue SDK"
(
  cd "$SDK_DIR"
  cmake --preset linux-amd64 \
    -DCMAKE_C_COMPILER="$CC" -DCMAKE_CXX_COMPILER="$CXX" \
    ${extra[@]+"${extra[@]}"}
)

echo "Building and installing ReXGlue SDK (Release)"
cmake --build "$SDK_DIR/out/build/linux-amd64" --config Release --target install --parallel

echo "Building and installing ReXGlue SDK (RelWithDebInfo)"
cmake --build "$SDK_DIR/out/build/linux-amd64" --config RelWithDebInfo --target install --parallel

PREFIX="$SDK_DIR/out/install/linux-amd64"
for lib in librexruntime.so librexruntimerd.so librexgpu-xenos.so librexgpu-xenosrd.so; do
  if [[ -z "$(find "$PREFIX" -name "$lib" -print -quit)" ]]; then
    echo "error: $lib was not installed under $PREFIX" >&2
    exit 1
  fi
done
if [[ ! -x "$PREFIX/bin/rexglue" ]]; then
  echo "error: code generator not found at $PREFIX/bin/rexglue" >&2
  exit 1
fi

echo "ReXGlue SDK installed at $PREFIX"
