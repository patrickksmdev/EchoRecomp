#include "hle.h"
#include <langinfo.h>
#include <locale.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/time.h>
#include <wctype.h>

// Simple thread-safe guest heap inside HLE_HEAP so all returned pointers are valid guest addresses.
static pthread_mutex_t heap_mtx = PTHREAD_MUTEX_INITIALIZER;
static uint64_t heap_cur = HLE_HEAP;

typedef struct {
    uint64_t size;
    uint64_t magic;
} AllocHdr;

static void *guest_alloc(size_t sz, size_t align) {
    if (align < 16) align = 16;
    pthread_mutex_lock(&heap_mtx);
    uint64_t hdr_addr = (heap_cur + sizeof(AllocHdr) + align - 1) & ~(uint64_t)(align - 1);
    uint64_t data_addr = hdr_addr;
    uint64_t next = data_addr + sz;
    if (next > HLE_HEAP + HLE_HEAP_SIZE) {
        pthread_mutex_unlock(&heap_mtx);
        FATAL("HLE_HEAP exhausted (requested %zu)\n", sz);
    }
    heap_cur = next;
    pthread_mutex_unlock(&heap_mtx);
    AllocHdr *h = (AllocHdr *)(uintptr_t)(data_addr - sizeof(AllocHdr));
    h->size = sz;
    h->magic = 0x4543484F414C4C4Full;
    return (void *)(uintptr_t)data_addr;
}

static void *guest_realloc(void *ptr, size_t sz) {
    if (!ptr) return guest_alloc(sz, 16);
    AllocHdr *h = (AllocHdr *)((uint8_t *)ptr - sizeof(AllocHdr));
    if (h->magic != 0x4543484F414C4C4Full) return guest_alloc(sz, 16);
    if (sz <= h->size) return ptr;
    void *np = guest_alloc(sz, 16);
    memcpy(np, ptr, h->size);
    return np;
}

HLE_FUNC("malloc", hle_malloc) { c->x[0] = (uint64_t)(uintptr_t)guest_alloc((size_t)c->x[0], 16); }
HLE_FUNC("free", hle_free) { (void)c; }
HLE_FUNC("calloc", hle_calloc) {
    size_t n = (size_t)c->x[0] * (size_t)c->x[1];
    void *p = guest_alloc(n, 16);
    memset(p, 0, n);
    c->x[0] = (uint64_t)(uintptr_t)p;
}
HLE_FUNC("realloc", hle_realloc) { c->x[0] = (uint64_t)(uintptr_t)guest_realloc((void *)(uintptr_t)c->x[0], (size_t)c->x[1]); }
HLE_FUNC("posix_memalign", hle_posix_memalign) {
    void *p = guest_alloc((size_t)c->x[2], (size_t)c->x[1]);
    ST64(c->x[0], (uint64_t)(uintptr_t)p);
    c->x[0] = 0;
}
HLE_FUNC("aligned_alloc", hle_aligned_alloc) { c->x[0] = (uint64_t)(uintptr_t)guest_alloc((size_t)c->x[1], (size_t)c->x[0]); }

HLE_FUNC("_Znwm", hle_new) { c->x[0] = (uint64_t)(uintptr_t)guest_alloc((size_t)c->x[0], 16); }
HLE_FUNC("_Znam", hle_new_arr) { c->x[0] = (uint64_t)(uintptr_t)guest_alloc((size_t)c->x[0], 16); }
HLE_FUNC("_ZnwmSt11align_val_t", hle_new_al) { c->x[0] = (uint64_t)(uintptr_t)guest_alloc((size_t)c->x[0], (size_t)c->x[1]); }
HLE_FUNC("_ZnamSt11align_val_t", hle_new_arr_al) { c->x[0] = (uint64_t)(uintptr_t)guest_alloc((size_t)c->x[0], (size_t)c->x[1]); }
HLE_FUNC("_ZdlPv", hle_del) { (void)c; }
HLE_FUNC("_ZdaPv", hle_del_arr) { (void)c; }
HLE_FUNC("_ZdlPvm", hle_del_sz) { (void)c; }
HLE_FUNC("_ZdaPvm", hle_del_arr_sz) { (void)c; }
HLE_FUNC("_ZdlPvSt11align_val_t", hle_del_al) { (void)c; }
HLE_FUNC("_ZdaPvSt11align_val_t", hle_del_arr_al) { (void)c; }

