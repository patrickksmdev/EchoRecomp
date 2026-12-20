#include "hle.h"
#include <SDL2/SDL.h>
#include <errno.h>
#include <pthread.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

// Keyed O(1) hash map so we never overflow guest nn::os::MutexType structs
#define MAX_GUEST_MUTEXES 131072u /* power of 2 */
#define MUTEX_TOMBSTONE 1ull
typedef struct {
    uint64_t addr;
    pthread_mutex_t mtx;
} GuestMutex;

static GuestMutex g_mutexes[MAX_GUEST_MUTEXES];
static uint32_t g_nmutexes = 0;
static pthread_mutex_t g_mutex_map_lock = PTHREAD_MUTEX_INITIALIZER;

static inline uint32_t mutex_hash(uint64_t a) {
    a ^= a >> 33;
    a *= 0xff51afd7ed558ccdull;
    a ^= a >> 33;
    return (uint32_t)(a & (MAX_GUEST_MUTEXES - 1u));
}

static pthread_mutex_t *get_or_create_mutex(uint64_t addr, bool recursive) {
    pthread_mutex_lock(&g_mutex_map_lock);
    uint32_t idx = mutex_hash(addr);
    int32_t first_tomb = -1;
    for (uint32_t probe = 0; probe < MAX_GUEST_MUTEXES; probe++) {
        uint32_t slot = (idx + probe) & (MAX_GUEST_MUTEXES - 1u);
        uint64_t k = g_mutexes[slot].addr;
        if (k == addr) {
            pthread_mutex_unlock(&g_mutex_map_lock);
            return &g_mutexes[slot].mtx;
        }
        if (k == MUTEX_TOMBSTONE) {
            if (first_tomb < 0) first_tomb = (int32_t)slot;
        } else if (k == 0) {
            uint32_t dst = (first_tomb >= 0) ? (uint32_t)first_tomb : slot;
            if (first_tomb < 0) g_nmutexes++;
            g_mutexes[dst].addr = addr;
            pthread_mutexattr_t attr;
            pthread_mutexattr_init(&attr);
            if (recursive) pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
            pthread_mutex_init(&g_mutexes[dst].mtx, &attr);
            pthread_mutexattr_destroy(&attr);
            pthread_mutex_unlock(&g_mutex_map_lock);
            return &g_mutexes[dst].mtx;
        }
    }
    if (first_tomb >= 0) {
        uint32_t dst = (uint32_t)first_tomb;
        g_mutexes[dst].addr = addr;
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        if (recursive) pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(&g_mutexes[dst].mtx, &attr);
        pthread_mutexattr_destroy(&attr);
        pthread_mutex_unlock(&g_mutex_map_lock);
        return &g_mutexes[dst].mtx;
    }
    pthread_mutex_unlock(&g_mutex_map_lock);
    FATAL("too many guest mutexes\n");
}

HLE_FUNC("_ZN2nn2os15InitializeMutexEPNS0_9MutexTypeEbi", hle_nn_os_init_mutex) {
    get_or_create_mutex(c->x[0], c->x[1] != 0);
}
HLE_FUNC("_ZN2nn2os13FinalizeMutexEPNS0_9MutexTypeE", hle_nn_os_fini_mutex) {
    uint64_t addr = c->x[0];
    if (addr <= 1ull) return;
    pthread_mutex_lock(&g_mutex_map_lock);
    uint32_t idx = mutex_hash(addr);
    for (uint32_t probe = 0; probe < MAX_GUEST_MUTEXES; probe++) {
        uint32_t slot = (idx + probe) & (MAX_GUEST_MUTEXES - 1u);
        uint64_t k = g_mutexes[slot].addr;
        if (k == addr) {
            pthread_mutex_destroy(&g_mutexes[slot].mtx);
            g_mutexes[slot].addr = MUTEX_TOMBSTONE;
            break;
        }
        if (k == 0) break;
    }
    pthread_mutex_unlock(&g_mutex_map_lock);
}
HLE_FUNC("_ZN2nn2os9LockMutexEPNS0_9MutexTypeE", hle_nn_os_lock_mutex) {
    pthread_mutex_lock(get_or_create_mutex(c->x[0], true));
}
HLE_FUNC("_ZN2nn2os12TryLockMutexEPNS0_9MutexTypeE", hle_nn_os_trylock_mutex) {
    c->x[0] = (pthread_mutex_trylock(get_or_create_mutex(c->x[0], true)) == 0) ? 1 : 0;
}
HLE_FUNC("_ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE", hle_nn_os_unlock_mutex) {
    pthread_mutex_unlock(get_or_create_mutex(c->x[0], true));
}

HLE_FUNC("_ZN2nn2os13GetSystemTickEv", hle_nn_os_get_tick) {
    c->x[0] = rt_ticks();
}
HLE_FUNC("_ZN2nn2os22GetSystemTickFrequencyEv", hle_nn_os_get_tick_freq) {
    c->x[0] = 19200000ull;
}
HLE_FUNC("_ZN2nn2os11SleepThreadENS_8TimeSpanE", hle_nn_os_sleep) {
    uint64_t ns = c->x[0];
    if (ns > 0) {
        struct timespec ts = { .tv_sec = (time_t)(ns / 1000000000ull), .tv_nsec = (long)(ns % 1000000000ull) };
        nanosleep(&ts, NULL);
    }
}
HLE_FUNC("_ZN2nn2os11YieldThreadEv", hle_nn_os_yield) {
    sched_yield();
}

// nn::lmem ExpHeap (minimal bump/pass-through into HLE_HEAP or guest buffer)
HLE_FUNC("_ZN2nn4lmem13CreateExpHeapEPvmi", hle_lmem_create_exp_heap) {
    // Returns the heap handle (we just return the start address c->x[0])
    c->x[0] = c->x[0];
}
HLE_FUNC("_ZN2nn4lmem19AllocateFromExpHeapEPNS0_10HeapCommonEm", hle_lmem_alloc) {
    // Forward to HLE malloc
    extern void *malloc(size_t);
    (void)malloc;
    c->x[0] = c->x[1];
    // Call hle_malloc via dispatch? Better: allocate from HLE_HEAP via posix_memalign/malloc HLE
    // Since hle_libc.c defines HLE_FUNC("malloc", ...), we can use a helper or simple bump here.
    static uint64_t lmem_cur = HLE_HEAP + 0x08000000ull;
    static pthread_mutex_t lmem_mtx = PTHREAD_MUTEX_INITIALIZER;
    size_t sz = (size_t)c->x[0];
    pthread_mutex_lock(&lmem_mtx);
    uint64_t p = (lmem_cur + 15) & ~15ull;
    lmem_cur = p + sz;
    pthread_mutex_unlock(&lmem_mtx);
    c->x[0] = p;
}
HLE_FUNC("_ZN2nn4lmem13FreeToExpHeapEPNS0_10HeapCommonEPv", hle_lmem_free) {
    (void)c;
}

// pthread / musl DSO init
HLE_FUNC("__nnmusl_init_dso", hle_nnmusl_init_dso) { c->x[0] = 0; }
HLE_FUNC("_ZN2nn2ro12ProtectRelroEPKvS2_S2_S2_S2_", hle_ro_protect_relro) { c->x[0] = 0; }

HLE_FUNC("pthread_mutex_init", hle_pthread_mutex_init) {
    get_or_create_mutex(c->x[0], false);
    c->x[0] = 0;
}
HLE_FUNC("pthread_mutex_destroy", hle_pthread_mutex_destroy) { c->x[0] = 0; }
HLE_FUNC("pthread_mutex_lock", hle_pthread_mutex_lock) {
    c->x[0] = (uint64_t)pthread_mutex_lock(get_or_create_mutex(c->x[0], false));
}
HLE_FUNC("pthread_mutex_trylock", hle_pthread_mutex_trylock) {
    c->x[0] = (uint64_t)pthread_mutex_trylock(get_or_create_mutex(c->x[0], false));
}
HLE_FUNC("pthread_mutex_unlock", hle_pthread_mutex_unlock) {
    c->x[0] = (uint64_t)pthread_mutex_unlock(get_or_create_mutex(c->x[0], false));
}
HLE_FUNC("pthread_once", hle_pthread_once) {
    uint32_t *once = (uint32_t *)(uintptr_t)c->x[0];
    uint64_t fn = c->x[1];
    if (__atomic_exchange_n(once, 1, __ATOMIC_ACQ_REL) == 0 && fn) {
        c->pc = fn;
        rt_dispatch(c);
    }
    c->x[0] = 0;
}
HLE_FUNC("clock_gettime", hle_clock_gettime) {
    struct timespec ts;
    int r = clock_gettime((clockid_t)c->x[0], &ts);
    if (r == 0 && c->x[1]) {
        ST64(c->x[1], (uint64_t)ts.tv_sec);
        ST64(c->x[1] + 8, (uint64_t)ts.tv_nsec);
    }
    c->x[0] = (uint64_t)(int64_t)r;
}

typedef struct {
    uint64_t total_available_memory_size;
    uint64_t total_used_memory_size;
    uint64_t total_memory_heap_size;
    uint64_t allocated_memory_heap_size;
    uint64_t program_size;
    uint64_t total_thread_stack_size;
    int32_t  thread_count;
} NnOsMemoryInfo;

static uint64_t g_nn_heap_base = 0;
static uint64_t g_nn_heap_size = 0;

