# Steam Deck / Linux build and test guide

This repository is a fork of `HossEz/fifa-world-cup-2014-recompiled` with a
native Linux / SteamOS build on branch `linux-steam-deck`. The game, launcher,
SDK patches and build helpers live here. **No game files are included or may be
committed.**

## What is in the Linux build

- `pc/` — the game app, ported from Windows/Direct3D 12 to Linux/Vulkan (SDL3
  windowing/input/audio, `/proc` and sysfs reporting).
- `launcher/` — the native launcher: the same `ui.cpp` / `setup.cpp` screens,
  art, layout and controls as `Launcher.exe`, rendered with SDL3 + OpenGL3 +
  Dear ImGui instead of Win32 + Direct3D 11.
- `linux/` — build/package helpers and CI smoke tests.
- `patches/rexglue-sdk/` — 47 patches on ReXGlue SDK `bd833a2`, including
  patch `0047` (`PROCMAP_QUERY` write-watch fault speedup) for Steam Deck
  performance.

## Requirements

- Your own copy of *2014 FIFA World Cup Brazil* (Xbox 360).
  - Build/codegen needs an **extracted folder** containing `default.xex` and
    the two `dlc/...xex.dll` modules. An `.iso` alone is not enough for
    codegen; extract it first (for example with `extract-xiso`).
  - At runtime `game_data_root` may be the extracted folder **or** the `.iso`
    (runtime ISO support is SDK patch 0010).
- Ubuntu 22.04 (or a Docker/CI container using Ubuntu 22.04) is recommended so
  binaries keep a **glibc 2.35** floor. SteamOS 3 is glibc 2.35; building on
  Ubuntu 24.04 or newer can produce binaries that will not start on older
  SteamOS.
