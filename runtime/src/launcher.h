#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Show the pre-boot Dear ImGui Launcher & Compiler window (SDL2 + Vulkan).
 * Allows selecting the extracted game folder, building libecho_game.so via
 * tools/gen.py + tools/fix_jumptables.py + CMake, and launching the game.
 * Returns true if the user chose Play (selected path written into out_game_dir),
 * or false if the user quit. */
bool echo_run_launcher(const char *initial_game_dir, const char *reason,
                       char *out_game_dir, size_t out_size);

/* Returns true if the game library in $NIER_DATA was built with an older
 * ABI or different generator/header build ID than the current binary/AppImage.
 * Returns false when running a local dev build (<exe_dir>/libecho_game.so) so
 * local and AppImage builds stay independent. */
bool echo_gamelib_needs_update(const char *game_dir, char *out_reason, size_t out_size);

/* Windowless setup mode (--prepare) for launchers such as RecompLauncher.
 * Validates game_dir, builds libecho_game.so if missing or outdated, prints
 * "progress <0..1> <text>" lines to stdout, and prints "wrong-input game <reason>"
 * on invalid game folders. Returns 0 on success, non-zero on failure. */
int echo_prepare_headless(const char *game_dir);

#ifdef __cplusplus
}
#endif