HLE_FUNC("_ZN2nn2os15QueryMemoryInfoEPNS0_10MemoryInfoE", hle_nn_os_query_mem_info) {
    NnOsMemoryInfo *info = (NnOsMemoryInfo *)(uintptr_t)c->x[0];
    if (info) {
        info->total_available_memory_size = 0xCD500000ull; // 3285 MB
        info->total_used_memory_size = 160ull * 1024 * 1024 + g_nn_heap_size;
        info->total_memory_heap_size = g_nn_heap_size;
        info->allocated_memory_heap_size = 0;
        info->program_size = 160ull * 1024 * 1024;
        info->total_thread_stack_size = 1024 * 1024;
        info->thread_count = 1;
    }
}

HLE_FUNC("_ZN2nn2os29IsVirtualAddressMemoryEnabledEv", hle_nn_os_is_va_enabled) {
    c->x[0] = 1;
}

HLE_FUNC("_ZN2nn2os36GetVirtualAddressMemoryResourceUsageEv", hle_nn_os_va_usage) {
    // Returns ResourceUsage struct (used, assigned) or 0
    c->x[0] = 0;
}

HLE_FUNC("_ZN2nn2os21AllocateAddressRegionEPmm", hle_nn_os_alloc_addr_region) {
    uint64_t *out = (uint64_t *)(uintptr_t)c->x[0];
    size_t sz = (size_t)c->x[1];
    void *p = mmap(NULL, sz, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) {
        c->x[0] = MAKE_RESULT(3, 8);
        return;
    }
    *out = (uint64_t)(uintptr_t)p;
    c->x[0] = RES_OK;
}

HLE_FUNC("_ZN2nn2os19AllocateMemoryPagesEmm", hle_nn_os_alloc_mem_pages) {
    uint64_t addr = c->x[0];
    size_t sz = (size_t)c->x[1];
    if (mprotect((void *)(uintptr_t)addr, sz, PROT_READ | PROT_WRITE) != 0) {
        c->x[0] = MAKE_RESULT(3, 8);
        return;
    }
    c->x[0] = RES_OK;
}

HLE_FUNC("_ZN2nn2os15FreeMemoryPagesEmm", hle_nn_os_free_mem_pages) {
    uint64_t addr = c->x[0];
    size_t sz = (size_t)c->x[1];
    madvise((void *)(uintptr_t)addr, sz, MADV_DONTNEED);
    mprotect((void *)(uintptr_t)addr, sz, PROT_NONE);
    c->x[0] = RES_OK;
}

HLE_FUNC("_ZN2nn2os17SetMemoryHeapSizeEm", hle_nn_os_set_heap_size) {
    size_t sz = (size_t)c->x[0];
    if (!g_nn_heap_base) {
        void *p = mmap(NULL, 0xCD500000ull, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) { c->x[0] = MAKE_RESULT(3, 8); return; }
        g_nn_heap_base = (uint64_t)(uintptr_t)p;
    }
    if (sz > g_nn_heap_size) {
        mprotect((void *)(uintptr_t)(g_nn_heap_base + g_nn_heap_size), sz - g_nn_heap_size, PROT_READ | PROT_WRITE);
    }
    g_nn_heap_size = sz;
    c->x[0] = RES_OK;
}

HLE_FUNC("_ZN2nn2os19AllocateMemoryBlockEPmm", hle_nn_os_alloc_mem_block) {
    uint64_t *out = (uint64_t *)(uintptr_t)c->x[0];
    size_t sz = (size_t)c->x[1];
    void *p = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) { c->x[0] = MAKE_RESULT(3, 8); return; }
    *out = (uint64_t)(uintptr_t)p;
    c->x[0] = RES_OK;
}

HLE_FUNC("_ZN2nn2os15FreeMemoryBlockEmm", hle_nn_os_free_mem_block) {
    munmap((void *)(uintptr_t)c->x[0], (size_t)c->x[1]);
}

HLE_FUNC("_ZN2nn2os19SetMemoryPermissionEmmNS0_16MemoryPermissionE", hle_nn_os_set_mem_perm) {
    c->x[0] = RES_OK;
}

HLE_FUNC("atexit", hle_atexit) {
    c->x[0] = 0;
}

#define MAX_TLS_SLOTS 256
static uint64_t g_tls_dtors[MAX_TLS_SLOTS];
static uint32_t g_tls_next = 0;
static __thread uint64_t g_tls_vals[MAX_TLS_SLOTS];

HLE_FUNC("_ZN2nn2os15AllocateTlsSlotEPNS0_7TlsSlotEPFvmE", hle_nn_os_alloc_tls) {
    uint32_t *out = (uint32_t *)(uintptr_t)c->x[0];
    uint32_t slot = __atomic_fetch_add(&g_tls_next, 1, __ATOMIC_RELAXED);
    if (slot >= MAX_TLS_SLOTS) FATAL("too many TLS slots\n");
    g_tls_dtors[slot] = c->x[1];
    *out = slot;
    c->x[0] = RES_OK;
}
HLE_FUNC("_ZN2nn2os11FreeTlsSlotENS0_7TlsSlotE", hle_nn_os_free_tls) { (void)c; }
HLE_FUNC("_ZN2nn2os11GetTlsValueENS0_7TlsSlotE", hle_nn_os_get_tls) {
    uint32_t slot = (uint32_t)c->x[0];
    c->x[0] = (slot < MAX_TLS_SLOTS) ? g_tls_vals[slot] : 0;
}
HLE_FUNC("_ZN2nn2os11SetTlsValueENS0_7TlsSlotEm", hle_nn_os_set_tls) {
    uint32_t slot = (uint32_t)c->x[0];
    if (slot < MAX_TLS_SLOTS) g_tls_vals[slot] = c->x[1];
}

HLE_FUNC("_ZN2nn2os11GetHostArgcEv", hle_nn_os_get_argc) { c->x[0] = 1; }
HLE_FUNC("_ZN2nn2os11GetHostArgvEv", hle_nn_os_get_argv) {
    static uint64_t argv_buf[2] = {0, 0};
    static const char arg0[] = "echo_recomp";
    argv_buf[0] = (uint64_t)(uintptr_t)arg0;
    c->x[0] = (uint64_t)(uintptr_t)argv_buf;
}
HLE_FUNC("_ZN2nn2os32SetMemoryAllocatorForThreadLocalEPFPvmmEPFvS1_mE", hle_nn_os_set_tls_alloc) { (void)c; }

#define MAX_GUEST_RWLOCKS 131072u /* power of 2 */
#define RWLOCK_TOMBSTONE 1ull
typedef struct {
    uint64_t addr;
    pthread_rwlock_t rw;
} GuestRwLock;
static GuestRwLock g_rwlocks[MAX_GUEST_RWLOCKS];
static uint32_t g_nrwlocks = 0;
static pthread_mutex_t g_rw_map_lock = PTHREAD_MUTEX_INITIALIZER;

static inline uint32_t rwlock_hash(uint64_t a) {
    a ^= a >> 33;
    a *= 0xff51afd7ed558ccdull;
    a ^= a >> 33;
    return (uint32_t)(a & (MAX_GUEST_RWLOCKS - 1u));
}

static pthread_rwlock_t *get_or_create_rwlock(uint64_t addr) {
    pthread_mutex_lock(&g_rw_map_lock);
    uint32_t idx = rwlock_hash(addr);
    int32_t first_tomb = -1;
    for (uint32_t probe = 0; probe < MAX_GUEST_RWLOCKS; probe++) {
        uint32_t slot = (idx + probe) & (MAX_GUEST_RWLOCKS - 1u);
        uint64_t k = g_rwlocks[slot].addr;
        if (k == addr) {
            pthread_mutex_unlock(&g_rw_map_lock);
            return &g_rwlocks[slot].rw;
        }
        if (k == RWLOCK_TOMBSTONE) {
            if (first_tomb < 0) first_tomb = (int32_t)slot;
        } else if (k == 0) {
            uint32_t dst = (first_tomb >= 0) ? (uint32_t)first_tomb : slot;
            if (first_tomb < 0) g_nrwlocks++;
            g_rwlocks[dst].addr = addr;
            pthread_rwlock_init(&g_rwlocks[dst].rw, NULL);
            pthread_mutex_unlock(&g_rw_map_lock);
            return &g_rwlocks[dst].rw;
        }
    }
    if (first_tomb >= 0) {
        uint32_t dst = (uint32_t)first_tomb;
        g_rwlocks[dst].addr = addr;
        pthread_rwlock_init(&g_rwlocks[dst].rw, NULL);
        pthread_mutex_unlock(&g_rw_map_lock);
        return &g_rwlocks[dst].rw;
    }
    pthread_mutex_unlock(&g_rw_map_lock);
    FATAL("too many guest rwlocks\n");
}