HLE_FUNC("memcpy", hle_memcpy) { c->x[0] = (uint64_t)(uintptr_t)memcpy((void *)(uintptr_t)c->x[0], (const void *)(uintptr_t)c->x[1], (size_t)c->x[2]); }
HLE_FUNC("memmove", hle_memmove) { c->x[0] = (uint64_t)(uintptr_t)memmove((void *)(uintptr_t)c->x[0], (const void *)(uintptr_t)c->x[1], (size_t)c->x[2]); }
HLE_FUNC("memset", hle_memset) { c->x[0] = (uint64_t)(uintptr_t)memset((void *)(uintptr_t)c->x[0], (int)c->x[1], (size_t)c->x[2]); }
HLE_FUNC("memcmp", hle_memcmp) {
    const void *a = (const void *)(uintptr_t)c->x[0];
    const void *b = (const void *)(uintptr_t)c->x[1];
    size_t n = (size_t)c->x[2];
    if (!a || !b || !n) {
        c->x[0] = (a == b || !n) ? 0 : (a ? 1 : (uint64_t)-1);
        return;
    }
    c->x[0] = (uint64_t)(int64_t)memcmp(a, b, n);
}
HLE_FUNC("memchr", hle_memchr) { c->x[0] = (uint64_t)(uintptr_t)memchr((const void *)(uintptr_t)c->x[0], (int)c->x[1], (size_t)c->x[2]); }

HLE_FUNC("strlen", hle_strlen) { c->x[0] = strlen((const char *)(uintptr_t)c->x[0]); }
HLE_FUNC("strcmp", hle_strcmp) { c->x[0] = (uint64_t)(int64_t)strcmp((const char *)(uintptr_t)c->x[0], (const char *)(uintptr_t)c->x[1]); }
HLE_FUNC("strncmp", hle_strncmp) { c->x[0] = (uint64_t)(int64_t)strncmp((const char *)(uintptr_t)c->x[0], (const char *)(uintptr_t)c->x[1], (size_t)c->x[2]); }
HLE_FUNC("strcpy", hle_strcpy) { c->x[0] = (uint64_t)(uintptr_t)strcpy((char *)(uintptr_t)c->x[0], (const char *)(uintptr_t)c->x[1]); }
HLE_FUNC("strncpy", hle_strncpy) { c->x[0] = (uint64_t)(uintptr_t)strncpy((char *)(uintptr_t)c->x[0], (const char *)(uintptr_t)c->x[1], (size_t)c->x[2]); }
HLE_FUNC("strchr", hle_strchr) { c->x[0] = (uint64_t)(uintptr_t)strchr((const char *)(uintptr_t)c->x[0], (int)c->x[1]); }
HLE_FUNC("strrchr", hle_strrchr) { c->x[0] = (uint64_t)(uintptr_t)strrchr((const char *)(uintptr_t)c->x[0], (int)c->x[1]); }
HLE_FUNC("strstr", hle_strstr) { c->x[0] = (uint64_t)(uintptr_t)strstr((const char *)(uintptr_t)c->x[0], (const char *)(uintptr_t)c->x[1]); }

HLE_FUNC("__cxa_atexit", hle_cxa_atexit) { c->x[0] = 0; }
HLE_FUNC("__cxa_guard_acquire", hle_guard_acq) {
    uint64_t *g = (uint64_t *)(uintptr_t)c->x[0];
    c->x[0] = (*g == 0) ? 1 : 0;
}
HLE_FUNC("__cxa_guard_release", hle_guard_rel) {
    uint64_t *g = (uint64_t *)(uintptr_t)c->x[0];
    *g = 1;
}
HLE_FUNC("abort", hle_abort) { FATAL("guest called abort() lr=0x%llx\n", (unsigned long long)c->x[30]); }
HLE_FUNC("__assert_fail", hle_assert_fail) {
    FATAL("guest assert failed: %s (%s:%u %s) lr=0x%llx\n",
          (const char *)(uintptr_t)c->x[0], (const char *)(uintptr_t)c->x[1],
          (unsigned)c->x[2], (const char *)(uintptr_t)c->x[3], (unsigned long long)c->x[30]);
}
HLE_FUNC("exit", hle_exit) { LOG("[hle] guest called exit(%d)\n", (int)c->x[0]); exit((int)c->x[0]); }

