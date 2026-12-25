#include <execinfo.h>
#include <signal.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "rt.h"
#include "gamelib.h"
#include "launcher.h"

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
    extern void ue4ss_dump_ring(void);
    ue4ss_dump_ring();
    void *bt[32];
    int n = backtrace(bt, 32);
    backtrace_symbols_fd(bt, n, STDERR_FILENO);
    _exit(128 + sig);
}

static void call_guest(Cpu *c, uint64_t addr) {
    c->pc = addr;
    rt_dispatch(c);
}

const char *g_game_dir = "../game";
char **g_launch_argv = NULL;

int main(int argc, char **argv) {
    g_launch_argv = argv;
    bool force_launcher = false;
    bool prepare_mode = false;
    const char *arg_game_dir = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--launcher")) {
            force_launcher = true;
        } else if (!strcmp(argv[i], "--prepare")) {
            prepare_mode = true;
        } else if (!strcmp(argv[i], "--game") && i + 1 < argc) {
            arg_game_dir = argv[++i];
        } else if (!strncmp(argv[i], "--game=", 7)) {
            arg_game_dir = argv[i] + 7;
        } else if (!arg_game_dir) {
            arg_game_dir = argv[i];
        }
    }
    static char selected_game_dir[1024];
    const char *game_dir = arg_game_dir ? arg_game_dir : "../game";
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

    /* Default NIER_DATA to RECOMPLAUNCHER_DATA when launched from RecompLauncher,
     * otherwise a writable Linux XDG data directory instead of /sdcard/NieR so
     * libecho_game.so, saves, mods, caches, and settings persist across runs.
     * Respects an optional user-chosen path in $XDG_CONFIG_HOME/echo-recomp/data_dir.txt. */
    if (!getenv("NIER_DATA") || !getenv("NIER_DATA")[0]) {
        const char *rl_data = getenv("RECOMPLAUNCHER_DATA");
        const char *xdg_cfg = getenv("XDG_CONFIG_HOME");
        const char *xdg = getenv("XDG_DATA_HOME");
        const char *home = getenv("HOME");
        char data_dir[1024];
        data_dir[0] = '\0';

        if (rl_data && rl_data[0]) {
            snprintf(data_dir, sizeof data_dir, "%s", rl_data);
        }

        char cfg_path[1024];
        if (data_dir[0]) {
            cfg_path[0] = '\0';
        } else if (xdg_cfg && xdg_cfg[0]) {
            snprintf(cfg_path, sizeof cfg_path, "%s/echo-recomp/data_dir.txt", xdg_cfg);
        } else if (home && home[0]) {
            snprintf(cfg_path, sizeof cfg_path, "%s/.config/echo-recomp/data_dir.txt", home);
        } else {
            cfg_path[0] = '\0';
        }
        if (cfg_path[0]) {
            FILE *f = fopen(cfg_path, "rb");
            if (f) {
                if (fgets(data_dir, sizeof data_dir, f)) {
                    size_t len = strlen(data_dir);
                    while (len > 0 && (data_dir[len - 1] == '\n' || data_dir[len - 1] == '\r' ||
                                       data_dir[len - 1] == ' ' || data_dir[len - 1] == '\t')) {
                        data_dir[--len] = '\0';
                    }
                }
                fclose(f);
            }
        }

        if (!data_dir[0]) {
            if (xdg && xdg[0]) {
                mkdir(xdg, 0755);
                snprintf(data_dir, sizeof data_dir, "%s/echo-recomp", xdg);
            } else if (home && home[0]) {
                char local_dir[1024];
                char share_dir[1024];
                snprintf(local_dir, sizeof local_dir, "%s/.local", home);
                mkdir(local_dir, 0755);
                snprintf(share_dir, sizeof share_dir, "%s/.local/share", home);
                mkdir(share_dir, 0755);
                snprintf(data_dir, sizeof data_dir, "%s/echo-recomp", share_dir);
            } else {
                snprintf(data_dir, sizeof data_dir, "./nvn_data");
            }
        }
        mkdir(data_dir, 0755);
        setenv("NIER_DATA", data_dir, 1);
        LOG("[echo-recomp] NIER_DATA not set; defaulting to %s\n", data_dir);
    }

    /* Load saved game_dir from $NIER_DATA/game_dir.txt if no CLI arg was provided. */
    static char saved_game_dir[1024];
    if (!arg_game_dir) {
        const char *nd = getenv("NIER_DATA");
        if (nd && nd[0]) {
            char gd_path[1100];
            snprintf(gd_path, sizeof gd_path, "%s/game_dir.txt", nd);
            FILE *gf = fopen(gd_path, "rb");
            if (gf) {
                if (fgets(saved_game_dir, sizeof saved_game_dir, gf)) {
                    size_t len = strlen(saved_game_dir);
                    while (len > 0 && (saved_game_dir[len - 1] == '\n' || saved_game_dir[len - 1] == '\r')) {
                        saved_game_dir[--len] = '\0';
                    }
                    if (saved_game_dir[0]) {
                        game_dir = saved_game_dir;
                        g_game_dir = game_dir;
                        snprintf(exefs, sizeof exefs, "%s/exefs", game_dir);
                    }
                }
                fclose(gf);
            }
        }
    }

    if (prepare_mode) {
        return echo_prepare_headless(game_dir);
    }

    LOG("[echo-recomp] starting with game_dir=%s\n", game_dir);

    const char *sdl_vd = getenv("SDL_VIDEODRIVER");
    bool is_headless = (sdl_vd && !strcmp(sdl_vd, "dummy")) ||
                       (getenv("ECHO_AUTO_INPUT") && getenv("ECHO_AUTO_INPUT")[0] == '1') ||
                       (getenv("ECHO_NO_LAUNCHER") && getenv("ECHO_NO_LAUNCHER")[0] == '1');

    char main_nso_check[1100];
    snprintf(main_nso_check, sizeof main_nso_check, "%s/main", exefs);
    bool game_files_ok = (access(main_nso_check, R_OK) == 0);

    char update_reason[256] = {0};
    bool lib_needs_update = echo_gamelib_needs_update(game_dir, update_reason, sizeof update_reason);

    if (force_launcher || ((!gamelib_present(game_dir) || !game_files_ok || lib_needs_update) && !is_headless)) {
        const char *reason = force_launcher
                                 ? "Launcher opened with --launcher."
                                 : !gamelib_present(game_dir)
                                       ? "libecho_game.so not found. Build it from your extracted game files to play."
                                       : !game_files_ok
                                             ? "Game folder not found. Please select your extracted game files."
                                             : update_reason;
        if (!echo_run_launcher(game_dir, reason, selected_game_dir, sizeof selected_game_dir)) {
            LOG("[echo-recomp] launcher closed without starting game\n");
            return 0;
        }
        game_dir = selected_game_dir;
        g_game_dir = game_dir;
        snprintf(exefs, sizeof exefs, "%s/exefs", game_dir);
    }

    char lib_why[512] = {0};
    if (!gamelib_load(game_dir, lib_why, sizeof lib_why)) {
        FATAL("cannot load game library: %s\n", lib_why);
    }
    const EchoGameLibTables *gt = gamelib_tables();

    plat_reserve_guest();
    plat_commit(TLS_BASE, TLS_SIZE);
    plat_commit(HLE_HEAP, HLE_HEAP_SIZE);
    plat_commit(GUEST_STACK_BASE, 0x1000000); // 16 MB initial stack

    dispatch_add_table(gt->subsdk0_addrs, gt->subsdk0_fns, *gt->subsdk0_count);
    dispatch_add_table(gt->main_addrs, gt->main_fns, *gt->main_count);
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