HLE_FUNC("_ZN2nn2os26InitializeReaderWriterLockEPNS0_20ReaderWriterLockTypeE", hle_rw_init) {
    get_or_create_rwlock(c->x[0]);
}
HLE_FUNC("_ZN2nn2os24FinalizeReaderWriterLockEPNS0_20ReaderWriterLockTypeE", hle_rw_fini) {
    uint64_t addr = c->x[0];
    if (addr <= 1ull) return;
    pthread_mutex_lock(&g_rw_map_lock);
    uint32_t idx = rwlock_hash(addr);
    for (uint32_t probe = 0; probe < MAX_GUEST_RWLOCKS; probe++) {
        uint32_t slot = (idx + probe) & (MAX_GUEST_RWLOCKS - 1u);
        uint64_t k = g_rwlocks[slot].addr;
        if (k == addr) {
            pthread_rwlock_destroy(&g_rwlocks[slot].rw);
            g_rwlocks[slot].addr = RWLOCK_TOMBSTONE;
            break;
        }
        if (k == 0) break;
    }
    pthread_mutex_unlock(&g_rw_map_lock);
}
HLE_FUNC("_ZN2nn2os15AcquireReadLockEPNS0_20ReaderWriterLockTypeE", hle_rw_rdlock) {
    pthread_rwlock_rdlock(get_or_create_rwlock(c->x[0]));
}
HLE_FUNC("_ZN2nn2os15ReleaseReadLockEPNS0_20ReaderWriterLockTypeE", hle_rw_rdunlock) {
    pthread_rwlock_unlock(get_or_create_rwlock(c->x[0]));
}
HLE_FUNC("_ZN2nn2os16AcquireWriteLockEPNS0_20ReaderWriterLockTypeE", hle_rw_wrlock) {
    pthread_rwlock_wrlock(get_or_create_rwlock(c->x[0]));
}
HLE_FUNC("_ZN2nn2os19TryAcquireWriteLockEPNS0_20ReaderWriterLockTypeE", hle_rw_trywrlock) {
    c->x[0] = (pthread_rwlock_trywrlock(get_or_create_rwlock(c->x[0])) == 0) ? 1 : 0;
}
HLE_FUNC("_ZN2nn2os18TryAcquireReadLockEPNS0_20ReaderWriterLockTypeE", hle_rw_tryrdlock) {
    c->x[0] = (pthread_rwlock_tryrdlock(get_or_create_rwlock(c->x[0])) == 0) ? 1 : 0;
}
HLE_FUNC("_ZN2nn2os16ReleaseWriteLockEPNS0_20ReaderWriterLockTypeE", hle_rw_wrunlock) {
    pthread_rwlock_unlock(get_or_create_rwlock(c->x[0]));
}

HLE_FUNC("_ZN2nn4time10InitializeEv", hle_time_init) { c->x[0] = RES_OK; }
HLE_FUNC("_ZN2nn4time21GetDeviceLocationNameEPNS0_12LocationNameE", hle_time_loc) {
    if (c->x[0]) {
        memset((void *)(uintptr_t)c->x[0], 0, 64);
        strcpy((char *)(uintptr_t)c->x[0], "UTC");
    }
    c->x[0] = RES_OK;
}
HLE_FUNC("_ZN2nn4time16LoadTimeZoneRuleEPNS0_12TimeZoneRuleERKNS0_12LocationNameE", hle_time_rule) {
    c->x[0] = RES_OK;
}
HLE_FUNC("_ZN2nn4time23StandardUserSystemClock14GetCurrentTimeEPNS0_9PosixTimeE", hle_time_now) {
    if (c->x[0]) ST64(c->x[0], (uint64_t)time(NULL));
    c->x[0] = RES_OK;
}
HLE_FUNC("_ZN2nn4time14ToCalendarTimeEPNS0_12CalendarTimeEPNS0_22CalendarAdditionalInfoERKNS0_9PosixTimeERKNS0_12TimeZoneRuleE", hle_time_to_cal) {
    time_t t = c->x[2] ? (time_t)LD64(c->x[2]) : time(NULL);
    struct tm tm_v;
    localtime_r(&t, &tm_v);
    if (c->x[0]) {
        uint8_t *cal = (uint8_t *)(uintptr_t)c->x[0];
        ST16(cal + 0, (uint16_t)(tm_v.tm_year + 1900));
        ST8(cal + 2, (uint8_t)(tm_v.tm_mon + 1));
        ST8(cal + 3, (uint8_t)tm_v.tm_mday);
        ST8(cal + 4, (uint8_t)tm_v.tm_hour);
        ST8(cal + 5, (uint8_t)tm_v.tm_min);
        ST8(cal + 6, (uint8_t)tm_v.tm_sec);
        ST8(cal + 7, 0);
    }
    c->x[0] = RES_OK;
}
static uint64_t g_main_thread_obj = 0x7121004000ull; // dummy non-null ThreadType in TLS_BASE
static __thread uint64_t g_cur_thread = 0;

#define MAX_GUEST_THREADS 256
typedef struct {
    uint64_t addr;
    uint64_t entry;
    uint64_t arg;
    uint64_t stack_top;
    int priority;
    int idx;
    char name[64];
    pthread_t pt;
    pthread_mutex_t mtx;
    pthread_cond_t cv;
    bool started;
    bool created;
} GuestThread;

static GuestThread g_threads[MAX_GUEST_THREADS];
static int g_nthreads = 0;
static pthread_mutex_t g_thread_map_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_next_stack = GUEST_STACK_BASE + 0x01000000ull; // after main thread's 16 MB

static GuestThread *find_thread(uint64_t addr) {
    pthread_mutex_lock(&g_thread_map_lock);
    for (int i = g_nthreads - 1; i >= 0; i--) {
        if (g_threads[i].addr == addr) {
            pthread_mutex_unlock(&g_thread_map_lock);
            return &g_threads[i];
        }
    }
    pthread_mutex_unlock(&g_thread_map_lock);
    return NULL;
}

static void *guest_thread_trampoline(void *arg) {
    GuestThread *gt = (GuestThread *)arg;
    pthread_mutex_lock(&gt->mtx);
    while (!gt->started) pthread_cond_wait(&gt->cv, &gt->mtx);
    pthread_mutex_unlock(&gt->mtx);

    g_cur_thread = gt->addr;
    Cpu cpu;
    memset(&cpu, 0, sizeof cpu);
    cpu.sp = gt->stack_top & ~15ull;
    cpu.x[0] = gt->arg;
    uint64_t tls_off = (uint64_t)(gt->idx + 1) * 0x2000ull;
    if (tls_off + 0x2000ull <= TLS_SIZE) {
        cpu.tpidr = TLS_BASE + tls_off;
        cpu.tpidrro = TLS_BASE + tls_off + 0x1000ull;
    } else {
        cpu.tpidr = TLS_BASE;
        cpu.tpidrro = TLS_BASE + 0x1000ull;
    }
    cpu.pc = gt->entry;
    LOG("[thread] starting %s (entry=0x%llx sp=0x%llx)\n",
        gt->name[0] ? gt->name : "?", (unsigned long long)gt->entry, (unsigned long long)cpu.sp);
    rt_dispatch(&cpu);
    LOG("[thread] exited %s\n", gt->name[0] ? gt->name : "?");
    if (gt->addr) ST8(gt->addr + 0x40, 4); /* Terminated */
    return NULL;
}

HLE_FUNC("_ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_mi", hle_nn_os_create_thread) {
    uint64_t addr = c->x[0];
    uint64_t entry = c->x[1];
    uint64_t arg = c->x[2];
    uint64_t stack_base = c->x[3];
    uint64_t stack_size = c->x[4];
    int prio = (int)c->x[5];

    pthread_mutex_lock(&g_thread_map_lock);
    if (g_nthreads >= MAX_GUEST_THREADS) {
        pthread_mutex_unlock(&g_thread_map_lock);
        FATAL("too many guest threads\n");
    }
    int idx = g_nthreads++;
    GuestThread *gt = &g_threads[idx];
    memset(gt, 0, sizeof *gt);
    gt->addr = addr;
    gt->entry = entry;
    gt->arg = arg;
    gt->priority = prio;
    gt->idx = idx;
    if (stack_base && stack_size) {
        gt->stack_top = stack_base + stack_size;
    } else {
        uint64_t sz = stack_size ? stack_size : 0x400000ull;
        if (g_next_stack + sz > GUEST_STACK_BASE + GUEST_STACK_SIZE) FATAL("out of guest stacks\n");
        plat_commit(g_next_stack, sz);
        g_next_stack += sz;
        gt->stack_top = g_next_stack;
    }
    pthread_mutex_init(&gt->mtx, NULL);
    pthread_cond_init(&gt->cv, NULL);
    gt->created = (pthread_create(&gt->pt, NULL, guest_thread_trampoline, gt) == 0);
    if (gt->created && addr) ST8(addr + 0x40, 1); /* Initialized */
    pthread_mutex_unlock(&g_thread_map_lock);
    c->x[0] = gt->created ? RES_OK : MAKE_RESULT(3, 8);
}

HLE_FUNC("_ZN2nn2os11StartThreadEPNS0_10ThreadTypeE", hle_nn_os_start_thread) {
    GuestThread *gt = find_thread(c->x[0]);
    if (gt) {
        if (gt->addr) ST8(gt->addr + 0x40, 3); /* Started */
        pthread_mutex_lock(&gt->mtx);
        gt->started = true;
        pthread_cond_signal(&gt->cv);
        pthread_mutex_unlock(&gt->mtx);
    }
}

HLE_FUNC("_ZN2nn2os10WaitThreadEPNS0_10ThreadTypeE", hle_nn_os_wait_thread) {
    GuestThread *gt = find_thread(c->x[0]);
    if (gt && gt->created) {
        pthread_join(gt->pt, NULL);
        gt->created = false;
    }
}
HLE_FUNC("_ZN2nn2os13DestroyThreadEPNS0_10ThreadTypeE", hle_nn_os_destroy_thread) {
    GuestThread *gt = find_thread(c->x[0]);
    if (gt) {
        if (gt->addr) ST8(gt->addr + 0x40, 0); /* NotInitialized */
        gt->addr = 0;
    }
}
HLE_FUNC("_ZN2nn2os17GetThreadCoreMaskEPiPmPKNS0_10ThreadTypeE", hle_nn_os_get_core_mask) {
    if (c->x[0]) ST32(c->x[0], 0u);
    if (c->x[1]) ST64(c->x[1], 0x7ull);
}

HLE_FUNC("_ZN2nn2os13SetThreadNameEPNS0_10ThreadTypeEPKc", hle_nn_os_set_thread_name) {
    GuestThread *gt = find_thread(c->x[0]);
    const char *name = (const char *)(uintptr_t)c->x[1];
    if (gt && name) snprintf(gt->name, sizeof gt->name, "%s", name);
}

