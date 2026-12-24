# Building

Everything here needs your own copy of *2014 FIFA World Cup Brazil* (Xbox
360), extracted to a folder with `default.xex`: the code generator reads the
game's executables. Nothing it produces from them is ever committed
(`pc/generated/` is ignored).

The game app in `pc/` builds for Windows (Direct3D 12) and Linux / SteamOS
(Vulkan, including the Steam Deck). The launcher and installer are Windows-only;
Linux builds and runs the game directly (see [Linux / Steam Deck](#linux--steam-deck)).

## Windows

### Tools

Windows 10/11 x64, Visual Studio 2022 (C++ workload, for the Windows SDK and
linker), LLVM/clang, CMake 3.25+ and Ninja. Run the commands below from a
Visual Studio x64 developer prompt with LLVM first on `PATH`.

### 1. The ReXGlue SDK

Clone it at the commit the patches are made for, apply them, and build and
install **both** configurations:
[`patches/rexglue-sdk/README.md`](patches/rexglue-sdk/README.md).

The game's build runs code generation with the installed **Release**
`rexglue.exe` and links the **RelWithDebInfo** runtime, so both are needed. On
Windows the SDK's submodules may check out git symlinks as small text files;
replace them with copies of their targets.

### 2. The game

1. Point `pc/fifawc14_manifest.toml` at your copy (`game_root` and the three
   `file_path` entries).
2. Generate the C++ from the game's code (`pc/generated/`, about 450 files),
   with the SDK's installed code generator:

   ```
   cd pc
   <rexglue-sdk>\out\install\win-amd64\bin\rexglue.exe codegen fifawc14_manifest.toml
   ```

3. Build:

   ```
   cmake --preset win-amd64-relwithdebinfo -Drexglue_DIR=<rexglue-sdk>/out/install/win-amd64/lib/cmake/rexglue
   cmake --build out/build/win-amd64-relwithdebinfo
   ```

   The first build compiles all of the generated code, which takes a while;
   later builds rerun code generation by themselves when an input changes. For
   a release, use the `win-amd64-release` preset the same way.

4. To run it without the launcher, copy `pc/fifawc14.example.toml` next to
   `fifawc14.exe` as `fifawc14.toml` and set `game_data_root` to your copy
   (folder or `.iso`). The launcher writes this file itself, including the
   settings the game needs:

   | Setting | Why |
   |---|---|
   | `gpu_allow_invalid_fetch_constants = true` | The game leaves texture fetch type bits unset. |
   | `readback_resolve = "none"` | GPU results the game reads on the CPU are handled by `pc/fixes/gpu_memcpy.cpp`; reading back every resolve would stall the GPU. |
   | `protect_zero = false` | The game reads address 0, which the console allows. |
   | `execute_unclipped_draw_vs_on_cpu = true` | Without it, full-screen passes are assumed to cover all render memory, and parts of the menus render black. |
   | `async_shader_compilation = false` | A draw waits for its pipeline instead of being skipped while it compiles. Skipped, the ground outside the stadium stayed black on the first run (before the shader cache had its shaders). |
   | `d3d12_submit_on_primary_buffer_end = false` | One GPU submission per frame. Each submission waits while the GPU is busy, and the game waits on the emulation meanwhile: at 4K, frames that fit in time still missed the refresh. |
   | `clear_memory_page_state = false` | The GPU keeps the guest memory it already has from frame to frame. On (the SDK's default), every frame uploads it again in hundreds of small copies, each one draining the GPU first: a quarter to two fifths of the GPU time per frame. |
   | `present_interval_cap = 1`, `frame_rate_floor = 60` | 60 FPS in the menus and cutscenes the game holds at 30 and 40 (`pc/fixes/present_interval.cpp`, `pc/src/frame_rate.cpp`). |
   | `debug_keys = true` | Optional, for development: the SDK's overlays on F3 (debug), F4 (settings), F7 and the backtick key (console). |

### 3. The launcher

```
cmake -S launcher -B launcher/out -G Ninja -DCMAKE_BUILD_TYPE=Release ^
      -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl ^
      -DREXSDK_DIR=<rexglue-sdk checkout>
cmake --build launcher/out
```

`Launcher.exe` looks for `fifawc14.exe` in its own folder;
`--game-folder <folder>` points it elsewhere.

### 4. A release

[`installer/README.md`](installer/README.md): the release folder, the portable
zip and the installer.

## Linux / Steam Deck

The Linux build uses the SDK's Vulkan backend (`gpu_plugin = "xenos"`). There
is no Linux installer; the launcher and game are built from source and read
`fifawc14.toml`. Build on Ubuntu 22.04 (or the CI container) so the SDK, game
and launcher keep a glibc 2.35 floor; binaries built on a newer distribution
may not start on older SteamOS releases.

### Tools

Clang 20, CMake 3.25+, Ninja, Python 3, OpenSSL, libpng, OpenGL, and the SDK's
Linux dependencies (Vulkan headers/tools, X11/XCB, Wayland, xkbcommon,
libdecor, ALSA, PulseAudio, PipeWire). On Ubuntu 22.04 the same recipe as the
SDK's Linux CI works:

```
apt-get install -y software-properties-common lsb-release cmake ninja-build \
  build-essential g++-13 pkg-config git curl wget unzip zip autoconf python3-venv \
  libgtk-3-dev libx11-xcb-dev libxss-dev vulkan-sdk \
  libwayland-dev libwayland-bin wayland-protocols libxkbcommon-dev libdecor-0-dev \
  libasound2-dev libpulse-dev libpipewire-0.3-dev \
  libgl1-mesa-dev libpng-dev libssl-dev
# and clang-20 / lld-20 from https://apt.llvm.org/llvm.sh
```

### 1. The ReXGlue SDK

`linux/build-sdk.sh` clones the SDK at the pinned commit, updates its
submodules, applies all patches from [`patches/rexglue-sdk/`](patches/rexglue-sdk/),
configures the SDK's `linux-amd64` preset and installs both the **Release**
code generator and the **RelWithDebInfo** runtime/plugin into one prefix:

```
linux/build-sdk.sh ../rexglue-sdk
```

It prints the installed prefix (`../rexglue-sdk/out/install/linux-amd64`). If
your compiler is named differently, pass `CC=clang CXX=clang++`; extra CMake
arguments can go in `CMAKE_ARGS`.

### 2. The game

`linux/build-game.sh` updates `pc/fifawc14_manifest.toml` for your extracted
copy (the same paths Windows step 2 edits; don't commit your local paths), runs
the installed Release code generator, and builds the game:

```
linux/build-game.sh --game-folder "/path/to/extracted/game" \
  --sdk-prefix ../rexglue-sdk/out/install/linux-amd64
```

The default preset is `linux-amd64-relwithdebinfo`; pass `--release` for
`linux-amd64-release`. The runnable files land in
`pc/out/build/linux-amd64-relwithdebinfo/` (or the matching Release/Debug
folder): `fifawc14`, `librexruntime*.so`, `librexgpu-xenos*.so`,
`libTracyClient*.so` (when the SDK was built with Tracy) and
`playstation_buttons.bin`.

To build manually instead:

```
cd pc
<rexglue-sdk>/out/install/linux-amd64/bin/rexglue codegen fifawc14_manifest.toml
cmake --preset linux-amd64-relwithdebinfo \
  -Drexglue_DIR=<rexglue-sdk>/out/install/linux-amd64/lib/cmake/rexglue
cmake --build --preset linux-amd64-relwithdebinfo
```

### 3. The launcher

The Windows launcher is `launcher/` (Win32 + Direct3D 11). Linux builds the
same screens, layout, art and controls with SDL3 + OpenGL3 + Dear ImGui:

```
linux/build-launcher.sh ../rexglue-sdk
```

The output is `launcher/out/linux/Launcher`. Build it after the SDK (the
launcher needs the SDK checkout for Dear ImGui, SDL3, FFmpeg and libmspack, but
doesn't link the game runtime). `linux/package.sh` copies it into the portable
Linux folder; when `fifawc14` is started without a usable `game_data_root`, it
opens `Launcher` next to it, exactly as on Windows.

### 4. Settings and running

The launcher creates `fifawc14.toml` with the Linux defaults and asks for your
copy of the game (folder or `.iso`). You can also copy
`pc/fifawc14.linux.example.toml` next to `fifawc14` as `fifawc14.toml` (or into
`~/.local/share/2014 FIFA World Cup Brazil/fifawc14.toml`) and set
`game_data_root` yourself.

The Linux example sets the same game fixes as Windows, with these differences:

| Setting | Why |
|---|---|
| `gpu_plugin = "xenos"` | Loads the Vulkan GPU plugin; required on Linux. |
| `readback_resolve = "full"` | Vulkan readback of GPU-rendered resolve data. The Windows `"none"` setting relies on GPU-side copy hooks in `pc/fixes/gpu_memcpy.cpp` that only accelerate the D3D12 backend; on Vulkan, `"none"` leaves the CPU reading stale data. |
| `present_late_tolerance = 100` | Flips late frames immediately instead of waiting for the next vblank. |

The D3D12-only settings (`d3d12_submit_on_primary_buffer_end`,
`d3d12_allow_variable_refresh_rate_and_tearing`, `d3d12_present_waitable`, ...)
are omitted on Linux. `fullscreen` defaults to borderless fullscreen; set
`fullscreen = false` with `windowed_width` / `windowed_height` for a windowed
16:9 window. On the Steam Deck's 1280x800 screen, `present_effect = "fsr"` is
optional (FSR 1 sharpening/upscaling, no FidelityFX runtime needed).

Run it from its folder:

```
./pc/out/build/linux-amd64-relwithdebinfo/fifawc14
```

With the launcher built, put `Launcher` next to `fifawc14`; starting `fifawc14`
without game data then opens the launcher. To make a self-contained folder for
a Steam Deck or another Linux machine:

```
linux/package.sh
```

This copies the executable, launcher, staged libraries and
`playstation_buttons.bin` to
`out/linux/fifawc14/`, adds `portable.txt` (saves go in `saves/` beside the
game) and writes `fifawc14.toml` from the example if one isn't there yet. Copy
the folder to the Deck and add `fifawc14` as a non-Steam game. Without
`portable.txt`, saves, the shader cache and logs live under
`$XDG_DATA_HOME/2014 FIFA World Cup Brazil` (normally
`~/.local/share/2014 FIFA World Cup Brazil`); the log is `fifawc14.log` in the
data folder.

Notes:

- The Linux launcher is the same ImGui UI as Windows (setup screen, Home,
  Settings, Controls, About, update popup); errors that have no menu message go
  to `launcher.log` / `fifawc14.log` and stderr.
- The launcher's Windows installer-based update path is disabled on Linux
  (source builds are updated by rebuilding); the update popup stays hidden.
- The SDL3 build supports controllers through SDL's gamepad layer (including
  the Steam Deck controls and PlayStation pads, which switch the on-screen
  button icons to PlayStation).
- `.github/workflows/linux.yml` builds the patched SDK in an Ubuntu 22.04
  container, runs `linux/ci_smoke_test.sh` (compiles and links the Linux app and
  fixes with synthetic generated stubs) and builds the Linux launcher. No game
  files are needed in CI; a real build and run still needs your own game copy.
