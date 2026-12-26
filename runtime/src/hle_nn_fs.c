#include "hle.h"
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_MODS 64

typedef struct {
    char name[256];
    char root[1024];
    int kind;  /* 0 = LayeredFS, 1 = UE4SS (Lua), 2 = Hybrid (UE4SS + LayeredFS) */
    bool enabled;
} ModEntry;

static pthread_mutex_t g_mods_mu = PTHREAD_MUTEX_INITIALIZER;
static bool g_mods_loaded = false;
static char g_mods_dir[1024] = "./mods";
static ModEntry g_mods[MAX_MODS];
static int g_mod_count = 0;

static void get_disabled_mods_path(char *out, size_t n) {
    const char *data = getenv("NIER_DATA");
    if (data && data[0]) {
        snprintf(out, n, "%s/disabled_mods.txt", data);
    } else {
        snprintf(out, n, "./disabled_mods.txt");
    }
}

static bool is_name_in_disabled_file(const char *name) {
    char path[1024];
    get_disabled_mods_path(path, sizeof path);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    char line[512];
    bool found = false;
    while (fgets(line, sizeof line, f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (len > 0 && strcmp(line, name) == 0) {
            found = true;
            break;
        }
    }
    fclose(f);
    return found;
}

static void save_disabled_mods_locked(void) {
    const char *data = getenv("NIER_DATA");
    if (data && data[0]) mkdir(data, 0755);
    char path[1024];
    get_disabled_mods_path(path, sizeof path);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    for (int i = 0; i < g_mod_count; i++) {
        if (!g_mods[i].enabled) {
            fprintf(f, "%s\n", g_mods[i].name);
        }
    }
    fclose(f);
}

static int cmp_mod_entry(const void *a, const void *b) {
    return strcmp(((const ModEntry *)a)->name, ((const ModEntry *)b)->name);
}

static void get_saves_dir(char *out, size_t n) {
    const char *data = getenv("NIER_DATA");
    if (data && data[0]) {
        mkdir(data, 0755);
        snprintf(out, n, "%s/saves", data);
    } else {
        snprintf(out, n, "./saves");
    }
}

static void scan_mods_locked(void) {
    const char *env_dir = getenv("ECHO_MODS_DIR");
    if (env_dir && env_dir[0]) {
        snprintf(g_mods_dir, sizeof g_mods_dir, "%s", env_dir);
    } else {
        const char *data = getenv("NIER_DATA");
        if (data && data[0]) {
            mkdir(data, 0755);
            snprintf(g_mods_dir, sizeof g_mods_dir, "%s/mods", data);
        } else {
            snprintf(g_mods_dir, sizeof g_mods_dir, "./mods");
        }
    }
    mkdir(g_mods_dir, 0755);

    g_mod_count = 0;
    DIR *d = opendir(g_mods_dir);
    if (!d) {
        g_mods_loaded = true;
        return;
    }

    struct dirent *de;
    while ((de = readdir(d)) != NULL && g_mod_count < MAX_MODS) {
        if (de->d_name[0] == '.') continue;
        char mod_path[1024];
        snprintf(mod_path, sizeof mod_path, "%s/%s", g_mods_dir, de->d_name);
        struct stat st;
        if (stat(mod_path, &st) != 0 || !S_ISDIR(st.st_mode)) continue;

        ModEntry *m = &g_mods[g_mod_count++];
        snprintf(m->name, sizeof m->name, "%s", de->d_name);

        char romfs_sub[1200];
        snprintf(romfs_sub, sizeof romfs_sub, "%s/romfs", mod_path);
        struct stat rst;
        bool has_romfs = (stat(romfs_sub, &rst) == 0 && S_ISDIR(rst.st_mode));
        if (has_romfs) {
            snprintf(m->root, sizeof m->root, "%s", romfs_sub);
        } else {
            snprintf(m->root, sizeof m->root, "%s", mod_path);
        }

        char lua_sub[1200];
        struct stat lst;
        snprintf(lua_sub, sizeof lua_sub, "%s/Scripts/main.lua", mod_path);
        bool has_lua = (stat(lua_sub, &lst) == 0 && S_ISREG(lst.st_mode));
        if (!has_lua) {
            snprintf(lua_sub, sizeof lua_sub, "%s/scripts/main.lua", mod_path);
            has_lua = (stat(lua_sub, &lst) == 0 && S_ISREG(lst.st_mode));
        }

        if (has_lua && has_romfs) {
            m->kind = 2;
        } else if (has_lua) {
            m->kind = 1;
        } else {
            m->kind = 0;
        }
        m->enabled = !is_name_in_disabled_file(m->name);
    }
    closedir(d);

    if (g_mod_count > 1) {
        qsort(g_mods, (size_t)g_mod_count, sizeof(ModEntry), cmp_mod_entry);
    }
    for (int i = 0; i < g_mod_count; i++) {
        const char *kstr = (g_mods[i].kind == 2) ? "hybrid" : (g_mods[i].kind == 1) ? "ue4ss" : "layeredfs";
        LOG("[fs] mod[%d] '%s' [%s] (%s) -> %s\n",
            i, g_mods[i].name, kstr, g_mods[i].enabled ? "enabled" : "disabled", g_mods[i].root);
    }
    g_mods_loaded = true;
}

static void ensure_mods_loaded(void) {
    pthread_mutex_lock(&g_mods_mu);
    if (!g_mods_loaded) scan_mods_locked();
    pthread_mutex_unlock(&g_mods_mu);
}

const char *echo_fs_mods_dir(void) {
    ensure_mods_loaded();
    return g_mods_dir;
}

int echo_fs_mod_count(void) {
    ensure_mods_loaded();
    pthread_mutex_lock(&g_mods_mu);
    int n = g_mod_count;
    pthread_mutex_unlock(&g_mods_mu);
    return n;
}

const char *echo_fs_mod_name(int index) {
    ensure_mods_loaded();
    pthread_mutex_lock(&g_mods_mu);
    const char *name = (index >= 0 && index < g_mod_count) ? g_mods[index].name : "";
    pthread_mutex_unlock(&g_mods_mu);
    return name;
}

bool echo_fs_mod_enabled(int index) {
    ensure_mods_loaded();
    pthread_mutex_lock(&g_mods_mu);
    bool en = (index >= 0 && index < g_mod_count) ? g_mods[index].enabled : false;
    pthread_mutex_unlock(&g_mods_mu);
    return en;
}

int echo_fs_mod_kind(int index) {
    ensure_mods_loaded();
    pthread_mutex_lock(&g_mods_mu);
    int k = (index >= 0 && index < g_mod_count) ? g_mods[index].kind : 0;
    pthread_mutex_unlock(&g_mods_mu);
    return k;
}

void echo_fs_mod_set_enabled(int index, bool enabled) {
    ensure_mods_loaded();
    pthread_mutex_lock(&g_mods_mu);
    if (index >= 0 && index < g_mod_count) {
        g_mods[index].enabled = enabled;
        save_disabled_mods_locked();
        LOG("[fs] mod '%s' %s\n", g_mods[index].name, enabled ? "enabled" : "disabled");
    }
    pthread_mutex_unlock(&g_mods_mu);
}

void echo_fs_reload_mods(void) {
    pthread_mutex_lock(&g_mods_mu);
    scan_mods_locked();
    pthread_mutex_unlock(&g_mods_mu);
}

static bool is_rom_path(const char *guest_path, const char **out_rel) {
    const char *colon = strchr(guest_path, ':');
    const char *rel = colon ? colon + 1 : guest_path;
    while (*rel == '/') rel++;
    if (out_rel) *out_rel = rel;
    return (colon && strncmp(guest_path, "rom", 3) == 0);
}

static void join_rel(char *out, size_t n, const char *root, const char *rel) {
    if (rel && rel[0]) {
        snprintf(out, n, "%s/%s", root, rel);
    } else {
        snprintf(out, n, "%s", root);
    }
}

static bool is_ue4ss_mod_host_path(const char *rel) {
    if (!rel || !rel[0] || strstr(rel, "..") != NULL) return false;
    return strstr(rel, "ue4ss/Mods/") != NULL || strstr(rel, "/mods/") != NULL ||
           strncmp(rel, "mods/", 5) == 0;
}

static bool resolve_rom_path(const char *rel, char *out, size_t n, const char **out_mod) {
    /* Allow UE4SS Lua mods (e.g. ImportFileAsTexture2D) to read host files inside mods/ or ue4ss/Mods/. */
    if (is_ue4ss_mod_host_path(rel)) {
        char abs_cand[1024];
        if (rel[0] == '/') snprintf(abs_cand, sizeof abs_cand, "%s", rel);
        else snprintf(abs_cand, sizeof abs_cand, "/%s", rel);
        struct stat st;
        if (stat(abs_cand, &st) == 0 && S_ISREG(st.st_mode)) {
            snprintf(out, n, "%s", abs_cand);
            if (out_mod) *out_mod = "ue4ss";
            return true;
        }
    }

    ensure_mods_loaded();
    pthread_mutex_lock(&g_mods_mu);
    const char *paks_prefix = "FFRS/Content/Paks/";
    bool is_paks = (rel && strncmp(rel, paks_prefix, strlen(paks_prefix)) == 0);
    const char *paks_rel = is_paks ? (rel + strlen(paks_prefix)) : NULL;
    for (int i = g_mod_count - 1; i >= 0; i--) {
        if (!g_mods[i].enabled) continue;
        char candidate[1024];
        join_rel(candidate, sizeof candidate, g_mods[i].root, rel);
        struct stat st;
        if (stat(candidate, &st) == 0) {
            snprintf(out, n, "%s", candidate);
            if (out_mod) *out_mod = g_mods[i].name;
            pthread_mutex_unlock(&g_mods_mu);
            return true;
        }
        /* Also map unified PC mod layouts: <mod>/Paks/~mods/<file> and <mod>/Paks/<file> */
        if (is_paks && paks_rel && paks_rel[0]) {
            const char *alt_subs[2] = { "Paks/~mods", "Paks" };
            for (int a = 0; a < 2; a++) {
                snprintf(candidate, sizeof candidate, "%s/%s/%s", g_mods[i].root, alt_subs[a], paks_rel);
                if (stat(candidate, &st) == 0) {
                    snprintf(out, n, "%s", candidate);
                    if (out_mod) *out_mod = g_mods[i].name;
                    pthread_mutex_unlock(&g_mods_mu);
                    return true;
                }
            }
        }
    }
    pthread_mutex_unlock(&g_mods_mu);

    char base[1024];
    snprintf(base, sizeof base, "%s/romfs", g_game_dir);
    join_rel(out, n, base, rel);
    if (out_mod) *out_mod = NULL;
    struct stat st;
    return stat(out, &st) == 0;
}

static void map_fs_path(const char *guest_path, char *out, size_t n) {
    const char *rel = NULL;
    if (is_rom_path(guest_path, &rel)) {
        resolve_rom_path(rel, out, n, NULL);
    } else {
        char saves_dir[1024];
        get_saves_dir(saves_dir, sizeof saves_dir);
        snprintf(out, n, "%s/%s", saves_dir, rel);
    }
}

HLE_FUNC("_ZN2nn2fs17QueryMountRomSizeEPm", hle_fs_query_rom_size) {
    ST64(c->x[0], 0);
    c->x[0] = RES_OK;
}

HLE_FUNC("_ZN2nn2fs8MountRomEPKcPvm", hle_fs_mount_rom) {
    LOG("[fs] MountRom(%s)\n", (const char *)(uintptr_t)c->x[0]);
    c->x[0] = RES_OK;
}

HLE_FUNC("_ZN2nn2fs13UnmountMountEPKc", hle_fs_unmount_mount) { (void)c; }
HLE_FUNC("_ZN2nn2fs7UnmountEPKc", hle_fs_unmount) { (void)c; }
HLE_FUNC("_ZN2nn2fs6CommitEPKc", hle_fs_commit) { c->x[0] = RES_OK; }
HLE_FUNC("_ZN2nn2fs14EnsureSaveDataERKNS_7account3UidE", hle_fs_ensure_save) {
    char saves_dir[1024];
    get_saves_dir(saves_dir, sizeof saves_dir);
    mkdir(saves_dir, 0755);
    c->x[0] = RES_OK;
}
HLE_FUNC("_ZN2nn2fs13MountSaveDataEPKcRKNS_7account3UidE", hle_fs_mount_save) {
    char saves_dir[1024];
    get_saves_dir(saves_dir, sizeof saves_dir);
    mkdir(saves_dir, 0755);
    c->x[0] = RES_OK;
}
HLE_FUNC("_ZN2nn2fs15GetSaveDataSizeEPlS1_RKNS_7account3UidE", hle_fs_save_size) {
    if (c->x[0]) ST64(c->x[0], 64ull << 20);
    if (c->x[1]) ST64(c->x[1], 16ull << 20);
    c->x[0] = RES_OK;
}

// nn::account stubs
HLE_FUNC("_ZN2nn7account10InitializeEv", hle_acc_init) { (void)c; }
HLE_FUNC("_ZN2nn7account22TryOpenPreselectedUserEPNS0_10UserHandleE", hle_acc_try_open) {
    if (c->x[0]) {
        ST64(c->x[0], 1ull);
        ST64(c->x[0] + 8, 0ull);
    }
    c->x[0] = 1; // bool true
}
HLE_FUNC("_ZN2nn7account12PopOpenUsersEPiPNS0_10UserHandleEi", hle_acc_pop_users) {
    if (c->x[0]) ST32(c->x[0], 1);
    if (c->x[1] && c->x[2] > 0) {
        ST64(c->x[1], 1ull);
        ST64(c->x[1] + 8, 0ull);
    }
    c->x[0] = RES_OK;
}
HLE_FUNC("_ZN2nn7account9GetUserIdEPNS0_3UidERKNS0_10UserHandleE", hle_acc_get_uid) {
    if (c->x[0]) {
        ST64(c->x[0], 0x1122334455667788ull);
        ST64(c->x[0] + 8, 0x99aabbccddeeff01ull);
    }
    c->x[0] = RES_OK;
}
HLE_FUNC("_ZN2nn7account9CloseUserERKNS0_10UserHandleE", hle_acc_close) { (void)c; }
HLE_FUNC("_ZN2nn7account13PushOpenUsersEv", hle_acc_push_users) { (void)c; }

HLE_FUNC("_ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc", hle_fs_get_entry_type) {
    uint32_t *out_type = (uint32_t *)(uintptr_t)c->x[0];
    const char *path = (const char *)(uintptr_t)c->x[1];
    char host[1024];
    map_fs_path(path, host, sizeof host);
    struct stat st;
    if (stat(host, &st) != 0) {
        LOG("[fs] GetEntryType(%s) -> NOT FOUND (%s)\n", path, host);
        c->x[0] = MAKE_RESULT(2, 1); // PathNotFound
        return;
    }
    *out_type = S_ISDIR(st.st_mode) ? 0 : 1; // 0=Directory, 1=File
    c->x[0] = RES_OK;
}

HLE_FUNC("_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci", hle_fs_open_file) {
    uint64_t *handle_out = (uint64_t *)(uintptr_t)c->x[0];
    const char *path = (const char *)(uintptr_t)c->x[1];
    int mode = (int)c->x[2];
    const char *rel = NULL;
    const char *mod_name = NULL;
    char host[1024];
    if (is_rom_path(path, &rel)) {
        resolve_rom_path(rel, host, sizeof host, &mod_name);
    } else {
        map_fs_path(path, host, sizeof host);
    }
    const char *fmode = (mode & 2) ? ((mode & 1) ? "r+b" : "wb") : "rb";
    FILE *f = fopen(host, fmode);
    if (!f && (mode & 2)) f = fopen(host, "w+b");
    if (!f) {
        LOG("[fs] OpenFile(%s, mode=%d) -> NOT FOUND (%s)\n", path, mode, host);
        c->x[0] = MAKE_RESULT(2, 1);
        return;
    }
    if (mod_name) {
        LOG("[fs] OpenFile(%s) -> ok [mod: %s]\n", path, mod_name);
    } else {
        LOG("[fs] OpenFile(%s) -> ok\n", path);
    }
    *handle_out = (uint64_t)(uintptr_t)f;
    c->x[0] = RES_OK;
}

HLE_FUNC("_ZN2nn2fs9CloseFileENS0_10FileHandleE", hle_fs_close_file) {
    FILE *f = (FILE *)(uintptr_t)c->x[0];
    if (f) fclose(f);
}

HLE_FUNC("_ZN2nn2fs11GetFileSizeEPlNS0_10FileHandleE", hle_fs_get_file_size) {
    int64_t *out_sz = (int64_t *)(uintptr_t)c->x[0];
    FILE *f = (FILE *)(uintptr_t)c->x[1];
    if (!f) { c->x[0] = MAKE_RESULT(2, 1); return; }
    long cur = ftell(f);
    fseek(f, 0, SEEK_END);
    *out_sz = (int64_t)ftell(f);
    fseek(f, cur, SEEK_SET);
    c->x[0] = RES_OK;
}

HLE_FUNC("_ZN2nn2fs8ReadFileENS0_10FileHandleElPvm", hle_fs_read_file_3) {
    FILE *f = (FILE *)(uintptr_t)c->x[0];
    int64_t off = (int64_t)c->x[1];
    void *dst = (void *)(uintptr_t)c->x[2];
    size_t sz = (size_t)c->x[3];
    if (!f) { c->x[0] = MAKE_RESULT(2, 1); return; }
    fseek(f, (long)off, SEEK_SET);
    (void)fread(dst, 1, sz, f);
    c->x[0] = RES_OK;
}

HLE_FUNC("_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm", hle_fs_read_file_4) {
    uint64_t *out_read = (uint64_t *)(uintptr_t)c->x[0];
    FILE *f = (FILE *)(uintptr_t)c->x[1];
    int64_t off = (int64_t)c->x[2];
    void *dst = (void *)(uintptr_t)c->x[3];
    size_t sz = (size_t)c->x[4];
    if (!f) { c->x[0] = MAKE_RESULT(2, 1); return; }
    fseek(f, (long)off, SEEK_SET);
    *out_read = (uint64_t)fread(dst, 1, sz, f);
    c->x[0] = RES_OK;
}

typedef struct {
    char name[769];
    char reserved0[3];
    int8_t type;
    char reserved1[3];
    int64_t size;
} NnFsDirectoryEntry;

typedef struct {
    DIR *dir;
    char base[1024];
    int mode;
    /* Merged directory listing for rom: paths (base + enabled mods) */
    bool merged;
    NnFsDirectoryEntry *entries;
    int64_t count;
    int64_t cap;
    int64_t pos;
} OpenDir;

static void merged_dir_add_layer(OpenDir *od, const char *dir_path) {
    DIR *d = opendir(dir_path);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char full[2048];
        snprintf(full, sizeof full, "%s/%s", dir_path, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        bool is_dir = S_ISDIR(st.st_mode);
        if ((is_dir && !(od->mode & 1)) || (!is_dir && !(od->mode & 2))) continue;

        /* Deduplicate by name; later layers (mods) override earlier ones */
        int64_t found = -1;
        for (int64_t i = 0; i < od->count; i++) {
            if (strcmp(od->entries[i].name, de->d_name) == 0) {
                found = i;
                break;
            }
        }
        NnFsDirectoryEntry *ent;
        if (found >= 0) {
            ent = &od->entries[found];
        } else {
            if (od->count >= od->cap) {
                int64_t new_cap = od->cap ? od->cap * 2 : 64;
                NnFsDirectoryEntry *nb = realloc(od->entries, (size_t)new_cap * sizeof(NnFsDirectoryEntry));
                if (!nb) continue;
                od->entries = nb;
                od->cap = new_cap;
            }
            ent = &od->entries[od->count++];
        }
        memset(ent, 0, sizeof *ent);
        snprintf(ent->name, sizeof ent->name, "%s", de->d_name);
        ent->type = is_dir ? 0 : 1;
        ent->size = is_dir ? 0 : (int64_t)st.st_size;
    }
    closedir(d);
}

HLE_FUNC("_ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci", hle_fs_open_dir) {
    uint64_t *handle_out = (uint64_t *)(uintptr_t)c->x[0];
    const char *path = (const char *)(uintptr_t)c->x[1];
    int mode = (int)c->x[2];
    const char *rel = NULL;

    if (is_rom_path(path, &rel)) {
        ensure_mods_loaded();
        bool any_exists = false;
        char base_root[1024];
        char base_dir[1024];
        snprintf(base_root, sizeof base_root, "%s/romfs", g_game_dir);
        join_rel(base_dir, sizeof base_dir, base_root, rel);
        struct stat st;
        if (stat(base_dir, &st) == 0 && S_ISDIR(st.st_mode)) any_exists = true;

        OpenDir *od = calloc(1, sizeof *od);
        od->merged = true;
        od->mode = mode;

        if (any_exists) merged_dir_add_layer(od, base_dir);

        pthread_mutex_lock(&g_mods_mu);
        bool is_paks_dir = (rel && (strcmp(rel, "FFRS/Content/Paks") == 0 || strcmp(rel, "FFRS/Content/Paks/") == 0));
        for (int i = 0; i < g_mod_count; i++) {
            if (!g_mods[i].enabled) continue;
            char mdir[1024];
            join_rel(mdir, sizeof mdir, g_mods[i].root, rel);
            if (stat(mdir, &st) == 0 && S_ISDIR(st.st_mode)) {
                any_exists = true;
                merged_dir_add_layer(od, mdir);
            }
            if (is_paks_dir) {
                const char *alt_subs[2] = { "Paks", "Paks/~mods" };
                for (int a = 0; a < 2; a++) {
                    snprintf(mdir, sizeof mdir, "%s/%s", g_mods[i].root, alt_subs[a]);
                    if (stat(mdir, &st) == 0 && S_ISDIR(st.st_mode)) {
                        any_exists = true;
                        merged_dir_add_layer(od, mdir);
                    }
                }
            }
        }
        pthread_mutex_unlock(&g_mods_mu);

        if (!any_exists) {
            free(od->entries);
            free(od);
            LOG("[fs] OpenDirectory(%s) -> NOT FOUND (%s)\n", path, base_dir);
            c->x[0] = MAKE_RESULT(2, 1);
            return;
        }
        LOG("[fs] OpenDirectory(%s) -> ok (%lld entries)\n", path, (long long)od->count);
        *handle_out = (uint64_t)(uintptr_t)od;
        c->x[0] = RES_OK;
        return;
    }

    char host[1024];
    map_fs_path(path, host, sizeof host);
    DIR *d = opendir(host);
    if (!d) {
        LOG("[fs] OpenDirectory(%s) -> NOT FOUND (%s)\n", path, host);
        c->x[0] = MAKE_RESULT(2, 1);
        return;
    }
    LOG("[fs] OpenDirectory(%s) -> ok\n", path);
    OpenDir *od = calloc(1, sizeof *od);
    od->dir = d;
    snprintf(od->base, sizeof od->base, "%s", host);
    od->mode = mode;
    *handle_out = (uint64_t)(uintptr_t)od;
    c->x[0] = RES_OK;
}

HLE_FUNC("_ZN2nn2fs14CloseDirectoryENS0_15DirectoryHandleE", hle_fs_close_dir) {
    OpenDir *od = (OpenDir *)(uintptr_t)c->x[0];
    if (od) {
        if (od->dir) closedir(od->dir);
        free(od->entries);
        free(od);
    }
}

HLE_FUNC("_ZN2nn2fs22GetDirectoryEntryCountEPlNS0_15DirectoryHandleE", hle_fs_dir_count) {
    int64_t *out = (int64_t *)(uintptr_t)c->x[0];
    OpenDir *od = (OpenDir *)(uintptr_t)c->x[1];
    if (!od) { *out = 0; c->x[0] = MAKE_RESULT(2, 1); return; }
    if (od->merged) {
        *out = od->count;
        c->x[0] = RES_OK;
        return;
    }
    if (!od->dir) { *out = 0; c->x[0] = MAKE_RESULT(2, 1); return; }
    long pos = telldir(od->dir);
    rewinddir(od->dir);
    int64_t cnt = 0;
    struct dirent *de;
    while ((de = readdir(od->dir)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char full[2048];
        snprintf(full, sizeof full, "%s/%s", od->base, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        bool is_dir = S_ISDIR(st.st_mode);
        if ((is_dir && (od->mode & 1)) || (!is_dir && (od->mode & 2))) cnt++;
    }
    seekdir(od->dir, pos);
    *out = cnt;
    c->x[0] = RES_OK;
}

HLE_FUNC("_ZN2nn2fs13ReadDirectoryEPlPNS0_14DirectoryEntryENS0_15DirectoryHandleEl", hle_fs_read_dir) {
    int64_t *out_cnt = (int64_t *)(uintptr_t)c->x[0];
    NnFsDirectoryEntry *entries = (NnFsDirectoryEntry *)(uintptr_t)c->x[1];
    OpenDir *od = (OpenDir *)(uintptr_t)c->x[2];
    int64_t max_entries = (int64_t)c->x[3];
    if (!od) { *out_cnt = 0; c->x[0] = MAKE_RESULT(2, 1); return; }
    if (od->merged) {
        int64_t n = 0;
        while (n < max_entries && od->pos < od->count) {
            entries[n++] = od->entries[od->pos++];
        }
        *out_cnt = n;
        c->x[0] = RES_OK;
        return;
    }
    if (!od->dir) { *out_cnt = 0; c->x[0] = MAKE_RESULT(2, 1); return; }
    int64_t n = 0;
    struct dirent *de;
    while (n < max_entries && (de = readdir(od->dir)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char full[2048];
        snprintf(full, sizeof full, "%s/%s", od->base, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        bool is_dir = S_ISDIR(st.st_mode);
        if ((is_dir && !(od->mode & 1)) || (!is_dir && !(od->mode & 2))) continue;
        memset(&entries[n], 0, sizeof entries[n]);
        snprintf(entries[n].name, sizeof entries[n].name, "%s", de->d_name);
        entries[n].type = is_dir ? 0 : 1;
        entries[n].size = is_dir ? 0 : (int64_t)st.st_size;
        n++;
    }
    *out_cnt = n;
    c->x[0] = RES_OK;
}

HLE_FUNC("_ZN2nn2fs10CreateFileEPKcl", hle_fs_create_file) {
    const char *path = (const char *)(uintptr_t)c->x[0];
    int64_t size = (int64_t)c->x[1];
    char host[1024];
    map_fs_path(path, host, sizeof host);
    FILE *f = fopen(host, "wb");
    if (!f) {
        c->x[0] = MAKE_RESULT(2, 1);
        return;
    }
    if (size > 0) {
        if (ftruncate(fileno(f), (off_t)size) != 0) {}
    }
    fclose(f);
    LOG("[fs] CreateFile(%s, %lld) -> ok\n", path, (long long)size);
    c->x[0] = RES_OK;
}

HLE_FUNC("_ZN2nn2fs11SetFileSizeENS0_10FileHandleEl", hle_fs_set_file_size) {
    FILE *f = (FILE *)(uintptr_t)c->x[0];
    int64_t size = (int64_t)c->x[1];
    if (!f) { c->x[0] = MAKE_RESULT(2, 1); return; }
    fflush(f);
    if (ftruncate(fileno(f), (off_t)size) != 0) {}
    c->x[0] = RES_OK;
}

HLE_FUNC("_ZN2nn2fs9WriteFileENS0_10FileHandleElPKvmRKNS0_11WriteOptionE", hle_fs_write_file) {
    FILE *f = (FILE *)(uintptr_t)c->x[0];
    int64_t offset = (int64_t)c->x[1];
    const void *buf = (const void *)(uintptr_t)c->x[2];
    size_t size = (size_t)c->x[3];
    if (!f) { c->x[0] = MAKE_RESULT(2, 1); return; }
    fseeko(f, (off_t)offset, SEEK_SET);
    if (size > 0 && buf) fwrite(buf, 1, size, f);
    fflush(f);
    c->x[0] = RES_OK;
}

HLE_FUNC("_ZN2nn2fs9FlushFileENS0_10FileHandleE", hle_fs_flush_file) {
    FILE *f = (FILE *)(uintptr_t)c->x[0];
    if (f) fflush(f);
    c->x[0] = RES_OK;
}