HLE_FUNC("_ZN2nn2os20GetThreadNamePointerEPKNS0_10ThreadTypeE", hle_nn_os_get_thread_name_ptr) {
    GuestThread *gt = find_thread(c->x[0]);
    c->x[0] = gt ? (uint64_t)(uintptr_t)gt->name : 0;
}

HLE_FUNC("_ZN2nn2os17GetThreadPriorityEPKNS0_10ThreadTypeE", hle_nn_os_get_thread_prio) {
    GuestThread *gt = find_thread(c->x[0]);
    c->x[0] = (uint64_t)(gt ? gt->priority : 16);
}

HLE_FUNC("_ZN2nn2os20ChangeThreadPriorityEPNS0_10ThreadTypeEi", hle_nn_os_set_thread_prio) {
    GuestThread *gt = find_thread(c->x[0]);
    if (gt) gt->priority = (int)c->x[1];
    c->x[0] = 16;
}

HLE_FUNC("_ZN2nn2os20GetCurrentCoreNumberEv", hle_nn_os_cur_core) { c->x[0] = 0; }
HLE_FUNC("_ZN2nn2os17SetThreadCoreMaskEPNS0_10ThreadTypeEim", hle_nn_os_set_core_mask) { (void)c; }

HLE_FUNC("_ZN2nn2os16GetCurrentThreadEv", hle_nn_os_cur_thread) {
    if (!g_cur_thread) g_cur_thread = g_main_thread_obj;
    c->x[0] = g_cur_thread;
}

#define MAX_GUEST_EVENTS 8192
typedef struct {
    uint64_t addr;
    pthread_mutex_t mtx;
    pthread_cond_t cv;
    bool signaled;
    bool auto_clear;
} GuestEvent;
static GuestEvent g_events[MAX_GUEST_EVENTS];
static int g_nevents = 0;
static pthread_mutex_t g_event_map_lock = PTHREAD_MUTEX_INITIALIZER;

static GuestEvent *get_or_create_event(uint64_t addr, bool signaled, bool auto_clear) {
    pthread_mutex_lock(&g_event_map_lock);
    for (int i = 0; i < g_nevents; i++) {
        if (g_events[i].addr == addr) {
            pthread_mutex_unlock(&g_event_map_lock);
            return &g_events[i];
        }
    }
    if (g_nevents >= MAX_GUEST_EVENTS) {
        pthread_mutex_unlock(&g_event_map_lock);
        FATAL("too many guest events\n");
    }
    GuestEvent *ev = &g_events[g_nevents++];
    ev->addr = addr;
    pthread_mutex_init(&ev->mtx, NULL);
    pthread_cond_init(&ev->cv, NULL);
    ev->signaled = signaled;
    ev->auto_clear = auto_clear;
    pthread_mutex_unlock(&g_event_map_lock);
    return ev;
}

HLE_FUNC("_ZN2nn2os15InitializeEventEPNS0_9EventTypeEbNS0_14EventClearModeE", hle_ev_init) {
    get_or_create_event(c->x[0], c->x[1] != 0, c->x[2] == 1);
}
HLE_FUNC("_ZN2nn2os13FinalizeEventEPNS0_9EventTypeE", hle_ev_fini) { (void)c; }
HLE_FUNC("_ZN2nn2os9WaitEventEPNS0_9EventTypeE", hle_ev_wait) {
    GuestEvent *ev = get_or_create_event(c->x[0], false, false);
    pthread_mutex_lock(&ev->mtx);
    while (!ev->signaled) pthread_cond_wait(&ev->cv, &ev->mtx);
    if (ev->auto_clear) ev->signaled = false;
    pthread_mutex_unlock(&ev->mtx);
}
HLE_FUNC("_ZN2nn2os12TryWaitEventEPNS0_9EventTypeE", hle_ev_trywait) {
    GuestEvent *ev = get_or_create_event(c->x[0], false, false);
    pthread_mutex_lock(&ev->mtx);
    bool ok = ev->signaled;
    if (ok && ev->auto_clear) ev->signaled = false;
    pthread_mutex_unlock(&ev->mtx);
    c->x[0] = ok ? 1 : 0;
}
HLE_FUNC("_ZN2nn2os14TimedWaitEventEPNS0_9EventTypeENS_8TimeSpanE", hle_ev_timedwait) {
    GuestEvent *ev = get_or_create_event(c->x[0], false, false);
    uint64_t ns = c->x[1];
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += (time_t)(ns / 1000000000ull);
    ts.tv_nsec += (long)(ns % 1000000000ull);
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    pthread_mutex_lock(&ev->mtx);
    while (!ev->signaled) {
        if (pthread_cond_timedwait(&ev->cv, &ev->mtx, &ts) != 0) break;
    }
    bool ok = ev->signaled;
    if (ok && ev->auto_clear) ev->signaled = false;
    pthread_mutex_unlock(&ev->mtx);
    c->x[0] = ok ? 1 : 0;
}
HLE_FUNC("_ZN2nn2os11SignalEventEPNS0_9EventTypeE", hle_ev_signal) {
    GuestEvent *ev = get_or_create_event(c->x[0], false, false);
    pthread_mutex_lock(&ev->mtx);
    ev->signaled = true;
    pthread_cond_broadcast(&ev->cv);
    pthread_mutex_unlock(&ev->mtx);
}
HLE_FUNC("_ZN2nn2os10ClearEventEPNS0_9EventTypeE", hle_ev_clear) {
    GuestEvent *ev = get_or_create_event(c->x[0], false, false);
    pthread_mutex_lock(&ev->mtx);
    ev->signaled = false;
    pthread_mutex_unlock(&ev->mtx);
}

void hle_os_create_event_ptr(uint64_t addr, bool auto_clear, bool signaled) {
    get_or_create_event(addr, signaled, auto_clear);
}

void hle_os_signal_event_addr(uint64_t addr) {
    if (!addr) return;
    GuestEvent *ev = get_or_create_event(addr, false, false);
    pthread_mutex_lock(&ev->mtx);
    ev->signaled = true;
    pthread_cond_broadcast(&ev->cv);
    pthread_mutex_unlock(&ev->mtx);
}

// nn::os::MultiWait implementation (used by CRIWARE movie::Decoder event loop)
#define MAX_MULTI_WAITS 64
#define MAX_MW_HOLDERS 16
typedef struct {
    uint64_t holder;
    uint64_t ev;
} MwEntry;
typedef struct {
    uint64_t mw;
    MwEntry entries[MAX_MW_HOLDERS];
    int count;
} GuestMultiWait;
static GuestMultiWait g_mws[MAX_MULTI_WAITS];
static pthread_mutex_t g_mw_lock = PTHREAD_MUTEX_INITIALIZER;

static GuestMultiWait *get_or_create_mw(uint64_t mw, bool create) {
    for (int i = 0; i < MAX_MULTI_WAITS; i++) {
        if (g_mws[i].mw == mw) return &g_mws[i];
    }
    if (!create) return NULL;
    for (int i = 0; i < MAX_MULTI_WAITS; i++) {
        if (g_mws[i].mw == 0) {
            memset(&g_mws[i], 0, sizeof(GuestMultiWait));
            g_mws[i].mw = mw;
            return &g_mws[i];
        }
    }
    return NULL;
}

