#include <string.h>
#include "rt.h"

extern const uint64_t subsdk0_fn_addrs[];
extern const GuestFn subsdk0_fn_ptrs[];
extern const uint64_t subsdk0_fn_count;

extern const uint64_t main_fn_addrs[];
extern const GuestFn main_fn_ptrs[];
extern const uint64_t main_fn_count;

static void call_guest(Cpu *c, uint64_t addr) {
    c->pc = addr;
    rt_dispatch(c);
}

const char *g_game_dir = "../game";

int main(int argc, char **argv) {
    const char *game_dir = (argc > 1) ? argv[1] : "../game";
    g_game_dir = game_dir;
    char exefs[1024];
    snprintf(exefs, sizeof exefs, "%s/exefs", game_dir);

    LOG("[echo-recomp] starting with game_dir=%s\n", game_dir);
    plat_reserve_guest();
    plat_commit(TLS_BASE, TLS_SIZE);
    plat_commit(HLE_HEAP, HLE_HEAP_SIZE);
    plat_commit(GUEST_STACK_BASE, 0x1000000); // 16 MB initial stack

    dispatch_add_table(subsdk0_fn_addrs, subsdk0_fn_ptrs, subsdk0_fn_count);
    dispatch_add_table(main_fn_addrs, main_fn_ptrs, main_fn_count);
    dispatch_init();

    loader_load(exefs);

    Cpu cpu;
    memset(&cpu, 0, sizeof cpu);
    cpu.sp = GUEST_STACK_BASE + 0x1000000 - 16;
    cpu.tpidr = TLS_BASE;
    cpu.tpidrro = TLS_BASE + 0x1000;

    uint64_t nnInit = loader_find_symbol("nninitStartup");
    if (nnInit) {
        LOG("[boot] calling nninitStartup at 0x%llx\n", (unsigned long long)nnInit);
        call_guest(&cpu, nnInit);
    }

    for (int mi = 0; mi < g_nmodules; mi++) {
        Module *m = &g_modules[mi];
        if (m->init) {
            LOG("[boot] calling %s DT_INIT 0x%llx\n", m->name, (unsigned long long)m->init);
            call_guest(&cpu, m->init);
        } else if (m->init_array && m->init_array_sz) {
            uint64_t count = m->init_array_sz / 8;
            uint64_t *arr = (uint64_t *)m->init_array;
            LOG("[boot] running %s init_array (%llu entries)\n", m->name, (unsigned long long)count);
            for (uint64_t i = 0; i < count; i++) {
                if (arr[i] && arr[i] != ~0ull) call_guest(&cpu, arr[i]);
            }
        }
    }

    uint64_t nnMain = loader_find_symbol("nnMain");
    if (!nnMain) {
        LOG("[boot] nnMain not exported; calling main+0x%llx\n", (unsigned long long)g_modules[1].text_off);
        nnMain = g_modules[1].base + g_modules[1].text_off;
    }
    LOG("[boot] jumping to nnMain at 0x%llx\n", (unsigned long long)nnMain);
    call_guest(&cpu, nnMain);
    LOG("[boot] nnMain returned\n");
    return 0;
}
