#include <execinfo.h>
#include <signal.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "rt.h"

extern _Thread_local Cpu *g_tls_cpu;

static void crash_handler(int sig, siginfo_t *si, void *uc) {
    (void)uc;
    Cpu *c = g_tls_cpu;
    fprintf(stderr, "\nFATAL: signal %d at addr=%p", sig, si ? si->si_addr : NULL);
    if (c) {
        fprintf(stderr, " (guest pc=0x%llx lr=0x%llx x0=0x%llx x1=0x%llx x2=0x%llx)",
                (unsigned long long)c->pc, (unsigned long long)c->x[30],
                (unsigned long long)c->x[0], (unsigned long long)c->x[1],
                (unsigned long long)c->x[2]);
    }
    fprintf(stderr, "\n");
    void *bt[32];
    int n = backtrace(bt, 32);
    backtrace_symbols_fd(bt, n, STDERR_FILENO);
    _exit(128 + sig);
}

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
char **g_launch_argv = NULL;

int main(int argc, char **argv) {
    g_launch_argv = argv;
    const char *game_dir = (argc > 1) ? argv[1] : "../game";
    g_game_dir = game_dir;
    char exefs[1024];
    snprintf(exefs, sizeof exefs, "%s/exefs", game_dir);

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = crash_handler;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);

    /* Prevent SDL2 from hijacking SIGINT/SIGTERM into SDL_QUIT events that
     * would otherwise leave the window open until force-killed. */
    setenv("SDL_NO_SIGNAL_HANDLERS", "1", 0);

    /* Default NIER_DATA to a writable Linux cache directory instead of /sdcard/NieR
     * so spirv.bin and pipeline caches persist across runs without flicker. */
    if (!getenv("NIER_DATA") || !getenv("NIER_DATA")[0]) {
        const char *xdg = getenv("XDG_CACHE_HOME");
        const char *home = getenv("HOME");
        char data_dir[1024];
        if (xdg && xdg[0]) {
            mkdir(xdg, 0755);
            snprintf(data_dir, sizeof data_dir, "%s/echo-recomp", xdg);
        } else if (home && home[0]) {
            char cache_root[1024];
            snprintf(cache_root, sizeof cache_root, "%s/.cache", home);
            mkdir(cache_root, 0755);
            snprintf(data_dir, sizeof data_dir, "%s/echo-recomp", cache_root);
        } else {
            snprintf(data_dir, sizeof data_dir, "./nvn_data");
        }
        mkdir(data_dir, 0755);
        setenv("NIER_DATA", data_dir, 1);
        LOG("[echo-recomp] NIER_DATA not set; defaulting to %s\n", data_dir);
    }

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