HLE_FUNC("_ZN2nn2os19InitializeMultiWaitEPNS0_13MultiWaitTypeE", hle_mw_init) {
    if (!c->x[0]) return;
    pthread_mutex_lock(&g_mw_lock);
    GuestMultiWait *mw = get_or_create_mw(c->x[0], true);
    if (mw) mw->count = 0;
    pthread_mutex_unlock(&g_mw_lock);
}
HLE_FUNC("_ZN2nn2os17FinalizeMultiWaitEPNS0_13MultiWaitTypeE", hle_mw_fini) {
    if (!c->x[0]) return;
    pthread_mutex_lock(&g_mw_lock);
    GuestMultiWait *mw = get_or_create_mw(c->x[0], false);
    if (mw) memset(mw, 0, sizeof(*mw));
    pthread_mutex_unlock(&g_mw_lock);
}
HLE_FUNC("_ZN2nn2os25InitializeMultiWaitHolderEPNS0_19MultiWaitHolderTypeEPNS0_9EventTypeE", hle_mw_holder_init) {
    if (c->x[0]) {
        memset((void *)(uintptr_t)c->x[0], 0, 0x38);
        ST64(c->x[0] + 0x20, c->x[1]);
    }
}
HLE_FUNC("_ZN2nn2os23FinalizeMultiWaitHolderEPNS0_19MultiWaitHolderTypeE", hle_mw_holder_fini) {
    if (c->x[0]) ST64(c->x[0] + 0x20, 0);
}
HLE_FUNC("_ZN2nn2os19LinkMultiWaitHolderEPNS0_13MultiWaitTypeEPNS0_19MultiWaitHolderTypeE", hle_mw_link) {
    if (!c->x[0] || !c->x[1]) return;
    uint64_t ev = LD64(c->x[1] + 0x20);
    pthread_mutex_lock(&g_mw_lock);
    GuestMultiWait *mw = get_or_create_mw(c->x[0], true);
    if (mw && mw->count < MAX_MW_HOLDERS) {
        int exists = 0;
        for (int i = 0; i < mw->count; i++) {
            if (mw->entries[i].holder == c->x[1]) { exists = 1; break; }
        }
        if (!exists) {
            mw->entries[mw->count].holder = c->x[1];
            mw->entries[mw->count].ev = ev;
            mw->count++;
        }
    }
    pthread_mutex_unlock(&g_mw_lock);
}
HLE_FUNC("_ZN2nn2os21UnlinkMultiWaitHolderEPNS0_19MultiWaitHolderTypeE", hle_mw_unlink) {
    if (!c->x[0]) return;
    pthread_mutex_lock(&g_mw_lock);
    for (int i = 0; i < MAX_MULTI_WAITS; i++) {
        if (!g_mws[i].mw) continue;
        for (int j = 0; j < g_mws[i].count; j++) {
            if (g_mws[i].entries[j].holder == c->x[0]) {
                g_mws[i].entries[j] = g_mws[i].entries[--g_mws[i].count];
                break;
            }
        }
    }
    pthread_mutex_unlock(&g_mw_lock);
}
static uint64_t mw_wait_any_impl(uint64_t mw_addr, int64_t timeout_ns) {
    if (!mw_addr) return 0;
    uint64_t deadline_ns = 0;
    if (timeout_ns >= 0) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        deadline_ns = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec + (uint64_t)timeout_ns;
    }
    for (;;) {
        MwEntry snap[MAX_MW_HOLDERS];
        int cnt = 0;
        pthread_mutex_lock(&g_mw_lock);
        GuestMultiWait *mw = get_or_create_mw(mw_addr, false);
        if (mw) {
            cnt = mw->count;
            memcpy(snap, mw->entries, (size_t)cnt * sizeof(MwEntry));
        }
        pthread_mutex_unlock(&g_mw_lock);
        if (cnt == 0) return 0;
        static uint32_t rr = 0;
        uint32_t start = cnt ? (__sync_fetch_and_add(&rr, 1u) % (uint32_t)cnt) : 0;
        for (int k = 0; k < cnt; k++) {
            int i = (int)((start + (uint32_t)k) % (uint32_t)cnt);
            if (!snap[i].ev) continue;
            GuestEvent *ev = get_or_create_event(snap[i].ev, false, false);
            pthread_mutex_lock(&ev->mtx);
            bool sig = ev->signaled;
            pthread_mutex_unlock(&ev->mtx);
            if (sig) return snap[i].holder;
        }
        if (timeout_ns >= 0) {
            struct timespec ts;
            clock_gettime(CLOCK_MONOTONIC, &ts);
            uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
            if (now >= deadline_ns) return 0;
        }
        usleep(1000);
    }
}
HLE_FUNC("_ZN2nn2os7WaitAnyEPNS0_13MultiWaitTypeE", hle_mw_wait_any) {
    c->x[0] = mw_wait_any_impl(c->x[0], -1);
}
HLE_FUNC("_ZN2nn2os12TimedWaitAnyEPNS0_13MultiWaitTypeENS_8TimeSpanE", hle_mw_timed_wait_any) {
    c->x[0] = mw_wait_any_impl(c->x[0], (int64_t)c->x[1]);
}

void hle_os_signal_event_ptr(uint64_t addr) {
    GuestEvent *ev = get_or_create_event(addr, false, false);
    pthread_mutex_lock(&ev->mtx);
    ev->signaled = true;
    pthread_cond_broadcast(&ev->cv);
    pthread_mutex_unlock(&ev->mtx);
}

HLE_FUNC("_ZN2nn2os15WaitSystemEventEPNS0_15SystemEventTypeE", hle_sys_ev_wait) {
    hle_ev_wait(c);
}
HLE_FUNC("_ZN2nn2os18TryWaitSystemEventEPNS0_15SystemEventTypeE", hle_sys_ev_trywait) {
    hle_ev_trywait(c);
}
HLE_FUNC("_ZN2nn2os20TimedWaitSystemEventEPNS0_15SystemEventTypeENS_8TimeSpanE", hle_sys_ev_timedwait) {
    hle_ev_timedwait(c);
}
HLE_FUNC("_ZN2nn2os16SignalSystemEventEPNS0_15SystemEventTypeE", hle_sys_ev_signal) {
    hle_ev_signal(c);
}
HLE_FUNC("_ZN2nn2os15ClearSystemEventEPNS0_15SystemEventTypeE", hle_sys_ev_clear) {
    hle_ev_clear(c);
}
HLE_FUNC("_ZN2nn2os26GetThreadAvailableCoreMaskEv", hle_nn_os_avail_cores) { c->x[0] = 0x7; }
HLE_FUNC("_ZN2nn4time19ToCalendarTimeInUtcERKNS0_9PosixTimeE", hle_time_to_cal_utc) {
    time_t t = c->x[0] ? (time_t)LD64(c->x[0]) : time(NULL);
    struct tm tm_v;
    gmtime_r(&t, &tm_v);
    uint64_t packed = 0;
    packed |= (uint64_t)(uint16_t)(tm_v.tm_year + 1900);
    packed |= (uint64_t)(uint8_t)(tm_v.tm_mon + 1) << 16;
    packed |= (uint64_t)(uint8_t)tm_v.tm_mday << 24;
    packed |= (uint64_t)(uint8_t)tm_v.tm_hour << 32;
    packed |= (uint64_t)(uint8_t)tm_v.tm_min << 40;
    packed |= (uint64_t)(uint8_t)tm_v.tm_sec << 48;
    c->x[0] = packed;
}
HLE_FUNC("_ZN2nn4time12GetDayOfWeekEiii", hle_time_dow) { c->x[0] = 0; }
HLE_FUNC("_ZN2nn4diag6detail9AbortImplEv", hle_diag_abort) {
    FATAL("nn::diag::detail::AbortImpl() called! lr=0x%llx\n", (unsigned long long)c->x[30]);
}

HLE_FUNC("_ZN2nn2os23GetCurrentProcessHandleEv", hle_cur_proc) { c->x[0] = 1; }
HLE_FUNC("_ZN2nn2oe10InitializeEv", hle_oe_init) { (void)c; }
HLE_FUNC("_ZN2nn2oe18GetDesiredLanguageEv", hle_oe_lang) {
    // Packed 8-byte LanguageCode "en-US\0\0\0"
    uint64_t v = 0;
    memcpy(&v, "en-US", 5);
    c->x[0] = v;
}

// std::__1::mutex & condition_variable (keyed by guest address)
HLE_FUNC("_ZNSt3__15mutex4lockEv", hle_std_mtx_lock) {
    pthread_mutex_lock(get_or_create_mutex(c->x[0], false));
}
HLE_FUNC("_ZNSt3__15mutex8try_lockEv", hle_std_mtx_trylock) {
    c->x[0] = (pthread_mutex_trylock(get_or_create_mutex(c->x[0], false)) == 0) ? 1 : 0;
}
HLE_FUNC("_ZNSt3__15mutex6unlockEv", hle_std_mtx_unlock) {
    pthread_mutex_unlock(get_or_create_mutex(c->x[0], false));
}
HLE_FUNC("_ZNSt3__15mutexD1Ev", hle_std_mtx_dtor) { (void)c; }

#define MAX_STD_CVS 1024
typedef struct { uint64_t addr; pthread_cond_t cv; } GuestCv;
static GuestCv g_cvs[MAX_STD_CVS];
static int g_ncvs = 0;
static pthread_mutex_t g_cv_map_lock = PTHREAD_MUTEX_INITIALIZER;

static pthread_cond_t *get_or_create_cv(uint64_t addr) {
    pthread_mutex_lock(&g_cv_map_lock);
    for (int i = 0; i < g_ncvs; i++) {
        if (g_cvs[i].addr == addr) { pthread_mutex_unlock(&g_cv_map_lock); return &g_cvs[i].cv; }
    }
    if (g_ncvs >= MAX_STD_CVS) { pthread_mutex_unlock(&g_cv_map_lock); FATAL("too many CVs\n"); }
    GuestCv *gc = &g_cvs[g_ncvs++];
    gc->addr = addr;
    pthread_cond_init(&gc->cv, NULL);
    pthread_mutex_unlock(&g_cv_map_lock);
    return &gc->cv;
}

HLE_FUNC("_ZNSt3__118condition_variable10notify_oneEv", hle_std_cv_one) {
    pthread_cond_signal(get_or_create_cv(c->x[0]));
}
HLE_FUNC("_ZNSt3__118condition_variable10notify_allEv", hle_std_cv_all) {
    pthread_cond_broadcast(get_or_create_cv(c->x[0]));
}
HLE_FUNC("_ZNSt3__118condition_variable4waitERNS_11unique_lockINS_5mutexEEE", hle_std_cv_wait) {
    pthread_cond_t *cv = get_or_create_cv(c->x[0]);
    uint64_t mtx_addr = LD64(c->x[1]);
    pthread_cond_wait(cv, get_or_create_mutex(mtx_addr, false));
}
HLE_FUNC("_ZNSt3__118condition_variableD1Ev", hle_std_cv_dtor) { (void)c; }