HLE_FUNC("strtol", hle_strtol) {
    char *end = NULL;
    long v = strtol((const char *)(uintptr_t)c->x[0], c->x[1] ? &end : NULL, (int)c->x[2]);
    if (c->x[1]) ST64(c->x[1], (uint64_t)(uintptr_t)end);
    c->x[0] = (uint64_t)(int64_t)v;
}
HLE_FUNC("strtoul", hle_strtoul) {
    char *end = NULL;
    unsigned long v = strtoul((const char *)(uintptr_t)c->x[0], c->x[1] ? &end : NULL, (int)c->x[2]);
    if (c->x[1]) ST64(c->x[1], (uint64_t)(uintptr_t)end);
    c->x[0] = (uint64_t)v;
}
HLE_FUNC("strtoll", hle_strtoll) {
    char *end = NULL;
    long long v = strtoll((const char *)(uintptr_t)c->x[0], c->x[1] ? &end : NULL, (int)c->x[2]);
    if (c->x[1]) ST64(c->x[1], (uint64_t)(uintptr_t)end);
    c->x[0] = (uint64_t)v;
}
HLE_FUNC("strtoull", hle_strtoull) {
    char *end = NULL;
    unsigned long long v = strtoull((const char *)(uintptr_t)c->x[0], c->x[1] ? &end : NULL, (int)c->x[2]);
    if (c->x[1]) ST64(c->x[1], (uint64_t)(uintptr_t)end);
    c->x[0] = (uint64_t)v;
}
HLE_FUNC("atoi", hle_atoi) { c->x[0] = (uint64_t)(int64_t)atoi((const char *)(uintptr_t)c->x[0]); }
HLE_FUNC("atol", hle_atol) { c->x[0] = (uint64_t)(int64_t)atol((const char *)(uintptr_t)c->x[0]); }
HLE_FUNC("srand", hle_srand) { srand((unsigned int)c->x[0]); }
HLE_FUNC("rand", hle_rand) { c->x[0] = (uint64_t)(int64_t)rand(); }

static inline float get_f32(Cpu *c, int i) { float f; memcpy(&f, &c->v[i], 4); return f; }
static inline void set_f32(Cpu *c, int i, float f) { uint32_t u; memcpy(&u, &f, 4); c->v[i] = u; }
static inline double get_f64(Cpu *c, int i) { double d; memcpy(&d, &c->v[i], 8); return d; }
static inline void set_f64(Cpu *c, int i, double d) { uint64_t u; memcpy(&u, &d, 8); c->v[i] = u; }

