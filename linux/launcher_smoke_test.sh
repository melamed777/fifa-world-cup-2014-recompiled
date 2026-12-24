#!/usr/bin/env bash
# Headless render smoke test for the Linux launcher: renders the setup screen
# (no game files needed) to a PNG under Xvfb/llvmpipe and checks it was written.
#
# Usage: linux/launcher_smoke_test.sh [path-to-Launcher]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
LAUNCHER="${1:-$ROOT/launcher/out/linux/Launcher}"
if [[ ! -x "$LAUNCHER" ]]; then
  echo "error: launcher not found at $LAUNCHER (run linux/build-launcher.sh first)" >&2
  exit 1
fi
if ! command -v xvfb-run >/dev/null 2>&1; then
  echo "error: xvfb-run is required (install xvfb)" >&2
  exit 1
fi

WORK="$(mktemp -d "${TMPDIR:-/tmp}/fifawc14-launcher-smoke.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/game" "$WORK/home" "$WORK/data"

HOME="$WORK/home" XDG_DATA_HOME="$WORK/data" \
  xvfb-run -a -s "-screen 0 1280x800x24" \
  env SDL_VIDEODRIVER=x11 LIBGL_ALWAYS_SOFTWARE=1 \
  "$LAUNCHER" --game-folder "$WORK/game" --screenshot "$WORK/setup.png"

test -s "$WORK/setup.png"
echo "Linux launcher render smoke test OK"