- Clang 20, CMake 3.25+, Ninja, Python 3, OpenSSL, libpng, OpenGL, Vulkan
  tools/headers, X11/XCB, Wayland, xkbcommon, libdecor, ALSA, PulseAudio,
  PipeWire dev packages. The exact Ubuntu 22.04 apt list is in
  [`BUILDING.md`](../BUILDING.md#linux--steam-deck) and
  [`.github/workflows/linux.yml`](../.github/workflows/linux.yml).

Building on the Deck itself is possible in Desktop Mode only if the toolchain
and headers are installed; SteamOS has a small disk and a read-only root
filesystem. The practical flow is to build on a Linux PC (or CI container),
run `linux/package.sh`, and copy the resulting folder to the Deck.

### Building directly on the Steam Deck

SteamOS 3's root filesystem is read-only and is replaced by system updates, so
do not install a compiler and dev headers into the host root. Use an Ubuntu
22.04 build environment on the Deck instead (for example a Distrobox/container
with your home directory shared), or install the toolchain in a separate Linux
partition/PC.

Inside an Ubuntu 22.04 environment on the Deck (Desktop Mode), with the repo
and your extracted game folder visible under your home:

1. Install the packages from
   [`BUILDING.md`](../BUILDING.md#linux--steam-deck) (Clang 20, CMake 3.25+,
   Ninja, Vulkan, X11/Wayland/audio dev packages, `libgl1-mesa-dev`,
   `libpng-dev`, `libssl-dev`).
2. Run the same build steps above. Keep heavy build output in the home
   filesystem (not a tiny SD card), and allow several GB free for the SDK and
   generated code.
3. The resulting `out/linux/fifawc14/` is on the shared home filesystem, so
   the host Steam client can add `fifawc14` (or `Launcher`) as a non-Steam game.
4. Do not run `steamos-readonly disable` just to build; a SteamOS update can
   remove the packages and leave the system in an inconsistent state.

## Build steps (from the repository root)

```bash
# 1. Patched ReXGlue SDK (clone at bd833a2, submodules, all patches,
#    Release + RelWithDebInfo install into ../rexglue-sdk/out/install/linux-amd64)
linux/build-sdk.sh ../rexglue-sdk

# 2. Game: codegen + CMake build (default linux-amd64-relwithdebinfo;
#    add --release for linux-amd64-release)
linux/build-game.sh --game-folder "/path/to/extracted/game" \
  --sdk-prefix ../rexglue-sdk/out/install/linux-amd64

# 3. Native launcher (SDL3 + OpenGL3 + Dear ImGui)
linux/build-launcher.sh ../rexglue-sdk

# 4. Self-contained folder for the Deck: out/linux/fifawc14/
linux/package.sh
```

The package contains `fifawc14`, `Launcher`, `librexruntime*.so`,
`librexgpu-xenos*.so`, optional `libTracyClient*.so`, `playstation_buttons.bin`,
`portable.txt`, and `fifawc14.toml` (from
`pc/fifawc14.linux.example.toml`). Edit `game_data_root` in the package's
`fifawc14.toml` before launching.

### Deploying to the Deck

1. Copy `out/linux/fifawc14/` to the Deck, for example
   `~/Games/fifawc14/`.
2. Set `game_data_root` to your extracted copy or `.iso`.
3. In Desktop Mode or Game Mode, add `fifawc14` (or `Launcher`) as a non-Steam
   game. Starting `fifawc14` without game data opens `Launcher` next to it.
4. `portable.txt` keeps settings, logs, shader cache and `saves/` in that
   folder. Without it, data lives in
   `~/.local/share/2014 FIFA World Cup Brazil` (`$XDG_DATA_HOME`).

### Linux defaults already written by the launcher

- `gpu_plugin = "xenos"`
- `readback_resolve = "full"` — required for correct Vulkan rendering. Do not
  use `"none"` on Linux: the GPU-side copy hooks in `pc/fixes/gpu_memcpy.cpp`
  only accelerate the D3D12 backend.
- `protect_zero = false`, `gpu_allow_invalid_fetch_constants = true`,
  `execute_unclipped_draw_vs_on_cpu = true`,
  `async_shader_compilation = false`, `clear_memory_page_state = false`
- `vsync = true` with Vulkan present modes restricted to FIFO for the VSync On
  setting
- `present_interval_cap = 1`, `frame_rate_floor = 60`,
  `present_late_tolerance = 100`
- D3D12-only settings are not written on Linux.

## What to test

### 0. Build/CI checks

- `.github/workflows/linux.yml` should pass all steps:
  - patched SDK build (Ubuntu 22.04)
  - `linux/ci_smoke_test.sh`: Linux game compile/link against the installed SDK
    with synthetic generated stubs
  - `linux/build-launcher.sh`: Linux launcher build
  - `linux/launcher_smoke_test.sh`: headless setup-screen render under
    Xvfb/llvmpipe (valid 1100x700 PNG)
- Locally, `ldd ./fifawc14` and `ldd ./Launcher` must show no `not found`
  libraries.

### 1. Launcher setup screen and basic window behavior

- Launch `fifawc14` without `game_data_root` / `fifawc14.toml`: `Launcher`
  opens directly.
- Fresh profile: setup screen appears with the same layout/colors as Windows.
- Choose folder (`default.xex` copy) and `.iso`; drag a folder / ISO / `.xex`
  onto the window and verify the drop highlight and messages.
- Wrong game, missing `default.xex`, missing DLC files, corrupt/other title:
  check each error message and that the original `.iso`/folder is accepted.
- Language picker: English, Spanish, Portuguese; verify setup/menu strings and
  `language = "..."` in `launcher.toml`.
- Window title, game icon (from the player's cover tile), 11:7 aspect ratio,
  resize limits (990x630 to 1760x1120), window placement remembered across
  restarts, F11 / Alt+Enter fullscreen toggle.

### 2. Launcher menu: 1:1 parity with Windows

Compare side-by-side with `Launcher.exe` on Windows for every screen:

- First-start welcome/notice, Home (Play, Settings, Controls, About), splash
  art, yellow brush-stroke focus, animated entrance, language button.
- Settings: Display (Language, Window Fullscreen/Exclusive/Windowed in game,
  Window size, Picture Fit/Stretch, Button icons, Monitor if >1, VSync, Frame
  rate, Show FPS), Graphics (Render resolution, Upscaling Off/FSR, Texture
  filtering), Launcher (After game closes, Check for updates, Desktop shortcut,
  Music/Music volume, Sounds/Sounds volume), Data (Game change, Saves open,
  Squads import, Shader cache info/clear, Logs open).
- Controls: every row from `KeyboardLayout`, rebind primary/secondary keys,
  Delete clears second key, Esc cancels binding, Reset to default, right-click
  clear, keyboard/controller hints, scrolling.
- About: Linux/SteamOS + Vulkan text, GitHub link opens in browser.
- Quit popup (Back/Esc on Home), B / Circle / Esc behavior, update popup is
  intentionally hidden on Linux (Windows installer updates don't apply).
- Keyboard navigation (arrows/WASD, Enter/Space, Esc/Backspace, N), mouse
  hover/click/scroll, PageUp/PageDown, controller d-pad/left stick, A/Cross,
  B/Circle, Y/Triangle skip song, right stick scrolling; PlayStation vs Xbox
  glyphs switch with the connected pad.
- Menu audio: EA Trax soundtrack, navigation/select/back sounds, volume
  sliders, skip-song, music stops while game runs and resumes after exit.

### 3. Launching the game and returning

- Play button starts `fifawc14 --from_launcher`, hides the launcher, and
  returns when the game exits (or closes if `after_game = "close"`).
- Check `fifawc14.toml` gets `game_data_root`, `user_language`, `quit_hold`,
  `quit_to_quit`, `quit_quitting`, `video_mode_refresh_rate`.
- Missing `fifawc14`, game killed/crashed with signal, unreadable config:
  appropriate error message in the launcher and `launcher.log` /
  `fifawc14.log`.
- Close launcher while game is running, alt-tab/focus changes, fullscreen
  toggle back from the game.

### 4. Game runtime on Steam Deck

- Boot to Press Start, menus, kick-off, full match, half-time, replays,
  cutscenes, goal celebrations, penalties, tournament/World Cup mode.
- Visual correctness: no black stadium/menu background, correct stadium
  lighting, shadows, crowd colors, kit textures, text/glyphs, ball/ball-92
  final, no flickering/torn frames.
- Audio: XMA music/chants/commentary/menu sounds, no slow/robotic audio.
- Input: Steam Deck controls, Xbox and PlayStation controllers, keyboard +
  mouse, hot-plugging; PlayStation button icons auto-detect; quit shortcut
  (hold Back+Start / Create+Options).
- Saves: new profile, save/load, settings persistence, squads import, portable
  `saves/` and non-portable `~/.local/share/...` locations.
- DLC/module load-unload: enter and leave World Cup mode several times (SDK
  patch 0004).
- `.iso` runtime: `game_data_root = ".../game.iso"` boots and plays; folder
  copy also works.
- Paths: paths with spaces and non-ASCII characters; read-only executable
  folder with config in user data folder.

### 5. Performance and diagnostics on Deck

- Target 60 FPS in menus, gameplay and cutscenes; check for drops/stutter,
  especially with compilation of new shaders on first visit to a scene.
- Read `fifawc14.log`:
  - `power:` (Steam Deck battery/platform profile/governor)
  - `thread cpu:` and `pc load:` every 30 s
  - `present intervals` and `vblank pacing:` (should be steady near 16.7 ms)
  - `memory pools:` (pool sizing)
  - any `Texture ... changed by CPU while loading`, `gpu_memcpy` stale logs,
    `Guest stopped:` or `game out of memory`
- Confirm patch 0047 helps on SteamOS 3: check no frame-rate collapse caused by
  write-watch faults; optionally test `procmap_query = false` to see the old
  path (should be slower on kernels with fragmented mappings).
- Compare `present_effect = "bilinear"` vs `"fsr"` on the 1280x800 screen;
  try `resolution_scale = 1` (default) and optional 2 on Deck.
- Check SDL video driver logged (`wayland` in Game Mode, `x11` in Desktop Mode
  if applicable), Vulkan device selection, no validation errors in log.
- Watch temperature/battery draw; note any sustained sub-60 FPS scene with
  resolution and settings.

### 6. Regression checks for Windows

- Keep changes guarded with `#ifdef _WIN32` where Windows-only. A Linux-only
  change must not alter the Windows launcher/game behavior; `pc/` and
  `launcher/` share files.
- Do not commit `pc/generated/`, `pc/fifawc14_manifest.toml` with local game
  paths, logs, captured frames, saves, or any game data.
- If patches change, keep `patches/rexglue-sdk/README.md` and
  `linux/build-sdk.sh` (patch hash marker) consistent.

## Known limitations / notes for agents

- Real game codegen, menu art/music, gameplay and launcher "Play" cannot be
  tested without the user's game files. CI only uses synthetic generated stubs
  and renders the setup screen with system fonts.
- Linux launcher update popup is disabled (`updater_linux.cpp`); there is no
  Linux installer or self-updater.
- Setup screen uses Segoe UI if installed, otherwise DejaVu Sans / Liberation
  Sans / Noto Sans fallback; the game menu uses the game's own Futura fonts
  from the player's copy, matching Windows.
- No GUI error box on the game side; errors go to `fifawc14.log` and stderr.
  The launcher uses SDL message boxes for fatal errors.
- Build on glibc 2.35 (Ubuntu 22.04) to keep SteamOS compatibility; do not
  switch CI to a newer Ubuntu image.
- Old SDK base `bd833a2` predates later Linux fixes; patch 0047 is already
  backported here.