HLE_FUNC("logf", hle_logf) { set_f32(c, 0, logf(get_f32(c, 0))); }
HLE_FUNC("expf", hle_expf) { set_f32(c, 0, expf(get_f32(c, 0))); }
HLE_FUNC("powf", hle_powf) { set_f32(c, 0, powf(get_f32(c, 0), get_f32(c, 1))); }
HLE_FUNC("sinf", hle_sinf) { set_f32(c, 0, sinf(get_f32(c, 0))); }
HLE_FUNC("cosf", hle_cosf) { set_f32(c, 0, cosf(get_f32(c, 0))); }
HLE_FUNC("tanf", hle_tanf) { set_f32(c, 0, tanf(get_f32(c, 0))); }
HLE_FUNC("asinf", hle_asinf) { set_f32(c, 0, asinf(get_f32(c, 0))); }
HLE_FUNC("acosf", hle_acosf) { set_f32(c, 0, acosf(get_f32(c, 0))); }
HLE_FUNC("atanf", hle_atanf) { set_f32(c, 0, atanf(get_f32(c, 0))); }
HLE_FUNC("atan2f", hle_atan2f) { set_f32(c, 0, atan2f(get_f32(c, 0), get_f32(c, 1))); }
HLE_FUNC("sqrtf", hle_sqrtf) { set_f32(c, 0, sqrtf(get_f32(c, 0))); }
HLE_FUNC("floorf", hle_floorf) { set_f32(c, 0, floorf(get_f32(c, 0))); }
HLE_FUNC("ceilf", hle_ceilf) { set_f32(c, 0, ceilf(get_f32(c, 0))); }
HLE_FUNC("fmodf", hle_fmodf) { set_f32(c, 0, fmodf(get_f32(c, 0), get_f32(c, 1))); }
HLE_FUNC("log", hle_log) { set_f64(c, 0, log(get_f64(c, 0))); }
HLE_FUNC("exp", hle_exp) { set_f64(c, 0, exp(get_f64(c, 0))); }
HLE_FUNC("pow", hle_pow) { set_f64(c, 0, pow(get_f64(c, 0), get_f64(c, 1))); }
HLE_FUNC("sin", hle_sin) { set_f64(c, 0, sin(get_f64(c, 0))); }
HLE_FUNC("cos", hle_cos) { set_f64(c, 0, cos(get_f64(c, 0))); }
HLE_FUNC("tan", hle_tan) { set_f64(c, 0, tan(get_f64(c, 0))); }
HLE_FUNC("asin", hle_asin) { set_f64(c, 0, asin(get_f64(c, 0))); }
HLE_FUNC("acos", hle_acos) { set_f64(c, 0, acos(get_f64(c, 0))); }
HLE_FUNC("atan", hle_atan) { set_f64(c, 0, atan(get_f64(c, 0))); }
HLE_FUNC("atan2", hle_atan2) { set_f64(c, 0, atan2(get_f64(c, 0), get_f64(c, 1))); }
HLE_FUNC("fmod", hle_fmod) { set_f64(c, 0, fmod(get_f64(c, 0), get_f64(c, 1))); }
HLE_FUNC("sqrt", hle_sqrt) { set_f64(c, 0, sqrt(get_f64(c, 0))); }
HLE_FUNC("atof", hle_atof) { set_f64(c, 0, atof((const char *)(uintptr_t)c->x[0])); }
HLE_FUNC("strtod", hle_strtod) {
    char *end = NULL;
    double v = strtod((const char *)(uintptr_t)c->x[0], c->x[1] ? &end : NULL);
    if (c->x[1]) ST64(c->x[1], (uint64_t)(uintptr_t)end);
    set_f64(c, 0, v);
}
HLE_FUNC("modf", hle_modf) {
    double ip = 0.0;
    double fp = modf(get_f64(c, 0), &ip);
    if (c->x[0]) { uint64_t u; memcpy(&u, &ip, 8); ST64(c->x[0], u); }
    set_f64(c, 0, fp);
}
HLE_FUNC("modff", hle_modff) {
    float ip = 0.0f;
    float fp = modff(get_f32(c, 0), &ip);
    if (c->x[0]) { uint32_t u; memcpy(&u, &ip, 4); ST32(c->x[0], u); }
    set_f32(c, 0, fp);
}
HLE_FUNC("finite", hle_finite) { c->x[0] = isfinite(get_f64(c, 0)) ? 1 : 0; }
HLE_FUNC("iswxdigit", hle_iswxdigit) { c->x[0] = iswxdigit((wint_t)c->x[0]) ? 1 : 0; }
HLE_FUNC("iswdigit", hle_iswdigit) { c->x[0] = iswdigit((wint_t)c->x[0]) ? 1 : 0; }
HLE_FUNC("iswalnum", hle_iswalnum) { c->x[0] = iswalnum((wint_t)c->x[0]) ? 1 : 0; }
HLE_FUNC("iswalpha", hle_iswalpha) { c->x[0] = iswalpha((wint_t)c->x[0]) ? 1 : 0; }
HLE_FUNC("iswspace", hle_iswspace) { c->x[0] = iswspace((wint_t)c->x[0]) ? 1 : 0; }
HLE_FUNC("setlocale", hle_setlocale) {
    static const char c_loc[] = "C";
    c->x[0] = (uint64_t)(uintptr_t)c_loc;
}
HLE_FUNC("nl_langinfo", hle_nl_langinfo) {
    static const char utf8[] = "UTF-8";
    c->x[0] = (uint64_t)(uintptr_t)utf8;
}
HLE_FUNC("gettimeofday", hle_gettimeofday) {
    struct timeval tv;
    int r = gettimeofday(&tv, NULL);
    if (r == 0 && c->x[0]) {
        ST64(c->x[0], (uint64_t)tv.tv_sec);
        ST64(c->x[0] + 8, (uint64_t)tv.tv_usec);
    }
    c->x[0] = (uint64_t)(int64_t)r;
}
HLE_FUNC("getenv", hle_getenv) { c->x[0] = 0; }
HLE_FUNC("__cxa_thread_atexit", hle_cxa_thread_atexit) { c->x[0] = 0; }
HLE_FUNC("logbf", hle_logbf) { set_f32(c, 0, logbf(get_f32(c, 0))); }
HLE_FUNC("ldexpf", hle_ldexpf) { set_f32(c, 0, ldexpf(get_f32(c, 0), (int)c->x[0])); }
HLE_FUNC("exp2f", hle_exp2f) { set_f32(c, 0, exp2f(get_f32(c, 0))); }
HLE_FUNC("exp2", hle_exp2) { set_f64(c, 0, exp2(get_f64(c, 0))); }
HLE_FUNC("_ZN2nn4diag6detail11NotNullImplEm", hle_diag_notnull) { c->x[0] = (c->x[0] != 0) ? 1ull : 0ull; }
HLE_FUNC("multimedia_Alloc", hle_mm_alloc) { c->x[0] = (uint64_t)(uintptr_t)calloc(1, c->x[0] ? (size_t)c->x[0] : 1); }
HLE_FUNC("multimedia_AllocAlign", hle_mm_alloc_align) {
    size_t sz = c->x[0] ? (size_t)c->x[0] : 16;
    size_t al = c->x[1] >= 16 ? (size_t)c->x[1] : 16;
    void *p = NULL;
    if (posix_memalign(&p, al, sz) == 0 && p) memset(p, 0, sz);
    c->x[0] = (uint64_t)(uintptr_t)p;
}
HLE_FUNC("multimedia_Free", hle_mm_free) { free((void *)(uintptr_t)c->x[0]); }
HLE_FUNC("multimedia_Realloc", hle_mm_realloc) { c->x[0] = (uint64_t)(uintptr_t)realloc((void *)(uintptr_t)c->x[0], c->x[1] ? (size_t)c->x[1] : 1); }
HLE_FUNC("strncasecmp", hle_strncasecmp) {
    const char *s1 = (const char *)(uintptr_t)c->x[0];
    const char *s2 = (const char *)(uintptr_t)c->x[1];
    size_t n = (size_t)c->x[2];
    c->x[0] = (uint64_t)(int64_t)((s1 && s2) ? strncasecmp(s1, s2, n) : 0);
}
HLE_FUNC("_ZN7android10HeapObjectnwEm", hle_android_heap_new) {
    c->x[0] = (uint64_t)(uintptr_t)calloc(1, c->x[0] ? (size_t)c->x[0] : 1);
}
HLE_FUNC("_ZN7android10HeapObjectdlEPv", hle_android_heap_del) {
    free((void *)(uintptr_t)c->x[0]);
}
HLE_FUNC("_ZN2nn4util11ReferSymbolEPKv", hle_refer_symbol) { c->x[0] = 0; }

