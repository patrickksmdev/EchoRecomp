#ifndef ECHO_UE4SS_MINI_H
#define ECHO_UE4SS_MINI_H

#include <stdint.h>
#include "rt.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Fast flag checked on every rt_dispatch(0x7101472d10) call. */
extern volatile int g_ue4ss_hook_active;
/* Count of active native UFunction::Func (EX_CallMath / direct exec*) hooks. */
extern volatile int g_ue4ss_native_hook_count;

/* Called from rt_dispatch when pc == UObject::ProcessEvent (0x7101472d10).
 * Returns 1 if it already called fn(c) (or handled the call), 0 to fall through. */
int ue4ss_on_process_event(Cpu *c, GuestFn orig_fn);

/* Called from rt_dispatch when g_ue4ss_native_hook_count > 0.
 * Returns 1 if pc matched a hooked native UFunction::Func and orig_fn(c) was called. */
int ue4ss_on_native_hook(Cpu *c, uint64_t pc, GuestFn orig_fn);

/* Called periodically from hid_poll_locked (also runs ECHO_UE5_PROBE=1). */
void ue4ss_mini_tick(uint64_t t_ns);

/* Called from hle_nn_hid on SDL_KEYDOWN (!repeat) to trigger UE4SS RegisterKeyBind callbacks. */
void ue4ss_on_key_down(int sdl_scancode, uint16_t sdl_mod);

/* Dump last UE4SS Lua->UE5 calls on crash (safe if no calls happened). */
void ue4ss_dump_ring(void);

#ifdef __cplusplus
}
#endif

#endif
