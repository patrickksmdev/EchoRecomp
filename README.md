# echo-recomp

Static recompilation runtime and toolchain (**AArch64 → C → x86-64 Linux**) for *Final Fantasy Resonance* (UE5, Switch v1.0.1).

> **Note:** This repository contains **no game code, keys, or assets**. You must provide your own legally extracted `exefs/` and `romfs/` directories outside the repository (default: `../game`).

## Current Status (`v0.1.0`)

- **Playable through the tutorial and early exploration** on Linux x86-64 (Wayland / X11 + Vulkan).
- **Audio:** Full 5.1 → stereo SDL2 audio output (`nn::audio::AudioOut`).
- **Movies:** VP9 1080p cutscenes decoded via FFmpeg (`movie::Decoder`).
- **Graphics & Performance:** NVN-over-Vulkan with Eden shader recompiler, FSR 1 upscaling, sRGB color space fix, character/Esper FragDepth & fire LOD fixes, and **60 FPS unlock** (`present_interval = 1`).
- **UI & Customization:** Dear ImGui settings overlay (`F1`), borderless fullscreen (`F11` / `Alt+Enter`), window resolution selector (`720p` / `1080p` / `2K` / `4K`), and persistent settings in `$NIER_DATA/echo_settings.ini`.
- **Mods:** Layered RomFS mod support (`./mods/`) with per-mod toggle and directory merging (useful for UE5 `.pak`/`.ucas`/`.utoc` translation mods).
- **Language restart:** `nn::oe::ExecuteProgram` restarts cleanly when changing language in-game.

### Known Issues
- Pink triangle artifact on the lower-right quadrant of the moon (`vs=79f374e69d17a5fc`, `ps=b83955e541d018b5`).
- 160 / 5,937 indirect jump table sites remain unresolved (`tools/fix_jumptables.py` resolved 97.3%).
- Internal 3D render resolution is still controlled by UE5 Switch (`1920x1080` Docked / `1280x720` Handheld with dynamic resolution), upscaled to the window/swapchain resolution via FSR 1.

## Requirements (Linux x86-64)

- CMake >= 3.22
- Clang (recommended) or GCC (C11 / C++20)
- Python 3.10+ (with `unicorn` in `.venv` for jump-table analysis)
- SDL2 (`libsdl2-dev` / `sdl2`)
- Vulkan SDK / loader (`libvulkan-dev` / `vulkan-icd-loader`)
- FFmpeg (`libavcodec`, `libavutil`, `libswscale`)
- `zlib`, `libopus`
- Dear ImGui (placed in `third_party/imgui` with `backends/imgui_impl_sdl2.cpp` and `backends/imgui_impl_vulkan.cpp`; cloned automatically by `tools/builder_gui.py`)
- Optional: `tkinter` (`python3-tk` / `tk`) for the graphical Compiler GUI

## Building

### Option A: Compiler GUI (Recommended)
```bash
python3 tools/builder_gui.py
```
The GUI validates your extracted game directory (`exefs/main`, `exefs/subsdk0`, `romfs/`), checks system dependencies, fetches `third_party/` (including Dear ImGui), generates `generated/` C sources, runs `fix_jumptables.py`, builds the Release binary, and lets you launch the game directly.

Run `python3 tools/builder_gui.py --check` for a quick CLI environment check.

### Option B: Command Line
1. Fetch third-party shader recompiler dependencies:
   ```bash
   ./tools/setup.sh
   ```
2. Place Dear ImGui sources in `third_party/imgui/` (with SDL2 and Vulkan backends).
3. Generate the C sources into `generated/` from your extracted `../game/exefs/` using the scripts in `tools/`.
4. Configure and build in Release mode:
   ```bash
   cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
   cmake --build build -j$(nproc)
   ```

## Running

With your extracted game placed at `../game/{exefs,romfs}`:

```bash
./build/echo_recomp
```

Caches and settings are stored automatically in `$XDG_CACHE_HOME/echo-recomp` (or `~/.cache/echo-recomp`). You can override this with `NIER_DATA`.

### Useful Environment Variables
| Variable | Description |
| --- | --- |
| `NIER_DATA` | Directory for shader/pipeline caches, live flags, and `echo_settings.ini`. |
| `ECHO_FULLSCREEN=0/1` | Override the saved fullscreen preference on launch. |
| `ECHO_MODS_DIR` | Override the default `./mods` directory for LayeredFS mods. |

## Hotkeys & Overlay Menu

| Shortcut | Action |
| --- | --- |
| `F1` (or `Back+Start` on gamepad) | Open / close the **echo-recomp Settings** overlay |
| `F11` or `Alt+Enter` | Toggle borderless fullscreen |
| `Alt+F4` | Clean exit |
| `Esc` | Close the settings overlay |

### Overlay Tabs (`F1`)
- **Video:** Borderless fullscreen, Window Resolution (`1280x720`, `1920x1080`, `2560x1440`, `3840x2160`), FPS counter, **Unlock 60 FPS (interval 1)**, and Console Mode (`Docked` / `Handheld`, applies on restart).
- **Audio:** Master volume slider and mute toggle.
- **Fixes:** Live toggles for the Character/Esper FragDepth bias fix (`sin_bias_fragdepth`) and Fire Explicit LOD 0.0 fix (`sin_fix_fuego_lod`).
- **Mods:** View, enable/disable, and reload LayeredFS mods from `./mods/`.

## LayeredFS Mods

Place each mod in its own folder under `./mods/` (either `./mods/<mod_name>/romfs/<relative_path>` or `./mods/<mod_name>/<relative_path>`). Mods are applied in alphabetical order (last mod wins on file conflicts), and directory listings are merged automatically.

Enabled/disabled state is persisted in `$NIER_DATA/disabled_mods.txt` and can be managed from `F1` → **Mods**.

## Structure

- `tools/` — NSO parser, AArch64-to-C static lifter, code generator, and jump-table resolver (`fix_jumptables.py`).
- `runtime/` — Host runtime (CPU state, dispatch, kernel/OS HLE, filesystem/LayeredFS, SDL2 audio, FFmpeg VP9 movie decoder, NVN-over-Vulkan, ImGui overlay).
- `third_party/` — External dependencies (fetched via `tools/setup.sh`, plus local `imgui/`).
- `STATUS.md` — Detailed changelog, verified fixes, and known issues.