// C-API aliases (nnos* / nnResultIsFailure) used by middleware
HLE_FUNC("nnResultIsFailure", hle_nn_result_is_failure) { c->x[0] = (c->x[0] != 0) ? 1 : 0; }
HLE_FUNC("nnResultIsSuccess", hle_nn_result_is_success) { c->x[0] = (c->x[0] == 0) ? 1 : 0; }
HLE_FUNC("nnosGetCurrentThread", hle_nnos_cur_thread) { hle_nn_os_cur_thread(c); }
HLE_FUNC("nnosGetThreadPriority", hle_nnos_get_prio) { hle_nn_os_get_thread_prio(c); }
HLE_FUNC("nnosCreateThread", hle_nnos_create_thread) { hle_nn_os_create_thread(c); }
HLE_FUNC("nnosStartThread", hle_nnos_start_thread) { hle_nn_os_start_thread(c); }
HLE_FUNC("nnosWaitThread", hle_nnos_wait_thread) { hle_nn_os_wait_thread(c); }
HLE_FUNC("nnosDestroyThread", hle_nnos_destroy_thread) { hle_nn_os_destroy_thread(c); }
HLE_FUNC("nnosSetThreadNamePointer", hle_nnos_set_name_ptr) { hle_nn_os_set_thread_name(c); }
HLE_FUNC("nnosGetThreadCoreMask", hle_nnos_get_core_mask) {
    if (c->x[0]) ST32(c->x[0], 0);
    if (c->x[1]) ST64(c->x[1], 0x7);
}
HLE_FUNC("nnosSetThreadCoreMask", hle_nnos_set_core_mask) { (void)c; }
HLE_FUNC("nnosInitializeMutex", hle_nnos_init_mtx) { hle_nn_os_init_mutex(c); }
HLE_FUNC("nnosLockMutex", hle_nnos_lock_mtx) { hle_nn_os_lock_mutex(c); }
HLE_FUNC("nnosUnlockMutex", hle_nnos_unlock_mtx) { hle_nn_os_unlock_mutex(c); }
HLE_FUNC("nnosFinalizeMutex", hle_nnos_fini_mtx) { (void)c; }
HLE_FUNC("nnosInitializeEvent", hle_nnos_init_ev) { hle_ev_init(c); }
HLE_FUNC("nnosWaitEvent", hle_nnos_wait_ev) { hle_ev_wait(c); }
HLE_FUNC("nnosTryWaitEvent", hle_nnos_trywait_ev) { hle_ev_trywait(c); }
HLE_FUNC("nnosSignalEvent", hle_nnos_sig_ev) { hle_ev_signal(c); }
HLE_FUNC("nnosClearEvent", hle_nnos_clr_ev) { hle_ev_clear(c); }
HLE_FUNC("nnosFinalizeEvent", hle_nnos_fini_ev) { (void)c; }
HLE_FUNC("nnsslInitialize", hle_nnssl_init) { c->x[0] = RES_OK; }
HLE_FUNC("_ZN2nn2oe20GetCurrentFocusStateEv", hle_oe_focus_state) { c->x[0] = 1; } /* InFocus */
extern char **g_launch_argv;
extern float echo_menu_master_volume(void);
extern int echo_menu_operation_mode(void);

HLE_FUNC("_ZN2nn2oe16GetOperationModeEv", hle_oe_op_mode) { c->x[0] = (uint64_t)echo_menu_operation_mode(); }
HLE_FUNC("_ZN2nn2oe18GetPerformanceModeEv", hle_oe_perf_mode) { c->x[0] = (uint64_t)echo_menu_operation_mode(); }
HLE_FUNC("_ZN2nn2oe31EnterExitRequestHandlingSectionEv", hle_oe_enter_exit_sec) { (void)c; }
HLE_FUNC("_ZN2nn2oe31LeaveExitRequestHandlingSectionEv", hle_oe_leave_exit_sec) { (void)c; }
HLE_FUNC("_ZN2nn2oe14ExecuteProgramEiPKvm", hle_oe_exec_program) {
    int prog_idx = (int)c->x[0];
    LOG("[oe] ExecuteProgram(index=%d, data=0x%llx, size=%llu) -> restarting process\n",
        prog_idx, (unsigned long long)c->x[1], (unsigned long long)c->x[2]);
    fflush(NULL);
    if (prog_idx == 0 && g_launch_argv && g_launch_argv[0]) {
        execv("/proc/self/exe", g_launch_argv);
        LOG("[oe] execv(/proc/self/exe) failed: %s\n", strerror(errno));
    }
    _exit(0);
}
HLE_FUNC("_ZN2nn2oe25GetProgramTotalActiveTimeEv", hle_oe_active_time) {
    static uint64_t t0_ns = 0;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t now_ns = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    if (!t0_ns) t0_ns = now_ns;
    c->x[0] = now_ns - t0_ns;
}

HLE_FUNC("multimedia_GetAllocator", hle_mm_get_alloc) {
    static uint8_t dummy_mm_alloc[256] = {0};
    c->x[0] = (uint64_t)(uintptr_t)dummy_mm_alloc;
}
HLE_FUNC("_ZN2nn6socket7EventFdEmNS0_12EventFdFlagsE", hle_sock_evfd) { c->x[0] = 1; }
HLE_FUNC("_ZN2nn6socket12EventFdWriteEim", hle_sock_evfd_write) { c->x[0] = 0; }
HLE_FUNC("nnsocketPoll", hle_sock_poll) {
    struct timespec ts = { 0, 10000000L }; // 10ms
    nanosleep(&ts, NULL);
    c->x[0] = 0;
}
HLE_FUNC("_ZN2nn2os11GetThreadIdEPKNS0_10ThreadTypeE", hle_nn_os_thread_id) {
    c->x[0] = (uint64_t)(uintptr_t)pthread_self();
}

HLE_FUNC("_ZN2nn4util12GenerateUuidEv", hle_gen_uuid) {
    c->x[0] = 0x1122334455667788ull;
    c->x[1] = 0x99aabbccddeeff00ull;
}

HLE_FUNC("_ZNSt3__16chrono12steady_clock3nowEv", hle_steady_clock_now) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    c->x[0] = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

HLE_FUNC("_ZNSt3__16chrono12system_clock3nowEv", hle_system_clock_now) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    c->x[0] = (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)(ts.tv_nsec / 1000);
}

HLE_FUNC("pthread_cond_clockwait", hle_pthread_cond_clockwait) {
    pthread_cond_t *cv = get_or_create_cv(c->x[0]);
    pthread_mutex_t *mtx = get_or_create_mutex(c->x[1], false);
    struct timespec ts;
    ts.tv_sec = (time_t)LD64(c->x[3]);
    ts.tv_nsec = (long)LD64(c->x[3] + 8);
    if ((uint32_t)c->x[2] == 1) {
        struct timespec mono, real;
        clock_gettime(CLOCK_MONOTONIC, &mono);
        clock_gettime(CLOCK_REALTIME, &real);
        int64_t diff_ns = (int64_t)(ts.tv_sec - mono.tv_sec) * 1000000000ll + (ts.tv_nsec - mono.tv_nsec);
        if (diff_ns < 0) diff_ns = 0;
        uint64_t nsec = (uint64_t)real.tv_nsec + (uint64_t)diff_ns;
        ts.tv_sec = real.tv_sec + (time_t)(nsec / 1000000000ull);
        ts.tv_nsec = (long)(nsec % 1000000000ull);
    }
    c->x[0] = (uint64_t)pthread_cond_timedwait(cv, mtx, &ts);
}

HLE_FUNC("_ZN2nn2os27InitializeConditionVariableEPNS0_21ConditionVariableTypeE", hle_os_init_cv) {
    (void)get_or_create_cv(c->x[0]);
}
HLE_FUNC("_ZN2nn2os25FinalizeConditionVariableEPNS0_21ConditionVariableTypeE", hle_os_fini_cv) { (void)c; }
HLE_FUNC("_ZN2nn2os23SignalConditionVariableEPNS0_21ConditionVariableTypeE", hle_os_sig_cv) {
    pthread_cond_signal(get_or_create_cv(c->x[0]));
}
HLE_FUNC("_ZN2nn2os26BroadcastConditionVariableEPNS0_21ConditionVariableTypeE", hle_os_bcast_cv) {
    pthread_cond_broadcast(get_or_create_cv(c->x[0]));
}
HLE_FUNC("_ZN2nn2os21WaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeE", hle_os_wait_cv) {
    pthread_cond_wait(get_or_create_cv(c->x[0]), get_or_create_mutex(c->x[1], false));
}
HLE_FUNC("_ZN2nn2os26TimedWaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeENS_8TimeSpanE", hle_os_timedwait_cv) {
    pthread_cond_t *cv = get_or_create_cv(c->x[0]);
    pthread_mutex_t *mtx = get_or_create_mutex(c->x[1], false);
    int64_t ns = (int64_t)c->x[2];
    if (ns < 0) ns = 0;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t nsec = (uint64_t)ts.tv_nsec + (uint64_t)ns;
    ts.tv_sec += (time_t)(nsec / 1000000000ull);
    ts.tv_nsec = (long)(nsec % 1000000000ull);
    int r = pthread_cond_timedwait(cv, mtx, &ts);
    c->x[0] = (r == 0) ? 1 : 0;
}
HLE_FUNC("_ZN2nn2os17ConvertToTimeSpanENS0_4TickE", hle_os_tick_to_ts) {
    c->x[0] = (c->x[0] * 1000000000ull) / 19200000ull;
}

// nn::audio SDL2 AudioOut backend (per-handle so multiple AudioOut instances never interleave)
#define MAX_AUDIO_OUTS 8
#define AUDIO_Q_MAX 64

typedef struct {
    uint64_t handle;
    SDL_AudioDeviceID dev;
    uint32_t sr;
    uint16_t ch;
    int started;
    int paused_for_prefill;
    float vol;
    uint64_t ev_addr;
    struct {
        uint64_t buf_addr;
        uint32_t size;
    } q[AUDIO_Q_MAX];
    uint32_t q_head, q_tail, q_count;
    uint64_t queued_bytes;
} GuestAudioOut;

static pthread_mutex_t g_audio_lock = PTHREAD_MUTEX_INITIALIZER;
static GuestAudioOut g_audio_outs[MAX_AUDIO_OUTS];
static int g_audio_tick_started = 0;

static GuestAudioOut *audio_find_or_alloc(uint64_t handle, bool create) {
    if (!handle) return NULL;
    for (int i = 0; i < MAX_AUDIO_OUTS; i++) {
        if (g_audio_outs[i].handle == handle) return &g_audio_outs[i];
    }
    if (!create) return NULL;
    for (int i = 0; i < MAX_AUDIO_OUTS; i++) {
        if (g_audio_outs[i].handle == 0) {
            memset(&g_audio_outs[i], 0, sizeof(GuestAudioOut));
            g_audio_outs[i].handle = handle;
            g_audio_outs[i].sr = 48000;
            g_audio_outs[i].ch = 2;
            g_audio_outs[i].vol = 1.0f;
            g_audio_outs[i].paused_for_prefill = 1;
            return &g_audio_outs[i];
        }
    }
    return NULL;
}

