#include "hle.h"
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void map_fs_path(const char *guest_path, char *out, size_t n) {
    const char *colon = strchr(guest_path, ':');
    const char *rel = colon ? colon + 1 : guest_path;
    while (*rel == '/') rel++;
    if (colon && strncmp(guest_path, "rom", 3) == 0) {
        snprintf(out, n, "%s/romfs/%s", g_game_dir, rel);
    } else {
        snprintf(out, n, "./saves/%s", rel);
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
    mkdir("./saves", 0755);
    c->x[0] = RES_OK;
}
HLE_FUNC("_ZN2nn2fs13MountSaveDataEPKcRKNS_7account3UidE", hle_fs_mount_save) {
    mkdir("./saves", 0755);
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
    char host[1024];
    map_fs_path(path, host, sizeof host);
    const char *fmode = (mode & 2) ? ((mode & 1) ? "r+b" : "wb") : "rb";
    FILE *f = fopen(host, fmode);
    if (!f && (mode & 2)) f = fopen(host, "w+b");
    if (!f) {
        LOG("[fs] OpenFile(%s, mode=%d) -> NOT FOUND (%s)\n", path, mode, host);
        c->x[0] = MAKE_RESULT(2, 1);
        return;
    }
    LOG("[fs] OpenFile(%s) -> ok\n", path);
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
} OpenDir;

HLE_FUNC("_ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci", hle_fs_open_dir) {
    uint64_t *handle_out = (uint64_t *)(uintptr_t)c->x[0];
    const char *path = (const char *)(uintptr_t)c->x[1];
    int mode = (int)c->x[2];
    char host[1024];
    map_fs_path(path, host, sizeof host);
    DIR *d = opendir(host);
    if (!d) {
        LOG("[fs] OpenDirectory(%s) -> NOT FOUND (%s)\n", path, host);
        c->x[0] = MAKE_RESULT(2, 1);
        return;
    }
    LOG("[fs] OpenDirectory(%s) -> ok\n", path);
    OpenDir *od = malloc(sizeof *od);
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
        free(od);
    }
}

HLE_FUNC("_ZN2nn2fs22GetDirectoryEntryCountEPlNS0_15DirectoryHandleE", hle_fs_dir_count) {
    int64_t *out = (int64_t *)(uintptr_t)c->x[0];
    OpenDir *od = (OpenDir *)(uintptr_t)c->x[1];
    if (!od || !od->dir) { *out = 0; c->x[0] = MAKE_RESULT(2, 1); return; }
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
    if (!od || !od->dir) { *out_cnt = 0; c->x[0] = MAKE_RESULT(2, 1); return; }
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