HLE_FUNC("qsort", hle_qsort) {
    uint8_t *base = (uint8_t *)(uintptr_t)c->x[0];
    size_t nmemb = (size_t)c->x[1];
    size_t size = (size_t)c->x[2];
    uint64_t cmp_fn = c->x[3];
    if (nmemb < 2 || size == 0 || !cmp_fn) return;
    uint8_t tmp_buf[256];
    uint8_t *tmp = size <= sizeof(tmp_buf) ? tmp_buf : (uint8_t *)malloc(size);
    Cpu sub = *c;
    for (size_t gap = nmemb / 2; gap > 0; gap /= 2) {
        for (size_t i = gap; i < nmemb; i++) {
            memcpy(tmp, base + i * size, size);
            size_t j = i;
            while (j >= gap) {
                sub.x[0] = (uint64_t)(uintptr_t)(base + (j - gap) * size);
                sub.x[1] = (uint64_t)(uintptr_t)tmp;
                sub.x[30] = 0;
                sub.pc = cmp_fn;
                rt_dispatch(&sub);
                if ((int32_t)sub.x[0] <= 0) break;
                memcpy(base + j * size, base + (j - gap) * size, size);
                j -= gap;
            }
            memcpy(base + j * size, tmp, size);
        }
    }
    if (tmp != tmp_buf) free(tmp);
}