static void *audio_tick_thread(void *arg) {
    (void)arg;
    for (;;) {
        usleep(5000); // 5ms poll matching UE5's 5ms (240-frame) AudioOut cadence
        uint64_t sigs[MAX_AUDIO_OUTS];
        int nsigs = 0;
        pthread_mutex_lock(&g_audio_lock);
        for (int i = 0; i < MAX_AUDIO_OUTS; i++) {
            GuestAudioOut *ao = &g_audio_outs[i];
            if (!ao->handle || !ao->dev || !ao->ev_addr) continue;
            if (ao->started || ao->q_count > 0) {
                sigs[nsigs++] = ao->ev_addr;
            }
        }
        pthread_mutex_unlock(&g_audio_lock);
        for (int i = 0; i < nsigs; i++) hle_os_signal_event_addr(sigs[i]);
    }
    return NULL;
}

static void audio_open_device(uint64_t handle, uint32_t sr, uint16_t ch, uint64_t ev_addr) {
    pthread_mutex_lock(&g_audio_lock);
    GuestAudioOut *ao = audio_find_or_alloc(handle, true);
    if (!ao) {
        pthread_mutex_unlock(&g_audio_lock);
        return;
    }
    if (ao->dev) {
        SDL_CloseAudioDevice(ao->dev);
        ao->dev = 0;
    }
    ao->sr = sr ? sr : 48000u;
    ao->ch = ch ? ch : 2u;
    ao->q_head = ao->q_tail = ao->q_count = 0;
    ao->queued_bytes = 0;
    ao->started = 0;
    ao->paused_for_prefill = 1;
    ao->vol = 1.0f;
    if (ev_addr) ao->ev_addr = ev_addr;
    if (!SDL_WasInit(SDL_INIT_AUDIO)) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
            LOG("[audio] SDL_InitSubSystem(AUDIO) failed: %s\n", SDL_GetError());
            pthread_mutex_unlock(&g_audio_lock);
            return;
        }
    }
    SDL_AudioSpec want, have;
    SDL_zero(want);
    want.freq = (int)ao->sr;
    want.format = AUDIO_S16SYS;
    want.channels = (ao->ch == 6) ? 2u : (Uint8)ao->ch; // downmix 5.1 -> stereo
    want.samples = 256; // ~5.3ms callback matching UE5's 5ms (240-frame) buffers
    ao->dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!ao->dev) {
        LOG("[audio] SDL_OpenAudioDevice failed: %s\n", SDL_GetError());
    } else {
        LOG("[audio] opened SDL2 AudioOut %p: %d Hz, guest %d ch -> host %d ch, %d samples (ev=%p)\n",
            (void *)(uintptr_t)handle, have.freq, ao->ch, have.channels, have.samples,
            (void *)(uintptr_t)ao->ev_addr);
    }
    if (ao->ev_addr && !g_audio_tick_started) {
        g_audio_tick_started = 1;
        pthread_t th;
        pthread_create(&th, NULL, audio_tick_thread, NULL);
        pthread_detach(th);
    }
    uint64_t sig = ao->ev_addr;
    pthread_mutex_unlock(&g_audio_lock);
    if (sig) hle_os_signal_event_addr(sig);
}

HLE_FUNC("_ZN2nn5audio27InitializeAudioOutParameterEPNS0_17AudioOutParameterE", hle_audio_init_param) {
    if (c->x[0]) {
        ST32(c->x[0], 48000);
        ST16(c->x[0] + 4, 2);
    }
}
extern void hle_vi_add_60hz_event(uint64_t addr);

