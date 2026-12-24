#!/usr/bin/env bash
# Linux compile/link smoke test for the game app.
#
# Builds the fork's pc/ target against an installed, patched ReXGlue SDK using
# synthetic generated stubs. No game files are used, so this does not translate
# or link the real game; it checks that the Linux app, fixes and SDK link
# together and that the staged runtime/plugin libraries are present.
#
# Used by .github/workflows/linux.yml; can also be run on a Linux machine:
#   linux/ci_smoke_test.sh <rexglue-sdk-install-prefix>
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PREFIX="${1:?usage: $0 <rexglue-sdk-install-prefix>}"
CONFIG="$(find "$PREFIX" -name rexglueConfig.cmake -print -quit)"
if [[ -z "$CONFIG" ]]; then
  echo "rexglueConfig.cmake not found under $PREFIX" >&2
  exit 1
fi
REXGLUE_DIR="$(dirname "$CONFIG")"

# Work on a copy so a developer's real pc/generated/ is never touched.
STAGE="$(mktemp -d "${TMPDIR:-/tmp}/fifawc14-smoke.XXXXXX")"
trap 'rm -rf "$STAGE"' EXIT

mkdir -p "$STAGE/pc"
cp "$ROOT/VERSION" "$STAGE/VERSION"
for item in CMakeLists.txt CMakePresets.json fifawc14.example.toml \
            fifawc14_manifest.toml config data fixes src; do
  cp -R "$ROOT/pc/$item" "$STAGE/pc/$item"
done

GENERATED="$STAGE/pc/generated"
DEFAULT="$GENERATED/default"
mkdir -p "$DEFAULT"

cat > "$GENERATED/rexglue.cmake" <<'EOF'
# Synthetic minimal SDK boilerplate for the Linux compile/link smoke test.
# Real builds generate this file with the project's codegen (pc/generated/ is
# git-ignored); no game files are used here.
find_package(rexglue CONFIG REQUIRED)

macro(rexglue_setup_target target_name)
    target_sources(${target_name} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/generated/default/synthetic_stubs.cpp)
    target_include_directories(${target_name} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/generated/default)
    target_link_libraries(${target_name} PRIVATE rex::runtime)
    rexglue_configure_target(${target_name} ${ARGN})
endmacro()
EOF

cat > "$DEFAULT/fifawc14_init.h" <<'EOF'
// Synthetic generated header for the compile/link smoke test (no game code).
#pragma once

#include <rex/image_info.h>
#include <rex/ppc.h>
#include <rex/ppc/func.h>

extern const rex::PPCImageInfo PPCImageConfig;
extern PPCFuncMapping PPCFuncMappings[];
EOF

{
  cat <<'EOF'
// Synthetic stub definitions for the compile/link smoke test (no game code).
#include <rex/image_info.h>
#include <rex/ppc.h>
#include <rex/ppc/func.h>

const rex::PPCImageInfo PPCImageConfig = {
    .code_base = 0,
    .code_size = 0,
    .image_base = 0,
    .image_size = 0,
    .func_mappings = PPCFuncMappings,
    .rexcrt_heap = false,
    .register_modules = nullptr,
    .codegen_flags = {},
};

PPCFuncMapping PPCFuncMappings[] = {
    {0, nullptr},
};

extern "C" {
EOF
  # The game fixes call these original functions through their patch hooks.
  grep -rhoE 'REX_EXTERN\(__imp__[A-Za-z0-9_]+\)' "$ROOT/pc/src" "$ROOT/pc/fixes" \
    | sed -E 's/^REX_EXTERN\((.*)\)$/\1/' | sort -u | while read -r symbol; do
        echo "void ${symbol}(PPCContext&, uint8_t*) {}"
      done
  echo "}"
} > "$DEFAULT/synthetic_stubs.cpp"

BUILD_DIR="$STAGE/build"
cmake -S "$STAGE/pc" -B "$BUILD_DIR" -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_C_COMPILER="${CC:-clang-20}" \
  -DCMAKE_CXX_COMPILER="${CXX:-clang++-20}" \
  -Drexglue_DIR="$REXGLUE_DIR"
cmake --build "$BUILD_DIR" --parallel

test -x "$BUILD_DIR/fifawc14"
test -f "$BUILD_DIR/playstation_buttons.bin"
# RelWithDebInfo gets the SDK's "rd" postfix (CMAKE_RELWITHDEBINFO_POSTFIX).
test -f "$BUILD_DIR/librexruntimerd.so"
test -f "$BUILD_DIR/librexgpu-xenosrd.so"

for binary in "$BUILD_DIR/fifawc14" "$BUILD_DIR"/librexgpu-xenos*.so; do
  ldd_output="$(ldd "$binary" 2>&1 || true)"
  if grep -q 'not found' <<< "$ldd_output"; then
    echo "Missing shared library for $binary:" >&2
    echo "$ldd_output" >&2
    exit 1
  fi
done

echo "Linux smoke build and link OK"
