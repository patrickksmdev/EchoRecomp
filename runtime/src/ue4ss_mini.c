#include "ue4ss_mini.h"
#include "hle.h"
#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#ifdef ECHO_HAVE_LUAJIT
#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>
#endif

/* Confirmed UE5 Switch addresses (MAIN_BASE = 0x7101000000) */
#define UE5_GUOBJECTARRAY    (MAIN_BASE + 0x07c8e690ull)
#define UE5_FNAMEPOOL        (MAIN_BASE + 0x07c54940ull)
#define UE5_FNAMEPOOL_GUARD  (MAIN_BASE + 0x07c6f910ull)
#define UE5_PROCESSEVENT     (MAIN_BASE + 0x00472d10ull)
#define UE5_FFRAME_STEP      (MAIN_BASE + 0x00470e14ull) /* FFrame::Step(Stack, Context, Result) */
#define UE5_STATIC_CONSTRUCT (MAIN_BASE + 0x00498f30ull)
#define UE5_FMEMORY_MALLOC   (MAIN_BASE + 0x000b7040ull) /* FMemory::Malloc(Count, Alignment) */
#define UE5_FMEMORY_FREE     (MAIN_BASE + 0x000b70f8ull) /* FMemory::Free(Original) */
#define UE5_COPY_SCRIPT_STR  (MAIN_BASE + 0x002f5c20ull) /* UScriptStruct::CopyScriptStruct */

/* Confirmed UE5 struct offsets */
#define UOBJ_FLAGS_OFF       0x08ull
#define UOBJ_CLASS_OFF       0x10ull
#define UOBJ_NAME_OFF        0x18ull
#define UOBJ_OUTER_OFF       0x20ull
#define UFIELD_NEXT_OFF      0x28ull
#define USTR_SUPER_OFF       0x40ull
#define USTR_CHILDREN_OFF    0x48ull
#define USTR_CHILDPROPS_OFF  0x50ull
#define UCLASS_INTERFACES_OFF 0x228ull /* Confirmed @ 0x71003110cc (UClass::ImplementsInterface) */
#define UFUNC_FLAGS_OFF      0xb0ull
#define UFUNC_NUMPARMS_OFF   0xb4ull
#define UFUNC_PARMSSIZE_OFF  0xb6ull
#define UFUNC_RETOFF_OFF     0xb8ull
#define UFUNC_FUNC_OFF       0xd8ull

/* Confirmed UE5.3/5.4 FField / FProperty offsets */
#define FFIELD_CLASS_OFF     0x08ull
#define FFIELD_NEXT_OFF      0x18ull
#define FFIELD_NAME_OFF      0x20ull
#define FPROP_ELEMSIZE_OFF   0x30ull /* Confirmed @ 0x710040d27c (PropertyBool.cpp) */
#define FPROP_FLAGS_OFF      0x38ull
#define FPROP_OFFSET_OFF     0x44ull
#define FBOOL_BYTEOFFSET_OFF 0x71ull
#define FBOOL_FIELDMASK_OFF  0x73ull

#define CPF_PARM             0x0000000000000080ull
#define CPF_OUTPARM          0x0000000000000100ull
#define CPF_RETURNPARM       0x0000000000000400ull
#define FUNC_NATIVE          0x00000400u

volatile int g_ue4ss_hook_active = 0;
volatile int g_ue4ss_native_hook_count = 0;

static uint64_t ue5_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int ue5_ptr_ok(uint64_t p) {
    /* On x86-64 Linux, valid guest (MAIN_BASE=0x7101000000), PIE/heap (0x55...),
     * and mmap/FMallocBinned2 (0x7f...) pointers are all >= 0x7000000000. */
    return p >= 0x7000000000ull && p < 0x0000800000000000ull && (p & 7ull) == 0ull;
}

static int ue5_data_ptr_ok(uint64_t p) {
    return p >= 0x7000000000ull && p < 0x0000800000000000ull;
}

static uint64_t ue5_array_inner(uint64_t prop) {
    if (!ue5_ptr_ok(prop)) return 0ull;
    /* Confirmed in UE5 Switch build (e.g. SetDisplayEntryList.InList):
     * FArrayProperty::Inner is at +0x78 (+0x70 holds padding/ArrayFlags). */
    uint64_t c78 = *(const uint64_t *)(uintptr_t)(prop + 0x78ull);
    if (ue5_ptr_ok(c78)) return c78;
    uint64_t c70 = *(const uint64_t *)(uintptr_t)(prop + 0x70ull);
    if (ue5_ptr_ok(c70)) return c70;
    return 0ull;
}

static int ue5_decode_fname_num(uint32_t cmp_idx, uint32_t number, char *out, size_t out_cap) {
    if (!out || out_cap < 2) return 0;
    out[0] = '\0';
    uint32_t block = cmp_idx >> 16;
    uint32_t off_units = cmp_idx & 0xffffu;
    if (block >= 8192u) return 0;
    uint64_t block_ptr = *(const uint64_t *)(uintptr_t)(UE5_FNAMEPOOL + 0x38ull + (uint64_t)block * 8ull);
    if (!ue5_ptr_ok(block_ptr)) return 0;
    uint64_t entry = block_ptr + (uint64_t)off_units * 2ull; /* Stride = 2 */
    uint16_t hdr = *(const uint16_t *)(uintptr_t)entry;
    int is_wide = hdr & 1;
    uint32_t len = hdr >> 6;
    if (len == 0 || len >= 256u) return 0;
    size_t n = (len < out_cap - 1) ? len : (out_cap - 1);
    if (!is_wide) {
        const char *s = (const char *)(uintptr_t)(entry + 2ull);
        for (size_t i = 0; i < n; i++) {
            unsigned char ch = (unsigned char)s[i];
            out[i] = (ch >= 0x20 && ch < 0x7f) ? (char)ch : '?';
        }
    } else {
        const uint16_t *ws = (const uint16_t *)(uintptr_t)(entry + 2ull);
        for (size_t i = 0; i < n; i++) {
            uint16_t ch = ws[i];
            out[i] = (ch >= 0x20 && ch < 0x7f) ? (char)ch : '?';
        }
    }
    out[n] = '\0';
    /* Standard UE5 FName format: Number > 0 appends "_<Number - 1>" (e.g. Overlay_1, Overlay_2). */
    if (number > 0 && n + 16 < out_cap) {
        snprintf(out + n, out_cap - n, "_%u", number - 1u);
    }
    return 1;
}

static int ue5_decode_fname(uint32_t cmp_idx, char *out, size_t out_cap) {
    return ue5_decode_fname_num(cmp_idx, 0u, out, out_cap);
}

static int ue5_decode_fname_at(uint64_t addr, char *out, size_t out_cap) {
    if (!ue5_data_ptr_ok(addr)) {
        if (out && out_cap) out[0] = '\0';
        return 0;
    }
    uint32_t cmp_idx = *(const uint32_t *)(uintptr_t)addr;
    uint32_t number = *(const uint32_t *)(uintptr_t)(addr + 4ull);
    return ue5_decode_fname_num(cmp_idx, number, out, out_cap);
}

static int ue5_obj_name(uint64_t obj, char *out, size_t cap) {
    if (!ue5_ptr_ok(obj)) {
        if (out && cap) out[0] = '\0';
        return 0;
    }
    return ue5_decode_fname_at(obj + UOBJ_NAME_OFF, out, cap);
}

static int ue5_obj_class_name(uint64_t obj, char *out, size_t cap) {
    if (!ue5_ptr_ok(obj)) {
        if (out && cap) out[0] = '\0';
        return 0;
    }
    uint64_t cls = *(const uint64_t *)(uintptr_t)(obj + UOBJ_CLASS_OFF);
    return ue5_obj_name(cls, out, cap);
}

static void ue5_obj_full_name(uint64_t obj, char *out, size_t cap) {
    if (!out || cap < 2) return;
    out[0] = '\0';
    if (!ue5_ptr_ok(obj)) return;

    char chain[64][128];
    int depth = 0;
    uint64_t cur = obj;
    while (ue5_ptr_ok(cur) && depth < 64) {
        if (!ue5_obj_name(cur, chain[depth], sizeof(chain[depth]))) break;
        depth++;
        cur = *(const uint64_t *)(uintptr_t)(cur + UOBJ_OUTER_OFF);
    }
    if (depth == 0) return;

    char cls[128] = {0};
    ue5_obj_class_name(obj, cls, sizeof(cls));
    size_t pos = 0;
    if (cls[0]) {
        int w = snprintf(out + pos, cap - pos, "%s ", cls);
        if (w > 0) pos += ((size_t)w < cap - pos) ? (size_t)w : (cap - pos - 1);
    }
    for (int i = depth - 1; i >= 0 && pos + 1 < cap; i--) {
        const char *sep = (i == depth - 1) ? "" : (i == 0 && depth > 2 ? ":" : ".");
        int w = snprintf(out + pos, cap - pos, "%s%s", sep, chain[i]);
        if (w > 0) pos += ((size_t)w < cap - pos) ? (size_t)w : (cap - pos - 1);
    }
}

static int ue5_is_a(uint64_t obj, const char *target_class) {
    if (!ue5_ptr_ok(obj) || !target_class || !target_class[0]) return 0;
    uint64_t cls = *(const uint64_t *)(uintptr_t)(obj + UOBJ_CLASS_OFF);
    char name[128];
    for (int depth = 0; depth < 32 && ue5_ptr_ok(cls); depth++) {
        if (ue5_obj_name(cls, name, sizeof(name)) && strcmp(name, target_class) == 0) {
            return 1;
        }
        cls = *(const uint64_t *)(uintptr_t)(cls + USTR_SUPER_OFF);
    }
    return 0;
}

static int ue5_field_name(uint64_t field, char *out, size_t cap) {
    if (!ue5_ptr_ok(field)) return 0;
    return ue5_decode_fname_at(field + FFIELD_NAME_OFF, out, cap);
}

static int ue5_field_class_name(uint64_t field, char *out, size_t cap) {
    if (!ue5_ptr_ok(field)) return 0;
    uint64_t fcls = *(const uint64_t *)(uintptr_t)(field + FFIELD_CLASS_OFF);
    if (!ue5_ptr_ok(fcls)) return 0;
    uint32_t idx = *(const uint32_t *)(uintptr_t)fcls; /* FFieldClass::Name at +0x00 */
    return ue5_decode_fname(idx, out, cap);
}

#define REFLECT_CACHE_CAP 4096

typedef struct {
    uint64_t ustruct;
    uint64_t name_hash;
    char name[64];
    uint64_t result;
    uint8_t valid;
} ReflectCacheEntry;

static ReflectCacheEntry g_prop_cache[REFLECT_CACHE_CAP];
static ReflectCacheEntry g_func_cache[REFLECT_CACHE_CAP];

static uint64_t fnv1a_str(const char *s) {
    uint64_t h = 14695981039346656037ull;
    while (*s) {
        h ^= (unsigned char)(*s++);
        h *= 1099511628211ull;
    }
    return h;
}

static uint64_t ue5_find_property(uint64_t ustruct, const char *prop_name) {
    if (!ue5_ptr_ok(ustruct) || !prop_name || !prop_name[0]) return 0ull;
    uint64_t h = fnv1a_str(prop_name);
    uint32_t slot = (uint32_t)((ustruct ^ h) * 0x9e3779b97f4a7c15ull) & (REFLECT_CACHE_CAP - 1);
    ReflectCacheEntry *ce = &g_prop_cache[slot];
    if (ce->valid && ce->ustruct == ustruct && ce->name_hash == h && strcmp(ce->name, prop_name) == 0) {
        return ce->result;
    }
    uint64_t found = 0ull;
    uint64_t cur = ustruct;
    char name[128];
    for (int depth = 0; depth < 32 && ue5_ptr_ok(cur); depth++) {
        uint64_t prop = *(const uint64_t *)(uintptr_t)(cur + USTR_CHILDPROPS_OFF);
        for (int n = 0; n < 512 && ue5_ptr_ok(prop); n++) {
            if (ue5_field_name(prop, name, sizeof(name)) && strcmp(name, prop_name) == 0) {
                found = prop;
                break;
            }
            prop = *(const uint64_t *)(uintptr_t)(prop + FFIELD_NEXT_OFF);
        }
        if (found) break;
        cur = *(const uint64_t *)(uintptr_t)(cur + USTR_SUPER_OFF);
    }
    if (strlen(prop_name) < sizeof(ce->name)) {
        ce->ustruct = ustruct;
        ce->name_hash = h;
        snprintf(ce->name, sizeof(ce->name), "%s", prop_name);
        ce->result = found;
        ce->valid = 1;
    }
    return found;
}

static uint64_t ue5_find_function(uint64_t uclass, const char *func_name) {
    if (!ue5_ptr_ok(uclass) || !func_name || !func_name[0]) return 0ull;
    uint64_t h = fnv1a_str(func_name);
    uint32_t slot = (uint32_t)((uclass ^ h) * 0xbf58476d1ce4e5b9ull) & (REFLECT_CACHE_CAP - 1);
    ReflectCacheEntry *ce = &g_func_cache[slot];
    if (ce->valid && ce->ustruct == uclass && ce->name_hash == h && strcmp(ce->name, func_name) == 0) {
        return ce->result;
    }
    uint64_t found = 0ull;
    uint64_t cur = uclass;
    char name[128];
    for (int depth = 0; depth < 32 && ue5_ptr_ok(cur); depth++) {
        uint64_t child = *(const uint64_t *)(uintptr_t)(cur + USTR_CHILDREN_OFF);
        for (int n = 0; n < 512 && ue5_ptr_ok(child); n++) {
            if (ue5_obj_name(child, name, sizeof(name)) && strcmp(name, func_name) == 0) {
                found = child;
                break;
            }
            child = *(const uint64_t *)(uintptr_t)(child + UFIELD_NEXT_OFF);
        }
        if (found) break;
        /* Also search implemented UInterfaces (UClass::Interfaces TArray<FImplementedInterface>, stride 0x10). */
        uint64_t ifaces_data = *(const uint64_t *)(uintptr_t)(cur + UCLASS_INTERFACES_OFF);
        int32_t ifaces_num = *(const int32_t *)(uintptr_t)(cur + UCLASS_INTERFACES_OFF + 8ull);
        if (ue5_ptr_ok(ifaces_data) && ifaces_num > 0 && ifaces_num <= 64) {
            for (int32_t k = 0; k < ifaces_num && !found; k++) {
                uint64_t icls = *(const uint64_t *)(uintptr_t)(ifaces_data + (uint64_t)k * 0x10ull);
                for (int idepth = 0; idepth < 8 && ue5_ptr_ok(icls) && !found; idepth++) {
                    uint64_t ichild = *(const uint64_t *)(uintptr_t)(icls + USTR_CHILDREN_OFF);
                    for (int n = 0; n < 256 && ue5_ptr_ok(ichild); n++) {
                        if (ue5_obj_name(ichild, name, sizeof(name)) && strcmp(name, func_name) == 0) {
                            found = ichild;
                            break;
                        }
                        ichild = *(const uint64_t *)(uintptr_t)(ichild + UFIELD_NEXT_OFF);
                    }
                    icls = *(const uint64_t *)(uintptr_t)(icls + USTR_SUPER_OFF);
                }
            }
            if (found) break;
        }
        cur = *(const uint64_t *)(uintptr_t)(cur + USTR_SUPER_OFF);
    }
    if (strlen(func_name) < sizeof(ce->name)) {
        ce->ustruct = uclass;
        ce->name_hash = h;
        snprintf(ce->name, sizeof(ce->name), "%s", func_name);
        ce->result = found;
        ce->valid = 1;
    }
    return found;
}

static void ue5_run_probe(void) {
    uint8_t guard = *(const uint8_t *)(uintptr_t)UE5_FNAMEPOOL_GUARD;
    uint64_t objects = *(const uint64_t *)(uintptr_t)(UE5_GUOBJECTARRAY + 0x10ull);
    int32_t max_elems = *(const int32_t *)(uintptr_t)(UE5_GUOBJECTARRAY + 0x20ull);
    int32_t num_elems = *(const int32_t *)(uintptr_t)(UE5_GUOBJECTARRAY + 0x24ull);

    LOG("[ue5-probe] GUObjectArray=0x%llx Objects=0x%llx Num=%d Max=%d FNamePool=0x%llx guard=%u\n",
        (unsigned long long)UE5_GUOBJECTARRAY, (unsigned long long)objects,
        num_elems, max_elems, (unsigned long long)UE5_FNAMEPOOL, (unsigned)guard);
    if (!guard || !ue5_ptr_ok(objects) || num_elems < 1000) return;

    char name0[128] = {0};
    ue5_decode_fname(0, name0, sizeof(name0));
    LOG("[ue5-probe] FName[0]='%s' (expected 'None')\n", name0);

    int dumped = 0, valid_objs = 0;
    int found_krl = 0, found_def_krl = 0, found_import = 0, found_sysmenu = 0;
    char obj_name[128], cls_name[128];
    int32_t limit = (num_elems > 500000) ? 500000 : num_elems;
    for (int32_t i = 0; i < limit; i++) {
        uint64_t chunk = *(const uint64_t *)(uintptr_t)(objects + (uint64_t)((uint32_t)i >> 16) * 8ull);
        if (!ue5_ptr_ok(chunk)) continue;
        uint64_t obj = *(const uint64_t *)(uintptr_t)(chunk + (uint64_t)((uint32_t)i & 0xffffu) * 0x18ull);
        if (!ue5_ptr_ok(obj)) continue;
        valid_objs++;
        if (!ue5_obj_name(obj, obj_name, sizeof(obj_name))) continue;
        ue5_obj_class_name(obj, cls_name, sizeof(cls_name));
        if (dumped < 20) {
            LOG("[ue5-probe] [%d] obj=0x%llx class='%s' name='%s'\n",
                i, (unsigned long long)obj, cls_name[0] ? cls_name : "?", obj_name);
            dumped++;
        }
        if (!found_krl && strcmp(obj_name, "KismetRenderingLibrary") == 0) {
            found_krl = 1;
            LOG("[ue5-probe] FOUND KismetRenderingLibrary: [%d] obj=0x%llx class='%s'\n",
                i, (unsigned long long)obj, cls_name);
        }
        if (!found_def_krl && strcmp(obj_name, "Default__KismetRenderingLibrary") == 0) {
            found_def_krl = 1;
            LOG("[ue5-probe] FOUND Default__KismetRenderingLibrary: [%d] obj=0x%llx class='%s'\n",
                i, (unsigned long long)obj, cls_name);
        }
        if (!found_import && strcmp(obj_name, "ImportFileAsTexture2D") == 0) {
            found_import = 1;
            LOG("[ue5-probe] FOUND ImportFileAsTexture2D: [%d] obj=0x%llx class='%s'\n",
                i, (unsigned long long)obj, cls_name);
        }
        if (!found_sysmenu && strstr(obj_name, "WBP_SystemMenuLayout") != NULL) {
            found_sysmenu = 1;
            LOG("[ue5-probe] FOUND WBP_SystemMenuLayout: [%d] obj=0x%llx class='%s' name='%s'\n",
                i, (unsigned long long)obj, cls_name, obj_name);
        }
    }
    LOG("[ue5-probe] DONE: valid_objs=%d krl=%d def_krl=%d import=%d sysmenu=%d\n",
        valid_objs, found_krl, found_def_krl, found_import, found_sysmenu);
}

