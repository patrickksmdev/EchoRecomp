#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Thread-safe C API for hle_nn_hid.c and hle_nn_os.c
bool echo_menu_is_open(void);
void echo_menu_toggle(void);
void echo_menu_close(void);
void echo_menu_push_event(const void* sdl_event);
float echo_menu_master_volume(void);
int echo_menu_operation_mode(void);
bool echo_menu_fullscreen(void);
void echo_menu_set_fullscreen(bool fullscreen);
int echo_menu_window_width(void);
int echo_menu_window_height(void);
void echo_menu_set_window_size(int width, int height);
int echo_menu_render_scale(void);
float echo_menu_fsr_sharpness(void);
int echo_menu_encounter_rate(void);
bool echo_menu_cursor_memory(void);
int echo_menu_exp_rate(void);
int echo_menu_gil_rate(void);
int echo_menu_vision_xp_rate(void);

#ifdef __cplusplus
}  // extern "C"

#include "nnsdk/nvn/vk.h"

namespace nvn::menu {

// Render thread: draws the ImGui overlay onto the swapchain image (expected in
// TRANSFER_DST_OPTIMAL on entry and left in TRANSFER_DST_OPTIMAL on exit).
// No-op when the menu is closed.
void record(VkCommandBuffer cmd, VkImage image, VkExtent2D extent, VkFormat format);

// Destroys swapchain-dependent framebuffers/image views (safe to call on resize or finalize).
void reset();

// Shuts down ImGui and Vulkan resources.
void shutdown();

}  // namespace nvn::menu
#endif
