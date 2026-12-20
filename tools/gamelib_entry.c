#include "gamelib.h"

extern const uint64_t subsdk0_fn_addrs[];
extern const GuestFn subsdk0_fn_ptrs[];
extern const uint64_t subsdk0_fn_count;

extern const uint64_t main_fn_addrs[];
extern const GuestFn main_fn_ptrs[];
extern const uint64_t main_fn_count;

static const EchoGameLibTables kTables = {
    .abi = ECHO_GAMELIB_ABI,
    .subsdk0_addrs = subsdk0_fn_addrs,
    .subsdk0_fns = subsdk0_fn_ptrs,
    .subsdk0_count = &subsdk0_fn_count,
    .main_addrs = main_fn_addrs,
    .main_fns = main_fn_ptrs,
    .main_count = &main_fn_count,
};

ECHO_GAMELIB_EXPORT const EchoGameLibTables *echo_game_tables(void) {
    return &kTables;
}