#ifdef ECHO_HAVE_LUAJIT

#define MAX_PE_HOOKS 64
#define MAX_NEW_HOOKS 32
#define MAX_GT_TASKS 2048
#define MAX_KEY_BINDS 32

typedef struct {
    int vk;
    int mods; /* 1=SHIFT, 2=CONTROL, 4=ALT */
    int lua_ref;
    volatile int pending;
    int active;
} KeyBindEntry;

typedef struct {
    char target_func[128];
    char target_class[128];
    uint64_t func_obj;
    uint64_t native_pc;
    int lua_ref;
    int active;
} PeHook;

typedef struct {
    char target_class[128];
    int lua_ref;
    int active;
} NewObjHook;

typedef struct {
    uint64_t due_ns;
    uint64_t interval_ns; /* > 0 for LoopInGameThreadWithDelay / LoopAsync */
    int lua_ref;
    int active;
} GtTask;

typedef struct {
    uint64_t obj;
    int32_t internal_index;
} UObjUD;

typedef struct {
    uint64_t obj;
    uint64_t func;
    int32_t obj_index;
} UFuncUD;

static pthread_mutex_t g_lua_mu = PTHREAD_MUTEX_INITIALIZER;
static lua_State *g_L = NULL;
static PeHook g_hooks[MAX_PE_HOOKS];
static int g_hook_count = 0;
static NewObjHook g_new_hooks[MAX_NEW_HOOKS];
static int g_new_hook_count = 0;
static GtTask g_gt_tasks[MAX_GT_TASKS];
static KeyBindEntry g_key_binds[MAX_KEY_BINDS];
static volatile int g_key_bind_count = 0;
static int g_pe_trace = 0;
static int g_pe_trace_count = 0;
static _Thread_local Cpu *g_cur_cpu = NULL;
static _Thread_local int g_in_lua = 0;
static volatile int g_game_tid_set = 0;
static pthread_t g_game_tid;

#define UE4SS_RING_SIZE 24
typedef struct {
    char msg[192];
} Ue4ssRingEntry;
static Ue4ssRingEntry g_ue4ss_ring[UE4SS_RING_SIZE];
static volatile uint32_t g_ue4ss_ring_idx = 0;

static Ue4ssRingEntry g_ue4ss_pe_ring[16];
static volatile uint32_t g_ue4ss_pe_ring_idx = 0;

static void ue4ss_ring_log(const char *msg) {
    uint32_t i = __atomic_fetch_add(&g_ue4ss_ring_idx, 1u, __ATOMIC_RELAXED) % UE4SS_RING_SIZE;
    snprintf(g_ue4ss_ring[i].msg, sizeof(g_ue4ss_ring[i].msg), "%s", msg ? msg : "");
}

static void ue4ss_pe_ring_log(const char *msg) {
    uint32_t i = __atomic_fetch_add(&g_ue4ss_pe_ring_idx, 1u, __ATOMIC_RELAXED) & 15u;
    snprintf(g_ue4ss_pe_ring[i].msg, sizeof(g_ue4ss_pe_ring[i].msg), "%s", msg ? msg : "");
}

void ue4ss_dump_ring(void) {
    uint32_t total = g_ue4ss_ring_idx;
    if (total > 0) {
        uint32_t count = (total < UE4SS_RING_SIZE) ? total : UE4SS_RING_SIZE;
        uint32_t start = total - count;
        fprintf(stderr, "=== Last %u UE4SS calls ===\n", count);
        for (uint32_t k = 0; k < count; k++) {
            uint32_t slot = (start + k) % UE4SS_RING_SIZE;
            fprintf(stderr, "  [%u] %s\n", start + k, g_ue4ss_ring[slot].msg);
        }
        fprintf(stderr, "===========================\n");
    }
    uint32_t pe_total = g_ue4ss_pe_ring_idx;
    if (pe_total > 0) {
        uint32_t count = (pe_total < 16u) ? pe_total : 16u;
        uint32_t start = pe_total - count;
        fprintf(stderr, "=== Last %u ProcessEvents ===\n", count);
        for (uint32_t k = 0; k < count; k++) {
            uint32_t slot = (start + k) & 15u;
            fprintf(stderr, "  [%u] %s\n", start + k, g_ue4ss_pe_ring[slot].msg);
        }
        fprintf(stderr, "=============================\n");
    }
}

static void push_uobj(lua_State *L, uint64_t obj) {
    UObjUD *ud = (UObjUD *)lua_newuserdata(L, sizeof(UObjUD));
    ud->obj = obj;
    ud->internal_index = ue5_ptr_ok(obj) ? *(const int32_t *)(uintptr_t)(obj + 0x0cull) : -1;
    luaL_getmetatable(L, "UE4SS_UObject");
    lua_setmetatable(L, -2);
}

static uint64_t check_uobj(lua_State *L, int idx) {
    UObjUD *ud = (UObjUD *)luaL_checkudata(L, idx, "UE4SS_UObject");
    return ud ? ud->obj : 0ull;
}

static void extract_short_class(const char *path, char *out, size_t cap) {
    const char *dot = strrchr(path, '.');
    const char *slash = strrchr(path, '/');
    const char *start = path;
    if (dot && (!slash || dot > slash)) start = dot + 1;
    else if (slash) start = slash + 1;
    snprintf(out, cap, "%s", start);
}

/* Call a guest function synchronously on the live game thread Cpu context. */
static void call_guest_fn4(uint64_t fn_va, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t *out_ret) {
    if (!g_cur_cpu) return;
    Cpu saved = *g_cur_cpu;
    Cpu *c = g_cur_cpu;
    c->x[0] = a0;
    c->x[1] = a1;
    c->x[2] = a2;
    c->x[3] = a3;
    c->pc = fn_va;
    rt_dispatch(c);
    if (out_ret) *out_ret = c->x[0];
    *c = saved;
}

static void call_guest_fn(uint64_t fn_va, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t *out_ret) {
    call_guest_fn4(fn_va, a0, a1, a2, 0, out_ret);
}

static void push_fname_obj(lua_State *L, const char *s);

static int l_fname_tostring(lua_State *L) {
    lua_getfield(L, 1, "_str");
    return 1;
}

static void push_fname_obj(lua_State *L, const char *s) {
    lua_newtable(L);
    lua_pushstring(L, s ? s : "None");
    lua_setfield(L, -2, "_str");
    lua_pushcfunction(L, l_fname_tostring);
    lua_setfield(L, -2, "ToString");
    luaL_getmetatable(L, "UE4SS_FName");
    lua_setmetatable(L, -2);
}