typedef struct {
    uint64_t stack;
    uint64_t gr_top;
    uint64_t vr_top;
    int32_t gr_offs;
    int32_t vr_offs;
} Aa64VaList;

typedef struct {
    int is_va;
    Aa64VaList va;
    const Cpu *c;
    int gp_idx;
    int fp_idx;
    uint64_t sp;
} Aa64FmtArgs;

static uint64_t aa64_next_gp(Aa64FmtArgs *a) {
    if (a->is_va) {
        if (a->va.gr_offs < 0) {
            uint64_t v = LD64(a->va.gr_top + (int64_t)a->va.gr_offs);
            a->va.gr_offs += 8;
            return v;
        }
        if (a->va.stack) {
            uint64_t v = LD64(a->va.stack);
            a->va.stack += 8;
            return v;
        }
        return 0;
    }
    if (a->gp_idx < 8) return a->c->x[a->gp_idx++];
    uint64_t v = LD64(a->sp);
    a->sp += 8;
    return v;
}

static double aa64_next_fp(Aa64FmtArgs *a) {
    uint64_t bits = 0;
    if (a->is_va) {
        if (a->va.vr_offs < 0) {
            bits = LD64(a->va.vr_top + (int64_t)a->va.vr_offs);
            a->va.vr_offs += 16;
        } else if (a->va.stack) {
            bits = LD64(a->va.stack);
            a->va.stack += 8;
        }
    } else {
        if (a->fp_idx < 8) {
            bits = (uint64_t)a->c->v[a->fp_idx++];
        } else {
            bits = LD64(a->sp);
            a->sp += 8;
        }
    }
    double d = 0.0;
    memcpy(&d, &bits, sizeof(d));
    return d;
}

#define FMT_CALL(fn, ...) \
    (star_w && star_p) ? fn(sbuf, sizeof(sbuf), spec, w_arg, p_arg, __VA_ARGS__) : \
    (star_w)           ? fn(sbuf, sizeof(sbuf), spec, w_arg, __VA_ARGS__) : \
    (star_p)           ? fn(sbuf, sizeof(sbuf), spec, p_arg, __VA_ARGS__) : \
                         fn(sbuf, sizeof(sbuf), spec, __VA_ARGS__)

