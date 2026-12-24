# Linux / Steam Deck

Native Linux build of the recompiled game using the patched ReXGlue SDK's
Vulkan backend (`gpu_plugin = "xenos"`). No game files are included or
downloaded: the build needs your own Xbox 360 copy of *2014 FIFA World Cup
Brazil* (an extracted folder with `default.xex` for code generation; the game
can also run from an `.iso`).

Full instructions are in [`BUILDING.md`](../BUILDING.md#linux--steam-deck).
Quick start on Ubuntu 22.04 (or the CI container):

```bash
# 1. Patched SDK (clone, submodules, all patches, Release + RelWithDebInfo)
linux/build-sdk.sh ../rexglue-sdk

# 2. Code generation and game build
linux/build-game.sh --game-folder "/path/to/extracted/game" \
  --sdk-prefix ../rexglue-sdk/out/install/linux-amd64

# 3. Launcher (same screens as Windows)
linux/build-launcher.sh ../rexglue-sdk

# 4. Run, or make a portable folder for the Deck
./pc/out/build/linux-amd64-relwithdebinfo/fifawc14   # opens Launcher if no game data
linux/package.sh          # -> out/linux/fifawc14 (game + Launcher)
```

Copy `out/linux/fifawc14` to the Deck and add `fifawc14` (or `Launcher`) as a
non-Steam game. The package includes `portable.txt`, so settings, logs, the
shader cache and saves stay in that folder. Without it, they live in
`~/.local/share/2014 FIFA World Cup Brazil` (`$XDG_DATA_HOME` if set).

Notes:

- The launcher is built from the same `launcher/src/ui.cpp` and `setup.cpp`
  as Windows, drawn with SDL3 + OpenGL3 instead of Win32 + Direct3D 11.
- `readback_resolve = "full"` is required for correct Vulkan rendering; the
  Windows GPU-copy hooks in `pc/fixes/gpu_memcpy.cpp` are D3D12-only.
- Hold **Back + Start** (**Create + Options** on a PlayStation pad) for two
  seconds to quit, or press Alt+F4.
- `.github/workflows/linux.yml` builds the patched SDK inside Ubuntu 22.04,
  runs `linux/ci_smoke_test.sh`, and builds the launcher. No game files are
  used in CI.