static void utf16_to_utf8(const uint16_t *ws, int len, char *out, size_t out_cap) {
    size_t pos = 0;
    for (int i = 0; i < len && ws[i] && pos + 4 < out_cap; i++) {
        uint32_t cp = ws[i];
        if (cp < 0x80u) {
            out[pos++] = (char)cp;
        } else if (cp < 0x800u) {
            out[pos++] = (char)(0xC0u | (cp >> 6));
            out[pos++] = (char)(0x80u | (cp & 0x3Fu));
        } else {
            out[pos++] = (char)(0xE0u | (cp >> 12));
            out[pos++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            out[pos++] = (char)(0x80u | (cp & 0x3Fu));
        }
    }
    out[pos] = '\0';
}

static int ue5_decode_fstring(uint64_t addr, char *out, size_t out_cap) {
    out[0] = '\0';
    if (!ue5_data_ptr_ok(addr)) return 0;
    uint64_t data = *(const uint64_t *)(uintptr_t)addr;
    int32_t len = *(const int32_t *)(uintptr_t)(addr + 8ull);
    int32_t max = *(const int32_t *)(uintptr_t)(addr + 12ull);
    if (!ue5_data_ptr_ok(data) || len <= 0 || len > 4096 || max < len || max > 8192) return 0;
    const uint16_t *ws = (const uint16_t *)(uintptr_t)data;
    utf16_to_utf8(ws, len, out, out_cap);
    return out[0] != '\0';
}

static void push_fstring(lua_State *L, uint64_t addr) {
    char buf[4096];
    ue5_decode_fstring(addr, buf, sizeof(buf));
    lua_pushstring(L, buf);
}

static int ue5_find_obj_by_short_name(const char *short_name, uint64_t *out_obj) {
    uint64_t objects = *(const uint64_t *)(uintptr_t)(UE5_GUOBJECTARRAY + 0x10ull);
    int32_t num_elems = *(const int32_t *)(uintptr_t)(UE5_GUOBJECTARRAY + 0x24ull);
    if (!ue5_ptr_ok(objects) || num_elems <= 0) return 0;
    if (num_elems > 500000) num_elems = 500000;
    char name[128];
    for (int32_t i = 0; i < num_elems; i++) {
        uint64_t chunk = *(const uint64_t *)(uintptr_t)(objects + (uint64_t)((uint32_t)i >> 16) * 8ull);
        if (!ue5_ptr_ok(chunk)) continue;
        uint64_t obj = *(const uint64_t *)(uintptr_t)(chunk + (uint64_t)((uint32_t)i & 0xffffu) * 0x18ull);
        if (!ue5_ptr_ok(obj)) continue;
        if (ue5_obj_name(obj, name, sizeof(name)) && strcmp(name, short_name) == 0) {
            if (out_obj) *out_obj = obj;
            return 1;
        }
    }
    return 0;
}

static void push_ftext(lua_State *L, uint64_t addr) {
    char buf[1024];
    buf[0] = '\0';
    if (ue5_data_ptr_ok(addr)) {
        uint64_t text_data = *(const uint64_t *)(uintptr_t)addr;
        if (ue5_ptr_ok(text_data)) {
            /* Revalidate cached UKismetTextLibrary::Conv_TextToString before calling. */
            static uint64_t s_ktl_cdo = 0;
            static uint64_t s_conv_fn = 0;
            char fn_chk[64] = {0};
            if (!ue5_ptr_ok(s_ktl_cdo) || !ue5_ptr_ok(s_conv_fn) ||
                !ue5_obj_name(s_conv_fn, fn_chk, sizeof(fn_chk)) ||
                strcmp(fn_chk, "Conv_TextToString") != 0) {
                s_ktl_cdo = 0;
                s_conv_fn = 0;
                ue5_find_obj_by_short_name("Default__KismetTextLibrary", &s_ktl_cdo);
                if (ue5_ptr_ok(s_ktl_cdo)) {
                    uint64_t cls = *(const uint64_t *)(uintptr_t)(s_ktl_cdo + UOBJ_CLASS_OFF);
                    s_conv_fn = ue5_find_function(cls, "Conv_TextToString");
                }
            }
            if (ue5_ptr_ok(s_ktl_cdo) && ue5_ptr_ok(s_conv_fn) && g_cur_cpu) {
                uint16_t parms_size = *(const uint16_t *)(uintptr_t)(s_conv_fn + UFUNC_PARMSSIZE_OFF);
                uint16_t ret_off = *(const uint16_t *)(uintptr_t)(s_conv_fn + UFUNC_RETOFF_OFF);
                if (parms_size >= 0x20 && ret_off >= 0x10 && ret_off < parms_size) {
                    uint8_t parms[0x80];
                    memset(parms, 0, sizeof(parms));
                    if (parms_size <= sizeof(parms)) {
                        /* FText is 16 bytes (0x10): copying 0x18 would overwrite ReturnValue.Data at +0x10. */
                        memcpy(parms, (const void *)(uintptr_t)addr, 0x10);
                        int prev_in = g_in_lua;
                        g_in_lua = 1;
                        call_guest_fn(UE5_PROCESSEVENT, s_ktl_cdo, s_conv_fn, (uint64_t)(uintptr_t)parms, NULL);
                        g_in_lua = prev_in;
                        ue5_decode_fstring((uint64_t)(uintptr_t)(parms + ret_off), buf, sizeof(buf));
                    }
                }
            }
            /* Fallback: inspect FTextData FString slots (+0x28 / +0x20 / +0x30). */
            if (!buf[0]) ue5_decode_fstring(text_data + 0x28ull, buf, sizeof(buf));
            if (!buf[0]) ue5_decode_fstring(text_data + 0x20ull, buf, sizeof(buf));
            if (!buf[0]) ue5_decode_fstring(text_data + 0x30ull, buf, sizeof(buf));
        }
    }
    push_fname_obj(L, buf);
}

static void push_soft_obj(lua_State *L, uint64_t addr) {
    /* FSoftObjectPtr / FSoftClassPtr (0x28 bytes):
     *   +0x00 FWeakObjectPtr (8)
     *   +0x08 FTopLevelAssetPath { FName PackageName; FName AssetName; } (16)
     *   +0x18 FString SubPathString (16) */
    uint8_t *ud = (uint8_t *)lua_newuserdata(L, 0x28);
    memset(ud, 0, 0x28);
    if (ue5_data_ptr_ok(addr)) {
        memcpy(ud, (const void *)(uintptr_t)addr, 0x18);
        uint64_t sptr = *(const uint64_t *)(uintptr_t)(addr + 0x18ull);
        int32_t snum = *(const int32_t *)(uintptr_t)(addr + 0x20ull);
        if (ue5_data_ptr_ok(sptr) && snum > 0 && snum < 4096 && g_cur_cpu) {
            size_t bytes = (size_t)snum * sizeof(uint16_t);
            uint64_t gptr = 0;
            int prev_in = g_in_lua;
            g_in_lua = 1;
            call_guest_fn(UE5_FMEMORY_MALLOC, (uint64_t)bytes, 16ull, 0, &gptr);
            g_in_lua = prev_in;
            if (ue5_data_ptr_ok(gptr)) {
                memcpy((void *)(uintptr_t)gptr, (const void *)(uintptr_t)sptr, bytes);
                memcpy(ud + 0x18, &gptr, 8);
                memcpy(ud + 0x20, &snum, 4);
                memcpy(ud + 0x24, &snum, 4);
            }
        }
    }
    luaL_getmetatable(L, "UE4SS_SoftObj");
    lua_setmetatable(L, -2);
}

static void push_prop_value(lua_State *L, uint64_t prop, uint64_t addr) {
    char pcls[128] = {0};
    ue5_field_class_name(prop, pcls, sizeof(pcls));
    if (strcmp(pcls, "BoolProperty") == 0) {
        uint8_t byte_off = *(const uint8_t *)(uintptr_t)(prop + FBOOL_BYTEOFFSET_OFF);
        uint8_t mask = *(const uint8_t *)(uintptr_t)(prop + FBOOL_FIELDMASK_OFF);
        if (mask == 0) mask = 1u;
        uint8_t v = *(const uint8_t *)(uintptr_t)(addr + byte_off);
        lua_pushboolean(L, (v & mask) != 0);
    } else if (strcmp(pcls, "ByteProperty") == 0 || strcmp(pcls, "EnumProperty") == 0) {
        lua_pushinteger(L, *(const uint8_t *)(uintptr_t)addr);
    } else if (strcmp(pcls, "IntProperty") == 0) {
        lua_pushinteger(L, *(const int32_t *)(uintptr_t)addr);
    } else if (strcmp(pcls, "UInt32Property") == 0) {
        lua_pushnumber(L, (lua_Number)(*(const uint32_t *)(uintptr_t)addr));
    } else if (strcmp(pcls, "Int64Property") == 0) {
        lua_pushnumber(L, (lua_Number)(*(const int64_t *)(uintptr_t)addr));
    } else if (strcmp(pcls, "FloatProperty") == 0) {
        float f = 0.0f;
        memcpy(&f, (const void *)(uintptr_t)addr, sizeof(f));
        lua_pushnumber(L, (lua_Number)f);
    } else if (strcmp(pcls, "DoubleProperty") == 0) {
        double d = 0.0;
        memcpy(&d, (const void *)(uintptr_t)addr, sizeof(d));
        lua_pushnumber(L, (lua_Number)d);
    } else if (strcmp(pcls, "NameProperty") == 0) {
        char buf[128] = {0};
        ue5_decode_fname_at(addr, buf, sizeof(buf));
        push_fname_obj(L, buf);
    } else if (strcmp(pcls, "StrProperty") == 0) {
        push_fstring(L, addr);
    } else if (strcmp(pcls, "TextProperty") == 0) {
        push_ftext(L, addr);
    } else if (strcmp(pcls, "ObjectProperty") == 0 || strcmp(pcls, "ClassProperty") == 0 ||
               strcmp(pcls, "WeakObjectProperty") == 0) {
        push_uobj(L, *(const uint64_t *)(uintptr_t)addr);
    } else if (strcmp(pcls, "SoftObjectProperty") == 0 || strcmp(pcls, "SoftClassProperty") == 0) {
        push_soft_obj(L, addr);
    } else if (strcmp(pcls, "ArrayProperty") == 0) {
        uint64_t inner = ue5_array_inner(prop);
        if (inner) {
            uint64_t *ud = (uint64_t *)lua_newuserdata(L, sizeof(uint64_t) * 2);
            ud[0] = addr;  /* TArray* { Data, Num, Max } */
            ud[1] = inner; /* FProperty* Inner */
            luaL_getmetatable(L, "UE4SS_Array");
            lua_setmetatable(L, -2);
        } else {
            lua_pushnil(L);
        }
    } else if (strcmp(pcls, "MapProperty") == 0) {
        uint64_t key_prop = *(const uint64_t *)(uintptr_t)(prop + 0x70ull);
        uint64_t val_prop = *(const uint64_t *)(uintptr_t)(prop + 0x78ull);
        if (ue5_ptr_ok(key_prop) && ue5_ptr_ok(val_prop)) {
            uint64_t *ud = (uint64_t *)lua_newuserdata(L, sizeof(uint64_t) * 4);
            ud[0] = addr;     /* FScriptMap* */
            ud[1] = key_prop; /* FProperty* KeyProp */
            ud[2] = val_prop; /* FProperty* ValueProp */
            ud[3] = prop;     /* FMapProperty* (for MapLayout) */
            luaL_getmetatable(L, "UE4SS_Map");
            lua_setmetatable(L, -2);
        } else {
            lua_pushnil(L);
        }
    } else if (strcmp(pcls, "StructProperty") == 0) {
        /* Wrap UStruct pointer for nested field reads like w.Brush.ResourceObject / w.ColorAndOpacity.R */
        uint64_t inner_struct = *(const uint64_t *)(uintptr_t)(prop + 0x70ull);
        if (ue5_ptr_ok(inner_struct)) {
            uint64_t *ud = (uint64_t *)lua_newuserdata(L, sizeof(uint64_t) * 2);
            ud[0] = addr;
            ud[1] = inner_struct;
            luaL_getmetatable(L, "UE4SS_Struct");
            lua_setmetatable(L, -2);
        } else {
            lua_pushnil(L);
        }
    } else {
        lua_pushnil(L);
    }
}

static size_t utf8_to_utf16(const char *s, size_t slen, uint16_t *out, size_t out_cap) {
    size_t i = 0, n = 0;
    while (i < slen && n + 1 < out_cap) {
        unsigned char c = (unsigned char)s[i];
        uint32_t cp;
        if (c < 0x80u) {
            cp = c;
            i += 1;
        } else if ((c & 0xE0u) == 0xC0u && i + 1 < slen) {
            cp = ((uint32_t)(c & 0x1Fu) << 6) | (uint32_t)((unsigned char)s[i + 1] & 0x3Fu);
            i += 2;
        } else if ((c & 0xF0u) == 0xE0u && i + 2 < slen) {
            cp = ((uint32_t)(c & 0x0Fu) << 12) |
                 ((uint32_t)((unsigned char)s[i + 1] & 0x3Fu) << 6) |
                 (uint32_t)((unsigned char)s[i + 2] & 0x3Fu);
            i += 3;
        } else if ((c & 0xF8u) == 0xF0u && i + 3 < slen) {
            cp = ((uint32_t)(c & 0x07u) << 18) |
                 ((uint32_t)((unsigned char)s[i + 1] & 0x3Fu) << 12) |
                 ((uint32_t)((unsigned char)s[i + 2] & 0x3Fu) << 6) |
                 (uint32_t)((unsigned char)s[i + 3] & 0x3Fu);
            i += 4;
        } else {
            cp = c;
            i += 1;
        }
        if (cp <= 0xFFFFu) {
            out[n++] = (uint16_t)cp;
        } else if (n + 2 < out_cap) {
            cp -= 0x10000u;
            out[n++] = (uint16_t)(0xD800u + (cp >> 10));
            out[n++] = (uint16_t)(0xDC00u + (cp & 0x3FFu));
        }
    }
    if (n < out_cap) out[n] = 0;
    return n;
}

static int ue5_make_fname_from_str(const char *s, uint8_t out_fname[8]) {
    memset(out_fname, 0, 8);
    if (!s || !s[0] || strcmp(s, "None") == 0) return 1;
    if (!g_cur_cpu) return 0;
    static uint64_t s_ksl_cdo = 0;
    static uint64_t s_conv_fn = 0;
    char fn_chk[64] = {0};
    if (!ue5_ptr_ok(s_ksl_cdo) || !ue5_ptr_ok(s_conv_fn) ||
        !ue5_obj_name(s_conv_fn, fn_chk, sizeof(fn_chk)) ||
        strcmp(fn_chk, "Conv_StringToName") != 0) {
        s_ksl_cdo = 0;
        s_conv_fn = 0;
        ue5_find_obj_by_short_name("Default__KismetStringLibrary", &s_ksl_cdo);
        if (ue5_ptr_ok(s_ksl_cdo)) {
            uint64_t cls = *(const uint64_t *)(uintptr_t)(s_ksl_cdo + UOBJ_CLASS_OFF);
            s_conv_fn = ue5_find_function(cls, "Conv_StringToName");
        }
    }
    if (!ue5_ptr_ok(s_ksl_cdo) || !ue5_ptr_ok(s_conv_fn)) return 0;
    uint16_t parms_size = *(const uint16_t *)(uintptr_t)(s_conv_fn + UFUNC_PARMSSIZE_OFF);
    uint16_t ret_off = *(const uint16_t *)(uintptr_t)(s_conv_fn + UFUNC_RETOFF_OFF);
    if (parms_size < 0x18 || ret_off == 0xffffu || ret_off + 8 > parms_size || parms_size > 0x80) return 0;

    size_t slen = strlen(s);
    uint16_t *wbuf = (uint16_t *)calloc(slen + 1, sizeof(uint16_t));
    if (!wbuf) return 0;
    size_t wlen = utf8_to_utf16(s, slen, wbuf, slen + 1);

    uint8_t parms[0x80];
    memset(parms, 0, sizeof(parms));
    uint64_t wptr = (uint64_t)(uintptr_t)wbuf;
    int32_t cnt = (int32_t)(wlen + 1);
    memcpy(parms + 0x00, &wptr, 8);
    memcpy(parms + 0x08, &cnt, 4);
    memcpy(parms + 0x0c, &cnt, 4);

    int prev_in = g_in_lua;
    g_in_lua = 1;
    call_guest_fn(UE5_PROCESSEVENT, s_ksl_cdo, s_conv_fn, (uint64_t)(uintptr_t)parms, NULL);
    g_in_lua = prev_in;
    free(wbuf);

    memcpy(out_fname, parms + ret_off, 8);
    return 1;
}

static int ue5_make_ftext_from_str(const char *s, uint8_t out_ftext[0x18]) {
    memset(out_ftext, 0, 0x18);
    if (!g_cur_cpu) return 0;
    static uint64_t s_ktl_cdo = 0;
    static uint64_t s_conv_fn = 0;
    char fn_chk[64] = {0};
    if (!ue5_ptr_ok(s_ktl_cdo) || !ue5_ptr_ok(s_conv_fn) ||
        !ue5_obj_name(s_conv_fn, fn_chk, sizeof(fn_chk)) ||
        strcmp(fn_chk, "Conv_StringToText") != 0) {
        s_ktl_cdo = 0;
        s_conv_fn = 0;
        ue5_find_obj_by_short_name("Default__KismetTextLibrary", &s_ktl_cdo);
        if (ue5_ptr_ok(s_ktl_cdo)) {
            uint64_t cls = *(const uint64_t *)(uintptr_t)(s_ktl_cdo + UOBJ_CLASS_OFF);
            s_conv_fn = ue5_find_function(cls, "Conv_StringToText");
        }
    }
    if (!ue5_ptr_ok(s_ktl_cdo) || !ue5_ptr_ok(s_conv_fn)) {
        LOG("[ue4ss-dbg] Conv_StringToText missing: cdo=0x%llx fn=0x%llx\n",
            (unsigned long long)s_ktl_cdo, (unsigned long long)s_conv_fn);
        return 0;
    }
    uint16_t parms_size = *(const uint16_t *)(uintptr_t)(s_conv_fn + UFUNC_PARMSSIZE_OFF);
    uint16_t ret_off = *(const uint16_t *)(uintptr_t)(s_conv_fn + UFUNC_RETOFF_OFF);
    if (parms_size < 0x20 || ret_off == 0xffffu || ret_off + 0x10 > parms_size || parms_size > 0x80) {
        LOG("[ue4ss-dbg] Conv_StringToText bad layout: parms=%u ret=%u\n",
            (unsigned)parms_size, (unsigned)ret_off);
        return 0;
    }

    const char *str = s ? s : "";
    size_t slen = strlen(str);
    uint16_t *wbuf = (uint16_t *)calloc(slen + 1, sizeof(uint16_t));
    if (!wbuf) return 0;
    size_t wlen = utf8_to_utf16(str, slen, wbuf, slen + 1);

    uint8_t parms[0x80];
    memset(parms, 0, sizeof(parms));
    uint64_t wptr = (uint64_t)(uintptr_t)wbuf;
    int32_t cnt = (int32_t)(wlen + 1);
    memcpy(parms + 0x00, &wptr, 8);
    memcpy(parms + 0x08, &cnt, 4);
    memcpy(parms + 0x0c, &cnt, 4);

    int prev_in = g_in_lua;
    g_in_lua = 1;
    call_guest_fn(UE5_PROCESSEVENT, s_ktl_cdo, s_conv_fn, (uint64_t)(uintptr_t)parms, NULL);
    g_in_lua = prev_in;
    free(wbuf);

    size_t copy_sz = (parms_size - ret_off < 0x18) ? (parms_size - ret_off) : 0x18;
    memcpy(out_ftext, parms + ret_off, copy_sz);
    uint64_t td = 0;
    memcpy(&td, out_ftext, 8);
    return ue5_ptr_ok(td);
}

static void write_prop_value(lua_State *L, int val_idx, uint64_t prop, uint64_t addr,
                             uint16_t **tmp_wstr_out) {
    char pcls[128] = {0};
    ue5_field_class_name(prop, pcls, sizeof(pcls));
    if (strcmp(pcls, "BoolProperty") == 0) {
        uint8_t byte_off = *(const uint8_t *)(uintptr_t)(prop + FBOOL_BYTEOFFSET_OFF);
        uint8_t mask = *(const uint8_t *)(uintptr_t)(prop + FBOOL_FIELDMASK_OFF);
        if (mask == 0) mask = 1u;
        uint8_t *p = (uint8_t *)(uintptr_t)(addr + byte_off);
        if (lua_toboolean(L, val_idx)) *p |= mask;
        else *p &= (uint8_t)(~mask);
    } else if (strcmp(pcls, "ByteProperty") == 0 || strcmp(pcls, "EnumProperty") == 0) {
        *(uint8_t *)(uintptr_t)addr = (uint8_t)lua_tointeger(L, val_idx);
    } else if (strcmp(pcls, "IntProperty") == 0) {
        *(int32_t *)(uintptr_t)addr = (int32_t)lua_tointeger(L, val_idx);
    } else if (strcmp(pcls, "UInt32Property") == 0) {
        *(uint32_t *)(uintptr_t)addr = (uint32_t)lua_tonumber(L, val_idx);
    } else if (strcmp(pcls, "FloatProperty") == 0) {
        float f = (float)lua_tonumber(L, val_idx);
        memcpy((void *)(uintptr_t)addr, &f, sizeof(f));
    } else if (strcmp(pcls, "DoubleProperty") == 0) {
        double d = (double)lua_tonumber(L, val_idx);
        memcpy((void *)(uintptr_t)addr, &d, sizeof(d));
    } else if (strcmp(pcls, "ObjectProperty") == 0 || strcmp(pcls, "ClassProperty") == 0) {
        if (lua_isuserdata(L, val_idx)) {
            UObjUD *ud = (UObjUD *)luaL_testudata(L, val_idx, "UE4SS_UObject");
            *(uint64_t *)(uintptr_t)addr = ud ? ud->obj : 0ull;
        } else {
            *(uint64_t *)(uintptr_t)addr = 0ull;
        }
    } else if (strcmp(pcls, "SoftObjectProperty") == 0 || strcmp(pcls, "SoftClassProperty") == 0) {
        uint8_t *ud = (uint8_t *)luaL_testudata(L, val_idx, "UE4SS_SoftObj");
        if (ud) {
            memcpy((void *)(uintptr_t)addr, ud, 0x18);
            memset((void *)(uintptr_t)(addr + 0x18ull), 0, 0x10);
            uint64_t sptr = 0; int32_t snum = 0;
            memcpy(&sptr, ud + 0x18, 8);
            memcpy(&snum, ud + 0x20, 4);
            if (ue5_data_ptr_ok(sptr) && snum > 0 && snum < 4096 && g_cur_cpu) {
                size_t bytes = (size_t)snum * sizeof(uint16_t);
                uint64_t gptr = 0;
                int prev_in = g_in_lua;
                g_in_lua = 1;
                call_guest_fn(UE5_FMEMORY_MALLOC, (uint64_t)bytes, 16ull, 0, &gptr);
                g_in_lua = prev_in;
                if (ue5_data_ptr_ok(gptr)) {
                    memcpy((void *)(uintptr_t)gptr, (const void *)(uintptr_t)sptr, bytes);
                    *(uint64_t *)(uintptr_t)(addr + 0x18ull) = gptr;
                    *(int32_t *)(uintptr_t)(addr + 0x20ull) = snum;
                    *(int32_t *)(uintptr_t)(addr + 0x24ull) = snum;
                }
            }
        }
        return;
    } else if (strcmp(pcls, "ArrayProperty") == 0 && lua_istable(L, val_idx)) {
        /* Marshal a Lua array table into a temporary UE5 TArray (for UFunction parms only). */
        if (!tmp_wstr_out || !g_cur_cpu) return;
        uint64_t inner = ue5_array_inner(prop);
        if (!inner) return;
        int32_t esz = *(const int32_t *)(uintptr_t)(inner + FPROP_ELEMSIZE_OFF);
        int32_t count = (int32_t)lua_objlen(L, val_idx);
        if (esz <= 0 || esz > 4096 || count <= 0 || count > 4096) return;
        size_t bytes = (size_t)count * (size_t)esz;
        uint64_t gptr = 0;
        int prev_in = g_in_lua;
        g_in_lua = 1;
        call_guest_fn(UE5_FMEMORY_MALLOC, (uint64_t)bytes, 16ull, 0, &gptr);
        g_in_lua = prev_in;
        if (!ue5_data_ptr_ok(gptr)) return;
        memset((void *)(uintptr_t)gptr, 0, bytes);
        int abs_idx = (val_idx > 0) ? val_idx : (lua_gettop(L) + val_idx + 1);
        for (int32_t i = 0; i < count; i++) {
            lua_rawgeti(L, abs_idx, i + 1);
            write_prop_value(L, -1, inner, gptr + (uint64_t)i * (uint64_t)esz, tmp_wstr_out);
            lua_pop(L, 1);
        }
        *(uint64_t *)(uintptr_t)addr = gptr;
        *(int32_t *)(uintptr_t)(addr + 8ull) = count;
        *(int32_t *)(uintptr_t)(addr + 12ull) = count;
        return;
    } else if (strcmp(pcls, "InterfaceProperty") == 0) {
        /* FScriptInterface layout: { UObject* ObjectPointer; void* InterfacePointer; } */
        uint64_t obj = 0ull;
        if (lua_isuserdata(L, val_idx)) {
            UObjUD *ud = (UObjUD *)luaL_testudata(L, val_idx, "UE4SS_UObject");
            if (ud) obj = ud->obj;
        }
        *(uint64_t *)(uintptr_t)addr = obj;
        uint64_t iface_ptr = 0ull;
        if (ue5_ptr_ok(obj)) {
            uint64_t want_iface = *(const uint64_t *)(uintptr_t)(prop + 0x70ull);
            uint64_t cur = *(const uint64_t *)(uintptr_t)(obj + UOBJ_CLASS_OFF);
            for (int depth = 0; depth < 32 && ue5_ptr_ok(cur) && !iface_ptr; depth++) {
                uint64_t idata = *(const uint64_t *)(uintptr_t)(cur + UCLASS_INTERFACES_OFF);
                int32_t inum = *(const int32_t *)(uintptr_t)(cur + UCLASS_INTERFACES_OFF + 8ull);
                if (ue5_ptr_ok(idata) && inum > 0 && inum <= 64) {
                    for (int32_t k = 0; k < inum; k++) {
                        uint64_t ic = *(const uint64_t *)(uintptr_t)(idata + (uint64_t)k * 0x10ull);
                        if (ic == want_iface) {
                            int32_t poff = *(const int32_t *)(uintptr_t)(idata + (uint64_t)k * 0x10ull + 8ull);
                            uint8_t by_k2 = *(const uint8_t *)(uintptr_t)(idata + (uint64_t)k * 0x10ull + 12ull);
                            if (!by_k2 && poff >= 0) iface_ptr = obj + (uint64_t)poff;
                            break;
                        }
                    }
                }
                cur = *(const uint64_t *)(uintptr_t)(cur + USTR_SUPER_OFF);
            }
        }
        *(uint64_t *)(uintptr_t)(addr + 8ull) = iface_ptr;
    } else if (strcmp(pcls, "StrProperty") == 0 && lua_isstring(L, val_idx)) {
        /* Allocate temporary UFunction FString args with UE5's own FMemory::Malloc so
         * FMallocBinned2::Free never aborts if an exec* thunk frees a by-value FString. */
        if (!tmp_wstr_out || !g_cur_cpu) return;
        size_t slen = 0;
        const char *s = lua_tolstring(L, val_idx, &slen);
        size_t bytes = (slen + 1) * sizeof(uint16_t);
        uint64_t gptr = 0;
        int prev_in = g_in_lua;
        g_in_lua = 1;
        call_guest_fn(UE5_FMEMORY_MALLOC, (uint64_t)bytes, 16ull, 0, &gptr);
        g_in_lua = prev_in;
        if (ue5_data_ptr_ok(gptr)) {
            uint16_t *wbuf = (uint16_t *)(uintptr_t)gptr;
            size_t wlen = utf8_to_utf16(s, slen, wbuf, slen + 1);
            *(uint64_t *)(uintptr_t)addr = gptr;
            *(int32_t *)(uintptr_t)(addr + 8ull) = (int32_t)(wlen + 1);
            *(int32_t *)(uintptr_t)(addr + 12ull) = (int32_t)(wlen + 1);
            (void)tmp_wstr_out;
        }
    } else if (strcmp(pcls, "TextProperty") == 0) {
        /* ue5_make_ftext_from_str uses UE5's own Conv_StringToText, so writing directly
         * to live UObject/UStruct TextProperty fields is safe even when tmp_wstr_out is NULL. */
        const char *s = "";
        if (lua_isstring(L, val_idx)) {
            s = lua_tostring(L, val_idx);
        } else if (lua_istable(L, val_idx)) {
            lua_getfield(L, val_idx, "_str");
            if (lua_isstring(L, -1)) s = lua_tostring(L, -1);
            lua_pop(L, 1);
        }
        uint8_t ft[0x18];
        int ok = ue5_make_ftext_from_str(s, ft);
        if (!ok) {
            LOG("[ue4ss-dbg] ue5_make_ftext_from_str FAILED for '%s'!\n", s ? s : "(null)");
        } else {
            memcpy((void *)(uintptr_t)addr, ft, 0x10);
        }
    } else if (strcmp(pcls, "StructProperty") == 0 && lua_isuserdata(L, val_idx)) {
        uint64_t *ud = (uint64_t *)luaL_testudata(L, val_idx, "UE4SS_Struct");
        if (ud && ue5_data_ptr_ok(ud[0]) && ue5_ptr_ok(ud[1])) {
            uint64_t inner_struct = *(const uint64_t *)(uintptr_t)(prop + 0x70ull);
            if (!ue5_ptr_ok(inner_struct)) inner_struct = ud[1];
            if (g_cur_cpu && ue5_ptr_ok(inner_struct)) {
                /* Confirmed UScriptStruct::CopyScriptStruct @ 0x71002f5c20 */
                int prev_in = g_in_lua;
                g_in_lua = 1;
                call_guest_fn4(UE5_COPY_SCRIPT_STR, inner_struct, addr, ud[0], 1, NULL);
                g_in_lua = prev_in;
            } else {
                int32_t ssz = *(const int32_t *)(uintptr_t)(inner_struct + 0x58ull);
                if (ssz <= 0 || ssz > 1024) ssz = *(const int32_t *)(uintptr_t)(prop + FPROP_ELEMSIZE_OFF);
                if (ssz > 0 && ssz <= 1024) {
                    memcpy((void *)(uintptr_t)addr, (const void *)(uintptr_t)ud[0], (size_t)ssz);
                }
            }
        }
        return;
    } else if (strcmp(pcls, "NameProperty") == 0) {
        const char *ns = NULL;
        if (lua_isstring(L, val_idx)) {
            ns = lua_tostring(L, val_idx);
        } else if (lua_istable(L, val_idx)) {
            lua_getfield(L, val_idx, "_str");
            if (lua_isstring(L, -1)) ns = lua_tostring(L, -1);
            lua_pop(L, 1);
        }
        uint8_t fn_bytes[8];
        if (ns && ue5_make_fname_from_str(ns, fn_bytes)) {
            memcpy((void *)(uintptr_t)addr, fn_bytes, 8);
        }
    } else if (strcmp(pcls, "StructProperty") == 0 && lua_istable(L, val_idx)) {
        /* Generic recursive UStruct marshaling from Lua tables.
         * Automatically handles FSlateColor, FSlateFontInfo, FAnchors, FLinearColor,
         * FMargin, FVector2D, FVector, FRotator, nested structs, etc. */
        uint64_t inner_struct = *(const uint64_t *)(uintptr_t)(prop + 0x70ull);
        int wrote_any = 0;
        if (ue5_ptr_ok(inner_struct)) {
            uint64_t cur = inner_struct;
            char fname[128];
            int abs_idx = (val_idx > 0) ? val_idx : (lua_gettop(L) + val_idx + 1);
            for (int depth = 0; depth < 8 && ue5_ptr_ok(cur); depth++) {
                uint64_t fp = *(const uint64_t *)(uintptr_t)(cur + USTR_CHILDPROPS_OFF);
                for (int n = 0; n < 64 && ue5_ptr_ok(fp); n++) {
                    if (ue5_field_name(fp, fname, sizeof(fname))) {
                        lua_getfield(L, abs_idx, fname);
                        if (!lua_isnil(L, -1)) {
                            int32_t foff = *(const int32_t *)(uintptr_t)(fp + FPROP_OFFSET_OFF);
                            write_prop_value(L, -1, fp, addr + (uint64_t)foff, tmp_wstr_out);
                            wrote_any = 1;
                        }
                        lua_pop(L, 1);
                    }
                    fp = *(const uint64_t *)(uintptr_t)(fp + FFIELD_NEXT_OFF);
                }
                cur = *(const uint64_t *)(uintptr_t)(cur + USTR_SUPER_OFF);
            }
        }
        if (!wrote_any) {
            /* Fast fallback for anonymous tables ({R,G,B,A}, {Left,Top,Right,Bottom}, {X,Y}) */
            lua_getfield(L, val_idx, "R");
            if (!lua_isnil(L, -1)) {
                float r = (float)lua_tonumber(L, -1); lua_pop(L, 1);
                lua_getfield(L, val_idx, "G"); float g = (float)lua_tonumber(L, -1); lua_pop(L, 1);
                lua_getfield(L, val_idx, "B"); float b = (float)lua_tonumber(L, -1); lua_pop(L, 1);
                lua_getfield(L, val_idx, "A"); float a = lua_isnil(L, -1) ? 1.0f : (float)lua_tonumber(L, -1); lua_pop(L, 1);
                float col[4] = {r, g, b, a};
                memcpy((void *)(uintptr_t)addr, col, sizeof(col));
                return;
            }
            lua_pop(L, 1);
            lua_getfield(L, val_idx, "Left");
            if (!lua_isnil(L, -1)) {
                float left = (float)lua_tonumber(L, -1); lua_pop(L, 1);
                lua_getfield(L, val_idx, "Top"); float top = (float)lua_tonumber(L, -1); lua_pop(L, 1);
                lua_getfield(L, val_idx, "Right"); float right = (float)lua_tonumber(L, -1); lua_pop(L, 1);
                lua_getfield(L, val_idx, "Bottom"); float bottom = (float)lua_tonumber(L, -1); lua_pop(L, 1);
                float m[4] = {left, top, right, bottom};
                memcpy((void *)(uintptr_t)addr, m, sizeof(m));
                return;
            }
            lua_pop(L, 1);
            lua_getfield(L, val_idx, "X");
            if (!lua_isnil(L, -1)) {
                double x = (double)lua_tonumber(L, -1); lua_pop(L, 1);
                lua_getfield(L, val_idx, "Y"); double y = (double)lua_tonumber(L, -1); lua_pop(L, 1);
                uint32_t esz = *(const uint32_t *)(uintptr_t)(prop + FPROP_ELEMSIZE_OFF);
                if (esz >= 16u) {
                    double v[2] = {x, y};
                    memcpy((void *)(uintptr_t)addr, v, sizeof(v));
                } else {
                    float v[2] = {(float)x, (float)y};
                    memcpy((void *)(uintptr_t)addr, v, sizeof(v));
                }
                return;
            }
            lua_pop(L, 1);
        }
    }
}

static void push_struct_copy(lua_State *L, uint64_t prop, uint64_t addr) {
    uint64_t inner_struct = *(const uint64_t *)(uintptr_t)(prop + 0x70ull);
    if (!ue5_ptr_ok(inner_struct)) {
        lua_pushnil(L);
        return;
    }
    int32_t esz = *(const int32_t *)(uintptr_t)(inner_struct + 0x58ull);
    if (esz <= 0 || esz > 1024) {
        esz = *(const int32_t *)(uintptr_t)(prop + FPROP_ELEMSIZE_OFF);
    }
    if (esz <= 0 || esz > 1024) {
        lua_pushnil(L);
        return;
    }
    uint64_t *ud = (uint64_t *)lua_newuserdata(L, sizeof(uint64_t) * 2 + (size_t)esz);
    uint8_t *copy = (uint8_t *)(ud + 2);
    memset(copy, 0, (size_t)esz);
    if (g_cur_cpu) {
        int prev_in = g_in_lua;
        g_in_lua = 1;
        call_guest_fn4(UE5_COPY_SCRIPT_STR, inner_struct, (uint64_t)(uintptr_t)copy, addr, 1, NULL);
        g_in_lua = prev_in;
    } else {
        memcpy(copy, (const void *)(uintptr_t)addr, (size_t)esz);
    }
    ud[0] = (uint64_t)(uintptr_t)copy;
    ud[1] = inner_struct;
    luaL_getmetatable(L, "UE4SS_Struct");
    lua_setmetatable(L, -2);
}

static int ue5_obj_alive(uint64_t obj) {
    if (!ue5_ptr_ok(obj)) return 0;
    uint64_t cls = *(const uint64_t *)(uintptr_t)(obj + UOBJ_CLASS_OFF);
    if (!ue5_ptr_ok(cls)) return 0;
    uint32_t cmp_idx = *(const uint32_t *)(uintptr_t)(obj + UOBJ_NAME_OFF);
    return cmp_idx != 0u; /* FName[0] == "None" -> destroyed/invalidated UObject */
}

static int ue5_uobj_index_alive(uint64_t obj, int32_t idx) {
    if (!ue5_ptr_ok(obj) || idx < 0) return 0;
    uint64_t objects = *(const uint64_t *)(uintptr_t)(UE5_GUOBJECTARRAY + 0x10ull);
    int32_t num_elems = *(const int32_t *)(uintptr_t)(UE5_GUOBJECTARRAY + 0x24ull);
    if (!ue5_ptr_ok(objects) || idx >= num_elems) return 0;
    uint64_t chunk = *(const uint64_t *)(uintptr_t)(objects + (uint64_t)((uint32_t)idx >> 16) * 8ull);
    if (!ue5_ptr_ok(chunk)) return 0;
    uint64_t item = chunk + (uint64_t)((uint32_t)idx & 0xffffu) * 0x18ull;
    if (*(const uint64_t *)(uintptr_t)item != obj) return 0;
    int32_t flags = *(const int32_t *)(uintptr_t)(item + 8ull);
    if (flags & 0x20000000) return 0; /* Unreachable / GC */
    return ue5_obj_alive(obj);
}

extern const uint8_t *SDL_GetKeyboardState(int *numkeys);

static int ue5_keyname_to_scancode(const char *k) {
    if (!k || !k[0]) return -1;
    /* Single ASCII letter A..Z */
    if (k[1] == '\0' && k[0] >= 'A' && k[0] <= 'Z') return 4 + (k[0] - 'A');
    /* F1..F12 */
    if (k[0] == 'F' && k[1] >= '1' && k[1] <= '9') {
        int n = atoi(k + 1);
        if (n >= 1 && n <= 12) return 58 + (n - 1);
    }
    /* Digits Zero..Nine */
    if (strcmp(k, "One") == 0)   return 30;
    if (strcmp(k, "Two") == 0)   return 31;
    if (strcmp(k, "Three") == 0) return 32;
    if (strcmp(k, "Four") == 0)  return 33;
    if (strcmp(k, "Five") == 0)  return 34;
    if (strcmp(k, "Six") == 0)   return 35;
    if (strcmp(k, "Seven") == 0) return 36;
    if (strcmp(k, "Eight") == 0) return 37;
    if (strcmp(k, "Nine") == 0)  return 38;
    if (strcmp(k, "Zero") == 0)  return 39;
    /* Modifiers & navigation */
    if (strcmp(k, "LeftControl") == 0)  return 224;
    if (strcmp(k, "LeftShift") == 0)    return 225;
    if (strcmp(k, "LeftAlt") == 0)      return 226;
    if (strcmp(k, "RightControl") == 0) return 228;
    if (strcmp(k, "RightShift") == 0)   return 229;
    if (strcmp(k, "RightAlt") == 0)     return 230;
    if (strcmp(k, "Enter") == 0)        return 40;
    if (strcmp(k, "Escape") == 0)       return 41;
    if (strcmp(k, "BackSpace") == 0)    return 42;
    if (strcmp(k, "Tab") == 0)          return 43;
    if (strcmp(k, "SpaceBar") == 0)     return 44;
    if (strcmp(k, "Right") == 0)        return 79;
    if (strcmp(k, "Left") == 0)         return 80;
    if (strcmp(k, "Down") == 0)         return 81;
    if (strcmp(k, "Up") == 0)           return 82;
    if (strcmp(k, "Insert") == 0)       return 73;
    if (strcmp(k, "Home") == 0)         return 74;
    if (strcmp(k, "PageUp") == 0)       return 75;
    if (strcmp(k, "Delete") == 0)       return 76;
    if (strcmp(k, "End") == 0)          return 77;
    if (strcmp(k, "PageDown") == 0)     return 78;
    return -1;
}

static int l_ufunc_call(lua_State *L) {
    UFuncUD *fd = (UFuncUD *)lua_touserdata(L, lua_upvalueindex(1));
    if (!fd || !ue5_uobj_index_alive(fd->obj, fd->obj_index) || !ue5_ptr_ok(fd->func) || !g_cur_cpu) {
        return 0;
    }
    uint16_t parms_size = *(const uint16_t *)(uintptr_t)(fd->func + UFUNC_PARMSSIZE_OFF);
    uint16_t ret_off = *(const uint16_t *)(uintptr_t)(fd->func + UFUNC_RETOFF_OFF);
    uint8_t *parms = parms_size ? (uint8_t *)calloc(1, parms_size) : NULL;
    uint16_t *tmp_wstrs[8] = {0};
    int tmp_wstr_n = 0;

    /* Marshal Lua args (skip arg 1 = self in colon calls). */
    int arg_idx = 2;
    uint64_t prop = *(const uint64_t *)(uintptr_t)(fd->func + USTR_CHILDPROPS_OFF);
    uint64_t ret_prop = 0ull;
    for (int i = 0; i < 64 && ue5_ptr_ok(prop); i++) {
        uint64_t flags = *(const uint64_t *)(uintptr_t)(prop + FPROP_FLAGS_OFF);
        if (flags & CPF_PARM) {
            int32_t off = *(const int32_t *)(uintptr_t)(prop + FPROP_OFFSET_OFF);
            if (flags & CPF_RETURNPARM) {
                ret_prop = prop;
            } else if (parms && off >= 0 && off < (int32_t)parms_size && arg_idx <= lua_gettop(L)) {
                uint16_t *ws = NULL;
                write_prop_value(L, arg_idx, prop, (uint64_t)(uintptr_t)(parms + off), &ws);
                if (ws && tmp_wstr_n < 8) tmp_wstrs[tmp_wstr_n++] = ws;
                arg_idx++;
            }
        }
        prop = *(const uint64_t *)(uintptr_t)(prop + FFIELD_NEXT_OFF);
    }

    {
        char cn[64] = {0}, fn[64] = {0}, on[64] = {0}, rbuf[192];
        ue5_obj_name(fd->func, fn, sizeof(fn));
        if (strcmp(fn, "GetChildrenCount") != 0 &&
            strcmp(fn, "GetChildAt") != 0 &&
            strcmp(fn, "GetRenderOpacity") != 0 &&
            strcmp(fn, "SetRenderOpacity") != 0 &&
            strcmp(fn, "GetDesiredSize") != 0 &&
            strcmp(fn, "GetCachedGeometry") != 0 &&
            strcmp(fn, "GetLocalSize") != 0 &&
            strcmp(fn, "GetAbsoluteSize") != 0 &&
            strcmp(fn, "GetText") != 0) {
            ue5_obj_class_name(fd->obj, cn, sizeof(cn));
            ue5_obj_name(fd->obj, on, sizeof(on));
            snprintf(rbuf, sizeof(rbuf), "CALL %s(%s):%s parms=%u ret=%u",
                     cn[0] ? cn : "?", on[0] ? on : "?", fn[0] ? fn : "?",
                     (unsigned)parms_size, (unsigned)ret_off);
            ue4ss_ring_log(rbuf);
        }
    }

    /* Safety: if this is SetText and the TextProperty stayed NULL, abort the call
     * so we never install a NULL TSharedRef<ITextData> into a live UTextBlock. */
    {
        char fn_chk[64] = {0};
        if (parms && parms_size >= 8 && ue5_obj_name(fd->func, fn_chk, sizeof(fn_chk)) &&
            strcmp(fn_chk, "SetText") == 0) {
            uint64_t td = *(const uint64_t *)(uintptr_t)parms;
            if (!ue5_ptr_ok(td)) {
                for (int i = 0; i < tmp_wstr_n; i++) free(tmp_wstrs[i]);
                free(parms);
                return 0;
            }
        }
    }

    int prev_in = g_in_lua;
    g_in_lua = 1;
    call_guest_fn(UE5_PROCESSEVENT, fd->obj, fd->func, (uint64_t)(uintptr_t)parms, NULL);
    g_in_lua = prev_in;

    /* On Switch, nn::hid::GetKeyboardState is stubbed so UE5's IsInputKeyDown never sees
     * desktop keyboard keys. Supplement it with SDL_GetKeyboardState for keyboard FKey names. */
    if (parms && ret_prop && ret_off != 0xffffu && ret_off < parms_size && parms_size >= 8) {
        char fn_key[64] = {0};
        if (ue5_obj_name(fd->func, fn_key, sizeof(fn_key)) && strcmp(fn_key, "IsInputKeyDown") == 0) {
            char kname[64] = {0};
            if (ue5_decode_fname_at((uint64_t)(uintptr_t)parms, kname, sizeof(kname))) {
                int sc = ue5_keyname_to_scancode(kname);
                if (sc >= 0) {
                    int nkeys = 0;
                    const uint8_t *ks = SDL_GetKeyboardState(&nkeys);
                    if (ks && sc < nkeys && ks[sc]) {
                        parms[ret_off] = 1u;
                    }
                }
            }
        }
    }

    int ret_cnt = 0;
    if (parms && ret_prop && ret_off != 0xffffu && ret_off < parms_size) {
        char rpcls[128] = {0};
        ue5_field_class_name(ret_prop, rpcls, sizeof(rpcls));
        if (strcmp(rpcls, "StructProperty") == 0) {
            push_struct_copy(L, ret_prop, (uint64_t)(uintptr_t)(parms + ret_off));
        } else if (strcmp(rpcls, "ArrayProperty") == 0) {
            uint64_t inner = ue5_array_inner(ret_prop);
            if (inner) {
                /* Copy the 16-byte TArray header inline so it does not dangle after free(parms). */
                uint64_t *ud = (uint64_t *)lua_newuserdata(L, sizeof(uint64_t) * 2 + 16);
                uint8_t *hdr = (uint8_t *)(ud + 2);
                memcpy(hdr, parms + ret_off, 16);
                ud[0] = (uint64_t)(uintptr_t)hdr;
                ud[1] = inner;
                luaL_getmetatable(L, "UE4SS_Array");
                lua_setmetatable(L, -2);
            } else {
                lua_pushnil(L);
            }
        } else {
            push_prop_value(L, ret_prop, (uint64_t)(uintptr_t)(parms + ret_off));
        }
        ret_cnt = 1;
    }

    for (int i = 0; i < tmp_wstr_n; i++) free(tmp_wstrs[i]);
    free(parms);
    return ret_cnt;
}

static int l_uobj_is_valid(lua_State *L) {
    UObjUD *ud = (UObjUD *)luaL_checkudata(L, 1, "UE4SS_UObject");
    lua_pushboolean(L, ud && ue5_uobj_index_alive(ud->obj, ud->internal_index));
    return 1;
}
static int l_uobj_get_address(lua_State *L) { lua_pushnumber(L, (lua_Number)check_uobj(L, 1)); return 1; }
static int l_uobj_get_fname(lua_State *L) {
    char buf[128] = {0}; ue5_obj_name(check_uobj(L, 1), buf, sizeof(buf)); push_fname_obj(L, buf); return 1;
}
static int l_uobj_get_full_name(lua_State *L) {
    char buf[2048] = {0}; ue5_obj_full_name(check_uobj(L, 1), buf, sizeof(buf)); lua_pushstring(L, buf); return 1;
}
static int l_uobj_get_class(lua_State *L) {
    uint64_t obj = check_uobj(L, 1);
    push_uobj(L, ue5_ptr_ok(obj) ? *(const uint64_t *)(uintptr_t)(obj + UOBJ_CLASS_OFF) : 0ull);
    return 1;
}
static int l_uobj_get_outer(lua_State *L) {
    uint64_t obj = check_uobj(L, 1);
    push_uobj(L, ue5_ptr_ok(obj) ? *(const uint64_t *)(uintptr_t)(obj + UOBJ_OUTER_OFF) : 0ull);
    return 1;
}
static int l_uobj_get_self(lua_State *L) {
    lua_pushvalue(L, 1);
    return 1;
}
static int l_uobj_is_a(lua_State *L) {
    uint64_t obj = check_uobj(L, 1);
    if (!ue5_ptr_ok(obj)) { lua_pushboolean(L, 0); return 1; }
    if (lua_isstring(L, 2)) {
        char cls_short[128];
        extract_short_class(lua_tostring(L, 2), cls_short, sizeof(cls_short));
        lua_pushboolean(L, ue5_is_a(obj, cls_short));
        return 1;
    }
    UObjUD *target = (UObjUD *)luaL_testudata(L, 2, "UE4SS_UObject");
    if (target && ue5_ptr_ok(target->obj)) {
        uint64_t cls = *(const uint64_t *)(uintptr_t)(obj + UOBJ_CLASS_OFF);
        for (int depth = 0; depth < 32 && ue5_ptr_ok(cls); depth++) {
            if (cls == target->obj) { lua_pushboolean(L, 1); return 1; }
            cls = *(const uint64_t *)(uintptr_t)(cls + USTR_SUPER_OFF);
        }
    }
    lua_pushboolean(L, 0);
    return 1;
}
static int l_uobj_tostring(lua_State *L) {
    uint64_t obj = check_uobj(L, 1);
    char buf[2048] = {0}; ue5_obj_full_name(obj, buf, sizeof(buf));
    lua_pushfstring(L, "UObject(%s @ 0x%p)", buf, (void *)(uintptr_t)obj);
    return 1;
}

static int ue5_tbitarray_get(uint64_t bitarr_addr, int32_t idx, int32_t num_bits);

static int l_datatable_get_row_struct(lua_State *L) {
    uint64_t dt = check_uobj(L, 1);
    if (!ue5_ptr_ok(dt) || !ue5_is_a(dt, "DataTable")) { lua_pushnil(L); return 1; }
    uint64_t row_struct = *(const uint64_t *)(uintptr_t)(dt + 0x28ull);
    push_uobj(L, row_struct);
    return 1;
}

static int l_uobj_len(lua_State *L) {
    uint64_t obj = check_uobj(L, 1);
    if (ue5_ptr_ok(obj) && ue5_is_a(obj, "DataTable")) {
        int32_t array_num = *(const int32_t *)(uintptr_t)(obj + 0x38ull);
        lua_pushinteger(L, (array_num > 0 && array_num < 65536) ? array_num : 0);
        return 1;
    }
    lua_pushinteger(L, 0);
    return 1;
}

static int l_datatable_foreach_row(lua_State *L) {
    uint64_t dt = check_uobj(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    if (!ue5_ptr_ok(dt) || !ue5_is_a(dt, "DataTable")) return 0;

    uint64_t row_struct = *(const uint64_t *)(uintptr_t)(dt + 0x28ull);
    if (!ue5_ptr_ok(row_struct)) return 0;

    uint64_t map_addr = dt + 0x30ull;
    uint64_t data = *(const uint64_t *)(uintptr_t)map_addr;
    int32_t array_num = *(const int32_t *)(uintptr_t)(map_addr + 8ull);
    if (!ue5_data_ptr_ok(data) || array_num <= 0 || array_num > 65536) return 0;

    uint64_t alloc_flags = map_addr + 0x10ull;
    int32_t num_bits = *(const int32_t *)(uintptr_t)(alloc_flags + 0x18ull);
    if (num_bits <= 0 || num_bits > 262144) num_bits = array_num;

    for (int32_t i = 0; i < array_num; i++) {
        if (!ue5_tbitarray_get(alloc_flags, i, num_bits)) continue;
        uint64_t elem = data + (uint64_t)i * 0x18ull;
        uint64_t row_ptr = *(const uint64_t *)(uintptr_t)(elem + 8ull);
        if (!ue5_data_ptr_ok(row_ptr)) continue;

        char rname[128] = {0};
        ue5_decode_fname_at(elem, rname, sizeof(rname));

        lua_pushvalue(L, 2);
        push_fname_obj(L, rname);
        uint64_t *ud = (uint64_t *)lua_newuserdata(L, sizeof(uint64_t) * 2);
        ud[0] = row_ptr;
        ud[1] = row_struct;
        luaL_getmetatable(L, "UE4SS_Struct");
        lua_setmetatable(L, -2);
        if (lua_pcall(L, 2, 0, 0) != 0) {
            LOG("[ue4ss] DataTable:ForEachRow ERROR: %s\n", lua_tostring(L, -1));
            lua_pop(L, 1);
            break;
        }
    }
    return 0;
}

static int l_uobj_index(lua_State *L) {
    uint64_t obj = check_uobj(L, 1);
    const char *key = luaL_checkstring(L, 2);

    /* Built-in UE4SS methods */
    if (strcmp(key, "IsValid") == 0)     { lua_pushcfunction(L, l_uobj_is_valid); return 1; }
    if (strcmp(key, "GetAddress") == 0)  { lua_pushcfunction(L, l_uobj_get_address); return 1; }
    if (strcmp(key, "GetFName") == 0)    { lua_pushcfunction(L, l_uobj_get_fname); return 1; }
    if (strcmp(key, "GetFullName") == 0) { lua_pushcfunction(L, l_uobj_get_full_name); return 1; }
    if (strcmp(key, "GetClass") == 0)    { lua_pushcfunction(L, l_uobj_get_class); return 1; }
    if (strcmp(key, "GetOuter") == 0)    { lua_pushcfunction(L, l_uobj_get_outer); return 1; }
    if (strcmp(key, "IsA") == 0)         { lua_pushcfunction(L, l_uobj_is_a); return 1; }
    if (strcmp(key, "get") == 0)         { lua_pushcfunction(L, l_uobj_get_self); return 1; }
    if (strcmp(key, "ToString") == 0)    { lua_pushcfunction(L, l_uobj_tostring); return 1; }
    if (strcmp(key, "ForEachRow") == 0)  { lua_pushcfunction(L, l_datatable_foreach_row); return 1; }
    if (strcmp(key, "GetRowStruct") == 0) { lua_pushcfunction(L, l_datatable_get_row_struct); return 1; }

    if (!ue5_ptr_ok(obj)) { lua_pushnil(L); return 1; }
    uint64_t cls = *(const uint64_t *)(uintptr_t)(obj + UOBJ_CLASS_OFF);

    /* FProperty lookup */
    uint64_t prop = ue5_find_property(cls, key);
    if (prop) {
        int32_t off = *(const int32_t *)(uintptr_t)(prop + FPROP_OFFSET_OFF);
        push_prop_value(L, prop, obj + (uint64_t)off);
        return 1;
    }
    /* UFunction lookup */
    uint64_t func = ue5_find_function(cls, key);
    if (func) {
        UFuncUD *fd = (UFuncUD *)lua_newuserdata(L, sizeof(UFuncUD));
        fd->obj = obj;
        fd->func = func;
        fd->obj_index = ue5_ptr_ok(obj) ? *(const int32_t *)(uintptr_t)(obj + 0x0cull) : -1;
        lua_pushcclosure(L, l_ufunc_call, 1);
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

static int l_uobj_newindex(lua_State *L) {
    uint64_t obj = check_uobj(L, 1);
    const char *key = luaL_checkstring(L, 2);
    if (!ue5_ptr_ok(obj)) return 0;
    uint64_t cls = *(const uint64_t *)(uintptr_t)(obj + UOBJ_CLASS_OFF);
    uint64_t prop = ue5_find_property(cls, key);
    if (prop) {
        {
            char cn[64] = {0}, rbuf[192];
            ue5_obj_class_name(obj, cn, sizeof(cn));
            snprintf(rbuf, sizeof(rbuf), "SET %s.%s", cn[0] ? cn : "?", key);
            ue4ss_ring_log(rbuf);
        }
        int32_t off = *(const int32_t *)(uintptr_t)(prop + FPROP_OFFSET_OFF);
        write_prop_value(L, 3, prop, obj + (uint64_t)off, NULL);
    }
    return 0;
}

static int ue5_tbitarray_get(uint64_t bitarr_addr, int32_t idx, int32_t num_bits) {
    if (idx < 0 || idx >= num_bits) return 0;
    /* UE5 TInlineAllocator<4>: InlineData at +0x00 (16 bytes), SecondaryData* at +0x10. */
    uint64_t secondary = *(const uint64_t *)(uintptr_t)(bitarr_addr + 0x10ull);
    const uint32_t *words = ue5_data_ptr_ok(secondary)
        ? (const uint32_t *)(uintptr_t)secondary
        : (const uint32_t *)(uintptr_t)bitarr_addr;
    return (words[idx >> 5] >> (idx & 31)) & 1;
}

static int l_map_len(lua_State *L) {
    uint64_t *ud = (uint64_t *)luaL_checkudata(L, 1, "UE4SS_Map");
    if (!ud || !ue5_data_ptr_ok(ud[0])) { lua_pushinteger(L, 0); return 1; }
    int32_t num = *(const int32_t *)(uintptr_t)(ud[0] + 8ull);
    int32_t num_free = *(const int32_t *)(uintptr_t)(ud[0] + 0x34ull);
    int32_t count = num - ((num_free >= 0 && num_free <= num) ? num_free : 0);
    lua_pushinteger(L, (count > 0 && count < 100000) ? count : 0);
    return 1;
}

static int l_param_get(lua_State *L) {
    lua_getfield(L, 1, "_val");
    return 1;
}

static void push_map_param(lua_State *L, uint64_t prop, uint64_t addr) {
    /* Wrap non-table/non-userdata values so UE4SS Map:ForEach callbacks calling k:get()/v:get() always work. */
    push_prop_value(L, prop, addr);
    int t = lua_type(L, -1);
    if (t == LUA_TUSERDATA || t == LUA_TTABLE) {
        return; /* UObject / UE4SS_Struct / UE4SS_FName already have :get() */
    }
    lua_newtable(L);
    lua_insert(L, -2);
    lua_setfield(L, -2, "_val");
    lua_pushcfunction(L, l_param_get);
    lua_setfield(L, -2, "get");
}

static int l_map_foreach(lua_State *L) {
    uint64_t *ud = (uint64_t *)luaL_checkudata(L, 1, "UE4SS_Map");
    luaL_checktype(L, 2, LUA_TFUNCTION);
    if (!ud || !ue5_data_ptr_ok(ud[0]) || !ue5_ptr_ok(ud[1]) || !ue5_ptr_ok(ud[2]) || !ue5_ptr_ok(ud[3])) {
        return 0;
    }
    uint64_t map_addr = ud[0];
    uint64_t key_prop = ud[1];
    uint64_t val_prop = ud[2];
    uint64_t map_prop = ud[3];

    uint64_t data = *(const uint64_t *)(uintptr_t)map_addr;
    int32_t array_num = *(const int32_t *)(uintptr_t)(map_addr + 8ull);
    /* FScriptMapLayout at map_prop + 0x80:
     *   +0x00 int32 ValueOffset
     *   +0x04 FScriptSetLayout { int32 ElementOffset/HashNextIdOffset, HashIndexOffset, Size } */
    int32_t val_off = *(const int32_t *)(uintptr_t)(map_prop + 0x80ull);
    int32_t set_size = *(const int32_t *)(uintptr_t)(map_prop + 0x8cull);
    if (set_size <= 0 || set_size > 4096) {
        set_size = *(const int32_t *)(uintptr_t)(map_prop + 0x88ull);
    }
    if (set_size <= 0 || set_size > 4096) {
        set_size = *(const int32_t *)(uintptr_t)(map_prop + 0x90ull);
    }
    if (!ue5_data_ptr_ok(data) || array_num <= 0 || array_num > 4096 || set_size <= 0 || val_off < 0 || val_off >= set_size) {
        return 0;
    }

    uint64_t alloc_flags = map_addr + 0x10ull;
    int32_t num_bits = *(const int32_t *)(uintptr_t)(alloc_flags + 0x18ull);
    if (num_bits <= 0 || num_bits > 16384) num_bits = array_num;

    for (int32_t i = 0; i < array_num; i++) {
        if (!ue5_tbitarray_get(alloc_flags, i, num_bits)) continue;
        uint64_t elem = data + (uint64_t)i * (uint64_t)set_size;
        lua_pushvalue(L, 2);
        push_map_param(L, key_prop, elem);
        push_map_param(L, val_prop, elem + (uint64_t)val_off);
        if (lua_pcall(L, 2, 0, 0) != 0) {
            LOG("[ue4ss] Map:ForEach ERROR: %s\n", lua_tostring(L, -1));
            lua_pop(L, 1);
            break;
        }
    }
    return 0;
}

static int l_map_index(lua_State *L) {
    if (lua_type(L, 2) == LUA_TSTRING) {
        const char *k = lua_tostring(L, 2);
        if (strcmp(k, "ForEach") == 0)     { lua_pushcfunction(L, l_map_foreach); return 1; }
        if (strcmp(k, "GetArrayNum") == 0) { lua_pushcfunction(L, l_map_len); return 1; }
    }
    lua_pushnil(L);
    return 1;
}

static int l_array_len(lua_State *L) {
    uint64_t *ud = (uint64_t *)luaL_checkudata(L, 1, "UE4SS_Array");
    if (!ud || !ue5_data_ptr_ok(ud[0])) { lua_pushinteger(L, 0); return 1; }
    int32_t num = *(const int32_t *)(uintptr_t)(ud[0] + 8ull);
    lua_pushinteger(L, (num > 0 && num < 100000) ? num : 0);
    return 1;
}

static int l_array_foreach(lua_State *L) {
    uint64_t *ud = (uint64_t *)luaL_checkudata(L, 1, "UE4SS_Array");
    luaL_checktype(L, 2, LUA_TFUNCTION);
    if (!ud || !ue5_data_ptr_ok(ud[0]) || !ue5_ptr_ok(ud[1])) return 0;
    uint64_t data = *(const uint64_t *)(uintptr_t)ud[0];
    int32_t num = *(const int32_t *)(uintptr_t)(ud[0] + 8ull);
    int32_t esz = *(const int32_t *)(uintptr_t)(ud[1] + FPROP_ELEMSIZE_OFF);
    if (!ue5_data_ptr_ok(data) || num <= 0 || num > 10000 || esz <= 0 || esz > 4096) return 0;
    for (int32_t i = 0; i < num; i++) {
        lua_pushvalue(L, 2);
        lua_pushinteger(L, i + 1);
        push_prop_value(L, ud[1], data + (uint64_t)i * (uint64_t)esz);
        if (lua_pcall(L, 2, 0, 0) != 0) {
            LOG("[ue4ss] Array:ForEach ERROR: %s\n", lua_tostring(L, -1));
            lua_pop(L, 1);
            break;
        }
    }
    return 0;
}

static int l_array_index(lua_State *L) {
    uint64_t *ud = (uint64_t *)luaL_checkudata(L, 1, "UE4SS_Array");
    if (!ud || !ue5_data_ptr_ok(ud[0]) || !ue5_ptr_ok(ud[1])) { lua_pushnil(L); return 1; }
    if (lua_type(L, 2) == LUA_TSTRING) {
        const char *k = lua_tostring(L, 2);
        if (strcmp(k, "GetArrayNum") == 0) { lua_pushcfunction(L, l_array_len); return 1; }
        if (strcmp(k, "ForEach") == 0)     { lua_pushcfunction(L, l_array_foreach); return 1; }
        lua_pushnil(L);
        return 1;
    }
    int idx = (int)lua_tointeger(L, 2); /* 1-based */
    uint64_t data = *(const uint64_t *)(uintptr_t)ud[0];
    int32_t num = *(const int32_t *)(uintptr_t)(ud[0] + 8ull);
    int32_t esz = *(const int32_t *)(uintptr_t)(ud[1] + FPROP_ELEMSIZE_OFF);
    if (!ue5_data_ptr_ok(data) || idx < 1 || idx > num || esz <= 0 || esz > 4096) {
        lua_pushnil(L);
        return 1;
    }
    push_prop_value(L, ud[1], data + (uint64_t)(idx - 1) * (uint64_t)esz);
    return 1;
}

static int l_array_newindex(lua_State *L) {
    uint64_t *ud = (uint64_t *)luaL_checkudata(L, 1, "UE4SS_Array");
    if (!ud || !ue5_data_ptr_ok(ud[0]) || !ue5_ptr_ok(ud[1])) return 0;
    int idx = (int)lua_tointeger(L, 2); /* 1-based */
    uint64_t data = *(const uint64_t *)(uintptr_t)ud[0];
    int32_t num = *(const int32_t *)(uintptr_t)(ud[0] + 8ull);
    int32_t max = *(const int32_t *)(uintptr_t)(ud[0] + 12ull);
    int32_t esz = *(const int32_t *)(uintptr_t)(ud[1] + FPROP_ELEMSIZE_OFF);
    if (idx < 1 || esz <= 0 || esz > 4096) return 0;
    if (idx <= num) {
        if (!ue5_data_ptr_ok(data)) return 0;
        write_prop_value(L, 3, ud[1], data + (uint64_t)(idx - 1) * (uint64_t)esz, NULL);
    } else if (idx == num + 1 && num < max && ue5_data_ptr_ok(data)) {
        uint64_t elem_addr = data + (uint64_t)num * (uint64_t)esz;
        memset((void *)(uintptr_t)elem_addr, 0, (size_t)esz);
        write_prop_value(L, 3, ud[1], elem_addr, NULL);
        *(int32_t *)(uintptr_t)(ud[0] + 8ull) = num + 1;
    } else if (idx == num + 1 && num >= max && g_cur_cpu) {
        int32_t new_max = (max > 0) ? (max * 2) : 4;
        if (new_max < num + 1) new_max = num + 1;
        size_t new_bytes = (size_t)new_max * (size_t)esz;
        uint64_t new_data = 0;
        int prev_in = g_in_lua;
        g_in_lua = 1;
        call_guest_fn(UE5_FMEMORY_MALLOC, (uint64_t)new_bytes, 16ull, 0, &new_data);
        g_in_lua = prev_in;
        if (ue5_data_ptr_ok(new_data)) {
            memset((void *)(uintptr_t)new_data, 0, new_bytes);
            if (num > 0 && ue5_data_ptr_ok(data)) {
                memcpy((void *)(uintptr_t)new_data, (const void *)(uintptr_t)data,
                       (size_t)num * (size_t)esz);
            }
            write_prop_value(L, 3, ud[1], new_data + (uint64_t)num * (uint64_t)esz, NULL);
            *(uint64_t *)(uintptr_t)ud[0] = new_data;
            *(int32_t *)(uintptr_t)(ud[0] + 8ull) = num + 1;
            *(int32_t *)(uintptr_t)(ud[0] + 12ull) = new_max;
        }
    }
    return 0;
}

static int l_struct_index(lua_State *L) {
    uint64_t *ud = (uint64_t *)luaL_checkudata(L, 1, "UE4SS_Struct");
    const char *key = luaL_checkstring(L, 2);
    if (strcmp(key, "get") == 0) { lua_pushcfunction(L, l_uobj_get_self); return 1; }
    if (!ud || !ue5_data_ptr_ok(ud[0]) || !ue5_ptr_ok(ud[1])) { lua_pushnil(L); return 1; }
    uint64_t prop = ue5_find_property(ud[1], key);
    if (prop) {
        int32_t off = *(const int32_t *)(uintptr_t)(prop + FPROP_OFFSET_OFF);
        push_prop_value(L, prop, ud[0] + (uint64_t)off);
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

static int l_struct_newindex(lua_State *L) {
    uint64_t *ud = (uint64_t *)luaL_checkudata(L, 1, "UE4SS_Struct");
    const char *key = luaL_checkstring(L, 2);
    if (!ud || !ue5_data_ptr_ok(ud[0]) || !ue5_ptr_ok(ud[1])) return 0;
    uint64_t prop = ue5_find_property(ud[1], key);
    if (prop) {
        int32_t off = *(const int32_t *)(uintptr_t)(prop + FPROP_OFFSET_OFF);
        write_prop_value(L, 3, prop, ud[0] + (uint64_t)off, NULL);
    }
    return 0;
}

static int l_print(lua_State *L) {
    int n = lua_gettop(L);
    LOG("[ue4ss] ");
    for (int i = 1; i <= n; i++) {
        size_t len = 0;
        lua_getglobal(L, "tostring");
        lua_pushvalue(L, i);
        lua_call(L, 1, 1);
        const char *s = lua_tolstring(L, -1, &len);
        if (i > 1) LOG("\t");
        if (s) LOG("%s", s);
        lua_pop(L, 1);
    }
    LOG("\n");
    return 0;
}

#define IS_A_CACHE_CAP 2048

static int ue5_is_a_cached(uint64_t obj, const char *target_class, uint64_t *keys, int8_t *vals) {
    uint64_t cls = *(const uint64_t *)(uintptr_t)(obj + UOBJ_CLASS_OFF);
    if (!ue5_ptr_ok(cls)) return 0;
    uint32_t base = (uint32_t)((cls >> 4) * 0x9e3779b1u) & (IS_A_CACHE_CAP - 1u);
    for (uint32_t p = 0; p < 4u; p++) {
        uint32_t slot = (base + p) & (IS_A_CACHE_CAP - 1u);
        if (keys[slot] == cls) return vals[slot];
        if (keys[slot] == 0ull) {
            int r = ue5_is_a(obj, target_class) ? 1 : 0;
            keys[slot] = cls;
            vals[slot] = (int8_t)r;
            return r;
        }
    }
    int r = ue5_is_a(obj, target_class) ? 1 : 0;
    keys[base] = cls;
    vals[base] = (int8_t)r;
    return r;
}

static int l_find_all_of(lua_State *L) {
    const char *cls_name = luaL_checkstring(L, 1);
    lua_newtable(L);
    uint64_t objects = *(const uint64_t *)(uintptr_t)(UE5_GUOBJECTARRAY + 0x10ull);
    int32_t num_elems = *(const int32_t *)(uintptr_t)(UE5_GUOBJECTARRAY + 0x24ull);
    if (!ue5_ptr_ok(objects) || num_elems <= 0) return 1;
    if (num_elems > 500000) num_elems = 500000;
    uint64_t ckeys[IS_A_CACHE_CAP];
    int8_t cvals[IS_A_CACHE_CAP];
    memset(ckeys, 0, sizeof(ckeys));
    int out_idx = 1;
    for (int32_t i = 0; i < num_elems; i++) {
        uint64_t chunk = *(const uint64_t *)(uintptr_t)(objects + (uint64_t)((uint32_t)i >> 16) * 8ull);
        if (!ue5_ptr_ok(chunk)) continue;
        uint64_t obj = *(const uint64_t *)(uintptr_t)(chunk + (uint64_t)((uint32_t)i & 0xffffu) * 0x18ull);
        if (!ue5_ptr_ok(obj)) continue;
        if (ue5_is_a_cached(obj, cls_name, ckeys, cvals)) {
            push_uobj(L, obj);
            lua_rawseti(L, -2, out_idx++);
        }
    }
    return 1;
}

static int l_find_first_of(lua_State *L) {
    const char *cls_name = luaL_checkstring(L, 1);
    uint64_t objects = *(const uint64_t *)(uintptr_t)(UE5_GUOBJECTARRAY + 0x10ull);
    int32_t num_elems = *(const int32_t *)(uintptr_t)(UE5_GUOBJECTARRAY + 0x24ull);
    if (ue5_ptr_ok(objects) && num_elems > 0) {
        if (num_elems > 500000) num_elems = 500000;
        uint64_t ckeys[IS_A_CACHE_CAP];
        int8_t cvals[IS_A_CACHE_CAP];
        memset(ckeys, 0, sizeof(ckeys));
        for (int32_t i = 0; i < num_elems; i++) {
            uint64_t chunk = *(const uint64_t *)(uintptr_t)(objects + (uint64_t)((uint32_t)i >> 16) * 8ull);
            if (!ue5_ptr_ok(chunk)) continue;
            uint64_t obj = *(const uint64_t *)(uintptr_t)(chunk + (uint64_t)((uint32_t)i & 0xffffu) * 0x18ull);
            if (!ue5_ptr_ok(obj)) continue;
            uint32_t flags = *(const uint32_t *)(uintptr_t)(obj + UOBJ_FLAGS_OFF);
            if (flags & 0x10u) continue; /* Skip RF_ClassDefaultObject (Default__*) */
            if (ue5_is_a_cached(obj, cls_name, ckeys, cvals)) {
                push_uobj(L, obj);
                return 1;
            }
        }
    }
    lua_pushnil(L);
    return 1;
}

static int l_static_find_object(lua_State *L) {
    const char *query = luaL_checkstring(L, 1);
    const char *colon = strrchr(query, ':');
    char want_name[128] = {0};
    char want_outer[128] = {0};
    if (colon) {
        snprintf(want_name, sizeof(want_name), "%s", colon + 1);
        char prefix[256];
        size_t plen = (size_t)(colon - query);
        if (plen >= sizeof(prefix)) plen = sizeof(prefix) - 1;
        memcpy(prefix, query, plen);
        prefix[plen] = '\0';
        extract_short_class(prefix, want_outer, sizeof(want_outer));
    } else {
        extract_short_class(query, want_name, sizeof(want_name));
    }
    uint64_t objects = *(const uint64_t *)(uintptr_t)(UE5_GUOBJECTARRAY + 0x10ull);
    int32_t num_elems = *(const int32_t *)(uintptr_t)(UE5_GUOBJECTARRAY + 0x24ull);
    char name[128], outer_name[128];
    if (ue5_ptr_ok(objects) && num_elems > 0) {
        if (num_elems > 500000) num_elems = 500000;
        for (int32_t i = 0; i < num_elems; i++) {
            uint64_t chunk = *(const uint64_t *)(uintptr_t)(objects + (uint64_t)((uint32_t)i >> 16) * 8ull);
            if (!ue5_ptr_ok(chunk)) continue;
            uint64_t obj = *(const uint64_t *)(uintptr_t)(chunk + (uint64_t)((uint32_t)i & 0xffffu) * 0x18ull);
            if (!ue5_ptr_ok(obj)) continue;
            if (!ue5_obj_name(obj, name, sizeof(name)) || strcmp(name, want_name) != 0) continue;
            if (want_outer[0]) {
                uint64_t outer = *(const uint64_t *)(uintptr_t)(obj + UOBJ_OUTER_OFF);
                if (!ue5_obj_name(outer, outer_name, sizeof(outer_name)) || strcmp(outer_name, want_outer) != 0) {
                    continue;
                }
            }
            push_uobj(L, obj);
            return 1;
        }
    }
    push_uobj(L, 0ull);
    return 1;
}

static int l_static_construct_object(lua_State *L) {
    uint64_t cls = check_uobj(L, 1);
    uint64_t outer = (lua_gettop(L) >= 2 && lua_isuserdata(L, 2)) ? check_uobj(L, 2) : 0ull;
    uint32_t flags = (lua_gettop(L) >= 4) ? (uint32_t)lua_tonumber(L, 4) : 0u;
    if (!ue5_ptr_ok(cls) || !g_cur_cpu) {
        push_uobj(L, 0ull);
        return 1;
    }
    /* FStaticConstructObjectParameters matching disassembly at 0x7100494e10 */
    uint8_t params[0x90];
    memset(params, 0, sizeof(params));
    memcpy(params + 0x00, &cls, 8);
    memcpy(params + 0x08, &outer, 8);
    memcpy(params + 0x18, &flags, 4);
    {
        char cn[64] = {0}, on[64] = {0}, rbuf[192];
        ue5_obj_name(cls, cn, sizeof(cn));
        ue5_obj_name(outer, on, sizeof(on));
        snprintf(rbuf, sizeof(rbuf), "CONSTRUCT %s outer=%s(0x%llx) flags=0x%x",
                 cn[0] ? cn : "?", on[0] ? on : "?", (unsigned long long)outer, (unsigned)flags);
        ue4ss_ring_log(rbuf);
    }

    uint64_t ret = 0ull;
    int prev_in = g_in_lua;
    g_in_lua = 1;
    call_guest_fn(UE5_STATIC_CONSTRUCT, (uint64_t)(uintptr_t)params, 0, 0, &ret);
    g_in_lua = prev_in;
    push_uobj(L, ret);
    return 1;
}

static int l_register_hook(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    if (g_hook_count >= MAX_PE_HOOKS) {
        return luaL_error(L, "RegisterHook limit reached (%d)", MAX_PE_HOOKS);
    }
    PeHook *h = &g_hooks[g_hook_count++];
    memset(h, 0, sizeof(*h));
    const char *colon = strrchr(path, ':');
    if (colon) {
        snprintf(h->target_func, sizeof(h->target_func), "%s", colon + 1);
        const char *dot = strrchr(path, '.');
        const char *cls_start = (dot && dot < colon) ? (dot + 1) : path;
        size_t cls_len = (size_t)(colon - cls_start);
        if (cls_len >= sizeof(h->target_class)) cls_len = sizeof(h->target_class) - 1;
        memcpy(h->target_class, cls_start, cls_len);
        h->target_class[cls_len] = '\0';
    } else {
        snprintf(h->target_func, sizeof(h->target_func), "%s", path);
    }
    lua_pushvalue(L, 2);
    h->lua_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    h->active = 1;
    /* Also resolve native UFunction::Func pointer so RegisterHook intercepts EX_CallMath / direct exec* calls. */
    if (h->target_class[0] && h->target_func[0]) {
        uint64_t objects = *(const uint64_t *)(uintptr_t)(UE5_GUOBJECTARRAY + 0x10ull);
        int32_t num_elems = *(const int32_t *)(uintptr_t)(UE5_GUOBJECTARRAY + 0x24ull);
        char fnm[128], onm[128];
        if (ue5_ptr_ok(objects) && num_elems > 0) {
            int32_t limit = (num_elems > 500000) ? 500000 : num_elems;
            for (int32_t i = 0; i < limit; i++) {
                uint64_t chunk = *(const uint64_t *)(uintptr_t)(objects + (uint64_t)((uint32_t)i >> 16) * 8ull);
                if (!ue5_ptr_ok(chunk)) continue;
                uint64_t obj = *(const uint64_t *)(uintptr_t)(chunk + (uint64_t)((uint32_t)i & 0xffffu) * 0x18ull);
                if (!ue5_ptr_ok(obj)) continue;
                if (!ue5_obj_name(obj, fnm, sizeof(fnm)) || strcmp(fnm, h->target_func) != 0) continue;
                uint64_t outer = *(const uint64_t *)(uintptr_t)(obj + UOBJ_OUTER_OFF);
                if (!ue5_ptr_ok(outer) || !ue5_obj_name(outer, onm, sizeof(onm)) || strcmp(onm, h->target_class) != 0) continue;
                uint32_t fflags = *(const uint32_t *)(uintptr_t)(obj + UFUNC_FLAGS_OFF);
                uint64_t nfn = *(const uint64_t *)(uintptr_t)(obj + UFUNC_FUNC_OFF);
                if ((fflags & FUNC_NATIVE) && ue5_data_ptr_ok(nfn) && (nfn & 3ull) == 0ull && nfn != UE5_PROCESSEVENT) {
                    h->func_obj = obj;
                    h->native_pc = nfn;
                    g_ue4ss_native_hook_count++;
                }
                break;
            }
        }
    }
    g_ue4ss_hook_active = 1;
    if (h->native_pc) {
        LOG("[ue4ss] RegisterHook '%s:%s' (slot %d, native=0x%llx)\n",
            h->target_class, h->target_func, g_hook_count - 1, (unsigned long long)h->native_pc);
    } else {
        LOG("[ue4ss] RegisterHook '%s:%s' (slot %d)\n", h->target_class, h->target_func, g_hook_count - 1);
    }
    return 0;
}

static int l_notify_on_new_object(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    if (g_new_hook_count >= MAX_NEW_HOOKS) return 0;
    NewObjHook *nh = &g_new_hooks[g_new_hook_count++];
    memset(nh, 0, sizeof(*nh));
    extract_short_class(path, nh->target_class, sizeof(nh->target_class));
    lua_pushvalue(L, 2);
    nh->lua_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    nh->active = 1;
    g_ue4ss_hook_active = 1;
    LOG("[ue4ss] NotifyOnNewObject '%s' (slot %d)\n", nh->target_class, g_new_hook_count - 1);
    return 0;
}

static void queue_gt_task_ex(lua_State *L, int fn_idx, uint64_t delay_ms, uint64_t interval_ms) {
    for (int i = 0; i < MAX_GT_TASKS; i++) {
        if (!g_gt_tasks[i].active) {
            lua_pushvalue(L, fn_idx);
            g_gt_tasks[i].lua_ref = luaL_ref(L, LUA_REGISTRYINDEX);
            g_gt_tasks[i].due_ns = ue5_now_ns() + delay_ms * 1000000ull;
            g_gt_tasks[i].interval_ns = interval_ms * 1000000ull;
            g_gt_tasks[i].active = 1;
            g_ue4ss_hook_active = 1;
            return;
        }
    }
    LOG("[ue4ss] WARNING: g_gt_tasks full (%d), task dropped!\n", MAX_GT_TASKS);
}

static void queue_gt_task(lua_State *L, int fn_idx, uint64_t delay_ms) {
    queue_gt_task_ex(L, fn_idx, delay_ms, 0ull);
}

static int l_exec_game_thread(lua_State *L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    queue_gt_task(L, 1, 0);
    return 0;
}

static int l_exec_with_delay(lua_State *L) {
    double ms = luaL_checknumber(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    queue_gt_task(L, 2, (ms > 0.0) ? (uint64_t)ms : 0ull);
    return 0;
}

static int l_loop_with_delay(lua_State *L) {
    double ms = luaL_checknumber(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    uint64_t iv = (ms > 1.0) ? (uint64_t)ms : 16ull;
    queue_gt_task_ex(L, 2, iv, iv);
    return 0;
}

static int sdl_scancode_to_vk(int sc) {
    /* SDL_Scancode values are USB HID usage IDs (standard across platforms). */
    if (sc >= 4 && sc <= 29) return 'A' + (sc - 4);          /* SDL_SCANCODE_A..Z */
    if (sc >= 30 && sc <= 38) return '1' + (sc - 30);         /* SDL_SCANCODE_1..9 */
    if (sc == 39) return '0';                                 /* SDL_SCANCODE_0 */
    if (sc == 40) return 0x0D;                                /* RETURN */
    if (sc == 41) return 0x1B;                                /* ESCAPE */
    if (sc == 43) return 0x09;                                /* TAB */
    if (sc == 44) return 0x20;                                /* SPACE */
    if (sc >= 58 && sc <= 69) return 0x70 + (sc - 58);        /* SDL_SCANCODE_F1..F12 */
    if (sc >= 89 && sc <= 97) return 0x61 + (sc - 89);        /* SDL_SCANCODE_KP_1..KP_9 */
    if (sc == 98) return 0x60;                                /* SDL_SCANCODE_KP_0 */
    return 0;
}

static int l_register_keybind(lua_State *L) {
    int vk = (int)luaL_checkinteger(L, 1);
    int mods = 0;
    int fn_idx = 2;
    if (lua_istable(L, 2)) {
        size_t n = lua_objlen(L, 2);
        for (size_t i = 1; i <= n; i++) {
            lua_rawgeti(L, 2, (int)i);
            mods |= (int)lua_tointeger(L, -1);
            lua_pop(L, 1);
        }
        fn_idx = 3;
    }
    luaL_checktype(L, fn_idx, LUA_TFUNCTION);
    int slot = g_key_bind_count;
    if (slot >= MAX_KEY_BINDS) return 0;
    lua_pushvalue(L, fn_idx);
    g_key_binds[slot].vk = vk;
    g_key_binds[slot].mods = mods;
    g_key_binds[slot].lua_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    g_key_binds[slot].pending = 0;
    g_key_binds[slot].active = 1;
    g_key_bind_count = slot + 1;
    g_ue4ss_hook_active = 1;
    LOG("[ue4ss] RegisterKeyBind vk=0x%x mods=0x%x (slot %d)\n", vk, mods, slot);
    return 0;
}

void ue4ss_on_key_down(int sdl_scancode, uint16_t sdl_mod) {
    int n = g_key_bind_count;
    if (n <= 0) return;
    int vk = sdl_scancode_to_vk(sdl_scancode);
    if (!vk) return;
    int mods = 0;
    if (sdl_mod & 0x0003u) mods |= 1; /* KMOD_SHIFT */
    if (sdl_mod & 0x00C0u) mods |= 2; /* KMOD_CTRL */
    if (sdl_mod & 0x0300u) mods |= 4; /* KMOD_ALT */
    for (int i = 0; i < n; i++) {
        if (g_key_binds[i].active && g_key_binds[i].vk == vk && g_key_binds[i].mods == mods) {
            __atomic_store_n(&g_key_binds[i].pending, 1, __ATOMIC_RELEASE);
        }
    }
}

static void push_dir_tree(lua_State *L, const char *dir_path, int depth) {
    lua_newtable(L);
    lua_newtable(L); /* __files */
    int file_idx = 1;
    DIR *dp = opendir(dir_path);
    if (dp) {
        struct dirent *de;
        char child[2048];
        struct stat st;
        while ((de = readdir(dp)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            snprintf(child, sizeof(child), "%s/%s", dir_path, de->d_name);
            if (stat(child, &st) != 0) continue;
            if (S_ISDIR(st.st_mode)) {
                if (depth > 0) {
                    push_dir_tree(L, child, depth - 1);
                    lua_setfield(L, -3, de->d_name);
                } else {
                    lua_newtable(L);
                    lua_setfield(L, -3, de->d_name);
                }
            } else {
                lua_newtable(L);
                lua_pushstring(L, de->d_name);
                lua_setfield(L, -2, "__name");
                lua_rawseti(L, -2, file_idx++);
            }
        }
        closedir(dp);
    }
    lua_setfield(L, -2, "__files");
}

static void collect_mod_paks(lua_State *L, const char *mods_dir, int *pak_idx) {
    DIR *dp = opendir(mods_dir);
    if (!dp) return;
    struct dirent *de;
    char sub[2048];
    while ((de = readdir(dp)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        const char *rels[2] = { "Paks/~mods", "Paks" };
        for (int r = 0; r < 2; r++) {
            snprintf(sub, sizeof(sub), "%s/%s/%s", mods_dir, de->d_name, rels[r]);
            DIR *pd = opendir(sub);
            if (!pd) continue;
            struct dirent *pde;
            while ((pde = readdir(pd)) != NULL) {
                if (strcmp(pde->d_name, ".") == 0 || strcmp(pde->d_name, "..") == 0) continue;
                char pfile[2200];
                struct stat st;
                snprintf(pfile, sizeof(pfile), "%s/%s", sub, pde->d_name);
                if (stat(pfile, &st) == 0 && S_ISREG(st.st_mode)) {
                    lua_newtable(L);
                    lua_pushstring(L, pde->d_name);
                    lua_setfield(L, -2, "__name");
                    lua_rawseti(L, -2, (*pak_idx)++);
                }
            }
            closedir(pd);
        }
    }
    closedir(dp);
}

static int l_iterate_game_directories(lua_State *L) {
    char mods_dir[1024];
    const char *env_mods = getenv("ECHO_UE4SS_MODS");
    const char *data = getenv("NIER_DATA");
    if (env_mods && env_mods[0]) {
        snprintf(mods_dir, sizeof(mods_dir), "%s", env_mods);
    } else if (data && data[0]) {
        snprintf(mods_dir, sizeof(mods_dir), "%s/mods", data);
    } else {
        snprintf(mods_dir, sizeof(mods_dir), "./mods");
    }

    lua_newtable(L); /* root */
    lua_newtable(L); /* Game */

    /* Game.Binaries.Win64.ue4ss.Mods -> real unified mods_dir */
    lua_newtable(L); /* Binaries */
    lua_newtable(L); /* Win64 */
    lua_newtable(L); /* ue4ss */
    push_dir_tree(L, mods_dir, 1);
    lua_setfield(L, -2, "Mods");
    lua_setfield(L, -2, "ue4ss");
    lua_setfield(L, -2, "Win64");
    lua_setfield(L, -2, "Binaries");

    /* Game.Content.Paks["~mods"].__files -> aggregated pak files from <mod>/Paks[~mods] */
    lua_newtable(L); /* Content */
    lua_newtable(L); /* Paks */
    lua_newtable(L); /* ~mods */
    lua_newtable(L); /* __files */
    int pak_idx = 1;
    collect_mod_paks(L, mods_dir, &pak_idx);
    lua_setfield(L, -2, "__files");
    lua_setfield(L, -2, "~mods");
    lua_setfield(L, -2, "Paks");
    lua_setfield(L, -2, "Content");

    lua_setfield(L, -2, "Game");
    return 1;
}

static int l_stub_noop(lua_State *L) {
    (void)L;
    return 0;
}

static int l_fname_ctor(lua_State *L) {
    const char *s = luaL_optstring(L, 1, "None");
    push_fname_obj(L, s);
    return 1;
}

static void ue4ss_init_lua_locked(void) {
    if (g_L) return;
    const char *trace = getenv("ECHO_UE4SS_TRACE");
    if (trace && trace[0] == '1') {
        g_pe_trace = 1;
        g_ue4ss_hook_active = 1;
    }

    g_L = luaL_newstate();
    if (!g_L) return;
    luaL_openlibs(g_L);

    luaL_newmetatable(g_L, "UE4SS_UObject");
    lua_pushcfunction(g_L, l_uobj_index);    lua_setfield(g_L, -2, "__index");
    lua_pushcfunction(g_L, l_uobj_newindex); lua_setfield(g_L, -2, "__newindex");
    lua_pushcfunction(g_L, l_uobj_len);      lua_setfield(g_L, -2, "__len");
    lua_pushcfunction(g_L, l_uobj_tostring); lua_setfield(g_L, -2, "__tostring");
    lua_pop(g_L, 1);

    luaL_newmetatable(g_L, "UE4SS_Struct");
    lua_pushcfunction(g_L, l_struct_index);    lua_setfield(g_L, -2, "__index");
    lua_pushcfunction(g_L, l_struct_newindex); lua_setfield(g_L, -2, "__newindex");
    lua_pop(g_L, 1);

    luaL_newmetatable(g_L, "UE4SS_SoftObj");
    lua_pushcfunction(g_L, l_uobj_get_self);   lua_setfield(g_L, -2, "get");
    lua_pop(g_L, 1);

    luaL_newmetatable(g_L, "UE4SS_FName");
    lua_pushcfunction(g_L, l_fname_tostring); lua_setfield(g_L, -2, "__tostring");
    lua_pop(g_L, 1);

    luaL_newmetatable(g_L, "UE4SS_Array");
    lua_pushcfunction(g_L, l_array_index);    lua_setfield(g_L, -2, "__index");
    lua_pushcfunction(g_L, l_array_newindex); lua_setfield(g_L, -2, "__newindex");
    lua_pushcfunction(g_L, l_array_len);      lua_setfield(g_L, -2, "__len");
    lua_pop(g_L, 1);

    luaL_newmetatable(g_L, "UE4SS_Map");
    lua_pushcfunction(g_L, l_map_index); lua_setfield(g_L, -2, "__index");
    lua_pushcfunction(g_L, l_map_len);   lua_setfield(g_L, -2, "__len");
    lua_pop(g_L, 1);

    /* UE4SS Key & ModifierKey tables (Windows VK codes mapped from SDL scancodes) */
    lua_newtable(g_L);
    for (int k = 1; k <= 12; k++) {
        char kn[8];
        snprintf(kn, sizeof(kn), "F%d", k);
        lua_pushinteger(g_L, 0x6F + k);
        lua_setfield(g_L, -2, kn);
    }
    for (int ch = 'A'; ch <= 'Z'; ch++) {
        char kn[2] = { (char)ch, '\0' };
        lua_pushinteger(g_L, ch);
        lua_setfield(g_L, -2, kn);
    }
    static const char *const num_names[10] = {
        "NUM_ZERO", "NUM_ONE", "NUM_TWO", "NUM_THREE", "NUM_FOUR",
        "NUM_FIVE", "NUM_SIX", "NUM_SEVEN", "NUM_EIGHT", "NUM_NINE"
    };
    for (int d = 0; d < 10; d++) {
        lua_pushinteger(g_L, 0x60 + d);
        lua_setfield(g_L, -2, num_names[d]);
    }
    lua_pushinteger(g_L, 0x0D); lua_setfield(g_L, -2, "RETURN");
    lua_pushinteger(g_L, 0x1B); lua_setfield(g_L, -2, "ESCAPE");
    lua_pushinteger(g_L, 0x09); lua_setfield(g_L, -2, "TAB");
    lua_pushinteger(g_L, 0x20); lua_setfield(g_L, -2, "SPACE");
    lua_setglobal(g_L, "Key");

    lua_newtable(g_L);
    lua_pushinteger(g_L, 1); lua_setfield(g_L, -2, "SHIFT");
    lua_pushinteger(g_L, 2); lua_setfield(g_L, -2, "CONTROL");
    lua_pushinteger(g_L, 4); lua_setfield(g_L, -2, "ALT");
    lua_setglobal(g_L, "ModifierKey");

    lua_pushcfunction(g_L, l_print);                     lua_setglobal(g_L, "print");
    lua_pushcfunction(g_L, l_find_all_of);               lua_setglobal(g_L, "FindAllOf");
    lua_pushcfunction(g_L, l_find_first_of);             lua_setglobal(g_L, "FindFirstOf");
    lua_pushcfunction(g_L, l_static_find_object);        lua_setglobal(g_L, "StaticFindObject");
    lua_pushcfunction(g_L, l_static_construct_object);   lua_setglobal(g_L, "StaticConstructObject");
    lua_pushcfunction(g_L, l_register_hook);             lua_setglobal(g_L, "RegisterHook");
    lua_pushcfunction(g_L, l_notify_on_new_object);      lua_setglobal(g_L, "NotifyOnNewObject");
    lua_pushcfunction(g_L, l_exec_game_thread);          lua_setglobal(g_L, "ExecuteInGameThread");
    lua_pushcfunction(g_L, l_exec_with_delay);           lua_setglobal(g_L, "ExecuteInGameThreadWithDelay");
    lua_pushcfunction(g_L, l_exec_with_delay);           lua_setglobal(g_L, "ExecuteWithDelay");
    lua_pushcfunction(g_L, l_loop_with_delay);           lua_setglobal(g_L, "LoopInGameThreadWithDelay");
    lua_pushcfunction(g_L, l_loop_with_delay);           lua_setglobal(g_L, "LoopAsync");
    lua_pushcfunction(g_L, l_fname_ctor);                lua_setglobal(g_L, "FName");
    lua_pushcfunction(g_L, l_fname_ctor);                lua_setglobal(g_L, "FText");
    lua_pushcfunction(g_L, l_register_keybind);          lua_setglobal(g_L, "RegisterKeyBind");
    lua_pushcfunction(g_L, l_iterate_game_directories);  lua_setglobal(g_L, "IterateGameDirectories");
    lua_pushcfunction(g_L, l_stub_noop);                 lua_setglobal(g_L, "RegisterLoadMapPreHook");
    lua_pushcfunction(g_L, l_stub_noop);                 lua_setglobal(g_L, "RegisterLoadMapPostHook");

    /* Lua 5.3/5.4 table.pack/table.unpack and utf8 library polyfills for LuaJIT 2.1 */
    luaL_dostring(g_L,
        "if not table.unpack then table.unpack = unpack end\n"
        "if not table.pack then table.pack = function(...) return { n = select('#', ...), ... } end end\n"
        "if not utf8 then\n"
        "  local bit = require('bit')\n"
        "  local band, bor, rshift, lshift = bit.band, bit.bor, bit.rshift, bit.lshift\n"
        "  utf8 = {}\n"
        "  function utf8.len(s)\n"
        "    local i, n, l = 1, 0, #s\n"
        "    while i <= l do\n"
        "      local b = s:byte(i)\n"
        "      if b < 0x80 then i = i + 1\n"
        "      elseif b < 0xE0 then i = i + 2\n"
        "      elseif b < 0xF0 then i = i + 3\n"
        "      else i = i + 4 end\n"
        "      n = n + 1\n"
        "    end\n"
        "    return n\n"
        "  end\n"
        "  function utf8.codes(s)\n"
        "    local i, l = 1, #s\n"
        "    return function()\n"
        "      if i > l then return nil end\n"
        "      local pos = i\n"
        "      local b = s:byte(i)\n"
        "      local cp\n"
        "      if b < 0x80 then cp = b; i = i + 1\n"
        "      elseif b < 0xE0 then cp = bor(lshift(band(b,0x1F),6), band(s:byte(i+1) or 0,0x3F)); i = i + 2\n"
        "      elseif b < 0xF0 then cp = bor(lshift(band(b,0x0F),12), lshift(band(s:byte(i+1) or 0,0x3F),6), band(s:byte(i+2) or 0,0x3F)); i = i + 3\n"
        "      else cp = bor(lshift(band(b,0x07),18), lshift(band(s:byte(i+1) or 0,0x3F),12), lshift(band(s:byte(i+2) or 0,0x3F),6), band(s:byte(i+3) or 0,0x3F)); i = i + 4 end\n"
        "      return pos, cp\n"
        "    end\n"
        "  end\n"
        "  function utf8.char(...)\n"
        "    local t = {}\n"
        "    for k = 1, select('#', ...) do\n"
        "      local cp = select(k, ...)\n"
        "      if cp < 0x80 then t[#t+1] = string.char(cp)\n"
        "      elseif cp < 0x800 then t[#t+1] = string.char(bor(0xC0, rshift(cp,6)), bor(0x80, band(cp,0x3F)))\n"
        "      elseif cp < 0x10000 then t[#t+1] = string.char(bor(0xE0, rshift(cp,12)), bor(0x80, band(rshift(cp,6),0x3F)), bor(0x80, band(cp,0x3F)))\n"
        "      else t[#t+1] = string.char(bor(0xF0, rshift(cp,18)), bor(0x80, band(rshift(cp,12),0x3F)), bor(0x80, band(rshift(cp,6),0x3F)), bor(0x80, band(cp,0x3F))) end\n"
        "    end\n"
        "    return table.concat(t)\n"
        "  end\n"
        "end\n"
        "if debug and debug.getinfo then\n"
        "  local _getinfo = debug.getinfo\n"
        "  debug.getinfo = function(lvl, what)\n"
        "    if type(lvl) == 'number' and lvl >= 1 then\n"
        "      local info = _getinfo(lvl + 1, what)\n"
        "      if info and info.source == '=[C]' then\n"
        "        for k = lvl + 2, lvl + 4 do\n"
        "          local up = _getinfo(k, what)\n"
        "          if up and up.source and up.source:sub(1, 1) == '@' then return up end\n"
        "        end\n"
        "      end\n"
        "      return info\n"
        "    end\n"
        "    return _getinfo(lvl, what)\n"
        "  end\n"
        "end\n"
        "if os and os.execute then\n"
        "  local _exec = os.execute\n"
        "  os.execute = function(cmd)\n"
        "    if type(cmd) == 'string' then\n"
        "      local m = cmd:match('^%s*mkdir%s+(.+)%s+2>%s*nul%s*$')\n"
        "      if m then\n"
        "        m = m:gsub('\\\\', '/')\n"
        "        return _exec('mkdir -p ' .. m .. ' 2>/dev/null')\n"
        "      end\n"
        "    end\n"
        "    return _exec(cmd)\n"
        "  end\n"
        "end\n"
        "if io and io.open then\n"
        "  local _open = io.open\n"
        "  io.open = function(path, mode)\n"
        "    local f, err, code = _open(path, mode)\n"
        "    if f or type(path) ~= 'string' then return f, err, code end\n"
        "    if mode and mode ~= 'r' and mode ~= 'rb' then return f, err, code end\n"
        "    local norm = path:gsub('\\\\', '/')\n"
        "    local base, fname = norm:match('^(.-)/%.%./%.%./%.%./%.%./%.%./Content/Paks/~mods/([^/]+)$')\n"
        "    if not fname then base, fname = norm:match('^(.-)/%.%./%.%./%.%./%.%./%.%./Content/Paks/([^/]+)$') end\n"
        "    if base and fname then\n"
        "      local f2 = _open(base .. '/Paks/~mods/' .. fname, mode) or _open(base .. '/Paks/' .. fname, mode)\n"
        "      if f2 then return f2 end\n"
        "    end\n"
        "    return f, err, code\n"
        "  end\n"
        "end\n");

    /* Scan unified mods dir ($NIER_DATA/mods) plus legacy $NIER_DATA/ue4ss/Mods. */
    char dirs[2][1024];
    int ndirs = 0;
    const char *env_mods = getenv("ECHO_UE4SS_MODS");
    const char *data = getenv("NIER_DATA");
    if (env_mods && env_mods[0]) {
        snprintf(dirs[ndirs++], sizeof(dirs[0]), "%s", env_mods);
    } else if (data && data[0]) {
        snprintf(dirs[ndirs++], sizeof(dirs[0]), "%s/mods", data);
        snprintf(dirs[ndirs++], sizeof(dirs[0]), "%s/ue4ss/Mods", data);
    } else {
        snprintf(dirs[ndirs++], sizeof(dirs[0]), "./mods");
        snprintf(dirs[ndirs++], sizeof(dirs[0]), "./ue4ss/Mods");
    }

    for (int di = 0; di < ndirs; di++) {
        const char *mods_dir = dirs[di];
        DIR *d = opendir(mods_dir);
        if (!d) continue;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (de->d_name[0] == '.') continue;
            char enabled_path[1280], script_path[1280];
            struct stat st;
            snprintf(enabled_path, sizeof(enabled_path), "%s/%s/enabled.txt", mods_dir, de->d_name);
            snprintf(script_path, sizeof(script_path), "%s/%s/Scripts/main.lua", mods_dir, de->d_name);
            if (stat(enabled_path, &st) != 0) continue;
            if (stat(script_path, &st) != 0) continue;
            /* Add <mod>/Scripts/?.lua and <mods_dir>/shared/?.lua to package.path (UE4SS convention). */
            lua_getglobal(g_L, "package");
            lua_getfield(g_L, -1, "path");
            const char *cur_path = lua_tostring(g_L, -1);
            char new_path[4096];
            snprintf(new_path, sizeof(new_path), "%s/%s/Scripts/?.lua;%s/shared/?.lua;%s/shared/?/init.lua;%s",
                     mods_dir, de->d_name, mods_dir, mods_dir, cur_path ? cur_path : "");
            lua_pop(g_L, 1);
            lua_pushstring(g_L, new_path);
            lua_setfield(g_L, -2, "path");
            lua_pop(g_L, 1);
            LOG("[ue4ss] loading mod '%s' -> %s\n", de->d_name, script_path);
            if (luaL_dofile(g_L, script_path) != 0) {
                LOG("[ue4ss] ERROR in '%s': %s\n", de->d_name, lua_tostring(g_L, -1));
                lua_pop(g_L, 1);
            }
        }
        closedir(d);
    }
}

int ue4ss_on_process_event(Cpu *c, GuestFn orig_fn) {
    if (!g_ue4ss_hook_active || g_in_lua) return 0;

    uint64_t obj = c->x[0];
    uint64_t func = c->x[1];
    char func_name[128] = {0};
    char cls_name[128] = {0};
    if (ue5_ptr_ok(func)) ue5_obj_name(func, func_name, sizeof(func_name));
    if (ue5_ptr_ok(obj))  ue5_obj_class_name(obj, cls_name, sizeof(cls_name));

    if (g_pe_trace && g_pe_trace_count < 40 && func_name[0]) {
        g_pe_trace_count++;
        LOG("[ue4ss-pe] #%d %s:%s (obj=0x%llx func=0x%llx)\n",
            g_pe_trace_count, cls_name[0] ? cls_name : "?", func_name,
            (unsigned long long)obj, (unsigned long long)func);
    }

    /* Pin Lua execution strictly to the UE5 GameThread. */
    if (!g_game_tid_set && func_name[0] &&
        (strcmp(func_name, "ReceiveInit") == 0 ||
         strcmp(func_name, "PreConstruct") == 0 ||
         strcmp(func_name, "Construct") == 0 ||
         strcmp(func_name, "OnInitialized") == 0)) {
        g_game_tid = pthread_self();
        g_game_tid_set = 1;
        LOG("[ue4ss] GameThread pinned on %s:%s\n", cls_name[0] ? cls_name : "?", func_name);
    }
    if (g_game_tid_set && !pthread_equal(pthread_self(), g_game_tid)) {
        orig_fn(c);
        return 1;
    }

    if (pthread_mutex_trylock(&g_lua_mu) == 0) {
        g_cur_cpu = c;
        g_in_lua = 1;
        if (g_L) {
            int kb_n = g_key_bind_count;
            for (int i = 0; i < kb_n; i++) {
                if (g_key_binds[i].active && __atomic_exchange_n(&g_key_binds[i].pending, 0, __ATOMIC_ACQ_REL)) {
                    lua_rawgeti(g_L, LUA_REGISTRYINDEX, g_key_binds[i].lua_ref);
                    if (lua_pcall(g_L, 0, 0, 0) != 0) {
                        LOG("[ue4ss] keybind ERROR (vk=0x%x): %s\n", g_key_binds[i].vk, lua_tostring(g_L, -1));
                        lua_pop(g_L, 1);
                    }
                }
            }
            uint64_t now = ue5_now_ns();
            for (int i = 0; i < MAX_GT_TASKS; i++) {
                if (!g_gt_tasks[i].active || now < g_gt_tasks[i].due_ns) continue;
                int ref = g_gt_tasks[i].lua_ref;
                uint64_t iv = g_gt_tasks[i].interval_ns;
                lua_rawgeti(g_L, LUA_REGISTRYINDEX, ref);
                int stop = 1;
                if (lua_pcall(g_L, 0, 1, 0) != 0) {
                    LOG("[ue4ss] delayed task ERROR: %s\n", lua_tostring(g_L, -1));
                    lua_pop(g_L, 1);
                    stop = 1;
                } else {
                    stop = (iv == 0) || lua_toboolean(g_L, -1);
                    lua_pop(g_L, 1);
                }
                if (stop) {
                    g_gt_tasks[i].active = 0;
                    g_gt_tasks[i].interval_ns = 0;
                    luaL_unref(g_L, LUA_REGISTRYINDEX, ref);
                } else {
                    g_gt_tasks[i].due_ns = ue5_now_ns() + iv;
                }
            }
            if (g_new_hook_count > 0 && func_name[0] &&
                (strcmp(func_name, "Construct") == 0 || strcmp(func_name, "OnInitialized") == 0)) {
                /* Decode class inheritance chain once per Construct/OnInitialized instead of per hook. */
                char super_names[16][128];
                int super_n = 0;
                uint64_t cur_cls = *(const uint64_t *)(uintptr_t)(obj + UOBJ_CLASS_OFF);
                while (super_n < 16 && ue5_ptr_ok(cur_cls)) {
                    if (!ue5_obj_name(cur_cls, super_names[super_n], sizeof(super_names[0]))) break;
                    super_n++;
                    cur_cls = *(const uint64_t *)(uintptr_t)(cur_cls + USTR_SUPER_OFF);
                }
                for (int i = 0; i < g_new_hook_count; i++) {
                    NewObjHook *nh = &g_new_hooks[i];
                    if (!nh->active || !cls_name[0]) continue;
                    int match = 0;
                    for (int s = 0; s < super_n; s++) {
                        if (strcmp(nh->target_class, super_names[s]) == 0) { match = 1; break; }
                    }
                    if (!match) continue;
                    lua_rawgeti(g_L, LUA_REGISTRYINDEX, nh->lua_ref);
                    push_uobj(g_L, obj);
                    if (lua_pcall(g_L, 1, 0, 0) != 0) {
                        LOG("[ue4ss] NotifyOnNewObject ERROR (%s): %s\n",
                            nh->target_class, lua_tostring(g_L, -1));
                        lua_pop(g_L, 1);
                    }
                }
            }
            if (func_name[0]) {
                char pbuf[192];
                snprintf(pbuf, sizeof(pbuf), "PE %s:%s", cls_name[0] ? cls_name : "?", func_name);
                ue4ss_pe_ring_log(pbuf);
                uint64_t parms_ptr = c->x[2];
                for (int i = 0; i < g_hook_count; i++) {
                    PeHook *h = &g_hooks[i];
                    if (!h->active) continue;
                    if (strcmp(h->target_func, func_name) != 0) continue;
                    if (h->target_class[0] && strcmp(h->target_class, cls_name) != 0) continue;
                    lua_rawgeti(g_L, LUA_REGISTRYINDEX, h->lua_ref);
                    push_uobj(g_L, obj);
                    int nargs = 1;
                    if (ue5_ptr_ok(func) && ue5_data_ptr_ok(parms_ptr)) {
                        uint16_t psz = *(const uint16_t *)(uintptr_t)(func + UFUNC_PARMSSIZE_OFF);
                        uint64_t prop = *(const uint64_t *)(uintptr_t)(func + USTR_CHILDPROPS_OFF);
                        for (int p = 0; p < 8 && ue5_ptr_ok(prop); p++) {
                            uint64_t fl = *(const uint64_t *)(uintptr_t)(prop + FPROP_FLAGS_OFF);
                            if ((fl & CPF_PARM) && !(fl & CPF_RETURNPARM)) {
                                int32_t off = *(const int32_t *)(uintptr_t)(prop + FPROP_OFFSET_OFF);
                                if (off >= 0 && off < (int32_t)psz) {
                                    push_prop_value(g_L, prop, parms_ptr + (uint64_t)off);
                                    nargs++;
                                }
                            }
                            prop = *(const uint64_t *)(uintptr_t)(prop + FFIELD_NEXT_OFF);
                        }
                    }
                    if (lua_pcall(g_L, nargs, 0, 0) != 0) {
                        LOG("[ue4ss] hook ERROR (%s:%s): %s\n",
                            h->target_class, h->target_func, lua_tostring(g_L, -1));
                        lua_pop(g_L, 1);
                    }
                }
            }
        }
        g_in_lua = 0;
        g_cur_cpu = NULL;
        pthread_mutex_unlock(&g_lua_mu);
    }

    orig_fn(c);
    return 1;
}

int ue4ss_on_native_hook(Cpu *c, uint64_t pc, GuestFn orig_fn) {
    if (g_in_lua || !g_game_tid_set || !pthread_equal(pthread_self(), g_game_tid)) {
        return 0;
    }
    int matched_idx = -1;
    for (int i = 0; i < g_hook_count; i++) {
        if (g_hooks[i].active && g_hooks[i].native_pc == pc) {
            matched_idx = i;
            break;
        }
    }
    if (matched_idx < 0) return 0;

    uint64_t ctx = c->x[0];
    uint64_t stack = c->x[1];
    uint64_t func = g_hooks[matched_idx].func_obj;
    if (!ue5_ptr_ok(stack) || !ue5_ptr_ok(func)) return 0;

    uint64_t stack_obj = *(const uint64_t *)(uintptr_t)(stack + 0x18ull);
    uint64_t orig_code = *(const uint64_t *)(uintptr_t)(stack + 0x20ull);
    uint64_t orig_locals = *(const uint64_t *)(uintptr_t)(stack + 0x28ull);
    uint64_t orig_mrpa = *(const uint64_t *)(uintptr_t)(stack + 0x38ull);
    uint64_t orig_pchain = *(const uint64_t *)(uintptr_t)(stack + 0x88ull);
    uint16_t psz = *(const uint16_t *)(uintptr_t)(func + UFUNC_PARMSSIZE_OFF);

    uint8_t stack_parms[256];
    uint64_t parms_addr = orig_locals;
    uint64_t after_code = orig_code;
    int stepped = 0;

    if (orig_code != 0ull && psz > 0 && psz <= sizeof(stack_parms)) {
        memset(stack_parms, 0, psz);
        Cpu *prev_cpu = g_cur_cpu;
        g_cur_cpu = c;
        g_in_lua = 1;
        /* In EX_Context calls, parameter expressions belong to the caller (stack->Object),
         * NOT the callee (ctx / x0). Passing ctx evaluates caller locals on the wrong object. */
        uint64_t step_ctx = ue5_ptr_ok(stack_obj) ? stack_obj : ctx;
        uint64_t prop = *(const uint64_t *)(uintptr_t)(func + USTR_CHILDPROPS_OFF);
        for (int p = 0; p < 16 && ue5_ptr_ok(prop); p++) {
            uint64_t fl = *(const uint64_t *)(uintptr_t)(prop + FPROP_FLAGS_OFF);
            if ((fl & CPF_PARM) && !(fl & CPF_RETURNPARM)) {
                int32_t off = *(const int32_t *)(uintptr_t)(prop + FPROP_OFFSET_OFF);
                if (off >= 0 && off < (int32_t)psz) {
                    call_guest_fn(UE5_FFRAME_STEP, stack, step_ctx, (uint64_t)(uintptr_t)(stack_parms + off), NULL);
                }
            }
            prop = *(const uint64_t *)(uintptr_t)(prop + FFIELD_NEXT_OFF);
        }
        g_in_lua = 0;
        g_cur_cpu = prev_cpu;

        after_code = *(const uint64_t *)(uintptr_t)(stack + 0x20ull);
        if (ue5_data_ptr_ok(after_code) && *(const uint8_t *)(uintptr_t)after_code == 0x16u) {
            after_code++; /* EX_EndFunctionParms */
        }
        parms_addr = (uint64_t)(uintptr_t)stack_parms;
        stepped = 1;
    }

    if (ue5_data_ptr_ok(parms_addr)) {
        pthread_mutex_lock(&g_lua_mu);
        if (g_L) {
            Cpu *prev_cpu = g_cur_cpu;
            g_cur_cpu = c;
            g_in_lua = 1;
            for (int i = 0; i < g_hook_count; i++) {
                PeHook *h = &g_hooks[i];
                if (!h->active || h->native_pc != pc) continue;
                lua_rawgeti(g_L, LUA_REGISTRYINDEX, h->lua_ref);
                push_uobj(g_L, ctx);
                int nargs = 1;
                uint64_t prop = *(const uint64_t *)(uintptr_t)(func + USTR_CHILDPROPS_OFF);
                for (int p = 0; p < 8 && ue5_ptr_ok(prop); p++) {
                    uint64_t fl = *(const uint64_t *)(uintptr_t)(prop + FPROP_FLAGS_OFF);
                    if ((fl & CPF_PARM) && !(fl & CPF_RETURNPARM)) {
                        int32_t off = *(const int32_t *)(uintptr_t)(prop + FPROP_OFFSET_OFF);
                        if (off >= 0 && off < (int32_t)psz) {
                            push_prop_value(g_L, prop, parms_addr + (uint64_t)off);
                            nargs++;
                        }
                    }
                    prop = *(const uint64_t *)(uintptr_t)(prop + FFIELD_NEXT_OFF);
                }
                if (lua_pcall(g_L, nargs, 0, 0) != 0) {
                    LOG("[ue4ss] native hook ERROR (%s:%s): %s\n",
                        h->target_class, h->target_func, lua_tostring(g_L, -1));
                    lua_pop(g_L, 1);
                }
            }
            g_in_lua = 0;
            g_cur_cpu = prev_cpu;
        }
        pthread_mutex_unlock(&g_lua_mu);
    }

    if (stepped) {
        *(uint64_t *)(uintptr_t)(stack + 0x20ull) = 0ull;
        *(uint64_t *)(uintptr_t)(stack + 0x28ull) = parms_addr;
        *(uint64_t *)(uintptr_t)(stack + 0x38ull) = 0ull;
        *(uint64_t *)(uintptr_t)(stack + 0x88ull) = *(const uint64_t *)(uintptr_t)(func + USTR_CHILDPROPS_OFF);
        orig_fn(c);
        *(uint64_t *)(uintptr_t)(stack + 0x20ull) = after_code;
        *(uint64_t *)(uintptr_t)(stack + 0x28ull) = orig_locals;
        *(uint64_t *)(uintptr_t)(stack + 0x38ull) = orig_mrpa;
        *(uint64_t *)(uintptr_t)(stack + 0x88ull) = orig_pchain;
    } else {
        orig_fn(c);
    }
    return 1;
}

#else

int ue4ss_on_process_event(Cpu *c, GuestFn orig_fn) {
    (void)c; (void)orig_fn;
    return 0;
}

int ue4ss_on_native_hook(Cpu *c, uint64_t pc, GuestFn orig_fn) {
    (void)c; (void)pc; (void)orig_fn;
    return 0;
}

void ue4ss_on_key_down(int sdl_scancode, uint16_t sdl_mod) {
    (void)sdl_scancode; (void)sdl_mod;
}

void ue4ss_dump_ring(void) {
}

#endif /* ECHO_HAVE_LUAJIT */

static int ue4ss_collect_mod_dirs(char dirs[2][1024]) {
    int ndirs = 0;
    const char *env_mods = getenv("ECHO_UE4SS_MODS");
    const char *data = getenv("NIER_DATA");
    if (env_mods && env_mods[0]) {
        snprintf(dirs[ndirs++], 1024, "%s", env_mods);
    } else if (data && data[0]) {
        snprintf(dirs[ndirs++], 1024, "%s/mods", data);
        snprintf(dirs[ndirs++], 1024, "%s/ue4ss/Mods", data);
    } else {
        snprintf(dirs[ndirs++], 1024, "./mods");
        snprintf(dirs[ndirs++], 1024, "./ue4ss/Mods");
    }
    return ndirs;
}

static int ue4ss_has_enabled_lua_mod(void) {
    char dirs[2][1024];
    int ndirs = ue4ss_collect_mod_dirs(dirs);
    for (int di = 0; di < ndirs; di++) {
        DIR *d = opendir(dirs[di]);
        if (!d) continue;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (de->d_name[0] == '.') continue;
            char enabled_path[1280], script_path[1280];
            struct stat st;
            snprintf(enabled_path, sizeof(enabled_path), "%s/%s/enabled.txt", dirs[di], de->d_name);
            snprintf(script_path, sizeof(script_path), "%s/%s/Scripts/main.lua", dirs[di], de->d_name);
            if (stat(enabled_path, &st) == 0 && stat(script_path, &st) == 0) {
                closedir(d);
                return 1;
            }
        }
        closedir(d);
    }
    return 0;
}

void ue4ss_mini_tick(uint64_t t_ns) {
    static int probe_en = -1, probe_done = 0;
    static int ue4ss_en = -1, ue4ss_done = 0;
    static uint64_t last_try_ns = 0;

    if (probe_en < 0) {
        const char *e = getenv("ECHO_UE5_PROBE");
        probe_en = (e && e[0] == '1') ? 1 : 0;
    }
    if (ue4ss_en < 0) {
        const char *e = getenv("ECHO_UE4SS");
        const char *tr = getenv("ECHO_UE4SS_TRACE");
        if (e && e[0] == '0') {
            ue4ss_en = 0; /* Explicit opt-out */
        } else {
            ue4ss_en = ((tr && tr[0] == '1') || ue4ss_has_enabled_lua_mod()) ? 1 : 0;
        }
    }
    if ((!probe_en || probe_done) && (!ue4ss_en || ue4ss_done)) return;
    if (t_ns - last_try_ns < 2000000000ull) return;
    last_try_ns = t_ns;

    uint8_t guard = *(const uint8_t *)(uintptr_t)UE5_FNAMEPOOL_GUARD;
    uint64_t objects = *(const uint64_t *)(uintptr_t)(UE5_GUOBJECTARRAY + 0x10ull);
    int32_t num_elems = *(const int32_t *)(uintptr_t)(UE5_GUOBJECTARRAY + 0x24ull);
    if (!guard || !ue5_ptr_ok(objects) || num_elems < 1000) return;

    if (probe_en && !probe_done) {
        ue5_run_probe();
        probe_done = 1;
    }
    if (ue4ss_en && !ue4ss_done) {
#ifdef ECHO_HAVE_LUAJIT
        pthread_mutex_lock(&g_lua_mu);
        ue4ss_init_lua_locked();
        pthread_mutex_unlock(&g_lua_mu);
#else
        LOG("[ue4ss] ECHO_UE4SS=1 set, but echo_recomp was built without LuaJIT\n");
#endif
        ue4ss_done = 1;
    }
}