static int aa64_format(char *dst, size_t n, const char *fmt, Aa64FmtArgs *a) {
    if (!fmt) {
        if (dst && n) dst[0] = '\0';
        return 0;
    }
    size_t total = 0;
    for (const char *p = fmt; *p; ) {
        if (*p != '%') {
            if (dst && n > 1 && total < n - 1) dst[total] = *p;
            total++;
            p++;
            continue;
        }
        const char *start = p++;
        if (*p == '%') {
            if (dst && n > 1 && total < n - 1) dst[total] = '%';
            total++;
            p++;
            continue;
        }
        char spec[64];
        size_t slen = 0;
        spec[slen++] = '%';
        while (*p && strchr("-+ #0'", *p) && slen < sizeof(spec) - 10) spec[slen++] = *p++;
        int star_w = 0, w_arg = 0;
        if (*p == '*') {
            star_w = 1;
            w_arg = (int)aa64_next_gp(a);
            spec[slen++] = *p++;
        } else {
            while (*p >= '0' && *p <= '9' && slen < sizeof(spec) - 10) spec[slen++] = *p++;
        }
        int star_p = 0, p_arg = 0;
        if (*p == '.') {
            if (slen < sizeof(spec) - 10) spec[slen++] = *p++;
            if (*p == '*') {
                star_p = 1;
                p_arg = (int)aa64_next_gp(a);
                spec[slen++] = *p++;
            } else {
                while (*p >= '0' && *p <= '9' && slen < sizeof(spec) - 10) spec[slen++] = *p++;
            }
        }
        int is_64 = 0;
        while ((*p == 'l' || *p == 'h' || *p == 'j' || *p == 'z' || *p == 't' || *p == 'L') && slen < sizeof(spec) - 4) {
            if (*p == 'l' || *p == 'j' || *p == 'z' || *p == 't') is_64 = 1;
            spec[slen++] = *p++;
        }
        if (!*p) {
            for (const char *q = start; q < p; q++) {
                if (dst && n > 1 && total < n - 1) dst[total] = *q;
                total++;
            }
            break;
        }
        char conv = *p++;
        spec[slen++] = conv;
        spec[slen] = '\0';

        char sbuf[512];
        char *heap_s = NULL;
        const char *out = sbuf;
        int out_len = 0;

        if (conv == 'f' || conv == 'F' || conv == 'e' || conv == 'E' ||
            conv == 'g' || conv == 'G' || conv == 'a' || conv == 'A') {
            double d = aa64_next_fp(a);
            out_len = FMT_CALL(snprintf, d);
            if (out_len >= (int)sizeof(sbuf)) {
                heap_s = (char *)malloc((size_t)out_len + 1);
                if (heap_s) {
                    if (star_w && star_p) snprintf(heap_s, (size_t)out_len + 1, spec, w_arg, p_arg, d);
                    else if (star_w) snprintf(heap_s, (size_t)out_len + 1, spec, w_arg, d);
                    else if (star_p) snprintf(heap_s, (size_t)out_len + 1, spec, p_arg, d);
                    else snprintf(heap_s, (size_t)out_len + 1, spec, d);
                    out = heap_s;
                }
            }
        } else if (conv == 'd' || conv == 'i') {
            uint64_t v = aa64_next_gp(a);
            out_len = is_64 ? FMT_CALL(snprintf, (long long)v) : FMT_CALL(snprintf, (int)v);
        } else if (conv == 'o' || conv == 'u' || conv == 'x' || conv == 'X') {
            uint64_t v = aa64_next_gp(a);
            out_len = is_64 ? FMT_CALL(snprintf, (unsigned long long)v) : FMT_CALL(snprintf, (unsigned int)v);
        } else if (conv == 'c') {
            int ch = (int)aa64_next_gp(a);
            out_len = FMT_CALL(snprintf, ch);
        } else if (conv == 'p') {
            void *ptr = (void *)(uintptr_t)aa64_next_gp(a);
            out_len = FMT_CALL(snprintf, ptr);
        } else if (conv == 's') {
            const char *str = (const char *)(uintptr_t)aa64_next_gp(a);
            out_len = FMT_CALL(snprintf, str);
            if (out_len >= (int)sizeof(sbuf)) {
                heap_s = (char *)malloc((size_t)out_len + 1);
                if (heap_s) {
                    if (star_w && star_p) snprintf(heap_s, (size_t)out_len + 1, spec, w_arg, p_arg, str);
                    else if (star_w) snprintf(heap_s, (size_t)out_len + 1, spec, w_arg, str);
                    else if (star_p) snprintf(heap_s, (size_t)out_len + 1, spec, p_arg, str);
                    else snprintf(heap_s, (size_t)out_len + 1, spec, str);
                    out = heap_s;
                }
            }
        } else if (conv == 'n') {
            uint64_t addr = aa64_next_gp(a);
            if (addr) {
                if (is_64) *(int64_t *)(uintptr_t)addr = (int64_t)total;
                else *(int32_t *)(uintptr_t)addr = (int32_t)total;
            }
            out_len = 0;
        } else {
            out = start;
            out_len = (int)(p - start);
        }

        if (out_len > 0) {
            if (dst && n > 1 && total < n - 1) {
                size_t avail = (n - 1) - total;
                size_t copy = (size_t)out_len < avail ? (size_t)out_len : avail;
                memcpy(dst + total, out, copy);
            }
            total += (size_t)out_len;
        }
        if (heap_s) free(heap_s);
    }
    if (dst && n > 0) {
        size_t term = total < n - 1 ? total : n - 1;
        dst[term] = '\0';
    }
    return (int)total;
}

#undef FMT_CALL