HLE_FUNC("_ZN2nn5audio19OpenDefaultAudioOutEPNS0_8AudioOutEPNS_2os11SystemEventERKNS0_17AudioOutParameterE", hle_audio_open_def) {
    uint32_t sr = (c->x[2] && LD32(c->x[2])) ? LD32(c->x[2]) : 48000u;
    uint16_t ch = (c->x[2] && LD16(c->x[2] + 4)) ? LD16(c->x[2] + 4) : 2u;
    if (c->x[0]) {
        ST32(c->x[0] + 0, sr);
        ST32(c->x[0] + 4, ch);
    }
    audio_open_device(c->x[0], sr, ch, c->x[1]);
    c->x[0] = RES_OK;
}
HLE_FUNC("_ZN2nn5audio23GetAudioOutChannelCountEPKNS0_8AudioOutE", hle_audio_ch_count) {
    c->x[0] = (c->x[0] && LD32(c->x[0] + 4)) ? LD32(c->x[0] + 4) : 2u;
}
HLE_FUNC("_ZN2nn5audio21GetAudioOutSampleRateEPKNS0_8AudioOutE", hle_audio_sr) {
    c->x[0] = (c->x[0] && LD32(c->x[0])) ? LD32(c->x[0]) : 48000u;
}
HLE_FUNC("_ZN2nn5audio23GetAudioOutSampleFormatEPKNS0_8AudioOutE", hle_audio_fmt) { c->x[0] = 2; }
HLE_FUNC("_ZN2nn5audio16GetAudioOutStateEPKNS0_8AudioOutE", hle_audio_state) {
    // nn::audio::AudioOutState: 0 = Started, 1 = Stopped
    pthread_mutex_lock(&g_audio_lock);
    GuestAudioOut *ao = audio_find_or_alloc(c->x[0], false);
    int st = ao ? ao->started : 0;
    pthread_mutex_unlock(&g_audio_lock);
    c->x[0] = st ? 0u : 1u;
}
HLE_FUNC("_ZN2nn5audio13StartAudioOutEPNS0_8AudioOutE", hle_audio_start) {
    uint64_t ev = 0;
    pthread_mutex_lock(&g_audio_lock);
    GuestAudioOut *ao = audio_find_or_alloc(c->x[0], false);
    if (ao) {
        ao->started = 1;
        ao->paused_for_prefill = 0;
        if (ao->dev) SDL_PauseAudioDevice(ao->dev, 0);
        ev = ao->ev_addr;
    }
    pthread_mutex_unlock(&g_audio_lock);
    if (ev) hle_os_signal_event_addr(ev);
    c->x[0] = RES_OK;
}
HLE_FUNC("_ZN2nn5audio12StopAudioOutEPNS0_8AudioOutE", hle_audio_stop) {
    pthread_mutex_lock(&g_audio_lock);
    GuestAudioOut *ao = audio_find_or_alloc(c->x[0], false);
    if (ao) {
        ao->started = 0;
        ao->paused_for_prefill = 1;
        if (ao->dev) SDL_PauseAudioDevice(ao->dev, 1);
    }
    pthread_mutex_unlock(&g_audio_lock);
}
HLE_FUNC("_ZN2nn5audio20AppendAudioOutBufferEPNS0_8AudioOutEPNS0_14AudioOutBufferE", hle_audio_append) {
    uint64_t buf = c->x[1];
    if (!buf) { c->x[0] = 0; return; }
    uint64_t data = LD64(buf + 8);
    uint32_t size = (uint32_t)LD64(buf + 24);
    uint32_t offset = (uint32_t)LD64(buf + 32);
    data += offset;
    pthread_mutex_lock(&g_audio_lock);
    GuestAudioOut *ao = audio_find_or_alloc(c->x[0], false);
    if (!ao || ao->q_count >= AUDIO_Q_MAX) {
        pthread_mutex_unlock(&g_audio_lock);
        c->x[0] = 0;
        return;
    }
    if (ao->dev && data && size) {
        Uint32 queued_now = SDL_GetQueuedAudioSize(ao->dev);
        uint32_t max_bytes = ao->sr * 2u * 2u * 2u / 5u; // ~400ms cap
        if (queued_now > max_bytes) {
            pthread_mutex_unlock(&g_audio_lock);
            c->x[0] = 0;
            return;
        }
        uint32_t host_bytes = size;
        float eff_vol = ao->vol * echo_menu_master_volume();
        if (ao->ch == 6) {
            // Downmix 5.1 (FL, FR, C, LFE, RL, RR) -> stereo S16
            uint32_t nframes = size / 12u;
            const int16_t *src = (const int16_t *)(uintptr_t)data;
            int16_t tmp[1024];
            uint32_t off = 0;
            float vol = eff_vol;
            while (off < nframes) {
                uint32_t n = nframes - off;
                if (n > 512) n = 512;
                for (uint32_t i = 0; i < n; i++) {
                    const int16_t *f = src + (off + i) * 6u;
                    float l = (f[0] + 0.707f * f[2] + 0.5f * f[4]) * 0.707f * vol;
                    float r = (f[1] + 0.707f * f[2] + 0.5f * f[5]) * 0.707f * vol;
                    int32_t il = (int32_t)l;
                    int32_t ir = (int32_t)r;
                    if (il > 32767) il = 32767;
                    if (il < -32768) il = -32768;
                    if (ir > 32767) ir = 32767;
                    if (ir < -32768) ir = -32768;
                    tmp[i * 2u] = (int16_t)il;
                    tmp[i * 2u + 1u] = (int16_t)ir;
                }
                SDL_QueueAudio(ao->dev, tmp, n * 4u);
                off += n;
            }
            host_bytes = nframes * 4u;
        } else if (eff_vol >= 0.999f) {
            SDL_QueueAudio(ao->dev, (const void *)(uintptr_t)data, size);
        } else {
            uint32_t nsamples = size / 2u;
            int16_t tmp[2048];
            const int16_t *src = (const int16_t *)(uintptr_t)data;
            uint32_t off = 0;
            while (off < nsamples) {
                uint32_t n = nsamples - off;
                if (n > 2048) n = 2048;
                for (uint32_t i = 0; i < n; i++) {
                    int32_t v = (int32_t)(src[off + i] * eff_vol);
                    if (v > 32767) v = 32767;
                    if (v < -32768) v = -32768;
                    tmp[i] = (int16_t)v;
                }
                SDL_QueueAudio(ao->dev, tmp, n * 2u);
                off += n;
            }
        }
        ao->queued_bytes += host_bytes;
        if (ao->started && ao->paused_for_prefill) {
            SDL_PauseAudioDevice(ao->dev, 0);
            ao->paused_for_prefill = 0;
        }
        size = host_bytes;
    }
    ao->q[ao->q_tail].buf_addr = buf;
    ao->q[ao->q_tail].size = size;
    ao->q_tail = (ao->q_tail + 1u) % AUDIO_Q_MAX;
    ao->q_count++;
    pthread_mutex_unlock(&g_audio_lock);
    c->x[0] = 1;
}
HLE_FUNC("_ZN2nn5audio25GetReleasedAudioOutBufferEPNS0_8AudioOutE", hle_audio_released) {
    pthread_mutex_lock(&g_audio_lock);
    GuestAudioOut *ao = audio_find_or_alloc(c->x[0], false);
    if (!ao || ao->q_count == 0) {
        pthread_mutex_unlock(&g_audio_lock);
        c->x[0] = 0;
        return;
    }
    uint64_t buf = 0;
    if (!ao->dev) {
        buf = ao->q[ao->q_head].buf_addr;
        ao->q_head = (ao->q_head + 1u) % AUDIO_Q_MAX;
        ao->q_count--;
    } else {
        Uint32 queued_now = SDL_GetQueuedAudioSize(ao->dev);
        uint32_t head_sz = ao->q[ao->q_head].size;
        if (head_sz == 0 || ao->queued_bytes >= (uint64_t)queued_now + (uint64_t)head_sz) {
            buf = ao->q[ao->q_head].buf_addr;
            if (ao->queued_bytes >= head_sz) ao->queued_bytes -= head_sz;
            else ao->queued_bytes = 0;
            ao->q_head = (ao->q_head + 1u) % AUDIO_Q_MAX;
            ao->q_count--;
        }
    }
    pthread_mutex_unlock(&g_audio_lock);
    c->x[0] = buf;
}
HLE_FUNC("_ZN2nn5audio17SetAudioOutVolumeEPNS0_8AudioOutEf", hle_audio_vol) {
    float v;
    memcpy(&v, &c->v[0], sizeof(v));
    if (v < 0.0f) v = 0.0f;
    if (v > 1.0f) v = 1.0f;
    pthread_mutex_lock(&g_audio_lock);
    GuestAudioOut *ao = audio_find_or_alloc(c->x[0], false);
    if (ao) ao->vol = v;
    pthread_mutex_unlock(&g_audio_lock);
}
HLE_FUNC("_ZN2nn5audio19OpenDefaultAudioOutEPNS0_8AudioOutERKNS0_17AudioOutParameterE", hle_audio_open_def2) {
    uint32_t sr = (c->x[1] && LD32(c->x[1])) ? LD32(c->x[1]) : 48000u;
    uint16_t ch = (c->x[1] && LD16(c->x[1] + 4)) ? LD16(c->x[1] + 4) : 2u;
    if (c->x[0]) {
        ST32(c->x[0] + 0, sr);
        ST32(c->x[0] + 4, ch);
    }
    audio_open_device(c->x[0], sr, ch, 0);
    c->x[0] = RES_OK;
}
HLE_FUNC("_ZN2nn5audio13CloseAudioOutEPNS0_8AudioOutE", hle_audio_close) {
    pthread_mutex_lock(&g_audio_lock);
    GuestAudioOut *ao = audio_find_or_alloc(c->x[0], false);
    if (ao) {
        if (ao->dev) SDL_CloseAudioDevice(ao->dev);
        memset(ao, 0, sizeof(*ao));
    }
    pthread_mutex_unlock(&g_audio_lock);
}
HLE_FUNC("_ZN2nn5audio28GetAudioOutBufferDataPointerEPKNS0_14AudioOutBufferE", hle_audio_buf_data) {
    c->x[0] = c->x[0] ? LD64(c->x[0] + 8) : 0;
}
HLE_FUNC("_ZN2nn5audio25GetAudioOutBufferDataSizeEPKNS0_14AudioOutBufferE", hle_audio_buf_size) {
    c->x[0] = c->x[0] ? LD64(c->x[0] + 24) : 0;
}
HLE_FUNC("_ZN2nn5audio15GetAudioOutNameEPKNS0_8AudioOutE", hle_audio_name) {
    static const char name[] = "AudioOut";
    c->x[0] = (uint64_t)(uintptr_t)name;
}
HLE_FUNC("_ZN2nn5audio17GetSampleByteSizeENS0_12SampleFormatE", hle_audio_sample_sz) {
    uint32_t fmt = (uint32_t)c->x[0];
    c->x[0] = (fmt == 3 || fmt == 4) ? 4u : (fmt == 1 ? 1u : 2u);
}
HLE_FUNC("_ZN2nn5audio33GetRequiredBufferSizeForResamplerEi", hle_audio_resamp_bufsz) {
    c->x[0] = 4096u;
}
HLE_FUNC("_ZN2nn5audio19InitializeResamplerEPNS0_13ResamplerTypeEPvmiii", hle_audio_init_resamp) {
    if (c->x[0]) {
        ST32(c->x[0] + 0, (uint32_t)c->x[3]); // in_sr
        ST32(c->x[0] + 4, (uint32_t)c->x[4]); // out_sr
        ST32(c->x[0] + 8, (uint32_t)c->x[5]); // channels
    }
    c->x[0] = RES_OK;
}
HLE_FUNC("_ZN2nn5audio29GetResamplerOutputSampleCountEPKNS0_13ResamplerTypeEi", hle_audio_resamp_cnt) {
    uint32_t in_cnt = (uint32_t)c->x[1];
    if (c->x[0]) {
        uint32_t in_sr = LD32(c->x[0] + 0);
        uint32_t out_sr = LD32(c->x[0] + 4);
        if (in_sr && out_sr && in_sr != out_sr) {
            c->x[0] = (uint64_t)(((uint64_t)in_cnt * out_sr) / in_sr);
            return;
        }
    }
    c->x[0] = in_cnt;
}
HLE_FUNC("_ZN2nn5audio22ProcessResamplerBufferEPNS0_13ResamplerTypeEPiPsmPKsi", hle_audio_resamp_proc) {
    uint64_t r = c->x[0];
    uint64_t out_cnt_ptr = c->x[1];
    int16_t *out_buf = (int16_t *)(uintptr_t)c->x[2];
    size_t out_sz = (size_t)c->x[3];
    const int16_t *in_buf = (const int16_t *)(uintptr_t)c->x[4];
    int32_t in_cnt = (int32_t)c->x[5];
    if (!out_buf || !in_buf || in_cnt <= 0) {
        if (out_cnt_ptr) ST32(out_cnt_ptr, 0);
        c->x[0] = RES_OK;
        return;
    }
    uint32_t in_sr = r ? LD32(r + 0) : 48000u;
    uint32_t out_sr = r ? LD32(r + 4) : 48000u;
    uint32_t ch = (r && LD32(r + 8)) ? LD32(r + 8) : 2u;
    if (!in_sr) in_sr = 48000u;
    if (!out_sr) out_sr = 48000u;
    if (in_sr == out_sr) {
        size_t bytes = (size_t)in_cnt * ch * 2u;
        if (bytes > out_sz) bytes = out_sz;
        memcpy(out_buf, in_buf, bytes);
        if (out_cnt_ptr) ST32(out_cnt_ptr, (uint32_t)(bytes / (ch * 2u)));
    } else {
        uint32_t max_out = (uint32_t)(out_sz / (ch * 2u));
        uint32_t out_cnt = (uint32_t)(((uint64_t)in_cnt * out_sr) / in_sr);
        if (out_cnt > max_out) out_cnt = max_out;
        for (uint32_t i = 0; i < out_cnt; i++) {
            double src_pos = (double)i * (double)in_sr / (double)out_sr;
            uint32_t idx = (uint32_t)src_pos;
            double frac = src_pos - (double)idx;
            uint32_t idx1 = (idx + 1u < (uint32_t)in_cnt) ? idx + 1u : (uint32_t)(in_cnt - 1);
            for (uint32_t k = 0; k < ch; k++) {
                float s0 = (float)in_buf[idx * ch + k];
                float s1 = (float)in_buf[idx1 * ch + k];
                out_buf[i * ch + k] = (int16_t)(s0 + (s1 - s0) * (float)frac);
            }
        }
        if (out_cnt_ptr) ST32(out_cnt_ptr, out_cnt);
    }
    c->x[0] = RES_OK;
}
HLE_FUNC("_ZN2nn5audio39AcquireAudioDeviceNotificationForOutputEPNS_2os11SystemEventE", hle_audio_dev_notif) {
    c->x[0] = RES_OK;
}
HLE_FUNC("_ZN2nn5audio21SetAudioOutBufferInfoEPNS0_14AudioOutBufferEPvmm", hle_audio_set_buf) {
    if (c->x[0]) {
        ST64(c->x[0] + 8, c->x[1]);
        ST64(c->x[0] + 16, c->x[2]);
        ST64(c->x[0] + 24, c->x[3]);
    }
}
