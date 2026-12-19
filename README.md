# echo-recomp

Static recompilation runtime and toolchain (AArch64 -> C -> x86-64 Linux).

> **Note:** This repository contains no game code or assets. You must provide your own extracted `exefs/` and `romfs/` directories outside the repository (e.g. `../game`).

## Requirements (Linux x86-64)

- CMake >= 3.22
- Clang or GCC (C11 / C++20)
- Python 3.10+ (with `unicorn` in `.venv` for jump-table analysis)
- SDL2 (`libsdl2-dev` / `sdl2`)
- Vulkan SDK / loader (`libvulkan-dev` / `vulkan-icd-loader`)
- `zlib`, `libopus`

## Structure

- `tools/` — NSO parser, AArch64-to-C static lifter, and code generator
- `runtime/` — Host runtime (CPU state, dispatch, kernel/OS HLE, filesystem, audio, NVN-over-Vulkan)
- `third_party/` — External dependencies (fetched via setup script)