HLE_FUNC("snprintf", hle_snprintf) {
    char *dst = (char *)(uintptr_t)c->x[0];
    size_t n = (size_t)c->x[1];
    const char *fmt = (const char *)(uintptr_t)c->x[2];
    Aa64FmtArgs a = { .is_va = 0, .c = c, .gp_idx = 3, .fp_idx = 0, .sp = c->sp };
    c->x[0] = (uint64_t)(int64_t)aa64_format(dst, n, fmt, &a);
}
HLE_FUNC("sprintf", hle_sprintf) {
    char *dst = (char *)(uintptr_t)c->x[0];
    const char *fmt = (const char *)(uintptr_t)c->x[1];
    Aa64FmtArgs a = { .is_va = 0, .c = c, .gp_idx = 2, .fp_idx = 0, .sp = c->sp };
    c->x[0] = (uint64_t)(int64_t)aa64_format(dst, (size_t)-1, fmt, &a);
}
HLE_FUNC("vsnprintf", hle_vsnprintf) {
    char *dst = (char *)(uintptr_t)c->x[0];
    size_t n = (size_t)c->x[1];
    const char *fmt = (const char *)(uintptr_t)c->x[2];
    uint64_t va_addr = c->x[3];
    Aa64FmtArgs a = { .is_va = 1 };
    if (va_addr) memcpy(&a.va, (const void *)(uintptr_t)va_addr, sizeof(a.va));
    c->x[0] = (uint64_t)(int64_t)aa64_format(dst, n, fmt, &a);
}

// Itanium C++ ABI __dynamic_cast(src_ptr, src_type, dst_type, src2dst)
static int ti_equal(uint64_t a, uint64_t b) {
    if (a == b) return 1;
    if (!a || !b) return 0;
    uint64_t na = LD64(a + 8);
    uint64_t nb = LD64(b + 8);
    if (!na || !nb) return 0;
    if (na == nb) return 1;
    return strcmp((const char *)(uintptr_t)na, (const char *)(uintptr_t)nb) == 0;
}

static uint64_t ti_find_base(uint64_t obj, uint64_t cur_ti, uint64_t dst_ti, int depth) {
    if (!obj || !cur_ti || depth > 32) return 0;
    if (ti_equal(cur_ti, dst_ti)) return obj;
    uint64_t ti_vptr = LD64(cur_ti);
    if (!ti_vptr) return 0;
    uint64_t meta_ti = LD64(ti_vptr - 8);
    if (!meta_ti) return 0;
    uint64_t meta_name_ptr = LD64(meta_ti + 8);
    if (!meta_name_ptr) return 0;
    const char *meta_name = (const char *)(uintptr_t)meta_name_ptr;
    if (strstr(meta_name, "__si_class_type_info")) {
        uint64_t base_ti = LD64(cur_ti + 16);
        return ti_find_base(obj, base_ti, dst_ti, depth + 1);
    }
    if (strstr(meta_name, "__vmi_class_type_info")) {
        uint32_t base_count = LD32(cur_ti + 20);
        if (base_count > 64) return 0;
        for (uint32_t i = 0; i < base_count; i++) {
            uint64_t entry = cur_ti + 24 + (uint64_t)i * 16;
            uint64_t base_ti = LD64(entry);
            int64_t offset_flags = (int64_t)LD64(entry + 8);
            int64_t off = offset_flags >> 8;
            int is_virtual = (int)(offset_flags & 1);
            uint64_t sub = obj;
            if (is_virtual) {
                uint64_t vptr = LD64(obj);
                if (!vptr) continue;
                int64_t voff = (int64_t)LD64(vptr + off);
                sub = (uint64_t)((int64_t)obj + voff);
            } else {
                sub = (uint64_t)((int64_t)obj + off);
            }
            uint64_t r = ti_find_base(sub, base_ti, dst_ti, depth + 1);
            if (r) return r;
        }
    }
    return 0;
}

HLE_FUNC("__dynamic_cast", hle_dynamic_cast) {
    uint64_t src_ptr = c->x[0];
    uint64_t dst_type = c->x[2];
    if (!src_ptr || !dst_type) {
        c->x[0] = 0;
        return;
    }
    uint64_t vptr = LD64(src_ptr);
    if (!vptr) {
        c->x[0] = 0;
        return;
    }
    int64_t offset_to_top = (int64_t)LD64(vptr - 16);
    uint64_t whole_type = LD64(vptr - 8);
    if (!whole_type) {
        c->x[0] = 0;
        return;
    }
    uint64_t whole_ptr = (uint64_t)((int64_t)src_ptr + offset_to_top);
    c->x[0] = ti_find_base(whole_ptr, whole_type, dst_type, 0);
}
