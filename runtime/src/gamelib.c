#include "gamelib.h"

#include <dlfcn.h>
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void *g_lib_handle = NULL;
static const EchoGameLibTables *g_tables = NULL;
static bool g_load_attempted = false;

static bool file_exists(const char *path) {
    return path && path[0] && access(path, R_OK) == 0;
}

static bool get_exe_dir(char *out, size_t out_size) {
    char buf[1024];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return false;
    buf[n] = '\0';
    char *dir = dirname(buf);
    snprintf(out, out_size, "%s", dir);
    return true;
}

bool gamelib_find(const char *game_dir, char *out, size_t out_size) {
    char cand[1280];

    const char *env_lib = getenv("ECHO_GAME_LIB");
    if (env_lib && env_lib[0] && file_exists(env_lib)) {
        if (out && out_size) snprintf(out, out_size, "%s", env_lib);
        return true;
    }

    char exe_dir[1024];
    if (get_exe_dir(exe_dir, sizeof(exe_dir))) {
        snprintf(cand, sizeof(cand), "%s/%s", exe_dir, ECHO_GAMELIB_NAME);
        if (file_exists(cand)) {
            if (out && out_size) snprintf(out, out_size, "%s", cand);
            return true;
        }
    }

    const char *data_dir = getenv("NIER_DATA");
    if (data_dir && data_dir[0]) {
        snprintf(cand, sizeof(cand), "%s/%s", data_dir, ECHO_GAMELIB_NAME);
        if (file_exists(cand)) {
            if (out && out_size) snprintf(out, out_size, "%s", cand);
            return true;
        }
    }

    if (game_dir && game_dir[0]) {
        snprintf(cand, sizeof(cand), "%s/%s", game_dir, ECHO_GAMELIB_NAME);
        if (file_exists(cand)) {
            if (out && out_size) snprintf(out, out_size, "%s", cand);
            return true;
        }
    }

    return false;
}

bool gamelib_present(const char *game_dir) {
    return gamelib_find(game_dir, NULL, 0);
}

bool gamelib_load(const char *game_dir, char *why, size_t why_size) {
    if (g_load_attempted) {
        return g_tables != NULL;
    }
    g_load_attempted = true;

    char path[1280];
    if (!gamelib_find(game_dir, path, sizeof(path))) {
        if (why && why_size) {
            snprintf(why, why_size, "%s not found (set ECHO_GAME_LIB or build via Launcher)", ECHO_GAMELIB_NAME);
        }
        return false;
    }

    dlerror();
    void *h = dlopen(path, RTLD_NOW | RTLD_GLOBAL);
    if (!h) {
        const char *err = dlerror();
        if (why && why_size) {
            snprintf(why, why_size, "dlopen(%s) failed: %s", path, err ? err : "unknown error");
        }
        return false;
    }

    EchoGameLibEntry entry = (EchoGameLibEntry)dlsym(h, ECHO_GAMELIB_ENTRY);
    if (!entry) {
        const char *err = dlerror();
        if (why && why_size) {
            snprintf(why, why_size, "dlsym(%s) failed: %s", ECHO_GAMELIB_ENTRY, err ? err : "missing symbol");
        }
        dlclose(h);
        return false;
    }

    const EchoGameLibTables *t = entry();
    if (!t || t->abi != ECHO_GAMELIB_ABI) {
        if (why && why_size) {
            snprintf(why, why_size, "incompatible %s ABI (got %u, expected %u)",
                     ECHO_GAMELIB_NAME, t ? t->abi : 0u, (unsigned)ECHO_GAMELIB_ABI);
        }
        dlclose(h);
        return false;
    }

    g_lib_handle = h;
    g_tables = t;
    fprintf(stderr, "[gamelib] loaded %s (subsdk0=%llu, main=%llu functions)\n",
            path,
            (unsigned long long)(t->subsdk0_count ? *t->subsdk0_count : 0),
            (unsigned long long)(t->main_count ? *t->main_count : 0));
    return true;
}

const EchoGameLibTables *gamelib_tables(void) {
    return g_tables;
}
